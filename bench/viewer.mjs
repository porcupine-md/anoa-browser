// Phase 6 of docs/plans/2026-10-18-2309-remote-view-inspect.md: the screencast against the plan's targets (§4).
//
//   fps        1280×800 JPEG q70, a page that changes every frame (CSS animation + rAF), acking every frame
//   idle       frames sent per minute for a still page
//   latency    a click (that changes the page) -> the first frame after it, on a still page, localhost
//   cpu        engine CPU (with its WebKit processes) while one client watches a still page, % of one core
//
//   node viewer.mjs [--out results.json]      (ANOA_BIN overrides ../build/anoa-engine)
import { spawn, execFileSync } from 'node:child_process';
import { createServer as httpServer } from 'node:http';
import { createServer } from 'node:net';
import { mkdtempSync, writeFileSync, readFileSync, readdirSync } from 'node:fs';
import { tmpdir, cpus } from 'node:os';
import { join } from 'node:path';

const BIN = process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname;
const OUT = process.argv.includes('--out') ? process.argv[process.argv.indexOf('--out') + 1] : null;
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const median = xs => { const s = [...xs].sort((a, b) => a - b); return s[Math.floor(s.length / 2)]; };

const pages = {
  '/busy': `<!doctype html><style>@keyframes s{to{transform:rotate(360deg)}}.x{width:300px;height:300px;margin:60px;background:linear-gradient(90deg,#f00,#00f);animation:s 2s linear infinite}</style>
    <div class=x></div><p id=n style="font:40px system-ui"></p><script>let i=0;(function f(){n.textContent=++i;requestAnimationFrame(f)})()</script>`,
  '/still': `<!doctype html><style>body{font:20px system-ui;margin:40px}</style><h1>Still page</h1>
    <button id=b style="width:400px;height:200px;font-size:30px" onclick="this.style.background=this.style.background==='red'?'blue':'red'">Toggle</button>
    <p>${'Lorem ipsum dolor sit amet. '.repeat(40)}</p>`,
};
const site = httpServer((q, r) => { r.setHeader('content-type', 'text/html'); r.end(pages[q.url] ?? ''); });
await new Promise(r => site.listen(0, '127.0.0.1', r));
const URL_ = p => `http://127.0.0.1:${site.address().port}${p}`;

const PORT = await freePort();
const launched = Date.now();
const browser = spawn(BIN, ['--headless', '--quiet', '--port', String(PORT), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-vb-'))}`], { stdio: 'ignore' });
let target;
for (;;) { try { target = (await (await fetch(`http://127.0.0.1:${PORT}/json/list`)).json()).find(t => t.type === 'page'); if (target) break; } catch {} await sleep(50); }

const ws = new WebSocket(target.webSocketDebuggerUrl);
await new Promise(r => ws.addEventListener('open', r, { once: true }));
let id = 0; const waiting = new Map(); let onFrame = null, autoAck = true;
ws.addEventListener('message', e => {
  const m = JSON.parse(e.data);
  if (m.id) { waiting.get(m.id)?.(m.result); waiting.delete(m.id); return; }
  if (m.method === 'Page.screencastFrame') { onFrame?.(m.params); if (autoAck) ws.send(JSON.stringify({ id: ++id, method: 'Page.screencastFrameAck', params: { sessionId: m.params.sessionId } })); }
});
const call = (method, params = {}) => new Promise(res => { const my = ++id; waiting.set(my, res); ws.send(JSON.stringify({ id: my, method, params })); });
const goto = async p => { await call('Page.navigate', { url: URL_(p) }); for (;;) { const r = await call('Runtime.evaluate', { expression: 'document.readyState', returnByValue: true }); if (r.result.value === 'complete') break; await sleep(20); } await sleep(300); };
await call('Emulation.setDeviceMetricsOverride', { width: 1280, height: 800, deviceScaleFactor: 1, mobile: false });

// ---- CPU of the engine and the WebKit processes it runs (children on Linux, XPC services on macOS)
function cpuSeconds() {
  if (process.platform === 'linux') {
    const kids = new Map();
    for (const d of readdirSync('/proc')) {
      if (!/^\d+$/.test(d)) continue;
      try { const f = readFileSync(`/proc/${d}/stat`, 'utf8').split(') ')[1].split(' '); (kids.get(+f[1]) ?? kids.set(+f[1], []).get(+f[1])).push(+d); } catch {}
    }
    let ticks = 0;
    for (const stack = [browser.pid]; stack.length;) {
      const p = stack.pop();
      try { const f = readFileSync(`/proc/${p}/stat`, 'utf8').split(') ')[1].split(' '); ticks += +f[11] + +f[12]; } catch {}
      stack.push(...(kids.get(p) ?? []));
    }
    return ticks / 100;
  }
  // macOS: anoa-engine plus the WebKit XPC processes started after it (lstart), cputime from ps.
  const rows = execFileSync('ps', ['-axo', 'pid=,lstart=,time=,comm='], { encoding: 'utf8' }).split('\n');
  let s = 0;
  for (const r of rows) {
    const m = r.trim().match(/^(\d+)\s+(\w+\s+\w+\s+\d+\s+[\d:]+\s+\d+)\s+([\d:.]+)\s+(.*)$/);
    if (!m) continue;
    const isEngine = +m[1] === browser.pid, isWebKit = /com\.apple\.WebKit\./.test(m[4]) && Date.parse(m[2]) >= launched - 2000;
    if (!isEngine && !isWebKit) continue;
    const parts = m[3].split(':').map(Number);
    s += parts.length === 3 ? parts[0] * 3600 + parts[1] * 60 + parts[2] : parts[0] * 60 + parts[1];
  }
  return s;
}

const results = { platform: process.platform, cores: cpus().length, date: new Date().toISOString() };
try {
  // fps on a busy page
  await goto('/busy');
  let frames = 0; onFrame = () => frames++;
  await call('Page.startScreencast', { format: 'jpeg', quality: 70, maxWidth: 1280, maxHeight: 800 });
  await sleep(1000); frames = 0;
  await sleep(5000);
  results.fps_busy_1280x800_q70 = +(frames / 5).toFixed(1);
  await call('Page.stopScreencast');

  // idle frames and CPU on a still page
  await goto('/still');
  frames = 0;
  await call('Page.startScreencast', { format: 'jpeg', quality: 70, maxWidth: 1280, maxHeight: 800 });
  await sleep(2000); frames = 0;
  const c0 = cpuSeconds(), t0 = Date.now();
  await sleep(20000);
  const c1 = cpuSeconds(), secs = (Date.now() - t0) / 1000;
  results.idle_frames_per_minute = +(frames * 60 / secs).toFixed(1);
  results.idle_cpu_percent_of_one_core = +((c1 - c0) / secs * 100).toFixed(2);

  // click -> first frame after it
  const box = (await call('Runtime.evaluate', { expression: 'JSON.stringify(b.getBoundingClientRect())', returnByValue: true })).result.value;
  const r = JSON.parse(box), x = r.x + r.width / 2, y = r.y + r.height / 2;
  const lat = [];
  for (let i = 0; i < 20; i++) {
    await sleep(400);   // let it go idle
    const got = new Promise(res => { onFrame = () => res(performance.now()); });
    const t = performance.now();
    await call('Input.dispatchMouseEvent', { type: 'mousePressed', x, y, button: 'left', clickCount: 1, buttons: 1 });
    await call('Input.dispatchMouseEvent', { type: 'mouseReleased', x, y, button: 'left', clickCount: 1, buttons: 0 });
    lat.push((await got) - t);
  }
  results.click_to_frame_ms_median = +median(lat).toFixed(1);
  results.click_to_frame_ms_max = +Math.max(...lat).toFixed(1);
  await call('Page.stopScreencast');
} finally {
  ws.close(); browser.kill('SIGKILL'); site.close();
}
console.log(JSON.stringify(results, null, 2));
if (OUT) writeFileSync(OUT, JSON.stringify(results, null, 2));
