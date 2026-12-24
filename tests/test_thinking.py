#!/usr/bin/env python3
"""Thinking and effort: the real binary with a stand-in model of both dialects.

    python3 tests/test_thinking.py [fdx]
    python3 tests/test_thinking.py --serve PORT      only the stand-in, for a look at the screen

The stand-in is as strict as the real API about what comes back to it: every
thinking block it gave, unchanged, at its place, as long as the prompt before
it is the same. Nothing leaves this machine.
"""
import http.server
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
SERVE = sys.argv[1:2] == ["--serve"]
FDX = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 and __name__ == "__main__" and not SERVE else os.path.join(HERE, "..", "fdx"))
failed = 0


def check(ok, what):
    global failed
    if not ok:
        failed += 1
        print("FAIL " + what, flush=True)


class StandIn:
    """Answers with `calls` one after the other since the last typed prompt, then "done"."""

    def __init__(self, port=0):
        self.requests, self.headers, self.calls = [], [], []
        self.refuse = {}            # field -> message of the 400 it gets
        self.wrong = []             # what the real API would not have taken
        self.thought = "Let me look at the notes first.\nThey should say what to do."
        self.given = {}             # signature -> block
        self.quiet = False          # calls a tool without a word before it
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def do_GET(self):
                self.reply(404, "application/json", "{}")

            def reply(self, status, kind, text):
                out = text.encode()
                self.send_response(status)
                self.send_header("content-type", kind)
                self.send_header("content-length", str(len(out)))
                self.end_headers()
                self.wfile.write(out)

            def do_POST(self):
                d = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                outer.requests.append(d)
                outer.headers.append({k.lower(): v for k, v in self.headers.items()})
                for field, why in outer.refuse.items():
                    if field == "blocks" and '"type": "thinking"' not in json.dumps(d["messages"]):
                        continue
                    if field != "blocks" and field not in d:
                        continue
                    self.reply(400, "application/json", json.dumps(
                        {"type": "error", "error": {"type": "invalid_request_error", "message": why}}))
                    return
                claude = "messages" in self.path
                if claude:
                    outer.look(d)
                self.reply(200, "text/event-stream", (outer.claude if claude else outer.openai)(d))

        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)

    def look(self, d):
        think = d.get("thinking", {})
        if think.get("type") == "enabled" and not 1024 <= think["budget_tokens"] < d["max_tokens"]:
            self.wrong.append("budget %s of %s" % (think, d["max_tokens"]))
        for m in d["messages"]:
            c = m["content"] if isinstance(m["content"], list) else []
            for i, b in enumerate(c):
                if b["type"] not in ("thinking", "redacted_thinking"):
                    continue
                key = b.get("signature") or b.get("data")
                if b != self.given.get(key):
                    self.wrong.append("a block came back changed: %s" % b)
                if m["role"] != "assistant" or (i and c[i - 1]["type"] == "text"):
                    self.wrong.append("a block at a wrong place: %s" % c)
        if d["messages"][-1]["role"] == "assistant":
            self.wrong.append("ends with an answer")

    def step(self, d):
        done = 0
        for m in d["messages"]:
            c = m["content"] if isinstance(m.get("content"), list) else []
            n = sum(b.get("type") == "tool_result" for b in c) + (m["role"] == "tool")
            done = done + n if n else 0 if m["role"] == "user" else done
        return self.calls[done] if done < len(self.calls) else None

    def claude(self, d):
        call, n = self.step(d), len(self.requests)
        parts = []
        if d.get("thinking", {}).get("type") in ("adaptive", "enabled"):
            text = self.thought if d["thinking"].get("display") != "omitted" else ""
            b = {"type": "thinking", "thinking": text, "signature": "sig-%d/+=" % n}
            r = {"type": "redacted_thinking", "data": "red-%d" % n}
            self.given[b["signature"]], self.given[r["data"]] = b, r
            half = len(text) // 2
            parts.append((dict(b, thinking="", signature=""),
                          [{"type": "thinking_delta", "thinking": t} for t in (text[:half], text[half:]) if t] +
                          [{"type": "signature_delta", "signature": b["signature"]}]))
            if call:
                parts.append((r, []))
        if not (call and self.quiet):
            parts.append(({"type": "text", "text": ""},
                          [{"type": "text_delta", "text": "I look." if call else "done"}]))
        if call:
            parts.append(({"type": "tool_use", "id": "t%d" % n, "name": call[0], "input": {}},
                          [{"type": "input_json_delta", "partial_json": json.dumps(call[1])}]))
        events = [("message_start", {"message": {"id": "m", "type": "message", "role": "assistant", "model": "x",
                                                 "content": [], "usage": {"input_tokens": 1, "output_tokens": 1}}})]
        for i, (block, deltas) in enumerate(parts):
            events.append(("content_block_start", {"index": i, "content_block": block}))
            events += [("content_block_delta", {"index": i, "delta": x}) for x in deltas]
            events.append(("content_block_stop", {"index": i}))
        events += [("message_delta", {"delta": {"stop_reason": "tool_use" if call else "end_turn"},
                                      "usage": {"output_tokens": 2}}), ("message_stop", {})]
        return "".join("event: %s\ndata: %s\n\n" % (k, json.dumps(dict(type=k, **v))) for k, v in events)

    def openai(self, d):
        call = self.step(d)
        deltas = [{"reasoning_content": self.thought}]
        if not (call and self.quiet):
            deltas.append({"content": "I look." if call else "done"})
        if call:
            deltas.append({"tool_calls": [{"index": 0, "id": "c%d" % len(self.requests), "type": "function",
                                           "function": {"name": call[0], "arguments": json.dumps(call[1])}}]})
        out = [{"choices": [{"index": 0, "delta": x}]} for x in deltas]
        out.append({"choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls" if call else "stop"}]})
        return "".join("data: %s\n\n" % json.dumps(x) for x in out) + "data: [DONE]\n\n"


class World(StandIn):
    def __init__(self, settings=None, model="claude-opus-5-5", provider="anthropic"):
        super().__init__()
        self.model, self.provider, self.env = model, provider, {}
        self.top = tempfile.mkdtemp(prefix="fdxthink")
        self.proj, self.home = self.top + "/p", self.top + "/home"
        os.makedirs(self.home + "/.config/fdx")
        os.makedirs(self.top + "/run", 0o700)
        os.makedirs(self.proj)
        with open(self.proj + "/notes", "w") as f:
            f.write("THE-NOTES\n")
        self.settings(settings or {})
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def settings(self, s, where=None):
        path = where or self.home + "/.config/fdx/settings.json"
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            json.dump(s, f)

    def run(self, *flags, calls=(), prompt="go", **env):
        self.calls, self.requests, self.headers = list(calls), [], []
        full = {"PATH": os.environ["PATH"], "HOME": self.home, "XDG_RUNTIME_DIR": self.top + "/run",
                "FDX_RUNTIME_DIR": self.top + "/run", "FDX_PROVIDER": self.provider, "FDX_MODEL": self.model,
                "ANTHROPIC_API_KEY": "none", "OPENAI_API_KEY": "none",
                "FDX_BASE_URL": "http://127.0.0.1:%d" % self.srv.server_port + ("/v1" if self.provider == "openai" else ""),
                "TMPDIR": self.top, "FDX_PRINT_TIMEOUT_MS": "40000", **env}
        for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
            if k in os.environ:
                full[k] = os.environ[k]
        r = subprocess.run([FDX, "-p", prompt, *flags], cwd=self.proj, env=full, stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, timeout=90)
        check(not self.wrong, "the API would refuse it: %s" % self.wrong)
        self.wrong = []
        return r

    def first(self, *flags, **kw):
        """(level, thinking, max_tokens) of the first request"""
        r = self.run(*flags, **kw)
        check(r.returncode == 0 and self.requests, "the run failed: %r" % r)
        q = self.requests[0] if self.requests else {}
        level = q.get("reasoning_effort") if self.provider == "openai" else q.get("output_config", {}).get("effort")
        return level, q.get("thinking"), q.get("max_tokens", q.get("max_completion_tokens"))

    def close(self):
        self.srv.shutdown()
        self.srv.server_close()
        shutil.rmtree(self.top, ignore_errors=True)


READ = ("Read", {"file_path": "notes"})
ALLOW = ("--allowed-tools", "Bash,Read,Agent,Skill")
OMIT = {"type": "adaptive", "display": "omitted"}


def test_blocks_go_back():
    """Two tool steps, then a second prompt in the saved conversation."""
    for shown in (False, True):
        w = World({"showThinkingSummaries": shown})
        r = w.run(*ALLOW, calls=[READ, READ])
        check(r.returncode == 0 and r.stdout.strip().endswith("done"), "%r" % r)
        check(w.thought[:12] not in r.stdout and "sig-" not in r.stdout, "thinking in the answer: " + r.stdout)
        last = w.requests[-1]["messages"]
        kinds = [[b["type"] for b in m["content"]] for m in last if m["role"] == "assistant"]
        check(kinds == [["thinking", "redacted_thinking", "text", "tool_use"]] * 2, "sent back: %s" % kinds)
        r = w.run("--continue", *ALLOW, calls=[READ])
        check(r.returncode == 0 and len(w.requests) == 2, "the next prompt: %r" % r)
        r = w.run(*ALLOW, "--output-format", "json")
        check(json.loads(r.stdout)["result"] == "done", "json: " + r.stdout)
        w.close()


def test_shown():
    """stream-json has the thinking as blocks of its own, in their order; the result does not."""
    for w in (World({"showThinkingSummaries": True}), World(model="gpt-5.2", provider="openai")):
        for w.quiet in (False, True):
            r = w.run(*ALLOW, "--output-format", "stream-json", "--verbose", calls=[READ, READ])
            out = [json.loads(line) for line in r.stdout.splitlines()]
            blocks = [b for e in out if e["type"] in ("assistant", "user") for b in e["message"]["content"]]
            step = ["thinking"] + ["text"] * (not w.quiet) + ["tool_use", "tool_result"]
            order = [b["type"] for b in blocks]
            check(order == step * 2 + ["thinking", "text"], "%s, quiet %s: %s" % (w.provider, w.quiet, order))
            check(all(b["thinking"] == w.thought for b in blocks if b["type"] == "thinking"), "%s" % blocks)
            check([e["result"] for e in out if e["type"] == "result"] == ["done"], "the result: %s" % out[-1])
        w.close()


def test_no_cache_mark_on_thinking():
    w = World()
    w.run(*ALLOW, calls=[READ, READ])
    for q in w.requests:
        for m in q["messages"]:
            for b in m["content"] if isinstance(m["content"], list) else []:
                check(not (b["type"].endswith("thinking") and "cache_control" in b), "marked: %s" % b)
    w.close()


def test_by_model():
    w = World()
    for model, level, think, room in (
            ("claude-opus-5-5", "medium", OMIT, 64000), ("claude-opus-5", "high", OMIT, 64000),
            ("claude-opus-4-7", "xhigh", OMIT, 64000), ("claude-sonnet-4-6", "high", OMIT, 64000),
            ("claude-haiku-4-5-20251001", None,
             {"type": "enabled", "budget_tokens": 23808, "display": "omitted"}, 32000),
            ("claude-3-5-haiku-latest", None, None, 8192), ("some-model", None, None, 8192)):
        w.model = model
        got = w.first()
        check(got == (level, think, room), "%s: %s" % (model, got))
        beta = w.headers[0].get("anthropic-beta")
        check((beta == "interleaved-thinking-2025-05-14") == ("haiku-4-5" in model), "%s: beta %s" % (model, beta))
    w.close()


def test_order_of_levels():
    w = World({"modelSettings": {"claude-opus-5-5": {"effortLevel": "low"}}, "effortLevel": "xhigh"})
    check(w.first()[0] == "low", "the entry of the model")
    check(w.first("--effort", "max")[0] == "max", "--effort before the settings")
    check(w.first("--effort", "max", CLAUDE_CODE_EFFORT_LEVEL="high")[0] == "high", "the variable before --effort")
    check(w.first("--effort", "max", CLAUDE_CODE_EFFORT_LEVEL="auto")[0] is None, "auto sends none")
    w.model = "claude-opus-5"
    check(w.first()[0] == "xhigh", "for every model")
    w.model = "claude-opus-4-6"
    check(w.first()[0] == "high", "4.6 has no xhigh")
    w.model = "claude-sonnet-5-5"
    check(w.first()[0] == "medium", "a user's level for all models does not count for this one")
    w.settings({"effortLevel": "low"}, w.proj + "/.fdx/settings.json")
    check(w.first()[0] == "low", "the project's does")
    w.settings({"maxEffortLevel": "medium", "modelSettings": {"claude-opus-5": {"maxEffortLevel": "high"}}})
    os.unlink(w.proj + "/.fdx/settings.json")
    check(w.first("--effort", "max")[0] == "medium", "the cap")
    check(w.first("--effort", "max", CLAUDE_CODE_EFFORT_LEVEL="xhigh")[0] == "medium", "the cap over the variable")
    w.model = "claude-opus-5"
    check(w.first("--effort", "max")[0] == "high", "the cap of the model")
    r = w.run("--effort", "max")
    check(r.stdout.strip() == "done" and "this run works at high" in r.stderr, "no word about the cap: %r" % r)
    check("works at" not in w.run("--effort", "high").stderr, "a warning without a reason")
    check(w.first("--effort", "max", "--setting-sources", "project")[0] == "high", "a cap holds in a file that is left out")
    r = w.run("--effort", "much")
    check(r.returncode == 2 and "low, medium, high, xhigh or max" in r.stderr, "%r" % r)
    w.close()


def test_thinking_off():
    w = World({"alwaysThinkingEnabled": False}, model="claude-opus-5")
    off = {"type": "disabled"}
    check(w.first("--effort", "max")[:2] == ("high", off), "the setting; Opus 5 takes at most high then")
    check(w.first(MAX_THINKING_TOKENS="5000")[1] == OMIT, "the variable before the setting")
    w.settings({})
    check(w.first(MAX_THINKING_TOKENS="0")[1] == off, "MAX_THINKING_TOKENS=0")
    check(w.first(CLAUDE_CODE_DISABLE_THINKING="1")[1] is None, "CLAUDE_CODE_DISABLE_THINKING")
    w.model = "claude-opus-5-5"
    check(w.first(MAX_THINKING_TOKENS="0")[1] == OMIT, "this model always thinks")
    w.close()


def test_room_for_the_answer():
    w = World(model="claude-haiku-4-5")
    think, room = w.first(MAX_THINKING_TOKENS="99999")[1:]
    check(think["budget_tokens"] == room - 1 == 31999, "a large budget: %s of %s" % (think, room))
    think, room = w.first(CLAUDE_CODE_MAX_OUTPUT_TOKENS="10000")[1:]
    check((think["budget_tokens"], room) == (1808, 10000), "a small limit: %s of %s" % (think, room))
    think, room = w.first(CLAUDE_CODE_MAX_OUTPUT_TOKENS="1000")[1:]
    check((think, room) == (None, 1000), "no room to think: %s of %s" % (think, room))
    w.close()


def test_refused_once():
    """400 for a field: once more without it, and not again in that session."""
    for field, why, left in (("output_config", "output_config.effort: Extra inputs are not permitted", "thinking"),
                             ("thinking", "adaptive thinking is not supported on this model", "output_config")):
        w = World()
        w.refuse = {field: why}
        r = w.run(*ALLOW, calls=[READ, READ])
        check(r.returncode == 0 and r.stdout.strip().endswith("done"), "%s: %r" % (field, r))
        check([field in q for q in w.requests] == [True, False, False, False], "%s: %d requests" % (field, len(w.requests)))
        check(all(left in q for q in w.requests), field + ": the other field went too")
        w.close()
    w = World()
    w.refuse = {"max_tokens": "effort, thinking and everything else"}
    r = w.run()
    check(r.returncode != 0 and len(w.requests) <= 4, "refused for ever: %d requests" % len(w.requests))
    w.close()


def test_refused_blocks():
    w = World()
    w.refuse = {"blocks": "messages.1.content.0: Invalid `signature` in `thinking` block"}
    r = w.run(*ALLOW, calls=[READ])
    check(r.returncode == 0 and r.stdout.strip().endswith("done") and len(w.requests) == 3, "%r" % r)
    check("thinking" in w.requests[-1], "the field went as well")
    w.close()


def test_openai():
    w = World(model="gpt-5.1", provider="openai")
    check(w.first() == (None, None, 32000), "nobody chose a level")
    check(w.first("--effort", "low")[0] == "low", "--effort")
    check(w.first("--effort", "max")[0] == "high", "max is not a level there")
    w.model = "gpt-5.2"
    check(w.first("--effort", "max")[0] == "xhigh", "gpt-5.2 has xhigh")
    r = w.run(*ALLOW, calls=[READ])
    check(r.stdout.strip().endswith("done") and "Let me look" not in r.stdout, "reasoning in the answer: %r" % r)
    check("Let me look" not in json.dumps(w.requests), "reasoning was sent back")
    w.refuse = {"reasoning_effort": "Unrecognized request argument supplied: reasoning_effort"}
    r = w.run("--effort", "high", *ALLOW, calls=[READ])
    check(r.returncode == 0 and ["reasoning_effort" in q for q in w.requests] == [True, False, False], "%r" % r)
    w.model = "llama3"
    w.refuse = {}
    check(w.first() == (None, None, 8192), "another model as before")
    w.close()


def test_ultrathink():
    """In a script it is an instruction, the level stays."""
    w = World()
    check(w.first(prompt="ultrathink about it")[0] == "medium", "the level was raised in -p")
    check("deeper reasoning" in json.dumps(w.requests[0]["messages"]), "no word about it")
    w.first(prompt="think hard about it")
    check("deeper reasoning" not in json.dumps(w.requests[0]["messages"]), "think hard is plain text")
    w.first(prompt="ultrathink", CLAUDE_CODE_DISABLE_ULTRATHINK="1")
    check("deeper reasoning" not in json.dumps(w.requests[0]["messages"]), "turned off")
    w.close()


def test_commands_hooks_and_skills():
    out = "echo \"$CLAUDE_EFFORT\" >> "
    w = World()
    w.settings({"hooks": {"PreToolUse": [{"hooks": [{"type": "command", "command": out + w.top + "/hook; cat >> " + w.top + "/input"}]}]}})
    skill = w.home + "/.config/fdx/skills/deep/SKILL.md"
    os.makedirs(os.path.dirname(skill))
    with open(skill, "w") as f:
        f.write("---\ndescription: d\neffort: high\n---\nWork at ${CLAUDE_EFFORT}.\n")
    r = w.run(*ALLOW, "--effort", "low",
              calls=[("Bash", {"command": out + w.top + "/bash"}), ("Skill", {"skill": "deep"}), READ])
    check(r.returncode == 0, "%r" % r)
    with open(w.top + "/bash") as f:
        check(f.read() == "low\n", "the command")
    with open(w.top + "/hook") as f:
        check(f.read().split() == ["low", "low", "high"], "the hooks")
    with open(w.top + "/input") as f:
        check('"effort":{"level":"low"}' in f.read().replace(" ", ""), "the input of the hook")
    levels = [q["output_config"]["effort"] for q in w.requests]
    check(levels == ["low", "low", "high", "high"], "after the skill: %s" % levels)
    check("Work at high." in json.dumps(w.requests[-1]["messages"]), "${CLAUDE_EFFORT}")
    w.run("--continue", "--effort", "low")
    check(w.requests[0]["output_config"]["effort"] == "low", "the skill's level stayed")
    w.close()


def test_subagent():
    w = World()
    agent = ("Agent", {"description": "d", "prompt": "SUBTASK"})
    for env, want in (({}, "low"), ({"CLAUDE_CODE_SUBAGENT_EFFORT": "high"}, "high")):
        w.run("--effort", "low", *ALLOW, calls=[agent, ("TaskOutput", {"task_id": "", "timeout": 9000})], **env)
        sub = [q for q in w.requests if "SUBTASK" in json.dumps(q["messages"][0])]
        check(sub and sub[0]["output_config"]["effort"] == want, "%s: %d requests" % (env, len(sub)))
    w.close()


def main():
    if SERVE:
        stand_in = StandIn(int(sys.argv[2]))
        stand_in.calls = [READ]
        stand_in.srv.serve_forever()
    for name, test in list(globals().items()):
        if name.startswith("test_"):
            before = failed
            test()
            print(("ok   " if failed == before else "FAIL ") + name[5:], flush=True)
    if failed:
        sys.exit(1)
    print("THINKING TEST PASSED")


if __name__ == "__main__":
    main()
