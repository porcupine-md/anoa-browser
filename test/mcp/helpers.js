// Minimal stand-in for anoa-browser's tests/integration/helpers.js, for anoa-engine's single-port layout.
import { spawn } from 'node:child_process';
import { existsSync, mkdtempSync } from 'node:fs';
import { createConnection } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
export const BINARY = process.env.ANOA_BIN ?? resolve(root, 'build/anoa-engine');
export const HTTP_PORT = parseInt(process.env.ANOA_PORT ?? '9466', 10);
export const BASE_URL = `http://127.0.0.1:${HTTP_PORT}`;

const portOpen = (port) => new Promise((r) => {
  const s = createConnection({ port, host: '127.0.0.1' }, () => { s.destroy(); r(true); });
  s.on('error', () => r(false));
});

async function waitFor(cond, timeout) {
  const deadline = Date.now() + timeout;
  while (Date.now() < deadline) { if (await cond()) return true; await new Promise((r) => setTimeout(r, 100)); }
  return false;
}

export async function startBrowser(extraArgs = []) {
  if (!existsSync(BINARY)) throw new Error(`no binary at ${BINARY}`);
  await waitFor(async () => !(await portOpen(HTTP_PORT)), 10000);
  const args = ['--headless', `--port=${HTTP_PORT}`, `--user-data-dir=${mkdtempSync(join(tmpdir(), 'anoa-mcp-'))}`, ...extraArgs];
  const proc = spawn(BINARY, args, { stdio: ['ignore', 'ignore', 'pipe'] });
  let ready = false;
  proc.stderr.on('data', (d) => { if (/DevTools listening/.test(String(d))) ready = true; });
  if (!(await waitFor(async () => ready, 15000))) throw new Error('anoa-engine did not come up');
  return proc;
}

export async function stopBrowser(proc) {
  if (!proc) return;
  proc.kill('SIGKILL');
  await waitFor(async () => !(await portOpen(HTTP_PORT)), 10000);
}
