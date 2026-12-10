// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Terminal state for `anoa-engine terminal`. Ported from anoa-browser src/terminal/terminal_ui.cpp (namespace
// term). Only plain write() on the way out: restore() runs from atexit and after signals, where stdio may be
// mid-buffer.

#include "term.hpp"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>

namespace {

struct termios gSaved;
volatile sig_atomic_t gRaw = 0;
volatile sig_atomic_t gResized = 0;
volatile sig_atomic_t gQuit = 0;

void onQuit(int) { gQuit = 1; }
void onResize(int) { gResized = 1; }

void writeRaw(const char* p, size_t n) {
    while (n > 0) {
        ssize_t w = ::write(STDOUT_FILENO, p, n);
        if (w > 0) { p += w; n -= (size_t)w; continue; }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = {STDOUT_FILENO, POLLOUT, 0};
            ::poll(&pfd, 1, 100);
            continue;
        }
        return;   // the tty is gone; nothing useful left to do with the bytes
    }
}

bool envHas(const char* name, const char* needle) {
    const char* v = getenv(name);
    return v && strstr(v, needle);
}

bool envIs(const char* name, const char* value) {
    const char* v = getenv(name);
    return v && strcmp(v, value) == 0;
}

}  // namespace

namespace term {

bool parseGfx(const std::string& name, Gfx& out) {
    if (name == "auto") out = Gfx::Auto;
    else if (name == "halfblock") out = Gfx::Halfblock;
    else if (name == "iterm") out = Gfx::Iterm;
    else if (name == "kitty") out = Gfx::Kitty;
    else return false;
    return true;
}

const char* gfxName(Gfx g) {
    switch (g) {
    case Gfx::Auto: return "auto";
    case Gfx::Halfblock: return "halfblock";
    case Gfx::Iterm: return "iterm";
    case Gfx::Kitty: return "kitty";
    }
    return "auto";
}

Gfx detectGfx() {
    // Same sniffing as anoa-browser; LC_TERMINAL added because iTerm2 forwards it over SSH, where TERM_PROGRAM
    // does not survive. tmux hides all of these from inner programs unless they were exported before it started,
    // which is why --gfx exists.
    if (getenv("KITTY_WINDOW_ID") || envHas("TERM", "kitty") || envIs("TERM_PROGRAM", "ghostty") || envHas("TERM", "ghostty"))
        return Gfx::Kitty;
    if (envIs("TERM_PROGRAM", "iTerm.app") || envIs("TERM_PROGRAM", "WezTerm") || envIs("LC_TERMINAL", "iTerm2"))
        return Gfx::Iterm;
    return Gfx::Halfblock;
}

bool isTty() { return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO); }

bool enterRaw() {
    if (gRaw) return true;
    if (tcgetattr(STDIN_FILENO, &gSaved) != 0) return false;
    struct termios raw = gSaved;
    // ISIG off: Ctrl-C and Ctrl-Q arrive as bytes, so the viewer quits through its own path (restoring the
    // screen) and Ctrl-C inside the address prompt can cancel the line instead of the session. OPOST stays on;
    // every renderer positions the cursor itself, so output processing changes nothing it draws.
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ISIG | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR | BRKINT | INPCK | ISTRIP);
    raw.c_cflag |= CS8;
    // VMIN=0/VTIME=0: a drained buffer reads as 0 at once, so the viewer can poll() and then read a whole burst
    // (a paste) without blocking.
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return false;
    gRaw = 1;
    static bool registered = false;
    if (!registered) { registered = true; atexit(restore); }
    // Alt screen, cursor hidden, mouse press/release + SGR extended coordinates (no 223-column limit), clear.
    static const char on[] = "\033[?1049h\033[?25l\033[?1000h\033[?1006h\033[0m\033[2J\033[H";
    writeRaw(on, sizeof on - 1);
    return true;
}

void restore() {
    if (!gRaw) return;
    gRaw = 0;
    static const char off[] = "\033[0m\033[?1000l\033[?1006l\033[?25h\033[?1049l";
    writeRaw(off, sizeof off - 1);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &gSaved);
}

void installSignals() {
    // No SA_RESTART: a signal should cut the viewer's poll() short so a quit or resize is seen at once.
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = onQuit;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGHUP, &sa, nullptr);
    sa.sa_handler = onResize;
    sigaction(SIGWINCH, &sa, nullptr);
}

bool quitSignalled() { return gQuit != 0; }

bool takeResized() {
    if (!gResized) return false;
    gResized = 0;
    return true;
}

void size(int& cols, int& rows) {
    struct winsize ws;
    memset(&ws, 0, sizeof ws);
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    } else {
        cols = 80;
        rows = 24;
    }
}

void cellSize(int& w, int& h) {
    // The pixel fields are optional and many terminals leave them 0; asking with XTWINOPS 16 would mean reading
    // the reply off stdin, racing the user's first keystrokes. 8×16 is the common 1:2 cell.
    struct winsize ws;
    memset(&ws, 0, sizeof ws);
    w = 8;
    h = 16;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0 && ws.ws_xpixel > 0 && ws.ws_ypixel > 0) {
        int cw = ws.ws_xpixel / ws.ws_col, ch = ws.ws_ypixel / ws.ws_row;
        if (cw > 0 && ch > 0) { w = cw; h = ch; }
    }
}

void writeAll(const std::string& bytes) { writeRaw(bytes.data(), bytes.size()); }

}  // namespace term
