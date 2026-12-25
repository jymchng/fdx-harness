<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/logo-dark.svg">
    <img alt="fdx logo" src="assets/logo-light.svg" width="132">
  </picture>
</p>

<h1 align="center">fdx</h1>

<p align="center">
  <a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-yellow.svg"></a>
  <img alt="Language: C17" src="https://img.shields.io/badge/language-C17-blue.svg">
  <img alt="Platform: Linux | macOS" src="https://img.shields.io/badge/platform-Linux%20%7C%20macOS-lightgrey.svg">
  <a href="https://github.com/jymchng/fdx-harness/releases"><img alt="Release" src="https://img.shields.io/github/v/release/jymchng/fdx-harness"></a>
  <a href="https://github.com/jymchng/fdx-harness/commits/main"><img alt="Last commit" src="https://img.shields.io/github/last-commit/jymchng/fdx-harness"></a>
  <a href="https://github.com/jymchng/fdx-harness/issues"><img alt="Issues" src="https://img.shields.io/github/issues/jymchng/fdx-harness"></a>
  <a href="https://github.com/jymchng/fdx-harness/issues"><img alt="PRs welcome" src="https://img.shields.io/badge/PRs-welcome-brightgreen.svg"></a>
  <a href="https://github.com/jymchng/fdx-harness-website"><img alt="Website" src="https://img.shields.io/badge/website-fdx--harness--website-000?logo=netlify"></a>
</p>

**A coding agent for the terminal, written in C17, for Linux and macOS.**

You say what you want; the agent reads the project, plans, edits files, runs
commands and reports back. It asks before it changes something, unless you allow
it. fdx works with the models of Anthropic, OpenAI, xAI and Google and with any
service that speaks one of their two protocols.

Commands, keys, settings, skills, hooks and plugins follow the public
documentation of Claude Code, so a project made for it works as it is. fdx does
not need Claude Code. What is the same, partly there or missing is in
[docs/ux/parity.md](docs/ux/parity.md).

What is different in fdx: every session is a process of its own. Close the
terminal and the agent goes on; open `fdx` again and you see all sessions in the
Agents Hub.

```
 ▟██████▙  fdx 4.0
 █  ✻   █  Agents Hub · 1 session
 ▜██████▛  /data/tmp/fdx-hub-demo

  Completed
  Finished sessions wait here for review
  ❯ ✓ session-8fb8923d                                                      DONE
      audit the agents hub layout
```

## Install

On Linux (x64 and arm64), ready-made files:

```sh
curl -fsSL https://fdx.uvwx.ai/install.sh | sh
```

They go to `~/.local/bin`; `FDX_INSTALL_DIR` chooses another folder. `fdx update`
gets the next release.

On a Mac, or to build it yourself, you need a C17 compiler and `make`:

```sh
git clone https://github.com/jymchng/fdx-harness && cd fdx-harness
make            # builds ./fdx and ./fdx-session; keep the two in one folder
```

While it runs, fdx needs a UTF-8 terminal and `curl`. With `sqlite3.h` there at
build time, conversations are kept in SQLite, else in plain files. Optional:
`git` (worktrees, marketplaces), `rg` (faster search), `bubblewrap` (the sandbox on
Linux), `wl-clipboard` or `xclip` (pasting pictures), `pdftoppm` (PDF files).

## First run

```sh
fdx auth set anthropic       # asks for the API key; or set ANTHROPIC_API_KEY
cd ~/code/my-project
fdx                          # opens the Agents Hub
```

fdx first asks whether you trust the folder, because hooks and servers of a
project run by themselves. Then choose a model with `/model`, type a task and press
Enter. To keep provider and model, put them into `~/.config/fdx/settings.json`:

```json
{ "provider": "anthropic", "model": "opus" }
```

Without a provider fdx answers with a built-in simulator and says so. It is good
for trying the screen, not for work.

```sh
fdx "fix the login bug"                 # start with a task
fdx -c                                  # go on with the last conversation here
fdx -r                                  # choose an earlier one
fdx -w                                  # work in a git worktree of its own
fdx -p "what does main.c do?"           # one answer on stdout, for scripts
fdx doctor                              # what fdx found here, and what is wrong with it
```

**In a folder you do not know, use `fdx -p --bare`.** `-p` cannot ask, so without
`--bare` it runs the hooks and servers that the folder brings along
([why](docs/settings.md#projects-and-trust)).

## Everyday use

| Key | |
| --- | --- |
| `Enter`, `Alt+Enter` or `Ctrl+J` | send, new line |
| `Esc` | stop the agent; what it did stays |
| `Shift+Tab` | next mode: manual, accept edits, plan, auto |
| `/`, `@`, `!`, `#` | commands, files and pictures, a shell command, a note |
| `←` on an empty prompt | the Agents Hub; the session goes on |
| `Ctrl+B` | send a running command to the background |
| `Ctrl+O` | everything the agent did, in full |
| `Ctrl+C` twice, `Ctrl+D` twice | leave; the session goes on |
| `?` | all keys |

Useful commands: `/init` (writes a `CLAUDE.md` with what the model should know about
the project), `/plan` (think first, then ask you), `/goal` (work on until a condition
is met), `/diff` (what changed),
`/rewind` (go back to an earlier prompt, with the files), `/compact` and
`/context` (room in the model's memory), `/permissions`, `/sandbox`, `/resume`,
`/stop` (end the session). `/help` lists all.

Sessions from the shell:

```sh
fdx session list
fdx session attach <id>
fdx session stop <id>
```

A finished session that nobody looks at ends after an hour. The conversation stays,
and `fdx -r <id>` opens it from any folder. `fdx -r` lists the conversations of this
folder; Ctrl+A there lists those of all projects. `fdx purge` deletes what fdx keeps
about a project, after a plan and a question.

## Documentation

| | |
| --- | --- |
| Every option and subcommand | [command line](docs/ux/cli-reference.md), [print mode and scripts](docs/ux/headless-sdk-reference.md) |
| Working in the terminal | [commands](docs/ux/slash-commands.md), [keys](docs/ux/keyboard-shortcuts.md), [mentions](docs/ux/mentions-and-autocomplete.md), [themes](docs/themes.md) |
| Settings | [files, keys, variables, trust, instruction files, notifications, status line](docs/settings.md), [auto memory](docs/auto-memory.md) |
| Models | [providers](docs/ux/provider-reference.md), [your own endpoint](docs/ux/custom-providers.md), [API keys](docs/ux/auth.md) |
| What the agent may do | [permission rules](docs/permissions.md), [modes and questions](docs/ux/permission-dialogs.md), [sandbox](docs/sandbox.md) |
| Extending it | [MCP servers](docs/mcp.md), [skills](docs/ux/skills-reference.md), [hooks](docs/ux/hooks-reference.md), [subagents](docs/ux/subagents.md), [plugins](docs/ux/plugins.md), [output styles](docs/ux/output-styles.md) |
| Several at once | [worktrees](docs/worktrees.md), [sessions over SSH](docs/remote-sessions.md) |
| Working on fdx | [how it is built](docs/architecture.md), [tests](docs/TESTING.md), [all documents](docs/README.md) |

What changed: [CHANGELOG.md](CHANGELOG.md). Every merge is a release.

## Working on fdx

```sh
make -j4
make test            # the test suites
make -j3 smoke       # the real program in a terminal
make docs-check      # the numbers in the documents
```

fdx has no library dependencies except SQLite, which is optional. Please open an
issue before a large change.

## License

MIT, see [LICENSE](LICENSE).
