// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// anoa-engine — a minimal native-webview browser that speaks the Chrome DevTools Protocol.

#include <csignal>
#include <cstdlib>

#include "browser.hpp"

int startServer(int port);

int main(int argc, char** argv) {
    gDebug = getenv("ANOA_DEBUG") != nullptr;
    std::string startURL = "about:blank", profile;
    // Chrome-compatible flags; unknown flags are ignored so puppeteer.launch() works.
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (startsWith(a, "--remote-debugging-port=")) gBrowser.port = atoi(a.c_str() + 24);
        else if (a == "--headless" || (startsWith(a, "--headless=") && a != "--headless=false")) gBrowser.headless = true;
        else if (startsWith(a, "--remote-allow-origins=")) {
            std::string v = a.substr(23);
            for (size_t p = 0; p != std::string::npos;) {
                size_t q = v.find(',', p);
                gBrowser.allowOrigins.insert(v.substr(p, q == std::string::npos ? q : q - p));
                p = q == std::string::npos ? q : q + 1;
            }
        } else if (startsWith(a, "--user-data-dir=")) profile = a.substr(16);
        else if (a == "--help" || a == "-h") {
            printf("anoa-engine %s — native webview browser with a Chrome DevTools Protocol endpoint\n\n"
                   "usage: anoa-engine [url] [--remote-debugging-port=9222] [--remote-allow-origins=<origin,...|*>] [--user-data-dir=<path>] [--headless]\n",
                   kAppVersion);
            return 0;
        } else if (!startsWith(a, "-")) startURL = normalizeURL(a);
    }
    signal(SIGPIPE, SIG_IGN);
    platform::init();
    gBrowser.defaultCtx->store = platform::createStore(true, profile);
    if (gBrowser.port >= 0) {
        int p = startServer(gBrowser.port);
        if (p < 0) { fprintf(stderr, "anoa-engine: cannot listen on port %d\n", gBrowser.port); return 1; }
        gBrowser.port = p;
        // Same line Chrome prints; puppeteer.launch() waits for it.
        fprintf(stderr, "\nDevTools listening on ws://127.0.0.1:%d/devtools/browser/%s\n", p, gBrowser.id.c_str());
    }
    gBrowser.newTab(startURL);
    platform::run();
    return 0;
}
