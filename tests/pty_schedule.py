#!/usr/bin/env python3
"""Scheduled prompts in the terminal: CronCreate, /loop, /tasks.

    python3 tests/pty_schedule.py [name…]

The real binary, a stand-in model that calls the tool it is told to. One test
waits for the next minute."""
import json
import os
import re
import sys
import time

import pty_daily_use as day
from pty_daily_use import Model, World, user_texts


class Tools:
    """While it is there, `call: NAME JSON` makes the model call that tool."""

    def __enter__(self):
        self.plain = Model.do_POST

        def do_post(handler):
            body = json.loads(handler.rfile.read(int(handler.headers["Content-Length"])))
            Tools.offered = [t["function"]["name"] for t in body.get("tools", [])]
            messages = body["messages"]
            Model.requests.append(messages)
            last = messages[-1]
            handler.send_response(200)
            handler.send_header("Content-Type", "text/event-stream")
            handler.end_headers()
            m = re.search(r"call: (\w+) (.*)", last.get("content") or "")
            if last["role"] == "user" and m:
                handler.chunk({"role": "assistant", "tool_calls": [{"index": 0, "id": "c%d" % len(messages), "type": "function",
                               "function": {"name": m.group(1), "arguments": m.group(2)}}]}, "tool_calls")
            else:
                handler.chunk({"content": "ANSWER to " + (last.get("content") or "")[-60:]}, "stop")
            handler.wfile.write(b"data: [DONE]\n\n")
        Model.do_POST = do_post
        return self

    def __exit__(self, *args):
        Model.do_POST = self.plain


def ask(a, tool, **args):
    a.say("call: %s %s" % (tool, json.dumps(args)))


def sent(word):
    return [r for r in list(Model.requests) if word in (user_texts(r) or [""])[-1] and "scheduled task" in user_texts(r)[-1]]


def test_closed_window(w):
    """In the next minute, both windows are closed: the prompt comes in the session that was sent to the
    background, and in the other one when a window is there again. The model is told where it comes from."""
    os.makedirs(os.path.join(w.env["HOME"], ".claude"), exist_ok=True)
    with open(os.path.join(w.env["HOME"], ".claude", "settings.json"), "w") as f:
        json.dump({"permissions": {"deny": ["Read(./secret.png)"]}}, f)
    with open(os.path.join(w.proj, "secret.png"), "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + b"\0" * 100)
    a, b = w.app(), None
    first = a.new_session("hello")
    a.see("ANSWER to")
    assert {"CronCreate", "CronList", "CronDelete"} <= set(Tools.offered), Tools.offered
    t = time.localtime(time.time() + (120 if time.localtime().tm_sec > 30 else 60))
    cron = "%d %d * * *" % (t.tm_min, t.tm_hour)
    ask(a, "CronCreate", cron=cron, prompt="drink the TEA @secret.png", recurring=False)
    a.see("next run")
    a.gone("esc to interrupt")
    b = w.app()
    second = b.new_session("hello")
    b.see("ANSWER to")
    ask(b, "CronCreate", cron=cron, prompt="drink the COFFEE", recurring=False)
    b.see("next run")
    b.gone("esc to interrupt")
    a.say("/background")
    a.see("1 scheduled prompt goes on in the background")
    a.keys("\x03")
    a.keys("\x03")
    said = a.output_after_exit()
    assert "1 scheduled prompt of session %s goes on in the background" % first in said, said
    b.say("/exit")
    said = b.output_after_exit()
    assert "1 scheduled prompt of session %s stops now; fdx --resume %s brings it back." % (second, second) in said, said
    end = time.time() + 150
    while not sent("TEA"):
        assert time.time() < end, "the reminder did not come"
        time.sleep(0.5)
    said = user_texts(sent("TEA")[0])[-1]
    assert "did not type it now" in said, said
    assert "secret.png is not attached: a permission rule denies reading it" in said, said
    time.sleep(8)
    assert not sent("COFFEE"), "a prompt went out with no window attached"
    b = w.app("--resume", second)
    b.see("> drink the COFFEE")
    b.gone("esc to interrupt")
    ask(b, "CronList")
    b.see("0 scheduled prompts")
    assert len(sent("COFFEE")) == 1 and len(sent("TEA")) == 1
    b.gone("esc to interrupt")
    ask(b, "CronCreate", cron=cron, prompt="the CAKE", recurring=True)
    b.see("next run")
    b.gone("esc to interrupt")
    b.say("/clear")
    b.see("wait there")
    b.see("New conversation")


def test_loop(w):
    """/loop is a task of the session: listed and stopped in /tasks, there again after a restart."""
    a = w.app()
    sid = a.new_session("hello")
    a.see("ANSWER to")
    a.say("/loop 7m look at the build")
    a.see("Every 6 minutes (the nearest that a schedule can say): look at the build")
    a.say("/loop remind me every 2 hours")
    a.see("Every 2 hours: remind me")
    a.see("*/2 * * *")
    a.close()
    w.cli("session", "stop", sid)
    end = time.time() + 20
    while w.pids():                     # it is ending: nothing to attach to
        assert time.time() < end, "the session did not stop"
        time.sleep(0.1)
    b = w.app("--resume", sid)
    b.see("hello")
    b.say("/loop")
    b.see("look at the build")
    b.see("remind me")
    b.say("/tasks")
    b.keys("b")
    b.see("cron-")
    b.see("scheduled")
    b.keys("x")
    b.keys("y")
    b.gone("look at the build")
    b.see("remind me")
    b.keys("\x1b")
    b.keys("\x1b")
    b.say("/loop stop")
    b.see("1 loop stopped.")


def test_refusals(w):
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    ask(a, "CronCreate", cron="every day", prompt="x")
    a.see("with numbers, *, lists, ranges and steps")
    ask(a, "CronDelete", id="12345678")
    a.see("CronDelete: no scheduled task '12345678'")


def test_turned_off(w):
    w.env["CLAUDE_CODE_DISABLE_CRON"] = "1"
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    assert not [n for n in Tools.offered if n.startswith("Cron")], Tools.offered
    a.say("/loop 5m x")
    a.see("CLAUDE_CODE_DISABLE_CRON is set")


def main():
    want, bad = sys.argv[1:], 0
    for name, test in sorted(globals().items()):
        if not name.startswith("test_") or (want and name[5:] not in want):
            continue
        w = World()
        try:
            with Tools():
                test(w)
            print("ok   " + name[5:], flush=True)
        except AssertionError as e:
            bad += 1
            print("FAIL %s: %s" % (name[5:], e), flush=True)
        finally:
            w.close()
    print("SCHEDULE TEST " + ("FAILED" if bad else "PASSED"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
