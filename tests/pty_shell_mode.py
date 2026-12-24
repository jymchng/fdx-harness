#!/usr/bin/env python3
"""fdx - PTY regression test for the `!` shell input mode.

Drives the real binary and asserts:
  * the `! shell` rule label is visible at 80, 100 and 120 columns;
  * Escape leaves the mode and the label disappears;
  * Backspace on the bare `!` prefix leaves the mode;
  * Enter runs the command through the existing shell path and its output
    lands in the conversation.

Exit code: 0 = pass, 1 = failure.
Binary selection:
    FDX_BIN=/path/to/fdx                     (default: ../fdx next to tests/)
    FDX_SESSION_BIN_OVERRIDE=/path/to/fdx-session
"""
import os, pty, sys, time, select, subprocess, tempfile, shutil, fcntl, termios, struct, signal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from pty_smoke import Screen
from pty_trust import time_limit, trust_env

BIN = os.path.abspath(os.environ.get("FDX_BIN") or os.path.join(HERE, "..", "fdx"))
LABEL = "! shell"
MARKER = "SHELL_OUT_OK"


def main():
    time_limit(120)
    proj = tempfile.mkdtemp(prefix="fdx_ptysh_")
    rtdir = tempfile.mkdtemp(prefix="fdx_ptysh_rt_")
    cfg = tempfile.NamedTemporaryFile("w", suffix=".toml", delete=False)
    cfg.write("[ui]\nanimation = false\n[agent]\nmax_iterations = 40\n")
    cfg.close()
    with open(os.path.join(proj, "README.md"), "w") as f:
        f.write("# sample\n\nhello world TODO\n")

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    env = dict(os.environ, TERM="xterm-256color", FDX_PROVIDER="mock", FDX_CONFIG=cfg.name,
               FDX_RUNTIME_DIR=rtdir, FDX_TRUST_FILE=trust_env(proj, rtdir),
               FDX_SESSION_BIN=os.environ.get("FDX_SESSION_BIN_OVERRIDE")
               or os.path.abspath(BIN + "-session"))
    p = subprocess.Popen([BIN, proj], stdin=slave, stdout=slave, stderr=slave,
                         env=env, preexec_fn=os.setsid, close_fds=True)
    os.close(slave)

    screen = Screen(24, 80)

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

    def resize(cols, rows):
        nonlocal screen
        fcntl.ioctl(master, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        os.killpg(os.getpgid(p.pid), signal.SIGWINCH)
        screen = Screen(rows, cols)   # the app repaints the whole screen
        pump(0.9)

    failure = None
    try:
        pump(0.6)
        send("\x0e", 0.5)
        if not wait_for("New Session", 6.0):
            failure = "New Session screen never appeared"
        else:
            send("say hello\r", 0.5)
            if not wait_for("session-", 10.0):
                failure = "session never attached"
            else:
                end = time.time() + 12.0
                while time.time() < end and "esc to interrupt" in screen.text():
                    pump(0.2)

        if failure is None:
            # the label appears as soon as '!' opens the mode, at every width
            send("!", 0.5)
            if LABEL not in screen.text():
                failure = "%r missing at 80x24" % LABEL
            for cols, rows in ((100, 30), (120, 40)):
                if failure is not None:
                    break
                resize(cols, rows)
                if LABEL not in screen.text():
                    failure = "%r missing at %dx%d" % (LABEL, cols, rows)
        if failure is None:
            send("\x1b", 0.5)             # Escape leaves shell mode
            if LABEL in screen.text():
                failure = "%r still shown after Escape" % LABEL
        if failure is None:
            send("!", 0.4)
            if LABEL not in screen.text():
                failure = "%r missing before Backspace" % LABEL
            send("\x7f", 0.5)             # Backspace on the bare prefix
            if LABEL in screen.text():
                failure = "%r still shown after Backspace" % LABEL
        if failure is None:
            # Enter runs through the shell path; the output enters the session
            send("!printf 'SHELL_OUT_%s\\n' OK\r", 0.5)
            if not wait_for(MARKER, 10.0):
                failure = "shell output %r never reached the conversation" % MARKER
            if LABEL in screen.text():
                failure = "%r still shown after submit" % LABEL
    finally:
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
        subprocess.run(["pkill", "-9", "-f", "--", rtdir],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(0.2)
        shutil.rmtree(proj, ignore_errors=True)
        shutil.rmtree(rtdir, ignore_errors=True)
        try:
            os.unlink(cfg.name)
        except OSError:
            pass

    if failure:
        print("pty_shell_mode: FAIL -", failure)
        print(screen.text())
        return 1
    print("pty_shell_mode: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
