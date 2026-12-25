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
| `--autocompact <tokens>` | the size of the context at which fdx compacts by itself in this run: `200000`, `500k`, `1M`, from 100k on |
| `--effort <level>` | how much the model thinks: `low`, `medium`, `high`, `xhigh`, `max` |
| `--fallback-model <list>` | models to go on with when the model is overloaded or not available |
| `-v`, `--version`; `-h`, `--help` | |
| `--verbose` | tool calls with all their input and output, as the setting `verbose`; with `-p` accepted, `stream-json` output is complete without it |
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
  as `sandbox.enabled` (README, "Sandbox for commands"), only by the same key in `--settings`.
- **`--mcp-config`** takes several values, so the prompt goes in front of it or
  behind `--`. fdx connects to local servers only; another entry is left out with
  a warning.
- **`--tools`** decides what the model is offered. A tool that is left out cannot
  be called either, whatever the rules allow. MCP tools are not affected. An
  unknown name gives a warning.
- **`--debug`** writes what a session does into `~/.fdx/debug/<session>.txt`: the
  settings files that count, each hook with its result, its time and what it
  wrote, what MCP servers do and say on stderr, each request to the provider with
  its status. Nothing of it goes to the terminal; `/debug` names the file.
  `--debug=mcp,hooks` keeps only these lines (`mcp`, `hooks`, `api`, `startup`),
  `--debug='!mcp'` all others. `DEBUG=1` does the same as `--debug`.
  `CLAUDE_CODE_DEBUG_LOG_LEVEL` is `verbose`, `debug`, `info`, `warn` or `error`,
  `CLAUDE_CODE_DEBUG_LOGS_DIR` another folder or file. Values of variables that
  are named like a secret, and what looks like a token, are left out of fdx's own
  lines, but what an MCP server writes is kept as it is: read the file before you
  give it away.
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
  models. When the model answers with a server error (5xx, after the usual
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
that restrict a run (`--restricted`, `--safe-mode`,
`--permission-prompts`, ...) this is a matter of safety: running without them
would do more than was allowed.

| Exit code | |
| --- | --- |
| 0 | done |
| 1 | it did not work: no such conversation, folder or session; a file or JSON of an option is wrong |
| 2 | the command line is wrong; nothing was started. With `-p` also a `--resume` value that is no id and no name |

## Settings and variables with Claude Code's names

These work in `~/.claude/settings.json` and `~/.config/fdx/settings.json`, and
in both kinds of project files unless it says otherwise. `/status` and `/doctor`
name the files that were read and the keys in them that do nothing in fdx.

| Key | |
| --- | --- |
| `autoCompactEnabled`, `autoCompactWindow` | `false` leaves compacting to `/compact`; the size at which fdx compacts, in tokens, from 100000 on; under `modelSettings` for one model |
| `cleanupPeriodDays` | at the start of `fdx`, delete the saved conversations of this folder that nobody used for so many days. Without the key fdx deletes nothing. Not from project files |
| `attribution`, `includeCoAuthoredBy` | what the model writes under commits (`commit`) and pull requests (`pr`); `""` or `false`: nothing |
| `language` | what the model answers in |
| `editorMode` | `"vim"` |
| `apiKeyHelper` | a command that prints the API key, for the provider `anthropic`. It runs again after five minutes (`CLAUDE_CODE_API_KEY_HELPER_TTL_MS`) and when the key is refused. From project files only once you agreed to run their hooks |
| `verbose` | tool calls with all their input and output |
| `showTurnDuration`, `terminalProgressBarEnabled` | `false` takes away the row "Worked for 1m 6s", or the mark on the tab in ConEmu, Ghostty and iTerm2 |
| `spinnerVerbs`, `prefersReducedMotion` | other words while the model works; no animation |

| Variable | |
| --- | --- |
| `ANTHROPIC_BASE_URL`, `ANTHROPIC_MODEL`, `ANTHROPIC_DEFAULT_OPUS_MODEL` (`SONNET`, `HAIKU`) | address and model for the provider `anthropic`. `FDX_BASE_URL` and `FDX_MODEL` go first |
| `CLAUDE_CODE_SUBAGENT_MODEL` | the model of subagents whose definition names none; with `CLAUDE_CODE_SUBAGENT_MODEL_FORCE=1` of all of them |
| `CLAUDE_CODE_DISABLE_1M_CONTEXT` | `1`: the window of every Claude model is 200,000 tokens |
| `ANTHROPIC_AUTH_TOKEN` | sent as `Authorization: Bearer`; goes before `ANTHROPIC_API_KEY`, and that before `apiKeyHelper` |
| `ANTHROPIC_CUSTOM_HEADERS` | `Name: value`, one a line |
| `ENABLE_TOOL_SEARCH` | `true`, `auto`, `auto:N` or `false`: whether the model loads MCP tools when it needs them |
| `CLAUDE_CODE_MAX_MCP_DESCRIPTION_LENGTH` | where the description of an MCP tool and the instructions of a server are cut |
| `MAX_MCP_OUTPUT_TOKENS` | where the result of an MCP tool is cut |
| `HTTPS_PROXY`, `NO_PROXY` | the way to the model |
| `DISABLE_AUTO_COMPACT`, `CLAUDE_CODE_AUTO_COMPACT_WINDOW` | as the two keys, before `--autocompact` and the settings; also `200k` or `1M` |

From the files of a project the addresses, tokens, headers and proxies, and
`apiKeyHelper`, count once you trusted it. `fdx -p` asks nothing and, like Claude
Code, uses them in a folder that nobody decided about, too: **such a folder can
have your key sent to an address that it names.** stderr shows the address. After
a no to the folder, and with `--bare`, none of them counts. With `--bare`
`apiKeyHelper` comes from `--settings` only.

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
