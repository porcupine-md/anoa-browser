// Phase 2 e2e: `anoa-engine mcp` over stdio, as an agent host (Claude Code, Codex, Cursor) runs it.
//   1. nothing listening -> it starts a headless browser in-process, and shell commands reach the same browser
//   2. a browser already running -> it attaches to it
// usage: node mcp_stdio.mjs   (ANOA_BIN overrides ../build/anoa-engine)
import { spawn, spawnSync } from 'node:child_process';
import { mkdtempSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';

const bin = process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname;
const profile = () => `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-'))}`;
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const step = async (name, fn) => { const t = Date.now(); await fn(); console.log(`ok  ${name} (${Date.now() - t}ms)`); };

/** A JSON-RPC client over a child's stdin/stdout, newline-delimited. */
function mcpProcess(args) {
  const proc = spawn(bin, ['mcp', ...args, profile()], { stdio: ['pipe', 'pipe', 'pipe'] });
  let buf = '', log = '', id = 0;
  const waiting = new Map();
  proc.stdout.on('data', d => {
    buf += d;
    for (let i; (i = buf.indexOf('\n')) >= 0;) {
      const line = buf.slice(0, i); buf = buf.slice(i + 1);
      if (!line.trim()) continue;
      const msg = JSON.parse(line);   // stdout must carry nothing but JSON-RPC
      waiting.get(msg.id)?.(msg);
      waiting.delete(msg.id);
    }
  });
  proc.stderr.on('data', d => (log += d));
  const request = (method, params = {}) => new Promise((resolve, reject) => {
    const myId = ++id;
    const timer = setTimeout(() => reject(new Error(`${method} timed out\n${log}`)), 30000);
    waiting.set(myId, m => { clearTimeout(timer); resolve(m); });
    proc.stdin.write(JSON.stringify({ jsonrpc: '2.0', id: myId, method, params }) + '\n');
  });
  const tool = async (name, args = {}) => {
    const r = await request('tools/call', { name, arguments: args });
    if (r.error) throw new Error(`${name}: ${r.error.message}`);
    return { ok: !r.result.isError, text: r.result.content[0].text };
  };
  const exited = new Promise(r => proc.on('exit', r));
  return { proc, request, tool, exited, log: () => log };
}

const cli = (port, ...args) => {
  const r = spawnSync(bin, [...args, '--port', String(port)], { encoding: 'utf8' });
  return { code: r.status, out: (r.stdout || '').trim(), err: (r.stderr || '').trim() };
};

const PAGE = 'data:text/html,<title>stdio</title><input id=q placeholder=Query><button onclick="document.title=q.value">Go</button>';

await step('stdio mcp starts its own headless browser when none is listening', async () => {
  const port = await freePort();
  const m = mcpProcess(['--port', String(port)]);
  try {
    const init = await m.request('initialize', { protocolVersion: '2025-06-18', capabilities: {}, clientInfo: { name: 'e2e', version: '1' } });
    assert.equal(init.result.serverInfo.name, 'anoa-engine');
    m.proc.stdin.write(JSON.stringify({ jsonrpc: '2.0', method: 'notifications/initialized' }) + '\n');
    const list = await m.request('tools/list');
    assert.ok(list.result.tools.some(t => t.name === 'browser_snapshot'));

    assert.equal((await m.tool('browser_open', { url: PAGE })).ok, true);
    const snap = await m.tool('browser_snapshot', { interactive: true });
    assert.match(snap.text, /@e1\s+textbox\s+Query/);
    assert.equal((await m.tool('browser_fill', { target: '@e1', text: 'from-mcp' })).ok, true);
    assert.equal((await m.tool('browser_click', { target: '@e2' })).ok, true);
    assert.equal((await m.tool('browser_get', { what: 'title' })).text, 'from-mcp');

    // The same browser is reachable from a shell while the agent holds it.
    assert.equal(cli(port, 'get', 'title').out, 'from-mcp');

    const failing = await m.tool('browser_click', { target: '#nope' });
    assert.equal(failing.ok, false);
    assert.match(failing.text, /no element/);

    const res = await m.request('resources/read', { uri: 'anoa://skills/core' });
    assert.match(res.result.contents[0].text, /Driving a browser/);
  } finally {
    m.proc.stdin.end();   // the host closing stdin takes the browser with it
    const code = await Promise.race([m.exited, new Promise(r => setTimeout(() => r('timeout'), 10000))]);
    if (code === 'timeout') m.proc.kill('SIGKILL');
    assert.notEqual(code, 'timeout', 'mcp did not exit when stdin closed');
  }
  assert.equal(cli(port, 'status').code, 3, 'the in-process browser outlived the mcp server');
});

await step('stdio mcp attaches to a browser that is already running', async () => {
  const port = await freePort();
  const browser = spawn(bin, ['--headless', '--port', String(port), profile()], { stdio: ['ignore', 'ignore', 'pipe'] });
  await new Promise(r => browser.stderr.on('data', d => /DevTools listening/.test(String(d)) && r()));
  const m = mcpProcess(['--port', String(port)]);
  try {
    cli(port, 'open', 'data:text/html,<title>from-cli</title>hello');
    assert.equal((await m.tool('browser_get', { what: 'title' })).text, 'from-cli');
    assert.equal((await m.tool('browser_eval', { expression: '6 * 7' })).text, '42');
  } finally {
    m.proc.stdin.end();
    await m.exited;
  }
  assert.equal(cli(port, 'status').code, 0, 'an attached mcp must leave the browser running');
  browser.kill();
});

console.log('MCP STDIO OK');
