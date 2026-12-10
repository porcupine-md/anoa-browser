// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Platform-independent page target logic: frames, execution contexts, lifecycle events.

#include "agent/agent_script.hpp"
#include "browser.hpp"
#include "js.hpp"

std::string Tab::origin() {
    auto u = url();
    auto p = u.find("://");
    if (p == std::string::npos || startsWith(u, "file:")) return "null";
    auto end = u.find_first_of("/?#", p + 3);
    return u.substr(0, end);
}

json Tab::targetInfo() {
    json o = {{"targetId", id}, {"type", "page"}, {"title", title()}, {"url", urlString()},
              {"attached", gBrowser.isAttached(this)}, {"canAccessOpener", false}, {"browserContextId", ctx->id},
              {"anoaTabId", tabId}, {"anoaActive", gBrowser.activeTab == id}, {"anoaLoading", loading()}};
    if (!tabName.empty()) o["anoaTabName"] = tabName;
    if (!openerId.empty()) o["openerId"] = openerId;
    return o;
}

json Tab::listJSON(const std::string& host) {
    json o = {{"description", ""}, {"devtoolsFrontendUrl", ""}, {"id", id}, {"title", title()}, {"type", "page"},
              {"url", urlString()}, {"webSocketDebuggerUrl", "ws://" + host + "/devtools/page/" + id},
              {"anoaTabId", tabId}, {"anoaActive", gBrowser.activeTab == id}};
    if (!tabName.empty()) o["anoaTabName"] = tabName;
    return o;
}

json Tab::frameInfo() {
    return {{"id", id}, {"loaderId", loaderId}, {"url", urlString()}, {"domainAndRegistry", ""}, {"securityOrigin", origin()},
            {"mimeType", "text/html"}, {"secureContextType", startsWith(url(), "https:") ? "Secure" : "InsecureScheme"},
            {"crossOriginIsolatedContextType", "NotIsolated"}, {"gatedAPIFeatures", json::array()}};
}

json Tab::ctxDesc(size_t i) {
    return {{"id", ctxIds[i]}, {"origin", origin()}, {"name", worldNames[i]}, {"uniqueId", std::to_string(ctxIds[i])},
            {"auxData", {{"isDefault", i == 0}, {"type", i == 0 ? "default" : "isolated"}, {"frameId", id}}}};
}

int Tab::worldIndex(int c) {
    if (c <= 0) return -1;
    for (size_t i = 0; i < ctxIds.size(); i++) if (ctxIds[i] == c) return (int)i;
    return -1;
}

int Tab::ensureWorld(const std::string& name) {
    for (size_t i = 0; i < worldNames.size(); i++) if (worldNames[i] == name) return (int)i;
    worldNames.push_back(name);
    ctxIds.push_back(gBrowser.nextCtx());
    registerWorld(name);
    gBrowser.emit(this, "Runtime.executionContextCreated", {{"context", ctxDesc(worldNames.size() - 1)}});
    return (int)worldNames.size() - 1;
}

std::vector<std::pair<std::string, int>> Tab::allScripts() {
    std::vector<std::pair<std::string, int>> v{{std::string(kRuntimeJS) + kPageHooksJS, 0}};
    if (!emulation.empty()) v.push_back({emulationJS(emulation.dump()), 0});
    // The agent helper from the first byte, so `console`/`errors`/`network` cover the page's own load.
    v.push_back({kAgentScript, 0});
    for (auto& b : bindings) v.push_back({bindingJS(b.name, worldNames[b.world]), b.world});
    for (auto& s : scripts) v.push_back({s.source, s.world});
    return v;
}

/// Run `expr` (JS using the __wkR runtime and __wkP params) in content world `w`, decode its JSON result.
/// `fallback` is tried when `expr` does not compile (e.g. statements passed as an expression).
void Tab::call(int w, const std::string& expr, json params, std::optional<std::string> fallback, Done done) {
    json p = params.is_object() ? params : json::object();
    p["w"] = w;
    std::string body = "const __wkP = JSON.parse(__wkPj);\n" + std::string(kRuntimeJS) +
                       "\nconst __wkR = globalThis.__wkcdp; if (__wkR.w === undefined) __wkR.w = __wkP.w;\n"
                       "try { return JSON.stringify(await (" + expr + "\n)); } catch (e) { return JSON.stringify({ __error: e && e.m || String(e) }); }";
    std::string id = this->id;
    callJS(w, body, p.dump(), [id, w, expr, params, fallback, done](bool ok, std::string res, bool jsExc) {
        if (ok) {
            auto d = json::parse(res, nullptr, false);
            if (!d.is_object()) return done(Result::Err("Internal error"));
            if (d.contains("__error")) return done(Result::Err(d["__error"].get<std::string>()));
            return done(Result::Ok(d));
        }
        DLOG("js error (world %d): %s\n", w, res.c_str());
        Tab* t = gBrowser.tab(id);
        if (fallback && t) return t->call(w, *fallback, params, std::nullopt, done);
        done(Result::Err(jsExc ? res : "Execution context was destroyed."));
    });
}

void Tab::setEmulation(const std::string& key, const json& value) {
    if (value.is_null() || (value.is_boolean() && !value.get<bool>()) || (value.is_string() && value.get<std::string>().empty())) emulation.erase(key);
    else emulation[key] = value;
    applyScripts();
    evalJS(0, emulationJS(emulation.dump()));   // the current document too, not just the next one
}

void Tab::navigate(const std::string& u, const std::string& referrer, std::function<void(json)> reply) {
    auto cur = url();
    auto hash = u.find('#');
    if (hash != std::string::npos && !cur.empty() && cur.substr(0, cur.find('#')) == u.substr(0, hash)) {
        evalJS(0, "location.href = " + jsString(u));
        return reply({{"frameId", id}});
    }
    if (navReply) { auto r = navReply; navReply = nullptr; r("net::ERR_ABORTED"); }
    std::string lid = newId(), fid = id;
    pendingLoaderId = lid;
    awaitingStart = true;
    ownsLoad = false;
    navReply = [fid, lid, reply](std::optional<std::string> err) {
        json r = {{"frameId", fid}, {"loaderId", lid}};
        if (err) r["errorText"] = *err;
        reply(r);
    };
    load(u, referrer);
}

void Tab::navigateBy(std::function<void()> start, std::function<void(json)> reply) {
    if (navReply) { auto r = navReply; navReply = nullptr; r("net::ERR_ABORTED"); }
    pendingLoaderId = newId();
    awaitingStart = true;
    ownsLoad = false;
    navReply = [reply](std::optional<std::string> err) { reply(err ? json{{"errorText", *err}} : json::object()); };
    start();
}

void Tab::start() {
    if (startURL.empty()) return;
    auto u = startURL;
    startURL.clear();
    load(u, "");
}

void Tab::release() {
    if (--waiters <= 0) { waiters = 0; start(); }
}

void Tab::lifecycle(const char* name) {
    gBrowser.emit(this, "Page.lifecycleEvent", {{"frameId", id}, {"loaderId", loaderId}, {"name", name}, {"timestamp", mono()}});
    if (!casts.empty()) {   // a new document needs its mutation watch back
        evalJS(0, "globalThis.__wkcdp && __wkcdp.castWatch(true)");
        castWake();
    }
}

void Tab::domContentLoaded() {
    if (dclFired) return;
    dclFired = true;
    gBrowser.emit(this, "Page.domContentEventFired", {{"timestamp", mono()}});
    lifecycle("DOMContentLoaded");
}

// ---- platform events ----

void Tab::onProvisionalStart() {
    docStatus = 0;
    if (awaitingStart) { awaitingStart = false; ownsLoad = true; loaderId = pendingLoaderId; }
    else { ownsLoad = false; loaderId = newId(); }
    dclFired = false;
    responded = false;
    gBrowser.emit(this, "Page.frameStartedLoading", {{"frameId", id}});
    gBrowser.emit(this, "Network.requestWillBeSent", {
        {"requestId", loaderId}, {"loaderId", loaderId}, {"documentURL", urlString()}, {"frameId", id}, {"type", "Document"},
        {"request", {{"url", urlString()}, {"method", "GET"}, {"headers", json::object()}, {"initialPriority", "VeryHigh"},
                     {"referrerPolicy", "strict-origin-when-cross-origin"}}},
        {"timestamp", mono()}, {"wallTime", wallSec()}, {"initiator", {{"type", "other"}}}, {"redirectHasExtraInfo", false}});
}

void Tab::onResponse(int status, const json& headers, const std::string& mime, const std::string& rurl) {
    responded = true;
    docStatus = status;
    gBrowser.emit(this, "Network.responseReceived", {
        {"requestId", loaderId}, {"loaderId", loaderId}, {"timestamp", mono()}, {"type", "Document"}, {"frameId", id}, {"hasExtraInfo", false},
        {"response", {{"url", rurl.empty() ? urlString() : rurl}, {"status", status}, {"statusText", status == 200 ? "OK" : ""},
                      {"headers", headers.is_object() ? headers : json::object()}, {"mimeType", mime.empty() ? "text/html" : mime},
                      {"connectionReused", false}, {"connectionId", 0}, {"encodedDataLength", 0}, {"securityState", "unknown"}}}});
}

void Tab::onCommit() {
    if (ownsLoad && navReply) { auto r = navReply; navReply = nullptr; r(std::nullopt); }
    if (!responded) onResponse(200, json::object(), "", "");   // e.g. back/forward cache restores
    gBrowser.emit(this, "Runtime.executionContextsCleared", json::object());
    gBrowser.emit(this, "Page.frameNavigated", {{"frame", frameInfo()}, {"type", "Navigation"}});
    for (size_t i = 0; i < worldNames.size(); i++) {
        ctxIds[i] = gBrowser.nextCtx();
        gBrowser.emit(this, "Runtime.executionContextCreated", {{"context", ctxDesc(i)}});
    }
    lifecycle("init");
    lifecycle("commit");
    if (gBrowser.anyEnabled(this, &Session::dom)) {
        evalJS(0, "__wkcdp.domWatch(true)");
        gBrowser.emitTo(this, &Session::dom, "DOM.documentUpdated", json::object());
    }
    if (docStatus) evalJS(0, "window.__anoaDocStatus = " + std::to_string(docStatus));
    gBrowser.infoChanged(this);
}

void Tab::onFinish() {
    domContentLoaded();
    gBrowser.emit(this, "Network.loadingFinished", {{"requestId", loaderId}, {"timestamp", mono()}, {"encodedDataLength", 0}});
    gBrowser.emit(this, "Page.loadEventFired", {{"timestamp", mono()}});
    // ponytail: network idle is approximated as "right after load"; real tracking needs subresource events.
    for (auto n : {"load", "networkAlmostIdle", "networkIdle"}) lifecycle(n);
    gBrowser.emit(this, "Page.frameStoppedLoading", {{"frameId", id}});
}

void Tab::onFail(const std::string& text, bool cancelled) {
    // A failure before our load started (e.g. blocked URL) also answers Page.navigate, unless it is
    // just the previous load being cancelled by ours.
    if (navReply && (ownsLoad || (awaitingStart && !cancelled))) {
        auto r = navReply; navReply = nullptr; awaitingStart = false; r(text);
    }
    gBrowser.emit(this, "Network.loadingFailed", {{"requestId", loaderId}, {"timestamp", mono()}, {"type", "Document"},
                                                  {"errorText", text}, {"canceled", cancelled}});
    gBrowser.emit(this, "Page.frameStoppedLoading", {{"frameId", id}});
}

void Tab::onMessage(const std::string& world, const std::string& body) {
    auto b = json::parse(body, nullptr, false);
    if (!b.is_object()) return;
    size_t w = 0;
    auto from = b.value("world", world);
    for (size_t i = 0; i < worldNames.size(); i++) if (worldNames[i] == from) w = i;
    auto t = b.value("t", "");
    if (t == "dirty") castWake();
    else if (t == "dom") {
        for (auto& e : json::parse(b.value("events", "[]"), nullptr, false))
            if (e.is_array() && e.size() == 2) gBrowser.emitTo(this, &Session::dom, e[0].get<std::string>(), e[1]);
    } else if (t == "inspect") {
        gBrowser.emitTo(this, &Session::overlay, "Overlay.inspectNodeRequested", {{"backendNodeId", b.value("backendNodeId", 0)}});
    } else if (t == "net") onNet(b);
    else if (t == "dcl") domContentLoaded();
    else if (t == "console") {
        gBrowser.emit(this, "Runtime.consoleAPICalled", {
            {"type", b.value("type", "log")}, {"args", json::parse(b.value("args", "[]"), nullptr, false)},
            {"executionContextId", ctxIds[w]}, {"timestamp", wallMs()}, {"stackTrace", {{"callFrames", json::array()}}}});
    } else if (t == "exc") {
        auto d = json::parse(b.value("d", "{}"), nullptr, false);
        if (!d.is_object()) d = json::object();
        d["executionContextId"] = ctxIds[w];
        gBrowser.emit(this, "Runtime.exceptionThrown", {{"timestamp", wallMs()}, {"exceptionDetails", d}});
    } else if (t == "binding") {
        gBrowser.emit(this, "Runtime.bindingCalled", {{"name", b.value("name", "")}, {"payload", b.value("payload", "")}, {"executionContextId", ctxIds[w]}});
    } else if (t == "samedoc") {
        // A history move within the document never commits; it answers the pending navigateBy here.
        if (awaitingStart && navReply) { auto r = navReply; navReply = nullptr; awaitingStart = false; r(std::nullopt); }
        gBrowser.emit(this, "Page.navigatedWithinDocument", {{"frameId", id}, {"url", b.value("url", urlString())}, {"navigationType", b.value("type", "historyApi")}});
        gBrowser.infoChanged(this);
    }
}

void Tab::onTitle() { gBrowser.infoChanged(this); }

/// fetch/XHR seen by the page recorder, as the Network events Chrome would send (no headers or bodies: the page
/// cannot read them all, and the recorder does not keep them).
void Tab::onNet(const json& b) {
    if (!gBrowser.anyEnabled(this, &Session::network)) return;
    std::string phase = b.value("phase", ""), rid = loaderId + "." + std::to_string(b.value("id", 0));
    std::string type = b.value("kind", "") == "xhr" ? "XHR" : "Fetch";
    if (phase == "start") {
        netTypes[rid] = type;
        gBrowser.emitTo(this, &Session::network, "Network.requestWillBeSent", {
            {"requestId", rid}, {"loaderId", loaderId}, {"documentURL", urlString()}, {"frameId", id}, {"type", type},
            {"request", {{"url", b.value("url", "")}, {"method", b.value("method", "GET")}, {"headers", json::object()},
                         {"initialPriority", "High"}, {"referrerPolicy", "strict-origin-when-cross-origin"}}},
            {"timestamp", mono()}, {"wallTime", wallSec()}, {"initiator", {{"type", "script"}}}, {"redirectHasExtraInfo", false}});
        return;
    }
    auto it = netTypes.find(rid);
    if (it != netTypes.end()) { type = it->second; netTypes.erase(it); }
    if (phase == "end") {
        gBrowser.emitTo(this, &Session::network, "Network.responseReceived", {
            {"requestId", rid}, {"loaderId", loaderId}, {"timestamp", mono()}, {"type", type}, {"frameId", id}, {"hasExtraInfo", false},
            {"response", {{"url", b.value("url", "")}, {"status", b.value("status", 0)}, {"statusText", b.value("statusText", "")},
                          {"headers", json::object()}, {"mimeType", b.value("mime", "").substr(0, b.value("mime", "").find(';'))},
                          {"connectionReused", false}, {"connectionId", 0}, {"encodedDataLength", 0}, {"securityState", "unknown"}}}});
        gBrowser.emitTo(this, &Session::network, "Network.loadingFinished", {{"requestId", rid}, {"timestamp", mono()}, {"encodedDataLength", 0}});
    } else if (phase == "fail") {
        gBrowser.emitTo(this, &Session::network, "Network.loadingFailed", {
            {"requestId", rid}, {"timestamp", mono()}, {"type", type}, {"errorText", b.value("error", "net::ERR_FAILED")}, {"canceled", false}});
    }
}

void Tab::onCrash() {
    if (navReply) { auto r = navReply; navReply = nullptr; r("net::ERR_FAILED"); }
    gBrowser.emit(this, "Inspector.targetCrashed", json::object());
}

void Tab::onClosed() {
    if (navReply) { auto r = navReply; navReply = nullptr; r("net::ERR_ABORTED"); }
    gBrowser.removed(this);   // destroys this
}

/// With a CDP client attached the dialog goes to it (Page.handleJavaScriptDialog); returns false otherwise
/// so the platform shows a native one.
void Tab::onDialog(const std::string& type, const std::string& msg, const std::string& def, std::function<void(bool, std::string)> reply) {
    dialogReply = reply;
    gBrowser.emit(this, "Page.javascriptDialogOpening", {{"url", urlString()}, {"message", msg}, {"type", type}, {"hasBrowserHandler", false}, {"defaultPrompt", def}});
}

void Tab::onWindowOpen(const std::string& u) {
    gBrowser.emit(this, "Page.windowOpen", {{"url", u}, {"windowName", ""}, {"windowFeatures", json::array()}, {"userGesture", true}});
}

std::string netErrorText(long code, const std::string& domain) {
    // NSURLError codes (macOS) are also what we map WebKitGTK/soup errors onto.
    if (domain == "NSURLErrorDomain" || domain == "net") {
        switch (code) {
        case -999: return "net::ERR_ABORTED";
        case -1003: case -1006: return "net::ERR_NAME_NOT_RESOLVED";
        case -1004: return "net::ERR_CONNECTION_REFUSED";
        case -1001: return "net::ERR_TIMED_OUT";
        case -1009: return "net::ERR_INTERNET_DISCONNECTED";
        case -1005: return "net::ERR_CONNECTION_RESET";
        case -1200: case -1201: case -1202: case -1203: case -1204: case -1205: case -1206: return "net::ERR_CERT_INVALID";
        case -1000: case -1002: return "net::ERR_INVALID_URL";
        }
    }
    if (domain == "WebKitErrorDomain" && code == 102) return "net::ERR_ABORTED";   // frame load interrupted (download/policy)
    return "net::ERR_FAILED";
}

// ---------------- screencast ----------------
//
// One capture loop per tab, shared by every client casting it. A client gets a frame only while it has fewer
// than two unacked (back-pressure: a slow link lowers the frame rate instead of building a queue) and
// only if the frame differs from the last one it got — a still page encodes to the same bytes every time, so
// the check is a hash. With nothing new, captures back off to one every two seconds; input, a DOM mutation, a
// scroll or a load wakes the loop again.

namespace {
// Frames a client may have unacked. Chrome waits for each ack; over a remote link that makes every frame pay a
// full round trip (Tailscale ~40 ms) on top of the capture, so two are allowed: the next capture runs while the
// last frame is on the wire. Still back-pressure: a client that stops acking stops getting frames.
constexpr int kCastWindow = 2;

void castWatch(Tab* t, bool on) {
    t->evalJS(0, std::string("globalThis.__wkcdp && __wkcdp.castWatch(") + (on ? "true" : "false") + ")");
    if (on != t->castHeld) { t->castHeld = on; platform::busy(on); }
}

void castSchedule(Tab* t, int ms) {
    int gen = ++t->castGen;   // a later schedule supersedes this one
    std::string tid = t->id;
    platform::later(ms, [tid, gen] {
        Tab* t = gBrowser.tab(tid);
        if (!t || t->castGen != gen) return;
        std::erase_if(t->casts, [](auto& kv) { return !gBrowser.session(kv.first); });   // client gone
        if (t->casts.empty()) { castWatch(t, false); return; }
        const Tab::Cast* want = nullptr;
        for (auto& [_, c] : t->casts) if (c.inFlight < kCastWindow) { want = &c; break; }
        if (!want || t->castBusy) return;   // an ack, or the capture in flight, reschedules
        // ponytail: one capture serves every client, sized by the first one ready; per-client sizes if several
        // viewers with different limits ever matter.
        std::string fmt = want->format;
        int quality = want->quality, maxW = want->maxWidth, maxH = want->maxHeight;
        t->castBusy = true;
        t->call(0, "({ sx: scrollX, sy: scrollY, vw: innerWidth, vh: innerHeight })", json::object(), std::nullopt,
                [tid, fmt, quality, maxW, maxH](Result m) {
            Tab* t = gBrowser.tab(tid);
            if (!t) return;
            auto v = m.ok ? m.value : json::object();
            double vw = v.value("vw", 0.0), vh = v.value("vh", 0.0), scale = 1;
            if (maxW > 0 && vw > maxW) scale = std::min(scale, maxW / vw);
            if (maxH > 0 && vh > maxH) scale = std::min(scale, maxH / vh);
            json meta = {{"offsetTop", 0}, {"pageScaleFactor", 1}, {"deviceWidth", vw}, {"deviceHeight", vh},
                         {"scrollOffsetX", v.value("sx", 0.0)}, {"scrollOffsetY", v.value("sy", 0.0)}, {"timestamp", wallMs() / 1000.0}};
            t->castCapture(fmt, quality, scale, [tid, meta](bool ok, std::string data) {
                Tab* t = gBrowser.tab(tid);
                if (!t) return;
                t->castBusy = false;
                if (!ok) return castSchedule(t, 250);
                // The key covers the metadata too: on macOS a wheel scroll lands in the snapshot before scrollY
                // catches up, so the frame showing it can go out with the old offset — the next capture is the
                // same image with the right offset, and must still be sent.
                size_t h = std::hash<std::string>{}(data + meta["scrollOffsetX"].dump() + "," + meta["scrollOffsetY"].dump() + "," +
                                                       meta["deviceWidth"].dump() + "," + meta["deviceHeight"].dump());
                bool sent = false;
                for (auto& [key, c] : t->casts) {
                    if (c.inFlight >= kCastWindow || c.lastHash == h) continue;
                    Session* s = gBrowser.session(key);
                    if (!s) continue;
                    c.inFlight++;
                    c.lastHash = h;
                    s->conn->event("Page.screencastFrame", {{"data", data}, {"metadata", meta}, {"sessionId", ++t->castFrame}}, s->id);
                    sent = true;
                }
                t->castIdle = sent ? 0 : t->castIdle + 1;
                // Input, DOM mutations, scrolls and loads wake the loop at once; the back-off only guards changes
                // that announce themselves in no way (a canvas drawn on a timer, a video starting). 2 s keeps an
                // idle viewer under 2% of a core (each capture costs ~12 ms on macOS, ~40 ms under Xvfb).
                castSchedule(t, sent ? 0 : std::min(2000, 16 << std::min(t->castIdle, 7)));
            });
        });
    });
}
}  // namespace

void Tab::castStart(const std::string& sid, const Cast& c) {
    casts[sid] = c;
    castWatch(this, true);
    castWake();
}

void Tab::castStop(const std::string& sid) {
    casts.erase(sid);
    if (casts.empty()) { castGen++; castWatch(this, false); }
}

void Tab::castAck(const std::string& sid) {
    if (auto it = casts.find(sid); it != casts.end()) it->second.inFlight = std::max(0, it->second.inFlight - 1);
    if (!casts.empty()) castSchedule(this, 0);
}

void Tab::castWake() {
    if (casts.empty()) return;
    castIdle = 0;
    castSchedule(this, 0);
}
