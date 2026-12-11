// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Unit tests for the cookie importer: the crypto against published vectors and OpenSSL output, and each decoder
// against a store built here (Chrome v10/v11 and the Chrome 130+ hash prefix, Firefox, Safari binarycookies), then
// profile discovery through ANOA_IMPORT_ROOT.
//
//   cmake --build build --target import-unit && ./build/import-unit

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>

#include "../src/import/cookies_import.hpp"
#include "../src/import/crypto.hpp"
#include "../third_party/sqlite/sqlite3.h"

using namespace cookieimport;
namespace fs = std::filesystem;

static int gChecks = 0, gFailed = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        gChecks++;                                                               \
        if (!(cond)) { gFailed++; fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

static std::string unhex(const std::string& h) {
    std::string o;
    for (size_t i = 0; i + 1 < h.size(); i += 2) o += (char)strtol(h.substr(i, 2).c_str(), nullptr, 16);
    return o;
}
static std::string hex(const std::string& s) {
    static const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) { o += d[c >> 4]; o += d[c & 15]; }
    return o;
}
static const Cookie* find(const Report& r, const std::string& name) {
    for (auto& c : r.cookies) if (c.name == name) return &c;
    return nullptr;
}

static const double kNow = (double)time(nullptr);   // the importer compares expiry with the real clock
static const std::string kIv(16, ' ');

// ---- SQLite fixtures ----

struct Sql {
    sqlite3* db = nullptr;
    explicit Sql(const fs::path& p) { fs::remove(p); sqlite3_open(p.string().c_str(), &db); }
    ~Sql() { sqlite3_close(db); }
    void exec(const std::string& s) {
        char* e = nullptr;
        if (sqlite3_exec(db, s.c_str(), nullptr, nullptr, &e) != SQLITE_OK) { fprintf(stderr, "sql: %s\n", e); sqlite3_free(e); gFailed++; }
    }
    /// One row; `?` placeholders bound in order, blobs for values starting with "\x01blob:" (so encrypted bytes stay bytes).
    void row(const std::string& sql, std::vector<std::string> args) {
        sqlite3_stmt* st = nullptr;
        sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr);
        for (size_t i = 0; i < args.size(); i++) {
            if (args[i].rfind("blob:", 0) == 0) sqlite3_bind_blob(st, (int)i + 1, args[i].data() + 5, (int)args[i].size() - 5, SQLITE_TRANSIENT);
            else sqlite3_bind_text(st, (int)i + 1, args[i].c_str(), -1, SQLITE_TRANSIENT);
        }
        if (sqlite3_step(st) != SQLITE_DONE) { fprintf(stderr, "sql: %s\n", sqlite3_errmsg(db)); gFailed++; }
        sqlite3_finalize(st);
    }
};

static std::string chromeTime(double t) { return std::to_string((long long)((t + 11644473600.0) * 1e6)); }

static void makeChromeDb(const fs::path& p, int version, const std::string& v10Key, const std::string& v11Key) {
    Sql s(p);
    s.exec("CREATE TABLE meta(key LONGVARCHAR NOT NULL UNIQUE PRIMARY KEY, value LONGVARCHAR)");
    s.exec("INSERT INTO meta VALUES('version', '" + std::to_string(version) + "')");
    s.exec("CREATE TABLE cookies(creation_utc INTEGER NOT NULL, host_key TEXT NOT NULL, top_frame_site_key TEXT NOT NULL, name TEXT NOT NULL,"
           " value TEXT NOT NULL, encrypted_value BLOB NOT NULL, path TEXT NOT NULL, expires_utc INTEGER NOT NULL, is_secure INTEGER NOT NULL,"
           " is_httponly INTEGER NOT NULL, last_access_utc INTEGER NOT NULL, has_expires INTEGER NOT NULL, is_persistent INTEGER NOT NULL,"
           " priority INTEGER NOT NULL, samesite INTEGER NOT NULL, source_scheme INTEGER NOT NULL)");
    auto enc = [&](const std::string& prefix, const std::string& key, const std::string& host, const std::string& v) {
        std::string plain = version >= 24 ? std::string(32, 'H') + host.substr(0, 0) + v : v;   // 32 bytes stand in for SHA-256(host)
        return "blob:" + prefix + crypto::aes128CbcEncrypt(key, kIv, plain);
    };
    const std::string ins = "INSERT INTO cookies VALUES(0, ?, '', ?, ?, ?, ?, ?, ?, ?, 0, ?, ?, 1, ?, 2)";
    s.row(ins, {".example.com", "sid", "", enc("v10", v10Key, ".example.com", "s3cr3t"), "/", chromeTime(kNow + 86400), "1", "1", "1", "1", "1"});
    s.row(ins, {"example.com", "plain", "visible", "blob:", "/app", chromeTime(kNow + 86400), "0", "0", "1", "1", "2"});
    s.row(ins, {"example.com", "session", "", enc("v10", v10Key, "example.com", "temp"), "/", "0", "0", "0", "0", "0", "-1"});
    s.row(ins, {".old.example", "gone", "x", "blob:", "/", chromeTime(kNow - 10), "0", "0", "1", "1", "0"});
    s.row(ins, {".keyring.test", "kr", "", enc("v11", v11Key, ".keyring.test", "from-keyring"), "/", chromeTime(kNow + 60), "1", "0", "1", "1", "0"});
}

static void testCrypto() {
    // RFC 6070
    CHECK(hex(crypto::pbkdf2Sha1("password", "salt", 1, 20)) == "0c60c80f961f0e71f3a9b524af6012062fe037a6");
    CHECK(hex(crypto::pbkdf2Sha1("password", "salt", 2, 20)) == "ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957");
    // Chrome's Linux v10 key, as Python's hashlib computes it
    CHECK(hex(crypto::pbkdf2Sha1("peanuts", "saltysalt", 1, 16)) == "fd621fe5a2b402539dfa147ca9272778");
    // FIPS-197 C.1: one block under a zero IV is plain AES
    std::string ct = crypto::aes128CbcEncrypt(unhex("000102030405060708090a0b0c0d0e0f"), std::string(16, '\0'), unhex("00112233445566778899aabbccddeeff"));
    CHECK(hex(ct.substr(0, 16)) == "69c4e0d86a7b0430d8cdb78070b4c55a");
    // `openssl enc -aes-128-cbc -K fd62… -iv 2020…` of "hello-chrome"
    auto pt = crypto::aes128CbcDecrypt(unhex("fd621fe5a2b402539dfa147ca9272778"), kIv, unhex("9c308b588f190372b8d4624e95d886c5"));
    CHECK(pt && *pt == "hello-chrome");
    CHECK(!crypto::aes128CbcDecrypt(std::string(16, 'k'), kIv, unhex("9c308b588f190372b8d4624e95d886c5")));   // wrong key: bad padding
    std::string long_(1000, 'z');
    CHECK(crypto::aes128CbcDecrypt("0123456789abcdef", kIv, crypto::aes128CbcEncrypt("0123456789abcdef", kIv, long_)) == long_);
}

static void testChrome(const fs::path& dir) {
    const std::string peanuts = crypto::pbkdf2Sha1("peanuts", "saltysalt", 1, 16), kr = crypto::pbkdf2Sha1("keyring-pw", "saltysalt", 1, 16);
    for (int version : {23, 24}) {
        fs::path db = dir / ("chrome" + std::to_string(version) + ".db");
        makeChromeDb(db, version, peanuts, kr);
        int asked = 0;
        Report r;
        std::string e;
        CHECK(readChromeDb(db.string(), linuxChromeDecrypt([&] { asked++; return std::optional<std::string>("keyring-pw"); }), kNow, &r, &e));
        CHECK(e.empty());
        CHECK(r.cookies.size() == 4);
        CHECK(r.expired == 1);
        CHECK(r.undecryptable == 0);
        CHECK(asked == 1);
        auto* sid = find(r, "sid");
        CHECK(sid && sid->value == "s3cr3t" && sid->domain == ".example.com" && sid->secure && sid->httpOnly && sid->sameSite == "Lax");
        CHECK(sid && sid->expires == kNow + 86400);
        auto* plain = find(r, "plain");
        CHECK(plain && plain->value == "visible" && plain->path == "/app" && plain->sameSite == "Strict" && !plain->secure);
        auto* session = find(r, "session");
        CHECK(session && session->value == "temp" && session->expires == -1);
        auto* k = find(r, "kr");
        CHECK(k && k->value == "from-keyring" && k->sameSite == "None");
    }
    // No keyring password: v11 is reported undecryptable, with the reason, and v10 still comes through.
    Report r;
    std::string e;
    CHECK(readChromeDb((dir / "chrome23.db").string(), linuxChromeDecrypt([] { return std::nullopt; }), kNow, &r, &e));
    CHECK(r.cookies.size() == 3 && r.undecryptable == 1);
    CHECK(r.notes.size() == 1 && r.notes[0].find("Secret Service") != std::string::npos);
    CHECK(summary(r).find("skipped 1 undecryptable: v11") != std::string::npos);
    // A store that is not one: an error, not a crash.
    std::ofstream(dir / "junk.db") << "this is not sqlite at all, not even close......................................................";
    Report j;
    CHECK(!readChromeDb((dir / "junk.db").string(), linuxChromeDecrypt([] { return std::nullopt; }), kNow, &j, &e) && !e.empty());
}

static void makeFirefoxDb(const fs::path& p) {
    Sql s(p);
    s.exec("CREATE TABLE moz_cookies (id INTEGER PRIMARY KEY, originAttributes TEXT NOT NULL DEFAULT '', name TEXT, value TEXT, host TEXT,"
           " path TEXT, expiry INTEGER, lastAccessed INTEGER, creationTime INTEGER, isSecure INTEGER, isHttpOnly INTEGER,"
           " inBrowserElement INTEGER DEFAULT 0, sameSite INTEGER DEFAULT 0, rawSameSite INTEGER DEFAULT 0, schemeMap INTEGER DEFAULT 0)");
    const std::string ins = "INSERT INTO moz_cookies(originAttributes, name, value, host, path, expiry, isSecure, isHttpOnly, sameSite) VALUES(?,?,?,?,?,?,?,?,?)";
    s.row(ins, {"", "ff", "fox", ".mozilla.test", "/", std::to_string((long long)kNow + 3600), "1", "1", "2"});
    s.row(ins, {"", "ms", "millis", "mozilla.test", "/p", std::to_string(((long long)kNow + 7200) * 1000), "0", "0", "1"});
    s.row(ins, {"", "old", "x", "mozilla.test", "/", std::to_string((long long)kNow - 1), "0", "0", "0"});
    s.row(ins, {"^userContextId=2", "work", "y", "mozilla.test", "/", std::to_string((long long)kNow + 3600), "0", "0", "0"});
    s.row(ins, {"", "other", "z", ".elsewhere.test", "/", std::to_string((long long)kNow + 3600), "0", "0", "0"});
}

static void testFirefox(const fs::path& dir) {
    makeFirefoxDb(dir / "cookies.sqlite");
    Report r;
    std::string e;
    CHECK(readFirefoxDb((dir / "cookies.sqlite").string(), kNow, &r, &e));
    CHECK(r.cookies.size() == 3 && r.expired == 1 && r.otherJar == 1);
    auto* ff = find(r, "ff");
    CHECK(ff && ff->value == "fox" && ff->domain == ".mozilla.test" && ff->secure && ff->httpOnly && ff->sameSite == "Strict" && ff->expires == kNow + 3600);
    auto* ms = find(r, "ms");
    CHECK(ms && ms->expires == kNow + 7200 && ms->path == "/p" && ms->sameSite == "Lax");
    auto* other = find(r, "other");
    CHECK(other && other->sameSite.empty());   // 0 without Secure would be refused as SameSite=None
}

// ---- Safari ----

static void le32(std::string& b, uint32_t v) { for (int i = 0; i < 4; i++) b += (char)(v >> (8 * i)); }
static void be32(std::string& b, uint32_t v) { for (int i = 3; i >= 0; i--) b += (char)(v >> (8 * i)); }
static void leDouble(std::string& b, double d) { uint64_t v; memcpy(&v, &d, 8); for (int i = 0; i < 8; i++) b += (char)(v >> (8 * i)); }

static std::string safariRecord(uint32_t flags, const std::string& domain, const std::string& name, const std::string& path,
                                const std::string& value, double unixExpiry) {
    std::string strs, rec;
    uint32_t at = 56;
    uint32_t dOff = at; strs += domain + '\0';
    uint32_t nOff = at + (uint32_t)strs.size(); strs += name + '\0';
    uint32_t pOff = at + (uint32_t)strs.size(); strs += path + '\0';
    uint32_t vOff = at + (uint32_t)strs.size(); strs += value + '\0';
    le32(rec, 56 + (uint32_t)strs.size());
    le32(rec, 1);
    le32(rec, flags);
    le32(rec, 0);
    le32(rec, dOff); le32(rec, nOff); le32(rec, pOff); le32(rec, vOff);
    rec += std::string(8, '\0');
    leDouble(rec, unixExpiry - 978307200.0);
    leDouble(rec, kNow - 978307200.0 - 100);
    return rec + strs;
}

static std::string safariFile(const std::vector<std::string>& recs) {
    std::string page;
    be32(page, 0x00000100);
    le32(page, (uint32_t)recs.size());
    uint32_t off = 8 + 4 * (uint32_t)recs.size() + 4;
    for (auto& r : recs) { le32(page, off); off += (uint32_t)r.size(); }
    le32(page, 0);
    for (auto& r : recs) page += r;
    std::string f = "cook";
    be32(f, 1);
    be32(f, (uint32_t)page.size());
    f += page;
    f += std::string(8, '\0');   // checksum + footer, which the reader ignores
    return f;
}

static void testSafari(const fs::path& dir) {
    std::string blob = safariFile({safariRecord(5, ".apple.test", "sa", "/", "fari", kNow + 500),
                                   safariRecord(0, "apple.test", "plain", "/x", "v", kNow + 600),
                                   safariRecord(1, "apple.test", "old", "/", "v", kNow - 600)});
    Report r;
    std::string e;
    CHECK(parseBinaryCookies(blob, kNow, &r, &e));
    CHECK(r.cookies.size() == 2 && r.expired == 1);
    auto* sa = find(r, "sa");
    CHECK(sa && sa->value == "fari" && sa->domain == ".apple.test" && sa->secure && sa->httpOnly && sa->expires == kNow + 500);
    auto* plain = find(r, "plain");
    CHECK(plain && plain->path == "/x" && !plain->secure && !plain->httpOnly);
    Report bad;
    CHECK(!parseBinaryCookies("nope", kNow, &bad, &e));
    CHECK(!parseBinaryCookies(blob.substr(0, blob.size() / 2), kNow, &bad, &e));
    std::ofstream(dir / "Cookies.binarycookies", std::ios::binary) << blob;
}

// ---- discovery through ANOA_IMPORT_ROOT (Linux layout) ----

static void testDiscovery(const fs::path& root) {
#if !defined(__APPLE__) && !defined(_WIN32)
    fs::create_directories(root / ".mozilla/firefox/abc.default-release");
    fs::create_directories(root / ".mozilla/firefox/xyz.work");
    std::ofstream(root / ".mozilla/firefox/profiles.ini") << "[Install4F96D1932A9F858E]\nDefault=abc.default-release\nLocked=1\n\n"
                                                             "[Profile1]\nName=work\nIsRelative=1\nPath=xyz.work\n\n"
                                                             "[Profile0]\nName=default-release\nIsRelative=1\nPath=abc.default-release\nDefault=1\n";
    makeFirefoxDb(root / ".mozilla/firefox/abc.default-release/cookies.sqlite");
    Report r;
    std::string e;
    CHECK(importCookies("firefox", "", "", &r, &e));
    CHECK(r.profile == "default-release" && r.cookies.size() == 3);
    Report w;
    CHECK(!importCookies("firefox", "work", "", &w, &e) && e.find("no cookies yet") != std::string::npos);
    Report missing;
    CHECK(!importCookies("firefox", "nobody", "", &missing, &e) && e.find("found: work, default-release") != std::string::npos);
    Report filtered;
    CHECK(importCookies("firefox", "", "mozilla.test", &filtered, &e));
    CHECK(filtered.cookies.size() == 2 && filtered.filtered == 1);

    fs::create_directories(root / ".config/google-chrome/Profile 3/Network");
    std::ofstream(root / ".config/google-chrome/Local State") << R"({"profile":{"info_cache":{"Profile 3":{"name":"Personal"}}}})";
    makeChromeDb(root / ".config/google-chrome/Profile 3/Network/Cookies", 24, crypto::pbkdf2Sha1("peanuts", "saltysalt", 1, 16),
                 crypto::pbkdf2Sha1("", "saltysalt", 1, 16));   // v11 under the empty password: no keyring needed
    Report c;
    CHECK(importCookies("chrome", "Personal", "example.com", &c, &e));
    CHECK(c.profile == "Profile 3" && c.cookies.size() == 3 && c.filtered == 1 && c.expired == 1);
    CHECK(find(c, "sid") && find(c, "sid")->value == "s3cr3t");
    Report nodefault;
    CHECK(!importCookies("chrome", "", "", &nodefault, &e) && e.find("Profile 3 (Personal)") != std::string::npos);
    Report byPath;
    CHECK(importCookies("chrome", (root / ".config/google-chrome/Profile 3").string(), "", &byPath, &e));
    CHECK(byPath.profile == "Profile 3");

    Report s;
    CHECK(importCookies("safari", (root / "Cookies.binarycookies").string(), "", &s, &e));
    CHECK(s.cookies.size() == 2);
    Report s2;
    CHECK(!importCookies("safari", "", "", &s2, &e) && e.find("macOS") != std::string::npos);
    Report unknown;
    CHECK(!importCookies("netscape", "", "", &unknown, &e) && e.find("unknown browser") != std::string::npos);
    CHECK(toJson(c)["imported"] == 3);
    CHECK(toCdp(*find(c, "plain")) == json({{"name", "plain"}, {"value", "visible"}, {"domain", "example.com"}, {"path", "/app"}, {"secure", false},
                                            {"httpOnly", false}, {"expires", kNow + 86400}, {"sameSite", "Strict"}}));
    CHECK(!toCdp(*find(c, "session")).contains("expires"));
#else
    (void)root;
#endif
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("anoa-import-unit-" + std::to_string(time(nullptr)) + "-" + std::to_string(rand()));
    fs::create_directories(dir);
#ifdef _WIN32
    _putenv_s("ANOA_IMPORT_ROOT", dir.string().c_str());
#else
    setenv("ANOA_IMPORT_ROOT", dir.string().c_str(), 1);
#endif
    testCrypto();
    testChrome(dir);
    testFirefox(dir);
    testSafari(dir);
    testDiscovery(dir);
    fs::remove_all(dir);
    if (gFailed) { fprintf(stderr, "%d of %d checks failed\n", gFailed, gChecks); return 1; }
    printf("ok %d checks\n", gChecks);
    return 0;
}
