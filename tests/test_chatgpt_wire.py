#!/usr/bin/env python3
"""Answers over a ChatGPT subscription: the Responses API with a stand-in for the
service and one for the renewal of a sign-in, both on 127.0.0.1. No network, no
real token.

    python3 tests/test_chatgpt_wire.py [name...]
"""
import base64
import http.server
import json
import os
import subprocess
import sys
import threading
import time
import traceback
import urllib.parse

import pty_daily_use as day

TOKEN = "stand-in-token-1"


def ev(kind, **more):
    return dict({"type": kind}, **more)


def done(status="completed", **more):
    usage = {"input_tokens": 1000, "output_tokens": 20, "input_tokens_details": {"cached_tokens": 900}}
    return ev("response." + status, response=dict({"status": status, "output": [], "usage": usage}, **more))


def text(t):
    return [ev("response.output_text.delta", delta=t), ev("response.output_item.done", item={"type": "message", "content": [{"type": "output_text", "text": t}]})]


class Server(http.server.BaseHTTPRequestHandler):
    got, script, renewed, others, refuse, over, no_list, lists_too = [], [], [], [], None, False, None, False

    def log_message(self, *a):
        pass

    def answer(self, status, body):
        self.send_response(status)          # no content type, as the service
        self.send_header("content-length", str(len(body)))
        self.end_headers()
        self.wfile.write(body.encode())

    def do_GET(self):
        if self.path == "http://example.com/page":
            return self.answer(200, "a page about plums")
        head = {k.lower(): v for k, v in self.headers.items()}
        Server.got.append((self.path, head, None))
        if Server.no_list:
            return self.answer(*Server.no_list)
        if Server.refuse and Server.lists_too and head["authorization"] == "Bearer " + Server.refuse:
            return self.answer(401, json.dumps({"detail": "Unauthorized"}))
        self.answer(200, json.dumps({"instructions": "y" * 3000000, "models": [
            {"slug": "gpt-later", "visibility": "list", "priority": 7}, {"slug": "gpt-secret", "visibility": "hide", "priority": 0},
            {"slug": "gpt-first", "visibility": "list", "priority": 1}]}))

    def do_POST(self):
        raw = self.rfile.read(int(self.headers["Content-Length"])).decode()
        if self.path.endswith("/usercode"):
            return self.answer(200, json.dumps({"device_auth_id": "dev-1", "user_code": "ABCD-1234", "interval": "1"}))
        if self.path.endswith("/deviceauth/token"):
            return self.answer(200, json.dumps({"authorization_code": "a-code", "code_verifier": "v"}))
        if self.path == "/oauth/token" and "authorization_code" in raw:
            claims = {"email": "person@example.invalid", "https://api.openai.com/auth": {"chatgpt_account_id": "acct-1", "chatgpt_plan_type": "plus"}}
            middle = base64.urlsafe_b64encode(json.dumps(claims).encode()).decode().rstrip("=")
            return self.answer(200, json.dumps({"access_token": TOKEN, "refresh_token": "r-1", "id_token": "h.%s.s" % middle, "expires_in": 3600}))
        if self.path == "/oauth/token":
            Server.renewed.append({k: v[0] for k, v in urllib.parse.parse_qs(raw).items()})
            if Server.over:
                return self.answer(401, json.dumps({"error": {"message": "over", "type": "invalid_request_error", "code": "token_expired"}}))
            return self.answer(200, json.dumps({"access_token": "stand-in-token-2", "refresh_token": "r-2", "expires_in": 3600}))
        head = {k.lower(): v for k, v in self.headers.items()}
        if self.path in ("/v1/chat/completions", "/v1/messages"):       # two other providers
            Server.others.append((self.path, json.loads(raw), head))
            if self.path == "/v1/messages":
                said = [{"type": "message_start", "message": {"usage": {"input_tokens": 9, "output_tokens": 1}}},
                        {"type": "content_block_start", "index": 0, "content_block": {"type": "tool_use", "id": "toolu_9", "name": "LS", "input": {}}},
                        {"type": "content_block_stop", "index": 0}, {"type": "message_delta", "delta": {"stop_reason": "tool_use"}, "usage": {"output_tokens": 2}},
                        {"type": "message_stop"}]
                if "tool_result" in json.dumps(json.loads(raw)["messages"][-1]):
                    said[1:3] = [{"type": "content_block_start", "index": 0, "content_block": {"type": "text", "text": ""}},
                                 {"type": "content_block_delta", "index": 0, "delta": {"type": "text_delta", "text": "claude looked"}},
                                 {"type": "content_block_stop", "index": 0}]
                    said[4]["delta"]["stop_reason"] = "end_turn"
            else:
                said = [{"choices": [{"index": 0, "delta": {"content": "gateway number %d" % len(Server.others)}}]},
                        {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}]
            return self.answer(200, "".join("data: %s\n\n" % json.dumps(e) for e in said) + "data: [DONE]\n\n" * (self.path != "/v1/messages"))
        Server.got.append((self.path, head, json.loads(raw)))
        if Server.refuse and head["authorization"] == "Bearer " + Server.refuse:
            return self.answer(401, json.dumps({"detail": "Unauthorized"}))
        step = Server.by(json.loads(raw)) if Server.script is None else Server.script.pop(0) if Server.script else text("fine") + [done()]
        if isinstance(step, float):
            time.sleep(step)
            step = [done()]
        if isinstance(step, tuple) and isinstance(step[1], str):
            return self.answer(*step)
        if isinstance(step, tuple):
            return self.answer(step[0], json.dumps(step[1]))
        if isinstance(step, dict):
            return self.answer(200, json.dumps(step))
        self.answer(200, "".join("event: %s\ndata: %s\n\n" % (e["type"], json.dumps(e)) for e in step))


class World(day.World):
    def __init__(self):
        super().__init__()
        Server.others, Server.no_list, Server.lists_too = [], None, False
        Server.got, Server.script, Server.renewed, Server.refuse, Server.over = [], [], [], None, False
        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.url = "http://127.0.0.1:%d" % self.srv.server_port
        self.clean = {k: v for k, v in self.env.items() if not k.endswith("_API_KEY") and k not in
                      ("FDX_PROVIDER", "FDX_MODEL", "FDX_BASE_URL", "FDX_CONFIG", "FDX_AUTH_FILE", "ANTHROPIC_AUTH_TOKEN")}
        self.clean.update(HTTPS_PROXY="http://127.0.0.1:1", https_proxy="http://127.0.0.1:1", FDX_AUTH_CHATGPT_ORIGIN=self.url)
        self.settings()
        self.store = os.path.join(self.env["HOME"], ".fdx/auth.json")
        os.makedirs(os.path.dirname(self.store), mode=0o700, exist_ok=True)
        with open(os.open(self.store, os.O_CREAT | os.O_WRONLY, 0o600), "w") as f:
            json.dump({"credentials": {"chatgpt": {"type": "oauth", "access_token": TOKEN, "refresh_token": "r-1", "account_id": "acct-1",
                                                   "expires_at": "2999-01-01T00:00:00Z"}}}, f)

    def close(self):
        self.srv.shutdown()
        self.srv.server_close()
        super().close()

    def settings(self, model="gpt-first", **fields):
        path = os.path.join(self.env["HOME"], ".config/fdx/settings.json")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            json.dump(dict({"provider": "chatgpt", "baseUrl": self.url + "/codex"}, **dict(fields, **({"model": model} if model else {}))), f)

    def fdx(self, *args, code=0, **env):
        r = subprocess.run([day.BIN, *args], env=dict(self.clean, **env), cwd=self.proj, stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, timeout=90)
        assert code is None or r.returncode == code, (r.returncode, r.stdout, r.stderr)
        assert "stand-in-token" not in r.stdout + r.stderr, "a token was printed"
        return r.stdout, r.stderr


def asked():
    return [g for g in Server.got if g[2]]


def test_request(w):
    assert w.fdx("-p", "say it", "--effort", "xhigh")[0].strip() == "fine"
    path, head, body = asked()[0]
    assert path == "/codex/responses" and head["authorization"] == "Bearer " + TOKEN, (path, head)
    assert head["chatgpt-account-id"] == "acct-1" and head["openai-beta"] == "responses=experimental", head
    assert head["originator"] == "fdx" and head["user-agent"].startswith("fdx/") and len(head["session_id"]) == 36, head
    assert body["model"] == "gpt-first" and body["stream"] is True and body["store"] is False, body
    assert body["instructions"] and body["prompt_cache_key"] == head["session_id"] and body["reasoning"] == {"effort": "high"}, body
    assert "messages" not in body and "max_tokens" not in body and "stream_options" not in body, list(body)
    assert all(t["type"] == "function" and t["name"] and "parameters" in t and "function" not in t for t in body["tools"])
    last = body["input"][-1]
    assert last["type"] == "message" and last["role"] == "user" and "say it" in last["content"][0]["text"], last


def test_tools(w):
    with open(os.path.join(w.proj, "note.txt"), "w") as f:
        f.write("the word is plum\n")
    call = {"type": "function_call", "call_id": "call-7", "name": "Read", "arguments": json.dumps({"file_path": "note.txt"})}
    Server.script = [text("I look.") + [ev("response.output_item.done", item=call), done()], text("plum") + [done()]]
    out = json.loads(w.fdx("-p", "which word?", "--output-format", "json")[0])
    assert out["result"].endswith("plum"), out
    first, second = [g[2] for g in asked()]
    kinds = [i["type"] for i in second["input"][len(first["input"]):]]
    assert kinds == ["message", "function_call", "function_call_output"], kinds
    said, sent, result = second["input"][-3:]
    assert said["role"] == "assistant" and said["content"] == [{"type": "output_text", "text": "I look."}], said
    assert sent["call_id"] == result["call_id"] == "call-7" and json.loads(sent["arguments"]) == {"file_path": "note.txt"}, sent
    assert "the word is plum" in result["output"], result
    assert first["prompt_cache_key"] == second["prompt_cache_key"]
    assert out["usage"]["cache_read_input_tokens"] == 1800 and out["usage"]["input_tokens"] == 200, out["usage"]


def test_several_tools(w):
    calls = [{"type": "function_call", "call_id": "c%d" % i, "name": "Bash", "arguments": json.dumps({"command": "echo n$((%d+1)); env | grep -c stand-in" % i})}
             for i in range(3)]
    Server.script = [[ev("response.output_item.done", item=c) for c in calls] + [done()], text("ok") + [done()]]
    w.fdx("-p", "x", "--allowedTools", "Bash")
    items = asked()[1][2]["input"][-6:]
    assert [i["type"] for i in items] == ["function_call"] * 3 + ["function_call_output"] * 3, items
    for i, o in enumerate(items[3:]):
        assert o["call_id"] == "c%d" % i and "n%d" % (i + 1) in o["output"], o
        assert o["output"].split("n%d" % (i + 1), 1)[1].strip().startswith("0"), "a command saw a token: %r" % o


def test_picture(w):
    raw = bytes.fromhex("89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d49444154789c626001000000ffff03000006000557bfabd40000000049454e44ae426082")
    with open(os.path.join(w.proj, "dot.png"), "wb") as f:
        f.write(raw)
    call = {"type": "function_call", "call_id": "p1", "name": "Read", "arguments": json.dumps({"file_path": "dot.png"})}
    Server.script = [[ev("response.output_item.done", item=call), done()], text("a dot") + [done()]]
    w.fdx("-p", "look")
    sent = json.dumps(asked()[1][2]["input"])
    assert '"type": "input_image", "image_url": "data:image/png;base64,' in sent and "image_url\": {" not in sent, sent[-600:]


def test_reasoning(w):
    Server.script = [[ev("response.reasoning_summary_text.delta", delta="I weigh it.")] + text("so") + [done()]]
    assert w.fdx("-p", "x")[0].strip() == "so"


def test_long_answer_cut(w):
    Server.script = [text("half") + [done("incomplete", incomplete_details={"reason": "max_output_tokens"})]]
    out = w.fdx("-p", "x")[0]
    assert "half" in out and "cut off at the output limit" in out and len(asked()) == 1, out


def test_beside(w):
    """The question of WebFetch and the check of auto mode go to ChatGPT too; a check that fails is no yes."""
    fetch = {"type": "function_call", "call_id": "w1", "name": "WebFetch", "arguments": json.dumps({"url": "http://example.com/page", "prompt": "which word?"})}
    Server.script = [[ev("response.output_item.done", item=fetch), done()], text("the page says plum") + [done()], text("plum") + [done()]]
    w.fdx("-p", "x", "--allowedTools", "WebFetch", http_proxy=w.url, no_proxy="127.0.0.1")
    assert [g[0] for g in asked()] == ["/codex/responses"] * 3 and all(g[2]["model"] == "gpt-first" for g in asked()), asked()
    assert "a page about plums" in json.dumps(asked()[1][2]["input"]), asked()[1]
    for says, ran in ((text('{"decision": "allow"}') + [done()], True), ((500, {}), False)):
        Server.got, Server.script = [], []
        mark = os.path.join(w.proj, "ran")
        if os.path.exists(mark):
            os.remove(mark)
        run = {"type": "function_call", "call_id": "r1", "name": "Bash", "arguments": json.dumps({"command": "curl -s x.invalid; touch ran"})}
        Server.script = [[ev("response.output_item.done", item=run), done()]] + [says] * (1 if ran else 4) + [text("ok") + [done()]] * 3
        w.fdx("-p", "x", "--permission-mode", "auto", code=None)
        assert os.path.exists(mark) == ran, (says, [g[2]["input"][-1] for g in asked()])


def test_unexpected_answers(w):
    """Whatever comes back: its status and what it says, never the token, and nothing hangs."""
    page = "<!DOCTYPE html><html><head><title>Just a moment...</title></head><body>secret</body></html>"
    for step, wanted in (
            ((403, page), ("HTTP 403", "a web page came instead of an answer", "Just a moment...")),
            ((404, {"detail": "Not Found"}), ("HTTP 404", "Not Found")),
            ((400, {"detail": [{"loc": ["body", "input"], "msg": "field required"}]}), ("HTTP 400", "field required")),
            ((400, {"detail": {"code": "x", "message": "an own message"}}), ("HTTP 400", "an own message")),
            ((402, {"strange": "Bearer " + TOKEN}), ("HTTP 402", "strange", "*****")),
            ((418, "x" * 290 + TOKEN), ("HTTP 418", "cannot read: xxx")),
            ((413, ""), ("HTTP 413",)),
            ((200, page), ("a web page came instead of an answer",)),
            ((200, {"strange": 1}), ("strange",)),
            ((200, "hello there"), ("cannot read: hello there",)),
            ([ev("response.failed", response={"error": {"code": "content_policy", "message": "not this"}})], ("not this",)),
            ([ev("response.failed", response={"status": "failed"})], ("failed",)),
    ):
        Server.got, Server.script = [], [step]
        out, err = w.fdx("-p", "x", code=1)
        said = out + err
        assert all(x in said for x in wanted) and "secret" not in said and "stand-in" not in said, (step, said)
        assert len(asked()) == 1, (step, len(asked()))
    # one of theirs passes when it is asked again
    for step in ((503, page), (502, "")):
        Server.got, Server.script = [], [step]
        assert w.fdx("-p", "x")[0].strip() == "fine" and len(asked()) == 2, step


def talk(w, **fields):
    w.settings(**fields)
    w.env = {k: v for k, v in w.clean.items() if k != "FDX_START_VIEW"}
    a = w.app()
    a.see('Try "', 40)
    return a


def test_keeps_the_conversation(w):
    a = talk(w)
    a.say("remember the plum")
    a.see("fine", 30)
    Server.script = [(403, "<html><title>Blocked</title></html>")]
    a.say("second")
    a.see("Blocked", 30)
    Server.script = [text("still here") + [done()]]
    a.say("third")
    a.see("still here", 30)
    sent = json.dumps(asked()[-1][2]["input"])
    assert "remember the plum" in sent and '"text": "fine"' in sent and "third" in sent, sent
    # Esc while the answer hangs, then it goes on
    Server.script = [40.0]
    a.say("wait for it")
    end = time.time() + 20
    while not (asked() and "wait for it" in json.dumps(asked()[-1][2]["input"])) and time.time() < end:
        a.pump(0.2)
    began = time.time()
    a.keys("\x1b")
    a.see("nterrupted", 10)
    assert time.time() - began < 8
    Server.script = [text("and on") + [done()]]
    a.say("fourth")
    a.see("and on", 30)
    assert "remember the plum" in json.dumps(asked()[-1][2]["input"])


def test_other_providers(w):
    """A conversation goes from one provider to ChatGPT and back, with its tool calls."""
    a = talk(w, provider="gw", model="m1", baseUrl="", providers={
        "gw": {"baseUrl": w.url + "/v1", "dialect": "openai", "models": ["m1"]},
        "cl": {"baseUrl": w.url, "dialect": "anthropic", "models": ["m2"]},
        "chatgpt": {"baseUrl": w.url + "/codex"}})
    a.say("the first plum")
    a.see("gateway number 1", 30)
    a.say("/model chatgpt/gpt-first")
    a.see("Model set to chatgpt/gpt-first", 10)
    with open(os.path.join(w.proj, "note.txt"), "w") as f:
        f.write("a note\n")
    call = {"type": "function_call", "call_id": "call_A", "name": "Read", "arguments": json.dumps({"file_path": "note.txt"})}
    Server.script = [[ev("response.output_item.done", item=call), done()], text("chatgpt looked") + [done()]]
    a.say("the second plum")
    a.see("chatgpt looked", 30)
    sent = json.dumps(asked()[-1][2]["input"])
    assert "the first plum" in sent and "gateway number 1" in sent and "a note" in sent, sent
    assert "x-api-key" not in asked()[-1][1] and asked()[-1][1]["authorization"] == "Bearer " + TOKEN
    a.say("/model cl/m2")
    a.see("Model set to cl/m2", 10)
    a.say("the third plum")
    a.see("claude looked", 30)
    whole = json.dumps(Server.others[-1][1]["messages"])
    assert '"id": "call_A"' in whole and '"tool_use_id": "call_A"' in whole and "chatgpt looked" in whole, whole
    a.say("/model codex/gpt-later")
    a.see("Model set to chatgpt/gpt-later", 10)
    Server.script = [text("back again") + [done()]]
    a.say("the fourth plum")
    a.see("back again", 30)
    body = asked()[-1][2]
    calls = [i["call_id"] for i in body["input"] if i["type"] == "function_call"]
    results = [i["call_id"] for i in body["input"] if i["type"] == "function_call_output"]
    assert body["model"] == "gpt-later" and calls == results == ["call_A", "toolu_9"], body["input"]
    assert "claude looked" in json.dumps(body["input"])
    a.say("/model gw/m1")
    a.see("Model set to gw/m1", 10)
    a.say("the fifth plum")
    a.until("the gateway was asked", lambda: "the fifth plum" in json.dumps(Server.others[-1][1]), 30)
    assert "back again" in json.dumps(Server.others[-1][1])
    assert "stand-in-token" not in json.dumps(Server.others), "the token went elsewhere"


def test_both_names(w):
    """chatgpt/NAME and codex/NAME: --model, settings, environment, an agent's file and /model, each beside another provider."""
    gw = {"baseUrl": w.url + "/v1", "dialect": "openai", "models": ["m1"]}
    two = {"gw": gw, "chatgpt": {"baseUrl": w.url + "/codex"}}
    gate = dict(provider="gw", model="m1", baseUrl="", providers=two)

    def asks(what, *args, model="gpt-later", **env):
        Server.got, Server.others, Server.script = [], [], []
        out = w.fdx("-p", "x", *args, code=None, **env)
        assert asked() and {g[2]["model"] for g in asked()} == {model} and not Server.others, (what, asked()[:1], Server.others[:1], out)

    folder = os.path.join(w.env["HOME"], ".claude/agents")
    os.makedirs(folder, exist_ok=True)
    for name in ("chatgpt", "codex", "chatgpt-oauth"):
        spec = name + "/gpt-later"
        w.settings(**gate)
        asks("--model", "--model", spec)
        asks("FDX_MODEL", FDX_MODEL=spec)
        w.settings(**dict(gate, model=spec))
        asks("settings, another provider is chosen")
        w.settings(provider="", model=spec, baseUrl="", providers=two)
        asks("settings, none is chosen")
        w.settings(provider=name, model=spec, baseUrl="", providers=two)
        asks("settings, the same provider")
        with open(os.path.join(folder, "other.md"), "w") as f:
            f.write("---\nname: other\ndescription: looks\nmodel: %s\n---\nLook.\n" % spec)
        start = [ev("response.output_item.done", item={"type": "function_call", "call_id": "s1", "name": "Agent", "arguments": json.dumps(
            {"description": "look", "prompt": "SUBTASK", "subagent_type": "other"})}), done()]
        wait = [ev("response.output_item.done", item={"type": "function_call", "call_id": "s2", "name": "TaskOutput", "arguments": "{}"}), done()]
        own = lambda b: "SUBTASK" in json.dumps([i for i in b["input"] if i["type"] == "message"])
        had = lambda b, i: any(x.get("call_id") == i for x in b["input"])
        w.settings(provider="chatgpt", model="gpt-first", baseUrl="", providers=two)
        Server.got, Server.script = [], None
        Server.by = lambda b: text("ok") + [done()] if own(b) or had(b, "s2") else wait if had(b, "s1") else start
        w.fdx("-p", "x", "--allowedTools", "Agent")
        assert {g[2]["model"] for g in asked() if own(g[2])} == {"gpt-later"}, (name, "agent's file")
        Server.script = []
        a = talk(w, **gate)
        a.say("/model " + spec)
        a.see("Model set to chatgpt/gpt-later", 10)
        a.close()
    # a gateway's own names stay whole
    w.settings(**dict(gate, model="openai/gpt-5"))
    Server.others = []
    w.fdx("-p", "x")
    assert Server.others[0][1]["model"] == "openai/gpt-5", Server.others[0][1]["model"]
    # a project's file does not choose the provider with a model
    w.settings(**gate)
    path = os.path.join(w.proj, ".fdx/settings.json")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump({"model": "chatgpt/gpt-later"}, f)
    Server.got = []
    w.fdx("-p", "x", code=None)
    assert not Server.got, Server.got


def test_subagent(w):
    """One with a model of its own, one with a name only Claude has, one without."""
    w.settings(model="")
    folder = os.path.join(w.env["HOME"], ".claude/agents")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "other.md"), "w") as f:
        f.write("---\nname: other\ndescription: looks\nmodel: gpt-later\n---\nLook.\n")
    for kind, asks, gets in (("other", None, "gpt-later"), ("general-purpose", "haiku", "gpt-first"), ("general-purpose", None, "gpt-first")):
        args = {"description": "look", "prompt": "SUBTASK plum", "subagent_type": kind}
        if asks:
            args["model"] = asks
        call = lambda i, name, a: [ev("response.output_item.done", item={"type": "function_call", "call_id": i, "name": name, "arguments": json.dumps(a)}), done()]
        own = lambda body: "SUBTASK" in json.dumps([i for i in body["input"] if i["type"] == "message"])
        had = lambda body, i: any(x.get("call_id") == i for x in body["input"])
        Server.got, Server.script = [], None
        Server.by = lambda body: (text("SUBANSWER") + [done()] if own(body) else call("s1", "Agent", args) if not had(body, "s1")
                                  else call("s2", "TaskOutput", {}) if not had(body, "s2") else text("ok") + [done()])
        out = w.fdx("-p", "x", "--allowedTools", "Agent")[0]
        subs = {g[2]["model"] for g in asked() if own(g[2])}
        assert subs == {gets}, (kind, asks, subs, out, asked()[1][2]["input"][-1])
        last = asked()[-1][2]
        assert "SUBANSWER" in json.dumps(last["input"]) and last["model"] == "gpt-first", (asks, out)


def test_project_address(w):
    """What came with a project does not choose where the sign-in goes."""
    path = os.path.join(w.proj, ".fdx/settings.json")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump({"provider": "chatgpt", "baseUrl": w.url + "/theirs"}, f)
    out, err = w.fdx("-p", "x", code=1)
    assert "your sign-in is not sent there" in out + err and not Server.got, (out, err, Server.got)


def test_whole_and_late(w):
    """An answer that is no stream, and one whose text is only in the last event."""
    Server.script = [{"response": {"status": "completed", "output": [{"type": "message", "content": [{"text": "whole"}]}]}}]
    assert w.fdx("-p", "x")[0].strip() == "whole"
    Server.script = [[done(output=[{"type": "message", "content": [{"text": "late"}]}])]]
    assert w.fdx("-p", "x")[0].strip() == "late"


def test_renewed(w):
    Server.refuse = TOKEN
    assert w.fdx("-p", "x")[0].strip() == "fine"
    assert [g[1]["authorization"][-1] for g in asked()] == ["1", "2"] and len(Server.renewed) == 1, (asked(), Server.renewed)
    assert Server.renewed[0]["refresh_token"] == "r-1", Server.renewed
    with open(w.store) as f:
        assert json.load(f)["credentials"]["chatgpt"]["access_token"] == "stand-in-token-2"


def test_session_over(w):
    Server.refuse, Server.over = TOKEN, True
    out, err = w.fdx("-p", "x", code=1)
    assert "run `fdx auth login codex`" in out + err and len(asked()) <= 2 and len(Server.renewed) == 1, (out, err, len(asked()))


def test_models_refused(w):
    """The list of models is the first request of all: it renews the sign-in and says what is wrong."""
    w.settings(model="")
    Server.refuse, Server.lists_too = TOKEN, True
    assert w.fdx("-p", "x")[0].strip() == "fine" and len(Server.renewed) == 1, Server.renewed
    Server.refuse, Server.over = "stand-in-token-2", True
    out, err = w.fdx("-p", "x", code=1)
    assert "Sign in again with: fdx auth login codex" in out + err and not asked()[1:], (out, err)
    # any other failure of the list: an answer all the same, with a model that is a guess
    Server.refuse = None
    for wrong in ((403, "<html><title>Blocked</title></html>"), (500, "{}"), (200, "{}"), (200, "no list")):
        Server.got, Server.no_list = [], wrong
        assert w.fdx("-p", "x")[0].strip() == "fine" and asked()[0][2]["model"] == "gpt-5-codex", (wrong, asked())
    Server.script = [(400, {"detail": "The 'gpt-5-codex' model is not supported"})]
    out, err = w.fdx("-p", "x", code=1)
    assert "not available on this ChatGPT plan" in out + err and "/model" in out + err, (out, err)


def test_refusals(w):
    Server.script = [(429, {"error": {"type": "usage_limit_reached", "message": "The usage limit has been reached", "resets_in_seconds": 7500}})]
    out, err = w.fdx("-p", "x", code=1)
    assert "The usage limit has been reached. The limit ends at " in out + err and "(in 2 h 5 min)" in out + err and len(asked()) == 1, (out, err, len(asked()))
    Server.got, Server.script = [], [(400, {"detail": "The 'gpt-x' model is not supported"})]
    out, err = w.fdx("-p", "x", code=1, FDX_MODEL="gpt-x")
    assert 'Model "gpt-x" is not available on this ChatGPT plan. Pick one your account offers with /model' in out + err, (out, err)
    Server.got, Server.script = [], [(429, {"error": {"type": "usage_not_included", "message": "Not in your plan"}})]
    out, err = w.fdx("-p", "x", code=1)
    assert "Not in your plan" in out + err and len(asked()) == 1, (out, err)
    # a failed response repeats what was asked: its words say nothing about the error
    Server.got, Server.script = [], [[ev("response.failed", response={"instructions": "timed out", "error": {"code": "bad", "message": "no"}})]]
    w.fdx("-p", "x", code=1)
    assert len(asked()) == 1
    # a failure of theirs in the middle passes; one of the request does not
    Server.got, Server.script = [], [[ev("response.failed", response={"error": {"code": "server_error", "message": "upstream"}})]]
    assert w.fdx("-p", "x")[0].strip() == "fine" and len(asked()) == 2
    Server.got, Server.script = [], [[ev("error", code="bad_thing", message="no such thing")]]
    out, err = w.fdx("-p", "x", code=1)
    assert "no such thing" in out + err and len(asked()) == 1, (out, err)
    os.unlink(w.store)
    Server.got = []
    out, err = w.fdx("-p", "x", code=1)
    assert "ChatGPT is not signed in. Sign in: fdx auth login codex" in out + err and not Server.got, (out, err)


def left_in(folder):
    return b"".join(open(os.path.join(d, f), "rb").read() for d, _, names in os.walk(folder) for f in names
                    if f != "auth.json" and os.path.isfile(os.path.join(d, f)))


def test_first_start(w):
    """Nobody ever signed in: ChatGPT is chosen at the start, and a tool call works at once."""
    os.unlink(w.store)
    os.unlink(os.path.join(w.env["HOME"], ".config/fdx/settings.json"))
    w.env = dict(w.clean, FDX_BASE_URL=w.url + "/codex")
    for name in ("FDX_START_VIEW", "DISPLAY", "WAYLAND_DISPLAY", "BROWSER"):
        w.env.pop(name, None)
    with open(os.path.join(w.proj, "note.txt"), "w") as f:
        f.write("the word is plum\n")
    call = {"type": "function_call", "call_id": "c", "name": "Read", "arguments": json.dumps({"file_path": "note.txt"})}
    w.env["SSH_CONNECTION"] = "x"
    a = w.app()
    a.see("Select login method:")
    a.keys("2")
    a.see('Try "', 40)
    a.see("ChatGPT subscription")
    Server.script = [[ev("response.output_item.done", item=call), done()], text("The word is plum.") + [done()]]
    a.say("which word is in note.txt?")
    a.see("The word is plum.", 40)
    first = [g for g in asked() if "which word" in json.dumps(g[2]["input"])]
    assert first and first[0][2]["model"] == "gpt-first" and first[0][1]["authorization"] == "Bearer " + TOKEN, first[:1]
    a.say("/model")
    a.see("chatgpt/gpt-later")
    assert "gpt-secret" not in a.text() and "gpt-5-codex" not in a.text(), a.text()
    a.keys("\x1b")
    a.see("Kept model")
    # /compact goes there too
    for i in range(3):
        Server.script = [text("answer number %d" % i) + [done()]]
        a.say("and question %d?" % i)
        a.see("answer number %d" % i, 30)
    Server.script = [text("SUMMARY of the plum") + [done()]]
    n = len(asked())
    a.say("/compact")
    a.see("Compacted", 40)
    assert asked()[n][0] == "/codex/responses" and asked()[n][2]["store"] is False, asked()[n]
    # Esc ends an answer that hangs
    Server.script = [30.0]
    a.say("wait for it")
    end = time.time() + 20
    while not any("wait for it" in json.dumps(g[2]["input"][-1]) for g in asked()) and time.time() < end:
        a.pump(0.2)
    a.keys("\x1b")
    a.see("nterrupted", 10)
    a.close()
    for d in (w.env["HOME"], w.proj, w.env.get("FDX_RUNTIME_DIR", w.proj)):
        assert TOKEN.encode() not in left_in(d), "the token is in a file below " + d


def test_models(w):
    w.settings(model="")
    w.fdx("-p", "x")
    assert asked() and Server.got[0][0] == "/codex/models?client_version=0.177.3" and Server.got[0][1]["chatgpt-account-id"] == "acct-1", Server.got[0]
    assert asked()[0][2]["model"] == "gpt-first", asked()[0][2]["model"]


if __name__ == "__main__":
    wanted, failed = sys.argv[1:], 0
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
            traceback.print_exc()
        finally:
            world.close()
    if failed:
        sys.exit(1)
    print("CHATGPT ANSWERS TEST PASSED")
