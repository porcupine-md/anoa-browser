// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// `anoa-engine terminal`: the viewer and the command that starts it (see viewer.hpp,
// docs/plans/2026-12-10-1158-terminal-viewer.md).
//
// The viewer is a plain CDP client of one tab: Page.startScreencast frames are drawn in the terminal (half
// blocks, iTerm2 or kitty images), terminal input goes back as Input.* / Page.* calls. Two connections:
// frames and events on the calling thread, input on a worker with its own queue, so a slow Input call (WebKit
// waits for the page to process it) never holds up the picture.
//
// Environment, for tests and debugging:
//   ANOA_TERM_LOG=<path>     append one line per drawn frame ("frame 160x90 png") and per forwarded input
//                            ("input click 320,240", "input text \"hi\"", "input key enter", "input scroll
//                            320,240 3", "navigate <url>", "back", "forward", "reload", "tab 2/3",
//                            "handoff done 1"), plus "start …", "resize …" and "quit".
//   ANOA_TERM_STDERR=<path>  host mode: where the browser's own stderr goes while the terminal is in use
//                            (default /dev/null — anything written there would land on the picture).

#include "viewer.hpp"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <set>
#include <thread>

#include "../agent/cli.hpp"
#include "../agent/transport.hpp"
#include "../browser.hpp"
#include "../net.hpp"
#include "input.hpp"
#include "render.hpp"
#include "term.hpp"

int startServer(int port);

namespace {

using Clock = std::chrono::steady_clock;

FILE* gLog = nullptr;
std::mutex gLogMu;

void logLine(const char* fmt, ...) {
    if (!gLog) return;
    std::lock_guard<std::mutex> lk(gLogMu);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(gLog, fmt, ap);
    va_end(ap);
    fputc('\n', gLog);
    fflush(gLog);
}

// The keys TerminalUi names, in CDP's terms (anoa-browser src/terminal/cdp_frame_backend.cpp). Every field is
// filled in: Chromium accepts a key event with a missing code or virtual key code and the page sees nothing.
struct NamedKey { const char* name; const char* key; const char* code; int vk; const char* text; };
const NamedKey kNamedKeys[] = {
    {"enter", "Enter", "Enter", 13, "\r"},       {"tab", "Tab", "Tab", 9, "\t"},
    {"backspace", "Backspace", "Backspace", 8, ""}, {"delete", "Delete", "Delete", 46, ""},
    {"escape", "Escape", "Escape", 27, ""},     {"space", " ", "Space", 32, " "},
    {"up", "ArrowUp", "ArrowUp", 38, ""},       {"down", "ArrowDown", "ArrowDown", 40, ""},
    {"left", "ArrowLeft", "ArrowLeft", 37, ""}, {"right", "ArrowRight", "ArrowRight", 39, ""},
    {"home", "Home", "Home", 36, ""},           {"end", "End", "End", 35, ""},
    {"pageup", "PageUp", "PageUp", 33, ""},     {"pagedown", "PageDown", "PageDown", 34, ""},
};

const char* buttonName(MouseButton b) { return b == MouseButton::Right ? "right" : b == MouseButton::Middle ? "middle" : "left"; }
int buttonMask(MouseButton b) { return b == MouseButton::Right ? 2 : b == MouseButton::Middle ? 4 : 1; }

std::string shorten(const std::string& s, size_t n) {
    std::string out;
    for (unsigned char c : s) out += c < 0x20 ? ' ' : (char)c;
    if (out.size() > n) { out.resize(n); out += "\xe2\x80\xa6"; }
    return out;
}

// ---- image sizes without decoding (for the log and the image protocols' aspect) ----

bool pngSize(const std::string& d, int& w, int& h) {
    if (d.size() < 24 || d.compare(1, 3, "PNG") != 0) return false;
    auto u32 = [&](size_t i) { return (int)((unsigned char)d[i] << 24 | (unsigned char)d[i + 1] << 16 | (unsigned char)d[i + 2] << 8 | (unsigned char)d[i + 3]); };
    w = u32(16), h = u32(20);
    return w > 0 && h > 0;
}

bool jpegSize(const std::string& d, int& w, int& h) {
    size_t i = 2;
    while (i + 9 < d.size()) {
        if ((unsigned char)d[i] != 0xFF) { i++; continue; }
        unsigned m = (unsigned char)d[i + 1];
        if (m == 0xFF || m == 0x01 || (m >= 0xD0 && m <= 0xD9)) { i += 2; continue; }
        size_t len = (unsigned char)d[i + 2] << 8 | (unsigned char)d[i + 3];
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            h = (unsigned char)d[i + 5] << 8 | (unsigned char)d[i + 6];
            w = (unsigned char)d[i + 7] << 8 | (unsigned char)d[i + 8];
            return w > 0 && h > 0;
        }
        i += 2 + len;
    }
    return false;
}

/// Box-filter `img` down to fit maxW × maxH (a HiDPI page sends twice the pixels asked for).
Rgb fitDown(const Rgb& img, int maxW, int maxH) {
    if (img.w <= maxW && img.h <= maxH) return img;
    double s = std::max((double)img.w / std::max(1, maxW), (double)img.h / std::max(1, maxH));
    Rgb o;
    o.w = std::max(1, (int)(img.w / s)), o.h = std::max(1, (int)(img.h / s));
    o.px.resize((size_t)o.w * o.h * 3);
    for (int y = 0; y < o.h; y++) {
        int y0 = (int)(y * s), y1 = std::max(y0 + 1, std::min(img.h, (int)((y + 1) * s)));
        for (int x = 0; x < o.w; x++) {
            int x0 = (int)(x * s), x1 = std::max(x0 + 1, std::min(img.w, (int)((x + 1) * s)));
            unsigned sum[3] = {0, 0, 0}, n = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    const uint8_t* p = &img.px[((size_t)yy * img.w + xx) * 3];
                    sum[0] += p[0], sum[1] += p[1], sum[2] += p[2], n++;
                }
            uint8_t* q = &o.px[((size_t)y * o.w + x) * 3];
            for (int c = 0; c < 3; c++) q[c] = (uint8_t)(sum[c] / std::max(1u, n));
        }
    }
    return o;
}

// ---- targets ----

/// The page targets, in the browser's order.
json pageTargets(AgentTransport& t, std::string* why) {
    auto r = t.call("Target.getTargets", json::object(), "", 10000);
    json pages = json::array();
    if (!r.ok) { if (why) *why = r.error; return pages; }
    for (auto& ti : r.value["targetInfos"]) if (ti.value("type", "") == "page") pages.push_back(ti);
    return pages;
}

/// The target to show: --tab's id or name, else the active tab, else the first page.
std::string chooseTarget(AgentTransport& t, const std::string& filter, std::string* why) {
    json pages = pageTargets(t, why);
    if (pages.empty()) { if (why && why->empty()) *why = "no page targets"; return ""; }
    if (!filter.empty()) {
        for (auto& p : pages)
            if (p.value("anoaTabId", "") == filter || p.value("anoaTabName", "") == filter || p.value("targetId", "") == filter)
                return p.value("targetId", "");
        if (why) *why = "no tab " + filter;
        return "";
    }
    for (auto& p : pages) if (p.value("anoaActive", false)) return p.value("targetId", "");
    return pages[0].value("targetId", "");
}

std::string attachTo(AgentTransport& t, const std::string& targetId, std::string* why) {
    auto a = t.call("Target.attachToTarget", {{"targetId", targetId}, {"flatten", true}}, "", 10000);
    if (!a.ok) { if (why) *why = a.error; return ""; }
    return a.value.value("sessionId", "");
}

// ---- input worker ----

struct Job {
    enum Kind { Click, Scroll, Text, Key, Call, Attach } kind;
    int x = 0, y = 0, dy = 0;
    bool inside = true;
    MouseButton button = MouseButton::Left;
    std::string s;                    // text / key name / method / target id
    json params = json::object();     // Call
};

class InputWorker {
public:
    InputWorker(std::unique_ptr<AgentTransport> t, bool pageLevel) : t_(std::move(t)), pageLevel_(pageLevel) {
        th_ = std::thread([this] { loop(); });
    }
    ~InputWorker() {
        { std::lock_guard<std::mutex> lk(mu_); stop_ = true; }
        cv_.notify_all();
        if (th_.joinable()) th_.join();
    }
    void push(Job j) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            // Wheel notches that pile up while a scroll is in flight become one scroll.
            if (j.kind == Job::Scroll && !q_.empty() && q_.back().kind == Job::Scroll && q_.back().x == j.x && q_.back().y == j.y &&
                q_.back().inside == j.inside)
                q_.back().dy += j.dy;
            else
                q_.push_back(std::move(j));
        }
        cv_.notify_all();
    }
    /// The last input error, once (empty when none).
    std::string takeError() { std::lock_guard<std::mutex> lk(mu_); std::string e; e.swap(err_); return e; }

private:
    void loop() {
        for (;;) {
            Job j;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [this] { return stop_ || !q_.empty(); });
                if (stop_) return;
                j = std::move(q_.front());
                q_.pop_front();
            }
            run(j);
        }
    }
    void fail(const Result& r) {
        if (r.ok) return;
        std::lock_guard<std::mutex> lk(mu_);
        err_ = r.error;
    }
    Result send(const std::string& m, const json& p) { return t_->call(m, p, sid_, 15000); }
    void run(Job& j) {
        switch (j.kind) {
        case Job::Attach: {
            if (pageLevel_) return;
            if (!sid_.empty()) t_->call("Target.detachFromTarget", {{"sessionId", sid_}}, "", 5000);
            std::string why;
            sid_ = attachTo(*t_, j.s, &why);
            if (sid_.empty()) fail(Result::Err("attach: " + why));
            return;
        }
        case Job::Click: {
            json base = {{"x", j.x}, {"y", j.y}, {"modifiers", 0}};
            json m = base; m["type"] = "mouseMoved"; m["button"] = "none"; m["buttons"] = 0;
            fail(send("Input.dispatchMouseEvent", m));
            json d = base; d["type"] = "mousePressed"; d["button"] = buttonName(j.button); d["buttons"] = buttonMask(j.button); d["clickCount"] = 1;
            fail(send("Input.dispatchMouseEvent", d));
            json u = d; u["type"] = "mouseReleased"; u["buttons"] = 0;
            fail(send("Input.dispatchMouseEvent", u));
            return;
        }
        case Job::Scroll:
            if (j.inside)
                fail(send("Input.dispatchMouseEvent", {{"type", "mouseWheel"}, {"x", j.x}, {"y", j.y}, {"deltaX", 0}, {"deltaY", j.dy * 100}, {"modifiers", 0}}));
            else
                fail(send("Runtime.evaluate", {{"expression", "scrollBy(0, " + std::to_string(j.dy * 100) + ")"}}));
            return;
        case Job::Text:
            fail(send("Input.insertText", {{"text", j.s}}));
            return;
        case Job::Key:
            for (auto& k : kNamedKeys) {
                if (j.s != k.name) continue;
                json down = {{"type", "keyDown"}, {"key", k.key}, {"code", k.code}, {"windowsVirtualKeyCode", k.vk},
                             {"nativeVirtualKeyCode", k.vk}, {"text", k.text}, {"unmodifiedText", k.text}, {"modifiers", 0}};
                fail(send("Input.dispatchKeyEvent", down));
                json up = {{"type", "keyUp"}, {"key", k.key}, {"code", k.code}, {"windowsVirtualKeyCode", k.vk}, {"nativeVirtualKeyCode", k.vk}, {"modifiers", 0}};
                fail(send("Input.dispatchKeyEvent", up));
            }
            return;
        case Job::Call:
            if (j.s == "back" || j.s == "forward") {
                auto h = send("Page.getNavigationHistory", json::object());
                if (!h.ok) return fail(h);
                int cur = h.value.value("currentIndex", 0) + (j.s == "back" ? -1 : 1);
                auto& es = h.value["entries"];
                if (cur >= 0 && cur < (int)es.size()) fail(send("Page.navigateToHistoryEntry", {{"entryId", es[cur].value("id", 0)}}));
                return;
            }
            fail(send(j.s, j.params));
            return;
        }
    }

    std::unique_ptr<AgentTransport> t_;
    bool pageLevel_;
    std::string sid_;
    std::thread th_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> q_;
    bool stop_ = false;
    std::string err_;
};

// ---- the viewer ----

class Viewer {
public:
    Viewer(const ViewerOptions& o, TransportFactory f) : opt_(o), connect_(std::move(f)) {}

    int run();

private:
    // connection
    bool open(std::string* why);
    bool setupTab(const std::string& targetId, std::string* why);
    void startCast();
    void stopCast();
    void applyFit();
    bool reconnect();
    void refreshTabs();
    // drawing
    int pageRows() const { return std::max(1, rows_ - (statusVisible_ ? 1 : 0)); }
    void layoutChanged(bool restartCast);
    void drawFrame(bool fresh);
    void drawStatus();
    // input
    bool handleInput(const InputEvent& e);
    void setLast(const std::string& s) { last_ = s; drawStatus(); }
    void ack(const json& frameParams);

    ViewerOptions opt_;
    TransportFactory connect_;
    std::unique_ptr<AgentTransport> f_;
    std::unique_ptr<InputWorker> in_;
    bool pageLevel_ = false;
    std::string sid_, targetId_;

    term::Gfx gfx_ = term::Gfx::Halfblock;
    int cols_ = 80, rows_ = 24, cellW_ = 8, cellH_ = 16;
    bool statusVisible_ = true, info_ = false, casting_ = false;
    InputParser parser_;
    DisplayMap map_;

    json pending_;           // newest frame not drawn yet (Page.screencastFrame params)
    json lastFrame_;         // the frame on screen, to redraw over an overlay or a prompt
    Rgb shown_;              // halfblock: the pixels on screen, so the next frame writes only changed cells
    bool shownValid_ = false;  // nothing has been drawn over shown_ since
    int kittyId_ = 2;          // kitty: the image id on screen (1 or 2); the next frame goes to the other
    std::string* batch_ = nullptr;   // while set, output collects here and goes out as one synchronized write
    /// Writes to the terminal, or into the open batch.
    void put(const std::string& s) { if (batch_) *batch_ += s; else term::writeAll(s); }
    /// Collects a whole screen update (frame, status row, overlay) and writes it at once between kSyncBegin
    /// and kSyncEnd, so the terminal never shows a half-drawn frame or a cleared screen. Nests.
    struct Batch {
        Viewer& v;
        std::string buf;
        bool owner;
        explicit Batch(Viewer& vw) : v(vw), owner(!vw.batch_) { if (owner) v.batch_ = &buf; }
        ~Batch() {
            if (!owner) return;
            v.batch_ = nullptr;
            if (!buf.empty()) term::writeAll(kSyncBegin + buf + kSyncEnd);
        }
    };
    Clock::time_point lastDraw_{};

    std::string url_, title_, tabLabel_, last_, error_;
    struct { bool active = false; int id = 0; std::string message; } handoff_;
};

bool Viewer::open(std::string* why) {
    f_ = connect_(why);
    if (!f_) return false;
    auto it = connect_(why);
    if (!it) return false;
    // A ws://…/devtools/page/<id> endpoint is the page itself: no Target domain to attach through.
    pageLevel_ = !f_->call("Target.getTargets", json::object(), "", 10000).ok;
    in_ = std::make_unique<InputWorker>(std::move(it), pageLevel_);
    std::string target;
    if (!pageLevel_) {
        // A browser that has just started answers before its first tab is announced: give it a few seconds.
        for (int i = 0; i < 50; i++) {
            if (why) why->clear();
            target = chooseTarget(*f_, targetId_.empty() ? opt_.tab : targetId_, why);
            if (target.empty() && !targetId_.empty()) target = chooseTarget(*f_, "", why);   // our tab went away
            if (!target.empty() || (why && *why != "no page targets")) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (target.empty()) return false;
        f_->call("Target.setDiscoverTargets", {{"discover", true}}, "", 10000);
    }
    return setupTab(target, why);
}

bool Viewer::setupTab(const std::string& targetId, std::string* why) {
    if (!pageLevel_) {
        if (!sid_.empty()) {
            stopCast();
            f_->call("Target.detachFromTarget", {{"sessionId", sid_}}, "", 5000);
        }
        sid_ = attachTo(*f_, targetId, why);
        if (sid_.empty()) return false;
        Job a{Job::Attach};
        a.s = targetId;
        in_->push(a);
    }
    targetId_ = targetId;
    casting_ = false;
    lastFrame_ = nullptr;
    pending_ = nullptr;
    shownValid_ = false;
    f_->call("Page.enable", json::object(), sid_, 10000);
    auto h = f_->call("Anoa.getHandoff", json::object(), sid_, 5000);
    handoff_.active = h.ok && h.value.value("active", false);
    handoff_.id = h.ok ? h.value.value("id", 0) : 0;
    handoff_.message = h.ok ? h.value.value("message", "") : "";
    auto loc = f_->call("Runtime.evaluate", {{"expression", "[location.href, document.title]"}, {"returnByValue", true}}, sid_, 5000);
    if (loc.ok && loc.value["result"]["value"].is_array() && loc.value["result"]["value"].size() == 2) {
        url_ = loc.value["result"]["value"][0].get<std::string>();
        title_ = loc.value["result"]["value"][1].get<std::string>();
    }
    refreshTabs();
    applyFit();
    startCast();
    return true;
}

void Viewer::refreshTabs() {
    tabLabel_.clear();
    if (pageLevel_) return;
    json pages = pageTargets(*f_, nullptr);
    if (pages.size() < 2) return;
    for (size_t i = 0; i < pages.size(); i++)
        if (pages[i].value("targetId", "") == targetId_) tabLabel_ = "t" + std::to_string(i + 1) + "/" + std::to_string(pages.size());
}

void Viewer::startCast() {
    stopCast();
    int pr = pageRows();
    json p;
    if (gfx_ == term::Gfx::Halfblock) p = {{"format", "png"}, {"maxWidth", cols_}, {"maxHeight", 2 * pr}};
    else if (gfx_ == term::Gfx::Iterm) p = {{"format", "jpeg"}, {"quality", 70}, {"maxWidth", cols_ * cellW_}, {"maxHeight", pr * cellH_}};
    else p = {{"format", "png"}, {"maxWidth", cols_ * cellW_}, {"maxHeight", pr * cellH_}};
    auto r = f_->call("Page.startScreencast", p, sid_, 10000);
    casting_ = r.ok;
    if (!r.ok) error_ = "screencast: " + r.error;
}

void Viewer::stopCast() {
    if (!casting_) return;
    f_->call("Page.stopScreencast", json::object(), sid_, 3000);
    casting_ = false;
}

void Viewer::applyFit() {
    if (!opt_.fit) return;
    int pr = pageRows();
    double h = gfx_ == term::Gfx::Halfblock ? (double)opt_.fitWidth * 2 * pr / std::max(1, cols_)
                                            : (double)opt_.fitWidth * pr * cellH_ / std::max(1, cols_ * cellW_);
    f_->call("Emulation.setDeviceMetricsOverride",
             {{"width", opt_.fitWidth}, {"height", std::max(100, (int)h)}, {"deviceScaleFactor", 0}, {"mobile", false}}, sid_, 10000);
}

void Viewer::layoutChanged(bool restartCast) {
    std::string out = "\x1b[0m\x1b[2J";
    shownValid_ = false;
    if (gfx_ == term::Gfx::Kitty) out = kittyClear() + out;
    Batch b(*this);
    put(out);
    if (restartCast) { applyFit(); startCast(); }
    if (!lastFrame_.is_null()) drawFrame(false);
    else drawStatus();
}

void Viewer::ack(const json& fp) {
    if (fp.is_object() && fp.contains("sessionId")) f_->call("Page.screencastFrameAck", {{"sessionId", fp["sessionId"]}}, sid_, 5000);
}

void Viewer::drawFrame(bool fresh) {
    const json& fp = fresh ? pending_ : lastFrame_;
    if (!fp.is_object()) return;
    std::string bytes = unbase64(fp.value("data", ""));
    auto& meta = fp["metadata"];
    double vw = meta.value("deviceWidth", 0.0), vh = meta.value("deviceHeight", 0.0);
    int pr = pageRows(), pw = 0, ph = 0;
    std::string out = "\x1b[H", kind;
    if (gfx_ == term::Gfx::Halfblock) {
        Rgb img;
        if (!decodePng(bytes, img)) { error_ = "undecodable frame"; drawStatus(); return; }
        img = fitDown(img, cols_, 2 * pr);
        out += halfblock(img, cols_, pr, fresh && shownValid_ ? &shown_ : nullptr);
        shown_ = img;
        // An overlay, or a prompt borrowing a page row, is drawn over these cells next: the following frame
        // must draw them all again.
        shownValid_ = !info_ && !(parser_.promptOpen() && !statusVisible_);
        pw = img.w, ph = img.h, kind = "png";
        map_ = {img.w, (img.h + 1) / 2, vw, vh};
    } else {
        bool isPng = pngSize(bytes, pw, ph);
        if (!isPng) jpegSize(bytes, pw, ph);
        kind = isPng ? "png" : "jpeg";
        double aw = vw > 0 ? vw : pw, ah = vh > 0 ? vh : ph;
        int dc = cols_, dr = pr;
        if (aw > 0 && ah > 0) {
            double boxW = (double)cols_ * cellW_, boxH = (double)pr * cellH_, s = std::min(boxW / aw, boxH / ah);
            dc = std::clamp((int)(aw * s / cellW_ + 0.5), 1, cols_);
            dr = std::clamp((int)(ah * s / cellH_ + 0.5), 1, pr);
        }
        if (gfx_ == term::Gfx::Iterm) out += itermImage(bytes, dc, dr);
        else {
            int next = kittyId_ == 1 ? 2 : 1;
            out += kittyImage(bytes, dc, dr, next) + kittyDelete(kittyId_);
            kittyId_ = next;
        }
        map_ = {dc, dr, vw, vh};
    }
    Batch b(*this);
    put(out);
    if (fresh) {
        lastFrame_ = pending_;
        pending_ = nullptr;
        lastDraw_ = Clock::now();
        logLine("frame %dx%d %s", pw, ph, kind.c_str());
    }
    drawStatus();
    if (info_) {
        std::vector<std::string> lines = opt_.info;
        if (!lines.empty()) lines.push_back("");
        lines.push_back("^L address  ^R reload  Alt-\xe2\x86\x90/\xe2\x86\x92 back/forward  ^N next tab");
        lines.push_back("^B status bar  ^D/^X finish/cancel a handoff  ^G close  ^Q quit");
        put(overlay(lines, cols_, pr));
    }
    if (fresh) ack(lastFrame_);
}

void Viewer::drawStatus() {
    if (parser_.promptOpen()) { put(promptRow(parser_.promptText(), cols_, rows_)); return; }
    if (!statusVisible_) return;
    std::vector<std::string> fields;
    if (handoff_.active) fields.push_back("HANDOFF: " + handoff_.message + " \xe2\x80\x94 ^D done ^X cancel");
    if (opt_.hosting) fields.push_back("hosting :" + std::to_string(opt_.port));
    else if (!opt_.cdpUrl.empty()) fields.push_back("cdp " + opt_.cdpUrl);
    else fields.push_back("attached " + opt_.host + ":" + std::to_string(opt_.port));
    if (!tabLabel_.empty()) fields.push_back(tabLabel_);
    if (!error_.empty()) fields.push_back("! " + error_);
    fields.push_back(url_.empty() ? title_ : url_);
    if (!last_.empty()) fields.push_back(last_);
    fields.push_back("^G info ^L url ^Q quit");
    put(statusRow(fields, cols_, rows_));
}

bool Viewer::handleInput(const InputEvent& e) {
    using K = InputEvent::Kind;
    switch (e.kind) {
    case K::Quit: return false;
    case K::Text: {
        Job j{Job::Text};
        j.s = e.text;
        in_->push(j);
        logLine("input text %s", json(e.text).dump().c_str());
        setLast("typed " + json(shorten(e.text, 20)).dump());
        break;
    }
    case K::Key: {
        Job j{Job::Key};
        j.s = e.text;
        in_->push(j);
        logLine("input key %s", e.text.c_str());
        setLast("key " + e.text);
        break;
    }
    case K::Click: {
        int x, y;
        if (e.row >= pageRows() || !mapCellToPage(map_, e.col, e.row, x, y)) break;
        Job j{Job::Click};
        j.x = x, j.y = y, j.button = e.button;
        in_->push(j);
        logLine("input click %d,%d", x, y);
        setLast(std::string(e.button == MouseButton::Left ? "click " : e.button == MouseButton::Right ? "right-click " : "middle-click ") +
                std::to_string(x) + "," + std::to_string(y));
        break;
    }
    case K::Scroll: {
        int x = 0, y = 0;
        bool inside = e.row < pageRows() && mapCellToPage(map_, e.col, e.row, x, y);
        Job j{Job::Scroll};
        j.x = x, j.y = y, j.dy = e.dy, j.inside = inside;
        in_->push(j);
        logLine("input scroll %d,%d %d", x, y, e.dy);
        setLast(e.dy > 0 ? "scroll \xe2\x86\x93" : "scroll \xe2\x86\x91");
        break;
    }
    case K::Navigate: {
        Job j{Job::Call};
        j.s = "Page.navigate";
        j.params = {{"url", e.text}};
        in_->push(j);
        logLine("navigate %s", e.text.c_str());
        last_ = "go " + shorten(e.text, 40);
        if (!statusVisible_ && !lastFrame_.is_null()) drawFrame(false);
        drawStatus();
        break;
    }
    case K::Reload: case K::Back: case K::Forward: {
        Job j{Job::Call};
        j.s = e.kind == K::Reload ? "Page.reload" : e.kind == K::Back ? "back" : "forward";
        in_->push(j);
        const char* n = e.kind == K::Reload ? "reload" : e.kind == K::Back ? "back" : "forward";
        logLine("%s", n);
        setLast(n);
        break;
    }
    case K::NextTab: {
        if (pageLevel_) break;
        json pages = pageTargets(*f_, nullptr);
        if (pages.size() < 2) break;
        size_t cur = 0;
        for (size_t i = 0; i < pages.size(); i++) if (pages[i].value("targetId", "") == targetId_) cur = i;
        size_t next = (cur + 1) % pages.size();
        std::string why;
        if (!setupTab(pages[next].value("targetId", ""), &why)) { error_ = why; drawStatus(); break; }
        logLine("tab %zu/%zu", next + 1, pages.size());
        last_ = "tab " + std::to_string(next + 1);
        layoutChanged(false);
        break;
    }
    case K::ToggleStatus:
        statusVisible_ = !statusVisible_;
        layoutChanged(true);
        break;
    case K::ToggleInfo:
        info_ = !info_;
        if (!lastFrame_.is_null()) drawFrame(false);
        else if (info_) put(overlay(opt_.info, cols_, pageRows()));
        break;
    case K::HandoffDone: case K::HandoffCancel: {
        if (!handoff_.active) break;
        Job j{Job::Call};
        j.s = e.kind == K::HandoffDone ? "Anoa.handoffDone" : "Anoa.handoffCancel";
        j.params = {{"id", handoff_.id}};
        in_->push(j);
        logLine("handoff %s %d", e.kind == K::HandoffDone ? "done" : "cancel", handoff_.id);
        setLast(e.kind == K::HandoffDone ? "handoff done" : "handoff cancelled");
        break;
    }
    case K::PromptChanged:
        // A prompt over a hidden status bar borrowed a page row: give it back when it closes.
        if (!parser_.promptOpen() && !statusVisible_ && !lastFrame_.is_null()) drawFrame(false);
        else drawStatus();
        break;
    }
    return true;
}

bool Viewer::reconnect() {
    if (opt_.hosting) return false;
    error_ = "connection lost \xe2\x80\x94 reconnecting";
    drawStatus();
    for (int attempt = 0; attempt < 5; attempt++) {
        for (int i = 0; i < 10; i++) {
            if (term::quitSignalled()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        in_.reset();
        sid_.clear();
        casting_ = false;
        std::string why;
        if (open(&why)) { error_.clear(); layoutChanged(false); return true; }
    }
    return false;
}

int Viewer::run() {
    // How and how big to draw is known before the first screencast is asked for.
    term::Gfx g;
    if (!term::parseGfx(opt_.gfx, g)) g = term::Gfx::Auto;
    gfx_ = g == term::Gfx::Auto ? term::detectGfx() : g;
    if (gfx_ == term::Gfx::Auto) gfx_ = term::Gfx::Halfblock;
    term::size(cols_, rows_);
    term::cellSize(cellW_, cellH_);
    std::string why;
    if (!open(&why)) {
        fprintf(stderr, "anoa-engine terminal: %s\n", why.c_str());
        return why.find("token") != std::string::npos || why.find("listening") != std::string::npos ? kNoBrowser : kFailed;
    }
    // The tab is attached and casting; from here the terminal belongs to the viewer.
    if (!term::enterRaw()) { fprintf(stderr, "anoa-engine terminal: cannot put the terminal in raw mode\n"); return kFailed; }
    term::installSignals();
    logLine("start mode=%s gfx=%s cols=%d rows=%d", opt_.hosting ? "hosting" : opt_.cdpUrl.empty() ? "attached" : "cdp", term::gfxName(gfx_), cols_, rows_);
    term::writeAll("\x1b[2J");
    drawStatus();

    const int period = 1000 / std::clamp(opt_.fps, 1, 120);
    int rc = 0;
    bool running = true;
    while (running) {
        if (term::quitSignalled()) break;
        if (term::takeResized()) {
            term::size(cols_, rows_);
            term::cellSize(cellW_, cellH_);
            logLine("resize %dx%d", cols_, rows_);
            layoutChanged(true);
        }
        // Wait for input, but not past the moment a waiting frame may be drawn.
        int timeout = 10;
        if (!pending_.is_null()) {
            auto due = lastDraw_ + std::chrono::milliseconds(period);
            timeout = (int)std::clamp<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(due - Clock::now()).count(), 0, 10);
        }
        pollfd p{STDIN_FILENO, POLLIN, 0};
        int n = poll(&p, 1, timeout);
        if (n > 0) {
            std::string burst;
            char buf[4096];
            bool eof = false;
            while (burst.size() < 65536) {
                ssize_t k = read(STDIN_FILENO, buf, sizeof buf);
                if (k > 0) { burst.append(buf, (size_t)k); continue; }
                if (k == 0) { eof = burst.empty() && (p.revents & POLLIN); break; }
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) break;
                eof = true;
                break;
            }
            if ((p.revents & (POLLHUP | POLLERR | POLLNVAL)) && burst.empty()) eof = true;
            for (auto& e : parser_.feed(burst.data(), burst.size()))
                if (!handleInput(e)) { running = false; break; }
            if (eof) running = false;
            if (!running) break;
        }
        // Events: keep only the newest frame (the older one is acked unseen, so the stream keeps coming).
        for (json ev; !(ev = f_->nextEvent(0)).is_null();) {
            std::string m = ev.value("method", ""), sid = ev.value("sessionId", "");
            auto& prm = ev["params"];
            if (m == "Page.screencastFrame" && sid == sid_) {
                if (pending_.is_object()) ack(pending_);
                pending_ = prm;
            } else if (m == "Target.targetInfoChanged" && prm["targetInfo"].value("targetId", "") == targetId_) {
                url_ = prm["targetInfo"].value("url", url_);
                title_ = prm["targetInfo"].value("title", title_);
                drawStatus();
            } else if (m == "Page.frameNavigated" && sid == sid_ && !prm["frame"].contains("parentId")) {
                url_ = prm["frame"].value("url", url_);
                drawStatus();
            } else if (m == "Target.targetCreated" || m == "Target.targetDestroyed") {
                bool ours = m == "Target.targetDestroyed" && prm.value("targetId", "") == targetId_;
                if (ours) {
                    std::string why2, next = chooseTarget(*f_, "", &why2);
                    if (next.empty() || !setupTab(next, &why2)) { error_ = "tab closed"; drawStatus(); }
                    else layoutChanged(false);
                } else {
                    refreshTabs();
                    drawStatus();
                }
            } else if (m == "Target.detachedFromTarget" && prm.value("sessionId", "") == sid_ && !sid_.empty()) {
                sid_.clear();
                casting_ = false;
                std::string why2, next = chooseTarget(*f_, "", &why2);
                if (!next.empty() && setupTab(next, &why2)) layoutChanged(false);
            } else if (m == "Anoa.handoffRequested" && sid == sid_) {
                handoff_ = {true, prm.value("id", 0), prm.value("message", "")};
                logLine("handoff requested %d", handoff_.id);
                if (!statusVisible_) { statusVisible_ = true; layoutChanged(true); }
                drawStatus();
            } else if (m == "Anoa.handoffEnded" && sid == sid_ && prm.value("id", -1) == handoff_.id) {
                handoff_.active = false;
                logLine("handoff ended %d %s", handoff_.id, prm.value("reason", "").c_str());
                drawStatus();
            }
        }
        if (auto e = in_->takeError(); !e.empty()) { error_ = e; drawStatus(); }
        if (!pending_.is_null() && Clock::now() - lastDraw_ >= std::chrono::milliseconds(period)) {
            if (!error_.empty() && error_.rfind("undecodable", 0) == 0) error_.clear();
            drawFrame(true);
        }
        if (f_->lost() && !reconnect()) { rc = 1; break; }
    }

    logLine("quit");
    if (f_ && !f_->lost()) {
        stopCast();
        if (opt_.fit && !opt_.hosting) f_->call("Emulation.clearDeviceMetricsOverride", json::object(), sid_, 3000);
    }
    if (gfx_ == term::Gfx::Kitty) term::writeAll(kittyClear());
    term::restore();
    in_.reset();
    if (rc) fprintf(stderr, "anoa-engine terminal: lost the browser at %s\n",
                    opt_.cdpUrl.empty() ? (opt_.host + ":" + std::to_string(opt_.port)).c_str() : opt_.cdpUrl.c_str());
    return rc;
}

// ---- the command ----

struct Url { std::string scheme, host, path; int port = 0; };

bool parseUrl(const std::string& s, Url& u) {
    size_t p = s.find("://");
    if (p == std::string::npos) return false;
    u.scheme = s.substr(0, p);
    std::string rest = s.substr(p + 3);
    size_t slash = rest.find('/');
    std::string hp = rest.substr(0, slash);
    u.path = slash == std::string::npos ? "" : rest.substr(slash);
    size_t colon = hp.rfind(':');
    u.host = colon == std::string::npos ? hp : hp.substr(0, colon);
    u.port = colon == std::string::npos ? (u.scheme == "https" || u.scheme == "wss" ? 443 : 80) : atoi(hp.c_str() + colon + 1);
    return !u.host.empty() && u.port > 0;
}

/// GET over plain HTTP; the body, or empty with `why`.
std::string httpGet(const std::string& host, int port, const std::string& path, const std::string& token, std::string* why) {
    sock_t fd = netConnect(host, port);
    if (fd == kBadSock) { *why = "nothing is listening on " + host + ":" + std::to_string(port); return ""; }
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) + "\r\nConnection: close\r\n";
    if (!token.empty()) req += "Authorization: Bearer " + token + "\r\n";
    req += "\r\n";
    std::string resp;
    if (netSendAll(fd, req)) {
        char buf[8192];
        auto deadline = Clock::now() + std::chrono::seconds(10);
        while (Clock::now() < deadline) {
            pollfd p{fd, POLLIN, 0};
            if (netPoll(&p, 1, 1000) <= 0) continue;
            int n = (int)::recv(fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            resp.append(buf, n);
        }
    }
    netClose(fd);
    size_t e = resp.find("\r\n\r\n");
    if (e == std::string::npos || resp.find(" 200 ") > resp.find("\r\n")) { *why = "unexpected reply from " + host + ":" + std::to_string(port) + path; return ""; }
    std::string body = resp.substr(e + 4);
    if (resp.substr(0, e).find("chunked") != std::string::npos) {   // de-chunk
        std::string out;
        for (size_t i = 0; i < body.size();) {
            size_t le = body.find("\r\n", i);
            if (le == std::string::npos) break;
            size_t len = strtoul(body.substr(i, le - i).c_str(), nullptr, 16);
            if (!len) break;
            out += body.substr(le + 2, len);
            i = le + 2 + len + 2;
        }
        body = out;
    }
    return body;
}

/// --cdp: the WebSocket to dial (host, port, path). An http(s) URL is discovered through /json/version (the
/// browser endpoint) or else /json/list (the first page); the path is taken from the answer, the host and
/// port from what the user typed (the endpoint may sit behind a tunnel or a proxy).
bool resolveCdp(const std::string& cdp, const std::string& token, Url& ws, std::string* why) {
    Url u;
    if (!parseUrl(cdp, u)) { *why = "cannot read --cdp " + cdp; return false; }
    if (u.scheme == "https" || u.scheme == "wss") { *why = "--cdp: TLS endpoints are not supported (use an SSH tunnel to reach it over plain http)"; return false; }
    if (u.scheme == "ws") { ws = u; return true; }
    if (u.scheme != "http") { *why = "--cdp takes http://host:port or ws://host:port/devtools/…"; return false; }
    std::string base = u.path.empty() || u.path == "/" ? "" : u.path;
    if (!base.empty() && base.back() == '/') base.pop_back();
    auto take = [&](const std::string& wsUrl) {
        Url w;
        if (!parseUrl(wsUrl, w)) return false;
        ws = u;
        ws.scheme = "ws";
        ws.path = w.path;
        return true;
    };
    std::string w1;
    auto v = json::parse(httpGet(u.host, u.port, base + "/json/version", token, &w1), nullptr, false);
    if (v.is_object() && v.contains("webSocketDebuggerUrl") && take(v["webSocketDebuggerUrl"].get<std::string>())) return true;
    std::string w2;
    auto l = json::parse(httpGet(u.host, u.port, base + "/json/list", token, &w2), nullptr, false);
    if (l.is_array())
        for (auto& t : l)
            if (t.value("type", "") == "page" && t.contains("webSocketDebuggerUrl") && take(t["webSocketDebuggerUrl"].get<std::string>())) return true;
    *why = "no CDP endpoint at " + cdp + (w1.empty() ? "" : " (" + w1 + ")");
    return false;
}

int usage(const std::string& m) {
    fprintf(stderr, "anoa-engine terminal: %s — try: anoa-engine help terminal\n", m.c_str());
    return kUsage;
}

}  // namespace

int runViewer(const ViewerOptions& opt, TransportFactory connect) {
    if (const char* p = getenv("ANOA_TERM_LOG"); p && *p && !gLog) gLog = fopen(p, "a");
    Viewer v(opt, std::move(connect));
    return v.run();
}

int runTerminalCommand(std::vector<std::string> args, int argc, char** argv) {
    ViewerOptions opt;
    opt.token = getenv("ANOA_TOKEN") ? getenv("ANOA_TOKEN") : "";
    std::string url, authToken, profile, downloadDir, bind = "127.0.0.1";
    bool headed = false, fitSet = false, fit = false;
    auto num = [](const std::string& s, int& out) {
        char* e = nullptr;
        long v = strtol(s.c_str(), &e, 10);
        if (s.empty() || *e) return false;
        out = (int)v;
        return true;
    };
    for (size_t i = 0; i < args.size(); i++) {
        std::string a = args[i], v;
        bool hasEq = false;
        if (startsWith(a, "--") && a.find('=') != std::string::npos) { v = a.substr(a.find('=') + 1); a = a.substr(0, a.find('=')); hasEq = true; }
        static const std::set<std::string> valued = {"--port", "-p", "--remote-debugging-port", "--host", "--token", "--auth-token", "--cdp",
                                                     "--fps", "--gfx", "--tab", "--user-data-dir", "--download-dir", "--bind"};
        if (valued.count(a) && !hasEq) {
            if (i + 1 >= args.size()) return usage(a + " needs a value");
            v = args[++i];
        }
        if (a == "--help" || a == "-h") return runHelp({"terminal"}, std::cout, std::cerr);
        else if (a == "--port" || a == "-p" || a == "--remote-debugging-port") {
            if (!num(v, opt.port) || opt.port < 0 || opt.port > 65535) return usage("bad port '" + v + "'");
        } else if (a == "--host") opt.host = v;
        else if (a == "--token") opt.token = v;
        else if (a == "--auth-token") authToken = v;
        else if (a == "--cdp") opt.cdpUrl = v;
        else if (a == "--fps") { if (!num(v, opt.fps) || opt.fps < 1 || opt.fps > 120) return usage("--fps takes 1-120"); }
        else if (a == "--gfx") { term::Gfx g; if (!term::parseGfx(v, g)) return usage("--gfx takes auto, halfblock, iterm or kitty"); opt.gfx = v; }
        else if (a == "--tab") opt.tab = v;
        else if (a == "--fit") { fitSet = true; fit = true; }
        else if (a == "--no-fit") { fitSet = true; fit = false; }
        else if (a == "--headed") headed = true;
        else if (a == "--headless" || a == "--quiet") {}
        else if (a == "--user-data-dir") profile = v;
        else if (a == "--download-dir") downloadDir = v;
        else if (a == "--bind") bind = v;
        else if (startsWith(a, "-")) return usage("unknown option " + args[i]);
        else if (url.empty()) url = normalizeURL(a);
        else return usage("one url at most (got '" + url + "' and '" + a + "')");
    }
    // Nothing to drive and nothing to paint: refuse before starting anything.
    if (!term::isTty()) { fprintf(stderr, "anoa-engine terminal: stdin/stdout must be a terminal\n"); return kFailed; }

    // --cdp: any endpoint, attach only.
    if (!opt.cdpUrl.empty()) {
        Url ws;
        std::string why;
        if (!resolveCdp(opt.cdpUrl, opt.token, ws, &why)) { fprintf(stderr, "anoa-engine terminal: %s\n", why.c_str()); return kNoBrowser; }
        opt.fit = fitSet && fit;
        opt.info = {"cdp    " + opt.cdpUrl, "  ws     ws://" + ws.host + ":" + std::to_string(ws.port) + ws.path};
        std::string token = opt.token;
        return runViewer(opt, [ws, token](std::string* why) -> std::unique_ptr<AgentTransport> {
            auto t = std::make_unique<WebSocketTransport>();
            if (!t->connectPath(ws.host, ws.port, ws.path, token, why)) return nullptr;
            return t;
        });
    }

    // A browser on the port: attach to it, and leave it running.
    WebSocketTransport::Error kind = WebSocketTransport::Error::None;
    std::string why;
    if (opt.port != 0) {
        WebSocketTransport probe;
        bool up = probe.connect(opt.host, opt.port, opt.token, &why, &kind);
        if (up || kind == WebSocketTransport::Error::Unauthorized) {
            if (!up) { fprintf(stderr, "anoa-engine terminal: %s\n", why.c_str()); return kNoBrowser; }
            if (!url.empty()) {   // start there: navigate the tab about to be shown
                std::string w;
                std::string target = chooseTarget(probe, opt.tab, &w);
                std::string sid = target.empty() ? "" : attachTo(probe, target, &w);
                if (!sid.empty()) probe.call("Page.navigate", {{"url", url}}, sid, 15000);
            }
            opt.fit = fitSet && fit;
            std::string base = "http://" + opt.host + ":" + std::to_string(opt.port);
            opt.info = {"attached to " + opt.host + ":" + std::to_string(opt.port) + " (it keeps running when this terminal quits)",
                        "  view   " + base + "/view" + (opt.token.empty() ? "" : "?token=" + opt.token),
                        "  cli    " + (opt.token.empty() ? "" : "ANOA_TOKEN=" + opt.token + " ") + "anoa-engine snapshot -i" +
                            (opt.host == "127.0.0.1" ? "" : " --host " + opt.host) + " --port " + std::to_string(opt.port)};
            std::string host = opt.host, token = opt.token;
            int port = opt.port;
            return runViewer(opt, [host, port, token](std::string* why) -> std::unique_ptr<AgentTransport> {
                auto t = std::make_unique<WebSocketTransport>();
                if (!t->connect(host, port, token, why)) return nullptr;
                return t;
            });
        }
        if (kind == WebSocketTransport::Error::Protocol) {
            fprintf(stderr, "anoa-engine terminal: %s:%d answers, but not as anoa-engine (%s)\n", opt.host.c_str(), opt.port, why.c_str());
            return kFailed;
        }
        if (!isLoopback(opt.host)) {
            fprintf(stderr, "anoa-engine terminal: no browser at %s:%d\n", opt.host.c_str(), opt.port);
            return kNoBrowser;
        }
    }

    // Nothing listening: this process becomes the browser — headless, with CDP, MCP and /view on the port, for
    // as long as the terminal is open.
    gBrowser.headless = !headed;
    gBrowser.authToken = authToken == "auto" ? newId() : authToken;
    gBrowser.bindAddr = bind;
    if (!isLoopback(bind) && gBrowser.authToken.empty()) { gBrowser.authToken = newId(); gBrowser.tokenGenerated = true; }
    if (!downloadDir.empty()) gBrowser.downloadDir = downloadDir;
    for (int i = 1; i < argc; i++) {   // --user-data-dir / --download-dir given before the verb
        if (startsWith(argv[i], "--user-data-dir=") && profile.empty()) profile = argv[i] + 16;
        if (startsWith(argv[i], "--download-dir=") && downloadDir.empty()) gBrowser.downloadDir = argv[i] + 15;
    }
    // Everything the browser (and WebKit's child processes, and a private Xvfb) writes to stderr would land on
    // the picture: send it elsewhere, and keep the real stderr for the lines printed after the terminal is back.
    int realErr = dup(STDERR_FILENO);
    const char* errPath = getenv("ANOA_TERM_STDERR");
    int sink = open(errPath && *errPath ? errPath : "/dev/null", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (sink >= 0) { dup2(sink, STDERR_FILENO); close(sink); }
    setenv("NO_AT_BRIDGE", "1", 0);
    auto realPrint = [realErr](const std::string& s) { (void)!write(realErr, s.data(), s.size()); };

    platform::init();
    gBrowser.defaultCtx->store = platform::createStore(true, profile);
    int bound = startServer(opt.port);
    if (bound < 0) {
        realPrint("anoa-engine terminal: cannot listen on " + bind + ":" + std::to_string(opt.port) + "\n");
        return kFailed;
    }
    gBrowser.port = opt.port = bound;
    opt.hosting = true;
    opt.token = gBrowser.authToken;
    opt.fit = fitSet ? fit : true;
    opt.info = bannerLines(headed ? "windowed, for this terminal" : "headless, for this terminal");
    Tab* first = gBrowser.newTab(url.empty() ? "about:blank" : url);
    auto serve = [opt, realErr, realPrint] {
        std::thread([opt, realErr, realPrint] {
            int rc = runViewer(opt, [](std::string*) -> std::unique_ptr<AgentTransport> { return std::make_unique<InProcessTransport>(); });
            // The terminal is back: say what was running, then the browser goes with the viewer.
            dup2(realErr, STDERR_FILENO);
            std::string out = "anoa-engine terminal: stopped the browser that served:\n";
            for (auto& l : opt.info) out += l + "\n";
            realPrint(out);
            std::_Exit(rc);
        }).detach();
    };
    if (gBrowser.tab(first->id)) serve();
    else first->whenAnnounced.push_back(serve);
    platform::run();
    return 0;
}
