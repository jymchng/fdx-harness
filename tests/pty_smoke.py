#!/usr/bin/env python3
"""fdx - headless PTY smoke test.

Runs the fdx binary in a pseudo-terminal, drives a scripted session (slash
commands, agent runs, the Agents Hub, file creation with approval, change
review), reconstructs the visible screen from the ANSI stream after every
step and asserts key UI invariants.
"""
import codecs
import os, pty, sys, time, select, subprocess, tempfile, shutil, fcntl, termios, struct, signal, re, copy
from pty_trust import time_limit, trust_env

BIN = os.path.join(os.path.dirname(__file__), "..", "fdx")
COLS, ROWS = 100, 30

class Screen:
    """Minimal ANSI screen emulator: CUP, text, EL, ED."""
    def __init__(self, rows, cols):
        self.rows, self.cols = rows, cols
        self.grid = [[" "] * cols for _ in range(rows)]
        self.x = self.y = 0
        self.pending = ""    # incomplete escape sequence from the last read
        self.decoder = codecs.getincrementaldecoder("utf-8")("replace")
    def feed(self, data: bytes):
        s = self.pending + self.decoder.decode(data)      # a read can end inside a character
        self.pending = ""
        # Hold back a trailing incomplete OSC (hyperlinks can be long).
        osc = s.rfind("\x1b]")
        if osc != -1:
            rest = s[osc:]
            if "\x07" not in rest and "\x1b\\" not in rest:
                self.pending = rest
                s = s[:osc]
        # hold back a trailing incomplete escape sequence (read boundary)
        idx = s.rfind("\x1b")
        if idx != -1:
            tail = s[idx:]
            # Hold any incomplete CSI sequence, however long. A fixed-length
            # heuristic leaked the tail of long SGR color runs into the grid
            # (a stray "m" on the last line), depending on read boundaries.
            if tail == "\x1b" or re.fullmatch(r"\x1b\[[0-9;?<=>]*", tail):
                self.pending = tail
                s = s[:idx]
        i = 0
        while i < len(s):
            c = s[i]
            if c == "\x1b":
                if s.startswith("\x1b]", i):
                    bel = s.find("\x07", i + 2)
                    st = s.find("\x1b\\", i + 2)
                    ends = [e for e in (bel, st) if e != -1]
                    if not ends:
                        break
                    end = min(ends)
                    i = end + (1 if end == bel else 2)
                    continue
                m = re.match(r"\x1b\[(\d*);?(\d*)H", s[i:])
                if m:
                    self.y = max(0, int(m.group(1) or 1) - 1)
                    self.x = max(0, int(m.group(2) or 1) - 1)
                    i += m.end(); continue
                m = re.match(r"\x1b\[(\d*)K", s[i:])
                if m:
                    n = int(m.group(1) or 0)
                    if n == 0:
                        for xx in range(self.x, self.cols): self.grid[self.y][xx] = " "
                    elif n == 2:
                        for xx in range(self.cols): self.grid[self.y][xx] = " "
                    i += m.end(); continue
                m = re.match(r"\x1b\[(\d*)J", s[i:])
                if m:
                    for row in self.grid:
                        for xx in range(self.cols): row[xx] = " "
                    i += m.end(); continue
                m = re.match(r"\x1b\[\?[0-9;]*[hl]", s[i:])
                if m:
                    i += m.end(); continue
                m = re.match(r"\x1b\[[<=>]?[0-9;]*[A-Za-z]", s[i:])
                if m:
                    i += m.end(); continue
                i += 1
                continue
            if c == "\r": self.x = 0; i += 1; continue
            if c == "\n": self.y = min(self.y + 1, self.rows - 1); i += 1; continue
            if 0 <= self.y < self.rows and 0 <= self.x < self.cols:
                self.grid[self.y][self.x] = c
            self.x += 1
            if self.x >= self.cols: self.x = self.cols - 1
            i += 1
    def text(self):
        return "\n".join("".join(r).rstrip() for r in self.grid)
    def snapshot(self):
        return copy.deepcopy(self.grid)
    def contains(self, needle):
        return needle in self.text()

def run_session(steps, final_wait=1.5):
    # kill sessions leaked by a previous crashed run (same tmp prefix)
    subprocess.run(["pkill", "-9", "-f", "--", "--runtime-dir /tmp/fdx_smoke_rt_"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.3)
    proj = tempfile.mkdtemp(prefix="fdx_smoke_")
    rtdir = tempfile.mkdtemp(prefix="fdx_smoke_rt_")
    with open(os.path.join(proj, "README.md"), "w") as f:
        f.write("# sample\n\nhello world TODO\n")
    os.makedirs(os.path.join(proj, "src"))
    with open(os.path.join(proj, "src", "main.c"), "w") as f:
        f.write("#include <stdio.h>\n\nint main(void) {\n    return 0;\n}\n")

    cfg = tempfile.NamedTemporaryFile("w", suffix=".toml", delete=False)
    cfg.write("[ui]\nanimation = false\n[agent]\nmax_iterations = 40\n")
    cfg.close()

    # external-editor case (Ctrl+X Ctrl+E): the "editor" appends a marker line
    eddir = tempfile.mkdtemp(prefix="fdx_smoke_ed_")
    edpath = os.path.join(eddir, "editor.sh")
    with open(edpath, "w") as f:
        f.write("#!/bin/sh\nprintf '\\nEDITED-BY-EDITOR\\n' >> \"$1\"\n")
    os.chmod(edpath, 0o755)

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
    env = dict(os.environ, TERM="xterm-256color", FDX_PROVIDER="mock", FDX_CONFIG=cfg.name,
               FDX_RUNTIME_DIR=rtdir, FDX_TRUST_FILE=trust_env(proj, rtdir),
               VISUAL="", EDITOR=edpath,
               FDX_SESSION_BIN=os.environ.get("FDX_SESSION_BIN_OVERRIDE") or os.path.abspath(BIN + "-session"))
    p = subprocess.Popen([BIN, proj], stdin=slave, stdout=slave, stderr=slave,
                         env=env, preexec_fn=os.setsid, close_fds=True)
    os.close(slave)

    screen = Screen(ROWS, COLS)
    snaps = []
    raw = bytearray()
    time.sleep(0.6)  # let the app finish terminal setup before driving keys
    def pump(seconds):
        end = time.time() + seconds
        while time.time() < end:
            r, _, _ = select.select([master], [], [], 0.1)
            if r:
                try:
                    data = os.read(master, 65536)
                except OSError:
                    break
                if not data: break
                raw.extend(data)
                screen.feed(data)

    def wait_for(needle, extra_seconds):
        """pump until needle shows on screen (robust against slow boots)"""
        end = time.time() + extra_seconds
        while time.time() < end:
            if needle in screen.text():
                return True
            r, _, _ = select.select([master], [], [], 0.2)
            if r:
                try:
                    data = os.read(master, 65536)
                except OSError:
                    break
                if not data: break
                screen.feed(data)
        return needle in screen.text()

    # (tag -> substring that must appear; pump up to +Ns beyond the base wait)
    sync = {
        "created":    "? for shortcuts",     # open, and its turn has ended
        "permplan":    "plan mode on",
        "planblocked": "(plan mode)",
        "permmanual":  "manual mode on",
        "help":       "independent processes",
        "list":       "README.md",
        "read":       "README.md",
        "approval":   "Permission required",
        "created2":   "Created notes.txt",
        "runapproval":"Permission required",
        "ran":        "Ran `touch src`",
        "longapproval": "Do you want to proceed?",
        "hugeapproval": "Do you want to proceed?",
        "bang":       "\u23bf hi there",
        "bangpipe":   "X  Y",
        "agent2":     "session-",
        "hub2":       "2 sessions",
        "diff":       "Modified files:",
        "status":     "Session state:",
    }
    # generous budgets for steps whose content needs an approval round-trip
    budget = {"created2": 14.0, "ran": 14.0, "runapproval": 10.0,
              "longapproval": 30.0, "hugeapproval": 45.0,
              "approval": 10.0, "created": 8.0}
    rc = None
    for keys, wait, tag in steps:
        time_limit(60 + int(wait + budget.get(tag, 6.0)), "step " + tag)
        data = keys if isinstance(keys, bytes) else keys.encode()
        # In parts, reading in between: a macOS terminal takes about 1 KB of
        # input, and both sides would wait for each other to read.
        for at in range(0, len(data), 256):
            if at:
                pump(0.2)
            os.write(master, data[at:at + 256])
        pump(wait)
        if tag in sync:
            wait_for(sync[tag], budget.get(tag, 6.0))
            pump(0.4)       # the rest of that frame: macOS hands it over in small parts
        snaps.append((tag, screen.snapshot()))

    time_limit(60, "the end")
    pump(final_wait)
    snaps.append(("final", screen.snapshot()))

    # Ctrl+U kills one logical line but never the newline before it, so a
    # multiline draft (the external editor appended lines) is cleared with
    # Esc Esc, which empties the whole buffer while it has text.
    os.write(master, b"\x1b\x1b/exit\r")
    pump(1.5)
    for _ in range(50):
        if p.poll() is not None:
            rc = p.returncode
            break
        time.sleep(0.1)
    if rc is None:
        os.killpg(os.getpgid(p.pid), signal.SIGKILL)
        p.wait()
        rc = "TIMEOUT"
    snaps.append(("exit", screen.snapshot()))
    try: os.close(master)
    except OSError: pass
    # sessions survive the TUI by design (PRD Rule 2): clean them up here.
    # "--" ends pkill option parsing so the pattern may start with dashes.
    subprocess.run(["pkill", "-9", "-f", "--", "--runtime-dir %s" % rtdir],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.3)
    shutil.rmtree(proj, ignore_errors=True)
    shutil.rmtree(rtdir, ignore_errors=True)
    shutil.rmtree(eddir, ignore_errors=True)
    os.unlink(cfg.name)
    return rc, snaps, raw.decode("utf-8", "replace")

def main():
    steps = [
        ("\x0e", 0.5, "newsession"),                     # hub -> New Session screen
        ("review the project\r", 6.0, "created"),     # create session + attach + task runs
        ("/permissions mode plan\r\r", 1.5, "permplan"),
        # a write is refused by the ENGINE only if /permissions reached it
        ("create planned.txt\r\r", 4.0, "planblocked"),
        ("/permissions mode manual\r\r", 1.5, "permmanual"),
        ("/help\r", 1.5, "help"),
        ("list the files\r", 4.5, "list"),
        ("read @README.md\r\r", 4.5, "read"),
        ("create notes.txt\r\r", 3.2, "approval"),    # approval screen (over IPC)
        ("\r", 1.6, "created2"),                      # Allow once
        ("run touch src\r\r", 3.2, "runapproval"),
        ("\r", 5.0, "ran"),
        # the approval shows a command to its end, or says how much is missing
        ("run touch " + "word " * 40 + "last-word\r", 3.2, "longapproval"),
        ("\x1b", 2.0, "longdenied"),
        ("run touch " + "w" * 2500 + "\r", 4.0, "hugeapproval"),
        ("\x1b", 2.0, "hugedenied"),
        ("!echo hi there\r", 1.0, "bang"),            # shell mode: full command line
        ("!echo 'x  y' | tr xy XY; echo oops >&2\r", 1.0, "bangpipe"),
        ("\x1b[D", 0.8, "hub1"),                      # left arrow -> Agents Hub of live sessions
        ("\x0e", 0.5, "newagent"),
        ("check the todo items\r", 6.0, "agent2"),    # second independent session
        ("\x1b", 0.4, "back1"),
        ("\x1b[D", 0.8, "hub2"),
        ("\r", 1.2, "back2"),                         # attach first (has changes)
        ("/diff\r", 1.2, "diff"),                   # change review (mirrored via IPC)
        ("\r", 0.7, "diffopen"),
        ("\x1b", 0.4, "diffback"),
        ("\x15/status\r", 1.2, "status"),
        ("draft for the editor", 0.4, "drafted"),
        ("\x18\x05", 1.5, "edited"),                  # Ctrl+X Ctrl+E -> $EDITOR
    ]

    rc, snaps, raw_output = run_session(steps)
    by_tag = dict(snaps)
    def text_of(tag):
        return "\n".join("".join(r).rstrip() for r in by_tag[tag])

    failures = []
    def expect(tag, needle):
        t = text_of(tag)
        if needle not in t:
            failures.append("step %r missing %r" % (tag, needle))

    expect("newsession", "New Session")
    expect("created", "session-")
    expect("permplan", "plan mode on")
    expect("planblocked", "(plan mode)")
    expect("permmanual", "manual mode on")
    expect("help", "Sessions are independent processes")
    expect("list", "README.md")
    expect("approval", "Permission Required")
    expect("created2", "Created notes.txt")
    expect("runapproval", "Permission Required")
    expect("ran", "Ran `touch src`")
    expect("longapproval", "Do you want to proceed?")
    expect("longapproval", "last-word")
    expect("hugeapproval", "Do you want to proceed?")
    expect("hugeapproval", "more lines not shown here")
    expect("hugeapproval", "No, tell fdx what to do differently")
    expect("bang", "\u23bf hi there")
    expect("bangpipe", "X  Y")                      # quotes and pipe intact
    expect("bangpipe", "oops")                      # stderr is captured
    expect("hub1", "sessions")
    expect("hub1", "session-")
    expect("newagent", "New Session")
    expect("agent2", "session-")
    expect("hub2", "2 sessions")
    expect("diff", "Modified files:")
    expect("status", "Session state:")
    # --- Phase 4 (Claude Code UX parity) ---
    expect("created", "? for shortcuts")            # CC-style footer hint
    expect("created", "\u23fa")                      # tool block bullet
    expect("created", "\u2713")                      # completed tool marker (no result detail)
    expect("approval", "Do you want to proceed?")       # CC-style permission card
    expect("approval", "1. Yes")
    expect("approval", "don't ask again")
    expect("status", "Project:")                   # /status shows the cwd
    expect("status", "fdx_smoke")
    # --- Ctrl+X Ctrl+E external editor ---
    expect("edited", "EDITED-BY-EDITOR")           # edited text replaced the draft
    expect("edited", "draft for the editor")       # original draft preserved as prefix
    # The post-exit hint must name the session, not a freed TuiSession.
    hint = re.search(r"Resume this session with: fdx --resume ([0-9a-f]{8})\b", raw_output)
    if not hint:
        failures.append("exit hint missing or malformed: %r" % raw_output[-300:])

    print("exit code:", rc)
    for f in failures:
        print("FAIL:", f)
    if rc != 0 or failures:
        os.makedirs("/tmp/dbg", exist_ok=True)
        with open("/tmp/dbg/smoke_snaps.txt", "w") as f:
            for tag, _ in snaps:
                f.write("---- screen at %s ----\n%s\n" % (tag, text_of(tag)))
        print("(snapshots dumped)")
        # where nobody can look at that file: the first screen that is wrong
        for tag, _ in snaps:
            if any("step %r " % tag in f for f in failures):
                print("---- screen at %s ----\n%s" % (tag, text_of(tag)))
                break
        sys.exit(1)
    print("SMOKE TEST PASSED")

if __name__ == "__main__":
    main()
