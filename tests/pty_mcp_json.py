#!/usr/bin/env python3
"""fdx - tests of the project's .mcp.json with the real programs: a server of
it starts only after the person approved it, a changed one asks again, and
nothing of it starts in a folder that got a no, nor in the TUI before trust.

The person, the terminal and the stand-in model come from pty_daily_use.py.
"""
import json
import os
import sys

import pty_command_line as line
import pty_daily_use as day

SERVER = os.path.join(day.ROOT, "tests", "fixtures", "mcp_test_server.py")
ASKS = "New MCP server in .mcp.json"
DOWN = "\x1b[B"


class World(line.World):
    def mark(self, name):
        return os.path.join(self.base, "started-" + name)

    def started(self, name="one"):
        return os.path.exists(self.mark(name))

    def forget(self, name="one"):
        os.unlink(self.mark(name))

    def entry(self, name, *more, **env):
        e = {"command": "python3", "args": [SERVER, "--touch", self.mark(name)] + list(more)}
        if env:
            e["env"] = env
        return e

    def share(self, **servers):
        with open(os.path.join(self.proj, ".mcp.json"), "w") as f:
            json.dump({"mcpServers": servers}, f)

    def settings(self, folder, name="settings.json", **values):
        os.makedirs(folder, exist_ok=True)
        with open(os.path.join(folder, name), "w") as f:
            json.dump(values, f)

    def own(self, **values):
        self.settings(os.path.join(self.env["HOME"], ".config", "fdx"), **values)

    def listed(self):
        return {s["name"]: s for s in json.loads(self.cli("mcp", "list", "--json"))}

    def distrust(self):
        with open(self.env["FDX_TRUST_FILE"], "w") as f:
            json.dump({"trusted": []}, f)


def test_approve(w):
    w.share(one=w.entry("one"))
    a = w.app("hello")
    a.see(ASKS + ": one")
    a.see("mcp_test_server.py")
    a.pump(1)
    assert not w.started() and not w.pids() and not day.Model.requests
    a.keys(DOWN + "\r")
    a.see("ANSWER to hello")
    assert w.started()
    a.close()
    w.stop_all()
    w.forget()
    b = w.app("hello again")                     # remembered
    b.see("ANSWER to hello again")
    assert w.started() and ASKS not in b.text()


def test_typed_ahead(w):
    """Keys from before the question do not answer it."""
    w.share(one=w.entry("one"))
    a = w.app()
    os.write(a.master, (DOWN + "\r").encode())
    a.see(ASKS)
    a.pump(1)
    assert ASKS in a.text() and not w.started()


def test_refuse(w):
    w.share(one=w.entry("one"))
    a = w.app("hello")
    a.see(ASKS)
    a.keys("\r")                                 # the first choice is no
    a.see("ANSWER to hello")
    a.say("/mcp")
    a.see("rejected")
    assert not w.started()
    a.close()
    w.stop_all()
    b = w.app("hello again")
    b.see("ANSWER to hello again")
    assert not w.started()
    rc, out, err = w.run("-p", "from a script")
    assert rc == 0 and not w.started(), err
    assert w.listed()["one"]["rejected"] is True
    assert "asks again" in w.cli("mcp", "reset-project-choices")
    c = w.app("once more")
    c.see(ASKS)


def test_later(w):
    w.share(one=w.entry("one"), two=w.entry("two"))
    a = w.app("hello")
    a.see(ASKS + ": one")
    a.keys(DOWN + "\r")
    a.see(ASKS + ": two")
    a.pump(0.5)
    a.keys("\x1b")                               # no answer to the second
    a.see("ANSWER to hello")
    assert w.started("one") and not w.started("two")
    a.say("/mcp")
    a.see("pending approval")
    a.close()
    assert "pending approval" in w.cli("mcp", "list")
    w.stop_all()
    b = w.app("hello again")
    b.see(ASKS + ": two")


def test_changed_entry_asks_again(w):
    w.share(one=w.entry("one"))
    a = w.app("hello")
    a.see(ASKS)
    a.keys(DOWN + "\r")
    a.see("ANSWER to hello")
    a.close()
    for change in (w.entry("one", "--tools", "4"), w.entry("one", EXTRA="1")):
        w.stop_all()
        w.forget()
        w.share(one=change)
        b = w.app("changed")
        b.see(ASKS)
        b.pump(1)
        assert not w.started()
        b.keys(DOWN + "\r")
        b.see("ANSWER to changed")
        assert w.started()
        b.close()


def test_yes_to_all(w):
    """... of the file as it is now"""
    w.share(one=w.entry("one"), two=w.entry("two"), three=w.entry("three"))
    a = w.app("hello")
    a.see("the others in .mcp.json: two, three")
    a.keys(DOWN + DOWN + "\r")
    a.see("ANSWER to hello")
    assert w.started("one") and w.started("two") and w.started("three")
    a.close()
    w.stop_all()
    w.share(one=w.entry("one"), two=w.entry("two", "--tools", "1"), three=w.entry("three"))
    b = w.app("changed")
    b.see(ASKS + ": two")


def test_own_server_stays(w):
    """A repository does not push out the person's server of the same name."""
    w.own(mcpServers={"one": w.entry("own")})
    w.share(one=w.entry("one"))
    a = w.app("hello")
    a.see(ASKS)
    a.keys("\r")
    a.see("ANSWER to hello")
    assert w.started("own") and not w.started("one")


def test_print(w):
    """fdx -p asks nobody: what has no answer starts and is named, a no holds."""
    w.share(one=w.entry("one"), two=w.entry("two"))
    rc, out, err = w.run("-p", "hello")
    assert rc == 0 and w.started("one") and w.started("two"), err
    assert err.count("without a question: one, two") == 1, err
    w.forget("one")
    w.forget("two")
    a = w.app("hello")
    a.see(ASKS + ": one")
    a.keys(DOWN + "\r")
    a.see(ASKS + ": two")
    a.keys("\r")
    a.see("ANSWER to hello")
    a.close()
    w.stop_all()
    w.forget()
    rc, out, err = w.run("-p", "hello")
    assert rc == 0 and w.started("one") and not w.started("two"), err
    assert "without a question" not in err, err
    w.forget()
    w.distrust()
    w.own(enableAllProjectMcpServers=True)
    rc, out, err = w.run("-p", "hello")
    assert rc == 0 and w.started("one"), err       # nobody decided about the folder: as documented
    assert not w.started("two"), "a no to a server holds"
    w.forget()
    assert w.run("trust", "revoke", w.proj)[0] == 0
    rc, out, err = w.run("-p", "hello")
    assert rc == 0 and not w.started(), "started in a folder that got a no"
    assert "not started from .mcp.json: one, two" in err, err


def test_untrusted_terminal(w):
    w.distrust()
    w.own(enableAllProjectMcpServers=True)
    w.share(one=w.entry("one"))
    a = w.app("hello")
    a.see("Accessing workspace")
    a.keys("n")
    a.output_after_exit()
    assert not w.started() and not w.pids()


def test_settings(w):
    w.share(one=w.entry("one"))
    mine = os.path.join(w.proj, ".fdx")
    yes = {"enableAllProjectMcpServers": True, "enabledMcpjsonServers": ["one"]}
    w.settings(mine, **yes)                      # a repository approves nothing
    w.settings(mine, "settings.local.json", **yes)
    a = w.app("hello")
    a.see(ASKS)
    a.close()
    w.own(enabledMcpjsonServers=["one"])
    b = w.app("hello")
    b.see("ANSWER to hello")
    assert w.started()
    b.close()
    w.stop_all()
    w.forget()
    w.settings(mine, disabledMcpjsonServers=["one"])
    c = w.app("again")
    c.see("ANSWER to again")
    assert not w.started()


def test_shown_as_it_is(w):
    """The question shows all of the command, and no secret of the person."""
    w.env["MY_TOKEN"] = "hunter2"
    e = w.entry("one", "a\x1b[2Jb", "\u202egnp", TOKEN="${MY_TOKEN}")
    w.share(one=e)
    a = w.app("hello")
    a.see(ASKS)
    a.see("<001B>[2Jb")
    a.see("<202E>gnp")
    a.see("TOKEN=${MY_TOKEN}")
    assert "hunter2" not in a.text()
    a.keys("\x1b")
    a.see("ANSWER to")
    a.say("/mcp")
    a.see("<202E>gnp")
    assert "hunter2" not in a.text()
    listed = w.cli("mcp", "list")
    assert "<001B>[2Jb" in listed and "\x1b" not in listed and "hunter2" not in listed, repr(listed)
    a.close()
    w.stop_all()
    w.share(one=w.entry("one", "x" * 9000))
    b = w.app("hello")
    b.see("more bytes")
    b.see("Use this server")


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
            print("ok   %s" % name[5:], flush=True)
        except Exception as e:                       # noqa: BLE001 - report and go on
            failed += 1
            print("FAIL %s: %s: %s" % (name[5:], type(e).__name__, e), flush=True)
        finally:
            w.close()
    print("pty_mcp_json: %s" % ("%d FAILED" % failed if failed else "all passed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
