// Phase 0 bench for `anoa-engine terminal` (docs/plans/2026-12-10-1158-terminal-viewer.md): what each renderer
// costs, measured through a real pty. Host mode on a page that changes every animation frame (worst case) and on
// a still page (idle): frames drawn per second, bytes written to the terminal per frame and per second, and the
// CPU of the browser process tree (the viewer process and its web content processes).
//
// usage: node bench/terminal.mjs [seconds per case, default 6] [out.json]
//   ANOA_BIN overrides build/anoa-engine. Needs python3 (the pty helper) — see test/pty.mjs.
import { execFileSync } from 'node:child_process';
import { createServer as httpServer } from 'node:http';
import { createServer } from 'node:net';
import { mkdtempSync, readFileSync, existsSync, writeFileSync, readdirSync } from 'node:fs';
import { tmpdir, cpus, platform, release } from 'node:os';
import { join } from 'node:path';
import { spawnPty } from '../test/pty.mjs';

const BIN = process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname;
const SECS = Number(process.argv[2] ?? 6);
const OUT = process.argv[3];
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });

const pages = {
  '/tick': '<!doctype html><title>tick</title><style>body{margin:0;font:120px sans-serif;background:linear-gradient(90deg,#f80,#08f)}</style><p id=n></p><script>let i=0;(function f(){n.textContent=++i;requestAnimationFrame(f)})()</script>',
  '/still': '<!doctype html><title>still</title><style>body{font:40px sans-serif}</style><h1>Still page</h1><p>Nothing moves here.</p>',
};
const site = httpServer((q, r) => { r.setHeader('content-type', 'text/html'); r.end(pages[q.url] ?? 'nope'); });
await new Promise(r => site.listen(0, '127.0.0.1', r));
const URL_ = p => `http://127.0.0.1:${site.address().port}${p}`;

// ---- CPU seconds of a process and all its descendants
const CLK = (() => { try { return Number(execFileSync('getconf', ['CLK_TCK']).toString()) || 100; } catch { return 100; } })();
function tree(root) {
  if (platform() === 'linux') {
    const kids = new Map();
    const cpu = new Map();
    for (const d of readdirSync('/proc')) {
      if (!/^\d+$/.test(d)) continue;
      try {
        const s = readFileSync(`/proc/${d}/stat`, 'utf8');
        const f = s.slice(s.lastIndexOf(')') + 2).split(' ');   // f[0] = state (field 3)
        const ppid = Number(f[1]);
        cpu.set(Number(d), (Number(f[11]) + Number(f[12])) / CLK);   // utime, stime
        if (!kids.has(ppid)) kids.set(ppid, []);
        kids.get(ppid).push(Number(d));
      } catch {}
    }
    let sum = 0;
    const walk = p => { sum += cpu.get(p) ?? 0; for (const k of kids.get(p) ?? []) walk(k); };
    walk(root);
    return sum;
  }
  // macOS: cputime is M:SS.cc
  const rows = execFileSync('ps', ['-A', '-o', 'pid=,ppid=,cputime=']).toString().trim().split('\n').map(l => l.trim().split(/\s+/));
  const kids = new Map(), cpu = new Map();
  for (const [pid, ppid, t] of rows) {
    const parts = t.split(':').map(Number);
    const secs = parts.reduce((a, x) => a * 60 + x, 0);
    cpu.set(Number(pid), secs);
    if (!kids.has(Number(ppid))) kids.set(Number(ppid), []);
    kids.get(Number(ppid)).push(Number(pid));
  }
  let sum = 0;
  const walk = p => { sum += cpu.get(p) ?? 0; for (const k of kids.get(p) ?? []) walk(k); };
  walk(root);
  return sum;
}

async function run(gfx, cols, rows, page) {
  const port = await freePort();
  const log = join(mkdtempSync(join(tmpdir(), 'anoa-tb-')), 'term.log');
  const t = spawnPty([BIN, 'terminal', URL_(page), '--port', String(port), '--gfx', gfx, `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-tb-p-'))}`],
    { cols, rows, cellW: 8, cellH: 16, env: { ANOA_TERM_LOG: log } });
  const frames = () => existsSync(log) ? readFileSync(log, 'utf8').split('\n').filter(l => l.startsWith('frame ')) : [];
  const end0 = Date.now() + 20000;
  while (frames().length < 2 && Date.now() < end0) await sleep(50);
  if (frames().length < 2) { t.kill(); throw new Error(`${gfx}: no frames; tail ${JSON.stringify(t.text().slice(-300))}`); }
  await sleep(1500);   // past the page load
  const root = t.proc.pid;   // python helper → anoa-engine → web processes
  const f0 = frames().length, b0 = t.size(), c0 = tree(root), w0 = Date.now();
  await sleep(SECS * 1000);
  const f1 = frames(), b1 = t.size(), c1 = tree(root), secs = (Date.now() - w0) / 1000;
  const last = f1.at(-1).split(' ');
  t.write('\x11');
  await Promise.race([t.exited, sleep(10000)]);
  t.kill();
  const n = f1.length - f0;
  return {
    gfx, page, cells: `${cols}x${rows}`, frame: last[1], format: last[2],
    fps: +(n / secs).toFixed(1),
    bytesPerFrame: n ? Math.round((b1 - b0) / n) : 0,
    kbPerSec: +((b1 - b0) / 1024 / secs).toFixed(1),
    cpuPercent: +(100 * (c1 - c0) / secs).toFixed(1),
  };
}

const cases = [
  ['halfblock', 200, 60], ['iterm', 160, 50], ['kitty', 160, 50],
];
const results = [];
for (const [gfx, cols, rows] of cases) {
  for (const page of ['/tick', '/still']) {
    const r = await run(gfx, cols, rows, page);
    results.push(r);
    console.log(`${gfx.padEnd(9)} ${r.cells.padEnd(7)} ${page.padEnd(6)} frame ${String(r.frame).padEnd(9)} ${String(r.format).padEnd(4)} ` +
      `${String(r.fps).padStart(5)} fps  ${String(r.bytesPerFrame).padStart(8)} B/frame  ${String(r.kbPerSec).padStart(8)} KiB/s  cpu ${r.cpuPercent}%`);
  }
}
site.close();
const doc = { date: new Date().toISOString(), platform: platform(), release: release(), cpu: cpus()[0]?.model, cores: cpus().length,
  seconds: SECS, note: 'host mode in a python pty (cells 8x16 px); cpu = browser process tree (viewer + web processes), % of one core', results };
if (OUT) writeFileSync(OUT, JSON.stringify(doc, null, 2) + '\n');
console.log(OUT ? `wrote ${OUT}` : JSON.stringify(doc, null, 2));
setTimeout(() => process.exit(0), 100).unref();
