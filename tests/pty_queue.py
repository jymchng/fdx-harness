#!/usr/bin/env python3
"""fdx - PTY tests for messages that wait while the agent works, and for Up,
which takes them back into the input.

  edit            all of them come back, a line each, ahead of the draft; sent
                  again they are one message, and nothing of the old ones goes out
  dropped         ... or never, when the input is cleared; the history has them
  read            a message that the agent has read cannot be taken back, and the
                  answer stands below it
  command         a /command is not joined with a message: it comes back alone
  shell_draft     a draft that is a shell command stays as it is
  attachments     a pasted text and a picture come back, in another terminal too
  slow_line       a connection that swallows the answer loses no message
  restart         a message that was taken back is not in the saved conversation
  race            taken while the agent reads: edited or sent, never both, never lost
  roles           somebody who only looks on takes nothing
"""
import base64
import json
import os
import socket
import struct
import sys
import time

import pty_daily_use as day
from pty_daily_use import Model, World, go_between, user_texts
from pty_trust import time_limit

UP = "\x1b[A"
HINT = "Press up to edit queued messages"
NOTE = "Queued · ctrl+x ctrl+s to send now"


def busy(w, prompt="one, slowly"):
    """A session whose agent is at work."""
    a = w.app()
    sid = a.new_session(prompt)
    a.see("esc to interrupt")
    a.pump(0.5)
    return a, sid


def all_sent():
    return [t for r in Model.requests for t in user_texts(r) if isinstance(t, str)]


def input_rows(a):
    """The rows of the input, between its two rules."""
    rows = a.text().split("\n")
    rules = [i for i, r in enumerate(rows) if r.startswith("─" * 20)]
    return [r.strip() for r in rows[rules[-2] + 1:rules[-1]]]


class Client:
    """A client of the session protocol, as any program may be one."""

    def __init__(self, w, sid, role="controller"):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.settimeout(10)
        self.s.connect(os.path.join(w.rt, "sockets", sid + ".sock"))
        self.n = 0
        self.role = self.ask("system.hello", client="test", supported_versions=[1], role=role)["payload"]["role"]

    def send(self, method, **payload):
        self.n += 1
        body = json.dumps({"version": 1, "type": "request", "request_id": "q%d" % self.n,
                           "method": method, "payload": payload}).encode()
        self.s.sendall(struct.pack(">I", len(body)) + body)

    def take(self, n):
        data = b""
        while len(data) < n:
            more = self.s.recv(n - len(data))
            assert more, "the session closed the connection"
            data += more
        return data

    def ask(self, method, **payload):
        self.send(method, **payload)
        while True:
            m = json.loads(self.take(struct.unpack(">I", self.take(4))[0]))
            if m.get("request_id") == "q%d" % self.n:
                return m

    def queued(self, take_id):
        return [m["text"] for m in self.ask("agent.take_queued", id=take_id)["payload"]["messages"]]

    def close(self):
        self.s.close()


def test_edit(w):
    a, _ = busy(w)
    assert HINT not in a.text()
    a.say("first PEAR")
    a.see(NOTE)
    a.see(HINT)
    a.say("second PLUM")
    a.until("two that wait", lambda: a.text().count(NOTE) == 2)
    a.keys("draft FIG")
    assert HINT not in a.text(), a.text()
    a.keys("\x1b[D")
    a.keys(UP)
    a.gone(NOTE)
    a.until("all of them in the input", lambda: input_rows(a) == ["❯ first PEAR", "second PLUM", "draft FIG"], 3)
    assert a.text().count("PEAR") == 1 and a.text().count("PLUM") == 1, a.text()
    a.keys("X")                                # the cursor is where it was in the draft
    a.see("draft FIXG")
    a.keys("\r")
    a.until("one that waits", lambda: a.text().count(NOTE) == 1)
    a.see(HINT)
    a.keys("\x1b")
    a.see("ANSWER to first PEAR", 8)
    a.gone(HINT)
    a.gone(NOTE)
    assert user_texts(Model.requests[-1])[-1].endswith("first PEAR\nsecond PLUM\ndraft FIXG"), Model.requests[-1]
    assert len(Model.requests) == 2 and sum("PEAR" in t for t in user_texts(Model.requests[-1])) == 1


def test_dropped(w):
    a, _ = busy(w)
    a.say("first PEAR")
    a.say("second PLUM")
    a.see(HINT)
    a.keys(UP)
    a.until("both in the input", lambda: input_rows(a) == ["❯ first PEAR", "second PLUM"], 3)
    a.keys("\x7f" * 30)
    a.until("an empty input", lambda: input_rows(a) == ["❯"], 3)
    a.keys(UP)
    a.see("second PLUM", 3)
    a.keys(UP)
    a.see("first PEAR", 3)
    a.keys("\x15")
    a.keys("\x1b")
    a.see("Interrupted")
    a.pump(1.5)
    assert len(Model.requests) == 1 and not any("PEAR" in t or "PLUM" in t for t in all_sent()), all_sent()


def test_read(w):
    settings = os.path.join(w.env["HOME"], ".claude")
    os.makedirs(settings, exist_ok=True)
    with open(os.path.join(settings, "settings.json"), "w") as f:
        json.dump({"permissions": {"allow": ["Bash"]}}, f)
    a, _ = busy(w, "run: sleep 3; echo again: sleep 50")
    a.say("read this PEAR")
    a.see(HINT)
    a.until("the message at the model", lambda: any("read this PEAR" in t for t in user_texts(Model.requests[-1])), 10)
    a.gone(HINT, 5)
    a.gone(NOTE)
    a.keys(UP)
    rows = a.text()
    assert rows.count("read this PEAR") == 2, rows         # its row, and the history in the input
    a.keys("\x15")
    a.see("ANSWER to")
    rows = a.text()
    assert rows.index("read this PEAR") < rows.index("ANSWER to"), rows


def test_command(w):
    folder = os.path.join(w.proj, ".fdx", "skills", "greet")
    os.makedirs(folder)
    with open(os.path.join(folder, "SKILL.md"), "w") as f:
        f.write("---\ndescription: Greets by name\n---\nSay hello to $ARGUMENTS.\n")
    a, _ = busy(w)
    a.say("/greet Ada")
    a.see(HINT)
    a.say("a message PEAR")
    a.until("two that wait", lambda: a.text().count(NOTE) == 2)
    a.keys(UP)
    a.until("the message in the input", lambda: input_rows(a) == ["❯ a message PEAR"], 3)
    assert a.text().count(NOTE) == 1, a.text()
    a.keys(UP)                                 # with a draft the command stays
    a.pump(0.5)
    assert a.text().count(NOTE) == 1, a.text()
    a.keys("\x1b[B\x15")
    a.until("an empty input", lambda: HINT in a.text(), 3)
    a.keys(UP)
    a.until("the command in the input", lambda: input_rows(a) == ["❯ /greet Ada"], 3)
    a.gone(NOTE)
    a.keys("\x7f\x7f\x7fBob\r")
    a.see(NOTE)
    a.keys("\x1b")
    a.until("the skill with the new name", lambda: any("Say hello to Bob." in t for t in all_sent()), 10)
    assert not any("Ada" in t or "PEAR" in t for t in all_sent()), all_sent()


def test_shell_draft(w):
    a, _ = busy(w)
    a.say("a message PEAR")
    a.see(HINT)
    a.keys("!echo hi")
    a.keys(UP)
    a.pump(0.5)
    assert a.text().count(NOTE) == 1 and "echo hi" in a.text(), a.text()


def test_attachments(w):
    picture = b"\x89PNG\r\n\x1a\nFILE"
    with open(os.path.join(w.proj, "a.png"), "wb") as f:
        f.write(picture)
    pasted = "\n".join("line %d" % i for i in range(40))
    a, sid = busy(w)
    a.keys("look at ")
    a.keys("\x1b[200~" + os.path.join(w.proj, "a.png") + "\x1b[201~")
    a.see("[Image #1 a.png]")
    a.keys(" and ")
    a.keys("\x1b[200~" + pasted + "\x1b[201~")
    a.see("[Pasted text #2")
    a.keys("\r")
    a.see(NOTE)
    a.keys(UP)
    a.until("the chips in the input", lambda: "[Image #1 a.png]" in input_rows(a)[0] and "[Pasted text #2" in input_rows(a)[0], 3)
    a.keys("\r")
    a.see(NOTE)
    a.close()
    os.remove(os.path.join(w.proj, "a.png"))
    b = w.app("session", "attach", sid)        # another terminal: it has neither of them
    b.see(HINT)
    b.see(NOTE)
    b.keys(UP)
    b.until("the chips in the input", lambda: "[Image #1 picture-" in input_rows(b)[0] and "[Pasted text #2" in " ".join(input_rows(b)), 3)
    b.keys(" please")
    b.keys("\r")
    b.see(NOTE)
    b.keys("\x1b")
    b.until("the message at the model", lambda: len(Model.requests) == 2, 10)
    parts = Model.requests[-1][-1]["content"]
    sent = [p["image_url"]["url"] for p in parts if p["type"] == "image_url"]
    assert sent == ["data:image/png;base64," + base64.b64encode(picture).decode()], parts
    text = " ".join(p.get("text", "") for p in parts)
    assert pasted in text and "please" in text and "look at" in text, text


def test_slow_line(w):
    a, sid = busy(w)
    a.say("first PEAR")
    a.see(HINT)
    a.close()
    server = go_between(w, sid, b'"agent.take_queued"', 5, both=True)
    try:
        b = w.app("session", "attach", sid)
        b.see(HINT)
        b.keys(UP)
        b.see("Queued messages come back when it does", 6)
        b.until("the message in the input", lambda: input_rows(b) == ["❯ first PEAR"], 20)
        b.gone(NOTE)
    finally:
        server.close()
    assert not any("PEAR" in t for t in all_sent()), all_sent()


def test_restart(w):
    a, sid = busy(w)
    a.say("first PEAR")
    a.say("second PLUM")
    a.see(HINT)
    a.keys(UP)
    a.gone(NOTE)
    os.kill(w.pids()[sid], 9)
    a.close()
    b = w.app("--resume", sid)
    b.see("one, slowly")
    b.say("and now")
    b.see("ANSWER to and now")
    assert "PEAR" not in b.text(), b.text()
    assert not any("PEAR" in t or "PLUM" in t for t in all_sent()), all_sent()


def test_race(w):
    a = w.app()
    sid = a.new_session("hello")
    a.see("ANSWER to hello")
    a.close()
    time.sleep(0.5)
    c = Client(w, sid)
    assert c.role == "controller"
    taken, queued = [], 0
    for n in range(40):
        c.ask("agent.send_message", text="turn %d" % n)
        mine = ["m%d-%d." % (n, k) for k in range(3)]
        queued += 1
        for m in mine:
            c.ask("agent.send_message", text=m)
        time.sleep((n % 10) * 0.015)
        got = c.queued("take-%d" % n)
        assert c.queued("take-%d" % n) == got, "the same request must have the same answer"
        taken += got
        queued += len(mine)
    end = time.time() + 20
    while time.time() < end and c.ask("agent.get_status")["payload"]["status"] == "Working":
        time.sleep(0.1)
    last = "\n".join(user_texts(max(Model.requests, key=len)))
    rows = [m["text"] for m in c.ask("agent.get_history")["payload"] if m["type"] == "user"]
    sent = 0
    for n in range(40):
        for k in range(3):
            m = "m%d-%d." % (n, k)
            edited, read, shown = taken.count(m), last.count(m), rows.count(m)
            assert edited + read == 1 and shown == read, (m, edited, read, shown)
            sent += read
        assert taken.count("turn %d" % n) + sum(t == "turn %d" % n for t in last.split("\n")) == 1, n
    print("     %d of %d taken back, %d read" % (len(taken), queued, sent))
    assert taken and sent, (len(taken), sent)
    c.close()


def test_roles(w):
    a, sid = busy(w)
    a.say("first PEAR")
    a.see(HINT)
    c = Client(w, sid)
    assert c.role == "observer"
    r = c.ask("agent.take_queued", id="x")
    assert not r["success"], r
    c.close()
    a.close()
    time.sleep(0.5)
    c = Client(w, sid)
    c.ask("agent.send_message", text="of another", **{"from": "sibling"})
    assert c.queued("y") == ["first PEAR"], "the message of another session is not the person's"
    history = c.ask("agent.get_history")["payload"]
    assert [m["text"] for m in history if m.get("queued")] == ["Message from sibling:\nof another"], history
    c.close()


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
    print("QUEUE TESTS PASSED")
