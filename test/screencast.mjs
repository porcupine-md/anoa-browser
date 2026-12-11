// Phase 1 e2e (docs/plans/2026-10-18-2309-remote-view-inspect.md): CDP screencast, as a raw CDP client sees it.
//
// Frames arrive in the format and size asked for, the right way up; no ack means no next frame; a CSS
// animation run by the compositor is in the stream (WebKit's snapshot alone would freeze it); an idle page
// sends nothing; a DOM change, a click or a scroll brings a frame at once with the right metadata; two clients
// both get frames; a navigation does not end the stream; stopScreencast does.
//
// usage: node screencast.mjs   (ANOA_BIN overrides ../build/anoa; ANOA_HEADLESS=0 runs windowed)
import { spawn } from 'node:child_process';
import { createServer as httpServer } from 'node:http';
import { createServer } from 'node:net';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { inflateSync } from 'node:zlib';
import assert from 'node:assert/strict';

const BIN = process.env.ANOA_BIN ?? new URL('../build/anoa', import.meta.url).pathname;
const HEADLESS = process.env.ANOA_HEADLESS !== '0';
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const step = async (name, fn) => { const t = Date.now(); await fn(); console.log(`ok  ${name} (${Date.now() - t}ms)`); };

// ---- fixture pages
const pages = {
  '/halves': '<!doctype html><style>html,body{margin:0;height:100%}div{height:50vh}</style><div style="background:#f00"></div><div style="background:#00f"></div>',
  '/still': '<!doctype html><title>still</title><h1 id=h>Still page</h1><button id=b onclick="h.textContent=\'clicked\'" style="font-size:40px">Click</button><div style="height:3000px"></div>',
  // Changes every frame through JavaScript, which every capture path sees (unlike a compositor animation).
  '/tick': '<!doctype html><title>tick</title><p id=n style="font:60px system-ui"></p><script>let i=0;(function f(){n.textContent=++i;requestAnimationFrame(f)})()</script>',
  '/input': '<!doctype html><title>input</title><input id=email placeholder=email style="font-size:28px;width:400px;margin:40px">',
  '/spin': '<!doctype html><style>@keyframes s{to{transform:rotate(360deg)}}.x{width:200px;height:200px;margin:40px;background:linear-gradient(90deg,#f00,#00f);animation:s 1s linear infinite}</style><div class=x></div>',
};
const site = httpServer((q, r) => { r.setHeader('content-type', 'text/html'); r.end(pages[q.url] ?? 'nope'); });
await new Promise(r => site.listen(0, '127.0.0.1', r));
const URL_ = p => `http://127.0.0.1:${site.address().port}${p}`;

// ---- a tiny PNG decoder (8-bit RGB/RGBA, all filters): enough to check what is where in a frame
function decodePng(buf) {
  let p = 8, w, h, ct; const idat = [];
  while (p < buf.length) {
    const len = buf.readUInt32BE(p), type = buf.toString('ascii', p + 4, p + 8), d = buf.subarray(p + 8, p + 8 + len);
    if (type === 'IHDR') { w = d.readUInt32BE(0); h = d.readUInt32BE(4); ct = d[9]; assert.equal(d[8], 8, 'bit depth'); }
    if (type === 'IDAT') idat.push(d);
    p += 12 + len;
  }
  const bpp = ct === 6 ? 4 : 3, raw = inflateSync(Buffer.concat(idat)), stride = w * bpp, out = Buffer.alloc(h * stride);
  for (let y = 0; y < h; y++) {
    const f = raw[y * (stride + 1)], line = raw.subarray(y * (stride + 1) + 1, (y + 1) * (stride + 1));
    for (let x = 0; x < stride; x++) {
      const a = x >= bpp ? out[y * stride + x - bpp] : 0, b = y ? out[(y - 1) * stride + x] : 0, c = x >= bpp && y ? out[(y - 1) * stride + x - bpp] : 0;
      const pa = Math.abs(b - c), pb = Math.abs(a - c), pc = Math.abs(a + b - 2 * c);
      const pred = [0, a, b, (a + b) >> 1, pa <= pb && pa <= pc ? a : pb <= pc ? b : c][f];
      out[y * stride + x] = (line[x] + pred) & 255;
    }
  }
  return { w, h, px: (x, y) => [...out.subarray(y * stride + x * bpp, y * stride + x * bpp + 3)] };
}
const jpegSize = buf => {   // SOF0/SOF2 marker carries height then width
  for (let p = 2; p < buf.length;) {
    const m = buf[p + 1], len = buf.readUInt16BE(p + 2);
    if (m === 0xc0 || m === 0xc2) return { h: buf.readUInt16BE(p + 5), w: buf.readUInt16BE(p + 7) };
    p += 2 + len;
  }
};

// ---- browser + raw CDP clients
const PORT = await freePort();
const browser = spawn(BIN, [...(HEADLESS ? ['--headless'] : []), '--port', String(PORT), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-cast-'))}`], { stdio: 'ignore' });
let target;
for (;;) { try { target = (await (await fetch(`http://127.0.0.1:${PORT}/json/list`)).json()).find(t => t.type === 'page'); if (target) break; } catch {} await sleep(50); }

async function client() {
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((r, j) => { ws.addEventListener('open', r, { once: true }); ws.addEventListener('error', j, { once: true }); });
  // `frames` keeps every frame (for counting); `queue` holds the ones nextFrame() has not handed out yet, so a
  // frame that lands before the test asks for it is not lost.
  let id = 0; const waiting = new Map(), frames = [], queue = [];
  let onFrame = null;
  ws.addEventListener('message', e => {
    const m = JSON.parse(e.data);
    if (m.id) { waiting.get(m.id)?.(m); waiting.delete(m.id); }
    else if (m.method === 'Page.screencastFrame') { frames.push(m.params); if (onFrame) onFrame(m.params); else queue.push(m.params); }
  });
  const call = (method, params = {}) => new Promise((res, rej) => {
    const my = ++id; waiting.set(my, m => (m.error ? rej(new Error(`${method}: ${m.error.message}`)) : res(m.result)));
    ws.send(JSON.stringify({ id: my, method, params }));
  });
  const nextFrame = (ms = 3000, label = '') => new Promise((res, rej) => {
    if (queue.length) return res(queue.shift());
    const t = setTimeout(() => { onFrame = null; rej(new Error(`no frame within ${ms}ms${label ? ` (${label})` : ''}`)); }, ms);
    onFrame = f => { clearTimeout(t); onFrame = null; res(f); };
  });
  const drain = () => { queue.length = 0; };
  const ack = f => call('Page.screencastFrameAck', { sessionId: f.sessionId });
  const evaluate = expr => call('Runtime.evaluate', { expression: expr, returnByValue: true, awaitPromise: true }).then(r => r.result.value);
  const goto = async path => { await call('Page.navigate', { url: URL_(path) }); while ((await evaluate('document.readyState')) !== 'complete') await sleep(20); await sleep(200); };
  return { ws, call, frames, nextFrame, drain, ack, evaluate, goto };
}
/** Ack every frame for `ms`; returns the frames and how many distinct images among them. */
async function streamFor(c, ms) {
  const got = [], end = Date.now() + ms;
  while (Date.now() < end) {
    try { const f = await c.nextFrame(Math.max(1, end - Date.now())); got.push(f); await c.ack(f); } catch { break; }
  }
  return { got, distinct: new Set(got.map(f => f.data)).size };
}

const a = await client();
await a.call('Emulation.setDeviceMetricsOverride', { width: 800, height: 600, deviceScaleFactor: 1, mobile: false });

try {
  await step('first frame: JPEG, at most maxWidth wide, with metadata', async () => {
    await a.goto('/still');
    await a.call('Page.startScreencast', { format: 'jpeg', quality: 70, maxWidth: 400 });
    const f = await a.nextFrame();
    const buf = Buffer.from(f.data, 'base64');
    assert.equal(buf.subarray(0, 3).toString('hex'), 'ffd8ff', 'not a JPEG');
    const { w, h } = jpegSize(buf);
    assert.ok(w <= 400 && w >= 390, `frame is ${w}x${h}, asked for maxWidth 400`);
    assert.equal(f.metadata.deviceWidth, 800); assert.equal(f.metadata.deviceHeight, 600);
    assert.ok(typeof f.sessionId === 'number' && f.metadata.timestamp > 0);
    await a.ack(f);
    await a.call('Page.stopScreencast');
  });

  await step('PNG frames are the right way up (red on top, blue below)', async () => {
    await a.goto('/halves');
    a.frames.length = 0; a.drain();
    await a.call('Page.startScreencast', { format: 'png', maxWidth: 200 });
    const f = await a.nextFrame();
    const img = decodePng(Buffer.from(f.data, 'base64'));
    const [rt, , bt] = img.px(img.w >> 1, Math.floor(img.h * 0.2)), [rb, , bb] = img.px(img.w >> 1, Math.floor(img.h * 0.8));
    assert.ok(rt > 200 && bt < 60, `top of the frame is rgb(${img.px(img.w >> 1, Math.floor(img.h * 0.2))}), expected red`);
    assert.ok(bb > 200 && rb < 60, `bottom of the frame is rgb(${img.px(img.w >> 1, Math.floor(img.h * 0.8))}), expected blue`);
    await a.ack(f);
    await a.call('Page.stopScreencast');
  });

  // Without acks the stream stops after a few frames: two on the WebKit engines (their window), Chromium (Windows)
  // keeps a short queue of its own. What matters is that it stops, and that acks start it again.
  await step('without acks the frames stop after a few (back-pressure), even while the page animates', async () => {
    await a.goto('/tick');
    a.frames.length = 0; a.drain();
    await a.call('Page.startScreencast', { format: 'jpeg', quality: 50, maxWidth: 400 });
    await a.nextFrame();
    await sleep(1000);
    const stalled = a.frames.length;
    await sleep(1000);
    assert.equal(a.frames.length, stalled, `frames kept coming without acks (${stalled} -> ${a.frames.length})`);
    assert.ok(stalled >= 1 && stalled <= 3, `${stalled} frames arrived without an ack`);
    for (const f of [...a.frames]) await a.ack(f);
    a.drain();
    await a.nextFrame();   // acks release the stream again
    await a.ack(a.frames.at(-1));
    await a.call('Page.stopScreencast');
  });

  await step('a compositor-driven CSS animation is in the stream', async () => {
    await a.goto('/spin');
    await a.call('Page.startScreencast', { format: 'jpeg', quality: 50, maxWidth: 400 });
    const { got, distinct } = await streamFor(a, 2000);
    await a.call('Page.stopScreencast');
    console.log(`    ${got.length} frames, ${distinct} distinct in 2s`);
    // Windowed Linux keeps hardware acceleration (the user's policy), where WebKit's snapshot freezes it.
    if (!HEADLESS && process.platform === 'linux') { console.log(`    (windowed Linux: ${distinct} distinct of ${got.length}, not asserted)`); return; }
    assert.ok(distinct >= 10, `${distinct} distinct frames of ${got.length} in 2s: the animation is frozen`);
  });

  // In a remote viewer the caret is how a person knows where the text goes. WebKit draws it only in a focused page,
  // and an offscreen GTK window is focused by nobody unless the engine says so.
  await step('a clicked input has a blinking caret in the stream (the page has focus)', async () => {
    await a.goto('/input');
    const r = await a.evaluate("JSON.stringify(email.getBoundingClientRect())").then(JSON.parse);
    for (const type of ['mousePressed', 'mouseReleased']) await a.call('Input.dispatchMouseEvent', { type, x: r.x + 20, y: r.y + r.height / 2, button: 'left', clickCount: 1, buttons: type === 'mousePressed' ? 1 : 0 });
    assert.equal(await a.evaluate('document.activeElement.id'), 'email');
    if (!HEADLESS && process.platform === 'linux') return;   // xvfb-run has no window manager to focus a real window
    assert.equal(await a.evaluate('document.hasFocus()'), true, 'the page does not have focus, so no caret is drawn');
    await a.call('Page.startScreencast', { format: 'png', maxWidth: 600 });
    const { distinct } = await streamFor(a, 2500);
    await a.call('Page.stopScreencast');
    await sleep(200); a.drain();   // blinks in flight at the stop must not count for the next step
    assert.ok(distinct >= 2, `${distinct} distinct frame(s) of a still page with a focused input: no blinking caret`);
  });

  await step('an idle page sends nothing after its frame', async () => {
    await a.goto('/still');
    await a.call('Page.startScreencast', { format: 'jpeg', quality: 70, maxWidth: 400 });
    const first = await a.nextFrame(); await a.ack(first);
    const { got } = await streamFor(a, 2000);
    assert.ok(got.length <= 1, `${got.length} frames from a still page in 2s`);
  });

  await step('a DOM change brings a frame at once', async () => {
    await streamFor(a, 300);   // drain
    const t0 = Date.now();
    await a.evaluate("document.getElementById('h').textContent = 'changed ' + Date.now()");
    const f = await a.nextFrame(1500); await a.ack(f);
    assert.ok(Date.now() - t0 < 1000, `frame came ${Date.now() - t0}ms after the change`);
  });

  await step('a click brings a frame showing its effect', async () => {
    await streamFor(a, 300);
    const box = await a.evaluate("JSON.stringify(document.getElementById('b').getBoundingClientRect())").then(JSON.parse);
    const x = box.x + box.width / 2, y = box.y + box.height / 2;
    await a.call('Input.dispatchMouseEvent', { type: 'mousePressed', x, y, button: 'left', clickCount: 1, buttons: 1 });
    await a.call('Input.dispatchMouseEvent', { type: 'mouseReleased', x, y, button: 'left', clickCount: 1, buttons: 0 });
    assert.equal(await a.evaluate("document.getElementById('h').textContent"), 'clicked');
    const f = await a.nextFrame(1500); await a.ack(f);
  });

  await step('a scroll brings a frame whose metadata has the offset', async () => {
    await streamFor(a, 300);
    await a.evaluate('scrollTo(0, 300)');
    // A frame captured just before the scroll may still be on its way (seen windowed on macOS): the claim is
    // that one showing the offset follows, not that it is the very next one.
    const end = Date.now() + 1500;
    let f;
    do { f = await a.nextFrame(Math.max(1, end - Date.now())); await a.ack(f); } while (Math.round(f.metadata.scrollOffsetY) !== 300 && Date.now() < end);
    assert.equal(Math.round(f.metadata.scrollOffsetY), 300);
  });

  await step('two clients both get frames', async () => {
    // Back to the top: the change below has to be on screen, or there is rightly no new frame to send.
    await a.evaluate('scrollTo(0, 0)');
    await streamFor(a, 300);
    const b = await client();
    await b.call('Page.startScreencast', { format: 'jpeg', quality: 50, maxWidth: 400 });
    const fb = await b.nextFrame(3000, 'second client, first frame'); await b.ack(fb);
    await a.evaluate("document.getElementById('h').textContent = 'both ' + Date.now()");
    const fa = await a.nextFrame(1500, 'first client, after a change'); await a.ack(fa);
    const fb2 = await b.nextFrame(1500, 'second client, after a change'); await b.ack(fb2);
    b.ws.close();
  });

  await step('a navigation keeps the stream going', async () => {
    await streamFor(a, 300);
    await a.goto('/halves');
    const f = await a.nextFrame(2000); await a.ack(f);
    await a.goto('/still');
    await a.evaluate("document.getElementById('h').textContent = 'after nav ' + Date.now()");
    const f2 = await a.nextFrame(1500); await a.ack(f2);   // the new document's mutation watch works
  });

  await step('stopScreencast stops it', async () => {
    await a.call('Page.stopScreencast');
    await sleep(200);
    a.frames.length = 0; a.drain();
    await a.evaluate("document.getElementById('h').textContent = 'stopped ' + Date.now()");
    await sleep(1000);
    assert.equal(a.frames.length, 0, `${a.frames.length} frames after stopScreencast`);
  });
} finally {
  a.ws.close(); browser.kill('SIGKILL'); site.close();
}
console.log('SCREENCAST OK');
