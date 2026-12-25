#!/usr/bin/env python3
"""fdx - /goal: the session goes on until another model says that the goal is met.

The person, the terminal and the stand-in model come from pty_daily_use.py, the
model that judges from hooks_events.py. `pty_goal.py NAME...` runs only these.
"""
import json
import os
import signal
import subprocess
import sys

import pty_daily_use as day
from hooks_events import BASH, Judge, ask
from pty_daily_use import Model, user_texts
from pty_trust import time_limit

NOT_YET = '{"ok": false, "reason": "no proof yet"}'


def settings(w, **values):
    path = os.path.join(w.env["HOME"], ".config/fdx/settings.json")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump(values, f)


def test_print(w):
    """fdx -p "/goal ..." is one run, and the judge sees the results of tools"""
    with Judge(NOT_YET, NOT_YET, '{"ok": true, "reason": "shown"}') as j:
        r = ask(w, "/goal run: echo PRO''OF", *BASH)
    assert len(j.asked) == 3, len(j.asked)
    first = j.asked[0]["messages"][-1]["content"]
    assert "<condition>\nrun: echo PRO''OF\n</condition>" in first and "[tool result]" in first and "PROOF" in first, first
    assert "tools" not in j.asked[0]
    turns = [m for m in Model.requests if m[-1]["role"] == "user"]
    assert len(turns) == 3 and "no proof yet" in user_texts(turns[1])[-1], turns
    assert "ANSWER to" in r.stdout and "not met" not in r.stdout, r.stdout


def test_ways_to_end(w):
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.say("/goal")
    a.see("No goal set")
    for answer, note, status in (
            ('{"ok": true, "reason": "all of it is shown"}', "Goal achieved", "Goal achieved: ship it"),
            ('{"ok": true, "limit": true, "reason": "20 turns"}', "Goal ended by its own stop rule", "stop rule: ship it"),
            ('{"ok": false, "impossible": true, "reason": "no such file"}', "it cannot be met", "it could not be met: ship it")):
        a.say("/clear")
        a.gone("ANSWER to")
        with Judge(NOT_YET, answer) as j:
            a.say("/goal ship it")
            a.see("Goal not met yet")
            a.see(note)
            assert len(j.asked) == 2
        a.gone("esc to interrupt")
        a.gone("/goal active")
        a.say("/goal")
        a.see(status)
        a.see("2 turns checked")


def test_only_talk(w):
    """turns without a tool end, the goal stays: over the next message, and over the end of the session"""
    w.env["CLAUDE_CODE_STOP_HOOK_BLOCK_CAP"] = "2"
    a = w.app()
    sid = a.new_session("hello")
    a.see("ANSWER to hello")
    with Judge(*[NOT_YET] * 9) as j:
        a.say("/goal ship it")
        a.see("used no tool")
        a.gone("esc to interrupt")
        a.see("◎ /goal active")
        assert len(j.asked) == 2, len(j.asked)
        a.say("second one")
        a.until("two more", lambda: len(j.asked) == 4)
        a.gone("esc to interrupt")
    a.close()
    os.kill(w.pids()[sid], signal.SIGTERM)
    for _ in range(50):
        if sid not in w.pids():
            break
        day.time.sleep(.1)
    b = w.app("--resume", sid)
    b.see("◎ /goal active")
    b.say("/goal")
    b.see("Goal active: ship it")
    assert "checked" not in b.text().rsplit("Goal active", 1)[1], b.text()       # counts begin again
    with Judge('{"ok": true}') as j:
        b.say("third one")
        b.see("Goal achieved")
    b.say("/goal another")
    b.see("◎ /goal active")
    b.say("/goal cancel")
    b.see("Goal cleared: another")
    b.gone("◎ /goal active")


def test_failures(w):
    plain = Model.do_POST

    def failing(status, message):
        def post(self):
            body = json.dumps({"error": {"message": message}}).encode()
            self.rfile.read(int(self.headers["Content-Length"]))
            self.send_response(status)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Retry-After", "0")
            self.end_headers()
            self.wfile.write(body)
        return post
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    try:
        for status, message, note, stays in ((401, "bad key", "unrecoverable error (authentication failed)", False),
                                             (429, "slow down", "Goal paused (rate limit)", True),
                                             (500, "broken", "the next try is in 30 seconds", True)):
            Model.do_POST = failing(status, message)
            a.say("/goal ship it")
            a.see(note, 30)
            a.gone("esc to interrupt")
            if stays:
                a.see("◎ /goal active")
            else:
                a.gone("/goal active")
    finally:
        Model.do_POST = plain


def test_refused(w):
    settings(w, disableAllHooks=True)
    r = ask(w, "/goal ship it", check=False)
    assert r.returncode and "disableAllHooks" in r.stderr and not Model.requests, r
    settings(w)
    r = ask(w, "/goal " + "x" * 4001, check=False)
    assert r.returncode and "4001 characters" in r.stderr and not Model.requests, r


def test_background(w):
    """no question to the judge while a command runs in the background"""
    a = w.app("--permission-mode", "bypassPermissions")
    a.new_session("hello")
    a.see("ANSWER to hello")
    plain = Model.do_POST

    def post(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        last = json.loads(body)["messages"][-1]
        if last["role"] == "user" and "detached" in str(last["content"]):
            Model.requests.append(json.loads(body)["messages"])
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            args = json.dumps({"command": "sleep 4", "run_in_background": True})
            self.chunk({"role": "assistant", "tool_calls": [{"index": 0, "id": "c1", "type": "function", "function": {
                "name": "Bash", "arguments": args}}]}, "tool_calls")
            self.wfile.write(b"data: [DONE]\n\n")
            return
        import io
        self.rfile = io.BytesIO(body)
        plain(self)
    Model.do_POST = post
    try:
        with Judge('{"ok": true}') as j:
            a.say("/goal a detached one")
            a.gone("esc to interrupt")
            a.see("◎ /goal active")
            assert not j.asked, j.asked
            a.see("Goal achieved", 25)          # its end starts a turn, and that is checked
            assert len(j.asked) == 1
    finally:
        Model.do_POST = plain


def test_real_count(w):
    """what the provider counted decides about compaction, when it is more than the estimate"""
    config = os.path.join(w.base, "config.toml")
    with open(config, "w") as f:
        f.write("[agent]\ncontext_window = 16000\n")
    w.env["FDX_CONFIG"] = config
    plain = Model.do_POST

    def post(self):
        messages = json.loads(self.rfile.read(int(self.headers["Content-Length"])))["messages"]
        Model.requests.append(messages)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.chunk({"content": "fine"}, "stop")
        self.wfile.write(b'data: {"choices": [], "usage": {"prompt_tokens": 25000, "completion_tokens": 1}}\n\ndata: [DONE]\n\n')
    Model.do_POST = post
    try:
        lines = "".join(json.dumps({"type": "user", "message": {"role": "user", "content": "%d " % i + "word " * 1400}}) + "\n"
                        for i in range(3))
        r = subprocess.run([day.BIN, "-p", "--input-format", "stream-json", "--output-format", "stream-json"], input=lines,
                           env=w.env, cwd=w.proj, capture_output=True, text=True, timeout=60)
        assert r.returncode == 0, r
        assert len(Model.requests) > 3, "no compaction: %d requests" % len(Model.requests)
    finally:
        Model.do_POST = plain


if __name__ == "__main__":
    wanted = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (wanted and name[5:] not in wanted):
            continue
        world = day.World()
        time_limit(150, name[5:])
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
    print("GOAL TEST PASSED")
