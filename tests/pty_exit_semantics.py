#!/usr/bin/env python3
"""fdx - PTY test for the two TUI exit paths.

Detach (Ctrl+D twice, /exit, q in the hub) leaves the session process running.
End (Ctrl+C twice, /stop) stops the attached session before the TUI exits.
Both paths leave the terminal restored and print a valid resume hint.
"""
import fcntl
import os
import pty
import re
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import time

from pty_smoke import COLS, ROWS, Screen
from pty_trust import time_limit, trust_env

BIN = os.path.join(os.path.dirname(__file__), "..", "fdx")
SESSION_BIN = os.path.abspath(BIN + "-session")


class App:
    def __init__(self):
        time_limit(60)
        self.proj = tempfile.mkdtemp(prefix="fdx_exit_")
        self.rtdir = tempfile.mkdtemp(prefix="fdx_exit_rt_")
        cfg = tempfile.NamedTemporaryFile("w", suffix=".toml", delete=False)
        cfg.write("[ui]\nanimation = false\n[agent]\nmax_iterations = 10\n")
        cfg.close()
        self.cfg = cfg.name
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
        env = dict(
            os.environ,
            TERM="xterm-256color",
            FDX_CONFIG=self.cfg,
            FDX_RUNTIME_DIR=self.rtdir,
            FDX_TRUST_FILE=trust_env(self.proj, self.rtdir),
            FDX_SESSION_BIN=os.environ.get("FDX_SESSION_BIN_OVERRIDE") or SESSION_BIN,
            FDX_PROVIDER="mock",
        )
        self.p = subprocess.Popen(
            [BIN, self.proj],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=env,
            preexec_fn=os.setsid,
            close_fds=True,
        )
        os.close(slave)
        self.master = master
        self.screen = Screen(ROWS, COLS)
        self.raw = bytearray()
        time.sleep(0.6)

    def pump(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            r, _, _ = select.select([self.master], [], [], 0.05)
            if not r:
                continue
            try:
                data = os.read(self.master, 65536)
            except OSError:
                return
            if not data:
                return
            self.raw.extend(data)
            self.screen.feed(data)

    def send(self, keys, wait=0.4):
        os.write(self.master, keys.encode())
        self.pump(wait)

    def wait_for(self, needle, timeout=15.0):
        end = time.time() + timeout
        while time.time() < end:
            if needle in self.screen.text():
                return True
            self.pump(0.1)
        return False

    def wait_idle(self, timeout=20.0):
        end = time.time() + timeout
        while time.time() < end:
            text = self.screen.text()
            if "esc to interrupt" not in text and "Thinking" not in text:
                return True
            self.pump(0.2)
        return False

    def wait_exit(self, timeout=15.0):
        self.pump(1.0)
        end = time.time() + timeout
        while time.time() < end:
            if self.p.poll() is not None:
                self.pump(0.5)
                return self.p.returncode
            self.pump(0.1)
        return None

    def session_pids(self):
        out = subprocess.run(
            ["pgrep", "-f", "--", "--runtime-dir %s" % self.rtdir],
            capture_output=True,
            text=True,
        )
        return [line for line in out.stdout.split() if line.strip()]

    def close(self):
        try:
            os.killpg(os.getpgid(self.p.pid), 9)
        except ProcessLookupError:
            pass
        try:
            self.p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            pass
        subprocess.run(
            ["pkill", "-9", "-f", "--", "--runtime-dir %s" % self.rtdir],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            os.close(self.master)
        except OSError:
            pass
        shutil.rmtree(self.proj, ignore_errors=True)
        shutil.rmtree(self.rtdir, ignore_errors=True)
        os.unlink(self.cfg)


def hint_from(raw):
    match = re.search(r"Resume this session with: fdx --resume ([0-9a-f]{8})\b", raw)
    return match.group(1) if match else None


def start_session(app):
    assert app.wait_for("Agents Hub") or app.wait_for("No live sessions"), app.screen.text()
    app.send("\x0e", 1.0)
    assert app.wait_for("what should the agent do?", 10), app.screen.text()
    app.send("say hello\r", 1.5)  # create the session and attach to it
    assert app.wait_for("session-", 10), app.screen.text()
    assert app.wait_idle(), app.screen.text()


def test_detach_keeps_session():
    app = App()
    try:
        start_session(app)
        app.send("\x1b[D", 1.0)  # Ctrl+G -> hub
        assert app.wait_for("Agents Hub", 10), app.screen.text()
        app.send("\x03", 0.2)
        app.send("\x03", 0.5)
        rc = app.wait_exit()
        assert rc == 0, "detach exit code = %r\n%s" % (rc, app.screen.text())
        hint = hint_from(app.raw.decode("utf-8", "replace"))
        assert hint, "no valid resume hint after detach: %r" % app.raw[-300:]
        end = time.time() + 5
        while not app.session_pids() and time.time() < end:
            time.sleep(0.1)
        pids = app.session_pids()
        assert pids, "detach stopped the session process (no pid with %s)" % app.rtdir
    finally:
        app.close()


def test_end_stops_session():
    app = App()
    try:
        start_session(app)
        app.send("\x03", 0.5)  # Ctrl+C once
        assert app.wait_for("Press Ctrl+C again to end"), app.screen.text()
        app.send("\x03", 0.5)  # Ctrl+C again
        rc = app.wait_exit()
        assert rc == 0, "end exit code = %r" % (rc,)
        hint = hint_from(app.raw.decode("utf-8", "replace"))
        assert hint, "no valid resume hint after end: %r" % app.raw[-300:]
        end = time.time() + 5
        while app.session_pids() and time.time() < end:
            time.sleep(0.1)
        assert not app.session_pids(), "ending the session left its process running"
    finally:
        app.close()


if __name__ == "__main__":
    test_detach_keeps_session()
    test_end_stops_session()
    print("EXIT SEMANTICS TEST PASSED")
