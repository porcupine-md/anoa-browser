// Phase 0 e2e: agent transports (in-process + WebSocket) and --auth-token.
// usage: node transport.mjs   (ANOA_BIN overrides ../build/anoa)
import { spawn } from 'node:child_process';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';
import puppeteer from 'puppeteer-core';

const bin = process.env.ANOA_BIN ?? new URL('../build/anoa', import.meta.url).pathname;
const profile = () => `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-'))}`;

function launch(args) {
  const proc = spawn(bin, [...args, profile()], { stdio: ['ignore', 'ignore', 'pipe'] });
  let log = '';
  proc.stderr.on('data', d => (log += d));
  const exited = new Promise(r => proc.on('exit', code => r(code)));
  const port = new Promise((resolve, reject) => {
    proc.stderr.on('data', () => { const m = /127\.0\.0\.1:(\d+)/.exec(log); if (m) resolve(+m[1]); });
    exited.then(() => reject(new Error('exited early:\n' + log)));
  });
  return { proc, exited, port, log: () => log };
}

const step = async (name, fn) => { const t = Date.now(); await fn(); console.log(`ok  ${name} (${Date.now() - t}ms)`); };

await step('self-test: in-process + websocket transports, token check', async () => {
  const b = launch(['--headless', '--self-test', '--auth-token=secret']);
  const timer = setTimeout(() => b.proc.kill(), 60000);
  const code = await b.exited;
  clearTimeout(timer);
  assert.equal(code, 0, b.log());
  assert.match(b.log(), /SELF-TEST OK/);
});

await step('--auth-token guards /json and the WebSocket', async () => {
  const b = launch(['--headless', '--remote-debugging-port=0', '--auth-token=s3cret']);
  try {
    const port = await b.port;
    const base = `http://127.0.0.1:${port}`;
    // Every body is read before the next request: undici mishandles an unread one when the server closes
    // (macOS: "other side closed" on the next fetch; Windows: assert(!this.paused)).
    const status = async (url, init) => { const r = await fetch(url, init); await r.arrayBuffer(); return r.status; };
    assert.equal(await status(`${base}/json/version`), 401);
    assert.equal(await status(`${base}/json/version`, { headers: { authorization: 'Bearer wrong' } }), 401);
    const ok = await fetch(`${base}/json/version`, { headers: { authorization: 'Bearer s3cret' } });
    assert.equal(ok.status, 200);
    const { webSocketDebuggerUrl } = await ok.json();
    assert.equal(await status(`${base}/json/list?token=s3cret`), 200);
    await assert.rejects(puppeteer.connect({ browserWSEndpoint: webSocketDebuggerUrl }));
    const browser = await puppeteer.connect({ browserWSEndpoint: webSocketDebuggerUrl, headers: { authorization: 'Bearer s3cret' } });
    const page = (await browser.pages())[0];
    assert.equal(await page.evaluate(() => 1 + 1), 2);
    await browser.disconnect();
  } finally {
    b.proc.kill();
  }
});

await step('--auth-token=auto prints a generated token', async () => {
  const b = launch(['--headless', '--remote-debugging-port=0', '--auth-token=auto']);
  try {
    const port = await b.port;
    await new Promise(r => setTimeout(r, 200));
    const token = /^ {2}token {2}(\S+)/m.exec(b.log())?.[1];   // the startup banner's token line
    assert.ok(token && token.length >= 16, b.log());
    assert.equal((await fetch(`http://127.0.0.1:${port}/json/version?token=${token}`)).status, 200);
  } finally {
    b.proc.kill();
  }
});

console.log('TRANSPORT OK');
