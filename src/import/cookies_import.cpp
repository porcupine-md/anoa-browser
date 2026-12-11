// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Where each browser keeps its cookies, and how to read them. The databases are copied before they are opened:
// a running Firefox or Chrome holds them locked, and a copy also keeps us from ever writing to the user's store.

#include "cookies_import.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include "../../third_party/sqlite/sqlite3.h"

namespace fs = std::filesystem;

namespace cookieimport {

void Report::note(const std::string& why) {
    if (std::find(notes.begin(), notes.end(), why) == notes.end()) notes.push_back(why);
}

namespace {

// ---- paths: UTF-8 strings outside, fs::path inside (Windows paths are UTF-16) ----

fs::path P(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string U(const fs::path& p) { auto u = p.u8string(); return std::string(u.begin(), u.end()); }

std::string env(const char* name) {
#ifdef _WIN32
    std::wstring w(name, name + strlen(name));
    const wchar_t* v = _wgetenv(w.c_str());
    return v ? U(fs::path(v)) : "";
#else
    const char* v = getenv(name);
    return v ? v : "";
#endif
}

bool isDir(const fs::path& p) { std::error_code e; return fs::is_directory(p, e); }
bool isFile(const fs::path& p) { std::error_code e; return fs::is_regular_file(p, e); }

/// The test root replaces the home directory, so nothing outside it is consulted (no XDG or AppData variables).
const std::string& testRoot() { static const std::string r = env("ANOA_IMPORT_ROOT"); return r; }
fs::path home() {
    if (!testRoot().empty()) return P(testRoot());
#ifdef _WIN32
    return P(env("USERPROFILE"));
#else
    return P(env("HOME"));
#endif
}
#ifdef _WIN32
fs::path localAppData() { return testRoot().empty() ? P(env("LOCALAPPDATA")) : home() / "AppData" / "Local"; }
fs::path roamingAppData() { return testRoot().empty() ? P(env("APPDATA")) : home() / "AppData" / "Roaming"; }
#elif !defined(__APPLE__)
fs::path xdgConfig() { return testRoot().empty() && !env("XDG_CONFIG_HOME").empty() ? P(env("XDG_CONFIG_HOME")) : home() / ".config"; }
#endif

std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
bool looksLikePath(const std::string& s) { return s.find('/') != std::string::npos || s.find('\\') != std::string::npos; }

std::string displayName(const std::string& b) {
    static const std::map<std::string, std::string> n = {{"chrome", "Chrome"}, {"chromium", "Chromium"}, {"edge", "Edge"},
                                                         {"brave", "Brave"}, {"firefox", "Firefox"}, {"safari", "Safari"}};
    auto it = n.find(b);
    return it == n.end() ? b : it->second;
}

/// Cookie values reach JSON, which refuses invalid UTF-8; a value that is not text was decrypted with the wrong key.
bool isText(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            if ((c < 0x20 && c != '\t') || c == 0x7f) return false;
            i++;
            continue;
        }
        int n = (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : 0;
        if (!n || i + n >= s.size()) return false;
        for (int k = 1; k <= n; k++) if (((unsigned char)s[i + k] >> 6) != 2) return false;
        i += n + 1;
    }
    return true;
}

std::string sameSiteOf(long long v, bool secure) {
    // Chrome: -1 unspecified, 0 no_restriction, 1 lax, 2 strict. Firefox: 0 none, 1 lax, 2 strict, 256 unset.
    if (v == 1) return "Lax";
    if (v == 2) return "Strict";
    if (v == 0 && secure) return "None";   // SameSite=None without Secure is refused by current engines
    return "";
}

// ---- SQLite over a private copy ----

struct TempCopy {
    fs::path dir, db;
    ~TempCopy() { std::error_code e; if (!dir.empty()) fs::remove_all(dir, e); }
};

bool copyDb(const fs::path& src, const std::string& browser, TempCopy* t, std::string* error) {
    std::error_code e;
    t->dir = fs::temp_directory_path(e) / ("anoa-import-" + newId().substr(0, 12));
    if (e || !fs::create_directories(t->dir, e)) { *error = "cannot make a temporary directory: " + e.message(); return false; }
    t->db = t->dir / "cookies.db";
    if (!fs::copy_file(src, t->db, e)) {
        *error = "cannot read " + U(src) + " (" + e.message() + ")";
#ifdef _WIN32
        *error += " — " + displayName(browser) + " keeps it locked while it runs; close it and retry";
#else
        (void)browser;
#endif
        return false;
    }
    // The write-ahead log holds the newest cookies until the browser checkpoints it.
    for (auto suffix : {"-wal", "-journal"}) {
        fs::path side = src;
        side += suffix;
        fs::path to = t->db;
        to += suffix;
        if (isFile(side)) fs::copy_file(side, to, e);
    }
    return true;
}

struct Db {
    sqlite3* h = nullptr;
    ~Db() { if (h) sqlite3_close(h); }
    bool open(const std::string& path, std::string* error) {
        // Read-write on our copy, so SQLite can fold the copied WAL in.
        if (sqlite3_open_v2(path.c_str(), &h, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
            *error = "cannot open " + path + ": " + sqlite3_errmsg(h);
            return false;
        }
        return true;
    }
    /// Every row as column name -> value (text or blob as bytes, integers as text).
    bool each(const std::string& sql, const std::function<void(const std::map<std::string, std::string>&)>& row, std::string* error) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(h, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
            *error = sqlite3_errmsg(h);
            return false;
        }
        std::map<std::string, std::string> r;
        int rc;
        while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
            r.clear();
            for (int i = 0; i < sqlite3_column_count(st); i++) {
                const void* b = sqlite3_column_blob(st, i);
                r[sqlite3_column_name(st, i)] = b ? std::string((const char*)b, sqlite3_column_bytes(st, i)) : "";
            }
            row(r);
        }
        if (rc != SQLITE_DONE) *error = sqlite3_errmsg(h);
        sqlite3_finalize(st);
        return rc == SQLITE_DONE;
    }
};

std::string field(const std::map<std::string, std::string>& r, std::initializer_list<const char*> names) {
    for (auto n : names) if (auto it = r.find(n); it != r.end()) return it->second;
    return "";
}
long long num(const std::map<std::string, std::string>& r, std::initializer_list<const char*> names, long long fallback = 0) {
    std::string v = field(r, names);
    return v.empty() ? fallback : strtoll(v.c_str(), nullptr, 10);
}

// ---- Chrome family ----

std::vector<fs::path> chromeUserDataDirs(const std::string& b) {
#if defined(__APPLE__)
    fs::path s = home() / "Library" / "Application Support";
    if (b == "chromium") return {s / "Chromium"};
    if (b == "edge") return {s / "Microsoft Edge"};
    if (b == "brave") return {s / "BraveSoftware" / "Brave-Browser"};
    return {s / "Google" / "Chrome"};
#elif defined(_WIN32)
    fs::path s = localAppData();
    if (b == "chromium") return {s / "Chromium" / "User Data"};
    if (b == "edge") return {s / "Microsoft" / "Edge" / "User Data"};
    if (b == "brave") return {s / "BraveSoftware" / "Brave-Browser" / "User Data"};
    return {s / "Google" / "Chrome" / "User Data"};
#else
    fs::path c = xdgConfig();
    if (b == "chromium") return {c / "chromium", home() / "snap" / "chromium" / "common" / "chromium"};
    if (b == "edge") return {c / "microsoft-edge"};
    if (b == "brave") return {c / "BraveSoftware" / "Brave-Browser"};
    return {c / "google-chrome"};
#endif
}

fs::path chromeCookieFile(const fs::path& profileDir) {
    if (isFile(profileDir / "Network" / "Cookies")) return profileDir / "Network" / "Cookies";   // Chrome 96+
    if (isFile(profileDir / "Cookies")) return profileDir / "Cookies";
    return {};
}

bool findChrome(const std::string& b, const std::string& from, fs::path* db, fs::path* userData, std::string* profile, std::string* error) {
    if (looksLikePath(from)) {
        fs::path p = P(from);
        *db = isFile(p) ? p : chromeCookieFile(p);
        if (db->empty()) { *error = "no Cookies database in " + from; return false; }
        fs::path profDir = db->parent_path().filename() == "Network" ? db->parent_path().parent_path() : db->parent_path();
        *userData = profDir.parent_path();
        *profile = U(profDir.filename());
        return true;
    }
    auto dirs = chromeUserDataDirs(b);
    for (auto& ud : dirs) {
        if (!isDir(ud)) continue;
        std::string want = from.empty() ? "Default" : from;
        // A profile is named by its directory ("Profile 1") or by the name the user gave it in Local State.
        std::map<std::string, std::string> shown;   // dir -> name
        if (std::ifstream f(ud / "Local State", std::ios::binary); f) {
            std::stringstream ss;
            ss << f.rdbuf();
            json st = json::parse(ss.str(), nullptr, false);
            if (st.is_object() && st.contains("profile") && st["profile"].is_object() && st["profile"].contains("info_cache") &&
                st["profile"]["info_cache"].is_object())
                for (auto& [dir, info] : st["profile"]["info_cache"].items())
                    if (info.is_object()) shown[dir] = info.value("name", "");
        }
        std::string dir = want;
        if (!isDir(ud / P(dir)))
            for (auto& [d, n] : shown) if (lower(n) == lower(want)) { dir = d; break; }
        fs::path f = chromeCookieFile(ud / P(dir));
        if (!f.empty()) {
            *db = f;
            *userData = ud;
            *profile = dir;
            return true;
        }
        std::string known;
        std::error_code e;
        for (auto& ent : fs::directory_iterator(ud, e))
            if (!chromeCookieFile(ent.path()).empty()) {
                std::string d = U(ent.path().filename());
                known += (known.empty() ? "" : ", ") + d + (shown.count(d) && !shown[d].empty() && shown[d] != d ? " (" + shown[d] + ")" : "");
            }
        *error = "no " + displayName(b) + " profile '" + want + "' in " + U(ud) + (known.empty() ? "" : " (found: " + known + ")");
        return false;
    }
    *error = "no " + displayName(b) + " profile found (looked in " + U(dirs.front()) + ") — is it installed? Or name its profile directory: --from-profile <path>, --import <browser>:<path>";
    return false;
}

// ---- Firefox ----

std::vector<fs::path> firefoxRoots() {
#if defined(__APPLE__)
    return {home() / "Library" / "Application Support" / "Firefox"};
#elif defined(_WIN32)
    return {roamingAppData() / "Mozilla" / "Firefox"};
#else
    return {home() / ".mozilla" / "firefox", xdgConfig() / "mozilla" / "firefox", home() / "snap" / "firefox" / "common" / ".mozilla" / "firefox",
            home() / ".var" / "app" / "org.mozilla.firefox" / ".mozilla" / "firefox"};
#endif
}

bool findFirefox(const std::string& from, fs::path* db, std::string* profile, std::string* error) {
    if (looksLikePath(from)) {
        fs::path p = P(from);
        *db = isFile(p) ? p : p / "cookies.sqlite";
        if (!isFile(*db)) { *error = "no cookies.sqlite in " + from; return false; }
        *profile = U(db->parent_path().filename());
        return true;
    }
    for (auto& root : firefoxRoots()) {
        std::ifstream ini(root / "profiles.ini");
        if (!ini) continue;
        struct Prof { std::string name, path; bool relative = true, isDefault = false; };
        std::vector<Prof> profs;
        std::string installDefault, section, line;
        while (std::getline(ini, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.empty() || line[0] == ';' || line[0] == '#') continue;
            if (line[0] == '[') {
                section = line;
                if (startsWith(line, "[Profile")) profs.push_back({});
                continue;
            }
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (startsWith(section, "[Install") && k == "Default" && installDefault.empty()) installDefault = v;   // the profile that install opens
            else if (startsWith(section, "[Profile") && !profs.empty()) {
                auto& p = profs.back();
                if (k == "Name") p.name = v;
                else if (k == "Path") p.path = v;
                else if (k == "IsRelative") p.relative = v == "1";
                else if (k == "Default") p.isDefault = v == "1";
            }
        }
        const Prof* pick = nullptr;
        for (auto& p : profs) {
            if (from.empty() ? p.path == installDefault : (lower(p.name) == lower(from) || U(P(p.path).filename()) == from)) { pick = &p; break; }
        }
        if (!pick && from.empty()) for (auto& p : profs) if (p.isDefault) { pick = &p; break; }
        if (!pick && from.empty() && !profs.empty()) pick = &profs.front();
        if (!pick) {
            std::string known;
            for (auto& p : profs) known += (known.empty() ? "" : ", ") + p.name;
            *error = "no Firefox profile '" + from + "' in " + U(root / "profiles.ini") + (known.empty() ? "" : " (found: " + known + ")");
            return false;
        }
        fs::path dir = pick->relative ? root / P(pick->path) : P(pick->path);
        *db = dir / "cookies.sqlite";
        *profile = pick->name.empty() ? pick->path : pick->name;
        if (!isFile(*db)) { *error = "Firefox profile '" + *profile + "' has no cookies yet (" + U(*db) + ")"; return false; }
        return true;
    }
    *error = "no Firefox profile found (looked in " + U(firefoxRoots().front()) + ") — is it installed? Or name its profile directory: --from-profile <path>, --import <browser>:<path>";
    return false;
}

// ---- Safari ----

bool readSafari(const std::string& from, double now, Report* r, std::string* error) {
    std::vector<fs::path> files;
    if (!from.empty()) files.push_back(isDir(P(from)) ? P(from) / "Cookies.binarycookies" : P(from));
    else files = {home() / "Library" / "Containers" / "com.apple.Safari" / "Data" / "Library" / "Cookies" / "Cookies.binarycookies",
                  home() / "Library" / "Cookies" / "Cookies.binarycookies"};
    for (auto& f : files) {
        errno = 0;
        std::ifstream in(f, std::ios::binary);
        if (!in) {
            if (errno == EPERM || errno == EACCES) {
                *error = "macOS does not let this process read " + U(f) +
                         " — give the terminal app (or whatever runs anoa) Full Disk Access in System Settings › Privacy & Security, then retry";
                return false;
            }
            continue;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        r->source = U(f);
        return parseBinaryCookies(ss.str(), now, r, error);
    }
#ifdef __APPLE__
    *error = "no Safari cookies at " + U(files.front());
#else
    *error = "Safari keeps its cookies on macOS only; point --from-profile at a copied Cookies.binarycookies to read one here";
#endif
    return false;
}

uint32_t be32(const std::string& b, size_t o) {
    return (uint32_t)(uint8_t)b[o] << 24 | (uint32_t)(uint8_t)b[o + 1] << 16 | (uint32_t)(uint8_t)b[o + 2] << 8 | (uint8_t)b[o + 3];
}
uint32_t le32(const std::string& b, size_t o) {
    return (uint32_t)(uint8_t)b[o] | (uint32_t)(uint8_t)b[o + 1] << 8 | (uint32_t)(uint8_t)b[o + 2] << 16 | (uint32_t)(uint8_t)b[o + 3] << 24;
}
double leDouble(const std::string& b, size_t o) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | (uint8_t)b[o + i];
    double d;
    memcpy(&d, &v, 8);
    return d;
}

}  // namespace

// ---- decoders ----

bool readChromeDb(const std::string& dbPath, const ChromeDecrypt& decrypt, double now, Report* r, std::string* error) {
    Db db;
    if (!db.open(dbPath, error)) return false;
    // Chrome 130+ (database version 24) prefixes each plaintext with SHA-256(host_key), binding it to its domain.
    long long version = 0;
    std::string ignored;
    db.each("SELECT value FROM meta WHERE key = 'version'", [&](auto& row) { version = num(row, {"value"}); }, &ignored);
    return db.each("SELECT * FROM cookies", [&](const std::map<std::string, std::string>& row) {
        Cookie c;
        c.domain = field(row, {"host_key"});
        c.name = field(row, {"name"});
        c.path = field(row, {"path"});
        if (c.path.empty()) c.path = "/";
        c.secure = num(row, {"is_secure", "secure"}) != 0;
        c.httpOnly = num(row, {"is_httponly", "httponly"}) != 0;
        c.sameSite = sameSiteOf(num(row, {"samesite"}, -1), c.secure);
        long long exp = num(row, {"expires_utc"});
        bool persistent = num(row, {"has_expires", "is_persistent"}, 1) != 0 && exp != 0;
        if (persistent) {
            c.expires = std::floor(exp / 1e6 - 11644473600.0);   // microseconds since 1601 -> seconds since 1970
            if (c.expires <= now) { r->expired++; return; }
        }
        std::string enc = field(row, {"encrypted_value"});
        if (enc.empty()) c.value = field(row, {"value"});
        else {
            std::string why;
            auto plain = decrypt(enc, &why);
            if (plain && version >= 24) {
                if (plain->size() >= 32) plain = plain->substr(32);
                else plain.reset(), why = "a value shorter than its domain hash";
            }
            if (plain && !isText(*plain)) plain.reset(), why = "decrypted to bytes that are not text (wrong key)";
            if (!plain) { r->undecryptable++; r->note(why); return; }
            c.value = *plain;
        }
        if (!isText(c.name) || !isText(c.value)) { r->undecryptable++; r->note("a name or value that is not text"); return; }
        r->cookies.push_back(std::move(c));
    }, error);
}

bool readFirefoxDb(const std::string& dbPath, double now, Report* r, std::string* error) {
    Db db;
    if (!db.open(dbPath, error)) return false;
    return db.each("SELECT * FROM moz_cookies", [&](const std::map<std::string, std::string>& row) {
        // Containers and partitioned (CHIPS) jars live beside the default one; anoa has only the default.
        if (!field(row, {"originAttributes"}).empty()) {
            r->otherJar++;
            return;
        }
        Cookie c;
        c.name = field(row, {"name"});
        c.value = field(row, {"value"});
        c.domain = field(row, {"host"});
        c.path = field(row, {"path"});
        if (c.path.empty()) c.path = "/";
        c.secure = num(row, {"isSecure"}) != 0;
        c.httpOnly = num(row, {"isHttpOnly"}) != 0;
        c.sameSite = sameSiteOf(num(row, {"sameSite"}, -1), c.secure);
        double exp = (double)num(row, {"expiry"});
        if (exp > 1e11) exp /= 1000;   // Firefox 136+ stores milliseconds; 1e11 s is the year 5138
        if (exp > 0) {
            c.expires = std::floor(exp);
            if (c.expires <= now) { r->expired++; return; }
        }
        if (!isText(c.name) || !isText(c.value)) { r->undecryptable++; r->note("a name or value that is not text"); return; }
        r->cookies.push_back(std::move(c));
    }, error);
}

// Cookies.binarycookies: "cook", page count and page sizes (big-endian), then pages of little-endian cookie records.
bool parseBinaryCookies(const std::string& b, double now, Report* r, std::string* error) {
    if (b.size() < 8 || b.compare(0, 4, "cook") != 0) { *error = "not a Cookies.binarycookies file"; return false; }
    uint32_t pages = be32(b, 4);
    if (pages > 100000 || 8 + 4ull * pages > b.size()) { *error = "a truncated Cookies.binarycookies file"; return false; }
    size_t at = 8 + 4ull * pages;
    for (uint32_t p = 0; p < pages; p++) {
        uint32_t size = be32(b, 8 + 4ull * p);
        if (at + size > b.size() || size < 8) { *error = "a truncated Cookies.binarycookies page"; return false; }
        std::string page = b.substr(at, size);
        at += size;
        if (be32(page, 0) != 0x00000100) { *error = "a Cookies.binarycookies page without its header"; return false; }
        uint32_t count = le32(page, 4);
        if (8 + 4ull * count > page.size()) { *error = "a truncated Cookies.binarycookies page"; return false; }
        for (uint32_t i = 0; i < count; i++) {
            uint32_t off = le32(page, 8 + 4ull * i);
            if (off + 56ull > page.size()) { *error = "a cookie record past its page"; return false; }
            uint32_t len = le32(page, off);
            if (len < 56 || off + (uint64_t)len > page.size()) { *error = "a cookie record past its page"; return false; }
            std::string rec = page.substr(off, len);
            auto str = [&](size_t fieldAt) -> std::string {
                uint32_t o = le32(rec, fieldAt);
                if (o >= rec.size()) return "";
                size_t end = rec.find('\0', o);
                return rec.substr(o, (end == std::string::npos ? rec.size() : end) - o);
            };
            uint32_t flags = le32(rec, 8);
            Cookie c;
            c.domain = str(16);
            c.name = str(20);
            c.path = str(24);
            c.value = str(28);
            if (c.path.empty()) c.path = "/";
            c.secure = flags & 1;
            c.httpOnly = flags & 4;
            double exp = leDouble(rec, 40);   // seconds since 2001-01-01 (Mac absolute time)
            if (exp > 0) {
                c.expires = std::floor(exp + 978307200.0);
                if (c.expires <= now) { r->expired++; continue; }
            }
            if (!isText(c.name) || !isText(c.value)) { r->undecryptable++; r->note("a name or value that is not text"); continue; }
            r->cookies.push_back(std::move(c));
        }
    }
    return true;
}

// ---- the entry points ----

bool importCookies(const std::string& browserIn, const std::string& from, const std::string& domain, Report* r, std::string* error) {
    std::string b = lower(browserIn);
    if (b == "google-chrome") b = "chrome";
    if (b == "msedge" || b == "microsoft-edge") b = "edge";
    r->browser = b;
    double now = (double)time(nullptr);
    if (b == "firefox") {
        fs::path db;
        if (!findFirefox(from, &db, &r->profile, error)) return false;
        r->source = U(db);
        TempCopy t;
        if (!copyDb(db, b, &t, error) || !readFirefoxDb(U(t.db), now, r, error)) return false;
    } else if (b == "chrome" || b == "chromium" || b == "edge" || b == "brave") {
        fs::path db, userData;
        if (!findChrome(b, from, &db, &userData, &r->profile, error)) return false;
        r->source = U(db);
        TempCopy t;
        if (!copyDb(db, b, &t, error) || !readChromeDb(U(t.db), chromeDecryptFor(b, U(userData)), now, r, error)) return false;
    } else if (b == "safari") {
        r->profile = "default";
        if (!readSafari(from, now, r, error)) return false;
    } else {
        *error = "unknown browser '" + browserIn + "' — one of chrome, chromium, edge, brave, firefox, safari";
        return false;
    }
    if (!domain.empty()) {
        std::string want = lower(domain);
        if (startsWith(want, ".")) want.erase(0, 1);
        auto keep = [&](const Cookie& c) {
            std::string d = lower(c.domain);
            if (startsWith(d, ".")) d.erase(0, 1);
            return d == want || (d.size() > want.size() && d.compare(d.size() - want.size() - 1, std::string::npos, "." + want) == 0);
        };
        size_t before = r->cookies.size();
        r->cookies.erase(std::remove_if(r->cookies.begin(), r->cookies.end(), [&](const Cookie& c) { return !keep(c); }), r->cookies.end());
        r->filtered = (int)(before - r->cookies.size());
    }
    return true;
}

bool importSpec(const std::string& spec, Report* r, std::string* error) {
    auto colon = spec.find(':');
    return importCookies(spec.substr(0, colon), colon == std::string::npos ? "" : spec.substr(colon + 1), "", r, error);
}

std::string summary(const Report& r) {
    std::ostringstream o;
    int imported = (int)r.cookies.size() - r.rejected;
    o << "imported " << imported << " cookie" << (imported == 1 ? "" : "s") << " from " << displayName(r.browser) << " (" << r.profile
      << ")\n  from " << r.source << "\n";
    auto line = [&](int n, const std::string& what) { if (n) o << "skipped " << n << " " << what << "\n"; };
    line(r.expired, "expired");
    std::string why;
    for (auto& n : r.notes) why += (why.empty() ? ": " : "; ") + n;
    line(r.undecryptable, "undecryptable" + why);
    line(r.otherJar, "in Firefox containers or partitioned jars (anoa has one jar)");
    line(r.filtered, "for other domains");
    line(r.rejected, "refused by the browser");
    return o.str();
}

json toJson(const Report& r) {
    return {{"browser", r.browser}, {"profile", r.profile}, {"source", r.source}, {"imported", (int)r.cookies.size() - r.rejected},
            {"skipped", {{"expired", r.expired}, {"undecryptable", r.undecryptable}, {"otherJar", r.otherJar}, {"otherDomain", r.filtered},
                         {"rejected", r.rejected}}},
            {"reasons", r.notes}};
}

json toCdp(const Cookie& c) {
    json o = {{"name", c.name}, {"value", c.value}, {"domain", c.domain}, {"path", c.path}, {"secure", c.secure}, {"httpOnly", c.httpOnly}};
    if (c.expires > 0) o["expires"] = c.expires;
    if (!c.sameSite.empty()) o["sameSite"] = c.sameSite;
    return o;
}

}  // namespace cookieimport
