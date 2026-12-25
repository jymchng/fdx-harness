#!/usr/bin/env python3
"""The list of past conversations (/resume, --resume), names and files as what
--resume takes, and `fdx purge`.

    python3 tests/pty_past_conversations.py [name…]

A repository `main` with a worktree `tree`, a folder `other` beside it, and a
stand-in model."""
import glob
import json
import os
import re
import subprocess
import sys

import pty_command_line as line
import pty_daily_use as day
from pty_status_usage import clipboard

MARKED = re.compile(r"archived · (just now|\d)")      # in the line of a conversation, not in the keys
ESC, DOWN = "\x1b", "\x1b[B"
CTRL = {c: chr(ord(c) & 31) for c in "abersvw"}


class World(line.World):
    def __init__(self):
        super().__init__()
        self.env.update(FDX_OSC52="1", SSH_CONNECTION="", SSH_TTY="")
        self.home = self.env["HOME"]
        self.main = os.path.realpath(self.proj)
        self.other = os.path.realpath(self.base) + "/it's other"
        self.tree = os.path.realpath(self.base) + "/tree"
        os.mkdir(self.other)
        self.git("init", "-q", "-b", "trunk")
        self.git("commit", "-q", "--allow-empty", "-m", "first")
        self.git("worktree", "add", "-q", "-b", "side", self.tree)
        self.trust(self.main, self.other, self.tree)

    def git(self, *args):
        env = dict(self.env, GIT_CONFIG_GLOBAL="/dev/null", GIT_CONFIG_SYSTEM="/dev/null")
        subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-C", self.main] + list(args),
                       env=env, check=True, capture_output=True)

    def trust(self, *folders):
        with open(self.env["FDX_TRUST_FILE"], "w") as f:
            json.dump({"trusted": list(folders)}, f)

    def at(self, folder):
        self.proj = folder
        return self

    def works_in(self, sid):
        with open(os.path.join(self.rt, "sessions", sid + ".json")) as f:
            return json.load(f)["project_path"]

    def saved(self, folder, name, text):
        """A conversation of that folder, whose session has ended."""
        here, self.proj = self.proj, folder
        sid = self.answer("-n", name, text)["session_id"][:8]
        self.proj = here
        return sid

    def kept(self, what):
        return glob.glob(self.home + "/.local/" + what)


def three(w):
    return (w.saved(w.main, "alpha here", "remember alpha"), w.saved(w.tree, "beta tree", "remember beta"),
            w.saved(w.other, "gamma other", "remember gamma"))


def test_widen(w):
    """Ctrl+W: the worktrees; Ctrl+A: all; again: this folder."""
    three(w)
    a = w.app("--resume")
    a.see("alpha here")
    assert "beta tree" not in a.text() and "Resume session (1 of 1)" in a.text(), a.text()
    a.keys(CTRL["w"])
    a.see("beta tree")
    assert "gamma other" not in a.text() and "· side · " in a.text() and "/tree" in a.text(), a.text()
    a.keys(CTRL["a"])
    a.see("gamma other")
    assert "alpha here" in a.text() and "beta tree" in a.text(), a.text()
    a.keys(CTRL["a"])
    a.gone("gamma other")
    assert "beta tree" not in a.text()
    a.close()
    b = w.at(w.other).app("--resume")        # no repository: no worktrees to show
    b.see("gamma other")
    assert "Ctrl+W" not in b.text() and "Ctrl+A to show all projects" in b.text(), b.text()


def test_branch(w):
    """Ctrl+B: those whose last prompt was on the branch of now."""
    w.saved(w.main, "on trunk", "one")
    w.git("checkout", "-q", "-b", "feature")
    w.saved(w.main, "on feature", "two")
    a = w.app("--resume")
    a.see("on trunk")
    a.keys(CTRL["b"])
    a.gone("on trunk")
    a.see("only the branch feature")
    assert "on feature" in a.text()
    a.keys(CTRL["b"])
    a.see("on trunk")


def test_show(w):
    """Space shows the conversation; as text, whatever is in it."""
    w.saved(w.main, "the \u202eplan", "tell me \x1b[31mred")
    a = w.app("--resume")
    a.see("plan")
    a.keys(" ")
    a.see("> tell me")
    a.see("ANSWER to")
    a.see("Esc to go back")
    assert "\u202e" not in a.raw.decode("utf-8", "replace")
    a.keys(ESC)
    a.see("Ctrl+R to")
    a.keys(CTRL["v"])
    a.see("> tell me")
    a.keys("\r")
    a.see("ANSWER to")
    a.say("go on")
    a.see("ANSWER to go on")


def test_search(w):
    """Typing searches, j and k move, / begins a search with them."""
    w.saved(w.main, "second one", "x")
    w.saved(w.main, "join tables", "y")
    a = w.app("--resume")
    a.see("second one")
    a.keys("j")
    assert "⌕ type to search" in a.text()
    a.keys("/")
    a.keys("join")
    a.see("⌕ join")
    a.gone("second one")
    a.keys(ESC)
    a.see("second one")
    assert "⌕ type to search" in a.text()
    a.keys("sec")
    a.gone("join tables")
    a.keys(" on")                             # a space belongs to the search now
    a.see("⌕ sec on")
    a.see("second one")


def test_archive_and_name(w):
    """Ctrl+E and Ctrl+S, also for the session of another folder; --continue
    goes past it, and a new prompt brings it back."""
    old, tree, _ = three(w)
    a = w.app("--resume")
    a.see("alpha here")
    a.keys(CTRL["w"])
    a.see("beta tree")
    for key in "jk":
        if "❯ beta tree" not in a.text():
            a.keys(key)
    a.see("❯ beta tree")
    a.keys(CTRL["r"])
    a.see("Rename:")
    a.keys("\x15")
    a.say("the \u200bbeta")
    a.see("the beta")
    a.keys(CTRL["e"])
    a.gone("the beta")
    a.keys(CTRL["s"])
    a.see("the beta")
    a.until("the mark", lambda: MARKED.search(a.text()))
    a.close()
    b = w.at(w.tree).app("--continue")
    assert b.p.wait(10) == 1, "an archived conversation was continued"
    w.answer("--resume", tree, "again")
    c = w.app("--resume")
    c.see("the beta")
    assert not MARKED.search(c.text()), c.text()


def test_other_worktree(w):
    """Chosen in the list, it goes on in its own worktree."""
    _, tree, _ = three(w)
    a = w.app("--resume")
    a.see("alpha here")
    a.keys(CTRL["w"])
    a.see("beta tree")
    a.keys("/")
    a.keys("beta\r")
    a.see("ANSWER to remember beta")
    assert w.works_in(tree) == w.tree


def test_other_project(w):
    """The command for the shell, in the clipboard; it works."""
    _, _, sid = three(w)
    a = w.app("--resume")
    a.see("alpha here")
    a.keys(CTRL["a"])
    a.see("gamma other")
    a.keys("/")
    a.keys("gamma\r")
    a.see("belongs to another project")
    command = clipboard(a)
    assert command == "cd '%s' && fdx --resume %s" % (w.other.replace("'", "'\\''"), sid), command
    assert not w.pids(), "a session was started"
    folder = subprocess.run(["sh", "-c", command.split(" && fdx")[0] + " && pwd -P"], capture_output=True, text=True).stdout.strip()
    assert folder == w.other
    a.keys(ESC)
    a.see("gamma other")
    a.close()
    os.rmdir(w.other)                          # gone: it goes on here
    b = w.app("--resume")
    b.see("alpha here")
    b.keys(CTRL["a"])
    b.see("gamma other")
    b.keys("/")
    b.keys("gamma\r")
    b.see("ANSWER to remember gamma")
    assert w.works_in(sid) == w.main


def test_untrusted_worktree(w):
    """One that was refused by itself: nothing starts in it."""
    three(w)
    outside = os.path.realpath(w.base) + "/again"
    w.git("worktree", "add", "-q", "-b", "again", outside)
    w.trust(w.main, outside)
    sid = w.saved(outside, "delta again", "remember delta")
    # an answer to the main checkout counts for its worktrees; start in one that has its own
    w.trust(outside)
    a = w.at(outside).app("--resume")
    a.see("delta again")
    a.keys(CTRL["w"])
    a.see("alpha here")
    a.keys("/")
    a.keys("alpha\r")
    a.see("a worktree that you have not trusted")
    a.pump(1)
    assert not w.pids(), sid


def test_name_in_a_worktree(w):
    """--resume and /resume with a name look in all worktrees."""
    _, tree, _ = three(w)
    assert w.answer("--resume", "beta tree", "and?")["session_id"][:8] == tree
    a = w.app("--resume", "beta tree", "in the terminal")
    a.see("ANSWER to in the terminal")
    assert w.works_in(tree) == w.tree
    a.close()
    w.stop_all()
    rc, _, err = w.run("-p", "--resume", "gamma other", "x")
    assert rc != 0, "a name of another project was taken"
    w.saved(w.main, "beta tree", "remember a second beta")
    rc, _, err = w.run("-p", "--resume", "beta tree", "x")
    assert rc == 1 and "more than one" in err, (rc, err)
    b = w.app("--resume", "beta tree")
    b.see("⌕ beta tree")
    b.see("all worktrees")
    assert "of 2)" in b.text(), b.text()


def test_file(w):
    """--resume with the path of a conversation's file; no other file."""
    _, _, sid = three(w)
    files = w.kept("share/fdx/sessions/*-%s.fdx" % sid)
    if files:                                  # not with SQLite, which has one file for all
        assert w.answer("--resume", files[0], "and?")["session_id"][:8] == sid
        copy = os.path.join(w.base, os.path.basename(files[0]))
        with open(files[0], "rb") as f, open(copy, "wb") as g:
            g.write(f.read())
        assert w.run("-p", "--resume", copy, "x")[0] != 0, "a file from elsewhere was taken"
    assert w.run("-p", "--resume", "/etc/hosts", "x")[0] != 0


def purge(w, *args):
    return w.run("purge", *args)


def test_purge(w):
    """The plan, the question, and only what belongs to the project."""
    here, tree, other = three(w)
    memory = w.home + "/.local/state/fdx/memory"
    a = w.app("--resume", here, "typed here")
    a.see("ANSWER to typed here")
    a.close()
    w.stop_all()
    os.makedirs(memory + "/x")
    log = w.home + "/.fdx/debug/%s.txt"           # of --debug
    os.makedirs(os.path.dirname(log))
    for sid in (here, other):
        with open(log % sid, "w") as f:
            f.write("a log\n")
    os.symlink(w.other, memory + "/x/link")
    # the name is a hash of the folder; let fdx say it
    rc, out, err = purge(w, w.main)
    assert rc == 1 and "--yes" in err and "Purge plan" not in out, "without a terminal it asks nothing: " + out + err
    rc, out, err = purge(w, w.main, "--dry-run")
    assert rc == 0 and "Purge plan for " + w.main in out and "1 conversation," in out, out + err
    assert "typed there" in out and "Dry run:" in out and "fdx purge <that folder>" in out, out
    assert w.answer("--resume", here, "still there")["session_id"][:8] == here

    b = w.app("purge", w.main)
    b.see("This can't be undone. [y/N]")
    b.say("")
    b.see("Nothing was deleted.")
    c = w.app("purge", w.main)
    c.see("[y/N]")
    c.say("y")
    c.see("Deleted")
    assert c.p.wait(10) == 0
    rc, _, err = w.run("-p", "--resume", here, "x")
    assert rc == 1 and "No conversation found" in err, err
    assert not [p for p in w.kept("share/fdx/*/*") + w.kept("state/fdx/*") + w.kept("state/fdx/*/*") if here in p]
    assert not os.path.exists(log % here) and os.path.exists(log % other)
    with open(w.env["FDX_TRUST_FILE"]) as f:
        assert json.load(f)["trusted"] == sorted([w.other, w.tree])
    assert os.path.isdir(w.main + "/.git") and os.path.isdir(memory + "/x")
    assert w.answer("--resume", tree, "x") and w.answer("--resume", other, "x")

    rc, out, err = purge(w, w.main, "--yes")
    assert rc in (0, 1) and "Deleted" not in out, out + err
    assert purge(w, w.base + "/never", "--yes")[0] == 1
    assert purge(w, "--all", w.main)[0] == 2


def test_purge_running(w):
    """A session that runs keeps everything of it."""
    ended = w.saved(w.main, "ended", "x")
    a = w.app("still at work")
    a.see("ANSWER to still at work")
    sid = list(w.pids())[0]
    rc, out, err = purge(w, w.main, "-y")
    assert rc == 0 and "1 session of" in out and "running" in out, out + err
    a.say("and now?")
    a.see("ANSWER to and now?")
    a.close()
    w.stop_all()
    assert w.answer("--resume", sid, "x")
    assert w.run("-p", "--resume", ended, "x")[0] == 1


def test_purge_all(w):
    """--all with a refusal that stays, and a link that is not followed."""
    three(w)
    memory = w.home + "/.local/state/fdx/memory"
    os.makedirs(memory + "/old-12345678/deep")
    for path in (w.other + "/mine.md", memory + "/old-12345678/deep/note.md"):
        with open(path, "w") as f:
            f.write("text")
    os.symlink(w.other, memory + "/old-12345678/deep/link")
    os.symlink(w.other, memory + "/link-12345678")
    with open(w.env["FDX_TRUST_FILE"], "w") as f:
        json.dump({"trusted": [w.main, w.other], "hooksOff": [w.other], "refused": [w.tree]}, f)
    a = w.app("purge", "--all", "-i")
    while True:
        a.until("a question or the end", lambda: "[y/N]" in a.text().rstrip().split("\n")[-1] or a.p.poll() is not None)
        if a.p.poll() is not None:
            break
        before = len(a.raw)
        a.say("y")
        a.until("more", lambda: len(a.raw) > before + 3)
    assert a.p.wait() == 0, a.text()
    assert not os.path.exists(memory + "/old-12345678")
    assert os.path.exists(w.other + "/mine.md"), "a link was followed"
    with open(w.env["FDX_TRUST_FILE"]) as f:
        left = json.load(f)
    assert left["trusted"] == [w.other] and left["refused"] == [w.tree] and left["hooksOff"] == [w.other], left
    for name in ("alpha here", "beta tree", "gamma other"):
        assert w.run("-p", "--resume", name, "x")[0] != 0


def main():
    names = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (names and name[5:] not in names):
            continue
        w = World()
        try:
            day.time_limit(150, name[5:])
            test(w)
            print("ok   %s" % name[5:], flush=True)
        except Exception as e:                       # noqa: BLE001 - report and go on
            failed += 1
            print("FAIL %s: %s: %s" % (name[5:], type(e).__name__, e), flush=True)
        finally:
            w.close()
    print("pty_past_conversations: %s" % ("%d FAILED" % failed if failed else "all passed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
