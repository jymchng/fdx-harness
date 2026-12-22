# fdx UX — Slash Commands

Sources: official docs (commands reference + interactive mode, fetched
live this session) `[DOCS]`; `claude --help` + binary strings
`[OBSERVED]`; fdx registry `src/ux.c` / dispatch `src/app.c`
(code-verified) `[FDX]`.

## Dispatch rules (reference) `[DOCS]`

- A command is recognized **only at message start**; trailing text becomes
  its arguments.
- Typing `/` opens the menu: built-ins + bundled skills + plugin commands
  + MCP prompts. Some commands are hidden from the menu and run only when
  the full name is typed (e.g. `/heapdump`).
- Mid-prompt completion: fullscreen renderer shows a list with **no row
  highlighted** (Enter still sends as typed; Tab inserts the top match);
  classic renderer shows **ghost text** with a `+N` count. fdx implements
  the classic ghost + menu pair `[FDX]`.
- Up to six skills can chain in one message; `/status`, `/tasks`,
  `/usage`-class commands run immediately without interrupting a running
  turn `[DOCS]`.
- Unknown command: menu/trust-guard in the reference; fdx:
  `Unknown command '<cmd>' — try /help.` (no silent success) `[FDX]`.

## fdx command registry (verbatim, `UX_COMMANDS`) `[FDX]`

Visible commands (menu order):

```
/help        Show help and available commands
/clear       Clear conversation and start fresh
/compact [focus]         Clear history and keep a summary line
/context     Show context usage breakdown
/model [name]            Show or switch the AI model
/config [key=val]        Show or change settings
/status      Show session and runtime status
/theme [name]            Change the color theme
/permissions Show permission rules and mode
/agents      Open the Agents Hub
/tasks       Show the agent task board
/files       List project files
/diff        Review working-tree changes
/undo        Undo the last file change
/memory      Show session notes (# entries)
/rename <name>           Rename this session
/resume      Open the session picker
/rewind      Restore conversation/code to a checkpoint
/export [file]           Export the conversation to a file
/doctor      Check runtime and configuration health
/hooks       View configured hooks
/new         Create a new session
/exit        Exit fdx (sessions keep running)
/heapdump    (hidden — runs when typed in full; CC parity)
```

Argument hints render in the menu's left column exactly as shown above
(`[focus]`, `[name]`, `[key=val]`, `<name>`, `[file]`) `[FDX]`.

## Reference command ↔ fdx disposition (condensed) `[DOCS]`+`[FDX]`

| Reference command | fdx disposition | Class |
| --- | --- | --- |
| `/help` `/clear` `/compact` `/config` `/context` `/model` `/status` `/exit` `/permissions` `/theme` `/rename` `/resume` `/export` `/doctor` `/memory` `/tasks` `/agents` `/diff` | implemented (fdx semantics, CC names/UX) | Exact/Equivalent |
| `/add-dir <path>` `/cd <path>` | supported by the session runtime (project root switching) | Equivalent |
| `/vim` | vim editor mode — backlog | Pending (P2/P3) |
| `/rewind` | checkpoint picker over user messages: restores the conversation and (toggle) the file changes made since; also opened by fast double Esc on empty input. Code restore covers checkpoints of the running session process | Equivalent |
| `:emoji:` shortcodes | pending (P3) | Pending |
| `/usage` `/cost` `/login` `/logout` `/upgrade` `/teleport` `/remote-control` `/mobile` `/fast` `/effort` | Anthropic-account / provider-specific — no fdx equivalent (provider-independent runtime) | N/A |
| `/hooks` | read-only listing of the hooks configured in settings.json (see `docs/ux/hooks-reference.md`) | Exact |
| `/install-github-app` `/ide` `/mcp` `/plugin` `/chrome` | integrations fdx does not have | N/A |
| `/code-review` `/security-review` `/review` | fdx executes an adversarial review in its engine (`/diff` + review surface); not a bundled-skill clone | Adapted |
| `/focus` `/recap` `/insights` `/export`-class reporting | `/export` implemented; reporting extras P3 | Partial |
| `/copy [N]` `/todos` `/color` `/statusline` `/output-style` `/keybindings` `/loop` `/goal` `/btw` `/subtask` `/fork` `/branch` `/background` `/list-agents` `/notifications` `/changelog` `/bug` `/init` `/import` `/reload-*` `/autocompact` | not implemented; tracked in roadmap with notes | Unsupported |

`[FDX]` fdx additionally registers session-runtime commands the reference
gains from its background-session CLI: `/new`, `/files`, `/undo` —
invoked with the same slash UX.

## Command execution semantics `[FDX]`

- Commands execute real operations through the TUI→session IPC or the
  runtime manager (no simulated success): `/model` switches the
  provider-runtime model (persisted), `/theme` switches + persists the
  palette, `/export` writes a file, `/doctor` probes the runtime dir,
  sockets and config, `/context` computes a live breakdown, `/compact`
  trims the conversation and keeps a summary message, `/exit` detaches
  while sessions keep running.
- When fdx does not implement a reference command it is simply not in the
  registry (typing it yields the unknown-command error) — the interface
  never pretends an unsupported command succeeded.

## Testing `[FDX]`

`test_ux`: registry lookup, hidden-command visibility, prefix/substring
filtering, ghost completion + `+N` count, ambiguous-prefix behavior.
PTY smoke: `/help` output, `/status` panel, `/model` picker. Visual
screens 11 (command autocomplete), 13 (model selector), 14 (help view),
08 (status panel area).
