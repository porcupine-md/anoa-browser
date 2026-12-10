# Plan: `anoa-engine terminal` — watch and drive the browser from a terminal

- Date: 2026-12-10 11:58
- Status: Phases 0–4 done on macOS/Linux sources, tested on Linux (2026-12-10) as v0.3.0; macOS build and numbers still to run; Windows (Phase 5) later
- Owner: Eka Tresna Irawan
- Builds on: `2026-10-18-2309-remote-view-inspect.md` (screencast, input, handoff, token banner), v0.2.1
- Prior art: anoa-browser `src/terminal/` (`anoa terminal`, Qt), ~2.9k lines

## 1. Goal

`anoa-engine terminal` shows the live page **in the terminal** (truecolor half-blocks, or real images in
iTerm2/WezTerm/kitty/Ghostty) and sends mouse clicks, wheel, typing and keys back to it — the same viewer
anoa-browser has, rebuilt on this engine.

The point that is new here: **while the terminal viewer runs, the headless server runs too.** With no browser
listening, `anoa-engine terminal` becomes the browser (headless) *and* opens its CDP port, so at the same time:

- `anoa-engine snapshot -i`, `click @e2`, … from another shell drive the page the terminal shows;
- MCP (`/mcp`, or `anoa-engine mcp` attaching to it) drives it;
- `/view` shows the same tab in a web browser;
- Puppeteer/Playwright connect to it.

Quitting the terminal (Ctrl-C / Ctrl-Q) stops that browser, like closing `anoa-engine mcp`'s stdin does today.
With a browser already listening, `anoa-engine terminal` attaches to it instead and leaves it running on exit.

```
$ anoa-engine terminal                 # (aliases: term, t) no browser on 9222: host one, headless, with CDP/MCP/view on 9222
$ anoa-engine terminal example.com     # same, starting there
$ anoa-engine terminal --port 9333     # attach to (or host on) another port
$ anoa-engine terminal --host box --port 9222 --token …   # attach only, over the network (or an SSH tunnel)
$ anoa-engine terminal --cdp ws://127.0.0.1:9222/devtools/page/…   # any CDP endpoint, Chrome included
```

### Non-goals

- Pixel-perfect parity with anoa-browser's Qt viewer internals; its behaviour (keys, status bar, prompt) is
  the reference, its code is not reusable (Qt event loop, `QImage`, `QWebSocket`, `QWidget::grab`).
- The `/render/*` HTTP backend of anoa-browser (`--term-host/--term-port`): this engine has no `/render`; CDP
  covers the same ground, so there is one transport, not two.
- Sixel. Inspector panels in the terminal (that is what `/view` is for).

## 2. What anoa-browser's terminal is (findings)

| Piece | File | Size | Reusable here? |
|---|---|---|---|
| Mode switch, event loop (QSocketNotifier on stdin + QTimer per frame), retry budget | `terminal_app.cpp` | 369 | Shape only |
| Raw termios, SIGWINCH/SIGINT flags, alt screen, SGR mouse parser, key parser, status bar, URL prompt, halfblock + iTerm2 (`OSC 1337`) + kitty (`APC G`) renderers, cell→page map, gfx auto-detect | `terminal_ui.cpp/.h` | 1042 | **Logic ports almost 1:1** (termios/escape code is plain POSIX; Qt only in strings/signals) |
| `FrameBackend` seam (requestRgbFrame / requestPngFrame, sendClick/Scroll/Text/Key, navigate, back/forward, reload, tabs, resizeViewport) | `frame_backend.h` | 102 | Interface ports as a plain C++ class |
| CDP backend: polls `Page.captureScreenshot` (PNG) per frame, `Input.*`, key table (14 named keys → DOM key/code/VK) | `cdp_frame_backend.cpp` | 620 | Key table and input mapping port; frame polling is replaced by screencast (§3.2) |
| In-process backend (`QWidget::grab`) | `inprocess_frame_backend.cpp` | 182 | Replaced by `InProcessTransport` |
| `/render/*` HTTP backend, PPM parser | `render_http_client.cpp`, `frame_bytes.cpp` | 450 | Not needed |
| Tests: unit (`test_terminal_ui.cpp`: parser, cell map), integration (`terminal_cdp.test.js`), e2e (`terminal_e2e.py`, drives a pty) | `tests/` | — | Port the cases |

Behaviour to keep (README of anoa-browser, "Terminal Viewer"): mouse via SGR 1006; paste burst forwarded as one
`insertText`; `Ctrl-L` address prompt (bare host → `https://`), `Ctrl-R` reload, `Alt-←/→` back/forward,
`Ctrl-N` next tab, `Ctrl-B` status bar, `Ctrl-C`/`Ctrl-Q` quit (ISIG off, so Ctrl-C is a key); no lone-`Esc`
cancel (split escape sequences, their bug-002); `--fps`, `--gfx auto|halfblock|iterm|kitty`; refuses a non-tty
stdin/stdout; in embedded mode the page viewport takes the terminal's proportions (width fixed, height derived)
so image modes do not letterbox; tmux needs `allow-passthrough` for image modes.

## 3. What this engine already has, and the design

Everything the viewer needs is already a CDP method here, and both transports exist:

- `Page.startScreencast` / `screencastFrame` / `screencastFrameAck` on every backend (WebKit loop in
  `src/tab.cpp`, native on Windows), with back-pressure, change detection and idle back-off. The terminal is
  just another screencast client — an idle page costs nothing, which anoa-browser's 30 fps screenshot polling
  does not give.
- `Input.dispatchMouseEvent` / `dispatchKeyEvent` / `insertText`, `Page.navigate`, history, `Target.*`.
- `AgentTransport` (`src/agent/transport.hpp`): `WebSocketTransport` (attach over the port, token aware) and
  `InProcessTransport` (same dispatcher without a socket, from a worker thread).
- `anoa-engine mcp` already does "attach if a browser listens, else become a headless browser *and* open the
  port, serve on a worker thread, exit when the client goes" (`runMcpStdio`, `src/mcp/server.cpp`). The
  terminal follows the same recipe.

```
anoa-engine terminal [url] [--port 9222] [--host h] [--token t] [--cdp url] [--fps N] [--gfx …] [--headed]
  │
  ├─ probe host:port ──── a browser answers ──► client mode: WebSocketTransport, browser left alone on exit
  │                  └─── nothing ───────────► host mode (macOS/Linux):
  │                                              platform::init, startServer(port), newTab(url), banner kept
  │                                              for after exit; UI thread = platform::run()
  │                                              terminal on a worker thread over InProcessTransport
  │
  └─ src/terminal/
       term.cpp/.hpp       raw mode, alt screen, signals, size, cell size query, gfx detect   (port of terminal_ui)
       input.cpp/.hpp      SGR mouse + key + paste parser → events; URL prompt                 (port, unit tested)
       render.cpp/.hpp     halfblock / iTerm2 / kitty encoders, status bar                     (port)
       viewer.cpp/.hpp     the loop: screencast frames in, input out, tabs, handoff            (new, over AgentTransport)
```

### 3.1 Threads and the loop

- Host mode: the UI toolkit owns the main thread (`platform::run()`); the viewer runs on a worker thread, as MCP
  does. Client mode has no toolkit: the viewer runs on the main thread.
- Two transports per viewer, so a slow input call (WebKit input waits for the page to process it, ~40–60 ms)
  never stalls frames: **frames** (screencast events, acks) on one, **input** (fire in order, replies ignored
  except errors for the status bar) on another, each attached to the same tab with its own session.
- Frame thread: `poll()` on stdin with a short timeout, then drain `nextEvent(0)`; draw only the newest frame,
  ack after writing it to the tty (back-pressure follows the terminal, like `/view` follows the screen).
- Quit: Ctrl-C/Ctrl-Q, SIGTERM/SIGHUP, stdin EOF/EIO → restore the terminal first, then exit (host mode
  `std::_Exit(0)` like MCP, so the toolkit is not torn down from a worker).

### 3.2 Frames per renderer

| `--gfx` | Screencast request | Terminal gets |
|---|---|---|
| `halfblock` | `jpeg`, `maxWidth = cols`, `maxHeight = 2 × page rows` (the engine scales; the frame is tiny) | decoded RGB → `▀` cells with fg/bg truecolor |
| `iterm` (iTerm2, WezTerm) | `jpeg`, sized to `cols × cellW` by `rows × cellH` px | the JPEG bytes verbatim in `OSC 1337;File=` |
| `kitty` (kitty, Ghostty) | `png`, same size | the PNG verbatim in `APC G f=100` (chunked 4096) |

Halfblock needs pixels. The binary links an image codec on every platform already, so decoding stays in-tree,
no new third-party code: **`platform::decodeImage(bytes) → RGB`** — ImageIO on macOS, gdk-pixbuf on Linux, WIC on
Windows. Client mode uses the same call (it links the toolkit libraries but never initialises a display).

Frame metadata (`deviceWidth/Height`, scroll offsets) gives the cell→page map, so clicks land where they are seen
on HiDPI pages and after resizes.

### 3.3 Viewport

Host mode: the viewer owns the browser, so on start and on SIGWINCH it sets the viewport to the terminal's shape
(`Emulation.setDeviceMetricsOverride`, width 1280 by default, height derived from rows × cell aspect), as
anoa-browser's embedded mode does. Client mode leaves the page alone and letterboxes (the page belongs to someone
else). `--fit/--no-fit` overrides either.

Agents attached to a host-mode terminal see that viewport. That is intended (they see what the person sees).

### 3.4 Status bar and the server

One row, shown from the start (Ctrl-B hides it; decided §8): tab `t2/3`, URL, last input (`click 640,360`,
`typed "hi"`), mode (`hosting :9222` / `attached host:port` / `cdp`), errors. Because the alt screen hides the
startup banner, **host mode prints the banner once more when the terminal is restored**, and `Ctrl-G` (or `?`)
shows it as an overlay while running: the `/view` link, MCP URL, `ANOA_TOKEN=… anoa-engine …` line, token.

Port already taken by something that is not anoa-engine: say so and exit 1 (same as the browser does), unless
`--port 0` asks for a random one.

### 3.5 Handoff

The viewer listens for `Anoa.handoffRequested` / `handoffEnded` on its tab: the message takes the status row, and
`Ctrl-D` sends `Anoa.handoffDone` (`Ctrl-X` cancel). An agent can then hand the page to the person in the
terminal exactly as it does to `/view`. (Windows: wait for its handoff support; the CDP proxy already answers
`Anoa.handoff*` since 2026-10-21.)

## 4. Platforms

| | Host mode | Client mode |
|---|---|---|
| macOS | yes (headless window below the desktop, frames from the window server, animations included) | yes |
| Linux | yes (offscreen + private Xvfb; works over plain SSH with no `DISPLAY`) | yes |
| Windows | spawn a headless child + attach, as `anoa-engine mcp` does on Windows (Phase 5) | Phase 5: console VT mode (`ENABLE_VIRTUAL_TERMINAL_INPUT/PROCESSING`), mouse via VT input; needs testing in Windows Terminal |

anoa-browser never had Windows terminal mode; anything here beyond "prints a clear error" is a bonus.

## 5. Phases

### Phase 0 — measure (½ day)

- Throughput of screencast → terminal: halfblock at 200×60 cells, iTerm2/kitty at 1280×800, on macOS (iTerm2,
  WezTerm, kitty) and Linux (kitty, GNOME Terminal, over SSH). Bytes per frame, fps, CPU of the engine and of the
  terminal. Decides default fps cap and JPEG quality per mode.
- Check tmux ≥ 3.4 passthrough for both image protocols.

### Phase 1 — terminal core, client mode (2 days)

- `src/terminal/term.*`, `input.*`, `render.*` ported from anoa-browser without Qt (`std::string`, POSIX).
- `viewer.*` over `AgentTransport`: attach to the active tab (reuse the CLI's `attach`), screencast, draw,
  forward mouse/wheel/text/keys (anoa-browser's 14-key table), `Ctrl-L/R/N/B`, `Alt-←/→`, quit.
- `platform::decodeImage` on macOS and Linux.
- `anoa-engine terminal` verb (aliases `term`, `t`) in `main.cpp`, `help` entry; Windows prints
  `terminal mode is not supported on Windows yet` and exits 1; `--port/--host/--token/--cdp/--fps/--gfx`.
- Done when: `anoa-engine --headless --port 9222 &` + `anoa-engine terminal` shows and drives the page in all three
  renderers; `--cdp` works against a real Chrome.

### Phase 2 — host mode: the terminal is the browser and the server (1–2 days)

- No browser on the port → become one, headless, `startServer(port)` (token, `--bind` and banner rules
  unchanged), viewer on a worker thread over `InProcessTransport`; exit takes the browser down.
- Viewport follows the terminal (§3.3); banner reprinted on exit; `Ctrl-G` overlay.
- `[url]`, `--user-data-dir`, `--download-dir`, `--headed` (a visible window too) pass through.
- Done when: with `anoa-engine terminal` open, `anoa-engine snapshot -i` / `click` from a second shell, MCP over
  HTTP, `/view` and Puppeteer all drive the page the terminal shows, and quitting the terminal frees the port.

### Phase 3 — tabs, handoff, polish (1 day)

- `Ctrl-N` cycles page targets (`Target.getTargets`), re-attaching both sessions; follows `Target.activateTarget`
  from agents (optional: `--follow` to track the active tab).
- Handoff in the status row (§3.5).
- Resize: SIGWINCH restarts the screencast at the new size; letterbox drawing; cursor hidden/shown properly.
- Reconnect budget in client mode (anoa-browser: 6 attempts before a session ever connected, unlimited after).

### Phase 4 — tests, docs, release (1 day)

- Unit: input parser (split sequences, paste bursts, SGR edge cases), cell→page map, renderers' escape output —
  ported from `test_terminal_ui.cpp` into a small C++ test binary or `--self-test` cases.
- Integration (`test/terminal.mjs`): run the viewer in a pty (`node-pty`, or `script`), check the alt screen and a
  frame arrive, send an SGR click and check the page saw it; host mode: CLI and MCP drive the page while the
  terminal is open; quitting frees the port.
- README section, `help terminal`, `skills` note (agents can tell the person "run `anoa-engine terminal` to
  watch"), bench numbers in the plan; v0.3.0.

### Phase 5 — Windows (later, not in this plan's release)

- Client mode with VT console input; host mode by spawning a headless child (job object) and attaching.

Estimate: 5–7 days for macOS/Linux (Phases 0–4), Windows on top.

## 6. Testing strategy

Same as the earlier plans: each piece is a CDP client, so it is testable without a terminal; only the last mile
(escape sequences, pty) needs a pty test. CI: Linux (Xvfb) and macOS run `terminal.mjs`; Windows runs only the
"prints a clear error" check until Phase 5.

## 7. Risks

| Risk | Mitigation |
|---|---|
| Image protocols flood a slow terminal/SSH link | Ack-after-write back-pressure; per-mode fps cap; halfblock downscaled engine-side |
| Input feels laggy (WebKit input waits for the page) | Separate input transport; no per-move events (terminal only reports clicks/wheel) |
| A host-mode viewport change surprises an agent attached to the same browser | Only in host mode, documented; `--no-fit` |
| Alt screen hides the banner (token, links) | Reprint on exit; `Ctrl-G` overlay |
| gdk-pixbuf / ImageIO in client mode pull in a display | Decode-only APIs, no `gtk_init` / NSApplication; covered by a test over SSH with no `DISPLAY` |
| tmux / mosh / older terminals | `--gfx halfblock` fallback, detection documented as in anoa-browser |

## 8. Decisions (owner, 2026-12-10)

1. **Command name**: `anoa-engine terminal`, with the aliases `term` and `t`.
2. **A browser already listens on the port**: attach to it (client mode), and leave it running on exit.
3. **Host mode lifetime**: quitting the terminal stops the browser and frees the port (like `mcp`).
4. **Status bar**: shown from the start; `Ctrl-B` hides it.
5. **Windows**: later. This release builds macOS and Linux; on Windows the verb prints a clear error.

## 9. Phase 0 results (2026-12-10)

Linux, EPYC 7302P, headless, `bench/terminal.mjs` → `bench/results-terminal-linux-2026-12-10.json`. Measured through
a real pty in host mode on a page that changes every animation frame; CPU is the whole browser process tree, in %
of one core.

| renderer | cells | frame | fps | bytes/frame | KiB/s | CPU |
|---|---|---|---|---|---|---|
| halfblock | 200×60 | 200×118 png | 29.8 | 3,439 | 100 | 97% |
| iterm | 160×50 | 1280×784 jpeg | 22.0 | 49,915 | 1,070 | 111% |
| kitty | 160×50 | 1280×784 png | 25.3 | 14,180 | 350 | 110% |

A still page costs nothing in every mode: no frames, 1–3% CPU (the screencast only sends a frame on change).
The first half-block run drew every cell every frame: ~464 KB a frame (~11 MiB/s at 25 fps). It now writes only
the cells that changed since the frame on screen (`halfblock(img, cols, rows, &prev)`), which is ~135× less on the
wire and made it the fastest mode. Defaults stay: 30 fps cap, JPEG for iTerm2, PNG for kitty and half-blocks.
macOS numbers are still to measure.

## 10. Phases 1–4 results (2026-12-10)

Built in parallel by three agents against the contracts in `src/terminal/*.hpp`, then integrated:

- `src/terminal/term.cpp` (raw mode, alt screen, SGR mouse, signals, sizes, gfx detection), `input.cpp` (parser:
  split sequences, SGR mouse, paste bursts, UTF-8 tails, shortcuts, address prompt), `render.cpp` (PNG decoder on
  the system zlib, half-blocks with diff redraw, iTerm2, kitty, status row, prompt, overlay). Unit tests:
  `test/terminal_unit.cpp`, 173 checks (`cmake --build build --target terminal-unit`).
- `src/terminal/viewer.cpp`: the command (flags, modes: `--cdp`, attach, host), the viewer (frames and input on
  separate connections; input on its own thread, wheel notches coalesced; newest frame only, older ones acked
  unseen; fps cap; fit; status row; Ctrl-G overlay; tabs; handoff; reconnect in attach mode), `ANOA_TERM_LOG`
  for tests. Host mode sends the browser's own stderr (WebKit, Mesa, Xvfb chatter) to /dev/null, or to
  `ANOA_TERM_STDERR`, so it does not land on the picture.
- `main.cpp`: the verbs `terminal`, `term`, `t`; Windows prints "not supported on Windows yet" and exits 1.
  `printBanner` now builds on `bannerLines()` (same output), so host mode can show the links in the overlay and
  print them again after the terminal is restored.
- `help terminal`, the skills core text, README, SKILL.md.
- e2e: `test/terminal.mjs` (26 steps, through a real pty from `test/pty.mjs` — Python's `pty` module, the same
  on Linux and macOS; resizes send a real SIGWINCH). In CI on Linux and macOS, and in `test/linux.Dockerfile`.

Changes from the plan, all small:

- Halfblock frames are PNG, decoded with zlib, rather than JPEG through a platform decoder (`platform::decodeImage`
  was dropped): no glycin sandbox per frame on new gdk-pixbuf, and client mode needs no toolkit at all.
- A url given in attach mode navigates the attached tab; `--port 0` skips the probe and hosts on a random port.
- Attaching to a browser that has just started waits up to 5 s for its first tab instead of failing.
- Ctrl-N shows another tab in the terminal without making it the active tab for agents.
- Found on the way, Linux: JPEG screenshots and screencast frames were empty with gdk-pixbuf ≥ 2.44 (Ubuntu
  26.04), whose glycin JPEG encoder refuses RGBA; fixed by drawing JPEG frames on an RGB surface.
