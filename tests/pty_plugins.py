#!/usr/bin/env python3
"""fdx - PTY tests of /plugin, /reload-plugins and the question about plugins
that Claude Code installed.

The person, the terminal and the stand-in model come from pty_daily_use.py.
"""
import json
import os
import sys

import pty_daily_use as day
from pty_trust import time_limit


def put(path, text, mode=0o644):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text if isinstance(text, str) else json.dumps(text))
    os.chmod(path, mode)


SERVER = '''import json, sys
for line in sys.stdin:
    q = json.loads(line)
    if "id" not in q:
        continue
    r = {"tools": [{"name": "look", "description": "d", "inputSchema": {"type": "object"}}]} if q["method"] == "tools/list" else {
        "protocolVersion": "2024-11-05", "capabilities": {"tools": {}}, "serverInfo": {"name": "s", "version": "1"}}
    print(json.dumps({"jsonrpc": "2.0", "id": q["id"], "result": r}), flush=True)
'''


def plugin(w, at, name, server=False):
    """A skill and a hook that leaves a mark at each prompt."""
    put(at + "/.claude-plugin/plugin.json", {"name": name, "version": "1.0", "description": "Says hello"})
    put(at + "/skills/hello/SKILL.md", "---\nname: hello\ndescription: Say hello\n---\nHELLO-FROM-%s\n" % name)
    put(at + "/hooks/hooks.json", {"hooks": {"UserPromptSubmit": [{"hooks": [
        {"type": "command", "command": "echo x >> %s/mark-%s" % (w.base, name)}]}]}})
    if server:
        put(at + "/server.py", SERVER)
        put(at + "/.mcp.json", {"db": {"command": sys.executable, "args": ["${CLAUDE_PLUGIN_ROOT}/server.py"]}})


def mark(w, name):
    return os.path.exists("%s/mark-%s" % (w.base, name))


def shop(w, *names, **kw):
    at = w.base + "/shop"
    for n in names:
        plugin(w, at + "/" + n, n, **kw)
    put(at + "/.claude-plugin/marketplace.json", {"name": "shop", "owner": {"name": "o"}, "plugins": [
        {"name": n, "source": "./" + n, "description": "The plugin " + n} for n in names]})
    return at


def test_panel(w):
    at = shop(w, "alpha", "beta")
    a = w.app()
    a.new_session("begin")
    a.see("ANSWER to begin")
    a.say("/plugin")
    a.see("No plugins to install")
    a.keys("\t\t")
    a.see("+ Add marketplace")
    a.keys("\r")
    a.see("owner/repo on GitHub")
    a.keys(at + "\r")
    a.see("Successfully added marketplace: shop")
    a.see("2 plugins")
    a.keys("\t\t")
    a.see("alpha@shop")
    a.keys("bet")
    a.gone("alpha@shop")
    a.keys("\r")
    a.see("Make sure you trust a plugin")
    a.see("hook UserPromptSubmit: echo x")
    a.see("Skills: /beta:hello")
    a.see("❯ Back to the list")
    a.keys("\x1b[B\r")
    a.see("Successfully installed plugin: beta@shop (scope: user)")
    assert not mark(w, "beta")
    a.keys("\x1b")
    a.see("The plugin alpha")
    a.keys("\x1b")
    a.see("Reloaded: 1 plugin · 1 skill")
    a.say("/beta:hello")
    a.until("the skill", lambda: any("HELLO-FROM-beta" in json.dumps(m) for m in day.Model.requests))
    a.until("the hook", lambda: mark(w, "beta"))
    # by command: installed at once with its marketplace, only shown without it
    a.say("/plugin install alpha")
    a.see("Install for you, in this repo only")
    a.keys("\x1b\x1b")
    a.gone("Install for you, in this repo only")
    a.see("? for shortcuts")
    a.say("/plugin disable beta")
    a.see("Successfully disabled plugin: beta")
    a.see("disabled · user")
    a.keys("\x1b")
    a.see("Reloaded: 0 plugins")
    a.say("/plugin uninstall beta")
    a.see("Uninstall this plugin?")
    a.keys("\x1b[B\r")
    a.see("Successfully uninstalled plugin: beta")
    a.see("No plugins are installed.")


def test_servers(w):
    at = shop(w, "gamma", server=True)
    a = w.app()
    a.new_session("begin")
    a.see("ANSWER to begin")
    assert "Successfully" in w.cli("plugin", "marketplace", "add", at)
    a.say("/plugin install gamma@shop")
    a.see("MCP server db: ")
    a.keys("\x1b")
    a.see("This reload changes MCP tools (plugin:gamma:db)")
    a.say("without it")
    # the skills are read at each message, so its list comes along with this one
    a.until("the prompt", lambda: any("without it" in str(m[-1].get("content")) for m in day.Model.requests))
    a.gone("esc to interrupt")
    assert not mark(w, "gamma"), "nothing of the reload was applied"
    a.say("/reload-plugins --force")
    a.see("1 plugin MCP server")
    a.say("/mcp")
    a.see("plugin_gamma_db")
    a.keys("\x1b")
    a.say("/plugin uninstall gamma")
    a.see("Uninstall this plugin?")
    a.keys("\x1b[B\r")
    a.see("Successfully uninstalled")
    a.keys("\x1b")
    a.see("Run /reload-plugins --force to apply")
    a.say("/reload-plugins --force")
    a.see("0 plugin MCP servers")


def test_question(w):
    home = w.env["HOME"]
    theirs = home + "/.claude/plugins/cache/x/delta/1.0"
    plugin(w, theirs, "delta")
    put(home + "/.claude/plugins/installed_plugins.json", {"version": 2, "plugins": {"delta@x": [
        {"scope": "user", "installPath": theirs, "version": "1.0"}]}})
    put(home + "/.claude/settings.json", {"enabledPlugins": {"delta@x": True}})

    def start(answer, asked=True):
        a = w.app()
        if asked:
            a.see("delta@x: 1 hook")
            a.see("❯ Do not use them in fdx")
            a.pump(0.5)
            a.keys(answer)
            a.gone("Plugins of Claude Code")
        n = len(day.Model.requests)
        a.new_session("hello")
        assert "Plugins of Claude Code" not in a.text()
        a.until("the prompt", lambda: len(day.Model.requests) > n)
        a.gone("esc to interrupt")
        a.close()
    start("\x1b")
    start("\r")                                  # asked again after esc
    assert not mark(w, "delta")
    start("", asked=False)
    put(theirs + "/skills/hello/SKILL.md", "---\nname: hello\ndescription: d\n---\nother\n")
    start("\x1b[B\r")                            # other files: asked again
    assert mark(w, "delta")
    os.unlink(w.base + "/mark-delta")
    start("", asked=False)
    assert mark(w, "delta")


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
    print("PLUGIN PANEL TEST PASSED")
