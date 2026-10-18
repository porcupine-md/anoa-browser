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
</style></head>
<body>
<nav id="tabs" aria-label="Tabs"></nav>
<div id="bar">
  <button id="back" title="Back" aria-label="Back">&#8592;</button>
  <button id="fwd" title="Forward" aria-label="Forward">&#8594;</button>
  <button id="reload" title="Reload" aria-label="Reload">&#8635;</button>
  <input id="url" spellcheck="false" autocomplete="off" aria-label="Address">
  <button id="fit" aria-pressed="false" title="Resize the page to this window">Fit</button>
  <button id="ro" aria-pressed="false" title="Watch only: send no input">View only</button>
  <span id="status" role="status">connecting…</span>
</div>
<main id="stage"><canvas id="screen" tabindex="0" aria-label="Browser screen"></canvas><div id="hint"></div></main>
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
  };
  ws.onmessage = e => {
    const m = JSON.parse(e.data);
    if (m.id) { const p = pending.get(m.id); pending.delete(m.id); if (p) m.error ? p.reject(new Error(m.error.message)) : p.resolve(m.result); return; }
    if (m.method === 'Page.screencastFrame') onFrame(m.params);
  };
  ws.onclose = () => { state.connected = false; setStatus('disconnected — retrying', true); setTimeout(() => { if (state.target === t.id) refreshTabs().then(() => { const n = targets.find(x => x.id === t.id); if (n) connect(n); }); }, 1000); };
}
function startCast() {
  const r = $('stage').getBoundingClientRect(), dpr = devicePixelRatio || 1;
  fire('Page.startScreencast', { format: 'jpeg', quality: 75, maxWidth: Math.round(r.width * dpr), maxHeight: Math.round(r.height * dpr) });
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
</script>
</body></html>
)HTML"};

inline std::string viewHtml() {
    std::string s;
    for (auto* p : kViewHtml) s += p;
    return s;
}
