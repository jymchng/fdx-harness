# fdx Implementation Roadmap (Claude Code UX parity)

> History: a note of a finished stage (December 2026). What fdx does today: [parity.md](../ux/parity.md).

Plan executed in this delivery (Phase 4) + forward backlog. Each shipped
phase keeps the repo buildable and testable (mission rule).

## Phase 4a — P0 core experience (shipped)

| Item | Files | Notes |
| --- | --- | --- |
| UX layer: command registry w/ args+availability, autocomplete filter, permission model, spinner/verb state machine, theme presets | `src/ux.h` `src/ux.c` (new) | single source of CC-parity behavior |
| Status row: `✻ <verb>… (esc to interrupt · Ns · ↑ tokens)` state-driven | `src/render.c` | verbs from session/tool state |
| Tool blocks `⏺ Tool(args)` + `⎿` detail, `✓/✗` + elapsed, collapse >6 lines, ×N grouping | `src/conversation.c` | display-only; runtime untouched |
| Slash commands: help clear compact config context model status exit agents tasks permissions theme rename resume export doctor memory diff | `src/app.c` via registry | fdx semantics, CC names |
| Command popup: desc + arg hint columns, count badge `+N`, ghost-Tab behavior | `src/render.c` `src/app.c` | |
| Ctrl+C 3-stage (interrupt → clear → exit w/ hint) | `src/app.c` | |
| Esc interrupt; Esc-Esc clears draft to history | `src/app.c` | |
| Footer: `? for shortcuts · cwd · model` + session id | `src/render.c` | |
| Header `✻` banner + tips | `src/render.c` | |

## Phase 4b — P1 interaction fidelity (shipped)

| Item | Files |
| --- | --- |
| Permission prompt: numbered options, Tab comment field, Esc=decline, Shift+Tab mode cycle | `src/app.c` `src/render.c` |
| `!` shell mode (runs via session tool runtime, output to conversation) | `src/app.c` |
| `#` note mode (session memory) | `src/app.c` |
| Ctrl+O transcript overlay (scroll, `?`, `{`/`}`, q/Esc exit) | `src/render.c` `src/app.c` |
| Ctrl+R inline reverse search (Tab/Esc accept, Enter run, Ctrl+C cancel) | `src/app.c` `src/input.c` |
| Kill ring: Ctrl+K/U/W/Y + Alt+B/F/D + punct-vs-space word rules | `src/input.c` |
| Up/Down: multi-row cursor first, then history | `src/app.c` |
| Model picker overlay (↑↓, Enter, Esc) via `/model` & Alt+P | `src/app.c` `src/render.c` |
| Paste chip thresholds 800 chars/3 lines (aligned) | `src/app.c` |
| Ctrl+D exit w/ 800 ms confirm; Ctrl+L redraw; Ctrl+S stash | `src/app.c` |

## Phase 4c — P2 visual fidelity (shipped)

| Item | Files |
| --- | --- |
| Spinner frames `· ✢ ✳ ✿ ❀` + static `✻` fallback; stops with work (tested) | `src/ux.c` `src/conversation.c` |
| Verbs: Thinking/Reading/Editing/Running by tool state | `src/ux.c` |
| Theme presets: dark/light + daltonized + ANSI variants; NO_COLOR degrade | `src/ux.c` `src/render.c` |
| Markdown-lite: `code`, **bold** styling in agent text | `src/conversation.c` |
| Help overlay (`?`): grouped shortcut list | `src/render.c` |
| Task strip (Ctrl+T) + `/tasks` | `src/app.c` `src/render.c` |
| `/context` grid | `src/app.c` `src/render.c` |

## Phase 5 — P3 backlog (not in this delivery; designs below)

1. **Vim mode**: reuse `Editor`; INSERT/NORMAL/VISUAL FSM in `input.c`;
   `editorMode` config; `jj` remap; Enter submits in INSERT.
2. **Checkpointing `/rewind`**: snapshot conversation + worktree diff at
   each user turn in the session process (SQLite, namespaced); Esc-Esc
   opens picker; restore = revert changes + truncate conversation after
   checkpoint.
3. **Fullscreen renderer**: alternate-screen cell renderer with internal
   scroll + mouse (SGR 1006); `/tui` toggle; `[` dump to scrollback.
4. **Custom keybindings**: TOML `keybindings` table → action map; ship
   `/keybindings` opening the file.
5. **Mouse**: click to position in fullscreen; hover highlight in menus.
6. **Emoji shortcodes**: `:name:` table + suggestions.
7. **Custom themes from files**: `~/.config/fdx/themes/*.json`.
8. **Background session `logs` command**: tail session log via UDS.

## Verification per phase

- `make` must stay warning-clean (C17, -Wall -Wextra -Wshadow).
- `make test` — 17 existing suites + new `test_ux` (command registry,
  autocomplete, permission model, spinner state machine, paste threshold,
  word ops, history search, collapse/grouping).
- `make smoke` — PTY end-to-end: hub → create → send → tool block renders
  with `⎿` + completion marker; `/help` overlay; Ctrl+O transcript.
- Visual: `tests/visual/` golden-frame captures at 80×24 / 100×30 / 120×40
  (see `docs/TESTING.md`).
