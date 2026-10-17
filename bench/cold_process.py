"""Cold start from nothing: a fresh OS process per run, timed from spawn to the first command answered.

Unlike bench.py's cold_start (which reuses a warm Python interpreter and, for Playwright, an already
running Node driver), this counts everything an agent pays when it shells out for a browser:
interpreter start, imports, driver, browser launch, first page.

    .venv/bin/python bench/cold_process.py --anoa ./build/anoa-engine --runs 10 --out cold.json
"""
import argparse, json, os, shutil, socket, statistics, subprocess, sys, tempfile, time

PW = """
from playwright.sync_api import sync_playwright
p = sync_playwright().start(); b = p.chromium.launch(headless=True); pg = b.new_page(); pg.evaluate("1")
print("READY", flush=True); b.close(); p.stop()
"""
BU = """
import asyncio, logging
logging.disable(logging.CRITICAL)
from browser_use import BrowserSession, BrowserProfile
async def main():
    s = BrowserSession(browser_profile=BrowserProfile(headless=True, user_data_dir=None, keep_alive=False))
    await s.start(); await s.get_current_page_url()
    print("READY", flush=True); await s.kill()
asyncio.run(main())
"""


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0)); return s.getsockname()[1]


def until_ready(cmd):
    t0 = time.perf_counter()
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
                         env={**os.environ, "ANONYMIZED_TELEMETRY": "false", "BROWSER_USE_LOGGING_LEVEL": "error"})
    for line in p.stdout:
        if line.startswith("READY"):
            ms = (time.perf_counter() - t0) * 1000
            break
    else:
        raise RuntimeError(f"{cmd[:2]} never became ready")
    p.wait(timeout=60)
    return ms


def anoa(binary):
    port, prof = free_port(), tempfile.mkdtemp(prefix="anoa-prof-")
    t0 = time.perf_counter()
    srv = subprocess.Popen([binary, "--headless", "--port", str(port), f"--user-data-dir={prof}"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        while True:   # first CLI command answered (exit 3 = not listening yet)
            r = subprocess.run([binary, "eval", "1", "--port", str(port)], capture_output=True)
            if r.returncode == 0:
                return (time.perf_counter() - t0) * 1000
            time.sleep(0.005)
    finally:
        srv.kill(); srv.wait(); shutil.rmtree(prof, ignore_errors=True)


def stats(xs):
    xs = sorted(xs)
    return {"median_ms": round(statistics.median(xs), 1), "p95_ms": round(xs[min(len(xs) - 1, int(len(xs) * 0.95))], 1),
            "min_ms": round(xs[0], 1), "runs": [round(x, 1) for x in xs]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--anoa", required=True)
    ap.add_argument("--runs", type=int, default=10)
    ap.add_argument("--out")
    a = ap.parse_args()
    tools = {"anoa-engine": lambda: anoa(a.anoa),
             "Playwright": lambda: until_ready([sys.executable, "-c", PW]),
             "browser-use": lambda: until_ready([sys.executable, "-c", BU])}
    for f in tools.values():   # warm the OS file cache once so run 1 isn't a disk benchmark
        f()
    res = {k: [] for k in tools}
    for _ in range(a.runs):   # interleave so drift hits every tool equally
        for k, f in tools.items():
            res[k].append(f())
    out = {k: stats(v) for k, v in res.items()}
    print(json.dumps({k: v["median_ms"] for k, v in out.items()}))
    if a.out:
        json.dump(out, open(a.out, "w"), indent=2)


if __name__ == "__main__":
    main()
