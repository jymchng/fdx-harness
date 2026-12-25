#!/usr/bin/env python3
"""fdx - PTY tests of /context, /autocompact <tokens> and --autocompact.

The person, the terminal and the stand-in model come from pty_daily_use.py.
"""
import json
import os
import sys

import pty_daily_use as day
from pty_trust import time_limit


def write(path, value):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(value if isinstance(value, str) else json.dumps(value))


def settings(w):
    return os.path.join(w.env["HOME"], ".config/fdx/settings.json")


def start(w, *args):
    a = w.app(*args)
    a.new_session("remember alpha")
    a.see("ANSWER to remember alpha")
    a.gone("esc to interrupt")
    return a


def test_context(w):
    write(os.path.join(w.proj, "CLAUDE.md"), "Speak softly.\n" * 4000)
    with open(os.path.join(w.proj, "big.txt"), "w") as f:
        f.write("some words to read\n" * 1500)
    a = start(w)
    a.say("read: big.txt")
    a.see("ANSWER to")
    a.gone("esc to interrupt")
    a.say("/context")
    a.see("of 200k tokens")
    a.see("Kept free for compacting: 30k (15.0%)")
    a.see("Instruction files take")
    a.see("/context all lists")
    assert "Returned by tools" not in a.text()
    a.say("/context all")
    a.see("Returned by tools")
    a.see("CLAUDE.md")
    a.say("/context some")
    a.see("Usage: /context [all]")


def test_window(w):
    """saved for the model, used by this session and the next one"""
    a = start(w)
    a.say("/autocompact 120k")
    a.see("Auto-compact window: 120k tokens · saved for stand-in")
    with open(settings(w)) as f:
        assert json.load(f)["modelSettings"] == {"stand-in": {"autoCompactWindow": 120000}}
    a.say("/context")
    a.see("Kept free for compacting: 98k (49.0%)")      # 200k less 85 % of 120k
    b = start(w)
    b.say("/context")
    b.see("Kept free for compacting: 98k (49.0%)")
    b.say("/autocompact auto")
    b.see("Auto-compact window: auto, the whole window of stand-in")
    b.say("/context")
    b.see("Kept free for compacting: 30k (15.0%)")
    with open(settings(w)) as f:
        assert "modelSettings" not in json.load(f)
    b.say("/autocompact 5000")
    b.see("Usage: /autocompact [auto|<tokens>")


def test_who_decides(w):
    write(os.path.join(w.proj, ".fdx/settings.json"), {"autoCompactWindow": 150000})
    a = start(w)
    a.say("/autocompact 120k")
    a.see("another settings file sets 150k, which")
    a.say("/context")
    a.see("Kept free for compacting: 72.5k (36.2%)")
    b = start(w, "--autocompact", "100")
    b.say("/context")
    b.see("Kept free for compacting: 115k (57.5%)")
    w.env["CLAUDE_CODE_AUTO_COMPACT_WINDOW"] = "110k"
    c = start(w)
    c.say("/autocompact 130k")
    c.see("CLAUDE_CODE_AUTO_COMPACT_WINDOW is set: the auto-compact window is 110k tokens. Nothing was")
    c.see("saved.")
    with open(settings(w)) as f:
        assert json.load(f)["modelSettings"]["stand-in"]["autoCompactWindow"] == 120000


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
    print("CONTEXT TEST PASSED")
