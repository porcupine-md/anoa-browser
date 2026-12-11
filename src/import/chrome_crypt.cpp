// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Chrome's encrypted_value, per OS:
//   Linux    "v10": AES-128-CBC, key = PBKDF2-SHA1("peanuts", "saltysalt", 1); "v11": same with the password Chrome keeps
//            in the Secret Service (asked through secret-tool, so there is no libsecret link dependency).
//   macOS    "v10": AES-128-CBC, key = PBKDF2-SHA1(Keychain "<Browser> Safe Storage", "saltysalt", 1003).
//   Windows  "v10": AES-256-GCM under a DPAPI-wrapped key in Local State. "v20" (app-bound, Chrome 127+) is readable
//            only by Chrome itself, so it is refused with that reason.

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>

#include "cookies_import.hpp"
#include "crypto.hpp"

#if defined(__APPLE__)
#include <CommonCrypto/CommonCrypto.h>
#elif defined(_WIN32)
#include <windows.h>
#include <wincrypt.h>
#include <dpapi.h>
#include <bcrypt.h>
#endif

namespace cookieimport {

namespace {

#ifndef _WIN32
/// First line a command prints, or nothing. Only fixed strings from the tables below reach the shell.
std::optional<std::string> commandOutput(const std::string& cmd) {
    FILE* p = popen((cmd + " 2>/dev/null").c_str(), "r");
    if (!p) return std::nullopt;
    std::string out;
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
    int rc = pclose(p);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    if (rc != 0 || out.empty()) return std::nullopt;
    return out;
}
#endif

std::string prefixOf(const std::string& enc) {
    std::string p = enc.substr(0, 3);
    for (char& c : p) if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e) c = '?';
    return p;
}

}  // namespace

ChromeDecrypt linuxChromeDecrypt(std::function<std::optional<std::string>()> keyringPassword) {
    struct State { bool asked = false; std::string v11Key; };
    auto st = std::make_shared<State>();
    const std::string iv(16, ' '), peanuts = crypto::pbkdf2Sha1("peanuts", "saltysalt", 1, 16),
                      empty = crypto::pbkdf2Sha1("", "saltysalt", 1, 16);
    return [=](const std::string& enc, std::string* why) -> std::optional<std::string> {
        std::string prefix = prefixOf(enc), body = enc.substr(std::min<size_t>(3, enc.size()));
        std::vector<std::string> keys;
        if (prefix == "v10") keys = {peanuts, empty};
        else if (prefix == "v11") {
            if (!st->asked) {
                st->asked = true;
                if (auto pw = keyringPassword()) st->v11Key = crypto::pbkdf2Sha1(*pw, "saltysalt", 1, 16);
            }
            if (!st->v11Key.empty()) keys.push_back(st->v11Key);
            keys.push_back(empty);   // what Chrome uses when the keyring answered with nothing
        } else {
            if (why) *why = "unknown encryption '" + prefix + "'";
            return std::nullopt;
        }
        for (auto& k : keys) if (auto p = crypto::aes128CbcDecrypt(k, iv, body)) return p;
        if (why)
            *why = prefix == "v11" && st->v11Key.empty()
                       ? "v11 values are keyed by the password in the Secret Service (GNOME Keyring), and none was found — "
                         "unlock the keyring, or check `secret-tool lookup application chrome` (KWallet is not supported)"
                       : "the " + prefix + " key did not fit";
        return std::nullopt;
    };
}

#if defined(__APPLE__)

ChromeDecrypt chromeDecryptFor(const std::string& browser, const std::string&) {
    std::string service = browser == "chromium" ? "Chromium Safe Storage" : browser == "edge" ? "Microsoft Edge Safe Storage"
                          : browser == "brave"  ? "Brave Safe Storage"
                                                : "Chrome Safe Storage";
    struct State { bool asked = false; std::string key; };
    auto st = std::make_shared<State>();
    return [=](const std::string& enc, std::string* why) -> std::optional<std::string> {
        if (prefixOf(enc) != "v10") { if (why) *why = "unknown encryption '" + prefixOf(enc) + "'"; return std::nullopt; }
        if (!st->asked) {
            st->asked = true;   // macOS shows one Keychain prompt here
            if (auto pw = commandOutput("security find-generic-password -w -s '" + service + "'")) {
                st->key.resize(16);
                CCKeyDerivationPBKDF(kCCPBKDF2, pw->data(), pw->size(), (const uint8_t*)"saltysalt", 9, kCCPRFHmacAlgSHA1, 1003,
                                     (uint8_t*)st->key.data(), 16);
            }
        }
        if (st->key.empty()) {
            if (why) *why = "the Keychain did not give out \"" + service + "\" (denied, or no such item)";
            return std::nullopt;
        }
        std::string body = enc.substr(3), out(body.size() + 16, '\0'), iv(16, ' ');
        size_t moved = 0;
        if (CCCrypt(kCCDecrypt, kCCAlgorithmAES, kCCOptionPKCS7Padding, st->key.data(), 16, iv.data(), body.data(), body.size(),
                    out.data(), out.size(), &moved) != kCCSuccess) {
            if (why) *why = "the Keychain key did not fit";
            return std::nullopt;
        }
        out.resize(moved);
        return out;
    };
}

#elif defined(_WIN32)

namespace {
std::optional<std::string> dpapi(const std::string& in) {
    DATA_BLOB src{(DWORD)in.size(), (BYTE*)in.data()}, dst{};
    if (!CryptUnprotectData(&src, nullptr, nullptr, nullptr, nullptr, 0, &dst)) return std::nullopt;
    std::string out((const char*)dst.pbData, dst.cbData);
    LocalFree(dst.pbData);
    return out;
}

std::optional<std::string> aes256Gcm(const std::string& key, const std::string& nonce, const std::string& ct, const std::string& tag) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE k = nullptr;
    std::optional<std::string> result;
    if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0)) &&
        BCRYPT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof(BCRYPT_CHAIN_MODE_GCM), 0)) &&
        BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(alg, &k, nullptr, 0, (PUCHAR)key.data(), (ULONG)key.size(), 0))) {
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = (PUCHAR)nonce.data();
        info.cbNonce = (ULONG)nonce.size();
        info.pbTag = (PUCHAR)tag.data();
        info.cbTag = (ULONG)tag.size();
        std::string out(ct.size(), '\0');
        ULONG got = 0;
        if (BCRYPT_SUCCESS(BCryptDecrypt(k, (PUCHAR)ct.data(), (ULONG)ct.size(), &info, nullptr, 0, (PUCHAR)out.data(), (ULONG)out.size(), &got, 0))) {
            out.resize(got);
            result = out;
        }
    }
    if (k) BCryptDestroyKey(k);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return result;
}
}  // namespace

ChromeDecrypt chromeDecryptFor(const std::string&, const std::string& userDataDir) {
    std::string key;
    std::ifstream f(std::filesystem::path(std::u8string(userDataDir.begin(), userDataDir.end())) / "Local State", std::ios::binary);
    if (f) {
        std::stringstream ss;
        ss << f.rdbuf();
        json st = json::parse(ss.str(), nullptr, false);
        if (st.is_object() && st.contains("os_crypt") && st["os_crypt"].is_object()) {
            std::string wrapped = unbase64(st["os_crypt"].value("encrypted_key", ""));
            if (wrapped.rfind("DPAPI", 0) == 0)
                if (auto k = dpapi(wrapped.substr(5))) key = *k;
        }
    }
    return [key](const std::string& enc, std::string* why) -> std::optional<std::string> {
        std::string prefix = prefixOf(enc);
        if (prefix == "v20") {
            if (why) *why = "app-bound encryption (v20): since Chrome 127, Windows Chrome-family browsers let only themselves read their "
                            "cookies — import from Firefox instead";
            return std::nullopt;
        }
        if (prefix == "v10" || prefix == "v11") {
            if (key.size() != 32) { if (why) *why = "no usable key in Local State"; return std::nullopt; }
            if (enc.size() < 3 + 12 + 16) { if (why) *why = "a value too short to be AES-GCM"; return std::nullopt; }
            auto out = aes256Gcm(key, enc.substr(3, 12), enc.substr(15, enc.size() - 15 - 16), enc.substr(enc.size() - 16));
            if (!out && why) *why = "the Local State key did not fit";
            return out;
        }
        auto out = dpapi(enc);   // before Chrome 80: the whole value under DPAPI
        if (!out && why) *why = "DPAPI refused the value";
        return out;
    };
}

#else

ChromeDecrypt chromeDecryptFor(const std::string& browser, const std::string&) {
    // The Secret Service "application" attribute each browser stores its password under.
    std::vector<std::string> apps = browser == "chromium" ? std::vector<std::string>{"chromium"}
                                    : browser == "edge"   ? std::vector<std::string>{"microsoft-edge", "Microsoft Edge"}
                                    : browser == "brave"  ? std::vector<std::string>{"brave", "Brave"}
                                                          : std::vector<std::string>{"chrome"};
    return linuxChromeDecrypt([apps]() -> std::optional<std::string> {
        for (auto& a : apps)
            if (auto pw = commandOutput("secret-tool lookup application '" + a + "'")) return pw;
        return std::nullopt;
    });
}

#endif

}  // namespace cookieimport
