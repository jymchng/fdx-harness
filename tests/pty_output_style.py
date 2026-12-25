#!/usr/bin/env python3
"""fdx - PTY tests of /output-style and its row in /config.

The person, the terminal and the stand-in model come from pty_daily_use.py.
"""
import json
import os
import sys

import pty_daily_use as day
from pty_trust import time_limit

NOTE = "Output style: "


def last(needle):
    return [m for m in day.Model.requests if needle in str(m[-1].get("content"))][-1]


def notes(messages):
    return json.dumps(messages).count("<system-reminder>\\n" + NOTE)


def saved(w):
    with open(w.proj + "/.fdx/settings.local.json") as f:
        return json.load(f)["outputStyle"]


def turn(a, text):
    """The stand-in echoes only the end of a prompt, so wait for the request."""
    a.say(text)
    a.until("the request", lambda: any(text in str(m[-1].get("content")) for m in day.Model.requests))
    a.see("\n● ANSWER to")
    a.gone("esc to interrupt")
    a.pump(0.5)
    return last(text)


def own_style(w, name="Pirate", text="TALK-LIKE-ONE"):
    folder = w.env["HOME"] + "/.claude/output-styles"
    os.makedirs(folder, exist_ok=True)
    with open(folder + "/p.md", "w") as f:
        f.write("---\nname: %s\ndescription: Arr\n---\n%s\n" % (name, text))


def test_switch(w):
    own_style(w)
    a = w.app()
    a.new_session("first words")
    a.see("ANSWER to first words")
    a.gone("esc to interrupt")
    before = last("first words")
    assert notes(before) == 0
    a.say("/output-style")
    a.see("✓ default")
    a.see("· Concise")
    a.see("· Pirate · Arr (user)")
    a.say("/output-style concise")
    a.see("Output style: Concise · from your next message on")
    assert saved(w) == "Concise"
    now = turn(a, "second words")
    assert notes(now) == 1 and NOTE + "Concise" in str(now[-1]["content"])
    assert now[0] == before[0] and now[1] == before[1], "what was sent stays, for the prompt cache"
    assert notes(turn(a, "third words")) == 1
    a.say("/output-style PIRATE")
    a.see("Output style: Pirate")
    now = turn(a, "fourth words")
    assert "TALK-LIKE-ONE" in str(now[-1]["content"]) and "do not apply" in str(now[-1]["content"])
    assert now[0] == before[0]
    a.say("/output-style default")
    a.see("Output style: default")
    assert "went back to the default" in str(turn(a, "fifth words")[-1]["content"])
    a.say("/output-style nonsense")
    a.see("There is no output style 'nonsense'")
    assert saved(w) == "default"


def test_new_conversation(w):
    """After /clear the style is there again, and the system prompt fits it."""
    own_style(w)
    a = w.app()
    a.new_session("first words")
    a.see("ANSWER to first words")
    a.gone("esc to interrupt")
    a.say("/output-style pirate")
    a.see("Output style: Pirate")
    turn(a, "second words")
    a.say("/clear")
    a.pump(1)
    now = turn(a, "third words")
    assert notes(now) == 1 and "software tasks" not in now[0]["content"], now[0]["content"][:300]


def test_config_row(w):
    a = w.app()
    a.new_session("first words")
    a.see("ANSWER to first words")
    a.gone("esc to interrupt")
    a.say("/config")
    a.see("Animation")
    a.keys("/")
    a.keys("output style")
    a.see("Output style")
    a.keys("\r")
    a.see("Proactive")
    a.see("Learning")
    a.see("now default")
    a.keys("\x1b[B")
    a.keys("\r")
    a.see("Output style: Proactive")
    assert saved(w) == "Proactive"
    assert NOTE + "Proactive" in str(turn(a, "second words")[-1]["content"])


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
    print("OUTPUT STYLE TEST PASSED")
