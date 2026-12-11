// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Chrome DevTools Protocol (flatten sessions) over the platform webview.

#include <fstream>
#include <sstream>

#include "browser.hpp"
#include "js.hpp"
#include "launch.hpp"

Browser gBrowser;
bool gDebug = false;

// ---------------- Browser ----------------

Tab* Browser::tab(const std::string& id) {
    for (auto& t : tabs) if (t->id == id) return t.get();
    return nullptr;
}

Tab* Browser::tabForWindow(long w) {
    for (auto& t : tabs) if (t->windowId() == w) return t.get();
    return nullptr;
}

BrowserContext* Browser::context(const json& id) {
    if (!id.is_string() || id.get<std::string>() == defaultCtx->id) return defaultCtx.get();
    auto it = contexts.find(id.get<std::string>());
    return it == contexts.end() ? nullptr : it->second.get();
}

Tab* Browser::keyTab() { return tabs.empty() ? nullptr : tabs.back().get(); }

Tab* Browser::newTab(const std::string& url, BrowserContext* ctx, bool background) {
    return platform::createTab(ctx ? ctx : defaultCtx.get(), url, background);
}

void Browser::added(Tab* t, bool popup) {
    tabs.emplace_back(t);
    t->tabId = "t" + std::to_string(++tabSeq);
    // A tab opened by the page (window.open) stays in the background, like anoa-browser.
    if (activeTab.empty() || (!popup && !t->background)) activeTab = t->id;
    t->ctxIds[0] = nextCtx();   // the initial empty document already has a main-world context
    t->applyScripts();
    for (auto& [_, c] : conns) {
        if (!c->root->tabId.empty()) continue;
        if (c->discover) c->event("Target.targetCreated", {{"targetInfo", t->targetInfo()}});
        if (c->autoAttach) c->attach(t, c->waitOnStart && !popup);
    }
    if (t->waiters == 0) t->start();
    auto pending = std::move(t->whenAnnounced);
    for (auto& f : pending) f();
}

void Browser::removed(Tab* t) {
    std::string tid = t->id;
    if (t->castHeld) { t->castHeld = false; platform::busy(false); }   // closed while being cast
    std::vector<int> drop;
    for (auto& [cid, c] : conns) {
        if (c->root->tabId == tid) { drop.push_back(cid); continue; }
        for (auto it = c->sessions.begin(); it != c->sessions.end();) {
            if (it->second->tabId == tid) {
                c->event("Target.detachedFromTarget", {{"sessionId", it->first}, {"targetId", tid}});
                it = c->sessions.erase(it);
            } else ++it;
        }
        if (c->discover) c->event("Target.targetDestroyed", {{"targetId", tid}});
    }
    for (int cid : drop) conns[cid]->close();
    BrowserContext* isolated = t->ctx && t->ctx->ownedByTab ? t->ctx : nullptr;
    for (auto it = tabs.begin(); it != tabs.end(); ++it) {
        if (it->get() == t) { tabs.erase(it); break; }
    }
    if (activeTab == tid) activeTab = tabs.empty() ? "" : tabs.back()->id;
    if (isolated) {
        bool used = false;
        for (auto& o : tabs) used = used || o->ctx == isolated;
        for (auto it = contexts.begin(); !used && it != contexts.end(); ++it)
            if (it->second.get() == isolated) { platform::destroyStore(isolated->store); contexts.erase(it); break; }
    }
}

bool Browser::wantsDialogs(Tab* t) {
    for (auto& [_, c] : conns)
        for (auto& [_, s] : c->sessions)
            if (s->tabId == t->id && s->pageEnabled) return true;
    return false;
}

Tab* Browser::activeTabPtr() { return tab(activeTab); }

Conn* Browser::addConn(std::function<void(const std::string&)> send, std::function<void()> close, const std::string& pageTab) {
    static int seq = 0;
    auto c = std::make_unique<Conn>();
    c->id = ++seq;
    c->send = std::move(send);
    c->close = std::move(close);
    auto root = std::make_unique<Session>();
    root->conn = c.get();
    root->tabId = pageTab;
    c->root = root.get();
    c->sessions[""] = std::move(root);
    auto* p = c.get();
    conns[p->id] = std::move(c);
    return p;
}

void Browser::connClosed(int id) {
    auto it = conns.find(id);
    if (it == conns.end()) return;
    for (auto& [_, s] : it->second->sessions) {
        if (s->waiting) { s->waiting = false; if (auto t = tab(s->tabId)) t->release(); }
    }
    conns.erase(it);
}

std::string Browser::sessionKey(Session* s) { return std::to_string(s->conn->id) + ":" + s->id; }

Session* Browser::session(const std::string& key) {
    auto colon = key.find(':');
    auto c = conns.find(atoi(key.substr(0, colon).c_str()));
    if (colon == std::string::npos || c == conns.end()) return nullptr;
    auto it = c->second->sessions.find(key.substr(colon + 1));
    return it == c->second->sessions.end() ? nullptr : it->second.get();
}

bool Browser::isAttached(Tab* t) {
    for (auto& [_, c] : conns)
        for (auto& [_, s] : c->sessions)
            if (s->tabId == t->id) return true;
    return false;
}

/// Event to every session attached to the tab. Runtime events only after Runtime.enable.
void Browser::emit(Tab* t, const std::string& method, json params) {
    bool gated = startsWith(method, "Runtime.") && method != "Runtime.bindingCalled";
    for (auto& [_, c] : conns)
        for (auto& [sid, s] : c->sessions)
            if (s->tabId == t->id && (!gated || s->runtime)) c->event(method, params, sid);
}

void Browser::emitTo(Tab* t, bool Session::*flag, const std::string& method, const json& params) {
    for (auto& [_, c] : conns)
        for (auto& [sid, s] : c->sessions)
            if (s->tabId == t->id && (*s).*flag) c->event(method, params, sid);
}

bool Browser::anyEnabled(Tab* t, bool Session::*flag) {
    for (auto& [_, c] : conns)
        for (auto& [_, s] : c->sessions)
            if (s->tabId == t->id && (*s).*flag) return true;
    return false;
}

Download& Browser::downloadBegan(Tab* t, const std::string& url, const std::string& suggested, void* handle) {
    Download d;
    d.url = url;
    d.suggested = suggested.empty() ? "download" : suggested;
    d.frameId = t ? t->id : "";
    d.handle = handle;
    downloads.push_back(d);
    for (auto& [_, c] : conns)
        c->event("Browser.downloadWillBegin", {{"frameId", d.frameId}, {"guid", d.guid}, {"url", url}, {"suggestedFilename", d.suggested}});
    return downloads.back();
}

Download* Browser::downloadFor(void* handle) {
    for (auto& d : downloads) if (d.handle == handle) return &d;
    return nullptr;
}

void Browser::downloadUpdated(Download& d) {
    if (d.state != "in_progress") d.handle = nullptr;
    for (auto& [_, c] : conns)
        c->event("Browser.downloadProgress", {{"guid", d.guid}, {"totalBytes", d.total}, {"receivedBytes", d.received},
                                              {"state", d.state == "in_progress" ? "inProgress" : d.state == "completed" ? "completed" : "canceled"}});
}

std::string Browser::downloadPath(const std::string& suggested) {
    std::string name = suggested;
    for (auto& ch : name) if (ch == '/' || ch == '\\') ch = '_';
    if (name.empty() || name == "." || name == "..") name = "download";
    std::string dir = downloadDir;
    if (dir.empty()) {
        const char* home = getenv("HOME");
        if (!home) home = getenv("USERPROFILE");
        dir = std::string(home ? home : ".") + "/Downloads";
    }
    auto exists = [](const std::string& p) { std::ifstream f(p); return f.good(); };
    std::string base = name, ext;
    if (auto dot = name.rfind('.'); dot != std::string::npos && dot > 0) { base = name.substr(0, dot); ext = name.substr(dot); }
    std::string path = dir + "/" + name;
    for (int i = 1; exists(path); i++) path = dir + "/" + base + " (" + std::to_string(i) + ")" + ext;   // a collision renames, like browsers do
    return path;
}

void Browser::infoChanged(Tab* t) {
    for (auto& [_, c] : conns)
        if (c->discover) c->event("Target.targetInfoChanged", {{"targetInfo", t->targetInfo()}});
}

// ---------------- Conn ----------------

void Conn::event(const std::string& method, json params, const std::string& sid) {
    json m = {{"method", method}, {"params", std::move(params)}};
    if (!sid.empty()) m["sessionId"] = sid;
    send(m.dump(-1, ' ', false, json::error_handler_t::replace));
}

Session* Conn::attach(Tab* t, bool waiting) {
    auto s = std::make_unique<Session>();
    s->id = newId();
    s->conn = this;
    s->tabId = t->id;
    s->waiting = waiting;
    if (waiting) t->waiters++;
    auto* p = s.get();
    sessions[p->id] = std::move(s);
    event("Target.attachedToTarget", {{"sessionId", p->id}, {"targetInfo", t->targetInfo()}, {"waitingForDebugger", waiting}});
    return p;
}

void Conn::detach(Session* s) {
    std::string sid = s->id, tid = s->tabId;
    if (s->waiting) { s->waiting = false; if (auto t = gBrowser.tab(tid)) t->release(); }
    sessions.erase(sid);
    event("Target.detachedFromTarget", {{"sessionId", sid}, {"targetId", tid}});
}

void Conn::handle(const std::string& text) {
    auto m = json::parse(text, nullptr, false);
    if (!m.is_object() || !m.contains("id") || !m.contains("method")) return;
    json id = m["id"];
    std::string sid = m.value("sessionId", "");
    auto send = this->send;
    Done reply = [send, id, sid](Result r) {
        json o = {{"id", id}};
        if (r.ok) o["result"] = r.value.is_object() ? r.value : json::object();
        else o["error"] = {{"code", r.code}, {"message", r.error}};
        if (!sid.empty()) o["sessionId"] = sid;
        send(o.dump(-1, ' ', false, json::error_handler_t::replace));
    };
    auto it = sessions.find(sid);
    if (it == sessions.end()) return reply(Result::Err("Session with given id not found.", -32001));
    json params = m.contains("params") && m["params"].is_object() ? m["params"] : json::object();
    dispatch(it->second.get(), m["method"].get<std::string>(), params, reply);
}

// ---------------- Cookies ----------------

static json cookieJSON(const Cookie& c) {
    json o = {{"name", c.name}, {"value", c.value}, {"domain", c.domain}, {"path", c.path}, {"expires", c.expires},
              {"size", c.name.size() + c.value.size()}, {"httpOnly", c.httpOnly}, {"secure", c.secure},
              {"session", c.expires < 0}, {"priority", "Medium"}};
    if (!c.sameSite.empty()) o["sameSite"] = c.sameSite;
    return o;
}

static std::string hostOf(const std::string& u, std::string* path = nullptr, bool* https = nullptr) {
    auto p = u.find("://");
    if (p == std::string::npos) return "";
    auto rest = u.substr(p + 3);
    auto slash = rest.find_first_of("/?#");
    std::string host = rest.substr(0, slash);
    if (auto at = host.rfind('@'); at != std::string::npos) host = host.substr(at + 1);
    if (auto colon = host.rfind(':'); colon != std::string::npos && host.find(']') == std::string::npos) host = host.substr(0, colon);
    if (path) { *path = slash == std::string::npos ? "/" : rest.substr(slash); if (auto q = path->find_first_of("?#"); q != std::string::npos) *path = path->substr(0, q); if (path->empty()) *path = "/"; }
    if (https) *https = startsWith(u, "https:");
    return host;
}

static bool cookieMatches(const Cookie& c, const std::string& u) {
    std::string path; bool https;
    auto host = hostOf(u, &path, &https);
    if (host.empty()) return false;
    std::string d = startsWith(c.domain, ".") ? c.domain.substr(1) : c.domain;
    bool dom = host == d || (host.size() > d.size() && host.compare(host.size() - d.size() - 1, d.size() + 1, "." + d) == 0);
    return dom && startsWith(path, c.path) && (!c.secure || https);
}

static Cookie cookieFrom(const json& o) {
    Cookie c;
    c.name = o.value("name", ""); c.value = o.value("value", ""); c.path = o.value("path", "/");
    c.domain = o.value("domain", ""); c.url = o.value("url", "");
    if (c.domain.empty() && !c.url.empty()) c.domain = hostOf(c.url);
    c.secure = o.value("secure", false); c.httpOnly = o.value("httpOnly", false);
    c.expires = o.contains("expires") && o["expires"].is_number() ? o["expires"].get<double>() : -1;
    c.sameSite = o.value("sameSite", "");
    return c;
}

static void cookies(BrowserContext* ctx, const std::string& method, const json& p, const std::string& curURL, Done r) {
    if (method == "Network.setCookies" || method == "Storage.setCookies" || method == "Network.setCookie") {
        std::vector<Cookie> list;
        if (method == "Network.setCookie") list.push_back(cookieFrom(p));
        else for (auto& o : p.value("cookies", json::array())) list.push_back(cookieFrom(o));
        bool single = method == "Network.setCookie";
        return platform::setCookies(ctx, list, [r, single] { r(Result::Ok(single ? json{{"success", true}} : json::object())); });
    }
    platform::getCookies(ctx, [ctx, method, p, curURL, r](std::vector<Cookie> all) {
        if (method == "Network.getCookies") {
            std::vector<std::string> urls;
            if (p.contains("urls")) for (auto& u : p["urls"]) urls.push_back(u.get<std::string>());
            else urls.push_back(curURL);
            json out = json::array();
            for (auto& c : all) for (auto& u : urls) if (cookieMatches(c, u)) { out.push_back(cookieJSON(c)); break; }
            return r(Result::Ok({{"cookies", out}}));
        }
        if (method == "Network.getAllCookies" || method == "Storage.getCookies") {
            json out = json::array();
            for (auto& c : all) out.push_back(cookieJSON(c));
            return r(Result::Ok({{"cookies", out}}));
        }
        std::vector<Cookie> doomed;
        if (method == "Network.deleteCookies") {
            auto name = p.value("name", ""), u = p.value("url", ""), dom = p.value("domain", ""), path = p.value("path", "");
            for (auto& c : all)
                if (c.name == name && (u.empty() || cookieMatches(c, u)) && (dom.empty() || c.domain == dom || c.domain == "." + dom) && (path.empty() || c.path == path))
                    doomed.push_back(c);
        } else doomed = all;   // clear
        platform::deleteCookies(ctx, doomed, [r] { r(Result::Ok()); });
    });
}

// ---------------- Dispatch ----------------

static int worldOfObject(const json& objectId) {
    if (!objectId.is_string()) return -1;
    auto s = objectId.get<std::string>();
    try { return std::stoi(s.substr(0, s.find(':'))); } catch (...) { return -1; }
}

static void pageDispatch(Tab* t, Session* s, const std::string& method, const json& p, Done r);

void dispatch(Session* s, const std::string& method, const json& p, Done r) {
    auto ok = [&](json v = json::object()) { r(Result::Ok(std::move(v))); };
    auto fail = [&](const std::string& m) { r(Result::Err(m)); };
    Conn* c = s->conn;
    Tab* st = gBrowser.tab(s->tabId);
    DLOG("[cdp %.3f] %s %s\n", mono(), method.c_str(), method == "Runtime.evaluate" ? p.value("expression", "").substr(0, 60).c_str() : p.dump().substr(0, 120).c_str());
    if (gDebug) { auto r0 = r; r = [method, r0](Result x) { DLOG("[cdp %.3f] <- %s %s\n", mono(), method.c_str(), x.ok ? "ok" : x.error.c_str()); r0(std::move(x)); }; }
    auto targetTab = [&]() -> Tab* { auto t = gBrowser.tab(p.value("targetId", "")); return t ? t : st; };

    if (method == "Browser.getVersion")
        return ok({{"protocolVersion", "1.3"}, {"product", std::string(kProduct) + "/" + kAppVersion}, {"revision", ""},
                   {"userAgent", "Mozilla/5.0 AppleWebKit/605.1.15 (KHTML, like Gecko)"}, {"jsVersion", ""}});
    if (method == "Browser.close") { ok(); platform::post([] { platform::quit(); }); return; }
    if (method == "Browser.getWindowForTarget") {
        auto t = targetTab();
        if (!t) return fail("No target with given id found");
        return ok({{"windowId", t->windowId()}, {"bounds", t->bounds()}});
    }
    if (method == "Browser.getWindowBounds" || method == "Browser.setWindowBounds") {
        auto t = gBrowser.tabForWindow(p.value("windowId", -1L));
        if (!t) return fail("Browser window not found");
        if (method == "Browser.setWindowBounds") { t->setBounds(p.value("bounds", json::object())); return ok(); }
        return ok({{"bounds", t->bounds()}});
    }
    if (method == "Target.setDiscoverTargets") {
        c->discover = p.value("discover", false);
        if (c->discover) for (auto& t : gBrowser.tabs) c->event("Target.targetCreated", {{"targetInfo", t->targetInfo()}});
        return ok();
    }
    if (method == "Target.setAutoAttach") {
        if (!st) {
            c->autoAttach = p.value("autoAttach", false);
            c->waitOnStart = p.value("waitForDebuggerOnStart", false);
            if (c->autoAttach) {
                for (auto& t : gBrowser.tabs) {
                    bool has = false;
                    for (auto& [_, ss] : c->sessions) if (ss->tabId == t->id) has = true;
                    if (!has) c->attach(t.get(), false);
                }
            }
        }
        return ok();
    }
    if (method == "Target.getTargets") {
        json a = json::array();
        for (auto& t : gBrowser.tabs) a.push_back(t->targetInfo());
        return ok({{"targetInfos", a}});
    }
    if (method == "Target.getTargetInfo") {
        if (auto t = targetTab()) return ok({{"targetInfo", t->targetInfo()}});
        return ok({{"targetInfo", {{"targetId", gBrowser.id}, {"type", "browser"}, {"title", ""}, {"url", ""}, {"attached", true}, {"canAccessOpener", false}}}});
    }
    if (method == "Target.attachToTarget") {
        auto t = gBrowser.tab(p.value("targetId", ""));
        if (!t) return fail("No target with given id found");
        return ok({{"sessionId", c->attach(t, false)->id}});
    }
    if (method == "Target.attachToBrowserTarget") {
        auto ns = std::make_unique<Session>();
        ns->id = newId();
        ns->conn = c;
        auto sid = ns->id;
        c->sessions[sid] = std::move(ns);
        return ok({{"sessionId", sid}});
    }
    if (method == "Target.detachFromTarget") {
        auto sid = p.value("sessionId", "");
        auto it = c->sessions.find(sid);
        if (!sid.empty() && it != c->sessions.end()) c->detach(it->second.get());
        return ok();
    }
    if (method == "Target.createTarget") {
        auto ctx = gBrowser.context(p.contains("browserContextId") ? p["browserContextId"] : json());
        if (!ctx) return fail("Failed to find browser context");
        // anoa extensions: a tab name, its own throwaway cookie jar, or a named persistent profile.
        auto name = p.value("anoaName", ""), profile = p.value("anoaProfile", "");
        if (!name.empty())
            for (auto& t : gBrowser.tabs) if (t->tabName == name) return fail("the name " + name + " is already in use");
        if (p.value("anoaIsolated", false)) {
            auto c = std::make_unique<BrowserContext>();
            c->persistent = false;
            c->ownedByTab = true;
            c->store = platform::createStore(false, "");
            ctx = c.get();
            gBrowser.contexts[c->id] = std::move(c);
        } else if (!profile.empty() && profile == gLaunch.profile) {
            ctx = gBrowser.defaultCtx.get();   // the --profile store: a second one on the same directory would fight over it
        } else if (!profile.empty()) {
            if (!validProfileName(profile)) return fail("a profile name is letters, digits, '-', '_' and '.'");
            auto& slot = gBrowser.profiles[profile];
            if (!slot) {
                slot = std::make_unique<BrowserContext>();
                slot->id = "profile:" + profile;
                slot->persistent = !gLaunch.ephemeral;
                slot->store = platform::createStore(!gLaunch.ephemeral, "profile:" + profile);
            }
            ctx = slot.get();
        }
        auto u = p.value("url", "");
        auto t = gBrowser.newTab(u.empty() ? "about:blank" : normalizeURL(u), ctx, p.value("background", false));
        t->tabName = name;
        // Clients expect Target.attachedToTarget before this reply; some platforms announce tabs asynchronously.
        if (gBrowser.tab(t->id)) return ok({{"targetId", t->id}});
        t->whenAnnounced.push_back([r, id = t->id] { r(Result::Ok({{"targetId", id}})); });
        return;
    }
    if (method == "Target.closeTarget") {
        auto t = gBrowser.tab(p.value("targetId", ""));
        if (!t) return fail("No target with given id found");
        ok({{"success", true}});
        t->close();
        return;
    }
    if (method == "Target.activateTarget") {
        auto t = gBrowser.tab(p.value("targetId", ""));
        if (!t) return fail("No target with given id found");
        gBrowser.activeTab = t->id;
        t->focus();
        return ok();
    }
    if (method == "Target.createBrowserContext") {
        auto ctx = std::make_unique<BrowserContext>();
        ctx->persistent = false;
        ctx->store = platform::createStore(false, "");
        auto id = ctx->id;
        gBrowser.contexts[id] = std::move(ctx);
        return ok({{"browserContextId", id}});
    }
    if (method == "Target.disposeBrowserContext") {
        auto it = gBrowser.contexts.find(p.value("browserContextId", ""));
        if (it == gBrowser.contexts.end()) return fail("Failed to find context");
        std::vector<Tab*> doomed;
        for (auto& t : gBrowser.tabs) if (t->ctx == it->second.get()) doomed.push_back(t.get());
        for (auto t : doomed) t->close();
        platform::destroyStore(it->second->store);
        gBrowser.contexts.erase(it);
        return ok();
    }
    if (method == "Target.getBrowserContexts") {
        json ids = json::array();
        for (auto& [id, _] : gBrowser.contexts) ids.push_back(id);
        return ok({{"browserContextIds", ids}, {"defaultBrowserContextId", gBrowser.defaultCtx->id}});
    }
    if (method == "Anoa.getDownloads") {
        json list = json::array();
        for (auto& d : gBrowser.downloads)
            list.push_back({{"guid", d.guid}, {"url", d.url}, {"path", d.path}, {"state", d.state}, {"received", d.received}, {"total", d.total}});
        return ok({{"downloads", list}});
    }
    if (method == "Browser.setDownloadBehavior" || method == "Page.setDownloadBehavior") {
        if (p.contains("downloadPath")) gBrowser.downloadDir = p["downloadPath"].get<std::string>();
        return ok();
    }
    if (method == "Browser.cancelDownload") {
        for (auto& d : gBrowser.downloads)
            if (d.guid == p.value("guid", "") && d.handle) platform::cancelDownload(d.handle);
        return ok();
    }
    if (method == "Runtime.runIfWaitingForDebugger") {
        if (s->waiting) { s->waiting = false; if (st) st->release(); }
        return ok();
    }
    if (method == "IO.read") {
        auto it = gBrowser.streams.find(p.value("handle", ""));
        if (it == gBrowser.streams.end()) return fail("Invalid stream handle");
        auto& [data, off] = it->second;
        size_t n = p.value("size", 1 << 20);
        std::string chunk = data.substr(off, n);
        off += chunk.size();
        return ok({{"data", base64(chunk)}, {"base64Encoded", true}, {"eof", off >= data.size()}});
    }
    if (method == "IO.close") { gBrowser.streams.erase(p.value("handle", "")); return ok(); }
    if (method == "Storage.getCookies" || method == "Storage.setCookies" || method == "Storage.clearCookies") {
        auto ctx = gBrowser.context(p.contains("browserContextId") ? p["browserContextId"] : json());
        if (!ctx) return fail("Failed to find browser context");
        return cookies(ctx, method, p, "", r);
    }
    if (!st) return ok();   // unknown browser-level command: accept
    pageDispatch(st, s, method, p, r);
}

static void pageDispatch(Tab* t, Session* s, const std::string& method, const json& p, Done r) {
    auto ok = [&](json v = json::object()) { r(Result::Ok(std::move(v))); };
    auto fail = [&](const std::string& m) { r(Result::Err(m)); };
    // Content world from executionContextId / uniqueContextId (-1 = stale context).
    auto ctxWorld = [&](const char* key) -> int {
        if (p.contains(key) && p[key].is_number()) return t->worldIndex(p[key].get<int>());
        if (p.contains("executionContextId") && p["executionContextId"].is_number()) return t->worldIndex(p["executionContextId"].get<int>());
        if (p.contains("uniqueContextId")) { try { return t->worldIndex(std::stoi(p["uniqueContextId"].get<std::string>())); } catch (...) { return -1; } }
        return 0;
    };
    // Owner world of a DOM node handle.
    auto nodeWorld = [&]() -> int {
        int w = worldOfObject(p.value("objectId", json()));
        if (w >= 0) return w;
        long id = p.contains("backendNodeId") ? p["backendNodeId"].get<long>() : p.value("nodeId", 0L);
        return (int)(id % 16);
    };
    auto js = [&](int w, const std::string& expr, const json& params, std::optional<std::string> fb = std::nullopt) { t->call(w, expr, params, fb, r); };

    // Runtime
    if (method == "Runtime.enable") {
        s->runtime = true;
        for (size_t i = 0; i < t->worldNames.size(); i++)
            if (t->ctxIds[i] > 0) s->conn->event("Runtime.executionContextCreated", {{"context", t->ctxDesc(i)}}, s->id);
        return ok();
    }
    if (method == "Runtime.disable") { s->runtime = false; return ok(); }
    if (method == "Runtime.evaluate") {
        int w = ctxWorld("contextId");
        if (w < 0) return fail("Cannot find context with specified id");
        return js(w, "__wkR.evaluate(__wkP, () => (\n" + p.value("expression", "") + "\n))", p,
                  "__wkR.evaluate(__wkP, () => (0, eval)(__wkP.expression))");
    }
    if (method == "Runtime.callFunctionOn") {
        int w = worldOfObject(p.value("objectId", json()));
        if (w < 0) w = ctxWorld("executionContextId");
        if (w < 0) return fail("Cannot find context with specified id");
        return js(w, "__wkR.call(__wkP, (\n" + p.value("functionDeclaration", "") + "\n))", p,
                  "__wkR.call(__wkP, (0, eval)('(' + __wkP.functionDeclaration + ')'))");
    }
    if (method == "Runtime.getProperties") return js(std::max(0, worldOfObject(p.value("objectId", json()))), "__wkR.props(__wkP)", p);
    if (method == "Runtime.releaseObject") {
        return t->call(std::max(0, worldOfObject(p.value("objectId", json()))), "__wkR.release(__wkP.objectId)", p, std::nullopt, [r](Result) { r(Result::Ok()); });
    }
    if (method == "Runtime.addBinding") {
        auto name = p.value("name", ""), ctxName = p.value("executionContextName", "");
        int w = ctxName.empty() ? 0 : t->ensureWorld(ctxName);
        t->bindings.push_back({name, w});
        t->applyScripts();
        t->evalJS(w, bindingJS(name, t->worldNames[w]));
        return ok();
    }
    if (method == "Runtime.removeBinding") {
        auto name = p.value("name", "");
        std::erase_if(t->bindings, [&](auto& b) { return b.name == name; });
        t->applyScripts();
        return ok();
    }
    if (method == "Runtime.getIsolateId") return ok({{"id", t->id}});
    if (method == "Runtime.getHeapUsage") return ok({{"usedSize", 0}, {"totalSize", 0}});

    // Page
    if (method == "Page.enable") { s->pageEnabled = true; return ok(); }

    // Handoff (anoa): the agent asks a person, through every viewer of this tab, and waits for Done.
    if (method == "Anoa.handoff") {
        static int seq = 0;
        auto& h = t->handoff;
        if (h.active) gBrowser.emit(t, "Anoa.handoffEnded", {{"id", h.id}, {"reason", "replaced"}});
        h = {++seq, p.value("message", ""), true, false};
        gBrowser.emit(t, "Anoa.handoffRequested", {{"id", h.id}, {"message", h.message}});
        return ok({{"id", h.id}});
    }
    if (method == "Anoa.getHandoff") {
        auto& h = t->handoff;
        return ok({{"active", h.active}, {"id", h.id}, {"message", h.message}});
    }
    if (method == "Anoa.handoffState") {
        auto& h = t->handoff;
        return ok({{"done", h.id == p.value("id", -1) && h.done}, {"active", h.id == p.value("id", -1) && h.active}});
    }
    if (method == "Anoa.handoffDone" || method == "Anoa.handoffCancel") {
        auto& h = t->handoff;
        if (!h.active || h.id != p.value("id", -1)) return fail("no such handoff in progress");
        h.active = false;
        h.done = method == "Anoa.handoffDone";
        gBrowser.emit(t, "Anoa.handoffEnded", {{"id", h.id}, {"reason", h.done ? "done" : p.value("reason", "cancelled")}});
        return ok();
    }
    if (method == "Page.startScreencast") {
        Tab::Cast c;
        c.format = p.value("format", "jpeg") == "png" ? "png" : "jpeg";
        c.quality = std::clamp(p.value("quality", 80), 0, 100);
        c.maxWidth = p.value("maxWidth", 0);
        c.maxHeight = p.value("maxHeight", 0);
        t->castStart(Browser::sessionKey(s), c);
        return ok();
    }
    if (method == "Page.stopScreencast") { t->castStop(Browser::sessionKey(s)); return ok(); }
    if (method == "Page.screencastFrameAck") { t->castAck(Browser::sessionKey(s)); return ok(); }
    if (method == "Page.disable") { s->pageEnabled = false; return ok(); }
    if (method == "Page.getFrameTree") return ok({{"frameTree", {{"frame", t->frameInfo()}, {"childFrames", json::array()}}}});
    if (method == "Page.getResourceTree")
        return ok({{"frameTree", {{"frame", t->frameInfo()}, {"childFrames", json::array()}, {"resources", json::array()}}}});
    if (method == "Page.navigate") {
        auto u = p.value("url", "");
        if (u.find(':') == std::string::npos) return fail("Cannot navigate to invalid URL");
        return t->navigate(u, p.value("referrer", ""), [r](json v) { r(Result::Ok(v)); });
    }
    if (method == "Page.reload") {
        bool ic = p.value("ignoreCache", false);
        return t->navigateBy([t, ic] { t->reload(ic); }, [r](json v) { r(Result::Ok(v)); });
    }
    if (method == "Page.stopLoading") { t->stop(); return ok(); }
    if (method == "Page.getNavigationHistory") {
        int cur = 0;
        auto items = t->history(cur);
        json entries = json::array();
        for (size_t i = 0; i < items.size(); i++)
            entries.push_back({{"id", i}, {"url", items[i].url}, {"userTypedURL", items[i].url}, {"title", items[i].title}, {"transitionType", "link"}});
        return ok({{"currentIndex", cur}, {"entries", entries}});
    }
    if (method == "Page.navigateToHistoryEntry") {
        int cur = 0;
        auto n = (int)t->history(cur).size();
        int i = p.value("entryId", -1);
        if (i < 0 || i >= n) return fail("No entry with passed id");
        return t->navigateBy([t, i] { t->goToHistory(i); }, [r](json v) { r(Result::Ok(v)); });
    }
    if (method == "Page.addScriptToEvaluateOnNewDocument") {
        auto src = p.value("source", ""), worldName = p.value("worldName", "");
        int w = worldName.empty() ? 0 : t->ensureWorld(worldName);
        auto id = newId();
        t->scripts.push_back({id, src, w});
        t->applyScripts();
        if (p.value("runImmediately", false)) t->evalJS(w, src);
        return ok({{"identifier", id}});
    }
    if (method == "Page.removeScriptToEvaluateOnNewDocument") {
        auto id = p.value("identifier", "");
        std::erase_if(t->scripts, [&](auto& s) { return s.id == id; });
        t->applyScripts();
        return ok();
    }
    if (method == "Page.createIsolatedWorld") {
        int w = t->ensureWorld(p.value("worldName", "__anoa_isolated"));
        return ok({{"executionContextId", t->ctxIds[w]}});
    }
    if (method == "Page.captureScreenshot") {
        auto fmt = p.value("format", "png");
        int quality = p.value("quality", 80);
        bool beyond = p.value("captureBeyondViewport", false);
        json clip = p.contains("clip") ? p["clip"] : json();
        std::string tid = t->id;
        // Clip is in document coordinates, snapshots in viewport coordinates. Anything outside the viewport
        // (full page) is captured by growing the viewport to the content for the length of the snapshot.
        return t->call(0, "({ sx: scrollX, sy: scrollY, vw: innerWidth, vh: innerHeight, cw: Math.max(document.documentElement.scrollWidth, document.body ? document.body.scrollWidth : 0), "
                          "ch: Math.max(document.documentElement.scrollHeight, document.body ? document.body.scrollHeight : 0) })",
                       json::object(), std::nullopt, [tid, fmt, quality, beyond, clip, r](Result m) {
            Tab* t = gBrowser.tab(tid);
            if (!t) return r(Result::Err("Target closed"));
            auto v = m.ok ? m.value : json::object();
            double sx = v.value("sx", 0.0), sy = v.value("sy", 0.0), vw = v.value("vw", 0.0), vh = v.value("vh", 0.0), ch = v.value("ch", 0.0);
            ViewRect doc = clip.is_object() ? ViewRect{clip.value("x", 0.0), clip.value("y", 0.0), clip.value("width", 0.0), clip.value("height", 0.0)}
                         : beyond ? ViewRect{0, 0, vw, ch} : ViewRect{sx, sy, vw, vh};
            double scale = clip.is_object() ? clip.value("scale", 1.0) : 1.0;
            auto done = [r](bool ok, std::string data) { ok ? r(Result::Ok({{"data", data}})) : r(Result::Err(data)); };
            bool fits = doc.y - sy >= 0 && doc.y - sy + doc.h <= vh + 0.5 && doc.x - sx >= 0 && doc.x - sx + doc.w <= vw + 0.5;
            if (fits || !beyond || vw <= 0) {
                ViewRect rc{doc.x - sx, doc.y - sy, doc.w, doc.h};
                if (!clip.is_object() && !beyond) rc = ViewRect{};
                return t->screenshot(rc, scale, fmt, quality, done);
            }
            // ponytail: capped at 16384 CSS px tall; tile the capture if longer pages matter.
            double h = std::min(std::max(doc.y + doc.h, vh), 16384.0), w = std::max(doc.x + doc.w, vw);
            t->setViewport(w, h);
            t->call(0, "(scrollTo(0, 0), new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r))).then(() => ({})))", json::object(), std::nullopt,
                    [tid, doc, scale, fmt, quality, vw, vh, sx, sy, done](Result) {
                Tab* t = gBrowser.tab(tid);
                if (!t) return done(false, "Target closed");
                t->screenshot(ViewRect{doc.x, doc.y, doc.w, std::min(doc.h, 16384.0 - doc.y)}, scale, fmt, quality, [tid, vw, vh, sx, sy, done](bool ok, std::string data) {
                    if (Tab* t = gBrowser.tab(tid)) {
                        t->setViewport(vw, vh);
                        t->evalJS(0, "scrollTo(" + std::to_string(sx) + ", " + std::to_string(sy) + ")");
                    }
                    done(ok, data);
                });
            });
        });
    }
    if (method == "Page.printToPDF") {
        bool stream = p.value("transferMode", "") == "ReturnAsStream";
        return t->pdf([r, stream](bool okk, std::string bytes) {
            if (!okk) return r(Result::Err(bytes));
            if (!stream) return r(Result::Ok({{"data", base64(bytes)}}));
            auto h = newId();
            gBrowser.streams[h] = {bytes, 0};
            r(Result::Ok({{"data", ""}, {"stream", h}}));
        });
    }
    if (method == "Page.handleJavaScriptDialog") {
        if (!t->dialogReply) return fail("No dialog is showing");
        auto h = t->dialogReply;
        t->dialogReply = nullptr;
        bool accept = p.value("accept", false);
        auto text = p.value("promptText", "");
        h(accept, text);
        gBrowser.emit(t, "Page.javascriptDialogClosed", {{"result", accept}, {"userInput", text}});
        return ok();
    }
    if (method == "Page.bringToFront") { t->focus(); return ok(); }
    if (method == "Page.close") { ok(); t->close(); return; }
    if (method == "Page.getLayoutMetrics") return js(0, "__wkR.layout()", p);
    if (method == "Page.setDocumentContent") return js(0, "(document.open(), document.write(__wkP.html), document.close(), {})", p);

    // DOM
    if (method == "DOM.describeNode") return js(nodeWorld(), "__wkR.describe(__wkP)", p);
    if (method == "DOM.getDocument") return js(0, "__wkR.document(__wkP)", p);
    if (method == "DOM.getContentQuads") return js(nodeWorld(), "__wkR.quads(__wkP)", p);
    if (method == "DOM.getBoxModel") return js(nodeWorld(), "__wkR.box(__wkP)", p);
    if (method == "DOM.scrollIntoViewIfNeeded") return js(nodeWorld(), "__wkR.scroll(__wkP)", p);
    if (method == "DOM.requestNode") return js(nodeWorld(), "({ nodeId: __wkR.bid(__wkR.get(__wkP.objectId)) })", p);
    if (method == "DOM.resolveNode") {
        int tw = ctxWorld("executionContextId"), ow = nodeWorld();
        if (tw < 0) return fail("Cannot find context with specified id");
        if (tw == ow) return js(tw, "__wkR.resolve(__wkP)", p);
        // Make sure the target world's runtime (and its transfer listener) exists, then hand the node over
        // through a DOM event (shared between worlds, unlike JS objects).
        std::string tid = t->id;
        return t->call(tw, "({})", json::object(), std::nullopt, [tid, tw, ow, p, r](Result) {
            auto t = gBrowser.tab(tid);
            if (!t) return r(Result::Err("Target closed"));
            t->call(ow, "__wkR.sendXfer(__wkP)", p, std::nullopt, [tid, tw, r](Result res) {
                auto t = gBrowser.tab(tid);
                if (!res.ok || !t) return r(res.ok ? Result::Err("Target closed") : res);
                t->call(tw, "__wkR.takeXfer()", json::object(), std::nullopt, r);
            });
        });
    }
    if (method == "DOM.setFileInputFiles") {
        json q = p;
        q["files"] = json::array();
        for (auto& f : p.value("files", json::array())) {
            auto path = f.get<std::string>();
            std::ifstream in(path, std::ios::binary);
            if (!in) continue;
            std::stringstream ss;
            ss << in.rdbuf();
            auto data = base64(ss.str());
            q["files"].push_back({{"name", path.substr(path.find_last_of("/\\") + 1)}, {"type", ""}, {"data", data}});
        }
        return js(nodeWorld(), "__wkR.files(__wkP)", q);
    }
    if (method == "DOM.getFrameOwner") return fail("Frame with the given id was not found.");

    // DOM (inspector): reads, edits, and change events for sessions that enabled DOM
    if (method == "DOM.enable") { s->dom = true; t->evalJS(0, "__wkcdp.domWatch(true)"); return ok(); }
    if (method == "DOM.disable") {
        s->dom = false;
        if (!gBrowser.anyEnabled(t, &Session::dom)) t->evalJS(0, "__wkcdp.domWatch(false)");
        return ok();
    }
    if (method == "DOM.requestChildNodes") {
        // CDP answers with an empty result and delivers the children as DOM.setChildNodes, to this session.
        std::string key = Browser::sessionKey(s);
        return t->call(nodeWorld(), "__wkR.children(__wkP)", p, std::nullopt, [key, r](Result res) {
            if (!res.ok) return r(res);
            if (Session* s = gBrowser.session(key)) s->conn->event("DOM.setChildNodes", res.value, s->id);
            r(Result::Ok());
        });
    }
    if (method == "DOM.pushNodesByBackendIdsToFrontend") {
        std::string key = Browser::sessionKey(s);
        return t->call(0, "__wkR.pushPath(__wkP)", p, std::nullopt, [key, r](Result res) {
            if (!res.ok) return r(res);
            if (Session* s = gBrowser.session(key))
                for (auto& e : res.value.value("events", json::array())) s->conn->event("DOM.setChildNodes", e, s->id);
            r(Result::Ok({{"nodeIds", res.value.value("nodeIds", json::array())}}));
        });
    }
    if (method == "DOM.getNodeForLocation") { json q = p; q["frameId"] = t->id; return js(0, "__wkR.nodeAt(__wkP)", q); }
    if (method == "DOM.getOuterHTML") return js(nodeWorld(), "__wkR.outer(__wkP)", p);
    if (method == "DOM.setOuterHTML") return js(nodeWorld(), "__wkR.setOuter(__wkP)", p);
    if (method == "DOM.getAttributes") return js(nodeWorld(), "__wkR.attrs(__wkP)", p);
    if (method == "DOM.setAttributeValue") return js(nodeWorld(), "__wkR.setAttr(__wkP)", p);
    if (method == "DOM.removeAttribute") return js(nodeWorld(), "__wkR.removeAttr(__wkP)", p);
    if (method == "DOM.removeNode") return js(nodeWorld(), "__wkR.removeNode(__wkP)", p);
    if (method == "DOM.setNodeValue") return js(nodeWorld(), "__wkR.setValue(__wkP)", p);
    if (method == "DOM.querySelector") return js(nodeWorld(), "__wkR.qs(__wkP)", p);
    if (method == "DOM.querySelectorAll") return js(nodeWorld(), "__wkR.qsa(__wkP)", p);

    // CSS (inspector)
    if (method == "CSS.getComputedStyleForNode") return js(nodeWorld(), "__wkR.computed(__wkP)", p);
    if (method == "CSS.getInlineStylesForNode") return js(nodeWorld(), "__wkR.inline(__wkP)", p);
    if (method == "CSS.getMatchedStylesForNode") return js(nodeWorld(), "__wkR.matched(__wkP)", p);

    // Overlay (inspector): drawn in the page, so a screencast shows it
    if (method == "Overlay.enable") { s->overlay = true; return ok(); }
    if (method == "Overlay.disable") { s->overlay = false; return ok(); }
    if (method == "Overlay.highlightNode") return js(0, "__wkR.highlight(__wkP)", p);
    if (method == "Overlay.highlightRect") return js(0, "__wkR.highlightRect(__wkP)", p);
    if (method == "Overlay.hideHighlight") return js(0, "__wkR.unhighlight()", p);
    if (method == "Overlay.setInspectMode") return js(0, "__wkR.inspectMode(__wkP)", p);

    // Network: fetch/XHR events (from the page recorder) go to sessions that enabled Network
    if (method == "Network.enable") { s->network = true; return ok(); }
    if (method == "Network.disable") { s->network = false; return ok(); }

    // Input — like Chrome, reply once the page has handled the event.
    if (method == "Input.dispatchMouseEvent") {
        auto type = p.value("type", "");
        if (type == "mouseWheel") {
            t->castWake();
            if (t->wheel(p.value("x", 0.0), p.value("y", 0.0), p.value("deltaX", 0.0), p.value("deltaY", 0.0))) return t->flushInput([r] { r(Result::Ok()); });
            return t->call(0, "(scrollBy(__wkP.deltaX || 0, __wkP.deltaY || 0), {})", p, std::nullopt, [r](Result) { r(Result::Ok()); });
        }
        t->mouse(type, p.value("x", 0.0), p.value("y", 0.0), p.value("button", "none"), p.value("buttons", 0), p.value("clickCount", 1), p.value("modifiers", 0));
        t->castWake();
        return t->flushInput([r] { r(Result::Ok()); });
    }
    if (method == "Input.dispatchKeyEvent") {
        auto type = p.value("type", "");
        if (type == "char")
            return t->call(0, "(document.execCommand('insertText', false, __wkP.text), {})", p, std::nullopt, [r](Result) { r(Result::Ok()); });
        t->key(type, p.value("key", ""), p.value("code", ""), p.value("text", ""), p.value("unmodifiedText", ""), p.value("modifiers", 0), p.value("autoRepeat", false));
        t->castWake();
        return t->flushInput([r] { r(Result::Ok()); });
    }
    if (method == "Input.insertText") {
        t->castWake();
        return t->call(0, "(document.execCommand('insertText', false, __wkP.text), {})", p, std::nullopt, [r](Result) { r(Result::Ok()); });
    }

    // Emulation
    if (method == "Emulation.setDeviceMetricsOverride") {
        t->setViewport(p.value("width", 0.0), p.value("height", 0.0));
        t->castWake();
        t->dsf = p.value("deviceScaleFactor", 0.0);
        t->setEmulation("dpr", t->dsf > 0 ? json(t->dsf) : json(nullptr));
        return ok();
    }
    if (method == "Emulation.clearDeviceMetricsOverride") { t->dsf = 0; t->setEmulation("dpr", nullptr); return ok(); }
    if (method == "Emulation.setUserAgentOverride" || method == "Network.setUserAgentOverride") { t->setUserAgent(p.value("userAgent", "")); return ok(); }
    if (method == "Emulation.setEmulatedMedia") {
        t->setMedia(p.value("media", ""));
        for (auto& f : p.value("features", json::array())) {
            if (f.value("name", "") != "prefers-color-scheme") continue;
            auto v = f.value("value", "");
            t->setColorScheme(v);
            if (!t->nativeColorScheme()) t->setEmulation("scheme", v);
        }
        return ok();
    }
    if (method == "Emulation.setGeolocationOverride") {
        if (!p.contains("latitude")) { t->setEmulation("geo", nullptr); return ok(); }
        t->setEmulation("geo", {{"latitude", p.value("latitude", 0.0)}, {"longitude", p.value("longitude", 0.0)}, {"accuracy", p.value("accuracy", 10.0)}});
        return ok();
    }
    if (method == "Emulation.clearGeolocationOverride") { t->setEmulation("geo", nullptr); return ok(); }
    if (method == "Network.emulateNetworkConditions" || method == "Network.overrideNetworkState") {
        t->setEmulation("offline", p.value("offline", false));
        return ok();
    }
    if (method == "Network.setExtraHTTPHeaders") {
        t->extraHeaders = p.value("headers", json::object());
        return ok();
    }
    if (method == "Emulation.setScriptExecutionDisabled") { t->setJSEnabled(!p.value("value", false)); return ok(); }

    // Network (cookies only; no interception — see README)
    if (method == "Network.getCookies" || method == "Network.getAllCookies" || method == "Network.setCookies" || method == "Network.setCookie" ||
        method == "Network.deleteCookies" || method == "Network.clearBrowserCookies")
        return cookies(t->ctx, method, p, t->urlString(), r);

    ok();   // ponytail: unknown/unsupported methods are accepted as no-ops so clients keep going
}
