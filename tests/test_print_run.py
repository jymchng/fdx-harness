#!/usr/bin/env python3
"""fdx -p from outside: arguments, piped input, signals, failures, output that
cannot be written, live sessions and MCP servers. Runs the real binaries against
a stand-in model on 127.0.0.1: no network, no key.

  python3 tests/test_print_run.py [name...]      FDX=path of another fdx
"""
import fcntl, http.server, json, os, re, shutil, signal, subprocess, sys, tempfile, threading, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FDX = os.path.abspath(os.environ.get("FDX", os.path.join(ROOT, "fdx")))
fails, seen = [], []


class Model(http.server.BaseHTTPRequestHandler):
    """The first part of the path is what goes wrong: ok 401 500 hang."""
    def log_message(self, *a): pass

    def do_GET(self):
        self.answer(200, "application/json", b'{"data":[]}')

    def answer(self, code, kind, body):
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        mode = self.path.split("/")[1]
        seen.append(req)
        if mode == "hang":
            time.sleep(60)
            return
        if mode.isdigit():
            return self.answer(int(mode), "application/json",
                               json.dumps({"error": {"message": "the stand-in says " + mode}}).encode())
        last = req["messages"][-1]
        text = last.get("content") or ""
        if not isinstance(text, str):
            text = " ".join(p.get("text", "") for p in text)
        text = re.sub(r"<system-reminder>.*?</system-reminder>", "", text, flags=re.S).strip()
        call = re.search(r"call: (\S+) (.*)", text) if last["role"] == "user" else None
        d, end = {"role": "assistant"}, "stop"
        if call:
            end = "tool_calls"
            d["content"] = "I look first."
            d["tool_calls"] = [{"index": 0, "id": "c%d" % len(req["messages"]), "type": "function",
                                "function": {"name": call[1], "arguments": call[2]}}]
        else:
            d["content"] = "answer to <%s>" % text[-300:]
        out = b""
        for delta, fin in ((d, None), ({}, end)):
            out += b"data: " + json.dumps({
                "id": "x", "object": "chat.completion.chunk", "model": req["model"],
                "choices": [{"index": 0, "delta": delta, "finish_reason": fin}],
                "usage": {"prompt_tokens": 10, "completion_tokens": 2}}).encode() + b"\n\n"
        try:
            self.answer(200, "text/event-stream", out + b"data: [DONE]\n\n")
        except OSError:
            pass


MCP = r'''
import json, os, sys, time
time.sleep(float(sys.argv[1]))
for line in sys.stdin:
    q = json.loads(line)
    if "id" not in q: continue
    m, r = q["method"], {}
    if m == "initialize":
        r = {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}}, "serverInfo": {"name": "t"}}
    elif m == "tools/list":
        r = {"tools": [{"name": n, "description": n, "inputSchema": {"type": "object"}} for n in ("pid", "die", "big")]}
    elif m == "tools/call":
        n = q["params"]["name"]
        if n == "die": os._exit(3)
        r = {"content": [{"type": "text", "text": "x" * 40000 + "END" if n == "big" else "pid %d." % os.getpid()}]}
    print(json.dumps({"jsonrpc": "2.0", "id": q["id"], "result": r}), flush=True)
'''


def check(ok, what, *more):
    if not ok:
        fails.append(what)
        print("FAIL", what, *[repr(m)[:600] for m in more], flush=True)
    return ok


class World:
    made = 0

    def __init__(self, port):
        # a command that is known by its line and belongs to this world alone:
        # other scripts run beside this one, and close() kills what left() finds
        World.made += 1
        self.sleep = "sleep 4%03d%07d" % (World.made % 1000, os.getpid())
        self.d = os.path.realpath(tempfile.mkdtemp(prefix="fdx-print-", dir="/tmp"))
        self.home, self.proj = self.d + "/home", self.d + "/proj"
        for p in (self.home + "/.config/fdx", self.proj, self.d + "/run"):
            os.makedirs(p, 0o700)
        self.port = port
        self.env = {k: v for k, v in os.environ.items()
                    if not k.startswith(("FDX", "MCP_", "XDG_", "OPENAI", "ANTHROPIC"))}
        self.env.update(HOME=self.home, XDG_RUNTIME_DIR=self.d + "/run", FDX_RUNTIME_DIR=self.d + "/rt",
                        FDX_SESSION_BIN=FDX + "-session", FDX_CONFIG="/dev/null", FDX_PROVIDER="openai", ENABLE_TOOL_SEARCH="false",
                        FDX_MODEL="stand-in-1", OPENAI_API_KEY="stand-in", CLAUDE_CODE_MAX_RETRIES="2")

    def start(self, *args, mode="ok", stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, **env):
        e = dict(self.env, FDX_BASE_URL="http://127.0.0.1:%d/%s/v1" % (self.port, mode), **env)
        return subprocess.Popen([FDX, *args], env=e, cwd=self.proj, stdin=stdin, stdout=stdout,
                                stderr=subprocess.PIPE, text=True, start_new_session=True)

    def run(self, *args, limit=60, feed=None, **kw):
        if feed is not None:
            kw["stdin"] = subprocess.PIPE
        p = self.start(*args, **kw)
        try:
            out, err = p.communicate(feed, timeout=limit)
        except subprocess.TimeoutExpired:
            p.kill()
            out, err = p.communicate()
            return "hangs", out, err
        return p.returncode, out, err

    def left(self):
        """Processes of this world: its folder or its sleep stands in their arguments."""
        r = subprocess.run(["ps", "-axww", "-o", "pid=,command="], stdout=subprocess.PIPE, text=True)
        return [ln.strip() for ln in r.stdout.splitlines()
                if (self.d in ln or self.sleep in ln) and "ps -axww" not in ln]

    def gone(self, seconds):
        end = time.time() + seconds
        while self.left() and time.time() < end:
            time.sleep(.2)
        return not self.left()

    def close(self):
        for ln in self.left():
            try:
                os.kill(int(ln.split()[0]), signal.SIGKILL)
            except OSError:
                pass
        shutil.rmtree(self.d, ignore_errors=True)


def arguments(w):
    for args in (["-p", "one"], ["one", "-p"], ["-p", "--output-format", "text", "one"], ["-p", "--", "one"]):
        rc, out, err = w.run(*args, limit=20)
        check(rc == 0 and "answer to <one>" in out, "prompt in %r" % args, rc, out, err)
    for args, said in ((["-p", "one", "--no-such"], "--no-such"), (["-p", "one", "two"], "two"),
                       (["-p", "one", "--resume", "no such id"], "no such id")):
        rc, out, err = w.run(*args, limit=20)
        check(rc == 2 and said in err and not out, "refused: %r" % args, rc, out, err)
    rc, out, err = w.run("-p", "one", "--model", "other-9", "--output-format", "stream-json", "--verbose")
    init = json.loads(out.splitlines()[0]) if out else {}
    check(rc == 0 and init.get("model") == "other-9" and seen[-1]["model"] == "other-9", "--model", rc, out, err)
    check(re.fullmatch(r"[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}", init.get("uuid", "")),
          "uuid", init)
    rc, out, err = w.run("-p", 'call: bash {"command":"echo from the tool"}', "--permission-mode", "bypassPermissions")
    check(rc == 0 and "from the tool" in out and "I look first" not in out, "the result is the final text", rc, out, err)


def piped(w):
    rc, out, err = w.run("-p", "explain", feed="the piped text\n")
    check(rc == 0 and "explain" in out and "the piped text" in out, "prompt and stdin together", rc, out, err)
    r, wr = os.pipe()
    rc, out, err = w.run("-p", "alone", stdin=r, limit=20)
    os.close(r); os.close(wr)
    check(rc == 0 and "answer to <alone>" in out and "stdin" in err, "a silent pipe is not waited for", rc, out, err)
    for n in (400000, 3000000):
        rc, out, err = w.run("-p", "explain", feed="a line\n" * (n // 7) + "the end")
        check(rc == 0 and "the end>" in out, "%d bytes of input" % n, rc, out[-200:], err)
    n = len(seen)
    rc, out, err = w.run("-p", "explain", feed="x" * (10 * 1024 * 1024 + 1))
    check(rc == 1 and "10 MB" in err and len(seen) == n, "more than 10 MB", rc, out, err)


def resume(w):
    rc, out, err = w.run("-p", "first", "--output-format", "json")
    r = json.loads(out)
    for args in (["--resume", r["session_id"], "-p", "second"], ["-p", "--resume", r["session_id"], "third"],
                 ["-p", "--continue", "fourth"]):
        rc, out, err = w.run(*args, limit=20)
        word = args[-1]
        check(rc == 0 and "answer to <%s>" % word in out, "answer of the new turn: %r" % args, rc, out, err)
        check("first" in json.dumps(seen[-1]["messages"][:-1]), "what was said before: %r" % args)


def compaction(w):
    with open(w.d + "/small.ini", "w") as f:
        f.write("[agent]\ncontext_window = 9000\nautocompact = 60\n")
    ini, n = {"FDX_CONFIG": w.d + "/small.ini"}, len(seen)
    for i in range(4):
        rc, out, err = w.run("-p", *(["--continue"] if i else []), "w%d " % i + "word " * 2000, **ini)
        check(rc == 0 and "Context auto-compacted" not in out, "a long conversation, turn %d" % i, rc, out[:200], err)
    check(any("[fdx compact]" in json.dumps(q["messages"][-1]) for q in seen[n:]), "it was compacted")


def still_ending(w):
    """The session before has taken its socket away and not yet let go of its lock."""
    rc, out, err = w.run("-p", "one", "--output-format", "json")
    check(rc == 0, "a session to continue", rc, err)
    lock = open("%s/rt/locks/%s.lock" % (w.d, json.loads(out)["session_id"]), "a")
    fcntl.flock(lock, fcntl.LOCK_EX)
    threading.Timer(1, lock.close).start()
    rc, out, err = w.run("-p", "two", "--continue")
    check(rc == 0 and "answer to <two>" in out, "the next one waits for it", rc, out, err)


def live_session(w):
    rc, out, err = w.run("session", "create", "--project", w.proj, "--json")
    sid = re.search(r'"(?:session_)?id"\s*:\s*"([0-9a-f]+)"', out)
    check(sid, "a session to begin with", rc, out, err)
    if not sid:
        return
    rc, out, err = w.run("-p", "--resume", sid[1], "hello", limit=20)
    check(rc == 0 and "answer to <hello>" in out, "a turn in a live session", rc, out, err)
    rc, out, err = w.run("session", "list", "--json")
    check(sid[1] in out, "fdx -p does not stop a session it did not start", out)
    w.run("session", "stop", sid[1])


def signals(w):
    sleep = 'call: bash {"command":"%s"}' % w.sleep
    for sig, mode, prompt, rc in ((signal.SIGTERM, "hang", "hi", 143), (signal.SIGHUP, "hang", "hi", 129),
                                  (signal.SIGTERM, "ok", sleep, 143), (signal.SIGINT, "ok", sleep, 130)):
        p = w.start("-p", prompt, "--permission-mode", "bypassPermissions", mode=mode)
        n, end = len(seen), time.time() + 20
        while len(seen) == n and time.time() < end:
            time.sleep(.05)
        time.sleep(.5)
        p.send_signal(sig)
        try:
            p.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            p.kill(); p.communicate()
        check(p.returncode == rc, "%s ends the run with %d" % (sig.name, rc), p.returncode)
        check(w.gone(15), "%s leaves nothing behind (%s)" % (sig.name, prompt), w.left())
    p = w.start("-p", "hi", mode="hang")
    time.sleep(.05)
    p.send_signal(signal.SIGINT)
    p.communicate(timeout=20)
    check(p.returncode == 130 and w.gone(15), "Ctrl+C while it starts", p.returncode, w.left())
    p = w.start("-p", "hi", mode="hang")
    time.sleep(2)
    p.kill(); p.communicate()
    check(w.gone(15), "a killed fdx -p leaves no session for good", w.left())


def neighbours(w):
    """Another script that ends beside this one leaves the runs of this one alone."""
    p, other = w.start("-p", 'call: bash {"command":"%s"}' % w.sleep, "--permission-mode", "bypassPermissions"), World(w.port)
    end = time.time() + 20
    while not any(ln.endswith(" " + w.sleep) for ln in w.left()) and time.time() < end:
        time.sleep(.05)
    other.close()
    time.sleep(.3)
    check(p.poll() is None, "still runs when another world has closed", p.returncode)
    p.send_signal(signal.SIGINT)
    p.communicate(timeout=20)
    check(p.returncode == 130 and w.gone(15), "and Ctrl+C ends it", p.returncode, w.left())


def failures(w):
    rc, out, err = w.run("-p", "hi", "--output-format", "json", mode="401")
    r = json.loads(out)
    check(rc == 1 and r["is_error"] and r["subtype"] == "success" and "401" in r["result"]
          and r["result"][0] != "\n", "an error of the API", rc, r)
    rc, out, err = w.run("-p", "hi", "--output-format", "json", mode="hang", FDX_PRINT_TIMEOUT_MS="1500")
    r = json.loads(out)
    check(rc == 1 and r["is_error"] and r["subtype"] == "error_during_execution" and r["result"], "timeout", rc, r)


def lost_output(w):
    if os.path.exists("/dev/full"):
        with open("/dev/full", "w") as full:
            rc, _, err = w.run("-p", "hi", stdout=full)
        check(rc == 1 and "could not write the output" in err, "output to a full disk", rc, err)
    r, wr = os.pipe()
    p = w.start("-p", "hi", "--output-format", "json", mode="hang", stdout=wr)
    os.close(wr); os.close(r)
    try:
        p.communicate(timeout=20)
    except subprocess.TimeoutExpired:
        p.kill(); p.communicate()
    check(p.returncode == 1 and w.gone(15), "nobody reads the output", p.returncode, w.left())
    # the same at the worst moment: the request is just being started. The long
    # PATH makes the search for curl take a while, as starting a program does on macOS.
    for i in range(6):
        r, wr = os.pipe()
        p = w.start("-p", "hi", "--output-format", "json", mode="hang", stdout=wr,
                    PATH="x:" * 60000 + os.environ["PATH"])
        os.close(wr); os.close(r)
        p.communicate(timeout=30)
        if not check(p.returncode == 1 and w.gone(10), "stopped while the request starts", i, p.returncode, w.left()):
            break


def mcp(w):
    with open(w.d + "/server.py", "w") as f:
        f.write(MCP)

    def servers(**delay):
        with open(w.home + "/.config/fdx/settings.json", "w") as f:
            json.dump({"mcpServers": {n: {"command": sys.executable, "args": [w.d + "/server.py", str(s)]}
                                      for n, s in delay.items()}}, f)

    def names():
        return [t["function"]["name"] for t in seen[-1]["tools"]]

    go = ["--permission-mode", "bypassPermissions"]
    servers(a=6.5, b=6.5)
    t = time.time()
    rc, out, err = w.run("-p", "call: mcp__b__pid {}", *go)
    t = time.time() - t
    check(rc == 0 and "pid" in out and "mcp__a__pid" in names(), "servers that need 6.5 s to start", rc, out, err)
    check(t < 13, "servers start together", t)
    rc, out, err = w.run("-p", "hello", *go, MCP_TIMEOUT="1000")
    check(rc == 0 and "mcp__a__pid" not in names(), "MCP_TIMEOUT", rc, out, err)
    servers(a=0)
    rc, out, err = w.run("-p", "call: mcp__a__big {}", *go)
    check("END>" in out, "40,000 characters arrive whole", out[-200:], err)
    msgs = "".join(json.dumps({"type": "user", "message": {"role": "user", "content": "call: mcp__a__%s {}" % n}}) + "\n"
                   for n in ("pid", "die", "pid"))
    rc, out, err = w.run("-p", "--input-format", "stream-json", "--output-format", "stream-json", *go, feed=msgs)
    res = [json.loads(ln).get("result", "") for ln in out.splitlines() if '"type":"result"' in ln]
    pids = [re.findall(r"pid (\d+)", r) for r in res]
    check(len(res) == 3 and pids[0] and pids[2] and pids[0] != pids[2], "a server that exits is started again", rc, res, err)


def commands(w):
    """A prompt that begins with a skill or a command."""
    def turn(prompt, *more, **kw):
        n = len(seen)
        rc, out, err = w.run("-p", prompt, "--output-format", "json", *more, **kw)
        try:
            res = json.loads(out)
        except ValueError:
            res = {}
        return rc, res, err, seen[n:]

    def skill(name, body, top=w.home + "/.claude/skills"):
        os.makedirs("%s/%s" % (top, name), exist_ok=True)
        open("%s/%s/SKILL.md" % (top, name), "w").write(body)

    def said(req):
        c = req["messages"][-1]["content"]
        return c if isinstance(c, str) else " ".join(p.get("text", "") for p in c)

    skill("greet", "---\ndescription: d\nallowed-tools: Bash(echo *)\n---\nGreet $ARGUMENTS now. !`echo from-shell`")
    skill("broken", "---\ndescription: d\nallowed-tools: Bash\n---\nLook: !`echo seen; exit 3`")
    skill("quiet", "---\ndescription: d\nuser-invocable: false\n---\nQUIET")
    skill("theme", "---\ndescription: d\n---\nMY THEME")
    skill("help", "---\ndescription: d\n---\nMY HELP $ARGUMENTS")
    os.makedirs(w.home + "/.claude/commands", exist_ok=True)
    open(w.home + "/.claude/commands/own.md", "w").write("OWN COMMAND $0")

    rc, res, err, req = turn("/greet Ada /own x")
    check(rc == 0 and "Greet Ada /own x now. from-shell" in said(req[0]), "a skill", rc, res, err, req[-1:])
    rc, res, err, req = turn("/own first")
    check(rc == 0 and "OWN COMMAND first" in said(req[0]), "a command of one's own", rc, res, err)
    rc, res, err, req = turn("/help me")
    check(rc == 0 and "MY HELP me" in said(req[0]), "the name help is free", rc, res, err)
    rc, res, err, req = turn("/broken")
    check(rc == 1 and not req and res.get("is_error") and "Shell command failed for pattern" in err and "seen" in res["result"],
          "a shell line that fails ends the run", rc, res, err, req)
    rc, res, err, req = turn("/quiet")
    check(rc == 1 and not req and "user-invocable" in err, "a skill only for the model", rc, res, err)
    rc, res, err, req = turn("/theme")
    check(rc == 1 and not req and "/theme needs the fdx window" in res.get("result", "") + err and res.get("is_error"),
          "a command that needs the screen", rc, res, err)
    rc, res, err, req = turn("/hepl me")
    check(rc == 0 and len(req) == 1 and "/hepl me" in said(req[0]) and "no command or skill /hepl" in said(req[0]),
          "an unknown name goes to the model with a note", rc, res, err, req[-1:])
    for text in ("/-- a comment", "/var/log/syslog is full"):
        rc, res, err, req = turn(text)
        check(rc == 0 and text in said(req[0]) and "no command or skill" not in said(req[0]), "no command: " + text, rc, res)

    def local(prompt, want, name, *more):
        rc, res, err, req = turn(prompt, *more)
        return check(rc == 0 and not req and want in res.get("result", "") and res.get("local_command") == name and
                     res["num_turns"] == 0 and res["subtype"] == "success" and not res["is_error"], prompt, rc, res, err, req)

    local("/context", "Context", "context")
    local("/cost", "total cost", "cost")
    local("/usage", "total cost", "cost")
    local("/mcp", "no servers configured", "mcp")
    local("/output-style", "✓ default", "output_style")
    local("/output-style explanatory", "Output style: Explanatory", "output_style")
    kept = w.proj + "/.fdx/settings.local.json"
    check("Explanatory" in open(kept).read(), "the style is kept for the project")
    os.remove(kept)
    local("/compact", "nothing to compact", "compact")
    local("/config --help", "timestamps", "config")
    local("/config timestamps=on theme=dark", "theme = dark", "config")
    have = json.load(open(w.home + "/.config/fdx/settings.json"))
    check(have.get("showTimestamps") is True and have.get("theme") == "dark", "/config saves", have)
    for text, want in (("/config nosuch=1", "no setting 'nosuch'"), ("/config", "Usage: /config"), ("/model", "Usage: /model"),
                       ("/effort loud", "Usage: /effort"), ("/rename \u200b\x07", "That name is empty"),
                       ("/mcp disable a", "takes no argument"), ("/output-style nosuch", "no output style 'nosuch'")):
        rc, res, err, req = turn(text)
        check(rc == 1 and not req and res.get("is_error") and want in err, text, rc, res, err)
    rc, out, err = w.run("-p", "/theme")
    check(rc == 1 and not out and "needs the fdx window" in err, "text: an error is on stderr", rc, out, err)
    rc, out, err = w.run("-p", "/mcp")
    check(rc == 0 and out == "MCP: no servers configured.\n", "text: the result is on stdout", rc, out, err)

    lines = "".join(json.dumps({"type": "user", "message": {"role": "user", "content": t}}) + "\n" for t in
                    ("/model other-1", "hello", "/rename night\u200bshift", "/effort status", "hello again", "/compact"))
    n = len(seen)
    before = open(w.home + "/.config/fdx/settings.json").read()
    rc, out, err = w.run("-p", "--input-format", "stream-json", "--output-format", "stream-json", feed=lines)
    ev = [json.loads(ln) for ln in out.splitlines()]
    res = [e for e in ev if e["type"] == "result"]
    check(rc == 0 and len(res) == 6 and seen[n]["model"] == "other-1" and "Model set to openai/other-1" in res[0]["result"],
          "/model counts for this session", rc, [r["result"] for r in res], err, [q["model"] for q in seen[n:]])
    check(before == open(w.home + "/.config/fdx/settings.json").read(), "and is not saved")
    check(len(res) == 6 and res[2]["result"] == "Session renamed to: night shift", "/rename", res[2:3])
    texts = [e["message"]["content"][0].get("text") for e in ev if e["type"] == "assistant"]
    check(len(res) == 6 and res[0]["result"] in texts and res[5]["result"] in texts, "the text comes as a message too", texts)
    mark = [e for e in ev if e.get("subtype") == "compact_boundary"]
    check(len(mark) == 1 and mark[0]["compact_metadata"]["trigger"] == "manual" and mark[0]["compact_metadata"]["pre_tokens"] > 0,
          "compact_boundary", mark, res[5:])
    init = ev[0]
    check({"compact", "context", "cost", "mcp", "model", "greet", "own", "code-review", "debug"} <= set(init.get("slash_commands", [])) and
          not {"theme", "quiet"} & set(init["slash_commands"]) and
          {"greet", "quiet"} <= set(init.get("skills", [])) and "general-purpose" in init.get("agents", []),
          "init names commands, skills and agents", {k: init.get(k) for k in ("slash_commands", "skills", "agents")})
    rc, out, err = w.run("--resume", "night shift", "-p", "hello")
    check(rc == 0, "the new name finds the conversation", rc, out, err)

    rc, res, err, req = turn("/greet Ada", "--disable-slash-commands")
    check(rc == 0 and "/greet Ada" in said(req[0]) and "no command or skill" not in said(req[0]) and "Greet Ada" not in said(req[0]),
          "--disable-slash-commands", rc, res, err)


TESTS = [arguments, piped, resume, commands, compaction, still_ending, live_session, signals, neighbours, failures, lost_output, mcp]


def main():
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    for t in TESTS:
        if sys.argv[1:] and t.__name__ not in sys.argv[1:]:
            continue
        before, w = len(fails), World(srv.server_address[1])
        try:
            t(w)
        except Exception as e:                       # one broken part does not hide the others
            check(False, "%s: %r" % (t.__name__, e))
        finally:
            w.close()
        print("ok" if len(fails) == before else "FAILED", t.__name__, flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
