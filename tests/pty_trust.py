"""Pre-trust a PTY test's temporary project so the TUI starts at the hub.

The trust prompt itself is covered by tests/test_trust.c, the visual golden
and a dedicated PTY scenario; the other PTY tests only care about what comes
after it.
"""
import json
import os
import signal
import sys
import traceback


def trust_env(project, runtime_dir):
    path = os.path.join(runtime_dir, "trust.json")
    with open(path, "w") as f:
        json.dump({"version": 1, "trusted": [os.path.realpath(project)],
                   "hooks": [os.path.realpath(project)],
                   "claude": [os.path.realpath(project)]}, f)
    return path


def time_limit(seconds, what=""):
    """End the test when it is not done in time (each call starts anew): say
    where it was, and what the terminal showed. A write to a terminal that
    nobody reads waits for ever, and no wait of the test itself ends that."""
    def over(_signal, frame):
        print("TIME LIMIT: %d s%s; the test was here:" % (seconds, what and " for " + what))
        traceback.print_stack(frame, file=sys.stdout)
        shown = []
        while frame:
            for value in list(frame.f_locals.values()):
                for screen in (value, getattr(value, "screen", None), getattr(value, "scr", None)):
                    if isinstance(screen, type) or screen in shown:
                        continue
                    if callable(getattr(screen, "text", None)) and hasattr(screen, "feed"):
                        shown.append(screen)
                        print("---- screen ----\n%s\n----------------" % screen.text())
            frame = frame.f_back
        sys.stdout.flush()
        os._exit(1)
    signal.signal(signal.SIGALRM, over)
    signal.alarm(seconds)
