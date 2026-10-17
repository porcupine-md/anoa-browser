// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// `anoa-engine --self-test --remote-debugging-port=0`: drives the running browser through both agent
// transports (in-process and WebSocket) and exits 0 when every step works. Used by the e2e suite to check
// the plumbing the CLI and MCP are built on.

#include <thread>

#include "../browser.hpp"
#include "transport.hpp"

static bool step(bool ok, const std::string& name, const std::string& detail = "") {
    fprintf(stderr, "%s %s%s%s\n", ok ? "ok  " : "FAIL", name.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    return ok;
}

/// Attach to the first page, evaluate, navigate and wait for its load event.
static bool exercise(AgentTransport& t, const std::string& name) {
    std::string targetId;
    for (int i = 0; i < 100 && targetId.empty(); i++) {
        auto r = t.call("Target.getTargets");
        if (r.ok)
            for (auto& ti : r.value["targetInfos"])
                if (ti.value("type", "") == "page") { targetId = ti.value("targetId", ""); break; }
        if (targetId.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!step(!targetId.empty(), name + ": page target")) return false;

    auto a = t.call("Target.attachToTarget", {{"targetId", targetId}, {"flatten", true}});
    std::string sid = a.ok ? a.value.value("sessionId", "") : "";
    if (!step(!sid.empty(), name + ": attach", a.error)) return false;

    auto e = t.call("Runtime.evaluate", {{"expression", "6 * 7"}, {"returnByValue", true}}, sid);
    if (!step(e.ok && e.value["result"].value("value", 0) == 42, name + ": Runtime.evaluate", e.ok ? e.value.dump() : e.error)) return false;

    auto en = t.call("Page.enable", json::object(), sid);
    auto nav = t.call("Page.navigate", {{"url", "data:text/html,<title>" + name + "</title>ok"}}, sid);
    if (!step(en.ok && nav.ok && !nav.value.contains("errorText"), name + ": Page.navigate", nav.ok ? nav.value.dump() : nav.error)) return false;
    bool loaded = false;
    for (json ev; !loaded && !(ev = t.nextEvent(10000)).is_null();)
        loaded = ev.value("method", "") == "Page.loadEventFired" && ev.value("sessionId", "") == sid;
    if (!step(loaded, name + ": Page.loadEventFired event")) return false;

    auto title = t.call("Runtime.evaluate", {{"expression", "document.title"}, {"returnByValue", true}}, sid);
    return step(title.ok && title.value["result"].value("value", "") == name, name + ": document.title", title.ok ? title.value.dump() : title.error);
}

void runSelfTest() {
    std::thread([] {
        bool ok = true;
        {
            InProcessTransport in;
            ok = exercise(in, "inprocess") && ok;
        }
        {
            WebSocketTransport ws;
            std::string why;
            bool c = ws.connect("127.0.0.1", gBrowser.port, gBrowser.authToken, &why);
            ok = step(c, "websocket: connect", why) && exercise(ws, "websocket") && ok;
            if (!gBrowser.authToken.empty()) {
                WebSocketTransport bad;
                WebSocketTransport::Error kind = WebSocketTransport::Error::None;
                bool rejected = !bad.connect("127.0.0.1", gBrowser.port, "wrong-token", &why, &kind) && kind == WebSocketTransport::Error::Unauthorized;
                ok = step(rejected, "websocket: wrong token rejected", why) && ok;
            }
        }
        fprintf(stderr, ok ? "SELF-TEST OK\n" : "SELF-TEST FAILED\n");
        fflush(stderr);
        platform::post([ok] { std::_Exit(ok ? 0 : 1); });
    }).detach();
}
