#!/usr/bin/env python3
"""fdx - /permissions, /mcp and /help as dialogs below the conversation.

`pty_panels.py NAME...` runs only these.
"""
import json
import os
import sys

import pty_daily_use as day
from pty_daily_use import World
from pty_trust import time_limit

HERE = os.path.dirname(os.path.abspath(__file__))
DOWN, UP, LEFT, RIGHT = "\x1b[B", "\x1b[A", "\x1b[D", "\x1b[C"


def put(path, value):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(value if isinstance(value, str) else json.dumps(value))


def rules(path, name):
    with open(path) as f:
        return json.load(f)["permissions"].get(name)


def opened(w, *args):
    a = w.app(*args, "hello")
    a.see("ANSWER to hello")
    return a


def refused(a, word):
    """Is `cat WORD` denied by a rule? Otherwise it runs, or asks and is told no."""
    sent = len(day.Model.requests)
    a.say("run: cat " + word)
    a.until("an end of " + word, lambda: day.CARD in a.text() or len(day.Model.requests) >= sent + 2)
    if day.CARD in a.text():
        a.keys("\x1b")
        a.gone(day.CARD)
        return False
    last = [m["content"] for m in day.Model.requests[-1] if m["role"] == "tool"][-1]
    return "denied" in last.lower()


def test_a_rule_comes_and_goes(w):
    """typed, saved where one says, held at once, and gone from the running session, too"""
    user = os.path.join(w.env["HOME"], ".config/fdx/settings.json")
    a = opened(w)
    a.say("/permissions")
    a.see("fdx won't ask before using allowed tools.")
    assert "ANSWER to hello" in a.text(), "the conversation stays above:\n" + a.text()
    a.keys(LEFT)
    a.see("files in the workspace")
    a.keys(LEFT)
    a.see("always reject requests")
    a.keys("\r")
    a.see("Add deny permission rule")
    a.keys("rm -rf (\r")
    a.see("That is no rule")
    a.keys("\x15Bash(cat *)")
    a.keys("\r")
    a.see("Where should this rule be saved?")
    a.keys(DOWN)
    a.keys(DOWN)
    a.keys("\r")
    a.see("Added deny rule Bash(cat *) to user settings")
    assert rules(user, "deny") == ["Bash(cat *)"]
    a.keys("\x1b")
    a.gone("always reject requests")
    assert refused(a, "one"), a.text()

    a.say("/permissions")
    a.keys(RIGHT)
    a.keys(RIGHT)
    a.see("Bash(cat *)")
    a.keys(DOWN)
    a.keys("\r")
    a.see("Delete denied tool?")
    a.see("~/.config/fdx/settings.json")
    a.keys("\r")                                   # No is chosen
    a.see("always reject requests")
    assert rules(user, "deny") == ["Bash(cat *)"]
    a.keys("\r")                                   # and the list is where it was
    a.see("Delete denied tool?")
    a.keys(UP)
    a.keys("\r")
    a.see("Deleted deny rule Bash(cat *).")
    assert rules(user, "deny") == []
    a.keys("\x1b")
    a.gone("always reject requests")
    assert not refused(a, "two"), a.text()


def test_other_files_stay(w):
    """a rule of Claude Code's own file is shown and not touched"""
    claude = os.path.join(w.env["HOME"], ".claude/settings.json")
    put(claude, {"permissions": {"deny": ["Bash(cat *)"], "allow": ["WebFetch"]}})
    with open(claude) as f:
        before = f.read()
    a = opened(w)
    a.say("/permissions")
    a.see("WebFetch")
    a.keys("nothing like it")
    a.see("No matches")
    a.keys("\x1b")
    a.gone("No matches")
    a.keys(RIGHT)
    a.keys(RIGHT)
    a.see("Bash(cat *)")
    a.keys("cat")
    a.keys("\r")
    a.see("Rule details")
    a.see("does not change this file")
    assert "Yes" not in a.text().split("Rule details")[1]
    a.keys("\r")
    a.see("always reject requests")
    with open(claude) as f:
        assert f.read() == before


def test_a_broken_file_stays(w):
    """a settings file that fdx cannot read is not written over"""
    local, broken = os.path.join(w.proj, ".fdx/settings.local.json"), '{"permissions": {"deny": ["Read(x)"]},, }'
    a = opened(w)
    put(local, broken)
    a.say("/permissions deny Bash(cat *)")
    a.see("could not write")
    with open(local) as f:
        assert f.read() == broken


def test_workspace(w):
    """folders of this session: added, refused with the reason in place, taken back"""
    other = os.path.join(w.base, "other")
    os.mkdir(other)
    a = opened(w)
    a.say("/permissions")
    a.keys(LEFT)
    a.see("Add directory…")
    a.keys("\r")
    a.see("Add directory to workspace")
    a.keys("/not/there")
    a.keys("\r")
    a.pump(0.5)
    a.see("Add directory to workspace")
    a.keys("\x15" + other)
    a.keys("\r")
    a.see("Added " + other)
    a.keys(DOWN)
    a.keys("\r")
    a.see("Remove directory from workspace?")
    a.keys(UP)
    a.keys("\r")
    a.see("Removed " + other)


def test_mcp(w):
    """servers in groups, the page of one, what it offers, off and on again"""
    put(os.path.join(w.env["HOME"], ".config/fdx/settings.json"), {"mcpServers": {
        "box": {"command": sys.executable, "args": [os.path.join(HERE, "fixtures", "mcp_test_server.py")]},
        "gone": {"command": "/not/there"}}})
    a = opened(w)
    a.say("/mcp")
    a.see("Manage MCP servers")
    a.see("User MCPs")
    a.see("box · ✔ connected · ")
    a.see("gone · ✘ failed")
    assert "ANSWER to hello" in a.text()
    a.keys("\r")
    a.see("Capabilities:")
    a.keys("\r")                                    # what it offers
    a.see("Search…")
    a.keys("\r")
    a.see("Back")
    a.keys("\x1b")
    a.see("Search…")
    a.keys("\x1b")
    a.see("Reconnect")
    a.keys(UP)                                      # around the top to Back, then Disable
    a.keys(UP)
    a.keys("\r")
    a.see("MCP disable: disabled")
    a.see("⊘ disabled")
    a.keys("\r")
    a.see("MCP enable")
    a.see("✔ connected")
    a.keys("\x1b")
    a.see("Manage MCP servers")
    a.keys("\x1b")
    a.gone("Manage MCP servers")
    a.say("still here")
    a.see("ANSWER to still here")


def test_no_servers(w):
    a = opened(w)
    a.say("/mcp")
    a.see("No MCP servers configured.")


def test_help(w):
    """three tabs: the keys, the commands of fdx, one's own"""
    put(os.path.join(w.proj, ".fdx/commands/greet.md"), "---\ndescription: Says hello\n---\nsay hello\n")
    a = opened(w)
    a.say("/help")
    a.see("Shortcuts")
    a.see("shift+tab to cycle modes")
    a.keys("\t")
    a.see("Browse the commands of fdx:")
    a.see("/keybindings")
    a.keys("compact")
    a.see("/compact")
    a.gone("/keybindings")
    a.keys("\x1b")
    a.see("/keybindings")
    a.keys("\t")
    a.see("/greet")
    a.see("Says hello")
    a.keys("\x1b")
    a.gone("Says hello")
    assert "ANSWER to hello" in a.text()


TESTS = {n[5:]: f for n, f in list(globals().items()) if n.startswith("test_") and callable(f)}


def main():
    failed = 0
    for name in sys.argv[1:] or list(TESTS):
        w = World()
        try:
            time_limit(120, name)
            TESTS[name](w)
            print("ok   %s" % name, flush=True)
        except Exception as e:                                # noqa: BLE001: the next one goes on
            failed += 1
            print("FAIL %s: %s: %s" % (name, type(e).__name__, e), flush=True)
        finally:
            w.close()
    print("PANELS TEST %s" % ("FAILED" if failed else "PASSED"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
