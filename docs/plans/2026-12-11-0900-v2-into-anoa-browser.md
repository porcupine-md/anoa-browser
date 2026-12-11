# anoa v2.0.0: anoa-engine replaces anoa-browser `master`

Status: **plan**, not started. Owner's request (2026-12-11): this code becomes `porcupine-md/anoa-browser`
`master` as **v2.0.0**, the binary is named **`anoa`**, signed CI as in anoa-browser, and today's `master` is kept as
branch **`v1`**.

## 1. What is there today

| | anoa-browser (v1) | anoa-engine (becomes v2) |
|---|---|---|
| Head | `master` @ `355afa2` = **v0.19.1** (the local checkout is stale at v0.19.0 and its `.git` has AppleDouble `._*` junk: work from a fresh clone) | `main` @ `8c92659` (v0.3.0 tag, unreleased: notarization blocked, §7) |
| Engine | Qt 6.7 WebEngine (Chromium), C++17 | native webview: WebKitGTK / WKWebView / WebView2, C++20, CDP emulation |
| Binary | `anoa` (+ `anoa.sh` launcher, `anoa.app`) | `anoa-engine` |
| Ports | N = HTTP/MCP, N+1 = Chromium DevTools, N+2 = CDP proxy | one port: CDP + MCP + `/view` |
| Live view | `/render/*` (+ `stream.mjpeg`), `/setup` | `/view` (screencast), `/setup` |
| MCP | HTTP `POST /mcp`, 27 `browser_*` tools | HTTP `/mcp` **and** `mcp` over stdio, `browser_*` tools |
| Terminal | `anoa terminal` (`--term-host/--term-port/--term-token`) | `anoa-engine terminal|term|t` (`--port/--host/--token`) |
| Assets | `anoa-linux-{x86_64,aarch64}.tar.gz` (~330 MB Qt bundle), `anoa-{arch}.AppImage`, `anoa-macos-universal.tar.gz` (signed + notarized `.app`), `anoa-windows-x86_64.zip` (unsigned) | bare binaries `anoa-engine-{macos-arm64,macos-x86_64,linux-x86_64,linux-aarch64,windows-x64.exe}` + `SHA256SUMS` |
| Channels | GitHub Release, Homebrew `porcupine-md/tap` (cask `anoa` + formula `anoa-linux`), OBS (rpm/deb), GHCR `ghcr.io/porcupine-md/anoa-browser`, E2B template, Nix flake, `install-linux.sh`, site `anoa.jonggrang.dev` (Cloudflare Pages, `make publish`) | GitHub Release, `scripts/install.sh`, skill `packaging/skills/anoa-engine` |
| Secrets | `MACOS_CERT_P12_BASE64`, `MACOS_CERT_PASSWORD`, `APPLE_ID`, `APPLE_PASSWORD`, `APPLE_TEAM_ID`, `HOMEBREW_TAP_TOKEN` (+ `OBS_USERNAME/PASSWORD`, `E2B_API_KEY` referenced; not set in the repo today) | the same five Apple secrets |

Both are MIT, same copyright holder: no licensing step.

## 2. Repository move

1. Fresh clone of `porcupine-md/anoa-browser`. Push branch **`v1`** at `master` (`355afa2`); all `v0.*` tags stay.
2. On a branch `v2` off `master`, bring anoa-engine in **with its history** and without force-pushing `master`:
   `git fetch <anoa-engine> main` → `git merge --allow-unrelated-histories -s ours --no-commit FETCH_HEAD` →
   `git read-tree -u --reset FETCH_HEAD` (the tree becomes anoa-engine's) → re-add what v1 keeps (§5) → commit
   "v2: anoa-engine replaces the Qt browser". `master` then fast-forwards to it through a PR: v1 and v2 history
   both stay reachable, `git log --first-parent master` reads as one line, nothing is rewritten.
3. Later phases (§3–§6) are commits on that branch / PR; merge, then tag `v2.0.0`.
4. anoa-engine repo afterwards: README pointer to anoa-browser, archive (owner to confirm).

## 3. Rename: `anoa-engine` → `anoa` (in anoa-engine first, so CI there proves it)

~430 occurrences in 61 files. Mechanical, but these are not just text:

- CMake target / output `anoa` (`anoa.exe`); `kAppVersion` from the tag (`-DANOA_VERSION_OVERRIDE`, as v1) with `2.0.0` in source.
- **Data dirs.** v1 (Qt `AppDataLocation`, no org) already uses `~/.local/share/anoa/` (+ `default/` profile) and the macOS / Windows equivalents. v2 must **not** reuse v1's profile dir (Chromium vs WebKit data): use `…/anoa/v2/` (Linux data + cache, macOS `Application Support/anoa/v2`, Windows `%LOCALAPPDATA%\anoa\v2`). v1 profiles are left untouched.
- macOS code-signing identifier `dev.porcupine.anoa-engine` → `com.porcupine-md.anoa` (what the v1 cask's `zap` names).
- Usage / help / banner / errors (`src/agent/help.cpp` alone has 119), README, SKILL (`packaging/skills/anoa`), tests (`BIN` paths), bench scripts, `test/linux.Dockerfile`.
- Env vars stay `ANOA_*` (already). The plan docs keep their historical text.

## 4. v1 → v2 compatibility (what an upgrading user hits)

Keep what costs little, fail loudly on the rest, document everything in a **"Upgrading from v1"** section:

- **Flags kept as aliases:** `-p/--port` (exists), `--auth-token` (exists), `--headless` (exists), `--download-dir`, `--embed-origin` (exist), `--profile-dir` → `--user-data-dir`, `--width/--height` → initial window/viewport size (cheap to add).
- **Accepted and ignored with a one-line note:** `--no-sandbox`, `--max-renderers` (Chromium-only knobs; containers pass `--no-sandbox` today).
- **Refused with a clear message (exit 2):** `--extension` (no extensions in WebKit), `--config` (unless we port the JSON/INI loader: small, owner to decide), `--proxy/--proxy-bypass` (WebKitGTK and WKWebView can do it; out of scope for 2.0.0 unless the owner wants it), `--profile/--ephemeral` (profiles: v2 has `Target.createTarget` contexts; map later).
- **Ports:** v2 serves everything on N. Old clients that dialed N+2 for CDP break: say so. `/json/*` already answers on N in both.
- **HTTP:** `/render` → 302 to `/view`; the `/render/*` REST verbs are dropped (the agent CLI and MCP cover them). `/setup` exists in both.
- **Terminal:** `--term-host/--term-port/--term-token` as aliases of `--host/--port/--token` inside `terminal`.
- **MCP:** same `browser_*` family; diff the 27 v1 tool names against v2 and alias any missing ones that map.
- **Gone, documented:** Chrome extensions, `stream.mjpeg`, Qt env (`QTWEBENGINE_CHROMIUM_FLAGS`), full Chromium fidelity (v2 is WebKit with CDP emulation; Playwright/Puppeteer work through the emulation).

## 5. What v1 keeps vs. drops in the new tree

Keep and update: `pages/` (site), `.github/homebrew/*.tpl`, `packaging/obs/*` (rewritten), `Dockerfile`, `flake.nix` + `nix/`, `integrations/e2b/`, `docs/E2B.md`, `examples/embed/` (if `/view` embeds), `scripts/validate_*.sh`, `LICENSE`.
Drop: Qt sources/tests, `scripts/build-appimage.sh` (see §6), `resources/anoa.sh` launcher, `test-ext/`, `work/` (a committed profile), `build-coverage/`, `aqtinstall.log`, the Jonggrang tooling dirs (`hooks/`, `.jonggrang`, `.opencode`, `.codex`: owner to confirm they can go from `master`; they stay on `v1`).

## 6. CI, signing and channels

**ci.yml**: anoa-engine's (Ubuntu 24.04, macOS, Windows; unit + all node suites + Docker-equivalent Linux run) plus v1's cheap checks (`tap-templates`, `packaging` validation). Triggers on `master` (v1 had main/master), PRs.

**release.yml** (tag `v*.*.*`), asset names **kept from v1** so every channel's URL pattern survives:

| Asset | Contents |
|---|---|
| `anoa-macos-universal.tar.gz` | `anoa` universal (x86_64+arm64, `lipo`), Developer ID signed, hardened runtime, notarized (`notarytool`; a bare binary cannot be stapled, Gatekeeper checks online). No `.app`, no JIT entitlements (WebKit's XPC services carry their own). |
| `anoa-linux-x86_64.tar.gz`, `anoa-linux-aarch64.tar.gz` | `anoa` + README/LICENSE; built on ubuntu-22.04 (oldest glibc); runtime deps `libwebkit2gtk-4.1-0`, `libgtk-3-0`, `zlib`; `Xvfb` for `--headless` without a display. |
| `anoa-windows-x86_64.zip` | `anoa.exe` (WebView2 runtime required; unsigned, as v1). |
| `SHA256SUMS` | new (v1 had none). |

- **AppImage: dropped for 2.0.0.** WebKitGTK cannot be bundled the way v1 bundled Qt without a large, fragile effort; the tarball needs system WebKitGTK instead. (Owner may want it back later.)
- macOS runners: one universal job on `macos-14` (as v1) instead of two per-arch jobs: halves the exposure to the runner shortage seen on 2026-12-10. anoa-engine's CI has never built universal (`CMAKE_OSX_ARCHITECTURES="x86_64;arm64"`): phase 4 proves it in a dry run.
- **Homebrew** (`porcupine-md/tap`): cask `anoa` becomes `binary "anoa"` from the universal tarball (no `app`); Linux formula `anoa-linux`: either `depends_on "webkitgtk"` is not available in Homebrew → **drop the Linux formula** and point Linux users to the install script / OBS (owner to confirm). Tap update stays in `release.yml` with `HOMEBREW_TAP_TOKEN`.
- **OBS**: spec/debian rewritten for `webkit2gtk4.1-devel`/`libwebkit2gtk-4.1-dev`, `gtk3`, `zlib`; Recommends `xorg-x11-server-Xvfb`/`xvfb`. Needs `OBS_USERNAME/PASSWORD` set (not set today).
- **Container** (`ghcr.io/porcupine-md/anoa-browser`, entrypoint `anoa`, `--headless --port 9222 --auth-token auto --bind 0.0.0.0`): `debian:12-slim` + `libwebkit2gtk-4.1-0 xvfb fonts`; ~150 MB instead of ~1 GB.
- **E2B**: `template.js` asset + launcher path (`/opt/anoa/anoa`, no `anoa.sh`).
- **Nix**: `nix/anoa.nix` → cmake + `webkitgtk_4_1` + `gtk3` + `zlib`, `wrapGAppsHook`; darwin uses the SDK's WebKit.
- **install script**: v1's `scripts/install-linux.sh` URL (`raw…/anoa-browser/master/scripts/install-linux.sh`) is in README and the site: keep that path working (new script, tarball, also macOS), plus `install.sh` as the name going forward.
- **Site**: `pages/` text for v2 (engine, install, `/view`, terminal, MCP stdio), `llms.txt`, version; deploy by hand with `make publish` as today.

## 7. Blocker before any signed release

Apple notarization answers **403 "A required agreement is missing or has expired"** (anoa-engine v0.3.0 release run 48578803619, 2026-12-10). The Account Holder must accept the current agreement at developer.apple.com / App Store Connect → Agreements. anoa-browser uses the same `APPLE_*` secrets, so v2.0.0 is blocked until then. Dry runs (`workflow_dispatch`) fall back to ad-hoc signing and still prove the pipeline.

## 8. Phases

| # | Where | What | Parallel? |
|---|---|---|---|
| 0 | GitHub | push `v1` branch; owner signs the Apple agreement | owner |
| 1 | anoa-engine branch | rename to `anoa`, data dirs `…/anoa/v2`, version 2.0.0, all tests green | A |
| 2 | anoa-engine branch | v1-compat flags, `/render` redirect, `/setup`, terminal aliases, MCP tool-name diff; unit/e2e for each | B (after 1's rename lands) |
| 3 | anoa-browser `v2` branch | history merge (§2), drop/keep (§5) | after 1–2 |
| 4 | anoa-browser `v2` | release.yml (universal mac, asset names, SHA256SUMS, tap), ci.yml, Dockerfile, OBS, Nix, E2B, install script | C / D in parallel |
| 5 | anoa-browser `v2` | README (+ "Upgrading from v1"), docs/BUILDING.md, pages, llms.txt | E |
| 6 | | dry-run release (`workflow_dispatch`), PR → `master`, tag `v2.0.0`, verify every channel (tap, GHCR, install script on Linux/macOS, OBS if creds) | |

## 9. Owner's decisions (2026-12-11)

1. **All code is replaced** by anoa-engine's: v1 code is gone from `master` (it lives on in branch `v1`). Done as the
   §2 merge (tree = anoa-engine, no force-push, both histories reachable).
2. **Channels for 2.0.0:** GitHub Release, Homebrew **cask for macOS** (required), install script, **GHCR container**,
   **website `pages/`**, **Nix flake**. Dropped from `master`: AppImage, Homebrew Linux formula, OBS, E2B (stay on `v1`).
3. **v1 flags are built now**, not refused, where the engines allow it:
   - `--config <json|ini>`: port v1's loader (same keys).
   - `--proxy <url>` / `--proxy-bypass <list>`: WebKitGTK `WebKitNetworkProxySettings`, WKWebView
     `WKWebsiteDataStore.proxyConfigurations` (macOS 14+), WebView2 `--proxy-server` / `--proxy-bypass-list`.
   - `--profile <name>`: a named profile dir under the data dir (created on first use); `--profile-dir` = base dir;
     `--ephemeral`: nothing written (WebKitGTK ephemeral session, `WKWebsiteDataStore.nonPersistentDataStore`,
     WebView2 InPrivate).
   - `--width/--height`, `--no-sandbox`/`--max-renderers` (accepted, no effect), `--term-*` aliases, `/render` → `/view`.
   - `--extension`: refused with a message (WebKitGTK has no extension API; not in 2.0.0).
   - **Profile import** from the user's browsers (cookies, so sites stay signed in) into an anoa profile:
     `anoa cookies import <chrome|chromium|edge|brave|firefox|safari> [--from-profile <name>]` against a running
     browser, and `--import <browser>` at launch. Firefox: every OS (plain SQLite). Chrome family: Linux (v10 / v11
     keyring key) and macOS (Keychain "… Safe Storage", one prompt); Windows Chrome 127+ app-bound encryption:
     refused with a message. Safari: `Cookies.binarycookies`, needs Full Disk Access (message says so). SQLite is
     vendored (amalgamation) so Windows/Firefox works without system libs.
4. **anoa-engine repo: archived** after the move, README pointing to anoa-browser.
5. **Jonggrang tooling dirs: dropped** from `master`.
