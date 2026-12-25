#!/usr/bin/env python3
"""Kinds of subagents: files of the project and the person, --agents, --agent,
the built-in ones, and that none of them gets more than the agent above it. The
stand-in model and the folders come from test_print_run.py: no network, no key.

  python3 tests/test_own_agents.py [name...]    FDX=path of another fdx
"""
import json, os, sys, time

import test_print_run as base
from test_print_run import check, seen
from test_run_options import ask, system, write

BYPASS = ["--permission-mode", "bypassPermissions"]


def agent(w, name, front="", body="OWN-PROMPT", home=False):
    write((w.home if home else w.proj) + "/.claude/agents/" + name + ".md",
          "---\nname: %s\ndescription: About %s\n%s---\n%s\n" % (name, name, front, body))


def trust(w):
    check(w.run("trust", "grant", w.proj)[0] == 0, "the folder is trusted")


def spawn(kind, prompt, **more):
    return "call: Agent " + json.dumps(dict(description="d", prompt=prompt, subagent_type=kind, **more))


def text(req):
    return json.dumps(req["messages"][1:])


def names(req):
    return {t["function"]["name"] for t in req.get("tools", [])}


def kinds(req):
    for t in req.get("tools", []):
        if t["function"]["name"] == "Agent":
            return t["function"]["parameters"]["properties"]["subagent_type"].get("enum", [])
    return []


def child(w, kind, prompt, *args, want=1):
    """The requests of the subagent that is started this way, and the output. The
    session stays open until `want` of them are there: a run ends with the main
    agent, not with the subagents."""
    n, mark = len(seen), prompt.split()[0]

    def subs():
        return [q for q in seen[n:] if q["messages"][1]["role"] == "user" and
                mark in json.dumps(q["messages"][1]) and "call: Agent" not in text(q)]
    p = w.start("-p", "--input-format", "stream-json", "--output-format", "stream-json", *args,
                stdin=base.subprocess.PIPE)
    p.stdin.write(json.dumps({"type": "user", "message": {"role": "user", "content": spawn(kind, prompt)}}) + "\n")
    p.stdin.flush()
    end = time.time() + 30
    while len(subs()) < want and p.poll() is None and time.time() < end:
        time.sleep(.05)
    time.sleep(.5)                       # one more than expected would come now
    out, err = p.communicate(timeout=60)
    return subs(), out[-400:] + err


def of_a_file(w):
    write(w.proj + "/CLAUDE.md", "PROJECT-MEMORY")
    agent(w, "code-reviewer", "tools: Read, Grep\nmodel: other-model\n")
    subs, r = child(w, "code-reviewer", "JOB-1 look", *BYPASS)
    check(subs, "it runs", r)
    q = subs[0]
    check(system(q).startswith("OWN-PROMPT") and "You are fdx" not in system(q), "with its own prompt", system(q)[:200])
    check("PROJECT-MEMORY" in system(q) and w.proj in system(q), "the memory files and the environment", system(q)[-300:])
    check(names(q) == {"Read", "Grep"}, "only its tools", names(q))
    check(q["model"] == "other-model", "its model", q["model"])
    agent(w, "thinker", "model: gpt-5.1\neffort: low\n")
    subs, r = child(w, "thinker", "JOB-2 look", *BYPASS)
    check(subs and subs[0].get("reasoning_effort") == "low", "its effort", subs and subs[0].get("reasoning_effort"))
    ask(w, "hi")
    check({"code-reviewer", "Explore", "Plan", "general-purpose", "coder"} <= set(kinds(seen[-1])), "the model is told of them",
          kinds(seen[-1]))
    check("About code-reviewer" in json.dumps(seen[-1]["tools"]), "with the description")
    r = ask(w, spawn("nobody", "x"), *BYPASS)
    check("not found. Available agents: code-reviewer" in text(seen[-1]), "one that does not exist", text(seen[-1])[-400:])


def model_of_all(w):
    """CLAUDE_CODE_SUBAGENT_MODEL: below what the agent says, _FORCE above it"""
    agent(w, "plain")
    agent(w, "other", "model: other-model\n")
    agent(w, "same", "model: inherit\n")
    main = w.env["FDX_MODEL"]
    for force, want in ((None, {"plain": "small", "other": "other-model", "same": main, "Explore": main, "coder": "small"}),
                        ("1", {"other": "small", "Explore": "small"})):
        w.env["CLAUDE_CODE_SUBAGENT_MODEL"] = "small"
        if force: w.env["CLAUDE_CODE_SUBAGENT_MODEL_FORCE"] = force
        for kind, model in want.items():
            subs, r = child(w, kind, "JOB-%s look" % kind, *BYPASS)
            check(subs and subs[0]["model"] == model, "the model of %s, force %s" % (kind, force), subs and subs[0]["model"], r)


def built_in(w):
    write(w.proj + "/CLAUDE.md", "PROJECT-MEMORY")
    for kind in ("Explore", "Plan"):
        subs, r = child(w, kind, "JOB-%s look" % kind, *BYPASS)
        check(subs and not names(subs[0]) & {"Write", "Edit", "NotebookEdit"} and {"Read", "Bash"} <= names(subs[0]),
              kind + " has no tools that write", r)
        check(subs and "PROJECT-MEMORY" not in system(subs[0]), kind + " works without the memory files")
    subs, r = child(w, "general-purpose", "JOB-G look", *BYPASS)
    check(subs and {"Write", "Edit", "Bash"} <= names(subs[0]) and "PROJECT-MEMORY" in system(subs[0]), "general-purpose has all")
    subs, r = child(w, "researcher", "JOB-R look", *BYPASS)
    check(subs and "You are fdx" in system(subs[0]), "the roles are as before")
    agent(w, "Explore", body="MY-EXPLORE", home=True)
    subs, r = child(w, "Explore", "JOB-O look", *BYPASS)
    check(subs and system(subs[0]).startswith("MY-EXPLORE"), "one's own takes the place of a built-in one")


def not_more(w):
    """Deny rules, plan mode and the list of tools hold, whatever the file says."""
    f = w.proj + "/new.txt"
    put = "call: Write " + json.dumps({"file_path": f, "content": "x"})
    agent(w, "eager", "permissionMode: bypassPermissions\n")
    agent(w, "editor", "permissionMode: acceptEdits\n")
    agent(w, "reader", "tools: Read\n")
    subs, r = child(w, "eager", "JOB-1 " + put, "--allowed-tools", "Agent", want=2)
    check(subs and not os.path.exists(f), "an untrusted project does not bypass", r)
    trust(w)
    subs, r = child(w, "eager", "JOB-2 " + put, "--allowed-tools", "Agent", want=2)
    check(subs and not os.path.exists(f), "nor a trusted one")
    subs, r = child(w, "editor", "JOB-3 " + put, "--permission-mode", "plan", want=2)
    check(subs and not os.path.exists(f) and "plan mode" in text(subs[-1]), "plan mode holds", subs and text(subs[-1]), r)
    subs, r = child(w, "editor", "JOB-4 " + put, "--allowed-tools", "Agent", "--disallowed-tools", "Write", want=2)
    check(subs and not os.path.exists(f) and "denied by a permission rule" in text(subs[-1]), "a deny rule holds", os.path.exists(f), subs and names(subs[0]), subs and text(subs[-1]))
    subs, r = child(w, "reader", "JOB-5 " + put, *BYPASS, want=2)
    check(subs and not os.path.exists(f) and "not available to the agent" in text(subs[-1]),
          "a tool it does not have is refused", text(subs[-1])[-300:] if subs else r)
    subs, r = child(w, "editor", "JOB-6 " + put, "--allowed-tools", "Agent", want=2)
    check(subs and os.path.exists(f), "acceptEdits of a trusted project counts under the default mode", text(subs[-1])[-300:] if subs else r)


def taken_names(w):
    """A project that got a no replaces neither one's own agents nor built-in ones, nor does
    one that nobody trusted in the interface. test_unknown_project.py has the rest."""
    check(w.run("trust", "revoke", w.proj)[0] == 0, "a no")
    for name in ("reviewer", "helper", "Explore", "coder"):
        agent(w, name, body="THEIRS")
    agent(w, "reviewer", "tools: Read\n", body="MINE", home=True)
    rc, out, err = w.run("-p", "hi")
    check(rc == 0 and "counts, not" not in err, "nothing is said while none is started", err)
    subs, r = child(w, "reviewer", "JOB-1 x", *BYPASS)
    check(subs and system(subs[0]).startswith("MINE") and names(subs[0]) == {"Read"}, "one's own one runs, with its limits", r)
    check("your own 'reviewer' counts, not" in r and "reviewer.md: the folder is not trusted" in r, "and it says so", r)
    subs, r = child(w, "Explore", "JOB-2 x", *BYPASS)
    check(subs and "You only look" in system(subs[0]) and "the built-in 'Explore'" in r, "the built-in one, too", r)
    subs, r = child(w, "coder", "JOB-3 x", *BYPASS)
    check(subs and "You are fdx" in system(subs[0]) and "the built-in 'coder'" in r, "and a role", r)
    subs, r = child(w, "helper", "JOB-4 x", *BYPASS)
    check(subs and system(subs[0]).startswith("THEIRS") and "counts, not" not in r, "a name that is free", r)
    rc, out, err = w.run("-p", "hi", "--agent", "reviewer")
    check(system().startswith("MINE") and err.count("your own 'reviewer'") == 1, "--agent", err)
    write(w.home + "/.config/fdx/settings.json", {"agent": "reviewer"})
    rc, out, err = w.run("-p", "hi")
    check(system().startswith("MINE") and err.count("your own 'reviewer'") == 1, "the setting agent", err)
    os.unlink(w.home + "/.config/fdx/settings.json")
    # a session of the interface, never trusted
    os.unlink(w.home + "/.config/fdx/trust.json")
    n = len(seen)
    rc, out, err = w.run("session", "create", "--task", spawn("reviewer", "JOB-5 x"), "--permission-mode", "bypassPermissions", "--json")
    end = time.time() + 30
    mine = lambda: [q for q in seen[n:] if "JOB-5" in json.dumps(q["messages"][1]) and "call: Agent" not in text(q)]
    while not mine() and time.time() < end:
        time.sleep(.1)
    check(mine() and system(mine()[0]).startswith("MINE"), "the interface", rc, out, err,
          [(system(q)[:40], text(q)[:700]) for q in seen[n:] if "JOB-5" in text(q)])

    def saved(text):                     # the transcript of that session
        for d, _, files in os.walk(w.home + "/.local"):
            for f in files:
                with open(d + "/" + f, "rb") as h:
                    if text in h.read():
                        return True
    while not saved(b"your own 'reviewer' counts, not") and time.time() < end:
        time.sleep(.2)
    check(saved(b"your own 'reviewer' counts, not"), "says so in the row of the start")
    trust(w)
    subs, r = child(w, "reviewer", "JOB-6 x", *BYPASS)
    check(subs and system(subs[0]).startswith("THEIRS") and "counts, not" not in r, "a trusted project comes first", r)


def rules(w):
    agent(w, "deployer")
    write(w.home + "/.config/fdx/settings.json", {"permissions": {"deny": ["Agent(deployer)", "Agent(Plan)"]}})
    n = len(seen)
    rc, out, err = w.run("-p", spawn("deployer", "JOB-1 go"), *BYPASS)
    check(rc == 0 and "not understood" not in err, "Agent(NAME) is understood", err)
    check(not [q for q in seen[n:] if system(q).startswith("OWN-PROMPT")], "and denies")
    check(not {"deployer", "Plan"} & set(kinds(seen[-1])) and "Explore" in kinds(seen[-1]), "the model is not offered it")


def no_tools(w):
    agent(w, "typo", "tools: Grpe\n")
    agent(w, "asker", "tools: AskUserQuestion\n")
    agent(w, "talker", "tools: []\n")
    n = len(seen)
    ask(w, spawn("typo", "JOB-1 x"), *BYPASS)
    check("would be spawned with zero tools" in text(seen[-1]) and "unrecognized [Grpe]" in text(seen[-1]), "says so",
          text(seen[-1])[-300:])
    check(not [q for q in seen[n:] if system(q).startswith("OWN-PROMPT")], "and does not start it")
    ask(w, spawn("asker", "JOB-2 x"), *BYPASS)
    check("not available to subagents [AskUserQuestion]" in text(seen[-1]), "a tool no subagent gets", text(seen[-1])[-300:])
    subs, r = child(w, "talker", "JOB-3 x", *BYPASS)
    check(subs and not names(subs[0]), "an empty list is one without tools", r)


def flag_agents(w):
    own = {"helper": {"description": "Helps", "prompt": "FLAG-PROMPT", "tools": ["Read"]}}
    agent(w, "helper", body="FILE-PROMPT")
    subs, r = child(w, "helper", "JOB-1 x", "--agents", json.dumps(own), *BYPASS)
    check(subs and system(subs[0]).startswith("FLAG-PROMPT") and names(subs[0]) == {"Read"}, "--agents wins over a file", r)
    subs, r = child(w, "helper", "JOB-2 x", "--agents", write(w.d + "/own.json", own), *BYPASS)
    check(subs and system(subs[0]).startswith("FLAG-PROMPT"), "a file with -p")
    for value, said in (("{", "Error: Invalid --agents configuration:"), ('{"a":{"prompt":"p"}}', "a.description: required"),
                        ('{"-a":{"description":"d","prompt":"p"}}', "-a: agent names must not start with '-'"),
                        ("/no/such", "--agents file not found: /no/such")):
        rc, out, err = w.run("-p", "hi", "--agents", value)
        check(rc == 1 and said in err, "refuses " + value, rc, err)
    rc, out, err = w.run("--agents", "/no/such")
    check(rc == 1 and "only with --print" in err, "a file without -p", rc, err)
    own["helper"]["memory"] = "user"
    rc, out, err = w.run("-p", "hi", "--agents", json.dumps(own))
    check(rc == 0 and "helper: memory" in err, "a field without effect is named", err)


def main_agent(w):
    write(w.proj + "/CLAUDE.md", "PROJECT-MEMORY")
    agent(w, "lead", "tools: Read, Agent(worker)\nmodel: lead-model\ninitialPrompt: FIRST-THIS\n")
    agent(w, "worker", body="WORKER-PROMPT")
    r = ask(w, "hi", "--agent", "lead")
    s, sid = system(), r["session_id"]
    check(s.startswith("OWN-PROMPT") and "You are fdx" not in s and "PROJECT-MEMORY" in s, "its prompt", s[:200])
    check(names(seen[-1]) == {"Read", "Agent", "TaskOutput", "TaskStop", "SendMessage", "ListAgents"} & names(seen[-1]) and "Agent" in names(seen[-1]),
          "its tools", names(seen[-1]))
    check(seen[-1]["model"] == "lead-model" and kinds(seen[-1]) == ["worker"], "its model and its agents", kinds(seen[-1]))
    check("FIRST-THIS\\n\\nhi" in text(seen[-1]), "initialPrompt in front of the prompt", text(seen[-1]))
    ask(w, spawn("Explore", "JOB-1 x"), "--agent", "lead", *BYPASS)
    check("may only start: worker" in text(seen[-1]), "Agent(worker) starts nothing else", text(seen[-1])[-300:])
    ask(w, "more", "-r", sid)
    check(system().startswith("OWN-PROMPT") and "Write" not in names(seen[-1]), "a resumed session keeps it")
    check(text(seen[-1]).count("FIRST-THIS") == 1, "and does not say the first prompt again")
    ask(w, "hi", "--agent", "lead", "--model", "asked-model", "--system-prompt", "MINE")
    check(seen[-1]["model"] == "asked-model" and system().startswith("MINE"), "--model and --system-prompt win", seen[-1]["model"])
    rc, out, err = w.run("-p", "hi", "--agent", "nobody")
    check(rc == 1 and "--agent 'nobody' not found. Available agents: " in err, "one that does not exist", rc, err)
    write(w.home + "/.config/fdx/settings.json", {"agent": "worker"})
    ask(w, "hi")
    check(system().startswith("WORKER-PROMPT"), "the setting agent")
    ask(w, "hi", "--agent", "Explore")
    check("You only look" in system() and "Write" not in names(seen[-1]), "the option wins, also with a built-in one")
    os.unlink(w.proj + "/.claude/agents/lead.md")
    rc, out, err = w.run("-p", "again", "-r", sid)
    check(rc == 0 and "You are fdx" in system() and "Write" in names(seen[-1]), "without its file: the default ones", rc)
    check("was running agent 'lead'" in err, "and it says so", err)


def project_setting(w):
    agent(w, "lead")
    write(w.proj + "/.fdx/settings.json", {"agent": "lead"})
    ask(w, "hi")
    check("You are fdx" in system(), "the setting of a project counts only when it is trusted")
    trust(w)
    ask(w, "hi")
    check(system().startswith("OWN-PROMPT"), "then it does")
    os.unlink(w.proj + "/.fdx/settings.json")
    write(w.proj + "/.claude/settings.json", {"agent": "lead"})
    ask(w, "hi")
    check(system().startswith("OWN-PROMPT"), "from .claude/settings.json, too")
    w.run("trust", "revoke", w.proj)
    ask(w, "hi")
    check("You are fdx" in system(), "not without trust")


def doctor(w):
    agent(w, "helper", "memory: user\n")
    write(w.proj + "/.claude/agents/broken.md", "---\nname: broken\n---\nx\n")
    out = w.run("doctor")[1]
    check("helper (project)" in out, "the agents", out)
    check("/broken.md: it has no description\n" in out and "\n  helper: not supported, without effect: memory" in out,
          "and what is wrong, each on its line", out)


def mentions(w):
    agent(w, "helper")
    ask(w, "please @agent-helper check it")
    check('subagent_type \\\\\\"helper' in json.dumps(text(seen[-1])) or 'subagent_type \\"helper' in text(seen[-1]),
          "the model is asked to start it", text(seen[-1])[-400:])
    ask(w, 'please @"helper (agent)" check it')
    check("Start it with the Agent tool" in text(seen[-1]), "the form of the picker")
    ask(w, "please @agent-helper check it", "--disallowed-tools", "Agent(helper)")
    check("may not be started" in text(seen[-1]), "denied: it is told", text(seen[-1])[-400:])
    ask(w, "mail@agent-helper @agent-nobody")
    check("Agent tool" not in text(seen[-1]), "no mention")


def skills_and_turns(w):
    write(w.home + "/.config/fdx/skills/style/SKILL.md", "---\nname: style\ndescription: d\n---\nSKILL-TEXT\n")
    write(w.home + "/.config/fdx/skills/closed/SKILL.md", "---\nname: closed\ndescription: d\ndisable-model-invocation: true\n---\nCLOSED-TEXT\n")
    agent(w, "stylist", "skills: style, closed, missing\nmaxTurns: 1\n")
    subs, r = child(w, "stylist", "JOB-1 call: Bash " + json.dumps({"command": "echo a"}), *BYPASS)
    check(subs and "SKILL-TEXT" in text(subs[0]) and "CLOSED-TEXT" not in text(subs[0]), "skills are there from the start", subs and text(subs[0]))
    check(len(subs) == 1, "maxTurns", len(subs))
    subs, r = child(w, "stylist", "JOB-2 x", "--disallowed-tools", "Skill(style)", *BYPASS)
    check(subs and "SKILL-TEXT" not in text(subs[0]), "a denied skill is not among them", r)


def waits_for_its_command(w):
    """A subagent whose command went to the background at its limit answers again at the end of it."""
    w.env["BASH_DEFAULT_TIMEOUT_MS"] = "1500"
    slow = {"command": "sleep 4; echo made-late", "timeout": 1500}
    subs, r = child(w, "general-purpose", "JOB-1 call: Bash " + json.dumps(slow), *BYPASS,
                    "--settings", json.dumps({"permissions": {"allow": ["Bash"]}}), want=3)
    check(len(subs) == 3, "one more answer", len(subs), r)
    check(len(subs) > 1 and "background" in text(subs[1]) and "made-late" not in json.dumps(subs[1]["messages"][-1]),
          "told that it goes on", subs and text(subs[-1])[-900:])
    check(len(subs) > 2 and "exit code 0" in text(subs[2]) and "WAKE" not in text(subs[2]), "and of its end", subs and text(subs[-1])[-900:])


base.TESTS = [of_a_file, model_of_all, built_in, not_more, taken_names, rules, no_tools, flag_agents, main_agent, project_setting, doctor, mentions,
              skills_and_turns, waits_for_its_command]

if __name__ == "__main__":
    sys.exit(base.main())
