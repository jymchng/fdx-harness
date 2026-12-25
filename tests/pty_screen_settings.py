#!/usr/bin/env python3
"""fdx - the settings of the screen that Claude Code documents, in the real program.

`pty_screen_settings.py NAME...` runs only these. The person, the terminal and
the stand-in model come from pty_daily_use.py.
"""
import glob
import json
import os
import re
import sys
import time

import pty_daily_use as day
from pty_daily_use import Model, World, user_texts
from pty_trust import time_limit

QUESTION = 'call: AskUserQuestion {"questions": [{"question": "Which colour?", "options": [{"label": "Red", "description": "like the door"}, {"label": "Blue", "description": "like the sky"}]}]}'
PLAN_MODE = ("--permission-mode", "plan")
PLAN = 'call: ExitPlanMode {"plan": "Paint the shed green."}'
AWAY = "Nobody answered in time"


def tool_results():
    return [m["content"] for m in Model.requests[-1] if m["role"] == "tool"]


def claude(w, folder=None, **values):
    path = os.path.join(folder or w.env["HOME"], ".claude/settings.json")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump(values, f)


def test_rows(w):
    """each has a row in /config, `/config key=value` keeps it under its documented name"""
    claude(w, permissions={"allow": ["Bash"]})
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to hello")
    a.say("/config")
    for row, label in (("question_timeout", "Question auto-continue timeout"), ("respect_gitignore", "Respect .gitignore"),
                       ("time_format", "Time format"), ("view_mode", "View at the start"), ("prose_width", "Width of prose"),
                       ("clear_on_plan", "Offer to clear context"), ("plans_directory", "Plans directory"),
                       ("vim_remaps", "Vim: keys that mean Escape")):
        a.keys("/" + row)
        a.see(label)
        a.see("1 match")
        a.keys("\x1b")
    a.keys("\x1b")
    a.gone("Search:")
    a.say("/config time_format=%Y at %H")
    a.see("time_format = %Y at %H")
    a.say("run: sleep 2")                    # the row of a quick turn has no time
    a.until("the new clock on the screen", lambda: re.search(r"done 20\d\d at \d\d\b", a.text()))
    with open(os.path.join(w.env["HOME"], ".config/fdx/settings.json")) as f:
        assert json.load(f)["timeFormat"] == "%Y at %H"


def test_question(w):
    """a question nobody answers goes on after the time, counted down, and is no answer"""
    claude(w, askUserQuestionTimeout="60s")
    a = w.app()
    a.new_session(QUESTION)
    a.see("Which colour?")
    a.pump(5)
    a.keys("\x1b[B")                        # any key starts the time again
    began = time.time()
    a.pump(37)
    assert "goes on in" not in a.text(), a.text()
    a.see("goes on in", 8)
    a.see("No answer: the agent goes on", 25)
    assert 57 <= time.time() - began <= 66, time.time() - began
    a.until("the next request", lambda: any(AWAY in str(m.get("content")) for m in Model.requests[-1]))
    assert AWAY in tool_results()[-1] and "The user answered" not in tool_results()[-1], tool_results()


def test_question_waits(w):
    """without the setting it waits, and a project cannot set it"""
    claude(w, w.proj, askUserQuestionTimeout="60s")
    a = w.app()
    a.new_session(QUESTION)
    a.see("Which colour?")
    a.pump(63)
    assert "Which colour?" in a.text() and "goes on in" not in a.text(), a.text()


def test_focus_stops_the_time(w):
    """while the terminal says its window is in front, nothing runs out"""
    claude(w, askUserQuestionTimeout="60s")
    a = w.app()
    a.new_session(QUESTION)
    a.see("Which colour?")
    assert b"\x1b[?1004h" in a.raw
    a.keys("\x1b[I")
    a.pump(43)
    assert "goes on in" not in a.text(), a.text()
    a.keys("\x1b[O")
    a.see("goes on in", 45)


def test_plan_file(w):
    """the plan is kept as a file in the folder of the setting, not outside the project"""
    for folder, where in (("docs/plans", w.proj + "/docs/plans"), ("way", w.env["HOME"] + "/.config/fdx/plans")):
        if folder == "way":
            os.mkdir(w.base + "/elsewhere")
            os.symlink(w.base + "/elsewhere", w.proj + "/way")
        claude(w, w.proj, plansDirectory=folder)
        a = w.app(*PLAN_MODE)
        a.new_session(PLAN)
        a.see("keep planning")
        kept = glob.glob(where + "/*.md")
        assert len(kept) == 1 and open(kept[0]).read() == "Paint the shed green.\n", kept
        a.close()
    assert not os.listdir(w.base + "/elsewhere")


def test_plan_clears(w):
    """the first choice carries the plan out in a conversation that has only the plan"""
    claude(w, showClearContextOnPlanAccept=True)
    a = w.app(*PLAN_MODE)
    a.new_session("remember the word xylophone")
    a.see("ANSWER to")
    a.say(PLAN)
    a.see("1. Yes, clear context and accept edits")
    a.see("4. No, keep planning")
    a.keys("\r")
    a.until("the plan as a prompt", lambda: Model.requests and any(
        "Carry out this plan" in t for t in user_texts(Model.requests[-1])))
    seen = json.dumps(Model.requests[-1])
    assert "Paint the shed green." in seen and "xylophone" not in seen, seen[-600:]
    a.see("accept edits")
    a.gone("esc to interrupt")
    assert "Carry out this plan" in a.text(), a.text()


def test_plan_without(w):
    """by default the choice is not there and the first one approves here"""
    a = w.app(*PLAN_MODE)
    a.new_session(PLAN)
    a.see("keep planning")
    assert "clear context" not in a.text(), a.text()


def test_view_mode(w):
    """viewMode goes before "verbose", --verbose before both"""
    long = "run: seq 40 | sed s/^/line-/"
    claude(w, viewMode="verbose", permissions={"allow": ["Bash"]})
    a = w.app()
    a.new_session(long)
    a.see("ANSWER to")
    a.see("line-39")
    a.close()
    claude(w, viewMode="default", verbose=True, permissions={"allow": ["Bash"]})
    a = w.app()
    a.new_session(long)
    a.see("ANSWER to")
    assert "line-20" not in a.text(), a.text()
    a.close()
    a = w.app("--verbose")
    a.new_session(long)
    a.see("line-39")


TESTS = {n[5:]: f for n, f in list(globals().items()) if n.startswith("test_") and callable(f)}


def main():
    names = sys.argv[1:] or list(TESTS)
    failed = 0
    for name in names:
        Model.requests.clear()
        w = World()
        try:
            time_limit(150, name)
            TESTS[name](w)
            print("ok   %s" % name, flush=True)
        except Exception as e:                                # noqa: BLE001: the next one goes on
            failed += 1
            print("FAIL %s: %s: %s" % (name, type(e).__name__, e), flush=True)
        finally:
            w.close()
    print("SCREEN SETTINGS TEST %s" % ("FAILED" if failed else "PASSED"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
