#!/usr/bin/env python3
"""fdx - PTY tests: what is typed is never lost or taken for a shortcut, and
fdx says when an answer is cut off or simulated.

The person, the terminal and the stand-in model come from pty_daily_use.py.
HUB_NEW=N runs the same tests against versions whose hub had letter keys.
"""
import json
import os
import signal
import sys
import time

import pty_daily_use as day

HUB_NEW = os.environ.get("HUB_NEW", "\x0e")          # Ctrl+N


class Model(day.Model):
    """`cut`: the connection closes in the middle of the answer."""

    def do_POST(self):
        size = int(self.headers["Content-Length"])
        body = self.rfile.read(size)
        text = json.loads(body)["messages"][-1].get("content") or ""
        if "cut" not in text:
            self.rfile = __import__("io").BytesIO(body)
            return super().do_POST()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.chunk({"content": "The three steps are: one, two and"})


class World(day.World):
    def __init__(self):
        super().__init__()
        self.server.RequestHandlerClass = Model

    def trusted(self):
        with open(self.env["FDX_TRUST_FILE"]) as f:
            return os.path.realpath(self.proj) in json.load(f)["trusted"]

    def session(self, task):
        """Start a session from the shell and open it."""
        self.cli("session", "create", "--project", self.proj, "--task", task)
        sid = list(self.pids())[0]
        return sid, self.app("session", "attach", sid)


def test_text_in_the_hub(w):
    a = w.app()
    a.see("Agents Hub")
    a.pump(0.5)
    a.keys("hello, what is in this folder?")
    a.see("hello, what is in this folder?")
    assert w.trusted(), "typing took the folder's trust away"
    a.keys("\r")
    a.see("ANSWER to")
    assert day.user_texts(day.Model.requests[0])[-1].endswith(
        "hello, what is in this folder?")


def test_paste_in_the_hub(w):
    a = w.app()
    a.see("Agents Hub")
    a.pump(0.5)
    a.keys("\x1b[200~quite a task\nin two lines\x1b[201~")
    a.keys("\r")
    a.see("ANSWER to")
    assert "quite a task\nin two lines" in day.user_texts(day.Model.requests[0])[-1]


def test_esc_keeps_the_task(w):
    a = w.app()
    a.see("Agents Hub")
    a.pump(0.5)
    a.keys("a long task")
    a.keys("\x1b")
    a.pump(1.2)
    a.see("a long task")                # one Esc loses nothing
    a.keys("\x1b")
    a.keys("\x1b")
    a.gone("a long task")               # two clear it, as in Claude Code
    a.keys("\x19")
    a.see("a long task")                # and Ctrl+Y brings it back
    a.keys("\x03")
    a.gone("a long task")
    a.keys("\x1b")
    a.see("Agents Hub")
    a.keys(HUB_NEW)
    a.keys("\x19")
    a.see("a long task")                # from the hub, too


def test_revert_asks(w):
    path = os.path.join(w.proj, "kept.txt")
    with open(path, "w") as f:
        f.write("old\n")
    a = w.app()
    a.new_session("write: kept.txt")
    a.see(day.CARD)
    a.keys("\r")
    a.see("ANSWER to")
    a.gone("esc to interrupt")

    def content():
        with open(path) as f:
            return f.read()

    assert content() == "new\n"
    a.say("/diff")
    a.see("Modified files:")
    a.keys("r")
    a.see("ctrl+x to confirm")
    a.keys("r")                          # letters never confirm
    a.keys("y")
    a.keys("\x18")                       # and nothing is asked any more
    a.pump(0.5)
    assert content() == "new\n"
    a.keys("r")
    a.see("ctrl+x to confirm")
    a.keys("\x1b")                       # withdraws the question, stays here
    a.gone("ctrl+x to confirm")
    a.see("Modified files:")
    assert content() == "new\n"
    a.keys("r")
    a.keys("\x18")
    a.see("(reverted)")
    assert content() == "old\n"


def test_trust_asks_twice(w):
    a = w.app()
    a.see("Agents Hub")
    a.pump(0.5)
    a.keys("/trust\r")
    a.see("Workspace trust")
    a.keys("r")
    a.see("Stop trusting proj? ctrl+x to confirm")
    a.keys("\x1b")
    a.gone("to confirm")
    a.keys("another error or hurry, Really RR")
    assert w.trusted(), "letters alone took the trust away"
    a.keys("\x1b")
    a.keys("r")
    a.keys("\x18")
    a.see("No directories are trusted")
    assert not w.trusted()


def test_keys_before_the_first_screen(w):
    a = w.app()
    os.write(a.master, b"typed very early")
    a.see("Agents Hub", 10) if HUB_NEW == "N" else a.see("New Session", 10)
    a.see("typed very early", 5)


def test_early_y_is_no_trust(w):
    os.unlink(w.env["FDX_TRUST_FILE"])
    a = w.app()
    os.write(a.master, b"yes")
    a.see("I trust this folder")
    a.pump(1)
    assert "I trust this folder" in a.text(), "a key typed ahead answered"


def test_keys_while_a_session_starts(w):
    a = w.app()
    a.see("Agents Hub")
    a.pump(0.5)
    a.keys(HUB_NEW)
    a.keys("first task\rand these words")
    a.see("ANSWER to first task")
    a.see("❯ and these words")
    a.keys("\r")
    a.see("ANSWER to and these words")


def test_enter_while_a_session_starts(w):
    a = w.app()
    a.see("Agents Hub")
    a.pump(0.5)
    a.keys(HUB_NEW)
    a.keys("first task\rthe second message\r")
    a.see("ANSWER to first task")
    a.see("ANSWER to the second message")
    assert len(w.pids()) == 1


def test_cut_answer(w):
    sid, a = w.session("please cut")
    a.see("one, two and")
    a.see("This answer is incomplete")
    a.gone("esc to interrupt")
    a.say("/stop")
    a.output_after_exit()
    b = w.app("--resume", sid)
    b.see("one, two and")
    b.see("This answer is incomplete")


def request_processes(w):
    """pids of the processes that talk to this world's model."""
    address = w.env["FDX_BASE_URL"].encode()
    found = []
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                args = f.read()
        except OSError:
            continue
        if args.startswith(b"curl\0") and address in args:
            found.append(int(pid))
    return found


def test_killed_session_takes_its_request_along(w):
    if not os.path.isdir("/proc/self"):
        return                      # Linux only, see curl_stream()
    sid, a = w.session("please hang")
    a.until("the request", lambda: request_processes(w))
    assert os.listdir(w.env["TMPDIR"]) == [], "conversation text has a file name"
    os.kill(w.pids()[sid], signal.SIGKILL)
    end = time.time() + 5
    while request_processes(w) and time.time() < end:
        time.sleep(0.1)
    left = request_processes(w)
    for pid in left:
        os.kill(pid, signal.SIGTERM)
    assert not left, "curl outlived its session"
    assert os.listdir(w.env["TMPDIR"]) == []


def test_simulated_answers_say_so(w):
    for name in ("FDX_PROVIDER", "FDX_MODEL", "FDX_BASE_URL"):
        del w.env[name]
    a = w.app()
    a.see("answers are simulated")
    a.see("fdx auth set <provider>")
    a.keys(HUB_NEW)
    a.say("hello")
    a.see("the answers here are simulated")
    a.see("settings.json")
    a.close()
    w.env["FDX_PROVIDER"] = "mock"          # chosen: nothing to explain
    b = w.app()
    b.see("Agents Hub")
    b.pump(1)
    assert "simulated" not in b.text(), b.text()


def test_simulator_create_without_a_name(w):
    w.env["FDX_PROVIDER"] = "mock"
    sid, a = w.session("create something")
    a.see("Which file should I create?")
    a.pump(1)
    assert list(w.pids()) == [sid], "the session crashed"


if __name__ == "__main__":
    wanted = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (wanted and name[5:] not in wanted):
            continue
        world = World()
        try:
            test(world)
            print("ok   " + name[5:], flush=True)
        except (AssertionError, IndexError) as e:
            failed += 1
            print("FAIL %s: %s" % (name[5:], e), flush=True)
        finally:
            world.close()
    if failed:
        sys.exit(1)
    print("HUB TYPING TEST PASSED")
