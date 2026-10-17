// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// anoa-engine — a minimal native-webview browser that speaks the Chrome DevTools Protocol.

#include <csignal>
#include <cstdlib>

#include "browser.hpp"

int startServer(int port);
void runSelfTest();

int main(int argc, char** argv) {
    gDebug = getenv("ANOA_DEBUG") != nullptr;
    std::string startURL = "about:blank", profile;
    bool selfTest = false;
    // Chrome-compatible flags; unknown flags are ignored so puppeteer.launch() works.
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (startsWith(a, "--remote-debugging-port=")) gBrowser.port = atoi(a.c_str() + 24);
        else if (a == "--headless" || (startsWith(a, "--headless=") && a != "--headless=false")) gBrowser.headless = true;
        else if (startsWith(a, "--auth-token=")) gBrowser.authToken = a.substr(13);
        else if (a == "--self-test") selfTest = true;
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
                   "usage: anoa-engine [url] [--remote-debugging-port=9222] [--remote-allow-origins=<origin,...|*>] [--user-data-dir=<path>] [--headless] [--auth-token=<secret|auto>]\n",
                   kAppVersion);
            return 0;
        } else if (!startsWith(a, "-")) startURL = normalizeURL(a);
    }
    if (gBrowser.authToken == "auto") gBrowser.authToken = newId();
    if (selfTest && gBrowser.port < 0) gBrowser.port = 0;
    signal(SIGPIPE, SIG_IGN);
    platform::init();
    gBrowser.defaultCtx->store = platform::createStore(true, profile);
    if (gBrowser.port >= 0) {
        int p = startServer(gBrowser.port);
        if (p < 0) { fprintf(stderr, "anoa-engine: cannot listen on port %d\n", gBrowser.port); return 1; }
        gBrowser.port = p;
    }
    Tab* first = gBrowser.newTab(startURL);
    // Same line Chrome prints; puppeteer.launch() waits for it. Printed once the first page target exists,
    // because clients list pages right after connecting (WebKitGTK announces tabs asynchronously).
    auto announce = [selfTest] {
        if (gBrowser.port >= 0) {
            fprintf(stderr, "\nDevTools listening on ws://127.0.0.1:%d/devtools/browser/%s\n", gBrowser.port, gBrowser.id.c_str());
            if (!gBrowser.authToken.empty()) fprintf(stderr, "auth token: %s\n", gBrowser.authToken.c_str());
            fflush(stderr);
        }
        if (selfTest) runSelfTest();
    };
    if (gBrowser.tab(first->id)) announce();
    else first->whenAnnounced.push_back(announce);
    platform::run();
    return 0;
}
