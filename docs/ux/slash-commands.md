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
  the classic ghost + menu pair: the top prefix match is ghosted even when
  the prefix is ambiguous, followed by `+N` for the other matches `[FDX]`.
- Up to six skills can chain in one message; `/status`, `/tasks`,
  `/usage`-class commands run immediately without interrupting a running
  turn `[DOCS]`.
- Unknown command: the reference keeps `No commands match "/<typed>"` in
  the menu and, on Enter, silently clears the input `[OBSERVED]`
  (`research/fdx/parity-slash/claude/19-zzz-enter.txt`). fdx deliberately
  deviates: it keeps the menu open and dispatch answers
  `Unknown command '<cmd>' — try /help.` (`fdx/19-zzz-enter.txt`), because a
  typo should not disappear without feedback `[FDX]`.
- Menu filtering ranks one pass over every row: command-name prefix first,
  then a name or alias substring, then the rest of the row, then the
  description. Description matches are kept even when a name match exists
  (the reference behaves the same way) `[OBSERVED]`+`[FDX]`.
- Enter on a token that already is an exact command name or alias runs the
  command immediately instead of accepting the selected menu row; otherwise
  Enter accepts the row `[OBSERVED]`+`[FDX]`.
- The menu is the reference's fixed 5-row scrolling window with the
  selection kept visible (no `↑/↓` badge, as in the reference), and the base
  order is alphabetical; scored filtering reorders matches within it
  `[OBSERVED]`+`[FDX]`.

## fdx command registry (verbatim, `UX_COMMANDS`) `[FDX]`

Visible commands (menu order):

```
/help        Show help and available commands
/keybindings Show keyboard shortcuts
/clear       Clear conversation and start fresh
/compact [focus]         Summarize the model history and keep the summary + recent turns
/context [all]           Show what fills the context window
/model [name]            Show or switch the AI model
/config [key=val]        Settings panel, profile picker, export/import
/status      Show session and runtime status
/theme [name]            Change the color theme
/permissions Show permission rules and mode
/agents      Open the Agents Hub
/tasks       Show the agent task board
/files       List project files
/diff        Review working-tree changes
/memory      Memory files and notes: list, open, auto memory on or off
/rename <name>           Rename this session
/resume [id|name]        Open an earlier conversation, or the picker
/rewind      Go back to a prompt: code, conversation, or a summary
/plan [open|task]        Turn plan mode on, or open the plan in the editor
/branch [name]           Go on in a copy of this conversation
/fork [prompt]           Start a copy of this conversation in the background
/export [file]           Export the conversation to a file
/doctor      Check runtime and configuration health
/sandbox [mode]          Keep the commands of the agent inside the project
/hooks       View configured hooks
/exit        Exit fdx (sessions keep running)
/heapdump    (hidden — runs when typed in full; CC parity)
```

Argument hints render in the menu's left column exactly as shown above
(`[focus]`, `[name]`, `[key=val]`, `<name>`, `[file]`) `[FDX]`. After Tab
accepts a command, the input shows the hint dim after two spaces
(`/rename  [<name>]`), matching the reference's post-completion hint
`[OBSERVED]`.

## Aliases `[FDX]`

Claude Code alias names are accepted and dispatch as their target. The menu
shows them next to the target (`/clear (reset)`) and matches them while
filtering (`/res` finds `/clear (reset)`) `[OBSERVED]`; `/help` appends
`(also …)` to the target's line.

| Alias | Target |
| --- | --- |
| `/reset`, `/new` | `/clear` |
| `/continue` | `/resume` |
| `/quit` | `/exit` |
| `/settings` | `/config` |
| `/checkup` | `/doctor` |
| `/allowed-tools` | `/permissions` |
| `/list-agents`, `/peers` | `/agents` |

## Reference command ↔ fdx disposition (condensed) `[DOCS]`+`[FDX]`

| Reference command | fdx disposition | Class |
| --- | --- | --- |
| `/help` `/keybindings` `/compact` `/config` `/model` `/status` `/exit` `/permissions` `/theme` (`/color`) `/rename` `/export` `/doctor` `/memory` `/tasks` `/agents` `/diff` `/changelog` `/copy` `/background` `/goal` `/subtask` `/btw` | implemented (fdx semantics, CC names/UX) | Exact/Equivalent |
| `/add-dir <path>` | adds a folder to the session, `/add-dir remove <path>` takes it back; see [permission-dialogs.md](permission-dialogs.md#added-folders) | Equivalent |
| `/cd <path>` | supported by the session runtime (project root switching) | Equivalent |
| `/vim [on\|off]` | editor vim layer: counts, `r/c/o/O/gg/G`, char/line visual with `o` swap, registers (`"a`-`"z`, `"+`/`"*`), `.` repeat, text objects (`iw`, `aw`, `i"`, `a(`, …), motions, `x`, `dd`/`dw`, `yy`/`yw`, `p`, `u`, `i`/`a` | Equivalent (subset) |
| `/clear [name]`, `/resume [id\|name]` | a new conversation as a new session, and the way back ([details](claude-code-session-lifecycle.md#a-new-conversation)) | Equivalent |
| `/context [all]` | a grid of the context window with a glyph and a colour for each part, and hints where tool results, instruction files or MCP tools take much of it; `all` lists every tool, file and result. Counts are estimates | Equivalent |
| `/goal [<condition>\|clear]` | works on, turn after turn, until another model says that the condition holds, cannot hold, or names a limit that is reached. Without an argument: time, turns, tokens and the last answer. It judges by the conversation alone, so name a check ("`npm test` exits 0"). An error you have to mend clears the goal; after others fdx tries three more times. While a subagent or a command runs in the background it is not judged; after 30 minutes (`CLAUDE_CODE_GOAL_CHECKIN_MINUTES`) fdx asks the model how that is. It comes back with `--resume`, and works as `fdx -p "/goal ..."`. Not in a folder you do not trust and not with `disableAllHooks` | Equivalent |
| `/autocompact [auto\|<tokens>]` | the size of the context at which fdx compacts by itself, from 100k on (`200000`, `500k`, `1M`, `200` = 200k); saved for the model under `modelSettings`. `on`, `off`, a percentage and the dialog are fdx's own | Equivalent |
| `/rewind`, `/undo` | menu of your prompts: restore code, conversation or both, or summarize from there or up to there; also Esc twice on an empty input ([details](claude-code-session-lifecycle.md#going-back-to-a-prompt)) | Equivalent (a file changed outside of fdx is left alone) |
| `/plan [open\|task]` | turns plan mode on; a task starts at once, also when the mode was on already. `/plan open` opens the plan presented last in `$VISUAL`/`$EDITOR`; a changed plan comes back as a draft in the prompt | Equivalent (no plan file) |
| `/branch [name]` | goes on in a copy of the conversation; the original stays in `/resume` ([details](claude-code-session-lifecycle.md#copies-of-a-conversation)) | Equivalent |
| `/fork [prompt]` | a copy as a session in the background: with a prompt it begins, without one it waits | Equivalent (no worktree of its own) |
| `:emoji:` shortcodes | curated set expanded in agent input (`ux_emoji_expand`); typing `:smi` opens a filtered glyph popup (Tab/Enter complete, Esc cancels), searchable by name/glyph/category with recent-first grouping; unknown codes stay literal | Equivalent |
| `/usage` `/cost` `/login` `/logout` `/upgrade` `/teleport` `/remote-control` `/mobile` `/fast` | Anthropic-account / provider-specific — no fdx equivalent (provider-independent runtime) | N/A |
| `/effort [level\|auto\|status]` | how much the model thinks: a choice of its levels, saved for the model or (`s`, and always `max`) for the session ([details](cli-reference.md#thinking-and-effort)) | Equivalent, no `ultracode` |
| `/sandbox [auto-allow\|regular\|off\|strict\|retry\|status]` | the sandbox for commands: without a word a list to choose from; saved in `.fdx/settings.local.json`, running sessions follow (README, "Sandbox for commands") | Equivalent, one list instead of tabs |
| `/loop [<interval>] [<prompt>]` | sends the prompt again and again, between turns, for at most 30 days; the session does it, while a window is attached or after `/background`; closing the window stops it, a resume brings it back. The interval can stand first (`5m`) or last (`every 2 hours`) and becomes the nearest one that cron can say. Without one the model says after each iteration when the next runs, 1 minute to 1 hour later, or stops; Esc on an empty prompt ends such a loop while it waits. Without a prompt: `.claude/loop.md` (of a trusted project), `~/.claude/loop.md`, or a built-in maintenance prompt. `/loop stop` ends all, `/tasks` then `b` shows them. `CLAUDE_CODE_LOOP_KEEPALIVE=1`: one more iteration after 20 minutes when nothing was scheduled; `CLAUDE_CODE_DISABLE_CRON=1`: none of this | Exact |
| `/output-style [style]` | lists the output styles or switches to one, from the next message on; also a row in `/config` ([details](output-styles.md)) | Equivalent |
| `/hooks` | read-only listing of the hooks configured in settings.json (see `docs/ux/hooks-reference.md`) | Exact |
| `/install-github-app` `/ide` `/mcp` `/chrome` | integrations fdx does not have | N/A |
| `/code-review` (`/review`) `/security-review` `/simplify` `/verify` `/run` `/fewer-permission-prompts` `/debug` | skills that come with fdx, in its own words ([details](skills-reference.md#skills-that-come-with-fdx)) | Equivalent, no `ultra` review in the cloud |
| `/focus` `/recap` `/insights` `/export`-class reporting | `/export` implemented; reporting extras P3 | Partial |
| `/todos` `/keybindings` `/fork` `/branch` `/notifications` `/bug` `/import` `/reload-*` | not implemented; tracked in roadmap with notes (`/list-agents`, `/peers` and other CC aliases resolve to their fdx target) | Unsupported |

`[FDX]` fdx additionally registers session-runtime commands the reference
gains from its background-session CLI: `/files` —
invoked with the same slash UX.

## Command execution semantics `[FDX]`

- Commands execute real operations through the TUI→session IPC or the
  runtime manager (no simulated success): `/model` switches the
  provider-runtime model (persisted), `/theme` switches + persists the
  palette, `/export` writes a file, `/doctor` probes the runtime dir,
  sockets and config, `/context` reports the session's live context
  breakdown (system prompt, memory files, tool declarations, history,
  prompt-cache usage and window), `/compact` asks the model for a summary of
  the oldest turns, keeps the newest complete turns and the summary (viewable
  with Ctrl+O), `/clear` also empties the model's history, `/memory` lists the loaded
  memory files and the session notes, `/exit` detaches while sessions keep
  running.
- When fdx does not implement a reference command it is simply not in the
  registry (typing it yields the unknown-command error) — the interface
  never pretends an unsupported command succeeded.

## Testing `[FDX]`

`test_ux`: registry lookup, alias resolution, argument hints, hidden-command
visibility, prefix/substring filtering, ghost completion + `+N` count
(including the ambiguous-prefix ghost), help alias text. `test_skills`:
command files (`.fdx/commands/*.md`), `$ARGUMENTS`/`$N` interpolation and the
argument fallback. PTY smoke: `/help` output, `/status` panel, `/model`
picker. Visual screens 11 (command autocomplete), 13 (model selector), 14
(help view), 08 (status panel area). Real terminal captures of the reference
menu are in `research/fdx/parity-slash/`.
