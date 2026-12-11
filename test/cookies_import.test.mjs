/**
 * `anoa cookies import` and `anoa --import`, end to end: fake Firefox, Chrome and Safari stores under a fake home
 * (ANOA_IMPORT_ROOT, which exists for tests), a real browser, and a local site that reports the Cookie header it
 * receives — the check is what the site sees, not what the command says.
 *
 *   node --test --test-timeout=60000 cookies_import.test.mjs     (ANOA_BIN overrides ../build/anoa)
 */
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import { spawn, execFile } from 'node:child_process';
import { createCipheriv, createHash, pbkdf2Sync } from 'node:crypto';
import { createServer } from 'node:http';
import { createServer as netServer } from 'node:net';
import { existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

process.removeAllListeners('warning');   // node:sqlite announces itself as experimental on every run
const { DatabaseSync } = await import('node:sqlite');

const here = dirname(fileURLToPath(import.meta.url));
const BIN = process.env.ANOA_BIN ?? resolve(here, '../build/anoa');
const tmp = mkdtempSync(join(tmpdir(), 'anoa-import-'));
const home = join(tmp, 'home');
const env = { ...process.env, ANOA_IMPORT_ROOT: home };
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = netServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });

/** Async, so the site below keeps answering while a command runs. */
const run = (args, extraEnv = env) => new Promise(r => execFile(BIN, args, { env: extraEnv, timeout: 60000 }, (e, out, err) =>
  r({ code: e ? (e.code ?? 1) : 0, out: out.trim(), err: err.trim() })));

// ---------------------------------------------------------------- the site: echoes the Cookie header it got

const seen = [];
const site = createServer((req, res) => {
  seen.push({ path: req.url, cookie: req.headers.cookie ?? '' });
  res.setHeader('content-type', 'text/html');
  res.end(`<!doctype html><title>jar</title><pre id=c>${(req.headers.cookie ?? '').replace(/</g, '')}</pre>`);
});
await new Promise(r => site.listen(0, '127.0.0.1', r));
const SITE = `http://127.0.0.1:${site.address().port}`;
const future = Math.floor(Date.now() / 1000) + 86400;

// ---------------------------------------------------------------- fixtures

function firefoxProfile() {
  // Where each OS keeps Firefox's profiles (under ANOA_IMPORT_ROOT, which stands in for the home directory).
  const rel = { darwin: 'Library/Application Support/Firefox', win32: 'AppData/Roaming/Mozilla/Firefox' }[process.platform] ?? '.mozilla/firefox';
  const root = join(home, rel), dir = join(root, 'p1.default-release');
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(root, 'profiles.ini'), '[Install1]\nDefault=p1.default-release\n\n[Profile0]\nName=default-release\nIsRelative=1\nPath=p1.default-release\n');
  return firefoxDb(join(dir, 'cookies.sqlite'));
}
function firefoxDb(file) {
  const db = new DatabaseSync(file);
  db.exec(`CREATE TABLE moz_cookies (id INTEGER PRIMARY KEY, originAttributes TEXT NOT NULL DEFAULT '', name TEXT, value TEXT, host TEXT,
           path TEXT, expiry INTEGER, lastAccessed INTEGER, creationTime INTEGER, isSecure INTEGER, isHttpOnly INTEGER,
           inBrowserElement INTEGER DEFAULT 0, sameSite INTEGER DEFAULT 0, rawSameSite INTEGER DEFAULT 0, schemeMap INTEGER DEFAULT 0)`);
  db.exec('PRAGMA journal_mode=WAL');   // as Firefox keeps it: the importer must fold the -wal in
  const ins = db.prepare('INSERT INTO moz_cookies(originAttributes, name, value, host, path, expiry, isSecure, isHttpOnly, sameSite) VALUES(?,?,?,?,?,?,?,?,?)');
  ins.run('', 'ff_visible', 'fox1', '127.0.0.1', '/', future, 0, 0, 1);
  ins.run('', 'ff_httponly', 'fox2', '127.0.0.1', '/', future * 1000, 0, 1, 0);   // Firefox 136+: milliseconds
  ins.run('', 'ff_expired', 'old', '127.0.0.1', '/', 1000, 0, 0, 0);
  ins.run('^userContextId=1', 'ff_container', 'c', '127.0.0.1', '/', future, 0, 0, 0);
  return db;   // left open, so the WAL is not checkpointed away
}

const peanuts = pbkdf2Sync('peanuts', 'saltysalt', 1, 16, 'sha1');
function chromeEncrypt(host, value) {   // v10, Chrome 130+ layout: SHA-256(host) before the value
  const c = createCipheriv('aes-128-cbc', peanuts, Buffer.alloc(16, ' '));
  return Buffer.concat([Buffer.from('v10'), c.update(Buffer.concat([createHash('sha256').update(host).digest(), Buffer.from(value)])), c.final()]);
}
function chromeProfile() {
  const dir = join(home, '.config/google-chrome/Default/Network');
  mkdirSync(dir, { recursive: true });
  const db = new DatabaseSync(join(dir, 'Cookies'));
  db.exec(`CREATE TABLE meta(key LONGVARCHAR NOT NULL UNIQUE PRIMARY KEY, value LONGVARCHAR); INSERT INTO meta VALUES('version', '24');
           CREATE TABLE cookies(creation_utc INTEGER NOT NULL, host_key TEXT NOT NULL, top_frame_site_key TEXT NOT NULL, name TEXT NOT NULL,
           value TEXT NOT NULL, encrypted_value BLOB NOT NULL, path TEXT NOT NULL, expires_utc INTEGER NOT NULL, is_secure INTEGER NOT NULL,
           is_httponly INTEGER NOT NULL, last_access_utc INTEGER NOT NULL, has_expires INTEGER NOT NULL, is_persistent INTEGER NOT NULL,
           priority INTEGER NOT NULL, samesite INTEGER NOT NULL, source_scheme INTEGER NOT NULL)`);
  const ins = db.prepare("INSERT INTO cookies VALUES(0, ?, '', ?, '', ?, '/', ?, 0, ?, 0, 1, 1, 1, -1, 1)");
  const utc = BigInt(future + 11644473600) * 1000000n;
  ins.run('127.0.0.1', 'cr_session', chromeEncrypt('127.0.0.1', 'chrome-secret'), utc, 1);
  ins.run('.other.test', 'cr_other', chromeEncrypt('.other.test', 'elsewhere'), utc, 0);
  ins.run('127.0.0.1', 'cr_bad', Buffer.concat([Buffer.from('v10'), Buffer.alloc(32, 7)]), utc, 0);   // garbage: undecryptable
  db.close();
}

function safariFile() {   // Cookies.binarycookies with one cookie
  const strs = ['127.0.0.1', 'sf_cookie', '/', 'safari-value'].map(s => Buffer.from(s + '\0'));
  const head = Buffer.alloc(56);
  let off = 56;
  const offs = strs.map(s => { const o = off; off += s.length; return o; });
  head.writeUInt32LE(off, 0); head.writeUInt32LE(1, 4); head.writeUInt32LE(0, 8);
  offs.forEach((o, i) => head.writeUInt32LE(o, 16 + 4 * i));
  head.writeDoubleLE(future - 978307200, 40);
  const rec = Buffer.concat([head, ...strs]);
  const page = Buffer.alloc(16);
  page.writeUInt32BE(0x100, 0); page.writeUInt32LE(1, 4); page.writeUInt32LE(16, 8);
  const body = Buffer.concat([page, rec]);
  const top = Buffer.alloc(12); top.write('cook'); top.writeUInt32BE(1, 4); top.writeUInt32BE(body.length, 8);
  const file = join(tmp, 'safari', 'Cookies.binarycookies');
  mkdirSync(dirname(file), { recursive: true });
  writeFileSync(file, Buffer.concat([top, body, Buffer.alloc(8)]));
  return file;
}

// ---------------------------------------------------------------- browser

async function startBrowser(args, port) {
  let log = '';
  const proc = spawn(BIN, ['--headless', '--port', String(port), `--user-data-dir=${mkdtempSync(join(tmp, 'profile-'))}`, ...args],
                     { env, stdio: ['ignore', 'ignore', 'pipe'] });
  proc.stderr.on('data', d => (log += d));
  for (let i = 0; (await run(['status', '--port', String(port)])).code !== 0; i++) {
    assert.ok(i < 150, `browser never came up: ${log}`);
    await sleep(200);
  }
  return { proc, log: () => log };
}

describe('cookies import', () => {
  let ffdb, port, browser;
  before(async () => {
    assert.ok(existsSync(BIN), `no binary at ${BIN}`);
    ffdb = firefoxProfile();
    chromeProfile();
    port = await freePort();
    browser = await startBrowser([], port);
  });
  after(() => {
    browser?.proc.kill('SIGKILL');
    ffdb?.close();
    site.close();
    // WebView2's helper processes outlive the browser by a moment and hold its profile's files (EBUSY on Windows).
    try { rmSync(tmp, { recursive: true, force: true, maxRetries: 20, retryDelay: 250 }); } catch {}
  });
  const anoa = (...a) => run([...a, '--port', String(port)]);
  const siteSees = async () => {
    const r = await anoa('open', `${SITE}/check`);
    assert.equal(r.code, 0, r.err);
    return seen.at(-1).cookie;
  };

  it('firefox: the default profile, with httpOnly and millisecond expiry, skipping expired and container cookies', async () => {
    await anoa('cookies', 'clear');
    const r = await anoa('cookies', 'import', 'firefox');
    assert.equal(r.code, 0, r.err);
    assert.match(r.out, /imported 2 cookies from Firefox \(default-release\)/);
    assert.match(r.out, /skipped 1 expired/);
    assert.match(r.out, /skipped 1 in Firefox containers/);
    const sent = await siteSees();
    assert.match(sent, /ff_visible=fox1/);
    assert.match(sent, /ff_httponly=fox2/);
    assert.doesNotMatch(sent, /ff_expired|ff_container/);
    const page = await anoa('eval', 'document.cookie');
    assert.match(page.out, /ff_visible=fox1/);
    assert.doesNotMatch(page.out, /ff_httponly/, 'httpOnly reached the page');
    assert.match((await anoa('cookies')).out, /ff_httponly=fox2/);
  });

  // Linux only: macOS keeps the key in the Keychain and Windows wraps it with DPAPI, neither of which a test can
  // stand in for; import-unit checks those decoders on every OS.
  it('chrome: v10 with the Chrome 130+ hash prefix, --domain, and --json', { skip: process.platform !== 'linux' && 'the key is in the Keychain / DPAPI' }, async () => {
    await anoa('cookies', 'clear');
    const r = await anoa('cookies', 'import', 'chrome', '--domain', '127.0.0.1', '--json');
    assert.equal(r.code, 0, r.err);
    const j = JSON.parse(r.out);
    assert.equal(j.browser, 'chrome');
    assert.equal(j.profile, 'Default');
    assert.equal(j.imported, 1);
    assert.equal(j.skipped.undecryptable, 1);
    assert.equal(j.skipped.otherDomain, 1);
    assert.ok(j.reasons.length >= 1, r.out);
    const sent = await siteSees();
    assert.match(sent, /cr_session=chrome-secret/);
    assert.doesNotMatch(sent, /cr_other|cr_bad|ff_/);
  });

  it('safari: a binarycookies file named by --from-profile', async () => {
    await anoa('cookies', 'clear');
    const r = await anoa('cookies', 'import', 'safari', '--from-profile', safariFile());
    assert.equal(r.code, 0, r.err);
    assert.match(r.out, /imported 1 cookie from Safari/);
    assert.match(await siteSees(), /sf_cookie=safari-value/);
  });

  it('fails clearly: unknown browser (usage), missing profile (failure)', async () => {
    const bad = await anoa('cookies', 'import', 'netscape');
    assert.equal(bad.code, 2);
    assert.match(bad.err, /unknown browser 'netscape'/);
    const none = await anoa('cookies', 'import', 'firefox', '--from-profile', 'nobody');
    assert.equal(none.code, 1);
    assert.match(none.err, /no Firefox profile 'nobody'.*found: default-release/);
    const noBrave = await anoa('cookies', 'import', 'brave');
    assert.equal(noBrave.code, 1);
    assert.match(noBrave.err, /no Brave profile found/);
  });

  it('MCP over stdio: browser_cookies_import', async () => {
    await anoa('cookies', 'clear');
    const mcp = spawn(BIN, ['mcp', '--port', String(port)], { env, stdio: ['pipe', 'pipe', 'ignore'] });
    let buf = '';
    const reply = id => new Promise(res => mcp.stdout.on('data', function on(d) {
      buf += d;
      for (const line of buf.split('\n')) if (line.includes(`"id":${id}`)) { mcp.stdout.off('data', on); res(JSON.parse(line)); }
    }));
    const send = (id, method, params) => mcp.stdin.write(JSON.stringify({ jsonrpc: '2.0', id, method, params }) + '\n');
    send(1, 'initialize', { protocolVersion: '2025-06-18', capabilities: {}, clientInfo: { name: 't', version: '1' } });
    await reply(1);
    send(2, 'tools/call', { name: 'browser_cookies_import', arguments: { browser: 'firefox', from_profile: 'default-release', json: true } });
    const r = await reply(2);
    mcp.kill();
    assert.ok(!r.result.isError, JSON.stringify(r));
    assert.equal(JSON.parse(r.result.content[0].text).imported, 2);
    assert.match(await siteSees(), /ff_visible=fox1/);
  });

  it('--import at launch: the first page load already carries the cookies (Windows: the next one)', async () => {
    const p2 = await freePort();
    const before = seen.length;
    const b = await startBrowser(['--import', 'firefox', `${SITE}/first`], p2);
    try {
      for (let i = 0; !seen.slice(before).some(s => s.path === '/first') && i < 100; i++) await sleep(100);
      const first = seen.slice(before).find(s => s.path === '/first');
      assert.ok(first, 'the start url was never requested');
      if (process.platform === 'win32') {
        // WebView2's store is reached through its CDP once the browser is up, so the first page may beat the import:
        // the next request carries the cookies.
        for (let i = 0; !/imported 2 cookies from Firefox/.test(b.log()) && i < 100; i++) await sleep(100);
        const at = seen.length;
        assert.equal((await run(['open', `${SITE}/second`, '--port', String(p2)])).code, 0);
        const second = seen.slice(at).find(s => s.path === '/second');
        assert.match(second.cookie, /ff_visible=fox1/);
        assert.match(second.cookie, /ff_httponly=fox2/);
      } else {
        assert.match(first.cookie, /ff_visible=fox1/);
        assert.match(first.cookie, /ff_httponly=fox2/);
      }
      assert.match(b.log(), /imported 2 cookies from Firefox/);
    } finally { b.proc.kill('SIGKILL'); }
  });
});
