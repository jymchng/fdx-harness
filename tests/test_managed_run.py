#!/usr/bin/env python3
"""Managed settings in the real program: what the start says, and that no file,
option or variable gets around them. The two programs of `make managed-test`
are fdx with one difference: they read the folder that this test names. The
real ones do not know that variable, which is tried here too.

    python3 tests/test_managed_run.py [name...]
"""
import json
import os
import subprocess
import sys
import traceback

import pty_daily_use as day
from pty_trust import time_limit
import test_print_mode as printing
from test_sandbox_run import ALL, IN, OUT, WHERE, bash, fake_bwrap

REAL = day.BIN
TEST = os.path.join(day.ROOT, "tests/managed/fdx")
printing.FDX = TEST
OWN = {"permissions": {"allow": ["Bash"]}}


class World(printing.World):
    def __init__(self, managed=None, settings=None):
        super().__init__(settings or {})
        self.org = self.top + "/org"
        os.makedirs(self.org + "/managed-settings.d", 0o755)
        os.chmod(self.org, 0o755)
        self.more = {"FDX_TEST_MANAGED_DIR": self.org}
        if managed is not None:
            self.put("managed-settings.json", managed)

    def put(self, name, what):
        with open(os.path.join(self.org, name), "w") as f:
            f.write(what if isinstance(what, str) else json.dumps(what))
        os.chmod(os.path.join(self.org, name), 0o644)

    def fdx(self, *args, program=TEST):
        env = {"PATH": self.path, "HOME": self.home, "XDG_RUNTIME_DIR": self.top + "/run", "FDX_RUNTIME_DIR": self.top + "/run"}
        env.update(self.more)
        for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
            if k in os.environ:
                env[k] = os.environ[k]
        return subprocess.run([program] + list(args), cwd=self.proj, env=env, stdin=subprocess.DEVNULL,
                              capture_output=True, text=True, timeout=60)


def test_only_the_test_program_looks_elsewhere():
    w = World("{ broken")
    r = w.fdx("doctor", program=REAL)
    assert w.org not in r.stdout + r.stderr and "not valid JSON" not in r.stdout, r.stdout
    for p in (REAL, REAL + "-session"):
        text = open(p, "rb").read()
        assert b"FDX_TEST_MANAGED_DIR" not in text, p
        assert b"/etc/claude-code" in text or b"/Library/Application Support/ClaudeCode" in text, p
    w.close()


def test_broken_file_stops_the_start():
    w = World("{ broken", OWN)
    r = w.run(calls=[bash("touch made.txt")])
    assert r.returncode == 1 and "managed-settings.json: is not valid JSON" in r.stderr and not w.requests, repr(r)
    r = w.fdx("session", "list")
    assert r.returncode == 1 and "does not start" in r.stderr, repr(r)
    r = w.fdx("doctor")                         # it says what is wrong
    assert "keep fdx from starting" in r.stdout and "not valid JSON" in r.stdout, r.stdout
    assert w.fdx("--version").returncode == 0
    w.close()


def test_not_the_organizations():
    """Others can write to it."""
    w = World({"permissions": {"allow": ["Bash"]}})
    os.chmod(w.org + "/managed-settings.json", 0o666)
    r = w.run(calls=[bash("touch made.txt")])
    assert not os.path.exists(w.made) and "others than root can change" in r.stderr, r.stderr
    w.close()


def test_rules():
    w = World({"allowManagedPermissionRulesOnly": True, "permissions": {"allow": ["Bash(echo org *)"], "deny": ["Bash(echo no *)"]}}, OWN)
    w.run(*ALL, "--settings", json.dumps(dict(OWN, allowManagedPermissionRulesOnly=False)),
          calls=[bash("touch made.txt"), bash("echo org yes"), bash("echo no way")])
    out = w.results()
    assert not os.path.exists(w.made) and "org yes" in out and "no way" not in out.replace("echo no way", ""), out
    w.close()


def test_mode():
    w = World({"permissions": {"disableBypassPermissionsMode": "disable"}}, {"permissions": {"disableBypassPermissionsMode": False}})
    for flags in (["--permission-mode", "bypassPermissions"], ["--dangerously-skip-permissions"]):
        w.run(*flags, "--setting-sources", "", calls=[bash("touch made.txt")])
        assert not os.path.exists(w.made), flags
    w.more["FDX_PERMISSION_MODE"] = "bypassPermissions"
    w.run(calls=[bash("touch made.txt")])
    assert not os.path.exists(w.made)
    w.close()


def test_hooks():
    def hook(cmd):
        return {"PreToolUse": [{"hooks": [{"type": "command", "command": cmd}]}]}
    w = World({"allowManagedHooksOnly": True, "hooks": hook("touch org-ran")}, dict(OWN, hooks=hook("touch own-ran"), disableAllHooks=True))
    for flags in ([], ["--bare"], ["--settings", '{"disableAllHooks": true}']):
        w.run(*ALL, *flags, calls=[bash("true")])
        assert os.path.exists(w.proj + "/org-ran") and not os.path.exists(w.proj + "/own-ran"), flags
        os.unlink(w.proj + "/org-ran")
    w.close()


def test_safe_mode():
    """Docs: the policy and its hooks stay, also those of a plugin it turns on; the rest of the organization is off."""
    hook = lambda name: {"PreToolUse": [{"hooks": [{"type": "command", "command": "touch " + name}]}]}
    w = World({"hooks": hook("org-ran"), "permissions": {"deny": ["Bash(echo no *)"]}, "enabledPlugins": {"theirs@inline": True}},
              dict(OWN, hooks=hook("own-ran")))
    w.put("CLAUDE.md", "ORG-MEMORY")
    more = []
    for name in ("theirs", "mine"):
        root = w.top + "/" + name
        for sub, what in ((".claude-plugin/plugin.json", {"name": name}), ("hooks/hooks.json", {"hooks": hook(name + "-ran")})):
            os.makedirs(os.path.dirname(root + "/" + sub), exist_ok=True)
            with open(root + "/" + sub, "w") as f:
                json.dump(what, f)
        more += ["--plugin-dir", root]
    for flags, there in (([], {"org", "own", "theirs", "mine"}), (["--safe-mode"], {"org", "theirs"})):
        w.requests.clear()
        w.run(*ALL, *flags, *more, calls=[bash("echo no way; true")])
        ran = {n for n in ("org", "own", "theirs", "mine") if os.path.exists(w.proj + "/%s-ran" % n)}
        assert ran == there, (flags, ran)
        assert ("ORG-MEMORY" in json.dumps(w.requests[0])) == (not flags), flags
        for n in ran:
            os.unlink(w.proj + "/%s-ran" % n)
    w.close()


def test_skills():
    """skillOverrides of the organization hold, and a skill's own hooks keep to its hook settings."""
    def skill(w, name, more=""):
        os.makedirs("%s/.claude/skills/%s" % (w.proj, name))
        with open("%s/.claude/skills/%s/SKILL.md" % (w.proj, name), "w") as f:
            f.write("---\ndescription: About %s\n%s---\nWork.\n" % (name, more))
    mark = "hooks:\n  PreToolUse:\n    - hooks:\n        - type: command\n          command: touch %s\n"
    use = ("Skill", {"skill": "shown"})
    shown = '{"skillOverrides": {"closed": "on"}}'
    for only in (False, True):
        w = World({"skillOverrides": {"closed": "off"}, "allowManagedHooksOnly": only}, dict(OWN, skillOverrides={"closed": "on"}))
        skill(w, "shown", mark % (w.proj + "/skill-ran"))
        skill(w, "closed")
        w.run(*ALL, "--settings", shown, calls=[use, bash("true")])
        sent = json.dumps(w.requests[0])
        assert "About shown" in sent and "About closed" not in sent, sent[:3000]
        assert os.path.exists(w.proj + "/skill-ran") == (not only), only
        w.close()
    w = World({"hooks": {"PreToolUse": [{"hooks": [{"type": "command", "command": "touch org-ran"}]}]}}, dict(OWN, disableAllHooks=True))
    skill(w, "shown", mark % (w.proj + "/skill-ran"))
    w.run(*ALL, calls=[use, bash("true")])
    assert os.path.exists(w.proj + "/org-ran") and not os.path.exists(w.proj + "/skill-ran")
    w.close()


def test_sandbox():
    w = World({"sandbox": {"enabled": True, "failIfUnavailable": True, "allowUnsandboxedCommands": False}},
              {"sandbox": {"enabled": False, "allowUnsandboxedCommands": True}})
    w.path = fake_bwrap(w.top) + ":" + w.path
    w.run(*ALL, "--settings", '{"sandbox": {"enabled": false}}', calls=[bash(WHERE), bash(WHERE, dangerouslyDisableSandbox=True)])
    assert w.results().count(IN) == 2 and OUT not in w.results(), w.results()
    w.close()


def test_options():
    w = World({"disableSideloadFlags": True}, OWN)
    r = w.run("--mcp-config", '{"mcpServers": {}}')
    assert r.returncode == 1 and "--mcp-config" in r.stderr and "disableSideloadFlags" in r.stderr, r.stderr
    r = w.run("--agents", '{"a": {"description": "d", "prompt": "p"}}')
    assert r.returncode == 1 and "--agents" in r.stderr and not w.requests, r.stderr
    r = w.run("--plugin-dir", w.home)
    assert r.returncode == 1 and "--plugin-dir" in r.stderr and not w.requests, r.stderr
    assert w.run().returncode == 0
    w.put("managed-settings.json", {})
    w.put("managed-mcp.json", {"mcpServers": {}})
    r = w.run("--mcp-config", '{"mcpServers": {}}')
    assert r.returncode == 1 and "enterprise MCP config" in r.stderr, r.stderr
    assert w.run("--bare").returncode == 0
    w.close()


def test_words_for_the_model():
    w = World({"claudeMd": "WORDS-OF-THE-KEY"})
    w.put("CLAUDE.md", "WORDS-OF-THE-FILE\n")
    w.run()
    sent = json.dumps(w.requests[0])
    assert "WORDS-OF-THE-KEY" in sent and "WORDS-OF-THE-FILE" in sent, sent[:3000]
    w.close()


def test_doctor():
    w = World({"language": "french", "deniedModels": ["opus"], "permissions": {"blockReadsOutsideWorkingDirectories": "yes"}})
    w.put("managed-settings.d/10.json", {"language": "german"})
    out = w.fdx("doctor").stdout
    assert "Enterprise managed settings (file + drop-ins)" in out, out
    assert "blockReadsOutsideWorkingDirectories: was present but invalid" in out and "deniedModels" in out, out
    w.close()


def main():
    names = sys.argv[1:] or [n[5:] for n in globals() if n.startswith("test_") and callable(globals()[n])]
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
