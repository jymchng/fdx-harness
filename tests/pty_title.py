#!/usr/bin/env python3
"""fdx - PTY test: the TUI sets the terminal title and clears it on exit."""
from pty_exit_semantics import App


def main():
    app = App()
    try:
        assert app.wait_for("Agents Hub", 10) or app.wait_for("No live sessions", 5), app.screen.text()
        raw = app.raw.decode("utf-8", "replace")
        assert "\x1b]0;✳ fdx" in raw, "startup title missing: %r" % raw[-300:]
        app.send("\x03", 0.3)  # leave the hub
        rc = app.wait_exit(5)
        assert rc == 0, "exit code = %r" % (rc,)
        raw = app.raw.decode("utf-8", "replace")
        assert "\x1b]0;\x07" in raw, "title was not cleared on exit"
    finally:
        app.close()
    print("TERMINAL TITLE TEST PASSED")


if __name__ == "__main__":
    main()
