# Hooks reference

A hook is a command of yours that runs when something happens in a session, or an
HTTP service, an MCP tool or a model that is asked then. It gets one JSON object
and answers with JSON; a command may also just use its exit code. The settings, events, inputs and answers are those of Claude Code as its
public documentation describes them, so a settings file written for Claude Code
works in fdx as it is. What differs is listed at the end.

Source: `src/engine/hooks.c` (parsing, running, reading the answer),
`src/agent/agent_hooks.c` and `src/agent/engine.c` (where the events happen),
`src/config.c` (the files). Tests: `tests/test_hooks.c`, `tests/hooks_events.py`.

## Settings files

`config_settings_files()` in `src/config.c` is the one list, from low to high:

| File | Shown as | Runs |
| :- | :- | :- |
| `~/.claude/settings.json` (`$CLAUDE_CONFIG_DIR/settings.json`) | `user` | always |
| `~/.config/fdx/settings.json` | `user` | always |
| `<project>/.claude/settings.json` | `project` | in a trusted project |
| `<project>/.fdx/settings.json` | `project` | in a trusted project |
| `<project>/.claude/settings.local.json` | `local` | in a trusted project |
| `<project>/.fdx/settings.local.json` | `local` | in a trusted project |
| `$FDX_SETTINGS` | `explicit` | always |

The other keys that fdx takes from Claude Code's files are in [settings.md](../settings.md). The hooks of all
files are added up. The same handler in two files runs once. A session reads the
files when it starts.

- `"disableAllHooks": true` switches every hook off. In a project that is not
  trusted it has no effect.
- `"trustProjectHooks": false` in your own settings keeps project hooks off even
  in a trusted project; `true` there (or `FDX_TRUST_PROJECT_HOOKS=1`) runs them
  in every project. A project file cannot give itself this permission.

### In skills and agents

The front matter of a skill or an agent file may have `hooks:`, the same as YAML.
`src/yaml.c` reads maps, lists, quoted and plain text and the blocks `|` and `>`; for
anything else (anchors, tags) the hooks do not run, and `/skills` or `/doctor` says why.

- **Skill:** from its use until `/clear` or the end of the session, listed in `/hooks`
  meanwhile. `"once": true` takes a hook away after its first run that worked. One that a
  subagent uses, or with `context: fork`, has them in that agent only. Trust as for a
  settings file; a skill of a folder above the project takes trust in that folder.
- **Agent:** while it works. `Stop` becomes `SubagentStop`, and stays `Stop` for `--agent`.
  A project's file takes trust in just its folder; `fdx -p` does not count as a yes.
- `--bare` and `"disableAllHooks": true` leave them all out.

Something fdx does not know (an event, a field, a handler type) is a warning in
`/hooks` and in the session's log. The rest of the file still counts.

## A handler

```json
{
  "hooks": {
    "PreToolUse": [
      { "matcher": "Bash",
        "hooks": [
          { "type": "command", "if": "Bash(git push *)", "command": "scripts/guard.sh", "timeout": 30 }
        ] }
    ]
  }
}
```

| Field | Meaning |
| :- | :- |
| `type` | `command`, `http`, `mcp_tool`, `prompt`, `agent` (below) |
| `command` | run with `/bin/sh -c`; with `args` it is a program and starts without a shell. `${CLAUDE_PROJECT_DIR}` is replaced |
| `args` | the arguments, each passed as it is |
| `if` | a permission rule; tool events only. A command that cannot be taken apart runs the hook |
| `timeout` | seconds. The default is 600; 30 for `prompt`, 60 for `agent`; 10 for `MessageDisplay`; 30 for `UserPromptSubmit`, `PreModelSwitch`, `PostModelSwitch` and `Interrupt`; 1.5 for `SessionEnd` (`CLAUDE_CODE_SESSIONEND_HOOKS_TIMEOUT_MS`), where a timeout of your own counts up to 60 |
| `statusMessage` | shown while the hook of a tool call runs |
| `async` | commands only: do not wait. What it prints reaches the model with the next request |
| `asyncRewake` | as `async`; exit code 2 starts a turn if the session is idle |
| `onFailure` | `command`, `http`, `mcp_tool`: `"block"` blocks when the hook fails or times out |

### Other types

**`http`** sends the input as a POST request to `url` with the host's `curl`. A 2xx
answer with a JSON object is read like the output of a command, an empty one means
"go on". Another status or body and a service that is not there are failures. In
`headers`, `$NAME` and `${NAME}` are replaced for the variables in `allowedEnvVars`;
others become empty. `allowedHttpHookUrls` (with `*`) and `httpHookAllowedEnvVars`
in the settings limit the addresses and the variables; the lists of all files add
up, those of a project only when it is trusted. Redirects are not followed.

**`mcp_tool`** calls `tool` of the MCP server `server` with `input`; `${path}` in its
strings is taken from the hook's input (`"${tool_input.file_path}"`). The text of the
result is read like the output of a command.

**`prompt`** asks a model `prompt`, with the input in the place of `$ARGUMENTS` or
behind it (`\$` is a plain `$`). **`agent`** asks one that may read, search and run
what your rules allow without a question, for up to 50 steps. `model` names another
model of the same provider or a short name; without it, it is Haiku at Anthropic's own
address, or `ANTHROPIC_DEFAULT_HAIKU_MODEL`, else the model of the session. The answer
is `{"ok": true}` or `{"ok": false, "reason": "..."}`. A "no":

| Event | Effect |
| :- | :- |
| `Stop`, `SubagentStop` | sends the agent back to work, unless the answer has `"impossible": true` |
| `PreToolUse`, `PostToolUse` | refuses the call, or tells the model, and ends the turn. With `continueOnBlock`, and for `agent`, the turn goes on |
| `PostToolBatch` | ends the turn |
| `UserPromptSubmit`, `UserPromptExpansion` | refuses the prompt |
| `PostToolUseFailure` | the model reads the reason |
| `PermissionRequest` (`prompt` only) | none: the question stays |

The reason is a line in the transcript. `fdx -p` has it on stderr, and in the events of
`stream-json` ([headless-sdk-reference.md](headless-sdk-reference.md#stream-json-events)).

On `PreSkillShellCommand` they cannot run, and block every command they match.
"Yes" never allows anything: rules and questions stay as they are. On other events
these two types do not run. At most 12 of them ask at the same time.

**Matchers.** Empty, absent or `*`: everything. Letters, digits, `_`, `-`, spaces,
`,` and `|` only: a list of whole names (`Edit|Write`). Anything else: a regular
expression that may match anywhere (`mcp__.*`). An expression this system cannot
evaluate, such as a look-ahead, runs the hook every time and gives a warning.

All hooks that match run side by side. Every one gets the input as it was at the
start. A hook that hangs is ended with everything it started when its time is
over, or at once on Esc.

## Events

| Event | When | Matcher | Exit code 2 |
| :- | :- | :- | :- |
| `SessionStart` | before the first prompt | `startup`, `resume`, `clear`, `compact` | shown to you |
| `Setup` | before `SessionStart`, only with `fdx -p --init`, `fdx -p --maintenance` or `fdx --init-only` | `init`, `maintenance` | ignored |
| `InstructionsLoaded` | with `SessionStart` for each instruction file, and when one is loaded later | `session_start`, `include`, `nested_traversal`, `path_glob_match`, `compact` | ignored |
| `UserPromptSubmit` | a prompt is about to go to the model, also one from another session | - | refuses the prompt |
| `UserPromptExpansion` | a skill command became a prompt | the command | refuses the prompt |
| `PreSkillShellCommand` | a command in a skill (`` !`cmd` ``) is about to run while the skill loads | `Bash` | the skill loads without the output of the command |
| `PreToolUse` | before a tool call | the tool | refuses the call |
| `PermissionRequest` | the user would be asked, or the call refused because nobody can be | the tool | shown to you; use JSON |
| `PermissionDenied` | [auto mode](auto-mode.md) refused a call: the model that checks it said no or gave no answer, or, in `fdx -p`, the call needs a person | the tool | ignored |
| `PostToolUse` | a tool call succeeded | the tool | the model reads stderr |
| `PostToolUseFailure` | a tool call failed | the tool | the model reads stderr |
| `PostToolBatch` | every call of one reply has a result | - | ends the turn |
| `MessageDisplay` | complete lines of an answer are about to be shown; in `fdx -p` once for the whole message | - | the original is shown |
| `Notification` | a question has been open for 6 seconds; a session has waited for a minute and no agent works in the background | `permission_prompt`, `idle_prompt`, `elicitation_dialog`, `elicitation_url_dialog` | ignored |
| `SubagentStart` | a subagent begins | the agent type | shown to you |
| `SubagentStop` | a subagent is done | the agent type | sends it back to work |
| `Stop` | the turn is over | - | sends the agent back to work |
| `StopFailure` | the turn ended because the provider failed | `rate_limit`, `authentication_failed`, `billing_error`, `model_not_found`, `invalid_request`, `server_error`, `unknown` | ignored |
| `Interrupt` | the turn was interrupted | `user`, `system` | ignored |
| `PreCompact` | before a compaction | `manual`, `auto` | keeps the conversation as it is |
| `PostCompact` | after it | `manual`, `auto` | shown to you |
| `PreModelSwitch` | before `/model` changes the model of the session | the new model | keeps the model; so does a timeout |
| `PostModelSwitch` | after it | the new model | shown to you |
| `FileChanged` | a watched file changed, was made or removed | the names of the files, separated by `\|` | shown to you |
| `CwdChanged` | a command of the main conversation ended in another directory | - | shown to you |
| `ConfigChange` | a settings, skill, command or agent file changed during the session, not by fdx for this session itself | `user_settings`, `project_settings`, `local_settings`, `policy_settings`, `skills` | nothing: fdx reads settings at the start of a session, there is no reload to stop |
| `WorktreeCreate` | fdx needs a [worktree](../worktrees.md#without-git): the hook makes it instead of git | - | no worktree; so does any other code but 0 |
| `WorktreeRemove` | such a worktree is to go | - | it stays if its folder is still there; so with any other code but 0 |
| `DirectoryAdded` | `/add-dir` | `slash_command` | ignored |
| `Elicitation` | an MCP server asks the person something | the server | declines |
| `ElicitationResult` | the person has answered, before the server gets it | the server | declines |
| `TaskCreated` | the agent makes a task with `TaskCreate`; the input has `task_id`, `task_subject`, `task_description` | none | the task is not made; the agent is told why |
| `TaskCompleted` | the agent sets a task to `completed` with `TaskUpdate`; the same input | none | the task stays as it is; the agent is told why |
| `SessionEnd` | the session process ends (`other`), also of a conversation left with `/clear` (`clear`) | the reason | shown to you |

These are accepted and listed, and never happen in fdx:

| Event | Why |
| :- | :- |
| `TeammateIdle` | there are no agent teams |

## Input

Every event has `session_id`, `transcript_path`, `cwd` and `hook_event_name`, and
where they are known `prompt_id`, `permission_mode`, `agent_id` and `agent_type`
(only inside a subagent). Besides that:

| Event | Fields |
| :- | :- |
| `SessionStart` | `source`, `model`, `session_title` |
| `Setup` | `trigger` (`init`, `maintenance`) |
| `InstructionsLoaded` | `file_path`, `memory_type` (`User`, `Project`, `Local`), `load_reason`, and where they apply `globs`, `trigger_file_path`, `parent_file_path` |
| `UserPromptSubmit` | `prompt`, `session_title` (a name you gave the session), `attachments` (`type`, `media_type`). For a skill command the prompt is the line as you typed it |
| `UserPromptExpansion` | `prompt`, `expansion_type`, `command_name`, `command_args`, `command_source` |
| `PreSkillShellCommand` | `tool_name`, `tool_input`, `tool_use_id`, `command_name`, `command_source`, `invoked_by` (`user`, `claude`). It can only block: `ask`, `defer` and `updatedInput` count as a refusal, too |
| `PreToolUse` | `tool_name`, `tool_input`, `tool_use_id`; `mcp_server` for MCP tools |
| `PermissionRequest` | `tool_name`, `tool_input`, `permission_suggestions` |
| `PermissionDenied` | as `PreToolUse`, and `reason` |
| `PostToolUse` | as `PreToolUse`, and `tool_response`, `duration_ms` |
| `PostToolUseFailure` | as `PreToolUse`, and `error`, `is_interrupt`, `duration_ms` |
| `PostToolBatch` | `tool_calls`: a list of `tool_name`, `tool_input`, `tool_use_id`, `tool_response` |
| `MessageDisplay` | `turn_id`, `message_id`, `index` (from 0), `final`, `delta` (the new lines; the last one may end anywhere) |
| `Notification` | `message`, `notification_type` |
| `Stop`, `SubagentStop` | `stop_hook_active`, `last_assistant_message`, `background_tasks`, `session_crons` |
| `StopFailure` | `error`, `error_details`, `last_assistant_message` |
| `Interrupt` | `source`, `reason`, `via` |
| `PreCompact` | `trigger`, `custom_instructions` |
| `PostCompact` | `trigger`, `compact_summary` |
| `PreModelSwitch`, `PostModelSwitch` | `from_model`, `to_model`, `requested_model`, `source`, `context_tokens` |
| `FileChanged` | `file_path`, `event` (`change`, `add`, `unlink`) |
| `CwdChanged` | `old_cwd`, `new_cwd` |
| `ConfigChange` | `source` (as the matcher), `file_path` |
| `WorktreeCreate` | `name`. Before a session exists, with `--worktree`, only this, `cwd` and `hook_event_name` |
| `WorktreeRemove` | `worktree_path` |
| `DirectoryAdded` | `directory`, `source` |
| `Elicitation` | `mcp_server_name`, `message`, `mode` (`form`, `url`), `url`, `elicitation_id`, `requested_schema` |
| `ElicitationResult` | `mcp_server_name`, `action`, `mode`, `elicitation_id`, `content` |
| `SessionEnd` | `reason` |

`Elicitation` and `ElicitationResult` answer with `hookSpecificOutput`: `action`
(`accept`, `decline`, `cancel`) and `content`, the values of the form. Then nobody is
asked, or this counts instead of the answer. One `decline` goes before every other
answer.

**Tool names** are Claude Code's:

| fdx | `tool_name` |
| :- | :- |
| `run`, `test.run`, `build.run`, `lint.run`, `format.run`, `diagnostics.collect`, `git.*`, `terminal.*` | `Bash` |
| `read`, `fs.read`, `fs.stat` | `Read` |
| `write`, `create`, `fs.write`, `fs.create` | `Write` |
| `edit`, `fs.edit`, `fs.patch` | `Edit` |
| `list`, `fs.list` | `Glob` |
| `search`, `fs.search` | `Grep` |
| `spawn_agent` | `Agent` (a matcher `spawn_agent` or `Task` works, too) |
| `mcp__<server>__<tool>` | unchanged |

`tool_response` is an object for `Bash` (`stdout`, `stderr`, `interrupted`,
`isImage`; fdx puts both streams into `stdout`), `Read` (`type`, `file`), `Write`
and `Edit` (`filePath`, `success`, `message`), and text for the others. **Agent
types**: `researcher` is `Explore`, `planner` `Plan`, `coder` `general-purpose`,
`reviewer` `code-reviewer`, `tester` `test-runner`; a matcher may name either.

## Exit codes

| Exit | Effect |
| :- | :- |
| `0` | go on. stdout is read as JSON if it is an object; plain text is context for the model for `SessionStart`, `UserPromptSubmit`, `UserPromptExpansion` and `PostModelSwitch`, and instructions for the summary for `PreCompact` |
| `2` | the column in the table above |
| other, a timeout, a command that cannot start | "... hook failed" with the first lines of stderr in the conversation. The action goes on, unless `onFailure` is `block` |

A hook that succeeds and says nothing leaves no line.

## JSON answers

For every event: `continue` (`false` ends the turn), `stopReason`,
`systemMessage` (shown to you, but not of `Setup`, `ConfigChange` and `MessageDisplay`), `terminalSequence` (window title, notification or
bell, nothing else), `suppressOutput`.

| Event | Answer |
| :- | :- |
| `UserPromptSubmit`, `UserPromptExpansion` | `decision: "block"` with `reason`, `suppressOriginalPrompt`, `additionalContext`, `sessionTitle` |
| `PreToolUse` | `permissionDecision` (`allow`, `ask`, `deny`, `defer`), `permissionDecisionReason`, `updatedInput`, `additionalContext` |
| `PermissionRequest` | `decision`: `behavior` (`allow`, `deny`), `updatedInput`, `updatedPermissions`, `message`, `interrupt` |
| `PostToolUse` | `decision: "block"` with `reason`, `additionalContext`, `updatedToolOutput` |
| `PostToolUseFailure`, `PostToolBatch`, `SubagentStart`, `PostModelSwitch` | `additionalContext`; `PostToolBatch` also `decision` |
| `Stop`, `SubagentStop` | `decision: "block"` with `reason`, `additionalContext`: both send the agent back |
| `PreCompact`, `PreModelSwitch` | `decision: "block"`; `PreModelSwitch` also `permissionDecision` |
| `SessionStart` | `additionalContext`, `sessionTitle`, `watchPaths`, `initialUserMessage` (only `fdx -p`) |
| `FileChanged`, `CwdChanged` | `watchPaths` |
| `MessageDisplay` | `displayContent`: on the screen in place of `delta`. The model, the saved conversation, `"verbose": true` and the JSON formats of `fdx -p` keep the original |
| `WorktreeCreate` | no JSON: the last line of stdout is the path. Of an `http` hook `worktreePath` |
| `PermissionDenied` | `retry: true`: the model reads that it may try the call again if you asked for it; the refusal stays. Without an answer of the checking model it changes nothing |

- Where hooks disagree, `deny` beats `defer`, `ask` and `allow`, in this order.
- Text for the model is wrapped in a system reminder. More than 10,000 characters
  go into a file, and the model gets the beginning and the path.
- After 8 rounds in a row without a tool call a `Stop` hook no longer keeps the
  agent at work (`CLAUDE_CODE_STOP_HOOK_BLOCK_CAP`).

### What a hook cannot do

No hook gets past a `deny` rule, and after `updatedInput` the rules look at the
new input. "allow" from `PreToolUse` counts only where no rule says otherwise:
`ask` rules, the questions about destructive commands and protected files, and
plan mode stay. "ask" is stronger than the mode and every `allow` rule; in
`fdx -p`, where nobody can answer, the call is refused. A `PermissionRequest` hook
answers a question in place of the user; `updatedPermissions` knows `addRules`
and `setMode`, holds for the session and cannot switch to `bypassPermissions`.

## Environment

- the working directory is the agent's; `CLAUDE_PROJECT_DIR` is the project;
- `CLAUDE_ENV_FILE` for `Setup`, `SessionStart`, `FileChanged` and `CwdChanged`: what
  they append to it runs before every command of the session; that of `CwdChanged` until
  the directory changes again;
- variables that look like credentials are removed (names with `TOKEN`, `SECRET`,
  `PASSWORD`, `PASSWD`, `API_KEY`, `APIKEY`, `CREDENTIAL` or `PRIVATE_KEY`).

## Trust

A settings file in a repository somebody sent you is a program. Hooks of a
project run once you trust its directory (`/trust`, `fdx trust grant`). The question
names how many it has, and the files. Until then they are listed in `/hooks`, do not
run, and the session says so once. `fdx -p` cannot ask: as documented for Claude Code
it runs them also in a directory that you never trusted, and names their number on
stderr. It does not after a no to the folder, with `--bare`, with `disableAllHooks` or
with `"trustProjectHooks": false` in your own settings.

Trust that was given before fdx said that it covers hooks does not cover them. In
such a project the TUI asks once, about the hooks and about what `.claude/` loosens
or redirects ([trust](../settings.md#projects-and-trust)). Your answer is kept: "yes" uses them, "no" leaves them
off and fdx goes on. `g` in `/trust` and
`fdx trust grant` turn them on later, for new sessions. `fdx -p` cannot ask: as
documented for Claude Code it uses them, unless you said no, and names their number and
files on stderr. With
`"trustProjectHooks"` in your own settings there is no question about hooks.

In `~/.config/fdx/trust.json`, `trusted` lists the directories as before, `refused`
those you said no to; `hooks` and
`hooksOff` list those with an answer about hooks, `claude` and `claudeOff` those with one
about what `.claude/` loosens. An answer covers only what its question named: after a yes
to hooks alone, allow rules that come to `.claude/` later are asked about once. After a no
to hooks alone, `fdx -p` leaves them out too. An older fdx reads only `trusted`. When it
changes the file it drops the other lists, so the question comes again.

## Known differences from Claude Code

- `prompt` and `agent` hooks that name no model use the one of the session behind a
  gateway and with other providers, unless `ANTHROPIC_DEFAULT_HAIKU_MODEL` names one.
- MCP tools are there for the first `SessionStart`, too.
- `transcript_path` is empty: fdx has no transcript file in that format.
- Credentials are not in the environment of a hook.
- `SessionStart` runs with the first prompt, not when the empty session opens.
- `PreModelSwitch`: "ask" refuses the switch, there is no question for it; the
  fields about the prompt cache and its price are not there. A model restored
  with a session runs no `PostModelSwitch`.
- `PermissionRequest` also runs for a call that `fdx -p --allowed-tools` is going to
  allow: the session does not know that list.
- `updatedPermissions` other than `addRules` and `setMode` are ignored, and
  nothing is written to a settings file.
- `SessionEnd` says `other` when a session is stopped: the session goes on when
  you leave the terminal.
- `FileChanged` looks once a second.
- Hooks of managed settings and of [plugins](plugins.md) are read. With
  `allowManagedHooksOnly` in the managed settings those of the person, the
  project, skills and agents do not run.
