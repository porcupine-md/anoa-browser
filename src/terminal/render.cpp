// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// Escape sequences for `anoa-engine terminal`, and the PNG decoder half-block rendering needs. Ported from
// anoa-browser src/terminal/terminal_ui.cpp (renderHalfblock, renderGfx, renderStatusBar, renderUrlPrompt).

#include "render.hpp"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

std::string base64(const std::string& in) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        unsigned v = (unsigned char)in[i] << 16 | (unsigned char)in[i + 1] << 8 | (unsigned char)in[i + 2];
        out += tbl[v >> 18 & 63]; out += tbl[v >> 12 & 63]; out += tbl[v >> 6 & 63]; out += tbl[v & 63];
    }
    if (i + 1 == in.size()) {
        unsigned v = (unsigned char)in[i] << 16;
        out += tbl[v >> 18 & 63]; out += tbl[v >> 12 & 63]; out += "==";
    } else if (i + 2 == in.size()) {
        unsigned v = (unsigned char)in[i] << 16 | (unsigned char)in[i + 1] << 8;
        out += tbl[v >> 18 & 63]; out += tbl[v >> 12 & 63]; out += tbl[v >> 6 & 63]; out += '=';
    }
    return out;
}

std::string moveTo(int row, int col) { return "\033[" + std::to_string(row) + ";" + std::to_string(col) + "H"; }

// The longest prefix of `s` that fits in `cols` display columns, never splitting a UTF-8 character.
std::string fitPrefix(const std::string& s, int cols) {
    int w = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (((unsigned char)s[i] & 0xC0) == 0x80) continue;
        if (w == cols) return s.substr(0, i);
        w++;
    }
    return s;
}

// The longest suffix of `s` that fits in `cols` display columns.
std::string fitSuffix(const std::string& s, int cols) {
    int w = 0;
    for (size_t i = s.size(); i-- > 0;) {
        if (((unsigned char)s[i] & 0xC0) == 0x80) continue;
        if (++w == cols) return s.substr(i);
    }
    return s;
}

// Truncates to `cols` columns, marking the cut with an ellipsis.
std::string truncate(const std::string& s, int cols) {
    if (displayWidth(s) <= cols) return s;
    if (cols <= 0) return "";
    return fitPrefix(s, cols - 1) + "\xE2\x80\xA6";
}

uint32_t be32(const unsigned char* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

int paeth(int a, int b, int c) {
    int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

}  // namespace

int displayWidth(const std::string& s) {
    int w = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) w++;
    return w;
}

bool decodePng(const std::string& png, Rgb& out) {
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    const auto* d = (const unsigned char*)png.data();
    if (png.size() < 8 || memcmp(d, sig, 8) != 0) return false;
    uint32_t w = 0, h = 0;
    int depth = 0, ctype = -1;
    std::string idat, plte;
    for (size_t p = 8; p + 8 <= png.size();) {
        uint32_t len = be32(d + p);
        if (len > png.size() - p - 8 || png.size() - p - 8 - len < 4) return false;   // chunk + CRC must fit
        std::string type((const char*)d + p + 4, 4);
        const unsigned char* body = d + p + 8;
        if (type == "IHDR" && len >= 13) {
            w = be32(body);
            h = be32(body + 4);
            depth = body[8];
            ctype = body[9];
            if (body[10] != 0 || body[11] != 0 || body[12] != 0) return false;   // compression, filter, interlace
        } else if (type == "PLTE") plte.assign((const char*)body, len);
        else if (type == "IDAT") idat.append((const char*)body, len);
        else if (type == "IEND") break;
        p += 12 + len;
    }
    int channels = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    if (!channels || depth != 8 || w == 0 || h == 0 || w > 32768 || h > 32768) return false;
    if (ctype == 3 && plte.size() < 3) return false;

    size_t stride = (size_t)w * channels;
    std::vector<unsigned char> raw((stride + 1) * h);
    z_stream zs;
    memset(&zs, 0, sizeof zs);
    if (inflateInit(&zs) != Z_OK) return false;
    zs.next_in = (Bytef*)idat.data();
    zs.avail_in = (uInt)idat.size();
    zs.next_out = raw.data();
    zs.avail_out = (uInt)raw.size();
    int rc = inflate(&zs, Z_FINISH);
    size_t got = raw.size() - zs.avail_out;
    inflateEnd(&zs);
    if ((rc != Z_STREAM_END && rc != Z_BUF_ERROR) || got != raw.size()) return false;

    // Undo the per-row filters in place; bpp is bytes per complete pixel (1 for every 8-bit gray/palette row).
    size_t bpp = channels;
    std::vector<unsigned char> prev(stride, 0);
    out.w = (int)w;
    out.h = (int)h;
    out.px.assign((size_t)w * h * 3, 0);
    for (uint32_t y = 0; y < h; y++) {
        unsigned char* row = raw.data() + y * (stride + 1);
        int f = row[0];
        unsigned char* cur = row + 1;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= bpp ? cur[x - bpp] : 0, b = prev[x], c = x >= bpp ? prev[x - bpp] : 0;
            switch (f) {
            case 0: break;
            case 1: cur[x] = (unsigned char)(cur[x] + a); break;
            case 2: cur[x] = (unsigned char)(cur[x] + b); break;
            case 3: cur[x] = (unsigned char)(cur[x] + ((a + b) >> 1)); break;
            case 4: cur[x] = (unsigned char)(cur[x] + paeth(a, b, c)); break;
            default: return false;
            }
        }
        memcpy(prev.data(), cur, stride);
        unsigned char* o = out.px.data() + (size_t)y * w * 3;
        for (uint32_t x = 0; x < w; x++, o += 3) {
            const unsigned char* s = cur + (size_t)x * channels;
            if (ctype == 3) {
                size_t k = (size_t)s[0] * 3;
                if (k + 2 >= plte.size()) { o[0] = o[1] = o[2] = 0; continue; }
                o[0] = (unsigned char)plte[k]; o[1] = (unsigned char)plte[k + 1]; o[2] = (unsigned char)plte[k + 2];
            } else if (channels <= 2) {
                o[0] = o[1] = o[2] = s[0];
            } else {
                // Alpha is dropped: a page snapshot is opaque, and compositing over a guessed background would
                // only be wrong in a different way.
                o[0] = s[0]; o[1] = s[1]; o[2] = s[2];
            }
        }
    }
    return true;
}

bool mapCellToPage(const DisplayMap& m, int col, int row, int& x, int& y) {
    if (m.dispCols <= 0 || m.dispRows <= 0 || m.viewportW <= 0 || m.viewportH <= 0) return false;
    if (col < 0 || row < 0 || col >= m.dispCols || row >= m.dispRows) return false;
    x = (int)((col + 0.5) * m.viewportW / m.dispCols);
    y = (int)((row + 0.5) * m.viewportH / m.dispRows);
    return true;
}

std::string halfblock(const Rgb& img, int cols, int rows, const Rgb* prev) {
    std::string out;
    out.reserve((size_t)cols * rows * 20);
    bool have = img.w > 0 && img.h > 0 && img.px.size() >= (size_t)img.w * img.h * 3;
    int iw = have ? std::min(img.w, cols) : 0, ih = have ? img.h : 0;
    // A redraw over the previous frame writes only the cells that changed: a page where one line moves costs
    // that line, not the 400 KB a full 200×60 grid of gradients does (bench/terminal.mjs).
    bool diff = have && prev && prev->w == img.w && prev->h == img.h && prev->px.size() == img.px.size();
    auto cellSame = [&](int top, int bot, int cx) {
        size_t a = ((size_t)top * img.w + cx) * 3;
        if (memcmp(&img.px[a], &prev->px[a], 3)) return false;
        if (bot >= ih) return true;
        size_t b = ((size_t)bot * img.w + cx) * 3;
        return !memcmp(&img.px[b], &prev->px[b], 3);
    };
    char seq[40];
    for (int cy = 0; cy < rows; cy++) {
        int top = cy * 2, bot = top + 1;
        if (diff) {
            if (top >= ih) continue;   // below the image: cleared by the full draw already
            bool rowStarted = false, gap = true;
            int lf = -1, lb = -1;
            for (int cx = 0; cx < iw; cx++) {
                if (cellSame(top, bot, cx)) { gap = true; continue; }
                if (gap) { out += moveTo(cy + 1, cx + 1); gap = false; }
                rowStarted = true;
                const unsigned char* t = &img.px[((size_t)top * img.w + cx) * 3];
                int fg = t[0] << 16 | t[1] << 8 | t[2];
                if (fg != lf) { snprintf(seq, sizeof seq, "\033[38;2;%d;%d;%dm", t[0], t[1], t[2]); out += seq; lf = fg; }
                if (bot < ih) {
                    const unsigned char* b = &img.px[((size_t)bot * img.w + cx) * 3];
                    int bg = b[0] << 16 | b[1] << 8 | b[2];
                    if (bg != lb) { snprintf(seq, sizeof seq, "\033[48;2;%d;%d;%dm", b[0], b[1], b[2]); out += seq; lb = bg; }
                } else if (lb != -2) { out += "\033[49m"; lb = -2; }
                out += "\xE2\x96\x80";
            }
            if (rowStarted) out += "\033[0m";
            continue;
        }
        out += moveTo(cy + 1, 1);
        // Only colour changes are written: a flat area costs three bytes a cell instead of forty.
        int lf = -1, lb = -1;   // last fg/bg as 0xRRGGBB; -2 = default background
        int drawn = 0;
        if (top < ih) {
            for (int cx = 0; cx < iw; cx++, drawn++) {
                const unsigned char* t = &img.px[((size_t)top * img.w + cx) * 3];
                int fg = t[0] << 16 | t[1] << 8 | t[2];
                if (fg != lf) {
                    snprintf(seq, sizeof seq, "\033[38;2;%d;%d;%dm", t[0], t[1], t[2]);
                    out += seq;
                    lf = fg;
                }
                if (bot < ih) {
                    const unsigned char* b = &img.px[((size_t)bot * img.w + cx) * 3];
                    int bg = b[0] << 16 | b[1] << 8 | b[2];
                    if (bg != lb) {
                        snprintf(seq, sizeof seq, "\033[48;2;%d;%d;%dm", b[0], b[1], b[2]);
                        out += seq;
                        lb = bg;
                    }
                } else if (lb != -2) {   // odd height: the last row's lower half shows the terminal background
                    out += "\033[49m";
                    lb = -2;
                }
                out += "\xE2\x96\x80";   // U+2580 UPPER HALF BLOCK
            }
        }
        out += "\033[0m";
        if (drawn < cols) out.append((size_t)(cols - drawn), ' ');
    }
    return out;
}

std::string itermImage(const std::string& bytes, int cols, int rows) {
    return "\033[H\033]1337;File=inline=1;size=" + std::to_string(bytes.size()) + ";width=" + std::to_string(cols) +
           ";height=" + std::to_string(rows) + ";preserveAspectRatio=1:" + base64(bytes) + "\a";
}

std::string kittyImage(const std::string& png, int cols, int rows, int id) {
    // Re-sending into the image on screen makes some terminals (Ghostty among them) drop it before the new one
    // is shown, a blink every frame; the viewer double-buffers instead (see render.hpp). C=1 leaves the cursor
    // where it was. The payload goes in chunks of at most 4096 base64 bytes; only the first carries the keys.
    const std::string b64 = base64(png);
    std::string out = "\033[H";
    size_t off = 0;
    bool first = true;
    do {
        size_t len = std::min<size_t>(4096, b64.size() - off);
        bool last = off + len >= b64.size();
        out += "\033_G";
        if (first) {
            out += "a=T,f=100,i=" + std::to_string(id) + ",p=1,q=2,C=1,c=" + std::to_string(cols) + ",r=" + std::to_string(rows) + ",";
            first = false;
        }
        out += last ? "m=0;" : "m=1;";
        out.append(b64, off, len);
        out += "\033\\";
        off += len;
    } while (off < b64.size());
    return out;
}

std::string kittyDelete(int id) { return "\033_Ga=d,d=I,i=" + std::to_string(id) + ",q=2\033\\"; }

std::string kittyClear() { return kittyDelete(1) + kittyDelete(2); }

std::string statusRow(const std::vector<std::string>& fields, int cols, int row) {
    static const std::string sep = " \xC2\xB7 ";   // " · "
    int budget = std::max(0, cols - 1);              // one leading space
    std::string line;
    for (size_t i = 0; i < fields.size(); i++) {
        if (fields[i].empty()) continue;
        if (line.empty()) { line = truncate(fields[i], budget); continue; }
        if (displayWidth(line) + displayWidth(sep) + displayWidth(fields[i]) > budget) break;   // drop the rest
        line += sep + fields[i];
    }
    line = " " + line;
    std::string out = moveTo(row, 1) + "\033[0m\033[7m" + line;
    int pad = cols - displayWidth(line);
    if (pad > 0) out.append((size_t)pad, ' ');
    return out + "\033[0m";
}

std::string promptRow(const std::string& text, int cols, int row) {
    static const std::string label = " Go to: ", hint = "   enter=go  ctrl-c=cancel";
    // The real cursor stays hidden (showing it would leave it blinking over every frame painted underneath), so
    // the caret is drawn: one cell out of reverse video. A long address keeps its tail on screen — the tail is
    // what is being typed.
    int room = std::max(1, cols - displayWidth(label) - 1);
    std::string shown = displayWidth(text) > room ? fitSuffix(text, room) : text;
    std::string out = moveTo(row, 1) + "\033[0m\033[7m" + label + shown + "\033[27m \033[7m";
    int used = displayWidth(label) + displayWidth(shown) + 1;
    if (used + displayWidth(hint) <= cols) { out += hint; used += displayWidth(hint); }
    if (used < cols) out.append((size_t)(cols - used), ' ');
    return out + "\033[0m";
}

std::string overlay(const std::vector<std::string>& lines, int cols, int rows) {
    int inner = 0;
    for (auto& l : lines) inner = std::max(inner, displayWidth(l));
    inner = std::min(inner, std::max(1, cols - 4));   // "│ " + text + " │"
    int boxW = inner + 4, boxH = (int)lines.size() + 2;
    int left = std::max(1, (cols - boxW) / 2 + 1), top = std::max(1, (rows - boxH) / 2 + 1);
    std::string hr;
    for (int i = 0; i < inner + 2; i++) hr += "\xE2\x94\x80";   // ─
    std::string out = "\033[0m" + moveTo(top, left) + "\xE2\x94\x8C" + hr + "\xE2\x94\x90";   // ┌ ┐
    for (size_t i = 0; i < lines.size() && top + 1 + (int)i <= rows; i++) {
        std::string t = truncate(lines[i], inner);
        out += moveTo(top + 1 + (int)i, left) + "\xE2\x94\x82 " + t + std::string((size_t)(inner - displayWidth(t)), ' ') + " \xE2\x94\x82";
    }
    if (top + boxH - 1 <= rows) out += moveTo(top + boxH - 1, left) + "\xE2\x94\x94" + hr + "\xE2\x94\x98";   // └ ┘
    return out;
}
