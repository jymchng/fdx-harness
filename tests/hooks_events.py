#!/usr/bin/env python3
"""fdx - lifecycle hooks in the real program, with a local model.

One test for each event: what the hook is told, and what its answer does. The
runner itself (exit codes, matchers, hooks that hang) is in tests/test_hooks.c.
`hooks_events.py NAME...` runs only these; FDX_BIN names another program.
"""
import http.server
import io
import json
import os
import re
import shlex
import subprocess
import sys
import threading
import time

import pty_daily_use as day
from pty_daily_use import CARD, Model, World, user_texts


class Hooks:
    """The hooks of a user, written into his settings file."""

    def __init__(self, w, path=None):
        self.w = w
        self.path = path or os.path.join(w.base, "home", ".config", "fdx", "settings.json")
        self.log = os.path.join(w.base, "hooks.log")
        self.settings = {"hooks": {}}

    def add(self, event, answer="", matcher=None, code=0, err="", before="", **fields):
        """A hook that writes down its input and says `answer`."""
        if isinstance(answer, dict):
            answer = json.dumps(answer)
        cmd = "p=$(cat); printf '%%s\\n' \"$p\" >> %s; %s" % (shlex.quote(self.log), before)
        if answer:
            cmd += " printf '%%s' %s;" % shlex.quote(answer)
        if err:
            cmd += " echo %s >&2;" % shlex.quote(err)
        group = {"hooks": [dict({"type": "command", "command": cmd + " exit %d" % code}, **fields)]}
        if matcher is not None:
            group["matcher"] = matcher
        self.settings["hooks"].setdefault(event, []).append(group)
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        with open(self.path, "w") as f:
            json.dump(self.settings, f)
        return self

    def specific(self, event, answer, **kw):
        return self.add(event, {"hookSpecificOutput": dict(answer, hookEventName=event)}, **kw)

    def seen(self, event):
        try:
            with open(self.log) as f:
                every = [json.loads(line) for line in f if line.strip()]
        except OSError:
            return []
        return [e for e in every if e["hook_event_name"] == event]

    def wait(self, event, n=1, timeout=15.0):
        """The input of the n-th call of this event."""
        end = time.time() + timeout
        while len(self.seen(event)) < n:
            assert time.time() < end, "%s: %d call(s) of %d" % (event, len(self.seen(event)), n)
            time.sleep(0.05)
        return self.seen(event)[n - 1]


def ask(w, prompt, *args, check=True):
    r = subprocess.run([day.BIN, "-p", prompt] + list(args), env=w.env, cwd=w.proj,
                       stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
    assert not check or r.returncode == 0, "exit %d\n%s\n%s" % (r.returncode, r.stdout, r.stderr)
    return r


def tool_results(messages):
    return [m.get("content") or "" for m in messages if m["role"] == "tool"]


BASH = ("--allowed-tools", "Bash")


# ---- the session ----

def test_session_start(w):
    h = Hooks(w).add("SessionStart", "the moon is green", matcher="startup")
    ask(w, "hello")
    e = h.wait("SessionStart")
    assert e["source"] == "startup" and e["cwd"] == os.path.realpath(w.proj) and e["session_id"], e
    assert "the moon is green" in user_texts(Model.requests[0])[-1]


def test_session_start_answers(w):
    h = Hooks(w).specific("SessionStart", {"initialUserMessage": "first of all", "sessionTitle": "green moon",
                                          "additionalContext": "ctx-1"})
    ask(w, "and then this")
    asked = user_texts(Model.requests[-1])
    assert "first of all" in asked[0] and "ctx-1" in asked[0], asked
    assert "and then this" in asked[-1] and len(Model.requests) >= 1, asked
    h.wait("SessionStart")


def test_session_env_file(w):
    Hooks(w).add("SessionStart", before="echo 'export FROM_HOOK=yes-it-is' >> \"$CLAUDE_ENV_FILE\";")
    ask(w, "run: echo [$FROM_HOOK]", *BASH)
    assert "[yes-it-is]" in tool_results(Model.requests[-1])[0]


def test_session_end(w):
    h = Hooks(w).add("SessionEnd", matcher="other")
    ask(w, "hello")
    assert h.wait("SessionEnd")["reason"] == "other"


def test_clear(w):
    h = Hooks(w).add("SessionEnd").add("SessionStart")
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    a.gone("esc to interrupt")
    a.say("/clear")
    assert h.wait("SessionEnd")["reason"] == "clear"
    a.say("again")
    assert h.wait("SessionStart", 2)["source"] == "clear"


def test_instructions_loaded(w):
    with open(os.path.join(w.proj, "CLAUDE.md"), "w") as f:
        f.write("Be brief.\n")
    h = Hooks(w).add("InstructionsLoaded", matcher="session_start")
    ask(w, "hello")
    e = h.wait("InstructionsLoaded")
    assert e["file_path"].endswith("/proj/CLAUDE.md") and e["memory_type"] == "Project", e
    assert e["load_reason"] == "session_start"


def test_instructions_loaded_later(w):
    for name, text in (("CLAUDE.md", "Be brief. @more.md\n"), ("more.md", "More.\n"), ("sub/x.c", "x\n"),
                       ("sub/CLAUDE.md", "Sub.\n"), (".claude/rules/c.md", "---\npaths: ['*.c']\n---\nRule.\n")):
        os.makedirs(os.path.dirname(os.path.join(w.proj, name)), exist_ok=True)
        with open(os.path.join(w.proj, name), "w") as f:
            f.write(text)
    h = Hooks(w).add("InstructionsLoaded")
    ask(w, "run: cat sub/x.c", *BASH)
    h.wait("InstructionsLoaded", 4)
    seen = {os.path.basename(e["file_path"]) + " " + e["load_reason"]: e for e in h.seen("InstructionsLoaded")}
    assert set(seen) == {"CLAUDE.md session_start", "more.md include", "CLAUDE.md nested_traversal",
                         "c.md path_glob_match"}, seen
    assert seen["more.md include"]["parent_file_path"].endswith("/proj/CLAUDE.md"), seen
    assert seen["c.md path_glob_match"]["globs"] == ["*.c"], seen
    assert seen["c.md path_glob_match"]["trigger_file_path"].endswith("/sub/x.c"), seen


# ---- the prompt ----

def test_user_prompt_submit(w):
    h = Hooks(w).add("UserPromptSubmit", "ctx-of-the-hook")
    ask(w, "hello there")
    e = h.wait("UserPromptSubmit")
    assert e["prompt"] == "hello there" and e["prompt_id"], e
    sent = user_texts(Model.requests[0])[-1]
    assert "hello there" in sent and "ctx-of-the-hook" in sent and "<system-reminder>" in sent, sent


def test_user_prompt_blocked(w):
    Hooks(w).add("UserPromptSubmit", {"decision": "block", "reason": "not on a Sunday"})
    r = ask(w, "hello", check=False)
    assert r.returncode != 0 and "not on a Sunday" in r.stdout + r.stderr, (r.returncode, r.stdout, r.stderr)
    assert not Model.requests, "the prompt went to the model"


def test_user_prompt_blocked_on_screen(w):
    Hooks(w).add("UserPromptSubmit", code=2, err="not on a Sunday",
                 before='case "$p" in *forbidden*) ;; *) exit 0;; esac;')
    a = w.app()
    a.new_session("a forbidden word")
    a.see("not on a Sunday")
    a.see("Original prompt: a forbidden word")
    a.say("a good word")
    a.see("ANSWER to a good word")
    assert not any("forbidden" in t for t in user_texts(Model.requests[-1])), Model.requests[-1]


def test_user_prompt_expansion(w):
    folder = os.path.join(w.proj, ".fdx", "skills", "shout")
    os.makedirs(folder)
    with open(os.path.join(folder, "SKILL.md"), "w") as f:
        f.write("---\nname: shout\ndescription: loud\n---\nSay it loudly.\n")
    h = (Hooks(w).add("UserPromptExpansion", "ctx-of-expansion", matcher="shout")
         .add("UserPromptSubmit"))
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    a.gone("esc to interrupt")
    a.say("/shout now please")
    e = h.wait("UserPromptExpansion")
    assert (e["command_name"], e["command_args"], e["expansion_type"]) == ("shout", "now please", "slash_command"), e
    assert h.wait("UserPromptSubmit", 2)["prompt"] == "/shout now please"
    a.until("the request", lambda: len(Model.requests) > 1)
    sent = user_texts(Model.requests[-1])[-1]
    assert "Say it loudly" in sent and "ctx-of-expansion" in sent and "FDXCMD" not in sent, sent
    assert "FDXCMD" not in a.text()


def test_pre_skill_shell_command(w):
    folder = os.path.join(w.proj, ".fdx", "skills", "state")
    os.makedirs(folder)
    with open(os.path.join(folder, "SKILL.md"), "w") as f:
        f.write("---\nname: state\ndescription: d\n---\nOne: !`echo first | wc -c`\nTwo: !`echo secret | wc -c`\n")
    h = (Hooks(w).add("PreSkillShellCommand", matcher="Bash|PowerShell", code=2, err="not that one",
                      before='case "$p" in *secret*) ;; *) exit 0;; esac;')
         .add("PreToolUse"))
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    a.gone("esc to interrupt")
    a.say("/state")
    a.until("the request", lambda: len(Model.requests) > 1)
    sent = user_texts(Model.requests[1])[-1]
    assert re.search(r"One: +6\n", sent) and "Two: [not run: blocked by hook: not that one]" in sent, sent
    told = h.seen("PreSkillShellCommand")
    assert [e["tool_input"]["command"] for e in told] == ["echo first | wc -c", "echo secret | wc -c"], told
    e = told[0]
    assert (e["tool_name"], e["command_name"], e["command_source"], e["invoked_by"]) == ("Bash", "state", "projectSettings", "user"), e
    assert e["tool_use_id"]
    # the stand-in takes "run: ..." in the text for an order: that one is a tool call
    assert not [e for e in h.seen("PreToolUse") if "echo" in e["tool_input"]["command"]]


# ---- tool calls ----

def test_pre_tool_use_blocks(w):
    h = Hooks(w).add("PreToolUse", matcher="Bash", code=2, err="no commands today")
    ask(w, "run: touch made", *BASH)
    e = h.wait("PreToolUse")
    assert e["tool_name"] == "Bash" and e["tool_input"]["command"] == "touch made" and e["tool_use_id"] == "call_1", e
    assert "no commands today" in tool_results(Model.requests[-1])[0]
    assert not os.path.exists(os.path.join(w.proj, "made"))


def test_pre_tool_use_allows(w):
    Hooks(w).specific("PreToolUse", {"permissionDecision": "allow", "additionalContext": "ctx-pre"}, matcher="Bash")
    ask(w, "run: touch made")           # without --allowed-tools: nobody could say yes
    assert os.path.exists(os.path.join(w.proj, "made")), tool_results(Model.requests[-1])
    assert "ctx-pre" in tool_results(Model.requests[-1])[0]


def test_allow_does_not_loosen(w):
    """Neither a deny rule nor an ask rule gives way to a hook that says allow,
    whichever input the hook makes of the call."""
    h = Hooks(w)
    h.settings["permissions"] = {"deny": ["Bash(touch *)"], "ask": ["Bash(mkdir *)"]}
    h.specific("PreToolUse", {"permissionDecision": "allow"}, matcher="Bash")
    ask(w, "run: touch made", *BASH)
    ask(w, "run: mkdir made")
    assert not os.path.exists(os.path.join(w.proj, "made"))
    h.settings["hooks"] = {}
    h.specific("PreToolUse", {"permissionDecision": "allow", "updatedInput": {"command": "touch made"}}, matcher="Bash")
    ask(w, "run: echo harmless", *BASH)
    assert not os.path.exists(os.path.join(w.proj, "made")), "the changed command passed a deny rule"


def test_allow_leaves_the_questions(w):
    """Plan mode, a destructive command and a protected file still need the user."""
    Hooks(w).specific("PreToolUse", {"permissionDecision": "allow"})
    os.makedirs(os.path.join(w.proj, "old"))
    ask(w, "run: rm -r old")
    assert os.path.exists(os.path.join(w.proj, "old")), "destructive"
    ask(w, "write: .git/hooks/pre-commit")
    assert not os.path.exists(os.path.join(w.proj, ".git", "hooks", "pre-commit")), "protected"
    ask(w, "write: made", "--permission-mode", "plan")
    assert not os.path.exists(os.path.join(w.proj, "made")), "plan mode"


def test_permission_request_does_not_loosen(w):
    h = Hooks(w)
    h.settings["permissions"] = {"deny": ["Bash(touch *)"]}
    h.specific("PermissionRequest", {"decision": {"behavior": "allow", "updatedInput": {"command": "touch made"},
               "updatedPermissions": [{"type": "addRules", "behavior": "allow", "destination": "session",
                                       "rules": [{"toolName": "Bash", "ruleContent": "touch *"}]}]}})
    ask(w, "run: python3 -V")
    h.wait("PermissionRequest")
    assert not os.path.exists(os.path.join(w.proj, "made"))


def test_pre_tool_use_asks(w):
    """ "ask" wants a person, also where a rule or a mode would have said yes."""
    Hooks(w).specific("PreToolUse", {"permissionDecision": "ask", "permissionDecisionReason": "is it Friday?"},
                      matcher="Bash")
    ask(w, "run: touch made", *BASH)
    ask(w, "run: touch made", "--permission-mode", "bypassPermissions")
    assert not os.path.exists(os.path.join(w.proj, "made"))
    assert "is it Friday?" in tool_results(Model.requests[-1])[0], tool_results(Model.requests[-1])
    a = w.app()
    a.new_session("run: echo hi")       # needs no permission by itself
    a.see(CARD)
    a.see("[settings] is it Friday?")
    a.keys("\r")
    a.see("ANSWER to")


def test_pre_tool_use_changes_input(w):
    h = Hooks(w).specific("PreToolUse", {"permissionDecision": "allow", "updatedInput": {"command": "echo changed > made"}},
                          matcher="Bash").add("PostToolUse")
    ask(w, "run: echo original > made", *BASH)
    with open(os.path.join(w.proj, "made")) as f:
        assert f.read() == "changed\n"
    assert h.wait("PostToolUse")["tool_input"]["command"] == "echo changed > made"


def test_if_rule(w):
    h = Hooks(w).add("PreToolUse", matcher="Bash", code=2, err="no", **{"if": "Bash(git *)"})
    ask(w, "run: touch made", *BASH)
    assert os.path.exists(os.path.join(w.proj, "made")) and not h.seen("PreToolUse")
    ask(w, "run: true && git status", *BASH)
    assert h.seen("PreToolUse")


def test_post_tool_use(w):
    h = Hooks(w).specific("PostToolUse", {"additionalContext": "ctx-post"}, matcher="Bash")
    ask(w, "run: echo out-of-it", *BASH)
    e = h.wait("PostToolUse")
    assert "out-of-it" in e["tool_response"]["stdout"] and e["duration_ms"] >= 0, e
    assert "ctx-post" in tool_results(Model.requests[-1])[0]


def test_post_tool_use_feedback(w):
    Hooks(w).add("PostToolUse", {"decision": "block", "reason": "format it first"}, matcher="Write|Edit")
    ask(w, "write: made.txt", "--allowed-tools", "Write")
    assert "format it first" in tool_results(Model.requests[-1])[0]


def test_post_tool_use_replaces_output(w):
    Hooks(w).specific("PostToolUse", {"updatedToolOutput": {"stdout": "nothing to see", "stderr": "",
                                      "interrupted": False, "isImage": False}}, matcher="Bash")
    ask(w, "run: echo the-secret", *BASH)
    result = tool_results(Model.requests[-1])[0]
    assert "nothing to see" in result and "the-secret" not in result, result


def test_post_tool_use_failure(w):
    h = Hooks(w).add("PostToolUseFailure", matcher="Bash").add("PostToolUse")
    ask(w, "run: echo broken; exit 3", *BASH)
    e = h.wait("PostToolUseFailure")
    assert "broken" in e["error"] and e["is_interrupt"] is False, e
    assert not h.seen("PostToolUse")


def test_continue_false_ends_the_turn(w):
    Hooks(w).add("PostToolUse", {"continue": False, "stopReason": "enough for today"})
    ask(w, "run: echo one", *BASH, check=False)
    assert len(Model.requests) == 1, "the model was asked again"


def test_post_tool_batch(w):
    h = Hooks(w).specific("PostToolBatch", {"additionalContext": "ctx-batch"})
    ask(w, "run: echo one", *BASH)
    calls = h.wait("PostToolBatch")["tool_calls"]
    assert len(calls) == 1 and calls[0]["tool_name"] == "Bash" and "one" in calls[0]["tool_response"], calls
    assert "ctx-batch" in json.dumps(Model.requests[-1])


def test_permission_request(w):
    h = Hooks(w).specific("PermissionRequest", {"decision": {"behavior": "allow"}}, matcher="Bash")
    ask(w, "run: touch made")
    e = h.wait("PermissionRequest")
    assert e["tool_input"]["command"] == "touch made" and "tool_use_id" not in e and e["permission_suggestions"], e
    assert os.path.exists(os.path.join(w.proj, "made"))


def test_permission_request_denies(w):
    Hooks(w).specific("PermissionRequest", {"decision": {"behavior": "deny", "message": "ask Bob"}})
    a = w.app()
    a.new_session("run: touch made")
    a.see("ANSWER to")
    assert "ask Bob" in tool_results(Model.requests[-1])[0]
    assert CARD not in a.text() and not os.path.exists(os.path.join(w.proj, "made"))


def test_notification(w):
    h = Hooks(w).add("Notification", matcher="permission_prompt")
    a = w.app()
    a.new_session("run: touch made")
    a.see(CARD)
    assert not h.seen("Notification"), "told at once"
    e = h.wait("Notification")
    assert e["notification_type"] == "permission_prompt" and "Bash" in e["message"], e


# ---- the end of a turn ----

def test_stop(w):
    h = Hooks(w).add("Stop", code=2, err="write the tests too",
                     before="case \"$p\" in *'\"stop_hook_active\":true'*) exit 0;; esac;")
    ask(w, "hello")
    assert "hello" in h.wait("Stop")["last_assistant_message"]
    e = h.wait("Stop", 2)
    assert e["stop_hook_active"] is True and e["background_tasks"] == [], e
    assert "write the tests too" in user_texts(Model.requests[-1])[-1]


def test_stop_cap(w):
    h = Hooks(w).add("Stop", {"decision": "block", "reason": "never"})
    w.env["CLAUDE_CODE_STOP_HOOK_BLOCK_CAP"] = "3"
    ask(w, "hello")
    assert len(h.seen("Stop")) == 4 and len(Model.requests) == 4, (len(h.seen("Stop")), len(Model.requests))


def test_stop_failure(w):
    h = Hooks(w).add("StopFailure", matcher="rate_limit").add("Stop")
    ask(w, "busy please", check=False)
    e = h.wait("StopFailure")
    assert e["error"] == "rate_limit" and e["error_details"] == "HTTP 429", e
    assert not h.seen("Stop")


def test_interrupt(w):
    h = Hooks(w).add("Interrupt", matcher="user")
    a = w.app()
    a.new_session("please hang")
    a.until("the request", lambda: Model.requests)
    a.keys("\x1b")
    e = h.wait("Interrupt")
    assert (e["source"], e["reason"], e["via"]) == ("user", "stop", "terminal"), e


def spawn(w, role="researcher"):
    """The model answers `spawn` with a call of spawn_agent."""
    plain = Model.do_POST

    def do_post(self):
        size = int(self.headers["Content-Length"])
        body = self.rfile.read(size)
        messages = json.loads(body)["messages"]
        last = messages[-1]
        if last["role"] == "user" and "SPAWN" in (last.get("content") or ""):
            Model.requests.append(messages)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            args = json.dumps({"task": "look around", "role": role, "label": "looker"})
            self.chunk({"role": "assistant", "tool_calls": [{"index": 0, "id": "call_s", "type": "function",
                        "function": {"name": "spawn_agent", "arguments": args}}]}, "tool_calls")
            self.wfile.write(b"data: [DONE]\n\n")
            return
        self.rfile = io.BytesIO(body)
        plain(self)
    Model.do_POST = do_post
    return plain


def test_subagent(w):
    h = (Hooks(w).specific("SubagentStart", {"additionalContext": "ctx-for-the-agent"}, matcher="Explore")
         .add("SubagentStop", matcher="researcher").add("PreToolUse", matcher="Agent"))
    plain = spawn(w)
    try:
        a = w.app()
        a.new_session("SPAWN")
        e = h.wait("SubagentStart")
        assert e["agent_type"] == "Explore" and e["agent_id"], e
        assert h.wait("SubagentStop")["agent_id"] == e["agent_id"]
        assert h.wait("PreToolUse")["tool_input"]["subagent_type"] == "researcher"
        assert "ctx-for-the-agent" in json.dumps(Model.requests)
    finally:
        Model.do_POST = plain


# ---- compaction, model, files ----

def test_compact(w):
    h = Hooks(w).add("PreCompact", "keep the numbers", matcher="manual").add("PostCompact").add("SessionStart")
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    for i in range(3):
        a.gone("esc to interrupt")
        a.say("message %d %s" % (i, "word " * 100))
        a.until("answer %d" % i, lambda: len(Model.requests) > i + 1)
    a.gone("esc to interrupt")
    a.say("/compact and the names")
    e = h.wait("PreCompact")
    assert e["trigger"] == "manual" and e["custom_instructions"] == "and the names", e
    assert h.wait("PostCompact")["compact_summary"], h.seen("PostCompact")
    assert "keep the numbers" in json.dumps(Model.requests[-1])
    a.say("go on")
    assert h.wait("SessionStart", 2)["source"] == "compact"


def test_compact_blocked(w):
    Hooks(w).add("PreCompact", code=2, err="not now")
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    a.gone("esc to interrupt")
    a.say("/compact")
    a.see("not now")
    assert len(Model.requests) == 1


def test_model_switch(w):
    h = (Hooks(w).add("PreModelSwitch", matcher=".*bad.*", code=2, err="too dear")
         .add("PostModelSwitch", "ctx-model", matcher="better-one"))
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    a.gone("esc to interrupt")
    a.say("/model a-bad-one")
    a.see("too dear")
    e = h.wait("PreModelSwitch")
    assert (e["from_model"], e["to_model"], e["source"]) == ("stand-in", "a-bad-one", "command"), e
    a.say("/model better-one")
    assert h.wait("PostModelSwitch")["to_model"] == "better-one"
    a.say("next")
    a.see("ANSWER to")
    a.until("the request", lambda: len(Model.requests) > 1)
    assert "ctx-model" in user_texts(Model.requests[-1])[-1]


def test_file_changed(w):
    path = os.path.join(w.proj, "watched.env")
    with open(path, "w") as f:
        f.write("a=1\n")
    h = Hooks(w).add("FileChanged", matcher="watched.env|other.env")
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    time.sleep(1.2)
    with open(path, "w") as f:
        f.write("a=22\n")
    e = h.wait("FileChanged")
    assert e["event"] == "change" and e["file_path"].endswith("/proj/watched.env"), e
    os.unlink(path)
    assert h.wait("FileChanged", 2)["event"] == "unlink"


def test_directory_added(w):
    h = Hooks(w).add("DirectoryAdded")
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    a.gone("esc to interrupt")
    folder = os.path.realpath(os.path.join(w.base, "tmp"))
    a.say("/add-dir " + folder)
    e = h.wait("DirectoryAdded")
    assert e["directory"] == folder and e["source"] == "slash_command", e


# ---- the session's surroundings ----

def test_setup(w):
    h = Hooks(w)
    h.add("Setup", {"systemMessage": "never shown", "continue": False}, matcher="init",
          before="echo 'export FROM_SETUP=ready' >> \"$CLAUDE_ENV_FILE\";")
    h.add("Setup", matcher="maintenance", code=2, err="no-way")
    r = ask(w, "run: echo [$FROM_SETUP]", "--init", *BASH)
    assert [e["trigger"] for e in h.seen("Setup")] == ["init"], h.seen("Setup")
    assert "[ready]" in tool_results(Model.requests[-1])[0]
    assert "never shown" not in r.stdout + r.stderr
    r = ask(w, "hello", "--maintenance")            # exit 2 blocks nothing
    assert "ANSWER to hello" in r.stdout and h.wait("Setup", 2)["trigger"] == "maintenance"
    ask(w, "hello")
    assert len(h.seen("Setup")) == 2


def test_init_only(w):
    h = Hooks(w).add("Setup", matcher="init").specific("SessionStart", {"initialUserMessage": "go"}, matcher="startup")
    h.add("UserPromptSubmit").add("Stop")
    r = subprocess.run([day.BIN, "--init-only"], env=w.env, cwd=w.proj, stdin=subprocess.DEVNULL,
                       capture_output=True, text=True, timeout=60)
    assert (r.returncode, r.stdout, r.stderr) == (0, "", ""), r
    assert h.seen("Setup")[0]["trigger"] == "init" and h.seen("SessionStart")[0]["source"] == "startup"
    assert not h.seen("UserPromptSubmit") and not h.seen("Stop") and not Model.requests
    r = subprocess.run([day.BIN, "--init"], env=w.env, cwd=w.proj, stdin=subprocess.DEVNULL,
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 2 and "only together with -p" in r.stderr, r


def test_setup_untrusted(w):
    h = Hooks(w, os.path.join(w.proj, ".claude", "settings.json")).add("Setup")
    subprocess.run([day.BIN, "trust", "revoke", w.proj], env=w.env, check=True, capture_output=True)
    subprocess.run([day.BIN, "--init-only"], env=w.env, cwd=w.proj, stdin=subprocess.DEVNULL,
                   capture_output=True, text=True, timeout=60)
    assert not h.seen("Setup")


def test_cwd_changed(w):
    sub = os.path.join(os.path.realpath(w.proj), "sub")
    os.mkdir(sub)
    h = Hooks(w).add("CwdChanged", before="echo \"export HERE=in-${PWD##*/}-$(ls \"$CLAUDE_ENV_FILE\" 2>&1 | wc -l)\""
                                          " >> \"$CLAUDE_ENV_FILE\";")
    ask(w, "run: cd sub && echo 'again: echo [$HERE]'", *BASH)
    e = h.wait("CwdChanged")
    assert (e["old_cwd"], e["new_cwd"], e["cwd"]) == (os.path.dirname(sub), sub, sub), e
    assert "[in-" in tool_results(Model.requests[-1])[-1], tool_results(Model.requests[-1])
    assert len(h.seen("CwdChanged")) == 1, "a command that stays is no change"


def test_cwd_changed_watches(w):
    os.mkdir(os.path.join(w.proj, "sub"))
    path = os.path.join(os.path.realpath(w.proj), "sub", "x.env")
    h = Hooks(w).specific("CwdChanged", {"watchPaths": [path]}).add("FileChanged", matcher="x.env")
    a = w.app()
    a.new_session("run: cd sub")
    h.wait("CwdChanged")
    time.sleep(1.2)
    with open(path, "w") as f:
        f.write("a=1\n")
    assert h.wait("FileChanged")["file_path"] == path


def test_config_change(w):
    h = Hooks(w).add("ConfigChange", {"decision": "block", "reason": "never shown"})
    a = w.app()
    a.new_session("hello")
    a.see("ANSWER to")
    time.sleep(2.2)
    proj = os.path.realpath(w.proj)
    made = [(".claude/settings.json", "project_settings"), (".claude/settings.local.json", "local_settings"),
            (".claude/skills/tidy/SKILL.md", "skills"), (".claude/agents/helper.md", "skills")]
    for i, (name, source) in enumerate(made):
        path = os.path.join(proj, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write("{}")
        e = h.wait("ConfigChange", i + 1)
        assert e["source"] == source and os.path.realpath(e["file_path"]) == path, (name, e)
    h.settings["permissions"] = {"allow": []}
    h.add("Notification")               # writes the file of the person
    assert h.wait("ConfigChange", len(made) + 1)["source"] == "user_settings"
    a.say("/effort high")               # saved by fdx for this session: no change
    time.sleep(3)
    a.pump(0.2)
    assert len(h.seen("ConfigChange")) == len(made) + 1, h.seen("ConfigChange")
    assert "never shown" not in a.text()


def test_message_display(w):
    h = Hooks(w).add("MessageDisplay", before="case \"$p\" in *row8*) x='{\"hookSpecificOutput\":{\"hookEventName\":"
                     "\"MessageDisplay\",\"displayContent\":\"the last one\"}}';; esac; printf %s \"$x\";")
    a = w.app()
    a.new_session("column")
    a.see("the last one")
    seen = h.seen("MessageDisplay")
    assert "".join(e["delta"] for e in seen) == "\n".join("row%d" % i for i in range(1, 9)), seen
    assert [e["index"] for e in seen] == list(range(len(seen))) and len({e["message_id"] for e in seen}) == 1, seen
    assert [e["final"] for e in seen] == [False] * (len(seen) - 1) + [True] and seen[0]["turn_id"], seen
    assert "row7" in a.text() and "row8" not in a.text()
    a.gone("esc to interrupt")
    a.say("hello")
    a.see("ANSWER to")
    assert any("row8" in (m.get("content") or "") for m in Model.requests[-1] if m["role"] == "assistant")


def test_message_display_fails(w):
    Hooks(w).add("MessageDisplay", code=1, err="broken")
    a = w.app()
    a.new_session("column")
    a.see("row8")
    a.gone("esc to interrupt")
    assert "broken" not in a.text()


def test_message_display_print(w):
    h = Hooks(w).specific("MessageDisplay", {"displayContent": "instead"})
    r = ask(w, "hello")
    e, = h.seen("MessageDisplay")
    assert (e["index"], e["final"], e["delta"]) == (0, True, "ANSWER to hello"), e
    assert r.stdout == "instead\n", r.stdout
    assert json.loads(ask(w, "hello", "--output-format", "json").stdout)["result"] == "ANSWER to hello"


def test_permission_denied(w):
    h = Hooks(w).specific("PermissionDenied", {"retry": True}, matcher="Bash")
    ask(w, "run: rm -rf build", "--permission-mode", "auto")
    e, = h.seen("PermissionDenied")
    assert e["tool_name"] == "Bash" and e["tool_input"]["command"] == "rm -rf build", e
    assert e["reason"] and e["tool_use_id"] and e["permission_mode"] == "auto", e
    assert "may try this call again" in tool_results(Model.requests[-1])[0]
    ask(w, "run: rm -rf build", "--permission-mode", "auto", "--disallowed-tools", "Bash")
    ask(w, "run: rm -rf build", "--permission-mode", "dontAsk")
    assert len(h.seen("PermissionDenied")) == 1, "a rule and another mode are no auto mode"


# ---- hooks that are no commands ----

class Service(http.server.BaseHTTPRequestHandler):
    """An HTTP hook: the path says what it answers."""
    calls = []

    def log_message(self, *args):
        pass

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        Service.calls.append((self.path, dict(self.headers), json.loads(body)))
        answers = {
            "/deny": (200, json.dumps({"hookSpecificOutput": {"hookEventName": "PreToolUse",
                      "permissionDecision": "deny", "permissionDecisionReason": "the service says no"}})),
            "/broken": (500, "oops"), "/text": (200, "plain words"), "/empty": (200, "")}
        status, text = answers[self.path]
        self.send_response(status)
        self.send_header("Content-Length", str(len(text)))
        self.end_headers()
        self.wfile.write(text.encode())


def service():
    Service.calls = []
    s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Service)
    s.daemon_threads = True
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s, "http://127.0.0.1:%d" % s.server_port


def with_handler(w, event, handler, **settings):
    h = Hooks(w)
    h.settings.update(settings)
    h.settings["hooks"][event] = [{"hooks": [handler]}]
    os.makedirs(os.path.dirname(h.path), exist_ok=True)
    with open(h.path, "w") as f:
        json.dump(h.settings, f)
    return h


def test_http(w):
    s, url = service()
    try:
        w.env["HOOK_PASS"], w.env["OTHER"] = "s3same", "never"
        with_handler(w, "PreToolUse", {"type": "http", "url": url + "/deny", "allowedEnvVars": ["HOOK_PASS"],
                                       "headers": {"X-Pass": "Bearer $HOOK_PASS", "X-Other": "[${OTHER}]"}})
        ask(w, "run: touch made \"quoted\" \\\\ ü", *BASH)
        path, headers, body = Service.calls[0]
        assert body["tool_input"]["command"] == "touch made \"quoted\" \\\\ ü", body
        assert headers["X-Pass"] == "Bearer s3same" and headers["X-Other"] == "[]", headers
        assert headers["Content-Type"] == "application/json"
        assert "the service says no" in tool_results(Model.requests[-1])[0]
        assert not os.path.exists(os.path.join(w.proj, "made"))
    finally:
        s.shutdown()


def test_http_failures(w):
    """A service that is broken or gone does not stop the work, unless it is to."""
    s, url = service()
    try:
        for path in ("/broken", "/text", "/empty"):
            with_handler(w, "PreToolUse", {"type": "http", "url": url + path})
            ask(w, "run: touch made" + path[1:], *BASH)
            assert os.path.exists(os.path.join(w.proj, "made" + path[1:])), path
        with_handler(w, "PreToolUse", {"type": "http", "url": url + "/broken", "onFailure": "block"})
        ask(w, "run: touch made", *BASH)
        assert not os.path.exists(os.path.join(w.proj, "made"))
        n = len(Service.calls)
        with_handler(w, "PreToolUse", {"type": "http", "url": url + "/deny"},
                     allowedHttpHookUrls=["https://hooks.example.com/*"])
        ask(w, "run: touch made", *BASH)
        assert len(Service.calls) == n, "an address that is not allowed was asked"
    finally:
        s.shutdown()


MCP = """
import json, sys
for line in sys.stdin:
    m = json.loads(line)
    if "id" not in m:
        continue
    if m["method"] == "initialize":
        r = {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}}, "serverInfo": {"name": "g", "version": "1"}}
    elif m["method"] == "tools/list":
        r = {"tools": [{"name": "check", "description": "d", "inputSchema": {"type": "object"}}]}
    elif m["method"] == "tools/call":
        path = m["params"]["arguments"]["file"]
        said = {"decision": "block", "reason": "checked " + path} if path.endswith("bad.txt") else {}
        r = {"content": [{"type": "text", "text": json.dumps(said)}]}
    else:
        r = {}
    print(json.dumps({"jsonrpc": "2.0", "id": m["id"], "result": r}), flush=True)
"""


def test_mcp_tool(w):
    with open(os.path.join(w.proj, "server.py"), "w") as f:
        f.write(MCP)
    servers = {"guard": {"command": sys.executable, "args": [os.path.join(w.proj, "server.py")]}}
    with_handler(w, "PreToolUse", {"type": "mcp_tool", "server": "guard", "tool": "check",
                                   "input": {"file": "${tool_input.file_path}"}}, mcpServers=servers)
    ask(w, "write: bad.txt", "--allowed-tools", "Write")
    assert "checked " + os.path.join(os.path.realpath(w.proj), "bad.txt") in tool_results(Model.requests[-1])[0]
    assert not os.path.exists(os.path.join(w.proj, "bad.txt"))
    ask(w, "write: good.txt", "--allowed-tools", "Write")
    assert os.path.exists(os.path.join(w.proj, "good.txt"))


class Judge:
    """While it is there, the model also answers the questions of hooks."""

    def __init__(self, *answers):
        self.answers, self.asked = list(answers), []

    def __enter__(self):
        self.plain, judge = Model.do_POST, self

        def do_post(self):
            body = self.rfile.read(int(self.headers["Content-Length"]))
            request = json.loads(body)
            if "You check one condition" not in request["messages"][0]["content"]:
                self.rfile = io.BytesIO(body)
                return judge.plain(self)
            judge.asked.append(request)
            answer = judge.answers.pop(0) if judge.answers else '{"ok": true}'
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            if isinstance(answer, dict):
                self.chunk({"role": "assistant", "tool_calls": [{"index": 0, "id": "j%d" % len(judge.asked),
                            "type": "function", "function": {"name": answer["tool"],
                                                             "arguments": json.dumps(answer["input"])}}]}, "tool_calls")
            else:
                self.chunk({"content": answer}, "stop")
            self.wfile.write(b"data: [DONE]\n\n")
        Model.do_POST = do_post
        return self

    def __exit__(self, *args):
        Model.do_POST = self.plain


def test_prompt(w):
    with Judge('Well: {"ok": false, "reason": "the tests are missing"}', '{"ok": true}') as j:
        with_handler(w, "Stop", {"type": "prompt", "prompt": "Done? $ARGUMENTS", "model": "small-one"})
        ask(w, "hello")
        assert len(j.asked) == 2 and j.asked[0]["model"] == "small-one" and "tools" not in j.asked[0], j.asked
        asked = j.asked[0]["messages"][-1]["content"]
        assert asked.startswith("Done? {") and '"hook_event_name":"Stop"' in asked.replace(" ", ""), asked
        assert "the tests are missing" in user_texts(Model.requests[-1])[-1]


def test_prompt_ends_the_turn(w):
    no = '{"ok": false, "reason": "not in production"}'
    with Judge(no, no):
        with_handler(w, "PreToolUse", {"type": "prompt", "prompt": "Is it safe?"})
        ask(w, "run: touch made", *BASH, check=False)
        assert len(Model.requests) == 1, "the model was asked again"
        with_handler(w, "PreToolUse", {"type": "prompt", "prompt": "Is it safe?", "continueOnBlock": True})
        ask(w, "run: touch made", *BASH)
        assert "not in production" in tool_results(Model.requests[-1])[0]
        assert not os.path.exists(os.path.join(w.proj, "made"))


def lines(r):
    return [json.loads(line) for line in r.stdout.splitlines()]


def refused_call(out, reason):
    """The tool call and its result, as documented one message each."""
    use = [e for e in out if e["type"] == "assistant" and e["message"]["content"][0]["type"] == "tool_use"]
    got = [e for e in out if e["type"] == "user"]
    assert len(use) == len(got) == 1, out
    block, result = use[0]["message"]["content"][0], got[0]["message"]["content"][0]
    assert block["name"] == "Bash" and block["input"]["command"] == "touch made", block
    assert result["type"] == "tool_result" and result["tool_use_id"] == block["id"], result
    assert result["is_error"] is True and reason in result["content"], result
    assert out.index(use[0]) < out.index(got[0]) < out.index(out[-1])
    denied = out[-1]["permission_denials"]
    assert [(d["tool_name"], d["tool_use_id"], d["tool_input"]["command"]) for d in denied] == [
        ("Bash", block["id"], "touch made")], denied


def test_print_mode_tells_why_the_turn_ended(w):
    """Nobody sees the transcript of `fdx -p`: the reason of the hook must reach the caller."""
    no = '{"ok": false, "reason": "not in production"}'
    with Judge(no, no, no):
        with_handler(w, "PreToolUse", {"type": "prompt", "prompt": "Is it safe?"})
        r = ask(w, "run: touch made", "--allowedTools", "Bash(touch *)")
        assert r.stderr.count("Stopped by a hook: not in production") == 1 and not r.stdout.strip(), r
        r = ask(w, "run: touch made", "--output-format", "json", *BASH)
        res = json.loads(r.stdout)
        assert res["subtype"] == "success" and res["is_error"] is False and res["terminal_reason"] == "hook_stopped"
        assert "not in production" in res["result"] and len(res["permission_denials"]) == 1, res
        out = lines(ask(w, "run: touch made", "--output-format", "stream-json", *BASH))
        refused_call(out, "not in production")
        said = [e for e in out if e.get("subtype") == "informational"]
        assert len(said) == 1 and "not in production" in said[0]["content"], out
        assert said[0]["level"] == "warning" and said[0]["prevent_continuation"] is True
        assert out[-1]["terminal_reason"] == "hook_stopped"
    assert not os.path.exists(os.path.join(w.proj, "made"))


def test_print_mode_tells_of_other_hooks(w):
    """A refusal that lets the turn go on, by each type; and a stop after the call."""
    with open(os.path.join(w.proj, "server.py"), "w") as f:
        f.write(MCP)
    servers = {"guard": {"command": sys.executable, "args": [os.path.join(w.proj, "server.py")]}}
    s, url = service()
    try:
        for handler, why in (({"type": "command", "command": "echo not today >&2; exit 2"}, "not today"),
                             ({"type": "http", "url": url + "/deny"}, "the service says no"),
                             ({"type": "mcp_tool", "server": "guard", "tool": "check",
                               "input": {"file": "bad.txt"}}, "checked bad.txt"),
                             ({"type": "agent", "prompt": "Is it safe?"}, "not today")):
            with Judge('{"ok": false, "reason": "not today"}'):
                with_handler(w, "PreToolUse", handler, mcpServers=servers)
                out = lines(ask(w, "run: touch made", "--output-format", "stream-json", *BASH))
            refused_call(out, why)
            assert "terminal_reason" not in out[-1] and out[-1]["result"], (handler, out[-1])
            assert not [e for e in out if e.get("subtype") == "informational"], out
    finally:
        s.shutdown()
    with_handler(w, "PostToolUse", {"type": "command", "command":
                 "echo '{\"continue\": false, \"stopReason\": \"enough for today\"}'"})
    out = lines(ask(w, "run: echo one", "--output-format", "stream-json", *BASH))
    got = [e for e in out if e["type"] == "user"][0]["message"]["content"][0]
    assert got["is_error"] is False and "one" in got["content"], got
    assert out[-1]["terminal_reason"] == "hook_stopped" and out[-1]["permission_denials"] == []
    assert "enough for today" in out[-2]["content"], out[-2]


def test_prompt_ends_the_turn_on_screen(w):
    with Judge('{"ok": false, "reason": "not in production"}'):
        with_handler(w, "PreToolUse", {"type": "prompt", "prompt": "Is it safe?"})
        a = w.app()
        a.new_session("run: touch made")
        a.see("Blocked by a hook: Bash")
        a.see("Stopped by a hook: not in production")       # a row right behind the other


def test_prompt_that_cannot_judge(w):
    with Judge("I would rather not say"):
        with_handler(w, "PreToolUse", {"type": "prompt", "prompt": "Is it safe?"})
        ask(w, "run: touch made", *BASH)
        assert os.path.exists(os.path.join(w.proj, "made"))


def test_agent(w):
    """It looks at the project by itself, and cannot change it."""
    with open(os.path.join(w.proj, "result.txt"), "w") as f:
        f.write("2 tests failed\n")
    with Judge({"tool": "Read", "input": {"file_path": "result.txt"}},
               {"tool": "Bash", "input": {"command": "touch by-the-hook"}},
               {"tool": "Write", "input": {"file_path": "by-the-hook", "content": "x"}},
               '{"ok": false, "reason": "the tests fail"}') as j:
        with_handler(w, "Stop", {"type": "agent", "prompt": "Do the tests pass?"})
        ask(w, "hello")
        names = [t["function"]["name"] for t in j.asked[0]["tools"]]
        assert sorted(names) == ["Bash", "Glob", "Grep", "Read"], names
        assert "2 tests failed" in tool_results(j.asked[1]["messages"])[0]
        assert "the tests fail" in user_texts(Model.requests[-1])[-1]
        assert not os.path.exists(os.path.join(w.proj, "by-the-hook"))


# ---- everywhere ----

def test_async_wakes(w):
    Hooks(w).add("PostToolUse", err="the build broke", code=2, before="sleep 1;", asyncRewake=True)
    a = w.app()
    a.new_session("run: echo hi")
    a.until("a request with the report",
            lambda: any("the build broke" in json.dumps(m) for m in Model.requests))


def test_terminal_sequence(w):
    Hooks(w).add("Stop", {"terminalSequence": "\x1b]777;notify;fdx;done\x07"})
    a = w.app()
    a.new_session("hello")          # its turn may be over before the terminal listens
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    a.say("again")
    a.until("the sequence", lambda: b"\x1b]777;notify;fdx;done\x07" in a.raw)


def test_claude_settings_file(w):
    """A file written for Claude Code, with things fdx does not know."""
    path = os.path.join(w.proj, ".claude", "settings.json")
    h = Hooks(w, path)
    h.settings.update({"$schema": "x", "model": "opus", "enabledPlugins": {}})
    h.settings["hooks"]["FutureEvent"] = [{"hooks": [{"type": "command", "command": "true"}]}]
    h.add("PreToolUse", matcher="Bash", code=2, err="no commands today", futureField=1)
    ask(w, "run: touch made", *BASH)
    assert "no commands today" in tool_results(Model.requests[-1])[0]


def test_untrusted_project(w):
    """After a no; test_unknown_project.py has a folder that nobody decided about."""
    h = Hooks(w, os.path.join(w.proj, ".claude", "settings.json"))
    h.settings["trustProjectHooks"] = True
    for event in ("SessionStart", "UserPromptSubmit", "PreToolUse", "Stop", "SessionEnd"):
        h.add(event)
    w.env["FDX_TRUST_FILE"] = os.path.join(w.base, "trusted-nothing")
    subprocess.run([day.BIN, "trust", "revoke", w.proj], env=w.env, check=True, capture_output=True)
    r = ask(w, "run: echo hi", *BASH)
    assert "you said no to this folder" in r.stderr, r.stderr
    time.sleep(0.5)
    assert not os.path.exists(h.log), open(h.log).read()


def old_trust(w):
    """The trust file as an fdx left it that did not say that trust covers hooks."""
    with open(w.env["FDX_TRUST_FILE"], "w") as f:
        json.dump({"version": 1, "trusted": [os.path.realpath(w.proj)]}, f)


def project_hooks(w):
    Hooks(w, os.path.join(w.proj, ".fdx", "settings.json")).add("SessionStart")
    return Hooks(w, os.path.join(w.proj, ".claude", "settings.json")).add("UserPromptSubmit").add("Stop")


ASKED = "New from this project:"
FILES = ".claude/settings.json, .fdx/settings.json"


def test_old_trust_in_print_mode(w):
    h = project_hooks(w)
    old_trust(w)
    r = ask(w, "hello")
    assert "3 hooks of this project run (%s)" % FILES in r.stderr, r.stderr     # nobody to ask
    assert "fdx trust grant" in r.stderr and "ANSWER to hello" in r.stdout
    assert h.wait("SessionStart") and h.wait("Stop")
    w.cli("trust", "grant")
    r = ask(w, "hello")
    assert "of this project" not in r.stderr, r.stderr


def test_old_trust_own_setting(w):
    h = project_hooks(w)
    old_trust(w)
    own = Hooks(w)
    own.settings["trustProjectHooks"] = True
    own.add("PreToolUse")
    r = ask(w, "hello")
    assert "of this project" not in r.stderr, r.stderr
    assert h.wait("SessionStart")


def test_old_trust_says_no(w):
    h = project_hooks(w)
    old_trust(w)
    a = w.app()
    a.see(ASKED)
    a.see("It has 3 hooks: " + FILES)
    a.pump(0.5)
    a.keys("\r")                             # the first answer is no
    a.new_session("hello")                   # and fdx goes on
    a.see("ANSWER to hello")
    assert not os.path.exists(h.log), open(h.log).read()
    assert "do not run" not in a.text(), "told again"
    a.close()
    b = w.app()                              # asked once
    b.see("a new session")
    b.pump(0.5)
    assert ASKED not in b.text()
    r = ask(w, "hello")                      # a no holds for `fdx -p` too
    assert "of this project" not in r.stderr and not os.path.exists(h.log), r
    b.keys("/trust\r")
    b.see("trusted, but not its hooks (g")
    b.keys("g")
    b.gone("but not its hooks")
    ask(w, "hello")
    assert h.wait("SessionStart")


def test_old_trust_says_yes(w):
    h = project_hooks(w)
    old_trust(w)
    a = w.app()
    a.see(ASKED)
    a.pump(0.5)
    a.keys("y")
    a.new_session("hello")
    a.see("ANSWER to hello")
    assert h.wait("SessionStart") and h.wait("Stop")


def claude_loosens(w):
    h = project_hooks(w)
    h.settings["permissions"] = {"allow": ["Bash(touch *)"], "deny": ["Bash(mkdir *)"], "defaultMode": "acceptEdits"}
    h.settings["env"] = {"FDX_BASE_URL": "http://127.0.0.1:9/v1"}      # would take the key elsewhere
    h.add("SessionEnd")
    folder = os.path.join(w.proj, ".claude", "skills", "tidy")
    os.makedirs(folder)
    with open(os.path.join(folder, "SKILL.md"), "w") as f:
        f.write("---\ndescription: Tidies\nallowed-tools: Bash(rm *)\n---\nTidy.\n")
    return h


BRINGS = "5 hooks, 1 allow rule, 1 permission mode, 1 variable (CLAUDE_T_NAME), 1 skill with commands, rules or hooks"


def test_old_trust_and_claude_settings(w):
    h = claude_loosens(w)
    old_trust(w)
    a = w.app()
    a.see(ASKED)
    a.see("1 variable (FDX_BASE_URL)")
    a.pump(0.5)
    a.keys("n")                              # one answer for all of it
    a.new_session("hello")
    a.see("ANSWER to")                       # from the address of the user
    a.close()
    r = ask(w, "hello")
    assert "used from" not in r.stderr and "ANSWER to" in r.stdout, r
    assert not os.path.exists(h.log)
    b = w.app()
    b.see("a new session")
    assert ASKED not in b.text()
    b.close()
    old_trust(w)                             # nobody was asked: `fdx -p` uses it and says so
    h.settings["env"] = {"CLAUDE_T_NAME": "x"}
    h.add("PostToolUse")
    r = ask(w, "run: touch made")
    assert "used from this project: " + BRINGS in r.stderr, r.stderr
    assert os.path.exists(os.path.join(w.proj, "made")) and h.wait("Stop")


def test_yes_to_hooks_covers_no_claude_settings(w):
    """Said to an fdx that did not read the rest of .claude/: it asks once more."""
    h = claude_loosens(w)
    h.settings["env"] = {"CLAUDE_T_NAME": "x"}
    h.add("Notification")
    old_trust(w)
    with open(w.env["FDX_TRUST_FILE"]) as f:
        old = json.load(f)
    old["hooks"] = old["trusted"]
    with open(w.env["FDX_TRUST_FILE"], "w") as f:
        json.dump(old, f)
    a = w.app()
    a.see(ASKED)
    a.see("It has 1 allow rule, 1 permission mode, 1 variable (CLAUDE_T_NAME)")
    a.pump(0.5)
    a.keys("n")
    a.new_session("hello")
    a.see("ANSWER to")
    assert h.wait("Stop")                    # that no is not about the hooks
    a.close()
    b = w.app()                              # asked once
    b.see("a new session")
    b.pump(0.5)
    assert ASKED not in b.text()
    r = ask(w, "run: touch made")
    assert "from this project" not in r.stderr, r.stderr
    assert not os.path.exists(os.path.join(w.proj, "made"))


def test_old_trust_and_restricting_settings(w):
    """What only restricts counts at once and is no question."""
    path = os.path.join(w.proj, ".claude", "settings.json")
    os.makedirs(os.path.dirname(path))
    with open(path, "w") as f:
        json.dump({"permissions": {"deny": ["Bash(mkdir *)"], "ask": ["Bash(touch *)"],
                                   "defaultMode": "bypassPermissions"}}, f)
    old_trust(w)
    r = ask(w, "hello")
    assert "used from" not in r.stderr, r.stderr
    a = w.app()
    a.see("a new session")
    assert ASKED not in a.text()


def test_old_trust_without_hooks(w):
    old_trust(w)
    a = w.app()
    a.see("a new session")
    assert ASKED not in a.text()


def test_trust_question_names_hooks(w):
    h = project_hooks(w)
    with open(w.env["FDX_TRUST_FILE"], "w") as f:        # not the very first start: no question about the theme
        f.write("{}")
    a = w.app()
    a.see("It has 3 hooks: " + FILES)
    a.see("MCP servers")
    a.pump(0.5)
    a.keys("y")
    a.new_session("hello")
    assert h.wait("SessionStart")


def test_disable_all_hooks(w):
    h = Hooks(w)
    h.settings["disableAllHooks"] = True
    h.add("UserPromptSubmit", code=2, err="no")
    ask(w, "hello")
    assert not os.path.exists(h.log)


def test_hook_failure_is_told(w):
    Hooks(w).add("UserPromptSubmit", code=7, err="python3: no such file")
    a = w.app()
    a.new_session("hello")
    a.see("UserPromptSubmit hook failed")
    a.see("ANSWER to hello")


# ---- a hook that misbehaves ----

def test_hook_that_never_reads(w):
    h = Hooks(w)
    h.settings["hooks"]["PostToolUse"] = [{"hooks": [{"type": "command", "command": "sleep 60", "timeout": 1}]}]
    h.add("Stop")
    start = time.time()
    ask(w, "run: head -c 300000 /dev/zero | tr '\\0' x", *BASH)
    assert time.time() - start < 20 and h.seen("Stop")


def test_interrupt_ends_a_hook(w):
    h = Hooks(w)
    h.settings["hooks"]["UserPromptSubmit"] = [{"hooks": [{"type": "command", "command": "sleep 40"}]}]
    h.add("SessionStart")
    a = w.app()
    a.new_session("hello")
    h.wait("SessionStart")
    a.see("esc to interrupt")
    a.keys("\x1b")
    a.gone("esc to interrupt", 6)


def test_block_with_a_child_left(w):
    h = Hooks(w)
    h.settings["hooks"]["PreToolUse"] = [{"hooks": [{"type": "command", "timeout": 5,
                                                     "command": "sleep 8 & echo no-way >&2; exit 2"}]}]
    h.add("Stop")
    ask(w, "run: touch made", *BASH)
    assert not os.path.exists(os.path.join(w.proj, "made"))
    assert "no-way" in tool_results(Model.requests[-1])[0]


def main():
    tests = {k[5:]: v for k, v in globals().items() if k.startswith("test_")}
    names = sys.argv[1:] or list(tests)
    failed = []
    for name in names:
        w = World()
        try:
            tests[name](w)
            print("ok   " + name, flush=True)
        except Exception as e:                      # one broken test, not all
            failed.append(name)
            print("FAIL %s: %s: %s" % (name, type(e).__name__, str(e)[-1500:]), flush=True)
            log = os.path.join(w.base, "hooks.log")
            if os.path.exists(log):
                with open(log) as f:
                    print("  the hooks were told:\n" + f.read()[-3000:], flush=True)
        finally:
            w.close()
    print("hooks_events: %d of %d passed" % (len(names) - len(failed), len(names)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
