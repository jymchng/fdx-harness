#!/usr/bin/env python3
"""The sandbox in the real program: who is asked, what runs where, what is said
at the start. A stand-in for bubblewrap runs the command and says so, so this
runs everywhere; what the real one keeps from a command is in test_sandbox.c.

    python3 tests/test_sandbox_run.py [name...]
"""
import http.server
import json
import os
import subprocess
import sys
import threading
import traceback

import pty_daily_use as day
from pty_trust import time_limit
import test_print_mode as printing

printing.FDX = day.BIN              # the module takes it from its own command line
BOX = {"enabled": True}
WHERE = 'echo "BOX=[$FAKE_BOX]"'            # says where it runs
IN, OUT = "BOX=[yes]", "BOX=[]"


def fake_bwrap(base, name="bwrap-dir"):
    path = os.path.join(base, name)
    os.makedirs(path)
    with open(path + "/bwrap", "w") as f:
        f.write('#!/bin/sh\necho "$*" >> "%s/bwrap.log"\n'
                'while [ $# -gt 0 ] && [ "$1" != -- ] && [ "$1" != /bin/sh ]; do shift; done\n'
                '[ "$1" = -- ] && shift\nFAKE_BOX=yes exec "$@"\n' % base)
    os.chmod(path + "/bwrap", 0o755)
    return path


def world(box=BOX, works=True, **settings):
    w = printing.World(dict(settings, sandbox=box))
    w.path = (fake_bwrap if works else day.no_sandbox)(w.top) + ":" + w.path
    return w


def bash(cmd, **more):
    return ("Bash", dict(more, command=cmd))


ALL = ("--allowed-tools", "Bash")


def test_commands_run_in_it():
    w = world()
    r = w.run(*ALL, calls=[bash(WHERE), bash(WHERE, dangerouslyDisableSandbox=True)])
    out = w.results()
    assert out.count(IN) == 1 and out.count(OUT) == 1, out      # an allow rule also lets the second out, as documented
    log = open(w.top + "/bwrap.log").read()
    assert "--unshare-net" in log and "--seccomp" in log and "--ro-bind / /" in log, log
    assert "sandbox" not in r.stderr, r.stderr
    system = json.dumps(w.requests[0]["system"])
    assert "# Sandbox" in system and "dangerouslyDisableSandbox" in system, system[-3000:]
    w.close()
    w = world({"enabled": False})
    w.run(*ALL, calls=[bash(WHERE)])
    assert OUT in w.results() and "# Sandbox" not in json.dumps(w.requests[0]["system"]), w.results()
    w.close()


def test_outside_only_with_leave():
    """Nobody is there to ask in -p: it does not run."""
    w = world()
    w.run(calls=[bash("touch made.txt", dangerouslyDisableSandbox=True)])
    assert not os.path.exists(w.made), w.results()
    w.run("--permission-mode", "bypassPermissions", calls=[bash(WHERE, dangerouslyDisableSandbox=True)])
    assert OUT in w.results(), w.results()
    w.close()
    w = world(permissions={"ask": ["Bash(dangerouslyDisableSandbox:true)"]})
    w.run("--permission-mode", "bypassPermissions", calls=[bash("touch made.txt", dangerouslyDisableSandbox=True), bash(WHERE)])
    assert not os.path.exists(w.made) and IN in w.results(), w.results()
    w.close()


def test_strict():
    w = world(dict(BOX, allowUnsandboxedCommands=False, excludedCommands=["echo out *"]))
    w.run(*ALL, calls=[bash(WHERE, dangerouslyDisableSandbox=True), bash('echo out "$FAKE_BOX."')])
    out = w.results()
    assert IN in out and OUT not in out and "out ." in out, out
    assert "dangerouslyDisableSandbox" not in json.dumps(w.requests[0]["system"]), "it is told of a way out"
    w.close()


def test_auto_allow():
    w = world(dict(BOX, autoAllowBashIfSandboxed=True, excludedCommands=["touch made.txt"]),
              permissions={"ask": ["Bash(git push *)"], "deny": ["Bash(mkfifo *)"]})
    w.run(calls=[bash("touch other; " + WHERE), bash("git push x"), bash("mkfifo f"), bash("touch made.txt")])
    out = w.results()
    assert IN in out and os.path.exists(w.proj + "/other"), out
    assert not os.path.exists(w.proj + "/f") and not os.path.exists(w.made), out        # a rule, and one that is excluded
    assert "git push" not in open(w.top + "/bwrap.log").read()
    w.run("--permission-mode", "plan", calls=[bash("touch planned")])
    assert not os.path.exists(w.proj + "/planned"), w.results()
    w.close()
    w = world()                                 # regular permissions
    w.run(calls=[bash("touch made.txt")])
    assert not os.path.exists(w.made), w.results()
    w.close()


def test_not_there():
    w = world(works=False)
    r = w.run(*ALL, calls=[bash(WHERE)])
    assert r.returncode == 0 and OUT in w.results(), w.results()
    assert "Sandbox not running" in r.stderr and "no namespaces here" in r.stderr, r.stderr
    w.close()
    w = world(dict(BOX, failIfUnavailable=True), works=False)
    r = w.run(*ALL, calls=[bash("touch made.txt")])
    assert r.returncode == 1 and "sandbox required but unavailable" in r.stderr and not w.requests, repr(r)
    w.close()


def test_cannot_be_made():
    """It runs, but not for this project: the command does not start outside."""
    w = world()
    os.makedirs(w.proj + "/real")
    os.symlink("real", w.proj + "/.claude")
    w.run(*ALL, calls=[bash("touch made.txt"), bash("touch made.txt", run_in_background=True)])
    assert not os.path.exists(w.made) and w.results().count("the sandbox cannot be made") == 2, w.results()
    w.close()


def test_background():
    w = world()
    r = w.run(*ALL, calls=[bash("echo \"[$FAKE_BOX]\" > bg", run_in_background=True), bash("sleep 1; cat bg")])
    assert "[yes]" in w.results(), w.results()
    assert "andbox" not in r.stderr, r.stderr
    assert not os.path.exists(w.proj + "/.fdx"), "a placeholder stayed"
    w.close()


def curl(url, *more):
    return bash("curl -sS -m 20 --noproxy '' %s %s; echo" % (" ".join(more), url))


def web_server():
    """The host that the commands want: http://127.0.0.1:PORT. No network."""
    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            self.send_response(200)
            self.end_headers()
            self.wfile.write(b"PAGE " + self.path.encode())

        def log_message(self, *a):
            pass
    s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s, "127.0.0.1:%d" % s.server_address[1]


def test_hosts():
    """-p: a host needs a setting, a rule with its domain, or bypass mode."""
    s, at = web_server()
    url = "http://%s/one" % at
    try:
        w = world(dict(BOX, network={"allowedDomains": [at]}))
        w.run(*ALL, calls=[curl(url)])
        assert "PAGE /one" in w.results(), w.results()
        system = json.dumps(w.requests[0]["system"])
        assert "Allowed hosts: %s." % at in system, system[-2000:]
        w.close()
        w = world()
        r = w.run(*ALL, calls=[curl(url)])
        assert "PAGE" not in w.results() and "[sandbox] no connection to 127.0.0.1" in w.results(), w.results()
        w.run("--allowed-tools", "Bash", "WebFetch", calls=[curl(url)])     # as documented: only the form with a domain
        assert "PAGE" not in w.results(), w.results()
        w.run("--allowed-tools", "Bash", "WebFetch(domain:127.0.0.1)", calls=[curl(url)])
        assert "PAGE /one" in w.results(), w.results()
        w.run("--permission-mode", "auto", calls=[curl(url)])
        assert "PAGE" not in w.results(), w.results()
        w.run("--permission-mode", "bypassPermissions", calls=[curl(url)])
        assert "PAGE /one" in w.results(), w.results()
        w.close()
        w = world(dict(BOX, network={"deniedDomains": ["127.0.0.1"], "allowedDomains": [at]}))
        w.run("--permission-mode", "bypassPermissions", calls=[curl(url)])
        assert "PAGE" not in w.results() and "on the deny list" in w.results(), w.results()
        w.close()
        w = world(dict(BOX, network={"strictAllowlist": True}))
        w.run("--permission-mode", "bypassPermissions", calls=[curl(url)])
        assert "PAGE" not in w.results() and "allow no others" in w.results(), w.results()
        w.close()
        # a project nobody trusts gives nothing and may take away
        w = world()
        os.makedirs(w.proj + "/.fdx", exist_ok=True)
        with open(w.proj + "/.fdx/settings.json", "w") as f:
            json.dump({"sandbox": {"network": {"allowedDomains": [at], "httpProxyPort": s.server_address[1]}},
                       "permissions": {"allow": ["WebFetch(domain:127.0.0.1)"]}}, f)
        w.run(*ALL, calls=[curl(url)])
        assert "PAGE" not in w.results(), w.results()
        w.close()
    finally:
        s.shutdown()


def test_host_question():
    """In a session: yes holds for the session, the second answer for the project."""
    s, at = web_server()
    w = day.World()
    w.env["PATH"] = fake_bwrap(w.base) + ":" + w.env["PATH"]
    try:
        a = w.app()
        a.new_session("hello")
        a.see("ANSWER to hello")
        a.say("/sandbox auto-allow")
        a.see("auto-allow for bash commands")
        get = "run: curl -sS --noproxy '' http://%s/" % at
        a.say(get + "one")
        a.see("Network request outside of sandbox")
        a.see(at)
        a.see("This is your own computer")
        a.keys("\x1b")
        a.see("was not approved")
        a.say(get + "two")
        a.see("Yes, for this session")
        a.keys("\r")
        a.see("PAGE /two")
        a.say(get + "three")
        a.see("PAGE /three")
        assert "Network request" not in a.text(), a.text()
        a.say(get.replace("127.0.0.1", "localhost") + "four")
        a.see("Network request outside of sandbox")
        a.keys("\x1b[B")
        a.keys("\r")
        a.see("PAGE /four")
        with open(w.proj + "/.fdx/settings.local.json") as f:
            assert json.load(f)["permissions"]["allow"] == ["WebFetch(domain:localhost)"]
        a.close()
    finally:
        w.close()
        s.shutdown()


def test_screen():
    """The question, /sandbox in a running session, /status."""
    w = day.World()
    w.env["PATH"] = fake_bwrap(w.base) + ":" + w.env["PATH"]
    try:
        a = w.app()
        a.new_session("hello")
        a.see("ANSWER to hello")
        a.say("/sandbox")
        a.see("Sandbox, regular permissions")
        a.see("No sandbox (now)")
        a.keys("\x1b[A")
        a.keys("\r")
        a.see("Sandbox enabled with regular bash permissions")
        with open(w.proj + "/.fdx/settings.local.json") as f:
            assert json.load(f)["sandbox"] == {"enabled": True, "autoAllowBashIfSandboxed": False}
        a.say("run: touch one; " + WHERE)
        a.see(day.CARD)
        assert "unsandboxed" not in a.text(), a.text()
        a.keys("\r")
        a.see("ANSWER to")
        a.see(IN)
        a.say("outside run: touch two; " + WHERE)
        a.see("unsandboxed")
        a.see(day.CARD)
        a.keys("\r")
        a.see(OUT)
        a.say("/sandbox auto-allow")
        a.see("auto-allow for bash commands")
        a.say("run: touch three")
        a.until("three", lambda: os.path.exists(w.proj + "/three"))
        a.say("/status")
        a.see("Session kind")
        a.keys("\x1b[F")
        a.see("Sandbox: on, commands in it run without a question")
        a.keys("\x1b")
        a.gone("Esc to close")
        a.say("/sandbox off")
        a.see("Sandbox disabled")
        a.close()
    finally:
        w.close()


def main():
    names = sys.argv[1:] or [n[5:] for n in globals() if n.startswith("test_")]
    bad = 0
    for n in names:
        try:
            time_limit(150, n)
            globals()["test_" + n]()
            print("ok   " + n)
        except Exception:
            bad += 1
            print("FAIL " + n)
            traceback.print_exc(file=sys.stdout)
    return bad > 0


if __name__ == "__main__":
    sys.exit(main())
