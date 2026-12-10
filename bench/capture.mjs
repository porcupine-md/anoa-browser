// Phase 0 of docs/plans/2026-10-18-2309-remote-view-inspect.md: what does one screencast frame cost?
//
// Raw CDP over a WebSocket (no CLI/MCP in the way): Page.captureScreenshot per format and size, on a still page
// and on an animated one, and how often two back-to-back frames come out byte-identical (if a still page
// encodes to the same bytes every time, change detection is a hash compare).
//
//   node capture.mjs [--n 30] [--out results.json]      (ANOA_BIN overrides ../build/anoa-engine)
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { createServer as httpServer } from 'node:http';
import { createServer } from 'node:net';
import { mkdtempSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const BIN = process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname;
const arg = (k, d) => (process.argv.includes(k) ? process.argv[process.argv.indexOf(k) + 1] : d);
const N = +arg('--n', 30), OUT = arg('--out', null);
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });

// A page with some weight (text, table, gradients, shadows) and the same page with a CSS animation running.
const rows = Array.from({ length: 30 }, (_, i) => `<tr><td>Row ${i}</td><td>${i * 7}</td><td><button>Edit ${i}</button></td></tr>`).join('');
const body = `<h1>Capture fixture</h1><p>${'Lorem ipsum dolor sit amet, consectetur adipiscing elit. '.repeat(20)}</p>
<div style="display:flex;gap:12px">${Array.from({ length: 6 }, (_, i) => `<div style="width:140px;height:90px;border-radius:12px;box-shadow:0 4px 12px #0003;background:linear-gradient(${i * 60}deg,#2a78d6,#eb6834)"></div>`).join('')}</div>
<table border=1 cellpadding=4>${rows}</table>`;
const pages = {
  '/still': `<!doctype html><title>still</title><body style="font:15px system-ui;margin:24px">${body}</body>`,
  '/animated': `<!doctype html><title>animated</title><style>@keyframes s{to{transform:rotate(360deg)}}.spin{width:80px;height:80px;background:#1baf7a;animation:s 1s linear infinite}</style>
    <body style="font:15px system-ui;margin:24px"><div class=spin></div>${body}</body>`,
};
const site = httpServer((q, r) => { r.setHeader('content-type', 'text/html'); r.end(pages[q.url] ?? 'nope'); });
await new Promise(r => site.listen(0, '127.0.0.1', r));
const ORIGIN = `http://127.0.0.1:${site.address().port}`;

const PORT = await freePort();
const browser = spawn(BIN, ['--headless', '--port', String(PORT), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-cap-'))}`], { stdio: 'ignore' });
let targets;
for (;;) { try { targets = await (await fetch(`http://127.0.0.1:${PORT}/json/list`)).json(); if (targets.length) break; } catch {} await sleep(50); }

const ws = new WebSocket(targets.find(t => t.type === 'page').webSocketDebuggerUrl);
await new Promise(r => ws.addEventListener('open', r, { once: true }));
let id = 0; const waiting = new Map();
ws.addEventListener('message', e => { const m = JSON.parse(e.data); if (m.id) { waiting.get(m.id)?.(m); waiting.delete(m.id); } });
const call = (method, params = {}) => new Promise((res, rej) => {
  const my = ++id; waiting.set(my, m => (m.error ? rej(new Error(`${method}: ${m.error.message}`)) : res(m.result)));
  ws.send(JSON.stringify({ id: my, method, params }));
});
const load = async path => {
  await call('Page.navigate', { url: ORIGIN + path });
  for (;;) { const r = await call('Runtime.evaluate', { expression: 'document.readyState', returnByValue: true }); if (r.result.value === 'complete') break; await sleep(20); }
  await sleep(300);
};

const stats = xs => { const s = [...xs].sort((a, b) => a - b), q = p => s[Math.min(s.length - 1, Math.floor(p * s.length))];
  return { median: +q(0.5).toFixed(1), p95: +q(0.95).toFixed(1) }; };

const formats = [['png', {}], ['jpeg', { quality: 70 }], ['jpeg', { quality: 50 }]];
const results = [];
for (const [w, h] of [[1280, 800], [1920, 1080]]) {
  await call('Emulation.setDeviceMetricsOverride', { width: w, height: h, deviceScaleFactor: 1, mobile: false });
  for (const page of ['/still', '/animated']) {
    await load(page);
    for (const [format, extra] of formats) {
      await call('Page.captureScreenshot', { format, ...extra });   // warm-up
      const ms = [], bytes = [], hashMs = [];
      let same = 0, prev = null;
      for (let i = 0; i < N; i++) {
        const t0 = performance.now();
        const { data } = await call('Page.captureScreenshot', { format, ...extra });
        ms.push(performance.now() - t0);
        const buf = Buffer.from(data, 'base64');
        bytes.push(buf.length);
        const h0 = performance.now(); const digest = createHash('sha1').update(buf).digest('hex'); hashMs.push(performance.now() - h0);
        if (digest === prev) same++;
        prev = digest;
      }
      const t = stats(ms);
      const row = { size: `${w}x${h}`, page: page.slice(1), format: format + (extra.quality ? ` q${extra.quality}` : ''),
        ms_median: t.median, ms_p95: t.p95, max_fps: +(1000 / t.median).toFixed(1),
        kb_median: Math.round(stats(bytes).median / 1024), identical_pct: Math.round((100 * same) / (N - 1)),
        hash_ms: stats(hashMs).median };
      results.push(row);
      console.error(`${row.size.padEnd(9)} ${row.page.padEnd(8)} ${row.format.padEnd(8)} ${String(row.ms_median).padStart(6)} ms (p95 ${String(row.ms_p95).padStart(6)})  ~${String(row.max_fps).padStart(5)} fps  ${String(row.kb_median).padStart(4)} KB  identical ${String(row.identical_pct).padStart(3)}%  hash ${row.hash_ms} ms`);
    }
  }
}
ws.close(); browser.kill('SIGKILL'); site.close();
if (OUT) writeFileSync(OUT, JSON.stringify({ meta: { date: new Date().toISOString(), platform: process.platform, arch: process.arch, n: N }, results }, null, 2));
