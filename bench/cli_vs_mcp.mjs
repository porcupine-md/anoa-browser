// Per-command latency of the four ways an agent reaches anoa-engine, against one browser and one page:
//   cli    a process per command (what a shell agent does)
//   exec   many commands on one connection (`anoa-engine exec -`), reported per command
//   stdio  MCP over stdio (`anoa-engine mcp`, as Claude Code / Codex / Cursor spawn it)
//   http   MCP over HTTP (POST /mcp on the browser's port)
// Each command alternates the four, N times after a warm-up, and reports median / p95 in ms.
//
//   node cli_vs_mcp.mjs [--n 30] [--out results.json]      (ANOA_BIN overrides ../build/anoa-engine)
import { spawn, spawnSync } from 'node:child_process';
import { mkdtempSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { Worker } from 'node:worker_threads';

const BIN = process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname;
const arg = (k, d) => (process.argv.includes(k) ? process.argv[process.argv.indexOf(k) + 1] : d);
const N = +arg('--n', 30), OUT = arg('--out', null);
const now = () => performance.now();
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });

// The fixture runs on its own thread: the CLI is driven with spawnSync, which blocks this one.
const links = Array.from({ length: 40 }, (_, i) => `<li><a href="/p${i}">Story number ${i} about something</a></li>`).join('');
const fields = Array.from({ length: 12 }, (_, i) => `<label>Field ${i} <input name=f${i}></label>`).join('');
const rows = Array.from({ length: 25 }, (_, i) => `<tr><td>Row ${i}</td><td>${i * 7}</td><td><button>Edit ${i}</button></td></tr>`).join('');
const HTML = `<!doctype html><title>Bench</title><h1>Bench fixture</h1>
<input id=q aria-label=Query><button id=go onclick="out.textContent='got '+q.value">Go</button><p id=out></p>
<ul>${links}</ul><form>${fields}</form><table>${rows}</table>`;
const site = new Worker(`const s = require('node:http').createServer((q, r) => { r.setHeader('content-type', 'text/html'); r.end(${JSON.stringify(HTML)}); });
  s.listen(0, '127.0.0.1', () => require('node:worker_threads').parentPort.postMessage(s.address().port));`, { eval: true });
const URL_ = `http://127.0.0.1:${await new Promise(r => site.once('message', r))}/`;

const PORT = await freePort();
const browser = spawn(BIN, ['--headless', '--port', String(PORT), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-'))}`], { stdio: 'ignore' });
const cliRaw = (args, input) => spawnSync(BIN, [...args, '--port', String(PORT)], { encoding: 'utf8', input });
while (cliRaw(['status']).status !== 0) await sleep(50);

// ---- the four surfaces, each taking (argv, tool, args) and throwing on failure
const cli = (argv) => { const r = cliRaw(argv); if (r.status !== 0) throw new Error(`cli ${argv.join(' ')}: ${r.stderr}`); return r.stdout; };
const quote = s => (/[\s"#]/.test(s) ? JSON.stringify(s) : s);
const execBatch = (argv, n) => { const r = cliRaw(['exec', '-'], `${argv.map(quote).join(' ')}\n`.repeat(n)); if (r.status !== 0) throw new Error(`exec ${argv.join(' ')}: ${r.stderr}`); };

const stdio = (() => {
  const p = spawn(BIN, ['mcp', '--port', String(PORT)], { stdio: ['pipe', 'pipe', 'ignore'] });
  let buf = '', id = 0; const waiting = new Map();
  p.stdout.on('data', d => { buf += d; for (let i; (i = buf.indexOf('\n')) >= 0;) { const m = JSON.parse(buf.slice(0, i)); buf = buf.slice(i + 1); waiting.get(m.id)?.(m); waiting.delete(m.id); } });
  const rpc = (method, params) => new Promise(res => { const my = ++id; waiting.set(my, res); p.stdin.write(JSON.stringify({ jsonrpc: '2.0', id: my, method, params }) + '\n'); });
  return { p, rpc, async call(tool, args) { const m = await rpc('tools/call', { name: tool, arguments: args }); if (m.error || m.result.isError) throw new Error(`stdio ${tool}: ${JSON.stringify(m.error ?? m.result.content)}`); return m.result.content[0].text; } };
})();
await stdio.rpc('initialize', { protocolVersion: '2025-06-18', capabilities: {}, clientInfo: { name: 'bench', version: '1' } });

const http = async (tool, args) => {
  const j = await (await fetch(`http://127.0.0.1:${PORT}/mcp`, { method: 'POST', headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: tool, arguments: args } }) })).json();
  if (j.error || j.result.isError) throw new Error(`http ${tool}: ${JSON.stringify(j.error ?? j.result.content)}`);
  return j.result.content[0].text;
};

// ---- the commands. `reset` puts the page back between runs where a command changes it.
const OPS = [
  { name: 'status', argv: ['status'], tool: 'browser_status', args: {} },
  { name: 'eval', argv: ['eval', '1+1'], tool: 'browser_eval', args: { expression: '1+1' } },
  { name: 'get text', argv: ['get', 'text', 'h1'], tool: 'browser_get', args: { what: 'text', target: 'h1' } },
  { name: 'snapshot -i', argv: ['snapshot', '-i'], tool: 'browser_snapshot', args: { interactive: true } },
  { name: 'snapshot', argv: ['snapshot'], tool: 'browser_snapshot', args: {} },
  { name: 'find role button', argv: ['find', 'role', 'button'], tool: 'browser_find', args: { by: 'role', value: 'button' } },
  { name: 'fill', argv: ['fill', '#q', 'hello'], tool: 'browser_fill', args: { target: '#q', text: 'hello' } },
  { name: 'click', argv: ['click', '#go'], tool: 'browser_click', args: { target: '#go' } },
  { name: 'press', argv: ['press', 'Tab'], tool: 'browser_press', args: { key: 'Tab' } },
  { name: 'scroll', argv: ['scroll', '--by', '10'], tool: 'browser_scroll', args: { by: 10 } },
  { name: 'cookies', argv: ['cookies'], tool: 'browser_cookies', args: {} },
  { name: 'open', argv: ['open', URL_], tool: 'browser_open', args: { url: URL_ } },
  { name: 'screenshot', argv: ['screenshot', join(tmpdir(), 'bench-shot.png')], tool: 'browser_screenshot', args: { path: join(tmpdir(), 'bench-shot.png') } },
];

const stats = xs => { const s = [...xs].sort((a, b) => a - b), q = p => s[Math.min(s.length - 1, Math.floor(p * s.length))];
  return { median_ms: +q(0.5).toFixed(2), p95_ms: +q(0.95).toFixed(2) }; };

const results = {};
cli(['open', URL_]);
for (const op of OPS) {
  const t = { cli: [], stdio: [], http: [] };
  // warm-up on every surface
  cli(op.argv); await stdio.call(op.tool, op.args); await http(op.tool, op.args);
  for (let i = 0; i < N; i++) {
    let t0 = now(); cli(op.argv); t.cli.push(now() - t0);
    t0 = now(); await stdio.call(op.tool, op.args); t.stdio.push(now() - t0);
    t0 = now(); await http(op.tool, op.args); t.http.push(now() - t0);
  }
  // exec: one batch of N, per command
  const e0 = now(); execBatch(op.argv, N); const execPer = (now() - e0) / N;
  results[op.name] = { cli: stats(t.cli), exec: { median_ms: +execPer.toFixed(2), p95_ms: null }, stdio: stats(t.stdio), http: stats(t.http) };
  const r = results[op.name];
  console.error(`${op.name.padEnd(18)} cli ${String(r.cli.median_ms).padStart(7)}  exec ${String(r.exec.median_ms).padStart(7)}  stdio ${String(r.stdio.median_ms).padStart(7)}  http ${String(r.http.median_ms).padStart(7)}`);
}

// A five-step agent flow, end to end, per surface.
const flow = [['open', URL_], ['snapshot', '-i'], ['fill', '#q', 'hello'], ['click', '#go'], ['get', 'text', '#out']];
const flowTools = [['browser_open', { url: URL_ }], ['browser_snapshot', { interactive: true }], ['browser_fill', { target: '#q', text: 'hello' }],
  ['browser_click', { target: '#go' }], ['browser_get', { what: 'text', target: '#out' }]];
const ft = { cli: [], exec: [], stdio: [], http: [] };
for (let i = 0; i < Math.max(10, N / 2); i++) {
  let t0 = now(); for (const a of flow) cli(a); ft.cli.push(now() - t0);
  t0 = now(); { const r = cliRaw(['exec', '-'], flow.map(a => a.map(quote).join(' ')).join('\n') + '\n'); if (r.status !== 0) throw new Error(r.stderr); } ft.exec.push(now() - t0);
  t0 = now(); for (const [tool, args] of flowTools) await stdio.call(tool, args); ft.stdio.push(now() - t0);
  t0 = now(); for (const [tool, args] of flowTools) await http(tool, args); ft.http.push(now() - t0);
}
results['flow (5 steps)'] = { cli: stats(ft.cli), exec: stats(ft.exec), stdio: stats(ft.stdio), http: stats(ft.http) };
const f = results['flow (5 steps)'];
console.error(`${'flow (5 steps)'.padEnd(18)} cli ${String(f.cli.median_ms).padStart(7)}  exec ${String(f.exec.median_ms).padStart(7)}  stdio ${String(f.stdio.median_ms).padStart(7)}  http ${String(f.http.median_ms).padStart(7)}`);

stdio.p.kill(); browser.kill('SIGKILL'); site.terminate();
const out = { meta: { date: new Date().toISOString(), platform: process.platform, arch: process.arch, n: N,
  version: spawnSync(BIN, ['--version'], { encoding: 'utf8' }).stdout.trim() }, results };
if (OUT) writeFileSync(OUT, JSON.stringify(out, null, 2));
