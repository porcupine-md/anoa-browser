// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Reads the cookies of a browser the user already has (Chrome, Chromium, Edge, Brave, Firefox, Safari) so anoa can
// carry their sessions: `anoa cookies import <browser>` and `anoa --import <browser>`. Only reading happens here;
// the caller sets the cookies through its own path (CDP Network.setCookies, or the platform store at launch).
//
// ANOA_IMPORT_ROOT (tests only) stands in for the home directory when looking for profiles, so a test can point
// the importer at a fake profile tree without touching the user's.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "../common.hpp"

namespace cookieimport {

struct Cookie {
    std::string name, value, domain, path = "/";
    double expires = -1;   // seconds since the Unix epoch; -1 = session
    bool secure = false, httpOnly = false;
    std::string sameSite;  // "", "Lax", "Strict", "None"
};

struct Report {
    std::string browser, profile, source;   // what was read, for the summary
    std::vector<Cookie> cookies;
    int expired = 0, undecryptable = 0, otherJar = 0, filtered = 0, rejected = 0;
    std::vector<std::string> notes;         // why cookies were skipped, each reason once
    void note(const std::string& why);
};

/// `browser`: chrome, chromium, edge, brave, firefox or safari. `fromProfile`: a profile name, or a path to a
/// profile directory (or the cookie file itself); empty = the browser's default. `domain`: keep only cookies for
/// this domain or its subdomains. False with `error` set when nothing could be read at all.
bool importCookies(const std::string& browser, const std::string& fromProfile, const std::string& domain, Report* r,
                   std::string* error);

/// `<browser>[:<profile>]`, as `--import` takes it.
bool importSpec(const std::string& spec, Report* r, std::string* error);

std::string summary(const Report& r);   // "imported 12 cookies from …" plus a line per kind of skip
json toJson(const Report& r);
json toCdp(const Cookie& c);            // a Network.setCookies entry

// ---- decoders, exposed for the unit tests ----

/// Decrypts one Chrome encrypted_value; nothing (and `why`) when it cannot.
using ChromeDecrypt = std::function<std::optional<std::string>(const std::string& enc, std::string* why)>;
/// The Linux scheme: v10 under "peanuts", v11 under `keyringPassword()` (asked once, only if a v11 value shows up).
ChromeDecrypt linuxChromeDecrypt(std::function<std::optional<std::string>()> keyringPassword);
ChromeDecrypt chromeDecryptFor(const std::string& browser, const std::string& userDataDir);

bool readChromeDb(const std::string& dbPath, const ChromeDecrypt& decrypt, double now, Report* r, std::string* error);
bool readFirefoxDb(const std::string& dbPath, double now, Report* r, std::string* error);
bool parseBinaryCookies(const std::string& bytes, double now, Report* r, std::string* error);

}  // namespace cookieimport
