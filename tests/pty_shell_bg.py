#!/usr/bin/env python3
"""fdx - PTY regression test: Ctrl+L while a local `!` shell command runs.

Crash scenario: fdx is attached to a session, the user submits `!sleep 8`
(the TUI-local shell worker thread), and presses Ctrl+L (redraw screen)
while the command is still running.  Under a PTY harness this must be
detectable without tmux: drive the real binary, then assert it is alive.

Exit code: 0 = pass (fdx survived), 1 = crash (fdx died or hung).

Binary selection:
    FDX_BIN=/path/to/fdx                     (default: ../fdx next to tests/)
    FDX_SESSION_BIN_OVERRIDE=/path/to/fdx-session
"""
import os, pty, sys, time, select, subprocess, tempfile, shutil, fcntl, termios, struct, signal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from pty_smoke import Screen
from pty_trust import time_limit, trust_env

BIN = os.environ.get("FDX_BIN") or os.path.join(HERE, "..", "fdx")
BIN = os.path.abspath(BIN)
COLS, ROWS = 100, 30
SHELL_CMD = "sleep 8"
POST_CTRL_L_WAIT = 3.0


def main():
    time_limit(120)
    proj = tempfile.mkdtemp(prefix="fdx_ptybg_")
    rtdir = tempfile.mkdtemp(prefix="fdx_ptybg_rt_")
    cfg = tempfile.NamedTemporaryFile("w", suffix=".toml", delete=False)
    cfg.write("[ui]\nanimation = false\n[agent]\nmax_iterations = 40\n")
    cfg.close()
    with open(os.path.join(proj, "README.md"), "w") as f:
        f.write("# sample\n\nhello world TODO\n")

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
    env = dict(os.environ, TERM="xterm-256color", FDX_PROVIDER="mock", FDX_CONFIG=cfg.name,
               FDX_RUNTIME_DIR=rtdir, FDX_TRUST_FILE=trust_env(proj, rtdir),
               FDX_SESSION_BIN=os.environ.get("FDX_SESSION_BIN_OVERRIDE")
               or os.path.abspath(BIN + "-session"))
    p = subprocess.Popen([BIN, proj], stdin=slave, stdout=slave, stderr=slave,
                         env=env, preexec_fn=os.setsid, close_fds=True)
    os.close(slave)

    screen = Screen(ROWS, COLS)

    def pump(seconds):
        end = time.time() + seconds
        while time.time() < end:
            r, _, _ = select.select([master], [], [], 0.1)
            if r:
                try:
                    data = os.read(master, 65536)
                except OSError:
                    return
                if not data:
                    return
                screen.feed(data)

    def wait_for(needle, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if needle in screen.text():
                return True
            if p.poll() is not None:
                return needle in screen.text()
            r, _, _ = select.select([master], [], [], 0.2)
            if r:
                try:
                    data = os.read(master, 65536)
                except OSError:
                    return needle in screen.text()
                if not data:
                    return needle in screen.text()
                screen.feed(data)
        return needle in screen.text()

    def send(keys, wait=0.4):
        os.write(master, keys if isinstance(keys, bytes) else keys.encode())
        pump(wait)

    failure = None
    try:
        pump(0.6)                                     # terminal setup
        send("\x0e", 0.5)                                # hub -> New Session
        if not wait_for("New Session", 6.0):
            failure = "New Session screen never appeared"
        else:
            send("say hello\r", 0.5)                   # create session + attach
            if not wait_for("session-", 10.0):
                failure = "session never attached"
            else:
                # let the first agent turn settle so only the shell runs
                end = time.time() + 12.0
                while time.time() < end and "esc to interrupt" in screen.text():
                    pump(0.2)
                send("!%s\r" % SHELL_CMD, 0.5)         # start local shell worker
                os.write(master, b"\x0c")              # Ctrl+L -> redraw screen
                pump(POST_CTRL_L_WAIT)
                time.sleep(0.2)
                rc = p.poll()
                if rc is not None:
                    failure = "fdx died after Ctrl+L during `!%s` (exit %r)" % (SHELL_CMD, rc)
    finally:
        alive = p.poll() is None
        if not alive and failure is None:
            failure = "fdx exited unexpectedly (exit %r)" % (p.returncode,)
        try:
            os.killpg(os.getpgid(p.pid), signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass
        try:
            p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            p.kill()
        try:
            os.close(master)
        except OSError:
            pass
        # sessions survive the TUI by design; clean them up here
        subprocess.run(["pkill", "-9", "-f", "--", "--runtime-dir %s" % rtdir],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(0.3)
        shutil.rmtree(proj, ignore_errors=True)
        shutil.rmtree(rtdir, ignore_errors=True)
        os.unlink(cfg.name)

    if failure:
        print("FAIL: %s" % failure)
        print("---- last screen ----")
        print(screen.text())
        sys.exit(1)
    print("PASS: fdx survived Ctrl+L during `!%s`" % SHELL_CMD)
    sys.exit(0)


if __name__ == "__main__":
    main()
