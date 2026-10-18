// anoa-engine vs camofox-browser, on Linux, in one container (see camofox.Dockerfile).
//
// Both are driven the way an agent drives them: anoa-engine through its CLI (a process per command) and
// through MCP over HTTP (a request per command, the like-for-like of camofox's REST API); camofox through
// its REST API. Each metric alternates the two so drift on the machine lands on both.
//
//   node camofox_bench.mjs [--quick] [--out results.json]
//   ANOA_BIN=/src/build/anoa-engine CAMOFOX_DIR=/camofox
import { spawn, spawnSync } from 'node:child_process';
import { readFileSync, readdirSync, mkdtempSync, writeFileSync, statSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { Worker } from 'node:worker_threads';

const ANOA = process.env.ANOA_BIN ?? '/src/build/anoa-engine';
const CAMOFOX = process.env.CAMOFOX_DIR ?? '/camofox';
const QUICK = process.argv.includes('--quick');
const OUT = process.argv.includes('--out') ? process.argv[process.argv.indexOf('--out') + 1] : null;
const N = QUICK ? { cold: 3, snap: 5, flow: 3 } : { cold: 10, snap: 30, flow: 15 };
const REAL = 'https://news.ycombinator.com/';
const sleep = ms => new Promise(r => setTimeout(r, ms));
const now = () => performance.now();
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const log = (...a) => console.error('[bench]', ...a);

// ------------------------------------------------------------------ fixture (same shape as bench.py)
const links = Array.from({ length: 40 }, (_, i) => `<li><a href="/p${i}">Story number ${i} about something</a></li>`).join('');
const fields = Array.from({ length: 12 }, (_, i) => `<label>Field ${i} <input name=f${i}></label>`).join('');
const rows = Array.from({ length: 25 }, (_, i) => `<tr><td>Row ${i}</td><td>${i * 7}</td><td><button>Edit ${i}</button></td></tr>`).join('');
const FIXTURE_HTML = `<!doctype html><title>Bench</title><h1>Bench fixture</h1>
<form onsubmit="return false"><input id=q aria-label=Query><button id=go type=button onclick="out.textContent='got '+q.value">Go</button></form>
<p id=out></p><ul>${links}</ul><form>${fields}</form><table>${rows}</table>`;
const site = new Worker(`
  const { createServer } = require('node:http');
  const html = ${JSON.stringify(FIXTURE_HTML)};
  const s = createServer((q, r) => { r.setHeader('content-type', 'text/html'); r.end(html); });
  s.listen(0, '127.0.0.1', () => require('node:worker_threads').parentPort.postMessage(s.address().port));
`, { eval: true });
const FIXTURE = `http://127.0.0.1:${await new Promise(r => site.once('message', r))}/`;

// ------------------------------------------------------------------ process memory (PSS, so shared pages count once)
function descendants(root) {
  const kids = new Map();
  for (const d of readdirSync('/proc')) {
    if (!/^\d+$/.test(d)) continue;
    try { const ppid = +readFileSync(`/proc/${d}/stat`, 'utf8').split(') ')[1].split(' ')[1]; (kids.get(ppid) ?? kids.set(ppid, []).get(ppid)).push(+d); } catch {}
  }
  const out = [], stack = [root];
  while (stack.length) { const p = stack.pop(); out.push(p); stack.push(...(kids.get(p) ?? [])); }
  return out;
}
function treePssMb(root) {
  let kb = 0;
  for (const p of descendants(root)) {
    try { kb += +readFileSync(`/proc/${p}/smaps_rollup`, 'utf8').match(/^Pss:\s+(\d+)/m)[1]; } catch {}
  }
  return Math.round(kb / 1024);
}
const procNames = root => descendants(root).map(p => { try { return readFileSync(`/proc/${p}/comm`, 'utf8').trim(); } catch { return '?'; } });

// ------------------------------------------------------------------ the two tools

const PROBE = `JSON.stringify({ua: navigator.userAgent, webdriver: navigator.webdriver, plugins: navigator.plugins.length,
  langs: navigator.languages, platform: navigator.platform, hw: navigator.hardwareConcurrency, screen: [screen.width, screen.height],
  outer: [outerWidth, outerHeight], tz: Intl.DateTimeFormat().resolvedOptions().timeZone,
  globals: Object.keys(window).filter(k => /anoa|__wk|cdp|playwright|juggler|__pw/i.test(k)),
  fetchNative: /native code/.test(Function.prototype.toString.call(fetch)),
  consoleNative: /native code/.test(Function.prototype.toString.call(console.log)),
  domMarkers: document.querySelectorAll('[data-anoa-ref],[data-ref],[aria-ref]').length,
  webgl: (() => { try { const g = document.createElement('canvas').getContext('webgl'); const e = g.getExtension('WEBGL_debug_renderer_info'); return e ? g.getParameter(e.UNMASKED_RENDERER_WEBGL) : 'no-ext'; } catch (e) { return 'none'; } })()})`;

class Anoa {
  name = 'anoa-engine';
  async start() {
    this.port = await freePort();
    const t0 = now();
    this.proc = spawn(ANOA, ['--headless', '--port', String(this.port), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-'))}`], { stdio: 'ignore' });
    while (this.cli('status').code !== 0) await sleep(5);
    this.must('open', FIXTURE);
    this.must('snapshot', '-i');
    return now() - t0;
  }
  stop() { this.proc.kill('SIGKILL'); spawnSync('pkill', ['-9', '-f', 'Xvfb :9']); }
  cli(...a) { const r = spawnSync(ANOA, [...a, '--port', String(this.port)], { encoding: 'utf8' }); return { code: r.status, out: (r.stdout || '').trim(), err: r.stderr }; }
  must(...a) { const r = this.cli(...a); if (r.code !== 0) throw new Error(`anoa ${a.join(' ')}: ${r.err}`); return r.out; }
  async mcp(name, args = {}) {
    const res = await fetch(`http://127.0.0.1:${this.port}/mcp`, { method: 'POST', headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name, arguments: args } }) });
    const j = await res.json();
    if (j.error || j.result.isError) throw new Error(`${name}: ${JSON.stringify(j.error ?? j.result.content)}`);
    return j.result.content.map(c => c.text).join('\n');
  }
  goto(url) { this.must('open', url); }
  snapCli() { return this.must('snapshot', '-i'); }
  snapCliFull() { return this.must('snapshot'); }
  snapMcp() { return this.mcp('browser_snapshot', { interactive: true }); }
  flowCli() {
    this.must('open', FIXTURE); this.must('snapshot', '-i'); this.must('fill', '#q', 'hello'); this.must('click', '#go');
    const out = this.must('get', 'text', '#out'); if (out !== 'got hello') throw new Error(`flow got ${out}`);
  }
  async flowMcp() {
    await this.mcp('browser_open', { url: FIXTURE }); await this.mcp('browser_snapshot', { interactive: true });
    await this.mcp('browser_fill', { target: '#q', text: 'hello' }); await this.mcp('browser_click', { target: '#go' });
    const out = await this.mcp('browser_get', { what: 'text', target: '#out' }); if (out !== 'got hello') throw new Error(`flow got ${out}`);
  }
  probe() { return JSON.parse(this.must('eval', PROBE)); }
  memory() { return treePssMb(this.proc.pid); }
  procs() { return procNames(this.proc.pid); }
}

class Camofox {
  name = 'camofox-browser';
  async start() {
    this.port = await freePort();
    const t0 = now();
    this.proc = spawn('node', ['server.js'], { cwd: CAMOFOX, stdio: 'ignore',
      env: { ...process.env, CAMOFOX_PORT: String(this.port), PORT: String(this.port), CAMOFOX_CRASH_REPORT_ENABLED: 'false' } });
    for (;;) { try { if ((await fetch(this.url('/health'))).ok) break; } catch {} await sleep(5); }
    const tab = await this.req('POST', '/tabs', { userId: 'u', sessionKey: 's', url: FIXTURE });
    this.tab = tab.tabId;
    await this.snapshot();
    return now() - t0;
  }
  async stop() { this.proc.kill('SIGKILL'); spawnSync('pkill', ['-9', '-f', 'camoufox']); spawnSync('pkill', ['-9', 'Xvfb']); await sleep(300); }
  url(p) { return `http://127.0.0.1:${this.port}${p}`; }
  async req(method, path, body) {
    const r = await fetch(this.url(path), { method, headers: body ? { 'content-type': 'application/json' } : {}, body: body ? JSON.stringify(body) : undefined });
    const j = await r.json();
    if (!r.ok || j.ok === false || j.error) throw new Error(`camofox ${method} ${path}: ${r.status} ${JSON.stringify(j).slice(0, 300)}`);
    return j;
  }
  async goto(url) { await this.req('POST', `/tabs/${this.tab}/navigate`, { userId: 'u', url }); }
  async snapshot() { this.lastSnap = await this.req('GET', `/tabs/${this.tab}/snapshot?userId=u`); return this.lastSnap.snapshot; }
  async flow() {
    await this.goto(FIXTURE); await this.snapshot();
    await this.req('POST', `/tabs/${this.tab}/type`, { userId: 'u', selector: '#q', text: 'hello', clear: true });
    await this.req('POST', `/tabs/${this.tab}/click`, { userId: 'u', selector: '#go' });
    const out = (await this.req('POST', `/tabs/${this.tab}/evaluate`, { userId: 'u', expression: "document.querySelector('#out').textContent" })).result;
    if (out !== 'got hello') throw new Error(`flow got ${out}`);
  }
  async probe() { return JSON.parse((await this.req('POST', `/tabs/${this.tab}/evaluate`, { userId: 'u', expression: PROBE })).result); }
  memory() { return treePssMb(this.proc.pid); }
  procs() { return procNames(this.proc.pid); }
}

// ------------------------------------------------------------------ helpers

const stats = xs => {
  const s = [...xs].sort((a, b) => a - b), q = p => s[Math.min(s.length - 1, Math.floor(p * s.length))];
  return { median_ms: +q(0.5).toFixed(1), p95_ms: +q(0.95).toFixed(1), min_ms: +s[0].toFixed(1), n: s.length };
};
async function timeN(n, fn) { await fn(); const xs = []; for (let i = 0; i < n; i++) { const t = now(); await fn(); xs.push(now() - t); } return stats(xs); }
const duMb = p => +(spawnSync('du', ['-sm', p], { encoding: 'utf8' }).stdout.split('\t')[0] || 0);

// ------------------------------------------------------------------ run

const anoa = new Anoa(), cf = new Camofox();
const R = { meta: {}, anoa: {}, camofox: {} };

R.meta = {
  date: new Date().toISOString(), quick: QUICK,
  cpu: readFileSync('/proc/cpuinfo', 'utf8').match(/model name\s*:\s*(.*)/)[1], cores: (await import('node:os')).cpus().length,
  memGb: Math.round((await import('node:os')).totalmem() / 2 ** 30),
  anoaVersion: spawnSync(ANOA, ['--version'], { encoding: 'utf8' }).stdout.trim(),
  camofoxVersion: JSON.parse(readFileSync(join(CAMOFOX, 'package.json'), 'utf8')).version,
  camoufoxVersion: (() => { try { return readFileSync('/root/.cache/camoufox/application.ini', 'utf8').match(/^Version=(.*)$/m)[1]; } catch { return '?'; } })(),
  webkitgtk: spawnSync('sh', ['-c', "dpkg-query -W -f '${Version}' libwebkit2gtk-4.1-0"], { encoding: 'utf8' }).stdout,
  node: process.version,
  install_mb: {
    anoa_binary: +(statSync(ANOA).size / 2 ** 20).toFixed(1),
    // The system packages anoa-engine links against (GTK/GStreamer, which Firefox needs as well, are left out of both).
    anoa_webkitgtk_runtime: Math.round(spawnSync('sh', ['-c', "dpkg-query -W -f '${Installed-Size}\\n' libwebkit2gtk-4.1-0 libjavascriptcoregtk-4.1-0"], { encoding: 'utf8' })
      .stdout.trim().split('\n').reduce((a, k) => a + +k, 0) / 1024),
    camofox_node_modules: duMb(join(CAMOFOX, 'node_modules')),
    camoufox_browser: duMb('/root/.cache/camoufox'),
  },
};
log('meta', JSON.stringify(R.meta));

// cold start: spawn the server -> first snapshot of the fixture returned (browser launch, tab, navigation included)
{
  const a = [], c = [];
  for (let i = 0; i < N.cold; i++) {
    a.push(await anoa.start()); anoa.stop(); await sleep(300);
    c.push(await cf.start()); await cf.stop();
  }
  R.anoa.cold_start = stats(a); R.camofox.cold_start = stats(c);
  log('cold', R.anoa.cold_start.median_ms, R.camofox.cold_start.median_ms);
}

await anoa.start(); await cf.start();
try {
  R.anoa.processes = anoa.procs(); R.camofox.processes = cf.procs();
  for (const [label, url] of [['fixture', FIXTURE], ['real', REAL]]) {
    anoa.goto(url); await cf.goto(url);
    await sleep(500);
    R.anoa[`snapshot_${label}_cli`] = await timeN(N.snap, () => anoa.snapCli());
    R.anoa[`snapshot_${label}_mcp`] = await timeN(N.snap, () => anoa.snapMcp());
    R.camofox[`snapshot_${label}`] = await timeN(N.snap, () => cf.snapshot());
    R.anoa[`snapshot_${label}_chars`] = { interactive: anoa.snapCli().length, full: anoa.snapCliFull().length };
    R.camofox[`snapshot_${label}_chars`] = (await cf.snapshot()).length;
    R.camofox[`snapshot_${label}_fields`] = Object.fromEntries(Object.entries(cf.lastSnap).filter(([k]) => k !== 'snapshot'));
    log('snapshot', label, R.anoa[`snapshot_${label}_cli`].median_ms, R.anoa[`snapshot_${label}_mcp`].median_ms, R.camofox[`snapshot_${label}`].median_ms);
  }
  anoa.goto(FIXTURE); await cf.goto(FIXTURE); await sleep(1000);
  R.anoa.memory_mb = anoa.memory(); R.camofox.memory_mb = cf.memory();
  R.anoa.flow_cli = await timeN(N.flow, () => anoa.flowCli());
  R.anoa.flow_mcp = await timeN(N.flow, () => anoa.flowMcp());
  R.camofox.flow = await timeN(N.flow, () => cf.flow());
  log('flow', R.anoa.flow_cli.median_ms, R.anoa.flow_mcp.median_ms, R.camofox.flow.median_ms);
  R.anoa.signals = anoa.probe(); R.camofox.signals = await cf.probe();
} finally { anoa.stop(); await cf.stop(); site.terminate(); }

const json = JSON.stringify(R, null, 2);
if (OUT) writeFileSync(OUT, json);
console.log(json);
