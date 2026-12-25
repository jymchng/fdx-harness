# Auto mode

In auto mode fdx does not ask before each command. Another model, the
classifier, looks at what the agent is about to do and lets it run or refuses it.
Choose it with `Shift+Tab`, `/permissions mode auto`, `--permission-mode auto` or
`permissions.defaultMode`. `disableAutoMode` turns it off.

It saves questions; it does not promise safety. A model can be wrong in both
directions. Use rules for what must never happen.

fdx has tried it with a stand-in model only. That is why it is not the default
mode, which it is in Claude Code.

## Who decides

The first line that fits:

1. `deny` and `ask` rules, and what always asks: destructive commands, protected
   files, a command outside the sandbox, a new host for a command in it.
2. An `allow` rule, unless it lets any code run. `Bash`, `Bash(*)`,
   `Bash(python *)`, `Bash(npm run *)`, `Bash(timeout *)`, `Agent` and `Monitor`
   do not count in auto mode; `Bash(npm test)` does. With
   `autoMode.classifyAllShell` no rule for a command counts. The settings that
   allow all commands or the network do not count either.
3. Reading, and changing a file of the project, runs.
4. The classifier: every other command, web access, tools of MCP servers, files
   elsewhere, the start of a subagent and what a subagent does, removing a
   worktree with work in it.

When it gives no answer, or one that fdx cannot read, the call does not run.
After three refusals in a row, or twenty in all, fdx asks you about the call;
with `fdx -p` there is nobody to ask, so it stays refused.

## What it knows

It gets your messages, your answers to questions, the calls so far and how they
ended, the instruction files (`CLAUDE.md`, ...) and the call in question. It does
not get the output of commands, the content of files or web pages: text from
there cannot argue for a call. A prompt of another session, or of an agent that
started this one, tells it the task and approves nothing. Text that you pipe into `fdx -p` counts as your message.

- Say "don't push" and it refuses a push until you lift that.
- Name an action with what makes it dangerous ("force-push this branch") and it
  may run, once. "Clean up" is not enough.
- Instruction files can forbid. To permit something for good, use `autoMode.allow`.
- Long conversations are cut: your first message and the newest 60,000 bytes stay.
  Use a `deny` rule for a limit that must hold.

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

## Not done

The review of a subagent's work when it ends; a list of what was refused in
`/permissions`; the `PermissionDenied` hook; the commands `claude auto-mode` and
`/auto-mode-setup`; auto mode for commands in plan mode; the review by
Anthropic's server.
