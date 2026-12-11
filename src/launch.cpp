// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Launch options and anoa v1's --config loader (same keys; the command line wins over the file).

#include "launch.hpp"

#include <fstream>
#include <set>
#include <sstream>

#include "browser.hpp"

LaunchOptions gLaunch;

namespace {

int refuse(const std::string& m) {
    fprintf(stderr, "anoa: %s\n", m.c_str());
    return 2;
}

std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

bool positive(const std::string& s, int& out) {
    char* e = nullptr;
    long v = strtol(s.c_str(), &e, 10);
    if (s.empty() || *e || v < 1 || v > 100000) return false;
    out = (int)v;
    return true;
}

const char* kNoExtensions = "--extension: anoa v2 runs on the system's WebKit (or WebView2), which has no browser extensions";

bool parseProxy(std::string raw, ProxyUrl& p, std::string& normalized) {
    raw = trim(raw);
    if (raw.find("://") == std::string::npos) raw = "http://" + raw;   // v1: a bare host:port is an HTTP proxy
    size_t s = raw.find("://");
    p.scheme = lower(raw.substr(0, s));
    std::string rest = raw.substr(s + 3), userinfo;
    rest = rest.substr(0, rest.find('/'));
    if (auto at = rest.rfind('@'); at != std::string::npos) {
        userinfo = rest.substr(0, at);
        rest = rest.substr(at + 1);
        auto c = userinfo.find(':');
        p.user = pctDecode(userinfo.substr(0, c));
        p.pass = c == std::string::npos ? "" : pctDecode(userinfo.substr(c + 1));
    }
    std::string port;
    if (startsWith(rest, "[")) {
        auto close = rest.find(']');
        if (close == std::string::npos) return false;
        p.host = rest.substr(1, close - 1);
        if (rest.size() > close + 1) { if (rest[close + 1] != ':') return false; port = rest.substr(close + 2); }
    } else {
        auto c = rest.rfind(':');
        p.host = rest.substr(0, c);
        if (c != std::string::npos) port = rest.substr(c + 1);
    }
    if (p.host.empty()) return false;
    if (port.empty()) p.port = p.scheme == "http" ? 80 : p.scheme == "https" ? 443 : 1080;
    else if (!positive(port, p.port) || p.port > 65535) return false;
    std::string host = p.host.find(':') != std::string::npos ? "[" + p.host + "]" : p.host;
    normalized = p.scheme + "://" + (userinfo.empty() ? "" : userinfo + "@") + host + ":" + std::to_string(p.port);
    return true;
}

/// v1's file: JSON when it ends in .json, otherwise INI (QSettings: keys at the top or under [General]).
int loadConfig(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return refuse("--config: cannot read " + path);
    std::stringstream ss;
    ss << f.rdbuf();
    std::vector<std::pair<std::string, json>> entries;
    std::string ext = lower(path.size() >= 5 ? path.substr(path.size() - 5) : "");
    if (ext == ".json") {
        json j = json::parse(ss.str(), nullptr, false);
        if (!j.is_object()) return refuse("--config: " + path + " is not a JSON object");
        for (auto& [k, v] : j.items()) entries.push_back({k, v});
    } else {
        std::string line, section;
        while (std::getline(ss, line)) {
            line = trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#') continue;
            if (line[0] == '[') { section = lower(line.substr(1, line.find(']') - 1)); continue; }
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            entries.push_back({section.empty() || section == "general" ? k : section + "/" + k, v});
        }
    }
    auto str = [](const json& v) { return v.is_string() ? v.get<std::string>() : v.dump(); };
    auto boolean = [&](const json& v) {
        if (v.is_boolean()) return v.get<bool>();
        auto s = lower(str(v));
        return s == "true" || s == "1" || s == "yes" || s == "on";
    };
    auto list = [&](const json& v) {
        std::vector<std::string> out;
        if (v.is_array()) { for (auto& e : v) if (!str(e).empty()) out.push_back(str(e)); return out; }
        std::stringstream in(str(v));
        for (std::string e; std::getline(in, e, ',');) if (!trim(e).empty()) out.push_back(trim(e));
        return out;
    };
    for (auto& [k, v] : entries) {
        std::string s = str(v);
        int n = 0;
        if (k == "port") {
            if (!positive(s, n) || n > 65535) return refuse("--config: port must be 1-65535, got " + s);
            if (gBrowser.port < 0) gBrowser.port = n;
        } else if (k == "width" || k == "height") {
            if (!positive(s, n)) return refuse("--config: " + k + " must be a positive integer, got " + s);
            if (k == "width" && !gLaunch.widthGiven) gLaunch.width = n;
            if (k == "height" && !gLaunch.heightGiven) gLaunch.height = n;
        } else if (k == "headless") { if (boolean(v)) gBrowser.headless = true; }
        else if (k == "ephemeral") { if (boolean(v)) gLaunch.ephemeral = true; }
        else if (k == "noSandbox") { if (boolean(v)) fprintf(stderr, "anoa: noSandbox has no effect in anoa v2 (no Chromium sandbox to turn off); ignored\n"); }
        else if (k == "profileDir") { if (gLaunch.dataDir.empty()) gLaunch.dataDir = s; }
        else if (k == "profileName") { if (gLaunch.profile.empty()) gLaunch.profile = s; }
        else if (k == "authToken") { if (gBrowser.authToken.empty()) gBrowser.authToken = s; }
        else if (k == "downloadDir") { if (gBrowser.downloadDir.empty()) gBrowser.downloadDir = s; }
        else if (k == "proxy") { if (gLaunch.proxy.empty()) gLaunch.proxy = s; }
        else if (k == "proxyBypass") { if (gLaunch.proxyBypass.empty()) gLaunch.proxyBypass = s; }
        else if (k == "extensionPaths") { if (!list(v).empty()) return refuse(kNoExtensions); }
        else fprintf(stderr, "anoa: --config: ignoring unknown key '%s'\n", k.c_str());
    }
    return 0;
}

}  // namespace

bool validProfileName(const std::string& name) {
    if (name.empty() || name.size() > 64 || name[0] == '.') return false;
    for (char c : name)
        if (!isalnum((unsigned char)c) && c != '-' && c != '_' && c != '.') return false;
    return true;
}

std::vector<std::string> proxyBypassHosts() {
    std::vector<std::string> out;
    std::stringstream in(gLaunch.proxyBypass);
    for (std::string e; std::getline(in, e, ',');) if (!trim(e).empty()) out.push_back(trim(e));
    return out;
}

int launchFlag(const std::vector<std::string>& args, size_t& i) {
    static const std::set<std::string> valued = {"--config", "--profile", "--profile-dir", "--user-data-dir", "--proxy", "--proxy-bypass",
                                                 "--width", "--height", "--max-renderers", "--extension", "--download-dir", "--embed-origin"};
    static const std::set<std::string> bare = {"--ephemeral", "--no-sandbox"};
    std::string a = args[i], v;
    bool eq = false;
    if (startsWith(a, "--") && a.find('=') != std::string::npos) { v = a.substr(a.find('=') + 1); a = a.substr(0, a.find('=')); eq = true; }
    if (!valued.count(a) && !bare.count(a)) return 0;
    if (valued.count(a) && !eq) {
        if (i + 1 >= args.size()) { refuse(a + " needs a value"); return -1; }
        v = args[++i];
    }
    gLaunch.args.push_back(bare.count(a) ? a : a + "=" + v);
    if (a == "--config") gLaunch.config = v;
    else if (a == "--profile") gLaunch.profile = v;
    else if (a == "--profile-dir" || a == "--user-data-dir") gLaunch.dataDir = v;
    else if (a == "--ephemeral") gLaunch.ephemeral = true;
    else if (a == "--proxy") gLaunch.proxy = v;
    else if (a == "--proxy-bypass") gLaunch.proxyBypass = v;
    else if (a == "--download-dir") gBrowser.downloadDir = v;
    else if (a == "--embed-origin") gBrowser.allowOrigins.insert(v);
    else if (a == "--width" || a == "--height") {
        int n = 0;
        if (!positive(v, n)) { refuse(a + " must be a positive integer, got '" + v + "'"); return -1; }
        (a == "--width" ? gLaunch.width : gLaunch.height) = n;
        (a == "--width" ? gLaunch.widthGiven : gLaunch.heightGiven) = true;
    } else if (a == "--no-sandbox") fprintf(stderr, "anoa: --no-sandbox has no effect in anoa v2 (no Chromium sandbox to turn off); ignored\n");
    else if (a == "--max-renderers") fprintf(stderr, "anoa: --max-renderers has no effect in anoa v2 (the engine manages its own processes); ignored\n");
    else if (a == "--extension") { refuse(kNoExtensions); return -1; }
    return 1;
}

int launchFinish() {
    if (!gLaunch.config.empty())
        if (int rc = loadConfig(gLaunch.config)) return rc;
    if (gLaunch.ephemeral && !gLaunch.profile.empty()) return refuse("--ephemeral and --profile cannot be combined");
    if (!gLaunch.profile.empty() && !validProfileName(gLaunch.profile))
        return refuse("--profile takes a name of letters, digits, '-', '_' and '.' (got '" + gLaunch.profile + "')");
    if (!gLaunch.proxy.empty()) {
        std::string given = gLaunch.proxy;
        ProxyUrl& p = gLaunch.proxyUrl;
        if (!parseProxy(given, p, gLaunch.proxy)) return refuse("--proxy takes [scheme://][user:pass@]host[:port], got '" + given + "'");
#ifdef __APPLE__
        if (p.scheme != "http" && p.scheme != "https" && p.scheme != "socks5")
            return refuse("--proxy: WKWebView supports http://, https:// and socks5:// proxies, not " + p.scheme + "://");
#else
        if (p.scheme != "http" && p.scheme != "https" && p.scheme != "socks5" && p.scheme != "socks4")
            return refuse("--proxy supports http://, https://, socks5:// and socks4:// proxies, not " + p.scheme + "://");
#endif
#ifdef _WIN32
        if (!p.user.empty()) return refuse("--proxy: WebView2 takes no proxy credentials on its command line; use a proxy that needs none");
#endif
    } else if (!gLaunch.proxyBypass.empty()) fprintf(stderr, "anoa: --proxy-bypass without --proxy has no effect\n");
    return 0;
}

void* launchStore() {
    gBrowser.defaultCtx->persistent = !gLaunch.ephemeral;
    return platform::createStore(!gLaunch.ephemeral, gLaunch.profile.empty() ? "" : "profile:" + gLaunch.profile);
}
