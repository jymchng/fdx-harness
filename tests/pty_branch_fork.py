#!/usr/bin/env python3
"""fdx - PTY tests of /plan, /branch, /fork and --fork-session.

The person, the terminal and the stand-in model come from pty_daily_use.py;
here `plan: TEXT` makes the model present TEXT as its plan.
"""
import io
import json
import os
import sys

import pty_daily_use as day
from pty_daily_use import CARD, user_texts
from pty_trust import time_limit


class Model(day.Model):
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        messages = json.loads(body)["messages"]
        last = messages[-1]
        text = last.get("content") or ""
        if last["role"] == "user" and "plan: " in text:
            day.Model.requests.append(messages)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            call = {"index": 0, "id": "call_9", "type": "function", "function": {
                "name": "ExitPlanMode",
                "arguments": json.dumps({"plan": text.rsplit("plan: ", 1)[1].split("\n")[0]})}}
            self.chunk({"role": "assistant", "tool_calls": [call]}, "tool_calls")
            self.wfile.write(b"data: [DONE]\n\n")
            return
        self.rfile = io.BytesIO(body)
        super().do_POST()


class World(day.World):
    def __init__(self):
        super().__init__()
        self.server.RequestHandlerClass = Model

    def conversation(self, *words):
        a = self.app()
        sid = a.new_session(words[0])
        a.see("ANSWER to " + words[0])
        for w in words[1:]:
            a.say(w)
            a.see("ANSWER to " + w)
        a.gone("esc to interrupt")
        return a, sid

    def other(self, *known):
        found = [s for s in self.pids() if s not in known]
        assert len(found) == 1, (found, known)
        return found[0]

    def print_mode(self, *args):
        import subprocess
        r = subprocess.run([day.BIN, "-p"] + list(args), env=self.env, cwd=self.proj,
                           stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
        assert r.returncode == 0, r.stderr
        return r.stdout


def flat(messages):
    return json.dumps(messages)


def said(needle):
    """The requests whose last message has needle."""
    return [m for m in day.Model.requests if needle in str(m[-1].get("content"))]


def test_branch(w):
    a, sid = w.conversation("remember alpha")
    a.say("/branch another way")
    a.see('Branched: you are in "another way"')
    copy = w.other(sid)
    assert copy in a.text() and "The original is " + sid in a.text(), a.text()
    a.say("only in the copy")
    a.see("ANSWER to only in the copy")
    assert "remember alpha" in flat(said("only in the copy")[0])
    # without a name: the title, else the first prompt (test_after_compaction);
    # a second copy gets a number
    a.say("/branch")
    a.see('in "another way (branch)"')
    a.say("/branch")
    a.see('in "another way (branch 2)"')
    a.say("/resume")
    a.see("remember alpha")
    a.see("another way (branch 2)")
    a.keys("\x1b")
    a.close()
    w.cli("session", "stop", sid)
    w.print_mode("--resume", sid, "back in the original")
    assert "only in the copy" not in flat(said("back in the original")[0])
    w.print_mode("--resume", "another way", "back in the copy")
    assert "only in the copy" in flat(said("back in the copy")[0])


def test_nothing_to_copy(w):
    a = w.app("/branch")
    a.see("No conversation to branch.")
    a.say("/fork go")
    a.see("No conversation to fork.")
    assert len(w.pids()) == 1


def test_fork(w):
    a, sid = w.conversation("remember alpha")
    a.say("/fork look at beta")
    a.see("Session running")
    copy = w.other(sid)
    assert "fdx session attach " + copy in a.text() and "look at beta (fork)" in a.text(), a.text()
    a.until("the prompt of the copy", lambda: said("look at beta"))
    assert "remember alpha" in flat(said("look at beta")[0])
    a.pump(1)
    assert "ANSWER to look at beta" not in a.text(), "it belongs to the copy"
    a.say("still here")
    a.see("ANSWER to still here")
    assert "look at beta" not in flat(said("still here")[0])
    a.say("/fork")
    a.see("Session waits for a prompt")
    waits = w.other(sid, copy)
    n = len(day.Model.requests)
    a.pump(1)
    assert len(day.Model.requests) == n, "nobody gave it a prompt"
    a.close()
    b = w.app("session", "attach", waits)
    b.see("ANSWER to still here")
    b.say("now you")
    b.see("ANSWER to now you")


def test_during_a_turn(w):
    """The turn, its command and its question stay with the original."""
    a, sid = w.conversation("remember alpha")
    a.say("run: touch asked && echo done")
    a.see(CARD)
    a.close()
    b = w.app("--resume", sid, "--fork-session", "meanwhile")
    b.see("ANSWER to meanwhile")
    assert CARD not in b.text()
    b.close()
    w.cli("session", "stop", w.other(sid))
    c = w.app("session", "attach", sid)
    c.see(CARD)
    c.keys("\r")
    c.gone(CARD)
    c.gone("esc to interrupt")
    c.say("slowly now")
    c.see("part 2")
    c.say("/fork in the copy")
    c.see("Session running")
    copy = w.other(sid)
    c.until("the prompt of the copy", lambda: said("in the copy"))
    sent = flat(said("in the copy")[0])
    assert "slowly now" in sent and "part 1" in sent, sent
    before = c.text()
    c.until("the turn going on", lambda: c.text() != before and "part " in c.text())
    assert "esc to interrupt" in c.text()
    c.say("/branch aside")
    c.see('in "aside"')
    c.see("it goes on with its turn")
    c.pump(1)
    assert "esc to interrupt" not in c.text(), "the copy has no turn"
    c.say("and here")
    c.see("ANSWER to and here")
    assert len(w.pids()) == 3 and copy in w.pids()
    day.Model.release.set()


def test_after_compaction(w):
    a, sid = w.conversation("remember alpha", "two", "three", "four", "five", "six")
    a.say("/compact")
    a.see("Compacted")
    a.say("/branch")
    a.see('in "remember alpha (branch)"')
    a.say("after it")
    a.see("ANSWER to after it")
    sent = said("after it")[0]
    a.say("/rewind")
    a.see("six")
    a.close()
    b = w.app("session", "attach", sid)
    b.say("in the original")
    b.see("ANSWER to in the original")
    same = said("in the original")[0]
    assert flat(sent[1:3]) == flat(same[1:3]), (sent[1:3], same[1:3])
    assert "after it" not in flat(same)


def test_permissions(w):
    """A yes for the whole session goes with /branch and /fork, not with
    --fork-session; so do the mode and the added folders."""
    extra = os.path.join(w.base, "extra")
    os.mkdir(extra)
    a, sid = w.conversation("remember alpha")
    a.say("/add-dir " + extra)
    a.see("extra")
    command = "run: mktemp -p . made.XXXXXX"
    made = lambda: len([f for f in os.listdir(w.proj) if f.startswith("made.")])
    a.say(command)
    a.see(CARD)
    a.keys("\x1b[B")
    a.keys("\r")
    a.gone(CARD)
    a.gone("esc to interrupt")
    assert made() == 1
    a.say("/fork " + command)
    a.until("the command of the fork", lambda: made() == 2)
    a.say("/branch")
    a.see("Branched")
    a.say("/add-dir")
    a.see(extra)
    a.say(command)
    a.until("the command of the branch", lambda: made() == 3)
    a.say("/permissions mode acceptEdits")
    a.see("Permission mode set to")
    a.say("/branch last")
    a.see('in "last"')
    a.say("/permissions mode")
    a.see("Permission mode: accept")
    a.close()
    b = w.app("--resume", sid, "--fork-session", command)
    b.see(CARD)
    assert made() == 3


def test_plan(w):
    editor = os.path.join(w.base, "editor")
    with open(editor, "w") as f:
        f.write("#!/bin/sh\ncp \"$1\" %s/opened\necho and test it >> \"$1\"\n" % w.base)
    os.chmod(editor, 0o700)
    w.env["VISUAL"] = editor
    a, sid = w.conversation("hello")
    a.say("/plan open")
    a.see("There is no plan in this conversation yet")
    a.see("plan mode on")
    a.say("/plan")
    a.see("already on")
    a.say("/plan plan: paint it green")          # it is on already
    a.see("paint it green")
    a.keys("\x1b[B\x1b[B\x1b[B\x1b[B\r")         # keep planning
    a.gone("esc to interrupt")
    a.say("/branch")
    a.see("Branched")
    a.say("/plan open")
    a.see("The changed plan is in the prompt")
    with open(os.path.join(w.base, "opened")) as f:
        assert f.read().strip() == "paint it green"
    a.keys("\r")
    a.until("the changed plan", lambda: said("and test it"))
    assert "paint it green" in str(said("and test it")[0][-1]["content"])
    w.env["VISUAL"] = "/nowhere/editor"
    a.close()
    b = w.app("session", "attach", sid)
    b.say("/plan open")
    b.see("exited with an error")
    b.keys("\x1b[Z")
    b.gone("plan mode on")
    b.say("/plan what is here?")
    b.see("ANSWER to what is here?")
    b.see("plan mode on")
    assert "plan mode" in flat(said("what is here?")[0]).lower()


if __name__ == "__main__":
    wanted = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (wanted and name[5:] not in wanted):
            continue
        world = World()
        time_limit(120, name[5:])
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
    print("BRANCH AND FORK TEST PASSED")
