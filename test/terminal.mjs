// e2e for `anoa terminal` (docs/plans/2026-12-10-1158-terminal-viewer.md): the viewer in a real pty.
//
// Host mode (nothing on the port: the terminal is the browser, and serves CDP/MCP/view while it is open), attach
// mode (a browser is already there and outlives the viewer), --cdp; the three renderers; mouse, wheel, keys and
// the viewer's shortcuts going back to the page; agents (CLI, MCP) driving the page the terminal shows; handoff;
// tabs; resize; quitting restores the terminal and frees the port.
//
// ANOA_TERM_LOG gives one line per drawn frame ("frame WxH fmt") and per forwarded input ("input click X,Y"), so
// the steps wait for those instead of sleeping; the assertions are on the bytes the terminal really got.
//
// usage: node terminal.mjs   (ANOA_BIN overrides ../build/anoa; needs python3 for the pty)
import { spawn, execFile } from 'node:child_process';
import { createServer as httpServer } from 'node:http';
import { createServer } from 'node:net';
import { mkdtempSync, readFileSync, existsSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';
import { spawnPty, plain } from './pty.mjs';

const BIN = process.env.ANOA_BIN ?? new URL('../build/anoa', import.meta.url).pathname;
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const step = async (name, fn) => { const t = Date.now(); await fn(); console.log(`ok  ${name} (${Date.now() - t}ms)`); };
const tmp = prefix => mkdtempSync(join(tmpdir(), prefix));
const procs = [];
const ESC = '\x1b';

// ---- fixture pages
const pages = {
  '/halves': `<!doctype html><title>halves</title><style>html,body{margin:0}button{position:fixed;top:0;height:100vh;width:50vw;border:0;font-size:30px}
    #l{left:0;background:#c33}#r{left:50vw;background:#33c}#out{position:fixed;top:0;left:45vw;margin:0}</style>
    <button id=l onclick="out.textContent='left'">L</button><button id=r onclick="out.textContent='right'">R</button><p id=out>none</p>`,
  '/input': `<!doctype html><title>input</title><style>html,body{margin:0}input{position:fixed;top:0;left:0;width:100vw;height:60vh;font-size:40px;box-sizing:border-box}</style>
    <input id=i onkeydown="if(event.key==='Enter')out.textContent='entered:'+i.value"><p id=out style="position:fixed;bottom:0">none</p>`,
  '/long': '<!doctype html><title>long</title><div style="height:6000px;background:linear-gradient(#fff,#000)">long</div>',
  '/second': '<!doctype html><title>second</title><h1>Second page</h1>',
  '/agent': '<!doctype html><title>agent</title><button id=go style="font-size:40px" onclick="this.textContent=\'agent clicked\'">Go</button>',
  '/tab2': '<!doctype html><title>tab two</title><h1 style="background:#0a0">Tab two</h1>',
  '/tick': '<!doctype html><title>tick</title><p id=n style="font:60px sans-serif"></p><script>let i=0;(function f(){n.textContent=++i;requestAnimationFrame(f)})()</script>',
};
const site = httpServer((q, r) => { r.setHeader('content-type', 'text/html'); r.end(pages[q.url.split('?')[0]] ?? 'nope'); });
await new Promise(r => site.listen(0, '127.0.0.1', r));
const HOST_PORT = `127.0.0.1:${site.address().port}`;
const URL_ = p => `http://${HOST_PORT}${p}`;

/** An agent command against the browser on `port`; resolves { code, out, err }. */
const cli = (port, ...args) => new Promise(r => execFile(BIN, [...args, '--port', String(port)], { timeout: 30000 },
  (e, out, err) => r({ code: e ? (e.code ?? 1) : 0, out: out.trim(), err: err.trim() })));
const getText = async (port, sel) => (await cli(port, 'get', 'text', sel)).out;
const evalJS = async (port, js) => (await cli(port, 'eval', js)).out;
// The committed, loaded document, read from inside the page. `get url` is not enough
// before history steps: WKWebView's URL changes when a navigation starts, before
// the back-forward list has the new entry.
const loaded = async (port, path) => (await evalJS(port, "document.readyState === 'complete' && location.href")) === URL_(path);
const until = async (fn, what, ms = 10000) => {
  const end = Date.now() + ms;
  let last;
  while (Date.now() < end) { last = await fn(); if (last) return last; await sleep(100); }
  throw new Error(`timed out: ${what} (last: ${JSON.stringify(last)})`);
};
const reachable = async port => { try { const r = await fetch(`http://127.0.0.1:${port}/json/version`); await r.text(); return r.ok; } catch { return false; } };

/** The viewer in a pty, with its log. */
function terminal(args, { cols = 100, rows = 31, env = {} } = {}) {
  const log = join(tmp('anoa-term-log-'), 'term.log');
  const dbg = process.env.ANOA_DEBUG ? { ANOA_DEBUG: '1', ANOA_TERM_STDERR: join(tmp('anoa-term-err-'), 'err.log') } : {};
  const t = spawnPty([BIN, 'terminal', ...args], { cols, rows, env: { ANOA_TERM_LOG: log, ...dbg, ...env } });
  t.errLog = () => dbg.ANOA_TERM_STDERR && existsSync(dbg.ANOA_TERM_STDERR) ? readFileSync(dbg.ANOA_TERM_STDERR, 'utf8') : '';
  procs.push(t);
  t.logLines = () => existsSync(log) ? readFileSync(log, 'utf8').split('\n').filter(Boolean) : [];
  t.frames = () => t.logLines().filter(l => l.startsWith('frame '));
  /** Waits for a log line matching re, among the lines after index `from`. */
  t.waitLog = async (re, from = 0, ms = 15000) => {
    const end = Date.now() + ms;
    for (;;) {
      const hit = t.logLines().slice(from).find(l => re.test(l));
      if (hit) return hit;
      if (t.code() !== null) throw new Error(`terminal exited (${t.code()}) waiting for log ${re}; output tail: ${JSON.stringify(plain(t.text()).slice(-500))}`);
      if (Date.now() > end) throw new Error(`timed out waiting for log ${re}; log since: ${JSON.stringify(t.logLines().slice(from).slice(-20))}`);
      await sleep(30);
    }
  };
  t.mark = () => t.logLines().length;
  /** A full click (press + release) on the 1-based cell. */
  t.click = (col, row, btn = 0) => t.write(`${ESC}[<${btn};${col};${row}M${ESC}[<${btn};${col};${row}m`);
  t.quit = async (key = '\x11') => { t.write(key); return t.exited; };
  return t;
}

/** A plain headless browser (attach mode's target). */
async function browser() {
  const port = await freePort();
  const p = spawn(BIN, ['--headless', '--port', String(port), `--user-data-dir=${tmp('anoa-term-b-')}`, URL_('/halves')], { stdio: ['ignore', 'ignore', 'pipe'] });
  procs.push({ kill: () => p.kill('SIGKILL') });
  let log = '';
  p.stderr.on('data', d => (log += d));
  await until(() => /DevTools listening/.test(log), 'browser start', 15000);
  return { port, proc: p };
}

try {
  // ---------------- usage ----------------
  await step('not a terminal: exit 1, "stdin/stdout must be a terminal"', async () => {
    const r = await new Promise(res => execFile(BIN, ['terminal', '--port', '1'], { timeout: 15000 }, (e, out, err) => res({ code: e ? e.code : 0, err })));
    assert.equal(r.code, 1);
    assert.match(r.err, /stdin\/stdout must be a terminal/);
  });

  await step('bad --gfx / --fps: exit 2 (usage), in a pty too', async () => {
    for (const bad of [['--gfx', 'sixel'], ['--fps', '0'], ['--fps', 'many']]) {
      const t = terminal(['--port', String(await freePort()), ...bad]);
      assert.equal(await Promise.race([t.exited, sleep(15000).then(() => 'hung')]), 2, `${bad.join(' ')}`);
    }
  });

  await step('the aliases term and t are the same command', async () => {
    for (const verb of ['term', 't']) {
      const r = await new Promise(res => execFile(BIN, [verb, '--port', '1'], { timeout: 15000 }, (e, out, err) => res({ code: e ? e.code : 0, err })));
      assert.equal(r.code, 1, verb);
      assert.match(r.err, /must be a terminal/, verb);
    }
  });

  // ---------------- host mode ----------------
  const port = await freePort();
  const host = terminal([URL_('/halves'), '--port', String(port), '--gfx', 'halfblock', `--user-data-dir=${tmp('anoa-term-h-')}`]);

  await step('host mode: alt screen, SGR mouse, a half-block frame in 24-bit colour, status "hosting :port"', async () => {
    await host.waitFor(`${ESC}[?1049h`);
    await host.waitFor(`${ESC}[?1006h`);
    await host.waitLog(/^frame \d+x\d+ /);
    await host.waitFor(/\x1b\[38;2;\d+;\d+;\d+m(\x1b\[48;2;\d+;\d+;\d+m)?▀/);
    // The fixture is red on the left, blue on the right: both colours are on screen.
    await host.waitFor(s => /38;2;(1[89]\d|2\d\d);[0-9]{1,2};[0-9]{1,2}m/.test(s) && /38;2;[0-9]{1,2};[0-9]{1,2};(1[89]\d|2\d\d)m/.test(s));
    await host.waitFor(s => plain(s).includes(`hosting :${port}`));
    await host.waitFor(s => /\^Q|Ctrl-Q/.test(plain(s)));
  });

  await step('host mode serves the port while the terminal is open: /json, /view, MCP', async () => {
    assert.ok(await reachable(port));
    const v = await fetch(`http://127.0.0.1:${port}/view`); await v.text();
    assert.equal(v.status, 200);
    const list = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
    assert.ok(list.some(t => t.url.includes('/halves')), JSON.stringify(list));
  });

  await step('a click on a cell clicks the page there (left half, then right half)', async () => {
    let m = host.mark();
    host.click(20, 10);
    await host.waitLog(/^input click \d+,\d+/, m);
    await until(async () => (await getText(port, '#out')) === 'left', '#out = left');
    m = host.mark();
    host.click(80, 10);
    await host.waitLog(/^input click \d+,\d+/, m);
    await until(async () => (await getText(port, '#out')) === 'right', '#out = right');
  });

  await step('agents drive the page the terminal shows: CLI open / snapshot / click, and the terminal draws it', async () => {
    assert.equal((await cli(port, 'open', URL_('/agent'))).code, 0);
    const snap = await cli(port, 'snapshot', '-i');
    const ref = snap.out.match(/@e\d+/)?.[0];
    assert.ok(ref, snap.out);
    const m = host.mark(), bytes = host.size();
    assert.equal((await cli(port, 'click', ref)).code, 0);
    assert.equal(await getText(port, '#go'), 'agent clicked');
    await host.waitLog(/^frame /, m);
    assert.ok(host.size() > bytes, 'the terminal got the new frame');
  });

  await step('MCP over HTTP on the same port reads the same page', async () => {
    const r = await fetch(`http://127.0.0.1:${port}/mcp`, { method: 'POST', headers: { 'content-type': 'application/json', accept: 'application/json, text/event-stream' },
      body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'browser_get', arguments: { what: 'url' } } }) });
    const body = await r.text();
    assert.equal(r.status, 200, body);
    assert.match(body, /\/agent/);
  });

  await step('typing goes into the clicked input; Backspace and Enter are keys', async () => {
    let m = host.mark();
    assert.equal((await cli(port, 'open', URL_('/input'))).code, 0);
    await host.waitLog(/^frame /, m);
    host.click(50, 5);
    await host.waitLog(/^input click/, m);
    await until(async () => (await evalJS(port, 'document.activeElement.id')).includes('i'), 'input focused');
    m = host.mark();
    host.write('hello');
    await host.waitLog(/^input (text|type)/, m);
    host.write('\x7f');   // DEL = Backspace
    await until(async () => (await cli(port, 'get', 'value', '#i')).out === 'hell', 'value = hell');
    host.write('\r');
    await until(async () => (await getText(port, '#out')) === 'entered:hell', '#out = entered:hell');
  });

  await step('a paste burst arrives as one text event', async () => {
    const m = host.mark();
    host.write(' pasted words, all of them');
    await until(async () => (await cli(port, 'get', 'value', '#i')).out === 'hell pasted words, all of them', 'pasted value');
    const texts = host.logLines().slice(m).filter(l => /^input (text|type)/.test(l));
    assert.equal(texts.length, 1, JSON.stringify(texts));
  });

  await step('the wheel scrolls the page', async () => {
    const m = host.mark();
    assert.equal((await cli(port, 'open', URL_('/long'))).code, 0);
    await host.waitLog(/^frame /, m);
    for (let i = 0; i < 5; i++) host.write(`${ESC}[<65;50;10M`);
    await until(async () => Number(await evalJS(port, 'scrollY')) > 0, 'scrollY > 0');
  });

  await step('Ctrl-L opens the address prompt; a bare host:port becomes http://…; Enter navigates', async () => {
    const from = host.size();
    host.write('\x0c');
    await host.waitFor(s => /Go to:/.test(plain(s)), 5000, from);
    host.write(`${HOST_PORT}/second`);
    await host.waitFor(s => plain(s).includes(`${HOST_PORT}/second`), 5000, from);
    host.write('\r');
    await until(async () => (await cli(port, 'get', 'url')).out === URL_('/second'), 'url = /second');
    await until(() => loaded(port, '/second'), '/second loaded');
  });

  await step('Alt-Left goes back, Alt-Right forward', async () => {
    const m = host.mark();
    try {
    host.write(`${ESC}[1;3D`);
    let lastGet;
    await until(async () => (lastGet = await cli(port, 'get', 'url')).out === URL_('/long'), 'url back to /long')
      .catch(e => { e.message += `; last get url: ${JSON.stringify(lastGet)}`; throw e; });
    await until(() => loaded(port, '/long'), '/long loaded');
    host.write(`${ESC}[1;3C`);
    await until(async () => (await cli(port, 'get', 'url')).out === URL_('/second'), 'url forward to /second');
    await until(() => loaded(port, '/second'), '/second loaded again');
    } catch (e) {
      e.message += `; url: ${(await cli(port, 'get', 'url')).out}; viewer log: ${JSON.stringify(host.logLines().slice(m))}`;
      if (process.env.ANOA_DEBUG) console.error('---- browser stderr (tail) ----\n' + host.errLog().split('\n').slice(-150).join('\n'));
      throw e;
    }
  });

  await step('Ctrl-R reloads', async () => {
    await evalJS(port, 'window.__mark = 1');
    assert.equal(await evalJS(port, 'typeof window.__mark'), 'number');
    host.write('\x12');
    await until(async () => (await evalJS(port, 'typeof window.__mark')) === 'undefined', 'page reloaded');
  });

  await step('Ctrl-B hides the status row, and shows it again', async () => {
    const stamp = async () => { const m = host.mark(); await evalJS(port, `document.body.style.background = '#${Math.floor(Math.random() * 0xffffff).toString(16).padStart(6, '0')}'`); await host.waitLog(/^frame /, m); };
    host.write('\x02');
    await sleep(300);
    const from = host.size();
    await stamp();
    await sleep(300);
    assert.ok(!plain(host.since(from)).includes(`hosting :${port}`), 'no status row after Ctrl-B');
    host.write('\x02');
    await host.waitFor(s => plain(s).includes(`hosting :${port}`), 5000, host.size());
  });

  await step('handoff: the message shows on the status row; Ctrl-D completes it and the agent goes on', async () => {
    const from = host.size();
    const agent = spawn(BIN, ['handoff', 'Log in, then press Ctrl-D', '--timeout', '20000', '--port', String(port)], { stdio: ['ignore', 'pipe', 'pipe'] });
    const done = new Promise(r => agent.on('exit', c => r(c)));
    await host.waitFor(s => plain(s).includes('Log in, then press Ctrl-D'), 10000, from);
    host.write('\x04');
    assert.equal(await Promise.race([done, sleep(10000).then(() => 'hung')]), 0);
  });

  await step('Ctrl-N switches to the next tab: "t2/2" and that tab\'s frames', async () => {
    const r = await cli(port, 'tab', 'new', URL_('/tab2'));
    assert.equal(r.code, 0, r.err);
    await sleep(500);
    const from = host.size(), m = host.mark();
    host.write('\x0e');
    // The viewer started on the first tab: the next one is the second, and its frames follow.
    await host.waitFor(s => /t2\/2/.test(plain(s)), 10000, from);
    await host.waitLog(/^frame /, m);
  });

  await step('a resized terminal gets frames of the new size', async () => {
    const before = host.frames().at(-1);
    const m = host.mark();
    host.resize(140, 41);
    await evalJS(port, `document.title = 'resized'`);
    await host.waitLog(/^resize 140x41/, m);
    // A frame captured before the resize may still arrive; the next ones have the new size.
    const size = before.split(' ')[1];
    await host.waitLog(new RegExp(`^frame (?!${size} )\\d+x\\d+ `), m);
  });

  await step('Ctrl-Q: the terminal is restored, the links are printed, the browser is gone and the port free', async () => {
    const code = await Promise.race([host.quit('\x11'), sleep(15000).then(() => 'hung')]);
    assert.equal(code, 0);
    const out = host.text();
    const restoreAt = out.lastIndexOf(`${ESC}[?1049l`);
    assert.ok(restoreAt > 0, 'left the alt screen');
    assert.match(out.slice(restoreAt), new RegExp(`http://127\\.0\\.0\\.1:${port}/view`));
    await until(async () => !(await reachable(port)), 'port freed', 5000);
  });

  // ---------------- attach mode ----------------
  const b = await browser();

  await step('attach mode: status "attached", Ctrl-C quits, the browser keeps running', async () => {
    const t = terminal(['--port', String(b.port), '--gfx', 'halfblock']);
    await t.waitLog(/^frame /);
    await t.waitFor(s => /attached/.test(plain(s)));
    assert.ok(!plain(t.text()).includes('hosting :'));
    t.click(20, 10);
    await until(async () => (await getText(b.port, '#out')) === 'left', 'attach click → left');
    assert.equal(await Promise.race([t.quit('\x03'), sleep(15000).then(() => 'hung')]), 0);
    assert.ok(t.text().includes(`${ESC}[?1049l`));
    assert.ok(await reachable(b.port), 'the browser outlives the viewer');
  });

  await step('--gfx kitty: PNG frames over the kitty graphics protocol (f=100)', async () => {
    const t = terminal(['--port', String(b.port), '--gfx', 'kitty']);
    await t.waitLog(/^frame \d+x\d+ png/);
    await t.waitFor(/\x1b_G[^\x1b]*f=100/);
    assert.equal(await t.quit(), 0);
  });

  await step('--gfx iterm: inline images (OSC 1337 File=…)', async () => {
    const t = terminal(['--port', String(b.port), '--gfx', 'iterm']);
    await t.waitLog(/^frame /);
    await t.waitFor(/\x1b\]1337;File=[^:]*inline=1/);
    assert.equal(await t.quit(), 0);
  });

  await step('--gfx auto picks kitty under kitty, iterm under iTerm2, half-blocks elsewhere', async () => {
    for (const [env, re] of [[{ TERM: 'xterm-kitty' }, /\x1b_G/], [{ TERM_PROGRAM: 'iTerm.app' }, /\x1b\]1337;File=/], [{ TERM_PROGRAM: 'Apple_Terminal' }, /▀/]]) {
      const t = terminal(['--port', String(b.port)], { env });
      await t.waitLog(/^frame /);
      await t.waitFor(re);
      assert.equal(await t.quit(), 0, JSON.stringify(env));
    }
  });

  await step('--cdp ws://…/devtools/page/<id> attaches to that page', async () => {
    const list = await (await fetch(`http://127.0.0.1:${b.port}/json/list`)).json();
    const page = list.find(p => p.type === 'page');
    const t = terminal(['--cdp', page.webSocketDebuggerUrl, '--gfx', 'halfblock']);
    await t.waitLog(/^frame /);
    await t.waitFor(/▀/);
    assert.equal(await t.quit(), 0);
    assert.ok(await reachable(b.port));
  });

  await step('--cdp http://host:port discovers a page', async () => {
    const t = terminal(['--cdp', `http://127.0.0.1:${b.port}`, '--gfx', 'halfblock']);
    await t.waitLog(/^frame /);
    assert.equal(await t.quit(), 0);
  });

  await step('a token-guarded browser: --token attaches; without it the viewer says so and exits non-zero', async () => {
    const tp = await freePort();
    const p = spawn(BIN, ['--headless', '--port', String(tp), '--auth-token=t3rm', `--user-data-dir=${tmp('anoa-term-t-')}`], { stdio: 'ignore' });
    procs.push({ kill: () => p.kill('SIGKILL') });
    await until(async () => { try { const r = await fetch(`http://127.0.0.1:${tp}/json/list`, { headers: { authorization: 'Bearer t3rm' } }); return r.ok && (await r.json()).some(t => t.type === 'page'); } catch { return false; } }, 'token browser', 15000);
    const ok = terminal(['--port', String(tp), '--token', 't3rm', '--gfx', 'halfblock']);
    await ok.waitLog(/^frame /);
    assert.equal(await ok.quit(), 0);
    // anoa v1's names for the same three.
    const v1 = terminal(['--term-host', '127.0.0.1', '--term-port', String(tp), '--term-token=t3rm', '--gfx', 'halfblock']);
    await v1.waitLog(/^frame /);
    assert.equal(await v1.quit(), 0);
    const bad = terminal(['--port', String(tp), '--gfx', 'halfblock']);
    const code = await Promise.race([bad.exited, sleep(20000).then(() => 'hung')]);
    assert.notEqual(code, 0);
    assert.notEqual(code, 'hung');
    assert.match(plain(bad.text()), /token|unauthori[sz]ed|401/i);
  });

  console.log('TERMINAL OK');
} finally {
  for (const p of procs) p.kill();
  site.close();
  setTimeout(() => process.exit(process.exitCode ?? 0), 200).unref();
}
