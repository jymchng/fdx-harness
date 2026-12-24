"""Pre-trust a PTY test's temporary project so the TUI starts at the hub.

The trust prompt itself is covered by tests/test_trust.c, the visual golden
and a dedicated PTY scenario; the other PTY tests only care about what comes
after it.
"""
import json
import os


def trust_env(project, runtime_dir):
    path = os.path.join(runtime_dir, "trust.json")
    with open(path, "w") as f:
        json.dump({"version": 1, "trusted": [os.path.realpath(project)],
                   "hooks": [os.path.realpath(project)]}, f)
    return path
