// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
#pragma once

#include <chrono>
#include <cstdio>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "../third_party/json.hpp"

using json = nlohmann::json;

inline const char* kAppVersion = "0.1.0";
inline const char* kProduct = "AnoaEngine";

struct Result {
    bool ok = true;
    json value = json::object();
    std::string error;
    int code = -32000;
    static Result Ok(json v = json::object()) { return {true, std::move(v), "", 0}; }
    static Result Err(std::string m, int code = -32000) { return {false, json(), std::move(m), code}; }
};
using Done = std::function<void(Result)>;

inline std::string newId() {
    static std::mt19937_64 rng{std::random_device{}()};
    static const char* hex = "0123456789ABCDEF";
    std::string s(32, '0');
    for (auto& c : s) c = hex[rng() & 15];
    return s;
}

/// Monotonic seconds (CDP "timestamp").
inline double mono() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
inline double wallSec() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}
inline double wallMs() { return wallSec() * 1000; }

inline std::string base64(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    o.reserve((in.size() + 2) / 3 * 4);
    for (size_t i = 0; i < in.size(); i += 3) {
        unsigned v = (unsigned char)in[i] << 16 | (i + 1 < in.size() ? (unsigned char)in[i + 1] << 8 : 0) | (i + 2 < in.size() ? (unsigned char)in[i + 2] : 0);
        o += t[v >> 18 & 63];
        o += t[v >> 12 & 63];
        o += i + 1 < in.size() ? t[v >> 6 & 63] : '=';
        o += i + 2 < in.size() ? t[v & 63] : '=';
    }
    return o;
}

inline std::string unbase64(const std::string& in) {
    std::string o;
    int val = 0, bits = -8;
    for (unsigned char c : in) {
        int d;
        if (c >= 'A' && c <= 'Z') d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '+') d = 62;
        else if (c == '/') d = 63;
        else continue;
        val = (val << 6) | d;
        bits += 6;
        if (bits >= 0) { o += (char)((val >> bits) & 0xff); bits -= 8; }
    }
    return o;
}

inline std::string jsString(const std::string& s) { return json(s).dump(); }

inline bool startsWith(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }

inline std::string urlEncode(const std::string& s) {
    std::string o;
    char buf[4];
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += c;
        else { snprintf(buf, sizeof buf, "%%%02X", c); o += buf; }
    }
    return o;
}

/// Address-bar style input → URL.
inline std::string normalizeURL(std::string s) {
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    while (!s.empty() && isspace((unsigned char)s.front())) s.erase(0, 1);
    if (s.empty()) return "";
    if (s.find("://") != std::string::npos || startsWith(s, "about:") || startsWith(s, "data:") || startsWith(s, "file:")) return s;
    if (s.find(' ') == std::string::npos && (s.find('.') != std::string::npos || startsWith(s, "localhost"))) return "https://" + s;
    return "https://duckduckgo.com/?q=" + urlEncode(s);
}

extern bool gDebug;
#define DLOG(...) do { if (gDebug) fprintf(stderr, __VA_ARGS__); } while (0)
