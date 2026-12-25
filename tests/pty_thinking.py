#!/usr/bin/env python3
"""fdx - tests of /effort and of what the screen shows of the thinking, with
the real programs. The terminal comes from pty_command_line.py, the stand-in for
the model from test_thinking.py.

    python3 tests/pty_thinking.py [name...]
"""
import json
import os
import sys
import threading

import pty_command_line as line
from pty_trust import time_limit
from test_thinking import READ, StandIn


class World(line.World):
    def __init__(self, model="claude-opus-5-5"):
        super().__init__()
        self.api = StandIn()
        threading.Thread(target=self.api.srv.serve_forever, daemon=True).start()
        self.env.update(FDX_PROVIDER="anthropic", FDX_MODEL=model, ANTHROPIC_API_KEY="none",
                        FDX_BASE_URL="http://127.0.0.1:%d" % self.api.srv.server_port)
        for name in list(self.env):
            if name.startswith(("CLAUDE_", "MAX_THINKING")):
                del self.env[name]
        self.env["CLAUDE_CODE_DISABLE_TERMINAL_TITLE"] = "1"      # one request less for the stand-in
        self.file = os.path.join(self.env["HOME"], ".config", "fdx", "settings.json")
        with open(os.path.join(self.proj, "notes"), "w") as f:
            f.write("THE-NOTES\n")

    def saved(self):
        if not os.path.exists(self.file):
            return {}
        with open(self.file) as f:
            return json.load(f).get("modelSettings", {})

    def save(self, **settings):
        os.makedirs(os.path.dirname(self.file), exist_ok=True)
        with open(self.file, "w") as f:
            json.dump(settings, f)

    def close(self):
        super().close()
        self.api.srv.shutdown()
        self.api.srv.server_close()

    def level(self, a, prompt):
        """The level of the request a prompt makes."""
        n = len(self.api.requests)
        a.say(prompt)
        a.until("a request", lambda: len(self.api.requests) > n)
        a.gone("esc to interrupt")
        assert not self.api.wrong, self.api.wrong
        return self.api.requests[n].get("output_config", {}).get("effort")


def test_effort_command(w):
    a = w.app("hello")
    a.see("done")
    a.say("/effort status")
    a.see("Effort level: auto (currently medium)")
    a.say("/effort high")
    a.see("saved for claude-opus-5-5")
    assert w.saved() == {"claude-opus-5-5": {"effortLevel": "high"}}, w.saved()
    assert w.level(a, "second") == "high"
    a.say("/effort max")
    a.see("Effort level: max · this session only")
    assert w.level(a, "third") == "max" and w.saved()["claude-opus-5-5"]["effortLevel"] == "high"
    a.say("/effort auto")
    a.see("Effort level: auto (currently medium)")
    assert w.level(a, "fourth") == "medium" and not w.saved(), w.saved()
    a.say("/effort ultracode")
    a.see("fdx has no ultracode")
    a.say("/effort much")
    a.see("Usage: /effort")


def test_effort_of_a_copy(w):
    """/branch goes on with the level of the session, --fork-session does not."""
    a = w.app("hello")
    a.see("done")
    sid = list(w.pids())[0]
    a.say("/effort max")
    a.see("this session only")
    a.say("/branch")
    a.see("Branched")
    assert w.level(a, "second") == "max"
    a.close()
    b = w.app("--resume", sid, "--fork-session")
    b.see("done")
    assert w.level(b, "third") == "medium"


def test_effort_choice(w):
    a = w.app("hello")
    a.see("done")
    a.say("/effort")
    a.see("now medium")
    assert "❯ medium" in a.text() and " max " in a.text(), a.text()
    a.keys("\x1b[C")
    a.keys("s")
    a.see("Effort level: high · this session only")
    assert w.level(a, "second") == "high" and not w.saved()
    a.say("/effort")
    a.see("now high")
    a.keys("\x1b[D")
    a.keys("\r")
    a.see("Effort level: medium · saved for")
    assert w.saved() == {"claude-opus-5-5": {"effortLevel": "medium"}}, w.saved()


def test_ultrathink(w):
    a = w.app("hello")
    a.see("done")
    assert w.level(a, "ultrathink about it") == "xhigh"
    assert "deeper reasoning" in json.dumps(w.api.requests[-1]["messages"][-1])
    assert w.level(a, "what does `ultrathink` do") == "medium"


def test_folded(w):
    """One line in the conversation, the text with Ctrl+O, the same after a restart."""
    w.save(showThinkingSummaries=True)
    w.api.calls = [READ]
    a = w.app("hello")
    a.see("done")
    a.gone("esc to interrupt")
    assert a.text().count("∴ Thinking (ctrl+o to expand)") == 2, a.text()
    assert "Let me look" not in a.text()
    rows = [row for row in a.text().splitlines() if "∴" in row or "I look." in row or "done" in row]
    assert ["∴" in row for row in rows] == [True, False, True, False], rows
    a.keys("\x0f")
    a.see("Let me look at the notes first.")
    a.keys("\x0f")
    a.gone("Let me look")
    a.close()
    w.stop_all()
    b = w.app("--continue")
    b.see("∴ Thinking (ctrl+o to expand)")


def test_kept_to_itself(w):
    """Without the text there is nothing to open."""
    a = w.app("hello")
    a.see("done")
    assert a.text().count("∴ Thinking") == 1 and "ctrl+o to expand" not in a.text(), a.text()


def test_keys(w):
    a = w.app("hello")
    a.see("done")
    a.keys("\x1b[1;2A")
    a.see("Effort high")
    assert w.level(a, "second") == "high"
    a.keys("\x18")
    a.keys("-")
    a.see("Effort medium")
    a.keys("\x1b[1;2B")
    a.keys("\x1b[1;2B")
    a.see("Effort stays low")
    assert w.level(a, "third") == "low" and not w.saved()
    a.keys("\x1bt")
    a.see("Thinking can't be turned off")
    b = World("claude-opus-4-8")
    try:
        c = b.app("hello")
        c.see("done")
        c.keys("\x1bt")
        c.see("Thinking off")
        b.level(c, "second")
        assert b.api.requests[-1]["thinking"] == {"type": "disabled"}, b.api.requests[-1]["thinking"]
        c.keys("\x1bt")
        c.see("Thinking on")
    finally:
        b.close()


if __name__ == "__main__":
    wanted = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (wanted and name[5:] not in wanted):
            continue
        world = World()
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
    print("THINKING SCREEN TEST PASSED")
