#!/usr/bin/env python3
"""/status, /usage, titles, /rename, /export and /copy in the terminal.

    python3 tests/pty_status_usage.py [name…]

The real binary; a stand-in model that also gives titles."""
import base64
import datetime
import glob
import io
import json
import os
import re
import stat
import sys

import pty_daily_use as day

BLOCKS = "Look:\n\n```py\nprint(1)\nprint(2)\n```\n\n> a quote\n> of two lines\n\nDone."


class Model(day.Model):
    title = "Repair the login form"
    titles = []

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        req = json.loads(body)
        messages = req["messages"]
        text = ""
        if "You name the sessions" in str(messages[0].get("content")):
            Model.titles.append(req)
            text = Model.title
        elif "blocks please" in str(messages[-1].get("content")):
            day.Model.requests.append(messages)
            text = BLOCKS
        if not text:
            self.rfile = io.BytesIO(body)
            super().do_POST()
            return
        self.close_connection = True
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.chunk({"content": text}, "stop")
        usage = {"choices": [], "usage": {"prompt_tokens": 1200, "completion_tokens": 34}}
        self.wfile.write(b"data: " + json.dumps(usage).encode() + b"\n\ndata: [DONE]\n\n")


def world(**env):
    w = day.World(**dict({"CLAUDE_CODE_DISABLE_TERMINAL_TITLE": "0", "SSH_CONNECTION": "", "SSH_TTY": "", "FDX_OSC52": "1"}, **env))
    w.env["OPENAI_API_KEY"] = "sk-SECRET-KEY-9"
    w.server.RequestHandlerClass = Model
    Model.titles = []
    Model.title = "Repair the login form"
    return w


def clipboard(a):
    """What was last sent to the clipboard of the terminal."""
    got = re.findall(rb"\x1b\]52;c;([A-Za-z0-9+/=]*)\x07", bytes(a.raw))
    return base64.b64decode(got[-1]).decode() if got else None


def saved_titles(w):
    out = []
    for path in glob.glob(w.env["HOME"] + "/.local/share/fdx/sessions/*.meta*"):
        with open(path) as f:
            out.append(f.read())
    return " ".join(out)


def test_title(w):
    """The first prompt gives a title, once; it finds the conversation again."""
    Model.title = '"Repair\u200b the login form."\nand more'
    a = w.app("the login form is broken")
    a.see("ANSWER to")
    a.until("the title", lambda: "Repair" in saved_titles(w))
    assert len(Model.titles) == 1
    asked = Model.titles[0]
    assert "the login form is broken" in asked["messages"][-1]["content"] and not asked.get("tools"), asked
    a.say("/status")
    a.see("Task: Repair the login form")
    a.keys("\x1b")
    a.gone("Session kind")
    a.say("second prompt")
    a.see("ANSWER to second prompt")
    a.pump(1)
    assert len(Model.titles) == 1, "only for the first prompt"
    a.say("/clear")
    a.see("New conversation")
    a.say("/resume")
    a.see("the login form")


def test_no_title(w):
    """Not over a name, not for -p, not when it is switched off."""
    a = w.app("--name", "kept", "hello there")
    a.see("ANSWER to")
    a.pump(1.5)
    a.say("/status")
    a.see("Task: kept")
    w.cli("-p", "hello")
    assert not Model.titles or "hello there" in Model.titles[0]["messages"][-1]["content"], Model.titles
    Model.titles = []
    w.env["CLAUDE_CODE_DISABLE_TERMINAL_TITLE"] = "1"
    w.cli("session", "stop", next(iter(w.pids())))
    b = w.app("another one")
    b.see("ANSWER to another one")
    b.pump(1)
    assert not Model.titles
    assert "\x1b]0;✳" not in b.raw.decode("utf-8", "replace")


def test_rename(w):
    """Without a name one is made from the conversation; an empty one is refused."""
    w.env["CLAUDE_CODE_DISABLE_TERMINAL_TITLE"] = "1"
    a = w.app()
    a.new_session("first words")
    a.see("ANSWER to")
    a.say("/rename")
    a.see("Session renamed to: Repair the login form")
    text = Model.titles[0]["messages"][-1]["content"]
    assert "Person: first words" in text and "Agent: ANSWER to" in text, text
    a.until("the saved name", lambda: "Repair the login form" in saved_titles(w))
    a.say("/rename \u200b\u200b")
    a.see("That name is empty once invisible characters are removed.")
    a.say("/rename " + "x" * 230)
    a.see("x" * 90)
    assert re.search(r"title=x{200}\n", saved_titles(w)), saved_titles(w)
    Model.title = " "
    a.say("/rename")
    a.see("No name was made")


def test_status(w):
    """Also while the model works, and without the key."""
    a = w.app("slowly now")
    a.see("part 2")
    a.say("/status")
    a.see("Session kind: interactive")
    shown = a.text()
    assert "Version: " in shown and "Model: stand-in" in shown, shown
    assert "Provider: openai · 127.0.0.1:%d" % w.server.server_port in shown and "Key: $OPENAI_API_KEY" in shown, shown
    assert "SECRET" not in shown and "Esc to close" in shown, shown
    a.keys("\x1b")
    a.gone("Session kind")
    a.see("esc to interrupt")


def test_usage(w):
    """This session, and the days before from small files; the old ones go."""
    folder = w.env["HOME"] + "/.local/share/fdx/usage"
    os.makedirs(folder)
    today = datetime.date.today()

    def lay(days, *lines):
        name = "%s/%s.jsonl" % (folder, today - datetime.timedelta(days=days))
        with open(name, "w") as f:
            f.write("".join(json.dumps(line) + "\n" for line in lines))
        return name
    old = lay(45, {"model": "m", "input": 1, "output": 1, "usd": 1})
    lay(2, {"model": "m", "input": 1500, "output": 20, "cache_read": 5, "cache_write": 0, "usd": 0.5},
        {"model": "m", "input": 500, "output": 2, "usd": None})
    a = w.app("blocks please")
    a.see("Done.")
    for command in ("/usage", "/cost", "/stats"):
        a.say("/clear")
        a.say(command)
        a.see("By day")
        a.see("%s: 2.0k input · 22 output · 5 cache · $0.50 and what has no known price" % (today - datetime.timedelta(days=2)))
        a.see("last 30 days")
        assert re.search(r"today: \d.*k input · \d+ output", a.text()), a.text()
        a.keys("\x1b")
        a.gone("By day")
    assert not os.path.exists(old)
    new = "%s/%s.jsonl" % (folder, today)
    assert stat.S_IMODE(os.stat(new).st_mode) == 0o600
    with open(new) as f:
        assert "blocks" not in f.read()


def test_export(w):
    a = w.app("hello export")
    a.see("ANSWER to")
    path = w.proj + "/out.txt"
    with open(path, "w") as f:
        f.write("mine")
    a.say("/export out.txt")
    a.see("exists already and was not changed")
    with open(path) as f:
        assert f.read() == "mine"
    a.say('/export "with space.txt"')
    a.see("Conversation exported to")
    with open(w.proj + "/with space.txt") as f:
        assert "[You]\nhello export" in f.read()
    a.say("/export")
    a.see("Copy to clipboard")
    a.keys("\r")
    a.see("Copied the conversation")
    assert "hello export" in clipboard(a)
    for name in ("", "-2"):
        a.say("/export")
        a.see("Copy to clipboard")
        a.keys("\x1b[B")
        a.keys("\r")
        a.until("the file" + name, lambda: glob.glob(w.proj + "/fdx-session-????????%s.txt" % name))


def test_copy(w):
    a = w.app("blocks please")
    a.see("Done.")
    a.say("/copy")
    a.see("Full response")
    a.see("py · 2 lines")
    a.see("Quote · 2 lines")
    a.keys("\x1b[B")
    a.keys("\r")
    a.see("Copied the code")
    assert clipboard(a) == "print(1)\nprint(2)", clipboard(a)
    a.say("/copy")
    a.see("Full response")
    a.keys("\x1b[B")
    a.keys("\x1b[B")
    a.keys("w")
    a.see("Saved 20 characters")
    with open(w.proj + "/fdx-reply.txt") as f:
        assert f.read() == "a quote\nof two lines"
    a.say("no block")
    a.see("ANSWER to no block")
    a.say("/copy")
    a.see("Copied the reply")
    assert clipboard(a) == "ANSWER to no block"


def test_copy_over_ssh(w):
    """Nobody knows whether the terminal at the other end took it."""
    w.env["SSH_CONNECTION"] = "192.0.2.1 1 192.0.2.2 22"
    a = w.app("hello")
    a.see("ANSWER to")
    a.say("/copy")
    a.see("Sent the reply")
    assert "Copied" not in a.text()


def main():
    names = sys.argv[1:]
    tests = [(n, f) for n, f in sorted(globals().items()) if n.startswith("test_") and (not names or n[5:] in names)]
    bad = 0
    for name, test in tests:
        w = world()
        try:
            test(w)
            print("ok   " + name[5:], flush=True)
        except AssertionError as e:
            bad += 1
            print("FAIL %s: %s" % (name[5:], e), flush=True)
        finally:
            w.close()
    print("STATUS AND USAGE TEST " + ("FAILED" if bad else "PASSED"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
