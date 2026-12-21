# Claude Code Overview — fdx UX Research

Source of truth: **installed Claude Code CLI v2.1.353** (official npm package
`@anthropic-ai/claude-code`, 2026-12-20) plus **official documentation** at
code.claude.com/docs. Every fact below is tagged:

- `[OBSERVED]` — captured directly from the installed binary in this sandbox
  (see `captures/`).
- `[DOCS]` — quoted/summarized from official Claude Code documentation.
- `[ASSUMPTION]` — inference, explicitly not verified against the live product.

## Environment note (important)

The sandbox running this research reaches npm/debian mirrors but **blocks
api.anthropic.com (HTTP 403 in ~26 ms)**. Consequences:

1. Interactive, authenticated exploration (conversations, streaming, tool
   runs, permission prompts) could not be exercised live in this environment.
   `claude` exits after the connectivity gate before onboarding.
2. Everything that runs **locally without API access** was observed directly:
   `--version`, `--help`, all subcommand helps, `doctor`, `auth status`,
   the connection-failure TUI screen, and the non-trusted-folder guard
   message. Raw captures: `captures/cli-main-helps.txt`,
   `captures/cli-subcommand-helps.txt`, `captures/tmux-connect-error-80x24.txt`.
3. Interactive UX (layout, streaming, prompts) is reconstructed from the
   official documentation and tagged `[DOCS]`. The mission's tmux plan was
   executed (session `claude-study`, 80×24, tmux 3.5a built from source for
   this task) and the one screen reachable without credentials was captured
   there. Screens behind authentication are labeled and must be re-verified by
   a user with credentials before claiming `Exact` compatibility.

## Product surface (what "Claude Code" is)

- A terminal-first conversational coding agent. One process owns one
  conversation; a TUI renders a scrolling transcript + a prompt box at the
  bottom + a footer/hint line.
- **Input grammar** (order-sensitive, at start of message only):
  - `/command [args…]` — built-in commands, bundled skills, plugin commands,
    MCP prompts. A command is recognized only at the start of the message
    `[DOCS]`.
  - `!command` — shell mode: runs a command directly, adds its output to the
    session, and Claude responds to it `[DOCS]`.
  - `@path` — file path mention with autocomplete `[DOCS]`.
  - `#text` — memory shortcut (saves to CLAUDE.md) `[DOCS]`.
  - `:emoji:` shortcodes, `[Pasted text #N +K lines]` collapse chips `[DOCS]`.
- **Permission engine**: modes `default(manual) / acceptEdits / plan / auto /
  dontAsk / bypassPermissions`; per-tool allow/ask/deny rules with
  `Tool(specifier)` syntax; deny > ask > allow evaluation `[DOCS]`.
- **Tools** (runtime-owned): Bash, Edit, Read, Write, Glob, Grep,
  NotebookEdit, WebFetch, WebSearch, Agent (subagents), Task tools, TodoWrite,
  AskUserQuestion, ExitPlanMode, Skill, EnterPlanMode `[DOCS]`.
- **Rendering**: two renderers — a "classic" scrolling renderer and a
  **fullscreen rendering** mode (`/tui fullscreen`, `CLAUDE_CODE_NO_FLICKER=1`)
  that owns the screen and scroll; synchronized-output support to avoid
  flicker (`CLAUDE_CODE_FORCE_SYNC_OUTPUT`) `[DOCS]`.
- **Themes**: `dark`, `light`, `dark-daltonized`, `light-daltonized`,
  `dark-ansi`, `light-ansi` + custom JSON themes in `~/.claude/themes/`
  with named color tokens (`claude`, `text`, `error`, `success`,
  `permission`, `promptBorder`, `diffAdded`, `diffRemoved`,
  `userMessageBackground`, …) and shimmer variants used by the spinner
  animation `[DOCS]`.

## Observed startup behavior (no credentials)

Launching `claude` in a tmux 80×24 pane shows, then exits:

```
Welcome to Claude Code v2.1.353

 Unable to connect to Anthropic services

 Failed to connect to api.anthropic.com: Status 403

 Check your internet connection and network settings.

 Claude Code might not be available in your country. Check supported countries
 at https://anthropic.com/supported-countries
```

`[OBSERVED]` — error presentation notes: plain lines, no decoration, no
box-drawing; a friendly full-sentence suggestion instead of a stack trace.
`claude doctor` reports API connectivity as `- API (api.anthropic.com):
answered HTTP 403 in 26 ms (expected 200)` `[OBSERVED]`.

## Non-trusted folder guard (non-TTY stdout) `[OBSERVED]`

Running an unknown subcommand with output piped prints:

> "config" isn't a Claude Code command, so this would have started a session.
> Claude Code stopped because output isn't going to a terminal and this folder
> isn't trusted, so no prompt could ask you to trust it. Nothing from this
> folder ran.

Lesson for fdx: **explicit, complete sentences**; refuse safely instead of
guessing; state what did *not* happen.

## CLI verb inventory `[OBSERVED]` (from `claude --help`)

Top-level flags of interest for fdx parity: `--model`, `--permission-mode
(acceptEdits|auto|bypassPermissions|manual|dontAsk|plan)`, `--resume`,
`--continue`, `--agents`, `--allowed-tools/--disallowed-tools`,
`--add-dir`, `-n/--name`, `--effort`, `--bg/--background`, `--bare`,
`--safe-mode`, `--restricted`, `--session-id`, `--output-format`,
`--input-format`, `--dangerously-skip-permissions`, `--tmux` (worktree panes),
`-w/--worktree`, `--ax-screen-reader`.

Subcommands: `agents`, `attach`, `auth`, `auto-mode`, `doctor`, `install`,
`logs`, `mcp`, `plugin`, `purge`, `respawn`, `rm`, `setup-token`, `stop|kill`,
`ultrareview`, `update`, `accept-program`, `gateway`, `import`, plus
session-attach verbs with `<id|name>` arguments and fuzzy name matching
("Part of the session name works too") `[OBSERVED]`.

## Session management verbs (fdx-relevant subset)

`[DOCS]`+`[OBSERVED]` — background sessions (`--bg` prints an id; `claude
agents` lists them; `attach` reopens in the terminal; `logs <id>` prints
recent terminal output; `stop|kill <id>` stops keeping the conversation;
`rm <id>` deletes the worktree but keeps the conversation; `respawn`
restarts at the current version). This maps 1:1 onto fdx's
`fdx session create/attach/stop/kill/restart/inspect` design — fdx's Phase 2
runtime already matches this interaction shape.

## What fdx must copy (summary)

1. Conversation-first layout with a bottom prompt and hint footer.
2. `/` command menu with filtering, descriptions, argument hints, mouse-free
   navigation; commands recognized only at message start.
3. `!` shell mode, `@` mentions, `#` memory, paste chips.
4. Readline-style editing + vim mode + history search (Ctrl+R).
5. Numbered permission prompts with allow-once / allow-always / deny.
6. Tool-call blocks with expand/collapse and completion markers.
7. State-driven spinner that always stops when work stops.
8. Theme tokens incl. diff colors and subagent colors.
9. `/clear` (session), `/compact` (context), `/model`, `/resume`, `/rewind`,
   `/context`, `/status` semantics.
10. Everything must degrade to non-ANSI terminals (screen-reader/`--ax` mode).
