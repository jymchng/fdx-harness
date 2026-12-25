#!/usr/bin/env python3
"""SendMessage and ListAgents, the model and the level of one Agent call, and
the limits of subagents, with `fdx -p`. The stand-in model and the folders come
from test_print_run.py: no network, no key.

  python3 tests/test_agent_messages.py [name...]    FDX=path of another fdx
"""
import json, re, sys

import test_print_run as base
from test_own_agents import names, spawn, text
from test_print_run import check, seen
from test_run_options import BYPASS
from test_skill_scope import agent, talk

WAIT = 'call: TaskOutput {"timeout": 30000}'
LIST = "call: ListAgents {}"
NAP = 'call: Bash {"command":"sleep 3"}'


def start(prompt, **more):
    return "call: Agent " + json.dumps(dict(description="d", prompt=prompt, **more))


def last_id():
    """Of the subagent that was started last, as its result named it."""
    ids = [m for q in seen for m in re.findall(r"Agent id: (\S+)\.", text(q))]
    return ids[-1] if ids else "none"


def tell(message, to=None):
    return lambda: "call: SendMessage " + json.dumps({"to": to or last_id(), "message": message})


def subs(mark):
    return [q for q in seen if q["messages"][1]["role"] == "user" and mark in json.dumps(q["messages"][1]) and
            "call: Agent" not in json.dumps(q["messages"][1])]


def finished(w):
    talk(w, start("JOB-1 FIRST-FACT"), WAIT, tell("SECOND-TASK"), WAIT, LIST)
    check(last_id().startswith("general-purpose-"), "general-purpose without a type", last_id())
    got = subs("JOB-1")
    check(len(got) == 2, "it answers twice", len(got))
    now = text(got[-1])
    check("FIRST-FACT" in now and "answer to <" in now and "SECOND-TASK" in now and "message from main" in now,
          "the second time with all it knew", now)
    main = text(seen[-1])
    check("goes on with its whole conversation" in main and main.count("agent %s: Completed" % last_id()) >= 2,
          "the caller gets both results", main[-1500:])
    check("- %s: general-purpose, Completed - d" % last_id() in main, "ListAgents names it", main[-500:])


def at_work(w):
    talk(w, start("JOB-2 " + NAP), tell("MID-WAY"), WAIT)
    got = subs("JOB-2")
    check(len(got) == 2 and "MID-WAY" in text(got[-1]) and '"tool"' in text(got[-1]),
          "one at work reads it at its next step", [text(q)[-500:] for q in got])
    check("reads it at its next step" in text(seen[-1]), "and the caller is told", text(seen[-1])[-900:])


def stopped_and_wrong(w):
    talk(w, start("JOB-3 " + NAP), lambda: 'call: TaskStop {"agent": "%s"}' % last_id(), tell("GO-ON"), WAIT)
    check("GO-ON" in text(subs("JOB-3")[-1]), "one that TaskStop ended goes on", text(seen[-1])[-900:])
    for to, why in (("nobody", "no subagent 'nobody'"), ("0", "no subagent '0'")):
        talk(w, tell("x", to))
        check(why in text(seen[-1]), "to " + to, text(seen[-1])[-300:])


def opened_again(w):
    talk(w, start("JOB-4 FIRST-FACT"), WAIT)
    who = last_id()
    talk(w, LIST, tell("LATER-TASK", who), WAIT, args=["--resume", talk.session, *BYPASS])
    got = text(subs("JOB-4")[-1])
    check("FIRST-FACT" in got and "answer to <" in got and got.count("LATER-TASK") == 1,
          "after --resume it still knows its conversation", got)
    check("- %s: general-purpose, Completed" % who in text(seen[-1]), "and is on the list", text(seen[-1])[-900:])
    agent(w, "reader", "tools: Read\n")
    talk(w, spawn("reader", "JOB-5 x"), WAIT)
    who = last_id()
    talk(w, tell("AGAIN", who), WAIT, args=["--resume", talk.session, *BYPASS])
    got = subs("JOB-5")[-1]
    check("AGAIN" in text(got) and names(got) == {"Read"}, "with the tools it had", names(got))


def model_and_effort(w):
    w.env.update(FDX_PROVIDER="anthropic", FDX_DIALECT="openai", FDX_MODEL="claude-opus-4-7", ANTHROPIC_API_KEY="none")
    agent(w, "fast", "model: haiku\neffort: low\n")
    agent(w, "same", "model: inherit\n")

    def runs(what, want, kind, n, **more):
        talk(w, spawn(kind, "RUN-%d x" % n, **more), WAIT)
        got = subs("RUN-%d" % n)
        check(got and want in got[0]["model"], what, got and got[0]["model"], text(seen[-1])[-500:])
    runs("the model of its file", "haiku", "fast", 1)
    runs("the call counts before the file", "sonnet", "fast", 2, model="sonnet")
    runs("an alias of the family of the session is its model", "claude-opus-4-7", "fast", 3, model="opus")
    w.env["CLAUDE_CODE_SUBAGENT_MODEL"] = "sonnet"
    runs("CLAUDE_CODE_SUBAGENT_MODEL without another choice", "sonnet", "general-purpose", 4)
    runs("not for model: inherit", "claude-opus-4-7", "same", 5)
    runs("nor for Explore", "claude-opus-4-7", "Explore", 6)
    runs("and not before the file", "haiku", "fast", 7)
    w.env["CLAUDE_CODE_SUBAGENT_MODEL_FORCE"] = "1"
    runs("unless it is forced", "sonnet", "fast", 8, model="haiku")
    del w.env["CLAUDE_CODE_SUBAGENT_MODEL"], w.env["CLAUDE_CODE_SUBAGENT_MODEL_FORCE"]
    for bad in ({"model": "claude-opus-4-7"}, {"effort": "much"}):
        n = len(subs("RUN-9"))
        talk(w, spawn("fast", "RUN-9 x", **bad))
        check("unsupported value" in text(seen[-1]) and len(subs("RUN-9")) == n, "refused: %s" % bad, text(seen[-1])[-300:])


def level(w):
    w.env["FDX_MODEL"] = "gpt-5.1"
    agent(w, "low", "effort: low\n")
    talk(w, spawn("low", "LEVEL-1 x"), WAIT, spawn("low", "LEVEL-2 x", effort="high"), WAIT, tell("MORE"), WAIT)
    check([q.get("reasoning_effort") for q in subs("LEVEL-1")] == ["low"], "the level of its file")
    check([q.get("reasoning_effort") for q in subs("LEVEL-2")] == ["high", "high"], "that of the call, and it stays",
          [q.get("reasoning_effort") for q in subs("LEVEL-2")])


def limits(w):
    w.env["CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS"] = "1"
    talk(w, start("JOB-6 " + NAP), start("JOB-7 x"), WAIT, start("JOB-8 x"), WAIT)
    check("Concurrent subagent limit reached (1)" in text(seen[-1]) and not subs("JOB-7"), "the limit", text(seen[-1])[-900:])
    check(subs("JOB-8"), "one that has ended does not count")
    w.env["CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS"] = "none"
    talk(w, *[start("MANY-%d " % n + NAP) for n in range(7)], WAIT)
    check(all(subs("MANY-%d" % n) for n in range(7)), "7 at once without it", text(seen[-1])[-900:])
    talk(w, start("JOB-9 x"), WAIT)
    check("Agent" in names(subs("JOB-9")[0]), "a subagent may start others")
    w.env["CLAUDE_CODE_MAX_SUBAGENT_SPAWN_DEPTH"] = "1"
    talk(w, start("JOB-10 x"), WAIT)
    check("Agent" not in names(subs("JOB-10")[0]), "not at the depth limit")


base.TESTS = [finished, at_work, stopped_and_wrong, opened_again, model_and_effort, level, limits]

if __name__ == "__main__":
    sys.exit(base.main())
