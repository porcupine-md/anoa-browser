// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Agent commands, ported from anoa-browser (src/agent/agent_cli.cpp). Commands print as they go; MCP gets
// the text by swapping the output streams for strings while one command runs.

#include "cli.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <sstream>
#include <thread>

#include "../common.hpp"
#include "../import/cookies_import.hpp"
#include "../net.hpp"
#include "agent_script.hpp"
#include "transport.hpp"

namespace {

// ---- output ----
thread_local std::ostream* gOut = &std::cout;
thread_local std::ostream* gErr = &std::cerr;
std::ostream& out() { return *gOut; }
std::ostream& err() { return *gErr; }

int fail(const std::string& message, int code = kFailed) {
    err() << "anoa: " << message << "\n";
    return code;
}

using Clock = std::chrono::steady_clock;
long long elapsedMs(Clock::time_point since) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count();
}
void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

std::string pad(const std::string& s, size_t width) { return s.size() >= width ? s : s + std::string(width - s.size(), ' '); }
std::string padLeft(const std::string& s, size_t width) { return s.size() >= width ? s : std::string(width - s.size(), ' ') + s; }

/// QVariant::toString-like rendering of a JSON scalar.
std::string text(const json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_null()) return "";
    if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
    if (v.is_number_float()) {
        double d = v.get<double>();
        if (d == (long long)d && d > -1e15 && d < 1e15) return std::to_string((long long)d);
        std::ostringstream o;
        o.precision(15);
        o << d;
        return o.str();
    }
    if (v.is_number()) return v.dump();
    return v.dump();
}

void printJson(const json& v) { out() << v.dump(4, ' ', false, json::error_handler_t::replace) << "\n"; }
void printCompact(const json& v) { out() << v.dump(-1, ' ', false, json::error_handler_t::replace) << "\n"; }

bool isValidTabId(const std::string& id) { return std::regex_match(id, std::regex("t[1-9][0-9]*")); }
bool isValidTabName(const std::string& n) { return std::regex_match(n, std::regex("[A-Za-z0-9][A-Za-z0-9_-]{0,31}")) && !isValidTabId(n); }

// ---- arguments ----
using Args = std::vector<std::string>;

bool takeFlag(Args& a, const std::string& name) {
    for (size_t i = 0; i < a.size(); i++)
        if (a[i] == name) { a.erase(a.begin() + i); return true; }
    return false;
}

std::string takeOption(Args& a, const std::string& name, const std::string& fallback = "") {
    std::string joined = name + "=";
    for (size_t i = 0; i < a.size(); i++)
        if (startsWith(a[i], joined)) { std::string v = a[i].substr(joined.size()); a.erase(a.begin() + i); return v; }
    for (size_t i = 0; i + 1 < a.size(); i++)
        if (a[i] == name) { std::string v = a[i + 1]; a.erase(a.begin() + i, a.begin() + i + 2); return v; }
    return fallback;
}

std::string join(const Args& a, const std::string& sep) {
    std::string s;
    for (size_t i = 0; i < a.size(); i++) s += (i ? sep : "") + a[i];
    return s;
}

int toInt(const std::string& s, int fallback = 0) {
    char* end = nullptr;
    long v = strtol(s.c_str(), &end, 10);
    return end && *end == 0 && !s.empty() ? (int)v : fallback;
}

std::string withScheme(const std::string& url) {
    return url.find("://") == std::string::npos && !startsWith(url, "about:") && !startsWith(url, "data:") ? "https://" + url : url;
}

// ---- a synchronous view of the browser ----

class Session {
public:
    std::unique_ptr<AgentTransport> t;
    std::string host;
    int port = 0;
    std::string token;              // the browser's --auth-token, when this command was given it
    std::string tabId;              // anoa id (t1, t2, …) of the tab attached to
    std::string targetId;           // its CDP target id
    bool tabChosen = false;         // --tab named it (rather than "the active one")
    std::string sid, why;
    bool tabNotFound = false;

    bool attach(const std::string& tabFilter) {
        auto r = t->call("Target.getTargets");
        if (!r.ok) { why = r.error; return false; }
        json pages = json::array();
        for (auto& ti : r.value["targetInfos"]) if (ti.value("type", "") == "page") pages.push_back(ti);
        if (pages.empty()) { why = "no page targets"; return false; }
        int chosen = -1;
        if (!tabFilter.empty()) {
            std::string known;
            for (size_t i = 0; i < pages.size(); i++) {
                auto id = pages[i].value("anoaTabId", ""), name = pages[i].value("anoaTabName", "");
                if (id == tabFilter || (!name.empty() && name == tabFilter)) { chosen = (int)i; break; }
                known += (known.empty() ? "" : ", ") + (name.empty() ? id : name + " (" + id + ")");
            }
            if (chosen < 0) {
                tabNotFound = true;
                why = "no tab " + tabFilter + " at " + host + ":" + std::to_string(port) + " (saw: " + (known.empty() ? "none" : known) + ")";
                return false;
            }
        } else {
            for (size_t i = 0; i < pages.size(); i++) if (pages[i].value("anoaActive", false)) { chosen = (int)i; break; }
            if (chosen < 0) chosen = 0;
        }
        tabId = pages[chosen].value("anoaTabId", "");
        targetId = pages[chosen].value("targetId", "");
        tabChosen = !tabFilter.empty();
        auto a = t->call("Target.attachToTarget", {{"targetId", pages[chosen].value("targetId", "")}, {"flatten", true}});
        if (!a.ok) { why = a.error; return false; }
        sid = a.value.value("sessionId", "");
        return true;
    }

    Result send(const std::string& method, const json& params = json::object()) { return t->call(method, params, sid, 30000); }

    Result call(const std::string& method, const json& params = json::object()) {
        // Input sent before the page has painted can be dropped; two animation frames is "painted", the
        // timeout covers a page that never paints (from anoa-browser). Once per document: after that the wait
        // only slowed every click by two frames (~40 ms) and throttled a stream of input to 25 Hz.
        if (startsWith(method, "Input."))
            send("Runtime.evaluate", {{"expression", "window.__anoa && __anoa.painted ? 0 : new Promise(r => { requestAnimationFrame(() => "
                                                     "requestAnimationFrame(() => { if (window.__anoa) __anoa.painted = true; r(); })); setTimeout(r, 250); })"},
                                      {"awaitPromise", true}});
        return send(method, params);
    }

    bool helperIsPresent() {
        auto r = call("Runtime.evaluate", {{"expression", "!!(window.__anoa && window.__anoa.v === " + std::to_string(kAgentScriptVersion) + ")"},
                                           {"returnByValue", true}});
        return r.ok && r.value["result"].value("value", false);
    }

    /// The helper lives in the document, so every navigation takes it away; ask before trusting a flag.
    bool installScript() {
        if (installed_ && helperIsPresent()) return true;
        installed_ = false;
        auto r = call("Runtime.evaluate", {{"expression", kAgentScript}, {"returnByValue", true}});
        installed_ = r.ok && !r.value.contains("exceptionDetails");
        return installed_;
    }

    Result evaluateHandle(const std::string& expr) {
        installScript();
        return call("Runtime.evaluate", {{"expression", expr}});
    }

    /// Runtime.evaluate by value with the helper installed. An exception is reported through `error`.
    json evaluate(const std::string& expr, std::string* error) {
        if (!installScript()) { if (error) *error = "could not install the page helper"; return nullptr; }
        auto r = call("Runtime.evaluate", {{"expression", expr}, {"returnByValue", true}, {"awaitPromise", true}});
        if (!r.ok) { if (error) *error = r.error; return nullptr; }
        if (r.value.contains("exceptionDetails")) {
            if (error) {
                auto& d = r.value["exceptionDetails"];
                *error = d.contains("exception") && d["exception"].contains("description") ? d["exception"]["description"].get<std::string>()
                                                                                           : d.value("text", "evaluation failed");
            }
            return nullptr;
        }
        auto& res = r.value["result"];
        return res.contains("value") ? res["value"] : json(nullptr);
    }

private:
    bool installed_ = false;
};

void printSnapshot(const json& snap) {
    out() << snap.value("title", "") << "\n" << snap.value("url", "") << "\n";
    auto heads = snap.value("headings", json::array());
    if (!heads.empty()) {
        out() << "\n";
        for (auto& h : heads) out() << std::string(2 * h.value("level", 1), ' ') << h.value("text", "") << "\n";
    }
    auto els = snap.value("elements", json::array());
    out() << "\n" << els.size() << " interactive element" << (els.size() == 1 ? "" : "s") << "\n";
    for (auto& e : els) {
        std::string line = "  " + pad(e.value("ref", ""), 5) + "  " + pad(e.value("role", ""), 9);
        auto name = e.value("name", "");
        if (!name.empty()) line += "  " + name;
        auto st = e.value("state", json::array());
        if (!st.empty()) {
            std::string bits;
            for (auto& b : st) bits += (bits.empty() ? "" : " ") + text(b);
            line += "  [" + bits + "]";
        }
        // An unnamed element would end in column padding: tokens for nothing, and MCP (which trims) would differ.
        line.erase(line.find_last_not_of(' ') + 1);
        out() << line << "\n";
    }
}

// ---- commands ----

int cmdUpload(Session& s, Args a, bool json_) {
    if (a.size() < 2) return fail("upload needs a target and a file — try: anoa upload @e2 ./report.pdf", kUsage);
    std::string target = a.front();
    a.erase(a.begin());
    json files = json::array();
    for (auto& p : a) {
        std::ifstream f(p);
#ifdef _WIN32
        char buf[_MAX_PATH];
        if (!f || !_fullpath(buf, p.c_str(), sizeof buf)) return fail("no such file: " + p);
#else
        char buf[PATH_MAX];
        if (!f || !realpath(p.c_str(), buf)) return fail("no such file: " + p);
#endif
        files.push_back(std::string(buf));
    }
    auto h = s.evaluateHandle("__anoa.resolve(" + jsString(target) + ")");
    std::string objectId = h.ok ? h.value["result"].value("objectId", "") : "";
    if (objectId.empty()) return fail("no element for " + target);
    auto set = s.call("DOM.setFileInputFiles", {{"objectId", objectId}, {"files", files}});
    if (!set.ok) return fail("upload failed: " + set.error);
    if (json_) printCompact({{"target", target}, {"files", files}});
    else out() << "uploaded " << files.size() << " file(s) to " << target << "\n";
    return kOk;
}

int cmdTab(Session& s, Args a, bool json_) {
    const std::string usage = "tab needs a subcommand: new, list, close or select";
    if (a.empty()) return fail(usage, kUsage);
    std::string sub = a.front();
    a.erase(a.begin());

    if (sub == "new") {
        bool isolated = takeFlag(a, "--isolated");
        std::string profile = takeOption(a, "--profile"), name = takeOption(a, "--name");
        if (!name.empty() && !isValidTabName(name))
            return fail("--name takes letters, digits, - and _ (max 32) and cannot look like an id: '" + name + "'", kUsage);
        if (isolated && !profile.empty()) return fail("--profile and --isolated cannot be combined", kUsage);
        // Opened in the background: the active tab stays where the user left it.
        json p = {{"url", a.empty() ? "about:blank" : withScheme(a.front())}, {"background", true}};
        if (!profile.empty()) p["anoaProfile"] = profile;
        if (isolated) p["anoaIsolated"] = true;
        if (!name.empty()) p["anoaName"] = name;
        auto r = s.call("Target.createTarget", p);
        if (!r.ok) return fail("could not open a tab: " + r.error);
        std::string targetId = r.value.value("targetId", ""), tabId;
        auto listed = s.call("Target.getTargets");
        for (auto& ti : listed.value.value("targetInfos", json::array()))
            if (ti.value("targetId", "") == targetId) tabId = ti.value("anoaTabId", "");
        // Loaded before the id comes back, as `open` is: the next command on this tab (a snapshot, a cookie
        // scoped to its page) must not meet the empty document the tab starts with.
        if (!a.empty()) {
            auto at = s.t->call("Target.attachToTarget", {{"targetId", targetId}, {"flatten", true}});
            std::string sid = at.value.value("sessionId", "");
            auto start = Clock::now();
            while (at.ok && elapsedMs(start) < 15000) {
                auto v = s.t->call("Runtime.evaluate", {{"expression", "location.href !== 'about:blank' && document.readyState === 'complete'"},
                                                        {"returnByValue", true}}, sid, 5000);
                if (v.ok && v.value["result"].value("value", false)) break;
                sleepMs(20);
            }
            if (at.ok) s.t->call("Target.detachFromTarget", {{"sessionId", sid}});
        }
        if (json_) {
            json o = {{"tab", tabId}, {"targetId", targetId}};
            if (!name.empty()) o["name"] = name;
            printCompact(o);
        } else out() << (name.empty() ? tabId : name) << "\n";
        return kOk;
    }

    if (sub == "list") {
        auto r = s.call("Target.getTargets");
        if (!r.ok) return fail("could not list tabs: " + r.error);
        auto infos = r.value.value("targetInfos", json::array());
        if (json_) {
            json rows = json::array();
            for (auto& ti : infos)
                rows.push_back({{"tab", ti.value("anoaTabId", "")}, {"name", ti.contains("anoaTabName") ? ti["anoaTabName"] : json(nullptr)},
                                {"active", ti.value("anoaActive", false)}, {"url", ti.value("url", "")}, {"title", ti.value("title", "")},
                                {"profile", ti.value("browserContextId", "")}});
            printCompact(rows);
            return kOk;
        }
        for (auto& ti : infos) {
            out() << ti.value("anoaTabId", "") << (ti.value("anoaActive", false) ? " * " : "   ");
            auto n = ti.value("anoaTabName", "");
            if (!n.empty()) out() << n << " ";
            out() << ti.value("url", "");
            auto title = ti.value("title", "");
            if (!title.empty()) out() << " - " << title;
            out() << "\n";
        }
        return kOk;
    }

    if (sub == "close" || sub == "select") {
        if (a.empty()) return fail("tab " + sub + " needs an id — try: anoa tab " + sub + " t2", kUsage);
        std::string tabId = a.front();
        if (!isValidTabId(tabId) && !isValidTabName(tabId)) return fail("tab takes an id like t1 or a name, not '" + tabId + "'", kUsage);
        auto listed = s.call("Target.getTargets");
        std::string targetId;
        int pages = 0;
        for (auto& ti : listed.value.value("targetInfos", json::array())) {
            if (ti.value("type", "") == "page") pages++;
            if (ti.value("anoaTabId", "") == tabId || ti.value("anoaTabName", "") == tabId) targetId = ti.value("targetId", "");
        }
        if (targetId.empty()) return fail("no tab " + tabId + " — try: anoa tab list");
        if (sub == "select") {
            auto r = s.call("Target.activateTarget", {{"targetId", targetId}});
            return r.ok ? kOk : fail("could not select " + tabId + ": " + r.error);
        }
        if (pages <= 1) return fail(tabId + " is the only tab; stop the browser instead");
        auto r = s.call("Target.closeTarget", {{"targetId", targetId}});
        if (!r.ok) return fail("could not close " + tabId + ": " + r.error);
        return kOk;
    }
    return fail(usage, kUsage);
}

int cmdOpen(Session& s, Args a, bool json_) {
    if (a.empty()) return fail("open needs a url — try: anoa open example.com", kUsage);
    auto r = s.call("Page.navigate", {{"url", withScheme(a.front())}});
    if (!r.ok) return fail("navigate failed: " + r.error);
    if (r.value.contains("errorText")) return fail("navigate failed: " + r.value["errorText"].get<std::string>());
    // Poll rather than subscribe: a one-shot process may have missed the load event already.
    auto start = Clock::now();
    std::string e;
    while (elapsedMs(start) < 15000) {
        if (s.evaluate("document.readyState", &e) == "complete") break;
        sleepMs(20);
    }
    auto info = s.evaluate("__anoa.info()", &e);
    if (json_) printJson(info);
    else out() << info.value("title", "") << "\n" << info.value("url", "") << "\n";
    return kOk;
}

int cmdSnapshot(Session& s, Args a, bool json_) {
    bool interactive = takeFlag(a, "-i") || takeFlag(a, "--interactive");
    std::string e;
    auto v = s.evaluate(std::string("__anoa.snapshot(") + (interactive ? "true" : "false") + ")", &e);
    if (v.is_null()) return fail(e.empty() ? "snapshot failed" : e);
    if (json_) printJson(v); else printSnapshot(v);
    return kOk;
}

int mouseClick(Session& s, double x, double y) {
    json p = {{"x", x}, {"y", y}, {"button", "left"}, {"clickCount", 1}, {"type", "mousePressed"}, {"buttons", 1}};
    auto r = s.call("Input.dispatchMouseEvent", p);
    if (r.ok) { p["type"] = "mouseReleased"; p["buttons"] = 0; r = s.call("Input.dispatchMouseEvent", p); }
    return r.ok ? kOk : fail("click failed: " + r.error);
}

int cmdClick(Session& s, Args a, bool json_) {
    if (a.empty()) return fail("click needs a ref or selector — try: anoa click @e2", kUsage);
    std::string e;
    auto v = s.evaluate("__anoa.clickPoint(" + jsString(a.front()) + ")", &e);
    if (v.is_null()) return fail(e.empty() ? "click failed" : e);
    if (v.contains("error")) {
        auto kind = v.value("error", "");
        if (kind == "covered") {
            auto by = v.value("covered_by", json::object());
            return fail(a.front() + " is covered by <" + by.value("tag", "") + "> " + by.value("name", "") + " — dismiss it, then re-snapshot");
        }
        return fail(kind);
    }
    // A real input event, not element.click(): hit-tested like a user's click.
    if (int rc = mouseClick(s, v.value("x", 0.0), v.value("y", 0.0))) return rc;
    if (json_) printJson(v.value("el", json::object()));
    else out() << "clicked " << a.front() << "\n";
    return kOk;
}

int cmdFill(Session& s, Args a, bool json_) {
    if (a.size() < 2) return fail("fill needs a target and a value — try: anoa fill @e3 \"text\"", kUsage);
    std::string e;
    auto v = s.evaluate("__anoa.fill(" + jsString(a[0]) + ", " + jsString(a[1]) + ")", &e);
    if (v.is_object() && v.contains("error")) return fail(v.value("error", ""));
    if (v.is_null()) return fail(e.empty() ? "fill failed" : e);
    if (json_) printJson(v.value("el", json::object()));
    else out() << "filled " << a[0] << "\n";
    return kOk;
}

int cmdType(Session& s, Args a) {
    if (a.empty()) return fail("type needs text", kUsage);
    auto r = s.call("Input.insertText", {{"text", join(a, " ")}});
    return r.ok ? kOk : fail("type failed: " + r.error);
}

int cmdPress(Session& s, Args a) {
    if (a.empty()) return fail("press needs a key — e.g. Enter, Tab, ArrowDown", kUsage);
    static const std::map<std::string, int> codes = {{"Enter", 13}, {"Tab", 9}, {"Escape", 27}, {"Backspace", 8}, {"Delete", 46},
                                                     {"ArrowUp", 38}, {"ArrowDown", 40}, {"ArrowLeft", 37}, {"ArrowRight", 39},
                                                     {"Home", 36}, {"End", 35}, {"PageUp", 33}, {"PageDown", 34}};
    std::string key = a.front();
    json p = {{"key", key}, {"code", key}, {"type", "rawKeyDown"}};
    if (codes.count(key)) { p["windowsVirtualKeyCode"] = codes.at(key); p["nativeVirtualKeyCode"] = codes.at(key); }
    else if (key.size() == 1) { p["type"] = "keyDown"; p["text"] = key; p["code"] = isalpha((unsigned char)key[0]) ? std::string("Key") + (char)toupper(key[0]) : key; }
    auto r = s.call("Input.dispatchKeyEvent", p);
    if (r.ok) { p["type"] = "keyUp"; p.erase("text"); r = s.call("Input.dispatchKeyEvent", p); }
    return r.ok ? kOk : fail("press failed: " + r.error);
}

int cmdGet(Session& s, Args a, bool json_) {
    if (a.empty()) return fail("get needs a property: text, html, value, attr, title or url", kUsage);
    std::string what = a.front();
    a.erase(a.begin());
    std::string e;
    json v;
    if (what == "attr") {
        if (a.size() < 2) return fail("get attr needs a target and an attribute name", kUsage);
        v = s.evaluate("__anoa.attr(" + jsString(a[0]) + ", " + jsString(a[1]) + ")", &e);
    } else if (what == "title" || what == "url") {
        auto info = s.evaluate("__anoa.info()", &e);
        v = info.is_object() ? json{{"value", info.value(what, "")}} : json(nullptr);
    } else {
        v = s.evaluate("__anoa.get(" + jsString(what) + ", " + (a.empty() ? std::string("null") : jsString(a[0])) + ")", &e);
    }
    if (v.is_object() && v.contains("error")) return fail(v.value("error", ""));
    if (v.is_null()) return fail(e.empty() ? "get failed" : e);
    if (json_) printJson(v); else out() << text(v.value("value", json(nullptr))) << "\n";
    return kOk;
}

int cmdEval(Session& s, Args a, bool json_) {
    if (a.empty()) return fail("eval needs an expression", kUsage);
    std::string e;
    auto v = s.evaluate(join(a, " "), &e);
    if (!e.empty()) return fail(e);
    if (json_ || v.is_object() || v.is_array()) printJson(v.is_object() || v.is_array() ? v : json{{"value", v}});
    else out() << text(v) << "\n";
    return kOk;
}

/// The engine's own "a navigation is in flight" for the attached tab (false where it is not reported).
bool engineLoading(Session& s) {
    auto r = s.call("Target.getTargetInfo", {{"targetId", s.targetId}});
    return r.ok && r.value.value("targetInfo", json::object()).value("anoaLoading", false);
}

int cmdWait(Session& s, Args a) {
    int budget = toInt(takeOption(a, "--timeout", "15000"), 15000);
    std::string state = takeOption(a, "--state"), txt = takeOption(a, "--text"), url = takeOption(a, "--url"), fn = takeOption(a, "--fn");
    std::string selector = takeOption(a, "--selector"), msText = takeOption(a, "--ms");
    bool loadFlag = takeFlag(a, "--load");
    bool netIdleFlag = takeFlag(a, "--network-idle");
    std::string netIdleMs = netIdleFlag ? takeOption(a, "--network-idle-ms", "500") : "";
    bool downloadFlag = takeFlag(a, "--download");
    // A bare positional is a duration if numeric, a selector otherwise.
    if (!a.empty() && selector.empty() && msText.empty()) {
        if (toInt(a.front(), INT_MIN) != INT_MIN) msText = a.front(); else selector = a.front();
        a.erase(a.begin());
    }
    bool load = loadFlag || (!netIdleFlag && !downloadFlag && selector.empty() && msText.empty() && txt.empty() && url.empty() && fn.empty());

    if (downloadFlag) {
        auto start = Clock::now();
        while (elapsedMs(start) < budget) {
            auto r = s.call("Anoa.getDownloads");
            if (!r.ok) return fail("could not read downloads");
            bool busy = false;
            for (auto& d : r.value.value("downloads", json::array())) if (d.value("state", "") == "in_progress") busy = true;
            if (!busy) return kOk;   // nothing in progress (or nothing at all) is done
            sleepMs(100);
        }
        return fail("timed out after " + std::to_string(budget) + "ms waiting for downloads");
    }
    if (!msText.empty()) { sleepMs(toInt(msText)); return kOk; }

    std::string probe, what, e, loadMovedProbe = "false";
    if (netIdleFlag) {
        // Quiet since the later of the last request and this wait: a request the page makes just after the click
        // that preceded the wait (a debounced search, a delayed fetch) still counts.
        auto since = s.evaluate("Date.now()", &e);
        int idleMs = toInt(netIdleMs, 500);
        probe = "(__anoa.inflight === 0 && Date.now() - Math.max(__anoa.lastNet, " + text(since) + ") >= " + std::to_string(idleMs) + ")";
        what = "the network to go quiet for " + netIdleMs + "ms";
    } else if (load) {
        // An already-loaded page is watched for a transition first; otherwise `wait --load` right after
        // a navigating click would return on the old document. The engine says when a navigation is in flight:
        // while it is still provisional (DNS, TLS, a redirect, a slow server) the old document is complete at
        // the old URL, so the page alone cannot tell, and a slow site made this return too early.
        loadFlag = true;
        auto before = s.evaluate("__anoa.info()", &e);
        std::string startUrl = before.value("url", "");
        if (before.value("ready", "") == "complete") {
            auto settle = Clock::now();
            bool moved = false;
            while (elapsedMs(settle) < 1500 && !moved) {
                auto now = s.evaluate("__anoa.info()", &e);
                moved = !now.is_object() || now.value("url", "") != startUrl || now.value("ready", "") != "complete" || engineLoading(s);
                if (!moved) sleepMs(80);
            }
            if (!moved) return kOk;
        }
        // Done when the document is complete and the engine says no navigation is in flight — or the URL has moved
        // on and the new document is complete (the navigation has committed; a resource still streaming after the
        // load must not keep the command waiting to the timeout).
        probe = "document.readyState === 'complete' && location.href !== " + jsString(startUrl);
        loadMovedProbe = probe;
        probe = "document.readyState === 'complete'";
        what = "the page to finish loading";
    } else if (!txt.empty()) { probe = "__anoa.hasText(" + jsString(txt) + ").found"; what = "the text \"" + txt + "\""; }
    else if (!url.empty()) { probe = "location.href.includes(" + jsString(url) + ")"; what = "the url to contain \"" + url + "\""; }
    else if (!fn.empty()) { probe = "!!(" + fn + ")"; what = "the condition"; }
    else if (state == "hidden") { probe = "__anoa.isHidden(" + jsString(selector) + ").hidden"; what = selector + " to disappear"; }
    else { probe = "__anoa.exists(" + jsString(selector) + ").found"; what = selector + " to appear"; }

    auto start = Clock::now();
    while (elapsedMs(start) < budget) {
        auto v = s.evaluate(probe, &e);   // a throwing --fn means "not yet"
        if (v.is_boolean() && v.get<bool>()) {
            if (!loadFlag || !engineLoading(s)) return kOk;
            auto moved = s.evaluate(loadMovedProbe, &e);
            if (moved.is_boolean() && moved.get<bool>()) return kOk;
        }
        sleepMs(100);
    }
    return fail("timed out after " + std::to_string(budget) + "ms waiting for " + what);
}

int cmdScroll(Session& s, Args a) {
    int dy = 400;
    if (takeFlag(a, "--up")) dy = -400;
    auto by = takeOption(a, "--by");
    if (!by.empty()) dy = toInt(by, dy);
    if (takeFlag(a, "--top")) dy = -1000000;
    if (takeFlag(a, "--bottom")) dy = 1000000;
    std::string e;
    s.evaluate("__anoa.scroll(0, " + std::to_string(dy) + ")", &e);
    return e.empty() ? kOk : fail(e);
}

int cmdHistory(Session& s, const std::string& verb) {
    if (verb == "reload") {
        auto r = s.call("Page.reload");
        return r.ok ? kOk : fail("reload failed: " + r.error);
    }
    auto h = s.call("Page.getNavigationHistory");
    if (!h.ok) return fail("history unavailable: " + h.error);
    auto entries = h.value.value("entries", json::array());
    int cur = h.value.value("currentIndex", -1), target = cur + (verb == "back" ? -1 : 1);
    if (cur < 0 || target < 0 || target >= (int)entries.size()) return fail("no " + verb + " entry");
    auto r = s.call("Page.navigateToHistoryEntry", {{"entryId", entries[target].value("id", 0)}});
    if (!r.ok) return fail(verb + " failed: " + r.error);
    // Chromium answers before the history move has happened; return once the page is the entry we asked for.
    std::string want = entries[target].value("url", ""), e;
    auto start = Clock::now();
    while (!want.empty() && elapsedMs(start) < 10000) {
        auto v = s.evaluate("location.href === " + jsString(want) + " && document.readyState !== 'loading'", &e);
        if (v.is_boolean() && v.get<bool>()) break;
        sleepMs(50);
    }
    return kOk;
}

int writeDecoded(const std::string& path, const std::string& b64, const char* what) {
    std::string bytes = unbase64(b64);
    if (bytes.empty()) return fail(std::string(what) + " came back empty");
    std::ofstream f(path, std::ios::binary);
    if (!f) return fail("cannot write " + path);
    f.write(bytes.data(), (std::streamsize)bytes.size());
    out() << path << " (" << bytes.size() << " bytes)\n";
    return kOk;
}

int cmdScreenshot(Session& s, Args a) {
    bool full = takeFlag(a, "--full");
    std::string path = a.empty() ? "screenshot.png" : a.front();
    json p = {{"format", "png"}};
    if (full) p["captureBeyondViewport"] = true;
    auto r = s.call("Page.captureScreenshot", p);
    if (!r.ok) return fail("screenshot failed: " + r.error);
    return writeDecoded(path, r.value.value("data", ""), "screenshot");
}

int cmdPdf(Session& s, Args a) {
    std::string path = a.empty() ? "page.pdf" : a.front();
    auto r = s.call("Page.printToPDF");
    if (!r.ok) return fail("pdf failed: " + r.error);
    return writeDecoded(path, r.value.value("data", ""), "pdf");
}

/// Reads another browser's store here, on this machine, and sets the cookies through CDP like `cookies set` does.
int cmdCookiesImport(Session& s, Args a, bool json_) {
    std::string from = takeOption(a, "--from-profile"), domain = takeOption(a, "--domain");
    if (a.size() != 1) return fail("cookies import takes one browser: chrome, chromium, edge, brave, firefox or safari", kUsage);
    cookieimport::Report rep;
    std::string e;
    if (!cookieimport::importCookies(a[0], from, domain, &rep, &e)) return fail(e, startsWith(e, "unknown browser") ? kUsage : kFailed);
    // In batches; Chromium (WebView2) fails a whole Network.setCookies call over one cookie it refuses, so a refused
    // batch is retried one cookie at a time to find it.
    const size_t kBatch = 200;
    for (size_t i = 0; i < rep.cookies.size(); i += kBatch) {
        json batch = json::array();
        for (size_t j = i; j < std::min(rep.cookies.size(), i + kBatch); j++) batch.push_back(cookieimport::toCdp(rep.cookies[j]));
        if (s.call("Network.setCookies", {{"cookies", batch}}).ok) continue;
        for (auto& c : batch) if (!s.call("Network.setCookies", {{"cookies", json::array({c})}}).ok) rep.rejected++;
    }
    if (json_) printJson(cookieimport::toJson(rep));
    else out() << cookieimport::summary(rep);
    if ((int)rep.cookies.size() == rep.rejected && (rep.undecryptable || rep.rejected)) return fail("no cookie could be imported");
    return kOk;
}

int cmdCookies(Session& s, Args a, bool json_) {
    std::string action = a.empty() ? "get" : a.front();
    if (!a.empty()) a.erase(a.begin());
    if (action == "list") action = "get";
    if (action == "import") return cmdCookiesImport(s, a, json_);
    if (action == "clear") {
        auto r = s.call("Network.clearBrowserCookies");
        return r.ok ? kOk : fail("clear failed: " + r.error);
    }
    if (action == "set") {
        std::string urlOpt = takeOption(a, "--url");
        if (a.size() < 2) return fail("cookies set needs a name and a value", kUsage);
        std::string e;
        auto info = s.evaluate("__anoa.info()", &e);
        auto r = s.call("Network.setCookie", {{"name", a[0]}, {"value", a[1]}, {"url", urlOpt.empty() ? info.value("url", "") : urlOpt}});
        if (!r.ok) return fail("set failed: " + r.error);
        if (!r.value.value("success", true)) return fail("the browser refused the cookie");
        out() << "set " << a[0] << "\n";
        return kOk;
    }
    if (action != "get") return fail("cookies takes get, set, clear or import", kUsage);
    auto r = s.call("Network.getCookies");
    if (!r.ok) return fail("cookies failed: " + r.error);
    auto cookies = r.value.value("cookies", json::array());
    if (json_) printJson({{"cookies", cookies}, {"count", cookies.size()}});
    else {
        for (auto& c : cookies) out() << pad(c.value("domain", ""), 28) << "  " << c.value("name", "") << "=" << c.value("value", "").substr(0, 60) << "\n";
        if (cookies.empty()) out() << "no cookies\n";
    }
    return kOk;
}

int cmdStorage(Session& s, Args a, bool json_) {
    if (a.empty()) return fail("storage needs an area: local or session", kUsage);
    std::string area = a.front();
    a.erase(a.begin());
    if (area != "local" && area != "session") return fail("storage area must be local or session", kUsage);
    std::string action = "get", key;
    std::optional<std::string> value;
    if (!a.empty()) {
        if (a.front() == "get" || a.front() == "set" || a.front() == "clear" || a.front() == "remove") { action = a.front(); a.erase(a.begin()); }
        if (!a.empty()) { key = a.front(); a.erase(a.begin()); }
        if (!a.empty()) { value = a.front(); a.erase(a.begin()); }
    }
    if (action == "set" && (key.empty() || !value)) return fail("storage set needs a key and a value", kUsage);
    std::string e;
    auto v = s.evaluate("__anoa.storage(" + jsString(area) + ", " + jsString(action) + ", " + (key.empty() ? "null" : jsString(key)) + ", " +
                            (value ? jsString(*value) : "null") + ")", &e);
    if (v.is_null()) return fail(e.empty() ? "storage failed" : e);
    if (json_) printJson(v);
    else if (v.contains("items")) {
        auto items = v["items"];
        for (auto& [k, val] : items.items()) out() << pad(k, 24) << "  " << text(val).substr(0, 80) << "\n";
        if (items.empty()) out() << "empty\n";
    } else if (v.contains("value")) out() << text(v["value"]) << "\n";
    else out() << "ok\n";
    return kOk;
}

// A preset is the user agent as well as the screen: sites pick their mobile layout from the UA. Desktop presets
// clear the override back to the engine's own.
constexpr const char* kIPhoneUA =
    "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1";
constexpr const char* kIPadUA =
    "Mozilla/5.0 (iPad; CPU OS 17_5 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1";
constexpr const char* kPixelUA =
    "Mozilla/5.0 (Linux; Android 14; Pixel 7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Mobile Safari/537.36";
struct DevicePreset { const char* name; int width, height; double scale; bool mobile; const char* ua; };
const DevicePreset kDevices[] = {
    {"iphone-se", 375, 667, 2.0, true, kIPhoneUA}, {"iphone-14", 390, 844, 3.0, true, kIPhoneUA},
    {"iphone-14-pro-max", 430, 932, 3.0, true, kIPhoneUA}, {"pixel-7", 412, 915, 2.625, true, kPixelUA},
    {"ipad", 810, 1080, 2.0, true, kIPadUA}, {"ipad-pro", 1024, 1366, 2.0, true, kIPadUA},
    {"desktop", 1280, 720, 1.0, false, ""}, {"desktop-hidpi", 1440, 900, 2.0, false, ""},
};

std::string num(double d) { return text(json(d)); }

int applyViewport(Session& s, int w, int h, double scale, bool mobile) {
    auto r = s.call("Emulation.setDeviceMetricsOverride", {{"width", w}, {"height", h}, {"deviceScaleFactor", scale}, {"mobile", mobile}});
    if (!r.ok) return fail("viewport failed: " + r.error);
    out() << w << "x" << h << " @" << num(scale) << (mobile ? " mobile" : "") << "\n";
    return kOk;
}

int cmdSet(Session& s, Args a) {
    if (a.empty()) return fail("set takes viewport, device, geo, offline, headers or media", kUsage);
    std::string what = a.front();
    a.erase(a.begin());
    if (what == "viewport") {
        if (a.size() < 2) return fail("set viewport needs a width and a height", kUsage);
        double scale = a.size() > 2 ? atof(a[2].c_str()) : 1.0;
        return applyViewport(s, toInt(a[0]), toInt(a[1]), scale > 0 ? scale : 1.0, false);
    }
    if (what == "device") {
        if (a.empty()) {
            for (auto& d : kDevices) out() << "  " << pad(d.name, 20) << "  " << d.width << "x" << d.height << " @" << num(d.scale) << "\n";
            return kOk;
        }
        std::string want = a.front();
        for (auto& c : want) c = c == ' ' ? '-' : (char)tolower(c);
        for (auto& d : kDevices) {
            if (want != d.name) continue;
            auto ua = s.call("Emulation.setUserAgentOverride", {{"userAgent", d.ua}});
            if (!ua.ok) return fail("user agent failed: " + ua.error);
            return applyViewport(s, d.width, d.height, d.scale, d.mobile);
        }
        return fail("no device preset '" + a.front() + "' — run `anoa set device` for the list");
    }
    if (what == "geo") {
        if (a.size() < 2) return fail("set geo needs a latitude and a longitude", kUsage);
        auto r = s.call("Emulation.setGeolocationOverride", {{"latitude", atof(a[0].c_str())}, {"longitude", atof(a[1].c_str())}, {"accuracy", 10}});
        return r.ok ? kOk : fail("geo failed: " + r.error);
    }
    if (what == "offline") {
        bool on = a.empty() || a.front() != "off";
        auto r = s.call("Network.emulateNetworkConditions", {{"offline", on}, {"latency", 0}, {"downloadThroughput", -1}, {"uploadThroughput", -1}});
        if (!r.ok) return fail("offline failed: " + r.error);
        out() << (on ? "offline" : "online") << "\n";
        return kOk;
    }
    if (what == "headers") {
        if (a.empty()) return fail("set headers needs a JSON object", kUsage);
        auto h = json::parse(a.front(), nullptr, false);
        if (!h.is_object()) return fail("headers must be a JSON object", kUsage);
        auto r = s.call("Network.setExtraHTTPHeaders", {{"headers", h}});
        return r.ok ? kOk : fail("headers failed: " + r.error);
    }
    if (what == "media") {
        std::string scheme = a.empty() ? "light" : a.front();
        auto r = s.call("Emulation.setEmulatedMedia", {{"features", json::array({{{"name", "prefers-color-scheme"}, {"value", scheme}}})}});
        if (!r.ok) return fail("media failed: " + r.error);
        out() << scheme << "\n";
        return kOk;
    }
    return fail("unknown set target: " + what, kUsage);
}

int cmdFind(Session& s, Args a, bool json_) {
    if (a.size() < 2) return fail("find needs a kind and a value — try: anoa find role button", kUsage);
    std::string kind = a[0], needle = a[1];
    a.erase(a.begin(), a.begin() + 2);
    int nth = toInt(takeOption(a, "--nth", "0"));
    std::string e;
    auto v = s.evaluate("__anoa.find(" + jsString(kind) + ", " + jsString(needle) + ", " + std::to_string(nth) + ")", &e);
    if (v.is_object() && v.contains("error")) return fail(v.value("error", ""));
    if (v.is_null()) return fail(e.empty() ? "find failed" : e);
    if (json_) { printJson(v); return kOk; }
    auto matches = v.value("matches", json::array());
    for (auto& m : matches) out() << "  " << pad(m.value("ref", ""), 5) << "  " << pad(m.value("role", ""), 9) << "  " << m.value("name", "") << "\n";
    if (matches.empty()) { out() << "no match\n"; return kFailed; }
    return kOk;
}

int cmdRecorded(Session& s, const std::string& verb, Args a, bool json_) {
    std::string e;
    if (takeFlag(a, "--clear")) { s.evaluate("__anoa.clearHistory()", &e); return e.empty() ? kOk : fail(e); }
    std::string level = takeOption(a, "--level");
    std::string call = verb == "console" ? "__anoa.console(" + (level.empty() ? std::string("null") : jsString(level)) + ")"
                     : verb == "errors" ? "__anoa.pageErrors()" : "__anoa.network()";
    auto v = s.evaluate(call, &e);
    if (v.is_null()) return fail(e.empty() ? verb + " failed" : e);
    if (json_) { printJson(v); return kOk; }
    auto entries = v.value("entries", json::array());
    for (auto& x : entries) {
        if (verb == "network") {
            auto method = x.value("method", ""), kind = x.value("kind", "");
            auto st = x.contains("status") && !x["status"].is_null() ? text(x["status"]) : std::string("-");
            out() << "  " << pad(method.empty() ? kind : method, 9) << "  " << padLeft(st, 3) << "  " << text(x.value("ms", json(0))) << "ms  " << x.value("url", "") << "\n";
        } else if (verb == "errors") {
            out() << "  " << x.value("text", "");
            auto src = x.value("source", "");
            if (!src.empty()) out() << "  (" << src << ":" << text(x.value("line", json(0))) << ")";
            out() << "\n";
        } else {
            out() << "  " << pad(x.value("level", ""), 5) << "  " << x.value("text", "") << "\n";
        }
    }
    if (entries.empty()) out() << "nothing recorded since the page loaded\n";
    return kOk;
}

int cmdMouse(Session& s, Args a) {
    if (a.empty()) return fail("mouse takes move, down, up or wheel", kUsage);
    std::string action = a.front();
    a.erase(a.begin());
    auto dy = takeOption(a, "--dy");
    if (!dy.empty()) a.insert(a.begin(), dy);
    json p;
    if (action == "wheel") {
        if (a.empty()) return fail("mouse wheel needs a dy", kUsage);
        p = {{"type", "mouseWheel"}, {"x", a.size() > 2 ? toInt(a[1]) : 10}, {"y", a.size() > 2 ? toInt(a[2]) : 10}, {"deltaY", toInt(a[0])}, {"deltaX", 0}};
    } else {
        if (a.size() < 2 && action == "move") return fail("mouse move needs x and y", kUsage);
        p = {{"x", a.size() > 0 ? toInt(a[0]) : 0}, {"y", a.size() > 1 ? toInt(a[1]) : 0}, {"button", "left"}};
        if (action == "move") p["type"] = "mouseMoved";
        else if (action == "down") { p["type"] = "mousePressed"; p["clickCount"] = 1; p["buttons"] = 1; }
        else if (action == "up") { p["type"] = "mouseReleased"; p["clickCount"] = 1; p["buttons"] = 0; }
        else return fail("unknown mouse action: " + action, kUsage);
    }
    auto r = s.call("Input.dispatchMouseEvent", p);
    return r.ok ? kOk : fail("mouse failed: " + r.error);
}

/// Ask a person, through the viewer, to do something in this tab; return once they press Done (exit 0) or the
/// timeout passes (exit 1). The person needs the viewer's address — `anoa view` — before this blocks.
int cmdHandoff(Session& s, Args a, bool json_) {
    int budget = toInt(takeOption(a, "--timeout", "300000"), 300000);
    std::string message = join(a, " ");
    if (message.empty()) return fail("handoff needs a message for the person — try: anoa handoff \"log in, then press Done\"", kUsage);
    auto r = s.call("Anoa.handoff", {{"message", message}});
    if (!r.ok || !r.value.contains("id")) return fail("this browser cannot hand off (" + (r.ok ? std::string("no handoff support") : r.error) + ")");
    int id = r.value.value("id", 0);
    auto start = Clock::now();
    while (elapsedMs(start) < budget) {
        auto st = s.call("Anoa.handoffState", {{"id", id}});
        if (!st.ok) return fail("the tab went away during the handoff");
        if (st.value.value("done", false)) {
            if (json_) printCompact(json{{"done", true}, {"ms", (int)elapsedMs(start)}});
            else out() << "done\n";
            return kOk;
        }
        if (!st.value.value("active", false)) return fail("the handoff was cancelled or replaced");
        sleepMs(250);
    }
    s.call("Anoa.handoffCancel", {{"id", id}, {"reason", "timeout"}});
    return fail("nobody pressed Done in the viewer within " + std::to_string(budget / 1000) + "s");
}

/// The viewer's address for this browser (and tab, when --tab named one); --open hands it to the desktop.
int cmdView(Session& s, Args a, bool json_) {
    bool open = takeFlag(a, "--open");
    auto enc = [](const std::string& v) {
        std::string o;
        for (unsigned char ch : v) {
            if (isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') o += (char)ch;
            else { char b[4]; snprintf(b, sizeof b, "%%%02X", ch); o += b; }
        }
        return o;
    };
    std::string host = s.host.find(':') != std::string::npos ? "[" + s.host + "]" : s.host;
    std::string url = "http://" + host + ":" + std::to_string(s.port) + "/view", q;
    if (s.tabChosen && !s.tabId.empty()) q += "tab=" + enc(s.tabId);
    if (!s.token.empty()) q += (q.empty() ? "" : "&") + std::string("token=") + enc(s.token);
    if (!q.empty()) url += "?" + q;
    if (open) {
        // The URL is built from safe characters only (everything else is percent-encoded), so quoting is enough.
#ifdef _WIN32
        std::string cmd = "start \"\" \"" + url + "\"";
#elif defined(__APPLE__)
        std::string cmd = "open '" + url + "'";
#else
        std::string cmd = "xdg-open '" + url + "' >/dev/null 2>&1 &";
#endif
        if (std::system(cmd.c_str()) != 0) return fail("could not open a browser — the viewer is at " + url);
    }
    if (json_) printCompact(json{{"url", url}});
    else out() << url << "\n";
    return kOk;
}

int cmdStatus(Session& s, bool json_) {
    std::string e;
    auto v = s.evaluate("__anoa.info()", &e);
    if (v.is_null()) return fail(e.empty() ? "status failed" : e);
    if (json_) { printJson(v); return kOk; }
    auto size = v.value("size", json::object());
    out() << "attached  " << s.host << ":" << s.port << "\n"
          << "title     " << v.value("title", "") << "\n"
          << "url       " << v.value("url", "") << "\n"
          << "viewport  " << text(size.value("w", json(0))) << "x" << text(size.value("h", json(0))) << "\n"
          << "state     " << v.value("ready", "") << "\n";
    return kOk;
}

int cmdDownloads(Session& s, bool json_) {
    auto r = s.call("Anoa.getDownloads");
    if (!r.ok) return fail("could not read downloads");
    auto list = r.value.value("downloads", json::array());
    if (json_) { printCompact(list); return kOk; }
    if (list.empty()) { out() << "no downloads\n"; return kOk; }
    for (auto& d : list) {
        out() << pad(d.value("state", ""), 12) << d.value("path", "");
        double got = d.value("received", 0.0), tot = d.value("total", 0.0);
        if (tot > 0) out() << "  (" << (long long)got << "/" << (long long)tot << " bytes)";
        out() << "\n";
    }
    return kOk;
}

bool portOpen(const std::string& host, int port) {
    sock_t fd = netConnect(host, port);
    if (fd == kBadSock) return false;
    netClose(fd);
    return true;
}

int dispatchVerb(Session& s, const std::string& verb, Args a, bool json_);

/// Split one batch line like a shell would, minus everything a batch has no use for.
Args tokenizeLine(const std::string& line, bool* ok) {
    Args o;
    std::string cur;
    bool inTok = false, dq = false, sq = false;
    for (size_t i = 0; i < line.size(); i++) {
        char c = line[i];
        if (c == '\\' && i + 1 < line.size() && !sq) { cur += line[++i]; inTok = true; continue; }
        if (c == '"' && !sq) { dq = !dq; inTok = true; continue; }
        if (c == '\'' && !dq) { sq = !sq; inTok = true; continue; }
        if (isspace((unsigned char)c) && !dq && !sq) { if (inTok) { o.push_back(cur); cur.clear(); inTok = false; } continue; }
        cur += c;
        inTok = true;
    }
    if (inTok) o.push_back(cur);
    if (ok) *ok = !dq && !sq;
    return o;
}

int cmdExec(Session& s, Args a, bool json_) {
    std::string source = a.empty() ? "-" : a.front();
    std::vector<std::string> lines;
    std::string l;
    if (source == "-") while (std::getline(std::cin, l)) lines.push_back(l);
    else {
        std::ifstream f(source);
        if (!f) return fail("cannot read " + source);
        while (std::getline(f, l)) lines.push_back(l);
    }
    int lineNo = 0;
    for (auto raw : lines) {
        ++lineNo;
        while (!raw.empty() && isspace((unsigned char)raw.back())) raw.pop_back();
        while (!raw.empty() && isspace((unsigned char)raw.front())) raw.erase(0, 1);
        if (raw.empty() || raw[0] == '#') continue;
        bool balanced = true;
        Args tokens = tokenizeLine(raw, &balanced);
        if (!balanced) return fail("line " + std::to_string(lineNo) + ": unbalanced quote", kUsage);
        if (tokens.empty()) continue;
        for (auto& t : tokens)
            if (t == "--tab" || startsWith(t, "--tab="))
                return fail("line " + std::to_string(lineNo) + ": --tab belongs on `exec` itself, not on a command inside it — one batch drives one tab", kUsage);
        std::string verb = tokens.front();
        tokens.erase(tokens.begin());
        if (verb == "exec") return fail("line " + std::to_string(lineNo) + ": exec cannot nest", kUsage);
        bool lineJson = takeFlag(tokens, "--json") || json_;
        int rc = dispatchVerb(s, verb, tokens, lineJson);
        if (rc != kOk) { err() << "anoa: batch stopped at line " << lineNo << ": " << raw << "\n"; return rc; }
    }
    return kOk;
}

int dispatchVerb(Session& s, const std::string& verb, Args a, bool json_) {
    if (verb == "skills") return runSkills(a, out(), err());
    if (verb == "help") return runHelp(a, out(), err());
    if (verb == "tab") return cmdTab(s, a, json_);
    if (verb == "upload") return cmdUpload(s, a, json_);
    if (verb == "downloads") return cmdDownloads(s, json_);
    if (verb == "open" || verb == "goto") return cmdOpen(s, a, json_);
    if (verb == "snapshot") return cmdSnapshot(s, a, json_);
    if (verb == "click") return cmdClick(s, a, json_);
    if (verb == "fill") return cmdFill(s, a, json_);
    if (verb == "type") return cmdType(s, a);
    if (verb == "press") return cmdPress(s, a);
    if (verb == "get") return cmdGet(s, a, json_);
    if (verb == "eval") return cmdEval(s, a, json_);
    if (verb == "wait") return cmdWait(s, a);
    if (verb == "scroll") return cmdScroll(s, a);
    if (verb == "back" || verb == "forward" || verb == "reload") return cmdHistory(s, verb);
    if (verb == "screenshot") return cmdScreenshot(s, a);
    if (verb == "pdf") return cmdPdf(s, a);
    if (verb == "status") return cmdStatus(s, json_);
    if (verb == "cookies") return cmdCookies(s, a, json_);
    if (verb == "storage") return cmdStorage(s, a, json_);
    if (verb == "set") return cmdSet(s, a);
    if (verb == "find") return cmdFind(s, a, json_);
    if (verb == "console" || verb == "errors" || verb == "network") return cmdRecorded(s, verb, a, json_);
    if (verb == "mouse") return cmdMouse(s, a);
    if (verb == "view") return cmdView(s, a, json_);
    if (verb == "handoff") return cmdHandoff(s, a, json_);
    if (verb == "exec") return cmdExec(s, a, json_);
    if (verb == "close") {
        auto r = s.call("Browser.close");
        if (!r.ok) return fail("this browser cannot be closed over CDP — stop the process that started it");
        // Exit 0 means the port is free again, so a script can start the next browser right away.
        auto since = Clock::now();
        while (elapsedMs(since) < 10000) {
            if (!portOpen(s.host, s.port)) return kOk;
            sleepMs(100);
        }
        return fail("the browser accepted close but is still listening on " + s.host + ":" + std::to_string(s.port));
    }
    return fail("unknown command: " + verb, kUsage);
}

}  // namespace

bool isAgentCommand(const std::string& verb) {
    static const char* verbs[] = {"open", "goto", "snapshot", "click", "fill", "type", "press", "get", "eval", "wait", "scroll",
                                  "back", "forward", "reload", "screenshot", "pdf", "status", "skills", "help", "cookies", "storage",
                                  "set", "find", "console", "errors", "network", "mouse", "close", "tab", "upload", "exec", "downloads", "view", "handoff"};
    for (auto v : verbs) if (verb == v) return true;
    return false;
}

int runAgentCommand(std::vector<std::string> args) {
    std::string verb = args.front();
    args.erase(args.begin());
    bool json_ = takeFlag(args, "--json");
    std::string host = takeOption(args, "--host", "127.0.0.1");
    int port = toInt(takeOption(args, "--port", takeOption(args, "-p", "9222")), -1);
    std::string token = takeOption(args, "--token", takeOption(args, "--auth-token", getenv("ANOA_TOKEN") ? getenv("ANOA_TOKEN") : ""));
    std::string tabId = takeOption(args, "--tab");
    // Never touches the browser: an agent asks for these before it has started one. The connection options
    // are still taken off first, because an agent appends them to every command.
    if (verb == "skills") return runSkills(args, out(), err());
    if (verb == "help") return runHelp(args, out(), err());

    if (port < 1 || port > 65535) return fail("--port must be 1-65535", kUsage);
    if (!tabId.empty() && !isValidTabId(tabId) && !isValidTabName(tabId)) return fail("--tab takes an id like t1 or a name, not '" + tabId + "'", kUsage);

    auto ws = std::make_unique<WebSocketTransport>();
    std::string why;
    WebSocketTransport::Error kind = WebSocketTransport::Error::None;
    if (!ws->connect(host, port, token, &why, &kind)) {
        err() << "anoa: " << (kind == WebSocketTransport::Error::Unauthorized ? why : "no browser on " + host + ":" + std::to_string(port) + " (" + why + ")") << "\n";
        if (kind != WebSocketTransport::Error::Unauthorized)
            err() << "      start one first:  anoa --headless --port " << port << " &\n";
        return kNoBrowser;
    }
    Session s;
    s.t = std::move(ws);
    s.host = host;
    s.port = port;
    s.token = token;
    if (!s.attach(tabId)) {
        if (s.tabNotFound) {
            err() << "anoa: " << s.why << "\n      list them with:  anoa tab list --port " << port << "\n";
            return kNoBrowser;
        }
        return fail("could not attach to " + host + ":" + std::to_string(port) + " (" + s.why + ")", kNoBrowser);
    }
    return dispatchVerb(s, verb, args, json_);
}

// ---------------- long-lived sessions (MCP) ----------------

struct AgentSession {
    Session session;
};

AgentSession* agentSessionOpen(std::unique_ptr<AgentTransport> transport, const std::string& host, int port, const std::string& tabId,
                               std::string* why, int* code) {
    auto* h = new AgentSession;
    h->session.t = std::move(transport);
    h->session.host = host;
    h->session.port = port;
    if (!h->session.attach(tabId)) {
        if (why) *why = h->session.why;
        if (code) *code = kNoBrowser;
        delete h;
        return nullptr;
    }
    return h;
}

void agentSessionClose(AgentSession* s) { delete s; }

int agentSessionRun(AgentSession* s, const std::string& verb, std::vector<std::string> args, bool json_, std::string* outText, std::string* errText) {
    if (takeFlag(args, "--json")) json_ = true;
    std::ostringstream o, e;
    gOut = &o;
    gErr = &e;
    int rc;
    if (verb == "skills") rc = runSkills(args, o, e);
    else if (verb == "help") rc = runHelp(args, o, e);
    else if (!s) rc = (e << "anoa: no browser\n", kNoBrowser);
    else rc = dispatchVerb(s->session, verb, args, json_);
    gOut = &std::cout;
    gErr = &std::cerr;
    if (outText) *outText = o.str();
    if (errText) *errText = e.str();
    return rc;
}
