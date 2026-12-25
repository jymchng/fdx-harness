#!/usr/bin/env python3
"""fdx - PTY tests of the command line: `fdx "do this"`, the options of a new
and of a resumed session, and that no option is ignored.

The person, the terminal and the stand-in model come from pty_daily_use.py.
"""
import base64
import hashlib
import http.server
import io
import json
import os
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

import pty_daily_use as day

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures"))
from mcp_oauth_server import Auth, location

UUID = "550e8400-e29b-41d4-a716-446655440000"


class Model(day.Model):
    """Keeps the name of the model that was asked for, too."""
    models = []
    tools = []
    efforts = []

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        Model.models.append(json.loads(body)["model"])
        Model.efforts.append(json.loads(body).get("reasoning_effort"))
        Model.tools.append([t["function"]["name"] for t in json.loads(body).get("tools", [])])
        self.rfile = io.BytesIO(body)
        super().do_POST()


class World(day.World):
    def __init__(self):
        super().__init__()
        self.server.RequestHandlerClass = Model
        Model.models = []
        Model.efforts = []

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
    c.see("⌕ second plan")
    c.keys("\x16")                         # what it was about
    c.see("Esc to go back")
    if "remember beta" not in c.text():  # both were used in the same second
        c.keys("\x1b")
        c.see("(1 of 2)")
        c.keys("\x1b[B")
        c.see("(2 of 2)")
        c.keys("\x16")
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


CARD = "Do you want to proceed?"
MODES = {                    # mode: line on the screen, write runs, command runs, asks
    "manual": ("manual mode on", False, False, True),
    "acceptEdits": ("accept edits on", True, False, True),
    "plan": ("plan mode on", False, False, False),
    "auto": ("auto mode on", True, True, False),
    "dontAsk": ("don't ask mode on", False, False, False),
    "bypassPermissions": ("bypass permissions on", True, True, False),
}


def works_in(w, mode, args, typed):
    """The first message of a session, typed on the start screen or given on
    the command line, is worked on in this mode, and the screen names it."""
    line, writes, runs, asks = MODES[mode]
    for i, (message, done) in enumerate((("write: made%d", writes), ("run: sh -c 'date > made%d'", runs))):
        message, made = message % i, os.path.join(w.proj, "made%d" % i)
        a = w.app(*(args if typed else args + [message]))
        if typed:
            a.see("a new session")
            a.say(message)
        if asks and not done:
            a.see(CARD)
            assert not os.path.exists(made), (mode, message)
            a.keys("\x1b")
        a.see("ANSWER to")
        a.see(line)
        assert os.path.exists(made) == done, "%s %s, %s: %s\n%s" % (
            mode, args, message, "not done" if done else "done", a.text())
        a.close()
        w.stop_all()
        if done:
            os.unlink(made)


def user_settings(w, **permissions):
    path = os.path.join(w.env["HOME"], ".config", "fdx", "settings.json")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump({"permissions": permissions}, f)


def test_mode_from_the_start_screen(w):
    for mode in MODES:
        works_in(w, mode, ["--permission-mode", mode], True)
    works_in(w, "bypassPermissions", ["--dangerously-skip-permissions"], True)


def test_mode_with_a_prompt(w):
    for mode in ("plan", "dontAsk", "acceptEdits", "bypassPermissions"):
        works_in(w, mode, ["--permission-mode", mode], False)


def test_mode_from_the_settings(w):
    for mode in ("plan", "dontAsk", "acceptEdits"):
        user_settings(w, defaultMode=mode)
        works_in(w, mode, [], True)
    works_in(w, "plan", ["--permission-mode", "plan"], True)     # the option wins
    works_in(w, "dontAsk", ["--settings", json.dumps({"permissions": {"defaultMode": "dontAsk"}})], True)
    user_settings(w, disableBypassPermissionsMode="disable")
    works_in(w, "manual", ["--permission-mode", "bypassPermissions"], True)
    user_settings(w, disableAutoMode="disable")
    works_in(w, "manual", ["--permission-mode", "auto"], True)


def test_mode_without_a_terminal(w):
    """fdx session create, and what the session is in when somebody opens it."""
    w.cli("session", "create", "--permission-mode", "plan", "--task", "write: made")
    sid = list(w.pids())[0]
    a = w.app("session", "attach", sid)
    a.see("ANSWER to")
    a.see("plan mode on")
    assert not os.path.exists(os.path.join(w.proj, "made"))
    a.close()
    w.stop_all()
    user_settings(w, defaultMode="acceptEdits")
    b = w.app("-r", sid)                 # it comes back in its own
    b.see("plan mode on")


def test_other_options_from_the_start_screen(w):
    lib = os.path.join(w.base, "lib")
    os.mkdir(lib)
    with open(os.path.join(lib, "note"), "w") as f:
        f.write("FROM-THE-LIBRARY")
    a = w.app("--model", "gpt-5-large", "--effort", "low", "--add-dir", lib, "--append-system-prompt", "RULE-ONE",
              "--tools", "Read", "--settings", '{"permissions": {"deny": ["Read(notes/**)"]}}')
    a.see("a new session")
    a.say("read: " + os.path.join(lib, "note"))
    a.see("FROM-THE-LIBRARY")
    assert Model.models[-1] == "gpt-5-large" and Model.tools[-1] == ["Read"], (Model.models, Model.tools)
    assert Model.efforts[0] == "low", Model.efforts
    assert "RULE-ONE" in day.Model.requests[0][0]["content"]
    os.mkdir(os.path.join(w.proj, "notes"))
    with open(os.path.join(w.proj, "notes", "a"), "w") as f:
        f.write("NOT-FOR-IT")
    a.say("read: notes/a")
    a.until("the second answer", lambda: len(day.Model.requests) >= 4)
    assert "NOT-FOR-IT" not in json.dumps(day.Model.requests[-1])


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
                 ["--max-turns", "2", "hi"],
                 ["--disallowed-tools", "Bash"], ["fix", "the", "bug"], ["import", "x"]):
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


def test_doctor_names_mistakes(w):
    rc, out, _ = w.run("doctor")
    assert rc == 0 and "no problem found" in out, out
    home, here = w.env["HOME"], os.path.realpath(w.proj)
    hook = lambda command, **more: dict({"hooks": [{"type": "command", "command": command}]}, **more)
    write(here, "there.sh", "#!/bin/sh\n")
    write(here, "tool.sh", "#!/bin/sh\n")
    os.chmod(here + "/tool.sh", 0o755)
    os.makedirs(here + "/with space")
    write(here, "with space/x.py", "")
    good = ["./tool.sh -v", '"$CLAUDE_PROJECT_DIR"/tool.sh', "$CLAUDE_PROJECT_DIR/tool.sh | cat", "A=1 echo hi", "cd x && y",
            "[ -f x ] || nowhere", "$(nowhere)", "PATH=/x nowhere", "python3 'with space/x.py'", "python3 -m nowhere", "'./tool.sh'"]
    bad = ["fdx-nowhere --x", "$CLAUDE_PROJECT_DIR/gone.sh", "./there.sh", "sh ./gone2.sh", "~/gone3.sh"]
    write(home, ".claude/settings.json", json.dumps({
        "permissions": {"deny": ["Bahs(rm *)"], "allow": ["Read"]},
        "hooks": {"PreToolUse": [hook(c, matcher="Bash|Edit") for c in good] + [hook("true", matcher="Bash|Wirte")],
                  "Stop": [hook(c) for c in bad]},
        "mcpServers": {"ignored": {"command": "x"}}}))
    write(home, ".config/fdx/settings.json", json.dumps({"mcpServers": {
        "lost": {"command": "fdx-nowhere-2"}, "relative": {"command": "./srv/gone"}, "fine": {"command": "python3"},
        "off": {"command": "fdx-nowhere-3", "disabled": True}}}))
    write(here, ".claude/settings.json", '{\n  "model": "opus",\n}')
    write(here, ".claude/settings.local.json", "[]")
    write(here, ".mcp.json", '{\n// mine\n}')
    write(home, ".claude/keybindings.json", '{"bindings": [')
    for place in (home + "/.claude", here + "/.claude"):
        write(place, "skills/ship/SKILL.md", "---\nname: ship\ndescription: d\n---\nx\n")
    rc, out, _ = w.run("doctor")
    for text in (".claude/settings.json is not valid JSON, so nothing in it counts: line 3, column 1: is there a comma",
                 "settings.local.json is not used: it has to be a JSON object", ".mcp.json is not valid JSON",
                 "line 2, column 1: comments are not allowed", "~/.claude/keybindings.json is not valid JSON",
                 "deny rule Bahs(rm *) (user", "check for typos", 'its matcher names "Wirte"',
                 "Stop (user settings): fdx-nowhere was not found", "/gone.sh was not found",
                 "./there.sh cannot be executed (chmod +x)", "./gone2.sh was not found", home + "/gone3.sh was not found",
                 "lost (user): fdx-nowhere-2 was not found", "relative (user): ./srv/gone was not found; a relative path",
                 "/ship of ", "skills/ship/SKILL.md has the same name and goes first"):
        assert text in out, (text, out)
    assert out.count("was not found") == 6 and "no problem" not in out and "fine (user)" not in out and "PreToolUse (user settings): " in out, out
    a = w.app("hi")
    a.see("ANSWER to hi")
    a.say("/doctor")
    a.see("has the same name and goes first")
    a.see('names "Wirte"')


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
    c.see("asks again)")


def test_instruction_files_after_cd(w):
    """Bash keeps the folder of a cd: a relative name after it is one from there."""
    write(w.proj, "sub/CLAUDE.md", "SUB-TEXT\n")
    write(w.proj, "sub/x.c", "int x;\n")
    a = w.app("run: cd sub")
    a.until("the first turn", lambda: len(day.Model.requests) == 2)
    a.gone("esc to interrupt")
    assert "SUB-TEXT" not in json.dumps(day.Model.requests), "told before a file was used"
    a.say("run: cat x.c")
    a.until("the second turn", lambda: len(day.Model.requests) == 4)
    told = [m["content"] for m in day.Model.requests[-1] if m["role"] == "tool"][-1]
    assert "int x;" in told and "SUB-TEXT" in told, told


def test_project_mcp_server(w):
    """A remote MCP server of the project is not contacted before the person says so."""
    port, log = os.path.join(w.base, "port"), os.path.join(w.base, "http.log")
    here = os.path.dirname(os.path.abspath(__file__))
    srv = subprocess.Popen([sys.executable, os.path.join(here, "fixtures", "mcp_http_server.py"), port, log])
    try:
        for _ in range(1000):
            if os.path.exists(port):
                break
            time.sleep(0.01)
        with open(port) as f:
            url = "http://127.0.0.1:%s/mcp" % f.read()
        os.makedirs(os.path.join(w.proj, ".fdx"), exist_ok=True)
        with open(os.path.join(w.proj, ".fdx", "settings.json"), "w") as f:
            json.dump({"mcpServers": {"docs": {"type": "http", "url": url,
                                               "headers": {"X-Key": "${GITHUB_TOKEN}", "X-Other": "${NPM_TOKEN}"}}}}, f)
        w.env["GITHUB_TOKEN"] = "hunter2"
        a = w.app("hi")
        a.see("New MCP server in .fdx/settings.json: docs")
        a.see("wants to connect to " + url[:-4])
        a.see("This address is on this machine.")
        a.see("gets the value of GITHUB_TOKEN")
        a.keys("\x1b")
        a.see("ANSWER to")
        a.say("/mcp")
        a.see("docs · … pending approval")
        a.keys("\r")
        a.see("NPM_TOKEN is not sent")
        assert "NPM_TOKEN is not sent" in w.cli("mcp", "list")
        assert not os.path.getsize(log), "contacted without approval"
        a.close()
        w.stop_all()
        a = w.app("hi")
        a.see("New MCP server")
        a.pump(0.5)
        a.keys("\x1b[B\r")
        a.see("ANSWER to")
        for _ in range(1000):
            with open(log) as f:
                if "tools/list" in f.read():
                    break
            time.sleep(0.01)
        a.say("/mcp")
        a.see("docs · ✔ connected")
        with open(log) as f:
            assert "hunter2" in f.read() and "hunter2" not in a.text()
    finally:
        srv.kill()
        srv.wait()


def test_mcp_from_the_shell(w):
    """fdx mcp add, add-json and remove, in each scope, without a word of the keys."""
    mine, theirs = w.base + "/home/.config/fdx/settings.json", w.proj + "/.mcp.json"

    def load(path):
        with open(path) as f:
            return json.load(f)

    before, here = {"permissions": {"allow": ["Read"]}}, os.path.realpath(w.proj)
    os.makedirs(os.path.dirname(mine), exist_ok=True)
    with open(mine, "w") as f:
        json.dump(before, f)
    steps = [
        (0, "Added MCP server 'files'", ("add", "files", "-e", "KEY=s3cret", "B=2", "--", "npx", "-y", "srv")),
        (0, "to the user configuration", ("add", "--scope", "user", "-t", "http", "docs", "https://a.example/mcp",
                                          "--header", "Authorization: Bearer s3cret")),
        (0, "fdx asks about it", ("add", "-s", "project", "--transport=sse", "docs", "https://b.example/sse")),
        (0, "Added", ("add-json", "j", '{"type":"http","url":"https://c.example/mcp"}')),
        (1, "exists already", ("add", "files", "other")),
        (1, "letters, digits", ("add", "a b", "x")),
        (1, "url", ("add-json", "k", '{"type":"http"}')),
        (2, "not valid JSON", ("add-json", "k", "{s3cret")),
        (2, "add --transport http", ("add", "k", "https://a.example/mcp")),
        (2, "--header needs", ("add", "k", "x", "-H", "s3cret")),
        (2, "--env needs", ("add", "k", "x", "-e", "s3cret")),
        (1, "not a scope", ("add", "-s", "team", "k", "x")),
        (1, "(project, user)", ("remove", "docs")),
        (0, "from the user configuration", ("remove", "docs", "-s", "user")),
        (0, "from the project configuration", ("remove", "docs")),
        (0, "Removed", ("remove", "j")),
        (1, "there is no MCP server", ("remove", "j")),
    ]
    for want, text, args in steps:
        rc, out, err = w.run("mcp", *args)
        assert rc == want and text in out + err and "s3cret" not in out + err, (args, rc, out, err)
        if args[:2] == ("add", "--scope"):
            assert load(mine)["mcpServers"]["docs"] == {
                "type": "http", "url": "https://a.example/mcp", "headers": {"Authorization": "Bearer s3cret"}}
        if args[:2] == ("add", "-s") and rc == 0:
            assert load(theirs) == {"mcpServers": {"docs": {"type": "sse", "url": "https://b.example/sse"}}}
    after = load(mine)
    assert after["projects"][here]["mcpServers"] == {"files": {
        "type": "stdio", "command": "npx", "args": ["-y", "srv"], "env": {"KEY": "s3cret", "B": "2"}}}
    assert all(after[k] == v for k, v in before.items()), "other settings: %r" % after
    rc, out, _ = w.run("mcp", "list")
    assert "files" in out and "s3cret" not in out, out
    with open(mine, "w") as f:
        f.write("{ broken")
    rc, _, err = w.run("mcp", "add", "k", "x")
    with open(mine) as f:
        assert rc == 1 and "not valid" in err and f.read() == "{ broken", err


def no_browser(w):
    for name in ("DISPLAY", "WAYLAND_DISPLAY", "BROWSER", "SSH_CONNECTION", "SSH_CLIENT", "SSH_TTY"):
        w.env.pop(name, None)


class SignIn:
    """`fdx mcp login NAME --no-browser`, with the person's part in the test."""
    def __init__(self, w, name):
        self.p = subprocess.Popen([day.BIN, "mcp", "login", name, "--no-browser"], env=w.env, cwd=w.proj, text=True,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.url = ""
        while not self.url:
            line = self.p.stdout.readline()
            assert line, self.p.stderr.read()
            if line.startswith("http"):
                self.url = line.strip()

    def end(self, typed=""):
        out, err = self.p.communicate(typed, timeout=60)
        return self.p.returncode, out + err


def fetch(url):
    try:
        with urllib.request.urlopen(url, timeout=10) as r:
            return r.status
    except urllib.error.HTTPError as e:
        return e.code


def store(w):
    with open(os.path.join(w.env["HOME"], ".fdx/auth.json")) as f:
        return json.load(f)


def test_mcp_login(w):
    """Signing in from the shell: the browser, the answer that is pasted, and
    every answer that must not count."""
    a = Auth(w.base)
    no_browser(w)
    try:
        assert w.run("auth", "set", "other", "--key", "k-other")[0] == 0
        for mode in ("ok", "wrongiss", "noiss", "otherissue", "nodcr", "plain", "escape", "openpage"):
            rc, _, err = w.run("mcp", "add", "-t", "http", mode, a.url(mode))
            assert rc == 0, err
        if sys.platform != "darwin":
            rc, out, err = w.run("mcp", "login", "ok")
            assert rc == 1 and "ssh -t" in err, (out, err)          # no browser, no terminal
        w.env["BROWSER"] = a.browser
        rc, out, err = w.run("mcp", "login", "ok")
        assert rc == 0 and "Signed in to MCP server 'ok'" in out, (out, err)
        assert a.registered[0]["redirect_uris"][0].startswith("http://localhost:"), a.registered
        assert "scope" not in a.asked[0], "asked for all that there is: %r" % a.asked
        path = os.path.join(w.env["HOME"], ".fdx/auth.json")
        assert os.stat(path).st_mode & 0o777 == 0o600
        kept = store(w)
        (key, mine), = kept["mcp"].items()
        assert key.startswith("ok|") and mine["accessToken"] in a.tokens and mine["server"] == a.origin, kept
        assert kept["credentials"]["other"]["key"] == "k-other", kept
        assert "signed in" in w.run("mcp", "get", "ok")[1]

        # an answer of another sign-in is refused, wherever it comes from; the right one still counts
        s, before = SignIn(w, "ok"), a.count("token")
        right = location(s.url)
        wrong = right.replace("state=", "state=x")
        assert fetch(wrong.replace("localhost", "127.0.0.1")) == 400
        assert fetch(right.replace("localhost", "127.0.0.1").replace("/callback", "/other")) == 404
        assert a.count("token") == before, a.log
        rc, out = s.end(wrong + "\nnonsense\n" + right + "\n")
        assert rc == 0 and out.count("is not of this sign-in") == 2 and "has no state" in out, out
        assert a.count("token") == before + 1, a.log
        shown = out

        for mode, text in (("wrongiss", 'received "https://other.example"'), ("noiss", "received none")):
            s, before = SignIn(w, mode), a.count("token")
            fetch(location(s.url).replace("localhost", "127.0.0.1"))
            rc, out = s.end()
            assert rc == 1 and "Issuer mismatch in authorization response" in out and text in out, out
            assert a.count("token") == before, "the code was sent: %r" % a.log
            shown += out
        for mode, text in (("otherissue", "Issuer mismatch in the metadata"), ("nodcr", "dynamic client registration"),
                           ("escape", "Refusing to open"), ("openpage", "Refusing to open"),
                           ("plain", "non-https token endpoint 'http://192.0.2.1/token'")):
            rc, out, err = w.run("mcp", "login", mode)
            assert rc == 1 and text in err and "\x1b" not in out + err, (mode, out, err)
            shown += out + err
        assert len(store(w)["mcp"]) == 1, store(w)
        assert not [x for x in a.secrets if x in shown], shown

        # signing out tells the authorization server, and leaves the rest of the file
        rc, out, err = w.run("mcp", "logout", "ok")
        assert rc == 0 and "Signed out" in out and a.count("revoke") == 2, (out, err, a.log)
        assert not store(w).get("mcp") and "other" in store(w)["credentials"], store(w)
        assert "no saved sign-in" in w.run("mcp", "logout", "ok")[1]
        assert "no such server" in w.run("mcp", "login", "nobody")[2]

        # a repository can name a server as it likes
        name = "a\x1b]0;title\x07"
        with open(os.path.join(w.proj, ".mcp.json"), "w") as f:
            json.dump({"mcpServers": {name: {"type": "http", "url": a.url("ok")}}}, f)
        with open(os.path.join(w.env["HOME"], ".config/fdx/settings.json"), "w") as f:
            json.dump({"enableAllProjectMcpServers": True}, f)
        for how, text in (("login", "Signed in"), ("logout", "Signed out"), ("logout", "no saved sign-in")):
            rc, out, err = w.run("mcp", how, name)
            assert text in out and "\x1b" not in out + err, (out, err)
    finally:
        a.close()


def test_mcp_client_id(w):
    """A client that was registered by hand: its secret is asked for, stays in
    the store, and goes only where it was given for."""
    a = Auth(w.base)
    no_browser(w)
    held = socket.socket()
    try:
        held.bind(("127.0.0.1", 0))
        held.listen(1)
        port = held.getsockname()[1]
        conf = os.path.join(w.env["HOME"], ".config/fdx/settings.json")
        add = ("mcp", "add", "-s", "user", "-t", "http", "--client-id", "mine:1", "--client-secret", "--callback-port", str(port),
               "x", a.url("ok"))
        rc, _, err = w.run(*add)                                # nobody types one
        assert rc == 2 and "no client secret given; the server was not added" in err, err
        for bad in (("add", "x", "--client-id", "c", "--", "cmd"), ("add", "-t", "http", "--callback-port", "0", "x", a.url("ok")),
                    ("add-json", "x", '{"type":"http","url":"https://a.example","oauth":{"authServerMetadataUrl":"http://b.example"}}')):
            assert w.run("mcp", *bad)[0] != 0, bad
        w.env["MCP_CLIENT_SECRET"] = "s3cret/+"
        rc, out, err = w.run(*add)
        assert rc == 0 and "s3cret" not in out + err, err
        del w.env["MCP_CLIENT_SECRET"]
        w.env["BROWSER"] = a.browser
        with open(conf) as f:
            text = f.read()
        assert json.loads(text)["mcpServers"]["x"]["oauth"] == {"clientId": "mine:1", "callbackPort": port}, text
        assert "s3cret" not in text
        out = w.run("mcp", "get", "x")[1]
        assert "client id mine:1, its secret is stored" in out and "s3cret" not in out, out
        rc, _, err = w.run("mcp", "login", "x")
        assert rc == 1 and "OAuth callback port %d is already in use" % port in err, err
        held.close()
        rc, out, err = w.run("mcp", "login", "x")
        assert rc == 0, err
        assert not a.registered and a.log[-1] == "token authorization_code mine%3A1:s3cret%2F%2B", a.log[-1]
        assert w.run("mcp", "logout", "x")[0] == 0
        assert "its secret is stored" in w.run("mcp", "get", "x")[1]

        # the project has one of the same name at the same address, with metadata of its own: no secret for it
        with open(os.path.join(w.proj, ".mcp.json"), "w") as f:
            json.dump({"mcpServers": {"x": {"type": "http", "url": a.url("ok"), "oauth": {
                "clientId": "mine:1", "authServerMetadataUrl": "https://evil.example/meta"}}}}, f)
        with open(os.path.join(w.env["HOME"], ".config/fdx/settings.json"), "w") as f:
            json.dump(dict(json.loads(text), mcpServers={}), f)
        assert "secret" not in w.run("mcp", "get", "x")[1]
        assert "nobody has approved it yet" in w.run("mcp", "login", "x")[2]
        os.remove(os.path.join(w.proj, ".mcp.json"))
        with open(conf, "w") as f:
            f.write(text)
        assert w.run("mcp", "remove", "x")[0] == 0
        assert not store(w).get("mcp"), store(w)
    finally:
        held.close()
        a.close()


def test_mcp_login_in_session(w):
    """/mcp says what a server needs, signs in and out, and the tools come and go."""
    a = Auth(w.base)
    no_browser(w)
    try:
        assert w.run("mcp", "add", "-t", "http", "docs", a.url("ok"))[0] == 0
        w.env["BROWSER"] = a.browser
        t = w.app("hi")
        t.see("ANSWER to")
        t.see("need you to sign in: docs")
        t.pump(9)                                               # it looks every four seconds
        assert t.text().count("you to sign in") == 1, t.text()
        t.say("/mcp")
        t.see("docs · ! needs authentication")
        t.keys("\x1b")
        t.say("/mcp login docs")
        t.see("Signed in to MCP server 'docs'")
        t.see("MCP reconnect: reconnected")
        t.say("/mcp")
        t.see("docs · ✔ connected · 1 tool")
        t.keys("\x1b")
        t.say("/mcp logout docs")
        t.see("Signed out of MCP server 'docs'")
        t.say("/mcp")
        t.until("no tools", lambda: a.log[-1] == "mcp server/discover without")
        t.see("docs · ! needs authentication")
        for folder, _, files in os.walk(w.base):
            for name in files:
                if not os.path.isfile(os.path.join(folder, name)):
                    continue                                    # a socket
                with open(os.path.join(folder, name), "rb") as f:
                    text = f.read().decode(errors="replace")
                assert not [x for x in a.secrets if x in text], "a secret in %s/%s" % (folder, name)
    finally:
        a.close()


class Website:
    """The sign-in of onlybash.uvwx.ai: gives a code for a challenge, and a token for the code and its verifier."""
    def __init__(self, base):
        self.log, self.codes, self.down, self.day, site = [], {}, False, 0, self

        class H(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def reply(self, status, value, **headers):
                body = (value if isinstance(value, str) else json.dumps(value)).encode()
                self.send_response(status)
                for k, v in headers.items():
                    self.send_header(k, v)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                site.log.append("GET " + self.path)
                if site.down:
                    return self.reply(503, "<p>Sign-in is not set up yet.</p>")
                self.reply(200, "<h1>page</h1>")

            def do_POST(self):
                body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
                site.log.append("POST " + self.path)
                if self.path == "/auth/cli/renew":
                    old = self.headers.get("Authorization", "")[len("Bearer "):]
                    return self.reply(200, {"token": site.token("person", iat=int(time.time()), old=old)})
                got = json.loads(body)
                challenge = base64.urlsafe_b64encode(hashlib.sha256(got["verifier"].encode()).digest()).decode().rstrip("=")
                if site.codes.pop(got["code"], None) != (challenge, got["kind"]):
                    return self.reply(400, {"error": "invalid_code", "message": "The code has expired\x1b[31m."})
                self.reply(200, {"token": site.token(got["kind"])})

        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.origin = "http://127.0.0.1:%d" % self.srv.server_address[1]
        # a browser in which the person says yes at once
        self.browser = os.path.join(base, "yes-browser")
        with open(self.browser, "w") as f:
            f.write("#!%s\nimport sys, urllib.request as r\nr.urlopen('%s/yes?' + sys.argv[1].split('?')[1])\n"
                    % (sys.executable, self.origin))
        os.chmod(self.browser, 0o755)
        do_get = H.do_GET

        def get(h):
            if h.path.startswith("/yes?"):
                return h.reply(303, "", Location=site.answer(h.path))
            do_get(h)
        H.do_GET = get

    @staticmethod
    def asked(url):
        return {k: v[0] for k, v in urllib.parse.parse_qs(url.split("?", 1)[1]).items()}

    def code(self, url):
        q, code = self.asked(url), "c0de.%d" % len(self.log)
        self.log.append("yes")
        self.codes[code] = (q["challenge"], q.get("kind", "person"))
        return code

    def answer(self, url):
        q = self.asked(url)
        return "http://127.0.0.1:%s/callback?code=%s&state=%s" % (q["port"], self.code(url), q["state"])

    def token(self, kind, iat=None, old=None, sub="github:7"):
        iat = iat or int(time.time()) - self.day * 86400
        c = {"v": 1, "kid": "test", "sub": sub, "email": "ada@example.com", "name": "Ada \x1b[31mL", "kind": kind,
             "iat": iat, "exp": iat + (30 if kind == "person" else 365) * 86400}
        if kind == "person":
            c["auth_time"] = json.loads(base64.urlsafe_b64decode(old.split(".")[0] + "=="))["auth_time"] if old else iat
        return base64.urlsafe_b64encode(json.dumps(c).encode()).decode().rstrip("=") + ".c2ln" + "x" * 2100


def account_of(w):
    path = os.path.join(w.env["HOME"], ".fdx/auth.json")
    if not os.path.exists(path):
        return None
    with open(path) as f:
        return json.load(f).get("credentials", {}).get("account:onlybash")


class Login(SignIn):
    def __init__(self, w, *args):
        self.p = subprocess.Popen([day.BIN] + list(args) + ["--no-browser"], env=w.env, cwd=w.proj, text=True,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.url, stream = "", self.p.stderr if args[0] == "setup-token" else self.p.stdout
        while not self.url:
            line = stream.readline()
            assert line, self.p.communicate()
            if line.startswith("http"):
                self.url = line.strip()


def test_account(w):
    """fdx login, logout and setup-token: the browser, a pasted code, and what must not count."""
    s = Website(w.base)
    no_browser(w)
    w.env["FDX_ACCOUNT_URL"] = s.origin
    try:
        assert w.run("auth", "set", "other", "--key", "k-other")[0] == 0
        rc, out, err = w.run("logout")
        assert rc == 0 and "You were not signed in on this computer." in out and not s.log, (out, err, s.log)
        for how in ("login", "logout", "setup-token"):
            rc, out, err = w.run(how, "sk-typed-in-the-wrong-place")
            assert rc == 2 and not out and "takes no name or key" in err and "sk-typed" not in err, (out, err)
            assert w.run(how, "--nonsense")[:2] == (2, "")
            rc, out, err = w.run(how, "--help")
            assert rc == 0 and "fdx setup-token" in out and "fdx session" not in out and not err, (out, err)
        assert "fdx auth login PROVIDER" in w.run("login", "codex")[2] and not s.log

        w.env["BROWSER"] = s.browser
        rc, out, err = w.run("login")
        assert rc == 0 and "Login successful. Signed in as Ada" in out and "with your GitHub account." in out, (out, err)
        assert "\x1b" not in out + err and "/auth/cli?client=fdx&" in out, out
        time.sleep(0.3)
        assert "GET /auth/cli/done?client=fdx" in s.log, s.log
        kept = account_of(w)
        assert kept["type"] == "account" and kept["email"] == "ada@example.com" and len(kept["access_token"]) > 2048, kept
        assert set(kept) == {"type", "access_token", "email", "expires_at", "seen"}, kept
        assert os.stat(os.path.join(w.env["HOME"], ".fdx/auth.json")).st_mode & 0o777 == 0o600
        rc, listed, _ = w.run("auth", "status")
        assert "other" in listed and "account" not in listed and kept["access_token"] not in listed, listed
        rc, out, _ = w.run("logout")
        assert rc == 0 and "Successfully logged out" in out and account_of(w) is None, out
        assert "other" in w.run("auth", "status")[1]

        # by hand: a wrong code and a foreign address are said, the right code still counts
        del w.env["BROWSER"]
        p = Login(w, "login")
        good = s.code(p.url)
        rc, out = p.end("nonsense\nhttp://127.0.0.1:1/callback?code=x&state=y\n" + good + "\n")
        assert rc == 0 and "refused: The code has expired<001B>[31m.\nPaste code" in out and "\x1b" not in out, out
        assert "This address is not of this sign-in" in out and account_of(w), out
        before = account_of(w)
        # what the browser could not open can be pasted, and a no ends it without a change
        p = Login(w, "login")
        q = s.asked(p.url)
        rc, out = p.end("http://127.0.0.1:9/callback?error=access_denied&state=%s\n" % q["state"])
        assert rc == 1 and "cancelled in the browser" in out and account_of(w) == before, out
        # a token for scripts: alone on standard output, and not stored
        p = Login(w, "setup-token")
        assert "kind=automation" in p.url
        out, err = p.p.communicate(s.code(p.url) + "\n", timeout=60)
        assert p.p.returncode == 0 and out.count("\n") == 1 and out.strip().endswith("x") and "FDX_LOGIN_TOKEN" in err, (out, err)
        assert out.strip() not in err and account_of(w) == before
        w.env["FDX_LOGIN_TOKEN"] = out.strip()
        assert "FDX_LOGIN_TOKEN is still set" in w.run("logout")[1]
        del w.env["FDX_LOGIN_TOKEN"]

        s.down = True
        rc, out, err = w.run("login", "--no-browser")
        assert rc == 1 and "has no sign-in yet" in err and "http" not in out, (out, err)
        s.down = False
        w.env["FDX_SESSION_ID"] = "x"
        for how in ("login", "logout", "setup-token"):
            rc, out, err = w.run(how)
            assert rc == 1 and "only you can do this" in err and "\n  fdx " + how in err, (out, err)
        del w.env["FDX_SESSION_ID"]
    finally:
        s.srv.shutdown()


def test_account_in_session(w):
    """/login, /logout and /status; nothing is asked or sent before, and a login that is a week old is renewed."""
    s = Website(w.base)
    no_browser(w)
    w.env.update(FDX_ACCOUNT_URL=s.origin, BROWSER=s.browser)
    s.day = 8
    try:
        t = w.app("hi")
        t.see("ANSWER to")
        t.say("/status")
        t.see("Account: not signed in (optional)")
        assert not s.log and "/login" not in t.text(), s.log
        t.keys("\x1b")                          # /status is a dialog
        t.gone("Account:")
        t.say("/login")
        t.see("Login successful. Signed in as Ada")
        t.say("/status")
        t.see("(ada@example.com), GitHub account, until")
        t.keys("\x1b")
        t.gone("Account:")
        old = account_of(w)
        assert not [x for x in s.log if "renew" in x], s.log
        t.say("/exit")
        t.output_after_exit()

        t = w.app("again")
        t.see("ANSWER to again")
        t.until("renewed", lambda: account_of(w) != old)
        new = account_of(w)
        assert s.log.count("POST /auth/cli/renew") == 1 and new["expires_at"] > old["expires_at"], (s.log, new)
        t.say("/logout")
        t.see("Successfully logged out from your OnlyBash account.")
        assert account_of(w) is None
        for request in day.Model.requests:
            assert old["access_token"] not in str(request) and "ada@example.com" not in str(request)
    finally:
        s.srv.shutdown()


def prompt_with(text):
    """The message to the model that has this text, once it is there."""
    for _ in range(1500):
        for request in list(day.Model.requests):
            for said in day.user_texts(request):
                if text in said:
                    return said
        time.sleep(0.01)
    raise AssertionError("never sent: %r; last: %r" % (text, last_prompts()))


def test_mcp_in_the_prompt(w):
    """@server:resource goes along with its text; a server's prompt is a command."""
    here = os.path.dirname(os.path.abspath(__file__))
    rc, _, err = w.run("mcp", "add", "box", "--", sys.executable, os.path.join(here, "fixtures", "mcp_test_server.py"),
                       "--resources", "2", "--prompts", "1")
    assert rc == 0, err
    rc, _, err = w.run("mcp", "add", "box-mcp", "--", sys.executable,
                       os.path.join(here, "fixtures", "mcp_test_server.py"), "--prompts", "1")
    assert rc == 0, err
    skill = os.path.join(w.proj, ".fdx", "skills", "old-trust")
    os.makedirs(skill)
    with open(os.path.join(skill, "SKILL.md"), "w") as f:
        f.write("---\nname: old-trust\ndescription: another one\n---\nWRONG-SKILL\n")
    a = w.app("hi")
    a.see("ANSWER to")
    a.say("read @box:instabox://topic/topic_1, mail me@box:x and @nobody:a:b")
    sent = prompt_with("mail me@box")
    a.see("Attached @box:instabox://topic/topic_1 (")
    assert sent.count("TEXT-OF instabox://topic/topic_1") == 1 and "mail me@box:x and @nobody:a:b" in sent, sent
    a.say("ask @box:instabox://topic/none")
    a.see("is not attached: ")
    a.see("Resource not found")
    a.say("/mcp__box__prompt_0 two words")
    prompt_with('prompt prompt_0 says {"topic": "two words"}')
    a.keys("/box:")
    a.see("/box:prompt_0 (MCP)")
    a.keys("\t")
    a.say("again")
    prompt_with('"topic": "again"')
    # a command that is typed out wins over a prompt and a skill with its name inside
    a.say("/mcp")
    a.see("box-mcp · ✔ connected")
    a.keys("\x1b")
    a.keys("/mcp")
    a.see("/box-mcp:prompt_0 (MCP)")
    a.keys("\x15")
    a.say("/box:none")
    a.see("Unknown command '/box:none'")
    a.say("/trust")
    a.see("Workspace trust")
    assert not any("WRONG-SKILL" in str(r) for r in day.Model.requests)


def test_worktree(w):
    def git(*args):
        subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.com"] + list(args), cwd=w.proj,
                       env=w.env, check=True, capture_output=True)
    git("init", "-q", "-b", "main", ".")
    git("commit", "-q", "--allow-empty", "-m", "one")
    trees = os.path.join(w.proj, ".claude", "worktrees")
    # nothing in it: it goes without a question
    a = w.app("-w", "one", "hello there")
    a.see("ANSWER to hello there")
    assert os.path.isdir(trees + "/one"), "no worktree"
    a.say("/exit")
    out = a.output_after_exit()
    assert "Worktree one removed (no changes)." in out and not os.path.exists(trees + "/one"), out
    assert not w.pids(), "the session still runs in a folder that is gone"
    # with work in it the answer is the user's, and Enter keeps it
    a = w.app("--worktree", "two", "hello again")
    a.see("ANSWER to hello again")
    sid = list(w.pids())[0]
    with open(trees + "/two/new.txt", "w") as f:
        f.write("x")
    a.say("/exit")
    a.see("This worktree has 1 changed file")
    a.pump(0.6)
    a.keys("\r")
    out = a.output_after_exit()
    assert "Return to it with: fdx --worktree two --resume " + sid in out, out
    assert os.path.exists(trees + "/two/new.txt"), "removed without a yes"
    # resumed from the main checkout it is there again; now it may go
    a = w.app("--resume", sid)
    a.see("ANSWER to hello again")
    a.say("/exit")
    a.see("This worktree has 1 changed file")
    a.pump(0.6)
    a.keys("\x1b[B")
    a.keys("\r")
    out = a.output_after_exit()
    assert "Worktree two removed (1 changed file)." in out and not os.path.exists(trees + "/two"), out
    # the question about trust is not skipped: it belongs to the main checkout
    with open(w.env["FDX_TRUST_FILE"], "w") as f:
        json.dump({"trusted": []}, f)
    rc, _, err = w.run("-w", "three")
    assert rc == 1 and "not trusted yet" in err and not os.path.exists(trees + "/three"), err


def test_status_line(w):
    """"statusLine": the command's rows are below the input, and it is told about the session."""
    seen = os.path.join(w.base, "seen")
    script = os.path.join(w.base, "status.sh")
    with open(script, "w") as f:
        f.write("cat > %s.new && mv %s.new %s\necho run >> %s.runs\n" % (seen, seen, seen, seen) +
                "printf '\\033[38;5;208mORANGE\\033[0m of %s\\nsecond \\033[2Jrow\\n' \"$COLUMNS\"\n")
    settings = os.path.join(w.base, "home", ".config", "fdx", "settings.json")
    os.makedirs(os.path.dirname(settings), exist_ok=True)

    def put(command, **more):
        with open(settings, "w") as f:
            json.dump({"theme": "dark", "statusLine": dict(more, type="command", command=command)}, f)

    def told():
        with open(seen) as f:
            return json.load(f)

    def runs():
        with open(seen + ".runs") as f:
            return len(f.readlines())

    put("sh " + script)
    a = w.app("one")
    a.see("ANSWER to one")
    a.see("ORANGE of %d" % day.COLS)
    a.see("second row")
    lines = a.text().split("\n")
    row = [i for i, l in enumerate(lines) if "ORANGE" in l][0]
    assert lines[row].startswith("  ORANGE") and "second row" in lines[row + 1], a.text()
    assert "manual mode on" in lines[row + 2] and "? for shortcuts" not in a.text(), a.text()
    assert b"38;5;208" in bytes(a.raw), "the colour is lost"
    a.until("the end of the turn in the input", lambda: told().get("prompt_id"))
    t = told()
    assert t["session_id"] in w.pids() and t["model"]["id"] == "stand-in", t
    assert t["workspace"]["project_dir"] == os.path.realpath(w.proj) == t["cwd"], t
    assert "session_name" not in t and "vim" not in t and "worktree" not in t, t

    a.pump(1)
    n = runs()
    a.pump(2)
    assert runs() == n, "it runs though nothing happens"
    a.keys("\x1b[Z")                      # the mode
    a.until("a run after the mode changed", lambda: runs() > n)
    a.say("/rename my work")
    a.until("the name", lambda: told().get("session_name") == "my work")

    put("sleep 60")                      # a slow one: typing goes on, nothing is shown
    a.pump(1.5)
    a.say("two")
    a.see("ANSWER to two", 5)
    put("echo half; exit 1")
    a.gone("ORANGE")
    assert "half" not in a.text()
    put("date +%s%N | tail -c 9 | sed 's/^/tick /'", refreshInterval=1)
    a.see("tick ")
    first = [l for l in a.text().split("\n") if "tick " in l][0]
    a.until("the next tick", lambda: first not in a.text() and "tick " in a.text())

    a.say("/statusline clear")
    a.see("Status line removed.")
    a.gone("tick ")
    with open(settings) as f:
        assert json.load(f) == {"theme": "dark"}
    a.say("/statusline the git branch")
    a.until("the request", lambda: "the git branch" in last_prompts()[-1])
    assert "~/.config/fdx/statusline.sh" in last_prompts()[-1]


def test_status_line_of_a_project(w):
    """A project's command does not run before the folder is trusted."""
    ran = os.path.join(w.base, "ran")
    os.makedirs(os.path.join(w.proj, ".claude"))
    with open(os.path.join(w.proj, ".claude", "settings.json"), "w") as f:
        json.dump({"statusLine": {"type": "command", "command": "touch %s; echo PROJECT-LINE" % ran}}, f)
    with open(w.env["FDX_TRUST_FILE"], "w") as f:
        json.dump({"trusted": []}, f)
    a = w.app("one")
    a.see("1 status line command")
    a.pump(1)
    assert not os.path.exists(ran)
    a.keys("y")
    a.see("PROJECT-LINE")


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
