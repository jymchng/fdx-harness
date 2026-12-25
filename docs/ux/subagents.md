# Subagents of your own

An agent hands work to a subagent with the `Agent` tool. `subagent_type` names
its kind. Which kinds there are:

| Kind | |
| --- | --- |
| `general-purpose` | all tools; the kind without `subagent_type` |
| `Explore`, `Plan` | without `Edit`, `Write` and `NotebookEdit`, and without the memory files |
| `planner`, `researcher`, `architect`, `coder`, `tester`, `debugger`, `reviewer` | the roles of fdx: its own prompt, most of them in a copy of the project |
| your own | from a file or `--agents` |

## A file

```markdown
---
name: code-reviewer
description: Reviews changes. Use it after an edit.
tools: Read, Grep, Glob
model: inherit
---
You review code. Name the file and the line of each problem.
```

The first place that has the name counts:

1. `--agents`
2. `.fdx/agents/`, then `.claude/agents/`, in the project folder and in each
   folder above it up to the root of its git repository, the nearest first
3. `~/.config/fdx/agents/`, `~/.fdx/agents/`, `~/.claude/agents/` (or
   `$CLAUDE_CONFIG_DIR/agents/`)
4. the built-in kinds

While a project is not trusted, 3 and 4 come before 2. `fdx -p` asks nothing and keeps
the order above, as documented for Claude Code, unless you said no to the folder;
stderr says how many agents of the project take the place of others.

Folders below are read too; only `name` counts, not the file name. The files are
read again for each prompt and each start of a subagent. A file without a `name`
is a text beside them. What is wrong with the others is in `/doctor` and
`fdx doctor`: no description, a name that begins with `-` or has a `:`, front
matter that is not closed, a name twice in one folder.

| Field | |
| --- | --- |
| `name`, `description` | required |
| `tools` | what it may use; without the field everything. `mcp__server__*` works; `Bash(git *)` stands for all of Bash. Without `Agent` it starts no subagents |
| `disallowedTools` | what it may not use; counts before `tools`. `mcp__server` is the whole server |
| `model` | a model of the session's provider or an alias. `inherit`: that of the agent that starts it. Nothing: `CLAUDE_CODE_SUBAGENT_MODEL` if it is set, except for Explore and Plan, else also that of the agent that starts it. A short name such as `opus` keeps the version of an Opus that starts it |
| `permissionMode` | see below |
| `effort` | `low`, `medium`, `high`, `xhigh` or `max` instead of the session's |
| `maxTurns` | answers of the model; at the limit it ends, and what it has said is returned as a part |
| `skills` | their texts are in front of its first prompt (32 at most). One that only you may run is left out, with a line in its transcript |
| `mcpServers` | names of servers of the session, which it has anyway. A server defined in the file is not started |
| `background` | accepted: every subagent of fdx runs in the background |
| `isolation: worktree` | works in a git worktree of its own; when none can be made it does not start |
| `color` | of its kind in the lists of agents |
| `initialPrompt` | the first turn with `--agent` |
| `omitClaudeMd` | without the memory files |
| `hooks` | as in the settings files, while it works; `Stop` is its `SubagentStop`. Those of a file in a project take trust in the folder the file is in: neither `fdx -p` nor trust in another folder is enough, and without it the agent works without them |

Any other field has no effect (`memory`, ...). fdx says so
where the subagent starts and in `/doctor`.

Its system prompt is the text of the file, facts about the environment and the
memory files, not fdx's own prompt. If none of the tools in `tools` exists, it is
refused; an empty list is an agent without tools.

## Model and effort

The first that is set counts:

| | Model | Effort |
| --- | --- | --- |
| 1 | `model` of the `Agent` call: `sonnet`, `opus`, `haiku`, `fable` | `CLAUDE_CODE_EFFORT_LEVEL` |
| 2 | `model` in the file, `inherit` too | `effort` of the `Agent` call |
| 3 | `CLAUDE_CODE_SUBAGENT_MODEL`, not for `Explore` and `Plan` | `effort` in the file |
| 4 | the model of the agent that starts it | the level of the subagent that starts it, or of a skill in use |
| 5 | | `CLAUDE_CODE_SUBAGENT_EFFORT`, then the level of the session |

An alias of the family that the agent above runs on is that very model. With
`CLAUDE_CODE_SUBAGENT_MODEL_FORCE=1` only the variable counts. When the provider has no
such model, the model stays and the start of the subagent says so.

## Going on with one

The result of `Agent` names the id of the subagent. `SendMessage` takes it as `to`,
with a `message`: a subagent at work reads it at its next step, one that has finished,
failed, reached `maxTurns` or was ended by `TaskStop` goes on with its whole
conversation, model, level and tools. `TaskOutput` collects the new answer. One that *you*
stopped takes no message of the model, until you write to it yourself. `ListAgents`
names them all.

In `fdx -p` the main agent may end its turn without `TaskOutput`: the run
[waits](headless-sdk-reference.md) and the result comes to it then.

This also works after `--resume`: the subagent gets its saved conversation again, as the
main conversation does, with long tool output shortened.

At most 64 subagents work at once (32 with 4 GB of memory or less);
`CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS` or `[agents] max_concurrent` changes that, and
one that goes on is not held up by it. They may start others three levels deep:
`CLAUDE_CODE_MAX_SUBAGENT_SPAWN_DEPTH`, `[agents] max_delegation_depth`; 1 turns that off.

## Never more than the agent above

- Deny and ask rules, and the folder limits, are those of the session.
- In plan mode a subagent plans too. In `acceptEdits`, `auto` and
  `bypassPermissions` it has the mode of the session. Only in the default mode
  and in `dontAsk` its own `permissionMode` counts, and never
  `bypassPermissions` or `auto`.
- A project that is not trusted, or whose `.claude/` you did not agree to for
  the files in there, cannot set a `permissionMode` other than `plan`
  and `dontAsk`, and its files cannot take the name of an agent of yours or of a
  built-in kind: yours counts, and fdx says so when it is started. In `fdx -p` they
  can, unless you said no to the folder. Folders
  above a trusted one need trust of their own for that.
- `AskUserQuestion` and `EnterPlanMode` are never there, `ExitPlanMode` only with
  `permissionMode: plan`, `Agent` not at the deepest level.
- As in Claude Code, the `tools` list of an agent does not limit what the kinds
  it starts may use. Leave out `Agent`, or deny a kind.

`Agent(NAME)` in `permissions.deny` or `--disallowed-tools` forbids a kind: the
model is not told of it and cannot start it.

## Asking for one

`@agent-NAME`, or `@"NAME (agent)"` from the @ picker, asks the model to start
that kind for your message. It writes the task itself.

## A session as an agent

`fdx --agent NAME`, or `"agent": "NAME"` in the settings (in those of a project
only when it is trusted), gives the main conversation the prompt, tools and model
of a kind. `--system-prompt` and `--model` win over it; `permissionMode` and
`maxTurns` do not count here. `tools: Agent(worker, tester)` lets it start those
two only. `initialPrompt` goes in front of your first prompt; without one it is
sent by itself when the session opens.

A resumed session keeps its agent. If that one is gone, fdx says so and goes on
with the default prompt and tools.

## `--agents`

```sh
fdx --agents '{"helper": {"description": "Finds things", "prompt": "You search.", "tools": ["Read", "Grep"]}}'
fdx -p --agents helpers.json "ask the helper where the port is set"
```

The keys are the fields above, with `prompt` for the text. A file works only with
`-p`. Anything wrong ends with exit code 1 before something starts.
