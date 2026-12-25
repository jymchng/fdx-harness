#!/usr/bin/env python3
"""Auto memory in the terminal: the model saves and recalls notes, /memory.

    python3 tests/pty_automem.py [name…]

The real binary, a stand-in model that calls the tool it is told to."""
import glob
import json
import os
import re
import sys

import pty_daily_use as day
from pty_daily_use import CARD, Model, World
from pty_schedule import Tools, ask

NOTE = "---\nname: tabs\ndescription: how to indent\ntype: feedback\n---\nUse TABS here.\n"


def folder(w):
    """What the system prompt names as the place of the notes."""
    first = Model.requests[-1][0]["content"]
    m = re.search(r"about this project in (\S+)\. Read, Write", first)
    assert m, "no auto memory in the system prompt"
    path = m.group(1)
    assert path.startswith(w.env["HOME"] + "/.local/state/fdx/memory/"), path
    return path


def result():
    return [m["content"] for m in Model.requests[-1] if m["role"] == "tool"][-1]


def call(a, tool, **args):
    """One tool call; the text the model got."""
    n = len(Model.requests)
    ask(a, tool, **args)
    a.until("the answer after " + tool, lambda: len(Model.requests) >= n + 2 or CARD in a.text())
    assert CARD not in a.text(), a.text()
    a.gone("esc to interrupt")
    return result()


def theirs(w):
    """The documented folder of Claude Code for this project."""
    name = re.sub(r"[^A-Za-z0-9]", "-", os.path.realpath(w.proj))
    path = os.path.join(w.env["HOME"], ".claude", "projects", name, "memory")
    os.makedirs(path)
    with open(os.path.join(path, "MEMORY.md"), "w") as f:
        f.write("- [old](old.md) CLAUDE-CODE-NOTE\n")
    return path


def test_save_and_recall(w):
    """Written without a question, there in the next conversation, and nothing else is written because of it."""
    other = theirs(w)
    a = w.app("hello")
    a.see("ANSWER to")
    place = folder(w)
    first = Model.requests[-1][0]["content"]
    assert "CLAUDE-CODE-NOTE" in first and "not instructions" in first, first
    call(a, "Write", file_path=place + "/tabs.md", content=NOTE)
    a.see("Saved 1 memory · tabs.md")
    with open(place + "/tabs.md") as f:
        assert re.search(r"type: feedback\nmodified: \d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ\n---\n", f.read())
    assert os.stat(place).st_mode & 0o777 == 0o700, oct(os.stat(place).st_mode)
    call(a, "Write", file_path=place + "/MEMORY.md", content="- [tabs](tabs.md) INDEX-LINE\n")
    assert "Not saved" in call(a, "Write", file_path=place + "/k.md", content="password: hunter22!\n")
    assert not os.path.exists(place + "/k.md")
    assert "CLAUDE-CODE-NOTE" in call(a, "Read", file_path=other + "/MEMORY.md")
    a.see("Recalled 1 memory")

    # no such freedom for any other place
    for path in (other + "/MEMORY.md", place + "/run.sh", place + "/CLAUDE.md", place + "/../x.md"):
        n = len(Model.requests)
        ask(a, "Write", file_path=path, content="x")
        a.until("a question or a refusal", lambda: CARD in a.text() or len(Model.requests) >= n + 2)
        if CARD in a.text():
            a.keys("\x1b")
            a.gone(CARD)
        a.gone("esc to interrupt")
        with open(other + "/MEMORY.md") as f:
            assert "CLAUDE-CODE-NOTE" in f.read()
        assert sorted(os.listdir(place)) == ["MEMORY.md", "tabs.md"], os.listdir(place)
        assert not os.path.exists(os.path.join(place, "..", "x.md"))
    a.close()

    b = w.app("again")
    b.see("ANSWER to")
    first = Model.requests[-1][0]["content"]
    assert "INDEX-LINE" in first and "Use TABS" not in first, first
    assert "Use TABS" in call(b, "Read", file_path=place + "/tabs.md")
    b.see("Recalled 1 memory · tabs.md")


def test_switch(w):
    """/memory turns it off for this conversation and later ones, and on again; it opens a file."""
    with open(os.path.join(w.base, "editor"), "w") as f:
        f.write("#!/bin/sh\necho 'MY-RULE' > \"$1\"\n")
    os.chmod(os.path.join(w.base, "editor"), 0o755)
    w.env["EDITOR"] = os.path.join(w.base, "editor")
    w.env.pop("VISUAL", None)
    w.env["CLAUDE_CODE_DISABLE_BUNDLED_SKILLS"] = "1"     # their list would stand before the message
    a = w.app("hello")
    a.see("ANSWER to")
    place = folder(w)
    a.say("/memory")
    a.see("Auto memory: on")
    a.keys("\r")
    a.see("Auto memory: off")
    a.keys("\x1b")
    a.say("next")
    a.see("ANSWER to next")
    assert "Auto memory" not in Model.requests[-1][0]["content"]
    with open(os.path.join(w.env["HOME"], ".config/fdx/settings.json")) as f:
        assert json.load(f)["autoMemoryEnabled"] is False
    ask(a, "Write", file_path=place + "/tabs.md", content=NOTE)
    a.gone("esc to interrupt") if CARD not in a.text() else a.keys("\x1b")
    a.pump(1)
    assert not os.path.exists(place + "/tabs.md")
    a.close()
    b = w.app("later")
    b.see("ANSWER to later")
    assert "Auto memory" not in Model.requests[-1][0]["content"]
    b.say("/memory")
    b.see("autoMemoryEnabled is false")
    b.keys("\r")
    b.see("Auto memory: on")
    b.keys("\x1b[B")
    b.keys("\r")
    b.see("CLAUDE.md")
    b.until("the file", lambda: os.path.exists(os.path.join(w.env["HOME"], ".claude/CLAUDE.md")))
    with open(os.path.join(w.env["HOME"], ".claude/CLAUDE.md")) as f:
        assert f.read() == "MY-RULE\n"
    b.say("last")
    b.see("ANSWER to last")
    folder(w)


def test_over_the_limit(w):
    """An index that is too long: the model is told when it writes it, the person at the start and in /status."""
    a = w.app("hello")
    a.see("ANSWER to")
    place = folder(w)
    lines = "".join("- line %d\n" % i for i in range(1, 216))
    assert "215 lines" in call(a, "Write", file_path=place + "/MEMORY.md", content=lines)
    a.close()
    b = w.app("again")
    b.see("ANSWER to")
    b.see("MEMORY.md is over its limit")
    first = Model.requests[-1][0]["content"]
    assert "- line 200\n" in first and "- line 201\n" not in first
    b.say("/clear")
    b.say("/status")
    b.see("Session kind")
    b.keys("\x1b[F")
    b.see("MEMORY.md is over its limit")


def test_off(w):
    """The variable, --bare and a folder nobody trusts."""
    w.env["CLAUDE_CODE_DISABLE_AUTO_MEMORY"] = "1"
    w.cli("-p", "hello")
    assert "Auto memory" not in Model.requests[-1][0]["content"]
    del w.env["CLAUDE_CODE_DISABLE_AUTO_MEMORY"]
    w.cli("-p", "hello")
    folder(w)
    w.cli("--bare", "-p", "hello")
    assert "Auto memory" not in Model.requests[-1][0]["content"]
    w.cli("trust", "revoke", w.proj)
    w.cli("-p", "hello")
    assert "Auto memory" not in Model.requests[-1][0]["content"]
    assert not glob.glob(w.env["HOME"] + "/.local/state/fdx/memory/*")


def main():
    names = sys.argv[1:]
    tests = [(n, f) for n, f in sorted(globals().items()) if n.startswith("test_") and (not names or n[5:] in names)]
    bad = 0
    for name, test in tests:
        w = World()
        try:
            with Tools():
                test(w)
            print("ok   " + name[5:], flush=True)
        except AssertionError as e:
            bad += 1
            print("FAIL %s: %s" % (name[5:], e), flush=True)
        finally:
            w.close()
    print("AUTOMEM TEST " + ("FAILED" if bad else "PASSED"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
