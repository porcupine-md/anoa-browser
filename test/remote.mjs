// Phase 5 e2e (docs/plans/2026-10-18-2309-remote-view-inspect.md): the startup banner, one token for every door,
// --bind beyond loopback, and handoff.
//
// usage: node remote.mjs   (ANOA_BIN overrides ../build/anoa-engine)
import { spawn } from 'node:child_process';
import { request } from 'node:http';
import { createServer } from 'node:net';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import assert from 'node:assert/strict';

const BIN = process.env.ANOA_BIN ?? new URL('../build/anoa-engine', import.meta.url).pathname;
const sleep = ms => new Promise(r => setTimeout(r, ms));
const freePort = () => new Promise(r => { const s = createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
const step = async (name, fn) => { const t = Date.now(); await fn(); console.log(`ok  ${name} (${Date.now() - t}ms)`); };
const procs = [];

/** Start a browser and collect its stderr until the banner (or just the DevTools line, with --quiet) is out. */
async function start(args) {
  const port = await freePort();
  const p = spawn(BIN, ['--headless', '--port', String(port), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-rem-'))}`, ...args], { stdio: ['ignore', 'ignore', 'pipe'] });
  procs.push(p);
  let log = '';
  p.stderr.on('data', d => (log += d));
  const end = Date.now() + 15000;
  while (!/DevTools listening/.test(log) && Date.now() < end) await sleep(50);
  await sleep(300);
  return { port, proc: p, log: () => log };
}
/** A raw GET, so the Host and Cookie headers can be anything (fetch will not let them be set). */
const get = (port, path, host, headers = {}) => new Promise((res, rej) => {
  const r = request({ host: '127.0.0.1', port, path, headers: { ...(host ? { host } : {}), ...headers } }, x => { let b = ''; x.on('data', d => (b += d)); x.on('end', () => res({ status: x.statusCode, body: b, headers: x.headers })); });
  r.on('error', rej); r.end();
});
// WebKitGTK's libEGL/DRI3 warnings land on stderr before anything of ours; they are not part of the output.
const lines = log => log.split('\n').filter(l => l.trim() && !/libEGL|DRI3/.test(l));

try {
  await step('banner without a token: view, mcp and cli, no token anywhere; the DevTools line first', async () => {
    const b = await start([]);
    const l = lines(b.log());
    assert.match(l[0], /^DevTools listening on ws:\/\/127\.0\.0\.1:\d+\/devtools\/browser\//);
    assert.match(b.log(), new RegExp(`anoa-engine \\d+\\.\\d+\\.\\d+ · headless · 127\\.0\\.0\\.1:${b.port}`));
    assert.match(b.log(), new RegExp(`view +http://127\\.0\\.0\\.1:${b.port}/view\\n`));
    assert.match(b.log(), new RegExp(`mcp +http://127\\.0\\.0\\.1:${b.port}/mcp\\n`));
    assert.match(b.log(), new RegExp(`cli +anoa-engine snapshot -i --port ${b.port}`));
    assert.doesNotMatch(b.log(), /token/);
  });

  await step('banner with a token: the token in each address, and that token opens every door', async () => {
    const b = await start(['--auth-token=b4nner-t0k']);
    assert.match(b.log(), new RegExp(`view +http://127\\.0\\.0\\.1:${b.port}/view\\?token=b4nner-t0k`));
    assert.match(b.log(), /mcp +http:\/\/127\.0\.0\.1:\d+\/mcp +Authorization: Bearer b4nner-t0k/);
    assert.match(b.log(), /cli +ANOA_TOKEN=b4nner-t0k anoa-engine snapshot -i/);
    assert.match(b.log(), /^ {2}token {2}b4nner-t0k$/m);
    for (const path of ['/json/list', '/view']) {
      assert.equal((await get(b.port, path)).status, 401, `${path} without the token`);
      assert.equal((await get(b.port, `${path}?token=b4nner-t0k`)).status, 200, `${path} with the token`);
    }
    const mcp = await fetch(`http://127.0.0.1:${b.port}/mcp`, { method: 'POST', headers: { 'content-type': 'application/json', authorization: 'Bearer b4nner-t0k' },
      body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'tools/list' }) });
    await mcp.text();
    assert.equal(mcp.status, 200);
  });

  await step('/view without the token asks for it (401 with a form), and keeps ?tab=', async () => {
    const b = await start(['--auth-token=pr0mpt']);
    const r = await get(b.port, '/view?tab=t1');
    assert.equal(r.status, 401);
    assert.match(r.body, /<input id="t" type="password"/);
    assert.match(r.body, /q\.set\('token'/);
  });

  await step('the viewer keeps the token in a cookie (HttpOnly, SameSite=Strict, one per port), so a reload needs no token', async () => {
    const b = await start(['--auth-token=c00k/ie']);   // a "/" too: the query form arrives percent-encoded
    const r = await get(b.port, '/view?token=c00k%2Fie');
    assert.equal(r.status, 200, 'a percent-encoded token in ?token= is accepted');
    const cookie = (r.headers['set-cookie'] || [])[0] || '';
    assert.match(cookie, new RegExp(`^anoa_token_${b.port}=c00k%2Fie;`));
    assert.match(cookie, /HttpOnly/); assert.match(cookie, /SameSite=Strict/); assert.match(cookie, /Path=\//);
    const jar = cookie.split(';')[0];
    assert.equal((await get(b.port, '/view', null, { cookie: jar })).status, 200, '/view with the cookie alone');
    assert.equal((await get(b.port, '/json/list', null, { cookie: `other=1; ${jar}` })).status, 200, '/json/list with the cookie alone');
    assert.equal((await get(b.port, '/json/list', null, { cookie: `anoa_token_${b.port}=wrong` })).status, 401, 'a wrong cookie');
    assert.equal((await get(b.port, '/json/list', null, { cookie: `anoa_token_1=c00k%2Fie` })).status, 401, "another port's cookie");
  });

  await step('--quiet: only the DevTools line', async () => {
    const b = await start(['--quiet', '--auth-token=q']);
    assert.equal(lines(b.log()).length, 1, b.log());
  });

  await step('--bind 0.0.0.0 without a token: one is made, shown, and required', async () => {
    const b = await start(['--bind', '0.0.0.0']);
    assert.match(b.log(), new RegExp(`· headless · 0\\.0\\.0\\.0:${b.port}`));
    const token = /^ {2}token {2}(\S+) +\(generated/m.exec(b.log())?.[1];
    assert.ok(token, b.log());
    // The links have to work from another machine: they carry this machine's address, not 127.0.0.1.
    const link = /^ {2}view +(http:\/\/[^/]+)\/view\?token=/m.exec(b.log())?.[1];
    assert.ok(link && !link.includes('127.0.0.1'), `view link: ${link}`);
    assert.match(b.log(), /remote listening on every address of this machine/);
    assert.equal((await get(b.port, '/json/list')).status, 401);
    assert.equal((await get(b.port, `/json/list?token=${token}`)).status, 200);
    // The body is read to the end: an unread body on a closed connection trips Node's own HTTP parser on Windows.
    const viaLink = await fetch(`${link}/view?token=${token}`);
    await viaLink.text();
    assert.equal(viaLink.status, 200, `${link} does not answer`);
  });

  await step('with a token, a Host that is a name is accepted; without one, it is refused (DNS rebinding)', async () => {
    const guarded = await start(['--auth-token=h0st']);
    assert.equal((await get(guarded.port, '/json/list?token=h0st', `mybox.lan:${guarded.port}`)).status, 200);
    const open = await start([]);
    assert.equal((await get(open.port, '/json/list', `evil.example:${open.port}`)).status, 500);
  });

  await step('mcp with its own browser prints the banner on stderr (stdout stays JSON-RPC)', async () => {
    const port = await freePort();
    const p = spawn(BIN, ['mcp', '--port', String(port), `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-rem-'))}`], { stdio: ['pipe', 'pipe', 'pipe'] });
    procs.push(p);
    let err = '', out = '';
    p.stderr.on('data', d => (err += d)); p.stdout.on('data', d => (out += d));
    const end = Date.now() + 15000;
    const banner = new RegExp(`· headless(, for this MCP client)? · 127\\.0\\.0\\.1:${port}`);   // Windows: a child browser's banner
    while (!banner.test(err) && Date.now() < end) await sleep(50);
    assert.match(err, banner);
    assert.equal(out, '', 'the banner leaked onto stdout');
    p.stdin.end();
  });

  await step('handoff: the agent waits until a viewer presses Done', async () => {
    const b = await start([]);
    const target = (await (await fetch(`http://127.0.0.1:${b.port}/json/list`)).json()).find(t => t.type === 'page');
    const ws = new WebSocket(target.webSocketDebuggerUrl);
    await new Promise(r => ws.addEventListener('open', r, { once: true }));
    let asked = null;
    ws.addEventListener('message', e => { const m = JSON.parse(e.data); if (m.method === 'Anoa.handoffRequested') asked = m.params; });
    const agent = spawn(BIN, ['handoff', 'log in for me', '--timeout', '20000', '--port', String(b.port)], { stdio: ['ignore', 'pipe', 'pipe'] });
    let out = ''; agent.stdout.on('data', d => (out += d));
    const exited = new Promise(r => agent.on('exit', r));
    const end = Date.now() + 5000;
    while (!asked && Date.now() < end) await sleep(50);
    assert.equal(asked?.message, 'log in for me', 'the viewer was not asked');
    let codeEarly = null; exited.then(c => (codeEarly = c));
    await sleep(500);
    assert.equal(codeEarly, null, 'the agent returned before anyone pressed Done');
    ws.send(JSON.stringify({ id: 1, method: 'Anoa.handoffDone', params: { id: asked.id } }));
    assert.equal(await exited, 0);
    assert.equal(out.trim(), 'done');
    ws.close();
  });
} finally {
  for (const p of procs) p.kill('SIGKILL');
}
console.log('REMOTE OK');
process.exit(0);
