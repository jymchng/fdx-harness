#!/usr/bin/env python3
"""fdx - PTY tests of /clear, which starts a new session, and /resume <id|name>.

The person, the terminal and the stand-in model come from pty_daily_use.py.
"""
import json
import os
import sys

import pty_daily_use as day
from pty_trust import time_limit


def asked(needle):
    return [m for m in day.Model.requests if needle in str(m[-1].get("content"))]


def start(w, words="remember alpha"):
    a = w.app()
    sid = a.new_session(words)
    a.see("ANSWER to " + words)
    a.gone("esc to interrupt")
    return a, sid


def turn(a, words):
    a.say(words)
    a.see("ANSWER to " + words)
    a.gone("esc to interrupt")


def test_clear(w):
    a, sid = start(w)
    a.keys("\x1b[Z")
    a.see("accept edits on")
    a.say("/clear")
    a.see("New conversation · /resume %s goes back" % sid)
    assert "alpha" not in a.text(), a.text()
    a.see("accept edits on")
    turn(a, "what do you know")
    assert "alpha" not in json.dumps(asked("what do you know")[0])
    a.until("the old session stopping", lambda: sid not in w.pids())
    new = w.pids()
    assert len(new) == 1
    a.say("/resume " + sid)
    a.see("ANSWER to remember alpha")
    turn(a, "and now")
    assert "alpha" in json.dumps(asked("and now")[0])
    assert "what do you know" not in json.dumps(asked("and now")[0])
    a.say("/clear")
    a.see("New conversation")
    a.say("/clear")
    a.see("This conversation is empty already.")


def test_names(w):
    a, sid = start(w)
    a.say("/new first try")
    a.see("New conversation")
    turn(a, "second words")
    a.say("/rename kept")
    a.see("Session renamed to: kept")
    a.say("/resume first try")
    a.see("ANSWER to remember alpha")
    a.say("/continue kept")
    a.see("ANSWER to second words")
    a.say("/resume kept")
    a.see("You are in this conversation.")
    a.say("/resume nobody")
    a.see('No conversation found with the id or name "nobody".')
    a.say("/clear")
    a.see("New conversation")
    turn(a, "third words")
    a.say("/resume kept")           # as documented, the name went along
    a.see('Several conversations are named "kept".')


def test_work_goes_on(w):
    """The turn and what is typed at once: each in its own conversation."""
    a, sid = start(w)
    a.say("run: sleep 3; touch finished")
    a.see(day.CARD)
    a.keys("\r")
    a.gone(day.CARD)
    a.keys("/clear\r")
    a.keys("typed early\r")
    a.see("ANSWER to typed early", 30)
    a.see("which finishes its turn")
    assert "alpha" not in json.dumps(asked("typed early")[0])
    a.until("the file", lambda: os.path.exists(w.proj + "/finished"))
    a.until("the old session stopping", lambda: sid not in w.pids())


def test_other_folder(w):
    a, sid = start(w)
    a.close()
    w.cli("session", "stop", sid)
    first, w.proj = w.proj, w.proj + "-two"
    os.mkdir(w.proj)
    w.cli("trust", "grant", w.proj)
    b, other = start(w, "in the second")
    b.say("/resume " + sid)
    b.see("ANSWER to remember alpha")
    b.say("/resume " + other)
    b.see("ANSWER to in the second")
    w.cli("trust", "revoke", first)
    w.cli("session", "stop", sid)
    b.say("/resume " + sid)
    b.see("which you have not trusted")


if __name__ == "__main__":
    wanted = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (wanted and name[5:] not in wanted):
            continue
        world = day.World()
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
    print("NEW CONVERSATION TEST PASSED")
