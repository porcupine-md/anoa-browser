// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Terminal bytes → viewer events. Ported from anoa-browser src/terminal/terminal_ui.cpp (processInput,
// feedUrlPrompt). The rule that shaped it there: a sequence that has not fully arrived is kept, never guessed
// at. A lone ESC is therefore never a key (telling it from the start of an arrow or mouse report needs a
// timeout, and guessing is what made split sequences type their letters into the page — anoa-browser bug-002).

#include "input.hpp"

#include <cctype>

namespace {

using Kind = InputEvent::Kind;

// A CSI body longer than this without a final byte is garbage, not a sequence still arriving: drop the ESC so
// one stray byte cannot hold the keyboard forever.
constexpr size_t kMaxCsi = 64;

bool isFinal(unsigned char c) { return c >= 0x40 && c <= 0x7E; }

// Bytes at the end of `s` that start a UTF-8 character whose continuation bytes have not arrived yet.
size_t utf8Tail(const std::string& s) {
    size_t n = s.size();
    for (size_t back = 1; back <= 3 && back <= n; back++) {
        unsigned char c = (unsigned char)s[n - back];
        if ((c & 0xC0) == 0x80) continue;   // continuation: keep looking for the lead byte
        size_t need = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
        return need > back ? back : 0;
    }
    return 0;
}

InputEvent ev(Kind k, std::string text = {}) {
    InputEvent e{k, std::move(text)};
    return e;
}

bool isLocalHost(const std::string& host) {
    return host == "localhost" || host.rfind("127.", 0) == 0 || host == "0.0.0.0" || host == "[::1]";
}

}  // namespace

std::string normalizeAddress(const std::string& typed) {
    size_t a = typed.find_first_not_of(" \t\r\n"), b = typed.find_last_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    std::string url = typed.substr(a, b - a + 1);
    size_t colon = url.find(':');
    if (colon != std::string::npos && colon > 1) {
        // A scheme is letters, digits, '+', '-', '.' before the colon (more than one character: "c:" is a drive);
        // a digit right after the colon is a port ("localhost:8080"), and no scheme is spelled that way.
        bool schemeLike = true;
        for (size_t i = 0; i < colon && schemeLike; i++) {
            unsigned char c = (unsigned char)url[i];
            schemeLike = isalnum(c) || c == '+' || c == '-' || c == '.';
        }
        bool portLike = colon + 1 < url.size() && isdigit((unsigned char)url[colon + 1]);
        if (schemeLike && !portLike) return url;
    }
    // Local servers rarely speak TLS: a bare local host (with or without a port) gets http.
    size_t end = url.find_first_of(":/?#");
    std::string host = url.substr(0, end);
    return (isLocalHost(host) ? "http://" : "https://") + url;
}

void InputParser::openPrompt(const std::string& initial) {
    prompt_ = true;
    promptText_ = initial;
}

std::vector<InputEvent> InputParser::feed(const char* data, size_t len) {
    buf_.append(data, len);
    std::vector<InputEvent> out;
    std::string text;   // printable bytes, sent as one Text event (a paste burst stays one event)

    auto flushText = [&] {
        if (!text.empty()) out.push_back(ev(Kind::Text, std::move(text)));
        text.clear();
    };
    auto promptChanged = [&] {
        if (out.empty() || out.back().kind != Kind::PromptChanged) out.push_back(ev(Kind::PromptChanged));
    };
    auto key = [&](const char* name) { flushText(); out.push_back(ev(Kind::Key, name)); };
    auto nav = [&](Kind k) { flushText(); out.push_back(ev(k)); };

    size_t i = 0;
    bool quit = false;   // nothing after a quit is read: what follows stays buffered, unacted on
    while (i < buf_.size() && !quit) {
        unsigned char c = (unsigned char)buf_[i];

        if (c == 0x1b) {
            flushText();
            if (i + 1 >= buf_.size()) break;   // lone ESC so far: wait
            unsigned char n = (unsigned char)buf_[i + 1];
            if (n == '[') {
                size_t j = i + 2;
                while (j < buf_.size() && !isFinal((unsigned char)buf_[j])) j++;
                if (j >= buf_.size()) {
                    if (j - i > kMaxCsi) { i++; continue; }
                    break;   // final byte not here yet
                }
                std::string params = buf_.substr(i + 2, j - i - 2);
                char fin = buf_[j];
                i = j + 1;
                if (prompt_) continue;   // the prompt swallows whole sequences
                if (!params.empty() && params[0] == '<' && (fin == 'M' || fin == 'm')) {
                    // SGR mouse: ESC [ < btn ; col ; row M (press) / m (release), 1-based.
                    int nums[3] = {0, 0, 0}, k = 0;
                    bool ok = true;
                    for (size_t p = 1; p < params.size() && ok; p++) {
                        char d = params[p];
                        if (isdigit((unsigned char)d)) nums[k] = nums[k] * 10 + (d - '0');
                        else if (d == ';' && k < 2) k++;
                        else ok = false;
                    }
                    if (!ok || k != 2 || fin != 'M') continue;   // releases, malformed
                    int btn = nums[0];
                    InputEvent e{Kind::Click, {}};
                    e.col = nums[1] - 1;
                    e.row = nums[2] - 1;
                    // Modifier (4/8/16) and motion (32) bits: not something the page can be sent faithfully.
                    if (btn >= 0 && btn <= 2) {
                        e.button = btn == 0 ? MouseButton::Left : btn == 1 ? MouseButton::Middle : MouseButton::Right;
                        out.push_back(e);
                    } else if (btn == 64 || btn == 65) {
                        e.kind = Kind::Scroll;
                        e.dy = btn == 64 ? -1 : 1;
                        out.push_back(e);
                    }
                    continue;
                }
                // Modified keys arrive as ESC [ 1 ; <mod> <final>; Alt (3) on ←/→ is the viewer's history pair.
                std::string mod;
                if (size_t semi = params.find(';'); semi != std::string::npos) mod = params.substr(semi + 1);
                if ((fin == 'C' || fin == 'D') && mod == "3") { nav(fin == 'D' ? Kind::Back : Kind::Forward); continue; }
                switch (fin) {
                case 'A': key("up"); break;
                case 'B': key("down"); break;
                case 'C': key("right"); break;
                case 'D': key("left"); break;
                case 'H': key("home"); break;
                case 'F': key("end"); break;
                case 'Z': key("tab"); break;   // Shift-Tab; no modifiers through the seam, so a plain Tab
                case '~': {
                    std::string num = params.substr(0, params.find(';'));
                    if (num == "1" || num == "7") key("home");
                    else if (num == "4" || num == "8") key("end");
                    else if (num == "3") key("delete");
                    else if (num == "5") key("pageup");
                    else if (num == "6") key("pagedown");
                    break;
                }
                default: break;   // any other CSI (focus reports, replies) is dropped whole
                }
                continue;
            }
            if (n == 'O') {   // SS3: arrows in application-cursor mode
                if (i + 2 >= buf_.size()) break;
                char fin = buf_[i + 2];
                i += 3;
                if (prompt_) continue;
                switch (fin) {
                case 'A': key("up"); break;
                case 'B': key("down"); break;
                case 'C': key("right"); break;
                case 'D': key("left"); break;
                case 'H': key("home"); break;
                case 'F': key("end"); break;
                default: break;
                }
                continue;
            }
            if (n == 0x1b) {
                // ESC ESC [ C/D: Alt-arrow as some terminals (macOS Terminal with "Option as Meta") send it.
                if (i + 2 >= buf_.size()) break;
                if (buf_[i + 2] == '[') {
                    if (i + 3 >= buf_.size()) break;
                    char fin = buf_[i + 3];
                    if (fin == 'C' || fin == 'D') {
                        i += 4;
                        if (!prompt_) nav(fin == 'D' ? Kind::Back : Kind::Forward);
                        continue;
                    }
                }
                i++;   // a doubled ESC: drop the first, read the second fresh
                continue;
            }
            // ESC + byte: Alt-<key>. Alt-b / Alt-f are the readline word moves macOS terminals send for
            // Option-←/→; anything else has no page meaning without modifiers and is dropped.
            i += 2;
            if (!prompt_ && (n == 'b' || n == 'f')) nav(n == 'b' ? Kind::Back : Kind::Forward);
            continue;
        }

        if (prompt_) {
            i++;
            if (c == 3 || c == 7) { prompt_ = false; promptText_.clear(); promptChanged(); }
            else if (c == '\r' || c == '\n') {
                std::string url = normalizeAddress(promptText_);
                prompt_ = false;
                promptText_.clear();
                promptChanged();
                if (!url.empty()) out.push_back(ev(Kind::Navigate, url));
                if (c == '\r' && i < buf_.size() && buf_[i] == '\n') i++;
            } else if (c == 127 || c == 8) {
                if (!promptText_.empty()) {
                    // A whole UTF-8 character, not a byte: half a character leaves the row unprintable.
                    size_t k = promptText_.size() - 1;
                    while (k > 0 && ((unsigned char)promptText_[k] & 0xC0) == 0x80) k--;
                    promptText_.resize(k);
                }
                promptChanged();
            } else if (c == 21) { promptText_.clear(); promptChanged(); }
            else if (c >= 32) { promptText_ += (char)c; promptChanged(); }
            continue;
        }

        i++;
        switch (c) {
        case 3: case 17: flushText(); out.push_back(ev(Kind::Quit)); quit = true; break;   // Ctrl-C / Ctrl-Q (ISIG is off)
        case 12: flushText(); openPrompt(); promptChanged(); break;           // Ctrl-L
        case 18: nav(Kind::Reload); break;
        case 14: nav(Kind::NextTab); break;
        case 2: nav(Kind::ToggleStatus); break;
        case 7: nav(Kind::ToggleInfo); break;
        case 4: nav(Kind::HandoffDone); break;
        case 24: nav(Kind::HandoffCancel); break;
        case '\r': case '\n':
            key("enter");
            if (c == '\r' && i < buf_.size() && buf_[i] == '\n') i++;   // a pasted CRLF is one line break
            break;
        case 127: case 8: key("backspace"); break;
        case '\t': key("tab"); break;
        default:
            if (c >= 32) text += (char)c;   // printable ASCII and UTF-8 bytes; other control bytes are dropped
            break;
        }
    }
    buf_.erase(0, i);
    // A read can end inside a UTF-8 character: hold its first bytes back for the next feed rather than send a
    // broken character now.
    if (size_t tail = utf8Tail(text); tail > 0 && buf_.empty()) {
        buf_ = text.substr(text.size() - tail);
        text.resize(text.size() - tail);
    }
    flushText();
    return out;
}
