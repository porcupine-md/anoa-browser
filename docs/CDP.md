# The CDP endpoint

anoa serves the Chrome DevTools Protocol on its port (default 9222), next to MCP (`/mcp`) and the viewer
(`/view`). On macOS and Linux the protocol is emulated on top of WebKit (`src/cdp.cpp`, `src/tab.cpp`,
`src/js.hpp`). On Windows, WebView2 is Chromium: its own CDP is served behind anoa's endpoint, which adds the tab
registry, `Target.createTarget` and `/mcp`.

## Endpoints

`/json/version`, `/json/list`, `/json/new?url`, `/json/activate/<id>`, `/json/close/<id>`,
`ws://…/devtools/browser/<id>`, `ws://…/devtools/page/<id>`. Also `/mcp` (POST), `/view`, `/setup`.

At startup anoa prints `DevTools listening on ws://127.0.0.1:9222/devtools/browser/<id>`, the same line as Chrome,
so `puppeteer.launch({ executablePath })` works. Chrome-style flags are accepted: `--remote-debugging-port=N`
(`0` = any free port), `--remote-allow-origins=a,b|*`, `--user-data-dir=PATH`, `--headless` / `--headless=new`.
Unknown flags are ignored, so a launcher's Chrome flags do not stop it.

```js
const browser = await puppeteer.connect({ browserURL: 'http://127.0.0.1:9222' });
const browser = await chromium.connectOverCDP('http://127.0.0.1:9222');   // Playwright
```

With `--auth-token`, every door (`/json`, the WebSocket, `/mcp`, `/view`) wants `Authorization: Bearer <token>`
or `?token=<token>`. A request that carries an `Origin` header comes from a web page and is refused unless the
origin is the server's own (the viewer) or listed in `--remote-allow-origins` / `--embed-origin`.

`ANOA_DEBUG=1` logs CDP traffic to stderr (macOS/Linux).

## What works (macOS / Linux)

Target (flatten sessions, auto-attach, waitForDebuggerOnStart, browser contexts), Page (navigate, reload, history,
lifecycle events, frame tree, isolated worlds, scripts on new document, screenshot, PDF, dialogs, popups), Runtime
(evaluate, callFunctionOn, getProperties, bindings, console, exceptions), DOM (describe/resolve/quads/box model/scroll/
file inputs, node at a point, child nodes, outer HTML and attribute edits, querySelector, change events), CSS
(computed, inline and matched styles), Overlay (highlight, inspect mode), screencast, Input (native mouse, wheel and
keyboard events), Emulation (viewport, device scale, user agent, JS disabled; media + color scheme on macOS), Network
events for documents, fetch and XHR, cookies (Network/Storage), IO streams. Unsupported methods reply `{}` so clients
keep going.

## Known limits

- No request interception (Fetch / `setRequestInterception`); Network events cover documents, fetch and XHR, without
  headers or bodies (the agent `network` command also sees subresources, recorded in the page).
- Main frame only (no iframe / worker targets); no Debugger / Profiler / HeapProfiler / Tracing.
- `networkidle` (CDP lifecycle) fires right after `load`; the agent `wait --network-idle` tracks fetch/XHR.
- Full-page screenshots grow the viewport to the page (capped at 16384 px tall).
- `set offline` / `set headers` are partial on WebKit: offline cuts fetch, XHR and WebSocket in the page; headers apply
  to navigations, not subresources.
- Windowed Linux keeps the user's GPU settings, where WebKit's snapshot freezes compositor-driven CSS animations in
  screenshots and the screencast (headless does not have this).
- Linux: popups share the opener's content manager, so their console/binding messages are attributed to the opener.
- `handoff` and `anoa terminal` are not available on Windows yet.
- macOS uses one WebKit SPI (`_windowOcclusionDetectionEnabled`) so covered windows keep rendering.

## Headless

`--headless` (what `puppeteer.launch` passes) gives a browser nobody sees:

- macOS: a borderless window on a display but below the desktop picture (nobody sees it, the mouse goes through it,
  it is left out of Mission Control) so the window server composites it: screencast frames come from there, CSS
  animations included; accessory app. App Nap is held off while a screencast runs.
- Linux: `GtkOffscreenWindow`, nothing is mapped. With no `DISPLAY`, anoa starts a private Xvfb (needs the `xvfb`
  package) that lives as long as the browser, so servers need no `xvfb-run`. Hardware acceleration is off in headless
  mode (there is no GPU under Xvfb), so CSS animations are painted and show in screenshots and screencasts.
- Windows: hidden host window, WebView2 kept visible.
- JavaScript dialogs are dismissed automatically when no CDP client is attached.

## Source layout

```
src/common.hpp, browser.hpp   model + platform interface
src/main.cpp, launch.cpp      command line, v1-compatible launch flags and --config
src/cdp.cpp                   CDP dispatcher, targets/sessions, cookies, IO
src/tab.cpp                   frames, execution contexts, lifecycle events
src/js.hpp                    in-page runtime (RemoteObjects, DOM helpers, hooks)
src/server.cpp                HTTP + WebSocket endpoint (macOS/Linux)
src/net.hpp, ws.hpp           sockets on POSIX and Winsock; WebSocket framing
src/agent/                    agent CLI, help and skills, transports (WebSocket for the CLI, in-process for MCP)
src/mcp/                      MCP tool table, JSON-RPC server, stdio and HTTP doors
src/import/                   reading other browsers' cookie stores (cookies import, --import)
src/terminal/                 `anoa terminal`: raw tty, input parser, renderers, the viewer (POSIX)
src/platform/mac.mm           AppKit + WKWebView
src/platform/gtk.cpp          GTK3 + WebKitGTK
src/platform/win.cpp          Win32 + WebView2, and the CDP proxy in front of it
third_party/                  nlohmann/json (header-only), SQLite amalgamation
```
