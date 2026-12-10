// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// `anoa-engine terminal`: what goes to stdout. Every function returns escape sequences and leaves writing to
// the caller, so all of it is unit testable. Ported from anoa-browser src/terminal/terminal_ui.cpp.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

/// Decoded pixels, packed RGB (3 bytes a pixel, no padding).
struct Rgb {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
};

/// PNG (8-bit gray/RGB/RGBA/palette, non-interlaced, every filter) → RGB, via the system zlib. False on
/// anything it cannot read.
bool decodePng(const std::string& png, Rgb& out);

/// Where the page image sits on the cell grid, and the page's CSS viewport, to map a cell back to a page point.
struct DisplayMap {
    int dispCols = 0, dispRows = 0;     // cells the image covers (from the top-left cell)
    double viewportW = 0, viewportH = 0;  // CSS px (screencast metadata deviceWidth/Height)
};
/// Cell (0-based) → CSS px at the centre of that cell. False when the cell is outside the image.
bool mapCellToPage(const DisplayMap& m, int col, int row, int& x, int& y);

/// Half-block rendering: each cell is the upper pixel as foreground and the lower as background of '▀', in
/// 24-bit colour. Draws `img` from the top-left cell; the image is expected to be at most cols × 2·rows px
/// (the screencast is asked for that size). Cells right of / below the image are cleared to the default
/// background up to cols × rows. With `prev` (the frame last drawn, same size, nothing drawn over it since),
/// only the cells that differ from it are written.
std::string halfblock(const Rgb& img, int cols, int rows, const Rgb* prev = nullptr);

/// iTerm2 inline image (OSC 1337 File=…inline=1) of encoded bytes (PNG or JPEG), stretched over cols × rows
/// cells with the aspect kept (preserveAspectRatio=1), drawn at the top-left cell.
std::string itermImage(const std::string& bytes, int cols, int rows);

/// kitty graphics protocol: PNG (f=100) transmitted and displayed (a=T) in 4096-byte base64 chunks as image
/// `id`, placed at the top-left cell over cols × rows cells (q=2 for no replies). The viewer alternates ids 1
/// and 2 and deletes the other one after placing the new one, so the screen never shows a gap between frames.
std::string kittyImage(const std::string& png, int cols, int rows, int id = 1);
/// Deletes kitty image `id` and frees its data.
std::string kittyDelete(int id);
/// Deletes both of the viewer's kitty images (on exit / mode change).
std::string kittyClear();

/// Synchronized output (DEC mode 2026): the terminal shows everything between the two at once, so a frame is
/// never seen half drawn. Terminals without it ignore both.
inline constexpr const char* kSyncBegin = "\033[?2026h";
inline constexpr const char* kSyncEnd = "\033[?2026l";

/// The status row (1-based terminal row `row`), padded/truncated to `cols` display columns, reverse video.
/// Fields are joined with " · " and dropped from the right when they do not fit; the first field is never
/// dropped (it is truncated instead).
std::string statusRow(const std::vector<std::string>& fields, int cols, int row);

/// The address prompt on row `row`: "Go to: <text>" with a visible cursor at the end of the text.
std::string promptRow(const std::string& text, int cols, int row);

/// A centered box over the page with these lines (the Ctrl-G server overlay). Long lines are truncated.
std::string overlay(const std::vector<std::string>& lines, int cols, int rows);

/// UTF-8 display width, counting each code point as one column (good enough for URLs and messages).
int displayWidth(const std::string& s);
