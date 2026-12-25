#!/usr/bin/env python3
"""fdx - tests of the task list (Ctrl+T, /todos) and of EnterPlanMode with the
real programs and a stand-in for the model.

    python3 tests/pty_tasks.py [name...]
"""
import os
import sys

from hooks_events import Hooks
from pty_thinking import World
from pty_trust import time_limit


def task(n, **more):
    return ("TaskCreate", dict({"subject": "step %d" % n, "description": "the step", "activeForm": "doing step %d" % n}, **more))


def update(n, **more):
    return ("TaskUpdate", dict({"taskId": str(n)}, **more))


def offered(w):
    return [t["name"] for t in w.api.requests[-1]["tools"]]


def say(w, a, prompt, *calls):
    n = len(w.api.requests)
    w.api.calls = list(calls)
    a.say(prompt)
    a.until("all answers", lambda: len(w.api.requests) > n + len(calls))
    a.gone("esc to interrupt")
    assert not w.api.wrong, w.api.wrong


def results(w):
    return [b for m in w.api.requests[-1]["messages"] if isinstance(m["content"], list)
            for b in m["content"] if b["type"] == "tool_result"]


def test_list(w):
    """Closed at first; Ctrl+T opens it, it follows the agent, and stays open
    for the next start, also of a session that was stopped."""
    a = w.app("hello")
    a.see("done")
    assert "TaskCreate" in offered(w) and "TodoWrite" not in offered(w), offered(w)
    a.keys("\x14")                                   # nothing to show yet
    a.pump(0.5)
    assert "Tasks ·" not in a.text(), a.text()
    say(w, a, "plan it", *[task(n) for n in range(1, 8)])
    a.see("Tasks · 0 of 7 done")
    a.see("#5 step 5")
    assert "#6 step 6" not in a.text(), a.text()
    say(w, a, "go", update(1, status="completed"), update(7, status="in_progress", addBlockedBy=["2"]))
    a.see("1 of 7 done")
    a.see("#7 doing step 7 · waits for #2")
    a.keys("\x14")
    a.gone("Tasks ·")
    a.say("/todos")
    a.see("Tasks (1/7 done, 1 in progress)")
    a.see("#6 step 6")
    a.keys("\x14")
    a.see("Tasks · 1 of 7")
    a.close()
    w.stop_all()
    b = w.app("-c")
    b.see("Tasks · 1 of 7 done")
    b.keys("\x14")
    b.gone("Tasks ·")
    b.close()
    c = w.app("-c")
    c.see("> go")
    c.pump(0.5)
    assert "Tasks ·" not in c.text(), c.text()


def test_todowrite(w):
    """The other set, on the same list."""
    w.env["CLAUDE_CODE_ENABLE_TASKS"] = "0"
    a = w.app("hello")
    a.see("done")
    assert "TodoWrite" in offered(w) and "TaskCreate" not in offered(w), offered(w)
    a.keys("\x14")
    say(w, a, "plan it", ("TodoWrite", {"todos": [{"content": "one", "status": "pending", "activeForm": "One"}]}))
    a.see("Tasks · 0 of 1 done")


def test_enter_plan_mode(w):
    a = w.app("hello")
    a.see("done")
    assert "EnterPlanMode" in offered(w)
    n = len(w.api.requests)
    w.api.calls = [("EnterPlanMode", {})]
    a.say("rework all of it")
    a.see("Enter plan mode?")
    assert "plan mode on" not in a.text(), a.text()
    assert "ask again" not in a.text(), a.text()
    a.keys("2\r")
    a.see("tell fdx what to do differently")
    a.keys("not now\r")
    a.until("an answer", lambda: len(w.api.requests) > n + 1)
    assert "does not want plan mode" in str(results(w)[-1]) and "not now" in str(results(w)[-1]), results(w)[-1]
    a.gone("esc to interrupt")
    assert "plan mode on" not in a.text(), a.text()
    n = len(w.api.requests)
    w.api.calls = [("EnterPlanMode", {}), ("Write", {"file_path": "made", "content": "x"})]
    a.say("rework it after all")
    a.see("Enter plan mode?")
    a.keys("1\r")
    a.see("plan mode on")
    a.until("an answer", lambda: len(w.api.requests) > n + 2)
    assert "read-only" in str(results(w)[-1]), results(w)[-1]
    assert not os.path.exists(os.path.join(w.proj, "made"))


def printed(w, *calls):
    """The results of these calls in a run with -p."""
    w.api.calls = list(calls)
    rc, _, err = w.run("-p", "go")
    assert rc == 0, err
    return [str(b["content"]) for b in results(w)]


def test_hooks(w):
    h = Hooks(w).add("TaskCreated", before="case $p in *forbidden*) echo no such name >&2; exit 2;; esac;")
    h.add("TaskCompleted", before="case $p in *early*) echo '{\"decision\":\"block\",\"reason\":\"tests fail\"}'; exit 0;; esac;")
    out = printed(w, task(1, subject="forbidden"), task(1, subject="early"), task(2), update(1, status="completed"),
                  update(2, status="completed"), ("TaskList", {}))
    assert "EnterPlanMode" not in offered(w), "nobody can agree with -p"
    assert "no such name" in out[0] and results(w)[0].get("is_error"), out
    assert "#1" in out[1] and "#2" in out[2], out
    assert "tests fail" in out[3] and results(w)[3].get("is_error"), out
    assert "#1 [pending] early" in out[5] and "#2 [completed] step 2" in out[5], out
    e = h.wait("TaskCreated", 2)
    assert (e["task_id"], e["task_subject"], e["task_description"]) == ("1", "early", "the step"), e
    assert [e["task_id"] for e in h.seen("TaskCompleted")] == ["1", "2"], h.seen("TaskCompleted")


def test_rules(w):
    w.save(permissions={"deny": ["TaskUpdate"]})
    out = printed(w, task(1), update(1, status="completed"), ("TaskGet", {"taskId": "1"}))
    assert "denied by a permission rule" in out[1] and "Status: pending" in out[2], out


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
    print("TASK TEST " + ("FAILED" if failed else "PASSED"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
