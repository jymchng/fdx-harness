#!/usr/bin/env python3
"""fdx - tests of the skills that come with it, with the real programs and a
stand-in for the model: /code-review with its level, flags and target,
/security-review, /debug, one's own of the same name, disableBundledSkills.

    python3 tests/pty_bundled_skills.py [name...]    FDX_BIN=path of another fdx
"""
import json
import os
import subprocess
import sys
import threading

from pty_daily_use import BIN
from pty_thinking import World
from pty_trust import time_limit

REVIEW = "Review a change for bugs"


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def said(q):
    return json.dumps(q["messages"])


def reviews(w):
    """The requests of the agents that review; the main one never gets the text."""
    return [q for q in w.api.requests if REVIEW in json.dumps(q["messages"][0])]


def kept(w):
    path = os.path.join(w.env["HOME"], ".config/fdx/code-review.json")
    return json.load(open(path)) if os.path.exists(path) else None


def run(w, *args, rc=0, **env):
    """One answer of `fdx -p`, and the requests it made."""
    n = len(w.api.requests)
    p = subprocess.run([BIN, "-p", "--output-format", "json", *args], cwd=w.proj, env=dict(w.env, **env), text=True,
                       stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
    assert p.returncode == rc, (args, p.returncode, p.stdout, p.stderr)
    return json.loads(p.stdout), w.api.requests[n:], p.stderr


def test_review(w):
    """In an agent of its own, in the background; the level is remembered."""
    a = w.app("hello")
    a.see("done")
    a.say("/code-review high --max-findings 3 main...my-feature")
    a.see("for the skill code-review")
    a.until("a review", lambda: reviews(w))
    a.gone("esc to interrupt")
    q = reviews(w)[0]
    assert "main...my-feature" in said(q) and "At most 3;" in said(q), said(q)
    assert "Leave out nits and pre-existing bugs" in said(q), said(q)
    assert q["output_config"]["effort"] == "high", q.get("output_config")
    assert kept(w) == {"level": "high", "maxFindings": 3}, kept(w)
    n = len(reviews(w))
    a.say("/review --include-nits")
    a.see("Reusing high effort, the level you typed last time")
    a.until("a second review", lambda: len(reviews(w)) > n)
    a.gone("esc to interrupt")
    q = reviews(w)[-1]
    assert q["output_config"]["effort"] == "high" and "At most 3;" in said(q), q.get("output_config")
    assert "Leave out pre-existing bugs" in said(q), said(q)
    # its report starts a turn of its own; one that comes later would be counted below
    a.until("the report of the second review", lambda: json.dumps(w.api.requests[-1]["messages"]).count(" reports:") >= 2)
    a.gone("esc to interrupt")
    n = len(w.api.requests)
    a.say("/code-review --fixx")
    a.see("The skill code-review did not run")
    a.see("does not know --fixx")
    assert len(w.api.requests) == n, w.api.requests[n:]


def test_second_waits(w):
    """While one runs, the next is waited for."""
    go = threading.Event()
    answer = w.api.claude

    def slow(d):
        if REVIEW in json.dumps(d["messages"][0]):
            go.wait(40)
        return answer(d)
    w.api.claude = slow
    try:
        a = w.app("hello")
        a.see("done")
        a.say("/code-review")
        a.until("the first", lambda: len(reviews(w)) == 1)
        a.gone("esc to interrupt")
        a.say("/code-review src")
        a.until("the second", lambda: len(reviews(w)) == 2)
        a.pump(1)
        assert "esc to interrupt" in a.text(), a.text()
        n = len(w.api.requests)
        go.set()
        a.until("its answer", lambda: any("an agent of its own worked on it" in said(q) for q in w.api.requests[n:]))
        a.gone("esc to interrupt")
    finally:
        go.set()


def test_print(w):
    """fdx -p waits for the review and remembers no level."""
    r, qs, _ = run(w, "/code-review low --comment 12 $1 !`touch %s/ran`" % w.base)
    q = [q for q in qs if REVIEW in json.dumps(q["messages"][0])]
    assert len(q) == 1 and q[0]["output_config"]["effort"] == "low" and "Post each finding" in said(q[0]), qs
    assert "12 $1 !`touch" in said(q[0]) and not os.path.exists(w.base + "/ran"), said(q[0])
    assert "an agent of its own worked on it" in said(qs[-1]) and r["result"], r
    assert kept(w) is None, kept(w)
    _, qs, _ = run(w, "/code-review ultra")
    assert any(REVIEW in json.dumps(q["messages"][0]) for q in qs), qs
    r, qs, err = run(w, "/review --max-findings none", rc=1)
    assert not qs and "--max-findings needs a number" in err, (r, err)


def test_security_review(w):
    def git(*args):
        subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args], cwd=w.proj, env=w.env,
                       check=True, capture_output=True)
    git("init", "-q", "-b", "main")
    git("add", "-A")
    git("commit", "-qm", "first")
    r, qs, err = run(w, "/security-review", rc=1)       # no origin, no answer
    assert not qs and "ambiguous argument" in err + r["result"], (r, err)
    git("update-ref", "refs/remotes/origin/main", "HEAD")
    git("symbolic-ref", "refs/remotes/origin/HEAD", "refs/remotes/origin/main")
    write(w.proj + "/login.c", "int x;\n")
    git("add", "-A")
    git("commit", "-qm", "of-the-branch")
    _, qs, _ = run(w, "/security-review the paste path")
    assert "of-the-branch" in said(qs[0]) and "login.c" in said(qs[0]) and "the paste path" in said(qs[0]), said(qs[0])


def test_debug(w):
    first, qs, _ = run(w, "/debug it hangs")
    text = said(qs[0])
    assert "it hangs" in text and "FDX_DEBUG" not in text and "Debug logging was off until now" in text, text
    path = text.split("Log of this session: ")[1].split("\\n")[0]
    assert os.path.isfile(path), path
    w.api.calls = [("Read", {"file_path": path}), ("Grep", {"pattern": "INFO|DEBUG", "path": path}),
                   ("Read", {"file_path": os.path.join(os.path.dirname(path), "other.log")}), ("Write", {"file_path": path, "content": "x"})]
    write(os.path.join(os.path.dirname(path), "other.log"), "not for it\n")
    _, qs, _ = run(w, "-r", first["session_id"], "/debug", FDX_LOG_LEVEL="debug")
    assert "Debug logging is on." in said(qs[0]), said(qs[0])
    results = [b for m in qs[-1]["messages"] if isinstance(m["content"], list) for b in m["content"] if b["type"] == "tool_result"][-4:]
    assert [bool(r.get("is_error")) for r in results] == [False, False, True, True], results
    assert "INFO" in str(results[0]["content"]) or "DEBUG" in str(results[0]["content"]), results[0]
    w.api.calls = [("Read", {"file_path": path})]            # only for /debug
    _, qs, _ = run(w, "-r", first["session_id"], "hello")
    assert "is outside the project" in said(qs[-1]), said(qs[-1])


def test_own_and_off(w):
    """One's own of the same name wins; off, they are not there; /skills never shows them."""
    _, qs, _ = run(w, "hello")
    assert "- code-review: " in said(qs[0]) and "- simplify: " in said(qs[0]), said(qs[0])
    assert "- debug: " not in said(qs[0]), said(qs[0])
    a = w.app("hello")
    a.see("done")
    a.say("/skills")
    a.see("No skills found")
    a.say("/reload-skills")
    a.see("Reloaded 0 skills.")
    a.keys("/simpl")
    a.see("Clean up the changed code")
    a.keys("\x1b")
    a.keys("\x15")
    a.close()
    w.stop_all()
    write(w.proj + "/.fdx/skills/simplify/SKILL.md", "---\ndescription: Mine\n---\nMY-SIMPLIFY $ARGUMENTS\n")
    write(w.proj + "/.fdx/skills/review/SKILL.md", "---\ndescription: Mine\n---\nMY-REVIEW\n")
    a = w.app("hello")
    a.see("done")
    a.say("/simplify it")
    a.until("its text", lambda: "MY-SIMPLIFY it" in said(w.api.requests[-1]))
    a.gone("esc to interrupt")
    a.say("/review")
    a.until("its text", lambda: "MY-REVIEW" in said(w.api.requests[-1]))
    a.gone("esc to interrupt")
    a.say("/skills")
    a.see("Skills (2)")
    assert "/verify" not in a.text(), a.text()
    a.keys("\x1b")
    a.close()
    w.stop_all()
    w.save(disableBundledSkills=True)
    _, qs, _ = run(w, "hello")
    assert "- code-review: " not in said(qs[0]) and "- simplify: Mine" in said(qs[0]), said(qs[0])
    assert "security-review" not in said(qs[0]), said(qs[0])
    _, qs, _ = run(w, "/verify")
    assert "no command or skill /verify" in said(qs[0]), said(qs[0])


def test_rules(w):
    """A rule for either name holds for both."""
    for rule, name in (("Skill(review)", "code-review"), ("Skill(code-review)", "review")):
        w.api.calls = [("Skill", {"skill": name})]
        _, qs, _ = run(w, "go", "--disallowedTools", rule)
        assert "- code-review: " not in said(qs[0]), said(qs[0])
        assert not any(REVIEW in json.dumps(q["messages"][0]) for q in qs), qs
        assert "denie" in said(qs[-1]), said(qs[-1])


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
    print("BUNDLED SKILLS " + ("FAILED" if failed else "PASSED"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
