// Phase 2 e2e (docs/plans/2026-10-18-2309-remote-view-inspect.md): the /view page, used the way a person uses it.
//
// Browser A is the one being watched. Browser B (another anoa-engine) opens A's /view, and every input is real
// input to B's page — a click on B's canvas, keys while it has focus, a wheel over it. The effect is then read
// straight off A, never off the viewer's own report.
//
// usage: node viewer.mjs   (ANOA_BIN overrides ../build/anoa-engine)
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
async function until(fn, ms = 5000, what = 'condition') {
  const end = Date.now() + ms;
  for (;;) { let v; try { v = await fn(); } catch {} if (v) return v; if (Date.now() > end) throw new Error(`timed out waiting for ${what}`); await sleep(50); }
}

const pages = {
  '/form': `<!doctype html><title>Form</title><style>body{font:20px system-ui;margin:20px}</style>
    <input id=q style="font-size:24px;width:300px"><button id=go style="font-size:24px" onclick="out.textContent='clicked '+q.value">Go</button>
    <p id=out>waiting</p><div style="height:3000px"></div>`,
  '/page2': '<!doctype html><title>Page two</title><h1>Second page</h1>',
};
const site = httpServer((q, r) => { r.setHeader('content-type', 'text/html'); r.end(pages[q.url] ?? 'nope'); });
await new Promise(r => site.listen(0, '127.0.0.1', r));
const SITE = p => `http://127.0.0.1:${site.address().port}${p}`;

// ---- browsers and raw CDP clients
const procs = [];
async function browser(extra = []) {
  const port = await freePort();
  procs.push(spawn(BIN, ['--headless', '--port', String(port), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-view-'))}`, ...extra], { stdio: 'ignore' }));
  const token = extra.find(a => a.startsWith('--auth-token='))?.split('=')[1];
  const q = token ? `?token=${token}` : '';
  // An empty list is not "ready": Linux announces the first tab once its initial page has loaded.
  const list = await until(async () => { const l = (await (await fetch(`http://127.0.0.1:${port}/json/list${q}`)).json()).filter(t => t.type === 'page'); return l.length && l; }, 15000, 'browser');
  return { port, token, q, list };
}
async function cdp(wsUrl) {
  const ws = new WebSocket(wsUrl);
  await new Promise((r, j) => { ws.addEventListener('open', r, { once: true }); ws.addEventListener('error', j, { once: true }); });
  let id = 0; const waiting = new Map();
  ws.addEventListener('message', e => { const m = JSON.parse(e.data); if (m.id) { waiting.get(m.id)?.(m); waiting.delete(m.id); } });
  const call = (method, params = {}) => new Promise((res, rej) => {
    const my = ++id;
    // A reply that never comes fails the step, naming the call, rather than hanging the run.
    const t = setTimeout(() => { waiting.delete(my); rej(new Error(`${method} ${JSON.stringify(params).slice(0, 120)}: no reply in 15s (${wsUrl})`)); }, 15000);
    waiting.set(my, m => { clearTimeout(t); m.error ? rej(new Error(`${method}: ${m.error.message}`)) : res(m.result); });
    ws.send(JSON.stringify({ id: my, method, params }));
  });
  const evaluate = async expr => {
    const r = await call('Runtime.evaluate', { expression: expr, returnByValue: true, awaitPromise: true });
    if (r.exceptionDetails) throw new Error(`evaluate ${expr}: ${r.exceptionDetails.text}`);
    return r.result.value;
  };
  const goto = async url => { await call('Page.navigate', { url }); await until(async () => (await evaluate('document.readyState')) === 'complete', 10000, `load ${url}`); };
  return { ws, call, evaluate, goto };
}

// Real input into the viewer page in B.
const click = async (v, x, y) => {
  for (const type of ['mousePressed', 'mouseReleased'])
    await v.call('Input.dispatchMouseEvent', { type, x, y, button: 'left', clickCount: 1, buttons: type === 'mousePressed' ? 1 : 0 });
};
const typeKeys = async (v, text) => {
  for (const ch of text) {
    await v.call('Input.dispatchKeyEvent', { type: 'keyDown', key: ch, code: `Key${ch.toUpperCase()}`, text: ch });
    await v.call('Input.dispatchKeyEvent', { type: 'keyUp', key: ch, code: `Key${ch.toUpperCase()}` });
  }
};
/** Where a point of A's page is on B's screen: through the canvas rect and the frame's metadata. */
async function onCanvas(v, ax, ay) {
  // After a (re)connection the geometry comes with the first frame; on a slow machine it can lag the "connected".
  await until(() => v.evaluate('!!anoaView.meta'), 5000, 'a frame with its metadata');
  const g = await v.evaluate(`(() => { const r = document.getElementById('screen').getBoundingClientRect(), m = anoaView.meta;
    return { left: r.left, top: r.top, w: r.width, h: r.height, dw: m.deviceWidth, dh: m.deviceHeight }; })()`);
  return { x: g.left + (ax / g.dw) * g.w, y: g.top + (ay / g.dh) * g.h };
}
const centerOf = async (a, sel) => a.evaluate(`(() => { const r = document.querySelector(${JSON.stringify(sel)}).getBoundingClientRect(); return { x: r.x + r.width / 2, y: r.y + r.height / 2 }; })()`);
const frames = v => v.evaluate('anoaView.frames');

// ---- A (watched), B (viewer)
const A = await browser();
const a = await cdp(A.list[0].webSocketDebuggerUrl);
await a.call('Emulation.setDeviceMetricsOverride', { width: 900, height: 600, deviceScaleFactor: 1, mobile: false });
await a.goto(SITE('/form'));
const B = await browser();
const v = await cdp(B.list[0].webSocketDebuggerUrl);
await v.call('Emulation.setDeviceMetricsOverride', { width: 1200, height: 900, deviceScaleFactor: 1, mobile: false });

try {
  await step('the viewer connects and shows frames of the tab', async () => {
    await v.goto(`http://127.0.0.1:${A.port}/view`);
    await until(() => v.evaluate('anoaView.connected && anoaView.frames > 0'), 10000, 'first frame in the viewer');
    assert.equal(await v.evaluate('anoaView.target'), A.list[0].id);
    const m = await v.evaluate('anoaView.meta');
    assert.equal(m.deviceWidth, 900); assert.equal(m.deviceHeight, 600);
    assert.match(await v.evaluate("document.getElementById('url').value"), /\/form$/);
  });

  await step('a click on the canvas clicks the page', async () => {
    const p = await onCanvas(v, ...Object.values(await centerOf(a, '#go')));
    await click(v, p.x, p.y);
    await until(async () => (await a.evaluate('out.textContent')) === 'clicked ', 3000, 'the click to land in A');
  });

  await step('keys typed into the canvas reach the focused input', async () => {
    const p = await onCanvas(v, ...Object.values(await centerOf(a, '#q')));
    await click(v, p.x, p.y);
    await until(async () => (await a.evaluate('document.activeElement.id')) === 'q', 3000, 'the input to take focus');
    await typeKeys(v, 'abc');
    await until(async () => (await a.evaluate('q.value')) === 'abc', 3000, 'the text to arrive');
    const go = await onCanvas(v, ...Object.values(await centerOf(a, '#go')));
    await click(v, go.x, go.y);
    await until(async () => (await a.evaluate('out.textContent')) === 'clicked abc', 3000, 'the button to see the text');
  });

  await step('paste inserts the clipboard text', async () => {
    const p = await onCanvas(v, ...Object.values(await centerOf(a, '#q')));
    await click(v, p.x, p.y);
    await a.evaluate('q.select()');
    await v.evaluate(`(() => { const dt = new DataTransfer(); dt.setData('text/plain', 'pasted'); window.dispatchEvent(new ClipboardEvent('paste', { clipboardData: dt })); })()`);
    await until(async () => (await a.evaluate('q.value')) === 'pasted', 3000, 'the pasted text');
  });

  await step('the wheel over the canvas scrolls the page, and new frames follow', async () => {
    const before = await frames(v);
    const p = await onCanvas(v, 450, 300);
    await v.call('Input.dispatchMouseEvent', { type: 'mouseWheel', x: p.x, y: p.y, deltaX: 0, deltaY: 400 });
    await until(async () => (await a.evaluate('scrollY')) > 0, 3000, 'A to scroll');
    await until(async () => (await frames(v)) > before, 3000, 'a frame after the scroll');
    await until(async () => (await v.evaluate('anoaView.meta.scrollOffsetY')) > 0, 3000, 'the frame to carry the scroll');
  });

  await step('the address bar navigates the tab; back, forward and reload work', async () => {
    await v.evaluate(`(() => { const u = document.getElementById('url'); u.value = ${JSON.stringify(SITE('/page2'))}; u.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter' })); })()`);
    await until(async () => (await a.evaluate('location.pathname')) === '/page2', 5000, 'A to navigate');
    await v.evaluate("document.getElementById('back').click()");
    await until(async () => (await a.evaluate('location.pathname')) === '/form', 5000, 'back');
    await v.evaluate("document.getElementById('fwd').click()");
    await until(async () => (await a.evaluate('location.pathname')) === '/page2', 5000, 'forward');
    await a.evaluate('window.__mark = 1');
    await v.evaluate("document.getElementById('reload').click()");
    await until(async () => (await a.evaluate('window.__mark')) === undefined, 5000, 'reload');
    await a.goto(SITE('/form'));
  });

  await step('view only sends nothing', async () => {
    await a.evaluate("out.textContent = 'untouched'");
    await v.evaluate("document.getElementById('ro').click()");
    assert.equal(await v.evaluate('anoaView.viewOnly'), true);
    const p = await onCanvas(v, ...Object.values(await centerOf(a, '#go')));
    await click(v, p.x, p.y);
    await sleep(500);
    assert.equal(await a.evaluate('out.textContent'), 'untouched');
    await v.evaluate("document.getElementById('ro').click()");
  });

  await step('a new tab shows up in the tab strip, and selecting it streams that tab', async () => {
    const { targetId } = await a.call('Target.createTarget', { url: SITE('/page2'), background: true });
    await until(() => v.evaluate(`!!document.querySelector('#tabs button[data-target="${targetId}"]')`), 5000, 'the new tab in the strip');
    // Counted before the switch: the new tab is a still page, so its one frame may land before anything else runs.
    const before = await frames(v);
    await v.evaluate(`document.querySelector('#tabs button[data-target="${targetId}"]').click()`);
    await until(() => v.evaluate(`anoaView.target === '${targetId}' && anoaView.connected`), 5000, 'the switch');
    await until(async () => (await frames(v)) > before, 5000, 'frames of the new tab');
    await until(async () => /\/page2$/.test(await v.evaluate("document.getElementById('url').value")), 5000, 'the address of the new tab');
    await v.evaluate(`document.querySelector('#tabs button[data-target="${A.list[0].id}"]').click()`);
    await until(() => v.evaluate(`anoaView.target === '${A.list[0].id}' && anoaView.connected`), 5000, 'switching back');
    await a.call('Target.closeTarget', { targetId });
  });

  // ---- Phase 4: the inspector panel
  const insp = () => v.evaluate('anoaView.inspector');
  await step('inspector: the Elements tree shows the document', async () => {
    await v.evaluate("document.getElementById('insp').click()");
    await until(async () => (await v.evaluate("[...document.querySelectorAll('#tree .row')].some(r => r.textContent.startsWith('▸<body') || r.textContent.includes('<body'))")), 5000, 'the tree');
  });

  await step('pick on the canvas selects the element in the tree, and the click stays out of the page', async () => {
    await a.evaluate("out.textContent = 'not clicked'");
    await v.evaluate("document.getElementById('pick').click()");
    await sleep(200);
    const p = await onCanvas(v, ...Object.values(await centerOf(a, '#go')));
    await v.call('Input.dispatchMouseEvent', { type: 'mouseMoved', x: p.x, y: p.y });
    await click(v, p.x, p.y);
    await until(async () => (await insp()).selected?.attributes?.id === 'go', 5000, 'the button to be selected');
    assert.equal(await a.evaluate('out.textContent'), 'not clicked', 'the pick click reached the page');
    assert.equal((await insp()).picking, false, 'pick mode stays on after a pick');
    await until(async () => (await insp()).selected.selector === '#go', 3000, 'the selector');
    assert.equal(await v.evaluate("document.getElementById('selout').value"), '#go');
    const sel = await v.evaluate("(() => { const s = document.querySelector('.row.sel'), pane = document.getElementById('p-elements'); const d = s.getBoundingClientRect().top - pane.getBoundingClientRect().top; return d >= 0 && d < pane.clientHeight; })()");
    assert.ok(sel, 'the selected row is out of sight');
  });

  await step('the details show computed and matched styles', async () => {
    await until(async () => ((await insp()).computed || []).some(x => x.name === 'font-size' && x.value === '24px'), 3000, 'computed font-size');
    assert.match(await v.evaluate("document.getElementById('rules').textContent"), /style=""\s*\{[^}]*font-size: 24px/);
  });

  // The highlight is drawn in the page on the WebKit engines and by Chromium itself on Windows; either way it
  // changes the picture, so a frame follows.
  const webkitOverlay = process.platform !== 'win32';
  await step('hovering a row highlights the element on the page', async () => {
    const r = await v.evaluate("(() => { const b = document.querySelector('.row.sel').getBoundingClientRect(); return [b.x + b.width / 2, b.y + b.height / 2]; })()");
    await sleep(300);
    const before = await frames(v);
    await v.call('Input.dispatchMouseEvent', { type: 'mouseMoved', x: r[0], y: r[1] });
    await until(async () => (await frames(v)) > before, 3000, 'a frame showing the highlight');
    if (webkitOverlay) await until(() => a.evaluate("!!document.querySelector('anoa-overlay')"), 3000, 'the highlight in A');
    const shown = await frames(v);
    await v.call('Input.dispatchMouseEvent', { type: 'mouseMoved', x: 5, y: 5 });   // off the tree
    await until(async () => (await frames(v)) > shown, 3000, 'a frame without the highlight');
    if (webkitOverlay) await until(async () => !(await a.evaluate("!!document.querySelector('anoa-overlay')")), 3000, 'the highlight to go');
  });

  await step('the tree follows changes in the page', async () => {
    await a.evaluate("(() => { const s = document.createElement('section'); s.id = 'fresh'; document.body.append(s); })()");
    await until(() => v.evaluate("[...document.querySelectorAll('#tree .row')].some(r => r.textContent.includes('fresh'))"), 3000, 'the new element in the tree');
    await a.evaluate("document.getElementById('fresh').remove()");
    await until(async () => !(await v.evaluate("[...document.querySelectorAll('#tree .row')].some(r => r.textContent.includes('fresh'))")), 3000, 'the removal in the tree');
  });

  await step('console shows the page\'s logs and evaluates', async () => {
    await v.evaluate("document.querySelector('[data-pane=console]').click()");
    await a.evaluate("console.warn('from-the-page')");
    await until(() => v.evaluate("document.getElementById('conlog').textContent.includes('from-the-page')"), 3000, 'the log line');
    await v.evaluate("(() => { const i = document.getElementById('evalin'); i.value = '6 * 7'; i.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter' })); })()");
    await until(() => v.evaluate("[...document.querySelectorAll('#conlog .result')].some(d => d.textContent === '42')"), 3000, 'the result 42');
  });

  await step('network lists the page\'s requests', async () => {
    await v.evaluate("document.querySelector('[data-pane=network]').click()");
    await a.evaluate("fetch('/page2')");
    await until(() => v.evaluate("[...document.querySelectorAll('#netlog div')].some(d => d.textContent.includes('/page2') && d.textContent.includes('200'))"), 3000, 'the request row');
  });

  await step('refs draws the agent\'s @e refs over the screen', async () => {
    await new Promise((res, rej) => spawn(BIN, ['snapshot', '-i', '--port', String(A.port)], { stdio: 'ignore' }).on('exit', c => (c === 0 ? res() : rej(new Error('snapshot exit ' + c)))));
    await v.evaluate("document.getElementById('refsbtn').click()");
    await until(async () => (await insp()).refs >= 2, 3000, 'refs drawn');
    await v.evaluate("document.getElementById('refsbtn').click()");
  });

  await step('full inspector says how to open the platform\'s own', async () => {
    await v.evaluate("document.querySelector('[data-pane=full]').click()");
    const text = await until(() => v.evaluate("document.getElementById('fullinsp').textContent"), 3000, 'the text');
    assert.match(text, process.platform === 'darwin' ? /Safari/ : process.platform === 'win32' ? /devtools:\/\// : /WEBKIT_INSPECTOR_HTTP_SERVER/);
    await v.evaluate("document.querySelector('[data-pane=elements]').click(); document.getElementById('insp').click()");
  });

  // ---- Phase 5: handoff, as the person sees it
  await step('handoff: the viewer shows the agent\'s request, and Done lets the agent go on', async () => {
    const agent = spawn(BIN, ['handoff', 'please log in', '--timeout', '20000', '--port', String(A.port)], { stdio: ['ignore', 'pipe', 'ignore'] });
    let out = ''; agent.stdout.on('data', d => (out += d));
    const exited = new Promise(r => agent.on('exit', r));
    await until(() => v.evaluate("document.getElementById('handoff').classList.contains('on')"), 5000, 'the banner');
    assert.match(await v.evaluate("document.getElementById('handoffmsg').textContent"), /please log in/);
    await v.evaluate("document.getElementById('handoffdone').click()");
    assert.equal(await exited, 0);
    assert.equal(out.trim(), 'done');
    await until(async () => !(await v.evaluate("document.getElementById('handoff').classList.contains('on')")), 3000, 'the banner to go');
  });

  await step('fit resizes the page to the viewer', async () => {
    await v.evaluate("document.getElementById('fit').click()");
    const stage = await v.evaluate("(() => { const r = document.getElementById('stage').getBoundingClientRect(); return [Math.floor(r.width), Math.floor(r.height)]; })()");
    await until(async () => (await a.evaluate('innerWidth')) === stage[0], 5000, `A to be ${stage[0]} wide`);
    assert.equal(await a.evaluate('innerHeight'), stage[1]);
    await v.evaluate("document.getElementById('fit').click()");
    await a.call('Emulation.setDeviceMetricsOverride', { width: 900, height: 600, deviceScaleFactor: 1, mobile: false });
  });

  await step('two viewers both follow a change', async () => {
    const C = await browser();
    const w = await cdp(C.list[0].webSocketDebuggerUrl);
    await w.goto(`http://127.0.0.1:${A.port}/view`);
    await until(() => w.evaluate('anoaView.connected && anoaView.frames > 0'), 10000, 'the second viewer');
    const [bv, bw] = [await frames(v), await frames(w)];
    await a.evaluate("out.textContent = 'seen by both ' + Date.now()");
    await until(async () => (await frames(v)) > bv && (await frames(w)) > bw, 5000, 'both viewers to get a frame');
    w.ws.close();
  });

  await step('with --auth-token the viewer takes the token from its link, then drops it from the address bar', async () => {
    const T = await browser(['--auth-token=v13w-t0k']);
    const r = await fetch(`http://127.0.0.1:${T.port}/view`);
    assert.equal(r.status, 401, 'the viewer page answers without the token');
    const w = await cdp(B.list[0].webSocketDebuggerUrl.replace(`:${B.port}/`, `:${B.port}/`));
    await w.goto(`http://127.0.0.1:${T.port}/view?token=v13w-t0k`);
    await until(() => w.evaluate('anoaView.connected && anoaView.frames > 0'), 10000, 'the viewer with a token');
    assert.equal(await w.evaluate('location.search'), '', 'the token is still in the address bar');
    assert.ok(!(await w.evaluate('document.documentElement.outerHTML')).includes('v13w-t0k'), 'the token is in the DOM');
    assert.equal(await w.evaluate('document.cookie'), '', 'page script can read the token cookie');
    // A reload: no token in the address any more, the cookie carries it.
    await w.call('Page.reload');
    await until(async () => (await w.evaluate('document.readyState')) === 'complete' && (await w.evaluate('typeof anoaView')) === 'object', 10000, 'the reload');
    await until(() => w.evaluate('anoaView.connected && anoaView.frames > 0'), 10000, 'the viewer after a reload, without typing the token');
    w.ws.close();
  });
} finally {
  for (const p of procs) p.kill('SIGKILL');
  site.close();
}
console.log('VIEWER OK');
process.exit(0);
