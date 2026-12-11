// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// anoa — a minimal native-webview browser that speaks the Chrome DevTools Protocol.

#include <csignal>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <iostream>
#include <set>
#include <thread>

#include "agent/cli.hpp"
#include "mcp/mcp.hpp"
#include "browser.hpp"
#include "import/cookies_import.hpp"
#include "launch.hpp"
#ifndef _WIN32
#include "terminal/viewer.hpp"
#endif

#ifdef _WIN32
int runWindowsBrowser(const std::string& startURL);
#define SIGPIPE_IGNORE()
#else
int startServer(int port);
void runSelfTest();
#define SIGPIPE_IGNORE() signal(SIGPIPE, SIG_IGN)
#endif

#ifdef _WIN32
/// --import on Windows: WebView2's cookie store is reached through its CDP, so the import runs as the agent command
/// would, against our own port, once the browser is up. The first tab waits on about:blank and goes to the start url
/// only after the import, so its first request already carries the cookies, as on Linux and macOS.
static void importAfterStart(const std::string& spec, const std::string& startURL) {
    if (gBrowser.port < 0) {
        fprintf(stderr, "anoa: --import on Windows needs --port: the cookies go in through the CDP endpoint once the browser is up\n");
        return;
    }
    std::thread([spec, startURL] {
        for (int i = 0; i < 300; i++, std::this_thread::sleep_for(std::chrono::milliseconds(100))) {
            int port = gBrowser.port;
            sock_t fd = port > 0 ? netConnect("127.0.0.1", port) : kBadSock;
            if (fd == kBadSock) continue;
            netClose(fd);
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));   // the first tab, which the command attaches to
            auto colon = spec.find(':');
            std::vector<std::string> args = {"cookies", "import", spec.substr(0, colon), "--port", std::to_string(port)};
            if (colon != std::string::npos) args.insert(args.end(), {"--from-profile", spec.substr(colon + 1)});
            if (!gBrowser.authToken.empty()) args.insert(args.end(), {"--token", gBrowser.authToken});
            // The report goes with the startup lines on stderr, as on Linux and macOS: the browser writes
            // nothing else to stdout, which a launcher may be reading.
            auto* saved = std::cout.rdbuf(std::cerr.rdbuf());
            runAgentCommand(args);
            std::cout.flush();
            if (startURL != "about:blank") {
                struct Discard : std::streambuf { int overflow(int c) override { return c; } } discard;
                std::cout.rdbuf(&discard);   // `open` prints the page it reached; nobody asked for it here
                std::vector<std::string> open = {"open", startURL, "--port", std::to_string(port)};
                if (!gBrowser.authToken.empty()) open.insert(open.end(), {"--token", gBrowser.authToken});
                runAgentCommand(open);
                std::cout.flush();
            }
            std::cout.rdbuf(saved);
            return;
        }
    }).detach();
}
#else
/// --import: read the other browser's cookies now; a failure is reported and the browser starts anyway.
static std::vector<Cookie> importAtLaunch(const std::string& spec) {
    std::vector<Cookie> out;
    if (spec.empty()) return out;
    cookieimport::Report r;
    std::string e;
    if (!cookieimport::importSpec(spec, &r, &e)) {
        fprintf(stderr, "anoa: --import %s: %s\n", spec.c_str(), e.c_str());
        return out;
    }
    fprintf(stderr, "%s", cookieimport::summary(r).c_str());
    for (auto& c : r.cookies) out.push_back({c.name, c.value, c.domain, c.path, c.expires, c.httpOnly, c.secure, c.sameSite, ""});
    return out;
}
#endif

int main(int argc, char** argv) {
    gDebug = getenv("ANOA_DEBUG") != nullptr;
#ifdef _WIN32
    // Same bytes as on macOS/Linux: no \n -> \r\n translation (MCP and scripts compare output exactly).
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    // Agent commands (`anoa open …`, `anoa --tab t2 get text`) run and exit without
    // touching the UI toolkit. The verb is the first word that is not a flag or a flag's value.
    {
        static const std::set<std::string> valued = {"--tab", "--port", "-p", "--host", "--token", "--auth-token", "--bind",
            "--config", "--profile", "--profile-dir", "--user-data-dir", "--proxy", "--proxy-bypass", "--width", "--height",
            "--max-renderers", "--extension", "--download-dir", "--embed-origin", "--term-host", "--term-port", "--term-token", "--import"};
        std::vector<std::string> rest;
        int verbAt = -1;
        for (int i = 1; i < argc; i++) {
            std::string a = argv[i];
            if (verbAt < 0 && valued.count(a) && i + 1 < argc) { rest.push_back(a); rest.push_back(argv[++i]); continue; }
            // `anoa terminal` (also `term`, `t`): watch and drive the browser in this terminal.
            if (verbAt < 0 && (a == "terminal" || a == "term" || a == "t")) {
                std::vector<std::string> targs = rest;
                targs.insert(targs.end(), argv + i + 1, argv + argc);
#ifdef _WIN32
                (void)targs;
                fprintf(stderr, "anoa terminal: not supported on Windows yet\n");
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
                fprintf(stderr, "anoa: unknown command '%s' — try: anoa help\n", a.c_str());
                return 2;
            }
            if (verbAt < 0 && (a == "--help" || a == "-h")) return runHelp({}, std::cout, std::cerr);
            if (verbAt < 0 && (a == "--version" || a == "-v")) { printf("anoa %s\n", kAppVersion); return 0; }
            rest.push_back(a);
        }
        {
            const bool wantsHelp = std::any_of(argv + 1, argv + argc, [](const char* a) { return !strcmp(a, "--help") || !strcmp(a, "-h"); });
            const char* verb = verbAt > 0 ? argv[verbAt] : (argc > 1 && std::string(argv[1]) == "mcp") ? "mcp" : nullptr;
            if (wantsHelp && verb && std::string(verb) != "help") return runVerbHelp(verb, std::cout, std::cerr);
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
std::string startURL = "about:blank", importFrom;
    bool selfTest = false;
    // Chrome-compatible flags (and anoa v1's, in launch.cpp); unknown flags are ignored so puppeteer.launch() works.
    std::vector<std::string> av(argv, argv + argc);
    for (size_t i = 1; i < av.size(); i++) {
        if (int r = launchFlag(av, i)) { if (r < 0) return 2; continue; }
        std::string a = av[i];
        if (startsWith(a, "--remote-debugging-port=")) gBrowser.port = atoi(a.c_str() + 24);
        else if (startsWith(a, "--port=")) gBrowser.port = atoi(a.c_str() + 7);
        else if ((a == "--port" || a == "-p") && i + 1 < av.size()) gBrowser.port = atoi(av[++i].c_str());
        else if (a == "--headless" || (startsWith(a, "--headless=") && a != "--headless=false")) gBrowser.headless = true;
        else if (startsWith(a, "--auth-token=")) gBrowser.authToken = a.substr(13);
        else if (a == "--auth-token" && i + 1 < av.size()) gBrowser.authToken = av[++i];
        else if (startsWith(a, "--bind=")) gBrowser.bindAddr = a.substr(7);
        else if (a == "--bind" && i + 1 < av.size()) gBrowser.bindAddr = av[++i];
        else if (a == "--quiet") gBrowser.quiet = true;
        else if (a == "--self-test") selfTest = true;
        else if (startsWith(a, "--remote-allow-origins=")) {
            std::string v = a.substr(23);
            for (size_t p = 0; p != std::string::npos;) {
                size_t q = v.find(',', p);
                gBrowser.allowOrigins.insert(v.substr(p, q == std::string::npos ? q : q - p));
                p = q == std::string::npos ? q : q + 1;
            }
} else if (startsWith(a, "--import=")) importFrom = a.substr(9);
        else if (a == "--import" && i + 1 < av.size()) importFrom = av[++i];
        else if (a == "--help" || a == "-h") {
            printf("anoa %s — native webview browser with a Chrome DevTools Protocol endpoint\n\n"
                   "usage: anoa [url] [--remote-debugging-port=9222] [--remote-allow-origins=<origin,...|*>] [--user-data-dir=<path>] [--headless] [--auth-token=<secret|auto>]\n"
                   "            [--profile <name> | --ephemeral] [--profile-dir <dir>] [--proxy <url>] [--proxy-bypass <hosts>]\n"
                   "            [--width <px>] [--height <px>] [--config <file.json|file.ini>]\n",
                   kAppVersion);
            return 0;
        } else if (!startsWith(a, "-")) startURL = normalizeURL(a);
    }
    if (int rc = launchFinish()) return rc;
    if (gBrowser.authToken == "auto") gBrowser.authToken = newId();
    // Never an unguarded browser on the network: beyond loopback there is always a token, shown in the banner.
    if (!isLoopback(gBrowser.bindAddr) && gBrowser.authToken.empty()) { gBrowser.authToken = newId(); gBrowser.tokenGenerated = true; }
#ifdef _WIN32
    (void)selfTest;
    if (!importFrom.empty()) importAfterStart(importFrom, startURL);
    return runWindowsBrowser(importFrom.empty() ? startURL : "about:blank");
#else
    if (selfTest && gBrowser.port < 0) gBrowser.port = 0;
    SIGPIPE_IGNORE();
    platform::init();
    gBrowser.defaultCtx->store = launchStore();
    if (gBrowser.port >= 0) {
        int p = startServer(gBrowser.port);
        if (p < 0) { fprintf(stderr, "anoa: cannot listen on %s:%d\n", gBrowser.bindAddr.c_str(), gBrowser.port); return 1; }
        gBrowser.port = p;
    }
    auto openFirst = [startURL, selfTest] {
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
    };
    // --import: the cookies are in the store before the first tab loads, so its first request already carries them.
    std::vector<Cookie> imported = importAtLaunch(importFrom);
    if (imported.empty()) openFirst();
    else platform::setCookies(gBrowser.defaultCtx.get(), imported, openFirst);
    platform::run();
    return 0;
#endif
}
