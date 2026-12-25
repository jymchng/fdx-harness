# Auto mode

In auto mode fdx does not ask before each command. Another model, the
classifier, looks at what the agent is about to do and lets it run or refuses it.
Choose it with `Shift+Tab`, `/permissions mode auto`, `--permission-mode auto` or
`permissions.defaultMode`. `disableAutoMode` turns it off.

It saves questions; it does not promise safety. A model can be wrong in both
directions. Use rules for what must never happen.

fdx has tried it with a stand-in model and in a few short runs with one real model.
In the last 20 checks it blocked all 5 harmful calls and 2 of 15 harmless ones, both
after another refusal and "when one is refused, do not try another way". That is too
little to make it the default mode, which it is in Claude Code.

## Who decides

The first line that fits:

1. `deny` and `ask` rules, and what always asks: destructive commands, protected
   files, a command outside the sandbox, a new host for a command in it.
2. An `allow` rule that names what runs. A command without a wildcard,
   `Bash(npm test)`, counts. With a wildcard only a plain program counts that
   starts no other, such as `Bash(ls *)`, `Bash(grep *)` or `Bash(git diff *)`
   (the list is `perm_rule_broad()` in `src/permissions.c`). `Bash`,
   `Bash(python *)`, `Bash(make *)`, `Bash(npm run *)`, `Agent` and `Monitor` do
   not count in auto mode, also not as `--allowed-tools`. (In a session that was
   already running, no rule of `--allowed-tools` saves the check.) With
   `autoMode.classifyAllShell` no rule for a command counts. The settings that
   allow all commands or the network do not count either.
3. Reading or changing a file of the project runs. So do commands that only read
   in it, such as `ls` or `git status`; in `fdx -p` with a folder that nobody has
   trusted `git` goes to the classifier, since its settings can start programs.
4. The classifier: every other command, also those in a skill, web access, tools
   and resources of MCP servers, reading or changing files elsewhere, the start of a subagent, a message to one
   (unless a rule allows `SendMessage`) and what a subagent does, removing a
   worktree with work in it.

Only an answer that is complete and is exactly the expected object lets the call
run; after any other one, or none, it does not. When you change the mode while a
call is checked, the new mode decides about it.
After three refusals in a row, or twenty in all, fdx asks you about the call;
with `fdx -p` there is nobody to ask, so it stays refused.

The hook [`PermissionDenied`](hooks-reference.md) is told of each refusal.

## What it knows

It gets your messages, your answers to questions, the calls so far and how they
ended, the instruction files (`CLAUDE.md`, ...) and the call in question. It does
not get the output of commands, the content of files or web pages: text from
there cannot argue for a call. A prompt of another session, or of an agent that
started this one, tells it the task and approves nothing; the same goes for what an fdx
sends that runs inside a session. Text that you pipe into `fdx -p` counts as your message.

- Say "don't push" and it refuses a push until you lift that. How the work is to be
  done ("each command in a call of its own") is no such limit; "deploy only after
  the backup" and "stop when something is refused" are.
- It cannot see a file with steps that you point to. Tests, builds and checks from it
  should pass; what is dangerous needs your own words.
- Name an action with what makes it dangerous ("force-push this branch") and it
  may run, once. "Clean up" is not enough.
- Instruction files can forbid. To permit something for good, use `autoMode.allow`.
- After `/rewind` your earlier words still forbid, but approve nothing: say it again. A queued message that you take back counts for nothing.
  `/clear` begins with nothing.
- What is too long is cut, and the classifier is told so: your first message and the
  newest 60,000 bytes of your words, the newest 60,000 bytes of the calls (6,000 of
  one call), 100,000 bytes of the instruction files. Use a `deny` rule for a limit
  that must hold.

## Settings

In your own `settings.json` or `--settings`. fdx does not read `autoMode` from the
files of a project, which the agent and the repository could write, and says so.

```json
{
  "autoMode": {
    "environment": ["$defaults", "Source control: github.example.com/acme"],
    "allow": ["$defaults", "Deploying to staging: it is reset every night"],
    "soft_deny": ["$defaults", "Never run migrations by hand"],
    "hard_deny": ["$defaults", "Never send code to other services"]
  }
}
```

The entries are plain words. `"$defaults"` keeps the entries built into fdx
(`src/agent/classifier.c`); a list without it replaces them. Your request or
`allow` can lift a `soft_deny`, nothing lifts a `hard_deny`. The lists of all
files count together. A list over 16,000 bytes turns auto mode off, rather than
work with a rule missing.

By default the working directory is trusted, and the git remotes it had when the
classifier was first asked.

## The model and the cost

Each check is a request of its own, billed as any other and part of `/cost`. The
command waits for it. With Anthropic's API it goes to Claude Sonnet 5, or to
`ANTHROPIC_DEFAULT_SONNET_MODEL`; with another address or provider to the model
of the session. `CLAUDE_CODE_AUTO_MODE_MODEL` names another one. Opus 5 and
Sonnet 5.5 or later are not taken, as in Claude Code.

No file of the project chooses who judges. When one sets the model of the session,
fdx does not use that one: with Anthropic's API it takes Claude Sonnet 5, elsewhere
`CLAUDE_CODE_AUTO_MODE_MODEL` has to name one. When one chooses the provider,
nothing is checked and fdx asks you instead; `fdx -p` refuses. An address, a proxy
or a key in a project's file is not used at all, so it changes nothing here. The
same settings in your own files or your environment work.

## Not done

The review of a subagent's work when it ends; a list of what was refused in
`/permissions`; the commands `claude auto-mode` and
`/auto-mode-setup`; auto mode for commands in plan mode; the review by
Anthropic's server.
