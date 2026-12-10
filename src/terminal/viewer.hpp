// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// `anoa-engine terminal`: the viewer — a CDP client that draws a tab's screencast in the terminal and sends
// the terminal's input back — and the command that starts it: attach to a browser on the port, or (nothing
// listening, macOS/Linux) become a headless browser that serves CDP/MCP/view on that port for as long as the
// terminal is open.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

class AgentTransport;

struct ViewerOptions {
    std::string host = "127.0.0.1";
    int port = 9222;
    std::string token;
    std::string cdpUrl;            // --cdp: http(s)://host:port[/path] (discovery) or ws://…/devtools/page|browser/<id>
    int fps = 30;                  // cap on frames drawn per second
    std::string gfx = "auto";      // auto | halfblock | iterm | kitty
    bool hosting = false;          // this process is the browser (quitting stops it)
    bool fit = false;              // set the page viewport to the terminal's shape
    int fitWidth = 1280;           // CSS width when fitting; height follows the terminal
    std::string tab;               // --tab: anoa id or name to start on (default: the active tab)
    std::vector<std::string> info; // the Ctrl-G overlay: the server's links and token (host mode)
};

/// Makes a fresh connection to the browser (one for frames, one for input). Null with `why` on failure.
using TransportFactory = std::function<std::unique_ptr<AgentTransport>(std::string* why)>;

/// Runs until the user quits, a quit signal arrives, or stdin goes away. Returns the process exit code.
/// Owns the terminal: enters raw mode on start, restores it on every way out.
int runViewer(const ViewerOptions& opt, TransportFactory connect);

/// `anoa-engine terminal|term|t …` — argv after the verb. `argc/argv` are the whole command line (for the
/// flags a hosted browser takes: --user-data-dir, --download-dir). Returns the exit code (2 usage, 3 no
/// browser in attach-only modes, 1 failure).
int runTerminalCommand(std::vector<std::string> args, int argc, char** argv);
