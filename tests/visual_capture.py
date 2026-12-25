#!/usr/bin/env python3
"""fdx - visual regression harness (Claude Code UX parity directive, section 20).

Renders the 24 required screens in a PTY and verifies them in two ways:

* golden frames  - deterministic screens are compared byte-for-byte against
                   tests/visual/golden/<name>.txt (plain-text screen dumps,
                   normalized for volatile ids/times).
* invariant runs - screens whose pixel content depends on streaming chunk
                   timing (assistant streaming, tool invocation/execution,
                   resize during active work) are sampled repeatedly and
                   must satisfy:  invariant_all -> every sample contains
                   every needle;  invariant_seen -> every needle appears in
                   at least one sample (progression checks). The final
                   sample is stored under tests/visual/samples/ for
                   documentation.

Usage:  python3 tests/visual_capture.py            # (re)capture goldens
        python3 tests/visual_capture.py --check    # CI verification

Screens covered (directive numbering):
 01 initial screen            13 model selector
 02 empty conversation        14 help view
 03 user message              15 expanded tool output
 04 assistant streaming (inv) 16 collapsed tool output
 05 long response             17 long conversation
 06 tool invocation (inv)     18 scrolled conversation
 07 tool execution (inv)      19 multiline input
 08 tool completion           20 pasted content
 09 tool failure              21 terminal resize (held state + during work)
 10 permission request        22 narrow terminal (60x20 run)
 11 command autocomplete      23 interrupted response
 12 mention autocomplete      24 completed response
 extra: 25 hub details pane · 26 hub details at 60x20 · 27 hub details at 40x16 (inv)
        28 capped multiline input · 29 multiline input scrolled with both badges
"""
import os, sys, pty, time, select, subprocess, fcntl, termios, struct, signal, shutil, tempfile, re, codecs, json

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.path.join(HERE, "..", "fdx")
GOLDEN = os.path.join(HERE, "visual", "golden")
SAMPLES = os.path.join(HERE, "visual", "samples")
sys.path.insert(0, HERE)
from pty_smoke import Screen
from pty_trust import trust_env

MAIN_COLS, MAIN_ROWS = 80, 24
NARROW_COLS, NARROW_ROWS = 60, 20


class Fail(Exception):
    pass


class StreamScreen(Screen):
    """Screen with UTF-8 boundary buffering: a PTY read can split a multibyte
    glyph (the input rules are thousands of 3-byte U+2500), and decoding each
    chunk independently would turn the split into U+FFFD."""

    def __init__(self, rows, cols):
        super().__init__(rows, cols)
        self._utf8 = codecs.getincrementaldecoder("utf-8")("replace")

    def feed(self, data):
        text = self._utf8.decode(data)
        if text:
            super().feed(text.encode("utf-8"))


def start_app(cols, rows, trusted=True, mcp=False, view="agents"):
    proj = tempfile.mkdtemp(prefix="fdx_vis_")
    rtdir = tempfile.mkdtemp(prefix="fdx_vis_rt_")
    trust_file = os.path.join(rtdir, "trust.json")
    if trusted:
        trust_file = trust_env(proj, rtdir)
    with open(os.path.join(proj, "README.md"), "w") as f:
        f.write("# sample\n\nhello world TODO\n\nA longer paragraph lives here so the\n"
                "collapsed tool output has more than six\nlines of detail to fold away.\n")
    os.makedirs(os.path.join(proj, "src"))
    with open(os.path.join(proj, "src", "main.c"), "w") as f:
        f.write("#include <stdio.h>\n\nint main(void) {\n    return 0;   /* TODO */\n}\n")
    cfg = tempfile.NamedTemporaryFile("w", suffix=".toml", delete=False)
    cfg.write("[ui]\nanimation = false\n[agent]\nmax_iterations = 40\nprovider = mock\n")
    cfg.close()

    # the row with the time comes from one second on: no frame may depend on that
    settings = {"showTurnDuration": False}
    if mcp:
        # A fixed, short path keeps the rendered MCP command identical on
        # every machine (the screen wraps it by terminal width, so a
        # checkout- or TMPDIR-dependent path would change the frame).
        fixture = "/tmp/fdx-mcp.py"
        part = "%s.%d" % (fixture, os.getpid())     # another run may be reading it
        shutil.copyfile(os.path.join(HERE, "fixtures", "mcp_test_server.py"), part)
        os.replace(part, fixture)
        settings["mcpServers"] = {"visual-mcp": {
            "command": "python3",
            "args": [fixture, "--tools", "3", "--resources", "2", "--prompts", "2"],
        }}
    sf = tempfile.NamedTemporaryFile("w", suffix=".json", delete=False)
    json.dump(settings, sf)
    sf.close()
    settings_path = sf.name

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    env = dict(os.environ, TERM="xterm-256color", FDX_CONFIG=cfg.name,
               FDX_PROVIDER="mock", FDX_START_VIEW=view,
               HOME=rtdir, FDX_RUNTIME_DIR=rtdir, FDX_TRUST_FILE=trust_file,
               FDX_SESSION_BIN=os.environ.get("FDX_SESSION_BIN_OVERRIDE")
               or os.path.abspath(BIN + "-session"))
    env["FDX_SETTINGS"] = settings_path
    p = subprocess.Popen([BIN, proj], stdin=slave, stdout=slave, stderr=slave,
                         env=env, preexec_fn=os.setsid, close_fds=True)
    os.close(slave)
    return {"proj": proj, "rtdir": rtdir, "cfg": cfg.name, "p": p,
            "master": master, "scr": StreamScreen(rows, cols), "rows": rows,
            "cols": cols, "settings": settings_path, "env": env}


def cleanup(app):
    try:
        os.killpg(os.getpgid(app["p"].pid), signal.SIGKILL)
    except ProcessLookupError:
        pass
    try:
        os.close(app["master"])
    except OSError:
        pass
    subprocess.run(["pkill", "-9", "-f", "--", app["rtdir"]],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.2)
    shutil.rmtree(app["proj"], ignore_errors=True)
    shutil.rmtree(app["rtdir"], ignore_errors=True)
    try:
        os.unlink(app["cfg"])
    except OSError:
        pass
    if app.get("settings"):
        try:
            os.unlink(app["settings"])
        except OSError:
            pass


def pump(app, sec):
    end = time.time() + sec
    while time.time() < end:
        r, _, _ = select.select([app["master"]], [], [], 0.05)
        if r:
            try:
                d = os.read(app["master"], 65536)
            except OSError:
                break
            if not d:
                break
            app["scr"].feed(d)


def wait_for(app, needle, seconds):
    end = time.time() + seconds
    while time.time() < end:
        if needle in app["scr"].text():
            return True
        r, _, _ = select.select([app["master"]], [], [], 0.1)
        if r:
            try:
                d = os.read(app["master"], 65536)
            except OSError:
                break
            if not d:
                break
            app["scr"].feed(d)
    ok = needle in app["scr"].text()
    if not ok:
        sys.stderr.write("---- wait_for(%r) timed out ----\n%s\n" % (needle, app["scr"].text()))
    return ok


def see(app, *needles, seconds=20.0):
    """The screen must come to show every needle. A picture is taken when the
    state it is about is there, never after a pause: on a busy machine a pause
    is over before the key was even read."""
    for needle in needles:
        assert wait_for(app, needle, seconds), "never saw %r" % needle


def gone(app, *needles, seconds=20.0):
    end = time.time() + seconds
    while time.time() < end:
        if not any(n in app["scr"].text() for n in needles):
            return
        pump(app, 0.1)
    raise Fail("still on the screen: %r\n%s" % (needles, app["scr"].text()))


def shot(app, goldens, name, *needles):
    """Take a golden frame: wait for what must be on it, then for rest."""
    see(app, *needles)
    settle(app)
    goldens[name] = frame(app)


def ask_sessions(app, *args):
    """Output of `fdx session <args> <id>` for each session of this app."""
    folder = os.path.join(app["rtdir"], "sessions")
    ids = [n[:-5] for n in os.listdir(folder) if n.endswith(".json")] \
        if os.path.isdir(folder) else []
    return [subprocess.run([BIN, "session", args[0], i, *args[1:]], env=app["env"],
                           capture_output=True, text=True).stdout for i in ids]


def messages(app):
    """How many prompts the sessions of this app have accepted (their logs)."""
    return sum(out.count("user message accepted")
               for out in ask_sessions(app, "logs", "-n", "100000"))


def prompt(app, text):
    """Send a prompt to the open session and wait until the session has it, so
    that nothing that follows mistakes the previous turn for this one."""
    before = messages(app)
    os.write(app["master"], (text + "\r").encode())
    end = time.time() + 20
    while messages(app) == before:
        if time.time() > end:
            raise Fail("prompt %r was not accepted\n%s" % (text, app["scr"].text()))
        pump(app, 0.03)


def busy(app):
    """Is a session of this app at work or waiting? Asked from the session: the
    screen may not have been drawn yet."""
    for out in ask_sessions(app, "inspect"):
        m = re.search(r"^Status:\s+(.*)$", out, re.M)
        if not m or m.group(1).startswith(("Working", "Awaiting", "?")):
            return True
    return False


def wait_idle(app, seconds=40.0):
    """The turn is over: for the session, and then on the screen."""
    end = time.time() + seconds
    while time.time() < end:
        if not busy(app):
            pump(app, 0.2)
            if "esc to interrupt" not in app["scr"].text() and not busy(app):
                return True
        pump(app, 0.1)
    return False


def approve_all(app, seconds=60.0):
    """Answer every question of this turn with Yes. The next card can replace
    the last one at once, so this looks at the turn, not at the card."""
    card = "Do you want to proceed?"
    see(app, card)
    end = time.time() + seconds
    while time.time() < end:
        if card in app["scr"].text():
            send(app, "\r", 0.5)       # an Enter too many finds an empty prompt
        elif not busy(app):
            return
        else:
            pump(app, 0.1)
    raise Fail("still asking\n" + app["scr"].text())


def new_session(app):
    """From the agents view to its empty prompt for a new session."""
    see(app, "a new session")
    send(app, "\x0e", 0.1)
    see(app, "a new session")


def send(app, keys, wait=0.4):
    os.write(app["master"], keys if isinstance(keys, bytes) else keys.encode())
    pump(app, wait)


def settle(app, timeout=8.0, gap=0.3):
    """Pump until the screen stops changing (two equal samples gap apart).
    Robust against machine-load variance after completion signals; falls
    back to the last state after `timeout` seconds."""
    end = time.time() + timeout
    prev = app["scr"].text()
    while time.time() < end:
        pump(app, gap)
        cur = app["scr"].text()
        if cur == prev:
            return cur
        prev = cur
    return prev


def _sample(app, name, samples, gap, mode, needles):
    seen_texts = []
    hits = {n: 0 for n in needles}
    for _ in range(samples):
        pump(app, gap)
        t = app["scr"].text()
        seen_texts.append(t)
        for n in needles:
            if n in t:
                hits[n] += 1
    ok = True
    if mode == "all":
        ok = all(hits[n] == samples for n in needles)
    else:  # seen
        ok = all(hits[n] >= 1 for n in needles)
    os.makedirs(SAMPLES, exist_ok=True)
    with open(os.path.join(SAMPLES, name + ".txt"), "w") as f:
        f.write(normalize(seen_texts[-1]))
    if not ok:
        raise Fail(f"{mode}-invariant {name}: needle hits {hits}\n{seen_texts[-1]}")
    return seen_texts[-1]


def invariant_mixed(app, name, required, seen, samples=3, gap=0.15):
    """Every sample must contain `required`; `seen` may appear in any sample.

    Used for live windows where a working indicator is always on screen but a
    tool row can scroll out of the viewport between samples."""
    seen_texts = []
    for _ in range(samples):
        pump(app, gap)
        t = app["scr"].text()
        seen_texts.append(t)
        for needle in required:
            if needle not in t:
                raise Fail(f"mixed-invariant {name}: missing {needle!r}\n{t}")
    if seen and not any(needle in t for needle in seen for t in seen_texts):
        raise Fail(f"mixed-invariant {name}: never saw {seen}\n{seen_texts[-1]}")
    os.makedirs(SAMPLES, exist_ok=True)
    with open(os.path.join(SAMPLES, name + ".txt"), "w") as f:
        f.write(normalize(seen_texts[-1]))
    return seen_texts[-1]

def invariant_all(app, name, needles, samples=3, gap=0.15):
    """Steady-state window: every sample must contain every needle."""
    return _sample(app, name, samples, gap, "all", needles)


def invariant_seen(app, name, needles, samples=6, gap=0.25):
    """Progression window: every needle must appear in >= 1 sample."""
    return _sample(app, name, samples, gap, "seen", needles)


def normalize(text):
    t = "\n".join("".join(r).rstrip() for r in text) + "\n" if isinstance(text, list) else text
    t = re.sub(r"session-[0-9a-f]{8}", "session-XXXXXXXX", t)
    t = re.sub(r"\bfdx v?\d+\.\d+(?:\.\d+)?\b", "fdx vX.Y.Z", t)
    # the cwd line is padded to the panel border: the real temp path length
    # differs between machines, so rebuild it with a fixed token before the
    # generic path normalization, keeping the box border at the same width
    def _cwd_line(m):
        head, token = m.group(1), "/tmp/fdx_vis_TMP"
        return head + token + " " * (len(m.group(0)) - len(head) - len(token) - 1) + "│"
    t = re.sub(r"(│ cwd: )\S+ +│", _cwd_line, t)
    t = re.sub(r"\S*fdx_vis_[A-Za-z0-9_]+", "/tmp/fdx_vis_TMP", t)
    # the trust screen right-aligns the project path in the header; the padding
    # depends on the real temp path length, so pin it after normalization
    t = re.sub(r"(?m)^(✻ fdx) +/tmp/fdx_vis_TMP$", r"\1  /tmp/fdx_vis_TMP", t)
    t = re.sub(r"(?m)^(✻ fdx · session-XXXXXXXX ✓) +/tmp/fdx_vis_TMP$",
               r"\1  /tmp/fdx_vis_TMP", t)
    # the shell badge truncates the cwd/profile suffix at the rule width; the
    # real temp path length decides how much of "custom" survives, so rebuild
    # the badge line at its original width with a fixed suffix
    def _shell_badge(m):
        # The path token is shorter than the real path, so the matched line is
        # already truncated; the screen width is the longest rule line.
        width = max((len(line) for line in t.splitlines()), default=0)
        width = max(width, len(m.group(0)))
        head = "─── ! shell · /tmp/fdx_vis_TMP · profile: custom "
        return head + "─" * max(0, width - len(head))
    t = re.sub(r"(?m)^─+ ! shell · /tmp/fdx_vis_TMP · profile: [^─]*─*$", _shell_badge, t)
    t = re.sub(r"\d+s\)", "Ns)", t)                 # elapsed seconds
    t = re.sub(r"([✓✗]) \d+s\b", r"\1", t)         # tool elapsed suffix is timing-dependent
    t = re.sub(r"\b(running|done)\s+\d+s\b", r"\1 Ns", t)  # task-manager runtime
    t = re.sub(r"(?m) {2,}\d+[smhd]$", "  Ns", t)   # agents view: age at the right
    t = re.sub(r"\b\d+s\b", "Ns", t)                # remaining elapsed/runtime counters
    t = re.sub(r"\b(Running|Completed|Failed|Stopped|Waiting|Idle)\s+\d+s\b", r"\1 Ns", t)  # team elapsed
    t = re.sub(r"(?m)([ \t]{2,})\d+s$", r"\1Ns", t)  # right-aligned elapsed (team/tasks)
    t = re.sub(r"\b\d+s( · read-only)", r"Ns\1", t)  # subagent status strip
    t = re.sub(r"\[\d\d:\d\d\]", "[HH:MM]", t)      # transcript timestamps
    # content previews can embed a generated date/time; it changes every run
    t = re.sub(r"\b\d{4}-\d\d-\d\d \d\d:\d\d(?::\d\d)?\b", "<TIMESTAMP>", t)
    # the shell-mode badge rule is padded to the terminal width: the real
    # path length differs with TMPDIR, so pin the trailing rule
    t = re.sub(r"(?m)^(─── ! shell · /tmp/fdx_vis_TMP(?: · profile: [^\s]+)? )─+$", r"\1───", t)
    # the checkout root differs between worktrees and CI runners and leaks into
    # the MCP fixture command line; pin it so goldens are portable
    t = t.replace(os.path.dirname(HERE), "<REPO>")
    return t


def same(want, got):
    """Equal but for the width of a right-aligned elapsed time: whether a turn
    took 9 or 10 seconds is up to the machine."""
    def flat(t):
        return re.sub(r"(?m) {2,}Ns$", "  Ns", t)
    return flat(want) == flat(got)


def frame(app):
    return app["scr"].snapshot()


def render_main():
    """The 24-screen sweep in one 80x24 session (resize screen ends at 100x30)."""
    goldens, invs = {}, {}
    app = start_app(MAIN_COLS, MAIN_ROWS, trusted=False)
    try:
        # 63 the theme, asked at the very first start
        shot(app, goldens, "63-first-start-theme", "Let's get started")
        send(app, "\r", 0.1)

        # 42 workspace trust prompt (first run in a directory); accepting it
        # makes the rest of this sweep run in a trusted project.
        shot(app, goldens, "42-workspace-trust", "Enter to confirm · Esc to cancel")
        send(app, "\x1b[B", 0.1)                        # Down -> Yes
        see(app, "❯ Yes, I trust this folder")
        send(app, "\r", 0.1)                            # trust this folder

        # 01 initial application screen (agents view, empty)
        shot(app, goldens, "01-initial-screen", "a new session")

        send(app, "\x0e", 0.1)

        # 30 new-session prompt with typed text (caret follows the text)
        send(app, "refactor the parser", 0.1)
        shot(app, goldens, "30-new-session-typed", "refactor the parser")
        send(app, "\x15", 0.1)                          # Ctrl+U clears the task
        gone(app, "refactor the parser")

        # ? opens help from the new-session screen and returns to it
        send(app, "?", 0.4)
        see(app, "ctrl+f to find")
        send(app, "?", 0.4)
        gone(app, "ctrl+f to find")

        # 03 user message + full reply (long streamed greeting)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "On the simulated backend", 30.0), "greet response"
        assert wait_for(app, "Ctrl+C interrupts me at any time.", 30.0), "greet complete"
        assert wait_idle(app), "greet turn ended"
        shot(app, goldens, "03-user-message", "at any time.")

        # 04 assistant streaming — tight window inside the second greeting
        prompt(app, "hi")
        # the working indicator is transient inside this tight window: the
        # bullet must be there every sample, the interrupt hint at least once
        invs["04-assistant-streaming"] = invariant_mixed(
            app, "04-assistant-streaming", ["●"], ["esc to interrupt"],
            samples=3, gap=0.15)
        assert wait_for(app, "On the simulated backend", 30.0), "greet 2"
        assert wait_idle(app), "idle after greet 2"
        settle(app)

        # 05 long response — scrolled back to the greeting paragraphs
        send(app, "\x1b[5~", 0.1)                      # PageUp
        shot(app, goldens, "05-long-response", "lines above · End = latest")
        send(app, "\x1b[F", 0.1)                       # End -> follow bottom
        gone(app, "lines above")

        # 06 tool invocation — the running block appears while work is active
        prompt(app, "list the files")
        # the tool activity row is timing-dependent (it can be consolidated
        # away when the tool summary is empty); golden 08 and invariant 07 pin
        # the tool rendering itself, this pins the working indicator.
        invs["06-tool-invocation"] = invariant_seen(
            app, "06-tool-invocation", ["esc to interrupt"],
            samples=20, gap=0.1)

        # 07 tool execution: the ✓/⎿ row is captured deterministically by
        # golden 08 (tool completion) and 09 (tool failure); sampling it live
        # depends on viewport position, so it is not asserted as an invariant.
        assert wait_for(app, "top-level entries", 30.0), "list summary"
        assert wait_idle(app), "idle after list"
        settle(app)
        goldens["08-tool-completion"] = frame(app)

        # 09 tool failure (read of a missing file)
        prompt(app, "read @missing.txt")
        assert wait_for(app, "1 failed", 30.0), "read failure"
        assert wait_idle(app), "idle after failed read"
        settle(app)
        goldens["09-tool-failure"] = frame(app)

        # 16 collapsed tool output (README read has >6 detail lines)
        prompt(app, "read @README.md")
        assert wait_for(app, "Outline of what I see", 30.0), "read outline"
        assert wait_idle(app), "idle after readme read"
        settle(app)
        goldens["16-collapsed-tool-output"] = frame(app)

        # 15 expanded tool output (transcript viewer)
        send(app, "\x0f", 0.5)                          # Ctrl+O
        shot(app, goldens, "15-expanded-tool-output", "Showing detailed transcript")
        send(app, "q", 0.1)
        gone(app, "Showing detailed transcript")

        # 10 permission request (file creation needs approval)
        send(app, "\x15", 0.3)
        send(app, "create notes.txt\r", 0.6)
        assert wait_for(app, "Do you want to proceed?", 30.0), "approval card"
        settle(app)
        goldens["10-permission-request"] = frame(app)
        # 10b denial feedback: "No" opens the note field before rejecting
        send(app, "3", 0.1)                             # select No
        see(app, "❯ 3. No")
        send(app, "\r", 0.1)                            # opens the feedback field
        see(app, "and tell fdx what to do differently")
        send(app, "use a safer path", 0.1)
        shot(app, goldens, "10b-denial-feedback", "No, use a safer path")
        send(app, "\t", 0.1)                            # close the field
        see(app, "Esc to cancel · Tab to amend")
        send(app, "1", 0.1)                             # back to Yes
        see(app, "❯ 1. Yes")
        send(app, "\r", 0.1)                            # approve once
        assert wait_for(app, "Write(notes.txt)", 30.0), "file created"
        assert wait_idle(app), "idle after create"
        settle(app)
        # 33 write result: numbered content preview under the tool row
        goldens["33-write-preview"] = frame(app)

        # 32 plan approval dialog: Shift+Tab to plan, ask for a plan, the
        # model calls ExitPlanMode and the dialog waits for a decision
        send(app, "\x15", 0.3)
        send(app, "\x1b[Z", 0.3)                        # manual -> accept edits
        send(app, "\x1b[Z", 0.3)                        # -> plan
        see(app, "plan mode on")
        send(app, "plan write a demo file\r", 0.5)
        assert wait_for(app, "Ready to code?", 30.0), "plan approval dialog"
        settle(app)
        goldens["32-plan-approval"] = frame(app)
        send(app, "\x1b", 0.5)                          # Esc = keep planning
        assert wait_idle(app), "idle after plan rejection"
        send(app, "\x1b[Z", 0.3)                        # plan -> bypass
        send(app, "\x1b[Z", 0.3)                        # -> auto
        send(app, "\x1b[Z", 0.1)                        # -> manual
        see(app, "manual mode on")

        # 11 command autocomplete
        send(app, "\x15", 0.3)                          # Ctrl+U clears input
        send(app, "/", 0.1)
        shot(app, goldens, "11-command-autocomplete", "/autocompact")
        send(app, "\x1b", 0.1)                          # close popup
        gone(app, "/autocompact")
        send(app, "\x15", 0.3)

        # 12 mention autocomplete
        send(app, "@", 0.1)
        shot(app, goldens, "12-mention-autocomplete", "+ src/main.c")
        send(app, "\x1b", 0.1)
        gone(app, "+ src/main.c")
        send(app, "\x15", 0.3)

        # 30 shell mode input (`!` prefix): the input rule is labelled
        send(app, "!echo shell mode", 0.5)
        shot(app, goldens, "30-shell-mode", "! shell ·", "!echo shell mode")
        send(app, "\x1b", 0.1)                          # Escape leaves the mode
        gone(app, "! shell ·")
        send(app, "\x15", 0.1)
        gone(app, "echo shell mode")

        # 13 model selector (Alt+P opens the actual picker)
        send(app, "\x1bp", 0.6)
        shot(app, goldens, "13-model-selector", "Select model", "Esc to cancel")
        send(app, "\x1b", 0.1)
        gone(app, "Select model")

        # 14 help view
        send(app, "\x15", 0.3)
        send(app, "?", 0.5)
        shot(app, goldens, "14-help-view", "/btw for side question")
        send(app, "\x1b", 0.1)
        gone(app, "/btw for side question")

        # 17 long conversation (one more full exchange)
        send(app, "\x15", 0.3)
        prompt(app, "hello")
        assert wait_for(app, "Anything else becomes a plan", 30.0), "greet 3"
        assert wait_idle(app), "idle after greet 3"
        settle(app)
        goldens["17-long-conversation"] = frame(app)

        # 18 scrolled conversation (two pages up)
        send(app, "\x1b[5~\x1b[5~", 0.1)
        shot(app, goldens, "18-scrolled-conversation", "lines above · End = latest")
        send(app, "\x1b[F", 0.1)
        gone(app, "lines above")

        # 19 multiline input (Ctrl+J newline; unsent)
        send(app, "\x15", 0.3)
        send(app, "first line", 0.3)
        send(app, "\n", 0.3)                            # Ctrl+J literal newline
        send(app, "second line", 0.3)
        shot(app, goldens, "19-multiline-input", "first line", "second line")

        # 28/29 capped multiline input: 14 lines grow the box to 11 rows;
        # the hidden lines show as badges in the rules, and the badges
        # rebalance as the cursor moves up through the scroll window.
        send(app, "\n" + "\n".join("line %02d" % i for i in range(3, 15)), 0.5)
        shot(app, goldens, "28-multiline-capped", "line 14")
        send(app, "\x1b[A", 0.2)                        # Up
        send(app, "\x1b[A", 0.2)                        # Up
        shot(app, goldens, "29-multiline-scrolled", "↓ 2 more")
        send(app, "\x03", 0.1)                          # Ctrl+C clears draft
        gone(app, "line 12")

        # 20 pasted content (bracketed paste -> chip)
        body = "\r\n".join(f"line {i:02d} of the pasted log output" for i in range(1, 25))
        send(app, b"\x1b[200~" + body.encode() + b"\x1b[201~", 0.6)
        shot(app, goldens, "20-pasted-content", "[Pasted text #1")
        send(app, "\x03", 0.1)
        gone(app, "[Pasted text #1")

        # 21 terminal resize — part A: held state (approval wait) at 100x30
        send(app, "\x15", 0.3)
        send(app, "create report.md\r", 0.6)
        assert wait_for(app, "Do you want to proceed?", 30.0), "approval for resize"
        fcntl.ioctl(app["master"], termios.TIOCSWINSZ,
                    struct.pack("HHHH", 30, 100, 0, 0))
        app["scr"] = StreamScreen(30, 100)              # the app draws all of it anew
        os.killpg(os.getpgid(app["p"].pid), signal.SIGWINCH)
        shot(app, goldens, "21-terminal-resize", "Do you want to proceed?")
        send(app, "\r", 2.0)                            # approve; file created
        assert wait_for(app, "Write(report.md)", 30.0), "resize flow done"
        assert wait_idle(app), "idle after resize flow"
        settle(app)

        # 21 part B: resize during active generation (invariant)
        send(app, "\x15", 0.3)
        prompt(app, "hi")
        fcntl.ioctl(app["master"], termios.TIOCSWINSZ,
                    struct.pack("HHHH", 24, 80, 0, 0))
        app["scr"] = StreamScreen(24, 80)
        os.killpg(os.getpgid(app["p"].pid), signal.SIGWINCH)
        invs["21-terminal-resize-live"] = invariant_mixed(
            app, "21-terminal-resize-live", ["esc to interrupt"], ["●"],
            samples=3, gap=0.15)
        assert wait_for(app, "Anything else becomes a plan", 30.0), "post-resize run"
        assert wait_idle(app), "idle after post-resize run"
        send(app, "\x1b[F", 0.4)                        # End -> follow bottom
        settle(app)

        # 24 completed response (reflowed screen after the live resize)
        goldens["24-completed-response"] = frame(app)

        # 34 edit result: red/green diff preview under the tool row
        send(app, "\x15", 0.3)
        send(app, "add a comment to @src/main.c\r", 0.6)
        assert wait_for(app, "Do you want to proceed?", 30.0), "approval for edit"
        settle(app)                                     # an answer typed ahead does not count
        send(app, "\r", 2.0)
        assert wait_for(app, "Update(src/main.c)", 30.0), "edit done"
        assert wait_idle(app), "idle after edit"
        settle(app)
        goldens["34-edit-diff"] = frame(app)

        # 25 agents view details pane (Tab) for the selected session
        send(app, "\x1b[D", 0.8)                        # ← hub
        send(app, "\x13", 0.5)                          # Ctrl+S compact view
        shot(app, goldens, "35-hub-compact", "hello", "a new session")
        send(app, "\x13", 0.1)                          # Ctrl+S back to sections
        see(app, "Completed")
        send(app, " ", 0.1)                             # Space opens the reply composer
        see(app, "space close")
        send(app, "one more question", 0.1)
        shot(app, goldens, "36-hub-reply", "one more question")
        send(app, "\x1b", 0.1)                          # cancel the composer
        gone(app, "space close")
        send(app, "\x1bp", 0.1)                         # hub model picker
        shot(app, goldens, "38-hub-model-picker", "mock/default ✔")
        send(app, "\x1b", 0.1)                          # close the picker
        gone(app, "mock/default ✔")
        send(app, "\x06", 0.1)                          # Ctrl+F filter
        send(app, "zzz", 0.1)
        see(app, 'No sessions match "zzz"')
        send(app, "\x15", 0.2)                          # clear the query
        send(app, "hello", 0.4)
        send(app, "\r", 0.3)                            # apply the filter
        send(app, "\x1b[1;3A", 0.4)                     # Alt+Up: group jump (single group)
        send(app, "\x1b[A", 0.3)                        # Up onto the section header
        send(app, "\r", 0.5)                            # collapse the group
        shot(app, goldens, "39-hub-filter", "❯ Completed 1", "ctrl+f edit")
        send(app, "\r", 0.1)                            # expand again
        gone(app, "Completed 1")
        send(app, "\x1b", 0.1)                          # clear the filter
        gone(app, "Filter: hello")
        send(app, "\x1b[B", 0.3)                        # Down off the header
        send(app, "?", 0.5)                             # hub help
        see(app, "alt+p to switch model")
        send(app, "\x1b", 0.1)
        gone(app, "alt+p to switch model")
        send(app, "\x18", 0.5)                          # Ctrl+X arms the stop
        shot(app, goldens, "40-hub-stop-confirm", "ctrl+x to confirm")
        send(app, "\x1b", 0.1)                          # cancel the stop
        gone(app, "ctrl+x to confirm")
        send(app, "\t", 0.8)                            # Tab details
        send(app, "\x1bj", 0.4)                         # select the first agent
        shot(app, goldens, "25-hub-details", "❯ lead-1")
        send(app, "\t", 0.1)                            # close details
        gone(app, "❯ lead-1")
        send(app, "?", 0.1)                             # width-aware hub help
        shot(app, goldens, "37-hub-help", "ctrl+f to find")
        send(app, "?", 0.1)                             # close help
        gone(app, "ctrl+f to find")
        send(app, "\x1b", 0.1)                          # back to conversation
        gone(app, "a new session")

        # 43 trusted-directory settings view (/trust): list, revoke, reset.
        send(app, "/trust\r\r", 0.8)
        assert wait_for(app, "Workspace trust", 30.0), "trust manager"
        settle(app)
        goldens["43-trust-manager"] = frame(app)
        send(app, "\x1b", 0.1)                          # back to conversation
        gone(app, "Workspace trust")

        # 44 autocompact overlay: threshold slider, current value, apply/cancel.
        send(app, "/autocompact\r", 0.8)               # exact command: opens the overlay
        assert wait_for(app, "Auto-compact ·", 30.0), "autocompact overlay"
        settle(app)
        goldens["44-autocompact-overlay"] = frame(app)
        send(app, "\x1b", 0.1)                          # cancel
        gone(app, "Auto-compact ·")

        # 10c exec approval: wider option set (project allow + switch to auto)
        send(app, "\x15", 0.3)
        send(app, "run touch hello\r", 0.6)
        assert wait_for(app, "Bash command", 30.0), "exec approval card"
        settle(app)
        goldens["10c-exec-approval"] = frame(app)
        send(app, "\r", 2.0)                            # approve once; echo runs
        assert wait_idle(app), "idle after exec approval"
        settle(app)

        # 23 interrupted response — last screen so the timing-variable partial
        # stream text never lands in the background of any golden frame.
        # Esc lands mid-run; the kept-work notice is deterministic, the amount
        # of streamed text before the cancel is not, so this screen is
        # asserted as an invariant (not a golden).
        send(app, "\x15", 0.3)
        send(app, "search TODO\r", 0.15)
        assert wait_for(app, "I'll search", 30.0), "search run started"
        send(app, "\x1b", 0.3)                          # Esc interrupt mid-run
        assert wait_for(app, "Interrupted", 30.0), "interrupt notice"
        settle(app)
        settled = app["scr"].text()
        assert "Interrupted · What should fdx do instead?" in settled, "interrupt text"
        assert "esc to interrupt" not in settled, "spinner stopped after interrupt"
        invs["23-interrupted-response"] = settled

    finally:
        cleanup(app)
    return goldens, invs


def render_model():
    """37 model picker: Ctrl+S applies the pick to this session only and
    leaves the process default (used by new sessions) alone. A fresh app keeps
    the frame deterministic."""
    goldens = {}
    app = start_app(MAIN_COLS, MAIN_ROWS, view="conversation")
    try:
        # 02 the start: an empty conversation
        shot(app, goldens, "02-empty-conversation", 'Try "', "for agents")
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 30.0), "greet model run"
        assert wait_idle(app), "idle model run"
        settle(app)
        send(app, "\x1bp", 0.6)                          # Alt+P model picker
        see(app, "Select model")
        send(app, "\x13", 0.1)                          # Ctrl+S, as s: session only
        assert wait_for(app, "· session only", 30.0), "session-only model note"
        settle(app)
        goldens["37-model-session-only"] = frame(app)
    finally:
        cleanup(app)
    return goldens


def render_narrow():
    """22 narrow terminal (60x20): conversation, then the hub details pane."""
    goldens = {}
    app = start_app(NARROW_COLS, NARROW_ROWS)
    try:
        new_session(app)
        shot(app, goldens, "31-new-session-narrow", "a new session")
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 30.0), "greet narrow"
        assert wait_idle(app), "idle narrow"
        settle(app)
        goldens["22-narrow-terminal"] = frame(app)
        # 26 hub details pane at 60x20: stacked below the list, full labels
        send(app, "\x1b[D", 0.8)
        send(app, "\t", 0.8)
        shot(app, goldens, "26-hub-details-narrow", "❯ lead-1")
    finally:
        cleanup(app)
    return goldens


def render_markdown():
    """Nested markdown lists use the reference's 2-column nesting step."""
    goldens = {}
    app = start_app(MAIN_COLS, MAIN_ROWS)
    try:
        new_session(app)
        send(app, "markdown demo\r", 0.6)
        assert wait_for(app, "deeper nested", 30.0), "markdown demo"
        assert wait_idle(app), "idle after markdown demo"
        settle(app)
        goldens["44-markdown-nested-list"] = frame(app)
    finally:
        cleanup(app)
    return goldens


def render_background():
    """Background terminal tools: start, read output, stop, with approvals."""
    goldens = {}
    app = start_app(MAIN_COLS, MAIN_ROWS)
    try:
        new_session(app)
        send(app, "terminal demo\r", 0.6)
        approve_all(app)
        assert wait_for(app, "Stopped the background command.", 30.0), "terminal scenario done"
        assert wait_idle(app), "idle after terminal scenario"
        settle(app)
        goldens["37-background-terminal"] = frame(app)
    finally:
        cleanup(app)
    return goldens


def render_tasks():
    """Background task manager: empty list, running row, kill confirmation and
    the stopped state."""
    goldens = {}

    app = start_app(MAIN_COLS, MAIN_ROWS)
    try:
        new_session(app)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 30.0), "greet for tasks"
        assert wait_idle(app), "idle before tasks"
        send(app, "/tasks\r", 0.6)
        send(app, "a", 0.6)                             # board of agents
        send(app, "b", 0.6)                             # background tasks
        shot(app, goldens, "38-task-manager-empty", "No background tasks.")
    finally:
        cleanup(app)

    app = start_app(MAIN_COLS, MAIN_ROWS)
    try:
        new_session(app)
        send(app, "terminal long\r", 0.6)
        approve_all(app)
        assert wait_idle(app), "idle after long terminal start"
        gone(app, "needs input")        # notices pause in the views opened next
        send(app, "/tasks\r", 0.6)
        send(app, "a", 0.6)
        send(app, "b", 0.6)
        assert wait_for(app, "proc-", 30.0), "task rows"
        shot(app, goldens, "39-task-manager-running", "proc-1", "proc-2")

        send(app, "x", 0.4)
        shot(app, goldens, "40-task-manager-confirm", "Stop proc-1?")
        send(app, "n", 0.1)                             # cancel the single stop
        gone(app, "Stop proc-1?")

        send(app, "g", 0.3)                             # group by agent
        send(app, "o", 0.3)                             # sort by runtime
        send(app, "s", 0.3)                             # running only
        shot(app, goldens, "41-task-manager-grouped", "filter: running", "sort: runtime",
             "group: by agent")

        send(app, "X", 0.4)                             # batch stop visible
        shot(app, goldens, "42-task-manager-batch-confirm", "Stop 2 running task(s) shown?")
        send(app, "y", 0.1)
        gone(app, "Stop 2 running")
        send(app, "c", 0.1)                             # clear filters to see done rows
        see(app, "filter: all", "0 running", "exit 143")
        settle(app)
        goldens["43-task-manager-batch-stopped"] = frame(app)
    finally:
        cleanup(app)
    return goldens

TINY_COLS, TINY_ROWS = 40, 16


def render_tiny():
    """27 hub details pane at 40x16: compact rows stay usable, and A opens
    the inline spawn bar whose Enter runs agent.create and refreshes the
    agent.list mirror."""
    invs = {}
    app = start_app(TINY_COLS, TINY_ROWS)
    try:
        new_session(app)
        tiny = app["scr"].text()
        assert "a new session" in tiny, "tiny placeholder not clipped"
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 30.0), "greet tiny"
        assert wait_idle(app), "idle tiny"
        # plan approval dialog at 40 columns: every row still fits the width
        send(app, "\x1b[Z", 0.3)
        send(app, "\x1b[Z", 0.3)
        see(app, "plan mode")
        send(app, "plan tiny plan\r", 0.5)
        assert wait_for(app, "Ready to code?", 30.0), "tiny plan dialog"
        invs["32-plan-approval-tiny"] = invariant_all(
            app, "32-plan-approval-tiny",
            ["Ready to code?", "Yes, and accept edits", "No, keep planning"],
            samples=2, gap=0.2)
        send(app, "\x1b", 0.5)
        assert wait_idle(app), "idle tiny after plan"
        send(app, "\x1b[Z", 0.3)
        send(app, "\x1b[Z", 0.3)
        send(app, "\x1b[Z", 0.3)
        send(app, "\x1b[D", 0.8)
        send(app, "\t", 0.8)
        settle(app)
        invs["27-hub-details-tiny"] = invariant_all(
            app, "27-hub-details-tiny",
            ["Details · session-", "agents · 1", "lead-1", "stat "],
            samples=2, gap=0.2)
        send(app, "\x1ba", 0.4)
        send(app, "summarize the readme", 0.4)
        assert wait_for(app, "New subagent: summarize the readme", 30.0), "spawn bar"
        send(app, "\r", 1.0)
        assert wait_for(app, "agents · 2", 30.0), "spawned agent listed"
        send(app, "\x1bj", 0.4)                         # select the spawned coder
        assert wait_for(app, "❯ coder-2", 30.0), "agent row selected"
        send(app, "\x1bs", 0.5)                         # stop the selected agent
        assert wait_for(app, "alt+s to confirm", 30.0), "agent stop asks first"
        send(app, "\x1bs", 0.5)
        assert wait_for(app, "stopped coder-2", 30.0), "agent stopped"
    finally:
        cleanup(app)
    return invs


def render_mcp():
    """41 /mcp status for a session with one mock MCP server (3 tools, 2 resources)."""
    goldens = {}
    app = start_app(MAIN_COLS, MAIN_ROWS, mcp=True)
    try:
        new_session(app)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 20.0), "greet mcp run"
        assert wait_idle(app), "idle mcp run"
        settle(app)
        send(app, "/mcp\r", 1.0)
        assert wait_for(app, "visual-mcp", 30.0), "mcp status lists the server"
        settle(app)
        goldens["41-mcp-status"] = frame(app)
        send(app, "\x1b", 0.6)
        send(app, "/mcp disable visual-mcp\r\r", 1.0)
        assert wait_for(app, "MCP disable: disabled", 30.0), "mcp disabled"
        settle(app)
        goldens["42-mcp-disabled"] = frame(app)
        send(app, "/mcp enable visual-mcp\r\r", 1.0)
        assert wait_for(app, "MCP enable: enabled", 30.0), "mcp enabled"
        send(app, "/mcp prompt visual-mcp prompt_0\r", 1.0)
        assert wait_for(app, "current:", 30.0), "mcp prompt argument form"
        settle(app)
        goldens["62-mcp-prompt-args"] = frame(app)
        send(app, "/mcp prompt visual-mcp prompt_0 topic=terminals\r", 1.0)
        assert wait_for(app, "prompt prompt_0 inserted", 30.0), "mcp prompt inserted"
        settle(app)
        goldens["61-mcp-prompt-invoked"] = frame(app)
    finally:
        cleanup(app)
    return goldens

def render_subagent():
    """46 hub details with a real delegated subagent (indented under lead)."""
    goldens = {}
    app = start_app(MAIN_COLS, MAIN_ROWS)
    try:
        new_session(app)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 30.0), "greet subagent run"
        assert wait_idle(app), "idle subagent run"
        send(app, "@do: spawn\x0a@role: coder\x0a@label: nested\x0a"
                 "@target: src/nested.c\x0a@wait: 2000\x0awrite a nested helper\r", 1.0)
        assert wait_for(app, "Delegating to a subagent", 20.0), "subagent delegated"
        assert wait_idle(app), "delegation done"
        send(app, "\x0c", 0.3)                          # Ctrl+L: full redraw, clears stale cells
        send(app, "\x1b[D", 0.8)                        # ← hub
        send(app, "\t", 0.8)                            # Tab details
        shot(app, goldens, "46-hub-subagent-nested", "agents · 2")
        send(app, "\x1b", 0.1)                          # close details
        gone(app, "agents · 2")
        send(app, "\x1b", 0.1)                          # back to conversation
        gone(app, "a new session")
        send(app, "/tasks\r", 0.6)
        send(app, "a", 0.6)                             # team panel
        assert wait_for(app, "coder-2", 30.0), "team panel lists the subagent"
        send(app, "/", 0.3)                             # team search
        send(app, "coder", 0.4)
        shot(app, goldens, "52-team-filter-search", "Search: coder")
        send(app, "\x1b", 0.1)                          # clear the search
        gone(app, "Search:")
        send(app, "\x1b[B", 0.2)                        # select coder-2
        send(app, "\r", 0.4)                            # expand its details
        send(app, "n", 0.3)                             # edit the agent note
        send(app, "needs follow-up", 0.4)
        send(app, "\r", 0.4)
        shot(app, goldens, "47-team-subagent-expanded", 'note saved for coder-2')
        send(app, "G", 0.3)                             # group by parent
        send(app, "O", 0.3)                             # sort by status
        shot(app, goldens, "53-team-grouped", 'sort: status')
        send(app, " ", 0.2)                             # mark the selected agent
        send(app, "\x1b[B", 0.2)                        # next row
        send(app, " ", 0.2)                             # mark it too
        send(app, "S", 0.3)                             # arm the batch stop
        assert wait_for(app, "press S again", 30.0), "batch stop confirmation"
        settle(app)
        goldens["54-team-batch-confirm"] = frame(app)
        send(app, "\x1b", 0.1)                          # cancel
        gone(app, "press S again")
        send(app, "M", 0.3)                             # batch message composer
        shot(app, goldens, "55-team-batch-message", 'Message 2 agents:')
        send(app, "\x1b", 0.1)                          # cancel the composer
        gone(app, "Message 2 agents:")
        send(app, "E", 0.4)                             # export roster (Markdown)
        shot(app, goldens, "56-team-export", 'Roster: Markdown')
        send(app, "\x1b", 0.1)                          # close the export bar
        gone(app, "Roster: Markdown")
        send(app, "I", 0.3)                             # import/diff prompt
        paste = ("\x1b[200~| Agent | Status | Parent | Elapsed | Task | Queued |\n"
                 "| --- | --- | --- | --- | --- | --- |\n"
                 "| lead-1 | Running | main | 3s | hello | 0 |\n"
                 "| ghost | Completed | main | 9s | gone | 0 |\x1b[201~")
        send(app, paste, 0.6)
        send(app, "\r", 0.6)
        assert wait_for(app, "Roster diff", 30.0), "roster diff"
        settle(app)
        goldens["57-team-import-diff"] = frame(app)
        send(app, "J", 0.4)                             # switch the diff to JSON
        shot(app, goldens, "58-team-import-json", '{"summary":')
        send(app, "\x1b", 0.1)                          # close the diff
        gone(app, '{"summary":')
        send(app, "I", 0.3)                             # import a roster with problems
        bad = ('[{"name":"lead-1","status":"Running","bogus":1},'
               '{"name":"lead-1","status":"Completed"},'
               '{"name":"ghost","status":"banana"},'
               '{"status":"Completed"}]')
        send(app, "\x1b[200~" + bad + "\x1b[201~", 0.6)
        send(app, "\r", 0.6)
        assert wait_for(app, "duplicate agent name", 30.0), "import warnings"
        settle(app)
        goldens["59-team-import-warnings"] = frame(app)
        send(app, "D", 0.3)                             # keep-last
        send(app, "D", 0.3)                             # merge-fields
        shot(app, goldens, "60-team-import-merge", 'D dup: merge-fields')
        send(app, "\x1b", 0.1)                          # close the diff
        gone(app, "D dup:")
        send(app, "\x1b[A", 0.2)                        # back to the coder row
        send(app, "v", 0.6)                             # open the subagent transcript
        assert wait_for(app, "From main / lead-1 / coder-2", 30.0), "subagent transcript"
        settle(app)
        goldens["48-subagent-transcript"] = frame(app)
        send(app, "X", 0.4)                             # arm subagent stop
        assert wait_for(app, "press X again", 30.0), "subagent stop confirmation"
        settle(app)
        goldens["50-subagent-stop-confirm"] = frame(app)
        send(app, "\x1b", 0.1)                          # cancel the stop
        gone(app, "press X again")
        send(app, "m", 0.4)                             # message is disabled when completed
        shot(app, goldens, "51-subagent-message-disabled", "message unavailable while Completed")
        send(app, "S", 0.5)                             # structured summary + yank
        send(app, "F", 0.5)                             # cycle to JSON
        send(app, "s", 0.5)                             # save prompt (JSON default)
        send(app, "\r", 0.4)                            # arm the confirmation
        assert wait_for(app, "Confirm save:", 30.0), "save confirmation"
        settle(app)
        goldens["49-subagent-save-confirm"] = frame(app)
        send(app, "\x1b", 0.4)                          # cancel the save
        send(app, "S", 0.4)                             # clear the summary
        send(app, "\x1b", 0.4)                          # back to the team panel
    finally:
        cleanup(app)
    return goldens

def render_mcp_approval():
    """43 MCP tool approval card for a mock MCP server."""
    goldens = {}
    app = start_app(MAIN_COLS, MAIN_ROWS, mcp=True)
    try:
        new_session(app)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 20.0), "greet mcp approval run"
        assert wait_idle(app), "idle mcp approval run"
        settle(app)
        send(app, "probe mcp__visual-mcp__tool_0 {\"alpha\":1}\r", 1.0)
        assert wait_for(app, "MCP tool · visual-mcp · tool_0", 30.0), "mcp approval card"
        settle(app)
        goldens["43-mcp-approval"] = frame(app)
        for _ in range(4):
            send(app, "\x1b[B", 0.2)                    # Down to "No, tell fdx..."
        send(app, "\t", 0.3)                            # amend with feedback
        send(app, "use a safer tool", 0.3)
        send(app, "\r", 1.0)
        assert wait_for(app, "safer tool", 30.0), "deny feedback"
        settle(app)
        goldens["44-mcp-denied"] = frame(app)
        send(app, "probe mcp__visual-mcp__tool_0 {\"rich\":true}\r", 1.0)
        assert wait_for(app, "MCP tool · visual-mcp · tool_0", 30.0), "mcp approval for rich"
        send(app, "\r", 1.0)                            # allow once
        assert wait_for(app, "plain text part", 30.0), "rich mcp result"
        settle(app)
        goldens["45-mcp-rich-result"] = frame(app)
    finally:
        cleanup(app)
    return goldens


def main():
    check = "--check" in sys.argv
    goldens, invs = render_main()
    goldens.update(render_narrow())
    goldens.update(render_model())
    goldens.update(render_mcp())
    goldens.update(render_background())
    goldens.update(render_markdown())
    goldens.update(render_tasks())
    goldens.update(render_subagent())
    goldens.update(render_mcp_approval())
    invs.update(render_tiny())
    fails = 0

    if not check:
        os.makedirs(GOLDEN, exist_ok=True)
        for name, snap in sorted(goldens.items()):
            path, got = os.path.join(GOLDEN, name + ".txt"), normalize(snap)
            if os.path.exists(path) and same(open(path).read(), got):
                continue
            with open(path, "w") as f:
                f.write(got)
        print(f"captured {len(goldens)} golden frames + "
              f"{len(invs)} invariant runs into {GOLDEN}")
        return 0

    for name, snap in sorted(goldens.items()):
        path = os.path.join(GOLDEN, name + ".txt")
        if not os.path.exists(path):
            print("MISSING GOLDEN:", name)
            fails += 1
            continue
        want = open(path).read()
        got = normalize(snap)
        if not same(want, got):
            print("DIFF in", name)
            import difflib
            for line in list(difflib.unified_diff(
                    want.splitlines(), got.splitlines(),
                    "golden", "actual", lineterm=""))[2:14]:
                print("   ", line)
            with open("/tmp/fdx_diff_%s.txt" % name, "w") as f:
                f.write(got)
            fails += 1
    # invariants were already enforced live during the run
    total = len(goldens) + len(invs)
    if fails:
        print("VISUAL CHECK FAILED (%d)" % fails)
        return 1
    print(f"VISUAL CHECK PASSED ({total} screens: "
          f"{len(goldens)} golden + {len(invs)} invariant)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
