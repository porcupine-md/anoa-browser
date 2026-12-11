/**
 * anoa v1 command lines on v2 (docs/plans/2026-12-11-0900-v2-into-anoa-browser.md §4, §9.3): --config, --profile /
 * --profile-dir / --ephemeral, --proxy / --proxy-bypass, --width / --height, the ignored and refused flags, /render,
 * and v1's MCP tool names. The real binary, through argv, exit codes and stderr, as a v1 user's scripts run it.
 *
 * usage: node --test --test-timeout=60000 v1compat.test.mjs   (ANOA_BIN overrides ../build/anoa)
 */
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import { spawn, execFile } from 'node:child_process';
import { existsSync, mkdtempSync, readdirSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { connect, createServer as netServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const BIN = [process.env.ANOA_BIN, resolve(root, 'build/anoa')].filter(Boolean).find(existsSync);
const tmp = prefix => mkdtempSync(join(tmpdir(), prefix));
const sleep = ms => new Promise(r => setTimeout(r, ms));

/** Asynchronous: the site and the proxy below live in this process, and a blocking spawn would starve them. */
const run = (args, opts = {}) => new Promise(res => execFile(BIN, args, { timeout: 30000, ...opts },
  (e, out, err) => res({ code: e ? (e.code ?? null) : 0, out: String(out).trim(), err: String(err).trim() })));

const freePort = () => new Promise(res => { const s = netServer().listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => res(p)); }); });

/** A headless browser with these flags; resolves once `status` answers on `port`. */
async function browser(args, port, opts = {}) {
  const p = spawn(BIN, ['--headless', ...args], { stdio: ['ignore', 'ignore', 'pipe'], ...opts });
  let err = '';
  p.stderr.on('data', d => { err += d; });
  const exited = new Promise(r => p.on('exit', code => r(code)));
  const cmd = a => run([...a, '--port', String(port)], opts.env ? { env: opts.env } : {});
  const deadline = Date.now() + 30000;
  while ((await cmd(['status'])).code !== 0) {
    assert.ok(Date.now() < deadline, `no browser on ${port}: ${err}`);
    await sleep(300);
  }
  return {
    port, get err() { return err; },
    cli: (...a) => cmd(a),
    out: async (...a) => (await cmd(a)).out,
    // `close` returns once the process is gone, so a profile is flushed before the next start reads it.
    close: async () => { await cmd(['close']); await Promise.race([exited, sleep(10000)]); p.kill('SIGKILL'); },
  };
}

// A site to keep cookies for, and a proxy that answers for a host that does not exist (so only the proxy can).
let site, sitePort, proxy, proxyPort;
const proxied = [];
const PROXIED_HOST = 'anoa-proxy-test.invalid';

before(async () => {
  assert.ok(BIN, 'no built binary (build/anoa)');
  site = createServer((req, res) => { res.writeHead(200, { 'content-type': 'text/html' }); res.end('<title>site</title><p>the site'); });
  await new Promise(r => site.listen(0, '127.0.0.1', r));
  sitePort = site.address().port;
  const fake = createServer((req, res) => { res.writeHead(200, { 'content-type': 'text/html' }); res.end('<title>proxied</title><p>via the proxy'); });
  proxy = createServer((req, res) => {
    proxied.push(req.url);
    const u = new URL(req.url);
    if (u.hostname === PROXIED_HOST) return fake.emit('request', req, res);
    req.socket.on('error', () => {});
    const up = connect(Number(u.port || 80), u.hostname, () => {
      up.write(`${req.method} ${u.pathname}${u.search} HTTP/1.1\r\nHost: ${u.host}\r\nConnection: close\r\n\r\n`);
      up.pipe(res.socket);
    });
    up.on('error', () => res.socket.destroy());
  });
  // A proxy client may tunnel plain http through CONNECT too: the fake host is then served on the tunnel itself.
  proxy.on('connect', (req, sock, head) => {
    // WebView2 tunnels Edge's own background traffic through the proxy too, and Windows resets those
    // tunnels when the browser exits: an unhandled ECONNRESET would fail the whole file after its tests.
    let up;
    sock.on('error', () => up?.destroy());
    proxied.push(`CONNECT ${req.url}`);
    const [host, port] = req.url.split(':');
    if (host === PROXIED_HOST) { sock.write('HTTP/1.1 200 Connection Established\r\n\r\n'); return fake.emit('connection', sock); }
    up = connect(Number(port), host, () => { sock.write('HTTP/1.1 200 Connection Established\r\n\r\n'); up.write(head); up.pipe(sock); sock.pipe(up); });
    up.on('error', () => sock.destroy());
  });
  proxy.on('clientError', (e, sock) => sock.destroy());
  await new Promise(r => proxy.listen(0, '127.0.0.1', r));
  proxyPort = proxy.address().port;
});

// Anything that escapes after the tests would only show as a bare "exit 1" for the file: say what it was.
for (const ev of ['uncaughtException', 'unhandledRejection']) process.on(ev, e => { console.error(`v1compat: ${ev}:`, e); process.exitCode = 1; });

after(() => {
  site?.close(); proxy?.close();
  setTimeout(() => { if (process.exitCode) console.error(`v1compat: exiting with ${process.exitCode}`); process.exit(process.exitCode ?? 0); }, 200).unref();
});

describe('v1 flags: refused and ignored', () => {
  it('--extension: exit 2, says WebKit has no extensions', async () => {
    const r = await run(['--headless', '--extension', tmpdir()]);
    assert.equal(r.code, 2);
    assert.match(r.err, /--extension: .*no browser extensions/);
  });

  it('--proxy with an unsupported scheme or no host: exit 2', async () => {
    for (const bad of ['ftp://127.0.0.1:21', 'http://:8080', 'http://h:99999']) {
      const r = await run(['--headless', '--proxy', bad]);
      assert.equal(r.code, 2, bad);
      assert.match(r.err, /--proxy/, bad);
    }
  });

  it('--width/--height take positive integers; --ephemeral and --profile do not mix; profile names are plain', async () => {
    for (const args of [['--width', '0'], ['--height=tall'], ['--ephemeral', '--profile', 'a'], ['--profile', '../up'], ['--profile']]) {
      const r = await run(['--headless', ...args]);
      assert.equal(r.code, 2, args.join(' '));
    }
  });

  it('--no-sandbox and --max-renderers: one note each on stderr, and the browser runs', async () => {
    const port = await freePort();
    const b = await browser(['--no-sandbox', '--max-renderers', '2', '--port', String(port), `--user-data-dir=${tmp('anoa-v1-ns-')}`], port);
    try {
      assert.match(b.err, /--no-sandbox has no effect.*ignored/);
      assert.match(b.err, /--max-renderers has no effect.*ignored/);
      assert.equal(b.err.match(/no-sandbox/g).length, 1);
    } finally { await b.close(); }
  });

  it('a launch flag with a space-separated value is not taken for a command', async () => {
    const r = await run(['--profile-dir', tmpdir(), 'status', '--port', '9']);
    assert.equal(r.code, 3, r.err);
  });
});

describe('--config (v1 JSON / INI; the command line wins)', () => {
  it('JSON: port, width, height from the file; an unknown key is a warning, not an error', async () => {
    const port = await freePort(), dir = tmp('anoa-v1-cfg-');
    const file = join(dir, 'anoa.json');
    writeFileSync(file, JSON.stringify({ port, width: 900, height: 600, profileDir: join(dir, 'data'), headless: true, maxTabs: 3 }));
    const b = await browser(['--config', file], port);
    try {
      assert.match(b.err, /ignoring unknown key 'maxTabs'/);
      assert.equal(await b.out('eval', 'innerWidth + "x" + innerHeight'), '900x600');
      // macOS keeps a profile in WebKit's own store (by identifier), so only Linux and Windows have the folder.
      if (process.platform !== 'darwin') assert.ok(existsSync(join(dir, 'data')), 'profileDir used as the data dir');
    } finally { await b.close(); }
  });

  it('INI: [General] keys; --width on the command line wins over the file', async () => {
    const port = await freePort(), dir = tmp('anoa-v1-ini-');
    const file = join(dir, 'anoa.ini');
    writeFileSync(file, `; v1 config\n[General]\nport=${port}\nwidth=900\nheight=640\nprofileDir=${join(dir, 'data')}\nextensionPaths=\n`);
    const b = await browser([`--config=${file}`, '--width', '1000'], port);
    try {
      assert.equal(await b.out('eval', 'innerWidth + "x" + innerHeight'), '1000x640');
    } finally { await b.close(); }
  });

  it('a missing file, bad JSON, or extensionPaths: exit 2', async () => {
    const dir = tmp('anoa-v1-bad-');
    writeFileSync(join(dir, 'bad.json'), '{ nope');
    writeFileSync(join(dir, 'ext.json'), JSON.stringify({ extensionPaths: ['/x'] }));
    for (const f of [join(dir, 'missing.json'), join(dir, 'bad.json'), join(dir, 'ext.json')]) {
      const r = await run(['--headless', '--config', f]);
      assert.equal(r.code, 2, f);
    }
  });
});

describe('--profile / --profile-dir / --ephemeral', () => {
  const setCookie = async b => {
    assert.equal((await b.cli('open', `http://127.0.0.1:${sitePort}/`)).code, 0);
    assert.equal(await b.out('eval', 'document.cookie = "kept=yes; max-age=3600; path=/", document.cookie'), 'kept=yes');
  };
  const cookie = async b => {
    assert.equal((await b.cli('open', `http://127.0.0.1:${sitePort}/`)).code, 0);
    return b.out('eval', 'document.cookie');
  };

  it('a named profile keeps its cookies across a restart', async () => {
    const dir = tmp('anoa-v1-prof-'), cwd = tmp('anoa-v1-cwd-');
    const port = await freePort();
    const args = ['--profile-dir', dir, '--profile', 'work', '--port', String(port)];
    let b = await browser(args, port, { cwd });
    try { await setCookie(b); } finally { await b.close(); }
    // Where the profile lives on disk is the engine's: <dir>/profiles/<name> with WebKitGTK; WebView2 lays out
    // its own user data folder (<dir> is it); nothing under <dir> on macOS (WKWebsiteDataStore by identifier).
    if (process.platform === 'linux') assert.ok(existsSync(join(dir, 'profiles', 'work')), 'profile directory created on first use');
    if (process.platform === 'win32') assert.ok(readdirSync(dir).length > 0, 'WebView2 wrote its user data under --profile-dir');
    assert.deepEqual(readdirSync(cwd), [], 'nothing written to the working directory');
    b = await browser(args, port, { cwd });
    try {
      assert.equal(await cookie(b), 'kept=yes');
      // `tab new --profile work` is the same profile, not a second store on the same directory.
      const t = await b.cli('tab', 'new', `http://127.0.0.1:${sitePort}/`, '--profile', 'work');
      assert.equal(t.code, 0, t.err);
      assert.equal(await b.out('--tab', t.out, 'eval', 'document.cookie'), 'kept=yes');
    } finally { await b.close(); }
  });

  it('--ephemeral keeps nothing: the cookie is gone after a restart and the profile dir stays empty', async () => {
    const dir = tmp('anoa-v1-eph-');
    const port = await freePort();
    const args = ['--profile-dir', dir, '--ephemeral', '--port', String(port)];
    let b = await browser(args, port);
    try { await setCookie(b); } finally { await b.close(); }
    b = await browser(args, port);
    try { assert.equal(await cookie(b), ''); } finally { await b.close(); }
    assert.deepEqual(readdirSync(dir), []);
  });
});

describe('--proxy / --proxy-bypass', () => {
  it('requests go through the proxy; a bypassed host does not', async () => {
    const port = await freePort();
    const b = await browser(['--proxy', `127.0.0.1:${proxyPort}`, '--proxy-bypass', 'localhost, 127.0.0.1', '--port', String(port),
                             `--user-data-dir=${tmp('anoa-v1-px-')}`], port);
    try {
      proxied.length = 0;
      assert.equal((await b.cli('open', `http://${PROXIED_HOST}/hello`)).code, 0);
      assert.equal(await b.out('get', 'text', 'p'), 'via the proxy');
      assert.ok(proxied.some(u => u.includes(PROXIED_HOST)), `proxy saw: ${proxied}`);
      proxied.length = 0;
      assert.equal((await b.cli('open', `http://127.0.0.1:${sitePort}/direct`)).code, 0);
      assert.equal(await b.out('get', 'text', 'p'), 'the site');
      assert.deepEqual(proxied.filter(u => u.includes('/direct') || u.includes(`:${sitePort}`)), []);
    } finally { await b.close(); }
  });

  // WebKitGTK proxies loopback too; WebView2 (like Chrome, and v1) and macOS never send loopback through a proxy.
  it('without a bypass, the local site is reached through the proxy too (Linux)', { skip: process.platform !== 'linux' }, async () => {
    const port = await freePort();
    const b = await browser([`--proxy=http://127.0.0.1:${proxyPort}`, '--port', String(port), `--user-data-dir=${tmp('anoa-v1-px2-')}`], port);
    try {
      proxied.length = 0;
      assert.equal((await b.cli('open', `http://127.0.0.1:${sitePort}/through`)).code, 0);
      assert.equal(await b.out('get', 'text', 'p'), 'the site');
      assert.ok(proxied.some(u => u.includes('/through') || u.startsWith(`CONNECT 127.0.0.1:${sitePort}`)), `proxy saw: ${proxied}`);
    } finally { await b.close(); }
  });
});

describe('/render and v1 MCP tool names', () => {
  let b;
  before(async () => {
    const port = await freePort();
    b = await browser(['--port', String(port), '--auth-token', 's3cret', `--user-data-dir=${tmp('anoa-v1-r-')}`], port,
                      { env: { ...process.env, ANOA_TOKEN: 's3cret' } });
  });
  after(async () => { await b?.close(); });
  const url = p => `http://127.0.0.1:${b.port}${p}`;

  it('/render and /render/ redirect to /view with the query (token included)', async () => {
    for (const p of ['/render?token=s3cret&tab=t1', '/render/?token=s3cret&tab=t1']) {
      const r = await fetch(url(p), { redirect: 'manual' });
      await r.arrayBuffer();   // an unread body trips undici (assert(!this.paused)) when the server closes, on Windows
      assert.equal(r.status, 302, p);
      assert.equal(r.headers.get('location'), '/view?token=s3cret&tab=t1');
    }
    const r = await fetch(url('/render?token=s3cret'));
    await r.arrayBuffer();
    assert.equal(r.status, 200);
    assert.equal(new URL(r.url).pathname, '/view');
  });

  it('other /render/* answer 410, pointing at /view, the CLI and MCP', async () => {
    const r = await fetch(url('/render/screenshot'));
    assert.equal(r.status, 410);
    const text = await r.text();
    for (const w of ['/view', 'CLI', 'MCP']) assert.ok(text.includes(w), w);
  });

  it("every one of v1's MCP tool names is served", async () => {
    // anoa-browser v0.19.1 src/mcp/mcp_tools.cpp
    const v1 = ['browser_open', 'browser_back', 'browser_forward', 'browser_reload', 'browser_wait', 'browser_snapshot', 'browser_find',
                'browser_get', 'browser_eval', 'browser_status', 'browser_click', 'browser_fill', 'browser_type', 'browser_press',
                'browser_scroll', 'browser_mouse', 'browser_upload', 'browser_screenshot', 'browser_pdf', 'browser_cookies',
                'browser_storage', 'browser_set', 'browser_tab', 'browser_console', 'browser_errors', 'browser_network',
                'browser_downloads', 'browser_exec', 'browser_skills', 'browser_close'];
    const rpc = async (method, params) => (await (await fetch(url('/mcp'), {
      method: 'POST', headers: { 'content-type': 'application/json', authorization: 'Bearer s3cret' },
      body: JSON.stringify({ jsonrpc: '2.0', id: 1, method, params }),
    })).json()).result;
    const names = new Set((await rpc('tools/list', {})).tools.map(t => t.name));
    assert.deepEqual(v1.filter(n => !names.has(n)), []);
    const r = await rpc('tools/call', { name: 'browser_status', arguments: {} });
    assert.ok(!r.isError, JSON.stringify(r));
  });
});
