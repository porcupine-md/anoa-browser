// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// `anoa help` and `anoa skills`, adapted from anoa-browser. Carried inside the binary so the
// instructions an agent reads always describe the CLI that is actually installed.

#include <iostream>

#include "cli.hpp"
#include "../mcp/mcp.hpp"

namespace {

struct Group { const char* name; const char* title; const char* body; };

const Group kGroups[] = {
    {"browser", "BROWSER  — start the browser", R"(  anoa [url] [options]          start a browser
    --headless                         no window, no Dock icon, never steals focus
    -p, --port <n>                     CDP + MCP port (alias of --remote-debugging-port)
    --auth-token <secret|auto>         require this token on every door (CDP, MCP, the viewer);
                                       `auto` makes one; the startup output shows where to use it
    --bind <addr>                      listen on this address (default 127.0.0.1); beyond this
                                       machine a token is always required (one is made if missing)
    --quiet                            no startup banner (the DevTools line stays)
    --user-data-dir <dir>              keep the default profile somewhere else
                                       (alias: --profile-dir)
    --profile <name>                   use a named profile, created on first use
    --ephemeral                        write nothing to disk: cookies and storage go with the browser
    --proxy <url>                      route through a proxy: host:port, http://, https://, socks5://
                                       (socks4:// but on macOS; user:pass@ but on Windows)
    --proxy-bypass <host,…>            hosts that skip the proxy (*.internal works)
    --width <px> / --height <px>       the first window's viewport (default 1280x800)
    --download-dir <dir>               where downloads go (default ~/Downloads)
    --config <file.json|file.ini>      anoa v1's config file (port, headless, authToken, profileDir,
                                       profileName, width, height, proxy, proxyBypass, ephemeral,
                                       downloadDir); the command line wins
    --import <browser>[:<profile>]     start with that browser's cookies (see cookies import)
    --remote-allow-origins <o,…|*>     allow WebSocket clients that send an Origin
    --no-sandbox, --max-renderers <n>  accepted from anoa v1, no effect

  The browser is the session. Every command below attaches to one that is
  already running and leaves it running, so the page, the cookies and the
  scroll position survive between them.

  Reaching a browser from a command:
    --port <n> / --host <h>            where it listens (default 127.0.0.1:9222)
    --token <secret>                   its bearer token (or $ANOA_TOKEN)
    --tab <id|name>                    which tab to act on (default: the active one))"},

    {"tabs", "TABS  — one browser, many pages", R"(  anoa tab new [url]            open a tab, wait for it to load, print its id
      --name <name>                    call it something (printed instead); --tab takes it
      --profile <name>                 its own persistent cookies and storage
      --isolated                       a throwaway cookie jar, gone with the tab
  anoa tab list                 every tab; * marks the active one
  anoa tab select <id>          make a tab the active one
  anoa tab close <id>           close a tab (the last one cannot be closed)

  --tab takes an id (t1, t2, …) or a name. Refs never cross tabs: they live in
  the page, so snapshot the tab you are about to act on.)"},

    {"navigate", "NAVIGATE", R"(  anoa open <url>               go to a url (scheme optional)
  anoa back | forward | reload  move through history
  anoa wait --load              wait for the page to finish loading
  anoa wait --selector <css>    wait for an element to appear
  anoa wait --ms <n>            wait a fixed time
  anoa wait --text "<text>"     wait for text to appear on the page
  anoa wait --url "<fragment>"  wait for the url to contain something
  anoa wait --fn "<js>"         wait for a JS expression to be truthy
  anoa wait --network-idle      wait for fetch/XHR to go quiet
      --network-idle-ms <n>            how long quiet counts as quiet (default 500)
  anoa wait --download          wait for downloads to finish
  anoa wait <css> --state hidden  wait for an element to go away
      --timeout <ms>                   give up after this long (default 15000))"},

    {"inspect", "INSPECT", R"(  anoa snapshot                 page outline + interactive elements with refs
  anoa snapshot -i              interactive elements only
  anoa find role <role>         locate by role (button, link, textbox, …)
  anoa find text <text>         locate by visible text, deepest match wins
  anoa find selector <css>      locate by CSS, returned as refs
      --nth <n>                        keep only the nth match (1-based)
  anoa get text [<target>]      visible text of the page or one element
  anoa get html <target>        outer HTML
  anoa get value <target>       current form value
  anoa get attr <target> <name> one attribute
  anoa get title | url          the page title or address
  anoa eval <js>                evaluate an expression in the page
  anoa status                   what the browser is attached to right now

  <target> is a ref from a snapshot (@e2) or any CSS selector.)"},

    {"interact", "INTERACT", R"(  anoa click <target>           click, hit-tested — fails if something covers it
  anoa fill <target> <text>     set a field's value and fire input/change
  anoa type <text>              type into whatever has focus
  anoa upload <target> <file…>  put files into a file input
  anoa press <key>              Enter, Tab, Escape, ArrowDown, …
  anoa scroll [--up] [--by <px>]  scroll the page
  anoa scroll --top | --bottom  jump to either end
  anoa mouse move <x> <y>       move the pointer
  anoa mouse down | up [x] [y]  press or release, for drags
  anoa mouse wheel <dy> [x] [y] wheel at a position)"},

    {"capture", "CAPTURE", R"(  anoa downloads                what was downloaded, where, and how it went
  anoa screenshot [file]        PNG of the viewport (default screenshot.png)
      --full                           the whole page, not just the viewport
  anoa pdf [file]               PDF of the page (default page.pdf))"},

    {"state", "STATE  — cookies, storage and emulation", R"(  anoa cookies                  list cookies
  anoa cookies set <name> <value>  set one, scoped to the current page
      --url <url>                      scope it somewhere else instead
  anoa cookies clear            clear them all
  anoa cookies import <browser>  copy your sessions from chrome, chromium, edge, brave,
                                firefox or safari on this machine
      --from-profile <name|path>       another profile than that browser's default
      --domain <domain>                only cookies for this domain and its subdomains

  anoa storage local            everything in localStorage
  anoa storage local <key>      one key
  anoa storage local set <k> <v>  write one
  anoa storage local remove <k> delete one
  anoa storage local clear      empty it
  anoa storage session ...      the same, for sessionStorage

  anoa set viewport <w> <h> [scale]  resize the page
  anoa set device [name]        a preset: screen, scale and user agent; none lists them
  anoa set geo <lat> <lng>      override geolocation
  anoa set offline [on|off]     cut the page's fetch/XHR/WebSocket off
  anoa set headers '<json>'     extra HTTP headers on navigations
  anoa set media dark|light     emulate prefers-color-scheme

  Overrides belong to the tab and outlive the command that set them.)"},

    {"debug", "DEBUG  — what the page did", R"(  anoa console [--level <lvl>]  console output, newest last
  anoa errors                   uncaught exceptions and rejections
  anoa network                  every request: kind or method, status, ms
      --clear                          forget what has been recorded so far

  Recorded inside the page from the moment it starts loading, so they cover
  what happened before the command ran. The buffer starts empty on every page
  load and holds the last 500 entries.)"},

    {"view", "VIEW  — watch, drive and inspect from any browser", R"(  anoa view [--open]            the address of the live viewer for this browser
                                       (with ?tab= when --tab names one); --open shows it
  anoa handoff "<message>"      ask a person, in the viewer, to do something (log in,
      --timeout <ms>                   solve a challenge); returns when they press Done
                                       (default timeout 300000)

  The viewer (http://<host>:<port>/view) streams the tab and sends clicks, keys,
  scrolls and pastes back to it; Inspect opens Elements (pick on the screen),
  Console and Network; Refs draws the agent's @e refs over the page. It takes the
  same token as everything else; the startup output has a ready link. For another
  machine, prefer an SSH tunnel:  ssh -L 9222:127.0.0.1:9222 <host>)"},

    {"terminal", "TERMINAL  — watch and drive the browser in this terminal", R"(  anoa terminal [url]           the live page in the terminal (aliases: term, t);
                                       clicks, wheel, typing and keys go back to it
      -p, --port <n> / --host <h>      the browser to show (default 127.0.0.1:9222); with
                                       none listening there, this command becomes the
                                       browser — headless, serving CDP, MCP and /view on
                                       that port until the terminal quits
      --token <secret>                 the browser's token (or $ANOA_TOKEN)
      --term-host, --term-port, --term-token
                                       anoa v1's names for --host, --port, --token
      --auth-token <secret|auto>       the token to require when this command is the browser
      --cdp <url>                      any CDP endpoint instead: http://host:port (first page)
                                       or ws://…/devtools/page/<id>
      --gfx auto|halfblock|iterm|kitty how to draw (auto: from the terminal; halfblock works
                                       everywhere with truecolor; iterm: iTerm2, WezTerm;
                                       kitty: kitty, Ghostty)
      --fps <n>                        at most n frames a second (default 30)
      --tab <id|name>                  start on this tab (default: the active one)
      --fit / --no-fit                 shape the page to the terminal (default: on when this
                                       command is the browser, off when attached)
      --headed                         when this command is the browser, also show its window;
                                       the browser options (--profile, --proxy, …) apply then too

  Keys: Ctrl-L address · Ctrl-R reload · Alt-←/→ back/forward · Ctrl-N next tab ·
  Ctrl-B status bar · Ctrl-G server links · Ctrl-D/Ctrl-X finish/cancel a handoff ·
  Ctrl-Q or Ctrl-C quit. Everything else is typed into the page.)"},

    {"agents", "AGENTS", R"(  anoa skills list              what skill documents this binary carries
  anoa skills get core          the core workflow, for an agent to read
  anoa skills get commands      every command, with its arguments
  anoa exec [file]              run many commands on one connection; `-` or
                                       no argument reads them from stdin
  anoa mcp                      serve every command as an MCP tool over stdio
                                       (starting a browser, it takes the browser options)
      --attach-only                    never start a browser: fail if none is listening
      --headed                         a browser it starts also shows its window
  anoa close                    stop the browser; returns once it is gone

  Add --json to any command for machine-readable output.
  Exit codes: 0 ok · 1 command failed · 2 usage · 3 no browser listening

  MCP over HTTP: POST http://<host>:<port>/mcp on a running browser.)"},
};

const char kCore[] = R"(# Driving a browser with `anoa`

`anoa` controls a browser that is already running. Each command is a
separate process that attaches, does one thing, and exits — the browser keeps
the page, the cookies and the scroll position between them. Commands can be
chained with `&&` safely and cheaply.

It runs on the system's own web engine (WebKit on macOS and Linux, WebView2 on
Windows), so it starts in a fraction of a second and the binary is tiny.

## Start the browser once

```bash
anoa --headless --port 9222 &
```

Everything below attaches to it. `anoa status` says whether one is
listening; exit code 3 means nothing is.

## The loop

```bash
anoa open example.com          # 1. go somewhere
anoa snapshot -i               # 2. see what is interactive, with refs
anoa click @e2                 # 3. act by ref
anoa snapshot -i               # 4. look again — the page changed
```

`snapshot` prints one line per interactive element:

```
  @e1   link       Documentation
  @e3   textbox    Search  [required]
  @e7   button     Sign in
```

The `@e1` refs are written onto the DOM nodes, so they stay valid across
commands until the page replaces those nodes. **Re-snapshot after anything that
changes the page** — a navigation, a submit, an expanded menu. A ref that no
longer resolves reports "no element for @e4": the snapshot is stale, the
command is not wrong.

Any CSS selector works wherever a ref does: `anoa click "#submit"`.

## Reading a page

```bash
anoa get text                  # all visible text
anoa get text @e5              # one element
anoa get attr @e1 href
anoa eval "document.querySelectorAll('article').length"
```

Prefer `get text` over `get html` — HTML costs far more tokens and rarely says
more. Use `snapshot` when you need to *act*, `get text` when you need to *read*.

## Filling forms

```bash
anoa fill @e3 "user@example.com"
anoa fill @e4 "hunter2"
anoa click @e7
anoa wait --url "/dashboard"   # name where you expect to land
```

`fill` sets the value through the native setter and fires `input`/`change`, so
React and other frameworks see it. `type` sends text to whatever has focus;
`press Enter` submits.

## When a click fails

```
anoa: @e7 is covered by <div> Accept cookies — dismiss it, then re-snapshot
```

Clicks are hit-tested at the point they land on, so a consent banner or modal
is reported rather than clicked through. Deal with the covering element, take a
fresh snapshot, then retry.

## Waiting

```bash
anoa wait --load                 # navigation finished
anoa wait --selector ".results"  # element appeared
anoa wait --url "/dashboard"     # the url changed
anoa wait --text "Welcome"       # the text arrived
anoa wait --network-idle         # fetch/XHR quiet for 500ms (single-page apps)
anoa wait --ms 500               # last resort
```

Prefer `--selector`, `--url` or `--text` over `--ms`: faster when the page is
quick, more reliable when it is slow. After a click that navigates, naming the
destination (`--url`, `--text`) beats `--load`, which spends ~1.5s deciding that
nothing started loading.

## Output for programs

Add `--json` to any command for structured output. Exit codes: `0` success,
`1` the command failed, `2` bad usage, `3` no browser is listening.

## More than one page at a time

```bash
TAB=$(anoa tab new example.com)        # prints an id like t2
anoa --tab "$TAB" get text
anoa tab new example.com --name search # or name it
anoa --tab search get text
```

Without `--tab`, every command acts on the active tab; `anoa tab list`
marks it with `*`. **Refs do not cross tabs** — snapshot the tab you are about
to act on, with the same `--tab` you will use for the click.

Cookies are shared between tabs unless asked otherwise:

```bash
anoa tab new example.com --isolated      # own cookies, gone with the tab
anoa tab new example.com --profile work  # own cookies, kept on disk
```

## Many steps at once

Every command is its own process and connection. `exec` pays that once:

```bash
printf 'open example.com\nwait --selector h1\nget text h1\n' | anoa exec -
anoa exec steps.txt
```

Blank lines and `#` comments are allowed, quotes group arguments, and the batch
stops at the first failing command, naming the line. One batch drives one tab:
put `--tab` on `exec` itself.

## Things a page does that would otherwise block

`alert`, `confirm` and `prompt` are answered when no DevTools client handles
them: confirm returns true, prompt returns its default. File inputs cannot be
clicked open, so upload directly:

```bash
anoa upload @e2 ./report.pdf
```

## When a person has to step in

Some steps are not for an agent: logging in, a CAPTCHA, confirming a payment.
Give the person the viewer and what to do, then wait for them:

```bash
anoa view                       # http://127.0.0.1:9222/view — give this to the user
anoa handoff "Log in, then press Done" --timeout 300000
```

`handoff` shows the message with a Done button in every viewer of the tab and
returns when it is pressed (exit 1 at the timeout). Snapshot again afterwards:
the page has changed under you. The viewer is also the way to show someone what
the browser is doing, or to let them point at the element you got wrong
(Inspect ▸ Pick shows its selector and its @e ref). A person at a terminal can
run `anoa terminal` instead: the same tab, live in the terminal, and the
handoff message appears there with Ctrl-D for Done.

## MCP

Agents that call tools rather than a shell get the same commands over MCP:
`anoa mcp` (stdio; attaches to a running browser or starts a headless
one) or `POST http://127.0.0.1:9222/mcp` on a running browser.
)";

}  // namespace

static void printGroup(const Group& g, std::ostream& out) { out << g.title << "\n" << g.body << "\n"; }

static void printAll(std::ostream& out) {
    out << "anoa — a native-webview browser you drive from the command line\n\n"
           "USAGE\n"
           "  anoa --headless --port 9222 &  start a browser, leave it running\n"
           "  anoa open example.com          then talk to it\n"
           "  anoa snapshot -i               find what is on the page\n"
           "  anoa click @e2                 act on it by ref\n\n";
    for (auto& g : kGroups) { printGroup(g, out); out << "\n"; }
    out << "  anoa help <group>             one section on its own (browser, tabs, navigate, inspect,\n"
           "                                       interact, capture, state, debug, view, terminal,\n"
           "                                       agents)\n";
}

int runHelp(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
    if (args.empty()) { printAll(out); return kOk; }
    for (auto& g : kGroups)
        if (args[0] == g.name) { printGroup(g, out); return kOk; }
    err << "anoa: no help group '" << args[0] << "' — try: anoa help\n";
    return kUsage;
}

int runVerbHelp(const std::string& verb, std::ostream& out, std::ostream& err) {
    // The group that documents `anoa <verb>`: `anoa cookies import --help` must answer without a browser.
    for (auto& g : kGroups) {
        std::string body = g.body, key = "anoa " + verb;
        for (size_t at = body.find(key); at != std::string::npos; at = body.find(key, at + 1)) {
            char next = at + key.size() < body.size() ? body[at + key.size()] : '\n';
            if (next == ' ' || next == '\n') { printGroup(g, out); return kOk; }
        }
    }
    return runHelp({}, out, err);
}

const char* skillText(const std::string& name) { return name == "core" ? kCore : nullptr; }

int runSkills(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
    if (args.empty() || args[0] == "list") {
        out << "core       the workflow: start a browser, snapshot, act by ref\n"
               "commands   every command, with its arguments\n";
        return kOk;
    }
    if (args[0] == "core" || args[0] == "commands") return runSkills({"get", args[0]}, out, err);
    if (args[0] == "get" && args.size() > 1) {
        if (args[1] == "core") { out << kCore; return kOk; }
        if (args[1] == "commands") {
            out << "# `anoa` command reference\n\n```\n";
            printAll(out);
            out << "```\n\n## MCP tools\n\nThe same commands as MCP tools (`anoa mcp`, or POST /mcp). Each takes the CLI's\n"
                   "arguments as named properties, plus `tab` to address a tab.\n\n";
            for (auto& t : mcpTools()) out << "- `" << t.name << "` — `anoa " << t.verb << "`: " << t.description << "\n";
            return kOk;
        }
        err << "anoa: no skill '" << args[1] << "' — try: anoa skills list\n";
        return kFailed;
    }
    err << "anoa: skills takes list or get <name>\n";
    return kUsage;
}
