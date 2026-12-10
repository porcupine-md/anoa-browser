// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// `anoa-engine terminal`: process-wide terminal state — raw mode, the alt screen, mouse reporting, signals,
// sizes, and which image protocol the terminal speaks. POSIX only (termios, TIOCGWINSZ, SIGWINCH).
// Ported from anoa-browser src/terminal/terminal_ui.cpp (namespace term), without Qt.
#pragma once

#include <string>

namespace term {

enum class Gfx { Auto, Halfblock, Iterm, Kitty };

/// "auto" | "halfblock" | "iterm" | "kitty". False for anything else.
bool parseGfx(const std::string& name, Gfx& out);
const char* gfxName(Gfx g);
/// Resolves Auto from the environment (TERM, TERM_PROGRAM, KITTY_WINDOW_ID, …), as anoa-browser does.
Gfx detectGfx();

/// stdin and stdout are both a tty.
bool isTty();
/// Raw mode (ISIG off, so Ctrl-C is a byte), alt screen, cursor hidden, SGR mouse (1000 + 1006), bracketed
/// paste off. Registers restore() with atexit. False when termios refuses.
bool enterRaw();
/// Leave everything enterRaw() changed. Idempotent, async-signal-safe enough to call from atexit.
void restore();

/// SIGWINCH, SIGINT, SIGTERM, SIGHUP set flags only (no work in the handler).
void installSignals();
bool quitSignalled();
/// True once per SIGWINCH, then clears.
bool takeResized();

/// Terminal size in cells (TIOCGWINSZ; 80×24 when unknown).
void size(int& cols, int& rows);
/// Cell size in pixels: TIOCGWINSZ ws_xpixel/ws_ypixel when the terminal fills them, else 8×16.
void cellSize(int& w, int& h);

/// write() all of it to stdout, retrying on EINTR/EAGAIN.
void writeAll(const std::string& bytes);

}  // namespace term
