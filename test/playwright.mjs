// Playwright connectOverCDP check. usage: node playwright.mjs
import { spawn } from 'node:child_process';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { chromium } from 'playwright-core';

// A real origin for fetch (the Network events for fetch/XHR come from the page and must make sense to Playwright).
const site = createServer((q, r) => { if (q.url === '/api') { r.setHeader('content-type', 'application/json'); return r.end('{"ok":1}'); } r.setHeader('content-type', 'text/html'); r.end('<title>net</title>'); });
await new Promise(r => site.listen(0, '127.0.0.1', r));

const proc = spawn(process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname, ['--remote-debugging-port=0', `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-'))}`, ...(process.env.ANOA_HEADLESS ? ['--headless'] : [])], { stdio: ['ignore', 'ignore', 'pipe'] });
const port = await new Promise(r => proc.stderr.on('data', d => { const m = /127\.0\.0\.1:(\d+)/.exec(String(d)); if (m) r(m[1]); }));
let browser;
try {
  browser = await chromium.connectOverCDP(`http://127.0.0.1:${port}`);
  const ctx = browser.contexts()[0];
  const page = ctx.pages()[0] ?? await ctx.newPage();
  await page.goto('data:text/html,<title>pw</title><input id=a><button onclick="document.title=document.querySelector(\'input\').value">b</button>');
  assert.equal(await page.title(), 'pw');
  await page.fill('#a', 'from playwright');
  await page.click('button');
  assert.equal(await page.title(), 'from playwright');
  assert.equal(await page.evaluate(() => 6 * 7), 42);
  assert.equal(await page.locator('button').textContent(), 'b');
  const shot = await page.screenshot();
  assert.ok(shot.length > 100);
  // fetch through Playwright's network model: request, response, finished.
  await page.goto(`http://127.0.0.1:${site.address().port}/`);
  const seen = [];
  page.on('request', r => seen.push('request ' + new URL(r.url()).pathname));
  page.on('requestfinished', r => seen.push('finished ' + new URL(r.url()).pathname));
  const [resp] = await Promise.all([page.waitForResponse(r => r.url().endsWith('/api')), page.evaluate(() => fetch('/api').then(r => r.json()))]);
  assert.equal(resp.status(), 200);
  assert.equal(resp.request().resourceType(), 'fetch');
  await page.waitForTimeout(200);
  assert.ok(seen.includes('request /api') && seen.includes('finished /api'), seen.join(', '));
  console.log('PLAYWRIGHT OK');
} finally {
  await browser?.close().catch(() => {});
  proc.kill();
  site.close();
}
