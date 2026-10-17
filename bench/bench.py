#!/usr/bin/env python3
# Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
"""
anoa-engine vs Playwright vs browser-use: cold start, snapshot latency, agent task speed, memory.

All three run headless on the same machine against the same pages. anoa-engine is driven the way an agent drives
it — through its CLI (one process per command) and through `exec` (one connection for a batch). Playwright and
browser-use are driven through their own Python APIs inside one long-lived interpreter, which is the most
favourable setting for them (no per-command process cost).

usage: python bench.py --anoa /path/to/anoa-engine [--out results.json] [--quick]
"""
import argparse, asyncio, http.server, json, os, platform, shutil, statistics, subprocess, sys, tempfile, threading, time
import psutil

FIXTURE = """<!doctype html><html><head><title>Bench fixture</title></head><body>
<header><nav>%s</nav></header>
<main><h1>Agent benchmark</h1>
<form onsubmit="return false">
  <label>Query <input id="q" name="q" placeholder="Search"></label>
  %s
  <select id="sel"><option>one</option><option>two</option></select>
  <textarea id="notes" placeholder="Notes"></textarea>
  <button id="go" type="button" onclick="document.getElementById('out').textContent = 'got ' + document.getElementById('q').value">Go</button>
</form>
<p id="out"></p>
<table>%s</table>
</main></body></html>""" % (
    "".join(f'<a href="#s{i}">Section {i}</a> ' for i in range(40)),
    "".join(f'<label>Field {i} <input name="f{i}" placeholder="Field {i}"></label>' for i in range(12)),
    "".join(f"<tr><td>Row {i}</td><td><button type=button>Edit {i}</button></td><td>value {i * 7}</td></tr>" for i in range(25)),
)
REAL_URL = "https://news.ycombinator.com/"


def stats(xs):
    xs = sorted(xs)
    p = lambda q: xs[min(len(xs) - 1, int(round(q * (len(xs) - 1))))]
    return {"n": len(xs), "median_ms": round(statistics.median(xs), 1), "p95_ms": round(p(0.95), 1),
            "min_ms": round(xs[0], 1), "mean_ms": round(statistics.mean(xs), 1)}


def serve_fixture():
    d = tempfile.mkdtemp(prefix="anoa-bench-")
    open(os.path.join(d, "index.html"), "w").write(FIXTURE)

    class H(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *a, **k): super().__init__(*a, directory=d, **k)
        def log_message(self, *a): pass

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return f"http://127.0.0.1:{srv.server_address[1]}/index.html"


def free_port():
    import socket
    s = socket.socket(); s.bind(("127.0.0.1", 0)); p = s.getsockname()[1]; s.close(); return p


def tree_rss(pid):
    """RSS of a process and its descendants, in MB."""
    try:
        p = psutil.Process(pid)
        procs = [p] + p.children(recursive=True)
        return sum(x.memory_info().rss for x in procs if x.is_running()) / 2**20
    except psutil.Error:
        return 0.0


def webkit_rss(since):
    """WebKit's helper processes are XPC services owned by launchd, not children: count the ones started since `since`."""
    total = 0.0
    for p in psutil.process_iter(["name", "create_time", "memory_info"]):
        try:
            if "WebKit" in (p.info["name"] or "") and p.info["create_time"] >= since - 0.5:
                total += p.info["memory_info"].rss / 2**20
        except psutil.Error:
            pass
    return total


def du_mb(path):
    total = 0
    for root, _, files in os.walk(path):
        for f in files:
            try: total += os.lstat(os.path.join(root, f)).st_size
            except OSError: pass
    return round(total / 2**20, 1)


def install_sizes(anoa):
    """What each needs on disk beyond the system: binary / driver / browser build."""
    import playwright, browser_use
    cache = os.path.expanduser("~/Library/Caches/ms-playwright")
    shells = [d for d in os.listdir(cache) if d.startswith("chromium_headless_shell")] if os.path.isdir(cache) else []
    full = [d for d in os.listdir(cache) if d.startswith("chromium-")] if os.path.isdir(cache) else []
    return {
        "anoa-engine": round(os.path.getsize(anoa) / 2**20, 1),
        "Playwright": round(du_mb(os.path.dirname(playwright.__file__)) + sum(du_mb(os.path.join(cache, d)) for d in shells), 1),
        "browser-use": round(du_mb(os.path.dirname(browser_use.__file__)) + sum(du_mb(os.path.join(cache, d)) for d in full), 1),
    }


# ----------------------------------------------------------------------------- anoa-engine

class Anoa:
    name = "anoa-engine"

    def __init__(self, binary):
        self.bin = binary
        self.proc = None

    def cli(self, *args, inp=None):
        r = subprocess.run([self.bin, *args, "--port", str(self.port)], capture_output=True, text=True, input=inp, timeout=60)
        if r.returncode != 0:
            raise RuntimeError(f"anoa-engine {' '.join(args)}: {r.stderr.strip()}")
        return r.stdout

    def start(self):
        self.port = free_port()
        self.profile = tempfile.mkdtemp(prefix="anoa-prof-")
        self.t_start = time.time()
        t0 = time.perf_counter()
        self.proc = subprocess.Popen([self.bin, "--headless", "--port", str(self.port), f"--user-data-dir={self.profile}"],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        for line in self.proc.stderr:   # printed once the first page target exists
            if "DevTools listening" in line:
                break
        threading.Thread(target=lambda: [None for _ in self.proc.stderr], daemon=True).start()
        self.cli("eval", "1")   # first command answered
        return (time.perf_counter() - t0) * 1000

    def stop(self):
        if self.proc:
            self.proc.kill(); self.proc.wait()
        shutil.rmtree(self.profile, ignore_errors=True)

    def goto(self, url): self.cli("open", url)
    def snapshot(self): return self.cli("snapshot", "-i")

    def snapshot_batch(self, n):
        t0 = time.perf_counter()
        self.cli("exec", "-", inp="snapshot -i\n" * n)
        return (time.perf_counter() - t0) * 1000 / n

    def flow(self, url):
        self.cli("open", url)
        self.cli("snapshot", "-i")
        self.cli("fill", "#q", "hello")
        self.cli("click", "#go")
        out = self.cli("get", "text", "#out").strip()
        assert out == "got hello", out

    def flow_exec(self, url):
        out = self.cli("exec", "-", inp=f"open {url}\nsnapshot -i\nfill #q hello\nclick #go\nget text #out\n")
        assert "got hello" in out, out

    def memory(self):
        return tree_rss(self.proc.pid) + webkit_rss(self.t_start)


# ----------------------------------------------------------------------------- Playwright

class PW:
    name = "Playwright"

    async def start(self, with_driver=False):
        from playwright.async_api import async_playwright
        if with_driver and hasattr(self, "pw"):
            await self.pw.stop()
            del self.pw
        t0 = time.perf_counter()
        if not hasattr(self, "pw"):
            self.pw = await async_playwright().start()   # the Node driver process
            if not with_driver:
                t0 = time.perf_counter()
        self.browser = await self.pw.chromium.launch(headless=True)
        self.page = await self.browser.new_page()
        await self.page.evaluate("1")
        return (time.perf_counter() - t0) * 1000

    async def stop(self):
        await self.browser.close()

    async def goto(self, url): await self.page.goto(url)
    # ARIA snapshot: the agent-facing page representation (what Playwright MCP returns).
    async def snapshot(self): return await self.page.locator("body").aria_snapshot()

    async def flow(self, url):
        await self.page.goto(url)
        await self.page.locator("body").aria_snapshot()
        await self.page.fill("#q", "hello")
        await self.page.click("#go")
        out = await self.page.text_content("#out")
        assert out == "got hello", out

    def memory(self):
        pid = self.browser._impl_obj._browser_process.pid if hasattr(self.browser._impl_obj, "_browser_process") else None
        if pid is None:   # find the headless shell under this interpreter
            me = psutil.Process()
            kids = [c for c in me.children(recursive=True) if "chrom" in c.name().lower() or "headless" in c.name().lower()]
            return sum(c.memory_info().rss for c in kids) / 2**20
        return tree_rss(pid)


# ----------------------------------------------------------------------------- browser-use

class BU:
    name = "browser-use"

    async def start(self):
        from browser_use import BrowserSession, BrowserProfile
        t0 = time.perf_counter()
        self.s = BrowserSession(browser_profile=BrowserProfile(headless=True, user_data_dir=None, keep_alive=False))
        await self.s.start()
        page = await self.s.get_current_page()
        await page.evaluate("() => 1")
        return (time.perf_counter() - t0) * 1000

    async def stop(self):
        await self.s.kill()

    async def goto(self, url): await self.s.navigate_to(url)
    # Its DOM state with indexed interactive elements: what a browser-use agent reads each step.
    async def snapshot(self):
        st = await self.s.get_browser_state_summary(include_screenshot=False)
        return st.dom_state.llm_representation()

    async def flow(self, url):
        from browser_use.browser.events import ClickElementEvent, TypeTextEvent
        await self.s.navigate_to(url)
        st = await self.s.get_browser_state_summary(include_screenshot=False)
        by_id = {n.attributes.get("id"): n for n in st.dom_state.selector_map.values() if n.attributes.get("id")}
        ev = self.s.event_bus.dispatch(TypeTextEvent(node=by_id["q"], text="hello"))
        await ev; await ev.event_result(raise_if_any=True, raise_if_none=False)
        ev = self.s.event_bus.dispatch(ClickElementEvent(node=by_id["go"]))
        await ev; await ev.event_result(raise_if_any=True, raise_if_none=False)
        page = await self.s.get_current_page()
        out = await page.evaluate("() => document.getElementById('out').textContent")
        assert out == "got hello", out

    def memory(self):
        me = psutil.Process()
        kids = [c for c in me.children(recursive=True)]
        return sum(c.memory_info().rss for c in kids if c.is_running()) / 2**20


# ----------------------------------------------------------------------------- runner

async def call(obj, m, *a):
    r = getattr(obj, m)(*a)
    return await r if asyncio.iscoroutine(r) else r


async def bench_tool(tool, fixture, n_cold, n_snap, n_flow, log):
    res = {"tool": tool.name}
    # cold start: launch -> first command answered, each in a fresh browser
    colds = []
    for _ in range(n_cold):
        colds.append(await call(tool, "start"))
        await call(tool, "stop")
    res["cold_start"] = stats(colds)
    if isinstance(tool, PW):   # also from nothing: Playwright's Node driver has to start first
        ys = []
        for _ in range(n_cold):
            ys.append(await tool.start(with_driver=True))
            await tool.stop()
        res["cold_start_with_driver"] = stats(ys)
    log(f"{tool.name}: cold start median {res['cold_start']['median_ms']} ms")

    await call(tool, "start")
    try:
        for label, url in (("fixture", fixture), ("real", REAL_URL)):
            await call(tool, "goto", url)
            await call(tool, "snapshot")   # warm-up (installs helpers, fills caches)
            xs, size = [], 0
            for _ in range(n_snap):
                t0 = time.perf_counter()
                s = await call(tool, "snapshot")
                xs.append((time.perf_counter() - t0) * 1000)
                size = len(s)
            res[f"snapshot_{label}"] = {**stats(xs), "chars": size}
            if isinstance(tool, Anoa):
                res[f"snapshot_{label}_exec"] = {"per_op_ms": round(tool.snapshot_batch(n_snap), 1)}
            log(f"{tool.name}: snapshot {label} median {res[f'snapshot_{label}']['median_ms']} ms ({size} chars)")

        await call(tool, "goto", fixture)
        res["memory_mb"] = round(tool.memory(), 1)

        await call(tool, "flow", fixture)   # warm-up
        xs = []
        for _ in range(n_flow):
            t0 = time.perf_counter()
            await call(tool, "flow", fixture)
            xs.append((time.perf_counter() - t0) * 1000)
        res["flow"] = stats(xs)
        if isinstance(tool, Anoa):
            ys = []
            for _ in range(n_flow):
                t0 = time.perf_counter()
                tool.flow_exec(fixture)
                ys.append((time.perf_counter() - t0) * 1000)
            res["flow_exec"] = stats(ys)
        log(f"{tool.name}: flow median {res['flow']['median_ms']} ms")
    finally:
        await call(tool, "stop")
    return res


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--anoa", required=True)
    ap.add_argument("--out", default="results.json")
    ap.add_argument("--quick", action="store_true")
    a = ap.parse_args()
    n_cold, n_snap, n_flow = (3, 5, 3) if a.quick else (10, 30, 15)
    fixture = serve_fixture()
    log = lambda m: print(m, flush=True)
    import importlib.metadata as md
    meta = {
        "machine": f"{platform.machine()} · {platform.mac_ver()[0] and 'macOS ' + platform.mac_ver()[0] or platform.platform()}",
        "cpu": subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip(),
        "ram_gb": round(psutil.virtual_memory().total / 2**30),
        "anoa_engine": subprocess.run([a.anoa, "--version"], capture_output=True, text=True).stdout.strip(),
        "playwright": md.version("playwright"), "browser_use": md.version("browser-use"),
        "runs": {"cold": n_cold, "snapshot": n_snap, "flow": n_flow},
        "date": time.strftime("%Y-%m-%d %H:%M"),
        "install_mb": install_sizes(a.anoa),
    }
    results = []
    for tool in (Anoa(a.anoa), PW(), BU()):
        results.append(await bench_tool(tool, fixture, n_cold, n_snap, n_flow, log))
    json.dump({"meta": meta, "results": results}, open(a.out, "w"), indent=2)
    print(json.dumps({"meta": meta, "results": results}, indent=2))


if __name__ == "__main__":
    asyncio.run(main())
