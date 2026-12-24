#!/usr/bin/env python3
"""A resumed conversation keeps its compaction. The real binaries against a
stand-in model on 127.0.0.1 in both dialects: no network, no key.

  python3 tests/test_resume_compacted.py [name...]      FDX=path of another fdx
"""
import http.server, json, os, pty, re, select, shutil, signal, socket, struct, subprocess, sys, tempfile, threading, time, traceback

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FDX = os.path.abspath(os.environ.get("FDX", os.path.join(ROOT, "fdx")))
seen, fails = [], []


class Model(http.server.BaseHTTPRequestHandler):
    """Says "ok", and "SUMMARY-n" to the n-th request for a summary."""
    summaries = 0

    def log_message(self, *a): pass

    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        text = "ok"
        calls = None
        if "TODO-PLEASE" in json.dumps(req["messages"][-1]):
            calls = {"todos": [{"content": "paint the door", "status": "in_progress", "activeForm": "Painting"}]}
        if "[fdx compact]" in json.dumps(req["messages"][-1]):
            Model.summaries += 1
            text = "SUMMARY-%d" % Model.summaries
        seen.append(req)
        if self.path.endswith("/messages"):
            block = [("content_block_start", {"index": 0, "content_block": {"type": "text", "text": ""}}),
                     ("content_block_delta", {"index": 0, "delta": {"type": "text_delta", "text": text}})]
            if calls:
                block = [("content_block_start", {"index": 0, "content_block": {
                             "type": "tool_use", "id": "t1", "name": "TodoWrite", "input": {}}}),
                         ("content_block_delta", {"index": 0, "delta": {"type": "input_json_delta",
                                                                        "partial_json": json.dumps(calls)}})]
            ev = [("message_start", {"message": {"id": "m", "type": "message", "role": "assistant", "content": [],
                                                 "model": "m", "usage": {"input_tokens": 1, "output_tokens": 1}}}),
                  *block, ("content_block_stop", {"index": 0}),
                  ("message_delta", {"delta": {"stop_reason": "tool_use" if calls else "end_turn"}, "usage": {"output_tokens": 1}}),
                  ("message_stop", {})]
            out = "".join("event: %s\ndata: %s\n\n" % (n, json.dumps(dict(d, type=n))) for n, d in ev)
        else:
            tool = {"tool_calls": [{"index": 0, "id": "t1", "type": "function",
                                    "function": {"name": "TodoWrite", "arguments": json.dumps(calls)}}]}
            out = "".join("data: %s\n\n" % json.dumps({"id": "x", "object": "chat.completion.chunk", "choices": [
                {"index": 0, "delta": d, "finish_reason": f}]}) for d, f in (
                    (tool if calls else {"content": text}, None), ({}, "tool_calls" if calls else "stop")))
            out += "data: [DONE]\n\n"
        out = out.encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(out)))
        self.end_headers()
        self.wfile.write(out)


def check(ok, what, *more):
    if not ok:
        fails.append(what)
        print("FAIL", what, *[repr(m)[:900] for m in more], flush=True)


class World:
    def __init__(self, port, dialect):
        self.d = os.path.realpath(tempfile.mkdtemp(prefix="fdx-comp-", dir="/tmp"))
        self.proj = self.d + "/proj"
        for p in ("home", "proj", "run"):
            os.makedirs(self.d + "/" + p, 0o700)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("FDX", "XDG_", "OPENAI", "ANTHROPIC"))}
        env.update(HOME=self.d + "/home", XDG_RUNTIME_DIR=self.d + "/run", FDX_RUNTIME_DIR=self.d + "/rt",
                   FDX_SESSION_BIN=FDX + "-session", FDX_CONFIG=self.d + "/small.ini", FDX_PROVIDER=dialect, FDX_MODEL="m",
                   FDX_BASE_URL="http://127.0.0.1:%d%s" % (port, "/v1" if dialect == "openai" else ""))
        env["FDX_TEST_KEY"] = "stand-in"
        env["ANTHROPIC_API_KEY" if dialect == "anthropic" else "OPENAI_API_KEY"] = "stand-in"
        self.env, self.sock = env, None
        self.config(0)

    def config(self, autocompact):
        with open(self.d + "/small.ini", "w") as f:     # a quarter of it is kept: two of the test's turns
            f.write("[agent]\ncontext_window = 14000\nautocompact = %s\n" % (autocompact or "off"))

    def fdx(self, *args, **env):
        p = subprocess.run([FDX, *args], env=dict(self.env, **env), cwd=self.proj, stdin=subprocess.DEVNULL,
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=60)
        check(p.returncode == 0, "fdx %s" % " ".join(args)[:60], p.returncode, p.stdout, p.stderr)
        return p.stdout

    def create(self):
        return re.search(r'"(?:session_)?id"\s*:\s*"([0-9a-f]+)"', self.fdx("session", "create", "--project", self.proj, "--json"))[1]

    def start(self, sid):
        """As the terminal does; fdx -p would set a mode of its own."""
        sock = os.path.join(self.d, "rt", "sockets", sid + ".sock")
        if os.path.exists(sock):
            os.unlink(sock)                          # what a crash left, as the terminal cleans it up
        p = subprocess.Popen([FDX + "-session", "--id", sid, "--project", self.proj], env=self.env, cwd=self.proj,
                             stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                             start_new_session=True)
        threading.Thread(target=p.wait, daemon=True).start()        # a zombie would count as running

    def attach(self, sid):
        end = time.time() + 20
        while True:
            self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.sock.settimeout(20)
            try:
                self.sock.connect(os.path.join(self.d, "rt", "sockets", sid + ".sock"))
                break
            except OSError:
                self.sock.close()
                if time.time() > end:
                    raise
                time.sleep(.05)
        self.n = 0
        self.mode = self.ask("system.hello", client="test", supported_versions=[1], role="controller")["mode"]

    def ask(self, method, **payload):
        self.n += 1
        b = json.dumps({"version": 1, "type": "request", "request_id": str(self.n), "method": method,
                        "payload": payload}).encode()
        self.sock.sendall(struct.pack(">I", len(b)) + b)
        while True:
            m = json.loads(self.read(struct.unpack(">I", self.read(4))[0]))
            if m.get("type") == "response" and m["request_id"] == str(self.n):
                check(m["success"], method, m)
                return m.get("payload")

    def read(self, n):
        b = b""
        while len(b) < n:
            part = self.sock.recv(n - len(b))
            if not part:
                raise OSError("the session has gone")
            b += part
        return b

    def say(self, text):
        n = len(seen)
        self.ask("agent.send_message", text=text + " " + "padding " * 700)
        end = time.time() + 20
        while time.time() < end:
            if len(seen) > n and self.ask("agent.get_status")["status"].lower() == "completed":
                return
            time.sleep(.05)
        check(False, "no answer to " + text)

    def compact(self):
        r = self.ask("agent.compact", focus="")
        check(r.get("compacted"), "/compact", r)

    def detach(self):
        if self.sock:
            self.sock.close()
        self.sock = None

    def kill(self, sid=""):
        self.detach()
        r = subprocess.run(["ps", "-axww", "-o", "pid=,command="], stdout=subprocess.PIPE, text=True)
        mine = [ln for ln in r.stdout.splitlines() if self.d in ln and sid in ln]
        check(mine or not sid, "the session to kill", r.stdout[-300:])
        for ln in mine:
            os.kill(int(ln.split()[0]), signal.SIGKILL)
        time.sleep(.3)

    def close(self):
        self.kill()
        shutil.rmtree(self.d, ignore_errors=True)


def last():
    """The words of the last request that the test knows, in their order."""
    return re.findall(r"SUMMARY-\d+|(?:alpha|beta|gamma|delta|after)-word", json.dumps(seen[-1]["messages"]))


def summary():
    return "SUMMARY-%d" % Model.summaries


def twice_in_a_row(w):
    sid = w.create()
    w.attach(sid)
    for t in ("alpha-word", "beta-word", "gamma-word"):
        w.say(t)
    w.compact()
    w.detach()
    w.fdx("session", "stop", sid)
    w.fdx("-p", "delta-word", "--resume", sid)
    check(last() == [summary(), "beta-word", "gamma-word", "delta-word"], "after a resume", last())
    w.fdx("-p", "after-word", "--resume", sid)
    check(last() == [summary(), "beta-word", "gamma-word", "delta-word", "after-word"], "after another one", last())


def compacted_again(w):
    sid = w.create()
    w.attach(sid)
    for t in ("alpha-word", "beta-word", "gamma-word"):
        w.say(t)
    w.compact()
    w.say("delta-word")
    w.compact()
    shown = json.dumps(w.ask("agent.get_history"))
    check(all(x in shown for x in ("alpha-word", "beta-word", "gamma-word", "delta-word")), "the person sees it all", shown)
    w.say("after-word")
    live = last()
    check(live == [summary(), "gamma-word", "delta-word", "after-word"], "in the live session", live)
    w.detach()
    w.fdx("session", "stop", sid)
    w.fdx("-p", "nothing new", "--resume", sid)
    check(last() == live, "a resume knows what the live session knew", last(), live)


def rewind(w):
    sid = w.create()
    w.attach(sid)
    for t in ("alpha-word", "beta-word", "gamma-word", "delta-word"):
        w.say(t)
    ids = {m["text"].split()[0]: m["id"] for m in w.ask("agent.get_history") if m["type"] == "user"}
    w.compact()                                      # it stands for alpha and beta
    w.ask("agent.rewind", to_msg_id=ids["delta-word"], code=False)
    w.say("after-word")
    check(last() == [summary(), "gamma-word", "after-word"], "to a point behind the summary", last())
    w.ask("agent.rewind", to_msg_id=ids["beta-word"], code=False)
    w.say("after-word")
    check(last() == ["alpha-word", "after-word"], "to a point within the summary", last())
    w.detach()
    w.fdx("session", "stop", sid)
    w.fdx("-p", "delta-word", "--resume", sid)
    check(last() == ["alpha-word", "after-word", "delta-word"], "and after a resume", last())


def other_model(w):
    """A change of the model between, to the other dialect."""
    sid = w.create()
    w.attach(sid)
    for t in ("alpha-word", "beta-word", "gamma-word"):
        w.say(t)
    openai = w.env["FDX_PROVIDER"] == "openai"
    url = w.env["FDX_BASE_URL"].replace("/v1", "") + ("" if openai else "/v1")
    w.ask("session.set_model", provider="anthropic" if openai else "openai", model="m", base_url=url,
          dialect="anthropic" if openai else "openai", api_key_env="FDX_TEST_KEY")
    w.compact()
    w.say("after-word")
    live = last()
    check(live == [summary(), "beta-word", "gamma-word", "after-word"], "after a change of the model", live)
    w.detach()
    w.fdx("session", "stop", sid)
    w.fdx("-p", "nothing new", "--resume", sid)
    check(last() == live, "a resume after it", last(), live)


def clear(w):
    sid = w.create()
    w.attach(sid)
    for t in ("alpha-word", "beta-word"):
        w.say(t)
    w.compact()
    w.ask("agent.clear_history")
    w.say("gamma-word")
    w.detach()
    w.fdx("session", "stop", sid)
    w.fdx("-p", "delta-word", "--resume", sid)
    check(last() == ["gamma-word", "delta-word"], "nothing is left of what was cleared", last())


def the_rest(w):
    """Skills, todos and the permission mode."""
    skill = w.d + "/home/.config/fdx/skills/greet"
    os.makedirs(skill)
    with open(skill + "/SKILL.md", "w") as f:
        f.write("---\nname: greet\ndescription: Greets by name\n---\nSay hello to $ARGUMENTS.\n")
    sid = w.create()
    w.attach(sid)
    for t in ("alpha-word", "beta-word"):
        w.say(t)
    w.say("TODO-PLEASE")
    n = len(seen)
    w.ask("agent.run_skill", name="greet", args="Ada")
    end = time.time() + 20
    while time.time() < end and (len(seen) == n or w.ask("agent.get_status")["status"].lower() != "completed"):
        time.sleep(.05)
    w.compact()
    w.ask("session.set_mode", mode="plan")
    todos = w.ask("todo.list")
    check("paint the door" in json.dumps(todos), "a list of todos", todos)
    for how in ("a stop", "a crash"):
        if how == "a stop":
            w.detach()
            w.fdx("session", "stop", sid)
        else:
            w.kill(sid)
        w.start(sid)
        w.attach(sid)
        check(w.ask("todo.list") == todos, "the todos after " + how, w.ask("todo.list"))
        check(w.mode == "plan", "the mode after " + how, w.mode)
        w.say("after-word")
        sent = json.dumps(seen[-1])
        check("Say hello to Ada." in sent and "Greets by name" in sent, "the skill after " + how, sent)
    w.ask("session.set_mode", mode="bypassPermissions")
    w.kill(sid)
    w.start(sid)
    w.attach(sid)
    check(w.mode == "default", "bypassing is not resumed", w.mode)
    terminal(w, sid)


def terminal(w, sid):
    """What the terminal shows is the mode that the session is in."""
    w.ask("session.set_mode", mode="plan")
    w.detach()
    w.fdx("session", "stop", sid)
    w.fdx("trust", "grant", w.proj)
    for flags, shown, mode in (((), b"plan mode on", "plan"),
                               (("--permission-mode=acceptEdits",), b"accept edits on", "acceptEdits")):
        on_screen(w, shown, "--resume", sid, *flags)
        w.attach(sid)
        check(w.mode == mode, "and the session is in it", w.mode)
        w.detach()


def on_screen(w, shown, *args):
    """The terminal is started with these arguments and killed when it shows that."""
    pid, fd = pty.fork()
    if not pid:
        os.chdir(w.proj)
        os.execve(FDX, [FDX, *args], dict(w.env, TERM="xterm-256color"))
    out, end = b"", time.time() + 15
    while time.time() < end and shown not in out:
        if select.select([fd], [], [], .2)[0]:
            try:
                out += re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]", b"", os.read(fd, 65536))
            except OSError:
                break
    check(shown in out, "the terminal shows %r" % shown, out[-400:])
    os.kill(pid, signal.SIGKILL)
    os.waitpid(pid, 0)
    os.close(fd)


def fork(w):
    """A copy begins with the summary, and takes the todos and the mode along."""
    sid = w.create()
    w.attach(sid)
    for t in ("alpha-word", "beta-word", "gamma-word"):
        w.say(t)
    w.compact()
    w.say("TODO-PLEASE")
    todos = w.ask("todo.list")
    check("paint the door" in json.dumps(todos), "a list of todos", todos)
    w.fdx("-p", "delta-word", "--resume", sid, "--fork-session", "--session-id", "aaaaaaaa")
    check(last() == [summary(), "beta-word", "gamma-word", "delta-word"], "what the copy knows", last())
    w.say("after-word")
    check(last() == [summary(), "beta-word", "gamma-word", "after-word"], "the original goes on alone", last())
    w.fdx("trust", "grant", w.proj)
    # as documented, plan mode is the one that a fork does not resume
    for copy, mode, shown, want in (("bbbbbbbb", "acceptEdits", b"accept edits on", "acceptEdits"),
                                    ("cccccccc", "plan", b"manual mode on", "default")):
        w.ask("session.set_mode", mode=mode)
        w.detach()
        on_screen(w, shown, "--resume", sid, "--fork-session", "--session-id", copy)
        w.attach(copy)
        check(w.mode == want, "the mode of a copy made in " + mode, w.mode)
        check(w.ask("todo.list") == todos, "the todos of the copy", w.ask("todo.list"))
        w.detach()
        w.attach(sid)
        check(w.mode == mode, "the original keeps its mode", w.mode)


def killed(w):
    sid = w.create()
    w.attach(sid)
    for t in ("alpha-word", "beta-word", "gamma-word"):
        w.say(t)
    time.sleep(3)
    w.compact()
    w.kill(sid)
    w.fdx("-p", "after-word", "--resume", sid)
    check(last() in ([summary(), "beta-word", "gamma-word", "after-word"],
                     ["alpha-word", "beta-word", "gamma-word", "after-word"]),
          "after a crash it is the old state or the new one", last())


def automatic(w):
    w.config(60)
    first, sizes = len(seen), []
    for i in range(7):
        n = len(seen)
        w.fdx("-p", "turn-%d " % i + "word " * 2000, *(["--continue"] if i else []))
        sizes += [len(json.dumps(q["messages"])) for q in seen[n:-1]]
    check(sizes, "it was compacted", len(seen) - first)
    check(max(sizes or [0]) < 45000, "the request for a summary does not grow", sizes)
    check("turn-0 " not in json.dumps(seen[-1]) and "SUMMARY-" in json.dumps(seen[-1]), "the summary is kept")


TESTS = [twice_in_a_row, compacted_again, rewind, other_model, clear, fork, killed, automatic, the_rest]


def main():
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    for dialect in ("anthropic", "openai"):
        for t in TESTS:
            if sys.argv[1:] and t.__name__ not in sys.argv[1:]:
                continue
            before, w = len(fails), World(srv.server_address[1], dialect)
            try:
                t(w)
            except Exception as e:                   # one broken part does not hide the others
                check(False, "%s: %r" % (t.__name__, e), traceback.format_exc())
            finally:
                w.close()
            print("ok" if len(fails) == before else "FAILED", t.__name__, dialect, flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
