// A pseudo-terminal for tests, with no native npm module: python3's pty module does the forking (it is on every
// macOS and Linux runner, and behaves the same on both, unlike `script`, whose flags differ). The helper sets the
// window size (cells and pixels, so image modes know a cell's size), copies our stdin to the terminal and the
// terminal to our stdout, and exits with the child's code.
//
// In-band control on stdin: "\0R<cols>x<rows>\n" resizes the terminal (the kernel then sends SIGWINCH to the
// child). Tests never send a NUL byte otherwise.
//
//   const t = spawnPty(['/path/anoa-engine', 'terminal'], { cols: 100, rows: 31 });
//   await t.waitFor(/hosting :\d+/); t.write('\x11'); const code = await t.exited;
import { spawn } from 'node:child_process';

const HELPER = String.raw`
import fcntl, os, pty, select, signal, struct, sys, termios
cols, rows, cw, ch = (int(x) for x in sys.argv[1:5])
argv = sys.argv[6:]
def setsize(fd, c, r):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack('HHHH', r, c, c * cw, r * ch))
pid, master = pty.fork()
if pid == 0:
    setsize(0, cols, rows)
    try:
        os.execvp(argv[0], argv)
    except Exception as e:
        sys.stderr.write('exec failed: %s\n' % e); os._exit(127)
setsize(master, cols, rows)
stdin_open = True
pending = b''
out = sys.stdout.buffer
while True:
    fds = [master] + ([0] if stdin_open else [])
    try:
        r, _, _ = select.select(fds, [], [], 0.5)
    except InterruptedError:
        continue
    if master in r:
        try:
            data = os.read(master, 65536)
        except OSError:
            data = b''
        if not data:
            break
        out.write(data); out.flush()
    if 0 in r:
        data = os.read(0, 65536)
        if not data:
            stdin_open = False
            continue
        pending += data
        while pending:
            i = pending.find(b'\0')
            if i < 0:
                os.write(master, pending); pending = b''; break
            if i > 0:
                os.write(master, pending[:i]); pending = pending[i:]; continue
            j = pending.find(b'\n')
            if j < 0:
                break   # the rest of the control line has not arrived
            ctl = pending[1:j].decode(); pending = pending[j + 1:]
            if ctl.startswith('R'):
                c, r2 = ctl[1:].split('x'); setsize(master, int(c), int(r2))
    # Child gone? (EIO on the master usually says so first.)
    wp, st = os.waitpid(pid, os.WNOHANG)
    if wp == pid:
        try:
            while True:
                data = os.read(master, 65536)
                if not data: break
                out.write(data); out.flush()
        except OSError:
            pass
        sys.exit(os.waitstatus_to_exitcode(st))
_, st = os.waitpid(pid, 0)
sys.exit(os.waitstatus_to_exitcode(st))
`;

const sleep = ms => new Promise(r => setTimeout(r, ms));

/**
 * Runs argv in a pty of `cols` × `rows` cells (cells of `cellW` × `cellH` px). Returns
 * { proc, write(s), resize(c, r), raw() (Buffer), text() (utf8), since(n) (utf8 after byte n), size(),
 *   waitFor(re|fn, ms, from) → match, exited (promise of exit code), kill() }.
 */
export function spawnPty(argv, { cols = 100, rows = 31, cellW = 8, cellH = 16, env = {} } = {}) {
  const proc = spawn('python3', ['-c', HELPER, String(cols), String(rows), String(cellW), String(cellH), '--', ...argv],
    { stdio: ['pipe', 'pipe', 'inherit'], env: { ...process.env, TERM: 'xterm-256color', COLORTERM: 'truecolor', ...env } });
  const chunks = [];
  let length = 0;
  proc.stdout.on('data', d => { chunks.push(d); length += d.length; });
  let code = null;
  const exited = new Promise(r => proc.on('exit', (c, sig) => { code = c ?? (sig ? 128 : 1); r(code); }));
  proc.stdin.on('error', () => {});
  const raw = () => Buffer.concat(chunks);
  const t = {
    proc, exited,
    write: s => { if (code === null) proc.stdin.write(s); },
    resize: (c, r) => proc.stdin.write(`\0R${c}x${r}\n`),
    raw,
    size: () => length,
    text: () => raw().toString('utf8'),
    since: n => raw().subarray(n).toString('utf8'),
    code: () => code,
    async waitFor(test, ms = 15000, from = 0) {
      const end = Date.now() + ms;
      for (;;) {
        const s = raw().subarray(from).toString('utf8');
        const m = typeof test === 'function' ? test(s) : typeof test === 'string' ? (s.includes(test) ? test : null) : s.match(test);
        if (m) return m;
        if (code !== null) throw new Error(`terminal exited (${code}) before ${test}; output tail: ${JSON.stringify(s.slice(-600))}`);
        if (Date.now() > end) throw new Error(`timed out waiting for ${test}; output tail: ${JSON.stringify(s.slice(-600))}`);
        await sleep(30);
      }
    },
    kill: () => { try { proc.kill('SIGKILL'); } catch {} },
  };
  return t;
}

/** Strips CSI / OSC / APC sequences, leaving the printable text (status row, prompt, banner). */
export const plain = s => s
  .replace(/\x1b_[^\x1b]*\x1b\\/g, '')                    // kitty APC
  .replace(/\x1b\][^\x07\x1b]*(\x07|\x1b\\)/g, '')       // OSC (iTerm2 images)
  .replace(/\x1b\[[0-9;?<>=]*[ -/]*[@-~]/g, '')           // CSI
  .replace(/\x1b[()][0-9A-Za-z]/g, '').replace(/\x1b[=>78]/g, '');
