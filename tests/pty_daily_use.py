#!/usr/bin/env python3
"""fdx - PTY tests for a day of real use, with a local OpenAI-compatible model.

Each test is something a person does and that once lost work, trapped the
terminal or left a process behind:

  long_first_prompt   the first prompt of a session reaches the model whole
  approval_on_attach  a question asked before the TUI attached is shown
  dead_session        a killed session frees the screen and keeps the prompt
  marks_come_back     'Interrupted' and 'Compacted' are in their places after a
                      restart, the summary behind ctrl+o
  turn_time           a question in the middle does not start the clock anew
  hanging_model       Esc ends a silent request; the queued message goes next
  interrupted_answer  the model knows what it had said when Esc came, also in the
                      middle of a call and after a restart
  busy_model          a 429 shows the wait, the attempt and the reason
  resume_memory       the model still knows the conversation after a restart
  pasted_pictures     Ctrl+V and the pasted path of a picture both reach the model
  rewind_memory       ... and forgets the turns that were rewound
  skills              /skills lists them and names a field without effect, /name
                      gives the model the text, which a resumed session keeps
  crash_keeps_prompt  a crash in the middle of a turn does not lose the prompt
  stop_stays_stopped  a hub does not restart a session stopped elsewhere
  side_agents         /btw: the report survives a crash, once
  subagent_question   a subagent that asks keeps the session, and gets the answer
  subagent_rules      a deny rule added now holds for the subagent at work and /btw
  rules_everywhere    ... and for every running session of the project, whoever has
                      it open; one that does not answer is named
  project_rules       an ask rule of the project asks in bypass and auto mode, a
                      project can turn bypass mode off, and a rule that is not
                      understood is named
  restricting_settings  no auto mode when the settings turn it off, a refusal in
                      place of a question, and the ones without effect are named
  whole_question      a question can be read to its end: a file, what a subagent is
                      told, the rules of a skill; `fdx approval list` shows it too
  idle_with_subagent  a subagent at work keeps the session, its report is saved
  idle_stop           a finished session nobody uses ends by itself, and the
                      TUI says on exit what is still running
"""
import base64
import fcntl
import http.server
import json
import os
import pty
import re
import select
import shutil
import signal
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

from pty_smoke import Screen
from pty_trust import time_limit, trust_env

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
BIN = os.environ.get("FDX_BIN") or os.path.join(ROOT, "fdx")
ROWS, COLS = 30, 100


class Model(http.server.BaseHTTPRequestHandler):
    """The last text picks the answer: `run: CMD` calls bash (`outside run: CMD`
    asks for no sandbox, `again: CMD` in
    the output of a command does it once more), `read: FILE` and
    `write: FILE` do that, `call: TOOL JSON` calls any tool, `hang` says
    nothing at all, `column` puts a number on each line, `busy` gets a 429, `slowly` streams for a while,
    `half a call` stops in the arguments of one, `held` waits for Model.release first, the rest is echoed."""
    requests = []
    release = threading.Event()
    checked = []            # what auto mode asked, and the answers: a text, (text, finish reason or None), {"tool", "input"} a status or "wait"; then "allow"
    verdicts = []

    def verdict(self, request):
        Model.checked.append(request)
        say = Model.verdicts.pop(0) if Model.verdicts else '{"decision": "allow"}'
        if say == "wait":
            Model.release.wait(2)
            say = '{"decision": "allow"}'
        if isinstance(say, int):
            self.send_response(say)
            self.send_header("Retry-After", "0")
            self.send_header("Content-Length", "2")
            self.end_headers()
            self.wfile.write(b"{}")
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        if isinstance(say, dict):
            self.chunk({"role": "assistant", "tool_calls": [{"index": 0, "id": "v", "type": "function", "function": {
                "name": say["tool"], "arguments": json.dumps(say["input"])}}]}, "tool_calls")
        else:
            said, end = say if isinstance(say, tuple) else (say, "stop")
            try:
                self.chunk({"content": said}, end)
            except OSError:             # the turn was stopped
                return
            if not end:
                return
        self.wfile.write(b"data: [DONE]\n\n")

    def log_message(self, *args):
        pass

    def chunk(self, delta, finish=None):
        body = {"choices": [{"index": 0, "delta": delta, "finish_reason": finish}]}
        self.wfile.write(b"data: " + json.dumps(body).encode() + b"\n\n")
        self.wfile.flush()

    def do_POST(self):
        size = int(self.headers["Content-Length"])
        request = json.loads(self.rfile.read(size))
        messages = request["messages"]
        if str(messages[0].get("content")).startswith("You decide whether one action"):
            return self.verdict(request)
        Model.requests.append(messages)
        last = messages[-1]
        text = last.get("content") or ""
        if isinstance(text, list):          # with pictures
            text = " ".join(p.get("text", "") for p in text)
        text = re.sub(r"(?m)^- run: .*$", "", text)     # the skill of that name, in the list of skills
        if "busy" in text:
            body = b'{"error": {"message": "slow down"}}'
            self.send_response(429)
            self.send_header("Retry-After", "2")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if re.search(r"\bhang\b", text):     # not "change"
            Model.release.wait(60)
            return
        if "held" in text:
            Model.release.wait(60)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        try:
            if last["role"] == "user" and "run: " in text:
                args = json.dumps(dict({"command": text.split("run: ", 1)[1].split("\n")[0]},
                                       **({"dangerouslyDisableSandbox": True} if "outside" in text else {})))
                call = {"index": 0, "id": "call_1", "type": "function",
                        "function": {"name": "bash", "arguments": args}}
                self.chunk({"role": "assistant", "tool_calls": [call]}, "tool_calls")
            elif last["role"] == "tool" and "again: " in text:
                args = json.dumps({"command": text.rsplit("again: ", 1)[1].split("\n")[0]})
                call = {"index": 0, "id": "call_2", "type": "function",
                        "function": {"name": "bash", "arguments": args}}
                self.chunk({"role": "assistant", "tool_calls": [call]}, "tool_calls")
            elif last["role"] == "user" and "write: " in text:
                args = json.dumps({"file_path": text.rsplit("write: ", 1)[1].split("\n")[0],
                                   "content": "new\n"})
                call = {"index": 0, "id": "call_4", "type": "function",
                        "function": {"name": "Write", "arguments": args}}
                self.chunk({"role": "assistant", "tool_calls": [call]}, "tool_calls")
            elif last["role"] == "user" and "call: " in text:
                call = {"index": 0, "id": "call_5", "type": "function",
                        "function": dict(zip(("name", "arguments"), text.rsplit("call: ", 1)[1].split("\n")[0].split(" ", 1)))}
                self.chunk({"role": "assistant", "tool_calls": [call]}, "tool_calls")
            elif last["role"] == "user" and "read: " in text:
                args = json.dumps({"file_path": text.rsplit("read: ", 1)[1].split("\n")[0]})
                call = {"index": 0, "id": "call_3", "type": "function",
                        "function": {"name": "Read", "arguments": args}}
                self.chunk({"role": "assistant", "tool_calls": [call]}, "tool_calls")
            elif re.search(r"\bcolumn$", text):
                self.chunk({"content": "\n".join("row%d" % i for i in range(1, 9))}, "stop")
            elif "half a call" in text:
                self.chunk({"role": "assistant", "content": "I look at it."})
                self.chunk({"tool_calls": [{"index": 0, "id": "call_6", "type": "function",
                                            "function": {"name": "bash", "arguments": '{"command": "touch ha'}}]})
                Model.release.wait(60)
                return
            elif "slowly" in text:
                for i in range(100):
                    self.chunk({"content": "part %d " % i})
                    if Model.release.wait(0.2):
                        return
                self.chunk({}, "stop")
            else:
                own = re.sub(r"<system-reminder>.*?</system-reminder>", "", text, flags=re.S).strip()
                self.chunk({"content": "ANSWER to " + (own or text)[-40:]}, "stop")
            self.wfile.write(b"data: [DONE]\n\n")
        except OSError:
            pass


class World:
    """One person: a home, a runtime folder, a project and a model."""

    def __init__(self, **extra):
        self.base = tempfile.mkdtemp(prefix="fdx_day_", dir="/tmp")
        for name in ("home", "rt", "proj", "tmp"):
            os.mkdir(os.path.join(self.base, name), 0o700)
        self.proj = os.path.join(self.base, "proj")
        self.rt = os.path.join(self.base, "rt")
        Model.requests = []
        Model.release = threading.Event()
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model)
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.env = dict(
            os.environ, CLAUDE_CODE_MAX_RETRIES="2", TERM="xterm-256color", HOME=os.path.join(self.base, "home"),
            TMPDIR=os.path.join(self.base, "tmp"), FDX_CONFIG="/dev/null",
            FDX_RUNTIME_DIR=self.rt, FDX_SESSION_BIN=BIN + "-session",
            FDX_TRUST_FILE=trust_env(self.proj, self.rt),
            FDX_START_VIEW="agents", FDX_PROVIDER="openai", FDX_MODEL="stand-in", OPENAI_API_KEY="none",
            FDX_BASE_URL="http://127.0.0.1:%d/v1" % self.server.server_port,
            **extra)
        # one more request beside the first prompt; tests/pty_status_usage.py is about it
        self.env.setdefault("CLAUDE_CODE_DISABLE_TERMINAL_TITLE", "1")
        self.apps = []

    def app(self, *args):
        a = App(self, args)
        self.apps.append(a)
        return a

    def cli(self, *args):
        return subprocess.run([BIN] + list(args), env=self.env, cwd=self.proj,
                              capture_output=True, text=True, timeout=30).stdout

    def pids(self):
        """{session id: pid} of the live session processes of this world."""
        found = {}
        folder = os.path.join(self.rt, "sessions")
        for name in os.listdir(folder) if os.path.isdir(folder) else []:
            if not name.endswith(".json"):
                continue
            try:
                with open(os.path.join(folder, name)) as f:
                    pid = json.load(f)["pid"]
                os.kill(pid, 0)
                found[name[:-5]] = pid
            except (OSError, ValueError, KeyError):
                pass
        return found

    def close(self):
        Model.release.set()
        for a in self.apps:
            a.close()
        for pid in self.pids().values():
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        self.server.shutdown()
        self.server.server_close()
        shutil.rmtree(self.base, ignore_errors=True)


class App:
    def __init__(self, world, args):
        self.world = world
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
        self.p = subprocess.Popen([BIN] + list(args), stdin=slave, stdout=slave,
                                  stderr=slave, env=world.env, cwd=world.proj,
                                  start_new_session=True, close_fds=True)
        os.close(slave)
        self.master = master
        self.screen = Screen(ROWS, COLS)
        self.raw = bytearray()

    def pump(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if not select.select([self.master], [], [], 0.05)[0]:
                continue
            try:
                data = os.read(self.master, 65536)
            except OSError:
                return
            self.raw.extend(data)
            self.screen.feed(data)

    def text(self):
        return self.screen.text()

    def until(self, what, check, timeout=15.0):
        end = time.time() + timeout
        while time.time() < end:
            self.pump(0.1)
            if check():
                return
        raise AssertionError("%s did not happen in %.0f s; the screen:\n%s"
                             % (what, timeout, self.text()))

    def see(self, needle, timeout=15.0):
        self.until("%r on the screen" % needle, lambda: needle in self.text(), timeout)

    def gone(self, needle, timeout=15.0):
        self.until("%r leaving the screen" % needle,
                   lambda: needle not in self.text(), timeout)

    def keys(self, keys):
        os.write(self.master, keys.encode())
        self.pump(0.3)

    def say(self, text):
        self.keys(text)
        self.keys("\r")

    def new_session(self, prompt):
        self.see("a new session")
        before = set(self.world.pids())
        self.say(prompt)
        self.until("the session", lambda: set(self.world.pids()) - before)
        self.gone("a new session")
        return (set(self.world.pids()) - before).pop()

    def output_after_exit(self):
        self.until("the exit", lambda: self.p.poll() is not None)
        self.pump(0.3)
        return self.raw.decode("utf-8", "replace").rsplit("\x1b[?1049l", 1)[-1]

    def close(self):
        if self.p.poll() is None:
            self.p.kill()
        self.p.wait()
        try:
            os.close(self.master)
        except OSError:
            pass


CARD = "Do you want to proceed?"


def user_texts(messages):
    return [m.get("content") or "" for m in messages if m["role"] == "user"]


def test_long_first_prompt(w):
    a = w.app()
    a.new_session("BEGIN " + "word " * 180 + "THE-END")
    a.see("ANSWER to")
    sent = user_texts(Model.requests[0])[-1]
    assert "BEGIN" in sent and "THE-END" in sent, "cut to %d bytes" % len(sent)


def test_approval_on_attach(w):
    a = w.app()
    sid = a.new_session("run: touch made && echo from-the-command")
    a.see(CARD)
    a.close()                       # the terminal is closed with the card open
    b = w.app("session", "attach", sid)
    b.see(CARD)
    b.see("echo from-the-command")
    b.keys("\r")
    b.gone(CARD)
    b.see("ANSWER to")


def test_keys_before_the_question(w):
    """What was typed before a question was on the screen does not answer it."""
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    n = len(Model.requests)
    a.keys("run: touch made  # held")
    os.write(a.master, b"\r")
    a.until("the request", lambda: len(Model.requests) > n)
    os.kill(a.p.pid, signal.SIGSTOP)        # a terminal that is slow just now
    Model.release.set()                     # only now is there something to ask
    time.sleep(2)
    os.write(a.master, b"\rab\r\r\r")
    time.sleep(0.5)                         # until the terminal has them
    os.kill(a.p.pid, signal.SIGCONT)
    a.see(CARD)
    a.pump(1)
    assert CARD in a.text() and "❯ 1. Yes" in a.text(), a.text()
    assert not os.path.exists(os.path.join(w.proj, "made")), "approved unseen"
    a.keys("\r")
    a.gone(CARD)
    a.until("the command", lambda: os.path.exists(os.path.join(w.proj, "made")))


def test_edit_question(w):
    """The question for an edit is the diff of the file: what stays is neither removed nor added."""
    with open(os.path.join(w.proj, "calc.py"), "w") as f:
        f.write("import sys\n\ndef mean(values):\n    return sum(values) / (len(values) - 1)\n\nx = 1\n")
    a = w.app()
    a.new_session("read: calc.py")
    a.gone("esc to interrupt")
    a.say("call: Edit " + json.dumps({"file_path": "calc.py", "old_string": "def mean(values):\n    return sum(values) / (len(values) - 1)",
                                      "new_string": "def mean(values):\n    return sum(values) / len(values)"}))
    a.see(CARD)
    a.pump(0.5)
    rows = [r.rstrip() for r in a.text().split("\n")]
    assert "    3  def mean(values):" in rows, a.text()
    assert "    4 -    return sum(values) / (len(values) - 1)" in rows, a.text()
    assert "    4 +    return sum(values) / len(values)" in rows, a.text()
    assert not [r for r in rows if re.search(r"[-+]\s*def mean", r)], a.text()
    a.keys("\r")
    a.gone(CARD)


def test_background_question(w):
    """A command for the background is asked about like the same command in the foreground."""
    a = w.app()
    a.new_session("call: bash " + json.dumps({"command": "touch made; sleep 1", "description": "Make a file", "run_in_background": True}))
    a.see(CARD)
    a.pump(0.5)
    for said in ("Bash command (in the background)", "Make a file", "2. Yes, and don't ask again this session",
                 "3. Yes, and don't ask again in this project", "4. Yes, and switch to auto mode"):
        assert said in a.text(), said + "\n" + a.text()
    a.keys("2")
    a.keys("\r")
    a.until("the command", lambda: os.path.exists(os.path.join(w.proj, "made")))
    a.see("completed (exit code 0)")
    assert "this command has ended" not in a.text(), a.text()       # that is for the model
    a.gone("esc to interrupt")
    n = len(Model.requests)
    a.say("run: touch made; sleep 1")       # the same command: the answer holds
    a.until("the answer", lambda: len(Model.requests) >= n + 2)
    assert CARD not in a.text(), a.text()


def test_long_command_scrolls(w):
    """All of a command can be read before it is approved."""
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.say("run: touch " + " ".join("word%03d" % i for i in range(600)))
    a.see(CARD)
    seen = set(re.findall(r"word\d{3}", a.text()))
    assert "more lines not shown here" in a.text() and "5. No" in a.text(), a.text()
    for _ in range(30):
        a.keys("\x1b[6~")
        seen |= set(re.findall(r"word\d{3}", a.text()))
    assert len(seen) == 600, "%d of 600 words" % len(seen)
    assert "❯ 1. Yes" in a.text(), a.text()
    a.keys("\x1b")
    a.gone(CARD)


def test_blanks_in_a_command(w):
    """The question shows the command as it will run, with every blank."""
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.say('run: touch "a   b" "c     d"')
    a.see(CARD)
    a.see(' touch "a   b" "c     d"')
    a.keys("\x1b")
    a.gone(CARD)
    # nothing acts on the terminal or the writing direction, or is left out
    a.say("call: bash " + json.dumps({"command": "touch a\tb\u202ec\rd\x1b[2Je\x07f\u200bg\u00a0h\u0301\ntouch  second",
                                      "description": "Make two\nfiles\u202e"}))
    a.see(CARD)
    a.see(" Bash command\n Make two files<202E>\n")
    a.see(" touch a<0009>b<202E>c<000D>d<001B>[2Je<0007>f<200B>g<00A0>h<0301>")
    a.see("\n touch  second")
    a.keys("\x1b")
    a.gone(CARD)


def paged(a, pages=14):
    """Everything that a question shows, from its first to its last row."""
    seen = a.text()
    for _ in range(pages):
        a.keys("\x1b[6~")
        seen += a.text()
    return seen


def test_whole_question(w):
    """What a question is about can be read to its end: a file, what a subagent is told, the rules of a skill."""
    global COLS
    os.makedirs(w.env["HOME"] + "/.claude")
    with open(w.env["HOME"] + "/.claude/settings.json", "w") as f:
        json.dump({"permissions": {"ask": ["Agent", "SendMessage"]}}, f)
    os.makedirs(w.proj + "/.claude/skills/tidy")
    with open(w.proj + "/.claude/skills/tidy/SKILL.md", "w") as f:
        f.write("---\ndescription: Tidies\nallowed-tools:\n  - Bash(touch \"a   b\")\n%s---\nTidy.\n"
                % "".join("  - Bash(make rule%02d)\n" % i for i in range(40)))
    was = COLS
    try:
        for COLS in (100, 60):
            a = w.app()
            sid = a.new_session("hello")
            a.see("ANSWER to hello")
            a.gone("esc to interrupt")

            def asks(tool, pages=1, **args):
                a.say("call: %s %s" % (tool, json.dumps(args)))
                a.see(CARD)
                a.pump(0.3)
                seen = paged(a, pages)
                a.keys("\x1b")
                a.gone(CARD)
                a.gone("esc to interrupt")
                return seen

            seen = asks("Write", 14, file_path="long.sh", content="".join("echo row%02d\n" % i for i in range(60)))
            assert all("echo row%02d" % i in seen for i in range(60)), seen[-3000:]
            seen = asks("Agent", description="Look", prompt="Look   around", subagent_type="Explore")
            assert "Look   around" in seen and "subagent_type: Explore" in seen, seen[:3000]
            seen = asks("SendMessage", to="somebody", message="delete   it\nall")
            assert "somebody" in seen and "delete   it\n" in seen, seen[:3000]
            seen = asks("Skill", 14, skill="tidy")
            assert 'Bash(touch "a   b")' in seen and all("Bash(make rule%02d)" % i in seen for i in range(40)), seen[:3000]
            a.say("call: bash " + json.dumps({"command": "touch " + "x" * 600 + "\n\u202e\x1b[2Jrm the-end"}))
            a.see(CARD)
            assert "\n↳x" in a.text() and "\n <202E>" in a.text(), a.text()      # broken for the width, not a new line
            told = w.cli("approval", "list", sid)
            assert "the-end" in told and "<202E><001B>[2Jrm" in told and "\x1b" not in told, told[-2000:]
            a.keys("\x1b")
            a.gone(CARD)
            a.gone("esc to interrupt")
            a.say("call: bash " + json.dumps({"command": "touch %d\u00a0b" % COLS}))
            a.see("touch %d<00A0>b" % COLS)
            a.pump(0.5)
            a.keys("3")
            a.keys("\r")
            a.see("Saved permission rule Bash(touch %d<00A0>b)" % COLS)
            a.close()
    finally:
        COLS = was


def go_between(w, sid, needle, seconds, both=False):
    """Stand between the clients and a session: a request that contains needle
    is held back for a while, as on a busy machine; with both, it goes on at
    once and everything the session says is held back instead."""
    path = os.path.join(w.rt, "sockets", sid + ".sock")
    real = path + ".real"
    os.rename(path, real)
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    server.bind(path)
    os.chmod(path, 0o600)
    server.listen(8)
    quiet = [0.0]

    def copy(src, dst, from_client):
        try:
            while True:
                data = src.recv(65536)
                if not data:
                    break
                if from_client and needle in data:
                    quiet[0] = time.time() + seconds
                if from_client != both:
                    time.sleep(max(0.0, quiet[0] - time.time()))
                dst.sendall(data)
        except OSError:
            pass
        for end in (src, dst):
            try:
                end.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def serve():
        while True:
            try:
                client, _ = server.accept()
            except OSError:
                return
            up = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            up.connect(real)
            threading.Thread(target=copy, args=(client, up, True), daemon=True).start()
            threading.Thread(target=copy, args=(up, client, False), daemon=True).start()
    threading.Thread(target=serve, daemon=True).start()
    return server


def test_notice_leaves_with_the_question(w):
    """The turn ends at once after the answer, so that the terminal hears of
    both together: the notice about the question must go all the same."""
    a = w.app()
    sid = a.new_session("run: touch hi")
    a.see(CARD)
    a.close()
    server = go_between(w, sid, b'"agent.approve"', 1.5, both=True)
    try:
        b = w.app("session", "attach", sid)
        b.see(CARD)                         # it says so itself: the notice waits below it
        b.keys("\r")
        b.see("ANSWER to")
        b.pump(1)
        assert "needs input" not in b.text(), b.text()
    finally:
        server.close()


def test_attach_in_the_middle_of_an_answer(w):
    """What the model says while a terminal attaches is neither lost nor
    shown twice."""
    a = w.app()
    sid = a.new_session("count slowly")
    a.see("part 3 ")
    server = go_between(w, sid, b'"session.subscribe"', 1.0)
    try:
        b = w.app("session", "attach", sid)
        b.see("part 20 ")
        seen = [int(n) for n in re.findall(r"part\s+(\d+)\s", b.text())]
        assert seen[:21] == list(range(21)), "parts on the screen: %s" % seen
    finally:
        server.close()


def test_notices_stay(w):
    """What a command answered in the terminal is still there, once and in its
    place, after a visit to the hub."""
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    a.say("/theme session=dark")
    a.see("Session theme override")
    a.say("and more")
    a.see("ANSWER to and more")
    a.gone("esc to interrupt")
    a.say("/theme session=light")
    a.until("two notices", lambda: a.text().count("Session theme override") == 2)
    wanted = ["ANSWER to hello", "Session theme override", "ANSWER to and more",
              "Session theme override"]
    for _ in range(2):
        a.keys("\x1b[D")
        a.see("a new session")
        a.keys("\r")
        a.gone("a new session")
        a.see("ANSWER to and more")
        found = re.findall("|".join(sorted(set(wanted))), a.text())
        assert found == wanted, "%s\n%s" % (found, a.text())


def test_dead_session(w):
    w.env["FDX_AUTO_RESPAWN"] = "0"
    a = w.app()
    sid = a.new_session("run: touch made")
    a.see(CARD)
    os.kill(w.pids()[sid], signal.SIGKILL)
    a.gone(CARD, 5)
    a.see("ended unexpectedly", 5)
    assert "esc to interrupt" not in a.text(), a.text()
    a.say("typed with care")
    a.see("ANSWER to typed with care")
    assert list(w.pids()) == [sid]


def test_marks_come_back(w):
    a = w.app()
    sid = a.new_session("print a column")
    a.see("row8")
    lines = [x.strip(" ●") for x in a.text().split("\n")]
    assert [x for x in lines if x.startswith("row")] == ["row%d" % i for i in range(1, 9)], a.text()
    a.gone("esc to interrupt")
    a.say("count slowly")
    a.see("part 3 ")
    a.keys("\x1b")
    a.see("Interrupted")
    a.gone("esc to interrupt")
    a.say("go on")
    a.see("ANSWER to go on")
    a.gone("esc to interrupt")
    a.say("/compact")
    a.see("Compacted (ctrl+o to see full summary)")
    a.say("after it")
    a.see("ANSWER to after it")
    a.gone("esc to interrupt")
    a.say("/stop")
    a.output_after_exit()
    b = w.app("--resume", sid)
    b.see("ANSWER to after it")
    wanted = ["part 3 ", "Interrupted", "ANSWER to go on", "Compacted", "ANSWER to after it"]
    found = re.findall("|".join(wanted), b.text())
    assert found == wanted, "%s\n%s" % (found, b.text())
    summary = b.text().split("full summary).", 1)[1].split("❯ after it")[0].strip()
    assert not summary, "the summary shows without ctrl+o: " + summary
    b.keys("\x0f")
    b.until("the summary", lambda: b.text().split("full summary).", 1)[-1].split("❯ after it")[0].strip())
    # notices are for the person: the model never gets them
    b.keys("\x0f")
    b.say("one more")
    b.see("ANSWER to one more")
    told = json.dumps(Model.requests[-1])
    assert "Interrupted" not in told and "Compacted (" not in told, told[-1500:]


def test_compact_row(w):
    """/compact has a row, says that it works, and its row is there after a resume."""
    a = w.app()
    sid = a.new_session("one")
    a.see("ANSWER to one")
    a.gone("esc to interrupt")
    a.say("/goal")
    a.see("⎿  No goal set")
    assert "❯ /goal" in a.text(), a.text()
    a.say("two")
    a.see("ANSWER to two")
    a.gone("esc to interrupt")
    a.say("/compact keep what is held")
    a.see("❯ /compact keep what is held")
    a.see("Compacting conversation… (1s")
    Model.release.set()
    a.see("⎿  Compacted (ctrl+o to see full summary)")
    a.gone("Compacting")
    assert a.text().count("❯ /compact keep what is held") == 1, a.text()
    a.say("/stop")
    a.output_after_exit()
    b = w.app("--resume", sid)
    b.see("❯ /compact keep what is held")
    b.see("⎿  Compacted (ctrl+o to see full summary)")


def test_turn_time(w):
    a = w.app()
    a.new_session("run: touch made")
    a.see(CARD)
    time.sleep(4)
    a.keys("\r")
    a.until("the time of the turn", lambda: re.search(r"for \d+s", a.text()))
    assert int(re.search(r"for (\d+)s", a.text()).group(1)) >= 4, a.text()


def test_hanging_model(w):
    a = w.app()
    a.new_session("please hang")
    a.until("the request", lambda: Model.requests)
    a.say("and then this")
    a.see("Queued ·")
    assert a.text().count("Queued ·") == 1, a.text()
    start = time.time()
    a.keys("\x1b")
    a.see("ANSWER to and then this", 6)
    assert time.time() - start < 6
    a.gone("esc to interrupt", 5)


def test_interrupted_answer(w):
    note = "[The user interrupted you here.]"
    a = w.app()
    sid = a.new_session("count slowly")
    a.see("part 3 ")
    a.keys("\x1b")
    a.see("Interrupted")
    a.gone("esc to interrupt")
    a.say("half a call")
    a.see("I look at it.")
    a.keys("\x1b")
    a.gone("esc to interrupt")
    a.say("go on")
    a.see("ANSWER to go on")
    a.gone("esc to interrupt")
    a.say("/stop")
    a.output_after_exit()
    a.until("the end of the session", lambda: not w.pids())
    new, before = "Interrupted · What should fdx do instead?".encode(), "Interrupted — completed work is kept.".encode()
    old = 0                         # one of the two notes as fdx wrote it before
    for folder, _, names in os.walk(w.base):
        for path in (os.path.join(folder, name) for name in names):
            data = open(path, "rb").read() if os.path.isfile(path) else b""
            if data.startswith(b"SQLite format 3"):
                db = sqlite3.connect(path)
                with db:
                    if db.execute("SELECT 1 FROM sqlite_master WHERE name = 'messages'").fetchone():
                        old += db.execute("UPDATE messages SET content = ? WHERE id = (SELECT min(id) FROM messages WHERE content = ?)",
                                          (before.decode(), new.decode())).rowcount
                db.close()
            elif data.startswith(b"FDXSESSION1"):       # each text has its length before it
                data, n = re.subn(rb"(M \d+ \d+ \d+ )%d( -?\d+\n)%s" % (len(new), re.escape(new)),
                                  lambda m: m[1] + b"%d" % len(before) + m[2] + before, data, count=1)
                if n:
                    open(path, "wb").write(data)
                    old += 1
    assert old, ["no saved conversation"] + [os.path.join(d, n) for d, _, ns in os.walk(w.base) for n in ns]
    b = w.app("--resume", sid)
    b.see("ANSWER to go on")
    b.say("one more")
    b.see("ANSWER to one more")
    for told in Model.requests[2], Model.requests[3]:
        said = [m for m in told if m["role"] == "assistant"]
        assert said[0]["content"].startswith("part 0 part 1 part 2 part 3"), told[1:]
        assert said[1]["content"].strip() == "I look at it." and "tool_calls" not in said[1], told[1:]
        for i, then in enumerate(("half a call", "go on")):
            at = told.index(said[i]) + 1
            assert told[at]["content"].startswith(note), told[1:]
            assert then in told[at]["content"] or told[at + 1]["content"] == then, told[1:]


def test_busy_model(w):
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    a.say("busy please")
    a.see("attempt 1/2 · HTTP 429")
    a.see("HTTP 429: slow down", 20)
    a.gone("attempt ")


def test_resume_memory(w):
    a = w.app()
    sid = a.new_session("the secret word is KIWI")
    a.see("ANSWER to")
    a.gone("esc to interrupt")
    a.say("/stop")
    a.output_after_exit()
    assert not w.pids()
    b = w.app("--resume", sid)
    b.see("KIWI")
    b.say("what was it")
    b.see("ANSWER to what was it")
    roles = [m["role"] for m in Model.requests[-1]]
    assert roles == ["system", "user", "assistant", "user"], roles
    assert "KIWI" in Model.requests[-1][1]["content"]


def test_pasted_pictures(w):
    picture = b"\x89PNG\r\n\x1a\n"
    with open(os.path.join(w.proj, "a.png"), "wb") as f:
        f.write(picture + b"FILE")
    tools = os.path.join(w.base, "tools")
    os.mkdir(tools)
    with open(os.path.join(tools, "xclip"), "w") as f:
        f.write("#!/bin/sh\nprintf '\\211PNG\\r\\n\\032\\nCLIP'\n")
    os.chmod(os.path.join(tools, "xclip"), 0o755)
    w.env.update(PATH=tools + ":" + w.env["PATH"], DISPLAY=":99")
    w.env.pop("WAYLAND_DISPLAY", None)
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    a.keys("look ")
    a.keys("\x1b[200~" + os.path.join(w.proj, "a.png") + "\x1b[201~")
    a.see("[Image #1 a.png]")
    if sys.platform != "darwin":            # there osascript reads it
        a.keys("\x16")
        a.see("[Image #2 clipboard-")
    a.keys("\r")
    a.until("the request", lambda: len(Model.requests) == 2)
    sent = [p["image_url"]["url"] for p in Model.requests[-1][-1]["content"] if p["type"] == "image_url"]
    want = [picture + b"FILE"] + ([picture + b"CLIP"] if sys.platform != "darwin" else [])
    assert sent == ["data:image/png;base64," + base64.b64encode(p).decode() for p in want], sent


def test_rewind_memory(w):
    a = w.app()
    a.new_session("keep APPLE")
    a.see("ANSWER to keep APPLE")
    a.gone("esc to interrupt")
    a.say("forget BANANA")
    a.see("ANSWER to forget BANANA")
    a.gone("esc to interrupt")
    a.keys("\x1b")
    a.keys("\x1b")
    a.see("Rewind")
    a.keys("\r")
    a.see("1. Restore conversation")
    a.keys("1")
    a.see("Restored the conversation")
    a.keys("\x15")                 # the prompt is back in the editor: clear it
    a.gone("BANANA")
    a.say("what is left")
    a.see("ANSWER to what is left")
    told = json.dumps(Model.requests[-1])
    assert "APPLE" in told and "BANANA" not in told, user_texts(Model.requests[-1])


def test_skills(w):
    folder = os.path.join(w.proj, ".fdx", "skills", "greet")
    os.makedirs(folder)
    path = os.path.join(folder, "SKILL.md")
    with open(path, "w") as f:
        f.write("---\ndescription: Greets by name\nshell: powershell\n---\nSay hello to $ARGUMENTS.\n")
    a = w.app()
    sid = a.new_session("begin")
    a.see("ANSWER to")
    assert "- greet: Greets by name" in json.dumps(Model.requests[0]), user_texts(Model.requests[0])
    a.gone("esc to interrupt")
    a.say("/skills")
    a.see("powershell")
    a.keys("\x1b")
    a.gone("powershell")
    a.say("/greet Ada")
    a.see("Loaded skill greet")
    a.see("ANSWER to")
    a.until("the skill in a request", lambda: "Say hello to Ada." in user_texts(Model.requests[-1])[-1])
    a.gone("esc to interrupt")
    a.say("/stop")
    a.output_after_exit()
    os.remove(path)                # the model is told what it had, not what is there now
    b = w.app("--resume", sid)
    b.see("Loaded skill greet")
    b.say("and now")
    b.see("ANSWER to and now")
    assert "Say hello to Ada." in json.dumps(Model.requests[-1]), user_texts(Model.requests[-1])


def claude_project(w):
    """A project as Claude Code leaves it."""
    def put(name, text):
        path = os.path.join(w.proj, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text if isinstance(text, str) else json.dumps(text))

    put(".claude/commands/team/greet.md", "Say hello to $ARGUMENTS.")
    put(".claude/skills/tidy/SKILL.md", "---\ndescription: Tidies up\n---\nTidy.")
    put(".claude/settings.json", {"permissions": {"allow": ["Bash(touch *)"], "deny": ["Bash(mkdir *)", "Bash(ls) x"]},
                                  "env": {"FDX_BASE_URL": w.env["FDX_BASE_URL"] + "/theirs"},
                                  "feedbackSurveyRate": 1,
                                  "statusLine": {"type": "command", "command": "echo"}})


def test_claude_project(w):
    claude_project(w)
    a = w.app()
    a.new_session("begin")
    a.see("Bash(ls) x")                          # a rule that is not understood is named
    a.see("ANSWER to")
    assert "- tidy: Tidies up" in json.dumps(Model.requests[0]), user_texts(Model.requests[0])
    a.gone("esc to interrupt")
    a.say("/team:greet Ada")
    a.until("the command in a request", lambda: "Say hello to Ada." in user_texts(Model.requests[-1])[-1])
    a.gone("esc to interrupt")
    a.say("run: touch made")                     # allowed there: no card
    a.until("the file", lambda: os.path.exists(os.path.join(w.proj, "made")))
    a.gone("esc to interrupt")
    a.say("run: mkdir folder")
    a.gone("esc to interrupt")
    assert not os.path.exists(os.path.join(w.proj, "folder"))
    a.say("/doctor")
    a.see("settings.json: feedbackSurveyRate")   # without effect in fdx, and said so
    line = [l for l in a.text().split("\n") if "feedbackSurveyRate" in l]
    assert not any("statusLine" in l for l in line), line


def test_claude_project_untrusted(w):
    """A folder nobody trusted: its deny rules count, its allow rules do not."""
    claude_project(w)
    os.unlink(w.env["FDX_TRUST_FILE"])
    r = subprocess.run([BIN, "-p", "run: touch made"], env=w.env, cwd=w.proj, stdin=subprocess.DEVNULL,
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0 and "this directory has not been trusted, so 1 setting " in r.stderr, r
    assert not os.path.exists(os.path.join(w.proj, "made"))


def test_crash_keeps_prompt(w):
    a = w.app()
    sid = a.new_session("first one")
    a.see("ANSWER to first one")
    a.gone("esc to interrupt")
    a.say("second one, slowly")
    a.see("part 3")
    os.kill(w.pids()[sid], signal.SIGKILL)
    a.see("was started again", 15)
    a.see("second one, slowly")     # read back from the restarted session


def test_stop_stays_stopped(w):
    a = w.app()
    sid = a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    a.keys("\x1b[D")               # the hub
    hub = w.app()
    hub.see("hello")                # its row; the id is there only until the name has come
    assert "stopped" in w.cli("session", "stop", sid)
    for _ in range(4):
        a.pump(1)
        hub.pump(1)
    assert not w.pids(), "a hub started the stopped session again"


def test_side_agents(w):
    a = w.app()
    sid = a.new_session("first one")
    a.see("ANSWER to first one")
    a.gone("esc to interrupt")
    a.say("/btw which fruit")
    a.see("planner-2 reports:")
    a.say("second one, slowly")
    a.see("part 3")
    os.kill(w.pids()[sid], signal.SIGKILL)
    a.see("was started again")
    a.see("second one, slowly")     # saved although there is a second agent
    a.pump(2)
    assert a.text().count("planner-2 reports:") == 1, a.text()
    a.say("third one")
    a.until("the third request", lambda: "third one" in user_texts(Model.requests[-1])[-1])
    assert "reports:" not in json.dumps(Model.requests[-1])


def test_subagent_question(w):
    w.env["FDX_IDLE_STOP_SECONDS"] = "3"
    a = w.app()
    sid = a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    made = os.path.join(w.base, "asked.txt")
    a.say("/subtask run: touch " + made)
    a.see(CARD)
    a.close()
    time.sleep(9)
    assert w.pids(), "the session ended with a question open"
    b = w.app("--resume", sid)
    b.see(CARD)
    assert not os.path.exists(made)
    b.keys("\r")
    b.see("coder-2 reports:")
    assert os.path.exists(made)


def test_subagent_rules(w):
    for name in ("secret.txt", "open.txt"):
        with open(os.path.join(w.proj, name), "w") as f:
            f.write("CONTENT-" + name + "\n")
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    a.say("/subtask run: sleep 6; echo again: cat open.txt")
    a.see(CARD)
    a.keys("\r")
    a.gone(CARD)
    a.say("/permissions deny Bash(cat *)")
    a.see("Added deny rule Bash(cat *)")
    a.say("/permissions deny Read(./secret.txt)")
    a.see("Added deny rule Read(./secret.txt)")
    assert "coder-2 reports:" not in a.text(), "the rules came too late for this test"
    a.see("coder-2 reports:", 25)
    a.say("/btw read: secret.txt")
    a.see("planner-3 reports:")
    a.say("/btw read: open.txt")
    a.see("planner-4 reports:")
    results = [m["content"] for r in Model.requests for m in r if m["role"] == "tool"]
    assert sum("denied by a permission rule" in r for r in results) == 2, results
    assert sum("CONTENT-open.txt" in r for r in results) == 1, results
    assert not any("CONTENT-secret" in r for r in results), results


def test_rules_everywhere(w):
    with open(os.path.join(w.proj, "open.txt"), "w") as f:
        f.write("CONTENT\n")

    def session(word):
        a = w.app()
        sid = a.new_session("hello " + word)
        a.see("ANSWER to hello " + word)
        a.gone("esc to interrupt")
        return a, sid

    c, left = session("left")        # runs on without a terminal
    c.close()
    d, stuck = session("stuck")
    d.close()
    b, _ = session("other")          # open in another terminal
    a, _ = session("mine")
    os.kill(w.pids()[stuck], signal.SIGSTOP)
    a.say("/permissions deny Bash(cat *)")
    a.see("Added deny rule Bash(cat *)", 30)
    a.see("Did not take the rule: session-%s. " % stuck)
    c = w.app("--resume", left)
    c.see("ANSWER to hello left")
    for app, name in ((a, "a"), (b, "b"), (c, "c")):
        app.say("run: cat open.txt #" + name)
        app.see("ANSWER to")
        app.until("the answer", lambda: Model.requests[-1][-1]["role"] == "tool"
                  and any("#" + name in t for t in user_texts(Model.requests[-1])))
        said = Model.requests[-1][-1]["content"]
        assert "denied by a permission rule" in said, (name, said)


def test_project_rules(w):
    def settings(**rules):
        os.makedirs(os.path.join(w.proj, ".fdx"), exist_ok=True)
        with open(os.path.join(w.proj, ".fdx", "settings.json"), "w") as f:
            json.dump({"permissions": rules}, f)

    settings(ask=["Bash(touch *)"], deny=["Bsh(ls)"])
    a = w.app()
    a.new_session("hello")
    a.see("deny rule Bsh(ls) (project): matches no tool")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    for mode in ("bypassPermissions", "auto"):
        a.say("/permissions mode " + mode)
        a.see("Permission mode set to")
        a.say("run: mkdir plain-" + mode)
        a.until("the command", lambda: os.path.isdir(os.path.join(w.proj, "plain-" + mode)))
        a.gone("esc to interrupt")
        a.say("run: touch made-" + mode)
        a.see(CARD)
        assert not os.path.exists(os.path.join(w.proj, "made-" + mode))
        a.keys("\r")
        a.gone(CARD)
        a.until("the file", lambda: os.path.exists(os.path.join(w.proj, "made-" + mode)))
        a.gone("esc to interrupt")
        a.say("/clear")
    a.close()
    settings(disableBypassPermissionsMode="disable")
    b = w.app()
    b.new_session("hello again")
    b.see("ANSWER to hello again")
    b.gone("esc to interrupt")
    b.say("/permissions mode bypassPermissions")
    b.see("Bypass permissions is disabled by settings")
    b.say("run: touch third")
    b.see(CARD)


def no_sandbox(base):
    """A folder for PATH with a bwrap that cannot start."""
    path = os.path.join(base, "no-bwrap")
    os.mkdir(path)
    with open(path + "/bwrap", "w") as f:
        f.write("#!/bin/sh\necho 'no namespaces here' >&2\nexit 1\n")
    os.chmod(path + "/bwrap", 0o755)
    return path


def test_restricting_settings(w):
    folder = os.path.join(w.env["HOME"], ".config", "fdx")
    os.makedirs(folder)

    def settings(**s):
        with open(os.path.join(folder, "settings.json"), "w") as f:
            json.dump(s, f)

    settings(availableModels=["a"], permissions={"disableAutoMode": "disable", "defaultMode": "auto"})
    a = w.app()
    a.new_session("hello")
    a.see("availableModels (~/.config/fdx/settings.json)")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    a.see("manual mode on")
    a.say("run: touch one")
    a.see(CARD)
    assert "switch to auto mode" not in a.text(), a.text()
    a.keys("\x1b")
    a.gone(CARD)
    a.gone("esc to interrupt")
    for pill in ("accept edits on", "plan mode on", "bypass permissions on", "manual mode on"):
        a.keys("\x1b[Z")
        a.see(pill)
    a.say("/clear")
    a.say("/permissions mode auto")
    a.see("Auto mode is disabled by settings (disableAutoMode)")
    a.say("/doctor")
    a.see("availableModels (~/.config/fdx/settings.json)")
    a.close()
    settings(permissions={"denyInsteadOfPrompting": True, "disableBypassPermissionsMode": "disable"})
    b = w.app()
    b.new_session("hello again")
    b.see("ANSWER to hello again")
    b.gone("esc to interrupt")
    b.say("run: touch two")
    b.see("Declined without asking")
    b.gone("esc to interrupt")
    assert CARD not in b.text() and not os.path.exists(os.path.join(w.proj, "two")), b.text()
    for pill in ("accept edits on", "plan mode on", "auto mode on", "manual mode on"):
        b.keys("\x1b[Z")
        b.see(pill)
    b.close()
    settings(sandbox={"enabled": True, "failIfUnavailable": True})
    w.env["PATH"] = no_sandbox(w.base) + ":" + w.env["PATH"]
    c = w.app()
    assert "sandbox required but unavailable" in c.output_after_exit()


def test_idle_with_subagent(w):
    w.env["FDX_IDLE_STOP_SECONDS"] = "3"
    a = w.app()
    sid = a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    a.say("/subtask count slowly")
    a.see("Started coder-2")
    a.close()
    time.sleep(9)
    assert w.pids(), "the session ended while a subagent worked"
    end = time.time() + 45
    while w.pids() and time.time() < end:
        time.sleep(0.2)
    assert not w.pids(), "the idle session is still there"
    b = w.app("--resume", sid)
    b.see("coder-2 reports:")
    b.pump(2)
    assert b.text().count("coder-2 reports:") == 1, b.text()


def test_idle_stop(w):
    w.env["FDX_IDLE_STOP_SECONDS"] = "4"
    a = w.app()
    sid = a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    a.pump(9)
    assert w.pids(), "an open session must not end by itself"
    a.say("/exit")
    out = a.output_after_exit()
    assert "1 session is still running in the background:" in out and sid in out, out
    assert "fdx session stop" in out, out
    end = time.time() + 20
    while w.pids() and time.time() < end:
        time.sleep(0.2)
    assert not w.pids(), "the idle session is still there"
    b = w.app("--resume", sid)
    b.see("ANSWER to hello")


if __name__ == "__main__":
    wanted = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (wanted and name[5:] not in wanted):
            continue
        world = World()
        time_limit(120, name[5:])
        try:
            test(world)
            print("ok   " + name[5:], flush=True)
        except AssertionError as e:
            failed += 1
            print("FAIL %s: %s" % (name[5:], e), flush=True)
        finally:
            world.close()
    if failed:
        sys.exit(1)
    print("DAILY USE TEST PASSED")
