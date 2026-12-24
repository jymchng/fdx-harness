# Hooks reference

Source of truth: `src/engine/hooks.c` / `src/engine/hooks.h` (dispatch),
`src/config.c` (settings parsing), `src/agent/engine.c` (`PreToolUse` /
`PostToolUse` / `Stop` call sites) and `src/app.c` (`/hooks`).

Hooks are user-defined shell commands that run at lifecycle points of an
agent turn. They use the Claude Code settings shape and exit-code contract,
so an existing `"hooks"` block can be dropped into an fdx settings file.

## Settings schema

The `"hooks"` key is read from every file in the normal settings chain
(low to high precedence):

1. `~/.config/fdx/settings.json` (`user`)
2. `<project>/.fdx/settings.json` (`project`)
3. `<project>/.fdx/settings.local.json` (`local`)
4. `$FDX_SETTINGS` (`explicit`)

```json
{
  "hooks": {
    "PreToolUse": [
      {
        "matcher": "Bash|Write",
        "hooks": [
          { "type": "command", "command": "my-script.sh", "timeout": 30 }
        ]
      }
    ],
    "Stop": [
      { "hooks": [ { "type": "command", "command": "check.sh" } ] }
    ]
  }
}
```

- `matcher` is optional. Empty, absent or `"*"` matches every tool; otherwise
  it is a POSIX extended regular expression matched against the tool name.
  An invalid regex falls back to an exact string comparison.
- `hooks` is an array of command hooks. `type` defaults to `"command"`;
  other types are ignored. `timeout` is in seconds (default 60, capped at
  3600).
- Groups from all files are merged in load order. Reloading a file replaces
  its previous groups instead of duplicating them. At most 32 groups and 4
  commands per group are kept.
- `"trustProjectHooks": true` (normally in the user settings file) permits
  project/local hooks to run; see Trust below.

## Events

All documented event names are parsed so `/hooks` can show them, but only
these are dispatched:

| Event | When | Can block |
| :- | :- | :- |
| `PreToolUse` | before every tool execution (including `spawn_agent` / `wait_agent` / `stop_agent`) | yes, exit 2 |
| `PostToolUse` | after the tool returned | no |
| `Stop` | when the agent's turn ends | yes, exit 2 |
| `SessionStart` | before the session's first prompt: `startup`, `resume` (the session process was started again) or `clear` (after `/clear`) | no |

The other documented names (`UserPromptSubmit`, `Notification`,
`SubagentStop`, `PreCompact`, `SessionEnd`) are accepted and
listed but not dispatched yet.

## SessionStart

The matcher is compared with the source (`startup`, `resume`, `clear`), which
the payload has as `source`; there is no `tool_name`. What a hook that exits 0
prints is context for the model: `hookSpecificOutput.additionalContext` when it
is a JSON object, else the plain text, together at most 10,000 bytes. It goes in
front of the first prompt and is shown as hook activity, not as a message.
Subagents do not run these hooks. Difference from Claude Code: the hooks run
with the first prompt, not when the empty session opens.

## Tool names

Matchers and `tool_name` use Claude Code-compatible names. fdx's internal
tool names map as follows:

| fdx tools | hook `tool_name` |
| :- | :- |
| `run`, `test.run`, `build.run`, `lint.run`, `format.run`, `diagnostics.collect`, `git*`, `terminal.*` | `Bash` |
| `read`, `fs.read`, `fs.stat` | `Read` |
| `write`, `create`, `fs.write`, `fs.create` | `Write` |
| `edit`, `fs.edit`, `fs.patch` | `Edit` |
| `list`, `fs.list` | `Glob` |
| `search`, `fs.search` | `Grep` |
| `spawn_agent`, `wait_agent`, `stop_agent` | unchanged |
| `mcp__<server>__<tool>` | unchanged |

So `"matcher": "Bash|Write"` also covers fdx's `run` and `create`.

## stdin payload

Every command receives one JSON object on stdin:

```json
{
  "hook_event_name": "PreToolUse",
  "session_id": "abcd1234",
  "transcript_path": "",
  "cwd": "/path/to/project",
  "stop_hook_active": false,
  "tool_name": "Write",
  "tool_input": { "file_path": "notes.txt", "content": "..." },
  "tool_response": "..."
}
```

- `tool_input` is always an object with tool-specific keys (`command`,
  `file_path`, `content`, `old_string`, `new_string`, `prompt`, ...).
- `tool_response` is only present for `PostToolUse`; fdx tool results are
  text, so it is a JSON string (Claude Code may send a structured value).
- `stop_hook_active` is true while a turn continues because a `Stop` hook
  exited 2.
- `transcript_path` is currently empty: fdx has no Claude-style transcript
  file. This is a deliberate difference.

## Exit codes

| Exit | Effect |
| :- | :- |
| `0` | proceed |
| `2` | `PreToolUse`: block the call; stderr becomes the tool result shown to the model. `Stop`: keep the turn going with stderr as feedback (at most 3 consecutive continuations). `PostToolUse`: cannot block; stderr is reported. |
| other non-zero | non-blocking error: the tool still runs, the output is shown in the transcript |
| timeout | the process group is killed and reported as exit 124 |

Hook stdout/stderr and the exit code are added to the transcript as activity
messages. Output is capped at 64 KiB per stream.

## Environment

Hook processes run with `/bin/sh -c` in the project root and receive:

- `CLAUDE_PROJECT_DIR` set to the project root;
- the parent environment with credential-looking variables removed
  (names containing `TOKEN`, `SECRET`, `PASSWORD`, `PASSWD`, `API_KEY`,
  `APIKEY`, `CREDENTIAL` or `PRIVATE_KEY`).

## Trust

A settings file in a checked-out repository is untrusted input. `project`
and `local` hooks are therefore **listed but not executed** until the user
approves them:

- `"trustProjectHooks": true` in settings (a project file can say so only when the
  directory is trusted, see `fdx trust`), or
- `FDX_TRUST_PROJECT_HOOKS=1` in the environment.

`user` and `explicit` (`$FDX_SETTINGS`) hooks run without an extra prompt.
Skipped hooks produce a warning in the transcript and `/hooks` marks them
`untrusted, not run`. This satisfies the fdx security model with a static
approval instead of an interactive prompt.

## /hooks

`/hooks` prints the configured groups per event with their matcher, source
(`user`, `project`, `local`, `explicit`), timeout and trust status. It is a
read-only view (matching Claude Code's `/hooks` discovery command).

## Known differences from Claude Code

- Only `PreToolUse`, `PostToolUse` and `Stop` are dispatched.
- Project/local hooks are disabled until trusted instead of approved in an
  interactive dialog.
- `transcript_path` is empty and `tool_response` is a string.
- Skill-scoped hooks (`hooks:` in SKILL.md frontmatter) are not loaded; only
  settings-file hooks are.
- The advanced JSON-output control protocol and async hooks are not
  implemented: only the exit-code contract described above.
