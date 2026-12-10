// End-to-end check: drives anoa-engine with Puppeteer over CDP.
// usage: node smoke.mjs   (expects ../build/anoa-engine (or $ANOA_BIN))
import { spawn } from 'node:child_process';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import http from 'node:http';
import assert from 'node:assert/strict';
import puppeteer from 'puppeteer-core';

const page1 = `<!doctype html><title>Hello anoa-engine</title>
<input id=name><button id=btn onclick="document.querySelector('#out').textContent = 'hi ' + document.querySelector('#name').value">go</button>
<p id=out></p><a id=next href="/two">next</a>`;
const server = http.createServer((req, res) => {
  res.setHeader('content-type', 'text/html');
  if (req.url === '/two') return res.end('<title>Two</title><h1>two</h1>');
  res.setHeader('set-cookie', 'sid=abc; Path=/');
  res.end(page1);
}).listen(0, '127.0.0.1');
await new Promise(r => server.once('listening', r));
const base = `http://127.0.0.1:${server.address().port}`;

const proc = spawn(process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname, ['--remote-debugging-port=0', `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-'))}`, ...(process.env.ANOA_HEADLESS ? ['--headless'] : [])], { stdio: ['ignore', 'ignore', 'pipe'] });
const ws = await new Promise((resolve, reject) => {
  proc.stderr.on('data', d => { const m = /DevTools listening on (ws:\/\/\S+)/.exec(String(d)); if (m) resolve(m[1]); });
  setTimeout(() => reject(new Error('no DevTools line')), 10000);
});

const step = async (name, fn) => { const t = Date.now(); await fn(); console.log(`ok  ${name} (${Date.now() - t}ms)`); };
let browser;
try {
  browser = await puppeteer.connect({ browserWSEndpoint: ws, defaultViewport: { width: 900, height: 600 } });
  const version = await browser.version();
  console.log('connected:', version);
  // Use the initial tab.
  const page = (await browser.pages())[0] ?? await browser.newPage();
  await page.setViewport({ width: 900, height: 600 });

  await step('goto + response status', async () => {
    const res = await page.goto(base + '/');
    assert.equal(res?.status(), 200);
  });
  await step('title / evaluate', async () => {
    assert.equal(await page.title(), 'Hello anoa-engine');
    assert.equal(await page.evaluate(() => 1 + 2), 3);
    assert.equal(await page.evaluate('[1,2,3].length'), 3);
    assert.deepEqual(await page.evaluate(() => ({ a: [1, 'x'], b: null })), { a: [1, 'x'], b: null });
  });
  await step('type + click (native input)', async () => {
    await page.type('#name', 'eka');
    await page.click('#btn');
    assert.equal(await page.$eval('#out', e => e.textContent), 'hi eka');
  });
  await step('console event', async () => {
    const msg = new Promise(r => page.once('console', m => r(m.text())));
    await page.evaluate(() => console.log('from page', 42));
    assert.equal(await msg, 'from page 42');
  });
  await step('exposeFunction (binding)', async () => {
    await page.exposeFunction('twice', x => x * 2);
    assert.equal(await page.evaluate(() => globalThis.twice(21)), 42);
  });
  await step('dialog', async () => {
    page.once('dialog', d => d.accept('yes'));
    assert.equal(await page.evaluate(() => prompt('q?')), 'yes');
  });
  await step('cookies', async () => {
    const cookies = await page.cookies();
    assert.ok(cookies.some(c => c.name === 'sid' && c.value === 'abc'));
  });
  await step('click link -> navigation', async () => {
    await Promise.all([page.waitForNavigation(), page.click('#next')]);
    assert.equal(await page.title(), 'Two');
  });
  await step('goBack', async () => {
    await page.goBack();
    assert.equal(await page.title(), 'Hello anoa-engine');
  });
  await step('screenshot', async () => {
    const png = await page.screenshot();
    assert.equal(png.subarray(1, 4).toString(), 'PNG');
    const el = await (await page.$('#btn')).screenshot();
    assert.ok(el.length > 100);
    // A JPEG request has to come back as JPEG (macOS used to hand back PNG: the async snapshot handler read a
    // dangling format string).
    const jpg = await page.screenshot({ type: 'jpeg', quality: 60 });
    assert.equal(Buffer.from(jpg).subarray(0, 3).toString('hex'), 'ffd8ff', 'jpeg screenshot is not a JPEG');
  });
  await step('pdf', async () => {
    const pdf = await page.pdf();
    assert.equal(Buffer.from(pdf).subarray(0, 4).toString(), '%PDF');
  });
  await step('exception from evaluate', async () => {
    await assert.rejects(page.evaluate(() => { throw new Error('boom'); }), /boom/);
  });
  await step('net error', async () => {
    const tmp = http.createServer().listen(0, '127.0.0.1');
    await new Promise(r => tmp.once('listening', r));
    const closed = tmp.address().port;
    await new Promise(r => tmp.close(r));
    await assert.rejects(page.goto(`http://127.0.0.1:${closed}/`), /ERR_CONNECTION_REFUSED/);
  });
  await step('second page + close', async () => {
    const p2 = await browser.newPage();
    await p2.goto(base + '/two');
    assert.equal(await p2.$eval('h1', e => e.textContent), 'two');
    await p2.close();
  });
  console.log('ALL OK');
} finally {
  await browser?.disconnect().catch(() => {});
  proc.kill();
  server.close();
}
