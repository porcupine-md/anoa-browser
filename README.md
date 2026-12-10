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

## Watch, drive and inspect: `/view`

Every browser serves a viewer at `http://127.0.0.1:9222/view` — open it in any browser, nothing to install:

- the tab live (CDP screencast; CSS animations included), with clicks, keys, scrolls and pastes going back to it;
  tab strip, address bar, back/forward/reload, **Fit** (page sized to the window), **View only**;
- **Inspect**: Elements (live tree, hover to highlight, **Pick** an element on the screen; its selector, the agent's
  `@e` ref, attributes, box, matched and computed styles), Console (with evaluate) and Network;
- **Refs**: the agent's `@e` refs drawn over the page;
- **handoff**: an agent asks the person to do something (`anoa-engine handoff "Log in, then press Done"`, MCP
  `browser_handoff`), the viewer shows it with a Done button, and the agent waits for it.

The startup output says where everything is, with the token in each address when there is one:

```
DevTools listening on ws://127.0.0.1:9222/devtools/browser/…
anoa-engine 0.x · headless · 127.0.0.1:9222
  view   http://127.0.0.1:9222/view?token=…
  mcp    http://127.0.0.1:9222/mcp        Authorization: Bearer …
  cli    ANOA_TOKEN=… anoa-engine snapshot -i --port 9222
  token  …
```

One token (`--auth-token`) guards CDP, MCP and the viewer; without one, everything works as before. From another
machine, an SSH tunnel is the simple way (`ssh -L 9222:127.0.0.1:9222 host`, then open the link locally);
`--bind 0.0.0.0` listens on the network instead, always with a token (one is generated if none is given). The
engine speaks plain HTTP — put a TLS proxy in front for anything beyond a trusted network. `anoa-engine view` prints
the viewer's address (`--open` opens it).

## Watch and drive it in a terminal: `anoa-engine terminal`

```sh
anoa-engine terminal example.com      # aliases: term, t
```

The live tab, drawn in the terminal: real images in iTerm2 / WezTerm (`--gfx iterm`) and kitty / Ghostty
(`--gfx kitty`), truecolor half blocks everywhere else (`--gfx halfblock`; picked automatically). Clicks, the
wheel, typing and pastes go back to the page; **Ctrl-L** address, **Ctrl-R** reload, **Alt-←/→** back/forward,
**Ctrl-N** next tab, **Ctrl-B** status bar, **Ctrl-G** the server's links and token, **Ctrl-Q** / **Ctrl-C** quit.

- **Nothing listening on the port** (default 9222): the command *is* the browser — headless, serving CDP, MCP and
  `/view` on that port while the terminal is open, so `anoa-engine snapshot -i` from another shell, an MCP client,
  `/view` and Puppeteer all drive the page the terminal shows. Quitting stops it and frees the port. The page is
  shaped to the terminal (`--no-fit` keeps 1280×800).
- **A browser already listening**: it attaches, and the browser keeps running when the terminal quits
  (`--host` / `--port` / `--token` reach one on another machine; an SSH tunnel works too).
- **`--cdp <url>`**: any CDP endpoint — `http://host:port` (first page) or `ws://…/devtools/page/<id>`; Chrome too.
- An agent's `handoff` shows in the status bar; **Ctrl-D** answers Done, **Ctrl-X** cancels.

macOS and Linux (Windows: later). Image modes inside tmux need tmux ≥ 3.4 with `allow-passthrough`; otherwise use
`--gfx halfblock`. `anoa-engine help terminal` lists every flag.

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
| `--auth-token=<secret\|auto>` | require `Authorization: Bearer <secret>` (or `?token=`) on `/json`, WebSocket, MCP and `/view`; `auto` generates one |
| `--bind=<addr>` | listen on this IPv4 address (default `127.0.0.1`); beyond loopback a token is always required |
| `--quiet` | no startup banner (the `DevTools listening` line stays) |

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
src/terminal/                 `anoa-engine terminal`: raw tty, input parser, renderers, the viewer (POSIX)
src/platform/mac.mm           AppKit + WKWebView
src/platform/gtk.cpp          GTK3 + WebKitGTK
src/platform/win.cpp          Win32 + WebView2, and the CDP proxy in front of it
```

### Headless

`puppeteer.launch({ executablePath: '/path/to/anoa-engine' })` passes `--headless` and gets a headless browser.

- macOS: borderless window on a display but below the desktop picture (nobody sees it, the mouse goes through it, it
  is left out of Mission Control) so the window server composites it — screencast frames come from there, CSS
  animations included; accessory app. App Nap is held off while a screencast runs.
- Linux: `GtkOffscreenWindow` — nothing is mapped. With no `DISPLAY`, anoa-engine starts a private Xvfb (needs the
  `xvfb` package) that lives as long as the browser, so servers need no `xvfb-run`. Hardware acceleration is off in
  headless mode (there is no GPU under Xvfb), so CSS animations are painted and show in screenshots and screencasts.
- Windows: hidden host window, WebView2 kept visible.
- JavaScript dialogs are dismissed automatically when no CDP client is attached.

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
- Windowed Linux keeps the user's GPU settings, where WebKit's snapshot freezes compositor-driven CSS animations in
  screenshots and the screencast (headless does not have this).
- `handoff` is not available on Windows yet.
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
node sweep.mjs                                  # every command and tool: CLI, MCP stdio, MCP HTTP
node screencast.mjs && node viewer.mjs          # CDP screencast; the /view viewer driven from a second browser
node inspect.mjs && node remote.mjs             # inspector data over CDP; banner, token, --bind, handoff
node smoke.mjs && node playwright.mjs           # CDP with Puppeteer / Playwright
node terminal.mjs                               # `anoa-engine terminal` driven through a pty (macOS/Linux)
# ANOA_BIN=... overrides the binary; ANOA_HEADLESS=1 runs smoke/playwright headless

# Linux under Xvfb (from the repo root)
docker build -f test/linux.Dockerfile -t anoa-linux . && docker run --rm anoa-linux
```

## License

MIT © 2026 Eka Tresna Irawan <anak10thn@gmail.com>
