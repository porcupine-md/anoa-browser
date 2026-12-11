# Changelog

## 2.0.0

anoa v2 replaces the Qt WebEngine (Chromium) browser of 0.x with a single binary on the system's own web engine:
WKWebView on macOS, WebKitGTK on Linux, WebView2 on Windows. See
[Upgrading from v1](README.md#upgrading-from-v1).

### Added

- CDP emulation on WebKit (macOS, Linux); on Windows, WebView2's own CDP behind anoa's endpoint. Puppeteer and
  Playwright (`connectOverCDP`) connect as before.
- One port for everything: CDP, MCP (`POST /mcp`), the viewer (`/view`), `/setup`, `/json/*`.
- `/view`: live viewer with input, Inspect (Elements with Pick, Console, Network), Refs overlay and handoff.
- MCP over stdio: `anoa mcp` attaches to a running browser or starts a headless one.
- `anoa handoff` / `browser_handoff`, `anoa view` / `browser_view`.
- `anoa cookies import <chrome|chromium|edge|brave|firefox|safari>` (`browser_cookies_import`) and
  `--import <browser>[:<profile>]` at launch.
- `--bind <addr>` (a token is always required beyond loopback), `--quiet`, `--remote-allow-origins`; the startup
  banner prints the `/view` and `/mcp` links with the token.
- `anoa terminal --headed` (show the window of the browser it hosts) and `--fit` / `--no-fit`.
- `screenshot --full`.
- Release assets carry a `SHA256SUMS` file; `scripts/install.sh` installs on macOS and Linux and verifies it.

### Changed

- Engine: WebKit on macOS and Linux (sites see WebKit, not Chrome); WebView2 (Chromium) on Windows.
- Ports: one port N instead of N (HTTP), N+1 (Chromium DevTools) and N+2 (CDP proxy). Clients that dialed N+2 must
  use N.
- `/render` redirects (302) to `/view`; `/render/*` and `stream.mjpeg` answer 410.
- Data directory: `~/.local/share/anoa/v2` (Linux), `%LOCALAPPDATA%\anoa\v2` (Windows), WebKit's own store on
  macOS. v1 profiles are not migrated.
- Config file errors exit with 2 (v1: 1).
- Default viewport 1280x800 (v1: 1280x720).
- Release assets keep v1's names, but each is now the bare `anoa` binary: the macOS tarball has no `anoa.app`, the
  Linux tarball needs the system's WebKitGTK 4.1. The Homebrew cask installs the binary (macOS 14+).
- Container image: `debian:12-slim` with WebKitGTK and Xvfb, starts with `--bind 0.0.0.0 --auth-token auto`.

### Kept from v1

- Binary name `anoa`, default port 9222, the agent verbs, flags, output and exit codes, all 30 `browser_*` MCP tool
  names, `/setup`.
- `--config` (JSON/INI, same keys), `--profile`, `--profile-dir`, `--ephemeral`, `--proxy`, `--proxy-bypass`,
  `--width`, `--height`, `--download-dir`, `--embed-origin`; `anoa terminal --term-host/--term-port/--term-token`.
- `scripts/install-linux.sh` still works (it runs `install.sh`).

### Removed

- Chrome extensions: `--extension` exits with 2.
- `--no-sandbox` and `--max-renderers` are accepted and do nothing; `QTWEBENGINE_CHROMIUM_FLAGS` has no effect.
- The `/render/*` REST endpoints and the MJPEG stream (use the CLI or MCP).
- Not shipped for v2: the AppImage, the Homebrew Linux formula (stays at 0.19.1), the OBS packages and the E2B
  template. They remain on the `v1` branch and its releases.

## 0.x

The 0.x (v1, Qt WebEngine) history is on the [`v1` branch](https://github.com/porcupine-md/anoa-browser/tree/v1);
its last release is v0.19.1.
