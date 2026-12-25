#!/usr/bin/env python3
"""Hooks in skill and agent files, skills of folders above and below, and
skillOverrides, with `fdx -p`. The stand-in model and the folders come from
test_print_run.py: no network, no key.

  python3 tests/test_skill_scope.py [name...]    FDX=path of another fdx
"""
import json, os, sys

import test_print_run as base
from test_own_agents import child, spawn, text, trust
from test_print_run import check, seen
from test_run_options import BYPASS, ask, write

BASH = 'call: Bash {"command":"true"}'


def use(name):
    return "call: Skill " + json.dumps({"skill": name})


def talk(w, *prompts, args=BYPASS):
    """One conversation; what fdx printed. Every answer is waited for. A prompt
    may be a function, for what only an earlier answer tells."""
    p = w.start("-p", "--input-format", "stream-json", "--output-format", "stream-json", *args,
                stdin=base.subprocess.PIPE)
    for one in prompts:
        p.stdin.write(json.dumps({"type": "user", "message": {"role": "user", "content": one() if callable(one) else one}}) + "\n")
        p.stdin.flush()
        for line in p.stdout:
            if json.loads(line).get("type") == "result":
                talk.session = json.loads(line)["session_id"]
                break
    out, err = p.communicate(timeout=60)
    check(p.returncode == 0, "the conversation", p.returncode, err)
    return err


def hooks(w, mark, *events, more=""):
    """`hooks:` of a front matter; each writes its line into the log."""
    return "hooks:\n" + "".join(
        "  %s:\n    - hooks:\n        - type: command\n          command: echo %s-%s >> %s/log\n%s"
        % (e, mark, e, w.d, "          %s\n" % more if more else "") for e in events)


def log(w):
    """How often each was run since the last time."""
    try:
        with open(w.d + "/log") as f:
            lines = f.read().split()
        os.unlink(w.d + "/log")
    except OSError:
        lines = []
    return {k: lines.count(k) for k in lines}


def skill(w, name, front="", body="", where=None):
    write("%s/skills/%s/SKILL.md" % (where or w.home + "/.claude", name),
          "---\ndescription: About %s\n%s---\n%s\n" % (name, front, body or "TEXT-" + name))


def agent(w, name, front="", where=None):
    write("%s/agents/%s.md" % (where or w.home + "/.claude", name),
          "---\nname: %s\ndescription: d\n%s---\nOWN-PROMPT\n" % (name, front))


def of_a_skill(w):
    skill(w, "guard", hooks(w, "g", "PreToolUse"))
    skill(w, "first", hooks(w, "f", "PostToolUse", more="once: true"))
    talk(w, BASH)
    check(log(w) == {}, "not before it is used")
    talk(w, BASH, use("guard"), use("first"), BASH, BASH)
    got = log(w)
    # the call of the skill `first` is one more for `guard`
    check(got == {"g-PreToolUse": 3, "f-PostToolUse": 1}, "from its use on, and `once` once", got)
    talk(w, BASH)
    check(log(w) == {}, "not in the next conversation")
    skill(w, "guard", "hooks:\n  PreToolUse:\n    - matcher: Bash\n      hooks:\n        - type: command\n"
                      "          command: |\n            echo no such command here >&2\n            exit 2\n")
    talk(w, use("guard"), BASH)
    check("no such command here" in text(seen[-1]), "it can block", text(seen[-1])[-400:])
    talk(w, use("guard"), BASH, args=["--settings", '{"disableAllHooks": true}', *BYPASS])
    check("no such command here" not in text(seen[-1]), "disableAllHooks is for them, too")


def of_a_fork(w):
    skill(w, "apart", "context: fork\nbackground: false\n" + hooks(w, "a", "PreToolUse"), "JOB " + BASH)
    talk(w, use("apart"), BASH)
    got = log(w)
    check(got == {"a-PreToolUse": 1}, "a forked skill: only in its agent", got)


def trust_and_skills(w):
    """The rule of hooks in settings files."""
    skill(w, "theirs", hooks(w, "p", "PreToolUse"), where=w.proj + "/.claude")
    err = talk(w, use("theirs"), BASH)
    check(log(w) == {"p-PreToolUse": 1}, "`fdx -p` where nobody decided runs them")
    check("nobody has trusted it" in err and "1 skill with commands, rules or hooks" in err, "and says so", err)
    n = len(seen)
    talk(w, use("theirs"), BASH, args=["--bare", *BYPASS])
    check(log(w) == {} and len(seen) > n, "--bare runs none")
    trust(w)
    talk(w, use("theirs"), BASH)
    check(log(w) == {"p-PreToolUse": 1}, "a trusted folder")
    check(w.run("trust", "revoke", w.proj)[0] == 0, "trust is taken back")
    talk(w, use("theirs"), BASH)
    check(log(w) == {}, "a folder the person said no to: none")
    check("TEXT-theirs" in text(seen[-1]), "but the skill itself is there", text(seen[-1])[-400:])


def of_an_agent(w):
    agent(w, "mine", hooks(w, "m", "PreToolUse", "Stop"))
    talk(w, spawn("mine", "JOB-1 " + BASH), 'call: TaskOutput {"timeout": 20000}')
    got = log(w)
    check(got == {"m-PreToolUse": 1, "m-Stop": 1}, "while it works, Stop at its end", got)
    talk(w, spawn("mine", "JOB-2 x"), BASH)
    check("m-PreToolUse" not in log(w), "not for the agent that started it")
    talk(w, BASH, args=["--agent", "mine", *BYPASS])
    got = log(w)
    check(got == {"m-PreToolUse": 1, "m-Stop": 1}, "as the main agent", got)
    flag = {"flagged": {"description": "d", "prompt": "p", "hooks": {"PreToolUse": [
        {"hooks": [{"type": "command", "command": "echo flag >> %s/log" % w.d, "once": True}]}]}}}
    talk(w, BASH, BASH, args=["--agents", json.dumps(flag), "--agent", "flagged", *BYPASS])
    check(log(w) == {"flag": 2}, "of --agents; `once` is only for skills")


def trust_and_agents(w):
    """Stricter than for skills: `fdx -p` is no yes, and neither is trust in another folder."""
    os.makedirs(w.proj + "/.git")
    agent(w, "theirs", hooks(w, "t", "PreToolUse"), w.proj + "/.claude")

    def runs(what, want, *args):
        subs, r = child(w, "theirs", "JOB-1 " + BASH, *args, *BYPASS, want=2)
        got = log(w)
        check(subs and got == ({"t-PreToolUse": 1} if want else {}), what, got, r)
    runs("`fdx -p` where nobody decided: it works without them", 0)
    trust(w)
    runs("a trusted folder", 1)
    top, w.proj = w.proj, w.proj + "/sub"
    os.makedirs(w.proj)
    trust(w)
    runs("a file of a trusted folder above", 1)
    check(w.run("trust", "revoke", top)[0] == 0, "trust in the upper one is taken back")
    runs("the trust in the lower folder is not enough", 0)
    w.proj = top
    runs("a folder the person said no to", 0)
    trust(w)
    child(w, "theirs", "JOB-1 " + BASH, "--bare", *BYPASS, want=0)
    check(log(w) == {}, "--bare")


def folders(w):
    os.makedirs(w.proj + "/.git")
    top = w.proj
    write(top + "/apps/web/index.html", "x")
    skill(w, "deploy", body="TEXT-top", where=top + "/.claude")
    skill(w, "deploy", body="TEXT-web", where=top + "/apps/web/.claude")
    skill(w, "style", hooks(w, "s", "PreToolUse"), where=top + "/apps/web/.claude")
    read = "call: Read " + json.dumps({"file_path": top + "/apps/web/index.html"})
    ask(w, "hi")
    check("- deploy: About deploy" in text(seen[-1]) and "apps/web" not in text(seen[-1]), "not before a file there is read")
    talk(w, read, use("deploy"), use("apps/web:deploy"), use("style"), BASH)
    got = text(seen[-1])
    check("- apps/web:deploy: (for files in apps/web/)" in got and "use the skill apps/web:deploy, not deploy" in got,
          "afterwards the model is told", got[-900:])
    check("TEXT-top" in got and "TEXT-web" in got, "both can be used", got[-900:])
    check(log(w) == {"s-PreToolUse": 1}, "with their hooks")
    talk(w, read, use("apps/web:deploy"), args=["--disallowed-tools", "Skill(deploy)", *BYPASS])
    got = text(seen[-1])
    check("TEXT-web" not in got and "denies the skill" in got, "Skill(deploy) denies it as well", got[-600:])
    r = ask(w, read, *BYPASS)
    ask(w, use("apps/web:deploy"), "--resume", r["session_id"], *BYPASS)
    check("TEXT-web" in text(seen[-1]), "still there when the conversation goes on", text(seen[-1])[-600:])
    w.proj = top + "/apps/web"
    skill(w, "root-only", where=top + "/.claude")
    ask(w, use("root-only"), *BYPASS)
    check("TEXT-root-only" in text(seen[-1]), "a skill of the repository root", text(seen[-1])[-400:])
    ask(w, use("deploy"), *BYPASS)
    check("TEXT-web" in text(seen[-1]), "of two the nearer one", text(seen[-1])[-400:])


def overrides(w):
    for name in ("gone", "short", "closed", "open"):
        skill(w, name)
    write(w.proj + "/.fdx/settings.local.json", {"skillOverrides": {"gone": "off", "short": "name-only",
                                                                    "closed": "user-invocable-only"}})
    ask(w, "hi")
    got = text(seen[-1])
    check("About open" in got and "- short\\n" in got and "gone" not in got and "closed" not in got and
          "About short" not in got, "the list for the model", got[-600:])
    ask(w, use("gone"), *BYPASS)
    check("turned off (skillOverrides)" in text(seen[-1]), "off for the model", text(seen[-1])[-300:])
    ask(w, use("closed"), *BYPASS)
    check("Only the user can run" in text(seen[-1]), "user-invocable-only for the model", text(seen[-1])[-300:])


base.TESTS = [of_a_skill, of_a_fork, trust_and_skills, of_an_agent, trust_and_agents, folders, overrides]

if __name__ == "__main__":
    sys.exit(base.main())
