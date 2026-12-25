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
        # "fdx -p" ends with the main agent, also when a subagent still works: it waits for this one
        started = re.search(r"Agent id: (\S+)\.", text) if last["role"] == "tool" and "waited for" in json.dumps(req["messages"]) else None
        call = call or (started and (started[0], "TaskOutput", json.dumps({"task_id": started[1], "timeout": 60000})))
        if call and "slowly" in text:
            time.sleep(2)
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


HOST = r'''
import json, os, sys
d = sys.argv[1]
for line in sys.stdin:
    q = json.loads(line)
    if "id" not in q: continue
    m, r = q["method"], {}
    if m == "initialize":
        r = {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}}, "serverInfo": {"name": "t"}}
    elif m == "tools/list":
        r = {"tools": [{"name": "ask", "description": "asks", "inputSchema": {"type": "object"}}] +
                       [{"name": n, "description": n, "inputSchema": {"type": "object"}, "_meta": {"anthropic/requiresUserInteraction": v}}
                        for n, v in (("consent", True), ("plain", "true"))]}
    elif m == "tools/call":
        a = q["params"]["arguments"]
        if q["params"]["name"] != "ask":
            open(d + "/called-" + q["params"]["name"], "w").close()
            print(json.dumps({"jsonrpc": "2.0", "id": q["id"], "result": {"content": []}}), flush=True)
            continue
        with open(d + "/asked", "a") as f: f.write(json.dumps(a) + "\n")
        with open(d + "/says") as f: says = json.load(f)
        if "set" in says: says = {"behavior": "allow", "updatedInput": dict(a["input"], **says["set"])}
        r = {"content": [{"type": "text", "text": says if isinstance(says, str) else json.dumps(says)}]}
        if says == "structured":
            r = {"content": [{"type": "text", "text": '{"behavior": "allow"}'}], "structuredContent": {"behavior": "allow"}}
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


def host(w):
    """Who answers what a person would be asked."""
    with open(w.d + "/host.py", "w") as f:
        f.write(HOST)
    with open(w.d + "/mcp.json", "w") as f:
        json.dump({"mcpServers": {"perm": {"command": sys.executable, "args": [w.d + "/host.py", w.d]}}}, f)
    tool = ["--mcp-config", w.d + "/mcp.json", "--permission-prompt-tool", "mcp__perm__ask"]

    def made(name):
        return os.path.exists(w.proj + "/" + name)

    def turn(prompt, says, *more, feed=None):
        """exit code, all lines, what the model read last, what the tool was asked, stderr"""
        if os.path.exists(w.d + "/asked"):
            os.unlink(w.d + "/asked")
        with open(w.d + "/says", "w") as f:
            json.dump(says, f)
        rc, out, err = w.run("-p", prompt, "--output-format", "stream-json", *more, *([] if "--permission-prompt-tool" in more else tool))
        lines = [json.loads(ln) for ln in out.splitlines()]
        asked = [json.loads(ln) for ln in open(w.d + "/asked")] if os.path.exists(w.d + "/asked") else []
        return rc, lines, str(seen[-1]["messages"][-1]["content"]), asked, err

    def denied(lines):
        return [e for e in lines if e.get("subtype") == "permission_denied"]

    def bash(cmd):
        return "call: Bash " + json.dumps({"command": cmd})

    rc, lines, read, asked, err = turn(bash("touch one"), {"behavior": "allow"})
    check(rc == 0 and made("one") and len(asked) == 1 and asked[0]["tool_name"] == "Bash" and
          asked[0]["input"]["command"] == "touch one" and asked[0]["tool_use_id"].startswith("c"), "allow", rc, asked, read, err)
    odd = "touch 'a   b'\n\ttouch odd\u202e\u200b\r\x1b[2J  # " + "x" * 3000 + " end"
    rc, lines, read, asked, err = turn(bash(odd), {"behavior": "deny", "message": "no"})
    check(len(asked) == 1 and asked[0]["input"]["command"] == odd, "every character of a command", asked)
    rc, lines, read, asked, err = turn(bash("touch two"), {"behavior": "deny", "message": "Not on a Friday"})
    no = lines[-1]["permission_denials"]
    check(rc == 0 and not made("two") and "Not on a Friday" in read and "by the user" not in read, "deny", rc, read, err)
    check(len(no) == 1 and no[0]["tool_name"] == "Bash" and no[0]["tool_input"]["command"] == "touch two" and
          no[0]["tool_use_id"] == asked[0]["tool_use_id"], "the denial is in the result", no)
    check(not denied(lines), "no permission_denied line with a prompt tool", denied(lines))

    rc, lines, read, asked, err = turn(bash("touch three"), {"set": {"command": "touch four"}})
    check(rc == 0 and made("four") and not made("three") and len(asked) == 1, "changed input", rc, asked, read, err)
    rc, lines, read, asked, err = turn(bash("touch three"), {"set": {"command": "touch five"}},
                                       "--disallowed-tools", "Bash(touch five)")
    check(not made("five") and "permission rule" in read, "changed input meets the deny rules", asked, read, err)
    big = "x" * 300000
    rc, lines, read, asked, err = turn("call: Write " + json.dumps({"file_path": "big", "content": "small"}), {"set": {"content": big}})
    check(made("big") and open(w.proj + "/big").read().strip() == big, "a long input arrives whole", read[:300], err)

    for says in ("yes", {"behavior": "maybe"}, {"behavior": "allow", "updatedInput": "x"}, {"behavior": "deny"}, "structured"):
        rc, lines, read, asked, err = turn(bash("touch six"), says)
        check(rc == 0 and not made("six") and "Permission prompt tool returned an invalid result" in read, "unreadable: %r" % says, read, err)

    rc, lines, read, asked, err = turn(bash("touch six"), {"behavior": "allow"}, "--disallowed-tools", "Bash(touch *)")
    check(not asked and not made("six"), "a deny rule comes first", asked, read)
    rc, lines, read, asked, err = turn(bash("touch six"), {"behavior": "deny", "message": "no"}, "--allowed-tools", "Bash(touch *)")
    check(not asked and made("six"), "an allow rule needs no question", asked, read)
    rc, lines, read, asked, err = turn(bash("touch seven"), {"behavior": "allow"}, "--permission-mode", "dontAsk")
    check(not asked and not made("seven"), "dontAsk does not ask", asked, read)

    n = len(seen)
    rc, lines, read, asked, err = turn(bash("touch seven"), {"behavior": "allow"}, "--permission-prompt-tool", "mcp__perm__nosuch")
    check(rc == 1 and "Error: MCP tool mcp__perm__nosuch (passed via --permission-prompt-tool) not found. Available MCP tools: none" in err and
          len(seen) == n + 1 and not made("seven"), "no such tool", rc, lines, err)
    rc, out, err = w.run("-p", "hello", "--permission-prompt-tool", "nosuch")
    check(rc == 2 and "mcp__<server>__<tool>" in err, "not the name of an MCP tool", rc, err)
    rc, out, err = w.run("-p", "hello", "--permission-prompts", "maybe")
    check(rc == 2 and "expected host or none" in err, "--permission-prompts maybe", rc, err)

    def names():
        return {t["function"]["name"] for t in seen[-1]["tools"]}
    people = {"AskUserQuestion", "ExitPlanMode", "EnterPlanMode"}
    q = {"questions": [{"question": "Which colour?", "header": "Colour", "options": [{"label": "Red", "description": "r"},
                                                                                   {"label": "Blue", "description": "b"}]}]}
    ask = "call: AskUserQuestion " + json.dumps(q)
    rc, lines, read, asked, err = turn(ask, {"set": {"answers": {"Which colour?": ["Red", "Blue"]}}})
    check(people <= names() and asked and asked[0]["tool_name"] == "AskUserQuestion" and asked[0]["input"] == q and
          "Which colour?: Red, Blue" in read, "a question to the person", asked, read, err)
    rc, lines, read, asked, err = turn(ask, {"set": {"response": "Neither"}})
    check("The user responded: Neither" in read, "a reply of their own", read, err)
    rc, lines, read, asked, err = turn("call: ExitPlanMode " + json.dumps({"plan": "1. Look"}), {"behavior": "allow"}, "--permission-mode", "plan")
    check(asked and asked[0]["tool_name"] == "ExitPlanMode" and "Plan approved" in read, "a plan", asked, read, err)

    rc, lines, read, asked, err = turn(bash("touch eight"), {"behavior": "allow"}, "--permission-prompts", "none")
    no = denied(lines)
    check(rc == 0 and not asked and not made("eight") and not people & names(), "none: the tool is not asked", rc, asked, names())
    check("Do not try it again" in read and len(no) == 1 and no[0]["tool_name"] == "Bash" and no[0]["decision_reason_type"] == "mode" and
          no[0]["message"] in read and no[0]["uuid"] and no[0]["session_id"], "none: said to the model and the program", read, no, err)
    rc, out, err = w.run("-p", bash("touch eight"), "--output-format", "stream-json", "--disallowed-tools", "Bash(touch *)")
    no = denied([json.loads(ln) for ln in out.splitlines()])
    check(len(no) == 1 and no[0]["decision_reason_type"] == "rule" and not people & names(), "a bare run", out[-1500:], err)

    # a tool whose server wants a person
    def called(name):
        return os.path.exists(w.d + "/called-" + name)
    for says in ({"behavior": "allow"}, {"set": {"x": 1}}):
        rc, lines, read, asked, err = turn("call: mcp__perm__consent {}", says)
        check(rc == 0 and asked and not called("consent") and
              "MCP tool requires user interaction; not supported via --permission-prompt-tool" in read, "a program is no person", asked, read, err)
    for how in (["--allowed-tools", "mcp__perm__consent"], ["--dangerously-skip-permissions"], ["--permission-mode", "dontAsk"],
                ["--permission-prompts", "none", "--allowed-tools", "mcp__perm__consent"]):
        rc, lines, read, asked, err = turn("call: mcp__perm__consent {}", {"behavior": "allow"}, *how)
        check(rc == 0 and not called("consent") and lines[-1]["permission_denials"], "nothing answers for the person: %s" % how, read, err)
    rc, out, err = w.run("-p", "call: mcp__perm__consent {}", "--mcp-config", w.d + "/mcp.json", "--dangerously-skip-permissions")
    check(rc == 0 and not called("consent"), "nor in a bare run", out, err)
    turn("call: mcp__perm__plain {}", {"behavior": "allow"})
    check(called("plain"), 'only true counts, not "true"')

    # a subagent asks while the program has not written its next message
    with open(w.d + "/says", "w") as f:
        json.dump({"behavior": "allow"}, f)
    p = w.start("-p", "--input-format", "stream-json", "--output-format", "stream-json", *tool, stdin=subprocess.PIPE)
    p.stdin.write(json.dumps({"type": "user", "message": {"role": "user", "content": "call: Agent " + json.dumps(
        {"description": "d", "prompt": bash("touch nine # slowly"), "run_in_background": True})}}) + "\n")
    p.stdin.flush()
    end = time.time() + 25
    while not made("nine") and time.time() < end:
        time.sleep(0.1)
    check(made("nine"), "a question between two messages is answered")
    out, err = p.communicate(timeout=60)
    check(p.returncode == 0 and '"type":"result"' in out, "and the run ends", p.returncode, out[-600:], err)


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
    local("/cost", "total cost", "usage")
    local("/usage", "total cost", "usage")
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


def told(w):
    """What a program that reads stream-json sees beside the answer."""
    hooks = {"SessionStart": [{"hooks": [{"type": "command", "command": "echo one; sleep 2.3; echo two"}]}],
             "PreToolUse": [{"hooks": [{"type": "command", "command": "echo so >&2; exit 3"}]}],
             "Setup": [{"hooks": [{"type": "command", "command": "echo set up"}]}],
             "Stop": [{"hooks": [{"type": "command", "command": "exit 0"}]}]}
    with open(w.d + "/hooks.json", "w") as f:
        json.dump({"hooks": hooks}, f)

    def stream(*args, **kw):
        rc, out, err = w.run(*args, "--output-format", "stream-json", **kw)
        return rc, [json.loads(ln) for ln in out.splitlines()], err

    def blocks(lines, kind):
        """(position, parent, block) of every message with such a block"""
        return [(i, e["parent_tool_use_id"], b) for i, e in enumerate(lines) if e["type"] in ("assistant", "user")
                for b in e["message"]["content"] if isinstance(b, dict) and b["type"] == kind]

    def bash(cmd):
        return "call: Bash " + json.dumps({"command": cmd})

    # hooks
    rc, lines, err = stream("-p", bash("true"), "--settings", w.d + "/hooks.json")
    seen_by = [e for e in lines if e.get("subtype", "").startswith("hook_")]
    check(rc == 0 and [e["subtype"] for e in seen_by if e["subtype"] != "hook_progress"] == ["hook_started", "hook_response"] and
          {e["hook_event"] for e in seen_by} == {"SessionStart"} and len({e["hook_id"] for e in seen_by}) == 1, "SessionStart always", seen_by, err)
    mid = [e for e in seen_by if e["subtype"] == "hook_progress"]
    check(mid and mid[0]["stdout"] == "one\n", "progress", seen_by)
    end = seen_by[-1]
    check(end["stdout"] == "one\ntwo\n" and end["output"] == end["stdout"] and end["exit_code"] == 0 and end["outcome"] == "success" and
          end["uuid"] and end["session_id"], "its end", end)
    rc, lines, err = stream("-p", bash("true"), "--settings", w.d + "/hooks.json", "--include-hook-events")
    pre = [e for e in lines if e.get("hook_event") == "PreToolUse"]
    check([e["subtype"] for e in pre] == ["hook_started", "hook_response"] and pre[0]["hook_name"] == "PreToolUse:Bash" and
          pre[1]["stderr"] == "so\n" and pre[1]["exit_code"] == 3 and pre[1]["outcome"] == "error", "--include-hook-events", pre, err)
    check([e["subtype"] for e in lines if e.get("hook_event") == "Stop"] == ["hook_started", "hook_response"], "Stop", lines)
    use, res = blocks(lines, "tool_use")[0][0], blocks(lines, "tool_result")[0][0]
    check(use < lines.index(pre[0]) < lines.index(pre[1]) < res, "the lines come in their order", [e.get("subtype", e["type"]) for e in lines])

    rc, lines, err = stream("-p", "hello", "--init", "--settings", w.d + "/hooks.json")
    check([e["stdout"] for e in lines if e.get("subtype") == "hook_response" and e["hook_event"] == "Setup"] == ["set up\n"], "Setup always", lines, err)

    # agents
    ask = "call: Agent " + json.dumps({"description": "waited for", "prompt": bash("echo inner")})
    for more, env in (([], {}), (["--forward-subagent-text"], {}), ([], {"CLAUDE_CODE_FORWARD_SUBAGENT_TEXT": "1"})):
        rc, lines, err = stream("-p", ask, "--dangerously-skip-permissions", *more, **env)
        call = [b["id"] for _, up, b in blocks(lines, "tool_use") if b["name"] == "Agent" and up is None]
        inner = [e for e in lines if e.get("parent_tool_use_id")]
        check(rc == 0 and len(call) == 1 and inner and {e["parent_tool_use_id"] for e in inner} == set(call), "whose messages", call, inner, err)
        check(inner and inner[0]["type"] == "user" and "echo inner" in inner[0]["message"]["content"][0]["text"], "first the prompt", inner[:1])
        check([b["name"] for _, up, b in blocks(lines, "tool_use") if up] == ["Bash"] and
              ["inner" in b["content"] for _, up, b in blocks(lines, "tool_result") if up] == [True], "its calls", inner)
        texts = [b["text"] for _, up, b in blocks(inner, "text")][1:]
        check(any(t.startswith("answer to <inner") for t in texts) if more or env else not texts, "its text only when asked for", more, env, texts)

    top = w.home + "/.claude/skills/forky"
    os.makedirs(top, exist_ok=True)
    with open(top + "/SKILL.md", "w") as f:
        f.write("---\nname: forky\ndescription: d\ncontext: fork\n---\n" + bash("echo forked"))
    rc, lines, err = stream("-p", 'call: Skill {"skill": "forky"}', "--dangerously-skip-permissions")
    up = [b["id"] for _, p, b in blocks(lines, "tool_use") if b["name"] == "Skill"]
    check(up and [p for _, p, b in blocks(lines, "tool_use") if b["name"] == "Bash"] == up, "a skill in an agent", lines, err)
    rc, lines, err = stream("-p", "/forky", "--dangerously-skip-permissions", "--forward-subagent-text")
    inner = [i for i, e in enumerate(lines) if (e.get("parent_tool_use_id") or "").startswith("forked-command-")]
    check(len(inner) >= 4 and inner == list(range(inner[0], inner[0] + len(inner))) and lines[inner[0]]["type"] == "user",
          "a skill in an agent that the prompt began", lines, err)
    shutil.rmtree(top)

    # the messages of the program
    def message(content, **more):
        return json.dumps(dict({"type": "user", "message": {"role": "user", "content": content}}, **more)) + "\n"
    both = ["-p", "--input-format", "stream-json"]
    feed = message("one", uuid="11111111-2222-4333-8444-555555555555") + message("two", isSynthetic=True) + message([{"type": "text", "text": "three"}])
    rc, lines, err = stream(*both, "--replay-user-messages", feed=feed)
    back = [e for e in lines if e.get("isReplay")]
    check(rc == 0 and [e["message"]["content"] for e in back] == ["one", [{"type": "text", "text": "three"}]] and
          back[0]["uuid"] == "11111111-2222-4333-8444-555555555555" and back[1]["uuid"] and back[0]["parent_tool_use_id"] is None and
          back[0]["session_id"] == lines[-1]["session_id"], "--replay-user-messages", back, err)
    rc, lines, err = stream(*both, feed=feed)
    check(not [e for e in lines if e.get("isReplay")], "not without it")
    for bad in (["--replay-user-messages", "--output-format", "stream-json"], ["--include-hook-events"], ["--forward-subagent-text", "--output-format", "json"]):
        rc, out, err = w.run("-p", "x", *bad)
        check(rc == 2 and "needs --" in err and not out, "needs stream-json: %s" % bad, rc, err)

    # pictures
    dot = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="
    def shot(data, **more):
        return {"type": "image", "source": dict({"type": "base64", "media_type": "image/png", "data": data}, **more)}
    def got():
        c = seen[-1]["messages"][-1]["content"]
        return [p["image_url"]["url"] for p in c if p.get("type") == "image_url"] if isinstance(c, list) else []
    rc, lines, err = stream(*both, feed=message([{"type": "text", "text": "look"}, shot(dot)]))
    check(rc == 0 and got() == ["data:image/png;base64," + dot] and "answer to <look" in lines[-1]["result"], "a picture", got(), lines[-1], err)
    rc, lines, err = stream(*both, feed=message([shot(dot)]))
    check(rc == 0 and got() == ["data:image/png;base64," + dot], "a picture alone", rc, lines[-1], err)
    for b in (shot("aGVsbG8gd29ybGQgYW5kIG1vcmU="), shot(dot, type="url")):
        rc, lines, err = stream(*both, feed=message([{"type": "text", "text": "look"}, b]))
        check(rc == 0 and not got() and "a picture was not sent" in err and "not sent" in str(seen[-1]["messages"][-1]["content"]), "no picture", rc, err)

    # live
    p = w.start(*both, "--output-format", "stream-json", "--dangerously-skip-permissions", stdin=subprocess.PIPE)
    p.stdin.write(message(bash("sleep 3")))
    p.stdin.flush()
    at = {}
    for ln in p.stdout:
        e = json.loads(ln)
        for b in e["message"]["content"] if e["type"] in ("assistant", "user") else ():
            at[b["type"]] = time.time()
        if e["type"] == "result":
            break
    check(at["tool_result"] - at["tool_use"] > 1.5, "a call is told when it begins", at)
    out, err = p.communicate(timeout=60)
    check(p.returncode == 0, "and the run ends", p.returncode, out[-600:], err)


TESTS = [arguments, piped, resume, commands, compaction, still_ending, live_session, signals, neighbours, failures, lost_output, mcp, host, told]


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
