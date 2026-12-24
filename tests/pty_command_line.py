#!/usr/bin/env python3
"""fdx - PTY tests of the command line: `fdx "do this"`, the options of a new
and of a resumed session, and that no option is ignored.

The person, the terminal and the stand-in model come from pty_daily_use.py.
"""
import io
import json
import os
import signal
import subprocess
import sys
import time

import pty_daily_use as day

UUID = "550e8400-e29b-41d4-a716-446655440000"


class Model(day.Model):
    """Keeps the name of the model that was asked for, too."""
    models = []
    tools = []

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        Model.models.append(json.loads(body)["model"])
        Model.tools.append([t["function"]["name"] for t in json.loads(body).get("tools", [])])
        self.rfile = io.BytesIO(body)
        super().do_POST()


class World(day.World):
    def __init__(self):
        super().__init__()
        self.server.RequestHandlerClass = Model
        Model.models = []

    def run(self, *args):
        r = subprocess.run([day.BIN] + list(args), env=self.env, cwd=self.proj,
                           stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
        return r.returncode, r.stdout, r.stderr

    def answer(self, *args):
        rc, out, err = self.run("-p", "--output-format", "json", *args)
        assert rc == 0, err
        return json.loads(out)

    def stop_all(self):
        for sid in self.pids():
            self.cli("session", "stop", sid)


def last_prompts():
    return day.user_texts(day.Model.requests[-1])



def test_prompt(w):
    a = w.app("what is in this folder?")
    a.see("ANSWER to")
    assert len(day.Model.requests) == 1, "sent more than once"
    assert last_prompts()[-1].endswith("what is in this folder?")
    assert len(w.pids()) == 1
    a.pump(1)
    assert len(day.Model.requests) == 1, "sent more than once"


def test_folder_and_prompt(w):
    other = os.path.join(w.base, "other")
    os.mkdir(other)
    with open(w.env["FDX_TRUST_FILE"], "w") as f:
        json.dump({"trusted": [os.path.realpath(other), os.path.realpath(w.proj)]}, f)
    a = w.app(other, "look here")
    a.see("ANSWER to")
    with open(os.path.join(w.rt, "sessions", list(w.pids())[0] + ".json")) as f:
        assert json.load(f)["project_path"] == os.path.realpath(other)
    a.close()
    os.mkdir(os.path.join(w.proj, "docs"))
    b = w.app("docs")                    # an existing folder wins
    b.see("Do you trust" if "trust" in b.text() else "docs")
    b.pump(1)
    assert len(day.Model.requests) == 1
    b.close()
    c = w.app("--", "docs")              # behind -- it is a prompt
    c.see("ANSWER to")
    assert last_prompts()[-1].endswith("docs")


def test_command_as_prompt(w):
    a = w.app("/doctor")
    a.see("runtime directory present")
    assert not day.Model.requests


def test_untrusted_folder_asks_first(w):
    with open(w.env["FDX_TRUST_FILE"], "w") as f:
        json.dump({"trusted": []}, f)
    a = w.app("do this")
    a.see("trust")
    a.pump(1)
    assert not day.Model.requests and not w.pids()
    a.keys("y")
    a.see("ANSWER to")


def test_continue_and_resume_with_prompt(w):
    first = w.answer("remember alpha")["session_id"]
    a = w.app("-c", "and then?")
    a.see("ANSWER to and then?")
    assert any("remember alpha" in t for t in last_prompts())
    assert list(w.pids()) == [first]
    a.close()
    b = w.app("-r", first, "once more")      # it is still running
    b.see("ANSWER to once more")
    b.close()
    w.stop_all()
    c = w.app("--resume=" + first, "and again")
    c.see("ANSWER to and again")
    assert any("once more" in t for t in last_prompts())


def test_resume_after_a_crash(w):
    """The session was killed in the middle of a turn. What it still says about
    that turn is not the end of the next one."""
    a = w.app("hang")
    a.until("the request", lambda: day.Model.requests)
    sid, pid = list(w.pids().items())[0]
    a.close()                            # it would start the session again
    os.kill(pid, signal.SIGKILL)
    while w.pids():
        time.sleep(0.05)
    for i in range(3):
        assert "ANSWER to go on %d" % i in w.answer("-r", sid, "go on %d" % i)["result"]


def test_names(w):
    a = w.app("-n", "the plan", "remember alpha")
    a.see("ANSWER to")
    a.until("the name", lambda: "the plan" in w.cli("session", "list"))
    sid = list(w.pids())[0]
    a.close()
    w.stop_all()
    b = w.app("-r", "the plan", "go on")
    b.see("ANSWER to go on")
    assert list(w.pids()) == [sid]
    b.say("/rename second plan")
    b.see("Session renamed")
    b.close()
    w.stop_all()
    rc, _, err = w.run("-p", "-r", "the plan", "x")
    assert rc == 2 and "the plan" in err, (rc, err)
    assert w.answer("-r", "second plan", "x")["session_id"] == sid
    # two with one name: -p refuses, the TUI lets the person choose
    w.answer("-n", "second plan", "remember beta")
    rc, _, err = w.run("-p", "-r", "second plan", "x")
    assert rc == 1 and "more than one" in err, (rc, err)
    c = w.app("-r", "second plan", "which one?")
    c.see("Filter: second plan")
    if "remember beta" not in c.text():  # both were used in the same second
        c.keys("\x1b[B")
    c.see("remember beta")
    c.keys("\r")
    c.see("ANSWER to which one?")
    assert any("remember beta" in t for t in last_prompts())


def test_session_id_and_fork(w):
    a = w.app("--session-id", UUID, "remember alpha")
    a.see("ANSWER to")
    assert list(w.pids()) == [UUID[:8]]
    a.close()
    w.stop_all()
    b = w.app("-r", UUID, "--fork-session", "in the copy")
    b.see("ANSWER to in the copy")
    copy = list(w.pids())
    assert len(copy) == 1 and copy != [UUID[:8]]
    assert any("remember alpha" in t for t in last_prompts())
    b.close()
    w.stop_all()
    w.answer("-r", UUID, "in the original")
    assert not any("in the copy" in t for t in last_prompts())
    assert any("remember alpha" in t for t in last_prompts())


def test_model(w):
    w.answer("--model", "small", "one")
    assert Model.models[-1] == "small"
    a = w.app("--model", "large", "two")
    a.see("ANSWER to two")
    assert Model.models[-1] == "large"
    sid = list(w.pids())[0]
    a.close()
    b = w.app("-r", sid, "--model", "third", "three")     # already running
    b.see("ANSWER to three")
    assert Model.models[-1] == "third"
    b.close()
    w.answer("-r", sid, "--model", "fourth", "four")
    assert Model.models[-1] == "fourth"


def test_mode_of_a_running_session(w):
    a = w.app("one")
    a.see("ANSWER to one")
    sid = list(w.pids())[0]
    a.close()
    b = w.app("-r", sid, "--permission-mode", "plan", "two")
    b.see("ANSWER to")
    b.see("plan mode")


def test_run_options(w):
    """In the TUI, after a crash of the session and after --resume."""
    os.makedirs(os.path.join(w.proj, ".fdx", "commands"))
    with open(os.path.join(w.proj, ".fdx", "commands", "greet.md"), "w") as f:
        f.write("say GREETING")
    a = w.app("--append-system-prompt", "RULE-ONE", "--tools", "Read", "--disable-slash-commands", "remember alpha")
    a.see("ANSWER to")
    assert "RULE-ONE" in day.Model.requests[-1][0]["content"]
    assert Model.tools[-1] == ["Read"], Model.tools[-1]
    sent = len(day.Model.requests)
    for command in ("/greet", "/help"):
        a.say(command)
        a.see("Commands and skills are off")
    assert len(day.Model.requests) == sent
    sid, pid = list(w.pids().items())[0]
    os.kill(pid, signal.SIGKILL)         # the TUI starts it again
    a.until("the session is back", lambda: w.pids().get(sid) not in (None, pid))
    a.until("an answer after the crash", lambda: a.say("go on") or a.pump(1) or len(day.Model.requests) > sent)
    assert "RULE-ONE" in day.Model.requests[-1][0]["content"] and Model.tools[-1] == ["Read"]
    a.close()
    # another run on the running session would not have its own options
    rc, _, err = w.run("-p", "-r", sid, "--tools", "", "x")
    assert rc == 1 and "already running" in err, (rc, err)
    w.stop_all()
    b = w.app("-r", sid, "--append-system-prompt", "RULE-TWO", "once more")
    b.until("the answer", lambda: "once more" in last_prompts()[-1])
    b.see("keeps the system prompt it began with")
    assert "RULE-ONE" in day.Model.requests[-1][0]["content"] and len(Model.tools[-1]) > 5


def test_nothing_is_ignored(w):
    for args in (["--nonsense"], ["--nonsense", "hi"], ["-c", "--nonsense"],
                 ["--restricted", "hi"],
                 ["--safe-mode"], ["--max-turns", "2", "hi"],
                 ["--disallowed-tools", "Bash"], ["fix", "the", "bug"], ["plugin", "list"]):
        a = w.app(*args)
        a.until("the end of fdx %s" % args, lambda: a.p.poll() is not None)
        a.pump(0.2)
        assert a.p.returncode == 2, (args, a.p.returncode)
        raw = a.raw.decode("utf-8", "replace")
        assert "\x1b[?1049h" not in raw and raw.startswith("fdx"), (args, raw)
    assert not w.pids() and not day.Model.requests


def test_doctor(w):
    rc, out, _ = w.run("doctor")
    assert rc == 0 and "model: stand-in (provider: openai)" in out, out
    a = w.app("hi")
    a.see("ANSWER to hi")
    a.say("/doctor")
    a.see("model: stand-in (provider: openai)")
    for line in out.splitlines():
        if "sessions" not in line and "runtime:" not in line:
            assert line.strip()[2:40] in a.text(), (line, a.text())


def write(folder, name, text):
    path = os.path.join(folder, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def test_instruction_files(w):
    """CLAUDE.md, its imports, rules and those of a folder below; /memory."""
    write(w.base, "far.md", "FAR-TEXT\n")
    write(os.path.join(w.base, "home"), ".claude/CLAUDE.md", "MINE-TEXT\n")
    write(w.proj, "CLAUDE.md", "MAIN-TEXT, see @../far.md\n")
    write(w.proj, ".claude/rules/c.md", "---\npaths: '*.c'\n---\nRULE-TEXT\n")
    write(w.proj, "sub/CLAUDE.md", "SUB-TEXT\n")
    write(w.proj, "sub/x.c", "int x;\n")
    w.answer("hello")                    # nobody to ask: without it
    first = day.Model.requests[-1][0]["content"]
    assert "MINE-TEXT" in first and "MAIN-TEXT" in first and "FAR-TEXT" not in first, first
    assert "RULE-TEXT" not in first and "SUB-TEXT" not in first, first

    a = w.app("one")
    a.see("Imports from outside this folder")
    a.see("far.md")
    a.keys("\x1b[B")
    a.keys("\r")
    a.see("ANSWER to one")
    first = day.Model.requests[-1][0]["content"]
    assert first.index("MINE-TEXT") < first.index("MAIN-TEXT") < first.index("FAR-TEXT"), first
    a.say("run: cat sub/x.c")
    a.see("Loaded ")
    a.gone("esc to interrupt")
    told = [m["content"] for m in day.Model.requests[-1] if m["role"] == "tool"][-1]
    assert "int x;" in told and "SUB-TEXT" in told and "RULE-TEXT" in told, told
    assert day.Model.requests[-1][0]["content"] == first, "the system prompt has changed"
    a.say("/memory")
    a.see("Loaded later, with a file that was used:")
    a.see("rules/c.md")
    a.close()
    b = w.app("two")                     # the answer is kept
    b.see("ANSWER to two")
    b.close()

    w.cli("trust", "revoke", w.proj)
    w.cli("trust", "grant", w.proj)
    c = w.app("three")
    c.see("Imports from outside this folder")
    c.keys("\r")                         # no, which is what is selected
    c.see("ANSWER to three")
    assert "FAR-TEXT" not in day.Model.requests[-1][0]["content"]
    c.say("/memory")
    c.see("you said no to that")


if __name__ == "__main__":
    wanted = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (wanted and name[5:] not in wanted):
            continue
        world = World()
        try:
            test(world)
            print("ok   " + name[5:], flush=True)
        except Exception as e:
            failed += 1
            print("FAIL %s: %s" % (name[5:], e if isinstance(e, AssertionError) else repr(e)), flush=True)
        finally:
            world.close()
    if failed:
        sys.exit(1)
    print("COMMAND LINE TEST PASSED")
