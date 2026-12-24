# Command line reference

```
fdx [options] [project-dir] [prompt]      the TUI
fdx -p [options] [prompt]                 one answer, no terminal
fdx <command> ...                         session, agents, doctor, auth, ...
```

`fdx --help` lists the commands. The options live in one table in
`src/cli.c`; `tests/test_cli.c` and `tests/pty_command_line.py` cover this page.
Print mode in detail: `headless-sdk-reference.md`.

## Prompt or folder

| Command | What happens |
| --- | --- |
| `fdx` | the Agents Hub |
| `fdx "fix the login bug"` | a new session starts with that message |
| `fdx ~/code` | the hub, with `~/code` as the project (a form of fdx's own) |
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
- `/command` and `!command` work as a first message as they do in the input.

## Options

| Option | Meaning |
| --- | --- |
| `-p`, `--print` | answer on stdout and exit |
| `-c`, `--continue` | the latest saved conversation of this folder |
| `-r`, `--resume [id or name]` | that conversation; without a value the picker (with `-p`: the latest) |
| `--fork-session` | with `-c` or `-r`: go on in a copy with an id of its own |
| `--session-id <id>` | the id of the session: a UUID or 8 hex characters |
| `-n`, `--name <name>` | the name, as `/rename` gives it; `-r <name>` finds it |
| `--model <model>` | what `/model <model>` does, for this run |
| `--permission-mode <mode>` | `manual` (`default`), `acceptEdits`, `plan`, `auto`, `dontAsk`, `bypassPermissions` |
| `--dangerously-skip-permissions` | `--permission-mode bypassPermissions` |
| `--system-prompt <text>`, `--system-prompt-file <file>` | instead of fdx's own system prompt |
| `--append-system-prompt <text>`, `--append-system-prompt-file <file>` | behind the system prompt |
| `--system-prompt-snapshot on\|off` | whether a conversation keeps the texts it began with (`on`) |
| `--settings <file or JSON>` | settings for this run, above those of your files |
| `--setting-sources <list>` | which of `user`, `project`, `local` are read; `""` for none |
| `--mcp-config <files or JSON...>` | MCP servers for this run |
| `--strict-mcp-config` | no MCP servers but those |
| `--tools <list>` | the built-in tools the model has: `"Bash,Read"`, `""` for none, `default` |
| `--disable-slash-commands` | no skills and no commands |
| `--bare` | no hooks, skills, commands, MCP servers or memory files; only Bash, Read and Edit |
| `--fallback-model <list>` | models to go on with when the model is overloaded or not available |
| `-v`, `--version`; `-h`, `--help` | |
| `--verbose` | accepted; `stream-json` output is complete without it |
| `--output-format`, `--input-format`, `--max-turns`, `--allowed-tools`, `--disallowed-tools`, `--max-budget-usd`, `--json-schema`, `--include-partial-messages`, `--no-session-persistence` | only with `-p` ([print mode](headless-sdk-reference.md)): an error in the TUI, where they would do nothing |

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
  as `sandbox.enabled`, only by the same key in `--settings`.
- **`--mcp-config`** takes several values, so the prompt goes in front of it or
  behind `--`. fdx connects to local servers only; another entry is left out with
  a warning.
- **`--tools`** decides what the model is offered. A tool that is left out cannot
  be called either, whatever the rules allow. MCP tools are not affected. An
  unknown name gives a warning.
- **`--bare`** still reads settings and rules. There are no background commands.
- **`--max-turns N`** (with `-p`) counts the answers of the model to one message:
  each one with tool calls, and the final text. `--max-turns 1` is enough for an
  answer without tools. At the limit the run ends with exit code 1.
- **`--agent NAME`** gives the session the prompt, tools and model of an agent;
  **`--agents JSON`** defines agents for this run, with `-p` also from a file
  ([Subagents](subagents.md)).
- **`--fallback-model a,b`** (setting: `fallbackModel`, a list) names up to three
  models. When the model answers with a server error (5xx, after the usual
  retries) or is not there (404), the next one answers instead, for this prompt;
  the next prompt begins with the first model again. fdx says so in the
  conversation. The models are asked at the same address with the same key.
  `default` is the configured model. A wrong key, a rate limit, a network error
  and a compaction do not switch. A project may set the list, as it may set
  `model`; the last file that has the key gives the whole list.

## No option is ignored

An option that fdx does not know ends the program with a message and exit code
2 before anything starts, in the TUI, with `-p` and in every command. So does
an option without its value, and one used where it has no effect. (`--verbose`
prints a note.)

Options of Claude Code that fdx does not have yet are named as such. For those
that restrict a run (`--restricted`, `--safe-mode`,
`--permission-prompts`, ...) this is a matter of safety: running without them
would do more than was allowed.

| Exit code | |
| --- | --- |
| 0 | done |
| 1 | it did not work: no such conversation, folder or session; a file or JSON of an option is wrong |
| 2 | the command line is wrong; nothing was started. With `-p` also a `--resume` value that is no id and no name |

## `fdx doctor`

Prints what `/doctor` shows (runtime folder, sessions, model, theme, settings
file, settings that restrict something and have no effect in fdx) without starting
a session or asking a model.

## Differences from Claude Code

- The folder argument, and `--` as the way around it.
- `--setting-sources` does not switch off what your own files forbid.
- `--bare` offers Bash, Read and Edit under those names; a session that is
  already running refuses options of another run.
- `--session-id` with the id of an existing conversation continues it.
