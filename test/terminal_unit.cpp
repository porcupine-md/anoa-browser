// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Unit tests for the pure parts of `anoa-engine terminal`: the input parser, the renderers, the PNG decoder
// and the cell map. Cases ported from anoa-browser tests/unit/test_terminal_ui.cpp where they apply.
//
//   cmake --build build --target terminal-unit && ./build/terminal-unit

#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "input.hpp"
#include "render.hpp"

static int gChecks = 0, gFailed = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        gChecks++;                                                               \
        if (!(cond)) { gFailed++; fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

using K = InputEvent::Kind;

static std::vector<InputEvent> feed(InputParser& p, const std::string& s) { return p.feed(s.data(), s.size()); }
// Byte by byte, collecting every event: a split anywhere must give the same result as one read.
static std::vector<InputEvent> feedBytes(InputParser& p, const std::string& s) {
    std::vector<InputEvent> all;
    for (char c : s) for (auto& e : p.feed(&c, 1)) all.push_back(e);
    return all;
}
static bool one(const std::vector<InputEvent>& v, K k, const std::string& text = "") {
    return v.size() == 1 && v[0].kind == k && v[0].text == text;
}
static size_t count(const std::string& hay, const std::string& needle) {
    size_t n = 0;
    for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + needle.size())) n++;
    return n;
}

// ---- a tiny PNG encoder, so the decoder is tested on files whose pixels are known ----
static void put32(std::string& s, uint32_t v) { for (int i = 3; i >= 0; i--) s += (char)(v >> (i * 8) & 255); }
static void chunk(std::string& png, const char* type, const std::string& body) {
    put32(png, (uint32_t)body.size());
    std::string tb = std::string(type, 4) + body;
    png += tb;
    put32(png, (uint32_t)crc32(0, (const Bytef*)tb.data(), (uInt)tb.size()));
}
// `rows` are unfiltered scanlines; each row is filtered with filters[y % filters.size()].
static std::string makePng(int w, int h, int ctype, const std::vector<std::string>& rows, const std::vector<int>& filters,
                           const std::string& plte = "") {
    int ch = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : 4;
    size_t stride = (size_t)w * ch;
    std::string raw, prev(stride, '\0');
    for (int y = 0; y < h; y++) {
        int f = filters[y % filters.size()];
        const std::string& cur = rows[y];
        raw += (char)f;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= (size_t)ch ? (unsigned char)cur[x - ch] : 0, b = (unsigned char)prev[x],
                c = x >= (size_t)ch ? (unsigned char)prev[x - ch] : 0, v = (unsigned char)cur[x], pred = 0;
            if (f == 1) pred = a;
            else if (f == 2) pred = b;
            else if (f == 3) pred = (a + b) >> 1;
            else if (f == 4) {
                int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
                pred = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            }
            raw += (char)(unsigned char)(v - pred);
        }
        prev = cur;
    }
    uLongf zl = compressBound(raw.size());
    std::string z(zl, '\0');
    compress((Bytef*)z.data(), &zl, (const Bytef*)raw.data(), raw.size());
    z.resize(zl);
    std::string png("\x89PNG\r\n\x1a\n", 8), ihdr;
    put32(ihdr, w); put32(ihdr, h);
    ihdr += (char)8; ihdr += (char)ctype; ihdr += '\0'; ihdr += '\0'; ihdr += '\0';
    chunk(png, "IHDR", ihdr);
    if (!plte.empty()) chunk(png, "PLTE", plte);
    // Two IDAT chunks: the decoder must join them.
    size_t half = z.size() / 2;
    chunk(png, "IDAT", z.substr(0, half));
    chunk(png, "IDAT", z.substr(half));
    chunk(png, "IEND", "");
    return png;
}
static unsigned char px(int x, int y, int c) { return (unsigned char)(x * 37 + y * 91 + c * 53 + x * y * 7); }

static void testParser() {
    {   // control keys
        InputParser p;
        CHECK(one(feed(p, "\r"), K::Key, "enter"));
        CHECK(one(feed(p, "\n"), K::Key, "enter"));
        CHECK(one(feed(p, "\r\n"), K::Key, "enter"));   // CRLF in a paste is one line break
        CHECK(one(feed(p, "\x7f"), K::Key, "backspace"));
        CHECK(one(feed(p, "\x08"), K::Key, "backspace"));
        CHECK(one(feed(p, "\t"), K::Key, "tab"));
        CHECK(one(feed(p, "\x03"), K::Quit));
        CHECK(one(feed(p, "\x11"), K::Quit));
        CHECK(one(feed(p, "\x12"), K::Reload));
        CHECK(one(feed(p, "\x0e"), K::NextTab));
        CHECK(one(feed(p, "\x02"), K::ToggleStatus));
        CHECK(one(feed(p, "\x07"), K::ToggleInfo));
        CHECK(one(feed(p, "\x04"), K::HandoffDone));
        CHECK(one(feed(p, "\x18"), K::HandoffCancel));
        CHECK(feed(p, "\x01\x05\x1f").empty());   // other control bytes are dropped
    }
    {   // named keys
        InputParser p;
        const char* seqs[][2] = {{"\x1b[A", "up"}, {"\x1b[B", "down"}, {"\x1b[C", "right"}, {"\x1b[D", "left"},
                                 {"\x1b[H", "home"}, {"\x1b[F", "end"}, {"\x1b[1~", "home"}, {"\x1b[4~", "end"},
                                 {"\x1b[3~", "delete"}, {"\x1b[5~", "pageup"}, {"\x1b[6~", "pagedown"},
                                 {"\x1bOA", "up"}, {"\x1bOD", "left"}, {"\x1b[1;2A", "up"}};
        for (auto& s : seqs) {
            CHECK(one(feed(p, s[0]), K::Key, s[1]));
            CHECK(one(feedBytes(p, s[0]), K::Key, s[1]));
        }
        auto v = feed(p, "\x1b[A\x1b[B\x1b[C\x1b[D");
        CHECK(v.size() == 4 && v[0].text == "up" && v[3].text == "left");
        // anoa-browser leaked "1~x" as text here; the whole CSI is consumed now, and only the "x" is typed.
        auto w = feed(p, "\x1b[1~x");
        CHECK(w.size() == 2 && w[0].text == "home" && w[1].kind == K::Text && w[1].text == "x");
    }
    {   // history: Alt-arrows in every spelling, split anywhere
        InputParser p;
        CHECK(one(feed(p, "\x1b[1;3D"), K::Back));
        CHECK(one(feed(p, "\x1b[1;3C"), K::Forward));
        CHECK(one(feedBytes(p, "\x1b[1;3D"), K::Back));
        CHECK(feed(p, "\x1b[1").empty());
        CHECK(feed(p, ";3").empty());
        CHECK(one(feed(p, "D"), K::Back));
        CHECK(one(feed(p, "\x1b\x1b[D"), K::Back));
        CHECK(one(feed(p, "\x1b\x1b[C"), K::Forward));
        CHECK(one(feed(p, "\x1b" "b"), K::Back));
        CHECK(one(feed(p, "\x1b" "f"), K::Forward));
        CHECK(feed(p, "\x1bx").empty());   // other Alt keys are dropped, not typed
    }
    {   // a lone ESC waits; no letters leak from a split sequence (anoa-browser bug-002)
        InputParser p;
        CHECK(feed(p, "\x1b").empty());
        CHECK(one(feed(p, "[A"), K::Key, "up"));
        CHECK(feed(p, "\x1b[").empty());
        CHECK(one(feed(p, "A"), K::Key, "up"));
        CHECK(feed(p, "hi\x1b").size() == 1);   // "hi" goes out, the ESC waits
        CHECK(one(feed(p, "[B"), K::Key, "down"));
        // Garbage that never ends does not hold the keyboard forever.
        std::string junk = "\x1b[" + std::string(80, '1');
        feed(p, junk);
        auto v = feed(p, "z");
        CHECK(!v.empty() && v.back().kind == K::Text);
    }
    {   // SGR mouse
        InputParser p;
        auto v = feed(p, "\x1b[<0;12;7M");
        CHECK(v.size() == 1 && v[0].kind == K::Click && v[0].col == 11 && v[0].row == 6 && v[0].button == MouseButton::Left);
        CHECK(feed(p, "\x1b[<0;12;7m").empty());   // release
        v = feed(p, "\x1b[<1;1;1M");
        CHECK(v.size() == 1 && v[0].button == MouseButton::Middle && v[0].col == 0 && v[0].row == 0);
        v = feed(p, "\x1b[<2;300;100M");   // beyond 223 columns: why SGR
        CHECK(v.size() == 1 && v[0].button == MouseButton::Right && v[0].col == 299 && v[0].row == 99);
        v = feed(p, "\x1b[<64;11;6M");
        CHECK(v.size() == 1 && v[0].kind == K::Scroll && v[0].dy == -1 && v[0].col == 10 && v[0].row == 5);
        v = feed(p, "\x1b[<65;11;6M");
        CHECK(v.size() == 1 && v[0].kind == K::Scroll && v[0].dy == 1);
        CHECK(feed(p, "\x1b[<32;5;5M").empty());   // motion
        CHECK(feed(p, "\x1b[<4;5;5M").empty());    // shift-click
        CHECK(feed(p, "\x1b[<16;5;5M").empty());   // ctrl-click
        CHECK(feed(p, "\x1b[").empty());
        v = feed(p, "<0;12;7M");
        CHECK(v.size() == 1 && v[0].kind == K::Click && v[0].col == 11);
        CHECK(feed(p, "\x1b[<0;12;7").empty());
        v = feed(p, "M");
        CHECK(v.size() == 1 && v[0].kind == K::Click && v[0].row == 6);
        v = feedBytes(p, "\x1b[<0;40;20M");
        CHECK(v.size() == 1 && v[0].kind == K::Click && v[0].col == 39 && v[0].row == 19);
    }
    {   // text: a paste burst is one event; UTF-8 split across reads is held back
        InputParser p;
        CHECK(one(feed(p, "hello world, a long paste"), K::Text, "hello world, a long paste"));
        CHECK(feed(p, "a\xC3").size() == 1);   // "a" goes, the lead byte waits
        CHECK(one(feed(p, "\xA9"), K::Text, "\xC3\xA9"));
        CHECK(feed(p, "\xE2\x82").empty());
        CHECK(one(feed(p, "\xAC"), K::Text, "\xE2\x82\xAC"));
        auto v = feed(p, "ab\rcd");
        CHECK(v.size() == 3 && v[0].text == "ab" && v[1].text == "enter" && v[2].text == "cd");
        v = feed(p, "q");   // no single-letter quit: q is typed
        CHECK(one(v, K::Text, "q"));
        v = feed(p, "x\x03y");
        CHECK(v.size() == 2 && v[0].text == "x" && v[1].kind == K::Quit);
    }
    {   // the address prompt
        InputParser p;
        auto v = feed(p, "\x0c");
        CHECK(one(v, K::PromptChanged) && p.promptOpen() && p.promptText().empty());
        v = feed(p, "example.com");
        CHECK(one(v, K::PromptChanged) && p.promptText() == "example.com");   // coalesced, nothing to the page
        v = feed(p, "\r");
        CHECK(v.size() == 2 && v[0].kind == K::PromptChanged && v[1].kind == K::Navigate && v[1].text == "https://example.com");
        CHECK(!p.promptOpen());
        // Ctrl-C cancels the line, not the session; a second one quits.
        feed(p, "\x0c" "abc");
        v = feed(p, "\x03");
        CHECK(one(v, K::PromptChanged) && !p.promptOpen());
        CHECK(one(feed(p, "\x03"), K::Quit));
        feed(p, "\x0c" "abc");
        CHECK(one(feed(p, "\x07"), K::PromptChanged) && !p.promptOpen());   // Ctrl-G cancels too
        // Backspace removes a whole UTF-8 character; Ctrl-U clears.
        feed(p, "\x0c" "a\xC3\xA9");
        feed(p, "\x7f");
        CHECK(p.promptText() == "a");
        feed(p, "bc\x15");
        CHECK(p.promptText().empty());
        // Sequences are swallowed whole, even split; nothing reaches the page.
        v = feed(p, "x\x1b[A\x1b[<0;3;3M\x1b");
        CHECK(one(v, K::PromptChanged) && p.promptText() == "x");
        v = feed(p, "[Dy");
        CHECK(p.promptText() == "xy");
        for (auto& e : v) CHECK(e.kind == K::PromptChanged);
        v = feed(p, "\r");
        CHECK(v.size() == 2 && v[1].text == "https://xy");
        // An empty line navigates nowhere.
        v = feed(p, "\x0c\r");
        CHECK(v.size() == 1 && v[0].kind == K::PromptChanged);
        // Keys after Enter in the same read go to the page again.
        v = feed(p, "\x0c" "a.b\rz");
        CHECK(v.back().kind == K::Text && v.back().text == "z");
        p.openPrompt("pre");
        CHECK(p.promptOpen() && p.promptText() == "pre");
    }
    {   // normalizeAddress
        CHECK(normalizeAddress("example.com") == "https://example.com");
        CHECK(normalizeAddress("  example.com/a?b  ") == "https://example.com/a?b");
        CHECK(normalizeAddress("http://x.y") == "http://x.y");
        CHECK(normalizeAddress("file:///tmp/a.html") == "file:///tmp/a.html");
        CHECK(normalizeAddress("about:blank") == "about:blank");
        CHECK(normalizeAddress("data:text/html,hi") == "data:text/html,hi");
        CHECK(normalizeAddress("localhost:8080") == "http://localhost:8080");
        CHECK(normalizeAddress("localhost") == "http://localhost");
        CHECK(normalizeAddress("127.0.0.1:3000/x") == "http://127.0.0.1:3000/x");
        CHECK(normalizeAddress("example.com:8443") == "https://example.com:8443");
        CHECK(normalizeAddress("   ") == "");
    }
}

static void testRender() {
    {   // cell map
        DisplayMap m{100, 50, 1000, 1000};
        int x, y;
        CHECK(mapCellToPage(m, 11, 6, x, y) && x == 115 && y == 130);
        CHECK(mapCellToPage(m, 0, 0, x, y) && x == 5 && y == 10);
        CHECK(!mapCellToPage(m, 100, 0, x, y));
        CHECK(!mapCellToPage(m, 0, 50, x, y));
        CHECK(!mapCellToPage(m, -1, 0, x, y));
        CHECK(!mapCellToPage(DisplayMap{}, 0, 0, x, y));
    }
    {   // half blocks: 2×4 px = 2 cols × 2 rows
        Rgb img{2, 4, {}};
        unsigned char c[8][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0},
                                 {10, 20, 30}, {10, 20, 30}, {40, 50, 60}, {40, 50, 60}};
        for (auto& p : c) img.px.insert(img.px.end(), p, p + 3);
        std::string s = halfblock(img, 2, 2);
        CHECK(count(s, "\xE2\x96\x80") == 4);
        CHECK(count(s, "\033[38;2;255;0;0m") == 1);   // top-left fg
        CHECK(count(s, "\033[48;2;0;0;255m") == 1);   // its lower pixel as bg
        CHECK(count(s, "\033[38;2;0;255;0m") == 1);
        CHECK(count(s, "\033[48;2;255;255;0m") == 1);
        // Row 2 is flat: one fg and one bg change, not one per cell.
        CHECK(count(s, "\033[38;2;10;20;30m") == 1 && count(s, "\033[48;2;40;50;60m") == 1);
        CHECK(s.find("\033[1;1H") != std::string::npos && s.find("\033[2;1H") != std::string::npos);
        CHECK(count(s, "\033[0m") == 2);   // reset at every row end
        // Wider grid than image: the rest of the row is cleared; rows below too.
        std::string t = halfblock(img, 5, 3);
        CHECK(count(t, "\xE2\x96\x80") == 4);
        CHECK(t.find("\033[0m   ") != std::string::npos);
        CHECK(t.find("\033[3;1H\033[0m     ") != std::string::npos);
        // Odd height: the last half row shows the default background.
        Rgb odd{1, 1, {9, 9, 9}};
        CHECK(halfblock(odd, 1, 1).find("\033[49m") != std::string::npos);
        // Empty image: just a cleared grid.
        CHECK(count(halfblock(Rgb{}, 3, 2), "\xE2\x96\x80") == 0);
        // Over the previous frame: only changed cells, each run placed with a cursor move.
        CHECK(halfblock(img, 2, 2, &img).empty());
        Rgb next = img;
        next.px[(2 * 2 + 1) * 3] = 99;   // row 2 (top pixel), column 2
        std::string d = halfblock(next, 2, 2, &img);
        CHECK(count(d, "\xE2\x96\x80") == 1);
        CHECK(d.find("\033[2;2H") != std::string::npos && d.find("\033[1;1H") == std::string::npos);
        // A previous frame of another size: a full draw.
        Rgb other{1, 2, {1, 2, 3, 4, 5, 6}};
        CHECK(count(halfblock(img, 2, 2, &other), "\xE2\x96\x80") == 4);
    }
    {   // iTerm2
        std::string s = itermImage("abc", 40, 20);
        CHECK(s.rfind("\033[H\033]1337;File=inline=1;size=3;width=40;height=20;preserveAspectRatio=1:YWJj\a", 0) == 0);
    }
    {   // kitty: chunked at 4096 base64 bytes, keys on the first chunk only
        std::string small = kittyImage("abc", 10, 5);
        CHECK(small == "\033[H\033_Ga=T,f=100,i=1,p=1,q=2,C=1,c=10,r=5,m=0;YWJj\033\\");
        std::string big(5000, 'x');   // 6668 base64 bytes → 2 chunks
        std::string s = kittyImage(big, 80, 24);
        CHECK(count(s, "\033_G") == 2);
        CHECK(count(s, "a=T") == 1);
        CHECK(s.find("m=1;") != std::string::npos && s.find("m=0;") > s.find("m=1;"));
        size_t a = s.find("m=1;") + 4, b = s.find("\033\\", a);
        CHECK(b - a == 4096);
        CHECK(kittyClear().find("a=d") != std::string::npos);
        // double-buffering: the image id is the caller's; delete and clear free the data (d=I)
        CHECK(kittyImage("abc", 10, 5, 2).find("a=T,f=100,i=2,p=1,") != std::string::npos);
        CHECK(kittyDelete(2) == "\033_Ga=d,d=I,i=2,q=2\033\\");
        CHECK(kittyClear() == kittyDelete(1) + kittyDelete(2));
        CHECK(std::string(kSyncBegin) == "\033[?2026h" && std::string(kSyncEnd) == "\033[?2026l");
    }
    {   // status row
        std::string s = statusRow({"hosting :9222", "t1/2", "https://example.com"}, 80, 24);
        CHECK(s.rfind("\033[24;1H", 0) == 0);
        CHECK(s.find("hosting :9222 \xC2\xB7 t1/2 \xC2\xB7 https://example.com") != std::string::npos);
        CHECK(s.find("\033[7m") != std::string::npos);
        auto visible = [](const std::string& s) {   // the text between the reverse-video on and the final reset
            size_t a = s.find("\033[7m") + 4;
            return s.substr(a, s.rfind("\033[0m") - a);
        };
        CHECK(displayWidth(visible(s)) == 80);
        // Fields that do not fit are dropped from the right; the first is truncated, never dropped.
        std::string n = statusRow({"hosting :9222", "a-very-long-field-that-does-not-fit"}, 20, 5);
        CHECK(displayWidth(visible(n)) == 20 && n.find("a-very") == std::string::npos && n.find("hosting :9222") != std::string::npos);
        std::string t = statusRow({"abcdefghijklmnopqrstuvwxyz"}, 10, 1);
        CHECK(displayWidth(visible(t)) == 10 && t.find("\xE2\x80\xA6") != std::string::npos);
        std::string u = statusRow({"h\xC3\xA9llo"}, 10, 1);   // width counts characters, not bytes
        CHECK(displayWidth(visible(u)) == 10);
    }
    {   // prompt row
        std::string s = promptRow("example.com", 60, 24);
        CHECK(s.rfind("\033[24;1H", 0) == 0 && s.find("Go to: example.com") != std::string::npos);
        std::string longText(200, 'a');
        longText += "END";
        std::string t = promptRow(longText, 40, 3);
        CHECK(t.find("END") != std::string::npos);   // the tail stays visible
    }
    {   // overlay
        std::string s = overlay({"view  http://127.0.0.1:9222/view", "token abc"}, 80, 24);
        CHECK(s.find("http://127.0.0.1:9222/view") != std::string::npos && s.find("\xE2\x94\x8C") != std::string::npos);
        std::string t = overlay({std::string(200, 'x')}, 30, 10);
        CHECK(t.find(std::string(27, 'x')) == std::string::npos);   // truncated to the box
        CHECK(displayWidth("\xE2\x96\x80" "ab") == 3);
    }
}

static void testPng() {
    const int W = 5, H = 6;
    for (int ctype : {0, 2, 3, 4, 6}) {
        int ch = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : 4;
        std::string plte;
        for (int i = 0; i < 256; i++) { plte += (char)i; plte += (char)(255 - i); plte += (char)(i * 3); }
        std::vector<std::string> rows;
        for (int y = 0; y < H; y++) {
            std::string r;
            for (int x = 0; x < W; x++) for (int c = 0; c < ch; c++) r += (char)px(x, y, c);
            rows.push_back(r);
        }
        std::string png = makePng(W, H, ctype, rows, {0, 1, 2, 3, 4, 4}, ctype == 3 ? plte : "");
        Rgb out;
        CHECK(decodePng(png, out));
        CHECK(out.w == W && out.h == H && out.px.size() == (size_t)W * H * 3);
        bool exact = true;
        for (int y = 0; y < H && out.w == W; y++)
            for (int x = 0; x < W; x++) {
                const unsigned char* o = &out.px[((size_t)y * W + x) * 3];
                unsigned char e[3];
                if (ctype == 3) { int i = px(x, y, 0); e[0] = (unsigned char)i; e[1] = (unsigned char)(255 - i); e[2] = (unsigned char)(i * 3); }
                else if (ch <= 2) e[0] = e[1] = e[2] = px(x, y, 0);
                else for (int c = 0; c < 3; c++) e[c] = px(x, y, c);
                exact = exact && o[0] == e[0] && o[1] == e[1] && o[2] == e[2];
            }
        CHECK(exact);
        if (!exact) fprintf(stderr, "  color type %d decoded wrong\n", ctype);
    }
    Rgb out;
    CHECK(!decodePng("not a png", out));
    CHECK(!decodePng("", out));
    std::string ok = makePng(2, 2, 2, {std::string(6, 'a'), std::string(6, 'b')}, {0});
    CHECK(!decodePng(ok.substr(0, ok.size() - 30), out));   // truncated
    std::string bad = ok;
    bad[24] = 16;   // bit depth 16: not supported, refused rather than misread
    CHECK(!decodePng(bad, out));
}

int main() {
    testParser();
    testRender();
    testPng();
    if (gFailed) { fprintf(stderr, "%d of %d checks failed\n", gFailed, gChecks); return 1; }
    printf("ok %d checks\n", gChecks);
    return 0;
}
