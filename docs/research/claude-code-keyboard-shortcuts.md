# Claude Code Keyboard Shortcuts — fdx Research

Source: official interactive-mode reference `[DOCS]` (v2.1.353 docs),
cross-checked with `--help` flags `[OBSERVED]`. fdx mapping column added.

## General controls (verbatim + fdx mapping)

| Claude Code | Behavior | fdx (Phase 4) | Class |
| --- | --- | --- | --- |
| Ctrl+C | Interrupt running op; if idle: 1st press clears input, 2nd exits | same semantics | Exact |
| Ctrl+D | Exit; 1st press shows confirm hint, 2nd within 800 ms exits; with text in input deletes char after cursor | same | Exact |
| Ctrl+G / Ctrl+X Ctrl+E | Open prompt in $EDITOR | fdx: Ctrl+G = Agents Hub (pre-existing, kept); Ctrl+X Ctrl+E = **Unsupported** (no external editor dependency) | Adapted |
| Ctrl+L | Force full redraw | same (`term_clear_screen`) | Exact |
| Ctrl+O | Toggle transcript viewer (tool detail; expands collapsed lines; timestamps + model per assistant msg) | same — new transcript overlay | Exact |
| Ctrl+R | Reverse search history (inline or dialog in fullscreen; Ctrl+S cycles scope session/project/all; Tab/Esc accept; Enter accept+run; Ctrl+C restore) | same inline behavior | Exact |
| Ctrl+V / Alt+V | Paste image from clipboard → `[Image #N]` chip | chip only; attachment passthrough depends on provider | Adapted |
| Ctrl+B | Background running tasks (Bash/agents); tmux users press twice | same — backgrounds current tool run via session IPC | Equivalent |
| Ctrl+T | Toggle task checklist in status area | same — toggles fdx task board strip | Equivalent |
| Ctrl+S | Stash/restore prompt (incl. mode + paste chips) | same | Exact |
| Ctrl+Z | Suspend process (Unix) | same | Exact |
| Left/Right in dialogs | Cycle dialog tabs | permission dialog tabs | Equivalent |
| Tab | Accept autocomplete; on permission prompt opens comment field | same | Exact |
| Up/Down (or Ctrl+P/N) | Cursor within wrapped/multiline first, then history; Up takes back queued messages | same (multi-row aware) | Exact |
| Esc | Interrupt Claude/tool mid-turn (work kept); closes dialogs; on permission prompt = decline; deselects footer items | same | Exact |
| Esc Esc | Input has text → clear draft (saved to history, Up recalls); input empty → rewind menu | same | Exact |
| Ctrl+Enter / Ctrl+X Ctrl+S | Send queued messages now | same (Ctrl+X Ctrl+S in all terminals) | Exact |
| Shift+Tab | Cycle permission modes default→acceptEdits→plan→bypassPermissions(→auto); on file prompt closes comment / selects session-allow; at plan approval approves plan | fdx: cycles fdx agent modes manual→auto-accept-edits→plan→bypass | Adapted |
| Alt/Option+P | Switch model without clearing prompt | same (model picker overlay) | Exact |
| Alt/Option+T | Toggle extended thinking | fdx: toggle provider reasoning if supported; else status notice | Adapted |
| Alt/Option+O | Toggle fast mode | **Unsupported** (provider-specific) | N/A |
| `?` on empty input | Toggle shortcut help panel | same | Exact |

## Text editing (readline semantics) `[DOCS]`

Ctrl+A/E line start/end (current logical line in multiline) · Ctrl+K delete
to end (kill ring) · Ctrl+U delete to line start (kill ring) · Ctrl+W delete
previous whitespace-run (kill ring) · Ctrl+Y paste last kill · Alt+Y cycle
kill history · Alt+B/F word motion · Alt+D delete to word end ·
Ctrl+_ undo last input edit.

fdx: all of the above implemented on the existing `Editor` with a kill ring
(Phase 4). Alt-combos require the terminal to send Alt-as-ESC prefixes; fdx
parses ESC-prefixed keys.

## Multiline (see mentions doc)

`\`+Enter, Ctrl+J, Alt+Enter, Shift+Enter (terminal dependent), bracketed
paste.

## Transcript viewer shortcuts `[DOCS]`

`?` help panel (fullscreen) · `{`/`}` jump prev/next user prompt · Ctrl+E
toggle show-all (classic) · `[` dump conversation to native scrollback · `v`
open in $EDITOR · `q`/Ctrl+C/Esc exit.

fdx transcript overlay implements: scroll, `?` help, `{`/`}`, q/Esc/Ctrl+C
exit; `[` and `v` **Unsupported** in phase 4 (documented).

## Vim mode `[DOCS]` (fdx: P2 backlog)

Modes INSERT/NORMAL/VISUAL; `Esc`/`Ctrl+[` to NORMAL; hjkl/w/e/b/0/$/^/gg/G
motions; f/F/t/T/{char} jumps; `;%` repeats; x/r/dd/D/dw/dgg/cw/cc/C/s/S/
yy/p/P/>>/<</J/u/. operators; text objects iw/aw/i"/i(/…; `v`/`V` visual;
Enter in INSERT submits. fdx keeps its own editor; vim layer marked
**Adapted/backlog**.

## Command history semantics `[DOCS]`

- Per working directory; `/clear` starts a new session (history lists new
  session first); duplicate consecutive prompts record once; recalled pasted
  chips resend full content; `!`-expansion disabled by default.
- Ctrl+C-cleared drafts: Up restores (10 most recent, session-scoped).

## fdx keys preserved (fdx-specific, intentionally kept)

Ctrl+G Agents Hub (multi-session core) · N/D/Q in hub · P/R/S/F in the team
panel · A/R in change review. These extend rather than replace CC keys; no
CC shortcut is shadowed except Ctrl+G (CC uses Ctrl+G for external editor,
fdx repurposes — documented in the compatibility matrix as **Adapted**).
