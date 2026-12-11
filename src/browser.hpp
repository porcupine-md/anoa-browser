// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Platform-independent browser model + CDP state. Everything here runs on the UI thread.
#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <set>

#include "common.hpp"
#include "net.hpp"

struct Cookie {
    std::string name, value, domain, path = "/";
    double expires = -1;   // seconds since epoch, -1 = session
    bool httpOnly = false, secure = false;
    std::string sameSite;  // "", "Lax", "Strict", "None"
    std::string url;       // only used when setting
};

struct HistoryItem { std::string url, title; };

struct Download {
    std::string guid = newId(), url, path, suggested, frameId;
    std::string state = "in_progress";   // in_progress | completed | cancelled | interrupted
    double received = 0, total = 0;
    void* handle = nullptr;   // platform download object (weak)
};

struct ViewRect { double x = 0, y = 0, w = 0, h = 0; };

struct BrowserContext {
    std::string id = newId();
    void* store = nullptr;   // platform data store
    bool persistent = true;
    bool ownedByTab = false;   // --isolated: destroyed with its tab
};

class Tab {
public:
    // ---- identity / CDP state (core) ----
    std::string id = newId();
    std::string tabId, tabName;   // anoa tab registry: t1, t2, … and an optional alias
    BrowserContext* ctx = nullptr;
    std::string openerId;
    std::vector<std::string> worldNames{""};   // 0 = page world
    std::vector<int> ctxIds{0};
    struct Script { std::string id, source; int world; };
    std::vector<Script> scripts;
    struct Binding { std::string name; int world; };
    std::vector<Binding> bindings;

    std::string loaderId = newId();
    bool dclFired = false, responded = false;
    int docStatus = 0;   // HTTP status of the current document (0 = unknown)
    // Page.navigate bookkeeping: the reply belongs to the first load that *starts* after the call.
    bool awaitingStart = false, ownsLoad = false;
    std::string pendingLoaderId;
    std::function<void(std::optional<std::string>)> navReply;
    std::function<void(bool, std::string)> dialogReply;
    int waiters = 0;
    std::string startURL;
    double dsf = 0;   // emulated device scale factor (0 = native)
    bool background = false;   // opened without becoming the active tab
    json emulation = json::object();       // page-side emulation state (offline, geo, scheme)
    json extraHeaders = json::object();    // Network.setExtraHTTPHeaders, applied to navigations
    std::vector<std::function<void()>> whenAnnounced;   // run once the tab is handed to CDP clients

    // ---- handoff: the agent asks a person to do something in this tab (log in, solve a challenge) ----
    struct Handoff { int id = 0; std::string message; bool active = false, done = false; } handoff;

    // ---- screencast (Page.startScreencast), one capture loop per tab ----
    struct Cast {
        std::string format = "jpeg";
        int quality = 80, maxWidth = 0, maxHeight = 0;
        int inFlight = 0;           // frames sent and not acked yet; up to two, so a capture overlaps the round trip
        size_t lastHash = 0;        // what this client was sent last; an identical frame is not sent again
    };
    std::map<std::string, Cast> casts;   // by Browser::sessionKey
    bool castBusy = false, castHeld = false;   // castHeld: this tab holds platform::busy
    int castFrame = 0, castIdle = 0, castGen = 0;
    void castStart(const std::string& sid, const Cast& c);
    void castStop(const std::string& sid);
    void castAck(const std::string& sid);
    /// Something on the page changed (input, a mutation, a scroll, a load): capture soon.
    void castWake();

    virtual ~Tab() = default;

    // ---- platform operations ----
    virtual void load(const std::string& url, const std::string& referrer) = 0;
    virtual void reload(bool ignoreCache) = 0;
    virtual void stop() = 0;
    virtual std::vector<HistoryItem> history(int& current) = 0;
    virtual void goToHistory(int index) = 0;
    /// Run an async JS function body with one string argument `__wkPj` in content world `world`.
    /// cb(ok, result-or-error, isJSException)
    virtual void callJS(int world, const std::string& body, const std::string& arg,
                        std::function<void(bool, std::string, bool)> cb) = 0;
    virtual void evalJS(int world, const std::string& src) = 0;
    /// Re-install user scripts (base hooks + bindings + scripts) into the content manager.
    virtual void applyScripts() = 0;
    virtual void registerWorld(const std::string& name) = 0;
    /// Snapshot of a viewport rect (CSS px). cb(ok, base64-or-error)
    virtual void screenshot(ViewRect r, double scale, const std::string& fmt, int quality, std::function<void(bool, std::string)> cb) = 0;
    virtual void pdf(std::function<void(bool, std::string /*bytes or error*/)> cb) = 0;
    virtual void mouse(const std::string& type, double x, double y, const std::string& button, int buttons, int clicks, int mods) = 0;
    virtual void key(const std::string& type, const std::string& key, const std::string& code, const std::string& text,
                     const std::string& unmodified, int mods, bool repeat) = 0;
    /// A navigation is in flight (from its provisional start to its end) — known here before the page knows.
    virtual bool loading() { return false; }
    /// A native wheel event at (x, y). False when the platform has none, and the caller scrolls instead.
    virtual bool wheel(double x, double y, double dx, double dy) { return false; }
    /// One screencast frame of the viewport at `scale` (CSS px × scale). Default: the screenshot path.
    virtual void castCapture(const std::string& fmt, int quality, double scale, std::function<void(bool, std::string)> cb) {
        screenshot(ViewRect{}, scale, fmt, quality, std::move(cb));
    }
    /// Callback once the page has processed previously sent input.
    virtual void flushInput(std::function<void()> cb) = 0;
    virtual void setViewport(double w, double h) = 0;
    virtual double backingScale() = 0;
    virtual void setUserAgent(const std::string& ua) = 0;
    virtual void setMedia(const std::string& media) = 0;
    virtual void setColorScheme(const std::string& scheme) = 0;
    /// True when setColorScheme changes CSS natively; otherwise matchMedia is shimmed in the page.
    virtual bool nativeColorScheme() { return false; }
    virtual void setJSEnabled(bool on) = 0;
    virtual void close() = 0;
    virtual void focus() = 0;
    virtual json bounds() = 0;
    virtual void setBounds(const json& b) = 0;
    virtual long windowId() = 0;
    virtual std::string url() = 0;
    virtual std::string title() = 0;

    // ---- core (tab.cpp) ----
    std::string urlString() { auto u = url(); return u.empty() ? "about:blank" : u; }
    std::string origin();
    json targetInfo();
    json listJSON(const std::string& host);
    json frameInfo();
    json ctxDesc(size_t i);
    int worldIndex(int ctx);
    int ensureWorld(const std::string& name);
    std::vector<std::pair<std::string, int>> allScripts();   // (source, world) in install order
    void call(int world, const std::string& expr, json params, std::optional<std::string> fallback, Done done);
    void setEmulation(const std::string& key, const json& value);   // null clears
    void navigate(const std::string& url, const std::string& referrer, std::function<void(json)> reply);
    /// Run `start` (a history move or reload) and call `reply` once the resulting navigation commits.
    void navigateBy(std::function<void()> start, std::function<void(json)> reply);
    void start();
    void release();
    double scale() { return dsf > 0 ? dsf : backingScale(); }

    // ---- events from the platform layer ----
    void onProvisionalStart();
    void onResponse(int status, const json& headers, const std::string& mime, const std::string& url);
    void onCommit();
    void onFinish();
    void onFail(const std::string& errorText, bool cancelled);
    void onMessage(const std::string& world, const std::string& body);
    void onNet(const json& b);
    std::map<std::string, std::string> netTypes;   // requestId -> Fetch | XHR, while in flight
    void onTitle();
    void onCrash();
    void onClosed();
    void onDialog(const std::string& type, const std::string& msg, const std::string& def, std::function<void(bool, std::string)> reply);
    void onWindowOpen(const std::string& url);
    void lifecycle(const char* name);
    void domContentLoaded();
};

struct Conn;

struct Session {
    std::string id;
    Conn* conn;
    std::string tabId;   // "" = browser target
    bool runtime = false, waiting = false;
    bool pageEnabled = false;   // Page.enable: this client handles JavaScript dialogs
    bool dom = false, network = false, overlay = false;   // DOM / Network / Overlay enabled: their events go here
};

struct Conn {
    int id;
    std::function<void(const std::string&)> send;   // thread-safe
    std::function<void()> close;
    std::map<std::string, std::unique_ptr<Session>> sessions;
    Session* root = nullptr;
    bool discover = false, autoAttach = false, waitOnStart = false;

    void event(const std::string& method, json params, const std::string& sid = "");
    Session* attach(Tab* t, bool waiting);
    void detach(Session* s);
    void handle(const std::string& text);
};

class Browser {
public:
    std::string id = newId();
    /// browser_close from an MCP server inside this process: quit once its reply is on the wire, not before.
    std::atomic<bool> closeAfterReply{false};
    std::vector<std::unique_ptr<Tab>> tabs;
    std::map<int, std::unique_ptr<Conn>> conns;
    std::unique_ptr<BrowserContext> defaultCtx = std::make_unique<BrowserContext>();
    std::map<std::string, std::unique_ptr<BrowserContext>> contexts;
    std::map<std::string, std::pair<std::string, size_t>> streams;   // IO domain
    std::vector<Download> downloads;
    std::string downloadDir;   // --download-dir (default: ~/Downloads)
    int ctxSeq = 0;
    int tabSeq = 0;
    std::string activeTab;   // tab id of the active tab (what agent commands act on by default)
    std::map<std::string, std::unique_ptr<BrowserContext>> profiles;   // tab new --profile <name>
    std::set<std::string> allowOrigins;
    int port = -1;   // -1 = CDP disabled
    bool headless = false;
    std::string authToken;   // --auth-token; empty = no auth
    bool tokenGenerated = false;          // made up because --bind went beyond loopback without one
    std::string bindAddr = "127.0.0.1";   // --bind
    bool quiet = false;                   // --quiet: no startup banner (the DevTools line stays)

    int nextCtx() { return ++ctxSeq; }
    Tab* tab(const std::string& id);
    /// A session's identity across connections: every direct page connection's root session has id "".
    static std::string sessionKey(Session* s);
    Session* session(const std::string& key);
    Tab* tabForWindow(long windowId);
    BrowserContext* context(const json& id);
    Tab* keyTab();
    Tab* newTab(const std::string& url, BrowserContext* ctx = nullptr, bool background = false);
    /// Register a tab created by the platform (new window or popup) and announce it to clients.
    void added(Tab* t, bool popup);
    void removed(Tab* t);
    Conn* addConn(std::function<void(const std::string&)> send, std::function<void()> close, const std::string& pageTab);
    void connClosed(int id);
    bool isAttached(Tab* t);
    /// Does any client want JavaScript dialogs for this tab? Otherwise they are answered automatically.
    bool wantsDialogs(Tab* t);
    Tab* activeTabPtr();
    void emit(Tab* t, const std::string& method, json params);
    /// Event to the tab's sessions that enabled the domain (`flag`), e.g. &Session::dom.
    void emitTo(Tab* t, bool Session::*flag, const std::string& method, const json& params);
    bool anyEnabled(Tab* t, bool Session::*flag);
    void infoChanged(Tab* t);
    // Downloads: the platform reports, the browser records and tells CDP clients (Browser.download*).
    Download& downloadBegan(Tab* t, const std::string& url, const std::string& suggested, void* handle);
    Download* downloadFor(void* handle);
    void downloadUpdated(Download& d);
    std::string downloadPath(const std::string& suggested);   // a free path in downloadDir
};

extern Browser gBrowser;

// ---- the token a request carries ----
inline std::string pctDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else o += s[i] == '+' ? ' ' : s[i];
    }
    return o;
}
inline std::string pctEncode(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else { char b[4]; snprintf(b, sizeof b, "%%%02X", c); o += b; }
    }
    return o;
}
/// The viewer keeps the token in a cookie, so a reload does not ask again. One per port: cookies ignore the port,
/// and two browsers on one host must not overwrite each other's.
inline std::string tokenCookieName() { return "anoa_token_" + std::to_string(gBrowser.port); }
/// HttpOnly: no page script reads it. SameSite=Strict: no other site sends it (and the Origin check stands).
inline std::string tokenCookieHeader() {
    return "Set-Cookie: " + tokenCookieName() + "=" + pctEncode(gBrowser.authToken) + "; Max-Age=2592000; Path=/; HttpOnly; SameSite=Strict\r\n";
}
/// The token a request carries: Authorization: Bearer, ?token= (percent-decoded), or the viewer's cookie.
inline std::string requestToken(const std::map<std::string, std::string>& h, const std::string& query) {
    auto a = h.find("authorization");
    if (a != h.end() && startsWith(a->second, "Bearer ")) return a->second.substr(7);
    for (size_t p = 0; p < query.size();) {
        size_t q = query.find('&', p);
        std::string kv = query.substr(p, q == std::string::npos ? std::string::npos : q - p);
        if (startsWith(kv, "token=")) return pctDecode(kv.substr(6));
        p = q == std::string::npos ? query.size() : q + 1;
    }
    auto c = h.find("cookie");
    if (c != h.end()) {
        std::string want = tokenCookieName() + "=";
        for (size_t p = 0; p < c->second.size();) {
            size_t q = c->second.find(';', p);
            std::string kv = c->second.substr(p, q == std::string::npos ? std::string::npos : q - p);
            while (!kv.empty() && kv[0] == ' ') kv.erase(0, 1);
            if (startsWith(kv, want)) return pctDecode(kv.substr(want.size()));
            p = q == std::string::npos ? c->second.size() : q + 1;
        }
    }
    return "";
}

/// anoa v1's live view was /render: it moves to /view (the query, token included, goes along). Its /render/* REST verbs
/// are gone; the CLI and MCP do what they did. Answered before the token check: neither answer gives anything away.
inline bool v1Render(const std::string& path, const std::string& query, int& code, std::string& body, std::string& extra) {
    if (path != "/render" && !startsWith(path, "/render/")) return false;
    if (path == "/render" || path == "/render/") {
        code = 302;
        extra = "Location: /view" + (query.empty() ? "" : "?" + query) + "\r\n";
        body = "The live view moved to /view\n";
    } else {
        code = 410;
        body = "anoa v2 has no /render/* endpoints. Watch and drive the browser at /view; script it with the anoa CLI "
               "(anoa help) or over MCP (POST /mcp, or anoa mcp).\n";
    }
    return true;
}

inline bool isLoopback(const std::string& a) { return startsWith(a, "127.") || a == "localhost" || a == "::1"; }

/// How to reach this browser, after the DevTools line (which Puppeteer/Playwright parse and so stays first and
/// unchanged): the viewer, MCP and CLI addresses, with the token in each when there is one. On stderr.
inline std::vector<std::string> bannerLines(const std::string& mode) {
    std::vector<std::string> out;
    if (gBrowser.port < 0) return out;
    const std::string& t = gBrowser.authToken;
    // The addresses have to work from where they are opened: beyond loopback, that is another machine, for which
    // 127.0.0.1 is itself. Bound to every interface, this machine's main address; bound to one, that one.
    std::string host = "127.0.0.1";
    if (!isLoopback(gBrowser.bindAddr)) {
        std::string ip = gBrowser.bindAddr == "0.0.0.0" ? netPrimaryIPv4() : gBrowser.bindAddr;
        if (!ip.empty()) host = ip;
    }
    std::string base = "http://" + host + ":" + std::to_string(gBrowser.port), port = std::to_string(gBrowser.port);
    out.push_back(std::string("anoa ") + kAppVersion + " \xc2\xb7 " + mode + " \xc2\xb7 " + gBrowser.bindAddr + ":" + port);
    out.push_back("  view   " + base + "/view" + (t.empty() ? "" : "?token=" + t));
    out.push_back("  mcp    " + base + "/mcp" + (t.empty() ? "" : "        Authorization: Bearer " + t));
    out.push_back("  cli    " + (t.empty() ? "" : "ANOA_TOKEN=" + t + " ") + "anoa snapshot -i" +
                  (host == "127.0.0.1" ? "" : " --host " + host) + " --port " + port);
    if (!t.empty()) out.push_back("  token  " + t + (gBrowser.tokenGenerated ? "   (generated: listening beyond this machine needs one)" : ""));
    if (gBrowser.bindAddr == "0.0.0.0") out.push_back("  remote listening on every address of this machine (127.0.0.1 too); the links use " + host);
    return out;
}
inline void printBanner(const char* mode) {
    if (gBrowser.quiet) return;
    for (auto& l : bannerLines(mode)) fprintf(stderr, "%s\n", l.c_str());
    fflush(stderr);
}

/// A request that carries an Origin comes from a web page. Allowed: no Origin (CLI, MCP hosts, Playwright),
/// this server's own pages (the /view viewer, same origin as the Host it asked for), or --remote-allow-origins.
inline bool originAllowed(const std::map<std::string, std::string>& headers, const std::string& host) {
    auto o = headers.find("origin");
    if (o == headers.end()) return true;
    return gBrowser.allowOrigins.count("*") || gBrowser.allowOrigins.count(o->second) || o->second == "http://" + host || o->second == "https://" + host;
}

void dispatch(Session* s, const std::string& method, const json& p, Done r);

// ---- implemented per platform ----
namespace platform {
void init();
void run();
void quit();
/// Run on the UI thread (callable from any thread).
void post(std::function<void()> fn);
/// Run on the UI thread after `ms` milliseconds.
void later(int ms, std::function<void()> fn);
/// Counted: while above zero the process must not be throttled (macOS App Nap slows a hidden app's timers
/// to a crawl, which turned a 50 fps screencast into 2 fps). No-op where there is nothing to hold off.
void busy(bool on);
Tab* createTab(BrowserContext* ctx, const std::string& url, bool background);
/// profile: "" (the default store) or "profile:<name>"; both live under --user-data-dir / --profile-dir when given.
void* createStore(bool persistent, const std::string& profile);
void destroyStore(void* store);
void getCookies(BrowserContext* ctx, std::function<void(std::vector<Cookie>)> cb);
void setCookies(BrowserContext* ctx, const std::vector<Cookie>& c, std::function<void()> cb);
void deleteCookies(BrowserContext* ctx, const std::vector<Cookie>& c, std::function<void()> cb);
void cancelDownload(void* handle);
}  // namespace platform

std::string netErrorText(long code, const std::string& domain);
