# Plan: remote view, remote control and element inspection

- Date: 2026-10-18 23:09
- Status: ready to merge as v0.2.0 — Phases 0–6 done (release waits for sign-off). Windows not built yet: CI is blocked by the organisation's GitHub Actions billing; the Windows sources pass a MinGW syntax check except win.cpp, which needs the MSVC WRL headers.
- Owner: Eka Tresna Irawan
- Builds on: `2026-10-17-1123-agent-headless-cli-mcp.md` (done), v0.1.2

## 1. Goal

Let a person **see** a running anoa-engine browser from anywhere, **drive** it (mouse, keyboard, scroll, typing,
navigation), and **inspect** it (pick an element, read its DOM, styles, box model, console and network) for
debugging, with nothing to install on either side:

1. **`/view`** — a web page served from the browser's own port. Open `http://<host>:9222/view` in any browser:
   live picture of the tab, input goes back to the page, tab bar and address bar on top.
2. **Inspect** — a pick-element mode and a small inspector panel inside `/view` (Elements, Styles, Box,
   Console, Network), plus links to the platform's full native inspector where one exists.
3. **Agent handoff** — an agent can hand the browser to a person (log in, solve a challenge, confirm a
   payment page) and take it back, and the person can see what the agent sees (its `@e` refs).

The point for agents: debugging a headless run today means screenshots after the fact. With this, the person
watches the same tab live and points at the element the agent got wrong.

### Non-goals (this plan)

- Full Chrome DevTools frontend parity on the WebKit backends (it needs CSS editing, Debugger, Profiler, …;
  see §5.4 for what we do instead). Windows gets it for free because WebView2 is Chromium.
- Audio, video-quality streaming (WebRTC), multi-user permissions beyond "control" / "view only".
- Recording sessions to video (a later plan can build on the screencast frames).

## 2. What exists today (findings, 2026-10-18)

| Area | State | Notes |
|---|---|---|
| Frame capture | `Page.captureScreenshot` on every backend. Measured per frame: ~12 ms macOS (M4), ~45 ms Linux (EPYC, Xvfb). | Enough for 25–60 fps on macOS and ~15–20 fps on Linux if frames are only sent when the page changed. |
| Screencast | `Page.startScreencast` / `screencastFrame` / `screencastFrameAck` **not implemented** on WebKit. WebView2 (Windows) has it natively. | Phase 1 adds it, so Puppeteer/Playwright screencast works too. |
| Input | `Input.dispatchMouseEvent` (move/down/up/wheel, real native events since v0.1.2), `Input.dispatchKeyEvent`, `Input.insertText`. | A remote viewer needs nothing more for pointer and keys. Input currently waits two animation frames before every event (~40 ms macOS / ~60 ms Linux, see bench `cli_vs_mcp`); a viewer cannot afford that per mouse move. |
| DOM | `DOM.getDocument`, `describeNode`, `requestNode`, `resolveNode`, `getBoxModel`, `getContentQuads`, `scrollIntoViewIfNeeded`, `setFileInputFiles`. | Missing for an inspector: `getNodeForLocation`, `requestChildNodes` + `setChildNodes` event, `getOuterHTML`, `querySelector(All)`, attribute/HTML edits, DOM mutation events. |
| CSS / Overlay | **None.** | Needed for styles and the hover highlight. |
| Console / network events | Recorded inside the page for the agent CLI (`console`, `errors`, `network`), but **no CDP events** (`Runtime.consoleAPICalled`, `Runtime.exceptionThrown`, `Network.*`). | The recorder already captures the data; Phase 3 forwards it as events. |
| Native inspectors | macOS: `webView.inspectable = YES` → Safari ▸ Develop (same machine only). Linux: WebKitGTK can serve its Web Inspector over HTTP (`WEBKIT_INSPECTOR_HTTP_SERVER=host:port`), any browser can open it. Windows: Chromium CDP → Chrome DevTools frontend. | Phase 4 wires these up as "open full inspector". |
| Network exposure | Server binds `127.0.0.1` only. `--auth-token` guards `/json`, the WebSocket and `/mcp` (header or `?token=`). Startup prints `DevTools listening on …` and, with a token, `auth token: …` — but not where to use it. | Remote use needs an explicit bind option; the startup output should say how to reach view/MCP/CLI with the token (Phase 5, §3.4). |
| Prior art | anoa-browser's terminal viewer drives a page through repeated `Page.captureScreenshot` + `Input.*` over CDP (`src/terminal/cdp_frame_backend.cpp`), including a key map from terminal keys to CDP key events. | Port the key map; the transport is the same CDP. |

## 3. Architecture

```
anoa-engine [--headless] --port 9222 [--auth-token <secret|auto>] [--bind 0.0.0.0]
  ├─ GET  /view                      viewer page (one embedded HTML+JS file, no dependencies)
  ├─ GET  /view/inspect              same page, inspector panel open
  ├─ WS   /devtools/page/<id>        the existing CDP endpoint — the viewer is just a CDP client
  │        Page.startScreencast ─► Page.screencastFrame (JPEG) ─► Page.screencastFrameAck
  │        Input.dispatch*           pointer, wheel, keys, insertText
  │        DOM.* / CSS.* / Overlay.* inspector
  │        Runtime.consoleAPICalled, Network.* events
  ├─ GET  /json, /mcp, /setup        unchanged
  └─ native inspector link           Linux: WebKit Web Inspector over HTTP · Windows: DevTools frontend · macOS: Safari
```

The viewer is **a plain CDP client in the page**. No second protocol, no server-side viewer logic: everything
it needs is a CDP method, so every piece is also usable by Puppeteer/Playwright and testable on its own.

### 3.1 Screencast (engine side)

- One capture loop per tab with an active screencast, run on the UI thread.
- **Ack-driven**: the next frame is captured only after the client acks the previous one (CDP semantics), so a
  slow link lowers the frame rate instead of building a queue.
- **Change detection**: skip a frame whose pixels match the last one (cheap hash of a downscaled copy), so an
  idle page costs nothing. A page change (navigation, DOM mutation, scroll, resize, input) wakes the loop.
- Parameters per CDP: `format` (jpeg/png), `quality`, `maxWidth`, `maxHeight`, `everyNthFrame`. Metadata
  carries `deviceWidth/Height`, `pageScaleFactor`, `offsetTop`, `scrollOffsetX/Y`, `timestamp`, which the
  viewer needs to map a click on the canvas back to page coordinates.
- Native snapshot per platform (revised after Phase 0, §9): WebKit's own snapshot APIs render the layer
  *model*, so compositor-driven CSS animations (spinners, transitions, carousels) come out frozen on both
  ports. Therefore:
  - **macOS**: screencast frames come from the window server (`-[WKWebView _windowSnapshotInRect:withOptions:]`,
    the compositor's output, animations included). That needs the window on a display: headless windows move
    from `(-30000, -30000)` to an on-screen spot at a window level below the desktop picture
    (`kCGDesktopWindowLevel - 1`), mouse-transparent and out of Mission Control — invisible to the user, but
    composited. `Page.captureScreenshot` keeps `takeSnapshotWithConfiguration` (it handles clips and full page).
  - **Linux**: headless runs with `WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER` (there is no GPU under Xvfb
    anyway); animations are then painted and `webkit_web_view_get_snapshot` sees them. Windowed mode keeps the
    user's policy, and screencast falls back to the snapshot (animations may freeze there).
  - **Windows**: passthrough to Chromium's own screencast.
  JPEG encode: AppKit/ImageIO (macOS), GdkPixbuf (Linux).
- Works in headless and windowed mode.

### 3.2 Viewer (`/view`)

- Single HTML file compiled into the binary (like `/setup`), vanilla JS, ≤ 30 KB.
- Tab strip (from `/json`), address bar, back / forward / reload, viewport size, "view only" toggle.
- Canvas shows frames; pointer, wheel, keyboard and text (including IME and paste via `Input.insertText`) are
  translated to `Input.*` with modifiers. Cursor shape follows the page where cheap (`getComputedStyle(cursor)`
  on hover is optional).
- Several viewers may watch one tab; input from any of them reaches the page ("control"), unless the token
  given is a view-only one (§3.4).
- Shows connection state, fps and round-trip latency, so a slow link is visible rather than mysterious.

### 3.3 Inspector (inside `/view`)

- **Pick element**: toggle, then hovering the canvas highlights the element under the pointer
  (`DOM.getNodeForLocation` + `DOM.getBoxModel`, highlight drawn on the viewer canvas — the page is not touched);
  click selects it.
- **Elements**: lazy DOM tree (`DOM.getDocument` depth 1, `DOM.requestChildNodes` on expand, live updates from
  `DOM.childNodeInserted/Removed/attributeModified`), selecting a row highlights it on the canvas.
- **Details for the selected node**: attributes, outerHTML (copy; edit as a stretch), computed styles
  (`CSS.getComputedStyleForNode`), matched rules where WebKit can provide them, box model.
- **Copy for agents**: CSS selector, and the node's `@e` ref if the agent snapshotted it — the person points,
  the agent gets something it can act on.
- **Console**: live `Runtime.consoleAPICalled` / `Runtime.exceptionThrown`, plus an evaluate box
  (`Runtime.evaluate`).
- **Network**: live list from `Network.requestWillBeSent` / `responseReceived` / `loadingFinished` (method,
  URL, status, type, time), from the recorder the agent CLI already uses.
- **Agent refs overlay**: toggle that draws the current `@e` refs over the canvas.

### 3.4 One token, shown at startup

Owner decision (2026-10-18): **the token that already guards CDP and MCP (`--auth-token`) is the token for the
viewer too.** Set → every door asks for it. Not set → everything works as today, no token anywhere.

- **What is guarded by it**: `/json*`, the CDP WebSocket, `POST /mcp`, `/view` and the viewer's WebSocket — one
  check in the server, no per-feature tokens.
- **Startup banner**, on stderr, in headless and windowed mode alike (and from `anoa-engine mcp` when it starts
  its own browser, since its stdout belongs to JSON-RPC). The `DevTools listening on …` line stays first and
  unchanged, because Puppeteer/Playwright/chrome-launcher parse it:

  ```
  DevTools listening on ws://127.0.0.1:9222/devtools/browser/<id>
  anoa-engine 0.x — headless — 127.0.0.1:9222
    view   http://127.0.0.1:9222/view?token=59409824CA12…
    mcp    http://127.0.0.1:9222/mcp        Authorization: Bearer 59409824CA12…
    cli    ANOA_TOKEN=59409824CA12… anoa-engine snapshot -i --port 9222
    token  59409824CA12…
  ```

  Without a token the same block prints with the token parts left out
  (`view http://127.0.0.1:9222/view`, `mcp http://127.0.0.1:9222/mcp`). `--auth-token=auto` generates one, as
  today, and the banner is where it is read from. A quiet flag (`--quiet`) suppresses the block, not the
  `DevTools listening` line.
- **The viewer and the token**: opening `/view?token=…` (the banner's URL) or `/view` and typing the token on a
  small prompt page. The viewer keeps it in memory, sends it on its WebSocket, and replaces the URL with
  `/view` (`history.replaceState`) so the token does not linger in the address bar or history. A wrong token
  gets the prompt again, not a blank page.
- **`anoa-engine view`** builds the URL from `--port/--host` and `--token`/`$ANOA_TOKEN`, exactly like every
  other command, and prints it (or opens it with `--open`).
- **Off loopback**: `--bind <addr>` (default `127.0.0.1`). Binding beyond loopback **without** a token does not
  silently expose an unguarded browser: the engine generates one (as `--auth-token=auto` would) and the banner
  says so. With a token given, it is used as is.
- Origin checks stay as today for the WebSocket and `/mcp`; `/view` is served same-origin with its WebSocket.
- TLS is not built in: the documented remote path is an SSH tunnel or a reverse proxy with TLS.
- A separate view-only token is **not** part of this plan (one token, per the decision above); it can be added
  later as a second, optional token if watching without control becomes a need.

### 3.5 Agent handoff

- `anoa-engine view [--open]` prints the viewer URL for the active tab (and opens it locally with `--open`).
- MCP tool `browser_handoff {message, timeout}`: shows a banner in every viewer of that tab ("the agent asks
  you to: …  [Done]"), returns the viewer URL to the agent host to show the user, and blocks until a person
  presses Done or the timeout passes. CLI equivalent `anoa-engine handoff "<message>" [--timeout]`.

## 4. Performance targets

| Metric | macOS (M4) | Linux (EPYC, Xvfb) |
|---|---|---|
| Frames per second, 1280×800 JPEG q70, page changing | ≥ 30 (capture alone ≈ 80) | ≥ 15 (capture alone ≈ 27) |
| Frames per second, 1920×1080 JPEG q70 | ≥ 30 (≈ 55) | ≥ 10 (≈ 14) |
| Compositor CSS animation visible in the stream | yes | yes (headless) |
| Idle page, frames sent per minute | ~0 | ~0 |
| Pointer → updated frame on screen, localhost | < 80 ms | < 120 ms |
| Engine CPU while one viewer watches an idle page | < 2 % of a core | < 2 % |
| Viewer page size | ≤ 30 KB | ≤ 30 KB |

Measured with a new `bench/viewer.mjs` (frame rate, latency from `Input.dispatchMouseEvent` to the first frame
that shows the change, CPU via `/proc` / `ps`).

## 5. Phases

Every phase ends with its e2e tests green on macOS, Linux and Windows CI, and the existing suites (agent_cli,
MCP, sweep, playwright, smoke) still green.

### Phase 0 — measure and decide (½ day)

- Measure raw capture + JPEG encode cost per platform at 1280×800 and 1920×1080; change-detection cost.
- Check `WEBKIT_INSPECTOR_HTTP_SERVER` with the WebKitGTK we ship against (Ubuntu 22.04 and 24.04).
- Output: numbers in this file; confirm or adjust §4.

### Phase 1 — CDP screencast on WebKit (1–2 days)

- `Page.startScreencast`, `Page.stopScreencast`, `Page.screencastFrame` event, `Page.screencastFrameAck`,
  `Page.screencastVisibilityChanged`; ack-driven loop with change detection (§3.1).
- Windows: confirm the CDP proxy passes them through; no engine work expected.
- macOS: headless window placement below the desktop picture + window-server frames (§3.1); fix the rect
  mapping found in Phase 0 (content came out offset). Check nothing else changes for headless (visibility,
  `outerWidth`, focus, the sweep).
- Linux: hardware acceleration policy `NEVER` in headless; run the suites (WebGL, canvas, video) to confirm
  nothing depends on compositing.
- Remove the per-event two-frame wait for `Input.*` after the first input on a document (the wait exists for a
  page that has not painted yet), so a stream of mouse moves is not throttled to 25 Hz.
- E2E: Puppeteer `page.screencast()` (or a raw CDP client) receives frames, frames stop when idle and resume on
  change, ack back-pressure holds; existing input tests unchanged.

### Phase 2 — `/view` viewer (2–3 days)

- Viewer page (§3.2) served at `/view`, tab strip from `/json`, address bar, history buttons.
- Pointer, wheel, keyboard, text, paste; coordinate mapping through frame metadata; resize → viewport.
- `anoa-engine view [--open]`.
- E2E (driven by Playwright's Chromium against `/view`, and by anoa-engine itself as a dogfood run): the frame
  appears; clicking a button on the canvas changes the page; typing fills an input; scrolling scrolls; tab
  switch shows the other tab; two viewers see the same change.

### Phase 3 — inspector data on WebKit (2–3 days)

- DOM: `getNodeForLocation`, `requestChildNodes` + `setChildNodes`, `getOuterHTML`, `querySelector(All)`,
  `setAttributeValue`, `removeAttribute`, `setOuterHTML` (stretch), mutation events
  (`childNodeInserted/Removed`, `attributeModified`, `characterDataModified`) via a MutationObserver in an
  isolated world.
- CSS: `enable`, `getComputedStyleForNode`, `getMatchedStylesForNode` (inline + matched rules that are readable
  from `document.styleSheets`; cross-origin sheets reported as unavailable, not silently dropped).
- Overlay: `highlightNode`, `hideHighlight`, `setInspectMode` (so Puppeteer/DevTools-style clients work too).
- Events: `Runtime.consoleAPICalled`, `Runtime.exceptionThrown`, `Log.entryAdded`, `Network.requestWillBeSent`,
  `responseReceived`, `loadingFinished`, `loadingFailed` — fed by the page recorder, only to sessions that
  enabled the domain.
- E2E: a CDP client gets the node at a point, walks the tree, sees mutations, reads computed styles; console
  and network events arrive for a scripted page; nothing is emitted to a session that did not enable it.

### Phase 4 — inspector UI + native inspectors (2–3 days)

- Inspector panel in `/view` (§3.3): pick, Elements, Styles, Box, Console + evaluate, Network, copy selector /
  `@e` ref, agent-refs overlay.
- "Open full inspector": Linux only where it works — WebKit's HTTP inspector server is fine on WebKitGTK 2.50
  (Ubuntu 22.04) but makes the browser hang at start on 2.52 (Ubuntu 24.04), so it stays opt-in
  (`--inspector-port`, loopback or same bind/token rules), off by default, documented with that caveat; Windows links the DevTools frontend at the CDP endpoint; macOS shows
  how to open Safari ▸ Develop on that machine.
- E2E: pick an element on the canvas → the tree selects it and the styles show; console line appears live;
  network row appears for a fetch; copy ref matches what `snapshot -i` printed.

### Phase 5 — token banner, remote bind, handoff (1–2 days)

- Startup banner (§3.4) on every start path: `anoa-engine [--headless]`, `anoa-engine mcp` (own browser),
  Windows; `--quiet`.
- `/view` and its WebSocket behind the same `--auth-token` check as CDP and MCP; token prompt page;
  `history.replaceState` after load.
- `--bind`, auto token when binding beyond loopback without one.
- `browser_handoff` MCP tool + `anoa-engine handoff` CLI, viewer banner (§3.5).
- E2E: banner lists view/mcp/cli/token with `--auth-token`, and the same lines without token parts when none is
  set; the `DevTools listening` line is still first and unchanged (Playwright `connectOverCDP` via
  chrome-launcher-style parsing keeps working); with a token, `/view`, `/mcp`, `/json` and the WebSockets
  answer 401 without it and work with it; without a token, all of them work as today; `--bind 0.0.0.0` without
  a token starts with a generated one shown in the banner; handoff blocks until Done and returns; timeout
  returns an error the agent can read.

### Phase 6 — docs, bench, release

- README section, `help` group `view`, skills doc (`core`) gets the handoff workflow.
- `bench/viewer.mjs` results against §4.
- Release (owner sign-off).

## 6. Testing strategy

- New `test/viewer.mjs` (e2e for Phases 1, 2, 4, 5) and `test/inspect.mjs` (CDP-level, Phase 3), added to CI on
  all three OSes and to `test/linux.Dockerfile`.
- The viewer is exercised by a real browser (Playwright's Chromium headless shell is already a test dependency)
  and by anoa-engine viewing itself.
- `test/sweep.mjs` gains the new CLI/MCP surface (`view`, `handoff`).
- Effects are checked through an independent probe (as in the sweep), never through the command's own report.

## 7. Risks

| Risk | Mitigation |
|---|---|
| Frame rate on Linux (software rendering under Xvfb) too low | Change detection + ack back-pressure; lower `maxWidth`; measure in Phase 0 before committing to §4. |
| WebKitGTK HTTP inspector missing or broken on Ubuntu 22.04's WebKitGTK | The built-in inspector covers the debugging basics on every platform; the native link is an extra. |
| Matched CSS rules are only partly readable from page JS (cross-origin sheets) | Report them as unavailable explicitly; computed styles are always complete. |
| Exposing control of a logged-in browser on a network | No listening beyond loopback by default; `--bind` off loopback always runs with a token (given or generated, shown in the banner); documented SSH-tunnel path. |
| DOM mutation events cost on busy pages | Only while a session has `DOM` enabled; batch per animation frame. |

## 8. Open questions for the owner

Decided (2026-10-18):
- One token for CDP, MCP and the viewer, shown in a startup banner, optional as today (§3.4).
- Remote path: SSH tunnel / reverse proxy for TLS; the engine stays plain HTTP, loopback by default, `--bind` opt-in.
- Inspector: the built-in inspector of §3.3; Chrome DevTools frontend parity on WebKit stays out of scope.
- Order: view + control first (Phases 1–2), then inspect (3–4). Handoff stays in Phase 5.

The questions below are kept for the record.

1. **Remote path**: SSH tunnel / reverse proxy for TLS (engine stays plain HTTP, loopback by default, `--bind`
   opt-in) — or should the engine serve TLS itself?
2. **Inspector depth**: the built-in inspector of §3.3, or Chrome DevTools frontend compatibility on WebKit as
   well (much larger: CSS editing, Debugger, …)?
3. **Handoff**: in scope for this plan (Phase 5), or later?
4. **Order**: view + control first (Phases 1–2, usable on their own), then inspect (3–4)?

## 9. Phase 0 results (2026-10-18)

Harness: `bench/capture.mjs` (raw CDP, `Page.captureScreenshot` back to back, 30 frames per cell). Results in
`bench/results-capture-{macos,linux}-2026-10-18.json`. macOS: Apple M4, headless. Linux: AMD EPYC 7302P,
Ubuntu 24.04 container, WebKitGTK 2.52.6, headless (private Xvfb).

| Size | Format | macOS ms / max fps | Linux ms / max fps | Linux KB |
|---|---|---|---|---|
| 1280×800 | PNG | 11.8 / 85 | 49.5 / 20 | 100 |
| 1280×800 | JPEG q70 | 12.1 / 83 | 37.4 / 27 | 109 |
| 1280×800 | JPEG q50 | 12.9 / 78 | 37.1 / 27 | 88 |
| 1920×1080 | PNG | 18.5 / 54 | 87.9 / 11 | 116 |
| 1920×1080 | JPEG q70 | 18.2 / 55 | 73.1 / 14 | 143 |

Findings:

1. **Capture is fast enough** for the §4 targets at 1280×800 on both; 1080p on Linux tops out around 14 fps, so
   the Linux target there is ≥ 10.
2. **A still page encodes to identical bytes every time** (100 % identical on both), so change detection is a
   hash of the encoded frame — about 0.1 ms. No pixel diffing needed.
3. **Bug found and fixed: JPEG on macOS came back as PNG.** The async snapshot handler captured the format by
   reference (an ObjC block keeps a C++ reference as a reference) and read it after it was gone — undefined
   behaviour, not just a wrong format. Fixed by copying; regression check added to `test/smoke.mjs` (fails
   without the fix, passes with it).
4. **Compositor-driven CSS animations are invisible to WebKit snapshots** on macOS and Linux (1 distinct frame
   in 2 s while a CSS spinner runs; a JS/rAF-driven page gives 100 distinct frames/s). Experiments:
   - macOS, disabling accelerated compositing (`_acceleratedCompositingEnabled = NO`): the browser does not
     come up — not an option.
   - macOS, window-server snapshot (`_windowSnapshotInRect:withOptions:`): windowed 186/186 distinct frames;
     headless at `(-30000,-30000)` returns a blank image (not composited off-display); headless on-screen
     **below the desktop picture**: 98 distinct of 174 (animation captured), invisible to the user; alpha 0
     window: frozen again; alpha 0.01: works but faintly visible — rejected.
   - Linux, `WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER`: 53/53 distinct frames, and the page's rAF rate went
     from 25/s to 49/s under Xvfb.
   → design change in §3.1, tasks in Phase 1.
5. **WebKitGTK's HTTP inspector** (`WEBKIT_INSPECTOR_HTTP_SERVER`): serves its page on Ubuntu 22.04 (WebKitGTK
   2.50.4, with the v0.1.2 release binary); on Ubuntu 24.04 (2.52.6) the browser hangs at start, headless and
   windowed. → opt-in only (Phase 4).
6. Windows (WebView2/Chromium) was not measured: it has a native screencast, verified in Phase 1's CI test.

## 10. Phase 1 results (2026-10-19)

Done: `Page.startScreencast` / `stopScreencast` / `screencastFrame` / `screencastFrameAck` on the WebKit
backends (`src/tab.cpp`, one capture loop per tab, ack-driven, hash-deduplicated, backing off to 1/s when idle
and woken by input, DOM mutations, scrolls, loads and viewport changes); macOS frames from the window server
with the headless window below the desktop picture; Linux headless without hardware acceleration; e2e
`test/screencast.mjs` (11 checks) in CI and the Linux image, headless and windowed.

Found while doing it, all fixed:

- **Two viewers on one tab stole each other's frames**: direct page connections all have session id `""`, so
  casts keyed by session id collided. Keyed by connection + session now (`Browser::sessionKey`).
- **macOS App Nap** throttled the hidden app's timers: the screencast swung between ~50 fps and ~2 fps. While a
  screencast runs the engine holds an `NSProcessInfo` activity (`platform::busy`).
- **A resized headless window refreshed at ~12 fps** instead of ~90: `setContentSize` keeps the top edge, which
  lifted the window off the bottom of the display. Re-pinned after every resize.
- **Windowed Linux viewport was 8 px short** (`set viewport 800 600` gave `innerHeight` 592): the window was
  sized as viewport + toolbar, missing the rest of the window chrome. Now window size − view size.
- **Every agent input waited two animation frames** (~40 ms per click/press on macOS, ~60 ms on Linux). The wait
  is for a page that has not painted yet, so it now runs once per document: MCP click 39 ms → 1.7 ms, press
  39 → 1.0 ms, 5-step flow 50 → 30 ms (`bench/cli_vs_mcp.mjs`, macOS).

Measured with `test/screencast.mjs` (800×600 viewport, JPEG q50, maxWidth 400, CSS-animated page, acking every
frame): macOS headless ~75 fps (12/12 runs), Linux headless ≥ 10 fps asserted. Windowed Linux keeps the user's
hardware acceleration policy, where WebKit's snapshot freezes compositor animations (documented, not asserted).
Windows: Chromium's own screencast through the CDP proxy — to be confirmed by CI, which is blocked by the
organisation's GitHub Actions billing.

## 11. Phase 2 results (2026-10-19)

Done: `GET /view` (`src/view_html.hpp`, ~14 KB, one file, no dependencies) on the POSIX and Windows servers, behind
the same `--auth-token` check as everything else; tab strip (from `/json/list`, named tabs shown, `+` opens one),
address bar, back / forward / reload, Fit (page resized to the viewer), View only; canvas fed by the screencast
and acked after drawing; pointer (moves coalesced, one in flight), wheel, keys, paste and IME text through
`Input.*`; the token is read from the link, sent on every request and the WebSocket, and removed from the address
bar. `anoa-engine view [--open]` and MCP `browser_view` give the address (with `?tab=` when `--tab` named one).
E2e `test/viewer.mjs` (11 checks): a second anoa-engine opens the viewer and every input is real input to it;
effects are read off the watched browser. Sweep covers `view` on CLI, MCP stdio and MCP HTTP.

Found while doing it, all fixed:

- **The viewer's WebSocket was refused**: the server rejects any request carrying an `Origin` that is not in
  `--remote-allow-origins` (so a web page cannot drive the browser). The viewer is served by the same server, so
  its origin is the server's own; that one is allowed now (`originAllowed`, both servers).
- **`wait --load` returned too early on a slow site** (the Linux-only "flaky" agent test): while a navigation is
  still provisional the old document is complete at the old URL, and the page cannot tell; after 1.5 s without a
  visible change the command gave up and returned on the old page. The engine reports `anoaLoading` in target
  infos (WKWebView `loading`, `webkit_web_view_is_loading`) and `wait --load` waits it out. Regression check in the
  sweep with a server that answers after 2.5 s (fails without the fix on all three surfaces). Windows does not
  report it yet — its CDP proxy needs `NavigationStarting/Completed` tracking, left for when CI can build it.

## 12. Phase 3 results (2026-10-19)

Done on the WebKit backends (Windows has all of it natively):

- **DOM**: `getNodeForLocation`, `requestChildNodes` (→ `DOM.setChildNodes` to the asking session),
  `getOuterHTML`, `setOuterHTML`, `getAttributes`, `setAttributeValue`, `removeAttribute`, `removeNode`,
  `setNodeValue`, `querySelector(All)`; `DOM.enable` starts a MutationObserver that reports
  `childNodeInserted/Removed` under nodes whose children the client was sent, `attributeModified/Removed` and
  `characterDataModified` on nodes it has ids for, `childNodeCountUpdated` for known parents it never expanded
  (CDP's rule), and `DOM.documentUpdated` on a new document; `DOM.disable` stops it.
- **CSS**: `getComputedStyleForNode`, `getInlineStylesForNode`, `getMatchedStylesForNode` (rules from
  `document.styleSheets`, `@media`/`@supports`/`@layer` walked, `matchingSelectors` per rule); sheets the page may
  not read (cross-origin) are listed in `anoaUnreadableSheets` instead of being left out silently.
- **Overlay**: `highlightNode` / `highlightRect` / `hideHighlight` drawn in the page (margin, border, content
  boxes and a `tag#id.class W×H` label, in a closed shadow root, mouse-transparent) — so a screencast shows it;
  `setInspectMode` picks on click, keeps that click from the page, and sends `Overlay.inspectNodeRequested`.
- **Network**: fetch and XHR, seen by the page recorder, as `requestWillBeSent` / `responseReceived` /
  `loadingFinished` / `loadingFailed` (type `Fetch`/`XHR`, status, MIME type; no headers or bodies) to sessions that
  enabled Network. Side effect: Playwright's `page.waitForResponse` / `request` events now work for fetch on these
  backends (checked in `test/playwright.mjs`).
- Console and exceptions were already there (`Runtime.consoleAPICalled` / `exceptionThrown`).
- Events go only to sessions that enabled the domain (`Session::dom/network/overlay`); the e2e checks a second
  session that enabled nothing hears none of them.

E2e `test/inspect.mjs` (13 checks), in CI and the Linux image. Not done (left out on purpose): `Log.entryAdded`
(Chrome's browser-side log has no counterpart here), request/response headers and bodies, CSS editing.

## 13. Phase 4 results (2026-10-19)

Done: an inspector panel in `/view` — **Inspect** opens it beside the screen:

- **Elements**: a lazy tree (`DOM.getDocument` depth 2, `requestChildNodes` on expand) kept live by the DOM change
  events; hovering a row highlights the element on the page (`Overlay.highlightNode`, visible in the stream);
  **Pick** puts the page in inspect mode, a click on the screen selects that element (the click never reaches the
  page) and the tree opens down to it (new: `DOM.pushNodesByBackendIdsToFrontend`, CDP's way to send the path);
  the details show a unique CSS selector (copyable), the agent ref (`@e24`) when the agent has snapshotted the
  element, attributes, box size, matched rules (inline first, unreadable sheets named) and filterable computed
  styles.
- **Console**: live log lines and exceptions, and an evaluate box.
- **Network**: live requests — document, fetch, XHR — with method, status, time, failures in red.
- **Refs** (toolbar): the agent's `@e` refs drawn over the screen, refreshed every second.
- **Full↗**: how to open the platform's own inspector (`/json/version` now says `anoaPlatform`): Windows gives the
  `devtools://` link for the tab, macOS the Safari ▸ Develop steps (same machine), Linux the
  `WEBKIT_INSPECTOR_HTTP_SERVER` variable with the WebKitGTK 2.50-works / 2.52-hangs caveat. The planned
  `--inspector-port` flag was not added: on the WebKitGTK of Ubuntu 24.04 it makes the browser hang at start, so a
  flag would mostly be a way to break it; the variable is documented instead.

Fixed on the way: the selected row was scrolled into view before the details loaded, which then took height from
the tree and pushed it out of sight.

E2e: 9 new checks in `test/viewer.mjs` (20 in all), driving the panel from a second browser — the tree appears, a
pick on the screen selects `#go` without clicking it, its row is in view, its selector is `#go`, computed and
matched styles are right, hovering a row highlights in the watched page and leaving clears it, the tree follows an
insert and a removal, console shows a page log and evaluates `6 * 7`, network lists a fetch with its status, refs
are drawn after an agent snapshot, the full-inspector text fits the platform.

The viewer page is ~33 KB (target was ≤ 30 KB); left as is — still one request, no dependencies.

## 14. Phase 5 results (2026-10-19)

Done:

- **Startup banner** on every start path (`anoa-engine [--headless]`, `anoa-engine mcp` with its own browser,
  Windows), on stderr, after the unchanged `DevTools listening on …` line: `view`, `mcp` and `cli` addresses with the
  token in each when there is one, then `token <t>`; nothing about tokens when none is set; `--quiet` keeps only the
  DevTools line. (The old bare `auth token: …` line is now the banner's `token` line.)
- **One token for every door**: `/json*`, the CDP WebSocket, `/mcp` and `/view` share the `--auth-token` check
  (already so for the first three; `/view` since Phase 2). `/view` without it answers 401 with a small form to type
  the token (keeps `?tab=`), instead of a bare "Unauthorized". `--auth-token <t>` now also works in the spaced form.
- **`--bind <addr>`** (IPv4; default 127.0.0.1). Beyond loopback without a token, one is generated and the banner
  says so — the browser never listens on the network unguarded. With a token set, a `Host` header that is a name
  (`mybox.lan:9222`) is accepted: the DNS-rebinding guard is for an unguarded door.
- **Handoff**: `anoa-engine handoff "<message>" [--timeout ms]` and MCP `browser_handoff`. The engine keeps one
  request per tab (`Anoa.handoff` / `getHandoff` / `handoffState` / `handoffDone` / `handoffCancel`, events
  `Anoa.handoffRequested` / `handoffEnded`); every viewer of the tab shows a banner with **Done** (also one that
  connects later), and the command returns when it is pressed (exit 0, `done`) or fails at the timeout (exit 1).
  Not on Windows yet (its CDP proxy would need the same state; the command reports it cannot hand off).

Found and fixed: `wait --load` could wait out its whole timeout if the engine kept reporting a load after the
navigation had committed and the new document was complete (seen once in ~10 sweep runs on macOS, not reproducible
on demand); a moved URL with a complete document now counts as loaded, while a still-provisional navigation (same
URL, old document) is still waited for.

E2e: `test/remote.mjs` (8 checks: banner with/without token, every door with the token, the /view form, `--quiet`,
`--bind 0.0.0.0` with a generated token, Host names with and without a token, the `mcp` banner off stdout, handoff
released by Done from a viewer), one more in `test/viewer.mjs` (the banner in the real viewer and its Done button),
and the sweep covers `handoff` timing out on CLI, MCP stdio and MCP HTTP, plus its usage error.

## 15. Phase 6 results (2026-10-19)

Docs: README section "Watch, drive and inspect: `/view`" (viewer, inspector, banner, one token, SSH tunnel vs
`--bind`, TLS proxy note, handoff), flags table (`--bind`, `--quiet`), headless notes (macOS window below the
desktop picture and App Nap; Linux headless without hardware acceleration), what works / known limits updated,
test list. `anoa-engine help view` (new group: `view`, `handoff`, the viewer, the tunnel), `help browser` lists
`--bind` / `--quiet`, and the `core` skill an agent reads has "When a person has to step in" (view + handoff).

Bench `bench/viewer.mjs` against §4 (`bench/results-viewer-{macos,linux}-2026-10-19.json`):

| Metric | macOS (M4) | Linux (EPYC, Xvfb) | Target |
|---|---|---|---|
| fps, 1280×800 JPEG q70, page changing every frame | 81 | 27 | ≥ 30 / ≥ 15 |
| frames per minute, still page | 0 | 0 | ~0 |
| engine CPU while one viewer watches a still page | 1.05 % | 1.85 % | < 2 % |
| click → first frame after it, median / max | 51 / 69 ms | 35 / 44 ms | < 80 / < 120 ms |

To meet the CPU target the idle back-off now tops out at one capture every 2 s (was 1 s, which measured 2.0 % on
macOS and 3.6 % on Linux): everything that announces itself (input, DOM mutation, scroll, load) still wakes the loop
at once; only a change with no event at all (a canvas drawn on a timer, a video starting) can take up to 2 s to show.

Open:
- Release (owner sign-off).
- Windows: CI is blocked by the organisation's GitHub Actions billing, so the Windows build and the new suites have
  not run there. Not implemented on Windows: `anoaLoading` for `wait --load`, `handoff`.

## 16. Windows, once CI ran (2026-10-21)

After the organisation's Actions minutes were restored, the Windows job built for the first time on this branch
(no compile errors) and ran every suite. Found and fixed:

- `wait --load` through a slow navigation and `handoff` were not implemented on Windows (6 sweep failures): the tab
  registry now tracks WebView2 `NavigationStarting`/`NavigationCompleted` as `anoaLoading`, and the CDP proxy answers
  the `Anoa.handoff*` methods per target and delivers `handoffRequested`/`handoffEnded` to every client of the tab.
- The back-pressure check assumed the WebKit engines' window of two; Chromium keeps a queue of three. It now checks
  what matters on every engine: without acks the stream stops after a few frames, and acks start it again.
- A named profile reopened right after its last tab closed can take a moment to see its cookies (WebView2 shuts the
  profile down and writes cookies out asynchronously; seen once in six runs); the sweep waits up to 5 s for them.

The Linux job runs on the self-hosted runner `mayar3` (Ubuntu 22.04, label `anoa-linux`).

