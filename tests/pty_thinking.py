#!/usr/bin/env python3
"""fdx - tests of /effort and of what the screen shows of the thinking, with
the real programs. The terminal comes from pty_daily_use.py, the stand-in for
the model from test_thinking.py.

    python3 tests/pty_thinking.py [name...]
"""
import json
import os
import sys
import threading

import pty_daily_use as day
from pty_trust import time_limit
from test_thinking import READ, StandIn


class World(day.World):
    def __init__(self, model="claude-opus-5-5"):
        super().__init__()
        self.api = StandIn()
        threading.Thread(target=self.api.srv.serve_forever, daemon=True).start()
        self.env.update(FDX_PROVIDER="anthropic", FDX_MODEL=model, ANTHROPIC_API_KEY="none",
                        FDX_BASE_URL="http://127.0.0.1:%d" % self.api.srv.server_port)
        for name in list(self.env):
            if name.startswith(("CLAUDE_", "MAX_THINKING")):
                del self.env[name]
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
