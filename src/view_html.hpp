// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// GET /view: watch and drive a tab from any browser. The page is a plain CDP client of this same server:
// /json/list for the tabs, the page's WebSocket for Page.startScreencast (frames) and Input.* (pointer, wheel,
// keys, text). Nothing here is special-cased in the engine.
#pragma once

#include <string>

// Pieces under 16 KB each: MSVC caps a single string literal at 16380 bytes.
inline const char* kViewHtml[] = {R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>anoa-engine view</title>
<style>
:root { --bg:#16171a; --bar:#1f2125; --line:#2e3036; --fg:#e8e8e6; --dim:#9a9ca3; --acc:#4b8df8; --bad:#e5534b; }
* { box-sizing: border-box; }
html, body { margin: 0; height: 100%; background: var(--bg); color: var(--fg); font: 13px/1.4 system-ui, -apple-system, sans-serif; }
body { display: flex; flex-direction: column; }
#tabs { display: flex; gap: 2px; padding: 6px 8px 0; background: var(--bar); overflow-x: auto; scrollbar-width: none; }
#tabs button { flex: 0 1 220px; min-width: 90px; max-width: 220px; padding: 6px 10px; border: 0; border-radius: 6px 6px 0 0;
  background: transparent; color: var(--dim); text-align: left; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; cursor: pointer; font: inherit; }
#tabs button.on { background: var(--bg); color: var(--fg); }
#tabs button.add { flex: 0 0 auto; min-width: 0; color: var(--dim); }
#bar { display: flex; align-items: center; gap: 6px; padding: 6px 8px; background: var(--bg); border-bottom: 1px solid var(--line); }
#bar button { height: 28px; min-width: 28px; padding: 0 8px; border: 1px solid var(--line); border-radius: 6px; background: var(--bar); color: var(--fg); cursor: pointer; font: inherit; }
#bar button:hover { border-color: var(--dim); }
#bar button[aria-pressed="true"] { background: var(--acc); border-color: var(--acc); color: #fff; }
#url { flex: 1; min-width: 0; height: 28px; padding: 0 10px; border: 1px solid var(--line); border-radius: 6px; background: var(--bar); color: var(--fg); font: inherit; }
#url:focus { outline: none; border-color: var(--acc); }
#status { color: var(--dim); font-variant-numeric: tabular-nums; white-space: nowrap; min-width: 10em; text-align: right; }
#status.bad { color: var(--bad); }
#stage { flex: 1; min-height: 0; display: flex; align-items: center; justify-content: center; overflow: hidden; position: relative; }
#screen { display: block; background: #fff; box-shadow: 0 0 0 1px var(--line); cursor: default; touch-action: none; }
#screen:focus { outline: 2px solid var(--acc); outline-offset: 0; }
#screen.viewonly { cursor: not-allowed; }
#hint { position: absolute; inset: auto 0 12px; text-align: center; color: var(--dim); pointer-events: none; }
#main { flex: 1; min-height: 0; display: flex; }
#refs { position: absolute; pointer-events: none; }
#panel { width: 420px; flex: 0 0 auto; display: none; flex-direction: column; border-left: 1px solid var(--line); background: var(--bar); min-height: 0; }
#panel.open { display: flex; }
#ptabs { display: flex; gap: 2px; padding: 6px 8px 0; border-bottom: 1px solid var(--line); }
#ptabs button { border: 0; background: transparent; color: var(--dim); padding: 6px 10px; cursor: pointer; font: inherit; border-radius: 6px 6px 0 0; }
#ptabs button.on { background: var(--bg); color: var(--fg); }
#ptabs .sp { flex: 1; }
#ptabs #pick[aria-pressed="true"] { color: var(--acc); }
.pane { flex: 1; min-height: 0; overflow: auto; display: none; font: 12px/1.5 ui-monospace, Menlo, monospace; }
.pane.on { display: block; }
#tree { padding: 6px 0; }
.row { padding: 0 8px 0 calc(8px + var(--d) * 14px); white-space: nowrap; cursor: default; }
.row:hover { background: #2a2d33; }
.row.sel { background: #26406b; }
.tw { display: inline-block; width: 12px; color: var(--dim); cursor: pointer; }
.tag { color: #7cb7ff; } .an { color: #e8a96b; } .av { color: #9fd38b; } .tx { color: var(--fg); opacity: .8; }
#details { border-top: 1px solid var(--line); max-height: 45%; overflow: auto; padding: 6px 8px; display: none; }
#details.on { display: block; }
#details h4 { margin: 8px 0 4px; color: var(--dim); font: 600 11px system-ui; text-transform: uppercase; letter-spacing: .04em; }
#details input { width: 100%; background: var(--bg); color: var(--fg); border: 1px solid var(--line); border-radius: 4px; padding: 3px 6px; font: inherit; }
#details button { background: var(--bg); color: var(--fg); border: 1px solid var(--line); border-radius: 4px; padding: 2px 8px; cursor: pointer; font: 12px system-ui; }
.kv { display: flex; gap: 8px; } .kv b { color: #e8a96b; font-weight: 400; min-width: 40%; overflow: hidden; text-overflow: ellipsis; }
.rule { margin: 4px 0; } .rule .sel { color: #7cb7ff; }
#conlog div, #netlog div { padding: 1px 8px; border-bottom: 1px solid #23252a; white-space: pre-wrap; word-break: break-all; }
#conlog .warning { color: #e5c07b; } #conlog .error { color: var(--bad); } #conlog .result { color: var(--dim); }
#coneval { display: flex; border-top: 1px solid var(--line); } #coneval input { flex: 1; background: var(--bg); color: var(--fg); border: 0; padding: 6px 8px; font: 12px ui-monospace, Menlo, monospace; }
#netlog div { display: grid; grid-template-columns: 46px 40px 50px 1fr; gap: 6px; } #netlog .bad { color: var(--bad); }
#fullinsp { padding: 8px; color: var(--dim); font: 12px/1.5 system-ui; }
#handoff { display: none; align-items: center; gap: 10px; padding: 8px 12px; background: #e5c07b; color: #1b1b1b; font-weight: 500; }
#handoff.on { display: flex; } #handoff span { flex: 1; } #handoff button { height: 28px; padding: 0 14px; border: 0; border-radius: 6px; background: #1b1b1b; color: #fff; cursor: pointer; font: inherit; }
</style></head>
<body>
<div id="handoff" role="alert"><span id="handoffmsg"></span><button id="handoffdone">Done</button></div>
<nav id="tabs" aria-label="Tabs"></nav>
<div id="bar">
  <button id="back" title="Back" aria-label="Back">&#8592;</button>
  <button id="fwd" title="Forward" aria-label="Forward">&#8594;</button>
  <button id="reload" title="Reload" aria-label="Reload">&#8635;</button>
  <input id="url" spellcheck="false" autocomplete="off" aria-label="Address">
  <button id="fit" aria-pressed="false" title="Resize the page to this window">Fit</button>
  <button id="ro" aria-pressed="false" title="Watch only: send no input">View only</button>
  <button id="refsbtn" aria-pressed="false" title="Show the agent's @e refs on the page">Refs</button>
  <button id="insp" aria-pressed="false" title="Inspect the page">Inspect</button>
  <span id="status" role="status">connecting…</span>
</div>
<div id="main">
<main id="stage"><canvas id="screen" tabindex="0" aria-label="Browser screen"></canvas><canvas id="refs"></canvas><div id="hint"></div></main>
<aside id="panel" aria-label="Inspector">
  <div id="ptabs"><button data-pane="elements" class="on">Elements</button><button data-pane="console">Console</button><button data-pane="network">Network</button>
    <span class="sp"></span><button id="pick" aria-pressed="false" title="Pick an element on the page">&#9906; Pick</button><button data-pane="full" title="The platform's full inspector">Full&#8599;</button></div>
  <div class="pane on" id="p-elements"><div id="tree"></div></div>
  <div id="details"></div>
  <div class="pane" id="p-console"><div id="conlog"></div></div>
  <div id="coneval" style="display:none"><input id="evalin" placeholder="Evaluate in the page (Enter)" spellcheck="false"></div>
  <div class="pane" id="p-network"><div id="netlog"></div></div>
  <div class="pane" id="p-full"><div id="fullinsp"></div></div>
</aside>
</div>
<script>
)HTML",
                                  R"HTML(
'use strict';
// ---- the token rides on every request and the WebSocket; it leaves the address bar once read
const params = new URLSearchParams(location.search);
const token = params.get('token') || '';
let wantTab = params.get('tab') || '';
if (token) { params.delete('token'); history.replaceState(null, '', location.pathname + (params.size ? '?' + params : '')); }
const withToken = u => token ? u + (u.includes('?') ? '&' : '?') + 'token=' + encodeURIComponent(token) : u;

const $ = id => document.getElementById(id);
const canvas = $('screen'), ctx = canvas.getContext('2d'), status = $('status');
// For tests and for whoever is curious: what the viewer is doing right now.
const state = window.anoaView = { connected: false, target: null, frames: 0, fps: 0, meta: null, viewOnly: false, fit: false, tabs: [] };

let ws = null, seq = 0, pending = new Map(), targets = [], meta = null, frameTimes = [];

function call(method, params = {}) {
  return new Promise((resolve, reject) => {
    if (!ws || ws.readyState !== 1) return reject(new Error('not connected'));
    const id = ++seq;
    pending.set(id, { resolve, reject });
    ws.send(JSON.stringify({ id, method, params }));
  });
}
const fire = (method, params) => call(method, params).catch(() => {});

function setStatus(text, bad) { status.textContent = text; status.classList.toggle('bad', !!bad); }

// ---- tabs
async function refreshTabs() {
  try {
    const r = await fetch(withToken('/json/list'));
    if (!r.ok) throw new Error(r.status === 401 ? 'unauthorized: open the view link with ?token=' : 'HTTP ' + r.status);
    targets = (await r.json()).filter(t => t.type === 'page');
  } catch (e) { setStatus(String(e.message || e), true); return; }
  state.tabs = targets.map(t => t.id);
  if (!targets.length) return;
  const cur = targets.find(t => t.id === state.target);
  if (!cur) {
    const pick = targets.find(t => t.id === wantTab || t.anoaTabId === wantTab || t.anoaTabName === wantTab) || targets.find(t => t.anoaActive) || targets[0];
    wantTab = '';
    connect(pick);
  }
  drawTabs();
  const t = targets.find(t => t.id === state.target);
  if (t && document.activeElement !== $('url')) $('url').value = t.url === 'about:blank' ? '' : t.url;
  if (t) document.title = (t.title || t.url) + ' — anoa-engine view';
}
function drawTabs() {
  const nav = $('tabs');
  nav.textContent = '';
  for (const t of targets) {
    const b = document.createElement('button');
    b.textContent = (t.anoaTabName ? t.anoaTabName + ' · ' : '') + (t.title || t.url || 'New tab');
    b.title = t.url;
    b.dataset.target = t.id;
    if (t.id === state.target) b.className = 'on';
    b.onclick = () => connect(t);
    nav.append(b);
  }
  const add = document.createElement('button');
  add.className = 'add'; add.textContent = '+'; add.title = 'New tab';
  add.onclick = async () => { await fetch(withToken('/json/new?about:blank'), { method: 'PUT' }); refreshTabs(); };
  nav.append(add);
}

// ---- connection to one tab
function connect(t) {
  if (ws) { ws.onclose = null; ws.close(); }
  for (const p of pending.values()) p.reject(new Error('switched tab'));
  pending.clear();
  state.target = t.id; state.connected = false; meta = null; state.meta = null;
  drawTabs();
  setStatus('connecting…');
  // The page's own CDP endpoint, through whatever host this page came from (works behind a tunnel too).
  const u = new URL(t.webSocketDebuggerUrl);
  const scheme = location.protocol === 'https:' ? 'wss:' : 'ws:';
  ws = new WebSocket(withToken(scheme + '//' + location.host + u.pathname));
  ws.onopen = async () => {
    state.connected = true;
    setStatus('connected');
    if (state.fit) await fitViewport();
    startCast();
    inspectorConnected();
  };
  ws.onmessage = e => {
    const m = JSON.parse(e.data);
    if (m.id) { const p = pending.get(m.id); pending.delete(m.id); if (p) m.error ? p.reject(new Error(m.error.message)) : p.resolve(m.result); return; }
    if (m.method === 'Page.screencastFrame') onFrame(m.params);
    else inspectorEvent(m.method, m.params);
  };
  ws.onclose = () => { state.connected = false; setStatus('disconnected — retrying', true); setTimeout(() => { if (state.target === t.id) refreshTabs().then(() => { const n = targets.find(x => x.id === t.id); if (n) connect(n); }); }, 1000); };
}
function startCast() {
  const r = $('stage').getBoundingClientRect(), dpr = devicePixelRatio || 1;
  fire('Page.startScreencast', { format: 'jpeg', quality: 60, maxWidth: Math.round(r.width * dpr), maxHeight: Math.round(r.height * dpr) });
}

// ---- frames
async function onFrame(f) {
  meta = state.meta = f.metadata;
  try {
    const bytes = Uint8Array.from(atob(f.data), c => c.charCodeAt(0));
    const img = await createImageBitmap(new Blob([bytes], { type: 'image/jpeg' }));
    if (canvas.width !== img.width || canvas.height !== img.height) { canvas.width = img.width; canvas.height = img.height; layout(); }
    ctx.drawImage(img, 0, 0);
    img.close();
  } catch (e) { /* a frame that does not decode is skipped */ }
  fire('Page.screencastFrameAck', { sessionId: f.sessionId });   // after drawing: back-pressure follows the screen
  state.frames++;
  const now = performance.now();
  frameTimes.push(now);
  while (frameTimes.length && now - frameTimes[0] > 1000) frameTimes.shift();
  state.fps = frameTimes.length;
  showRate();
}
// A still page sends nothing, so 0 fps is the normal state of a quiet page, not a stall.
const showRate = () => setStatus((state.fps ? state.fps + ' fps' : 'idle') + ' · ' + Math.round(meta.deviceWidth) + '×' + Math.round(meta.deviceHeight));
setInterval(() => { const now = performance.now(); while (frameTimes.length && now - frameTimes[0] > 1000) frameTimes.shift(); state.fps = frameTimes.length;
  if (state.connected && meta) showRate(); }, 1000);

// The canvas keeps the page's aspect ratio inside the stage.
function layout() {
  const r = $('stage').getBoundingClientRect();
  if (!canvas.width || !meta) return;
  const aspect = meta.deviceWidth / meta.deviceHeight;
  let w = r.width, h = w / aspect;
  if (h > r.height) { h = r.height; w = h * aspect; }
  canvas.style.width = Math.floor(w) + 'px'; canvas.style.height = Math.floor(h) + 'px';
}
let resizeTimer = 0;
addEventListener('resize', () => { layout(); clearTimeout(resizeTimer); resizeTimer = setTimeout(async () => { if (state.fit) await fitViewport(); startCast(); }, 200); });
async function fitViewport() {
  const r = $('stage').getBoundingClientRect();
  await fire('Emulation.setDeviceMetricsOverride', { width: Math.floor(r.width), height: Math.floor(r.height), deviceScaleFactor: 0, mobile: false });
}
)HTML",
                                  R"HTML(
// ---- input: canvas pixels -> page CSS pixels through the frame's metadata
const toPage = e => {
  const r = canvas.getBoundingClientRect();
  return { x: (e.clientX - r.left) / r.width * meta.deviceWidth, y: (e.clientY - r.top) / r.height * meta.deviceHeight };
};
const mods = e => (e.altKey ? 1 : 0) | (e.ctrlKey ? 2 : 0) | (e.metaKey ? 4 : 0) | (e.shiftKey ? 8 : 0);
const buttonName = b => ['left', 'middle', 'right', 'back', 'forward'][b] || 'none';
const canSend = () => state.connected && meta && !state.viewOnly;

// Moves are coalesced: one in flight, the latest one waits.
let moveBusy = false, moveNext = null;
function sendMove(p) {
  if (moveBusy) { moveNext = p; return; }
  moveBusy = true;
  call('Input.dispatchMouseEvent', p).catch(() => {}).finally(() => { moveBusy = false; if (moveNext) { const n = moveNext; moveNext = null; sendMove(n); } });
}
canvas.addEventListener('pointermove', e => {
  if (!canSend()) return;
  const { x, y } = toPage(e);
  sendMove({ type: 'mouseMoved', x, y, modifiers: mods(e), button: e.buttons & 1 ? 'left' : 'none', buttons: e.buttons });
});
canvas.addEventListener('pointerdown', e => {
  canvas.focus();
  if (!canSend()) return;
  e.preventDefault();
  canvas.setPointerCapture(e.pointerId);
  const { x, y } = toPage(e);
  fire('Input.dispatchMouseEvent', { type: 'mousePressed', x, y, button: buttonName(e.button), buttons: e.buttons, clickCount: e.detail || 1, modifiers: mods(e) });
});
canvas.addEventListener('pointerup', e => {
  if (!canSend()) return;
  const { x, y } = toPage(e);
  fire('Input.dispatchMouseEvent', { type: 'mouseReleased', x, y, button: buttonName(e.button), buttons: e.buttons, clickCount: e.detail || 1, modifiers: mods(e) });
});
canvas.addEventListener('wheel', e => {
  if (!canSend()) return;
  e.preventDefault();
  const { x, y } = toPage(e), k = e.deltaMode === 1 ? 40 : e.deltaMode === 2 ? 800 : 1;
  fire('Input.dispatchMouseEvent', { type: 'mouseWheel', x, y, deltaX: e.deltaX * k, deltaY: e.deltaY * k, modifiers: mods(e) });
}, { passive: false });
canvas.addEventListener('contextmenu', e => e.preventDefault());

// Keys go to the page while the canvas has focus. Text (a key that types) carries `text`; editing keys do not.
canvas.addEventListener('keydown', e => {
  if (!canSend()) return;
  if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === 'v') return;   // let the paste event carry the text
  e.preventDefault();
  const typed = e.key.length === 1 && !e.ctrlKey && !e.metaKey;
  fire('Input.dispatchKeyEvent', { type: 'keyDown', key: e.key, code: e.code, text: typed ? e.key : '', unmodifiedText: typed ? e.key : '',
    windowsVirtualKeyCode: e.keyCode, modifiers: mods(e), autoRepeat: e.repeat });
});
canvas.addEventListener('keyup', e => {
  if (!canSend()) return;
  e.preventDefault();
  fire('Input.dispatchKeyEvent', { type: 'keyUp', key: e.key, code: e.code, windowsVirtualKeyCode: e.keyCode, modifiers: mods(e) });
});
addEventListener('paste', e => {
  if (document.activeElement !== canvas || !canSend()) return;
  e.preventDefault();
  const text = e.clipboardData.getData('text');
  if (text) fire('Input.insertText', { text });
});

// ---- toolbar
$('url').addEventListener('keydown', e => {
  if (e.key !== 'Enter') return;
  let u = $('url').value.trim();
  if (!u) return;
  if (!/^[a-z][a-z0-9+.-]*:/i.test(u)) u = (/^(localhost|[\d.]+)(:\d+)?(\/|$)/.test(u) ? 'http://' : 'https://') + u;
  fire('Page.navigate', { url: u });
  canvas.focus();
});
async function history_(step) {
  try {
    const h = await call('Page.getNavigationHistory');
    const e = h.entries[h.currentIndex + step];
    if (e) await call('Page.navigateToHistoryEntry', { entryId: e.id });
  } catch (_) {}
}
$('back').onclick = () => history_(-1);
$('fwd').onclick = () => history_(1);
$('reload').onclick = () => fire('Page.reload');
$('ro').onclick = () => { state.viewOnly = !state.viewOnly; $('ro').setAttribute('aria-pressed', state.viewOnly); canvas.classList.toggle('viewonly', state.viewOnly); };
$('fit').onclick = async () => { state.fit = !state.fit; $('fit').setAttribute('aria-pressed', state.fit); if (state.fit) { await fitViewport(); startCast(); } };

refreshTabs();
setInterval(refreshTabs, 2000);
canvas.focus();
)HTML",
                                  R"HTML(
// ======== inspector ========
const insp = state.inspector = { open: false, picking: false, selected: null, console: 0, network: 0, refs: 0 };
const model = new Map();   // nodeId -> { node, row, kids: [nodeId] | null, open }
const esc = s => String(s).replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);
const tree = $('tree'), details = $('details');

function label(n) {
  if (n.nodeType === 1) {
    let a = '';
    for (let i = 0; i < (n.attributes || []).length; i += 2) a += ` <span class="an">${esc(n.attributes[i])}</span>=<span class="av">"${esc(n.attributes[i + 1].slice(0, 80))}"</span>`;
    return `<span class="tag">&lt;${esc(n.localName)}</span>${a}<span class="tag">&gt;</span>`;
  }
  if (n.nodeType === 3) return `<span class="tx">${esc(n.nodeValue.trim().slice(0, 120))}</span>`;
  if (n.nodeType === 8) return `<span class="tx">&lt;!--${esc(n.nodeValue.slice(0, 60))}--&gt;</span>`;
  return `<span class="tx">${esc(n.nodeName)}</span>`;
}
const shown = n => !(n.nodeType === 3 && !n.nodeValue.trim()) && n.localName !== 'anoa-overlay';
function addNode(n, depth, before) {
  if (!shown(n)) return;
  const m = { node: n, row: document.createElement('div'), kids: n.children ? [] : null, open: !!n.children, depth };
  model.set(n.nodeId, m);
  m.row.className = 'row'; m.row.style.setProperty('--d', depth); m.row.dataset.node = n.nodeId;
  drawRow(m);
  tree.insertBefore(m.row, before || null);
  if (n.children) for (const c of n.children) { addNode(c, depth + 1, before); m.kids.push(c.nodeId); }
}
function drawRow(m) {
  const n = m.node, can = n.childNodeCount > 0 && n.nodeType !== 3;
  m.row.innerHTML = `<span class="tw">${can ? (m.open ? '&#9662;' : '&#9656;') : ''}</span>${label(n)}`;
}
function lastRow(id) {   // the row after which a node's subtree ends
  const m = model.get(id);
  if (!m) return null;
  let r = m.row;
  for (const k of m.kids || []) { const l = lastRow(k); if (l) r = l; }
  return r;
}
function dropKids(id) {
  const m = model.get(id);
  for (const k of m?.kids || []) { dropKids(k); model.get(k)?.row.remove(); model.delete(k); }
  if (m) m.kids = m.kids ? [] : null;
}
async function loadTree() {
  model.clear(); tree.textContent = ''; details.classList.remove('on'); insp.selected = null;
  try { const { root } = await call('DOM.getDocument', { depth: 2 }); for (const c of root.children || []) addNode(c, 0); } catch (_) {}
}
function setChildren(parentId, nodes) {
  const m = model.get(parentId);
  if (!m) return;
  dropKids(parentId);
  m.kids = []; m.open = true; m.node.childNodeCount = nodes.length; drawRow(m);
  const after = m.row.nextSibling;
  for (const c of nodes) { addNode(c, m.depth + 1, after); if (model.has(c.nodeId)) m.kids.push(c.nodeId); }
}
tree.addEventListener('click', async e => {
  const row = e.target.closest('.row'); if (!row) return;
  const id = +row.dataset.node, m = model.get(id);
  if (e.target.classList.contains('tw') && m) {
    if (m.open) { dropKids(id); m.open = false; m.kids = []; drawRow(m); }
    else fire('DOM.requestChildNodes', { nodeId: id, depth: 1 });
    return;
  }
  select(id);
});
tree.addEventListener('mousemove', e => { const row = e.target.closest('.row'); if (row && row.dataset.node !== tree.dataset.hover) { tree.dataset.hover = row.dataset.node; fire('Overlay.highlightNode', { nodeId: +row.dataset.node, highlightConfig: { showInfo: true } }); } });
tree.addEventListener('mouseleave', () => { delete tree.dataset.hover; fire('Overlay.hideHighlight'); });

async function select(id) {
  const m = model.get(id); if (!m) return;
  for (const r of tree.querySelectorAll('.row.sel')) r.classList.remove('sel');
  m.row.classList.add('sel');
  // Brought into view now and again once the details are filled in: they load afterwards and take height
  // from the tree, which pushed the row back out of sight.
  const reveal = () => {
    const pane = $('p-elements'), d = m.row.getBoundingClientRect().top - pane.getBoundingClientRect().top;
    if (d < 0 || d > pane.clientHeight - 20) pane.scrollTop += d - pane.clientHeight / 3;
  };
  reveal();
  const n = m.node, attrs = {};
  for (let i = 0; i < (n.attributes || []).length; i += 2) attrs[n.attributes[i]] = n.attributes[i + 1];
  insp.selected = { nodeId: id, nodeName: n.nodeName, attributes: attrs };
  if (n.nodeType !== 1) { details.classList.remove('on'); return; }
  let h = `<div class="kv"><b>selector</b><input id="selout" readonly></div>`;
  if (attrs['data-anoa-ref']) h += `<div class="kv"><b>agent ref</b><span>@${esc(attrs['data-anoa-ref'])}</span></div>`;
  h += `<div style="margin-top:4px"><button id="copysel">Copy selector</button></div><h4>Attributes</h4>`;
  for (const [k, v] of Object.entries(attrs)) h += `<div class="kv"><b>${esc(k)}</b><span>${esc(v)}</span></div>`;
  details.innerHTML = h + '<div id="boxinfo"></div><div id="rules"></div><h4>Computed</h4><input id="cfilter" placeholder="Filter"><div id="computed"></div>';
  details.classList.add('on');
  $('copysel').onclick = () => { const v = $('selout').value; navigator.clipboard?.writeText(v).catch(() => {}); $('selout').select(); };
  try {
    const { object } = await call('DOM.resolveNode', { nodeId: id });
    const r = await call('Runtime.callFunctionOn', { objectId: object.objectId, returnByValue: true, functionDeclaration:
      "function(){let p=[],e=this;while(e&&e.nodeType===1){if(e.id){p.unshift('#'+CSS.escape(e.id));break}let s=e.localName,i=1,x=e;while((x=x.previousElementSibling))if(x.localName===e.localName)i++;if(e.parentElement&&e.parentElement.querySelectorAll(':scope>'+e.localName).length>1)s+=':nth-of-type('+i+')';p.unshift(s);e=e.parentElement}return p.join(' > ')}" });
    $('selout').value = r.result.value; insp.selected.selector = r.result.value;
  } catch (_) {}
  try {
    const { model: b } = await call('DOM.getBoxModel', { nodeId: id });
    $('boxinfo').innerHTML = `<h4>Box</h4><div class="kv"><b>size</b><span>${Math.round(b.width)} × ${Math.round(b.height)}</span></div>`;
  } catch (_) {}
  try {
    const mr = await call('CSS.getMatchedStylesForNode', { nodeId: id });
    let rh = '<h4>Matched rules</h4>';
    const decl = st => st.cssProperties.map(p => `${esc(p.name)}: ${esc(p.value)}`).join('; ');
    if (mr.inlineStyle && mr.inlineStyle.cssProperties.length) rh += `<div class="rule"><span class="sel">style=""</span> { ${decl(mr.inlineStyle)} }</div>`;
    for (const x of mr.matchedCSSRules.slice().reverse()) rh += `<div class="rule"><span class="sel">${esc(x.rule.selectorList.text)}</span> { ${decl(x.rule.style)} }</div>`;
    if (mr.anoaUnreadableSheets?.length) rh += `<div class="rule" style="color:var(--dim)">not readable from the page: ${mr.anoaUnreadableSheets.map(esc).join(', ')}</div>`;
    $('rules').innerHTML = rh;
  } catch (_) {}
  try {
    const { computedStyle } = await call('CSS.getComputedStyleForNode', { nodeId: id });
    insp.computed = computedStyle;
    const draw = () => { const f = $('cfilter').value.trim(); $('computed').innerHTML = computedStyle.filter(p => !f || p.name.includes(f)).slice(0, 400).map(p => `<div class="kv"><b>${esc(p.name)}</b><span>${esc(p.value)}</span></div>`).join(''); };
    $('cfilter').oninput = draw; draw();
  } catch (_) {}
  reveal();
}
)HTML",
                                  R"HTML(
// ---- events from the page
function showHandoff(h) {
  state.handoff = h && h.active !== false ? { id: h.id, message: h.message } : null;
  $('handoff').classList.toggle('on', !!state.handoff);
  $('handoffmsg').textContent = state.handoff ? 'The agent asks you: ' + h.message : '';
  layout();
}
$('handoffdone').onclick = () => { if (state.handoff) fire('Anoa.handoffDone', { id: state.handoff.id }); };
function inspectorEvent(method, p) {
  if (method === 'Anoa.handoffRequested') return showHandoff(p);
  if (method === 'Anoa.handoffEnded') return showHandoff(null);
  if (method === 'Overlay.inspectNodeRequested') {
    call('DOM.pushNodesByBackendIdsToFrontend', { backendNodeIds: [p.backendNodeId] }).then(r => { select(r.nodeIds[0]); setPick(false); }).catch(() => {});
  } else if (method === 'DOM.setChildNodes') setChildren(p.parentId, p.nodes);
  else if (method === 'DOM.documentUpdated') { if (insp.open) loadTree(); }
  else if (method === 'DOM.childNodeInserted') {
    const parent = model.get(p.parentNodeId); if (!parent || !parent.open) return;
    const prev = p.previousNodeId && model.has(p.previousNodeId) ? lastRow(p.previousNodeId) : parent.row;
    addNode(p.node, parent.depth + 1, prev.nextSibling);
    if (model.has(p.node.nodeId)) { const i = parent.kids.indexOf(p.previousNodeId); parent.kids.splice(i + 1, 0, p.node.nodeId); }
    parent.node.childNodeCount++;
  } else if (method === 'DOM.childNodeRemoved') {
    const parent = model.get(p.parentNodeId); dropKids(p.nodeId); model.get(p.nodeId)?.row.remove(); model.delete(p.nodeId);
    if (parent) parent.kids = (parent.kids || []).filter(k => k !== p.nodeId);
  } else if (method === 'DOM.attributeModified' || method === 'DOM.attributeRemoved') {
    const m = model.get(p.nodeId); if (!m) return;
    const a = m.node.attributes || [], i = a.indexOf(p.name);
    if (method === 'DOM.attributeRemoved') { if (i >= 0) a.splice(i, 2); } else if (i >= 0) a[i + 1] = p.value; else a.push(p.name, p.value);
    m.node.attributes = a; drawRow(m);
  } else if (method === 'DOM.characterDataModified') { const m = model.get(p.nodeId); if (m) { m.node.nodeValue = p.characterData; drawRow(m); } }
  else if (method === 'DOM.childNodeCountUpdated') { const m = model.get(p.nodeId); if (m) { m.node.childNodeCount = p.childNodeCount; drawRow(m); } }
  else if (method === 'Runtime.consoleAPICalled') conLine(p.type, p.args.map(a => a.value !== undefined ? (typeof a.value === 'string' ? a.value : JSON.stringify(a.value)) : (a.description || a.type)).join(' '));
  else if (method === 'Runtime.exceptionThrown') conLine('error', p.exceptionDetails.exception?.description || p.exceptionDetails.text);
  else if (method === 'Network.requestWillBeSent') netRow(p.requestId, { method: p.request.method, url: p.request.url, type: p.type, t: p.timestamp });
  else if (method === 'Network.responseReceived') netRow(p.requestId, { status: p.response.status });
  else if (method === 'Network.loadingFinished') netRow(p.requestId, { done: p.timestamp });
  else if (method === 'Network.loadingFailed') netRow(p.requestId, { failed: p.errorText, done: p.timestamp });
}

// ---- console
function conLine(type, text) {
  const d = document.createElement('div'); d.className = type; d.textContent = text;
  const log = $('conlog'); log.append(d); while (log.childElementCount > 500) log.firstChild.remove();
  log.parentElement.scrollTop = log.parentElement.scrollHeight; insp.console++;
}
$('evalin').addEventListener('keydown', async e => {
  if (e.key !== 'Enter') return;
  const expr = $('evalin').value; if (!expr.trim()) return;
  $('evalin').value = ''; conLine('log', '> ' + expr);
  try {
    const r = await call('Runtime.evaluate', { expression: expr, returnByValue: true, awaitPromise: true, replMode: true });
    conLine(r.exceptionDetails ? 'error' : 'result', r.exceptionDetails ? (r.exceptionDetails.exception?.description || r.exceptionDetails.text) :
      r.result.value !== undefined ? (typeof r.result.value === 'string' ? JSON.stringify(r.result.value) : JSON.stringify(r.result.value)) : (r.result.description || r.result.type));
  } catch (err) { conLine('error', String(err.message || err)); }
});

// ---- network
const reqs = new Map();
function netRow(id, d) {
  let q = reqs.get(id);
  if (!q) { if (!d.url) return; q = { row: document.createElement('div') }; reqs.set(id, q); $('netlog').append(q.row); insp.network++; }
  Object.assign(q, d);
  const ms = q.done && q.t ? Math.round((q.done - q.t) * 1000) + 'ms' : '';
  q.row.className = q.failed || q.status >= 400 ? 'bad' : '';
  q.row.innerHTML = `<span>${esc(q.method || '')}</span><span>${q.failed ? 'ERR' : esc(q.status ?? '…')}</span><span>${ms}</span><span title="${esc(q.url)}">${esc((q.type || '') + ' ' + q.url)}</span>`;
}

// ---- panel, tabs, pick
function setPane(name) {
  for (const b of $('ptabs').querySelectorAll('[data-pane]')) b.classList.toggle('on', b.dataset.pane === name);
  for (const p of document.querySelectorAll('.pane')) p.classList.toggle('on', p.id === 'p-' + name);
  $('coneval').style.display = name === 'console' ? 'flex' : 'none';
  details.style.display = name === 'elements' ? '' : 'none';
  if (name === 'full') fullInspector();
}
$('ptabs').addEventListener('click', e => { const b = e.target.closest('[data-pane]'); if (b) setPane(b.dataset.pane); });
function setPick(on) { insp.picking = on; $('pick').setAttribute('aria-pressed', on); fire('Overlay.setInspectMode', { mode: on ? 'searchForNode' : 'none', highlightConfig: { showInfo: true } }); }
$('pick').onclick = () => setPick(!insp.picking);
$('insp').onclick = () => {
  insp.open = !insp.open; $('insp').setAttribute('aria-pressed', insp.open); $('panel').classList.toggle('open', insp.open);
  layout(); startCast();
  if (insp.open) inspectorConnected(); else { setPick(false); fire('Overlay.hideHighlight'); fire('DOM.disable'); }
};
async function inspectorConnected() {
  call('Anoa.getHandoff').then(h => showHandoff(h.active ? h : null)).catch(() => showHandoff(null));
  if (insp.picking) setPick(true);
  if (!insp.open) return;
  reqs.clear(); $('netlog').textContent = '';
  // CSS.enable after DOM.enable: Chromium (Windows) answers CSS.* only once both are on.
  for (const d of ['DOM.enable', 'CSS.enable', 'Overlay.enable', 'Runtime.enable', 'Network.enable']) await fire(d);
  loadTree();
}
async function fullInspector() {
  let v = {}; try { v = await (await fetch(withToken('/json/version'))).json(); } catch (_) {}
  const t = targets.find(x => x.id === state.target), ws = location.host + new URL(t?.webSocketDebuggerUrl || 'ws://x/').pathname;
  $('fullinsp').innerHTML = v.anoaPlatform === 'windows'
    ? `This tab runs in WebView2 (Chromium). Open in Edge or Chrome:<br><code>devtools://devtools/bundled/inspector.html?ws=${esc(ws)}</code>`
    : v.anoaPlatform === 'macos'
    ? 'On the Mac running anoa-engine: Safari ▸ Settings ▸ Advanced ▸ <i>Show features for web developers</i>, then Develop ▸ (this Mac) ▸ the page. Web Inspector is local to that machine.'
    : 'Start anoa-engine with <code>WEBKIT_INSPECTOR_HTTP_SERVER=127.0.0.1:9333</code> and open http://127.0.0.1:9333 for WebKit\'s Web Inspector. Works with WebKitGTK 2.50 (Ubuntu 22.04); 2.52 (Ubuntu 24.04) hangs at start.';
}

// ---- the agent's @e refs, drawn over the screen
const refs = $('refs'), rctx = refs.getContext('2d');
let refsOn = false;
$('refsbtn').onclick = () => { refsOn = !refsOn; $('refsbtn').setAttribute('aria-pressed', refsOn); drawRefs(); };
async function drawRefs() {
  const s = canvas.getBoundingClientRect(), st = $('stage').getBoundingClientRect();
  refs.style.left = (s.left - st.left) + 'px'; refs.style.top = (s.top - st.top) + 'px';
  refs.width = s.width; refs.height = s.height; rctx.clearRect(0, 0, refs.width, refs.height); insp.refs = 0;
  if (!refsOn || !meta || !state.connected) return;
  let list = [];
  try { list = (await call('Runtime.evaluate', { returnByValue: true, expression:
    "[...document.querySelectorAll('[data-anoa-ref]')].map(e => { const r = e.getBoundingClientRect(); return [e.getAttribute('data-anoa-ref'), r.x, r.y, r.width, r.height]; }).filter(x => x[3] > 0 && x[4] > 0 && x[2] < innerHeight && x[2] + x[4] > 0)" })).result.value || []; } catch (_) {}
  const k = s.width / meta.deviceWidth;
  rctx.font = '11px system-ui'; rctx.lineWidth = 1;
  for (const [ref, x, y, w, h] of list) {
    rctx.strokeStyle = '#4b8df8'; rctx.strokeRect(x * k, y * k, w * k, h * k);
    const tw = rctx.measureText('@' + ref).width + 6;
    rctx.fillStyle = '#4b8df8'; rctx.fillRect(x * k, Math.max(0, y * k - 14), tw, 14);
    rctx.fillStyle = '#fff'; rctx.fillText('@' + ref, x * k + 3, Math.max(11, y * k - 3));
  }
  insp.refs = list.length;
}
setInterval(() => { if (refsOn) drawRefs(); }, 1000);
</script>
</body></html>
)HTML"};

/// What /view answers (401) when the token is missing or wrong: a place to type it, not a blank page.
inline const char* kViewTokenHtml = R"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>anoa-engine view</title><style>
html,body{margin:0;height:100%;background:#16171a;color:#e8e8e6;font:14px/1.5 system-ui,-apple-system,sans-serif}
body{display:flex;align-items:center;justify-content:center}form{width:min(360px,90vw)}h1{font-size:18px;margin:0 0 6px}p{color:#9a9ca3;margin:0 0 14px}
input,button{font:inherit;height:34px;border-radius:6px;border:1px solid #2e3036;background:#1f2125;color:inherit;padding:0 10px}
input{width:100%;box-sizing:border-box;margin-bottom:8px}button{background:#4b8df8;border-color:#4b8df8;color:#fff;cursor:pointer;width:100%}
</style></head><body><form id="f"><h1>anoa-engine</h1>
<p>This browser was started with a token. It is in the browser's startup output (the <b>view</b> line has a ready link).</p>
<input id="t" type="password" autocomplete="off" autofocus placeholder="Token" aria-label="Token"><button>Open the viewer</button></form>
<script>f.onsubmit = e => { e.preventDefault(); const q = new URLSearchParams(location.search); q.set('token', t.value.trim()); location.href = '/view?' + q; };</script>
</body></html>)HTML";

inline std::string viewHtml() {
    std::string s;
    for (auto* p : kViewHtml) s += p;
    return s;
}
