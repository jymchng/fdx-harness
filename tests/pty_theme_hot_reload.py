#!/usr/bin/env python3
"""fdx - PTY theme hot-reload test.

Drives the real TUI in a pseudo-terminal with two sessions: pins one
session's palette, changes the global theme, then revisits both views.
The ANSI screen keeps each cell's foreground color so the assertions are
about what is actually drawn, not just status text.
"""
import codecs
import os, pty, re, select, shutil, signal, struct, subprocess, sys, tempfile, termios, time, fcntl
from pty_trust import time_limit, trust_env

BIN = os.path.join(os.path.dirname(__file__), "..", "fdx")
COLS, ROWS = 100, 44      # the logo at the top stays on the screen

COLOR_NAMES = {"36": "cyan", "34": "blue", "32": "green", "31": "red", "33": "yellow", "35": "magenta", "90": "gray", "39": "default", "0": "default"}


class ColorScreen:
    """Small ANSI screen that also tracks the current foreground color."""

    def __init__(self, rows, cols):
        self.decoder = codecs.getincrementaldecoder("utf-8")("replace")
        self.rows, self.cols = rows, cols
        self.grid = [[" "] * cols for _ in range(rows)]
        self.colors = [["default"] * cols for _ in range(rows)]
        self.x = self.y = 0
        self.grounds = [["default"] * cols for _ in range(rows)]
        self.fg = self.bg = "default"
        self.pending = ""

    def _sgr(self, params):
        parts = params.split(";")
        while parts:
            part = parts.pop(0)
            if part in ("38", "48") and len(parts) > 1 and parts[0] == "5":     # one of the 256
                if part == "38":
                    self.fg = "256:" + parts[1]
                else:
                    self.bg = "ground:" + parts[1]
                del parts[:2]
                continue
            if part in ("", "0", "49"):
                self.bg = "default"
            if part in ("", "0", "39"):
                self.fg = "default"
            elif part in COLOR_NAMES:
                self.fg = COLOR_NAMES[part]
            elif part.isdigit() and part.startswith("9"):
                self.fg = COLOR_NAMES.get(part, "default")

    def feed(self, data: bytes):
        s = self.pending + self.decoder.decode(data)
        self.pending = ""
        idx = s.rfind("\x1b")
        if idx != -1 and len(s) - idx < 8:
            tail = s[idx:]
            if tail.endswith("\x1b") or all(c in "\x1b[];0123456789mOHF~" for c in tail[1:]):
                self.pending = tail
                s = s[:idx]
        i = 0
        while i < len(s):
            c = s[i]
            if c == "\x1b":
                m = re.match(r"\x1b\[(\d*);?(\d*)H", s[i:])
                if m:
                    self.y = max(0, int(m.group(1) or 1) - 1)
                    self.x = max(0, int(m.group(2) or 1) - 1)
                    i += m.end(); continue
                m = re.match(r"\x1b\[([0-9;]*)m", s[i:])
                if m:
                    self._sgr(m.group(1))
                    i += m.end(); continue
                m = re.match(r"\x1b\[(\d*)K", s[i:])
                if m:
                    n = int(m.group(1) or 0)
                    start = self.x if n == 0 else 0
                    end = self.cols if n in (0, 2) else self.x
                    for xx in range(start, end):
                        self.grid[self.y][xx] = " "
                        self.colors[self.y][xx] = self.grounds[self.y][xx] = "default"
                    i += m.end(); continue
                m = re.match(r"\x1b\[(\d*)J", s[i:])
                if m:
                    for yy in range(self.rows):
                        for xx in range(self.cols):
                            self.grid[yy][xx] = " "
                            self.colors[yy][xx] = self.grounds[yy][xx] = "default"
                    i += m.end(); continue
                m = re.match(r"\x1b\[\?[0-9;]*[hl]", s[i:])
                if m: i += m.end(); continue
                m = re.match(r"\x1b\[[<=>]?[0-9;]*[A-Za-z]", s[i:])
                if m: i += m.end(); continue
                i += 1; continue
            if c == "\r": self.x = 0; i += 1; continue
            if c == "\n": self.y = min(self.y + 1, self.rows - 1); i += 1; continue
            if 0 <= self.y < self.rows and 0 <= self.x < self.cols:
                self.grid[self.y][self.x] = c
                self.colors[self.y][self.x] = self.fg
                self.grounds[self.y][self.x] = self.bg
            self.x += 1
            if self.x >= self.cols: self.x = self.cols - 1
            i += 1

    def text(self):
        return "\n".join("".join(row).rstrip() for row in self.grid)

    def contains(self, needle):
        return needle in self.text()

    def palette_signature(self):
        """The colors and grounds that are there. Not how often: that changes
        when a message scrolls away, with the theme as it was."""
        seen = {c for rows in (self.colors, self.grounds) for row in rows for c in row}
        return tuple(sorted(seen - {"default", "gray"}))


def run():
    proj = tempfile.mkdtemp(prefix="fdx_theme_pty_")
    rtdir = tempfile.mkdtemp(prefix="fdx_theme_rt_")
    cfg = tempfile.NamedTemporaryFile("w", suffix=".toml", delete=False)
    cfg.write("[ui]\nanimation = false\n[agent]\nmax_iterations = 20\n")
    cfg.close()
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
    env = dict(os.environ, TERM="xterm-256color", FDX_PROVIDER="mock", FDX_START_VIEW="agents", FDX_CONFIG=cfg.name, FDX_RUNTIME_DIR=rtdir,
               FDX_TRUST_FILE=trust_env(proj, rtdir), VISUAL="", EDITOR="",
               FDX_SESSION_BIN=os.path.abspath(BIN + "-session"))
    env.pop("NO_COLOR", None)
    proc = subprocess.Popen([BIN, proj], stdin=slave, stdout=slave, stderr=slave,
                            env=env, preexec_fn=os.setsid, close_fds=True)
    os.close(slave)
    screen = ColorScreen(ROWS, COLS)

    def pump(seconds):
        end = time.time() + seconds
        while time.time() < end:
            r, _, _ = select.select([master], [], [], 0.1)
            if not r: continue
            try: data = os.read(master, 65536)
            except OSError: return
            if not data: return
            screen.feed(data)

    def wait_for(needle, seconds=8.0):
        end = time.time() + seconds
        while time.time() < end:
            if needle in screen.text(): return True
            pump(0.2)
        return needle in screen.text()

    def send(keys, wait=0.5, needle=None, budget=8.0):
        os.write(master, keys if isinstance(keys, bytes) else keys.encode())
        pump(wait)
        if needle: wait_for(needle, budget)

    def snap(label, expected=None, seconds=20.0):
        """The colours at rest: the turn is over and nothing has changed for a
        second. A notice about another session comes and goes by itself, so
        where a known picture is expected it may take a while to be there."""
        end = time.time() + seconds
        last, since = None, time.time()
        while time.time() < end:
            pump(0.2)
            now = screen.palette_signature()
            if now != last or "esc to interrupt" in screen.text():
                last, since = now, time.time()
            elif time.time() - since >= 1.0 and (expected is None or now == expected):
                break
        if os.environ.get("FDX_THEME_DEBUG"):
            counts = {}
            for row in screen.colors:
                for color in row:
                    counts[color] = counts.get(color, 0) + 1
            print("====", label, counts, "====")
        return screen.palette_signature()

    pump(0.8)
    # Two independent sessions in the hub.
    send("\x0e", 0.5, "a new session")
    send("first session\r", 3.0, "Task: ")
    send("\x1b[D", 0.6, "a new session")
    send("\x0e", 0.5, "a new session")
    send("second session\r", 3.0, "Task: ")

    # Pin the visible (second) session to a light palette.
    send("/theme session=dark\r", 1.0, "Session theme override")
    pinned_before = snap("pinned_before")
    text_before = screen.text()

    # Attach the first session and change the global theme.
    send("\x1b[D", 0.6)
    send("\r", 1.2, "first session", 4.0)
    unpinned_before = snap("unpinned_before")
    send("/theme light\r", 1.0, "Theme set to")
    unpinned_after = snap("unpinned_after")
    # A second global change must still reach the unpinned session. This is
    # what catches a broadcast accidentally pinning it on the first change.
    send("/theme dark\r", 1.0, "Theme set to")
    unpinned_after_second = snap("unpinned_after_second")

    # Revisit the pinned session: it must not have followed the global change.
    send("\x1b[D", 0.6)
    send("\x1b[B\r", 1.2, "second session", 4.0)
    pinned_after = snap("pinned_after", pinned_before)
    if pinned_after != pinned_before:
        print("---- pinned before ----\n%s\n---- pinned after ----\n%s" % (text_before, screen.text()))

    # Back to the first session: its background state survived.
    send("\x1b[D", 0.6)
    send("\r", 1.2, "first session", 4.0)
    unpinned_return = snap("unpinned_return", unpinned_after_second)

    os.write(master, b"\x1b\x1b/exit\r")
    pump(1.0)
    try: os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
    except ProcessLookupError: pass
    proc.wait()
    subprocess.run(["pkill", "-9", "-f", "--", "--runtime-dir %s" % rtdir],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    shutil.rmtree(proj, ignore_errors=True)
    shutil.rmtree(rtdir, ignore_errors=True)
    os.unlink(cfg.name)
    return {
        "pinned_before": pinned_before,
        "pinned_after": pinned_after,
        "unpinned_before": unpinned_before,
        "unpinned_after": unpinned_after,
        "unpinned_after_second": unpinned_after_second,
        "unpinned_return": unpinned_return,
    }


def main():
    time_limit(120)
    got = run()
    fails = []
    if got["unpinned_before"] == got["unpinned_after"]:
        fails.append("unpinned session did not update: %r -> %r" % (got["unpinned_before"], got["unpinned_after"]))
    if got["unpinned_after"] == got["unpinned_after_second"]:
        fails.append("unpinned session stopped following global changes: %r" % (got["unpinned_after"],))
    if got["unpinned_before"] != got["unpinned_after_second"]:
        fails.append("dark is not what it was: %r -> %r" % (got["unpinned_before"], got["unpinned_after_second"]))
    if got["pinned_before"] != got["pinned_after"]:
        fails.append("pinned session changed: %r -> %r" % (got["pinned_before"], got["pinned_after"]))
    if got["unpinned_return"] != got["unpinned_after_second"]:
        fails.append("background session lost state: %r -> %r" % (got["unpinned_after_second"], got["unpinned_return"]))
    print(got)
    if fails:
        for f in fails: print("FAIL:", f, file=sys.stderr)
        return 1
    print("pty_theme_hot_reload: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
