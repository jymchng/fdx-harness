#!/usr/bin/env python3
"""fdx - PTY test of the "@" file picker (and "/" menu refiltering).

  python3 tests/pty_file_picker.py               # behaviour checks
  python3 tests/pty_file_picker.py --bench 50000 # keystroke latency on a big tree

Drives the real binary (override with FDX_BIN) in a throwaway project. Every
session runs on its own runtime dir and is killed by that path at the end."""
import os, pty, re, sys, time, select, subprocess, tempfile, shutil, fcntl, termios, struct, signal, statistics

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from visual_capture import StreamScreen
from pty_trust import time_limit, trust_env

BIN = os.path.abspath(os.environ.get("FDX_BIN", os.path.join(HERE, "..", "fdx")))
COLS, ROWS = 100, 30


class App:
    def __init__(self, proj):
        self.rt = tempfile.mkdtemp(prefix="fdx_pick_rt_")
        self.cfg = os.path.join(self.rt, "cfg.toml")
        with open(self.cfg, "w") as f:
            f.write("[ui]\nanimation = false\n")
        self.fd, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
        env = dict(os.environ, TERM="xterm-256color", FDX_PROVIDER="mock", FDX_START_VIEW="agents", FDX_CONFIG=self.cfg,
                   HOME=self.rt, FDX_RUNTIME_DIR=self.rt, FDX_TRUST_FILE=trust_env(proj, self.rt),
                   FDX_SESSION_BIN=BIN + "-session")
        self.p = subprocess.Popen([BIN, proj], stdin=slave, stdout=slave, stderr=slave,
                                  env=env, preexec_fn=os.setsid, close_fds=True)
        os.close(slave)
        self.scr = StreamScreen(ROWS, COLS)

    def pump(self, sec):
        if select.select([self.fd], [], [], sec)[0]:
            try:
                self.scr.feed(os.read(self.fd, 65536))
            except OSError:
                pass

    def wait(self, cond, sec=10.0):
        end = time.time() + sec
        while time.time() < end:
            if cond(self.scr.text()):
                return True
            self.pump(0.02)
        return cond(self.scr.text())

    def send(self, keys, settle=0.35):
        os.write(self.fd, keys.encode())
        end = time.time() + settle
        while time.time() < end:
            self.pump(0.05)

    def paste(self, text, settle=0.6):
        """bracketed paste, as a terminal delivers clipboard content"""
        self.send("\x1b[200~" + text + "\x1b[201~", settle)

    def open_session(self):
        assert self.wait(lambda t: "a new session" in t), "hub"
        time.sleep(0.3)
        self.send("\x0e", 0.5)
        self.send("hello\r")
        assert self.wait(lambda t: "Anything else becomes a plan" in t, 25), self.scr.text()
        assert self.wait(lambda t: "esc to interrupt" not in t, 25), "idle"
        self.send("", 0.5)

    def input_line(self):
        rows = [l for l in self.scr.text().split("\n")]
        rules = [i for i, l in enumerate(rows) if l.startswith("─" * 20)]
        line = rows[rules[-2] + 1].rstrip() if len(rules) >= 2 else ""
        # An empty prompt shows a dim "Try ..." hint after the caret. It is
        # a placeholder, not typed input, so report the logical empty line.
        if line.startswith('❯ Try "how does '):
            return "❯"
        return line

    def close(self):
        for sig in (signal.SIGTERM, signal.SIGKILL):
            if self.p.poll() is None:
                self.p.send_signal(sig)
                try:
                    self.p.wait(2)
                except subprocess.TimeoutExpired:
                    pass
        os.close(self.fd)
        subprocess.run(["pkill", "-9", "-f", "--", self.rt], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
        time.sleep(0.2)
        shutil.rmtree(self.rt, ignore_errors=True)


def write(path, text="x\n"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def git(proj, *args):
    subprocess.run(["git", "-C", proj, "-c", "user.name=t", "-c", "user.email=t@example.invalid"]
                   + list(args), check=True, stdout=subprocess.DEVNULL)


def behaviour():
    time_limit(240)
    proj = tempfile.mkdtemp(prefix="fdx_pick_")
    for i in range(1, 301):
        write("%s/lib/mod_%d.txt" % (proj, i))
    write(proj + "/src/zeta_main.c")
    write(proj + "/docs/my notes.txt")
    write(proj + "/.gitignore", "secret_*\n")
    write(proj + "/secret_zeta.log")
    git(proj, "init", "-q")
    git(proj, "add", "src", ".gitignore")
    fails = []

    def query_of(t):
        if "reverse-search" not in t:
            return None
        return t.split("reverse-search", 1)[1].split(":", 1)[1].split("(")[0].strip()

    def check(name, ok, app):
        print(("ok   " if ok else "FAIL ") + name)
        if not ok:
            fails.append(name)
            print(app.scr.text())

    app = App(proj)
    try:
        app.open_session()
        app.send("@")
        check("@ lists files with the true total",
              app.wait(lambda t: "lib/mod_1.txt" in t and "290 more" in t, 5), app)
        app.send("zeta")
        check("@zeta offers src/zeta_main.c",
              app.wait(lambda t: "❯ + src/zeta_main.c" in t, 3), app)
        check("gitignored file is not offered", "secret_zeta" not in app.scr.text(), app)
        app.send("\x7f\x7f\x7f\x7f")
        check("Backspace restores the wider list",
              app.wait(lambda t: "lib/mod_1.txt" in t and "290 more" in t, 3), app)
        app.send("zmain")
        check("subsequence @zmain matches",
              app.wait(lambda t: "❯ + src/zeta_main.c" in t, 3), app)
        app.send("qq")
        check("no match is stated", app.wait(lambda t: "no matching files" in t, 3), app)
        app.send("\x7f\x7f")
        check("Backspace recovers from no match",
              app.wait(lambda t: "❯ + src/zeta_main.c" in t, 3), app)
        app.send("\t")
        check("Tab inserts the path", app.input_line() == "❯ @src/zeta_main.c", app)

        app.send("\x15")
        app.send("@lib")
        app.send("\t")
        check("Tab completes the common path prefix",
              app.wait(lambda t: app.input_line() == "❯ @lib/" and "lib/mod_1.txt" in t, 3), app)

        app.send("\x15")
        app.send("open @notes")
        check("@ works mid-prompt", app.wait(lambda t: "❯ + docs/my notes.txt" in t, 3), app)
        app.send("\t")
        check("a path with a space is quoted",
              app.input_line() == '❯ open @"docs/my notes.txt"', app)

        app.send("\x15")
        write(proj + "/src/later.c")
        app.send("@later")
        check("a file created after the first index is found",
              app.wait(lambda t: "❯ + src/later.c" in t, 5), app)
        app.send("\x15")
        app.send("@")
        app.wait(lambda t: "src/" in t, 3)
        app.paste("zeta")
        check("paste feeds the open @ menu",
              app.wait(lambda t: "@zeta" in app.input_line() and "src/zeta_main.c" in t, 3), app)
        app.send("\x1b")
        app.send("\x15")

        app.send("/")
        app.wait(lambda t: "/help" in t, 3)
        app.paste("help")
        check("paste feeds the open / menu",
              app.wait(lambda t: app.input_line().startswith("❯ /help"), 3), app)
        app.send("\x1b")
        app.send("\x15")

        app.send("\x12")                            # Ctrl+R reverse search
        app.wait(lambda t: "reverse-search" in t, 3)
        app.paste("hello")
        check("paste feeds reverse search",
              app.wait(lambda t: "reverse-search" in t and ": hello" in t, 3), app)
        app.send("\x1b")

        # transcript export: `[` dumps to scrollback, Enter returns to the UI
        app.send("\x0f")                        # Ctrl+O transcript
        app.send("[")
        check("[ dumps the transcript to scrollback",
              app.wait(lambda t: "-- end of transcript" in t, 3), app)
        app.send("\r")                          # back to the UI
        check("Enter returns from the transcript dump",
              app.wait(lambda t: "❯ " in t, 3), app)
        app.send("\x0f")                        # close the transcript
        # Shift+Enter inserts a newline in both terminal encodings
        def two_lines(t):
            rows = t.split("\n")
            a = [i for i, l in enumerate(rows) if "first" in l]
            b = [i for i, l in enumerate(rows) if "second" in l]
            return bool(a) and bool(b) and b[0] > a[0]
        app.send("\x15")
        app.send("first")
        app.send("\x1b[13;2u")                      # kitty keyboard protocol
        app.send("second")
        check("kitty Shift+Enter inserts a newline", app.wait(two_lines, 3), app)
        app.send("\x15")
        app.send("first")
        app.send("\x1b[27;2;13~")                   # xterm modifyOtherKeys
        app.send("second")
        check("modifyOtherKeys Shift+Enter inserts a newline", app.wait(two_lines, 3), app)
        app.send("\x1b"); app.send("\x1b")          # Esc Esc clears the multiline draft

        app.send("open @nosuch.txt")
        app.send("\r")
        check("Enter submits when nothing matches",
              app.wait(lambda t: "❯ open @nosuch.txt" in t and app.input_line() == "❯", 5), app)
        app.wait(lambda t: "esc to interrupt" not in t, 20)
        app.send("", 1.0)

        app.send("/hel")
        check("/hel narrows", "/help" in app.scr.text() and "/clear" not in app.scr.text(), app)
        app.send("\x7f\x7f\x7f")
        # The first window is now full of the many registered commands, so
        # assert that the 5-row menu filled up again instead of naming rows.
        check("Backspace widens the command menu",
              app.wait(lambda t: len(re.findall(r"(?m)^  [❯ ] /\S+ {3,}\S", t)) >= 4, 3), app)
        # the window is 5 rows: keep scrolling until /help enters it (the
        # exact number depends on how many commands exist, so a fixed count
        # breaks every time a command is added)
        scrolled = False
        for _ in range(60):
            app.send("\x1b[B")                     # Down: 5-row window scrolls
            if "/help" in app.scr.text():
                scrolled = True
                break
        check("the 5-row command window scrolls to /help", scrolled and
              app.wait(lambda t: "/help" in t, 3), app)
        app.send("\x15")
        app.send("\x1b")                        # close the menu first
        app.send("/hx")
        app.send("\x7f")
        check("Backspace after a command typo reopens the menu",
              app.wait(lambda t: "❯ /help" in t, 5), app)

        app.send("\x15")
        app.send("/he")
        app.send("\x17")                        # Ctrl+W in the command menu
        check("Ctrl+W edits the command menu input",
              app.wait(lambda t: app.input_line() == "❯", 3), app)
        app.send("\x15")
        app.send("\x1b")                        # close the command menu

        app.send("\x12")                        # Ctrl+R reverse search
        app.send("hello")
        app.send("\x17")                        # Ctrl+W kills the query word
        check("Ctrl+W edits the search query",
              app.wait(lambda t: query_of(t) == "", 3), app)
        app.send("\x19")                        # Ctrl+Y restores it
        check("Ctrl+Y restores the search query",
              app.wait(lambda t: query_of(t) == "hello", 3), app)
        app.send("\x1b")

        # /recap summarizes the conversation
        app.send("/recap\r")
        check("/recap summarizes the conversation",
              app.wait(lambda t: "Recap ·" in t, 3), app)

        # /init asks the model (what it asks for: test_tool_search.py init). The
        # simulated one wants to run something then, which gets a no.
        app.send("/init\r")
        check("/init asks the model",
              app.wait(lambda t: "write a CLAUDE.md in its top folder" in t or "proceed?" in t, 5), app)
        for _ in range(20):
            if "proceed?" in app.scr.text():
                app.send("\x1b")
            elif "esc to interrupt" not in app.scr.text():
                break
            app.send("", 0.5)
        check("/init writes no file by itself", not os.path.exists(os.path.join(proj, "CLAUDE.md")), app)

        # /cd moves the TUI's project directory (last: it changes the index)
        app.send("\x15")
        app.send("/cd /usr\r")
        check("/cd moves the project directory",
              app.wait(lambda t: "Now working in /usr" in t, 3), app)
        app.send("/cd\r")
        check("/cd reports the current project",
              app.wait(lambda t: "Project: /usr" in t, 3), app)
        app.send("/cd /nonexistent-fdx-dir\r")
        check("/cd rejects a missing directory",
              app.wait(lambda t: "Not a directory" in t, 3), app)
    finally:
        app.close()
        shutil.rmtree(proj, ignore_errors=True)
    print("FILE PICKER TEST " + ("FAILED (%d)" % len(fails) if fails else "PASSED"))
    return 1 if fails else 0


def bench(n, use_git):
    proj = tempfile.mkdtemp(prefix="fdx_pick_")
    for i in range(n - 1):
        d = "%s/pkg%02d/mod%02d" % (proj, i % 60, i // 60 % 40)
        if i < 2400:
            os.makedirs(d, exist_ok=True)
        open("%s/component_%d.c" % (d, i), "w").close()
    write(proj + "/zz/zeta_main.c")
    if use_git:
        git(proj, "init", "-q")
        git(proj, "add", ".")
    app = App(proj)

    def key(ch, want):
        """ms from the key press to its echo on the input line"""
        t = time.perf_counter()
        os.write(app.fd, ch.encode())
        while app.input_line() != want:
            app.pump(0.5)
            if time.perf_counter() - t > 10:
                raise SystemExit("no echo for %r\n%s" % (ch, app.scr.text()))
        return (time.perf_counter() - t) * 1e3

    try:
        app.open_session()
        t = time.perf_counter()
        first = key("@", "❯ @")
        app.wait(lambda s: "more" in s.split("─" * 20)[0], 20)
        print("%d files, git=%d: first @ echo %.1f ms, list shown after %.0f ms" % (
            n, use_git, first, (time.perf_counter() - t) * 1e3))
        opens, keys = [], []
        for word in ["component_4", "zeta", "cmpt99", "pkg07/m", "zzzz"] * 4:
            app.send("\x1b", 0.3)
            app.send("\x15", 0.3)
            time.sleep(0.3)
            opens.append(key("@", "❯ @"))
            for i in range(len(word)):
                keys.append(key(word[i], "❯ @" + word[:i + 1]))
                app.send("", 0.06)
        for name, v in (("@ open", opens), ("filter key", keys)):
            v.sort()
            print("  %-10s n=%d p50=%.1f p95=%.1f max=%.1f ms, over 20 ms: %d" % (
                name, len(v), statistics.median(v), v[int(len(v) * .95)], v[-1],
                sum(x > 20 for x in v)))
        with open("/proc/%d/status" % app.p.pid) as f:
            print("  " + " ".join(l.split(":")[0] + l.split(":")[1].rstrip().replace("\t", " ")
                                  for l in f if l.startswith(("VmHWM", "VmRSS"))))
    finally:
        app.close()
        shutil.rmtree(proj, ignore_errors=True)
    return 0


if __name__ == "__main__":
    if "--bench" in sys.argv:
        n = int(sys.argv[sys.argv.index("--bench") + 1])
        sys.exit(bench(n, 1) or bench(n, 0))
    sys.exit(behaviour())
