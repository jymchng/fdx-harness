#!/usr/bin/env python3
"""Tool search from outside: a server with 300 tools, `fdx -p` and a stand-in
model on 127.0.0.1. No network, no key.

  python3 tests/test_tool_search.py [name...]      FDX=path of another fdx
"""
import base64, http.server, json, os, re, shutil, subprocess, sys, tempfile, threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FDX = os.path.abspath(os.environ.get("FDX", os.path.join(ROOT, "fdx")))
fails, seen = [], []

SERVER = r'''
import json, sys, time
opts = json.loads(sys.argv[1])
time.sleep(opts.get("sleep", 0))
if opts.get("dead"): sys.exit(3)
for line in sys.stdin:
    q = json.loads(line)
    if "id" not in q: continue
    m, r = q["method"], {}
    if m == "initialize":
        r = {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}}, "serverInfo": {"name": "t"},
             "instructions": opts.get("say", "")}
    elif m == "tools/list":
        r = {"tools": [{"name": "tool_%d" % i, "description": "Does thing number %d. " % i + "word " * opts.get("words", 30),
                        "_meta": {"anthropic/alwaysLoad": True} if i in opts.get("always", []) else {},
                        "inputSchema": {"type": "object", "properties": {"what": {"type": "string", "description":
                                        "What the thing is to be done with"}}}} for i in range(opts["n"])]}
    elif m == "tools/call":
        r = {"content": [{"type": "text", "text": "did %s" % q["params"]["name"]}]}
        what = q["params"].get("arguments", {}).get("what", "")
        if what == "fail": r["isError"] = True
        if what.startswith("sleep "): time.sleep(float(what[6:]))
        if what == "beat":
            for i in range(6):
                print(json.dumps({"jsonrpc": "2.0", "method": "notifications/progress",
                                  "params": {"progressToken": q["params"]["_meta"]["progressToken"], "progress": i}}), flush=True)
                time.sleep(0.5)
        if what in ("form", "link"):
            ask = {"message": "Which one?", "requestedSchema": {"type": "object", "required": ["name"], "properties": {
                "name": {"type": "string", "title": "Your name"}, "big": {"type": "boolean"},
                "size": {"type": "integer", "minimum": 2}, "color": {"type": "string", "enum": ["red", "green"]}}}}
            if what == "link": ask = {"message": "Sign in", "mode": "url", "url": "https://example.test/in?a=1", "elicitationId": "e1"}
            print(json.dumps({"jsonrpc": "2.0", "id": "q1", "method": "elicitation/create", "params": ask}), flush=True)
            r["content"] = [{"type": "text", "text": "GOT " + json.dumps(json.loads(sys.stdin.readline())["result"], sort_keys=True)}]
        if what.startswith("picture "):
            r["content"] += [{"type": "image", "mimeType": "image/png", "data": what[8:]}] * 2
    print(json.dumps({"jsonrpc": "2.0", "id": q["id"], "result": r}), flush=True)
'''


class Model(http.server.BaseHTTPRequestHandler):
    """A prompt "do: [[tool, input], ...]" is a list of calls, one a step."""
    def log_message(self, *a): pass

    def do_GET(self):
        self.reply("application/json", b'{"data":[]}')

    def reply(self, kind, body):
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        req = json.loads(raw)
        req["size"] = len(raw)
        seen.append(req)
        steps, done, text = [], 0, "all done"
        for m in req["messages"]:
            c = m.get("content") or ""
            c = c if isinstance(c, str) else json.dumps(c)
            found = re.search(r"do: (\[\[.*\]\])", c) if m["role"] == "user" else None
            if found: steps, done = json.loads(found[1]), 0
            elif m["role"] == "tool": done += 1
        d, end = {"role": "assistant", "content": text}, "stop"
        if done < len(steps) and req.get("tools"):
            end = "tool_calls"
            calls = [steps[done]]
            while done + len(calls) < len(steps) and steps[done + len(calls)][0][0] == "+":     # in the same reply
                calls.append(steps[done + len(calls)])
            d = {"role": "assistant", "tool_calls": [{"index": i, "id": "c%d_%d" % (len(req["messages"]), i), "type": "function",
                 "function": {"name": n.lstrip("+"), "arguments": json.dumps(a)}} for i, (n, a) in enumerate(calls)]}
        out = b""
        for delta, fin in ((d, None), ({}, end)):
            out += b"data: " + json.dumps({"id": "x", "object": "chat.completion.chunk", "model": req["model"],
                "choices": [{"index": 0, "delta": delta, "finish_reason": fin}],
                "usage": {"prompt_tokens": 10, "completion_tokens": 2}}).encode() + b"\n\n"
        self.reply("text/event-stream", out + b"data: [DONE]\n\n")


def check(ok, what, *more):
    if not ok:
        fails.append(what)
        print("FAIL", what, *[repr(m)[:900] for m in more], flush=True)
    return ok


class World:
    def __init__(self):
        self.d = tempfile.mkdtemp(prefix="fdx_search_", dir="/tmp")
        for n in ("home", "rt", "proj"):
            os.mkdir(os.path.join(self.d, n), 0o700)
        with open(self.d + "/server.py", "w") as f:
            f.write(SERVER)
        self.http = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model)
        self.http.daemon_threads = True
        threading.Thread(target=self.http.serve_forever, daemon=True).start()

    def servers(self, **servers):
        """name=(options of the server, fields of its entry)"""
        path = self.d + "/mcp.json"
        with open(path, "w") as f:
            json.dump({"mcpServers": {n: dict({"command": sys.executable, "args": [self.d + "/server.py", json.dumps(o)]}, **e)
                                      for n, (o, e) in servers.items()}}, f)
        return ("--mcp-config", path)

    def run(self, steps, *args, config="/dev/null", **env):
        del seen[:]
        keep = {k: v for k, v in os.environ.items() if k in ("PATH", "TMPDIR", "LANG", "ASAN_OPTIONS")}
        return subprocess.run([FDX, "-p", "do: " + json.dumps(steps) if isinstance(steps, list) else steps,
                               "--allowed-tools", "mcp__big,mcp__small,mcp__slow", *args],
                              env=dict(keep, HOME=self.d + "/home", FDX_RUNTIME_DIR=self.d + "/rt", FDX_CONFIG=config,
                                       FDX_SESSION_BIN=FDX + "-session", FDX_PROVIDER="openai", FDX_MODEL="stand-in",
                                       OPENAI_API_KEY="none", FDX_BASE_URL="http://127.0.0.1:%d/v1" % self.http.server_port,
                                       **env),
                              cwd=self.d + "/proj", stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=90)

    def close(self):
        self.http.shutdown()
        self.http.server_close()
        shutil.rmtree(self.d, ignore_errors=True)


def names(req): return [t["function"]["name"] for t in req.get("tools", [])]


def told(req): return json.dumps(req["messages"])


BIG = ({"n": 300, "say": "Things are done here."}, {})


def load_and_call(w):
    """300 tools: names only, one is loaded, called, and stays after --continue"""
    conf = w.servers(big=BIG)
    r = w.run([["mcp__big__tool_207", {"what": "x"}], ["ToolSearch", {"query": "select:mcp__big__tool_207"}],
               ["mcp__big__tool_207", {"what": "x"}]], *conf)
    check(r.returncode == 0 and len(seen) == 4, "four requests", len(seen), r.stdout, r.stderr)
    first, last = seen[0], seen[-1]
    check("ToolSearch" in names(first) and not [n for n in names(first) if n.startswith("mcp__")], "names only", names(first))
    check("mcp__big__tool_299" in told(first) and "Things are done here." in told(first), "the names and the instructions")
    check("Does thing number 299" not in json.dumps(first), "no descriptions")
    check("is not loaded" in told(seen[1]) and "did tool_207" not in told(seen[2]), "a call before it is loaded")
    check(names(last)[-1] == "mcp__big__tool_207" and "did tool_207" in told(last), "loaded and called", names(last))
    check(names(last)[:-1] == names(first), "what is loaded goes to the end", names(last))
    r = w.run("and now", "--continue", *conf)
    check("mcp__big__tool_207" in names(seen[0]), "still loaded with --continue", names(seen[0]), r.stderr)
    print("     request with 300 tools: %d bytes" % first["size"], flush=True)


def compaction(w):
    with open(w.d + "/small.ini", "w") as f:
        f.write("[agent]\ncontext_window = 24000\nautocompact = 70\n")
    conf = w.servers(big=({"n": 40}, {}))
    w.run([["ToolSearch", {"query": "select:mcp__big__tool_7"}]], *conf, config=w.d + "/small.ini")
    w.run("remember " + "and this " * 4000, "--continue", *conf, config=w.d + "/small.ini")
    r = w.run("more " + "and that " * 4000, "--continue", *conf, config=w.d + "/small.ini")
    last = seen[-1]
    check(len(seen) > 1 and "remember and this" not in told(last), "it was compacted", len(seen), r.stderr)
    check("mcp__big__tool_7" in names(last), "still loaded after a compaction", names(last))
    check("mcp__big__tool_39" in told(last), "the names are told again")


def words(w):
    conf = w.servers(big=BIG)
    w.run([["ToolSearch", {"query": "number 123", "max_results": 1}], ["ToolSearch", {"query": "tool_1", "max_results": 50}],
           ["ToolSearch", {"query": "tool_2", "max_results": 50}], ["ToolSearch", {"query": "tool_3 tool_9", "max_results": 50}]], *conf)
    check(names(seen[1])[-1] == "mcp__big__tool_123", "the one that fits best", names(seen[1])[-3:])
    n = names(seen[-1])
    check(len(n) <= 128 and "mcp__big__tool_3" in n, "never more than the 128 of this dialect", len(n))
    check("mcp__big__tool_123" not in n, "the one loaded first makes room")


def upfront(w):
    """alwaysLoad, for a tool and for a server"""
    small = {"n": 3, "always": [1]}
    for entry, want in (({}, [1]), ({"alwaysLoad": True}, [0, 1, 2]), ({"alwaysLoad": False}, [])):
        w.run("hello", *w.servers(small=(small, entry), big=BIG))
        got = [n for n in names(seen[0]) if n.startswith("mcp__")]
        check(got == ["mcp__small__tool_%d" % i for i in want], "alwaysLoad %s" % entry, got)


def switched_off(w):
    conf = w.servers(small=({"n": 3, "words": 5000}, {}))
    for env, args in (({"ENABLE_TOOL_SEARCH": "false"}, ()), ({}, ("--disallowed-tools", "ToolSearch")),
                      ({"ENABLE_TOOL_SEARCH": "auto:100"}, ())):
        w.run("hello", *args, *conf, **env)
        n = names(seen[0])
        check("ToolSearch" not in n and "mcp__small__tool_2" in n, "off: %s %s" % (env, args), n)
    text = seen[0]["tools"][-1]["function"]["description"]
    check(len(text) == 4096, "a description from the start is cut", len(text))
    w.run([["ToolSearch", {"query": "select:mcp__small__tool_2"}]], *conf)
    text = seen[-1]["tools"][-1]["function"]["description"]
    check(len(text) == 16384, "a loaded one has more", len(text))


def too_many(w):
    """without tool search this dialect takes 128: the person hears of the rest"""
    r = w.run("hello", *w.servers(big=BIG), "--output-format", "stream-json", "--verbose", ENABLE_TOOL_SEARCH="false")
    check(len(names(seen[0])) == 128, "128 tools", len(names(seen[0])))
    print("     request with 128 of them declared: %d bytes" % seen[0]["size"], flush=True)
    check("MCP tools are left out" in r.stdout + r.stderr, "a word to the person", r.stdout[-900:], r.stderr)


def failed(w):
    w.run([["ToolSearch", {"query": "zebra"}]], *w.servers(small=({"n": 2}, {}), slow=({"n": 1, "dead": 1}, {})))
    check("No tool matches." in told(seen[-1]) and "server slow is not available" in told(seen[-1]), "a server that failed",
          told(seen[-1])[-600:])


PNG = b"\x89PNG\r\n\x1a\n" + bytes(range(200))


def pictures(w):
    """a picture reaches the model, and its bytes are in a private file"""
    conf = w.servers(small=({"n": 2}, {"alwaysLoad": True}))
    call = [["mcp__small__tool_0", {"what": "picture " + base64.b64encode(PNG).decode()}]]
    for args in ((), ("--no-session-persistence",)):
        w.run(call, *conf, *args)
        text = told(seen[-1])
        check(text.count("data:image/png;base64," + base64.b64encode(PNG).decode()) == 2, "both pictures %s" % (args,), text[-900:])
        paths = re.findall(r"saved as (/[^ \]]+)", text)
        if args:
            check(not paths, "no file when nothing is to be kept", paths)
            continue
        check(len(set(paths)) == 2, "two files", text[-900:])
        for p in paths:
            with open(p, "rb") as f:
                check(f.read() == PNG and os.stat(p).st_mode & 0o777 == 0o600, "the bytes, for me only", p)


def stored(w):
    """all bytes under the home folder: the rows of the conversation are there"""
    out = b""
    for at, _, files in os.walk(w.d + "/home"):
        for f in files:
            with open(os.path.join(at, f), "rb") as g:
                out += g.read()
    return out.decode("utf-8", "replace")


def rows(w):
    """the row of a call names server and tool; calls in a row are counted"""
    conf = w.servers(small=({"n": 3}, {"alwaysLoad": True}), slow=({"n": 1}, {"alwaysLoad": True}))
    w.run([["mcp__small__tool_0", {"what": "a"}], ["+mcp__small__tool_1", {"what": "bee"}], ["+mcp__small__tool_2", {"what": "c"}],
           ["+mcp__slow__tool_0", {"what": "d"}]], *conf)
    kept = stored(w)
    check("Called small 3 times" in kept and "Called slow · tool_0" in kept, "the rows", re.findall(r"Called [ -~·]{0,60}", kept))
    check('args: mcp__small__tool_1 {"what":"bee"}' in kept.replace('": "', '":"').replace('\\"', '"'), "each call with its input")
    w.run([["mcp__small__tool_0", {"what": "a"}], ["+mcp__small__tool_1", {"what": "fail"}]], *conf)
    check("Called small 2 times · 1 failed" in stored(w), "one failed", re.findall(r"Called [ -~·]{0,60}", stored(w)))


def init(w):
    """/init asks the model for the file, or to improve the one that is there"""
    w.run("/init look at the tests")
    check("write a CLAUDE.md in its top folder" in told(seen[0]) and "The person adds: look at the tests" in told(seen[0]),
          "a new file", told(seen[0])[-900:])
    os.mkdir(w.d + "/proj/.cursor")
    os.mkdir(w.d + "/proj/.cursor/rules")
    for name in ("AGENTS.md", "CLAUDE.md"):
        with open(w.d + "/proj/" + name, "w") as f: f.write("mine")
        w.run("/init")
        check("improve its " + name in told(seen[0]) and ".cursor/rules." in told(seen[0]), "improves " + name, told(seen[0])[-900:])
    w.run("/init", "--disable-slash-commands")
    check("improve its" not in told(seen[0]), "only text without commands")


def questions(w):
    """a server asks: cancelled with -p, unless a hook answers"""
    conf = w.servers(small=({"n": 1}, {"alwaysLoad": True}))
    ask = [["mcp__small__tool_0", {"what": "form"}]]
    w.run(ask, *conf)
    check('GOT {\\"action\\": \\"cancel\\"}' in told(seen[-1]), "cancelled", told(seen[-1])[-600:])
    os.mkdir(w.d + "/home/.claude")
    log = w.d + "/asked.json"

    def hook(text, end=0):
        with open(w.d + "/hook.sh", "w") as f:
            f.write("cat > %s\ncat <<'EOF'\n%s\nEOF\nexit %d\n" % (log, text, end))
        with open(w.d + "/home/.claude/settings.json", "w") as f:
            json.dump({"hooks": {"Elicitation": [{"matcher": "small", "hooks": [{"type": "command", "command": "sh " + w.d + "/hook.sh"}]}]}}, f)
        w.run(ask, *conf)
        return told(seen[-1])
    text = hook('{"hookSpecificOutput": {"hookEventName": "Elicitation", "action": "accept", "content": {"name": "Ann"}}}')
    check('\\"action\\": \\"accept\\", \\"content\\": {\\"name\\": \\"Ann\\"}' in text, "a hook answers", text[-600:])
    with open(log) as f: got = json.load(f)
    check(got["mcp_server_name"] == "small" and got["message"] == "Which one?" and got["mode"] == "form" and
          "name" in got["requested_schema"]["properties"], "what the hook gets", got)
    check("decline" in hook("", 2), "exit 2 declines", told(seen[-1])[-600:])


def idle(w):
    """a call without a word of the server ends; one with progress goes on"""
    conf = w.servers(small=({"n": 1}, {"alwaysLoad": True}))
    w.run([["mcp__small__tool_0", {"what": "sleep 4"}]], *conf, CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT="1200")
    check("no answer and no progress for 1 s" in told(seen[-1]), "too quiet", told(seen[-1])[-600:])
    w.run([["mcp__small__tool_0", {"what": "beat"}]], *conf, CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT="1200")
    check("did tool_0" in told(seen[-1]), "progress counts", told(seen[-1])[-600:])
    conf = w.servers(small=({"n": 1}, {"alwaysLoad": True, "timeout": 1000}))
    w.run([["mcp__small__tool_0", {"what": "sleep 3"}]], *conf)
    check("longer than its time limit" in told(seen[-1]), "the limit of the server", told(seen[-1])[-600:])


TESTS = [questions, idle, init, pictures, rows, load_and_call, compaction, words, upfront, switched_off, too_many, failed]

if __name__ == "__main__":
    for t in TESTS:
        if sys.argv[1:] and t.__name__ not in sys.argv[1:]: continue
        before = len(fails)
        w = World()
        try: t(w)
        finally: w.close()
        print("ok  " if len(fails) == before else "BAD ", t.__name__, flush=True)
    print("test_tool_search.py: %s" % ("%d FAILURES" % len(fails) if fails else "OK"))
    sys.exit(1 if fails else 0)
