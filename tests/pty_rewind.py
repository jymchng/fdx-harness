#!/usr/bin/env python3
"""fdx - PTY tests of the rewind menu: /rewind, /undo, Esc Esc.

The person, the terminal and the stand-in model come from pty_daily_use.py;
here `put: FILE TEXT` makes the model write that file.
"""
import io
import json
import os
import sys

import pty_daily_use as day
from pty_trust import time_limit

UP, DOWN, ENTER, ESC = "\x1b[A", "\x1b[B", "\r", "\x1b"


class Model(day.Model):
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        messages = json.loads(body)["messages"]
        last = messages[-1]
        text = str(last.get("content") or "")
        if last["role"] == "user" and "put: " in text:
            day.Model.requests.append(messages)
            name, words = text.rsplit("put: ", 1)[1].split("\n")[0].split(" ", 1)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            call = {"index": 0, "id": "call_9", "type": "function", "function": {
                "name": "Write", "arguments": json.dumps({"file_path": name, "content": words})}}
            self.chunk({"role": "assistant", "tool_calls": [call]}, "tool_calls")
            self.wfile.write(b"data: [DONE]\n\n")
            return
        self.rfile = io.BytesIO(body)
        super().do_POST()


class World(day.World):
    def __init__(self):
        super().__init__()
        self.server.RequestHandlerClass = Model

    def read(self, name):
        path = os.path.join(self.proj, name)
        return open(path).read() if os.path.exists(path) else None

    def write(self, name, text):
        with open(os.path.join(self.proj, name), "w") as f:
            f.write(text)


def turn(a, words, answer=None):
    a.say(words)
    a.see(answer or "ANSWER to " + words)
    a.gone("esc to interrupt")


def start(w):
    """alpha, then two turns that write one.txt; two.txt is new in the second"""
    a = w.app()
    a.new_session("remember alpha")
    a.see("ANSWER to remember alpha")
    a.gone("esc to interrupt")
    a.keys("\x1b[Z")
    a.see("accept edits on")
    for words, there in (("put: one.txt first", ("one.txt", "first")),
                         ("put: two.txt second", ("two.txt", "second"))):
        a.say(words)
        a.until(there[0], lambda: w.read(there[0]) == there[1])
        a.see("ANSWER to")
        a.gone("esc to interrupt")
    turn(a, "the last words")
    return a


def last_request(needle):
    return json.dumps([m for m in day.Model.requests if needle in str(m[-1].get("content"))][-1])


def test_undo(w):
    """the first use of /undo shows the menu and changes nothing"""
    a = start(w)
    a.say("/undo")
    a.see("Rewind")
    a.see("1 file changed")
    a.see("No code changes")
    assert (w.read("one.txt"), w.read("two.txt")) == ("first", "second")
    a.keys(DOWN)
    a.keys(ENTER)
    a.see("two.txt  is deleted: it was new")
    a.see("1. Restore code and conversation")
    a.see("6. Never mind")
    assert w.read("two.txt") == "second"
    a.keys("6")
    a.gone("Never mind")
    a.keys(ESC)
    a.see("the last words")
    assert (w.read("one.txt"), w.read("two.txt")) == ("first", "second")


def test_edited_twice(w):
    """a file edited in two turns goes back to what it was between them"""
    a = start(w)
    a.say("put: one.txt third")
    a.until("third", lambda: w.read("one.txt") == "third")
    a.see("ANSWER to")
    a.gone("esc to interrupt")
    a.say("/rewind")
    a.see("1 file changed")
    a.keys(ENTER)
    a.see("1. Restore code and conversation")
    a.keys("1")
    a.see("estored")
    a.until("first", lambda: w.read("one.txt") == "first")
    assert w.read("two.txt") == "second"


def test_code_and_conversation(w):
    a = start(w)
    a.say("/rewind")
    a.see("1 file changed")
    a.keys(DOWN)
    a.keys(DOWN)
    a.keys(ENTER)
    a.see("one.txt")
    a.keys("3")                         # only the code
    a.see("Restored the code (2 files)")
    assert (w.read("one.txt"), w.read("two.txt")) == (None, None)
    a.see("the last words")
    turn(a, "still there")
    assert "the last words" in last_request("still there")
    a.say("/rewind")
    a.see("No code changes")
    for _ in range(3):
        a.keys(DOWN)
    a.keys(ENTER)
    a.see("No file changed since")
    a.see("1. Restore conversation")
    a.keys("1")
    a.see("Restored the conversation; the files stay as they are.")
    a.see("❯ put: one.txt first")       # back in the input
    a.gone("the last words")
    a.keys("\x15")
    turn(a, "what now")
    assert "alpha" in last_request("what now") and "last words" not in last_request("what now")


def test_outside(w):
    """what somebody else changed is named before, and left alone"""
    a = start(w)
    w.write("one.txt", "my own words")
    a.say("/rewind")
    a.see("1 file changed")
    a.keys(DOWN)
    a.keys(DOWN)
    a.keys(ENTER)
    a.see("Left alone:")
    a.see("one.txt (changed outside of fdx)")
    a.see("Restoring code changes:")
    a.keys(ENTER)
    a.see("Restored the code and the conversation (1 file), but left 1 file alone")
    assert (w.read("one.txt"), w.read("two.txt")) == ("my own words", None)


def test_summaries(w):
    a = start(w)
    turn(a, "one more")
    a.say("/rewind")
    a.see("Rewind")
    a.keys(DOWN)
    a.keys(ENTER)                       # "the last words"
    a.see("Summarize from here")
    a.see("2. Summarize from here  add context (optional)")
    a.keys(DOWN)
    a.keys("only 2 names")
    a.see("only 2 names")
    a.keys(ENTER)
    a.see("Summarized conversation (ctrl+o to see the summary).")
    assert "Focus for the summary: only 2 names" in last_request("Focus for the summary")
    a.see("❯ the last words")
    a.keys("\x15")
    turn(a, "after that")
    asked = last_request("after that")
    assert "remember alpha" in asked and "one more" not in asked, asked
    assert "Summary of the part of our conversation that came next" in asked
    a.say("/rewind")
    a.see("Rewind")
    a.keys(ENTER)
    a.see("3. Summarize up to here")
    a.keys("3")
    a.see("Summarized conversation up to the prompt you chose")
    turn(a, "at the end")
    asked = last_request("at the end")
    assert "remember alpha" not in asked and "after that" in asked, asked


def test_which_prompt(w):
    """notices of the terminal do not shift the prompts"""
    a = start(w)
    a.say("/undo")
    a.see("1 file changed")
    a.keys(ESC)
    a.see("the last words")
    for _ in range(3):
        a.say("/doctor")
    turn(a, "one after the notices")
    a.say("/rewind")
    a.see("Rewind")
    a.keys(ENTER)
    a.see("Restore conversation")
    a.keys("1")
    a.see("Restored the conversation")
    a.see("❯ one after the notices")
    a.keys("\x15")
    turn(a, "who am I")
    assert "the last words" in last_request("who am I")
    assert "after the notices" not in last_request("who am I")


def test_previous_session(w):
    a = start(w)
    a.say("/clear")
    a.see("New conversation")
    a.say("/rewind")
    a.see("/resume  (previous session)")
    a.keys(ENTER)
    a.see("the last words")
    a.say("/rewind")
    a.see("No code restore")            # the files are known while a session runs
    assert "previous session" not in a.text()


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
    print("REWIND TEST PASSED")
