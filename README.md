# anoa

A browser you drive from the command line, over MCP, or with any Chrome DevTools Protocol client.
`anoa` is one small binary on the system's own web engine: WKWebView on macOS, WebKitGTK on Linux, WebView2 on
Windows. A running browser serves CDP, MCP and a live viewer (`/view`) on one port; every `anoa <verb>` attaches to
it, does one thing and exits, so the page, cookies and scroll position survive between commands. Puppeteer and
Playwright (`connectOverCDP`) connect to it like Chrome.

**Why v2.** anoa 0.x (v1) bundled Chromium through Qt WebEngine: a ~330 MB bundle per platform. v2 links the
engine the operating system already ships, so the download is a single binary and nothing else is installed with
it. On macOS and Linux the engine is WebKit and anoa emulates CDP on top of it; on Windows WebView2 is Chromium and
anoa serves its native CDP behind the same endpoint. What that changes for v1 users is in
[Upgrading from v1](#upgrading-from-v1).

| Platform | Engine | CDP |
|---|---|---|
| macOS 14+ (universal: Apple Silicon and Intel) | WKWebView (WebKit) | emulated by anoa |
| Linux x86_64 / aarch64 (glibc 2.35+: Debian 12, Ubuntu 22.04 and newer) | WebKitGTK 4.1 | emulated by anoa |
| Windows 10/11 x86_64 | WebView2 (Chromium) | native, behind anoa's endpoint |

## Install

**Install script** (macOS and Linux, no root; checks the download against the release's `SHA256SUMS` and puts
`anoa` in `~/.local/bin`):

```sh
curl -fsSL https://raw.githubusercontent.com/porcupine-md/anoa-browser/master/scripts/install.sh | sh
curl -fsSL https://raw.githubusercontent.com/porcupine-md/anoa-browser/master/scripts/install.sh | sh -s -- --version v2.0.0 --prefix /opt/anoa
```

`--uninstall` removes it again. On Linux anoa uses the system WebKitGTK: it needs `libwebkit2gtk-4.1-0` (and
GTK 3), and `xvfb` only for `--headless` on a machine without a display (anoa starts its own Xvfb). The script
checks for both and prints the package names for apt, dnf, pacman or zypper when something is missing. v1's
`scripts/install-linux.sh` URL still works and runs this script.

**Homebrew** (macOS 14+):

```sh
brew install --cask porcupine-md/tap/anoa
```

**Docker** (`linux/amd64`, `linux/arm64`):

```sh
docker run -p 9222:9222 ghcr.io/porcupine-md/anoa-browser
```

The container starts `anoa --headless --port 9222 --bind 0.0.0.0 --auth-token auto`: listening beyond the
container, it always has a token, and it prints the token with ready `/view` and `/mcp` links in `docker logs`.
Run commands inside it with `docker exec <container> anoa open example.com --token <token>`.

**Nix** (x86_64-linux, aarch64-linux, aarch64-darwin, x86_64-darwin):

```sh
nix run github:porcupine-md/anoa-browser -- --headless
```

**Release assets** ([releases](https://github.com/porcupine-md/anoa-browser/releases)), each with the binary,
`LICENSE` and `README.md`, and a `SHA256SUMS` file for all of them:

| Asset | |
|---|---|
| `anoa-macos-universal.tar.gz` | Developer ID signed and notarized |
| `anoa-linux-x86_64.tar.gz`, `anoa-linux-aarch64.tar.gz` | needs `libwebkit2gtk-4.1-0` (and `xvfb` for headless without a display) |
| `anoa-windows-x86_64.zip` | `anoa.exe`; needs the WebView2 Runtime (preinstalled on Windows 11); unsigned |

**From source:**

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
```

Dependencies per OS, universal macOS builds and the test suites: [docs/BUILDING.md](docs/BUILDING.md).

## Quick start

### From a shell

```sh
anoa --headless --port 9222 &   # start once, leave it running
anoa open example.com           # then one command per action
anoa snapshot -i                # interactive elements with refs (@e1, @e2, …)
anoa fill @e3 "anoa browser"
anoa click @e7                  # hit-tested: fails if something covers it
anoa get text
anoa close                      # stop the browser
```

`anoa help` lists every command, `anoa help <group>` one group, and `anoa skills get core` prints the workflow for
an agent to read. Add `--json` to any command for machine-readable output. Exit codes: `0` ok, `1` the command
failed, `2` usage, `3` no browser listening. The full list is in [Commands](#commands) below.

Without `--headless`, anoa opens a normal window (`anoa https://example.com`).

### MCP

Every command is also an MCP tool named `browser_<verb>`. Two doors to the same browser:

- **stdio:** `anoa mcp`. It attaches to a browser on `127.0.0.1:9222` (`--port`, `--host`, `--token` to reach
  another) or, when none is listening, starts a headless one for the client and stops it when the client
  disconnects. Browser options (`--profile`, `--proxy`, …) apply to a browser it starts; `--headed` shows its
  window, and `--attach-only` never starts one (it fails if none is listening).
- **HTTP:** `POST http://127.0.0.1:9222/mcp` on a running browser (Streamable HTTP; `--auth-token` applies as a
  bearer token).

Claude Code:

```sh
claude mcp add anoa -- anoa mcp
claude mcp add --transport http anoa http://127.0.0.1:9222/mcp
```

Other MCP clients (`mcpServers` config):

```json
{ "mcpServers": { "anoa": { "command": "anoa", "args": ["mcp"] } } }
{ "mcpServers": { "anoa": { "url": "http://127.0.0.1:9222/mcp" } } }
```

A tool that fails returns a result with `isError` and the command's own message. A tab opened from a shell is
visible to a tool call and a ref from `browser_snapshot` resolves either way: it is the same browser.

### Playwright, Puppeteer and other CDP clients

```js
const browser = await chromium.connectOverCDP('http://127.0.0.1:9222');           // Playwright
const browser = await puppeteer.connect({ browserURL: 'http://127.0.0.1:9222' }); // Puppeteer
```

anoa prints `DevTools listening on ws://127.0.0.1:9222/devtools/browser/<id>` like Chrome, so
`puppeteer.launch({ executablePath: '/path/to/anoa' })` works too. `--remote-debugging-port=N` is accepted as an
alias of `--port`. With `--auth-token`, send `Authorization: Bearer <token>` or add `?token=` to the URL. What the
CDP emulation covers, and what it does not: [docs/CDP.md](docs/CDP.md).

### Watch, drive and inspect: `/view`

Every browser serves a viewer at `http://127.0.0.1:9222/view`. Open it in any browser, nothing to install:

- the tab live (CDP screencast), with clicks, keys, scrolls and pastes going back to it; tab strip, address bar,
  back/forward/reload, **Fit** (page sized to the window), **View only**;
- **Inspect**: Elements (live tree, hover to highlight, **Pick** an element on the screen to see its selector,
  the agent's `@e` ref, attributes, box, matched and computed styles), Console (with evaluate) and Network;
- **Refs**: the agent's `@e` refs drawn over the page;
- **handoff**: `anoa handoff "Log in, then press Done"` (MCP `browser_handoff`) shows the message with a Done
  button and returns when the person presses it.

The startup output says where everything is, with the token in each address when there is one:

```
DevTools listening on ws://127.0.0.1:9222/devtools/browser/…
anoa 2.0.0 · headless · 127.0.0.1:9222
  view   http://127.0.0.1:9222/view?token=…
  mcp    http://127.0.0.1:9222/mcp        Authorization: Bearer …
  cli    ANOA_TOKEN=… anoa snapshot -i --port 9222
  token  …
```

One token (`--auth-token <secret|auto>`) guards CDP, MCP and the viewer. From another machine, an SSH tunnel is
the simple way (`ssh -L 9222:127.0.0.1:9222 host`, then open the link locally); `--bind 0.0.0.0` listens on the
network instead, always with a token (one is generated if none is given). anoa speaks plain HTTP: put a TLS proxy
in front for anything beyond a trusted network. `anoa view` prints the viewer's address (`--open` opens it).
`/setup` is a public page that tells someone holding only the address how to connect.

### In a terminal: `anoa terminal`

```sh
anoa terminal example.com      # aliases: term, t
```

The live tab, drawn in the terminal: real images in iTerm2 / WezTerm (`--gfx iterm`) and kitty / Ghostty
(`--gfx kitty`), truecolor half blocks everywhere else (`--gfx halfblock`; picked automatically). Clicks, the
wheel, typing and pastes go back to the page. **Ctrl-L** address, **Ctrl-R** reload, **Alt-←/→** back/forward,
**Ctrl-N** next tab, **Ctrl-B** status bar, **Ctrl-G** the server's links and token, **Ctrl-D** / **Ctrl-X**
finish or cancel a handoff, **Ctrl-Q** / **Ctrl-C** quit.

- **Nothing listening on the port** (default 9222): the command *is* the browser, headless, serving CDP, MCP and
  `/view` on that port while the terminal is open. Quitting stops it. `--headed` also shows its window.
- **A browser already listening:** it attaches (`--host`, `--port`, `--token`; v1's `--term-host`,
  `--term-port`, `--term-token` work too), and the browser keeps running when the terminal quits.
- **`--cdp <url>`:** attach to a browser through plain HTTP discovery (`http://host:port`) or a plain WebSocket (`ws://…/devtools/page/<id>`). Use a TLS-capable CDP client for `https://` and `wss://` endpoints.

macOS and Linux only (not on Windows yet). Image modes inside tmux need tmux 3.4+ with `allow-passthrough`;
otherwise use `--gfx halfblock`. `anoa help terminal` lists every flag.

### Profiles, proxy and cookie import

```sh
anoa --headless --profile work                     # a named profile, created on first use
anoa --headless --ephemeral                        # write nothing to disk
anoa --headless --user-data-dir /srv/anoa          # keep profiles somewhere else (alias: --profile-dir)
anoa --headless --proxy socks5://127.0.0.1:1080 --proxy-bypass "localhost,*.internal"
anoa tab new example.com --profile alice           # one tab with its own persistent cookies
anoa tab new example.com --isolated                # one tab with a throwaway cookie jar
anoa cookies import firefox                        # carry your Firefox sessions into the running browser
anoa --headless --import chrome                    # the same, at launch
```

`--proxy` takes `host:port` (HTTP) or `http://`, `https://`, `socks5://` and `socks4://` URLs, with
`user:pass@` credentials; macOS has no `socks4://`, and Windows takes no credentials. The proxy applies to the
whole browser. See [Cookie import](#cookie-import) for which browsers can be read where.

## Commands

| Group | Commands |
|---|---|
| Start | `anoa [url] [options]` (see [Browser options](#browser-options)) |
| Tabs | `tab new [url] [--name] [--profile] [--isolated]`, `tab list`, `tab select <id>`, `tab close <id>` |
| Navigate | `open <url>`, `back`, `forward`, `reload`, `wait --load \| --selector \| --ms \| --text \| --url \| --fn \| --network-idle \| --download`, `wait <css> --state hidden`, `--timeout <ms>` |
| Inspect | `snapshot [-i]`, `find role\|text\|selector <q> [--nth]`, `get text\|html\|value\|attr\|title\|url`, `eval <js>`, `status` |
| Interact | `click`, `fill`, `type`, `upload`, `press`, `scroll [--up] [--by] [--top] [--bottom]`, `mouse move\|down\|up\|wheel` |
| Capture | `screenshot [file] [--full]`, `pdf [file]`, `downloads` |
| State | `cookies`, `cookies set\|clear`, `cookies import <browser> [--from-profile] [--domain]`, `storage local\|session …`, `set viewport\|device\|geo\|offline\|headers\|media` |
| Debug | `console [--level]`, `errors`, `network [--clear]` |
| View | `view [--open]`, `handoff "<message>" [--timeout]` |
| Terminal | `terminal [url]` (`term`, `t`) |
| Agents | `skills list`, `skills get core\|commands`, `exec [file\|-]`, `mcp`, `close` |

Every command takes `--port`, `--host`, `--token` (or `$ANOA_TOKEN`), `--tab <id|name>` and `--json`. `<target>`
is a ref from a snapshot (`@e2`) or any CSS selector. `exec` runs many commands on one connection: one process
instead of one per command.

MCP tools (33): `browser_back`, `browser_click`, `browser_close`, `browser_console`, `browser_cookies`,
`browser_cookies_import`, `browser_downloads`, `browser_errors`, `browser_eval`, `browser_exec`, `browser_fill`,
`browser_find`, `browser_forward`, `browser_get`, `browser_handoff`, `browser_mouse`, `browser_network`,
`browser_open`, `browser_pdf`, `browser_press`, `browser_reload`, `browser_screenshot`, `browser_scroll`,
`browser_set`, `browser_skills`, `browser_snapshot`, `browser_status`, `browser_storage`, `browser_tab`,
`browser_type`, `browser_upload`, `browser_view`, `browser_wait`.

## Browser options

| Option | |
|---|---|
| `--headless` (also `--headless=new`) | no window, no Dock icon, never steals focus |
| `-p, --port <n>` | CDP + MCP + `/view` port (alias: `--remote-debugging-port`; `0` = any free port) |
| `--auth-token <secret\|auto>` | require this token on CDP, MCP and the viewer; `auto` makes one |
| `--bind <addr>` | listen on this address (default `127.0.0.1`); beyond loopback a token is always required |
| `--quiet` | no startup banner (the `DevTools listening` line stays) |
| `--user-data-dir <dir>` (alias `--profile-dir`) | keep the default profile, and named profiles, in this directory |
| `--profile <name>` | a named profile, created on first use (letters, digits, `-`, `_`, `.`) |
| `--ephemeral` | write nothing to disk; cannot be combined with `--profile` |
| `--proxy <url>`, `--proxy-bypass <host,…>` | route through a proxy; hosts that skip it (`*.internal` works) |
| `--width <px>`, `--height <px>` | the first window's viewport (default 1280x800) |
| `--download-dir <dir>` | where downloads go (default `~/Downloads`) |
| `--config <file.json\|file.ini>` | anoa v1's config file: `port`, `headless`, `authToken`, `profileDir`, `profileName`, `width`, `height`, `proxy`, `proxyBypass`, `ephemeral`, `downloadDir`; the command line wins |
| `--import <browser>[:<profile>]` | start with that browser's cookies |
| `--remote-allow-origins <o,…\|*>`, `--embed-origin <o>` | allow requests from web pages with these `Origin`s |
| `--no-sandbox`, `--max-renderers <n>` | accepted from v1, no effect |

`ANOA_DEBUG=1` logs CDP traffic to stderr (macOS/Linux).

Data directory: `~/.local/share/anoa/v2` (cache `~/.cache/anoa/v2`; named profiles in `profiles/<name>`) on
Linux, `%LOCALAPPDATA%\anoa\v2` on Windows (named profiles are WebView2 profiles inside it). On macOS WKWebView
keeps the data itself: one store for the default profile, one per named profile or data directory.

## Cookie import

`anoa cookies import <browser>` copies the cookies of a browser installed on this machine into the running anoa,
so sites stay signed in. `--from-profile <name|path>` picks another profile than the browser's default, `--domain
<domain>` keeps only that domain and its subdomains. At launch, `--import <browser>[:<profile>]` does the same
before the first page loads (on Windows it needs `--port`, and runs just after start, so the very first page may
load without them; the next request has them). The source store is read from a copy and never written.

| Browser | Linux | macOS | Windows |
|---|---|---|---|
| Firefox | yes | yes | yes |
| Chrome, Chromium, Edge, Brave | yes: `v10` values; `v11` with the key from the Secret Service (`secret-tool`); KWallet is not supported | yes: one Keychain prompt for "… Safe Storage" | `v10` only: Chrome 127+ app-bound (`v20`) cookies are refused |
| Safari | no | yes: the terminal (or whatever runs anoa) needs Full Disk Access | no |

On Windows, close the source browser first: it keeps its cookie database locked while it runs. Cookies that cannot
be read (expired, undecryptable, refused) are counted and the reason is printed once.

## Upgrading from v1

v2 replaces the Qt/Chromium browser (0.x, last release 0.19.1). Most scripts and MCP configs keep working.

**The same**

- The binary is `anoa`, the default port is 9222, and `--port`, `--headless`, `--auth-token` work as before.
- The agent verbs, their flags, output and exit codes; `--json`; `anoa skills`.
- MCP over `POST /mcp` with the `browser_*` tools: all 30 v1 tool names exist (v2 adds `browser_cookies_import`,
  `browser_handoff`, `browser_view`).
- `/setup`, and `/json/*` discovery on the main port.
- `--config` (JSON or INI, same keys), `--profile`, `--profile-dir`, `--ephemeral`, `--proxy`, `--proxy-bypass`,
  `--width`, `--height`, `--download-dir`, `--embed-origin`.
- `anoa terminal`, including `--term-host`, `--term-port`, `--term-token`.

**What changed**

- **Engine.** macOS and Linux run WebKit, not Chromium, and CDP is emulated: sites see WebKit, not
  Chrome, and some CDP domains are partial or missing ([docs/CDP.md](docs/CDP.md)). Playwright and Puppeteer work
  through the emulation. Windows runs WebView2 (Chromium).
- **One port.** v1 used N (HTTP/MCP), N+1 (Chromium DevTools) and N+2 (CDP proxy); v2 serves CDP, MCP and the
  viewer on N. Clients that dialed N+2 for CDP must use N.
- **Live view.** `/render` redirects (302) to `/view`. The `/render/*` REST endpoints and `stream.mjpeg` are gone
  (410): use the CLI or MCP.
- **MCP over stdio** too: `anoa mcp`.
- **Data directory.** v2 keeps its data in `~/.local/share/anoa/v2` (Linux) and `%LOCALAPPDATA%\anoa\v2`
  (Windows); v1 profiles are not migrated and are left where they were. Bring your logins over with
  `anoa cookies import chrome` (or `--import chrome`, or any [supported browser](#cookie-import)).
- **Config errors** exit with `2` (v1: `1`).
- **Default viewport** is 1280x800 (v1: 1280x720).

**What's gone**

- Chrome extensions: `--extension` exits with `2`.
- `--no-sandbox` and `--max-renderers` are accepted and have no effect; `QTWEBENGINE_CHROMIUM_FLAGS` does nothing.
- The AppImage, the Homebrew Linux formula (left pinned at v1 0.19.1), the OBS packages and the E2B template are
  not shipped for v2; they remain on the `v1` branch and its releases.

**Staying on v1:** the code is on branch [`v1`](https://github.com/porcupine-md/anoa-browser/tree/v1) and the last
build is the [v0.19.1 release](https://github.com/porcupine-md/anoa-browser/releases/tag/v0.19.1) assets.

## More

- [docs/BUILDING.md](docs/BUILDING.md): building from source and running the tests
- [docs/CDP.md](docs/CDP.md): the CDP endpoint, what the emulation covers, headless details, known limits
- [packaging/skills/anoa/SKILL.md](packaging/skills/anoa/SKILL.md): the agent skill
- [CHANGELOG.md](CHANGELOG.md)
- Website: [pages/](pages/) (deployed with `make publish`)

## License

MIT © 2026 Eka Tresna Irawan <anak10thn@gmail.com>
