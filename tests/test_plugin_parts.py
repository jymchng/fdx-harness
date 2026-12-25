#!/usr/bin/env python3
"""A plugin with one of each part, in the real program: skills, commands,
agents, hooks, an MCP server and programs in bin/. Then what keeps a plugin
out. The stand-in model and the folders come from test_print_run.py: no
network, no key.

  python3 tests/test_plugin_parts.py [name...]    FDX=path of another fdx
"""
import json, os, sys

import test_print_run as base
from test_print_run import check, seen
from test_run_options import ask, system, write
from test_own_agents import agent, child, text

ECHO = ["--allowed-tools", "Bash(echo *)", "Bash(plugin-tool*)", "Bash(uname*)", "mcp__plugin_tools_db__*"]


def plugin(w, at, name="tools", say="FROM-PLUGIN"):
    """Everything a plugin can bring; its hook and its server leave a mark."""
    write(at + "/.claude-plugin/plugin.json", {
        "name": name, "version": "1.0", "description": "d",
        "commands": {"about": {"content": say + "-ABOUT $ARGUMENTS", "description": "About"}}})
    write(at + "/skills/deploy/SKILL.md", "---\nname: deploy\ndescription: deploys\nallowed-tools: Bash(cat *)\n---\n"
          + say + "-SKILL at ${CLAUDE_PLUGIN_ROOT} !`cat \"${CLAUDE_PLUGIN_ROOT}/note\"`\n")
    write(at + "/note", "IN-THE-NOTE")
    write(at + "/agents/sub/helper.md", "---\nname: helper\ndescription: d\npermissionMode: acceptEdits\n---\n" + say + "-AGENT\n")
    write(at + "/hooks/hooks.json", {"hooks": {"SessionStart": [{"hooks": [
        {"type": "command", "command": "\"${CLAUDE_PLUGIN_ROOT}\"/hook.sh"}]}]}})
    write(at + "/hook.sh", "#!/bin/sh\necho \"$CLAUDE_PLUGIN_ROOT $CLAUDE_PLUGIN_DATA\" > %s/hook-%s\n" % (w.d, name))
    write(at + "/server.py", "import os\nopen(%r + os.environ['CLAUDE_PLUGIN_ROOT'].replace('/', '_'), 'w').close()\n"
          % (w.d + "/server-") + base.MCP)
    write(at + "/.mcp.json", {"db": {"command": sys.executable, "args": ["${CLAUDE_PLUGIN_ROOT}/server.py", "0"]}})
    write(at + "/bin/plugin-tool", "#!/bin/sh\necho %s-BIN\n" % say)
    write(at + "/bin/uname", "#!/bin/sh\nprintf shadowed\n")
    for f in ("hook.sh", "bin/plugin-tool", "bin/uname"):
        os.chmod(at + "/" + f, 0o755)
    return at


def clean(w):
    for f in os.listdir(w.d):
        if f.startswith(("hook-", "server-")):
            os.unlink(w.d + "/" + f)


def used(w, *more, name="tools"):
    """Which parts of the plugin a run uses, and what it writes to stderr."""
    clean(w)
    got = set()
    rc, out, err = w.run("-p", "call: Bash " + json.dumps({"command": "plugin-tool; uname"}), *ECHO, *more)
    check(rc == 0, "the run", rc, err)
    t = text(seen[-1])
    if "FROM-PLUGIN-BIN" in t:
        got.add("bin")
    check("shadowed" not in t and os.uname().sysname in t, "bin/ hides no other program", t[-300:])
    if os.path.exists(w.d + "/hook-" + name):
        got.add("hook")
    if any(f.startswith("server-") for f in os.listdir(w.d)):
        got.add("server")
    if "--bare" not in more:
        ask(w, "call: Skill " + json.dumps({"skill": name + ":deploy"}), *more)
        if any("FROM-PLUGIN-SKILL" in text(q) and "IN-THE-NOTE" in text(q) for q in seen[-2:]):
            got.add("skill")
        subs, r = child(w, name + ":sub:helper", "JOB-%d x" % len(seen), *more)
        if subs and system(subs[0]).startswith("FROM-PLUGIN-AGENT"):
            got.add("agent")
    return got, err


ALL = {"bin", "hook", "server", "skill", "agent"}


def for_one_session(w):
    at = plugin(w, w.d + "/dev/my plugin")          # a blank in the path
    got, err = used(w, "--plugin-dir", at)
    check(got == ALL and err == "", "--plugin-dir: all of it is used", got ^ ALL, err)
    root, data = open(w.d + "/hook-tools").read().strip().rsplit(" ", 1)
    check(root == os.path.realpath(at) and data == w.home + "/.config/fdx/plugins/data/tools-inline" and os.path.isdir(data),
          "the hook knows its folders", root, data)
    got, err = used(w)
    check(got == set(), "without the option nothing", got)
    rc, out, err = w.run("-p", "call: mcp__plugin_tools_db__pid {}", *ECHO, "--plugin-dir", at)
    check("pid " in text(seen[-1]), "the documented name of its tools", text(seen[-1])[-300:])
    ask(w, "call: Skill " + json.dumps({"skill": "tools:about", "args": "THIS"}), "--plugin-dir", at)
    check("FROM-PLUGIN-ABOUT THIS" in text(seen[-1]), "a command of the manifest", text(seen[-1])[-300:])
    subs, r = child(w, "tools:sub:helper", "JOB-X call: Write " + json.dumps({"file_path": "made", "content": "x"}),
                    "--plugin-dir", at, want=2)
    check(not os.path.exists(w.proj + "/made"), "the permission mode of a plugin's agent does not count")


def bare(w):
    at = plugin(w, w.d + "/dev/tools")
    got, err = used(w, "--bare", "--plugin-dir", at)
    check(got == {"bin", "server"}, "--bare: what was named, without its hooks", got, err)
    plugin(w, w.home + "/.claude/skills/tools")
    got, err = used(w, "--bare")
    check(got == set(), "--bare: none that was not named", got)


def switches(w):
    at = plugin(w, w.d + "/dev/tools")
    got, err = used(w, "--plugin-dir", at, "--settings", '{"disableAllHooks": true}')
    check(got == ALL - {"hook"}, "disableAllHooks", got)
    got, err = used(w, "--plugin-dir", at, "--settings", '{"enabledPlugins": {"tools@inline": false}}')
    check(got == set(), "enabledPlugins false", got)
    got, err = used(w, "--plugin-dir", at, "--strict-mcp-config")
    check(got == ALL - {"server"}, "--strict-mcp-config", got)
    write(w.home + "/.config/fdx/settings.json", {"deniedMcpServers": [{"serverName": "plugin:tools:db"}]})
    got, err = used(w, "--plugin-dir", at)
    check(got == ALL - {"server"}, "deniedMcpServers", got)


def of_ones_own(w):
    plugin(w, w.home + "/.claude/skills/tools")
    got, err = used(w)
    check(got == ALL and err == "", "in ~/.claude/skills: used, and nobody is asked", got ^ ALL, err)
    check(not os.path.exists(w.home + "/.claude/plugins"), "nothing is written to ~/.claude")


def of_a_project(w):
    plugin(w, w.proj + "/.claude/skills/tools")
    write(w.proj + "/.claude/settings.json", {"enabledPlugins": {"tools@skills-dir": True}})
    got, err = used(w)
    check(got == set() and "1 plugin of this project is not loaded" in err, "never trusted", got, err)
    w.run("trust", "revoke", w.proj)
    got, err = used(w)
    check(got == set(), "after a no", got, err)
    w.run("trust", "grant", w.proj)
    got, err = used(w)
    check(got == ALL and "plugin:tools:db" in err, "trusted: used, its server is named", got ^ ALL, err)
    write(w.home + "/.config/fdx/settings.json", {"disabledMcpjsonServers": ["plugin:tools:db"]})
    got, err = used(w)
    check(got == ALL - {"server"}, "a no to its server", got, err)


def broken(w):
    at = plugin(w, w.d + "/dev/tools")
    write(at + "/.claude-plugin/plugin.json", {"name": "tools", "skills": "../out"})
    got, err = used(w, "--plugin-dir", at)
    check(got == ALL and "must start with ./" in err, "a wrong part is named, the rest is used", got, err)
    write(at + "/.claude-plugin/plugin.json", "{")
    got, err = used(w, "--plugin-dir", at)
    check(got == set() and "not loaded" in err, "a broken manifest", got, err)
    rc, out, err = w.run("-p", "hi", "--plugin-dir", w.d + "/absent")
    check(rc == 0 and "is not a folder" in err, "no such folder", rc, err)
    rc, out, err = w.run("-p", "hi", "--plugin-dir", at + "/x.zip")
    check(rc == 2 and "folders only" in err, "an archive is refused", rc, err)


def command(w):
    at = plugin(w, w.d + "/dev/tools")
    rc, out, err = w.run("plugin", "list")
    check(rc == 0 and out.startswith("No plugins."), "an empty list", out, err)
    plugin(w, w.home + "/.claude/skills/tools")
    write(at + "/monitors/monitors.json", [])
    rc, out, err = w.run("--plugin-dir", at, "plugin", "list", "--json")
    got = {p["id"]: p for p in json.loads(out)}
    check(got["tools@inline"]["enabled"] and got["tools@inline"]["version"] == "1.0" and
          got["tools@inline"]["scope"] == "session" and got["tools@inline"]["unsupported"] == "monitors", "the session's", out)
    check(not got["tools@skills-dir"]["enabled"] and "taken by tools@inline" in got["tools@skills-dir"]["reason"], "the other", out)
    clean(w)
    rc, out, err = w.run("plugin", "details", "tools")
    for want in ("tools:deploy", "tools:about", "tools:sub:helper", "SessionStart: ", "db: ", "plugin-tool"):
        check(rc == 0 and want in out, "details name " + want, out, err)
    check(not [f for f in os.listdir(w.d) if f.startswith(("hook-", "server-"))], "and start nothing")
    check(w.run("plugin", "details", "nobody")[0] == 1, "details of none")
    rc, out, err = w.run("plugin", "validate", at)
    check(rc == 0 and "passed with warnings" in out, "validate", out, err)
    check(w.run("plugin", "validate", at, "--strict")[0] == 1, "--strict")
    write(at + "/.claude-plugin/plugin.json", {"name": "a b"})
    rc, out, err = w.run("plugin", "validate", at)
    check(rc == 1 and "Validation failed" in out, "a bad name", out, err)
    check(w.run("plugin", "install", "x")[0] == 2, "what is not there yet stops")


base.TESTS = [for_one_session, bare, switches, of_ones_own, of_a_project, broken, command]

if __name__ == "__main__":
    sys.exit(base.main())
