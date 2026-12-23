#!/usr/bin/env python3
"""fdx - PTY test: an external kill restores the terminal.

SIGTERM/SIGHUP/SIGQUIT are not the normal exit path, but the terminal must
still leave the alternate screen and show the cursor again.
"""
import os
import signal

from pty_exit_semantics import App


def main():
    app = App()
    try:
        assert app.wait_for("Agents Hub", 10) or app.wait_for("No live sessions", 5), app.screen.text()
        os.kill(app.p.pid, signal.SIGTERM)
        rc = app.wait_exit(timeout=5)
        assert rc == -signal.SIGTERM, "exit code = %r, want SIGTERM" % (rc,)
        raw = app.raw.decode("utf-8", "replace")
        assert "\x1b[?1049l" in raw, "alternate screen was not left on SIGTERM"
        assert "\x1b[?25h" in raw, "cursor was not restored on SIGTERM"
    finally:
        app.close()
    print("SIGNAL RESTORE TEST PASSED")


if __name__ == "__main__":
    main()
