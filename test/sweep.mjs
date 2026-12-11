// Every command, every variant, three ways: the CLI, MCP over stdio, MCP over HTTP.
//
// Each step drives the browser through the surface under test, then checks the *effect* through an
// independent probe (a separate `eval` process) rather than trusting the command's own report. A
// command that exits 0 and does nothing fails here.
//
// usage: node sweep.mjs   (ANOA_BIN overrides ../build/anoa; SWEEP_ONLY=cli|stdio|http runs one surface)
import { spawn, spawnSync } from 'node:child_process';
import { Worker } from 'node:worker_threads';
import { createServer } from 'node:net';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';

const bin = process.env.ANOA_BIN ?? new URL('../build/anoa', import.meta.url).pathname;
const tmp = mkdtempSync(join(tmpdir(), 'anoa-sweep-'));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const sleep = ms => new Promise(r => setTimeout(r, ms));

// ------------------------------------------------------------------ fixture

const INDEX_HTML = `<!doctype html><meta name=viewport content="width=device-width"><title>Sweep</title>
<h1>Sweep page</h1>
<input id=q aria-label=Query>
<button id=go onclick="out.textContent='got '+q.value">Go</button>
<p id=out></p>
<input id=f type=file multiple aria-label=Files onchange="filelist.textContent=[...this.files].map(f=>f.name+':'+f.size).join(',')">
<p id=filelist></p>
<a id=next href="/page2">Next page</a> <a id=slowlink href="/slow">Slow page</a>
<input id=keys aria-label=Keys onkeydown="window.__keys=(window.__keys||[]).concat(event.key)">
<button id=show onclick="setTimeout(()=>{const d=document.createElement('div');d.id='late';d.textContent='late text';document.body.append(d)},300)">Show</button>
<button id=hide onclick="setTimeout(()=>document.getElementById('gone').remove(),300)">Hide</button><div id=gone>gone soon</div>
<button id=boom onclick="setTimeout(()=>{throw new Error('boom-err')})">Boom</button>
<button id=fetchbtn onclick="setTimeout(()=>fetch('/api?x=1').then(r=>r.json()).then(j=>apiout.textContent=j.ok),100)">Fetch</button><p id=apiout></p>
<a id=dl href="/dl">Download</a>
<div style="height:4000px"></div>
<script>
console.log('hello-log'); console.warn('warn-log');
window.__m = [];
for (const t of ['mousemove', 'mousedown', 'mouseup']) addEventListener(t, e => __m.push(t + ':' + e.clientX + ',' + e.clientY));
addEventListener('wheel', e => __m.push('wheel:' + Math.round(e.deltaY) + '@' + e.clientX + ',' + e.clientY));
</script>`;

// The site runs on its own thread: the CLI is driven with spawnSync, which blocks this one.
const site = new Worker(`
  const { createServer } = require('node:http');
  const { parentPort } = require('node:worker_threads');
  const INDEX_HTML = ${JSON.stringify(INDEX_HTML)};
  const srv = createServer((req, res) => {
    const path = req.url.split('?')[0];
    if (path === '/') { res.setHeader('content-type', 'text/html'); return res.end(INDEX_HTML); }
    if (path === '/page2') { res.setHeader('content-type', 'text/html'); return res.end('<!doctype html><title>Page2</title><p>second page</p>'); }
    if (path === '/slow') { setTimeout(() => { res.setHeader('content-type', 'text/html'); res.end('<!doctype html><title>Slow</title><p>slow page</p>'); }, 2500); return; }
    if (path === '/api') { res.setHeader('content-type', 'application/json'); return res.end('{"ok":"yes"}'); }
    if (path === '/headers') {
      res.setHeader('content-type', 'text/html');
      return res.end('<!doctype html><title>Headers</title><pre id=h>' + JSON.stringify(req.headers).replace(/</g, '') + '</pre>');
    }
    if (path === '/dl') {
      res.setHeader('content-type', 'application/octet-stream');
      res.setHeader('content-disposition', 'attachment; filename="sweep.txt"');
      return res.end('download-body');
    }
    res.statusCode = 404; res.end('nope');
  });
  srv.listen(0, '127.0.0.1', () => parentPort.postMessage(srv.address().port));
`, { eval: true });
const sitePort = await new Promise(r => site.once('message', r));
const ORIGIN = `http://127.0.0.1:${sitePort}`;
const INDEX = `${ORIGIN}/`, PAGE2 = `${ORIGIN}/page2`;
// A one-cookie Firefox profile for `cookies import`.
const FF_PROFILE = join(tmp, 'firefox-profile');
{
  process.removeAllListeners('warning');   // node:sqlite is experimental and says so
  const { DatabaseSync } = await import('node:sqlite');
  mkdirSync(FF_PROFILE);
  const db = new DatabaseSync(join(FF_PROFILE, 'cookies.sqlite'));
  db.exec(`CREATE TABLE moz_cookies (id INTEGER PRIMARY KEY, originAttributes TEXT NOT NULL DEFAULT '', name TEXT, value TEXT, host TEXT,
           path TEXT, expiry INTEGER, isSecure INTEGER, isHttpOnly INTEGER, sameSite INTEGER DEFAULT 0)`);
  db.prepare("INSERT INTO moz_cookies(name, value, host, path, expiry, isSecure, isHttpOnly) VALUES('imp', 'orted', '127.0.0.1', '/', ?, 0, 0)")
    .run(Math.floor(Date.now() / 1000) + 3600);
  db.close();
}
writeFileSync(join(tmp, 'a.txt'), 'aaa');
writeFileSync(join(tmp, 'b.txt'), 'bbbbb');

// ------------------------------------------------------------------ browser + probes

const PORT = await freePort();
const run = (args, input) => {
  const r = spawnSync(bin, args, { encoding: 'utf8', input, timeout: 60000 });
  return { code: r.status, out: (r.stdout || '').trim(), err: (r.stderr || '').trim() };
};
const anoa = (...args) => run([...args, '--port', String(PORT)]);

/** The independent check: a fresh process evaluating in the active tab (or `tab`). */
function probe(js, tab) {
  const r = anoa(...(tab ? ['--tab', tab] : []), 'eval', `JSON.stringify(${js})`);
  assert.equal(r.code, 0, `probe ${js}: ${r.err}`);
  return r.out === '' || r.out === 'undefined' ? undefined : JSON.parse(r.out);
}

async function until(fn, ms = 5000) {
  const end = Date.now() + ms;
  for (;;) { try { const v = fn(); if (v) return v; } catch {} if (Date.now() > end) return fn(); await sleep(50); }
}

let browser = spawn(bin, ['--headless', '--port', String(PORT), `--user-data-dir=${join(tmp, 'profile')}`], { stdio: 'ignore' });
for (let i = 0; anoa('status').code !== 0; i++) { assert.ok(i < 300, 'browser never came up'); await sleep(100); }

// ------------------------------------------------------------------ the three surfaces

const surfaces = {
  cli: {
    async call(cliArgs) { const r = anoa(...cliArgs); return { ok: r.code === 0, text: r.code === 0 ? r.out : r.err, code: r.code }; },
  },
  stdio: (() => {
    const proc = spawn(bin, ['mcp', '--port', String(PORT)], { stdio: ['pipe', 'pipe', 'pipe'] });
    let buf = '', log = '', id = 0;
    const waiting = new Map();
    proc.stdout.on('data', d => {
      buf += d;
      for (let i; (i = buf.indexOf('\n')) >= 0;) {
        const line = buf.slice(0, i); buf = buf.slice(i + 1);
        if (!line.trim()) continue;
        const msg = JSON.parse(line);   // stdout must carry nothing but JSON-RPC
        waiting.get(msg.id)?.(msg); waiting.delete(msg.id);
      }
    });
    proc.stderr.on('data', d => (log += d));
    const request = (method, params) => new Promise((resolve, reject) => {
      const my = ++id;
      const t = setTimeout(() => reject(new Error(`${method} timed out\n${log}`)), 60000);
      waiting.set(my, m => { clearTimeout(t); resolve(m); });
      proc.stdin.write(JSON.stringify({ jsonrpc: '2.0', id: my, method, params }) + '\n');
    });
    return {
      proc, request,
      async call(_, tool, args = {}) {
        const r = await request('tools/call', { name: tool, arguments: args });
        if (r.error) return { ok: false, text: r.error.message };
        return { ok: !r.result.isError, text: r.result.content.map(c => c.text).join('\n').trim() };
      },
    };
  })(),
  http: {
    id: 0,
    async call(_, tool, args = {}) {
      const res = await fetch(`http://127.0.0.1:${PORT}/mcp`, {
        method: 'POST', headers: { 'content-type': 'application/json', accept: 'application/json, text/event-stream' },
        body: JSON.stringify({ jsonrpc: '2.0', id: ++this.id, method: 'tools/call', params: { name: tool, arguments: args } }),
      });
      const body = await res.json();
      if (body.error) return { ok: false, text: body.error.message };
      return { ok: !body.result.isError, text: body.result.content.map(c => c.text).join('\n').trim() };
    },
  },
};

// stdio handshake + tool list sanity, once
{
  const init = await surfaces.stdio.request('initialize', { protocolVersion: '2025-06-18', capabilities: {}, clientInfo: { name: 'sweep', version: '1' } });
  assert.equal(init.result.serverInfo.name, 'anoa');
  surfaces.stdio.proc.stdin.write(JSON.stringify({ jsonrpc: '2.0', method: 'notifications/initialized' }) + '\n');
}

// ------------------------------------------------------------------ steps
//
// A step is: name, the CLI argv, the MCP tool + arguments, and a check over (result, surface).
// `S` is filled in per surface so steps read the same everywhere.

const steps = [];
const step = (name, cli, mcp, check) => steps.push({ name, cli, mcp, check });
const ok = r => assert.ok(r.ok, r.text);
const fails = r => assert.ok(!r.ok, `expected a failure, got: ${r.text}`);
const json = r => { ok(r); return JSON.parse(r.text); };
const reset = () => { const r = anoa('open', INDEX); assert.equal(r.code, 0, r.err); };

// navigate
step('open', ['open', INDEX], ['browser_open', { url: INDEX }], r => {
  ok(r); assert.match(r.text, /127\.0\.0\.1/);
  assert.equal(probe('document.title'), 'Sweep');
});
step('open --json', ['open', INDEX, '--json'], ['browser_open', { url: INDEX, json: true }], r => {
  assert.equal(json(r).url, INDEX);
});
step('status', ['status'], ['browser_status', {}], r => { ok(r); assert.match(r.text, /Sweep/); });
step('status --json', ['status', '--json'], ['browser_status', { json: true }], r => {
  const j = json(r); assert.ok(JSON.stringify(j).includes(INDEX), r.text);
});
step('open page2 then back', ['open', PAGE2], ['browser_open', { url: PAGE2 }], r => { ok(r); assert.equal(probe('document.title'), 'Page2'); });
step('back', ['back'], ['browser_back', {}], async r => { ok(r); assert.equal(await until(() => probe('document.title') === 'Sweep' && 'Sweep'), 'Sweep'); });
step('forward', ['forward'], ['browser_forward', {}], async r => { ok(r); assert.equal(await until(() => probe('document.title') === 'Page2' && 'Page2'), 'Page2'); });
step('reload', ['reload'], ['browser_reload', {}], { before: () => { reset(); probe('window.__r = 1'); } , after: async r => {
  ok(r); assert.equal(await until(() => probe('window.__r') === undefined && 'gone'), 'gone', 'reload kept the old document');
} });

// inspect
step('snapshot', ['snapshot'], ['browser_snapshot', {}], r => {
  ok(r); assert.match(r.text, /Sweep page/); assert.match(r.text, /@e\d+/);
});
step('snapshot -i --json', ['snapshot', '-i', '--json'], ['browser_snapshot', { interactive: true, json: true }], r => {
  const els = json(r).elements;
  assert.ok(els.some(e => e.role === 'textbox' && /Query/.test(e.name)), JSON.stringify(els));
  assert.ok(els.some(e => e.role === 'button' && e.name === 'Go'));
});
step('click by ref from snapshot', null, null, async (_, S) => {
  const els = json(await S.call(['snapshot', '-i', '--json'], 'browser_snapshot', { interactive: true, json: true })).elements;
  const box = els.find(e => /Query/.test(e.name)).ref, go = els.find(e => e.name === 'Go').ref;
  ok(await S.call(['fill', box, 'by-ref'], 'browser_fill', { target: box, text: 'by-ref' }));
  ok(await S.call(['click', go], 'browser_click', { target: go }));
  assert.equal(probe('out.textContent'), 'got by-ref');
});
step('find role', ['find', 'role', 'button'], ['browser_find', { by: 'role', value: 'button' }], r => {
  ok(r); for (const n of ['Go', 'Show', 'Hide', 'Boom', 'Fetch']) assert.match(r.text, new RegExp(n));
});
step('find role --nth 2', ['find', 'role', 'button', '--nth', '2'], ['browser_find', { by: 'role', value: 'button', nth: 2 }], r => {
  ok(r); assert.match(r.text, /Show/); assert.doesNotMatch(r.text, /\bGo\b/);
});
step('find text', ['find', 'text', 'Next page'], ['browser_find', { by: 'text', value: 'Next page' }], r => { ok(r); assert.match(r.text, /@e\d+.*link/); });
step('find selector --json', ['find', 'selector', '#q', '--json'], ['browser_find', { by: 'selector', value: '#q', json: true }], r => {
  const j = json(r); const list = Array.isArray(j) ? j : j.elements ?? j.matches;
  assert.equal(list.length, 1, r.text); assert.match(list[0].ref, /^@e\d+$/);
});
step('fill', ['fill', '#q', 'hello'], ['browser_fill', { target: '#q', text: 'hello' }], r => { ok(r); assert.equal(probe('q.value'), 'hello'); });
step('get value', ['get', 'value', '#q'], ['browser_get', { what: 'value', target: '#q' }], r => { ok(r); assert.equal(r.text, 'hello'); });
step('click', ['click', '#go'], ['browser_click', { target: '#go' }], r => { ok(r); assert.equal(probe('out.textContent'), 'got hello'); });
step('get text <target>', ['get', 'text', '#out'], ['browser_get', { what: 'text', target: '#out' }], r => { ok(r); assert.equal(r.text, 'got hello'); });
step('get text (page)', ['get', 'text'], ['browser_get', { what: 'text' }], r => { ok(r); assert.match(r.text, /Sweep page/); assert.match(r.text, /got hello/); });
step('get html', ['get', 'html', '#out'], ['browser_get', { what: 'html', target: '#out' }], r => { ok(r); assert.equal(r.text, '<p id="out">got hello</p>'); });
step('get attr', ['get', 'attr', '#next', 'href'], ['browser_get', { what: 'attr', target: '#next', name: 'href' }], r => { ok(r); assert.equal(r.text, '/page2'); });
step('get title', ['get', 'title'], ['browser_get', { what: 'title' }], r => { ok(r); assert.equal(r.text, 'Sweep'); });
step('get url', ['get', 'url'], ['browser_get', { what: 'url' }], r => { ok(r); assert.equal(r.text, INDEX); });
step('get --json', ['get', 'value', '#q', '--json'], ['browser_get', { what: 'value', target: '#q', json: true }], r => {
  assert.ok(JSON.stringify(json(r)).includes('hello'), r.text);
});
step('eval', ['eval', '6*7'], ['browser_eval', { expression: '6*7' }], r => { ok(r); assert.equal(r.text, '42'); });
step('eval awaits promises', ['eval', 'new Promise(r=>setTimeout(()=>r("late"),50))'], ['browser_eval', { expression: 'new Promise(r=>setTimeout(()=>r("late"),50))' }], r => {
  ok(r); assert.equal(r.text, 'late');
});
step('eval throws -> failure', ['eval', 'nope.nope'], ['browser_eval', { expression: 'nope.nope' }], r => { fails(r); assert.match(r.text, /nope/); });
step('click a missing element -> failure', ['click', '#missing'], ['browser_click', { target: '#missing' }], r => fails(r));

// interact
step('type', ['type', 'abc'], ['browser_type', { text: 'abc' }], { before: () => probe('(keys.value="", keys.focus(), 1)'), after: r => {
  ok(r); assert.equal(probe('keys.value'), 'abc');
} });
step('press', ['press', 'Enter'], ['browser_press', { key: 'Enter' }], { before: () => probe('(window.__keys=[], keys.focus(), 1)'), after: r => {
  ok(r); assert.deepEqual(probe('window.__keys'), ['Enter']);
} });
step('press Tab moves focus', ['press', 'Tab'], ['browser_press', { key: 'Tab' }], { before: () => probe('(q.focus(), 1)'), after: r => {
  ok(r); assert.equal(probe('document.activeElement.id'), 'go');
} });
step('scroll (default 400 down)', ['scroll'], ['browser_scroll', {}], { before: () => probe('(scrollTo(0,0), 1)'), after: async r => {
  ok(r); assert.equal(await until(() => probe('Math.round(scrollY)') === 400 && 400), 400);
} });
step('scroll --by', ['scroll', '--by', '1000'], ['browser_scroll', { by: 1000 }], async r => {
  ok(r); assert.equal(await until(() => probe('Math.round(scrollY)') === 1400 && 1400), 1400);
});
step('scroll --up', ['scroll', '--up'], ['browser_scroll', { up: true }], async r => {
  ok(r); assert.equal(await until(() => probe('Math.round(scrollY)') === 1000 && 1000), 1000);
});
step('scroll --bottom', ['scroll', '--bottom'], ['browser_scroll', { bottom: true }], async r => {
  ok(r); assert.ok(await until(() => probe('Math.round(scrollY + innerHeight) >= document.documentElement.scrollHeight - 2')), 'not at the bottom');
});
step('scroll --top', ['scroll', '--top'], ['browser_scroll', { top: true }], async r => {
  ok(r); assert.equal(await until(() => probe('Math.round(scrollY)') === 0 && 'top'), 'top');
});
step('mouse move', ['mouse', 'move', '50', '60'], ['browser_mouse', { action: 'move', x: 50, y: 60 }], { before: () => probe('(__m.length=0, 1)'), after: async r => {
  ok(r); assert.ok(await until(() => probe('__m').includes('mousemove:50,60')), JSON.stringify(probe('__m')));
} });
step('mouse down', ['mouse', 'down', '50', '60'], ['browser_mouse', { action: 'down', x: 50, y: 60 }], async r => {
  ok(r); assert.ok(await until(() => probe('__m').includes('mousedown:50,60')), JSON.stringify(probe('__m')));
});
step('mouse up', ['mouse', 'up', '70', '80'], ['browser_mouse', { action: 'up', x: 70, y: 80 }], async r => {
  ok(r); assert.ok(await until(() => probe('__m').includes('mouseup:70,80')), JSON.stringify(probe('__m')));
});
step('mouse wheel', ['mouse', 'wheel', '120', '50', '60'], ['browser_mouse', { action: 'wheel', dy: 120, x: 50, y: 60 }], { before: () => probe('(scrollTo(0,0), __m.length=0, 1)'), after: async r => {
  ok(r); assert.ok(await until(() => probe('__m').some(e => e.startsWith('wheel:120@50,60'))), JSON.stringify(probe('__m')));
  assert.ok(await until(() => probe('scrollY') > 0), 'wheel did not scroll the page');
} });
step('upload', ['upload', '#f', join(tmp, 'a.txt'), join(tmp, 'b.txt')], ['browser_upload', { target: '#f', files: [join(tmp, 'a.txt'), join(tmp, 'b.txt')] }], async r => {
  ok(r); assert.equal(await until(() => probe('filelist.textContent') || ''), 'a.txt:3,b.txt:5');
});
step('upload a missing file -> failure', ['upload', '#f', join(tmp, 'missing.txt')], ['browser_upload', { target: '#f', files: [join(tmp, 'missing.txt')] }], r => fails(r));

// wait
step('wait --selector', ['wait', '--selector', '#late', '--timeout', '5000'], ['browser_wait', { selector: '#late', timeout: 5000 }],
  { before: () => probe('(document.getElementById("late")?.remove(), show.click(), 1)'), after: r => { ok(r); assert.equal(probe('!!document.getElementById("late")'), true); } });
step('wait --text', ['wait', '--text', 'late text', '--timeout', '5000'], ['browser_wait', { text: 'late text', timeout: 5000 }],
  { before: () => probe('(document.getElementById("late")?.remove(), show.click(), 1)'), after: r => { ok(r); assert.match(probe('document.body.innerText'), /late text/); } });
step('wait --fn', ['wait', '--fn', 'window.__flag === 3', '--timeout', '5000'], ['browser_wait', { fn: 'window.__flag === 3', timeout: 5000 }],
  { before: () => probe('(window.__flag = 0, setTimeout(() => window.__flag = 3, 300), 1)'), after: r => { ok(r); assert.equal(probe('window.__flag'), 3); } });
step('wait --state hidden', ['wait', '#gone', '--state', 'hidden', '--timeout', '5000'], ['browser_wait', { selector: '#gone', state: 'hidden', timeout: 5000 }],
  { before: () => { reset(); probe('(hide.click(), 1)'); }, after: r => { ok(r); assert.equal(probe('!!document.getElementById("gone")'), false); } });
step('wait --ms', ['wait', '--ms', '300'], ['browser_wait', { ms: 300 }], { before: function () { this.t = Date.now(); }, after: function (r) {
  ok(r); assert.ok(Date.now() - this.t >= 300, `returned after ${Date.now() - this.t}ms`);
} });
step('wait --network-idle', ['wait', '--network-idle', '--timeout', '5000'], ['browser_wait', { network_idle: true, timeout: 5000 }],
  { before: () => probe('(apiout.textContent="", fetchbtn.click(), 1)'), after: r => { ok(r); assert.equal(probe('apiout.textContent'), 'yes'); } });
step('wait --url', ['wait', '--url', '/page2', '--timeout', '5000'], ['browser_wait', { url: '/page2', timeout: 5000 }],
  { before: () => { reset(); probe('(setTimeout(() => next.click(), 300), 1)'); }, after: r => { ok(r); assert.equal(probe('location.pathname'), '/page2'); } });
// A navigation still provisional (here: a server that takes 2.5 s to answer) leaves the old document complete
// at the old URL; wait --load used to give up watching after 1.5 s and return on the old page.
step('wait --load through a slow navigation', ['wait', '--load'], ['browser_wait', { load: true }],
  { before: () => { reset(); probe('(slowlink.click(), 1)'); }, after: r => { ok(r); assert.equal(probe('location.pathname'), '/slow'); assert.equal(probe('document.title'), 'Slow'); } });
step('wait --load', ['wait', '--load'], ['browser_wait', { load: true }], r => { ok(r); assert.equal(probe('document.readyState'), 'complete'); });
step('wait times out -> failure', ['wait', '--selector', '#never', '--timeout', '300'], ['browser_wait', { selector: '#never', timeout: 300 }], r => fails(r));

// debug
step('console', ['console'], ['browser_console', {}], { before: reset, after: r => { ok(r); assert.match(r.text, /hello-log/); assert.match(r.text, /warn-log/); } });
step('console --level warn', ['console', '--level', 'warn'], ['browser_console', { level: 'warn' }], r => {
  ok(r); assert.match(r.text, /warn-log/); assert.doesNotMatch(r.text, /hello-log/);
});
step('console --json', ['console', '--json'], ['browser_console', { json: true }], r => { assert.ok(JSON.stringify(json(r)).includes('hello-log')); });
step('console --clear', ['console', '--clear'], ['browser_console', { clear: true }], r => {
  ok(r); const after = anoa('console'); assert.doesNotMatch(after.out, /hello-log/, 'clear did not forget');
});
step('errors', ['errors'], ['browser_errors', {}], { before: () => probe('(boom.click(), 1)'), after: async r => {
  ok(r);
  if (!/boom-err/.test(r.text)) { await sleep(200); r = await r.again(); }
  assert.match(r.text, /boom-err/);
} });
step('errors --json --clear', ['errors', '--json'], ['browser_errors', { json: true }], r => { assert.ok(JSON.stringify(json(r)).includes('boom-err')); });
step('network', ['network'], ['browser_network', {}], { before: () => { reset(); probe('(fetchbtn.click(), 1)'); anoa('wait', '--network-idle', '--timeout', '5000'); }, after: r => {
  ok(r); assert.match(r.text, /\/api\?x=1/); assert.match(r.text, /200/);
} });
step('network --clear', ['network', '--clear'], ['browser_network', { clear: true }], r => {
  ok(r); assert.equal(JSON.parse(anoa('network', '--json').out).count, 0);
});

// state
step('cookies set', ['cookies', 'set', 'sk', 'sv'], ['browser_cookies', { action: 'set', name: 'sk', value: 'sv' }], { before: () => { reset(); anoa('cookies', 'clear'); }, after: r => {
  ok(r); assert.match(probe('document.cookie'), /sk=sv/);
} });
step('cookies set --url', ['cookies', 'set', 'other', 'ov', '--url', INDEX], ['browser_cookies', { action: 'set', name: 'other', value: 'ov', url: INDEX }], r => {
  ok(r); assert.match(probe('document.cookie'), /other=ov/);
});
step('cookies (list)', ['cookies'], ['browser_cookies', {}], r => { ok(r); assert.match(r.text, /sk/); assert.match(r.text, /other/); });
step('cookies --json', ['cookies', '--json'], ['browser_cookies', { json: true }], r => {
  const s = JSON.stringify(json(r)); assert.ok(s.includes('"sk"') && s.includes('"sv"'), s);
});
step('cookies clear', ['cookies', 'clear'], ['browser_cookies', { action: 'clear' }], r => {
  ok(r); assert.equal(probe('document.cookie'), '');
});
// A Firefox store named by path, so no surface needs ANOA_IMPORT_ROOT (cookies_import.test.mjs covers discovery).
step('cookies import firefox --from-profile', ['cookies', 'import', 'firefox', '--from-profile', FF_PROFILE],
     ['browser_cookies_import', { browser: 'firefox', from_profile: FF_PROFILE }], { before: () => { reset(); anoa('cookies', 'clear'); }, after: r => {
  ok(r); assert.match(r.text, /imported 1 cookie from Firefox/);
  assert.match(probe('document.cookie'), /imp=orted/);
  anoa('cookies', 'clear');
} });
for (const area of ['local', 'session']) {
  const store = `${area}Storage`;
  step(`storage ${area} set`, ['storage', area, 'set', 'k1', 'v1'], ['browser_storage', { area, action: 'set', key: 'k1', value: 'v1' }],
    { before: () => probe(`(${store}.clear(), 1)`), after: r => { ok(r); assert.equal(probe(`${store}.getItem("k1")`), 'v1'); } });
  step(`storage ${area} <key>`, ['storage', area, 'k1'], ['browser_storage', { area, key: 'k1' }], r => { ok(r); assert.equal(r.text, 'v1'); });
  step(`storage ${area} (all)`, ['storage', area], ['browser_storage', { area }], r => { ok(r); assert.match(r.text, /k1/); assert.match(r.text, /v1/); });
  step(`storage ${area} --json`, ['storage', area, '--json'], ['browser_storage', { area, json: true }], r => { assert.ok(JSON.stringify(json(r)).includes('v1')); });
  step(`storage ${area} remove`, ['storage', area, 'remove', 'k1'], ['browser_storage', { area, action: 'remove', key: 'k1' }], r => {
    ok(r); assert.equal(probe(`${store}.getItem("k1")`), null);
  });
  step(`storage ${area} clear`, ['storage', area, 'clear'], ['browser_storage', { area, action: 'clear' }], { before: () => probe(`(${store}.setItem("x","y"), 1)`), after: r => {
    ok(r); assert.equal(probe(`${store}.length`), 0);
  } });
}
step('set viewport', ['set', 'viewport', '800', '600'], ['browser_set', { what: 'viewport', values: ['800', '600'] }], async r => {
  ok(r); assert.deepEqual(await until(() => { const v = probe('[innerWidth, innerHeight]'); return v[0] === 800 && v; }), [800, 600]);
});
step('set device (list)', ['set', 'device'], ['browser_set', { what: 'device' }], r => { ok(r); assert.match(r.text, /iphone-14\s+390x844/); });
step('set device iphone-14', ['set', 'device', 'iphone-14'], ['browser_set', { what: 'device', values: ['iphone-14'] }], async r => {
  ok(r);
  assert.equal(await until(() => probe('innerWidth') === 390 && 390), 390);
  assert.equal(probe('devicePixelRatio'), 3);
  assert.match(probe('navigator.userAgent'), /iPhone/);
});
step('set viewport back', ['set', 'viewport', '1280', '800'], ['browser_set', { what: 'viewport', values: ['1280', '800'] }], async r => {
  ok(r); assert.equal(await until(() => probe('innerWidth') === 1280 && 1280), 1280);
});
step('set geo', ['set', 'geo', '-6.2', '106.8'], ['browser_set', { what: 'geo', values: ['-6.2', '106.8'] }], async r => {
  ok(r);
  const r2 = anoa('eval', 'new Promise(ok => navigator.geolocation.getCurrentPosition(p => ok(p.coords.latitude + "," + p.coords.longitude), e => ok("error:" + e.message), {timeout: 5000}))');
  assert.equal(r2.out, '-6.2,106.8', r2.err);
});
step('set offline on', ['set', 'offline', 'on'], ['browser_set', { what: 'offline', values: ['on'] }], async r => {
  ok(r);
  assert.equal(probe('navigator.onLine'), false);
  const f = anoa('eval', 'fetch("/api").then(() => "reached", () => "blocked")');
  assert.equal(f.out, 'blocked');
});
step('set offline off', ['set', 'offline', 'off'], ['browser_set', { what: 'offline', values: ['off'] }], r => {
  ok(r);
  assert.equal(probe('navigator.onLine'), true);
  assert.equal(anoa('eval', 'fetch("/api").then(() => "reached", () => "blocked")').out, 'reached');
});
step('set headers', ['set', 'headers', '{"X-Sweep":"yes"}'], ['browser_set', { what: 'headers', values: ['{"X-Sweep":"yes"}'] }], r => {
  ok(r);
  anoa('open', `${ORIGIN}/headers`);
  assert.equal(JSON.parse(probe('h.textContent'))['x-sweep'], 'yes');
  anoa('set', 'headers', '{}');
});
step('set media', null, null, async (_, S) => {
  const dark = () => probe('matchMedia("(prefers-color-scheme: dark)").matches');
  const base = dark();
  ok(await S.call(['set', 'media', base ? 'light' : 'dark'], 'browser_set', { what: 'media', values: [base ? 'light' : 'dark'] }));
  assert.equal(dark(), !base);
  ok(await S.call(['set', 'media', base ? 'dark' : 'light'], 'browser_set', { what: 'media', values: [base ? 'dark' : 'light'] }));
  assert.equal(dark(), base);
});

// capture
const pngSize = f => { const b = readFileSync(f); assert.equal(b.subarray(1, 4).toString(), 'PNG', `${f} is not a PNG`); return [b.readUInt32BE(16), b.readUInt32BE(20)]; };
step('screenshot', null, null, async (_, S, name) => {
  reset();
  const f = join(tmp, `${name}-view.png`);
  ok(await S.call(['screenshot', f], 'browser_screenshot', { path: f }));
  const [w, h] = pngSize(f);
  const g = join(tmp, `${name}-full.png`);
  ok(await S.call(['screenshot', g, '--full'], 'browser_screenshot', { path: g, full: true }));
  const [fw, fh] = pngSize(g);
  // Chromium leaves its 15px scrollbar out of a full-page capture, as Playwright's fullPage does.
  assert.ok(w > 0 && h > 0 && fw <= w && fw >= w - 20 && fh > h * 2, `viewport ${w}x${h}, full ${fw}x${fh}`);
});
step('pdf', null, null, async (_, S, name) => {
  const f = join(tmp, `${name}.pdf`);
  ok(await S.call(['pdf', f], 'browser_pdf', { path: f }));
  const b = readFileSync(f);
  assert.equal(b.subarray(0, 5).toString(), '%PDF-'); assert.ok(b.length > 1000);
});
step('downloads', null, null, async (_, S) => {
  reset();
  const count = () => { const j = JSON.parse(anoa('downloads', '--json').out); return (Array.isArray(j) ? j : j.downloads).length; };
  const before = count();
  probe('(dl.click(), 1)');
  // wait --download returns at once when nothing is downloading, so let the click start one first.
  assert.ok(await until(() => count() > before), 'the click started no download');
  ok(await S.call(['wait', '--download', '--timeout', '10000'], 'browser_wait', { download: true, timeout: 10000 }));
  const t = await S.call(['downloads'], 'browser_downloads', {});
  ok(t); assert.match(t.text, /sweep( \(\d+\))?\.txt/);
  const j = json(await S.call(['downloads', '--json'], 'browser_downloads', { json: true }));
  const list = Array.isArray(j) ? j : j.downloads;
  const d = list[list.length - 1];
  assert.match(d.path, /sweep( \(\d+\))?\.txt$/, JSON.stringify(d));
  assert.match(d.state, /complete/);
  assert.equal(readFileSync(d.path, 'utf8'), 'download-body');
  rmSync(d.path);
});

// tabs
step('tab new / list / --tab / select / close', null, null, async (_, S, name) => {
  reset();
  const tabName = `side-${name}`;
  try {
  const made = json(await S.call(['tab', 'new', PAGE2, '--name', tabName, '--json'], 'browser_tab', { action: 'new', target: PAGE2, name: tabName, json: true }));
  const id = made.tab; assert.match(id, /^t\d+$/, JSON.stringify(made)); assert.equal(made.name, tabName);
  const list = await S.call(['tab', 'list'], 'browser_tab', { action: 'list' });
  ok(list); assert.match(list.text, new RegExp(id)); assert.match(list.text, new RegExp(tabName));
  const lj = json(await S.call(['tab', 'list', '--json'], 'browser_tab', { action: 'list', json: true }));
  assert.ok(JSON.stringify(lj).includes(tabName));
  // --tab by name, without selecting it
  const t = await S.call(['--tab', tabName, 'get', 'title'], 'browser_get', { what: 'title', tab: tabName });
  ok(t); assert.equal(t.text, 'Page2');
  assert.equal(probe('document.title', tabName), 'Page2');
  // select it, then the active tab is Page2
  ok(await S.call(['tab', 'select', id], 'browser_tab', { action: 'select', target: id }));
  assert.equal(probe('document.title'), 'Page2');
  ok(await S.call(['tab', 'select', 't1'], 'browser_tab', { action: 'select', target: 't1' }));
  assert.equal(probe('document.title'), 'Sweep');
  ok(await S.call(['tab', 'close', tabName], 'browser_tab', { action: 'close', target: tabName }));
  assert.doesNotMatch(anoa('tab', 'list').out, new RegExp(tabName));
  } finally { anoa('tab', 'close', tabName); anoa('tab', 'select', 't1'); }
});
step('tab new --isolated has its own cookies', null, null, async (_, S, name) => {
  reset(); anoa('cookies', 'clear'); anoa('cookies', 'set', 'shared', '1');
  const n = `iso-${name}`;
  try {
    ok(await S.call(['tab', 'new', INDEX, '--name', n, '--isolated'], 'browser_tab', { action: 'new', target: INDEX, name: n, isolated: true }));
    assert.equal(probe('document.cookie', n), '', 'isolated tab sees the default jar');
    assert.match(probe('document.cookie'), /shared=1/);
  } finally { anoa('tab', 'close', n); anoa('cookies', 'clear'); }
});
// A profile keeps what is persistent: a cookie with an expiry and localStorage. (Session cookies end with the
// profile's last tab on Windows, as they do in Chrome.)
step('tab new --profile keeps its storage', null, null, async (_, S, name) => {
  const n = `prof-${name}`, p = `p-${name}`;
  try {
    ok(await S.call(['tab', 'new', INDEX, '--name', n, '--profile', p], 'browser_tab', { action: 'new', target: INDEX, name: n, profile: p }));
    // A new WebView2 profile takes a moment to start: until the tab has left about:blank, a cookie is refused there.
    assert.ok(await until(() => probe(`location.href !== "about:blank" && (document.cookie = "pc=${name}; max-age=3600", localStorage.setItem("pk", "${name}"), 1)`, n) === 1, 5000),
              'the profile tab never reached its page');
    anoa('tab', 'close', n);
    ok(await S.call(['tab', 'new', INDEX, '--name', n, '--profile', p], 'browser_tab', { action: 'new', target: INDEX, name: n, profile: p }));
    // WebView2 shuts a profile down with its last tab and writes cookies out asynchronously; reopened at once, its
    // cookie store can take a moment to come back. It must come back, though.
    assert.ok(await until(() => new RegExp(`pc=${name}`).test(probe('document.cookie', n) ?? ''), 5000), 'the profile forgot its cookie');
    assert.equal(probe('localStorage.getItem("pk")', n), name, 'the profile forgot its localStorage');
    assert.doesNotMatch(probe('document.cookie') ?? '', /pc=/, 'the profile leaked into the default jar');
    assert.equal(probe('localStorage.getItem("pk")'), null, 'the profile leaked into the default storage');
  } finally { anoa('tab', 'close', n); }
});
step('closing the last tab -> failure', null, null, async (_, S) => {
  const r = await S.call(['tab', 'close', 't1'], 'browser_tab', { action: 'close', target: 't1' });
  fails(r);
  assert.equal(probe('document.title'), 'Sweep');
});

// agents
step('exec', ['exec', '-'], ['browser_exec', { script: `open ${INDEX}\nfill #q batch\nclick #go\nget text #out` }], r => {
  ok(r); assert.match(r.text, /got batch/);
});
step('exec stops at the failing line', ['exec', '-'], ['browser_exec', { script: `get title\nclick #missing\nfill #q never` }], r => {
  fails(r); assert.match(r.text, /2/); assert.notEqual(probe('q.value'), 'never');
});
step('view', ['view'], ['browser_view', {}], r => { ok(r); assert.equal(r.text, `http://127.0.0.1:${PORT}/view`); });
step('view --json', ['view', '--json'], ['browser_view', { json: true }], r => { assert.equal(json(r).url, `http://127.0.0.1:${PORT}/view`); });
// Nobody presses Done here: the timeout path (the Done path is in viewer.mjs and remote.mjs).
step('handoff times out without a person', ['handoff', 'please press done', '--timeout', '400'], ['browser_handoff', { message: 'please press done', timeout: 400 }], r => {
  fails(r); assert.match(r.text, /nobody pressed Done/);
});
step('skills list', ['skills', 'list'], ['browser_skills', { what: 'list' }], r => { ok(r); assert.match(r.text, /core/); assert.match(r.text, /commands/); });
step('skills (no argument)', ['skills'], ['browser_skills', {}], r => { ok(r); assert.match(r.text, /core/); });
step('skills core', ['skills', 'get', 'core'], ['browser_skills', { what: 'core' }], r => { ok(r); assert.match(r.text, /^# Driving a browser/); });
step('skills commands', ['skills', 'get', 'commands'], ['browser_skills', { what: 'commands' }], r => {
  ok(r); for (const c of ['snapshot', 'click', 'storage', 'mouse']) assert.match(r.text, new RegExp(c));
});

// exec reads its script from stdin on the CLI
const STDIN = {
  exec: `open ${INDEX}\nfill #q batch\nclick #go\nget text #out\n`,
  'exec stops at the failing line': `get title\nclick #missing\nfill #q never\n`,
};

// ------------------------------------------------------------------ run

let failed = 0, passed = 0;
const only = process.env.SWEEP_ONLY;
for (const [name, S] of Object.entries(surfaces)) {
  if (only && only !== name) continue;
  console.log(`\n== ${name}`);
  for (const st of steps) {
    const check = typeof st.check === 'function' ? { after: st.check } : st.check;
    const ctx = {};
    const t0 = Date.now();
    try {
      reset_if_needed: if (st.name === 'open') reset();
      await check.before?.call(ctx);
      let r = null;
      if (st.cli) {
        const doCall = () => name === 'cli'
          ? (STDIN[st.name] ? (() => { const x = run([...st.cli, '--port', String(PORT)], STDIN[st.name]); return { ok: x.code === 0, text: x.code === 0 ? x.out : `${x.out}\n${x.err}`.trim() }; })() : S.call(st.cli))
          : S.call(st.cli, ...st.mcp);
        r = await doCall();
        r.again = doCall;
      }
      await check.after.call(ctx, r, S, name);
      passed++;
      console.log(`ok   ${st.name} (${Date.now() - t0}ms)`);
    } catch (e) {
      failed++;
      console.log(`FAIL ${st.name}: ${e.message.split('\n').slice(0, 6).join('\n     ')}`);
    }
  }
}

// usage and transport contracts (CLI only)
console.log('\n== exit codes');
const codes = [
  ['no browser listening -> 3', run(['status', '--port', '9']).code, 3],
  ['unknown command -> 2', anoa('frobnicate').code, 2],
  ['missing argument -> 2', anoa('fill', '#q').code, 2],
  ['command failure -> 1', anoa('click', '#missing').code, 1],
  ['handoff without a message -> 2', anoa('handoff').code, 2],
];
for (const [n, got, want] of codes) {
  if (got === want) { passed++; console.log(`ok   ${n}`); } else { failed++; console.log(`FAIL ${n}: got ${got}`); }
}

// close, last: through MCP over HTTP it must answer and then free the port
console.log('\n== close');
for (const how of only ? [only] : ['cli', 'stdio', 'http']) {
  try {
    if (how !== 'cli' || browser.exitCode !== null) {}
    const S = surfaces[how];
    const r = await S.call(['close'], 'browser_close', {});
    ok(r);
    await until(() => run(['status', '--port', String(PORT)]).code === 3, 10000);
    assert.equal(run(['status', '--port', String(PORT)]).code, 3, 'browser still listening after close');
    passed++; console.log(`ok   close via ${how}`);
  } catch (e) { failed++; console.log(`FAIL close via ${how}: ${e.message}`); }
  // bring one back for the next surface
  browser = spawn(bin, ['--headless', '--port', String(PORT), `--user-data-dir=${join(tmp, 'profile')}`], { stdio: 'ignore' });
  for (let i = 0; anoa('status').code !== 0 && i < 300; i++) await sleep(100);
}
anoa('close');
surfaces.stdio.proc.kill();
site.terminate();

console.log(`\n${passed} passed, ${failed} failed`);
if (failed) process.exit(1);
console.log('SWEEP OK');
