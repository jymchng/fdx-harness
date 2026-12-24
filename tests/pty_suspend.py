#!/usr/bin/env python3
"""fdx - PTY test: Ctrl+Z hands the terminal back and repaints on resume.

The PTY child is a session leader, so the kernel discards the stop signal; the
test asserts the suspend/resume terminal sequences and that the TUI still
works afterwards.
"""
from pty_exit_semantics import App


def main():
    app = App()
    try:
        assert app.wait_for("Agents Hub", 10) or app.wait_for("No live sessions", 5), app.screen.text()
        before = len(app.raw)
        app.send("\x1a", 0.6)  # Ctrl+Z
        raw = app.raw[before:].decode("utf-8", "replace")
        assert "\x1b[?1049l" in raw, "suspend did not leave the alternate screen"
        assert "\x1b[?1049h" in raw, "resume did not re-enter the alternate screen"
        app.send("\x03", 0.3)
        rc = app.wait_exit(5)
        assert rc == 0, "exit code after suspend = %r" % (rc,)
    finally:
        app.close()
    print("SUSPEND TEST PASSED")


if __name__ == "__main__":
    main()
