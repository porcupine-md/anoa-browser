// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// `anoa-engine help` and `anoa-engine skills`, adapted from anoa-browser. Carried inside the binary so the
// instructions an agent reads always describe the CLI that is actually installed.

#include <iostream>

#include "cli.hpp"
#include "../mcp/mcp.hpp"

namespace {

struct Group { const char* name; const char* title; const char* body; };

const Group kGroups[] = {
    {"browser", "BROWSER  — start the browser", R"(  anoa-engine [url] [options]          start a browser
    --headless                         no window, no Dock icon, never steals focus
    -p, --port <n>                     CDP + MCP port (alias of --remote-debugging-port)
    --auth-token <secret|auto>         require this token on every door (CDP, MCP, the viewer);
                                       `auto` makes one; the startup output shows where to use it
    --bind <addr>                      listen on this address (default 127.0.0.1); beyond this
                                       machine a token is always required (one is made if missing)
    --quiet                            no startup banner (the DevTools line stays)
    --user-data-dir <dir>              keep the default profile somewhere else
    --remote-allow-origins <o,…|*>     allow WebSocket clients that send an Origin

  The browser is the session. Every command below attaches to one that is
  already running and leaves it running, so the page, the cookies and the
  scroll position survive between them.

  Reaching a browser from a command:
    --port <n> / --host <h>            where it listens (default 127.0.0.1:9222)
    --token <secret>                   its bearer token (or $ANOA_TOKEN)
    --tab <id|name>                    which tab to act on (default: the active one))"},

    {"tabs", "TABS  — one browser, many pages", R"(  anoa-engine tab new [url]            open a tab, wait for it to load, print its id
      --name <name>                    call it something (printed instead); --tab takes it
      --profile <name>                 its own persistent cookies and storage
      --isolated                       a throwaway cookie jar, gone with the tab
  anoa-engine tab list                 every tab; * marks the active one
  anoa-engine tab select <id>          make a tab the active one
  anoa-engine tab close <id>           close a tab (the last one cannot be closed)

  --tab takes an id (t1, t2, …) or a name. Refs never cross tabs: they live in
  the page, so snapshot the tab you are about to act on.)"},

    {"navigate", "NAVIGATE", R"(  anoa-engine open <url>               go to a url (scheme optional)
  anoa-engine back | forward | reload  move through history
  anoa-engine wait --load              wait for the page to finish loading
  anoa-engine wait --selector <css>    wait for an element to appear
  anoa-engine wait --ms <n>            wait a fixed time
  anoa-engine wait --text "<text>"     wait for text to appear on the page
  anoa-engine wait --url "<fragment>"  wait for the url to contain something
  anoa-engine wait --fn "<js>"         wait for a JS expression to be truthy
  anoa-engine wait --network-idle      wait for fetch/XHR to go quiet
      --network-idle-ms <n>            how long quiet counts as quiet (default 500)
  anoa-engine wait --download          wait for downloads to finish
  anoa-engine wait <css> --state hidden  wait for an element to go away
      --timeout <ms>                   give up after this long (default 15000))"},

    {"inspect", "INSPECT", R"(  anoa-engine snapshot                 page outline + interactive elements with refs
  anoa-engine snapshot -i              interactive elements only
  anoa-engine find role <role>         locate by role (button, link, textbox, …)
  anoa-engine find text <text>         locate by visible text, deepest match wins
  anoa-engine find selector <css>      locate by CSS, returned as refs
      --nth <n>                        keep only the nth match (1-based)
  anoa-engine get text [<target>]      visible text of the page or one element
  anoa-engine get html <target>        outer HTML
  anoa-engine get value <target>       current form value
  anoa-engine get attr <target> <name> one attribute
  anoa-engine get title | url          the page title or address
  anoa-engine eval <js>                evaluate an expression in the page
  anoa-engine status                   what the browser is attached to right now

  <target> is a ref from a snapshot (@e2) or any CSS selector.)"},

    {"interact", "INTERACT", R"(  anoa-engine click <target>           click, hit-tested — fails if something covers it
  anoa-engine fill <target> <text>     set a field's value and fire input/change
  anoa-engine type <text>              type into whatever has focus
  anoa-engine upload <target> <file…>  put files into a file input
  anoa-engine press <key>              Enter, Tab, Escape, ArrowDown, …
  anoa-engine scroll [--up] [--by <px>]  scroll the page
  anoa-engine scroll --top | --bottom  jump to either end
  anoa-engine mouse move <x> <y>       move the pointer
  anoa-engine mouse down | up [x] [y]  press or release, for drags
  anoa-engine mouse wheel <dy> [x] [y] wheel at a position)"},

    {"capture", "CAPTURE", R"(  anoa-engine downloads                what was downloaded, where, and how it went
  anoa-engine screenshot [file]        PNG of the viewport (default screenshot.png)
      --full                           the whole page, not just the viewport
  anoa-engine pdf [file]               PDF of the page (default page.pdf))"},

    {"state", "STATE  — cookies, storage and emulation", R"(  anoa-engine cookies                  list cookies
  anoa-engine cookies set <name> <value>  set one, scoped to the current page
      --url <url>                      scope it somewhere else instead
  anoa-engine cookies clear            clear them all

  anoa-engine storage local            everything in localStorage
  anoa-engine storage local <key>      one key
  anoa-engine storage local set <k> <v>  write one
  anoa-engine storage local remove <k> delete one
  anoa-engine storage local clear      empty it
  anoa-engine storage session ...      the same, for sessionStorage

  anoa-engine set viewport <w> <h> [scale]  resize the page
  anoa-engine set device [name]        a preset: screen, scale and user agent; none lists them
  anoa-engine set geo <lat> <lng>      override geolocation
  anoa-engine set offline [on|off]     cut the page's fetch/XHR/WebSocket off
  anoa-engine set headers '<json>'     extra HTTP headers on navigations
  anoa-engine set media dark|light     emulate prefers-color-scheme

  Overrides belong to the tab and outlive the command that set them.)"},

    {"debug", "DEBUG  — what the page did", R"(  anoa-engine console [--level <lvl>]  console output, newest last
  anoa-engine errors                   uncaught exceptions and rejections
  anoa-engine network                  every request: kind or method, status, ms
      --clear                          forget what has been recorded so far

  Recorded inside the page from the moment it starts loading, so they cover
  what happened before the command ran. The buffer starts empty on every page
  load and holds the last 500 entries.)"},

    {"view", "VIEW  — watch, drive and inspect from any browser", R"(  anoa-engine view [--open]            the address of the live viewer for this browser
                                       (with ?tab= when --tab names one); --open shows it
  anoa-engine handoff "<message>"      ask a person, in the viewer, to do something (log in,
      --timeout <ms>                   solve a challenge); returns when they press Done
                                       (default timeout 300000)

  The viewer (http://<host>:<port>/view) streams the tab and sends clicks, keys,
  scrolls and pastes back to it; Inspect opens Elements (pick on the screen),
  Console and Network; Refs draws the agent's @e refs over the page. It takes the
  same token as everything else; the startup output has a ready link. For another
  machine, prefer an SSH tunnel:  ssh -L 9222:127.0.0.1:9222 <host>)"},

    {"terminal", "TERMINAL  — watch and drive the browser in this terminal", R"(  anoa-engine terminal [url]           the live page in the terminal (aliases: term, t);
                                       clicks, wheel, typing and keys go back to it
      -p, --port <n> / --host <h>      the browser to show (default 127.0.0.1:9222); with
                                       none listening there, this command becomes the
                                       browser — headless, serving CDP, MCP and /view on
                                       that port until the terminal quits
      --token <secret>                 the browser's token (or $ANOA_TOKEN)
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
      --headed                         when this command is the browser, also show its window

  Keys: Ctrl-L address · Ctrl-R reload · Alt-←/→ back/forward · Ctrl-N next tab ·
  Ctrl-B status bar · Ctrl-G server links · Ctrl-D/Ctrl-X finish/cancel a handoff ·
  Ctrl-Q or Ctrl-C quit. Everything else is typed into the page.)"},

    {"agents", "AGENTS", R"(  anoa-engine skills list              what skill documents this binary carries
  anoa-engine skills get core          the core workflow, for an agent to read
  anoa-engine skills get commands      every command, with its arguments
  anoa-engine exec [file]              run many commands on one connection; `-` or
                                       no argument reads them from stdin
  anoa-engine mcp                      serve every command as an MCP tool over stdio
  anoa-engine close                    stop the browser; returns once it is gone

  Add --json to any command for machine-readable output.
  Exit codes: 0 ok · 1 command failed · 2 usage · 3 no browser listening

  MCP over HTTP: POST http://<host>:<port>/mcp on a running browser.)"},
};

const char kCore[] = R"(# Driving a browser with `anoa-engine`

`anoa-engine` controls a browser that is already running. Each command is a
separate process that attaches, does one thing, and exits — the browser keeps
the page, the cookies and the scroll position between them. Commands can be
chained with `&&` safely and cheaply.

It runs on the system's own web engine (WebKit on macOS and Linux, WebView2 on
Windows), so it starts in a fraction of a second and the binary is tiny.

## Start the browser once

```bash
anoa-engine --headless --port 9222 &
```

Everything below attaches to it. `anoa-engine status` says whether one is
listening; exit code 3 means nothing is.

## The loop

```bash
anoa-engine open example.com          # 1. go somewhere
anoa-engine snapshot -i               # 2. see what is interactive, with refs
anoa-engine click @e2                 # 3. act by ref
anoa-engine snapshot -i               # 4. look again — the page changed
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

Any CSS selector works wherever a ref does: `anoa-engine click "#submit"`.

## Reading a page

```bash
anoa-engine get text                  # all visible text
anoa-engine get text @e5              # one element
anoa-engine get attr @e1 href
anoa-engine eval "document.querySelectorAll('article').length"
```

Prefer `get text` over `get html` — HTML costs far more tokens and rarely says
more. Use `snapshot` when you need to *act*, `get text` when you need to *read*.

## Filling forms

```bash
anoa-engine fill @e3 "user@example.com"
anoa-engine fill @e4 "hunter2"
anoa-engine click @e7
anoa-engine wait --url "/dashboard"   # name where you expect to land
```

`fill` sets the value through the native setter and fires `input`/`change`, so
React and other frameworks see it. `type` sends text to whatever has focus;
`press Enter` submits.

## When a click fails

```
anoa-engine: @e7 is covered by <div> Accept cookies — dismiss it, then re-snapshot
```

Clicks are hit-tested at the point they land on, so a consent banner or modal
is reported rather than clicked through. Deal with the covering element, take a
fresh snapshot, then retry.

## Waiting

```bash
anoa-engine wait --load                 # navigation finished
anoa-engine wait --selector ".results"  # element appeared
anoa-engine wait --url "/dashboard"     # the url changed
anoa-engine wait --text "Welcome"       # the text arrived
anoa-engine wait --network-idle         # fetch/XHR quiet for 500ms (single-page apps)
anoa-engine wait --ms 500               # last resort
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
TAB=$(anoa-engine tab new example.com)        # prints an id like t2
anoa-engine --tab "$TAB" get text
anoa-engine tab new example.com --name search # or name it
anoa-engine --tab search get text
```

Without `--tab`, every command acts on the active tab; `anoa-engine tab list`
marks it with `*`. **Refs do not cross tabs** — snapshot the tab you are about
to act on, with the same `--tab` you will use for the click.

Cookies are shared between tabs unless asked otherwise:

```bash
anoa-engine tab new example.com --isolated      # own cookies, gone with the tab
anoa-engine tab new example.com --profile work  # own cookies, kept on disk
```

## Many steps at once

Every command is its own process and connection. `exec` pays that once:

```bash
printf 'open example.com\nwait --selector h1\nget text h1\n' | anoa-engine exec -
anoa-engine exec steps.txt
```

Blank lines and `#` comments are allowed, quotes group arguments, and the batch
stops at the first failing command, naming the line. One batch drives one tab:
put `--tab` on `exec` itself.

## Things a page does that would otherwise block

`alert`, `confirm` and `prompt` are answered when no DevTools client handles
them: confirm returns true, prompt returns its default. File inputs cannot be
clicked open, so upload directly:

```bash
anoa-engine upload @e2 ./report.pdf
```

## When a person has to step in

Some steps are not for an agent: logging in, a CAPTCHA, confirming a payment.
Give the person the viewer and what to do, then wait for them:

```bash
anoa-engine view                       # http://127.0.0.1:9222/view — give this to the user
anoa-engine handoff "Log in, then press Done" --timeout 300000
```

`handoff` shows the message with a Done button in every viewer of the tab and
returns when it is pressed (exit 1 at the timeout). Snapshot again afterwards:
the page has changed under you. The viewer is also the way to show someone what
the browser is doing, or to let them point at the element you got wrong
(Inspect ▸ Pick shows its selector and its @e ref). A person at a terminal can
run `anoa-engine terminal` instead: the same tab, live in the terminal, and the
handoff message appears there with Ctrl-D for Done.

## MCP

Agents that call tools rather than a shell get the same commands over MCP:
`anoa-engine mcp` (stdio; attaches to a running browser or starts a headless
one) or `POST http://127.0.0.1:9222/mcp` on a running browser.
)";

}  // namespace

static void printGroup(const Group& g, std::ostream& out) { out << g.title << "\n" << g.body << "\n"; }

static void printAll(std::ostream& out) {
    out << "anoa-engine — a native-webview browser you drive from the command line\n\n"
           "USAGE\n"
           "  anoa-engine --headless --port 9222 &  start a browser, leave it running\n"
           "  anoa-engine open example.com          then talk to it\n"
           "  anoa-engine snapshot -i               find what is on the page\n"
           "  anoa-engine click @e2                 act on it by ref\n\n";
    for (auto& g : kGroups) { printGroup(g, out); out << "\n"; }
    out << "  anoa-engine help <group>             one section on its own (browser, tabs, navigate, inspect,\n"
           "                                       interact, capture, state, debug, view, terminal,\n"
           "                                       agents)\n";
}

int runHelp(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
    if (args.empty()) { printAll(out); return kOk; }
    for (auto& g : kGroups)
        if (args[0] == g.name) { printGroup(g, out); return kOk; }
    err << "anoa-engine: no help group '" << args[0] << "' — try: anoa-engine help\n";
    return kUsage;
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
            out << "# `anoa-engine` command reference\n\n```\n";
            printAll(out);
            out << "```\n\n## MCP tools\n\nThe same commands as MCP tools (`anoa-engine mcp`, or POST /mcp). Each takes the CLI's\n"
                   "arguments as named properties, plus `tab` to address a tab.\n\n";
            for (auto& t : mcpTools()) out << "- `" << t.name << "` — `anoa-engine " << t.verb << "`: " << t.description << "\n";
            return kOk;
        }
        err << "anoa-engine: no skill '" << args[1] << "' — try: anoa-engine skills list\n";
        return kFailed;
    }
    err << "anoa-engine: skills takes list or get <name>\n";
    return kUsage;
}
