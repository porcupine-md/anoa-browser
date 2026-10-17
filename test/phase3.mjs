// Phase 3 e2e: downloads, full-page screenshots, geolocation, extra headers, isolated tabs.
// usage: node phase3.mjs   (ANOA_BIN overrides ../build/anoa-engine; ANOA_HEADLESS=0 to watch it)
import { spawn } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync } from 'node:fs';
import http from 'node:http';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';
import puppeteer from 'puppeteer-core';

const bin = process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname;
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const step = async (name, fn) => { const t = Date.now(); await fn(); console.log(`ok  ${name} (${Date.now() - t}ms)`); };
const pngSize = buf => ({ w: buf.readUInt32BE(16), h: buf.readUInt32BE(20) });

let lastHeaders = {};
const server = http.createServer((req, res) => {
  lastHeaders = req.headers;
  if (req.url === '/file.bin') {
    res.writeHead(200, { 'Content-Type': 'application/octet-stream', 'Content-Disposition': 'attachment; filename="report.bin"' });
    return res.end(Buffer.alloc(4096, 7));
  }
  if (req.url === '/tall') {
    res.writeHead(200, { 'Content-Type': 'text/html' });
    return res.end('<!doctype html><title>tall</title><body style="margin:0"><div style="height:3000px;background:linear-gradient(red,blue)"></div>');
  }
  res.writeHead(200, { 'Content-Type': 'text/html' });
  res.end('<!doctype html><title>p3</title><a id=dl href="/file.bin">get the file</a>');
}).listen(0, '127.0.0.1');
await new Promise(r => server.once('listening', r));
const base = `http://127.0.0.1:${server.address().port}`;

const port = await freePort();
const downloads = mkdtempSync(join(tmpdir(), 'anoa-dl-'));
const browser = spawn(bin, [...(process.env.ANOA_HEADLESS === '0' ? [] : ['--headless']), '--port', String(port),
                            `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-'))}`, `--download-dir=${downloads}`],
                      { stdio: ['ignore', 'ignore', 'pipe'] });
await new Promise(r => browser.stderr.on('data', d => /DevTools listening/.test(String(d)) && r()));
// Async: the fixture server lives in this process, and a blocking spawn would starve it.
const anoa = (...args) => new Promise(resolve => {
  const c = spawn(bin, [...args, '--port', String(port)]);
  let out = '', err = '';
  c.stdout.on('data', d => (out += d));
  c.stderr.on('data', d => (err += d));
  c.on('close', code => resolve({ code, out: out.trim(), err: err.trim() }));
});

try {
  await step('a download lands in --download-dir and is reported', async () => {
    assert.equal((await anoa('open', base + '/')).code, 0);
    assert.equal((await anoa('click', '#dl')).code, 0);
    const waited = await anoa('wait', '--download', '--timeout', '10000');
    assert.equal(waited.code, 0, waited.err);
    let list = [];
    for (let i = 0; i < 50; i++) {
      list = JSON.parse((await anoa('downloads', '--json')).out);
      if (list.some(d => d.state === 'completed')) break;
      await new Promise(r => setTimeout(r, 100));
    }
    const d = list.find(x => x.state === 'completed');
    assert.ok(d, JSON.stringify(list));
    assert.ok(d.path.startsWith(downloads) && d.path.endsWith('report.bin'), d.path);
    assert.ok(existsSync(d.path));
    assert.equal(readFileSync(d.path).length, 4096);
    assert.match((await anoa('downloads')).out, /completed\s+.*report\.bin/);
  });

  await step('screenshot --full captures beyond the viewport', async () => {
    await anoa('open', base + '/tall');
    await anoa('set', 'viewport', '800', '600');
    const dir = mkdtempSync(join(tmpdir(), 'anoa-shot-'));
    assert.equal((await anoa('screenshot', join(dir, 'view.png'))).code, 0);
    assert.equal((await anoa('screenshot', '--full', join(dir, 'full.png'))).code, 0);
    const view = pngSize(readFileSync(join(dir, 'view.png'))), full = pngSize(readFileSync(join(dir, 'full.png')));
    assert.equal(view.h, 600);
    assert.equal(full.h, 3000, `full page is ${full.w}x${full.h}`);
    assert.equal((await anoa('eval', 'innerHeight')).out, '600', 'the viewport was not restored');
  });

  await step('puppeteer fullPage screenshot', async () => {
    const b = await puppeteer.connect({ browserURL: `http://127.0.0.1:${port}`, defaultViewport: null });
    const page = (await b.pages())[0];
    await page.setViewport({ width: 800, height: 600, deviceScaleFactor: 1 });
    await page.goto(base + '/tall');
    const png = Buffer.from(await page.screenshot({ fullPage: true }));
    assert.equal(pngSize(png).h, 3000);
    await b.disconnect();
  });

  await step('set geo answers navigator.geolocation', async () => {
    await anoa('open', base + '/');
    assert.equal((await anoa('set', 'geo', '-6.2', '106.8')).code, 0);
    const pos = await anoa('eval', 'new Promise(r => navigator.geolocation.getCurrentPosition(p => r(p.coords.latitude + "," + p.coords.longitude)))');
    assert.equal(pos.out, '-6.2,106.8', pos.err);
  });

  await step('set headers reach the server on navigation', async () => {
    assert.equal((await anoa('set', 'headers', '{"X-Anoa-Test":"yes"}')).code, 0);
    await anoa('open', base + '/');
    assert.equal(lastHeaders['x-anoa-test'], 'yes');
  });

  await step('an isolated tab has its own cookies', async () => {
    await anoa('open', base + '/');
    await anoa('cookies', 'set', 'shared', '1');
    const iso = await anoa('tab', 'new', base + '/', '--isolated', '--name', 'iso');
    assert.equal(iso.code, 0, iso.err);
    await anoa('--tab', 'iso', 'wait', '--load');
    assert.doesNotMatch((await anoa('--tab', 'iso', 'cookies')).out, /shared=1/);
    assert.match((await anoa('cookies')).out, /shared=1/);
    await anoa('tab', 'close', 'iso');
  });
} finally {
  browser.kill();
  server.close();
}
console.log('PHASE3 OK');
