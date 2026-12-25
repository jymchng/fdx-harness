#!/usr/bin/env python3
"""fdx - tests of /skills, of the hooks of a skill the person runs, and of the
skills in folders below the project, with the real programs and a stand-in for
the model.

    python3 tests/pty_skills.py [name...]
"""
import json
import os
import sys

from pty_tasks import say
from pty_thinking import World
from pty_trust import time_limit

ESC, DOWN = "\x1b", "\x1b[B"


def skill(w, name, front="", where=""):
    path = os.path.join(w.proj, where, ".fdx/skills", name, "SKILL.md")
    os.makedirs(os.path.dirname(path))
    with open(path, "w") as f:
        f.write("---\ndescription: About %s\n%s---\nTEXT-%s%s\n" % (name, front, where, name))


def told(w):
    return json.dumps(w.api.requests[-1]["messages"])


def test_switch(w):
    """/skills hides them from the model and the menu, saves that in the
    project's local settings, and brings them back."""
    for name in ("alpha", "beta", "gamma"):
        skill(w, name)
    a = w.app("hello")
    a.see("done")
    assert "About alpha" in told(w) and "About gamma" in told(w), told(w)
    a.say("/skills")
    a.see("Skills (3)")
    a.see("/beta · About beta")
    a.keys(" ")
    a.see("The model sees only its name")
    a.keys(DOWN)
    a.keys("  ")
    a.see("user-only")
    a.keys(DOWN)
    a.keys("   ")
    a.see("from the / menu")
    a.keys(ESC)
    a.see("3 skills changed · saved in .fdx/settings.local.json")
    with open(os.path.join(w.proj, ".fdx/settings.local.json")) as f:
        now = json.load(f)["skillOverrides"]
    assert now == {"alpha": "name-only", "beta": "user-invocable-only", "gamma": "off"}, now
    a.say("/clear")
    a.gone("changed")
    say(w, a, "again")
    got = told(w)
    assert "- alpha\\n" in got and "About alpha" not in got and "beta" not in got and "gamma" not in got, got
    a.say("/gamma")
    a.see("/gamma is turned off (skillOverrides)")
    a.say("/beta")
    a.until("its text", lambda: "TEXT-beta" in told(w))
    a.gone("esc to interrupt")
    a.close()
    w.stop_all()
    b = w.app("hello again")                         # the next session keeps to it
    b.see("done")
    b.say("/skills")
    b.see("name-only")
    b.keys(DOWN + DOWN)
    b.keys(" ")
    b.keys(ESC)
    b.see("1 skill changed")
    b.say("/gamma")
    b.until("its text", lambda: "TEXT-gamma" in told(w))


def test_hooks_of_a_skill(w):
    """They run once the person used it, /hooks lists them, /clear ends them."""
    mark = os.path.join(w.base, "ran")
    skill(w, "guard", "hooks:\n  PreToolUse:\n    - matcher: Bash\n      hooks:\n"
                      "        - type: command\n          command: echo x >> %s\n" % mark)
    run = ("Bash", {"command": "true"})
    w.save(permissions={"allow": ["Bash(true)"]})

    def ran():
        return os.path.getsize(mark) // 2 if os.path.exists(mark) else 0
    a = w.app("hello")
    a.see("done")
    say(w, a, "one", run)
    assert ran() == 0
    w.api.calls = []
    a.say("/guard")
    a.see("Loaded skill guard")
    a.gone("esc to interrupt")
    say(w, a, "two", run)
    assert ran() == 1, ran()
    a.say("/hooks")
    a.see("Hooks of the skill guard, while it is in use")
    assert "No hooks configured" not in a.text(), a.text()
    a.say("/clear")
    a.gone("Loaded skill")
    say(w, a, "three", run)
    assert ran() == 1, ran()


def test_folder_below(w):
    """Its skills come with the first file that is read there, or with /add-dir."""
    skill(w, "deploy")
    skill(w, "deploy", where="apps/web")
    skill(w, "other", where="apps/api")
    with open(os.path.join(w.proj, "apps/web/page"), "w") as f:
        f.write("x\n")
    a = w.app("hello")
    a.see("done")
    a.keys("/apps")
    a.pump(0.5)
    assert "web:deploy" not in a.text(), a.text()
    a.keys(ESC)
    a.keys("\x15")
    say(w, a, "look", ("Read", {"file_path": os.path.join(w.proj, "apps/web/page")}))
    assert "apps/web:deploy" in told(w), told(w)
    a.keys("/apps")
    a.see("/apps/web:deploy")
    a.keys(ESC)
    a.keys("\x15")
    a.say("/apps/web:deploy now")
    a.until("its text", lambda: "TEXT-apps/webdeploy" in told(w))
    a.gone("esc to interrupt")
    a.say("/add-dir apps/api")
    a.see("its skills are loaded")
    a.say("/other")
    a.until("its text", lambda: "TEXT-apps/apiother" in told(w))


def main():
    tests = {k[5:]: v for k, v in globals().items() if k.startswith("test_")}
    failed = 0
    for name in sys.argv[1:] or list(tests):
        w = World()
        try:
            time_limit(120, name)
            tests[name](w)
            print("ok   " + name, flush=True)
        except Exception as e:                      # one broken test, not all
            failed += 1
            print("FAIL %s: %s: %s" % (name, type(e).__name__, str(e)[-2500:]), flush=True)
        finally:
            w.close()
    print("SKILL TEST " + ("FAILED" if failed else "PASSED"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
