// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// anoa-engine — a minimal native-webview browser that speaks the Chrome DevTools Protocol.

#include <csignal>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <cstdlib>

#include <iostream>
#include <set>

#include "agent/cli.hpp"
#include "mcp/mcp.hpp"
#include "browser.hpp"
#ifndef _WIN32
#include "terminal/viewer.hpp"
#endif

#ifdef _WIN32
int runWindowsBrowser(const std::string& startURL, const std::string& profile);
#define SIGPIPE_IGNORE()
#else
int startServer(int port);
void runSelfTest();
#define SIGPIPE_IGNORE() signal(SIGPIPE, SIG_IGN)
#endif

int main(int argc, char** argv) {
    gDebug = getenv("ANOA_DEBUG") != nullptr;
#ifdef _WIN32
    // Same bytes as on macOS/Linux: no \n -> \r\n translation (MCP and scripts compare output exactly).
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    // Agent commands (`anoa-engine open …`, `anoa-engine --tab t2 get text`) run and exit without
    // touching the UI toolkit. The verb is the first word that is not a flag or a flag's value.
    {
        static const std::set<std::string> valued = {"--tab", "--port", "-p", "--host", "--token", "--auth-token", "--bind"};
        std::vector<std::string> rest;
        int verbAt = -1;
        for (int i = 1; i < argc; i++) {
            std::string a = argv[i];
            if (verbAt < 0 && valued.count(a) && i + 1 < argc) { rest.push_back(a); rest.push_back(argv[++i]); continue; }
            // `anoa-engine terminal` (also `term`, `t`): watch and drive the browser in this terminal.
            if (verbAt < 0 && (a == "terminal" || a == "term" || a == "t")) {
                std::vector<std::string> targs = rest;
                targs.insert(targs.end(), argv + i + 1, argv + argc);
#ifdef _WIN32
                (void)targs;
                fprintf(stderr, "anoa-engine terminal: not supported on Windows yet\n");
                return 1;
#else
                SIGPIPE_IGNORE();
                return runTerminalCommand(targs, argc, argv);
#endif
            }
            if (verbAt < 0 && !startsWith(a, "-") && isAgentCommand(a)) { verbAt = i; continue; }
            if (verbAt < 0 && !startsWith(a, "-")) {
                // A url starts a browser; any other bare word is a mistyped command, not a search.
                if (a.find_first_of(".:/") != std::string::npos || a == "localhost") break;
                if (a == "mcp") break;
                fprintf(stderr, "anoa-engine: unknown command '%s' — try: anoa-engine help\n", a.c_str());
                return 2;
            }
            if (verbAt < 0 && (a == "--help" || a == "-h")) return runHelp({}, std::cout, std::cerr);
            if (verbAt < 0 && (a == "--version" || a == "-v")) { printf("anoa-engine %s\n", kAppVersion); return 0; }
            rest.push_back(a);
        }
        if (verbAt < 0 && argc > 1 && std::string(argv[1]) == "mcp") {
            SIGPIPE_IGNORE();
            return runMcpStdio(std::vector<std::string>(argv + 2, argv + argc), argc, argv);
        }
        if (verbAt > 0) {
            rest.insert(rest.begin(), argv[verbAt]);
            SIGPIPE_IGNORE();
            return runAgentCommand(rest);
        }
    }
    std::string startURL = "about:blank", profile;
    bool selfTest = false;
    // Chrome-compatible flags; unknown flags are ignored so puppeteer.launch() works.
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (startsWith(a, "--remote-debugging-port=")) gBrowser.port = atoi(a.c_str() + 24);
        else if (startsWith(a, "--port=")) gBrowser.port = atoi(a.c_str() + 7);
        else if ((a == "--port" || a == "-p") && i + 1 < argc) gBrowser.port = atoi(argv[++i]);
        else if (a == "--headless" || (startsWith(a, "--headless=") && a != "--headless=false")) gBrowser.headless = true;
        else if (startsWith(a, "--auth-token=")) gBrowser.authToken = a.substr(13);
        else if (a == "--auth-token" && i + 1 < argc) gBrowser.authToken = argv[++i];
        else if (startsWith(a, "--bind=")) gBrowser.bindAddr = a.substr(7);
        else if (a == "--bind" && i + 1 < argc) gBrowser.bindAddr = argv[++i];
        else if (a == "--quiet") gBrowser.quiet = true;
        else if (a == "--self-test") selfTest = true;
        else if (startsWith(a, "--remote-allow-origins=")) {
            std::string v = a.substr(23);
            for (size_t p = 0; p != std::string::npos;) {
                size_t q = v.find(',', p);
                gBrowser.allowOrigins.insert(v.substr(p, q == std::string::npos ? q : q - p));
                p = q == std::string::npos ? q : q + 1;
            }
        } else if (startsWith(a, "--embed-origin=")) gBrowser.allowOrigins.insert(a.substr(15));
        else if (startsWith(a, "--download-dir=")) gBrowser.downloadDir = a.substr(15);
        else if (startsWith(a, "--user-data-dir=")) profile = a.substr(16);
        else if (a == "--help" || a == "-h") {
            printf("anoa-engine %s — native webview browser with a Chrome DevTools Protocol endpoint\n\n"
                   "usage: anoa-engine [url] [--remote-debugging-port=9222] [--remote-allow-origins=<origin,...|*>] [--user-data-dir=<path>] [--headless] [--auth-token=<secret|auto>]\n",
                   kAppVersion);
            return 0;
        } else if (!startsWith(a, "-")) startURL = normalizeURL(a);
    }
    if (gBrowser.authToken == "auto") gBrowser.authToken = newId();
    // Never an unguarded browser on the network: beyond loopback there is always a token, shown in the banner.
    if (!isLoopback(gBrowser.bindAddr) && gBrowser.authToken.empty()) { gBrowser.authToken = newId(); gBrowser.tokenGenerated = true; }
#ifdef _WIN32
    (void)selfTest;
    return runWindowsBrowser(startURL, profile);
#else
    if (selfTest && gBrowser.port < 0) gBrowser.port = 0;
    SIGPIPE_IGNORE();
    platform::init();
    gBrowser.defaultCtx->store = platform::createStore(true, profile);
    if (gBrowser.port >= 0) {
        int p = startServer(gBrowser.port);
        if (p < 0) { fprintf(stderr, "anoa-engine: cannot listen on %s:%d\n", gBrowser.bindAddr.c_str(), gBrowser.port); return 1; }
        gBrowser.port = p;
    }
    Tab* first = gBrowser.newTab(startURL);
    // Same line Chrome prints; puppeteer.launch() waits for it. Printed once the first page target exists,
    // because clients list pages right after connecting (WebKitGTK announces tabs asynchronously).
    auto announce = [selfTest] {
        if (gBrowser.port >= 0) {
            fprintf(stderr, "\nDevTools listening on ws://127.0.0.1:%d/devtools/browser/%s\n", gBrowser.port, gBrowser.id.c_str());
            fflush(stderr);
            printBanner(gBrowser.headless ? "headless" : "windowed");
        }
        if (selfTest) runSelfTest();
    };
    if (gBrowser.tab(first->id)) announce();
    else first->whenAnnounced.push_back(announce);
    platform::run();
    return 0;
#endif
}
