# Plan: anoa-engine as an agent-first headless browser (CLI + MCP)

- Date: 2026-10-17 11:23
- Status: done — Phases 0–6 (2026-10-17); open: first tagged release and the Homebrew formula (need owner sign-off)
- Owner: Eka Tresna Irawan
- Reference implementation: `../anoa-browser` (v0.19.0, Qt WebEngine / Chromium)

## 1. Goal

Make `anoa-engine` a lightweight headless browser that an AI agent can drive with no setup:

1. **CLI** — one-shot commands (`open`, `snapshot -i`, `click @e2`, `fill`, `get text`, …) against a browser that
   keeps running between them, exactly like `anoa` from anoa-browser.
2. **MCP** — the same commands as MCP tools, over stdio (zero-config for Claude Code / Codex / Cursor) and over
   Streamable HTTP on the browser port.
3. **Skills** — `anoa-engine skills get core|commands` prints the agent workflow from the binary itself.

All of this on top of the native system webview (WKWebView / WebKitGTK / WebView2), so the product stays a
~0.5–2 MB binary instead of a 150+ MB Chromium bundle.

### Non-goals (this plan)

- Terminal viewer (`anoa terminal`), `/render` live view, MJPEG streams.
- Chromium extensions, `--max-renderers`, PDF viewer page.
- Full CDP parity with Chrome (tracked separately in `CDP_WEBVIEW_SPEC.md`).

## 2. What anoa-browser does today (findings)

| Area | anoa-browser | Notes for anoa-engine |
|---|---|---|
| Agent CLI | `src/agent/agent_cli.cpp` (1.8k lines). Each verb is a process that attaches over CDP, runs, exits. Exit codes: 0 ok, 1 failed, 2 usage, 3 no browser. `--json`, `--tab`, `--port/--host/--token`. | Same design fits: the engine already serves CDP. |
| Page helper | `src/agent/agent_script.h`: one JS blob (`window.__anoa`, version 3) installed via `Runtime.evaluate`. Refs are DOM attributes (`data-anoa-ref`), so they survive between processes. | Pure JS + `Runtime.evaluate` — works on WebKit unchanged. |
| CDP used by the CLI | `Runtime.evaluate` (most), `Input.dispatchMouseEvent/KeyEvent`, `Input.insertText`, `Page.navigate/reload/getNavigationHistory/navigateToHistoryEntry/captureScreenshot/printToPDF`, `Target.getTargets/createTarget/closeTarget/activateTarget`, `DOM.getDocument/requestNode/setFileInputFiles`, `Network.getCookies/setCookie/clearBrowserCookies/setExtraHTTPHeaders/emulateNetworkConditions`, `Emulation.setDeviceMetricsOverride/setEmulatedMedia/setGeolocationOverride`, `Browser.close`, custom `Anoa.getDownloads`. | ~85% already implemented in anoa-engine (macOS/Linux). Gaps listed in §4. |
| MCP | `src/mcp/*`: Streamable HTTP (POST JSON-RPC, no SSE) on the browser's HTTP port; tools declared as data (`McpTool`: name, verb, schema, positional, fixed, flags) and mapped to argv; tool calls run the CLI verb and capture its output. | Port the table + argv mapping as-is; add a stdio transport. |
| Skills | `src/agent/agent_skill.cpp` embeds `core` and `commands` docs; `.claude/skills/anoa/SKILL.md` only points at `anoa skills get core`. | Same mechanism; rename binary in text. |
| Tests | `tests/e2e/agent_cli.test.js`, `tests/integration/mcp.test.js`, `mcp_parity.test.js`. | Reuse as the conformance suite (§6). |
| License | MIT, same owner. | Code can be ported freely. |

The agent layer is Qt-based (`QString`, `QJson*`, `QWebSocket`, nested event loops). anoa-engine has no Qt, so
the layer is **ported**, not linked: `QString`→`std::string`, `QJson*`→`nlohmann::json`, `QWebSocket`→a small
blocking WebSocket client.

## 3. Architecture

```
anoa-engine [--headless] [--port 9222]          ← browser process (UI thread + server threads)
  ├─ CDP endpoint      ws://127.0.0.1:9222/devtools/...   (exists)
  ├─ MCP endpoint      POST http://127.0.0.1:9222/mcp      (new)
  └─ agent core        verbs implemented once against an `AgentTransport`

anoa-engine open example.com                    ← one-shot CLI process
  └─ agent core over WebSocketTransport → CDP endpoint

anoa-engine mcp [--headless]                    ← MCP over stdio for agent hosts (new)
  └─ attaches to a running browser, or starts one in-process and drives it via InProcessTransport
```

### 3.1 Agent core (`src/agent/`)

- `transport.hpp` — `struct AgentTransport { virtual Result call(method, params, sessionId) = 0; virtual void onEvent(...); }`.
  - `WebSocketTransport` (CLI): blocking client, attaches to the browser target and `Target.attachToTarget` the
    chosen tab. New file `src/ws_client.cpp` (reuses the frame code of `server.cpp`).
  - `InProcessTransport` (MCP inside the browser): runs on a server thread, posts each call to the UI thread with
    `platform::post` and waits on a future. No socket, no loopback round trip.
- `session.cpp` — attach, pick tab (`--tab` id or name), install the page helper, `evaluate`, `evaluateHandle`,
  `click point`, waits. Port of anoa-browser's `Session`.
- `verbs.cpp` — one function per verb, writing to an output sink (stdout for CLI, captured string for MCP).
  Output text and `--json` shapes stay identical to anoa-browser 0.19.0.
- `agent_script.hpp` — `__anoa` helper, copied from anoa-browser `agent_script.h` (keep version number in step).
- `help.cpp`, `skills.cpp` — groups and skill docs, adapted to the engine (drop flags that do not apply).

### 3.2 MCP (`src/mcp/`)

- `tools.cpp` — the `McpTool` table and `argvFor()` mapping, ported 1:1 (tool names `anoa_*` unchanged so
  existing agent configs and prompts keep working).
- `server.cpp` — JSON-RPC: `initialize`, `tools/list`, `tools/call`, `ping`, plus `resources`/`prompts` exposing
  the core skill (anoa-browser's "MCP that hands out its guide").
- Transports: Streamable HTTP route `/mcp` in `server.cpp` (POST in, JSON out, 202 for notifications), and stdio
  (newline-delimited JSON-RPC) for `anoa-engine mcp`.
- One tool call at a time per session (same rule as anoa-browser: no interleaving on one connection).

### 3.3 CLI entry (`main.cpp`)

- `isAgentCommand(argv[1])` → run the verb and exit, never touch the UI toolkit (fast, works over SSH).
- Otherwise start the browser as today.
- `anoa-engine mcp` → stdio MCP; `--attach-only` to refuse starting a browser.
- Single port (no n+1/n+2 layout): `/json/*`, `/devtools/*`, `/mcp` all on `--port` (alias `-p`, default 9222).
- `--auth-token <secret|auto>` guarding CDP, `/json` and `/mcp` (Bearer header or `?token=`), required before the
  endpoint is ever bound to anything but loopback.

## 4. Engine gaps to close (per agent verb)

| Verb / feature | Needs | macOS | Linux | Windows |
|---|---|---|---|---|
| `tab new/list/select/close`, `--tab` names | Target domain + tab name registry | ✅ exists | ✅ exists | ❌ WebView2 cannot create targets → engine must own windows (§5 Phase 5) |
| `tab new --isolated / --profile` | ephemeral + named persistent contexts | add named profile store | add named profile store | user-data-dir per profile |
| `network`, `wait --network-idle` | subresource request log | page-side instrumentation (fetch/XHR wrap + `PerformanceObserver` resource timing) in page hooks, exposed to `__anoa`; real `networkIdle` lifecycle from it | same | native CDP |
| `errors` | uncaught exceptions log | ✅ hooks exist; keep a ring buffer | ✅ | native |
| `wait --download`, downloads | download handling + `Anoa.getDownloads` | `WKDownload` | `WebKitDownload` | `Browser.setDownloadBehavior` |
| `set geo` | geolocation override | JS override of `navigator.geolocation` in page hooks | same | native |
| `set offline` | network conditions | JS-level: fail `fetch`/XHR/WebSocket + `navigator.onLine` (documented as partial) | same | native |
| `set headers` | extra headers | main-document only via `load()` request (documented as partial) | same | native |
| `set media dark|light` | color scheme | ✅ | WebKitGTK ≥ 2.46 `WebKitSettings` / prefers-color-scheme; else JS `matchMedia` shim | native |
| `screenshot --full` | beyond-viewport capture | resize-and-capture | same | native |
| `upload` | `DOM.setFileInputFiles` | ✅ | ✅ | native |
| headless on servers | no display server | ✅ (needs a GUI session) | **WPE WebKit backend** (no X/Wayland), GTK stays for windowed mode | ✅ |

## 5. Phases

Each phase ends green on CI (macOS, Linux, Windows) and is mergeable on its own.

### Phase 0 — Foundations (small)
- `src/ws_client.cpp`: blocking WebSocket client (shares frame/SHA-1 code with `server.cpp`, moved to
  `src/ws.hpp`).
- `AgentTransport` interface + `WebSocketTransport` + `InProcessTransport`.
- `--auth-token` on the server; `/json/version` advertises nothing new.
- **Done when:** a unit test drives `Runtime.evaluate` through both transports.
- **Result (done):** `src/ws.hpp`, `src/agent/transport.*`, `--auth-token`, hidden `--self-test`.
  e2e `test/transport.mjs` (self-test through both transports + auth over HTTP/WebSocket/Puppeteer) passes on
  macOS and Linux, window and headless. The DevTools line is now printed once the first page target exists.

### Phase 1 — CLI core verbs (the agent loop)
- Port `Session`, `__anoa` helper, and verbs: `open`, `back/forward/reload`, `snapshot [-i]`, `click`, `fill`,
  `type`, `press`, `get text|html|value|attr|title|url`, `eval`, `wait --load|--selector|--ms|--text|--url|--fn`,
  `screenshot`, `pdf`, `status`, `close`, `exec`.
- `help`, `skills get core|commands` (text adapted from anoa-browser).
- **Done when:** the core subset of `tests/e2e/agent_cli.test.js` passes against anoa-engine on macOS + Linux.
- **Result (done):** all 32 verbs ported (`src/agent/cli.cpp`), help + skills, tab registry (t1, names, active tab),
  `--isolated` / `--profile`, dialog auto-answer when no client handles dialogs, page-side emulation (offline, geo,
  colour scheme on Linux), extra navigation headers, history moves answering on commit. The **full** anoa-browser
  agent suite (`test/agent_cli.test.mjs`, 54 tests) passes on macOS and Linux. Adapted: binary name in messages,
  terminal-viewer flags, the exec timing assertion (attach is ~5 ms here), and an http subresource that WebKit blocks as
  mixed content.

### Phase 2 — MCP
- Port the tool table + `argvFor`; JSON-RPC server; `/mcp` HTTP route; `anoa-engine mcp` stdio (attach or start
  in-process headless).
- Skill exposed as MCP resource/prompt; `initialize.instructions` carries the short guide.
- **Done when:** ported `mcp.test.js` + `mcp_parity.test.js` pass (every CLI form reachable over MCP with the same
  answer), and `claude mcp add anoa -- anoa-engine mcp` works end to end.
- **Result (done):** `src/mcp/` (tool table, argv mapping, JSON-RPC, `/mcp`, `anoa-engine mcp` stdio with in-process
  browser or attach), `/setup`, Origin check, `--embed-origin`. Ported `mcp.test.js` + `mcp_parity.test.js` pass
  59/59; `test/mcp_stdio.mjs` covers both stdio modes. macOS + Linux.

### Phase 3 — Remaining verbs + engine gaps
- `tab *` (with names), `find role|text|selector`, `upload`, `scroll`, `mouse *`, `cookies *`, `storage *`,
  `set viewport|device|geo|offline|headers|media`, `errors`, `network`, `wait --network-idle|--download|--state`.
- Engine work from §4: request log instrumentation, downloads, geolocation shim, named profiles, full-page
  screenshot.
- **Done when:** the full `agent_cli.test.js` passes on macOS + Linux, with documented skips for partial features.
- **Result (done):** downloads (`WKDownload` / `WebKitDownload`, `--download-dir`, `Anoa.getDownloads`,
  `Browser.downloadWillBegin/Progress`, `Browser.setDownloadBehavior`), full-page screenshots (`--full`, Puppeteer
  `fullPage`) by growing the viewport, page-side geolocation/offline/colour-scheme emulation, navigation headers,
  `--isolated` / `--profile` contexts. e2e `test/phase3.mjs` passes on macOS and Linux; the full agent suite stays 54/54.

### Phase 4 — Linux true headless (WPE)
- `src/platform/wpe.cpp`: WPE WebKit 2.x (`libwpewebkit-2.0`) with the headless/offscreen backend; selected by
  `--headless` when no display is available (or always, behind a build option).
- Reuse `Tab` core unchanged; input via WPE events; snapshots via the offscreen buffer.
- **Done when:** CI runs the Linux suite **without Xvfb**.
- **Result (done, changed approach):** Ubuntu 24.04 does not package WPE WebKit at all (Debian does: 1.1 in bookworm,
  2.0 in trixie), so a WPE backend would leave most users where they were. Instead `--headless` on Linux with no
  `DISPLAY`/`WAYLAND_DISPLAY` starts a private Xvfb that dies with the browser (`PR_SET_PDEATHSIG`), and the GTK
  off-screen window renders into it. Users and CI no longer run `xvfb-run`; the Docker image and CI run every headless
  suite with `DISPLAY` unset. A WPE backend stays possible later (the `Tab` core is backend-independent).

### Phase 5 — Windows parity
- Stop exposing WebView2's raw endpoint; run anoa-engine's own server and route CDP: browser-level `Target.*`
  handled by the engine (one WebView2 per tab/window), page sessions forwarded with
  `CallDevToolsProtocolMethod` + per-event `GetDevToolsProtocolEventReceiver` subscriptions.
- Agent CLI + MCP then work unchanged on Windows.
- **Done when:** the same CLI/MCP suites pass on `windows-latest`, including `tab new`.
- **Result (done):** WebView2 runs with an internal DevTools port; anoa-engine's own endpoint (Winsock) relays CDP and
  answers `Target.createTarget/closeTarget/activateTarget` (one WebView2 per tab, InPrivate for `--isolated`, profiles
  for `--profile`), annotates targets with the tab registry (kept across target-id swaps, listed in opening order),
  keeps emulation on each tab's host session so it outlives a command, handles downloads, answers dialogs unless a
  client enabled the Page domain, grants geolocation, and serves `/json/*`, `/mcp`, `/setup`. The agent CLI, MCP
  (HTTP + stdio, the latter spawning the browser in a job object) and Fase-3 suites pass on `windows-latest`, plus
  Puppeteer/Playwright in window and headless mode.

### Phase 6 — Packaging
- Release workflow: tagged builds attach `anoa-engine-{macos-universal,linux-x86_64,linux-aarch64,windows-x64}`.
- Homebrew formula in `porcupine-md/tap`, install script, `SKILL.md` for `.claude/skills/anoa-engine/`.
- **Result (done):** `.github/workflows/release.yml` (tag `v*` → macOS arm64 + x86_64 (separate, smaller than universal), Linux x86_64 + aarch64, Windows x64,
  SHA256SUMS, GitHub release; verified with a manual run: 957 KB / 560 KB / 525 KB / 500 KB), `scripts/install.sh`,
  `packaging/skills/anoa-engine/SKILL.md`. Not done without sign-off: pushing a `v0.1.0` tag and adding a formula to
  the `porcupine-md/tap` repository.

## Final verification (2026-10-17)

CI on `main`, all three runners green: agent CLI 54/54, MCP 59/59, MCP stdio, phase 3, Puppeteer + Playwright in
window and headless mode (plus the transport self-test on macOS/Linux). Manual run on macOS against live sites
(Hacker News, Wikipedia): open, snapshot, click, wait, get, eval, screenshot, pdf, named tabs, network, close.

## 6. Testing strategy

- Keep `test/smoke.mjs` + `test/playwright.mjs` (CDP compatibility) in CI, both window and headless modes.
- Add `test/agent/`: port anoa-browser's `agent_cli.test.js`, `mcp.test.js`, `mcp_parity.test.js`, pointed at the
  engine binary. Skips are explicit and listed per platform, never silent.
- Unit tests (no browser): `argvFor` mapping, `--tab` resolution, JSON-RPC framing, WebSocket client framing.

## 7. Compatibility contract

- Verb names, flags, exit codes (0/1/2/3), text output and `--json` shapes match anoa-browser 0.19.0, so the
  existing `anoa` skill and agent prompts work by swapping the binary name.
- MCP tool names `anoa_*` and schemas match anoa-browser.
- Differences are listed in one place in the README ("Differences from anoa-browser").

## 8. Risks

| Risk | Mitigation |
|---|---|
| Network-dependent verbs are only approximate on WebKit (`network`, `set offline`, `set headers`) | Page-side instrumentation; document precisely what is covered; consider a local proxy later (`CDP_WEBVIEW_SPEC.md` §Network). |
| macOS headless still needs a logged-in GUI session (no launchd daemon / pure SSH host) | Document; detect and exit with a clear message instead of hanging. |
| WPE availability differs per distro | Ship GTK as fallback; AppImage/tarball bundles WPE libs if needed. |
| Windows routing (Phase 5) is the largest single change | Do it last; until then Windows stays CDP-only with the limitation documented. |
| Three descriptions of the command surface drift (help, skills, MCP table) | Generate `help` and `skills commands` from the MCP tool table (the end state anoa-browser planned). |

## 9. Where to start

1. Phase 0 (WebSocket client + transports) — a day of work, unblocks everything else.
2. Phase 1 with `open`, `snapshot -i`, `click`, `fill`, `get text`, `eval`, `wait --load`, `screenshot` first —
   that is the loop an agent actually uses.
3. Phase 2 stdio MCP immediately after, because that is what makes it "easy for agents".
