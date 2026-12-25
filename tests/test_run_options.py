#!/usr/bin/env python3
"""The options that change one run: system prompt, settings, MCP servers, tools,
--bare and --max-turns, with `fdx -p` and over a restart of the session. The
stand-in model and the folders come from test_print_run.py: no network, no key.

  python3 tests/test_run_options.py [name...]    FDX=path of another fdx
"""
import http.server, json, os, re, sys, threading

import test_print_run as base
from test_print_run import check, seen

BYPASS = ["--permission-mode", "bypassPermissions"]
SERVER = r'''
import json, sys
for line in sys.stdin:
    q = json.loads(line)
    if "id" not in q: continue
    r = {"initialize": {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}}, "serverInfo": {"name": "t"}},
         "tools/list": {"tools": [{"name": "ping", "description": "p", "inputSchema": {"type": "object"}}]}}.get(q["method"], {})
    print(json.dumps({"jsonrpc": "2.0", "id": q["id"], "result": r}), flush=True)
'''


def system(req=None):
    return (req or seen[-1])["messages"][0]["content"]


def tools():
    return sorted(t["function"]["name"] for t in seen[-1].get("tools", []))


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text if isinstance(text, str) else json.dumps(text))
    return path


def ask(w, *args, **kw):
    """One answer as JSON; the request that was sent is seen[-1]."""
    n = len(seen)
    rc, out, err = w.run("-p", "--output-format", "json", *args, **kw)
    check(rc == 0 and len(seen) > n, "an answer to %r" % (args,), rc, out, err)
    return json.loads(out) if rc == 0 else {"session_id": "00000000", "result": ""}


def mark(w, name):
    """A command that leaves a file: did it run?"""
    return "touch " + w.d + "/" + name


def ran(w, name):
    return os.path.exists(w.d + "/" + name)


def system_prompt(w):
    write(w.proj + "/CLAUDE.md", "PROJECT-MEMORY")
    ask(w, "hi")
    check("You are fdx" in system() and "PROJECT-MEMORY" in system(), "the default prompt")
    ask(w, "hi", "--system-prompt", "ONLY-THIS")
    check(system().startswith("ONLY-THIS") and "You are fdx" not in system() and "PROJECT-MEMORY" in system(),
          "--system-prompt replaces the default prompt, not the memory files", system()[:300])
    f, g = write(w.d + "/own.txt", "FROM-FILE"), write(w.d + "/more.txt", "MORE-FILE")
    ask(w, "hi", "--append-system-prompt", "MORE-TEXT", "--append-system-prompt-file", g)
    s = system()
    check("You are fdx" in s and "MORE-FILE\n\nMORE-TEXT" in s, "append: the file first, an empty line, the text", s[-300:])
    ask(w, "hi", "--system-prompt-file", f, "--system-prompt", "TEXT", "--append-system-prompt-file", g)
    s = system()
    check(s.startswith("FROM-FILE\n\nTEXT") and s.index("MORE-FILE") > s.index("TEXT") and "You are fdx" not in s,
          "all of them together", s[:300])
    ask(w, 'call: Agent {"description":"look","prompt":"look around","subagent_type":"researcher"}', "--system-prompt", "ONLY-THIS", *BYPASS)
    subs = [q for q in seen[-6:] if "look around" in json.dumps(q["messages"][1:]) and not system(q).startswith("ONLY-THIS")]
    check(subs and "You are fdx" in system(subs[-1]), "a subagent keeps its own prompt")


def resumed_prompt(w):
    """Docs: System prompt flags in resumed conversations."""
    sid = ask(w, "one", "--append-system-prompt", "FIRST-RULES")["session_id"]
    ask(w, "two", "-r", sid)
    check("FIRST-RULES" in system(), "kept without the flag")
    rc, out, err = w.run("-p", "three", "-r", sid, "--append-system-prompt", "OTHER-RULES")
    check("FIRST-RULES" in system() and "OTHER-RULES" not in system(), "kept against another text")
    check(rc == 0 and "keeps the system prompt" in err, "and it says so", err)
    copy = ask(w, "in a copy", "-r", sid, "--fork-session")["session_id"]
    check(copy != sid and "FIRST-RULES" in system(), "a fork keeps it")
    ask(w, "four", "-r", sid, "--append-system-prompt", "OTHER-RULES", "--system-prompt-snapshot", "off")
    check("OTHER-RULES" in system() and "FIRST-RULES" not in system(), "--system-prompt-snapshot off")
    plain = ask(w, "one")["session_id"]
    ask(w, "two", "-r", plain, "--system-prompt", "LATE")
    check("You are fdx" in system(), "a conversation that began without flags stays so")
    # once it is compacted the text of the last launch counts, and it is the new record
    write(w.d + "/small.ini", "[agent]\ncontext_window = 9000\nautocompact = 60\n")
    ini = {"FDX_CONFIG": w.d + "/small.ini"}
    for i in range(4):
        ask(w, "w%d " % i + "word " * 2000, "-r", sid, "--append-system-prompt", "NEW-RULES", **ini)
    check("NEW-RULES" in system() and "FIRST-RULES" not in system(), "the new text after a compaction")
    ask(w, "five", "-r", sid)            # (with the small window it would be compacted again)
    check("NEW-RULES" in system(), "and it is recorded")


def restart(w):
    """A session process that dies comes back with the same options."""
    w.env["FDX_MODEL"] = ""               # it would win over every settings file
    write(w.home + "/.config/fdx/settings.json", {"model": "of-the-file"})
    opts = ["--tools", "Read", "--append-system-prompt", "KEEP-RULES", "--settings", '{"model":"of-the-flag"}']
    live = None
    p = w.start("-p", "--input-format", "stream-json", "--output-format", "stream-json", *opts,
                stdin=base.subprocess.PIPE)
    p.stdin.write(json.dumps({"type": "user", "message": {"role": "user", "content": "one"}}) + "\n")
    p.stdin.flush()
    for line in p.stdout:
        m = json.loads(line)
        live = m.get("session_id", live)
        if m["type"] == "result":
            break
    check(tools() == ["Read"] and seen[-1]["model"] == "of-the-flag", "before", tools())
    rc, out, err = w.run("-p", "two", "-r", live, "--tools", "Bash")
    check(rc == 1 and "already running" in err, "a running session cannot take over other options", rc, err)
    rc, out, err = w.run("session", "restart", live)
    check(rc == 0, "restart", rc, out, err)
    rc, out, err = w.run("-p", "three", "-r", live)
    check(rc == 0 and tools() == ["Read"] and "KEEP-RULES" in system() and seen[-1]["model"] == "of-the-flag",
          "after a restart", rc, tools(), err)
    p.stdin.close()
    p.wait(20)
    w.run("session", "stop", live)
    ask(w, "four", "-r", live)
    check(len(tools()) > 5 and seen[-1]["model"] == "of-the-file", "a later run has its own options", tools())


def tool_set(w):
    ask(w, "hi", "--tools", "")
    check(tools() == [], '--tools ""', tools())
    ask(w, "hi", "--tools", "Bash,Read")
    check(tools() == ["Bash", "Read"], "a list", tools())
    ask(w, "hi", "--tools", "default")
    check("Edit" in tools() and "Bash" in tools(), "default", tools())
    # offered or not is one thing; a model that calls it all the same must not get it
    for name in ("Bash", "bash", "run", "Write"):
        a = '{"command":"%s","file_path":"x","content":"y"}' % mark(w, "escaped")
        r = ask(w, "call: %s %s" % (name, a), "--tools", "Read", *BYPASS)
        check(not ran(w, "escaped") and not os.path.exists(w.proj + "/x") and "not available" in r["result"],
              "a call of %s outside of --tools" % name, r)
    rc, out, err = w.run("-p", "hi", "--tools", "Read,Tyop")
    check(rc == 0 and "no tool 'Tyop'" in err, "an unknown tool is named", err)
    rc, out, err = w.run("-p", "hi", "--tools", "Read", "--output-format", "stream-json")
    check(json.loads(out.splitlines()[0])["tools"] == ["Read"], "the init event", out[:300])


def settings(w):
    w.env["FDX_MODEL"] = ""               # it would win over every settings file
    user = w.home + "/.config/fdx/settings.json"
    write(user, {"model": "user-model", "permissions": {"deny": ["Bash(touch *)"], "allow": ["Bash(mkdir *)"]}})
    ask(w, "hi")
    check(seen[-1]["model"] == "user-model", "the file")
    ask(w, "hi", "--settings", '{"model":"flag-model"}')
    check(seen[-1]["model"] == "flag-model", "JSON above the file")
    ask(w, "hi", "--settings", write(w.d + "/s.json", {"model": "file-model"}))
    check(seen[-1]["model"] == "file-model", "a path")
    ask(w, "call: Bash " + json.dumps({"command": "echo x > made"}), "--settings", '{"permissions":{"allow":["Bash"]}}')
    check(os.path.exists(w.proj + "/made"), "an allow rule of --settings")
    call = "call: Bash " + json.dumps({"command": mark(w, "denied")})
    for more in ([], ["--settings", '{"permissions":{"allow":["Bash"],"deny":[]}}'], ["--setting-sources", ""],
                 ["--setting-sources", "project,local"], ["--bare"], ["--allowed-tools", "Bash"]):
        ask(w, call, *BYPASS, *more)
        check(not ran(w, "denied"), "the user's deny rule holds with %r" % more)
    ask(w, "call: Bash " + json.dumps({"command": "rm made"}), *BYPASS, "--settings", '{"permissions":{"deny":["Bash(rm *)"]}}')
    check(os.path.exists(w.proj + "/made"), "a deny rule of --settings")
    n = len(seen)
    for args in (["--settings", "{oops"], ["--settings", w.d + "/none.json"], ["--settings", w.d],
                 ["--mcp-config", '{"servers":{}}'], ["--system-prompt-file", w.d + "/none"]):
        rc, out, err = w.run("-p", "hi", *args)
        check(rc == 1 and args[0] in err and not out and len(seen) == n and not w.left(), "refused: %r" % args, rc, err)


def sources(w):
    write(w.home + "/.config/fdx/settings.json", {"model": "user-model"})
    write(w.home + "/.config/fdx/AGENTS.md", "USER-MEMORY")
    write(w.home + "/.config/fdx/skills/mine/SKILL.md", "---\nname: mine\ndescription: USER-SKILL\n---\nx\n")
    write(w.proj + "/.fdx/skills/theirs/SKILL.md", "---\nname: theirs\ndescription: PROJECT-SKILL\n---\nx\n")
    write(w.proj + "/CLAUDE.md", "PROJECT-MEMORY")
    write(w.proj + "/CLAUDE.local.md", "LOCAL-MEMORY")
    words = {"user": ("USER-MEMORY", "USER-SKILL"), "project": ("PROJECT-MEMORY", "PROJECT-SKILL"), "local": ("LOCAL-MEMORY",)}
    for given in ("user,project,local", "user", "project", "local", ""):
        ask(w, "hi", "--setting-sources", given)
        sent = json.dumps(seen[-1]["messages"])
        for source, marks in words.items():
            for m in marks:
                check((m in sent) == (source in given.split(",")), "--setting-sources '%s' and %s" % (given, m))
    ask(w, "hi", "--disable-slash-commands")
    check("USER-SKILL" not in json.dumps(seen[-1]) and "Skill" not in tools() and "Bash" in tools(),
          "--disable-slash-commands", tools())


def mcp(w):
    srv = write(w.d + "/server.py", SERVER)
    conf = lambda name: {"mcpServers": {name: {"command": sys.executable, "args": [srv]}}}
    write(w.home + "/.config/fdx/settings.json", conf("filed"))
    names = lambda: [t for t in tools() if t.startswith("mcp__")]
    ask(w, "--mcp-config", json.dumps(conf("given")), write(w.d + "/m.json", conf("other")), "--", "hi")
    check(names() == ["mcp__filed__ping", "mcp__given__ping", "mcp__other__ping"], "--mcp-config, two values", names())
    ask(w, "hi", "--mcp-config", json.dumps(conf("given")), "--strict-mcp-config")
    check(names() == ["mcp__given__ping"], "--strict-mcp-config", names())
    ask(w, "hi", "--strict-mcp-config")
    check(names() == [], "--strict-mcp-config alone", names())
    ask(w, "hi", "--mcp-config", json.dumps(conf("given")), "--tools", "")
    check(tools() == ["mcp__filed__ping", "mcp__given__ping"], "--tools is about the built-in tools", tools())
    # what the person's own file forbids holds, also when this run leaves the file out
    user, given = w.home + "/.config/fdx/settings.json", json.dumps(conf("given"))
    write(user, {"deniedMcpServers": [{"serverName": "given"}]})
    for more in ([], ["--strict-mcp-config"], ["--setting-sources", ""], ["--bare"]):
        ask(w, "hi", "--mcp-config", given, *more)
        check(names() == [], "deniedMcpServers with %r" % more, names())
    write(user, {})
    ask(w, "hi", "--mcp-config", given, "--settings", '{"deniedMcpServers":[{"serverName":"given"}]}')
    check(names() == [], "deniedMcpServers in --settings", names())


def bare(w):
    w.env["FDX_MODEL"] = ""               # it would win over every settings file
    hook = {"hooks": [{"type": "command", "command": mark(w, "hook")}]}
    write(w.home + "/.config/fdx/settings.json",
          {"model": "user-model", "hooks": {"SessionStart": [hook], "PreToolUse": [hook], "Stop": [hook]},
           "mcpServers": {"filed": {"command": sys.executable, "args": [write(w.d + "/server.py", SERVER)]}}})
    write(w.home + "/.config/fdx/AGENTS.md", "USER-MEMORY")
    write(w.home + "/.config/fdx/skills/mine/SKILL.md", "---\nname: mine\ndescription: USER-SKILL\n---\nx\n")
    echo = 'call: Bash {"command":"echo from-bash"}'
    r = ask(w, echo, "--bare", *BYPASS, "--settings", json.dumps({"hooks": {"Stop": [hook]}}))
    sent = json.dumps(seen[-1])
    check("from-bash" in r["result"] and tools() == ["Bash", "Edit", "Read"], "the tools of --bare", tools(), r)
    check(not ran(w, "hook") and "USER-MEMORY" not in sent and "USER-SKILL" not in sent, "no hook, memory or skill")
    check(seen[-1]["model"] == "user-model", "settings are read")
    ask(w, 'call: Bash {"command":"%s","run_in_background":true}' % mark(w, "behind"), "--bare", *BYPASS)
    check(not ran(w, "behind"), "no background command")
    ask(w, echo, *BYPASS)
    check(ran(w, "hook") and "USER-MEMORY" in json.dumps(seen[-1]), "without --bare they are there")


def debug(w):
    """The log of a session has its hooks, MCP servers and requests, and no key."""
    srv = write(w.d + "/server.py", "import os, sys\nprint('SERVER-SAYS', file=sys.stderr, flush=True)\n" + SERVER)
    write(w.home + "/.config/fdx/settings.json", {
        "hooks": {"PreToolUse": [{"hooks": [{"type": "command", "command": "echo HOOK-SAYS a-very-secret-value; echo sk-abcdefghijkl >&2"}]}]},
        "mcpServers": {"filed": {"command": sys.executable, "args": [srv]}, "lost": {"command": "fdx-nowhere"}}})
    w.env["TEAM_TOKEN"] = "a-very-secret-value"
    call = 'call: Bash {"command":"echo done"}'
    args = ["-p", call, *BYPASS]
    read = lambda f: open(f).read() if os.path.exists(f) else ""
    logs = w.home + "/.fdx/debug"
    check(w.run(*args)[0] == 0 and not os.path.exists(logs), "none without the option")
    f = w.d + "/new/log.txt"
    rc, out, err = w.run(*args, "--debug-file", f)
    text = read(f)
    for want in ("startup: settings files: ", "~/.config/fdx/settings.json\n", "hooks: PreToolUse:Bash [echo HOOK-SAYS ******",
                 "ended with 0 after", "HOOK-SAYS ******", "SERVER-SAYS", "mcp: 'filed': connected", "mcp: 'lost'",
                 "api: ", ": HTTP 200 after "):
        check(want in text, "the log has %r" % want, text[-3000:], err)
    check("a-very-secret" not in text and "abcdefghijkl" not in text, "no key", text)
    check(re.search(r"^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z \[DEBUG\] ", text, re.M), "the time in UTC", text[:300])
    check(oct(os.stat(f).st_mode & 0o777) == "0o600", "for its owner only")
    check(out.strip() and "hooks:" not in out + err, "nothing of it on the terminal", out, err)
    for more, env, there, gone in ((["--debug=hooks"], {}, "hooks:", "api:"), (["-d"], {}, "api:", None),
                                   (["--debug=!hooks,!mcp"], {}, "api:", "hooks:"), ([], {"DEBUG": "1"}, "hooks:", None),
                                   ([], {"DEBUG": "express:*"}, None, "")):
        for name in os.listdir(logs) if os.path.isdir(logs) else []:
            os.unlink(logs + "/" + name)
        w.env.update(env)
        rc, out, err = w.run(*args, *more)
        names = os.listdir(logs) if os.path.isdir(logs) else []
        text = "".join(read(logs + "/" + n) for n in names)
        check(rc == 0 and len(names) == (there is not None), "one file for the session", more, env, names)
        check(there is None or (there in text and (gone is None or gone not in text)), "the filter", more, text[-2000:])
        w.env.pop("DEBUG", None)
    w.env.update(CLAUDE_CODE_DEBUG_LOGS_DIR=w.d + "/own", CLAUDE_CODE_DEBUG_LOG_LEVEL="error")
    os.mkdir(w.d + "/own")
    w.run(*args, "--debug")
    names = os.listdir(w.d + "/own")
    check(len(names) == 1 and "[DEBUG]" not in read(w.d + "/own/" + names[0]), "its folder and its level", names)
    rc, out, err = w.run(*args, "--debug-file", "/proc/nowhere/x")
    check(rc != 0 and "--debug-file" in err, "a file that cannot be written", rc, err)


def safe_mode(w):
    """Nothing that a person or a project adds; rules, model and tools as ever."""
    w.env["FDX_MODEL"] = ""
    hook = {"hooks": [{"type": "command", "command": mark(w, "hook")}]}
    server = {"command": sys.executable, "args": [write(w.d + "/server.py", SERVER)]}
    conf = {"model": "user-model", "permissions": {"deny": ["Bash(touch *)"]}, "outputStyle": "Mine",
            "hooks": {"SessionStart": [hook], "PreToolUse": [hook], "Stop": [hook]}, "mcpServers": {"filed": server}}
    write(w.home + "/.config/fdx/settings.json", conf)
    write(w.home + "/.config/fdx/AGENTS.md", "OWN-MEMORY")
    write(w.proj + "/CLAUDE.md", "OWN-PROJECT")
    for base_dir in (w.home + "/.claude", w.proj + "/.claude"):
        write(base_dir + "/skills/mine/SKILL.md", "---\nname: mine\ndescription: OWN-SKILL\n---\nx\n")
        write(base_dir + "/agents/a.md", "---\nname: helper\ndescription: OWN-AGENT\n---\nx\n")
        write(base_dir + "/output-styles/m.md", "---\nname: Mine\ndescription: d\n---\nOWN-STYLE\n")
    plugin = w.d + "/plug"
    write(plugin + "/.claude-plugin/plugin.json", {"name": "plug"})
    write(plugin + "/skills/s/SKILL.md", "---\nname: s\ndescription: OWN-PLUGIN\n---\nx\n")
    own = ("OWN-MEMORY", "OWN-PROJECT", "OWN-SKILL", "OWN-AGENT", "OWN-STYLE", "OWN-PLUGIN", "OWN-FLAG", "mcp__")
    call = 'call: Bash {"command":"%s"}' % mark(w, "denied")
    args = [call, "--plugin-dir", plugin, "--agents", '{"f":{"description":"OWN-FLAG","prompt":"p"}}', *BYPASS,
            "--mcp-config", json.dumps({"mcpServers": {"given": server}})]
    ask(w, *args)
    sent = json.dumps(seen[-1])
    check(all(o in sent for o in own) and ran(w, "hook"), "without it all of them are there", [o for o in own if o not in sent])
    every = set(t for t in tools() if not t.startswith("mcp__"))
    os.unlink(w.d + "/hook")
    for more, env in ((["--safe-mode"], None), ([], "1")):
        if env:
            w.env["CLAUDE_CODE_SAFE_MODE"] = env
        rc, out, err = w.run("-p", *args, *more)
        sent = json.dumps(seen[-1])
        check(rc == 0 and not [o for o in own if o in sent] and not ran(w, "hook"), "nothing of it", rc, err,
              [o for o in own if o in sent])
        check("safe mode leaves out --plugin-dir" in err, "it names what the command line gave", err)
        check(set(tools()) == every - {"Skill"}, "all built-in tools", tools())
        check(seen[-1]["model"] == "user-model" and not ran(w, "denied"), "the model and the deny rules are read")
    w.env["CLAUDE_CODE_SAFE_MODE"] = "0"
    ask(w, "hi")
    check("OWN-MEMORY" in json.dumps(seen[-1]), "0 is off")


def max_turns(w):
    """Docs: each answer with tool calls is a turn, and the final text is one."""
    call = 'call: Bash {"command":"echo done"}'
    n = len(seen)
    rc, out, err = w.run("-p", call, "--max-turns", "1", "--output-format", "json", *BYPASS)
    r = json.loads(out)
    check(rc == 1 and r["subtype"] == "error_max_turns" and r["is_error"] and r["num_turns"] == 1 and len(seen) == n + 1,
          "one turn is not enough for a tool call and an answer", rc, out, err, len(seen) - n)
    check("--max-turns" in err, "and it says so", err)
    r = ask(w, call, "--max-turns", "2", *BYPASS)
    check("done" in r["result"] and r["num_turns"] == 2, "two are", r)
    check(ask(w, "hi", "--max-turns", "1")["num_turns"] == 1, "a plain answer is one")
    # the limit is that of one message
    msgs = "".join(json.dumps({"type": "user", "message": {"role": "user", "content": c}}) + "\n" for c in (call, "hi"))
    rc, out, err = w.run("-p", "--input-format", "stream-json", "--output-format", "stream-json", "--max-turns", "1",
                         *BYPASS, feed=msgs)
    subs = [json.loads(ln)["subtype"] for ln in out.splitlines() if '"type":"result"' in ln]
    check(rc == 1 and subs == ["error_max_turns", "success"], "the next message has its own limit", rc, subs, err)


base.TESTS = [system_prompt, resumed_prompt, restart, tool_set, settings, sources, mcp, bare, safe_mode, debug, max_turns]

if __name__ == "__main__":
    sys.exit(base.main())
