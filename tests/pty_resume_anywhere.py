#!/usr/bin/env python3
"""fdx - tests of `--resume ID` from another folder, in the terminal and in
`fdx -p`: which folder the session then works in, and what is refused.

The person, the terminal and the stand-in model come from pty_daily_use.py.
"""
import json
import os
import subprocess
import sys

import pty_command_line as line
import pty_daily_use as day

UUID = "7d9c2f10-3b1a-4c58-9e64-0123456789ab"
SAME_START = "7d9c2f10-0000-4000-8000-000000000000"
NONE = "No conversation found with session ID: "


class World(line.World):
    def __init__(self):
        super().__init__()
        self.other = self.folder("other")
        self.trust(self.proj, self.other)

    def folder(self, *parts):
        path = os.path.join(self.base, *parts)
        os.makedirs(path)
        return os.path.realpath(path)

    def trust(self, *folders):
        with open(self.env["FDX_TRUST_FILE"], "w") as f:
            json.dump({"trusted": [os.path.realpath(p) for p in folders]}, f)

    def at(self, folder):
        """The person changes to that folder."""
        self.proj = folder
        return self

    def works_in(self, sid):
        with open(os.path.join(self.rt, "sessions", sid + ".json")) as f:
            return json.load(f)["project_path"]


def remembered(text):
    return any(text in t for t in line.last_prompts())


def pwd_of_last_call():
    return [m["content"] for m in day.Model.requests[-1] if m["role"] == "tool"][-1]


def test_print_from_another_folder(w):
    home = os.path.realpath(w.proj)
    sid = w.answer("remember alpha")["session_id"]
    w.at(w.other)
    rc, out, err = w.run("-p", "--resume", sid, "--permission-mode", "bypassPermissions", "run: pwd")
    assert rc == 0, err
    assert remembered("remember alpha")
    assert home in pwd_of_last_call(), pwd_of_last_call()
    assert home in err, "the folder is not named: " + err


def test_terminal_from_another_folder(w):
    home = os.path.realpath(w.proj)
    sid = w.answer("remember alpha")["session_id"]
    a = w.at(w.other).app("--resume", sid, "and then?")
    a.see("ANSWER to and then?")
    assert remembered("remember alpha")
    assert w.works_in(sid) == home


def test_running_session(w):
    home = os.path.realpath(w.proj)
    a = w.app("remember alpha")
    a.see("ANSWER to")
    pids = w.pids()
    sid = list(pids)[0]
    a.close()                                    # one terminal sends at a time
    b = w.at(w.other).app("-r", sid, "and then?")
    b.see("ANSWER to and then?")
    assert w.pids() == pids and w.works_in(sid) == home


def test_trust_question_is_about_the_sessions_folder(w):
    home = os.path.realpath(w.proj)
    sid = w.answer("remember alpha")["session_id"]
    w.trust(w.other)
    a = w.at(w.other).app("--resume", sid, "and then?")
    a.see("Accessing workspace")
    a.see(home)
    assert not w.pids() and len(day.Model.requests) == 1
    a.keys("y")
    a.see("ANSWER to and then?")


def test_uuid(w):
    home = os.path.realpath(w.proj)
    w.answer("--session-id", UUID, "remember alpha")
    w.at(w.other)
    rc, out, err = w.run("-p", "--resume", SAME_START, "and then?")
    assert rc == 1 and NONE + SAME_START in err, (rc, err)
    rc, out, err = w.run("-p", "--resume", UUID.upper(), "and then?")
    assert rc == 0 and remembered("remember alpha") and home in err, err


def test_unknown_id(w):
    for args in (("-p", "--resume", "0badc0de", "hello"), ("-p", "-r", UUID, "hello")):
        rc, out, err = w.run(*args)
        assert rc == 1 and NONE + args[2] in err, (rc, err)
    a = w.app("--resume", "0badc0de")
    assert NONE + "0badc0de" in a.output_after_exit()
    assert not day.Model.requests and not w.pids()


def two_copies(w, first, second):
    """The same id in two folders, each with a conversation of its own."""
    for folder in (first, second):
        w.at(folder).answer("--session-id", "abcdef01", "remember " + os.path.basename(folder))


def test_two_folders_have_it(w):
    first, second, third = w.proj, w.other, w.folder("third")
    w.trust(first, second, third)
    two_copies(w, first, second)
    rc, out, err = w.at(third).run("-p", "--resume", "abcdef01", "and then?")
    assert rc == 1 and NONE + "abcdef01" in err, (rc, err)
    w.at(second).answer("--resume", "abcdef01", "and then?")     # its own comes first
    assert remembered("remember other") and not remembered("remember proj")


def test_worktree_comes_first(w):
    main, tree = w.folder("repo"), os.path.join(w.base, "tree")
    git = ["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-C", main]
    env = dict(w.env, GIT_CONFIG_NOSYSTEM="1")
    for args in (["init", "-q"], ["commit", "-q", "--allow-empty", "-m", "x"],
                 ["worktree", "add", "-q", tree]):
        subprocess.run(git + args, env=env, check=True)
    w.trust(main, tree, w.other)
    two_copies(w, tree, w.other)
    w.at(main).answer("--resume", "abcdef01", "and then?")
    assert remembered("remember tree")


def test_folder_is_gone(w):
    old = w.folder("old")
    w.trust(old, w.proj, w.other)
    here = os.path.realpath(w.proj)
    sid = w.at(old).answer("--session-id", UUID, "remember alpha")["session_id"]
    os.rename(old, old + "-renamed")
    rc, out, err = w.at(here).run("-p", "--resume", UUID, "--permission-mode", "bypassPermissions",
                                  "run: pwd")
    assert rc == 0 and "is gone" in err and old in err, (rc, err)
    assert remembered("remember alpha") and here in pwd_of_last_call()
    a = w.at(w.other).app("--resume", sid, "and then?")          # it lives there now
    a.see("ANSWER to and then?")
    assert w.works_in(sid) == here


def test_folder_is_gone_in_the_terminal(w):
    old, here = w.folder("old"), os.path.realpath(w.proj)
    w.trust(old, here)
    sid = w.at(old).answer("remember alpha")["session_id"]
    os.rename(old, old + "-renamed")
    a = w.at(here).app("--resume", sid, "and then?")
    a.see("is gone")
    a.see("ANSWER to and then?")
    assert remembered("remember alpha") and w.works_in(sid) == here


def test_fork_stays_here(w):
    home = os.path.realpath(w.proj)
    sid = w.answer("remember alpha")["session_id"]
    copy = w.at(w.other).answer("--resume", sid, "--fork-session", "run: pwd",
                                "--permission-mode", "bypassPermissions")["session_id"]
    assert copy != sid and remembered("remember alpha")
    assert w.other in pwd_of_last_call()
    a = w.app("--resume", sid, "--fork-session", "in the copy")
    a.see("ANSWER to in the copy")
    assert w.works_in(list(w.pids())[0]) == w.other
    a.close()
    w.at(home).answer("--resume", sid, "still here?")            # as it was
    assert not remembered("in the copy") and not remembered("run: pwd")


def main():
    names = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (names and name[5:] not in names):
            continue
        w = World()
        try:
            day.time_limit(120, name[5:])
            test(w)
            print("ok   %s" % name[5:])
        except Exception as e:                       # noqa: BLE001 - report and go on
            failed += 1
            print("FAIL %s: %s: %s" % (name[5:], type(e).__name__, e))
        finally:
            w.close()
    print("pty_resume_anywhere: %s" % ("%d FAILED" % failed if failed else "all passed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
