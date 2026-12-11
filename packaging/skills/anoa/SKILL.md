---
name: anoa
description: Drive a real browser from the command line or over MCP — open pages, snapshot the interactive elements as refs, click and fill by ref, read text, run JS, screenshot, PDF. Use when a task needs a web page loaded, inspected, filled in or tested. Tiny native-webview browser (WebKit / WebView2), starts in a fraction of a second.
---

# anoa

`anoa` controls a browser that stays running between commands, so each command is a cheap one-shot and
the page keeps its state.

**Load the full workflow before using it:**

```bash
anoa skills get core
```

That prints the instructions straight from the installed binary, so they can never drift from the CLI you have.
Read it once per session, then work from it.

Worth knowing before that:

- `anoa help` lists every command, grouped; `anoa help interact` narrows it.
- Exit code `3` means no browser is listening — start one with `anoa --headless --port 9222 &` and retry.
- `anoa tab new <url>` prints an id you pass back as `--tab <id>`; without it, commands act on the active
  tab. Refs live in the page, so snapshot the tab you are about to act on.
- MCP clients can use `anoa mcp` (stdio) instead; every command is a tool named `browser_<verb>`.
- A person at a terminal can watch and drive the same tab with `anoa terminal` (handoffs show there too).
