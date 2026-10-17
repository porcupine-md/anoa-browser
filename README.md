# anoa-engine

A minimal browser on the **native system webview** that speaks the **Chrome DevTools Protocol**.
Puppeteer, Playwright (`connectOverCDP`) and other CDP clients drive it like Chrome — without shipping Chromium.

| Platform | Engine | CDP |
|---|---|---|
| macOS 14+ | WKWebView (WebKit) | emulated by anoa-engine (`src/cdp.cpp`, `src/tab.cpp`, `src/js.hpp`) |
| Linux | WebKitGTK 4.1 (≥ 2.42) | emulated by anoa-engine |
| Windows 10/11 | WebView2 (Chromium) | native, behind anoa-engine's endpoint (tab registry, `Target.createTarget`, `/mcp`) |

One binary per platform, C++20. The only third-party code is `third_party/json.hpp` (nlohmann/json, MIT, header-only).

## For agents: CLI and MCP

```sh
anoa-engine --headless --port 9222 &   # start once, leave it running
anoa-engine open example.com           # then one command per action
anoa-engine snapshot -i                # interactive elements with refs (@e1, @e2, …)
anoa-engine click @e2
anoa-engine get text
anoa-engine skills get core            # the full workflow, from the binary itself
```

Every command attaches to the running browser, does one thing and exits; the page, cookies and scroll
position survive between commands. Same verbs, flags, output and exit codes as
[anoa-browser](https://github.com/porcupine-md/anoa-browser) (0 ok · 1 failed · 2 usage · 3 no browser).
`anoa-engine help` lists them all.

MCP — the same commands as tools named `browser_*`:

```sh
claude mcp add anoa -- anoa-engine mcp     # stdio: attaches to a browser on 9222, or starts a headless one
curl -X POST http://127.0.0.1:9222/mcp ...  # Streamable HTTP on a running browser
```

## Build

```sh
cmake -S . -B build && cmake --build build -j
```

- **macOS**: Xcode command line tools.
- **Linux**: `sudo apt install build-essential cmake pkg-config libwebkit2gtk-4.1-dev libgtk-3-dev` (Ubuntu 24.04 / Debian 12+).
- **Windows**: Visual Studio 2022 (MSVC). The WebView2 SDK is downloaded from NuGet at configure time and linked
  statically together with the CRT. Needs the WebView2 Runtime (preinstalled on Windows 11).

## Run

```sh
anoa-engine                                          # plain browser
anoa-engine https://example.com --remote-debugging-port=9222
```

Prints `DevTools listening on ws://127.0.0.1:9222/devtools/browser/<id>` (same line as Chrome, so
`puppeteer.launch({ executablePath })` works).

| flag | |
|---|---|
| `--remote-debugging-port=N` | enable CDP on 127.0.0.1:N (`0` = random port) |
| `--remote-allow-origins=a,b\|*` | allow WebSocket connections that send an `Origin` header |
| `--user-data-dir=PATH` | separate persistent profile |
| `--headless` (also `--headless=new`) | no visible window, no Dock icon, never steals focus |
| `--download-dir=PATH` | where downloads land (default `~/Downloads`) |
| `--auth-token=<secret\|auto>` | require `Authorization: Bearer <secret>` (or `?token=`) on `/json`, WebSocket and MCP; `auto` generates and prints one |

`ANOA_DEBUG=1` logs CDP traffic to stderr (macOS/Linux).

Endpoints: `/json/version`, `/json/list`, `/json/new?url`, `/json/activate/<id>`, `/json/close/<id>`,
`ws://…/devtools/browser/<id>`, `ws://…/devtools/page/<id>`.

```js
const browser = await puppeteer.connect({ browserURL: 'http://127.0.0.1:9222' });
const browser = await chromium.connectOverCDP('http://127.0.0.1:9222');   // Playwright
```

## Layout

```
src/common.hpp, browser.hpp   model + platform interface
src/cdp.cpp                   CDP dispatcher, targets/sessions, cookies, IO
src/tab.cpp                   frames, execution contexts, lifecycle events
src/js.hpp                    in-page runtime (RemoteObjects, DOM helpers, hooks)
src/server.cpp                HTTP + WebSocket endpoint (macOS/Linux)
src/net.hpp                   sockets on POSIX and Winsock
src/ws.hpp                    WebSocket framing shared by server and client
src/agent/transport.*         how agent commands reach a browser: WebSocket (CLI) or in-process (MCP)
src/agent/cli.cpp, help.cpp   agent commands, help and skills (ported from anoa-browser)
src/agent/agent_script.hpp    in-page helper behind refs, recorders and waits (from anoa-browser)
src/mcp/                      MCP tool table, JSON-RPC server, stdio and HTTP doors
src/platform/mac.mm           AppKit + WKWebView
src/platform/gtk.cpp          GTK3 + WebKitGTK
src/platform/win.cpp          Win32 + WebView2, and the CDP proxy in front of it
```

### Headless

`puppeteer.launch({ executablePath: '/path/to/anoa-engine' })` passes `--headless` and gets a headless browser.

- macOS: borderless window placed outside every display (WebKit keeps rendering, rAF and screenshots work), accessory app.
- Linux: `GtkOffscreenWindow` — nothing is mapped. With no `DISPLAY`, anoa-engine starts a private Xvfb (needs the
  `xvfb` package) that lives as long as the browser, so servers need no `xvfb-run`.
- Windows: hidden host window, WebView2 kept visible.
- JavaScript dialogs are dismissed automatically when no CDP client is attached.

## What works (macOS / Linux)

Target (flatten sessions, auto-attach, waitForDebuggerOnStart, browser contexts), Page (navigate, reload, history,
lifecycle events, frame tree, isolated worlds, scripts on new document, screenshot, PDF, dialogs, popups), Runtime
(evaluate, callFunctionOn, getProperties, bindings, console, exceptions), DOM (describe/resolve/quads/box model/scroll/
file inputs), Input (native mouse + keyboard events), Emulation (viewport, user agent, JS disabled; media + color
scheme on macOS), cookies (Network/Storage), IO streams. Unsupported methods reply `{}` so clients keep going.

## Known limits

- No request interception (Fetch / `setRequestInterception`); only main-document network events over CDP (the
  agent `network` command also sees subresources, recorded in the page).
- `networkidle` (CDP lifecycle) fires right after `load`; the agent `wait --network-idle` tracks fetch/XHR.
- Full-page screenshots grow the viewport to the page (capped at 16384 px tall).
- `set offline` / `set headers` are partial on WebKit: offline cuts fetch, XHR and WebSocket in the page; headers apply
  to navigations, not subresources.
- Main frame only (no iframe / worker targets); no Debugger / Profiler / HeapProfiler / Tracing.
- Linux: popups share the opener's content manager, so their console/binding messages are attributed to the opener.
- macOS uses one WebKit SPI (`_windowOcclusionDetectionEnabled`) so covered windows keep rendering.

## Test

```sh
cd test && npm install
node transport.mjs                              # agent transports + auth
node --test agent_cli.test.mjs                  # agent CLI (ported anoa-browser suite)
npx vitest run                                  # MCP over HTTP + CLI/MCP parity (ported)
node mcp_stdio.mjs                              # MCP over stdio
node smoke.mjs && node playwright.mjs           # CDP with Puppeteer / Playwright
# ANOA_BIN=... overrides the binary; ANOA_HEADLESS=1 runs smoke/playwright headless

# Linux under Xvfb (from the repo root)
docker build -f test/linux.Dockerfile -t anoa-linux . && docker run --rm anoa-linux
```

## License

MIT © 2026 Eka Tresna Irawan <anak10thn@gmail.com>
