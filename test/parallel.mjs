// Parallel MCP tool calls, as an agent host sends them (several tool calls in one turn, one per tab).
//
// Calls on different tabs run side by side and each answers about its own tab; calls on one tab queue rather than
// being refused; over stdio every reply comes back, matched by id, whatever order they finish in.
//
// usage: node parallel.mjs   (ANOA_BIN overrides ../build/anoa-engine)
import { spawn } from 'node:child_process';
import { createServer as httpServer } from 'node:http';
import { createServer } from 'node:net';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';

const BIN = process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname;
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const step = async (name, fn) => { const t = Date.now(); await fn(); console.log(`ok  ${name} (${Date.now() - t}ms)`); };

// Three pages that say who they are.
const site = httpServer((q, r) => {
  const n = q.url.slice(1) || 'home';
  r.setHeader('content-type', 'text/html');
  r.end(`<!doctype html><title>page-${n}</title><h1>${n}</h1>${'<a href="#">link</a>'.repeat(5)}`);
});
await new Promise(r => site.listen(0, '127.0.0.1', r));
const URL_ = n => `http://127.0.0.1:${site.address().port}/${n}`;

const PORT = await freePort();
const browser = spawn(BIN, ['--headless', '--quiet', '--port', String(PORT), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-par-'))}`], { stdio: 'ignore' });
// Ready once the first page target is up, not just the HTTP server (Linux opens the window a beat later).
for (;;) { try { if ((await (await fetch(`http://127.0.0.1:${PORT}/json/list`)).json()).some(t => t.type === 'page')) break; } catch {} await sleep(50); }

let rid = 0;
const http = async (name, args = {}) => {
  const j = await (await fetch(`http://127.0.0.1:${PORT}/mcp`, { method: 'POST', headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ jsonrpc: '2.0', id: ++rid, method: 'tools/call', params: { name, arguments: args } }) })).json();
  if (j.error) throw new Error(`${name}: ${j.error.message}`);
  if (j.result.isError) throw new Error(`${name}: ${j.result.content[0].text}`);
  return j.result.content[0].text;
};

const tabs = ['red', 'green', 'blue'];
try {
  await step('three named tabs', async () => {
    for (const t of tabs) assert.equal((await http('browser_tab', { action: 'new', target: URL_(t), name: t })).trim(), t);
  });

  await step('MCP over HTTP: nine calls at once on three tabs all succeed, each about its own tab', async () => {
    const calls = tabs.flatMap(t => [
      http('browser_get', { what: 'title', tab: t }).then(v => assert.equal(v, `page-${t}`, `title of ${t}`)),
      http('browser_snapshot', { interactive: true, tab: t }).then(v => assert.match(v, new RegExp(`^page-${t}\\n`), `snapshot of ${t}`)),
      http('browser_eval', { expression: 'document.querySelector("h1").textContent', tab: t }).then(v => assert.equal(v, t, `eval in ${t}`)),
    ]);
    await Promise.all(calls);
  });

  await step('MCP over HTTP: calls at once on one tab queue (none refused) and all run', async () => {
    await http('browser_eval', { expression: 'window.__n = 0', tab: 'red' });
    const rs = await Promise.all(Array.from({ length: 8 }, () => http('browser_eval', { expression: 'window.__n = window.__n + 1', tab: 'red' })));
    assert.equal(rs.length, 8);
    assert.equal(await http('browser_eval', { expression: 'window.__n', tab: 'red' }), '8');
  });

  await step('MCP over stdio: parallel requests all answered, matched by id', async () => {
    const p = spawn(BIN, ['mcp', '--port', String(PORT)], { stdio: ['pipe', 'pipe', 'ignore'] });
    let buf = '';
    const replies = new Map();
    p.stdout.on('data', d => {
      buf += d;
      for (let i; (i = buf.indexOf('\n')) >= 0;) { const m = JSON.parse(buf.slice(0, i)); buf = buf.slice(i + 1); replies.set(m.id, m); }
    });
    const send = (id, method, params) => p.stdin.write(JSON.stringify({ jsonrpc: '2.0', id, method, params }) + '\n');
    send(1, 'initialize', { protocolVersion: '2025-06-18', capabilities: {}, clientInfo: { name: 'par', version: '1' } });
    const want = {};
    let id = 10;
    for (const t of tabs) for (let k = 0; k < 3; k++) {
      want[++id] = t;
      send(id, 'tools/call', { name: 'browser_get', arguments: { what: 'title', tab: t } });
    }
    const end = Date.now() + 20000;
    while (replies.size < Object.keys(want).length + 1 && Date.now() < end) await sleep(20);
    for (const [k, t] of Object.entries(want)) {
      const m = replies.get(+k);
      assert.ok(m, `no reply to request ${k}`);
      assert.ok(!m.error && !m.result.isError, `request ${k}: ${JSON.stringify(m.error ?? m.result)}`);
      assert.equal(m.result.content[0].text, `page-${t}`, `request ${k} answered for the wrong tab`);
    }
    p.stdin.end();
  });

  await step('closing the tabs', async () => {
    await Promise.all(tabs.map(t => http('browser_tab', { action: 'close', target: t })));
    const list = await http('browser_tab', { action: 'list' });
    for (const t of tabs) assert.doesNotMatch(list, new RegExp(` ${t} `));
  });
} finally {
  browser.kill('SIGKILL');
  site.close();
}
console.log('PARALLEL OK');
process.exit(0);
