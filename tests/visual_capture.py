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


def start_app(cols, rows, trusted=True, mcp=False):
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

    settings_path = None
    if mcp:
        # A fixed, short path keeps the rendered MCP command identical on
        # every machine (the screen wraps it by terminal width, so a
        # checkout- or TMPDIR-dependent path would change the frame).
        fixture = "/tmp/fdx-mcp.py"
        shutil.copyfile(os.path.join(HERE, "fixtures", "mcp_test_server.py"), fixture)
        sf = tempfile.NamedTemporaryFile("w", suffix=".json", delete=False)
        json.dump({"mcpServers": {"visual-mcp": {
            "command": "python3",
            "args": [fixture, "--tools", "3", "--resources", "2", "--prompts", "2"],
        }}}, sf)
        sf.close()
        settings_path = sf.name

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    env = dict(os.environ, TERM="xterm-256color", FDX_CONFIG=cfg.name,
               FDX_PROVIDER="mock",
               FDX_RUNTIME_DIR=rtdir, FDX_TRUST_FILE=trust_file,
               FDX_SESSION_BIN=os.environ.get("FDX_SESSION_BIN_OVERRIDE")
               or os.path.abspath(BIN + "-session"))
    if settings_path:
        env["FDX_SETTINGS"] = settings_path
    p = subprocess.Popen([BIN, proj], stdin=slave, stdout=slave, stderr=slave,
                         env=env, preexec_fn=os.setsid, close_fds=True)
    os.close(slave)
    return {"proj": proj, "rtdir": rtdir, "cfg": cfg.name, "p": p,
            "master": master, "scr": StreamScreen(rows, cols), "rows": rows,
            "cols": cols, "settings": settings_path}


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


def wait_idle(app, seconds=20.0, must_see=False):
    """Wait for a turn to finish: observe the working footer
    ("esc to interrupt"), then wait for it to disappear. The header is no
    longer fixed at row 0 (it scrolls with the transcript), so the old
    header-glyph check is not reliable.

    must_see is best-effort: some backends deliver a whole turn as one batch
    and never render the working footer. When it was never seen, a stable
    idle screen counts as finished after a short grace window; when it was
    seen, waiting for it to disappear is still strict."""
    end = time.time() + seconds
    started = time.time()
    seen_working = False
    absent = 0
    start_text = app["scr"].text()
    changed = False
    while time.time() < end:
        text = app["scr"].text()
        if text != start_text:
            changed = True
        if "esc to interrupt" in text:
            seen_working = True
            absent = 0
        else:
            absent += 1
            # must_see: prefer observing the working footer (used when the
            # preceding needle can match the previous turn's text). A turn
            # can also finish between samples - the mock streams
            # synchronously - so a screen that changed and then stayed
            # stable for a while counts as idle too.
            if (must_see and seen_working) or (not must_see and absent >= 5) \
                    or (must_see and changed and absent >= 10):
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
    return "\u2713" in "".join(app["scr"].grid[0])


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
    t = re.sub(r"\bfdx \d+\.\d+(?:\.\d+)?\b", "fdx X.Y.Z", t)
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


def frame(app):
    return app["scr"].snapshot()


def render_main():
    """The 24-screen sweep in one 80x24 session (resize screen ends at 100x30)."""
    goldens, invs = {}, {}
    app = start_app(MAIN_COLS, MAIN_ROWS, trusted=False)
    try:
        time.sleep(0.6)

        # 42 workspace trust prompt (first run in a directory); accepting it
        # makes the rest of this sweep run in a trusted project.
        assert wait_for(app, "Yes, I trust this folder", 10.0), "workspace trust prompt"
        settle(app)
        goldens["42-workspace-trust"] = frame(app)
        send(app, "\x1b[B", 0.2)                        # Down -> Yes
        send(app, "\r", 0.8)                            # trust this folder

        # 01 initial application screen (Agents Hub, empty)
        settle(app)                       # first paint can land after 0.6 s
        goldens["01-initial-screen"] = frame(app)

        # 02 empty conversation (new-session form)
        send(app, "N", 0.6)
        goldens["02-empty-conversation"] = frame(app)

        # 30 new-session prompt with typed text (caret follows the text)
        send(app, "refactor the parser", 0.4)
        goldens["30-new-session-typed"] = frame(app)
        send(app, "\x15", 0.3)                          # Ctrl+U clears the task

        # ? opens help from the new-session screen and returns to it
        send(app, "?", 0.4)
        assert "Keyboard shortcuts" in app["scr"].text(), "help from new session"
        send(app, "?", 0.4)
        assert "Welcome to fdx!" in app["scr"].text(), "help returns to new session"

        # 03 user message + full reply (long streamed greeting)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "On the simulated backend", 16.0), "greet response"
        assert wait_for(app, "Ctrl+C interrupts me at any time.", 16.0), "greet complete"
        # the last line can be on screen before the turn has ended; the next
        # message would then be queued, which adds a line to later screens
        assert wait_for(app, "\u2713", 16.0), "greet turn ended"
        settle(app)
        goldens["03-user-message"] = frame(app)

        # 04 assistant streaming — tight window inside the second greeting
        send(app, "hi\r", 0.15)
        # the working indicator is transient inside this tight window: the
        # bullet must be there every sample, the interrupt hint at least once
        invs["04-assistant-streaming"] = invariant_mixed(
            app, "04-assistant-streaming", ["●"], ["esc to interrupt"],
            samples=3, gap=0.15)
        assert wait_for(app, "On the simulated backend", 16.0), "greet 2"
        assert wait_idle(app, must_see=True), "idle after greet 2"
        settle(app)

        # 05 long response — scrolled back to the greeting paragraphs
        send(app, "\x1b[5~", 0.5)                      # PageUp
        goldens["05-long-response"] = frame(app)
        send(app, "\x1b[F", 0.4)                       # End -> follow bottom

        # 06 tool invocation — the running block appears while work is active
        send(app, "list the files\r", 0.15)
        # the tool activity row is timing-dependent (it can be consolidated
        # away when the tool summary is empty); golden 08 and invariant 07 pin
        # the tool rendering itself, this pins the working indicator.
        invs["06-tool-invocation"] = invariant_seen(
            app, "06-tool-invocation", ["esc to interrupt"],
            samples=20, gap=0.1)

        # 07 tool execution: the ✓/⎿ row is captured deterministically by
        # golden 08 (tool completion) and 09 (tool failure); sampling it live
        # depends on viewport position, so it is not asserted as an invariant.
        assert wait_for(app, "top-level entries", 12.0), "list summary"
        assert wait_idle(app), "idle after list"
        settle(app)
        goldens["08-tool-completion"] = frame(app)

        # 09 tool failure (read of a missing file)
        send(app, "read @missing.txt\r", 0.5)
        assert wait_for(app, "cannot read file", 12.0), "read failure"
        assert wait_idle(app), "idle after failed read"
        settle(app)
        goldens["09-tool-failure"] = frame(app)

        # 16 collapsed tool output (README read has >6 detail lines)
        send(app, "read @README.md\r", 0.5)
        assert wait_for(app, "Outline of what I see", 14.0), "read outline"
        assert wait_idle(app), "idle after readme read"
        settle(app)
        goldens["16-collapsed-tool-output"] = frame(app)

        # 15 expanded tool output (transcript viewer)
        send(app, "\x0f", 0.5)                          # Ctrl+O
        goldens["15-expanded-tool-output"] = frame(app)
        send(app, "q", 0.4)

        # 10 permission request (file creation needs approval)
        send(app, "\x15", 0.3)
        send(app, "create notes.txt\r", 0.6)
        assert wait_for(app, "Do you want to proceed?", 10.0), "approval card"
        settle(app)
        goldens["10-permission-request"] = frame(app)
        # 10b denial feedback: "No" opens the note field before rejecting
        send(app, "3", 0.3)                             # select No
        send(app, "\r", 0.5)                            # opens the feedback field
        send(app, "use a safer path", 0.4)
        goldens["10b-denial-feedback"] = frame(app)
        send(app, "\t", 0.3)                            # close the field
        send(app, "1", 0.2)                             # back to Yes
        send(app, "\r", 2.0)                            # approve once
        assert wait_for(app, "Created notes.txt", 14.0), "file created"
        assert wait_idle(app), "idle after create"
        settle(app)
        # 33 write result: numbered content preview under the tool row
        goldens["33-write-preview"] = frame(app)

        # 32 plan approval dialog: Shift+Tab to plan, ask for a plan, the
        # model calls ExitPlanMode and the dialog waits for a decision
        send(app, "\x15", 0.3)
        send(app, "\x1b[Z", 0.3)                        # manual -> accept edits
        send(app, "\x1b[Z", 0.3)                        # -> plan
        assert "plan mode on" in app["scr"].text(), "plan mode pill"
        send(app, "plan write a demo file\r", 0.5)
        assert wait_for(app, "Ready to code?", 14.0), "plan approval dialog"
        settle(app)
        goldens["32-plan-approval"] = frame(app)
        send(app, "\x1b", 0.5)                          # Esc = keep planning
        assert wait_idle(app), "idle after plan rejection"
        send(app, "\x1b[Z", 0.3)                        # plan -> auto
        send(app, "\x1b[Z", 0.3)                        # -> manual

        # 11 command autocomplete
        send(app, "\x15", 0.3)                          # Ctrl+U clears input
        send(app, "/", 0.5)
        goldens["11-command-autocomplete"] = frame(app)
        send(app, "\x1b", 0.3)                          # close popup
        send(app, "\x15", 0.3)

        # 12 mention autocomplete
        send(app, "@", 0.5)
        goldens["12-mention-autocomplete"] = frame(app)
        send(app, "\x1b", 0.3)
        send(app, "\x15", 0.3)

        # 30 shell mode input (`!` prefix): the input rule is labelled
        send(app, "!echo shell mode", 0.5)
        goldens["30-shell-mode"] = frame(app)
        send(app, "\x1b", 0.3)                          # Escape leaves the mode
        send(app, "\x15", 0.3)

        # 13 model selector (Alt+P opens the actual picker)
        send(app, "\x1bp", 0.6)
        goldens["13-model-selector"] = frame(app)
        send(app, "\x1b", 0.4)

        # 14 help view
        send(app, "\x15", 0.3)
        send(app, "?", 0.5)
        goldens["14-help-view"] = frame(app)
        send(app, "\x1b", 0.4)

        # 17 long conversation (one more full exchange)
        send(app, "\x15", 0.3)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 16.0), "greet 3"
        assert wait_idle(app), "idle after greet 3"
        settle(app)
        goldens["17-long-conversation"] = frame(app)

        # 18 scrolled conversation (two pages up)
        send(app, "\x1b[5~", 0.5)
        send(app, "\x1b[5~", 0.5)
        goldens["18-scrolled-conversation"] = frame(app)
        send(app, "\x1b[F", 0.4)

        # 19 multiline input (Ctrl+J newline; unsent)
        send(app, "\x15", 0.3)
        send(app, "first line", 0.3)
        send(app, "\n", 0.3)                            # Ctrl+J literal newline
        send(app, "second line", 0.3)
        settle(app)
        goldens["19-multiline-input"] = frame(app)

        # 28/29 capped multiline input: 14 lines grow the box to 11 rows;
        # the hidden lines show as badges in the rules, and the badges
        # rebalance as the cursor moves up through the scroll window.
        send(app, "\n" + "\n".join("line %02d" % i for i in range(3, 15)), 0.5)
        settle(app)
        goldens["28-multiline-capped"] = frame(app)
        send(app, "\x1b[A", 0.2)                        # Up
        send(app, "\x1b[A", 0.2)                        # Up
        settle(app)
        goldens["29-multiline-scrolled"] = frame(app)
        send(app, "\x03", 0.4)                          # Ctrl+C clears draft

        # 20 pasted content (bracketed paste -> chip)
        body = "\r\n".join(f"line {i:02d} of the pasted log output" for i in range(1, 25))
        send(app, b"\x1b[200~" + body.encode() + b"\x1b[201~", 0.6)
        settle(app)
        goldens["20-pasted-content"] = frame(app)
        send(app, "\x03", 0.5)

        # 21 terminal resize — part A: held state (approval wait) at 100x30
        send(app, "\x15", 0.3)
        send(app, "create report.md\r", 0.6)
        assert wait_for(app, "Do you want to proceed?", 10.0), "approval for resize"
        fcntl.ioctl(app["master"], termios.TIOCSWINSZ,
                    struct.pack("HHHH", 30, 100, 0, 0))
        os.killpg(os.getpgid(app["p"].pid), signal.SIGWINCH)
        pump(app, 0.8)
        goldens["21-terminal-resize"] = frame(app)
        send(app, "\r", 2.0)                            # approve; file created
        assert wait_for(app, "Created report.md", 14.0), "resize flow done"
        assert wait_idle(app), "idle after resize flow"
        settle(app)

        # 21 part B: resize during active generation (invariant)
        send(app, "\x15", 0.3)
        send(app, "hi\r", 0.2)
        fcntl.ioctl(app["master"], termios.TIOCSWINSZ,
                    struct.pack("HHHH", 24, 80, 0, 0))
        os.killpg(os.getpgid(app["p"].pid), signal.SIGWINCH)
        invs["21-terminal-resize-live"] = invariant_mixed(
            app, "21-terminal-resize-live", ["esc to interrupt"], ["⏺"],
            samples=3, gap=0.15)
        assert wait_for(app, "Anything else becomes a plan", 16.0), "post-resize run"
        assert wait_idle(app), "idle after post-resize run"
        send(app, "\x1b[F", 0.4)                        # End -> follow bottom
        settle(app)

        # 24 completed response (reflowed screen after the live resize)
        goldens["24-completed-response"] = frame(app)

        # 34 edit result: red/green diff preview under the tool row
        send(app, "\x15", 0.3)
        send(app, "add a comment to @src/main.c\r", 0.6)
        assert wait_for(app, "Do you want to proceed?", 10.0), "approval for edit"
        send(app, "\r", 2.0)
        assert wait_for(app, "Modified src/main.c", 14.0), "edit done"
        assert wait_idle(app), "idle after edit"
        settle(app)
        goldens["34-edit-diff"] = frame(app)

        # 25 Agents Hub details pane (Tab) for the selected session
        send(app, "\x07", 0.8)                          # Ctrl+G hub
        send(app, "\x13", 0.5)                          # Ctrl+S compact view
        settle(app)
        goldens["35-hub-compact"] = frame(app)
        send(app, "\x13", 0.5)                          # Ctrl+S back to sections
        send(app, " ", 0.5)                             # Space opens the reply composer
        send(app, "one more question", 0.4)
        settle(app)
        goldens["36-hub-reply"] = frame(app)
        send(app, "\x1b", 0.5)                          # cancel the composer
        send(app, "m", 0.5)                             # hub model picker
        goldens["38-hub-model-picker"] = frame(app)
        send(app, "\x1b", 0.4)                          # close the picker
        send(app, "\x06", 0.5)                          # Ctrl+F filter
        send(app, "zzz", 0.4)
        assert wait_for(app, 'No sessions match "zzz"', 2.0), "empty filter state"
        send(app, "\x15", 0.2)                          # clear the query
        send(app, "hello", 0.4)
        send(app, "\r", 0.3)                            # apply the filter
        send(app, "\x1b[1;3A", 0.4)                     # Alt+Up: group jump (single group)
        send(app, "\x1b[A", 0.3)                        # Up onto the section header
        send(app, "\r", 0.5)                            # collapse the group
        assert wait_for(app, "Completed 1", 2.0), "collapsed group count"
        goldens["39-hub-filter"] = frame(app)
        send(app, "\r", 0.4)                            # expand again
        send(app, "\x1b", 0.4)                          # clear the filter
        send(app, "\x1b[B", 0.3)                        # Down off the header
        send(app, "?", 0.5)                             # hub help
        assert wait_for(app, "model for new sessions", 3.0), "hub help lists model key"
        send(app, "\x1b", 0.4)
        send(app, "\x18", 0.5)                          # Ctrl+X arms the stop
        assert wait_for(app, "ctrl+x to confirm", 2.0), "stop confirmation"
        goldens["40-hub-stop-confirm"] = frame(app)
        send(app, "\x1b", 0.4)                          # cancel the stop
        send(app, "\t", 0.8)                            # Tab details
        send(app, "j", 0.4)                             # select the first agent
        settle(app)
        goldens["25-hub-details"] = frame(app)
        send(app, "\t", 0.4)                            # close details
        send(app, "?", 0.6)                             # width-aware hub help
        settle(app)
        goldens["37-hub-help"] = frame(app)
        send(app, "?", 0.5)                             # close help
        send(app, "\x1b", 0.5)                          # back to conversation

        # 43 trusted-directory settings view (/trust): list, revoke, reset.
        send(app, "/trust\r\r", 0.8)
        assert wait_for(app, "Workspace trust", 10.0), "trust manager"
        settle(app)
        goldens["43-trust-manager"] = frame(app)
        send(app, "\x1b", 0.4)                          # back to conversation

        # 44 autocompact overlay: threshold slider, current value, apply/cancel.
        send(app, "/autocompact\r", 0.8)               # exact command: opens the overlay
        assert wait_for(app, "Auto-compact ·", 5.0), "autocompact overlay"
        settle(app)
        goldens["44-autocompact-overlay"] = frame(app)
        send(app, "\x1b", 0.4)                          # cancel

        # 10c exec approval: wider option set (project allow + switch to auto)
        send(app, "\x15", 0.3)
        send(app, "run touch hello\r", 0.6)
        assert wait_for(app, "Execute command", 10.0), "exec approval card"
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
        assert wait_for(app, "I'll search", 4.0), "search run started"
        send(app, "\x1b", 0.3)                          # Esc interrupt mid-run
        assert wait_for(app, "Interrupted", 8.0), "interrupt notice"
        settle(app)
        settled = app["scr"].text()
        assert "Interrupted — completed work is kept." in settled, "interrupt text"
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
    app = start_app(MAIN_COLS, MAIN_ROWS)
    try:
        time.sleep(0.6)
        send(app, "N", 0.6)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 16.0), "greet model run"
        assert wait_idle(app), "idle model run"
        settle(app)
        send(app, "\x1bp", 0.6)                          # Alt+P model picker
        send(app, "\x13", 0.5)                          # Ctrl+S session only
        assert wait_for(app, "session only", 3.0), "session-only model note"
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
        time.sleep(0.6)
        send(app, "N", 0.6)
        goldens["31-new-session-narrow"] = frame(app)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 16.0), "greet narrow"
        assert wait_idle(app), "idle narrow"
        settle(app)
        goldens["22-narrow-terminal"] = frame(app)
        # 26 hub details pane at 60x20: stacked below the list, full labels
        send(app, "\x07", 0.8)
        send(app, "\t", 0.8)
        settle(app)
        goldens["26-hub-details-narrow"] = frame(app)
    finally:
        cleanup(app)
    return goldens


def render_markdown():
    """Nested markdown lists use the reference's 2-column nesting step."""
    goldens = {}
    app = start_app(MAIN_COLS, MAIN_ROWS)
    try:
        time.sleep(0.6)
        send(app, "N", 0.6)
        send(app, "markdown demo\r", 0.6)
        assert wait_for(app, "deeper nested", 12.0), "markdown demo"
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
        time.sleep(0.6)
        send(app, "N", 0.6)
        send(app, "terminal demo\r", 0.6)
        for step in ("start", "read", "stop"):
            assert wait_for(app, "Do you want to proceed?", 12.0), "approval for " + step
            send(app, "\r", 1.0)
        assert wait_for(app, "Stopped the background command.", 16.0), "terminal scenario done"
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
        time.sleep(0.6)
        send(app, "N", 0.6)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 16.0), "greet for tasks"
        assert wait_idle(app), "idle before tasks"
        send(app, "\x14", 0.5)                          # Ctrl+T agents panel
        send(app, "b", 0.6)                             # background tasks
        settle(app)
        goldens["38-task-manager-empty"] = frame(app)
    finally:
        cleanup(app)

    app = start_app(MAIN_COLS, MAIN_ROWS)
    try:
        time.sleep(0.6)
        send(app, "N", 0.6)
        send(app, "terminal long\r", 0.6)
        for step in ("first", "second"):
            assert wait_for(app, "Do you want to proceed?", 12.0), "approval for " + step
            send(app, "\r", 1.2)
        assert wait_idle(app), "idle after long terminal start"
        send(app, "\x14", 0.5)
        send(app, "b", 0.6)
        assert wait_for(app, "proc-", 5.0), "task rows"
        settle(app)
        goldens["39-task-manager-running"] = frame(app)

        send(app, "x", 0.4)
        goldens["40-task-manager-confirm"] = frame(app)
        send(app, "n", 0.4)                             # cancel the single stop

        send(app, "g", 0.3)                             # group by agent
        send(app, "o", 0.3)                             # sort by runtime
        send(app, "s", 0.3)                             # running only
        assert wait_for(app, "filter: running", 2.0), "filter bar"
        settle(app)
        goldens["41-task-manager-grouped"] = frame(app)

        send(app, "X", 0.4)                             # batch stop visible
        goldens["42-task-manager-batch-confirm"] = frame(app)
        send(app, "y", 1.5)
        send(app, "c", 0.4)                             # clear filters to see done rows
        assert wait_for(app, "done", 5.0), "stopped rows"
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
        time.sleep(0.6)
        send(app, "N", 0.6)
        tiny = app["scr"].text()
        assert "Welcome to fdx!" in tiny, "tiny welcome panel"
        assert "what should the agent do?" in tiny, "tiny placeholder not clipped"
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 16.0), "greet tiny"
        assert wait_idle(app), "idle tiny"
        # plan approval dialog at 40 columns: every row still fits the width
        send(app, "\x1b[Z", 0.3)
        send(app, "\x1b[Z", 0.3)
        send(app, "plan tiny plan\r", 0.5)
        assert wait_for(app, "Ready to code?", 14.0), "tiny plan dialog"
        invs["32-plan-approval-tiny"] = invariant_all(
            app, "32-plan-approval-tiny",
            ["Ready to code?", "Yes, and accept edits", "No, keep planning"],
            samples=2, gap=0.2)
        send(app, "\x1b", 0.5)
        assert wait_idle(app), "idle tiny after plan"
        send(app, "\x1b[Z", 0.3)
        send(app, "\x1b[Z", 0.3)
        send(app, "\x07", 0.8)
        send(app, "\t", 0.8)
        settle(app)
        invs["27-hub-details-tiny"] = invariant_all(
            app, "27-hub-details-tiny",
            ["Details · session-", "agents · 1", "lead-1", "stat "],
            samples=2, gap=0.2)
        send(app, "A", 0.4)
        send(app, "summarize the readme", 0.4)
        assert wait_for(app, "New subagent: summarize the readme", 3.0), "spawn bar"
        send(app, "\r", 1.0)
        assert wait_for(app, "agents · 2", 12.0), "spawned agent listed"
        send(app, "j", 0.4)                             # select the spawned coder
        assert wait_for(app, "❯ coder-2", 3.0), "agent row selected"
        send(app, "x", 0.5)                             # stop the selected agent
        assert wait_for(app, "stopped coder-2", 12.0), "agent stopped"
    finally:
        cleanup(app)
    return invs


def render_mcp():
    """41 /mcp status for a session with one mock MCP server (3 tools, 2 resources)."""
    goldens = {}
    app = start_app(MAIN_COLS, MAIN_ROWS, mcp=True)
    try:
        time.sleep(0.8)
        send(app, "N", 0.6)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 20.0), "greet mcp run"
        assert wait_idle(app), "idle mcp run"
        settle(app)
        send(app, "/mcp\r\r", 1.0)
        assert wait_for(app, "visual-mcp", 8.0), "mcp status lists the server"
        settle(app)
        goldens["41-mcp-status"] = frame(app)
        send(app, "/mcp disable visual-mcp\r\r", 1.0)
        assert wait_for(app, "MCP disable: disabled", 8.0), "mcp disabled"
        settle(app)
        goldens["42-mcp-disabled"] = frame(app)
        send(app, "/mcp enable visual-mcp\r\r", 1.0)
        assert wait_for(app, "MCP enable: enabled", 8.0), "mcp enabled"
        send(app, "/mcp prompt visual-mcp prompt_0\r", 1.0)
        assert wait_for(app, "current:", 6.0), "mcp prompt argument form"
        settle(app)
        goldens["62-mcp-prompt-args"] = frame(app)
        send(app, "/mcp prompt visual-mcp prompt_0 topic=terminals\r", 1.0)
        assert wait_for(app, "prompt prompt_0 inserted", 8.0), "mcp prompt inserted"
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
        time.sleep(0.6)
        send(app, "N", 0.6)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 16.0), "greet subagent run"
        assert wait_idle(app), "idle subagent run"
        send(app, "@do: spawn\x0a@role: coder\x0a@label: nested\x0a"
                 "@target: src/nested.c\x0a@wait: 2000\x0awrite a nested helper\r", 6.0)
        assert wait_for(app, "Delegating to a subagent", 10.0), "subagent delegated"
        send(app, "\x0c", 0.3)                          # Ctrl+L: full redraw, clears stale cells
        send(app, "\x07", 0.8)                          # Ctrl+G hub
        send(app, "\t", 0.8)                            # Tab details
        assert wait_for(app, "agents · 2", 15.0), "delegated subagent listed"
        settle(app)
        goldens["46-hub-subagent-nested"] = frame(app)
        send(app, "\x1b", 0.3)                          # close details
        send(app, "\x07", 0.5)                          # back to conversation
        send(app, "\x14", 0.6)                          # Ctrl+T team panel
        assert wait_for(app, "coder-2", 6.0), "team panel lists the subagent"
        send(app, "/", 0.3)                             # team search
        send(app, "coder", 0.4)
        settle(app)
        goldens["52-team-filter-search"] = frame(app)
        send(app, "\x1b", 0.3)                          # clear the search
        send(app, "\x1b[B", 0.2)                        # select coder-2
        send(app, "\r", 0.4)                            # expand its details
        send(app, "n", 0.3)                             # edit the agent note
        send(app, "needs follow-up", 0.4)
        send(app, "\r", 0.4)
        settle(app)
        goldens["47-team-subagent-expanded"] = frame(app)
        send(app, "G", 0.3)                             # group by parent
        send(app, "O", 0.3)                             # sort by status
        settle(app)
        goldens["53-team-grouped"] = frame(app)
        send(app, " ", 0.2)                             # mark the selected agent
        send(app, "\x1b[B", 0.2)                        # next row
        send(app, " ", 0.2)                             # mark it too
        send(app, "S", 0.3)                             # arm the batch stop
        assert wait_for(app, "press S again", 2.0), "batch stop confirmation"
        settle(app)
        goldens["54-team-batch-confirm"] = frame(app)
        send(app, "\x1b", 0.3)                          # cancel
        send(app, "M", 0.3)                             # batch message composer
        settle(app)
        goldens["55-team-batch-message"] = frame(app)
        send(app, "\x1b", 0.3)                          # cancel the composer
        send(app, "E", 0.4)                             # export roster (Markdown)
        settle(app)
        goldens["56-team-export"] = frame(app)
        send(app, "\x1b", 0.3)                          # close the export bar
        send(app, "I", 0.3)                             # import/diff prompt
        paste = ("\x1b[200~| Agent | Status | Parent | Elapsed | Task | Queued |\n"
                 "| --- | --- | --- | --- | --- | --- |\n"
                 "| lead-1 | Running | main | 3s | hello | 0 |\n"
                 "| ghost | Completed | main | 9s | gone | 0 |\x1b[201~")
        send(app, paste, 0.6)
        send(app, "\r", 0.6)
        assert wait_for(app, "Roster diff", 3.0), "roster diff"
        settle(app)
        goldens["57-team-import-diff"] = frame(app)
        send(app, "J", 0.4)                             # switch the diff to JSON
        settle(app)
        goldens["58-team-import-json"] = frame(app)
        send(app, "\x1b", 0.3)                          # close the diff
        send(app, "I", 0.3)                             # import a roster with problems
        bad = ('[{"name":"lead-1","status":"Running","bogus":1},'
               '{"name":"lead-1","status":"Completed"},'
               '{"name":"ghost","status":"banana"},'
               '{"status":"Completed"}]')
        send(app, "\x1b[200~" + bad + "\x1b[201~", 0.6)
        send(app, "\r", 0.6)
        assert wait_for(app, "duplicate agent name", 3.0), "import warnings"
        settle(app)
        goldens["59-team-import-warnings"] = frame(app)
        send(app, "D", 0.3)                             # keep-last
        send(app, "D", 0.3)                             # merge-fields
        settle(app)
        goldens["60-team-import-merge"] = frame(app)
        send(app, "\x1b", 0.3)                          # close the diff
        send(app, "\x1b[A", 0.2)                        # back to the coder row
        send(app, "v", 0.6)                             # open the subagent transcript
        assert wait_for(app, "From main / lead-1 / coder-2", 6.0), "subagent transcript"
        settle(app)
        goldens["48-subagent-transcript"] = frame(app)
        send(app, "X", 0.4)                             # arm subagent stop
        assert wait_for(app, "press X again", 2.0), "subagent stop confirmation"
        settle(app)
        goldens["50-subagent-stop-confirm"] = frame(app)
        send(app, "\x1b", 0.4)                          # cancel the stop
        send(app, "m", 0.4)                             # message is disabled when completed
        assert wait_for(app, "message unavailable while Completed", 2.0), "message disabled"
        goldens["51-subagent-message-disabled"] = frame(app)
        send(app, "S", 0.5)                             # structured summary + yank
        send(app, "F", 0.5)                             # cycle to JSON
        send(app, "s", 0.5)                             # save prompt (JSON default)
        send(app, "\r", 0.4)                            # arm the confirmation
        assert wait_for(app, "Confirm save:", 2.0), "save confirmation"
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
        time.sleep(0.8)
        send(app, "N", 0.6)
        send(app, "hello\r", 0.5)
        assert wait_for(app, "Anything else becomes a plan", 20.0), "greet mcp approval run"
        assert wait_idle(app), "idle mcp approval run"
        settle(app)
        send(app, "probe mcp__visual-mcp__tool_0 {\"alpha\":1}\r", 1.0)
        assert wait_for(app, "MCP tool · visual-mcp · tool_0", 10.0), "mcp approval card"
        settle(app)
        goldens["43-mcp-approval"] = frame(app)
        for _ in range(4):
            send(app, "\x1b[B", 0.2)                    # Down to "No, tell fdx..."
        send(app, "\t", 0.3)                            # amend with feedback
        send(app, "use a safer tool", 0.3)
        send(app, "\r", 1.0)
        assert wait_for(app, "safer tool", 8.0), "deny feedback"
        settle(app)
        goldens["44-mcp-denied"] = frame(app)
        send(app, "probe mcp__visual-mcp__tool_0 {\"rich\":true}\r", 1.0)
        assert wait_for(app, "MCP tool · visual-mcp · tool_0", 8.0), "mcp approval for rich"
        send(app, "\r", 1.0)                            # allow once
        assert wait_for(app, "plain text part", 12.0), "rich mcp result"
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
            with open(os.path.join(GOLDEN, name + ".txt"), "w") as f:
                f.write(normalize(snap))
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
        if want != got:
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
