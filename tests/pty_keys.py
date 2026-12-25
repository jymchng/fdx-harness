#!/usr/bin/env python3
"""fdx - PTY tests for the keys as Claude Code documents them, and for
keybindings.json.

  background_command  Ctrl+B: the turn goes on, the command too
  background_wait     ... and for an agent that is waited for: its result comes later
  send_now            Ctrl+X Ctrl+S: a command that runs goes to the background, the
                      queued message is read in the same turn
  send_now_writing    Ctrl+Enter: an answer that is being written ends
  send_now_idle       ... and with nothing at work it sends the draft
  kill_agents         Ctrl+X Ctrl+K twice stops the subagents
  agent_rows          the subagents below the prompt: down goes in, Enter opens, x stops
  editor              Ctrl+G opens the prompt in the editor, in the hub too
  hub_guard           the left arrow after a deletion asks for a second press
  file                keybindings.json counts at once: actions, null, chords, commands;
                      the old names of settings.json too; not that of a project
  keybindings_command /keybindings makes the file and opens it
  notify              a question and an answer reach a person who is away, once
  views               text selected by key, the ends of a list, pages of the conversation
"""
import io
import json
import os
import sys
import time

import pty_daily_use as day
from pty_daily_use import World, user_texts
from pty_trust import time_limit


class Delegating(day.Model):
    """`delegate: PROMPT` starts a subagent and waits for it, `leave: PROMPT` ends the turn at once."""

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        messages = json.loads(body)["messages"]
        last = messages[-1]
        text = last["content"] if isinstance(last.get("content"), str) else ""
        call = None
        if last["role"] == "user" and "delegate: " in text:
            call = ("Task", {"description": "slow", "prompt": text.split("delegate: ", 1)[1],
                             "subagent_type": "general-purpose"})
        elif last["role"] == "user" and text.startswith("leave: "):
            call = ("Task", {"description": "Look around", "prompt": text.split("leave: ", 1)[1],
                             "subagent_type": "general-purpose"})
        elif last["role"] == "tool" and text.startswith("spawned ") and "leave: " not in user_texts(messages)[-1]:
            call = ("TaskOutput", {"task_id": text.split()[1], "timeout": 60000})
        if not call:
            self.rfile = io.BytesIO(body)
            return super().do_POST()
        day.Model.requests.append(messages)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.chunk({"role": "assistant", "tool_calls": [{
            "index": 0, "id": "call_%d" % len(messages), "type": "function",
            "function": {"name": call[0], "arguments": json.dumps(call[1])}}]}, "tool_calls")
        self.wfile.write(b"data: [DONE]\n\n")


day.Model = Delegating
CTRL_ENTER = "\x1b[13;5u"


def start(w):
    """A session after its first answer, where commands need no question."""
    folder = os.path.join(w.env["HOME"], ".claude")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "settings.json"), "w") as f:
        json.dump({"permissions": {"allow": ["Bash"]}}, f)
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    return a


def bind(w, context, bindings, folder=None):
    folder = folder or os.path.join(w.env["HOME"], ".claude")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "keybindings.json"), "w") as f:
        json.dump({"bindings": [{"context": context, "bindings": bindings}]}, f)


def tool_texts():
    return [m["content"] for m in day.Model.requests[-1] if m["role"] == "tool"]


def editor(w, line):
    path = os.path.join(w.base, "editor.sh")
    with open(path, "w") as f:
        f.write("#!/bin/sh\nprintf '%s' >> \"$1\"\n" % line)
    os.chmod(path, 0o755)
    w.env.update(VISUAL="", EDITOR=path)


def test_background_command(w):
    a = start(w)
    made = os.path.join(w.base, "late")
    a.keys("\x02")
    a.see("Nothing is running that can go to the background")
    a.say("run: echo begun; sleep 7; echo late > " + made)
    a.see("esc to interrupt")
    a.pump(1.5)
    began = time.time()
    a.keys("\x02")
    a.see("Moved to the background")
    a.see("ANSWER to", 5)
    a.gone("esc to interrupt", 5)
    assert time.time() - began < 6 and not os.path.exists(made), a.text()
    told = tool_texts()[-1]
    assert "moved this command to the background" in told and "proc-" in told and "begun" in told, told
    a.see("1 shell · ↓ to manage")
    a.keys("\x1b[B")
    a.see("❯ 1 shell")
    a.keys("\r")
    a.see("Shell details")              # the only one: at once
    a.see("sleep 7")
    a.see("begun")
    a.keys("\x1b[D")
    a.see("Running")
    a.see("x to stop")
    a.until("the command going on to its end", lambda: os.path.exists(made))
    # its end begins a turn of its own, once
    a.until("the end at the model", lambda: any("has ended with exit code 0" in t for t in user_texts(day.Model.requests[-1])), 15)
    seen = len(day.Model.requests)
    a.keys("\x1b")
    a.keys("\x1b")
    a.see("Background command")
    a.pump(3)
    assert len(day.Model.requests) == seen, a.text()


def test_background_wait(w):
    a = start(w)
    a.say("delegate: run: sleep 6; echo again: echo grown")
    a.see("Waiting for subagent", 20)
    a.pump(1)
    a.keys("\x02")
    a.see("Moved to the background")
    a.gone("Waiting for subagent")
    a.until("the end of the wait", lambda: any("moved it to the background" in t for t in tool_texts()), 5)
    a.see("ANSWER to", 5)
    # its report begins a turn of its own
    a.until("the report at the model", lambda: "grown" in user_texts(day.Model.requests[-1])[-1], 25)


def test_send_now(w):
    a = start(w)
    a.say("run: sleep 50")
    a.see("esc to interrupt")
    a.pump(1)
    before = len(day.Model.requests)
    a.say("the first PEAR")
    a.keys("the draft PLUM")
    a.keys("\x18\x13")
    a.until("both messages at the model", lambda: any(
        "the first PEAR" in t for t in user_texts(day.Model.requests[-1])) and "the draft PLUM" in user_texts(day.Model.requests[-1])[-1], 10)
    a.gone("esc to interrupt")
    assert "moved this command to the background" in tool_texts()[-1], tool_texts()
    assert "Interrupted" not in a.text() and len(day.Model.requests) > before, a.text()
    a.say("/tasks")
    a.see("sleep 50")
    a.keys("x")
    a.see("stopped")
    a.keys("\x1b")
    a.gone("to manage")


def test_send_now_writing(w):
    a = start(w)
    a.say("one, slowly")
    a.see("part 3")
    a.say("two PEAR")
    a.pump(1)
    assert "two PEAR" not in user_texts(day.Model.requests[-1])[-1]
    a.keys(CTRL_ENTER)
    a.see("ANSWER to two PEAR", 8)
    assert "part 60" not in a.text(), a.text()


def test_send_now_idle(w):
    a = start(w)
    a.keys("a PLUM" + CTRL_ENTER)
    a.see("ANSWER to a PLUM")
    a.gone("esc to interrupt")
    a.keys("a FIG\x18\x13")
    a.see("ANSWER to a FIG")
    a.keys("a DATE\x18\r")
    a.see("ANSWER to a DATE")


def test_kill_agents(w):
    a = start(w)
    a.keys("\x18\x0b")
    a.see("No subagent is running")
    a.say("/subtask run: sleep 50")
    a.pump(2)
    a.keys("\x18\x0b")
    a.see("again to stop 1 subagent")
    a.pump(3.2)                         # too late: that was the first press again
    a.keys("\x18\x0b")
    a.pump(0.5)
    assert "subagent stopped" not in a.text(), a.text()
    a.keys("\x18\x0b")
    a.see("1 subagent stopped")


def test_agent_rows(w):
    a = start(w)
    assert "to manage" not in a.text(), a.text()
    a.say("/subtask run: sleep 50")
    a.see("↓ to manage", 10)
    a.see("● main")
    a.see("◯ ")
    a.pump(1)
    before = a.text()
    a.pump(2.5)                         # its seconds count on while nothing else moves
    assert a.text() != before, before
    a.keys("\x1b[B")
    a.see("x to stop")
    a.keys("\r")
    a.see("read-only")
    a.keys("\x1b")
    a.see("↓ to manage")
    a.keys("\x1b[B\x1b[A")               # main
    a.see("❯ ● main")
    a.keys("a FIG")                      # any other key is the prompt's
    a.see("a FIG")
    a.keys("\x15\x1b[B")
    a.see("x to stop")
    a.keys("x")
    a.see("stopped · ")
    a.see("x to remove")
    a.keys("x")
    a.gone("● main")
    a.say("still a PEAR")
    a.see("ANSWER to still a PEAR")
    a.say("/subtask say a word")
    a.see("/tasks to see subagents", 15)
    a.gone("● main")


def test_agent_result(w):
    """The result of a subagent that nobody waits for comes to the model by itself, once."""
    a = start(w)
    a.say("leave: say a QUINCE")
    a.see('Agent "Look around" completed', 20)

    def told():
        return [m for m in day.Model.requests if any("subagents in the background have ended" in t for t in user_texts(m))]
    a.until("the result at the model", lambda: told(), 10)
    assert any("result: ANSWER to say a QUINCE" in t for t in user_texts(told()[0])), user_texts(told()[0])
    a.gone("esc to interrupt")
    seen = len(day.Model.requests)
    a.pump(3)
    assert len(day.Model.requests) == seen, "it came twice"
    a.say("delegate: say a MANGO")       # one that the model waits for is not told again
    a.pump(6)
    assert a.text().count("completed") == 1, a.text()


def test_editor(w):
    editor(w, " and a PLUM")
    a = start(w)
    a.keys("a PEAR\x07")
    a.see("a PEAR and a PLUM")
    a.keys("\r")
    a.see("ANSWER to a PEAR and a PLUM")
    a.gone("esc to interrupt")
    a.keys("\x1b[D")
    a.see("a new session")
    a.keys("\x07")
    a.see("and a PLUM")
    a.see("enter to create")


def test_hub_guard(w):
    a = start(w)
    a.keys("x\x7f\x1b[D")
    a.see("again to open agents")
    a.keys("\x1b[D")
    assert "a new session" not in a.text(), a.text()
    a.pump(1)
    a.keys("\x1b[D")
    a.see("a new session")
    a.keys("\x1b")
    a.gone("a new session")
    a.pump(2.1)
    a.keys("\x1b[D")
    a.see("a new session")


def test_file(w):
    own = os.path.join(w.env["HOME"], ".config/fdx")
    os.makedirs(own, exist_ok=True)
    with open(os.path.join(own, "settings.json"), "w") as f:
        json.dump({"keybindings": {"hub": "alt+h", "transcript": "ctrl+y"}}, f)
    a = start(w)
    bind(w, "Chat", {"ctrl+t": "chat:undo", "x": "chat:undo"}, os.path.join(w.proj, ".claude"))
    a.keys("a fox")
    a.see("a fox")
    a.keys("\x15")
    bind(w, "Chat", {"ctrl+k": "chat:stash", "ctrl+s": None, "meta+g": "command:status",
                     "ctrl+q ctrl+q": "chat:submit"})
    a.keys("a PEAR\x13")
    a.pump(0.3)
    assert "Prompt stashed" not in a.text(), a.text()
    a.keys("\x0b")
    a.see("Prompt stashed")
    a.keys("\x0b\x11")
    a.pump(3.4)
    a.see("Key sequence cancelled")
    assert "ANSWER to a PEAR" not in a.text()
    a.keys("\x11\x11")
    a.see("ANSWER to a PEAR")
    a.gone("esc to interrupt")
    a.keys("a draft\x1bg")
    a.see("Session kind")
    a.keys("\x1b")                          # the dialog stood in place of the prompt
    a.see("a draft")
    a.keys("\x15")
    bind(w, "Chat", {})
    a.keys("again")
    a.pump(0.2)
    a.keys("\x13")
    a.until("the old key at work", lambda: a.text().count("Prompt stashed") == 2)
    a.keys("\x1bh")
    a.see("a new session")


def test_keybindings_command(w):
    editor(w, " ")
    a = start(w)
    a.say("/keybindings")
    path = os.path.join(w.env["HOME"], ".claude", "keybindings.json")
    a.see("Made")
    with open(path) as f:
        assert json.load(f)["bindings"][0]["context"] == "Chat"
    a.say("/keybindings")
    a.see("Opened")


def test_views(w):
    a = start(w)
    # selecting: Shift and the arrows, copied with Ctrl+Shift+C
    a.keys("\x1bv\x1b[1;2B\x1b[1;2F\x1b[99;6u")
    a.see("selection")
    a.keys("/theme\r")
    a.see("Choose the text style")
    first = a.text()
    a.keys("\x1b[F")
    a.until("another part of the list", lambda: a.text() != first)
    a.keys("\x1b[H")
    a.until("the top again", lambda: a.text() == first)
    a.keys("\x1b")
    a.gone("Choose the text style")
    # half of what is shown, and with a binding all of it
    bind(w, "Scroll", {"meta+u": "scroll:fullPageUp"})
    for i in range(8):
        a.say("number %d column" % i)
        a.see("number %d column" % i)
        a.until("the answer", lambda: "row8" in a.text().split("number %d column" % i)[-1])
        a.gone("esc to interrupt")

    def top():
        """The first prompt on the screen."""
        return int(a.text().split("number ")[1].split()[0])
    last = top()
    assert last >= 5, a.text()
    a.keys("\x1b[5~")
    half = top()
    assert half < last, a.text()
    a.keys("\x1b[6~")
    a.until("the end again", lambda: top() == last)
    a.keys("\x1bu")
    assert top() < half, a.text()


def test_notify(w):
    folder = os.path.join(w.env["HOME"], ".claude")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "settings.json"), "w") as f:
        json.dump({"preferredNotifChannel": "ghostty"}, f)
    w.env.pop("TMUX", None)
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    ended = time.time()
    asks = b"\x1b]777;notify;fdx;fdx needs your permission to use Bash\x07"
    waits = b"\x1b]777;notify;fdx;fdx is waiting for your input\x07"
    assert b"\x1b[?1004h" in a.raw
    a.until("a word about the answer", lambda: waits in a.raw, 75)
    assert time.time() - ended > 55, time.time() - ended
    a.keys("\x1b[I")                       # the person is there
    a.say("run: rm x")
    a.see("Do you want to proceed?")
    a.pump(8)
    assert asks not in a.raw, "told a person who is there"
    a.keys("\x1b[O")
    a.pump(4)
    assert asks not in a.raw, "too early"
    a.until("a word about the question", lambda: asks in a.raw, 6)
    a.pump(3)
    assert a.raw.count(asks) == 1 and a.raw.count(waits) == 1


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
    print("KEY TESTS PASSED")
