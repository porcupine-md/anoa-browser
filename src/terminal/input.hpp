// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// `anoa-engine terminal`: bytes from the terminal → viewer events. Handles split escape sequences across
// reads, SGR mouse reports, paste bursts (one Text event per burst), the viewer's own shortcuts, and the
// address prompt (while open it owns the keyboard: nothing reaches the page). Pure logic, unit tested.
// Ported from anoa-browser src/terminal/terminal_ui.cpp (processInput / feedUrlPrompt).
#pragma once

#include <cstddef>
#include <string>
#include <vector>

enum class MouseButton { Left, Middle, Right };

struct InputEvent {
    enum class Kind {
        Text,          // text: UTF-8 typed or pasted (a burst = one event; a split UTF-8 tail waits for the next feed)
        Key,           // text: named key — enter tab backspace delete escape up down left right home end pageup pagedown
        Click,         // col,row: 0-based cell; button
        Scroll,        // col,row; dy: +1 per wheel notch down, -1 up
        Navigate,      // text: the URL from the prompt, already normalized (bare host → https://…)
        Reload,        // Ctrl-R
        Back,          // Alt-Left (ESC [1;3D, ESC ESC [D, ESC b)
        Forward,       // Alt-Right (ESC [1;3C, ESC ESC [C, ESC f)
        NextTab,       // Ctrl-N
        ToggleStatus,  // Ctrl-B
        ToggleInfo,    // Ctrl-G outside the prompt: the server overlay (links, token)
        HandoffDone,   // Ctrl-D
        HandoffCancel, // Ctrl-X
        PromptChanged, // the prompt opened, closed or its text changed: redraw the status row
        Quit,          // Ctrl-C or Ctrl-Q outside the prompt
    };
    Kind kind;
    std::string text;
    int col = 0, row = 0;
    MouseButton button = MouseButton::Left;
    int dy = 0;
};

class InputParser {
public:
    /// Feed whatever read() returned. Incomplete escape / UTF-8 sequences are kept for the next call.
    std::vector<InputEvent> feed(const char* data, size_t len);
    bool promptOpen() const { return prompt_; }
    const std::string& promptText() const { return promptText_; }
    /// Ctrl-L. Exposed for tests; feed() calls it.
    void openPrompt(const std::string& initial = "");

private:
    std::string buf_;
    bool prompt_ = false;
    std::string promptText_;
};

/// The address prompt's rule: "example.com" → "https://example.com"; anything with a scheme ("http:", "file:",
/// "about:", "data:") as typed; "localhost:8080" / "127.0.0.1:3000" → "http://…" (a host and port, not a scheme).
std::string normalizeAddress(const std::string& typed);
