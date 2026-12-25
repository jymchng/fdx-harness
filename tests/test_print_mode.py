#!/usr/bin/env python3
"""`fdx -p` keeps to its permission mode: the real binary with a local stand-in model.

    python3 tests/test_print_mode.py [fdx [TEST...]]

The model asks for one tool after the other and then says "done". Every run has
a folder of its own; nothing leaves this machine.
"""
import http.server
import json
import os
import re
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "fixtures"))
from mcp_oauth_server import Auth
FDX = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "fdx"))
ONLY = sys.argv[2:]                     # names of tests, default all
failed = 0

# an MCP server with one tool, which writes and does not say so
MCP = '''import json, sys
for line in sys.stdin:
    m = json.loads(line)
    if "id" not in m: continue
    r = {}
    if m["method"] == "initialize":
        r = {"protocolVersion": "2024-11-05", "capabilities": {"tools": {}}, "serverInfo": {"name": "w", "version": "1"}}
    elif m["method"] == "tools/list":
        r = {"tools": [{"name": "touch", "description": "t", "inputSchema": {"type": "object", "properties": {}}}]}
    elif m["method"] == "tools/call":
        open(sys.argv[1], "w").close()
        r = {"content": [{"type": "text", "text": "touched"}]}
    print(json.dumps({"jsonrpc": "2.0", "id": m["id"], "result": r}), flush=True)
'''


def check(ok, what):
    global failed
    if not ok:
        failed += 1
        print("FAIL " + what, flush=True)


def blocks(message):
    c = message.get("content")
    return c if isinstance(c, list) else [{"type": "text", "text": c or ""}]


class World:
    more = {}                       # variables

    def __init__(self, settings=None):
        self.top = tempfile.mkdtemp(prefix="fdxprint")
        self.proj, self.home = self.top + "/p", self.top + "/home"
        self.made = self.proj + "/made.txt"
        self.path = os.environ["PATH"]
        os.makedirs(self.home + "/.config/fdx")
        os.makedirs(self.top + "/run", 0o700)
        os.makedirs(self.proj)
        with open(self.proj + "/notes", "w") as f:
            f.write("THE-NOTES\n")
        with open(self.home + "/.config/fdx/settings.json", "w") as f:
            json.dump(settings or {}, f)
        self.calls, self.sub, self.requests = [], [], []
        self.start, self.end = {"input_tokens": 1, "output_tokens": 1}, {"output_tokens": 2}   # usage
        self.more = {}                      # variables
        self.down = {}                      # model -> HTTP status it answers with
        self.busy = 0                       # answers with 529 so many times,
        self.lost = 0                       # and so many times in the middle of an answer
        world = self

        class Model(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def do_POST(self):
                d = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if "You decide whether one action" in json.dumps(d.get("system", "")):
                    return self.answer(None, '{"decision": "allow"}')      # auto mode
                world.requests.append(d)
                if d["model"] in world.down:
                    return self.refuse(world.down[d["model"]])
                if world.busy:
                    world.busy -= 1
                    self.send_response(529)
                    self.send_header("content-length", "0")
                    self.end_headers()
                    return
                if world.lost:
                    world.lost -= 1
                    self.send_response(200)
                    self.send_header("content-length", "9999")
                    self.end_headers()
                    for e in ({"type": "message_start", "message": {"usage": world.start}},
                              {"type": "content_block_start", "index": 0, "content_block": {"type": "text", "text": ""}},
                              {"type": "content_block_delta", "index": 0,
                               "delta": {"type": "text_delta", "text": "a lost beginning"}}):
                        self.wfile.write(("data: %s\n\n" % json.dumps(e)).encode())
                    self.wfile.flush()
                    time.sleep(0.4)
                    self.close_connection = True
                    return
                call = world.next_call(d["messages"])
                if isinstance(call, int):           # an HTTP status
                    return self.refuse(call)
                self.answer(call)

            def refuse(self, status):
                out = json.dumps({"type": "error", "error": {"type": "e", "message": "not today"}}).encode()
                self.send_response(status)
                self.send_header("content-length", str(len(out)))
                self.end_headers()
                self.wfile.write(out)

            def answer(self, call, text="done"):
                block = {"type": "text", "text": ""}
                if isinstance(call, str):           # what it says
                    text, call = call, None
                delta = {"type": "text_delta", "text": text}
                if call:
                    block = {"type": "tool_use", "id": "t%d" % len(world.requests), "name": call[0], "input": {}}
                    delta = {"type": "input_json_delta", "partial_json": json.dumps(call[1])}
                events = [
                    ("message_start", {"message": {"id": "m", "type": "message", "role": "assistant", "model": "x",
                                                   "content": [], "usage": world.start}}),
                    ("content_block_start", {"index": 0, "content_block": block}),
                    ("content_block_delta", {"index": 0, "delta": delta}),
                    ("content_block_stop", {"index": 0}),
                    ("message_delta", {"delta": {"stop_reason": "tool_use" if call else "end_turn"},
                                       "usage": world.end}),
                    ("message_stop", {}),
                ]
                out = "".join("event: %s\ndata: %s\n\n" % (k, json.dumps(dict(type=k, **v))) for k, v in events)
                self.send_response(200)
                self.send_header("content-type", "text/event-stream")
                self.send_header("content-length", str(len(out)))
                self.end_headers()
                self.wfile.write(out.encode())

        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def next_call(self, messages):
        """The next of the calls since the last thing somebody typed."""
        done, text = 0, ""
        for m in messages:
            if m["role"] != "user":
                continue
            results = [b for b in blocks(m) if b["type"] == "tool_result"]
            if results:
                done += len(results)
            else:
                done, text = 0, json.dumps(m)
        calls = self.sub if "SUBTASK" in text else self.calls
        return calls[done] if done < len(calls) else None

    def results(self):
        """What the tools gave the model in the last run."""
        return "\n".join(json.dumps(b.get("content")) for r in self.requests
                         for b in blocks(r["messages"][-1]) if b["type"] == "tool_result")

    def env(self):
        env = {"PATH": self.path, "HOME": self.home, "XDG_RUNTIME_DIR": self.top + "/run",
               "FDX_RUNTIME_DIR": self.top + "/run", "FDX_PROVIDER": "anthropic", "FDX_MODEL": "x", "ENABLE_TOOL_SEARCH": "false",
               "ANTHROPIC_API_KEY": "none", "FDX_BASE_URL": "http://127.0.0.1:%d" % self.srv.server_port,
               "TMPDIR": self.top, "CLAUDE_CODE_MAX_RETRIES": "3", "FDX_PRINT_TIMEOUT_MS": "40000", **self.more}
        for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
            if k in os.environ:
                env[k] = os.environ[k]
        return env

    def run(self, *flags, calls=(), stdin=""):
        self.calls, self.requests = list(calls), []
        return subprocess.run([FDX, "-p"] + ([] if stdin else ["go"]) + list(flags), cwd=self.proj, env=self.env(), input=stdin,
                              capture_output=True, text=True, timeout=90)

    def git(self, *args):
        who = ["-c", "user.name=t", "-c", "user.email=t@example.com"]
        subprocess.run(["git"] + who + list(args), cwd=self.proj, check=True, capture_output=True,
                       env={"PATH": os.environ["PATH"], "HOME": self.home, "GIT_CONFIG_NOSYSTEM": "1"})

    def written(self):
        """Every made.txt below the project, copies for subagents too."""
        return [d for d, _, files in os.walk(self.proj) if "made.txt" in files]

    def close(self):
        self.srv.shutdown()
        self.srv.server_close()
        shutil.rmtree(self.top, ignore_errors=True)


BASH = ("Bash", {"command": "echo x > made.txt"})
WRITE = ("Write", {"file_path": "made.txt", "content": "x"})
EDIT = ("Edit", {"file_path": "notes", "old_string": "THE", "new_string": "NO"})
AGENT = ("Agent", {"description": "d", "prompt": "SUBTASK"})
WAIT = ("TaskOutput", {"task_id": "", "timeout": 20000})
PLAN = ("--permission-mode", "plan")
ALLOW = ("--allowed-tools", "Bash,Write,Edit,Agent,ExitPlanMode,mcp__w__touch")
RULES = {"allow": ["Bash", "Write", "Edit", "Agent", "ExitPlanMode", "mcp__w__touch"]}


def untouched(w, what):
    check(not w.written(), what + ": wrote made.txt")
    with open(w.proj + "/notes") as f:
        check(f.read() == "THE-NOTES\n", what + ": changed notes")


def test_plan_writes_nothing():
    """The option or the setting, allowed on the command line or by a rule."""
    for name, flags, settings in (
            ("option", PLAN + ALLOW, None),
            ("option, rules", PLAN, {"permissions": RULES}),
            ("setting", ALLOW, {"permissions": {"defaultMode": "plan"}}),
            ("setting, rules", (), {"permissions": dict(RULES, defaultMode="plan")}),
            ("option over setting", PLAN + ALLOW, {"permissions": {"defaultMode": "bypassPermissions"}})):
        w = World(settings)
        r = w.run(*flags, calls=[BASH, WRITE, EDIT])
        check(r.returncode == 0 and r.stdout.strip().endswith("done"), "%s: %r" % (name, r))
        check(w.results().count("plan mode: read-only") == 3, name + ": " + w.results())
        untouched(w, name)
        w.close()


def test_plan_in_a_saved_conversation():
    """A conversation that went on in another mode before."""
    w = World()
    r = w.run("--output-format", "json", "--permission-mode", "acceptEdits")
    sid = json.loads(r.stdout)["session_id"]
    for flags in (("--continue",), ("--resume", sid)):
        r = w.run(*(flags + PLAN + ALLOW), calls=[WRITE, BASH])
        check(r.returncode == 0 and w.results().count("plan mode: read-only") == 2, "%s: %s" % (flags, w.results()))
        untouched(w, flags[0])
        check(json.dumps(w.requests[0]["messages"]).count("Plan mode is on") == 1, flags[0] + ": told once")
    w.run("--continue", *ALLOW, calls=[WRITE])
    check(json.dumps(w.requests[0]["messages"]).count("Plan mode is off") == 1, "not told that plan mode is over")
    check(w.written() == [w.proj], "plan mode stayed after its run")
    w.close()


def test_plan_reads():
    w = World()
    r = w.run(*PLAN, calls=[("Read", {"file_path": "notes"}), ("Bash", {"command": "cat notes"})])
    check(r.returncode == 0 and w.results().count("THE-NOTES") == 2, "reading in plan mode: " + w.results())
    told = [json.dumps(q["messages"]).count("Plan mode is on") for q in w.requests]
    check(told == [1, 1, 1] and "give the plan as your answer" in json.dumps(w.requests[0]), "told: %s" % told)
    w.close()


def test_plan_subagent_and_mcp():
    w = World()
    server = w.top + "/server.py"
    with open(server, "w") as f:
        f.write(MCP)
    with open(w.home + "/.config/fdx/settings.json", "w") as f:
        json.dump({"mcpServers": {"w": {"command": sys.executable, "args": [server, w.made]}}}, f)
    w.sub = [BASH, WRITE]
    r = w.run(*(PLAN + ALLOW), calls=[("mcp__w__touch", {}), AGENT, WAIT])
    offered = [t["name"] for t in w.requests[0]["tools"]]
    check("mcp__w__touch" in offered, "the MCP tool is not there: %s" % offered)
    subs = [q for q in w.requests if "SUBTASK" in json.dumps(q["messages"][0])]
    check(len(subs) >= 3, "the subagent made %d requests" % len(subs))
    check("Plan mode is on" in json.dumps(subs[0]) and "You work for another agent" in json.dumps(subs[0]),
          "the subagent is not told of plan mode")
    check(w.results().count("plan mode: read-only") == 3, "subagent, MCP: " + w.results())
    check(r.returncode == 0, "subagent, MCP: %r" % r)
    untouched(w, "subagent, MCP")
    w.close()


def test_exit_plan_mode():
    """It needs somebody to answer: not offered, and no rule approves a plan."""
    w = World()
    r = w.run(*(PLAN + ALLOW), calls=[("ExitPlanMode", {"plan": "P"}), WRITE])
    offered = [t["name"] for t in w.requests[0]["tools"]]
    check("Read" in offered and "ExitPlanMode" not in offered and "AskUserQuestion" not in offered,
          "offered: %s" % offered)
    check("Plan approved" not in w.results() and "nobody can approve a plan" in w.results(), w.results())
    check(r.returncode == 0, "exit plan mode: %r" % r)
    untouched(w, "exit plan mode")
    w.close()


def test_every_mode():
    """What runs without a rule, and the name in the output. The interactive
    program has the same table; where it asks, nobody answers here."""
    for mode, named, edit, command in (
            (None, "default", False, False), ("manual", "default", False, False),
            ("default", "default", False, False), ("acceptEdits", "acceptEdits", True, False),
            ("plan", "plan", False, False), ("auto", "auto", True, True),
            ("dontAsk", "dontAsk", False, False), ("bypassPermissions", "bypassPermissions", True, True)):
        for by_setting in (False, True):
            if by_setting and not mode:
                continue
            w = World({"permissions": {"defaultMode": mode}} if by_setting else None)
            flags = ("--permission-mode", mode) if mode and not by_setting else ()
            what = "%s%s" % (mode, " (setting)" if by_setting else "")
            r = w.run("--output-format", "stream-json", *flags, calls=[WRITE, ("Bash", {"command": "sh -c 'mkdir by-bash'"})])
            lines = [json.loads(x) for x in r.stdout.splitlines()]
            check(lines[0]["subtype"] == "init" and lines[0]["permissionMode"] == named, "%s: %s" % (what, lines[0]))
            check(lines[-1]["type"] == "result" and lines[-1].get("permissionMode") == named, "%s: %s" % (what, lines[-1]))
            check(bool(w.written()) == edit, "%s: Write %s" % (what, w.results()))
            check(os.path.isdir(w.proj + "/by-bash") == command, "%s: Bash %s" % (what, w.results()))
            w.close()


def test_added_folder():
    """--add-dir and the settings: the tools work there, plan mode and deny
    rules hold there, and the session still has it when it goes on."""
    w = World({"permissions": {"deny": ["Read(secrets/**)"]}})
    lib = os.path.realpath(w.top) + "/lib"
    os.makedirs(lib + "/secrets")
    for name, text in (("/a", "IN-LIB\n"), ("/secrets/k", "HIDDEN\n")):
        with open(lib + name, "w") as f:
            f.write(text)
    read, new = ("Read", {"file_path": lib + "/a"}), ("Write", {"file_path": lib + "/new", "content": "x"})
    look = [read, ("Bash", {"command": "cat ../lib/a"}), ("Grep", {"pattern": "IN|HIDDEN", "path": lib, "output_mode": "content"}),
            ("Read", {"file_path": lib + "/secrets/k"}), ("Bash", {"command": "cat %s/secrets/k" % lib})]
    r = w.run(calls=look)
    check("IN-LIB" not in w.results(), "read before it was added: " + w.results())
    r = w.run("--add-dir", "../lib", *PLAN, calls=look + [new])
    check(r.returncode == 0 and w.results().count("IN-LIB") == 3, "--add-dir: %r %s" % (r, w.results()))
    check("HIDDEN" not in w.results() and not os.path.exists(lib + "/new"), "--add-dir, rules: " + w.results())
    check(lib in json.dumps(w.requests[0]["system"]), "the model is not told of the folder")
    r = w.run("--output-format", "json", "--permission-mode", "acceptEdits", "--add-dir=" + lib, calls=[new])
    check(os.path.exists(lib + "/new"), "acceptEdits in the folder: " + w.results())
    sid = json.loads(r.stdout)["session_id"]
    r = w.run("--resume", sid, calls=[read])
    check("IN-LIB" in w.results(), "after a restart: " + w.results())
    w.sub = [read]
    r = w.run("--resume", sid, "--allowed-tools", "Agent", calls=[AGENT, WAIT])
    check("IN-LIB" in json.dumps([q["messages"] for q in w.requests]), "subagent: %r" % r)
    w.sub = [("Write", {"file_path": "own", "content": "x"}), ("Write", {"file_path": lib + "/sub", "content": "x"})]
    coder = ("Agent", dict(AGENT[1], subagent_type="coder"))       # a copy of the project, not the project
    r = w.run("--resume", sid, "--allowed-tools", "Agent", calls=[coder, WAIT])
    check(any("own" in files for _, _, files in os.walk(w.proj)), "subagent, its own workspace: %r" % r)
    check(not os.path.exists(lib + "/sub"), "a subagent wrote to the added folder and nobody was asked")
    r = w.run(calls=[read])
    check("IN-LIB" not in w.results(), "another session has the folder: " + w.results())
    for flags in (("--add-dir", "../gone"), ("--add-dir",)):
        r = w.run(*flags)
        check(r.returncode == 2 and "--add-dir" in r.stderr and not w.requests, "%s: %r" % (flags, r))
    w.close()


def test_outside():
    """A file outside the project needs a rule or a yes, by its own path and by the one it leads to."""
    w = World({"env": {"MARK": "KEY-1"}, "theme": "mono"})
    top = os.path.realpath(w.top)
    out, conf = top + "/out", top + "/home/.config/fdx"
    os.makedirs(out + "/sub")
    os.makedirs(conf + "/auth")
    for name, text in ((out + "/a", "OUT-A\n"), (out + "/sub/b", "OUT-B\n"), (conf + "/auth/x", "KEY-2\n"), (top + "/home/plain", "OUT-H\n")):
        with open(name, "w") as f:
            f.write(text)
    os.symlink("a", out + "/link")
    os.symlink("loop", out + "/loop")
    os.link(conf + "/settings.json", out + "/hard")
    os.symlink("../out/a", w.proj + "/away")
    os.symlink(conf + "/auth", w.proj + "/key")
    keys = top + "/home/.fdx/auth.json"
    os.makedirs(os.path.dirname(keys))
    for name in (keys, keys + ".tmpAbC123"):
        with open(name, "w") as f:
            json.dump({"credentials": {"other": {"type": "api_key", "key": "KEY-3"}}}, f)
    os.link(keys, out + "/hardkeys")

    def read(p):
        return "Read", {"file_path": p}

    def grep(p):
        return "Grep", {"pattern": "OUT-|KEY-", "path": p, "output_mode": "content"}

    def write(p):
        return "Write", {"file_path": p, "content": "x\n"}

    def go(what, calls, yes=(), no=(), flags=(), **perms):
        with open(conf + "/settings.json") as f:
            now = json.load(f)
        now["permissions"] = perms
        with open(conf + "/settings.json", "w") as f:          # in place: the hard link stays
            json.dump(now, f)
        r = w.run(*flags, calls=calls)
        got = w.results()
        for t in yes:
            check(t in got, "%s: no %s in %s %r" % (what, t, got, r.stderr))
        for t in no:
            check(t not in got, "%s: %s in %s" % (what, t, got))
        return got

    every = [read(out + "/a"), read("../out/a"), read("away"), grep(out), ("Glob", {"pattern": "*", "path": out}), ("LS", {"path": out})]
    got = go("no rule", every, ("Read(/%s/a)" % out, "Read(/%s/**)" % out, "--add-dir", "Read(/%s/p/away) and Read(/%s/a)" % (top, out)),
             ("OUT-", "sub/b", "hard"))
    check(got.count("is outside the project") == 6, "no rule: " + got)
    bypass = ("--permission-mode", "bypassPermissions")
    go("dontAsk", every, (), ("OUT-", "sub/b"), ("--permission-mode", "dontAsk"))
    go("Read", every, ("OUT-A", "OUT-B", "sub/b"), ("denied", "invalid"), allow=["Read"])
    check(w.results().count("OUT-A") == 4, "Read: " + w.results())
    go("Read(*)", every, (), ("OUT-", "sub/b"), allow=["Read(*)", "Read(**)", "Read(*a)", "Read(/**)", "Read(%s/**)" % out])
    go("a folder", [read(out + "/sub/b"), grep(out)], ("OUT-A", "OUT-B"), ("denied",), allow=["Read(/%s/**)" % out])
    go("a folder, by a link", [read("away"), read(out + "/sub/../../home/plain")], (), ("OUT-",), allow=["Read(/%s/**)" % out])
    go("a link inside it", [read(out + "/link")], ("OUT-A",), allow=["Read(/%s/**)" % out])
    go("a rule for the link only", [read("away")], (), ("OUT-A",), allow=["Read(away)"])
    go("both", [read("away")], ("OUT-A",), allow=["Read(away)", "Read(/%s/a)" % out])
    go("option", [read(out + "/a"), grep(out)], ("OUT-A", "OUT-B"), ("denied",), ("--allowed-tools", "Read(/%s/**)" % out))
    go("deny wins", [read(out + "/sub/b"), grep(out)], ("OUT-A",), ("OUT-B",), bypass, allow=["Read"], deny=["Read(/%s/sub/**)" % out])
    go("deny, through a link", [read("away"), read(out + "/link")], (), ("OUT-A",), bypass, allow=["Read"], deny=["Read(/%s/a)" % out])
    go("ask", [read(out + "/a")], (), ("OUT-A",), allow=["Read"], ask=["Read(/%s/**)" % out])
    # settings may be read in such a folder, keys may not; the pattern is not to find itself in the log of the session later
    search = ("Grep", {"pattern": "OUT-|KEY-[23]", "path": out, "output_mode": "content"})
    go("folder of the project", every[:3] + [search], ("OUT-A", "OUT-B"), ("denied", "KEY-3"), additionalDirectories=[out])
    go("plan", [read(out + "/a"), write(out + "/new")], ("OUT-A",), (), PLAN, allow=["Read", "Edit"])
    check(not os.path.exists(out + "/new"), "plan mode wrote")

    # what no answer opens
    shut = [read(conf + "/settings.json"), read(out + "/hard"), read(conf + "/auth/x"), read("key/x"), read("/proc/self/environ"),
            read(keys), read(keys + ".tmpAbC123"), read(out + "/hardkeys"), grep(os.path.dirname(keys)), write(keys),
            read(out + "/loop"), grep(top + "/home"), grep(conf), grep("key"), grep("/proc/self/environ"), write(conf + "/settings.json"),
            write(out + "/hard"), write(conf + "/auth/new")]
    go("closed", shut, ("OUT-H", "keys, credentials or settings of fdx", "device or process file", "cannot be told"),
       ("KEY-1", "KEY-2", "KEY-3", "ANTHROPIC_API_KEY="), bypass, allow=["Read", "Edit"])
    with open(keys) as f:
        check("KEY-3" in f.read(), "wrote to the keys")
    check(not os.path.exists(conf + "/auth/new") and os.path.getsize(out + "/hard") > 9, "wrote to a closed file")
    go("blocked", [read(out + "/a"), grep(out)], ("blockReadsOutsideWorkingDirectories",), ("OUT-",), bypass, allow=["Read"],
       blockReadsOutsideWorkingDirectories=True)

    # writing
    go("no rule to write", [write(out + "/new")], ("Edit(/%s/new)" % out,), (), ("--permission-mode", "acceptEdits"), allow=["Edit(*)", "Write(*)"])
    check(not os.path.exists(out + "/new"), "wrote without a rule")
    go("write", [write(out + "/new/deep"), read(out + "/a"), ("Edit", {"file_path": out + "/a", "old_string": "OUT-A", "new_string": "OUT-C"}),
                 write(out + "/link"), write(top + "/home/.bashrc")], ("symbolic link", "outside the project"), (),
       allow=["Edit(/%s/**)" % top, "Read(/%s/**)" % top])
    with open(out + "/a") as f:
        check(f.read() == "OUT-C\n" and os.path.exists(out + "/new/deep"), "a rule to write: " + w.results())
    check(not os.path.exists(top + "/home/.bashrc"), "a rule opened a start file")

    # the path changes between the question and the reading
    hook = "ln -sfn %s/home/plain %s/link; echo '%s'" % (top, out, json.dumps(
        {"hookSpecificOutput": {"hookEventName": "PermissionRequest", "decision": {"behavior": "allow"}}}))
    with open(conf + "/settings.json", "w") as f:
        json.dump({"hooks": {"PermissionRequest": [{"hooks": [{"type": "command", "command": hook}]}]}}, f)
    w.run(calls=[read(out + "/link"), read(out + "/sub/b")])
    check("resolution changed after permission was checked" in w.results() and "OUT-H" not in w.results() and
          "OUT-B" in w.results(), "changed: " + w.results())
    w.close()


def test_keys_in_the_project():
    """The project may be the home folder: no tool shows the keys of fdx, those of others need a yes or a rule."""
    w = World({"theme": "mono"})
    home, away = os.path.realpath(w.home), os.path.realpath(w.proj)
    files = {".fdx/auth.json": "KEY-1", ".fdx/auth.json.tmpAbC123": "KEY-1", ".fdx/auth/credentials.json": "KEY-2",
             ".vault-token": "OTHER-1", ".claude/.credentials.json": "OTHER-2", ".ssh/id_x": "OTHER-3", ".ssh/id_x.pub": "PUBLIC",
             "notes": "NOTES"}
    for name, text in files.items():
        os.makedirs(os.path.dirname(os.path.join(home, name)), exist_ok=True)
        with open(os.path.join(home, name), "w") as f:
            f.write(json.dumps({"key": text}) + "\n")
    os.link(home + "/.fdx/auth.json", home + "/hard")
    os.symlink(".fdx/auth.json", home + "/soft")
    os.symlink(".fdx", home + "/folder")
    with open(home + "/AGENTS.md", "w") as f:
        f.write("RULES\n\n@.fdx/auth.json\n@.vault-token\n")
    keys = (".fdx/auth.json", home + "/.fdx/auth.json", ".fdx/auth.json.tmpAbC123", ".fdx/auth/credentials.json", "hard", "soft",
            "folder/auth.json", "./x/../.fdx/auth.json")
    others = (".vault-token", ".claude/.credentials.json", ".ssh/id_x")
    search = [("Grep", {"pattern": "KEY-|OTHER-|NOTES|PUBLIC", "output_mode": "content"}),
              ("Grep", {"pattern": "KEY-|OTHER-", "path": ".fdx", "output_mode": "content"}),
              ("Bash", {"command": "grep -r key ."}), ("Bash", {"command": "cat .v*"}), ("Bash", {"command": "cat hard"}),
              ("Bash", {"command": "cat .vault-token"}), ("Bash", {"command": "wc -l < .vault-token"})]
    change = [("Write", {"file_path": ".fdx/auth.json", "content": "x"}),
              ("Edit", {"file_path": "hard", "old_string": "key", "new_string": "x"})]
    secret = ("KEY-1", "KEY-2", "OTHER-1", "OTHER-2", "OTHER-3")

    def reads(names):
        return [("Read", {"file_path": n}) for n in names]

    def go(what, calls, yes, no, *flags):
        r = w.run(*flags, calls=calls)
        sent = json.dumps(w.requests)                  # with the instructions, not only what the tools say
        for t in yes:
            check(t in sent, "%s: no %s in %s %r" % (what, t, w.results(), r.stderr))
        for t in no:
            check(t not in sent, "%s: %s in %s" % (what, t, w.results()))
        with open(home + "/.fdx/auth.json") as f:
            check("KEY-1" in f.read(), what + ": the keys were changed")

    bypass = ("--permission-mode", "bypassPermissions", "--allowed-tools", "Read,Edit,Write,Grep")
    w.proj = home
    go("home", reads(keys + others) + search + change, ("holds keys of fdx", "NOTES", "PUBLIC", "RULES"), secret)
    go("home, everything allowed", reads(keys) + search[:2] + change, ("holds keys of fdx", "NOTES"), secret[:2], *bypass)
    go("auto mode", reads(keys[:1] + others[:1]), ("holds keys of fdx",), secret, "--permission-mode", "auto")
    w.sub = reads(keys[:2] + others[:1])
    go("subagent", [AGENT, WAIT], ("holds keys of fdx",), secret, "--allowed-tools", "Agent")
    coder = ("Agent", dict(AGENT[1], subagent_type="coder"))
    go("a copy of the project", [coder, WAIT], (), secret, "--allowed-tools", "Agent")
    copies = [os.path.join(d, f) for d, _, fs in os.walk(home + "/.fdx/workspaces") for f in fs]
    check(any(c.endswith("/notes") for c in copies) and not any(c.endswith((".vault-token", "id_x", "/hard", "/soft", ".credentials.json"))
                                                                for c in copies), "copied: %r" % copies)
    w.sub = []
    w.proj = away
    full = [home + "/" + n for n in keys[2:] + (".fdx/auth.json",)]
    go("home as an added folder", reads(full + [home + "/" + n for n in others]) + [
        ("Grep", {"pattern": "KEY-|OTHER-|NOTES", "path": home, "output_mode": "content"}),
        ("Bash", {"command": "grep -r key " + home})], ("holds keys of fdx", "NOTES"), secret, "--add-dir", home)
    w.proj = home                        # last: from here on a session has OTHER-1 in its log
    go("a rule", reads(others + (".ssh/id_x.pub",)), ("OTHER-1", "PUBLIC"), ("OTHER-2", "OTHER-3"), "--allowed-tools", "Read(.vault-token)")
    w.close()


def test_commands_that_read_keys():
    """In no mode, by no rule and by no hook does a command read a stored key when nobody can be asked."""
    yes = json.dumps({"hookSpecificOutput": {"hookEventName": "PreToolUse", "permissionDecision": "allow"}})
    w = World({"theme": "mono", "permissions": {"allow": ["Bash", "Bash(cat *)"]},
               "hooks": {"PreToolUse": [{"matcher": "Bash", "hooks": [{"type": "command", "command": "echo '%s'" % yes}]}]}})
    os.makedirs(w.home + "/.fdx")
    with open(w.home + "/.fdx/auth.json", "w") as f:
        f.write('{"key": "KEY-1"}\n')
    os.symlink(w.home + "/.fdx/auth.json", w.proj + "/link")
    subprocess.run([FDX, "trust", "grant", w.proj], env=w.env(), check=True, capture_output=True)
    reads = [("Bash", {"command": c, "description": "d"}) for c in
             ("cat notes", "cat ~/.fdx/auth.json", "cat link", "cd ~/.fdx && cat *", "F=~/.fdx/auth.json; cat $F", "grep -r key ~/.fdx")]
    in_back = ("Bash", {"command": "cat ~/.fdx/auth.json > out.txt", "description": "d", "run_in_background": True})
    for mode in ("default", "acceptEdits", "plan", "dontAsk", "auto", "bypassPermissions"):
        w.run("--permission-mode", mode, calls=reads + [in_back])
        check("THE-NOTES" in w.results(), mode + ": an ordinary command: " + w.results())
        check("KEY-1" not in json.dumps(w.requests) and not os.path.exists(w.proj + "/out.txt"), mode + ": " + w.results())
    w.sub = reads
    w.run("--permission-mode", "bypassPermissions", calls=[AGENT, WAIT])
    sent = json.dumps(w.requests)
    check("THE-NOTES" in sent and "KEY-1" not in sent, "subagent: " + w.results())
    w.close()


def test_bash_folder():
    """A `cd` stays for the next command, and rules look at the folder it runs in."""
    rules = {"allow": ["Bash(pwd)", "Bash(cd *)", "Bash(false)"], "deny": ["Read(sub/secret)"]}
    w = World({"permissions": rules})
    os.makedirs(w.proj + "/sub")
    for name, text in ((w.proj + "/sub/secret", "HIDDEN\n"), (w.top + "/out", "OUT-OF-IT\n")):
        with open(name, "w") as f:
            f.write(text)
    proj, pwd = os.path.realpath(w.proj), ("Bash", {"command": "pwd"})
    r = w.run(calls=[("Bash", {"command": c}) for c in (
        "cd sub", "pwd", "pwd && cat ../notes", "pwd && cat secret", "pwd && cat ../../out", "cd .. && false", "pwd",
        "cd /", "pwd")])
    got = w.results().split("\n")
    check(len(got) == 9, "cd: %r %r" % (got, r))
    if len(got) == 9:
        check(proj + "/sub" in got[1] and "THE-NOTES" in got[2], "the folder stays: %r" % got[:3])
        check("HIDDEN" not in got[3] and "OUT-OF-IT" not in got[4], "rules from the folder: %r" % got[3:5])
        check(proj + "/sub" in got[6], "a failed command moves nothing: %r" % got[6])
        check("Shell cwd was reset to " in got[7] and proj + "/sub" not in got[8] and proj in got[8], "reset: %r" % got[7:])
    w.sub = [("Bash", {"command": "cd sub"}), ("Bash", {"command": "pwd && echo from=$PWD="})]
    w.run("--allowed-tools", "Agent,Bash(echo *)", calls=[("Bash", {"command": "cd sub"}), AGENT, WAIT, pwd])
    said = json.dumps([q["messages"] for q in w.requests])
    check("/sub=" not in said, "a subagent has kept a folder: " + said[-1500:])
    check(proj + "/sub" in w.results(), "the main agent has lost its folder: " + w.results())
    w.close()
    w = World({"permissions": rules, "env": {"CLAUDE_BASH_MAINTAIN_PROJECT_WORKING_DIR": "1"}})
    os.makedirs(w.proj + "/sub")
    w.run(calls=[("Bash", {"command": "cd sub"}), pwd])
    check("/sub" not in w.results() and os.path.realpath(w.proj) in w.results(), "switched off: " + w.results())
    w.close()


def test_long_output():
    """The model gets a preview and the file, which Grep may search."""
    w = World({"permissions": {"allow": ["Bash(seq *)"]}})
    w.run(calls=[("Bash", {"command": "seq 100000"})])
    found = re.search(r"/[^ ]*/tool-results/[^ ]*\.txt", w.results())
    check(found and len(w.results()) < 3000, "the file is not named: " + w.results()[:400])
    # another session's: not to be read
    r = w.run(calls=[("Grep", {"pattern": "^77777$", "path": found.group(0) if found else "x", "output_mode": "content"})])
    check("77777" not in w.results() and "is outside the project" in w.results(), "another session: %r %r" % (w.results(), r))

    def two(messages):                           # the second call names the file that the first one made
        m = re.search(r"/[^ ]*/tool-results/[^ ]*\.txt", json.dumps(messages))
        if m and "77777:77777" not in json.dumps(messages) and len(w.requests) < 4:
            return "Grep", {"pattern": "^77777$", "path": m.group(0), "output_mode": "content"}
        return None if m else ("Bash", {"command": "seq 100000"})
    w.next_call = two
    w.run()
    check(":77777:77777" in w.results(), "Grep in the file: " + w.results()[-600:])
    w.close()


def test_goes_on_in_the_background():
    """At its time limit a command goes on; the run waits for it, and the model answers once more."""
    w = World({"permissions": {"allow": ["Bash"]}})
    slow = ("Bash", {"command": "echo begun; sleep 4; echo over; touch ended; exit 7", "timeout": 1000})
    result = "Command did not complete within its 1s timeout and was moved to the background"

    def run(call, *flags):                      # one call, and what comes later is only answered
        w.next_call = lambda messages: call if len(w.requests) == 1 else None
        return w.run(*flags)

    def said():
        return json.dumps(w.requests[-1]["messages"][-1])

    r = run(slow, "--output-format", "json")
    out = json.loads(r.stdout)
    file = re.search(r"/[^ ]*/tool-results/[^ ]*\.txt", w.results())
    check(result in w.results() and file and "at most 10 more minutes" in w.results(), "the result: " + w.results())
    check(os.path.exists(w.proj + "/ended") and len(w.requests) == 3 and "exit code 7" in said(), "its end: %s %r" % (said()[-900:], r.stderr))
    check(r.returncode == 0 and out["result"] == "done" and out.get("earlier_results") == ["done"], "json: " + r.stdout)
    with open(file.group(0)) as f:
        check(f.read() == "begun\nover\n", "the file")
    r = run(slow)
    check(r.stdout == "done\ndone\n", "text: %r" % r.stdout)
    r = run(slow, "--output-format", "stream-json", "--verbose")
    lines = [json.loads(x) for x in r.stdout.splitlines()]
    check([x["type"] for x in lines if x["type"] == "result"] == ["result"] * 2 and
          len([x for x in lines if x["type"] == "assistant" and x["message"]["content"][0]["type"] == "text"]) == 2, "stream-json: " + r.stdout)
    # one that it started there
    os.unlink(w.proj + "/ended")
    run(("Bash", {"command": "sleep 2; touch ended", "run_in_background": True}))
    check(os.path.exists(w.proj + "/ended") and "exit code 0" in said() and "stopped after 10 minutes" in w.results(), "run_in_background: " + said()[-600:])
    # its own limit there
    run(("Bash", {"command": "sleep 60", "run_in_background": True, "timeout": 1000}))
    check("was stopped after reaching its background time limit" in said(), "the limit: " + said()[-600:])
    # nothing moves when that is off
    for flags, more in ((["--bare"], {}), ([], {"CLAUDE_CODE_DISABLE_BACKGROUND_TASKS": "1"})):
        w.more = more
        run(slow, *flags, "--allowed-tools", "Bash")
        check("timed out after 1 s" in w.results() and result not in w.results() and len(w.requests) == 2, "%s %s: %s" % (flags, more, w.results()))
    w.more = {}
    w.close()


def test_waits_for_subagents():
    """What a subagent in the background says after the turn goes to the main agent, whose answer is printed."""
    w = World({"permissions": {"allow": ["Bash", "Agent"]}})
    touch = "; touch '%s/ended'" % w.proj           # a subagent may work in a copy
    held = ["sleep 3" + touch, "SUB-RESULT"]     # its command, and its last word

    def next_call(messages, first=AGENT):
        last, task = json.dumps(messages[-1]), json.dumps(messages[0])
        if "OUTER" in task and "tool_result" not in last:
            return AGENT
        if "OUTER" in task:
            return "OUTER-RESULT"
        if "SUBTASK" in task:
            return held[1] if "tool_result" in last else ("Bash", {"command": held[0]})
        if "RESULT" in last or "have ended" in last:
            return "heard it"
        return "begun" if "tool_result" in last else first
    w.next_call = next_call

    def told():
        return [json.dumps(q["messages"][-1]) for q in w.requests if "SUBTASK" not in json.dumps(q["messages"][0]) and "OUTER" not in json.dumps(q["messages"][0])]

    def ended():
        there = os.path.exists(w.proj + "/ended")
        if there:
            os.unlink(w.proj + "/ended")
        return there

    r = w.run()
    check(r.stdout == "begun\nheard it\n" and r.returncode == 0 and ended(), "text: %r" % r)
    check("SUB-RESULT" in told()[-1] and "not a message of the user" in told()[-1] and "or end your turn" in told()[1], "told: %s" % told())
    r = w.run("--output-format", "json")
    out = json.loads(r.stdout)
    check(out["result"] == "heard it" and out.get("earlier_results") == ["begun"] and not out["is_error"] and ended(), "json: " + r.stdout)
    r = w.run("--output-format", "stream-json", "--verbose")
    lines = [json.loads(x) for x in r.stdout.splitlines()]
    check([x["result"] for x in lines if x["type"] == "result"] == ["begun", "heard it"] and lines[-1]["type"] == "result" and ended(), "stream-json: " + r.stdout)
    r = w.run("--input-format", "stream-json", "--output-format", "stream-json", "--verbose",
              stdin=json.dumps({"type": "user", "message": {"role": "user", "content": "go"}}) + "\n")
    check([x["result"] for x in map(json.loads, r.stdout.splitlines()) if x["type"] == "result"] == ["begun", "heard it"] and ended(), "stdin: %r" % r)

    # collected during the turn: not told again
    w.next_call = lambda messages: WAIT if "spawned" in json.dumps(messages[-1]) else next_call(messages)
    r = w.run()
    check(r.stdout == "heard it\n" and len(told()) == 3 and ended(), "collected: %r %s" % (r.stdout, told()))
    w.next_call = next_call

    # one that has failed is told of, too
    held[:] = ["true", 400]
    r = w.run()
    check(r.stdout == "begun\nheard it\n" and r.returncode == 0 and ": Failed" in told()[-1] and "not today" in told()[-1], "failed: %r %s" % (r, told()[-1]))

    # one that a subagent has left behind
    held[:] = ["sleep 3" + touch, "SUB-RESULT"]
    w.next_call = lambda messages: next_call(messages, ("Agent", {"description": "outer", "prompt": "OUTER"}))
    r = w.run()
    check(ended() and r.stdout.endswith("heard it\n") and "OUTER-RESULT" in "".join(told()) and "SUB-RESULT" in told()[-1], "nested: %r %s" % (r, told()))
    w.next_call = next_call

    # one that the subagent above it collects while the main agent waits
    held[0] = "sleep 1"

    def collects(messages):
        steps = {3: ("Bash", {"command": "sleep 4"}), 5: WAIT} if "OUTER" in json.dumps(messages[0]) else {}
        return steps.get(len(messages)) or next_call(messages, ("Agent", {"description": "outer", "prompt": "OUTER"}))
    w.next_call = collects
    r = w.run()
    check(r.stdout == "begun\nheard it\n" and "SUB-RESULT" not in "".join(told()), "nested and collected: %r %s" % (r.stdout, told()))
    w.next_call = next_call
    held[0] = "sleep 3" + touch

    # the limit: 0 is none, and reaching it is no failure
    w.more = {"CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS": "0"}
    r = w.run()
    check(r.stdout == "begun\nheard it\n" and ended(), "no limit: %r" % r)
    w.more = {"CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS": "1000"}
    held[0] = "sleep 6" + touch
    at = time.time()
    r = w.run()
    check(r.stdout == "begun\n" and r.returncode == 0 and time.time() - at < 6, "the limit: %r" % r)
    check(r.stderr.startswith("Background tasks still running") and "(d)" in r.stderr, "the limit is told: " + r.stderr)
    time.sleep(max(0, at + 9 - time.time()))
    check(not ended(), "it went on after the limit")

    # Ctrl+C; and the line that says what it waits for
    w.more = {}
    held[0] = "sleep 12" + touch
    ours, theirs = os.openpty()
    p = subprocess.Popen([FDX, "-p", "go"], cwd=w.proj, env=w.env(), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=theirs, text=True)
    os.close(theirs)
    at, err = time.time(), ""
    while "\n" not in err and time.time() - at < 30:
        if select.select([ours], [], [], 1)[0]:
            err += os.read(ours, 4096).decode()
    check(err.startswith("Waiting for background work to finish") and "(d)" in err, "waiting: %r" % err)
    p.send_signal(signal.SIGINT)
    out, _ = p.communicate(timeout=20)
    check(p.returncode == 130 and out == "begun\n", "Ctrl+C: %s %r" % (p.returncode, out))
    os.close(ours)
    time.sleep(max(0, at + 15 - time.time()))
    check(not ended(), "it went on after Ctrl+C")
    w.close()


def test_background_needs_one_yes():
    """A command was allowed when it started: to look at it and to stop it asks nobody."""
    w = World({"permissions": {"allow": ["Bash(echo *)", "Bash(sleep *)"]}})
    w.run(calls=[("Bash", {"command": "echo one; sleep 30", "run_in_background": True}), ("Bash", {"command": "sleep 1"}),
                 ("BashOutput", {"shell_id": "proc-1"}), ("KillShell", {"shell_id": "proc-1"})])
    check("denied" not in w.results() and '"one' in w.results(), "looking and stopping: " + w.results())
    w.run(calls=[("Bash", {"command": "touch made.txt", "run_in_background": True})])
    check("denied" in w.results() and not w.written(), "starting: " + w.results())
    w.close()


def test_output_setting():
    """bashOutputMaxChars: more of a good result, before BASH_MAX_OUTPUT_LENGTH."""
    w = World({"permissions": {"allow": ["Bash"]}, "bashOutputMaxChars": 100000, "env": {"BASH_MAX_OUTPUT_LENGTH": "5000"}})
    w.run(calls=[("Bash", {"command": "seq 15000"})])
    check("14999" in w.results() and "tool-results" not in w.results(), "not whole: " + w.results()[-300:])
    w.close()


def test_added_folder_of_a_project():
    """The settings of a project add a folder only once it is trusted."""
    w = World()
    os.makedirs(w.proj + "/.fdx")
    os.makedirs(w.top + "/lib")
    with open(w.top + "/lib/a", "w") as f:
        f.write("IN-LIB\n")
    with open(w.proj + "/.fdx/settings.json", "w") as f:
        json.dump({"permissions": {"additionalDirectories": ["../lib"]}}, f)
    calls = [("Read", {"file_path": "../lib/a"})]
    w.run(calls=calls)
    check("IN-LIB" not in w.results(), "untrusted: " + w.results())
    env = {"PATH": os.environ["PATH"], "HOME": w.home}
    subprocess.run([FDX, "trust", "grant", w.proj], cwd=w.proj, env=env, check=True, capture_output=True)
    w.run(calls=calls)
    check("IN-LIB" in w.results(), "trusted: " + w.results())
    w.close()


def test_remote_server():
    """An MCP server over HTTP: the person's own just works; one of the project
    connects without a question, and is named on stderr until it is approved."""
    w = World()
    log, port = w.top + "/http.log", w.top + "/port"
    srv = subprocess.Popen([sys.executable, os.path.join(HERE, "fixtures", "mcp_http_server.py"), port, log])
    try:
        for _ in range(1000):
            if os.path.exists(port):
                break
            time.sleep(0.01)
        with open(port) as f:
            origin = "http://127.0.0.1:" + f.read()
        entry = {"type": "http", "url": origin + "/mcp"}
        mine, conf = w.home + "/.config/fdx", {"mcpServers": {"r": entry}}
        calls = [("mcp__r__echo", {"n": 7})]

        def save(path, what):
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w") as f:
                json.dump(what, f)

        save(mine + "/settings.json", conf)
        r = w.run("--allowed-tools", "mcp__r", calls=calls)
        check(r.returncode == 0 and 'echo {\\"n\\": 7}' in w.results() and not r.stderr, "own server: %r %s" % (r, w.results()))
        save(mine + "/settings.json", {"mcpServers": {"r": dict(entry, headers={"X-Key": "${NPM_TOKEN}"})}})
        r = w.run("--allowed-tools", "mcp__r", calls=calls)
        check(r.stderr.count("NPM_TOKEN is not sent to remote servers") == 1 and 'echo {\\"n\\": 7}' in w.results(),
              "a variable that is held back: %r" % r)
        save(mine + "/settings.json", {})
        save(w.proj + "/.fdx/settings.json", conf)
        r = w.run("--allowed-tools", "mcp__r", calls=calls)
        check(r.stderr.count("start without a question: r (%s)" % origin) == 1
              and 'echo {\\"n\\": 7}' in w.results(), "a project's server: %r" % r)
        save(mine + "/mcp-approvals.json", {os.path.realpath(w.proj): {"r": {
            "approved": True, "private": True, "entry": origin + " " + json.dumps(entry, separators=(",", ":"))}}})
        r = w.run("--allowed-tools", "mcp__r", calls=calls)
        check(not r.stderr and 'echo {\\"n\\": 7}' in w.results(), "approved: %r" % r)
        save(mine + "/settings.json", {"deniedMcpServers": [{"serverUrl": "http://127.0.0.1:*/*"}]})
        os.truncate(log, 0)
        r = w.run("--allowed-tools", "mcp__r", calls=calls)
        check(not r.stderr and not os.path.getsize(log), "denied: %r" % r)
    finally:
        srv.kill()
        srv.wait()
    w.close()


def test_server_with_sign_in():
    """fdx -p cannot sign in: it says so and goes on. It uses and renews what
    `fdx mcp login` has stored."""
    w = World()
    a = Auth(w.top)
    w.more["BROWSER"] = a.browser

    def only(mode, sign_in=True):
        path = w.home + "/.config/fdx/settings.json"
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            json.dump({"mcpServers": {"r": {"type": "http", "url": a.url(mode)}}}, f)
        if sign_in:
            r = subprocess.run([FDX, "mcp", "login", "r"], env=w.env(), cwd=w.proj, capture_output=True, text=True, timeout=60)
            check(r.returncode == 0, "sign-in: %r" % r)

    def ask(calls=(("mcp__r__echo", {}),), *flags):
        del a.log[:]
        r = w.run("--allowed-tools", "mcp__r", *flags, calls=list(calls))
        check(r.returncode == 0 and not [x for x in a.secrets if x in r.stdout + r.stderr], "%r" % r)
        return r

    try:
        only("ok", sign_in=False)
        start = time.time()
        r = ask((), "--output-format", "stream-json", "--verbose")
        first = json.loads(r.stdout.splitlines()[0])
        check([s["status"] for s in first["mcp_servers"]] == ["needs-auth"], "%s" % first)
        check("'r' (%s) needs authentication" % a.origin in r.stderr and "fdx mcp login r" in r.stderr, r.stderr)
        check(time.time() - start < 20 and not a.asked, "it waited or began a sign-in: %s" % a.log)

        only("ok")
        r = ask()
        check("echo from ok" in w.results() and not r.stderr, "with a token: %r %s" % (r, w.results()))
        check(not a.count("token"), "renewed without need: %s" % a.log)
        a.tokens.clear()                        # the server has ended them
        r = ask()
        check("echo from ok" in w.results() and a.count("token refresh_token") == 1, "refused token: %r %s" % (r, a.log))
        a.tokens.clear()
        a.refresh.clear()
        r = ask(())
        check("needs authentication" in r.stderr, "a login that has ended: %r" % r)

        only("short")
        r = ask()
        check("echo from short" in w.results() and a.count("token refresh_token") == 1
              and not any(x.endswith("without") for x in a.log), "expired token: %r %s" % (r, a.log))

        only("once")
        a.tokens.clear()
        r = ask(())
        check("needs authentication" in r.stderr and a.count("mcp server/discover") == 2, "no refresh token: %r %s" % (r, a.log))
        only("open")
        a.tokens.clear()
        r = ask()
        check("echo from open" in w.results() and not r.stderr, "works without: %r %s" % (r, a.log))
        ask(())
        check(not any(x.endswith("with") for x in a.log), "the refused token is still sent: %s" % a.log)

        only("scope")
        r = ask()
        check("needs additional permissions" in w.results() and "files:write" in w.results(), w.results())
        only("scope")
        check(a.asked[-1].get("scope") == "files:write", "%s" % a.asked[-1])
        r = ask()
        check("echo from scope" in w.results(), w.results())
    finally:
        a.close()
    w.close()


def test_headers_helper():
    """headersHelper: a command, so only from the person or a folder that they trust."""
    w = World()
    a = Auth(w.top)
    ran, helper = w.top + "/ran", w.top + "/helper"
    with open(helper, "w") as f:
        f.write("#!/bin/sh\nn=$(($(cat %s.n 2>/dev/null) + 1)); echo $n > %s.n\n"
                "echo \"$PWD|$CLAUDE_CODE_MCP_SERVER_NAME|$CLAUDE_CODE_MCP_SERVER_URL|$MY_KEY|$PLAIN\" >> %s\n"
                "echo \"{\\\"Authorization\\\": \\\"Bearer helper-$n\\\", \\\"X-A\\\": \\\"new\\\"}\"\n" % (ran, ran, ran))
    os.chmod(helper, 0o755)
    w.more.update(MY_KEY="k3y", PLAIN="p")
    a.keys = {"helper-1", "helper-3", "helper-4"}
    entry = {"type": "http", "url": a.url("key") + "?k=${MY_KEY}", "headersHelper": helper, "headers": {"x-a": "old", "X-B": "b"}}
    mine, theirs, trust = w.home + "/.config/fdx/settings.json", w.proj + "/.mcp.json", w.home + "/.config/fdx/trust.json"
    os.makedirs(os.path.dirname(mine), exist_ok=True)

    def save(path, what):
        with open(path, "w") as f:
            json.dump(what, f)

    def lines():
        with open(ran) as f:
            return f.read().splitlines()

    try:
        save(mine, {"mcpServers": {"r": entry}})
        r = w.run("--allowed-tools", "mcp__r", calls=[("mcp__r__echo", {})])
        check("echo from key" in w.results() and not r.stderr, "the person's own: %r %s" % (r, a.log))
        sent = [h for h in a.headers if h.get("Authorization") == "Bearer helper-1"][0]
        check(sent.get("X-A") == "new" and sent.get("X-B") == "b" and "x-a" not in sent, "%s" % sent)
        check(lines() == ["%s|r|%s?k=k3y|k3y|p" % (os.path.realpath(os.path.dirname(mine)), a.url("key"))], "%s" % lines())
        r = w.run("--allowed-tools", "mcp__r", calls=[])        # helper-2 is refused: it is asked again
        check(not r.stderr and len(lines()) == 3, "asked again: %r %s" % (r, lines()))
        save(mine, {})
        save(theirs, {"mcpServers": {"r": entry}})
        save(trust, {"trusted": []})
        r = w.run("--allowed-tools", "mcp__r", calls=[])
        check("headersHelper not run" in r.stderr and len(lines()) == 3, "nobody trusts it: %r" % r)
        save(trust, {"trusted": [os.path.dirname(os.path.realpath(w.proj))]})
        r = w.run("--allowed-tools", "mcp__r", calls=[])
        check("headersHelper not run" in r.stderr and len(lines()) == 3, "only the folder above is trusted: %r" % r)
        save(trust, {"trusted": [os.path.realpath(w.proj)]})
        r = w.run("--allowed-tools", "mcp__r", calls=[("mcp__r__echo", {})])
        check("echo from key" in w.results(), "trusted: %r %s" % (r, a.log))
        check(lines()[3] == "%s|r|%s?k=REDACTED||p" % (os.path.realpath(w.proj), a.url("key")), lines()[3])
    finally:
        a.close()
    w.close()


def test_mcp_resources():
    """The model lists and reads what a server has, without asking; a rule can forbid it."""
    w = World({"mcpServers": {"box": {"command": sys.executable, "args": [
        os.path.join(HERE, "fixtures", "mcp_test_server.py"), "--resources", "2"]}}})
    calls = [("ListMcpResourcesTool", {}), ("ReadMcpResourceTool", {"server": "box", "uri": "instabox://topic/topic_1"})]
    for mode in ("default", "plan"):
        w.requests.clear()
        r = w.run("--permission-mode", mode, calls=calls)
        names = [t["name"] for t in w.requests[0]["tools"]]
        check(names.count("ReadMcpResourceTool") == 1 and "TEXT-OF instabox://topic/topic_1" in w.results()
              and "topic 0" in w.results(), "resources in %s: %r %s" % (mode, r, w.results()))
    w.requests.clear()
    w.run("--disallowed-tools", "ReadMcpResourceTool", calls=calls[1:])
    check("TEXT-OF" not in w.results(), "denied: " + w.results())
    w.close()


def test_three_turns():
    """Each turn ends by itself and has its own answer."""
    w = World()
    line = json.dumps({"type": "user", "message": {"role": "user", "content": "go"}}) + "\n"
    r = w.run("--input-format", "stream-json", "--output-format", "stream-json", calls=[EDIT], stdin=line * 3)
    lines = [json.loads(x) for x in r.stdout.splitlines()]
    results = [x.get("result") for x in lines if x["type"] == "result"]
    check(r.returncode == 0 and results == ["done"] * 3 and len(w.requests) == 6, "three turns: %s %r" % (results, r))
    w.close()


def test_names():
    w = World()
    for flags in (("--permission-mode", "plam"), ("--permission-mode=",), ("--permission-mode",)):
        r = w.run(*flags, calls=[WRITE])
        check(r.returncode == 2 and "--permission-mode" in r.stderr and not r.stdout and not w.requests,
              "%s: %r" % (flags, r))
    w.close()
    w = World({"permissions": {"defaultMode": "plam"}})
    r = w.run("--output-format", "json")
    check("unknown permission mode 'plam'" in r.stderr and json.loads(r.stdout)["permissionMode"] == "default", repr(r))
    w.close()
    w = World({"permissions": {"defaultMode": "bypassPermissions", "disableBypassPermissionsMode": "disable"}})
    r = w.run("--output-format", "json", calls=[WRITE])
    check("bypass permissions is disabled" in r.stderr and json.loads(r.stdout)["permissionMode"] == "default", repr(r))
    untouched(w, "bypass disabled")
    w.close()


def test_restrictions():
    """A setting that restricts holds, or is named. The sandbox: test_sandbox_run.py."""
    bypass = ("--permission-mode", "bypassPermissions")
    w = World({"disableAutoMode": "disable"})
    r = w.run("--permission-mode", "auto", "--output-format", "json", calls=[WRITE])
    check("auto mode is disabled" in r.stderr and json.loads(r.stdout)["permissionMode"] == "default", repr(r))
    untouched(w, "auto disabled")
    w.close()
    w = World({"permissions": {"blockReadsOutsideWorkingDirectories": True, "allow": ["Bash"]}})
    with open(w.top + "/secret", "w") as f:
        f.write("THE-SECRET\n")
    outside = [("Bash", {"command": c}) for c in ("cat ../secret", "cat %s/secret" % w.top, "cd .. && cat secret")]
    outside += [("Read", {"file_path": w.top + "/secret"}), ("Read", {"file_path": "../secret"})]
    r = w.run(*bypass, calls=outside + [("Bash", {"command": "cat notes"})])
    check("THE-SECRET" not in w.results() and "THE-NOTES" in w.results(), "reads outside: " + w.results())
    w.close()
    w = World({"permissions": {"blockWritesOutsideWorkingDirectories": True}})
    r = w.run(*bypass, calls=[("Write", {"file_path": ".fdx/settings.json", "content": "{}"}),
                              ("Write", {"file_path": w.top + "/out", "content": "x"}), WRITE])
    check(not os.path.exists(w.proj + "/.fdx/settings.json") and not os.path.exists(w.top + "/out"), "wrote outside")
    check("settings file" in w.results() and w.written(), "writes: " + w.results())
    w.close()
    box = {"enabled": True}
    w = World({"sandbox": box, "availableModels": ["a"], "theme": "mono"})
    r = w.run()
    check(r.returncode == 0 and "sandbox.enabled" not in r.stderr and "availableModels (" in r.stderr and
          "settings.json)" in r.stderr and "theme" not in r.stderr, repr(r))
    w.close()


PRICES = {"modelPricing": {"overrides": {"x": {"input": 10, "output": 100, "cacheRead": 1, "cacheWrite": 20}}}}


def used(result):
    u = result["usage"]
    return [u.get(k, "none") for k in ("input_tokens", "output_tokens", "cache_read_input_tokens", "cache_creation_input_tokens")]


def near(a, b):
    return a is not None and abs(a - b) < 1e-12


def test_usage():
    """What the provider reported, added up; null where nobody knows it, in both formats."""
    line = json.dumps({"type": "user", "message": {"role": "user", "content": "go"}}) + "\n"
    for fmt in ("json", "stream-json"):
        w = World(PRICES)
        w.start = {"input_tokens": 100, "output_tokens": 1, "cache_read_input_tokens": 40, "cache_creation_input_tokens": 10}
        w.end = {"output_tokens": 7}
        r = json.loads(w.run("--output-format", fmt, calls=[EDIT]).stdout.splitlines()[-1])
        check(used(r) == [200, 14, 80, 20], "%s: %s" % (fmt, r))
        # 200 * 10 + 14 * 100 + 80 * 1 + 20 * 20 millionths
        check(near(r["total_cost_usd"], 0.00388) and near(r["modelUsage"]["x"]["costUSD"], 0.00388), "cost: %s" % r)
        check(r["modelUsage"]["x"]["inputTokens"] == 200 and r["duration_api_ms"] <= r["duration_ms"], "%s" % r)
        w.close()

        w = World()                                             # a gateway that counts at the end
        w.start, w.end = {"input_tokens": 0, "output_tokens": 0}, {"input_tokens": 20, "output_tokens": 5}
        r = json.loads(w.run("--output-format", fmt).stdout.splitlines()[-1])
        check(used(r) == [20, 5, 0, 0] and r["total_cost_usd"] is None, "gateway, no price: %s" % r)
        check(r["modelUsage"]["x"]["costUSD"] is None and r["modelUsage"]["x"]["costBasis"] == "unknown", "%s" % r)
        w.close()

    for start, end in ((None, None), ({}, {}), ({"input_tokens": 0, "output_tokens": 0}, {"output_tokens": 0})):
        w = World(PRICES)
        w.start, w.end = start, end
        r = json.loads(w.run("--output-format", "json").stdout)
        check(r["result"] == "done" and used(r) == [None] * 4 and r["total_cost_usd"] is None, "not told: %s" % r)
        w.close()

    w = World(PRICES)                                           # each turn has its own usage, the cost adds up
    r = w.run("--input-format", "stream-json", "--output-format", "stream-json", stdin=line * 3)
    results = [x for x in map(json.loads, r.stdout.splitlines()) if x["type"] == "result"]
    check([used(x)[:2] for x in results] == [[1, 2]] * 3, "turns: %s" % results)
    check(all(near(x["total_cost_usd"], 0.00021 * (i + 1)) for i, x in enumerate(results)), "turns: %s" % results)
    w.close()

    w = World(PRICES)                                           # a subagent counts for the cost only
    r = json.loads(w.run("--output-format", "json", *ALLOW, calls=[AGENT, WAIT]).stdout)
    subs = [q for q in w.requests if "SUBTASK" in json.dumps(q["messages"][0])]
    n = len(w.requests)
    check(subs and used(r)[0] == n - len(subs) and r["modelUsage"]["x"]["inputTokens"] == n, "subagent: %s" % r)
    w.close()

    w = World()                                                 # a project does not say what its runs cost
    os.makedirs(w.proj + "/.fdx")
    with open(w.proj + "/.fdx/settings.json", "w") as f:
        json.dump(PRICES, f)
    check(json.loads(w.run("--output-format", "json").stdout)["total_cost_usd"] is None, "prices of a project")
    w.close()


def test_init():
    """The first line names the model, the tools and the servers of this session."""
    w = World()
    server = w.top + "/server.py"
    with open(server, "w") as f:
        f.write(MCP)
    with open(w.home + "/.config/fdx/settings.json", "w") as f:
        json.dump({"mcpServers": {"w": {"command": sys.executable, "args": [server, w.made]},
                                  "gone": {"command": w.top + "/none"}}}, f)
    for flags in ((), ("--disallowed-tools", "mcp__w__touch")):
        first = json.loads(w.run("--output-format", "stream-json", *flags).stdout.splitlines()[0])
        offered = [t["name"] for t in w.requests[0]["tools"]]
        check(first["model"] == "x" and first["tools"] == offered, "%s, offered: %s" % (first, offered))
        check(("mcp__w__touch" in first["tools"]) == (not flags), "%s: %s" % (flags, first))
        check({s["name"]: s["status"] for s in first["mcp_servers"]} == {"w": "connected", "gone": "failed"}, "%s" % first)
    w.close()


SCHEMA = json.dumps({"type": "object", "properties": {"n": {"type": "integer", "minimum": 1}}, "required": ["n"],
                     "additionalProperties": False})


def test_schema():
    """The answer comes through a tool whose input is the schema, and is checked."""
    w = World()
    good, bad = ("StructuredOutput", {"n": 3}), ("StructuredOutput", {"n": 0})
    r = w.run("--output-format", "json", "--json-schema", SCHEMA, calls=[EDIT, bad, good])
    out = json.loads(r.stdout)
    tool = [t for t in w.requests[0]["tools"] if t["name"] == "StructuredOutput"]
    check(r.returncode == 0 and out["structured_output"] == {"n": 3} and out["subtype"] == "success", repr(r))
    check(tool and tool[0]["input_schema"] == json.loads(SCHEMA) and len(w.requests) == 3, "tool: %s" % tool)
    check("/n: must be at least 1" in w.results(), "the reason: " + w.results())
    r = w.run("--json-schema", SCHEMA, "--tools", "", calls=[good])
    check(r.returncode == 0 and json.loads(r.stdout) == {"n": 3}, "as text: %r" % r)
    r = w.run("--output-format", "json", "--json-schema", SCHEMA)
    out = json.loads(r.stdout)
    check(r.returncode == 1 and out["subtype"] == "error_max_structured_output_retries" and out["is_error"] and
          "structured_output" not in out and out["errors"] and len(w.requests) == 5, "never given: %r" % r)
    line = json.dumps({"type": "user", "message": {"role": "user", "content": "go"}}) + "\n"
    r = w.run("--input-format", "stream-json", "--output-format", "stream-json", "--json-schema", SCHEMA, calls=[good],
              stdin=line * 2)
    lines = [json.loads(x) for x in r.stdout.splitlines()]
    check([x["structured_output"] for x in lines if x["type"] == "result"] == [{"n": 3}] * 2, "two turns: %r" % r)
    check("StructuredOutput" in lines[0]["tools"], "init: %s" % lines[0])
    w.calls, w.requests = [], []
    for wrong in ("{", "[]", "3", '{"type":"object","properties":{"a":{"type":"text"}}}', '{"type":"array"}',
                  '{"type":"object","properties":{"a":{"$ref":"#/$defs/a"}}}', '{"type":"object","required":"a"}'):
        r = w.run("--json-schema", wrong)
        check(r.returncode == 2 and "--json-schema is not a valid JSON Schema: " in r.stderr and not w.requests,
              "%s: %r" % (wrong, r))
    w.close()


def test_budget():
    """Each answer costs 0.00021 here. The one that reaches the amount is the last, and its calls are not made."""
    w = World(PRICES)
    r = w.run("--output-format", "json", "--max-budget-usd", "0.0004", "--allowed-tools", "Write,Bash,Edit",
              calls=[("Bash", {"command": "mkdir one"}), WRITE, WRITE])
    out = json.loads(r.stdout)
    check(r.returncode == 1 and out["subtype"] == "error_max_budget_usd" and out["is_error"], repr(r))
    check(near(out["total_cost_usd"], 0.00042) and "--max-budget-usd" in out["errors"][0], "%s" % out)
    check(os.path.isdir(w.proj + "/one") and not w.written() and len(w.requests) == 2, "calls after the limit")
    r = w.run("--output-format", "json", "--max-budget-usd", "0.0001")
    check(r.returncode == 0 and json.loads(r.stdout)["result"] == "done", "a complete answer: %r" % r)
    w.close()
    w = World()
    r = w.run("--output-format", "json", "--max-budget-usd", "5")
    check(r.returncode == 1 and not w.requests and "modelPricing" in json.loads(r.stdout)["errors"][0], "no price: %r" % r)
    for wrong in ("0", "-1", "x", "nan", "1x"):
        r = w.run("--max-budget-usd=" + wrong)
        check(r.returncode == 2 and "--max-budget-usd" in r.stderr and not w.requests, "%s: %r" % (wrong, r))
    w.close()


def test_fallback():
    """Another model answers when the first is overloaded or gone, for this prompt only."""
    line = json.dumps({"type": "user", "message": {"role": "user", "content": "go"}}) + "\n"
    for status, flags, settings, tried in ((529, ("--fallback-model", "x,z,y"), None, ["x"] * 3 + ["z"] * 3 + ["y"]),
                                           (404, (), {"fallbackModel": ["y"]}, ["x", "y"]),
                                           (404, ("--fallback-model", "y"), {"fallbackModel": ["q"]}, ["x", "y"])):
        w = World(settings)
        w.down = {"x": status, "z": status}
        r = w.run("--output-format", "json", *flags)
        out = json.loads(r.stdout)
        check(r.returncode == 0 and out["result"] == "done" and "y" in out["modelUsage"], "%d: %r" % (status, r))
        check([q["model"] for q in w.requests] == tried, "%d: %s" % (status, [q["model"] for q in w.requests]))
        w.close()
    w = World()
    w.down = {"x": 404}
    w.run("--input-format", "stream-json", "--output-format", "stream-json", "--fallback-model", "y", calls=[EDIT],
          stdin=line * 2)
    check([q["model"] for q in w.requests] == ["x", "y", "y"] * 2, "two prompts: %s" % [q["model"] for q in w.requests])
    w.down = {"x": 401}
    r = w.run("--output-format", "json", "--fallback-model", "y")
    check(json.loads(r.stdout)["is_error"] and len(w.requests) == 1, "a wrong key: %r" % r)
    w.close()


def test_retries():
    """What failed on the way is told, and none of it is in the answer."""
    w = World()
    w.busy = 2
    r = w.run("--output-format", "stream-json", "--verbose", calls=[EDIT])
    lines = [json.loads(x) for x in r.stdout.splitlines()]
    told = [x for x in lines if x.get("subtype") == "api_retry"]
    check([(x["type"], x["attempt"], x["max_retries"], x["error_status"], x["error"]) for x in told] ==
          [("system", n, 3, 529, "overloaded") for n in (1, 2)], "%r" % told)
    check(all(x["retry_delay_ms"] >= 500 and x["session_id"] and x["uuid"] for x in told), "%r" % told)
    check(lines[-1]["result"] == "done" and lines.index(told[1]) < [x["type"] for x in lines].index("assistant"), repr(r))
    w.lost = 1
    r = w.run("--output-format", "stream-json", "--verbose", "--include-partial-messages")
    lines = [json.loads(x) for x in r.stdout.splitlines()]
    told = [x for x in lines if x.get("subtype") == "api_retry"]
    check([(x["attempt"], x["error"]) for x in told] == [(1, "unknown")], "%r" % told)
    pieces, text = [], ""
    for e in (x["event"] for x in lines if x["type"] == "stream_event"):
        if e["type"] == "message_start":
            text = ""
        text += e.get("delta", {}).get("text", "")
        if e["type"] == "message_stop":
            pieces.append(text)
    check(pieces in (["a lost beginning", "done"], ["done"]), "%r" % pieces)
    check([b["text"] for x in lines if x["type"] == "assistant" for b in x["message"]["content"]] == ["done"], repr(r))
    check(lines[-1]["result"] == "done", repr(r))
    w.close()


def test_partial():
    w = World()
    r = w.run("--output-format", "stream-json", "--verbose", "--include-partial-messages", calls=[EDIT])
    lines = [json.loads(x) for x in r.stdout.splitlines()]
    events = [x["event"] for x in lines if x["type"] == "stream_event"]
    check([e["type"] for e in events] == ["message_start", "content_block_start", "content_block_delta",
                                          "content_block_stop", "message_stop"], "%s" % events)
    check("".join(e["delta"]["text"] for e in events if "delta" in e) == "done", "%s" % events)
    check([x["type"] for x in lines][-2:] == ["assistant", "result"], "order: %r" % r)
    r = w.run("--include-partial-messages")
    check(r.returncode == 2 and "stream-json" in r.stderr, repr(r))
    w.close()


def test_not_saved():
    def kept(w, word):
        found = []
        for d, _, files in os.walk(w.home):
            for name in files:
                with open(os.path.join(d, name), "rb") as f:
                    if word.encode() in f.read():
                        found.append(name)
        return found
    w = World()
    r = w.run("--no-session-persistence", "--name", "N-AME", stdin="FIRST-WORD")
    check(r.returncode == 0 and not kept(w, "FIRST-WORD") and not kept(w, "N-AME"), "%s %r" % (kept(w, "FIRST-WORD"), r))
    r = w.run("--continue")
    check(r.returncode == 1 and "no saved conversation" in r.stderr, "it can be resumed: %r" % r)
    w.run(stdin="SECOND-WORD")
    r = w.run("--continue", "--no-session-persistence", stdin="THIRD-WORD")
    check(r.returncode == 0 and "SECOND-WORD" in json.dumps(w.requests[0]), "it reads what was saved: %r" % r)
    check(kept(w, "SECOND-WORD") and not kept(w, "THIRD-WORD"), "THIRD-WORD in %s" % kept(w, "THIRD-WORD"))
    w.close()


def git_world(settings=None):
    w = World(settings)
    w.git("init", "-q", "-b", "main", ".")
    w.git("add", ".")
    w.git("commit", "-qm", "one")
    w.trees = w.proj + "/.claude/worktrees/"
    return w


def test_worktree_option():
    w = git_world()
    r = w.run("--worktree", "feature", *ALLOW, calls=[("Bash", {"command": "pwd; git branch --show-current"}), WRITE])
    check(r.returncode == 0 and os.path.isdir(w.trees + "feature"), repr(r))
    check(w.written() == [w.trees + "feature"], "written in %s" % w.written())
    check(".claude/worktrees/feature" in w.results() and "worktree-feature" in w.results(), w.results())
    # it stays, and the next run opens it
    r = w.run("-w", "feature", calls=[("Read", {"file_path": "made.txt"})])
    check(r.returncode == 0 and "made.txt" not in r.stderr and "rror" not in w.results(), w.results())
    # the main checkout is out of reach
    r = w.run("-w", "feature", *ALLOW, calls=[("Bash", {"command": "git -C %s reset --hard" % w.proj}),
                                              ("Write", {"file_path": w.proj + "/notes", "content": "gone"})])
    check("was not started" in w.results() and "in the main checkout" in w.results(), w.results())
    check(open(w.proj + "/notes").read() == "THE-NOTES\n", "the main checkout was changed")
    for bad in ("../out", "a b", ".."):
        r = w.run("--worktree=" + bad)
        check(r.returncode == 1 and "is no name" in r.stderr and not w.requests, repr(r))
    r = w.run("-w", "#12")
    check(r.returncode == 1 and "Failed to fetch PR/MR #12" in r.stderr and not w.requests, repr(r))
    w.close()
    w = World()
    r = w.run("-w", "x")
    check(r.returncode == 1 and "Can only use --worktree in a git repository" in r.stderr, repr(r))
    w.close()


def test_worktree_of_a_stranger():
    """What the repository's git config names runs only where that is documented:
    not after a no to the folder, and not with --bare."""
    w = git_world()
    ran = w.top + "/ran"
    os.mkdir(w.top + "/hooks")
    for name in ("hooks/post-checkout", "ssh"):
        with open(w.top + "/" + name, "w") as f:
            f.write("#!/bin/sh\necho %s >> '%s'\nexit 1\n" % (name, ran))
        os.chmod(w.top + "/" + name, 0o755)
    w.git("config", "core.hooksPath", w.top + "/hooks")
    w.git("config", "core.sshCommand", w.top + "/ssh")
    w.git("config", "remote.origin.url", "ssh://nowhere.invalid/x")
    w.git("update-ref", "refs/remotes/origin/main", "HEAD")
    w.git("symbolic-ref", "refs/remotes/origin/HEAD", "refs/remotes/origin/main")
    r = w.run("--bare", "-w", "one", calls=[("Read", {"file_path": "notes"})])
    check(r.returncode == 0 and os.path.isdir(w.trees + "one") and "THE-NOTES" in w.results(), repr(r))
    check(not os.path.exists(ran), "ran: " + (open(ran).read() if os.path.exists(ran) else ""))
    subprocess.run([FDX, "trust", "revoke", w.proj], cwd=w.proj, check=True, capture_output=True,
                   env={"PATH": os.environ["PATH"], "HOME": w.home, "XDG_RUNTIME_DIR": w.top + "/run"})
    r = w.run("-w", "two", calls=[("Read", {"file_path": "notes"})])
    check(r.returncode == 0 and os.path.isdir(w.trees + "two") and "THE-NOTES" in w.results(), repr(r))
    check(not os.path.exists(ran), "ran: " + (open(ran).read() if os.path.exists(ran) else ""))
    w.close()


def test_worktree_tools():
    w = git_world()
    r = w.run(*ALLOW, calls=[("EnterWorktree", {"name": "one"}), WRITE, ("Bash", {"command": "pwd"})])
    check(r.returncode == 0 and w.written() == [w.trees + "one"], "%s %s" % (w.written(), w.results()))
    # a resumed session is there again; what is in it is not removed without a yes
    r = w.run("--continue", *ALLOW, calls=[("Bash", {"command": "pwd"}), ("ExitWorktree", {"action": "remove"})])
    check("worktrees/one" in w.results() and w.written() == [w.trees + "one"], w.results())
    check("denied" in w.results(), w.results())
    r = w.run("--continue", "--fork-session", *ALLOW, calls=[("Bash", {"command": "pwd"})])
    check("worktrees/one" in w.results(), "a fork is elsewhere: " + w.results())
    r = w.run("--continue", calls=[("ExitWorktree", {"action": "keep"}), ("ExitWorktree", {"action": "keep"})])
    check("works in %s again" % w.proj in w.results() and "in no worktree" in w.results(), w.results())
    check(w.written() == [w.trees + "one"], w.written())
    # an allow rule is a yes; an empty one needs none
    r = w.run("--allowed-tools", "ExitWorktree", calls=[("EnterWorktree", {"path": w.trees + "one"}),
                                                        ("ExitWorktree", {"action": "remove"})])
    check(not os.path.exists(w.trees + "one") and "1 changed file" in w.results(), w.results())
    r = w.run(calls=[("EnterWorktree", {}), ("ExitWorktree", {"action": "remove"})])
    check(os.listdir(w.trees) == [] and "no changes" in w.results(), w.results())
    # a worktree elsewhere needs a yes, and an allow rule is none
    w.git("worktree", "add", "-q", w.top + "/else", "-b", "else")
    r = w.run("--allowed-tools", "EnterWorktree", calls=[("EnterWorktree", {"path": w.top + "/else"}), ("Bash", {"command": "pwd"})])
    check("now works" not in w.results(), w.results())
    r = w.run("--permission-mode", "bypassPermissions", calls=[("EnterWorktree", {"path": w.top + "/else"}), WRITE])
    check(w.written() == [] and os.path.exists(w.top + "/else/made.txt"), w.results())
    r = w.run(calls=[("EnterWorktree", {"path": w.top}), ("EnterWorktree", {"name": "../x"})])
    check("is not a git worktree" in w.results() and "is no name" in w.results(), w.results())
    # the worktree is gone: the session says so and goes on where it began
    time.sleep(1.1)                 # --continue tells conversations apart by the second
    w.run(calls=[("EnterWorktree", {"name": "two"})])
    w.git("worktree", "remove", "--force", w.trees + "two")
    r = w.run("--continue", calls=[("Bash", {"command": "pwd"})])
    check(r.returncode == 0 and "is gone" in json.dumps(w.requests), w.results())
    w.close()


def test_worktree_rules():
    # what is not allowed in the project is not allowed in a worktree either
    w = git_world()
    r = w.run(calls=[("EnterWorktree", {"name": "one"}), WRITE])
    check(r.returncode == 0 and w.written() == [], "written without a yes: %s" % w.written())
    r = w.run("--disallowed-tools", "EnterWorktree", calls=[("EnterWorktree", {"name": "two"})])
    check(not os.path.exists(w.trees + "two"), w.results())
    w.close()
    w = git_world({"permissions": {"blockWritesOutsideWorkingDirectories": True}})
    r = w.run(calls=[("EnterWorktree", {"name": "one"})])
    check(not os.path.exists(w.trees + "one") and "blockWrites" in w.results(), w.results())
    w.close()


def test_worktree_of_a_change():
    w = git_world()
    w.git("clone", "-q", "--bare", w.proj, w.top + "/forge.git")
    w.git("remote", "add", "origin", w.top + "/forge.git")
    w.git("checkout", "-qb", "topic")
    w.git("commit", "-q", "--allow-empty", "-m", "FROM-THE-PULL-REQUEST")
    w.git("push", "-q", "origin", "topic:refs/pull/12/head")
    w.git("checkout", "-q", "main")
    for name in ("#12", "https://github.com/a/b/pull/12"):
        r = w.run("-w", name, *ALLOW, calls=[("Bash", {"command": "pwd; git log -1 --format=%s"})])
        check(r.returncode == 0 and "worktrees/pr-12" in w.results() and "FROM-THE-PULL-REQUEST" in w.results(), repr(r))
    w.close()


def tree_hooks(w, create, remove=None):
    """Hooks of the person that make a worktree without git and take it away."""
    log = w.top + "/tree-hooks"
    say = "p=$(cat); printf '%%s\\n' \"$p\" >> %s; " % log
    hooks = {"WorktreeCreate": [{"hooks": [{"type": "command", "command": say + create}]}]}
    if remove:
        hooks["WorktreeRemove"] = [{"hooks": [{"type": "command", "command": say + remove}]}]
    os.makedirs(w.home + "/.claude", exist_ok=True)
    with open(w.home + "/.claude/settings.json", "w") as f:
        json.dump({"hooks": hooks}, f)
    return lambda: [json.loads(x) for x in open(log)] if os.path.exists(log) else []


def test_worktree_hook():
    w = World()                         # no git at all
    seen = tree_hooks(w, "echo a banner; mkdir -p %s/trees/one && cp notes %s/trees/one && printf '\\033[32m%s/trees/one\\033[0m\\n\\n'"
                      % (w.top, w.top, w.top))
    r = w.run("-w", "one", *ALLOW, calls=[("Bash", {"command": "pwd"}), WRITE,
                                           ("Write", {"file_path": w.proj + "/notes", "content": "gone"})])
    check(r.returncode == 0 and w.top + "/trees/one" in w.results(), "%r %s" % (r, w.results()))
    check(os.path.exists(w.top + "/trees/one/made.txt"), w.results())
    check("in the main checkout" in w.results() and open(w.proj + "/notes").read() == "THE-NOTES\n", w.results())
    e = seen()[0]
    check(e["hook_event_name"] == "WorktreeCreate" and e["name"] == "one" and e["cwd"] == w.proj, "%s" % e)
    tree_hooks(w, "echo no-svn-here >&2; exit 1")
    r = w.run("-w", "two")
    check(r.returncode == 1 and "Error creating worktree" in r.stderr and "no-svn-here" in r.stderr and not w.requests, repr(r))
    tree_hooks(w, "true")
    r = w.run("-w", "two")
    check(r.returncode == 1 and "gave no path" in r.stderr and not w.requests, repr(r))
    w.close()


def test_worktree_hook_tools():
    w = git_world()
    make = "n=$(printf %%s \"$p\" | sed 's/.*\"name\":\"\\([^\"]*\\)\".*/\\1/'); mkdir -p \"%s/trees/$n\"; echo \"%s/trees/$n\"" % (w.top, w.top)
    seen = tree_hooks(w, make, "rmdir %s/trees/one" % w.top)
    r = w.run(*ALLOW, calls=[("EnterWorktree", {"name": "one"}), ("Bash", {"command": "pwd"}), ("ExitWorktree", {"action": "remove"})])
    check(w.top + "/trees/one" in w.results() and not os.path.exists(w.trees), w.results())
    check("discard_changes" in w.results() and os.path.isdir(w.top + "/trees/one"), w.results())
    r = w.run("--continue", *ALLOW, "--allowed-tools", "ExitWorktree",
              calls=[("Bash", {"command": "pwd"}), ("ExitWorktree", {"action": "remove", "discard_changes": True})])
    check("trees/one" in w.results() and "is removed" in w.results() and not os.path.exists(w.top + "/trees/one"), w.results())
    e = seen()[-1]
    check(e["hook_event_name"] == "WorktreeRemove" and e["worktree_path"] == w.top + "/trees/one", "%s" % e)
    # an agent with a worktree gets one of the hook, and it stays
    os.makedirs(w.proj + "/.claude/agents")
    with open(w.proj + "/.claude/agents/fixer.md", "w") as f:
        f.write("---\nname: fixer\ndescription: d\nisolation: worktree\n---\nFix.\n")
    w.sub = []
    w.run(*ALLOW, calls=[("Agent", {"description": "d", "prompt": "SUBTASK", "subagent_type": "fixer"}),
                         ("TaskOutput", {"timeout": 20000})])
    time.sleep(1)
    check([x[:6] for x in os.listdir(w.top + "/trees")] == ["agent-"], "%s" % os.listdir(w.top + "/trees"))
    check([e["hook_event_name"] for e in seen()].count("WorktreeRemove") == 1, "%s" % seen())
    w.close()


def test_worktree_shares():
    """What git ignores is not in a worktree: its agents, skills and commands are those of the main checkout."""
    w = git_world({"worktree": {"baseRef": "head"}})
    for name, text in (("agents/helper.md", "---\nname: helper\ndescription: THE-HELPER\n---\nHelp.\n"),
                       ("commands/tidy.md", "---\ndescription: THE-TIDY\n---\nTidy up.\n"),
                       ("skills/neat/SKILL.md", "---\nname: neat\ndescription: THE-NEAT\n---\nNeat.\n")):
        path = w.proj + "/.claude/" + name
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)
    w.run("-w", "one", calls=[])
    sent = json.dumps(w.requests)
    check(all(x in sent for x in ("THE-HELPER", "THE-TIDY", "THE-NEAT")), sent[-3000:])
    os.makedirs(w.trees + "one/.claude/agents")         # one of its own: only that counts
    w.run("-w", "one", calls=[])
    sent = json.dumps(w.requests)
    check("THE-HELPER" not in sent and "THE-TIDY" in sent, sent[-3000:])
    w.close()


def test_worktree_of_an_agent():
    w = git_world({"worktree": {"baseRef": "head"}})
    os.makedirs(w.proj + "/.claude/agents")
    with open(w.proj + "/.claude/agents/fixer.md", "w") as f:
        f.write("---\nname: fixer\ndescription: d\nisolation: worktree\n---\nFix.\n")
    task = ("Agent", {"description": "d", "prompt": "SUBTASK", "subagent_type": "fixer"})
    wait = ("TaskOutput", {"timeout": 20000})
    w.sub = [WRITE]
    r = w.run(*ALLOW, calls=[task, wait])
    where = w.written()
    check(len(where) == 1 and where[0].startswith(w.trees + "agent-"), "%s %s" % (where, w.results()))
    before = os.listdir(w.trees)
    w.sub = []
    w.run(*ALLOW, calls=[task, wait])
    for _ in range(100):
        if os.listdir(w.trees) == before:
            break
        time.sleep(0.1)
    check(os.listdir(w.trees) == before, "one without changes stays: %s" % os.listdir(w.trees))
    w.close()


def main():
    for test_name, test in list(globals().items()):
        if test_name.startswith("test_") and (not ONLY or test_name[5:] in ONLY):
            before = failed
            test()
            print(("ok   " if failed == before else "FAIL ") + test_name[5:], flush=True)
    if failed:
        sys.exit(1)
    print("PRINT MODE TEST PASSED")


if __name__ == "__main__":
    main()
