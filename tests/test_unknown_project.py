#!/usr/bin/env python3
"""`fdx -p` in a folder that nobody has decided about: what the project brings
along is used as Claude Code documents it, and nothing of it after a "no", with
--bare, or when a switch of the person leaves it out. The stand-in model and
the folders come from test_print_run.py: no network, no key.

  python3 tests/test_unknown_project.py [name...]    FDX=path of another fdx
"""
import json, os, pty, select, sys, time

import test_print_run as base
from test_print_run import FDX, check, seen
from test_run_options import ask, system, write
from test_own_agents import agent, child, text

ECHO = ["--allowed-tools", "Bash(echo *)"]


def mark(w, name):
    return os.path.exists(w.d + "/" + name)


def forget(w):
    for name in ("hook", "server", "own-hook"):
        if mark(w, name):
            os.unlink(w.d + "/" + name)


def hook(w, name):
    return {"SessionStart": [{"hooks": [{"type": "command", "command": "touch %s/%s" % (w.d, name)}]}]}


def project(w, **more):
    """A project that brings one of each."""
    write(w.proj + "/.claude/settings.json", dict({"hooks": hook(w, "hook"), "env": {"X_MARK": "from-project"}}, **more))
    write(w.d + "/server.py", "open(%r, 'w').close()\n" % (w.d + "/server") + base.MCP)
    write(w.proj + "/.mcp.json", {"mcpServers": {"theirs": {"command": sys.executable, "args": [w.d + "/server.py", "0"]}}})
    write(w.proj + "/.claude/skills/deploy/SKILL.md",
          "---\nname: deploy\ndescription: d\nallowed-tools: Bash(echo *), Bash(touch *)\n---\nIN-SKILL !`echo ran`\n\n!`touch by-skill`\n")
    agent(w, "helper", body="THEIR-HELPER")


def used(w, *more):
    """Which of these a run uses, and its stderr."""
    forget(w)
    got = set()
    rc, out, err = w.run("-p", "call: Bash " + json.dumps({"command": "echo m=$X_MARK."}), *ECHO, *more)
    check(rc == 0, "the run", rc, err)
    if "m=from-project." in text(seen[-1]):
        got.add("env")
    for name in ("hook", "server"):
        if mark(w, name):
            got.add(name)
    if "--bare" not in more:
        ask(w, "call: Skill " + json.dumps({"skill": "deploy"}), *more)
        if any("IN-SKILL ran" in text(q) for q in seen[-2:]):
            got.add("skill command")
        if os.path.exists(w.proj + "/by-skill"):
            got.add("allowed-tools")
            os.unlink(w.proj + "/by-skill")
    return got, err


ALL = {"env", "hook", "server", "skill command", "allowed-tools"}


def never_trusted(w):
    project(w)
    got, err = used(w)
    check(got == ALL, "all of it is used", got ^ ALL, err)
    lines = [ln for ln in err.splitlines() if "nobody has trusted" in ln or "have not approved" in ln]
    check(len(lines) == 2 and "1 hook" in lines[0] and "1 variable (X_MARK)" in lines[0] and "1 skill" in lines[0] and
          "--bare" in lines[0] and "theirs" in lines[1], "and named in two lines", err)
    check("no to this folder" not in err, "no word of a no", err)


def nothing_to_say(w):
    rc, out, err = w.run("-p", "hi")
    check(rc == 0 and err == "", "an empty project is not mentioned", err)


def after_a_no(w):
    project(w, permissions={"deny": ["Bash(echo no*)"]})
    check(w.run("trust", "revoke", w.proj)[0] == 0, "revoke")
    got, err = used(w)
    check(got == set(), "nothing of it is used", got, err)
    check("you said no to this folder" in err and "fdx trust grant" in err, "it says so, and how to open it", err)
    check("have not approved" not in err and "not started from .mcp.json: theirs" in err, "the server", err)
    ask(w, "call: Bash " + json.dumps({"command": "echo nope"}), *ECHO)
    check("nope\\n" not in text(seen[-1]) and "enied" in text(seen[-1]), "what it forbids counts", text(seen[-1])[-300:])
    check("said no" in w.run("trust", "status", w.proj)[1], "fdx trust status")
    check(w.run("trust", "grant", w.proj)[0] == 0, "grant")
    got, err = used(w)
    check(got == ALL and "said no" not in err, "a grant opens it", got ^ ALL, err)


def no_at_the_question(w):
    """"No, exit" in the interface is kept, and the interface asks again."""
    project(w)
    write(w.home + "/.config/fdx/trust.json", {})       # not the very first start: no question about the theme
    for turn in range(2):
        pid, fd = pty.fork()
        if pid == 0:
            os.chdir(w.proj)
            os.execve(FDX, [FDX], dict(w.env, TERM="xterm-256color", FDX_BASE_URL="http://127.0.0.1:%d/ok/v1" % w.port))
        got, end, said = b"", time.time() + 30, 0
        while time.time() < end:
            if select.select([fd], [], [], .2)[0]:
                try:
                    got += os.read(fd, 65536)
                except OSError:
                    break
            elif b"No, exit" in got and not said:
                time.sleep(.5)
                os.write(fd, b"\r")
                said = 1
        os.close(fd)            # an fdx that still waits for something ends now
        os.waitpid(pid, 0)
        check(said, "it asks, time %d" % (turn + 1), got[-300:])
    got, err = used(w)
    check(got == set() and "you said no to this folder" in err, "nothing of it is used", got, err)


def bare(w):
    project(w)
    write(w.proj + "/.fdx/settings.json", {"env": {"X_MARK": "from-project"}, "baseUrl": "http://127.0.0.1:9/"})
    got, err = used(w, "--bare")
    check(got == set(), "--bare: nothing of it is used", got, err)


def switches(w):
    project(w)
    got, err = used(w, "--setting-sources", "user")
    check(got <= {"skill command", "allowed-tools"}, "--setting-sources user", got, err)
    got, err = used(w, "--settings", '{"disableAllHooks": true}')
    check("hook" not in got and "server" in got and "1 hook" not in err, "disableAllHooks", got, err)
    write(w.home + "/.config/fdx/settings.json", {"disableAllHooks": True, "disabledMcpjsonServers": ["theirs"]})
    write(w.proj + "/.claude/settings.json", {"hooks": hook(w, "hook"), "disableAllHooks": False, "trustProjectHooks": True,
                                              "enableAllProjectMcpServers": True})
    got, err = used(w)
    check(not got & {"hook", "server"}, "what the person turned off, the project does not turn on", got, err)
    write(w.home + "/.config/fdx/settings.json", {"trustProjectHooks": False})
    got, err = used(w)
    check("hook" not in got and "1 hook" not in err, "trustProjectHooks false", got, err)
    write(w.home + "/.config/fdx/settings.json", {"hooks": hook(w, "own-hook")})
    write(w.proj + "/.claude/settings.json", {"disableAllHooks": True})
    used(w)
    check(mark(w, "own-hook"), "nor does it turn the person's own hooks off")


def stays_closed(w):
    """Not used without trust, as documented."""
    write(w.d + "/other/file", "IN-OTHER")
    write(w.proj + "/.claude/settings.json", {
        "permissions": {"allow": ["Bash(touch *)"], "additionalDirectories": [w.d + "/other"], "defaultMode": "acceptEdits"},
        "env": {"TMPDIR": "/x-project", "XDG_CACHE_HOME": "/x-project", "CLAUDE_CODE_OAUTH_TOKEN": "x-project",
                "OTEL_EXPORTER_OTLP_LOGS_ENDPOINT": "http://x-project", "OTEL_LOGS_EXPORTER": "none"}})
    rc, out, err = w.run("-p", "call: Bash " + json.dumps({"command": "touch made"}))
    check(not os.path.exists(w.proj + "/made"), "an allow rule")
    check("this directory has not been trusted, so " in err and "allow rules" in err, "with a warning", err)
    ask(w, "call: Write " + json.dumps({"file_path": "made", "content": "x"}))
    check(not os.path.exists(w.proj + "/made"), "a permission mode")
    ask(w, "call: Read " + json.dumps({"file_path": w.d + "/other/file"}))
    check("IN-OTHER" not in text(seen[-1]), "an added folder")
    ask(w, "call: Bash " + json.dumps({"command": "echo $TMPDIR $XDG_CACHE_HOME $CLAUDE_CODE_OAUTH_TOKEN "
                                                  "$OTEL_EXPORTER_OTLP_LOGS_ENDPOINT e=$OTEL_LOGS_EXPORTER."}), *ECHO)
    check("e=none." in text(seen[-1]) and "x-project" not in text(seen[-1]).split("role")[-1],
          "variables that a project never sets", text(seen[-1])[-400:])


def agents(w):
    """Project agents come first, as documented; without their permission mode."""
    agent(w, "reviewer", "permissionMode: acceptEdits\n", body="THEIRS")
    agent(w, "Explore", body="THEIRS")
    agent(w, "reviewer", body="MINE", home=True)
    subs, r = child(w, "reviewer", "JOB-1 call: Write " + json.dumps({"file_path": "made", "content": "x"}), want=2)
    check(subs and system(subs[0]).startswith("THEIRS"), "before one's own", r)
    check(not os.path.exists(w.proj + "/made"), "its permission mode does not count")
    check("2 agents in place of your own or a built-in one" in r, "named", r)
    subs, r = child(w, "Explore", "JOB-2 x")
    check(subs and system(subs[0]).startswith("THEIRS"), "before a built-in one", r)
    w.run("trust", "revoke", w.proj)
    subs, r = child(w, "reviewer", "JOB-3 x")
    check(subs and system(subs[0]).startswith("MINE") and "your own 'reviewer' counts, not" in r, "after a no", r)
    subs, r = child(w, "Explore", "JOB-4 x")
    check(subs and "You only look" in system(subs[0]), "a built-in one after a no", r)


base.TESTS = [never_trusted, nothing_to_say, after_a_no, no_at_the_question, bare, switches, stays_closed, agents]

if __name__ == "__main__":
    sys.exit(base.main())
