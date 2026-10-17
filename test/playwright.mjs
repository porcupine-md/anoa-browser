// Playwright connectOverCDP check. usage: node playwright.mjs
import { spawn } from 'node:child_process';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';
import { chromium } from 'playwright-core';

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
  console.log('PLAYWRIGHT OK');
} finally {
  await browser?.close().catch(() => {});
  proc.kill();
}
