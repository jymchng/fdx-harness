# Command line reference

```
fdx [options] [project-dir] [prompt]      the TUI
fdx -p [options] [prompt]                 one answer, no terminal
fdx <command> ...                         session, mcp, plugin, auth, ... (see Commands)
```

`fdx --help` lists the commands. The options live in one table in
`src/cli.c`; `tests/test_cli.c` and `tests/pty_command_line.py` cover this page.
Print mode in detail: `headless-sdk-reference.md`.

## Prompt or folder

| Command | What happens |
| --- | --- |
| `fdx` | a new conversation with its prompt |
| `fdx agents` | the agents view: all sessions. Piped, or with `--json`, it prints them |
| `fdx "fix the login bug"` | a new session starts with that message |
| `fdx ~/code` | a new conversation in `~/code` (a form of fdx's own) |
| `fdx ~/code "fix the login bug"` | both |
| `fdx -c "and the tests?"` | the latest conversation here goes on with that message |
| `fdx -r <id or name> "and the tests?"` | the same for a chosen conversation |

- **An existing folder wins.** An argument that names a folder is the project,
  also when it is a word such as `docs`. Behind `--` everything is the prompt:
  `fdx -- docs`.
- A path that is not there (`./x`, `../x`, `~/x`, `/a/b`, without spaces) is an
  error, not a prompt.
- A prompt of several words needs quotes; a second word is an error.
- With `-p` there is no folder argument: the argument is the prompt. What is
  piped in is added to it.
- A folder that is not trusted is asked about first. The prompt is sent after
  the answer Yes.
- Those who want the agents view at the start set `"startView": "agents"` or
  `FDX_START_VIEW=agents`.
- A conversation in which nothing was sent leaves no session behind.
- **Login.** Without any provider fdx asks which one to use, and `fdx -p` ends with
  `Not logged in` and code 1. For `ANTHROPIC_API_KEY` in the environment the
  terminal asks once and keeps the answer, never the key, in
  `~/.local/state/fdx/env-keys`; `fdx -p` uses the key without asking.
- `/command` and `!command` work as a first message as they do in the input.

## Options

| Option | Meaning |
| --- | --- |
| `-p`, `--print` | answer on stdout and exit |
| `-c`, `--continue` | the latest saved conversation of this folder |
| `-r`, `--resume [id, name or file]` | that conversation; without a value the picker (with `-p`: the latest) |
| `--fork-session` | with `-c` or `-r`: go on in a copy with an id of its own |
| `--session-id <id>` | the id of the session: a UUID or 8 hex characters |
| `-n`, `--name <name>` | the name, as `/rename` gives it; `-r <name>` finds it |
| `--model <model>` | what `/model <model>` does, for this run |
| `-w`, `--worktree [name]` | work in a git [worktree](../worktrees.md) of its own |
| `--add-dir <folders...>` | more folders the tools may work in ([added folders](permission-dialogs.md#added-folders)) |
| `--agent <name>`, `--agents <JSON>` | run as this [agent](subagents.md#a-session-as-an-agent); define agents for this run |
| `--permission-mode <mode>` | `manual` (`default`), `acceptEdits`, `plan`, `auto`, `dontAsk`, `bypassPermissions`. Each session that this `fdx` starts begins in it, else in `permissions.defaultMode` |
| `--dangerously-skip-permissions` | `--permission-mode bypassPermissions` |
| `--system-prompt <text>`, `--system-prompt-file <file>` | instead of fdx's own system prompt |
| `--append-system-prompt <text>`, `--append-system-prompt-file <file>` | behind the system prompt |
| `--system-prompt-snapshot on\|off` | whether a conversation keeps the texts it began with (`on`) |
| `--settings <file or JSON>` | settings for this run, above those of your files |
| `--setting-sources <list>` | which of `user`, `project`, `local` are read; `""` for none |
| `--mcp-config <files or JSON...>` | MCP servers for this run |
| `--strict-mcp-config` | no MCP servers but those |
| `--plugin-dir <folder>` | load a [plugin](plugins.md) for this session; can be repeated |
| `--tools <list>` | the built-in tools the model has: `"Bash,Read"`, `""` for none, `default` |
| `--disable-slash-commands` | no skills and no commands |
| `--bare` | no hooks, skills, commands, MCP servers or memory files; only Bash, Read and Edit |
| `-d`, `--debug[=<list>]` | write a debug log: see below |
| `--debug-file <path>` | the same into this file |
| `--safe-mode` | without your and the project's additions, to find what causes trouble: see below |
| `--autocompact <tokens>` | the size of the context at which fdx compacts by itself in this run: `200000`, `500k`, `1M`, from 100k on |
| `--effort <level>` | how much the model thinks: `low`, `medium`, `high`, `xhigh`, `max` |
| `--fallback-model <list>` | models to go on with when the model is overloaded or not available |
| `--init-only` | run the `Setup` and `SessionStart` [hooks](hooks-reference.md#events) and end, without a conversation |
| `-v`, `--version`; `-h`, `--help` | |
| `--verbose` | tool calls with all their input and output, as the setting `verbose`; with `-p` accepted, `stream-json` output is complete without it |
| `--output-format`, `--input-format`, `--max-turns`, `--allowed-tools`, `--disallowed-tools`, `--max-budget-usd`, `--json-schema`, `--include-partial-messages`, `--include-hook-events`, `--forward-subagent-text`, `--replay-user-messages`, `--permission-prompt-tool`, `--permission-prompts`, `--no-session-persistence`, `--init`, `--maintenance` | only with `-p` ([print mode](headless-sdk-reference.md)): an error in the TUI, where they would do nothing |

`--option value` and `--option=value` are the same.

- **Names.** `-r` takes the exact name. When several conversations have it, the
  TUI opens the picker with the name typed in, and `-p` ends with an error. The
  copy of a named conversation is called `<name> (fork)`.
- **UUIDs.** fdx ids are 8 hex characters. A UUID goes by its first 8, which is
  what fdx prints. The whole UUID is remembered, and another one with the same
  beginning is refused.
- `--session-id` of a saved conversation continues it. Together with `-c` or
  `-r` it needs `--fork-session` and names the copy.
- `--name` without a prompt names the first session you start.
- A resumed session that is still running gets `--model` and
  `--permission-mode` before the prompt. If it is busy, the prompt stays in the
  input and is not sent.

## Options for one run

They are checked before anything starts: a file that cannot be read or JSON that
is wrong ends with a message and exit code 1. They belong to the session, not to
the terminal: it keeps them when it is restarted or comes back after a crash.
A session that is already running cannot take them over; `-r` or `-c` with other
options then ends with an error, because running without them would do more than
was allowed.

- **System prompt.** A file and a text given together make one text, the file
  first. `--system-prompt` replaces fdx's rules and the facts about the
  environment. The memory files (`CLAUDE.md`, `AGENTS.md`) still follow, and
  subagents keep their own prompt.
- **System prompt of a resumed conversation.** It keeps the texts it began with,
  also without the options and against others; fdx says so when yours have no
  effect yet. After a compaction or `/clear` those of the current run count.
  With `--system-prompt-snapshot off` they count at once.
- **`--settings`** takes a file of at most 2 MB or JSON. Single values win over
  your files and `$FDX_SETTINGS`, lists of rules add up. `FDX_*` variables still
  win over every setting.
- **`--setting-sources`** also decides about memory files, skills, commands and
  MCP servers of the user and the project. What your own `settings.json` and
  `.fdx/settings.local.json` **forbid** holds all the same: their deny rules, and
  the other settings that restrict. A rule is never lifted; a single value, such
  as `sandbox.enabled` ([sandbox](../sandbox.md)), only by the same key in `--settings`.
- **`--mcp-config`** takes several values, so the prompt goes in front of it or
  behind `--`. fdx connects to local servers only; another entry is left out with
  a warning.
- **`--tools`** decides what the model is offered. A tool that is left out cannot
  be called either, whatever the rules allow. MCP tools are not affected. An
  unknown name gives a warning.
- **`--debug`** writes what a session does into `~/.fdx/debug/<session>.txt`: the
  settings files that count, each hook with its result, its time and what it
  wrote, what MCP servers do and say on stderr, each request to the provider with
  its status. Nothing of it goes to the terminal; `/debug` lets the model read the file.
  `--debug=mcp,hooks` keeps only these lines (`mcp`, `hooks`, `api`, `startup`),
  `--debug='!mcp'` all others. `DEBUG=1` does the same as `--debug`.
  `CLAUDE_CODE_DEBUG_LOG_LEVEL` is `verbose`, `debug`, `info`, `warn` or `error`,
  `CLAUDE_CODE_DEBUG_LOGS_DIR` another folder or file. Values of variables that
  are named like a secret, and what looks like a token, are left out of fdx's own
  lines, but what an MCP server writes is kept as it is: read the file before you
  give it away.
- **`--safe-mode`** (or `CLAUDE_CODE_SAFE_MODE=1`) starts without CLAUDE.md and the
  other memory files, skills, commands of your own, plugins, hooks, agents, MCP
  servers, output styles, themes, key bindings and the status line, also those
  that the command line gives. Sign-in, model, permission rules and all built-in
  tools work as ever, so a hook that forbids something is off as well. If the
  trouble is gone, one of these caused it. Of the [managed
  settings](../managed-settings.md) rules, hooks, the hooks of plugins that they
  turn on and the status line stay; their skills, MCP servers and CLAUDE.md do not.
- **`--bare`** still reads settings and rules, but in a folder that is not trusted
  only what they forbid. Use it with `-p` in a folder you do not know: without it
  `fdx -p` runs the hooks, servers and skills that the folder brings along. There are no background commands.
- **`--max-turns N`** (with `-p`) counts the answers of the model to one message:
  each one with tool calls, and the final text. `--max-turns 1` is enough for an
  answer without tools. At the limit the run ends with exit code 1.
- **`--agent NAME`** gives the session the prompt, tools and model of an agent;
  **`--agents JSON`** defines agents for this run, with `-p` also from a file
  ([Subagents](subagents.md)).
- **`--fallback-model a,b`** (setting: `fallbackModel`, a list) names up to three
  models. When the model answers with a server error (5xx, after two
  retries) or is not there (404), the next one answers instead, for this prompt;
  the next prompt begins with the first model again. fdx says so in the
  conversation. The models are asked at the same address with the same key.
  `default` is the configured model. A wrong key, a rate limit, a network error
  and a compaction do not switch. A project may set the list, as it may set
  `model`; the last file that has the key gives the whole list.

## Thinking and effort

fdx knows from the name of a Claude model what it can do, and asks it for the
same as Claude Code does: adaptive thinking and an effort level from 4.6 on, a
thinking budget for the older 4.x models, nothing for others. Thinking is never
part of an answer. It goes back to the model unchanged with the results of its
tools, and it is dropped when the system prompt or the tools change, after a
compaction and at another address.

The level is the first of these that is given:

1. `CLAUDE_CODE_EFFORT_LEVEL`; `auto` sends none
2. `effort` of a skill, until the prompt ends, or of an
   [agent](subagents.md); for subagents `CLAUDE_CODE_SUBAGENT_EFFORT`
3. `/effort` in this session
4. `--effort`
5. the settings: `modelSettings.<model>.effortLevel`, then `effortLevel` (`low`
   to `xhigh`). `effortLevel` of your own file does not count for models whose
   default is `medium`: save one for the model instead, as `/effort` does
6. the model's default: `medium` for Opus, Sonnet and Haiku 5.5 and later and
   Fable 5.2, `xhigh` for Opus 4.7, else `high`

`maxEffortLevel`, for all models or in `modelSettings`, limits every one of
them, the lowest of all files counts. A level the model does not have becomes
the next lower one. A new level counts from the next message on.

- **`/effort`** opens the levels of the model: Enter saves the choice for this
  model in your settings, `s` keeps it to the session, as `max` always is.
  `/effort high`, `/effort auto`, `/effort status`.
  Shift+Up and Shift+Down, or Ctrl+X and then `=` or `-`, go one level up or
  down for the session.
- **On the screen** a thought is one line, `∴ Thinking`. When the model gave its
  text, Ctrl+O or a click shows it. Claude gives it with
  `showThinkingSummaries: true`; providers that send their reasoning as text need
  no setting. `stream-json` output has the text as a `thinking` block.
- **`ultrathink`** in a prompt asks the model to think it through. Typed in the
  terminal, outside quotes, brackets and paths, it also raises that prompt to
  `xhigh` on the models with the default `medium` and Fable 5.1.
  `CLAUDE_CODE_DISABLE_ULTRATHINK=1` turns it off.
- **Thinking off**, on the models that allow it: `alwaysThinkingEnabled: false`
  or `MAX_THINKING_TOKENS=0`, or Alt+T for the session. A number there is the budget of the older models.
  `CLAUDE_CODE_DISABLE_THINKING=1` leaves the field out.
- **Room for the answer.** `max_tokens` is 64000 for models with adaptive
  thinking, 32000 for those with a budget, of which 8192 stay for the answer,
  and 8192 for models that do not think. `CLAUDE_CODE_MAX_OUTPUT_TOKENS` sets it.
- **OpenAI-compatible providers** get `reasoning_effort`, and only when you
  chose a level. `max` is `xhigh` where the model has it, else `high`.
- **A provider that refuses** the level or the thinking field gets the request
  once more without it. The session remembers that for the model.
- Commands and hooks get `CLAUDE_EFFORT`, hooks also `effort.level` in their
  input, skills `${CLAUDE_EFFORT}`.

fdx has no `ultracode`: `--effort ultracode` warns and works at `xhigh`.

## No option is ignored

An option that fdx does not know ends the program with a message and exit code
2 before anything starts, in the TUI, with `-p` and in every command. So does
an option without its value, and one used where it has no effect. (`-p --verbose`
without `stream-json` prints a note.)

Options of Claude Code that fdx does not have yet are named as such. For those
that restrict a run (`--restricted`, ...) this is a matter of safety: running without them
would do more than was allowed.

| Exit code | |
| --- | --- |
| 0 | done |
| 1 | it did not work: no such conversation, folder or session; a file or JSON of an option is wrong |
| 2 | the command line is wrong; nothing was started. With `-p` also a `--resume` value that is no id and no name |

## Commands

Behind a command, `--help` prints the same text as `fdx --help`.

| Command | |
| --- | --- |
| `fdx session list [--json]`, `fdx agents [--json]` | the sessions that run |
| `fdx session create [--project DIR] [--task "..."] [--model M] [--permission-mode MODE] [--json]` | start one in the background; also `spawn` |
| `fdx session attach <id>` | open the terminal program with it |
| `fdx session stop\|kill\|restart\|inspect <id>` | end it, end it at once, start it again with its conversation, print its data |
| `fdx session logs <id> [-f] [-n N]` | its log; `-f` follows |
| `fdx mcp add\|add-json\|remove\|list\|get\|login\|logout\|reset-project-choices` | [MCP servers](../mcp.md) |
| `fdx plugin list\|details\|validate\|install\|update\|enable\|disable\|uninstall`, `fdx plugin marketplace add\|list\|update\|remove` | [plugins](plugins.md) |
| `fdx auth set\|login\|refresh\|list\|status\|remove [provider]` | [API keys and sign-ins](auth.md) |
| `fdx trust list\|status\|grant\|revoke [folder]`, `fdx trust reset` | which folders are trusted; after `revoke`, `fdx -p` uses nothing of the folder, `reset` forgets all answers ([trust](../settings.md#projects-and-trust)) |
| `fdx purge [folder] [--dry-run] [-y\|-i]`, `fdx purge --all` | delete what fdx keeps about a project, [see below](#fdx-purge) |
| `fdx update [--check] [--yes] [--version TAG] [--force] [--json]` | get the latest release, or the one you name |
| `fdx doctor` | see below |
| `fdx runtime info` | the runtime folder and what was found there |

The rest works on the engine of one session ([how it is built](../architecture.md#the-execution-engine)):

```sh
fdx execution status|start|interrupt|resume <id> ["task"]
fdx agent list|show|create|message|pause|resume|stop <id> [...]
fdx task list|create|assign|cancel <id> [...]
fdx approval list|respond <id> [approval-id approve|reject]
fdx review list|waive <id> [finding-id]
fdx integration report <id>
fdx workspace list <id>
fdx tool list|exec <id> [tool] [args...]
```

## `fdx purge`

Deletes what fdx keeps about one project on this computer: its conversations with
their names, notes, tool results and logs, the prompts typed there, its auto memory,
and that you trust the folder. It shows the plan and asks first. Without a folder
you choose one from a list. The project itself is not touched.

| Option | |
| --- | --- |
| `--dry-run` | only show the plan |
| `-y`, `--yes` | do not ask; needed where there is no terminal |
| `-i`, `--interactive` | ask about each item |
| `--all` | everything of all projects |

These stay: a session that runs, with the memory it uses; the memory of a repository
when you name a folder in it or one of its worktrees; a no to a folder or to a part
of it, and your answers about its MCP servers; servers added with
`fdx mcp add -s local`; notes in an `autoMemoryDirectory` of your own; the usage by
day; your settings; everything of Claude Code. Exit code 1: nothing is kept about
the folder, or something could not be deleted.

## Settings and variables

All keys, files and variables: [settings.md](../settings.md).

## `fdx doctor`

Prints what `/doctor` shows (runtime folder, sessions, model, theme, settings
file, settings that restrict something and have no effect in fdx) without starting
a session or asking a model. Then it names what is wrong, with the file and what
to do: files that are not valid JSON, with line and column (nothing in such a file
counts), rules that match nothing, hooks whose program is missing or whose matcher
names no tool, MCP servers that cannot start or wait for your yes, and agents and
skills with a name that is taken. It starts and changes nothing.

## Differences from Claude Code

- The folder argument, and `--` as the way around it.
- `--setting-sources` does not switch off what your own files forbid.
- `--bare` offers Bash, Read and Edit under those names; a session that is
  already running refuses options of another run.
- `--session-id` with the id of an existing conversation continues it.
