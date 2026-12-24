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
| `-v`, `--version`; `-h`, `--help` | |
| `--verbose` | accepted; `stream-json` output is complete without it |
| `--output-format`, `--input-format`, `--max-turns`, `--allowed-tools`, `--disallowed-tools` | only with `-p`: an error in the TUI, where they would do nothing |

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

## No option is ignored

An option that fdx does not know ends the program with a message and exit code
2 before anything starts, in the TUI, with `-p` and in every command. So does
an option without its value, and one used where it has no effect. (`--verbose`
prints a note.)

Options of Claude Code that fdx does not have yet are named as such. For those
that restrict a run (`--tools`, `--max-budget-usd`, `--restricted`,
`--safe-mode`, `--strict-mcp-config`, `--setting-sources`,
`--permission-prompts`, `--settings`, ...) this is a matter of safety: running
without them would do more than was allowed.

| Exit code | |
| --- | --- |
| 0 | done |
| 1 | it did not work: no such conversation, folder or session |
| 2 | the command line is wrong; nothing was started. With `-p` also a `--resume` value that is no id and no name |

## `fdx doctor`

Prints what `/doctor` shows (runtime folder, sessions, model, theme, settings
file, settings that restrict something and have no effect in fdx) without starting
a session or asking a model.

## Differences from Claude Code

- The folder argument, and `--` as the way around it.
- `--max-turns` counts prompts read from stdin, not the model's rounds of tool
  calls within one prompt.
- `--session-id` with the id of an existing conversation continues it.
