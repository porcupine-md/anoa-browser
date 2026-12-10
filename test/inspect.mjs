// Phase 3 e2e (docs/plans/2026-10-18-2309-remote-view-inspect.md): the inspector's data over CDP, as a raw client.
//
// DOM reads and edits, change events only under nodes the client has seen, computed and matched CSS (and a
// cross-origin sheet reported as unreadable rather than dropped), the overlay and pick mode, console and
// network events — and none of those events for a session that did not enable the domain.
//
// usage: node inspect.mjs   (ANOA_BIN overrides ../build/anoa-engine)
import { spawn } from 'node:child_process';
import { createServer as httpServer } from 'node:http';
import { createServer } from 'node:net';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';

const BIN = process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname;
// On Windows these domains are Chromium's own; what is anoa's (the in-page overlay element, anoaUnreadableSheets)
// is checked on the WebKit engines only.
const WEBKIT = process.platform !== 'win32';
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const step = async (name, fn) => { const t = Date.now(); await fn(); console.log(`ok  ${name} (${Date.now() - t}ms)`); };

// A second origin serves a stylesheet the page may use but not read.
const other = httpServer((q, r) => { r.setHeader('content-type', 'text/css'); r.end('p { letter-spacing: 1px }'); });
await new Promise(r => other.listen(0, '127.0.0.1', r));
const page = `<!doctype html><title>Inspect</title>
<style>#box { color: rgb(255, 0, 0); padding: 10px } @media (min-width: 1px) { .big { font-size: 30px } } .never { color: blue }</style>
<link rel=stylesheet href="http://127.0.0.1:${other.address().port}/x.css">
<body><div id=box class=big style="margin: 7px" data-x=1>Box text</div>
<ul id=list><li>one</li><li>two</li></ul><div id=shut><span>a</span><span>b</span></div>
<button id=btn onclick="document.title='page click'" style="width:200px;height:60px">Press</button><p id=txt>hello</p></body>`;
const site = httpServer((q, r) => {
  if (q.url === '/api') { r.setHeader('content-type', 'application/json; charset=utf-8'); return r.end('{"ok":1}'); }
  r.setHeader('content-type', 'text/html'); r.end(page);
});
await new Promise(r => site.listen(0, '127.0.0.1', r));
const URL_ = `http://127.0.0.1:${site.address().port}/`;

const PORT = await freePort();
const browser = spawn(BIN, ['--headless', '--port', String(PORT), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-insp-'))}`], { stdio: 'ignore' });
let target;
for (;;) { try { target = (await (await fetch(`http://127.0.0.1:${PORT}/json/list`)).json()).find(t => t.type === 'page'); if (target) break; } catch {} await sleep(50); }

async function client() {
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((r, j) => { ws.addEventListener('open', r, { once: true }); ws.addEventListener('error', j, { once: true }); });
  let id = 0; const waiting = new Map(), events = [];
  ws.addEventListener('message', e => { const m = JSON.parse(e.data); if (m.id) { waiting.get(m.id)?.(m); waiting.delete(m.id); } else events.push(m); });
  const call = (method, params = {}) => new Promise((res, rej) => {
    const my = ++id; waiting.set(my, m => (m.error ? rej(new Error(`${method}: ${m.error.message}`)) : res(m.result)));
    ws.send(JSON.stringify({ id: my, method, params }));
  });
  const evaluate = async expr => { const r = await call('Runtime.evaluate', { expression: expr, returnByValue: true, awaitPromise: true }); return r.result.value; };
  /** The first event `method` (matching `pred`) from now on, or from those already received after `since`. */
  const next = async (method, pred = () => true, ms = 3000, since = 0) => {
    const end = Date.now() + ms;
    for (;;) {
      const i = events.findIndex((e, k) => k >= since && e.method === method && pred(e.params));
      if (i >= 0) return events.splice(i, 1)[0].params;
      if (Date.now() > end) throw new Error(`no ${method} within ${ms}ms`);
      await sleep(20);
    }
  };
  return { ws, call, evaluate, events, next };
}
const c = await client();
const quiet = await client();   // enables nothing; must hear none of the domain events
const nodeOf = async sel => (await c.call('DOM.querySelector', { nodeId: root.nodeId, selector: sel })).nodeId;
// The element a backendNodeId names, by its id attribute. (backendNodeId and nodeId are the same number on the WebKit
// engines but not in Chromium; CDP never promised they would be.)
const idOfBackend = async backendNodeId => {
  const a = (await c.call('DOM.describeNode', { backendNodeId })).node.attributes || [];
  return a[a.indexOf('id') + 1];
};
let root;

try {
  await c.call('Page.navigate', { url: URL_ });
  for (;;) { if ((await c.evaluate('document.readyState')) === 'complete') break; await sleep(20); }
  await c.call('DOM.enable'); await c.call('CSS.enable'); await c.call('Network.enable'); await c.call('Overlay.enable'); await c.call('Runtime.enable');

  await step('getDocument, querySelector(All), getAttributes, getOuterHTML', async () => {
    root = (await c.call('DOM.getDocument', { depth: 1 })).root;
    assert.equal(root.nodeName, '#document');
    const box = await nodeOf('#box');
    assert.ok(box > 0);
    assert.deepEqual((await c.call('DOM.getAttributes', { nodeId: box })).attributes, ['id', 'box', 'class', 'big', 'style', 'margin: 7px', 'data-x', '1']);
    assert.equal((await c.call('DOM.getOuterHTML', { nodeId: box })).outerHTML, '<div id="box" class="big" style="margin: 7px" data-x="1">Box text</div>');
    assert.equal((await c.call('DOM.querySelectorAll', { nodeId: root.nodeId, selector: '#list li' })).nodeIds.length, 2);
    assert.equal((await c.call('DOM.querySelector', { nodeId: root.nodeId, selector: '.nothing' })).nodeId, 0);
    assert.match((await c.call('DOM.getOuterHTML', { nodeId: root.nodeId })).outerHTML, /^<!DOCTYPE html><html>/);
  });

  await step('requestChildNodes answers with DOM.setChildNodes', async () => {
    const list = await nodeOf('#list');
    assert.deepEqual(await c.call('DOM.requestChildNodes', { nodeId: list }), {});
    const ev = await c.next('DOM.setChildNodes', p => p.parentId === list);
    assert.deepEqual(ev.nodes.map(n => n.nodeName), ['LI', 'LI']);
    assert.equal(ev.nodes[0].childNodeCount, 1);
  });

  await step('getNodeForLocation finds the element under a point', async () => {
    const r = await c.evaluate("(() => { const b = btn.getBoundingClientRect(); return [b.x + b.width / 2, b.y + b.height / 2]; })()");
    const hit = await c.call('DOM.getNodeForLocation', { x: Math.round(r[0]), y: Math.round(r[1]), ignorePointerEventsNone: true });
    assert.equal(await idOfBackend(hit.backendNodeId), 'btn');
    assert.equal(hit.frameId, target.id);
  });

  await step('edits: attributes, node value, outerHTML, removeNode', async () => {
    const box = await nodeOf('#box');
    await c.call('DOM.setAttributeValue', { nodeId: box, name: 'title', value: 'hi' });
    assert.equal(await c.evaluate('box.title'), 'hi');
    await c.call('DOM.removeAttribute', { nodeId: box, name: 'data-x' });
    assert.equal(await c.evaluate("box.hasAttribute('data-x')"), false);
    const txt = await nodeOf('#txt');
    // Chromium sends an element's lone short text child along with the element, and then has nothing to add for
    // requestChildNodes; the WebKit engines send it as setChildNodes. Either way, describe + push gets its nodeId.
    const d = await c.call('DOM.describeNode', { nodeId: txt, depth: 1 });
    const textNode = (await c.call('DOM.pushNodesByBackendIdsToFrontend', { backendNodeIds: [d.node.children[0].backendNodeId] })).nodeIds[0];
    assert.ok(textNode > 0, 'no nodeId for the text node');
    await c.call('DOM.setNodeValue', { nodeId: textNode, value: 'changed' });
    assert.equal(await c.evaluate('txt.textContent'), 'changed');
    await c.call('DOM.setOuterHTML', { nodeId: txt, outerHTML: '<p id=txt2>replaced</p>' });
    assert.equal(await c.evaluate("document.getElementById('txt2').textContent"), 'replaced');
    await c.call('DOM.removeNode', { nodeId: await nodeOf('#txt2') });
    assert.equal(await c.evaluate("!!document.getElementById('txt2')"), false);
  });

  await step('change events: only under nodes the client was sent', async () => {
    const list = await nodeOf('#list'), box = await nodeOf('#box'), shut = await nodeOf('#shut');
    const since = c.events.length;
    await c.evaluate("(() => { const li = document.createElement('li'); li.textContent = 'three'; list.append(li); })()");
    const ins = await c.next('DOM.childNodeInserted', p => p.parentNodeId === list, 3000, since);
    assert.equal(ins.node.nodeName, 'LI');
    assert.ok(ins.previousNodeId > 0, 'previousNodeId names the li before it');
    await c.evaluate('list.lastElementChild.remove()');
    await c.next('DOM.childNodeRemoved', p => p.parentNodeId === list && p.nodeId === ins.node.nodeId);
    await c.evaluate("box.setAttribute('data-y', '2')");
    assert.equal((await c.next('DOM.attributeModified', p => p.nodeId === box && p.name === 'data-y')).value, '2');
    await c.evaluate("box.removeAttribute('data-y')");
    await c.next('DOM.attributeRemoved', p => p.nodeId === box && p.name === 'data-y');
    // #shut was never expanded: its children are unknown, so only its count is reported.
    await c.evaluate("shut.append(document.createElement('i'))");
    assert.equal((await c.next('DOM.childNodeCountUpdated', p => p.nodeId === shut)).childNodeCount, 3);
  });

  await step('a new document: DOM.documentUpdated', async () => {
    const since = c.events.length;
    await c.call('Page.reload');
    await c.next('DOM.documentUpdated', () => true, 5000, since);
    for (;;) { if ((await c.evaluate('document.readyState')) === 'complete') break; await sleep(20); }
    root = (await c.call('DOM.getDocument', { depth: 1 })).root;
  });

  await step('CSS: computed, inline, matched rules (media rules included, unreadable sheets named)', async () => {
    const box = await nodeOf('#box');
    const computed = Object.fromEntries((await c.call('CSS.getComputedStyleForNode', { nodeId: box })).computedStyle.map(p => [p.name, p.value]));
    assert.equal(computed.color, 'rgb(255, 0, 0)'); assert.equal(computed['padding-top'], '10px'); assert.equal(computed['margin-top'], '7px');
    const inline = (await c.call('CSS.getInlineStylesForNode', { nodeId: box })).inlineStyle.cssProperties;
    assert.ok(inline.some(p => p.name === 'margin-top' && p.value === '7px'));
    const m = await c.call('CSS.getMatchedStylesForNode', { nodeId: box });
    const selectors = m.matchedCSSRules.map(r => r.rule.selectorList.text);
    assert.ok(selectors.includes('#box'), selectors.join(', '));
    assert.ok(selectors.includes('.big'), 'the rule inside @media is matched');
    assert.ok(!selectors.includes('.never'));
    assert.ok(m.matchedCSSRules.find(r => r.rule.selectorList.text === '#box').rule.style.cssProperties.some(p => p.name === 'color'));
    if (WEBKIT) {
      assert.equal(m.anoaUnreadableSheets.length, 1, `unreadable: ${JSON.stringify(m.anoaUnreadableSheets)}`);
      assert.match(m.anoaUnreadableSheets[0], /x\.css$/);
    }
  });

  await step('Overlay.highlightNode draws over the page; hideHighlight removes it', async () => {
    await c.call('Overlay.highlightNode', { nodeId: await nodeOf('#box'), highlightConfig: { showInfo: true, contentColor: { r: 0, g: 0, b: 255, a: 0.5 } } });
    if (WEBKIT) {
      assert.equal(await c.evaluate("!!document.querySelector('anoa-overlay')"), true);
      assert.equal(await c.evaluate("getComputedStyle(document.querySelector('anoa-overlay')).pointerEvents"), 'none');
    }
    await c.call('Overlay.hideHighlight');
    assert.equal(await c.evaluate("!!document.querySelector('anoa-overlay')"), false);
  });

  await step('inspect mode: a click picks the element and does not reach the page', async () => {
    await c.call('Overlay.setInspectMode', { mode: 'searchForNode', highlightConfig: { showInfo: true } });
    const r = await c.evaluate("(() => { const b = btn.getBoundingClientRect(); return [b.x + b.width / 2, b.y + b.height / 2]; })()");
    const since = c.events.length;
    await c.call('Input.dispatchMouseEvent', { type: 'mouseMoved', x: r[0], y: r[1] });
    for (const type of ['mousePressed', 'mouseReleased']) await c.call('Input.dispatchMouseEvent', { type, x: r[0], y: r[1], button: 'left', clickCount: 1, buttons: type === 'mousePressed' ? 1 : 0 });
    const picked = await c.next('Overlay.inspectNodeRequested', () => true, 3000, since);
    assert.equal(await idOfBackend(picked.backendNodeId), 'btn');
    assert.equal(await c.evaluate('document.title'), 'Inspect', 'the click reached the page');
    await c.call('Overlay.setInspectMode', { mode: 'none', highlightConfig: {} });   // Chromium wants the config even to turn it off
    for (const type of ['mousePressed', 'mouseReleased']) await c.call('Input.dispatchMouseEvent', { type, x: r[0], y: r[1], button: 'left', clickCount: 1, buttons: type === 'mousePressed' ? 1 : 0 });
    assert.equal(await c.evaluate('document.title'), 'page click', 'clicks are back to normal');
    if (WEBKIT) assert.equal(await c.evaluate("!!document.querySelector('anoa-overlay')"), false);
  });

  await step('console and exceptions', async () => {
    const since = c.events.length;
    await c.evaluate("console.warn('inspect-warn', 42)");
    const log = await c.next('Runtime.consoleAPICalled', p => p.type === 'warning', 3000, since);
    assert.equal(log.args[0].value, 'inspect-warn'); assert.equal(log.args[1].value, 42);
    await c.evaluate("setTimeout(() => { throw new Error('inspect-boom') })");
    assert.match((await c.next('Runtime.exceptionThrown', () => true, 3000, since)).exceptionDetails.exception.description, /inspect-boom/);
  });

  await step('network: fetch, XHR and a failure, with matching request ids', async () => {
    const since = c.events.length;
    await c.evaluate("fetch('/api').then(r => r.json())");
    const req = await c.next('Network.requestWillBeSent', p => p.type === 'Fetch', 3000, since);
    assert.equal(req.request.url, `${URL_}api`); assert.equal(req.request.method, 'GET'); assert.equal(req.frameId, target.id);
    const res = await c.next('Network.responseReceived', p => p.requestId === req.requestId);
    assert.equal(res.response.status, 200); assert.equal(res.response.mimeType, 'application/json'); assert.equal(res.type, 'Fetch');
    await c.next('Network.loadingFinished', p => p.requestId === req.requestId);
    await c.evaluate("new Promise(ok => { const x = new XMLHttpRequest(); x.open('POST', '/api'); x.onloadend = ok; x.send('a'); })");
    const xreq = await c.next('Network.requestWillBeSent', p => p.type === 'XHR', 3000, since);
    assert.equal(xreq.request.method, 'POST');
    await c.next('Network.responseReceived', p => p.requestId === xreq.requestId && p.type === 'XHR');
    await c.evaluate("fetch('http://127.0.0.1:9/nope').catch(() => 0)");
    const freq = await c.next('Network.requestWillBeSent', p => p.request.url.startsWith('http://127.0.0.1:9/'), 3000, since);
    await c.next('Network.loadingFailed', p => p.requestId === freq.requestId, 5000);
  });

  await step('a session that enabled nothing heard none of it', async () => {
    const heard = quiet.events.filter(e => /^(DOM|Overlay)\./.test(e.method) || (/^Network\./.test(e.method) && /\.\d+$/.test(e.params.requestId ?? '')));
    assert.deepEqual(heard.map(e => e.method), []);
  });

  await step('DOM.disable stops change events', async () => {
    // (Chromium forgets every nodeId on DOM.disable, so nothing here asks for one.)
    await c.call('DOM.disable');
    const since = c.events.length;
    await c.evaluate("box.setAttribute('data-z', '1')");
    await sleep(500);
    assert.equal(c.events.slice(since).filter(e => e.method.startsWith('DOM.')).length, 0);
  });
} finally {
  c.ws.close(); quiet.ws.close(); browser.kill('SIGKILL'); site.close(); other.close();
}
console.log('INSPECT OK');
process.exit(0);
