// Copyright (c) 2026 Eka Tresna Irawan <anak10thn@gmail.com>. MIT License.
//
// JavaScript side of the CDP emulation (WebKit has no V8 inspector). Objects live in a per-world
// registry; objectId = "<world>:<salt>:<n>", backendNodeId = n * 16 + world.
#pragma once

#include <string>
#include "common.hpp"

inline const char* kRuntimeJS = R"JS(
if (!globalThis.__wkcdp) (() => {
  const objs = new Map(), nodes = new Map(), nodeIds = new WeakMap();
  const salt = Math.random().toString(36).slice(2, 8);
  let seq = 0, nseq = 0, excSeq = 0;
  const R = { w: undefined, xfer: null };
  Object.defineProperty(globalThis, '__wkcdp', { value: R, enumerable: false });
  class ProtoErr { constructor(m) { this.m = m; } }
  const fail = m => { throw new ProtoErr(m); };
  const store = v => { const id = `${R.w}:${salt}:${++seq}`; objs.set(id, v); return id; };
  R.get = id => objs.has(id) ? objs.get(id) : fail('Could not find object with given id');
  R.release = id => { objs.delete(id); return {}; };

  const subtype = v => {
    if (Array.isArray(v)) return 'array';
    if (typeof Node !== 'undefined' && v instanceof Node) return 'node';
    if (v instanceof RegExp) return 'regexp';
    if (v instanceof Date) return 'date';
    if (v instanceof Map) return 'map';
    if (v instanceof Set) return 'set';
    if (v instanceof WeakMap) return 'weakmap';
    if (v instanceof WeakSet) return 'weakset';
    if (v instanceof Error) return 'error';
    if (v instanceof Promise) return 'promise';
    if (v instanceof DataView) return 'dataview';
    if (ArrayBuffer.isView(v)) return 'typedarray';
    if (v instanceof ArrayBuffer) return 'arraybuffer';
  };
  const errDesc = e => {
    const head = `${e.name}: ${e.message}`;
    const st = String(e.stack || '').split('\n').filter(Boolean).map(l => '    at ' + l).join('\n');
    return st ? head + '\n' + st : head;
  };
  const nodeDesc = n => {
    if (n.nodeType !== 1) return n.nodeName.toLowerCase();
    let s = n.localName;
    if (n.id) s += '#' + n.id;
    if (typeof n.className === 'string' && n.className.trim()) s += '.' + n.className.trim().split(/\s+/).join('.');
    return s;
  };
  const describe = (v, st) => {
    if (typeof v === 'function') return String(v);
    if (typeof v === 'symbol') return v.toString();
    if (st === 'array' || st === 'typedarray') return `${v.constructor?.name || 'Array'}(${v.length})`;
    if (st === 'node') return nodeDesc(v);
    if (st === 'error') return errDesc(v);
    if (st === 'regexp' || st === 'date') return String(v);
    if (st === 'map' || st === 'set') return `${v.constructor.name}(${v.size})`;
    return v.constructor?.name || 'Object';
  };
  const unser = { NaN: NaN, Infinity: Infinity, '-Infinity': -Infinity, '-0': -0 };

  R.remote = (v, byValue) => {
    const t = typeof v;
    if (t === 'undefined') return { type: t };
    if (t === 'number') {
      const u = Number.isNaN(v) ? 'NaN' : v === Infinity ? 'Infinity' : v === -Infinity ? '-Infinity' : Object.is(v, -0) ? '-0' : null;
      return u ? { type: t, unserializableValue: u, description: u } : { type: t, value: v, description: String(v) };
    }
    if (t === 'bigint') return { type: t, unserializableValue: v + 'n', description: v + 'n' };
    if (t === 'string' || t === 'boolean') return { type: t, value: v };
    if (v === null) return { type: 'object', subtype: 'null', value: null };
    const st = t === 'object' ? subtype(v) : undefined;
    if (byValue && t !== 'symbol') {
      let val;
      try { val = JSON.parse(JSON.stringify(v) ?? 'null'); } catch { fail("Object couldn't be returned by value"); }
      const r = { type: t, value: val, description: describe(v, st) };
      if (st) r.subtype = st;
      return r;
    }
    const r = { type: t, objectId: store(v), className: t === 'function' ? 'Function' : (v.constructor?.name || 'Object'), description: describe(v, st) };
    if (st) r.subtype = st;
    return r;
  };
  R.exc = (e, text) => ({
    exceptionId: ++excSeq, text: text || 'Uncaught',
    lineNumber: Math.max(0, (e?.line ?? 1) - 1), columnNumber: Math.max(0, (e?.column ?? 1) - 1),
    url: e?.sourceURL, exception: R.remote(e, false),
  });
  const arg = a => 'objectId' in a ? R.get(a.objectId)
    : 'unserializableValue' in a ? (a.unserializableValue.endsWith('n') ? BigInt(a.unserializableValue.slice(0, -1)) : unser[a.unserializableValue])
    : a.value;
  const finish = async (P, fn) => {
    let v;
    try {
      v = fn();
      if (P.awaitPromise && v && typeof v.then === 'function') v = await v;
    } catch (e) {
      if (e instanceof ProtoErr) throw e;
      return { result: R.remote(e, false), exceptionDetails: R.exc(e) };
    }
    return { result: R.remote(v, P.returnByValue) };
  };
  R.evaluate = (P, fn) => finish(P, fn);
  R.call = (P, f) => finish(P, () => f.apply(P.objectId ? R.get(P.objectId) : undefined, (P.arguments || []).map(arg)));

  R.props = P => {
    const out = [], seen = new Set();
    let cur = R.get(P.objectId), own = true;
    while (cur != null) {
      for (const k of Reflect.ownKeys(cur)) {
        if (typeof k === 'symbol' || seen.has(k)) continue;
        seen.add(k);
        const d = Object.getOwnPropertyDescriptor(cur, k);
        const e = { name: k, configurable: d.configurable, enumerable: d.enumerable, isOwn: own };
        if ('value' in d) { e.value = R.remote(d.value, false); e.writable = d.writable; }
        else { if (d.get) e.get = R.remote(d.get, false); if (d.set) e.set = R.remote(d.set, false); }
        out.push(e);
      }
      if (P.ownProperties || P.accessorPropertiesOnly) break;
      cur = Object.getPrototypeOf(cur); own = false;
    }
    return { result: out };
  };

  // DOM: nodeId and backendNodeId are the same number.
  R.bid = n => {
    let id = nodeIds.get(n);
    if (!id) { id = ++nseq * 16 + R.w; nodeIds.set(n, id); nodes.set(id, new WeakRef(n)); }
    return id;
  };
  const nodeOf = P => P.objectId ? R.get(P.objectId)
    : (nodes.get(P.backendNodeId ?? P.nodeId)?.deref() ?? fail('No node with given id found'));
  // Nodes whose children the client has been sent: CDP reports DOM changes only under those.
  const sent = new WeakSet();
  const info = (n, depth) => {
    const id = R.bid(n);
    const r = { nodeId: id, backendNodeId: id, nodeType: n.nodeType, nodeName: n.nodeName, localName: n.localName || '', nodeValue: n.nodeValue || '', childNodeCount: n.childNodes.length };
    if (n.attributes) r.attributes = [...n.attributes].flatMap(a => [a.name, a.value]);
    if (n.nodeType === 9) { r.documentURL = n.URL; r.baseURL = n.baseURI; }
    if (depth) { sent.add(n); r.children = [...n.childNodes].map(c => info(c, depth - 1)); }
    return r;
  };
  R.info = info; R.sent = sent; R.idOf = n => nodeIds.get(n); R.nodeOf = nodeOf;
  const element = P => { const n = nodeOf(P); if (n.nodeType !== 1) fail('Node is not an element'); return n; };

  // ---- inspector: DOM reads and edits
  R.children = P => {
    const n = nodeOf(P), d = P.depth ?? 1;
    sent.add(n);
    return { parentId: R.bid(n), nodes: [...n.childNodes].map(c => info(c, d === -1 ? -1 : d - 1)) };
  };
  // The path from the document to each node, as the setChildNodes events the client is missing (CDP's
  // pushNodesByBackendIdsToFrontend: how a picked element gets into an inspector's tree).
  R.pushPath = P => {
    const events = [], nodeIds = [];
    for (const b of P.backendNodeIds || []) {
      const n = nodes.get(b)?.deref();
      if (!n) { nodeIds.push(0); continue; }
      const chain = [];
      for (let a = n.parentNode; a; a = a.parentNode) chain.unshift(a);
      for (const a of chain) if (!sent.has(a)) { sent.add(a); events.push({ parentId: R.bid(a), nodes: [...a.childNodes].map(c => info(c, 0)) }); }
      nodeIds.push(R.bid(n));
    }
    return { events, nodeIds };
  };
  R.nodeAt = P => {
    const n = document.elementsFromPoint(P.x, P.y)[0] || document.documentElement;
    const id = R.bid(n);
    return { backendNodeId: id, nodeId: id, frameId: P.frameId };
  };
  R.outer = P => {
    const n = nodeOf(P);
    if (n.nodeType === 9) return { outerHTML: (n.doctype ? new XMLSerializer().serializeToString(n.doctype) : '') + n.documentElement.outerHTML };
    return { outerHTML: n.nodeType === 1 ? n.outerHTML : (n.nodeValue ?? '') };
  };
  R.setOuter = P => { element(P).outerHTML = P.outerHTML; return {}; };
  R.attrs = P => ({ attributes: [...(element(P).attributes)].flatMap(a => [a.name, a.value]) });
  R.setAttr = P => { element(P).setAttribute(P.name, P.value); return {}; };
  R.removeAttr = P => { element(P).removeAttribute(P.name); return {}; };
  R.removeNode = P => { nodeOf(P).remove(); return {}; };
  R.setValue = P => { nodeOf(P).nodeValue = P.value; return {}; };
  R.qs = P => { const n = nodeOf(P).querySelector(P.selector); return { nodeId: n ? R.bid(n) : 0 }; };
  R.qsa = P => ({ nodeIds: [...nodeOf(P).querySelectorAll(P.selector)].map(R.bid) });

  // ---- inspector: CSS. Matched rules come from document.styleSheets; a sheet the page may not read
  // (cross-origin) is named in anoaUnreadableSheets instead of being dropped without a word.
  const props = st => ({ cssProperties: [...st].map(name => ({ name, value: st.getPropertyValue(name), important: st.getPropertyPriority(name) === 'important' })), shorthandEntries: [] });
  R.computed = P => { const cs = getComputedStyle(element(P)); return { computedStyle: [...cs].map(name => ({ name, value: cs.getPropertyValue(name) })) }; };
  R.inline = P => ({ inlineStyle: props(element(P).style) });
  R.matched = P => {
    const el = element(P), rules = [], unreadable = [];
    const walk = (list, sheet) => {
      for (const r of list) {
        if (r instanceof CSSStyleRule) {
          const selectors = r.selectorText.split(',').map(t => t.trim());
          const matching = selectors.map((t, i) => { try { return el.matches(t) ? i : -1; } catch { return -1; } }).filter(i => i >= 0);
          if (matching.length) rules.push({ rule: { selectorList: { selectors: selectors.map(text => ({ text })), text: r.selectorText }, origin: 'regular',
                                                    style: props(r.style), styleSheetId: sheet.href || 'inline' }, matchingSelectors: matching });
        } else if (r instanceof CSSMediaRule) { if (matchMedia(r.media.mediaText).matches) walk(r.cssRules, sheet); }
        else if (r.cssRules) walk(r.cssRules, sheet);   // @supports, @layer, …
      }
    };
    for (const sh of document.styleSheets) { try { walk(sh.cssRules, sh); } catch (e) { unreadable.push(sh.href || '(inline)'); } }
    return { inlineStyle: props(el.style), matchedCSSRules: rules, anoaUnreadableSheets: unreadable };
  };
  R.describe = P => ({ node: info(nodeOf(P), P.depth ?? 0) });
  R.document = P => ({ root: info(document, P.depth ?? 1) });
  R.resolve = P => ({ object: R.remote(nodeOf(P), false) });
  // Cross-world node transfer: DOM events are shared between worlds, JS objects are not.
  addEventListener('__wkcdp_xfer', e => { R.xfer = e.composedPath()[0]; }, true);
  R.sendXfer = P => { nodeOf(P).dispatchEvent(new CustomEvent('__wkcdp_xfer', { bubbles: true, composed: true })); return {}; };
  R.takeXfer = () => { const n = R.xfer; R.xfer = null; if (!n) fail('Node is detached from document'); return { object: R.remote(n, false) }; };
  const rects = n => {
    if (n.nodeType === 1) return [...n.getClientRects()];
    const r = document.createRange(); r.selectNode(n); return [...r.getClientRects()];
  };
  R.quads = P => {
    const q = rects(nodeOf(P)).filter(r => r.width && r.height).map(r => [r.left, r.top, r.right, r.top, r.right, r.bottom, r.left, r.bottom]);
    if (!q.length) fail('Could not compute content quads.');
    return { quads: q };
  };
  R.box = P => {
    const n = nodeOf(P), el = n.nodeType === 1 ? n : n.parentElement;
    if (!el || !el.getClientRects().length) fail('Could not compute box model.');
    const r = el.getBoundingClientRect(), cs = getComputedStyle(el), px = p => parseFloat(cs[p]) || 0;
    const q = (l, t, rr, b) => [l, t, rr, t, rr, b, l, b];
    const border = q(r.left, r.top, r.right, r.bottom);
    const padding = q(r.left + px('borderLeftWidth'), r.top + px('borderTopWidth'), r.right - px('borderRightWidth'), r.bottom - px('borderBottomWidth'));
    const content = q(padding[0] + px('paddingLeft'), padding[1] + px('paddingTop'), padding[2] - px('paddingRight'), padding[5] - px('paddingBottom'));
    const margin = q(r.left - px('marginLeft'), r.top - px('marginTop'), r.right + px('marginRight'), r.bottom + px('marginBottom'));
    return { model: { content, padding, border, margin, width: r.width, height: r.height } };
  };
  R.scroll = P => {
    let n = nodeOf(P);
    if (n.nodeType !== 1) n = n.parentElement;
    if (n.scrollIntoViewIfNeeded) n.scrollIntoViewIfNeeded(true); else n.scrollIntoView({ block: 'center', inline: 'center' });
    return {};
  };
  R.files = P => {
    const el = nodeOf(P), dt = new DataTransfer();
    if (!(el instanceof HTMLInputElement) || el.type !== 'file') fail('Node is not a file input element');
    for (const f of P.files) dt.items.add(new File([Uint8Array.from(atob(f.data), c => c.charCodeAt(0))], f.name, { type: f.type }));
    el.files = dt.files;
    el.dispatchEvent(new Event('input', { bubbles: true, composed: true }));
    el.dispatchEvent(new Event('change', { bubbles: true }));
    return {};
  };
  R.layout = () => {
    const de = document.documentElement, vv = globalThis.visualViewport;
    const lv = { pageX: scrollX, pageY: scrollY, clientWidth: de.clientWidth, clientHeight: de.clientHeight };
    const v = { offsetX: vv?.offsetLeft ?? 0, offsetY: vv?.offsetTop ?? 0, pageX: vv?.pageLeft ?? scrollX, pageY: vv?.pageTop ?? scrollY,
      clientWidth: vv?.width ?? innerWidth, clientHeight: vv?.height ?? innerHeight, scale: vv?.scale ?? 1, zoom: 1 };
    const cs = { x: 0, y: 0, width: Math.max(de.scrollWidth, document.body?.scrollWidth ?? 0), height: Math.max(de.scrollHeight, document.body?.scrollHeight ?? 0) };
    return { layoutViewport: lv, visualViewport: v, contentSize: cs, cssLayoutViewport: lv, cssVisualViewport: v, cssContentSize: cs };
  };
})();
)JS";

// Page-world hooks, injected at document start: console, errors, lifecycle, same-document navigations.
inline const char* kPageHooksJS = R"JS(
(() => {
  const R = globalThis.__wkcdp; R.w = 0;
  const post = m => { try { webkit.messageHandlers.anoa.postMessage(JSON.stringify(m)); } catch {} };
  const types = { log: 'log', debug: 'debug', info: 'info', error: 'error', warn: 'warning', dir: 'dir', dirxml: 'dirxml', table: 'table', trace: 'trace', clear: 'clear', count: 'count', timeEnd: 'timeEnd' };
  for (const [m, type] of Object.entries(types)) {
    const orig = console[m];
    console[m] = function (...args) {
      try { post({ t: 'console', type, args: JSON.stringify(args.map(a => R.remote(a, false))) }); } catch {}
      return orig.apply(this, args);
    };
  }
  addEventListener('error', e => {
    if (!(e instanceof ErrorEvent)) return;
    const d = R.exc(e.error ?? e.message);
    d.lineNumber = Math.max(0, (e.lineno || 1) - 1); d.columnNumber = Math.max(0, (e.colno || 1) - 1); d.url = e.filename;
    post({ t: 'exc', d: JSON.stringify(d) });
  }, true);
  addEventListener('unhandledrejection', e => post({ t: 'exc', d: JSON.stringify(R.exc(e.reason, 'Uncaught (in promise)')) }));
  document.addEventListener('DOMContentLoaded', () => post({ t: 'dcl' }), { once: true });
  // While a screencast runs: tell the engine the page changed (at most once a frame), so an idle page costs
  // nothing and a change shows at once.
  let dirtyQueued = false;
  const dirty = () => { if (dirtyQueued) return; dirtyQueued = true; requestAnimationFrame(() => { dirtyQueued = false; post({ t: 'dirty' }); }); };
  R.castWatch = on => {
    if (on && !R.castObserver) {
      R.castObserver = new MutationObserver(dirty);
      R.castObserver.observe(document, { subtree: true, childList: true, attributes: true, characterData: true });
      addEventListener('scroll', dirty, { capture: true, passive: true });
    } else if (!on && R.castObserver) {
      R.castObserver.disconnect(); R.castObserver = null;
      removeEventListener('scroll', dirty, { capture: true });
    }
  };

  // ---- inspector: DOM change events, while a session has DOM enabled. Only nodes the client knows are
  // reported (CDP's rule): inserts/removes under a parent whose children it was sent, attribute and text changes
  // on nodes it has an id for, a child count for a known parent it never expanded.
  const isOverlay = n => n && n.localName === 'anoa-overlay';
  R.domWatch = on => {
    if (on && !R.domObserver) {
      R.domObserver = new MutationObserver(records => {
        const ev = [];
        for (const m of records) {
          const target = m.target, tid = R.idOf(target);
          if (isOverlay(target)) continue;
          if (m.type === 'childList') {
            if (!tid) continue;
            if (R.sent.has(target)) {
              for (const n of m.removedNodes) { const id = R.idOf(n); if (id && !isOverlay(n)) ev.push(['DOM.childNodeRemoved', { parentNodeId: tid, nodeId: id }]); }
              for (const n of m.addedNodes) {
                if (isOverlay(n) || n.parentNode !== target) continue;
                const prev = n.previousSibling ? R.bid(n.previousSibling) : 0;
                ev.push(['DOM.childNodeInserted', { parentNodeId: tid, previousNodeId: prev, node: R.info(n, 0) }]);
              }
            } else ev.push(['DOM.childNodeCountUpdated', { nodeId: tid, childNodeCount: target.childNodes.length }]);
          } else if (m.type === 'attributes' && tid) {
            const v = target.getAttribute(m.attributeName);
            ev.push(v === null ? ['DOM.attributeRemoved', { nodeId: tid, name: m.attributeName }]
                               : ['DOM.attributeModified', { nodeId: tid, name: m.attributeName, value: v }]);
          } else if (m.type === 'characterData' && tid) ev.push(['DOM.characterDataModified', { nodeId: tid, characterData: target.data }]);
        }
        if (ev.length) post({ t: 'dom', events: JSON.stringify(ev) });
      });
      R.domObserver.observe(document, { subtree: true, childList: true, attributes: true, characterData: true });
    } else if (!on && R.domObserver) { R.domObserver.disconnect(); R.domObserver = null; }
  };

  // ---- inspector: highlight (Overlay.highlightNode / highlightRect) drawn in the page, so a screencast shows it.
  // One host element with a closed shadow root, transparent to the mouse, above everything.
  const rgba = (c, d) => c ? `rgba(${c.r | 0},${c.g | 0},${c.b | 0},${c.a ?? 1})` : d;
  const overlayRoot = () => {
    let host = document.querySelector('anoa-overlay');
    if (!host) {
      host = document.createElement('anoa-overlay');
      host.style.cssText = 'all:initial;position:fixed;inset:0;pointer-events:none;z-index:2147483647;display:block';
      R.overlayShadow = host.attachShadow({ mode: 'closed' });
      document.documentElement.append(host);
    }
    return R.overlayShadow;
  };
  const box = (r, color, border) => `<div style="position:fixed;left:${r.left}px;top:${r.top}px;width:${r.width}px;height:${r.height}px;background:${color};${border ? 'outline:1px dashed ' + border : ''}"></div>`;
  const drawNode = (n, cfg = {}) => {
    const el = n.nodeType === 1 ? n : n.parentElement;
    if (!el) return;
    const r = el.getBoundingClientRect(), cs = getComputedStyle(el), px = k => parseFloat(cs[k]) || 0;
    const margin = { left: r.left - px('marginLeft'), top: r.top - px('marginTop'), width: r.width + px('marginLeft') + px('marginRight'), height: r.height + px('marginTop') + px('marginBottom') };
    const content = { left: r.left + px('borderLeftWidth') + px('paddingLeft'), top: r.top + px('borderTopWidth') + px('paddingTop'),
      width: r.width - px('borderLeftWidth') - px('borderRightWidth') - px('paddingLeft') - px('paddingRight'),
      height: r.height - px('borderTopWidth') - px('borderBottomWidth') - px('paddingTop') - px('paddingBottom') };
    const label = el.localName + (el.id ? '#' + el.id : '') + (el.classList.length ? '.' + [...el.classList].join('.') : '') + ` ${Math.round(r.width)}×${Math.round(r.height)}`;
    const tip = `<div style="position:fixed;left:${Math.max(0, r.left)}px;top:${r.top > 24 ? r.top - 22 : r.bottom + 2}px;font:11px/18px system-ui,sans-serif;padding:0 6px;border-radius:3px;background:#222c;color:#fff;white-space:nowrap">${label.replace(/[<&]/g, c => c === '<' ? '&lt;' : '&amp;')}</div>`;
    overlayRoot().innerHTML = box(margin, rgba(cfg.marginColor, 'rgba(246,178,107,.55)')) + box(r, rgba(cfg.borderColor, 'rgba(255,229,153,.55)'))
      + box(content, rgba(cfg.contentColor, 'rgba(111,168,220,.6)')) + (cfg.showInfo === false ? '' : tip);
  };
  R.highlight = P => { drawNode(R.nodeOf(P), P.highlightConfig || {}); return {}; };
  R.highlightRect = P => { overlayRoot().innerHTML = box({ left: P.x, top: P.y, width: P.width, height: P.height }, rgba(P.color, 'rgba(111,168,220,.6)'), P.outlineColor && rgba(P.outlineColor)); return {}; };
  R.unhighlight = () => { document.querySelector('anoa-overlay')?.remove(); R.overlayShadow = null; return {}; };

  // ---- inspector: pick an element (Overlay.setInspectMode). Hover highlights, a click selects and is kept from
  // the page; the engine turns the selection into Overlay.inspectNodeRequested.
  const under = e => document.elementsFromPoint(e.clientX, e.clientY)[0];
  const swallow = e => { e.preventDefault(); e.stopImmediatePropagation(); };
  const onHover = e => { const el = under(e); if (el) drawNode(el, R.inspectCfg); };
  const onPick = e => { swallow(e); const el = under(e); if (el) post({ t: 'inspect', backendNodeId: R.bid(el) }); };
  R.inspectMode = P => {
    const on = P.mode && P.mode !== 'none';
    R.inspectCfg = P.highlightConfig || {};
    for (const [type, fn] of [['mousemove', onHover], ['click', onPick], ['mousedown', swallow], ['mouseup', swallow], ['pointerdown', swallow], ['pointerup', swallow]])
      on ? addEventListener(type, fn, true) : removeEventListener(type, fn, true);
    if (!on) R.unhighlight();
    return {};
  };
  for (const m of ['pushState', 'replaceState']) {
    const orig = history[m];
    history[m] = function (...a) { const r = orig.apply(this, a); post({ t: 'samedoc', url: location.href, type: 'historyApi' }); return r; };
  }
  addEventListener('popstate', () => post({ t: 'samedoc', url: location.href, type: 'historyApi' }));
  addEventListener('hashchange', () => post({ t: 'samedoc', url: location.href, type: 'fragment' }));
})();
)JS";

// `world` is carried in the message because WebKitGTK does not report the sender's world.
// Per-tab emulation done in the page (offline, geolocation, and prefers-color-scheme where the platform has
// no native override). Installed at document start and re-run when a setting changes; `E` is the state.
inline std::string emulationJS(const std::string& state) {
    return "(() => { const E = " + state + R"JS(;
  const st = window.__anoaEmu || (window.__anoaEmu = {});
  if (!st.installed) {
    st.installed = true;
    const of = window.fetch;
    if (of) window.fetch = function (...a) { return st.offline ? Promise.reject(new TypeError('Failed to fetch')) : of.apply(this, a); };
    const os = XMLHttpRequest.prototype.send;
    XMLHttpRequest.prototype.send = function (...a) {
      if (!st.offline) return os.apply(this, a);
      const x = this;
      setTimeout(() => { x.dispatchEvent(new ProgressEvent('error')); x.dispatchEvent(new ProgressEvent('loadend')); }, 0);
    };
    const WS = window.WebSocket;
    if (WS) {
      const W = function (...a) { if (st.offline) throw new DOMException('The network is offline', 'NetworkError'); return new WS(...a); };
      W.prototype = WS.prototype;
      Object.assign(W, { CONNECTING: 0, OPEN: 1, CLOSING: 2, CLOSED: 3 });
      window.WebSocket = W;
    }
    try { Object.defineProperty(Navigator.prototype, 'onLine', { configurable: true, get() { return !st.offline; } }); } catch (e) {}
    const mm = window.matchMedia.bind(window);
    window.matchMedia = function (q) {
      const r = mm(q);
      if (!st.scheme || !/prefers-color-scheme/.test(q)) return r;
      const matches = /dark/.test(q) ? st.scheme === 'dark' : /light/.test(q) ? st.scheme === 'light' : r.matches;
      const noop = () => {};
      return { matches, media: r.media, onchange: null, addListener: noop, removeListener: noop,
               addEventListener: noop, removeEventListener: noop, dispatchEvent: () => false };
    };
    const g = navigator.geolocation;
    if (g) {
      const gc = g.getCurrentPosition.bind(g), wp = g.watchPosition.bind(g);
      const pos = () => ({ coords: { latitude: st.geo.latitude, longitude: st.geo.longitude, accuracy: st.geo.accuracy || 10,
                                     altitude: null, altitudeAccuracy: null, heading: null, speed: null }, timestamp: Date.now() });
      g.getCurrentPosition = (ok, err, o) => st.geo ? void setTimeout(() => ok(pos()), 0) : gc(ok, err, o);
      g.watchPosition = (ok, err, o) => st.geo ? (setTimeout(() => ok(pos()), 0), 1) : wp(ok, err, o);
    }
  }
  if (E.dpr) {
    if (!('dprOrig' in st)) st.dprOrig = Object.getOwnPropertyDescriptor(window, 'devicePixelRatio') || null;
    try { Object.defineProperty(window, 'devicePixelRatio', { configurable: true, get: () => st.dpr }); } catch (e) {}
  } else if ('dprOrig' in st) {
    try { if (st.dprOrig) Object.defineProperty(window, 'devicePixelRatio', st.dprOrig); else delete window.devicePixelRatio; } catch (e) {}
    delete st.dprOrig;
  }
  st.dpr = E.dpr || null;
  const was = !!st.offline;
  st.offline = !!E.offline; st.scheme = E.scheme || null; st.geo = E.geo || null;
  if (was !== st.offline) dispatchEvent(new Event(st.offline ? 'offline' : 'online'));
})();)JS";
}

inline std::string bindingJS(const std::string& name, const std::string& world) {
    auto n = jsString(name);
    return "globalThis[" + n + "] = (p) => webkit.messageHandlers.anoa.postMessage(JSON.stringify({ t: 'binding', name: " + n +
           ", world: " + jsString(world) + ", payload: String(p) }));";
}
