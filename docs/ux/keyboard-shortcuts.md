# fdx UX — Keyboard Shortcuts

Primary source: official interactive-mode reference (fetched live this
session) `[DOCS]`; `claude --help` cross-check `[OBSERVED]`. fdx column
verified against `src/app.c` / `src/input.c` / `src/term.c` and covered by
`test_ux` + PTY smoke + visual screens `[FDX]`.

Which keys are the same as in Claude Code is kept in
[parity.md](parity.md#keyboard); where the two differ, that table is right.

Class legend: **Exact** = same behavior · **Equivalent** = same function,
minor difference · **Adapted** = fdx-architecture variant ·
**Unsupported** = not implemented (documented, roadmap-tracked) · **N/A**.

## General controls

| Key | Claude Code `[DOCS]` | fdx `[FDX]` | Class |
| --- | --- | --- | --- |
| Ctrl+C | interrupt running op; idle: 1st clears input, 2nd exits | same 3-stage (interrupt → clear → exit w/ hint) | Exact |
| Ctrl+D | exit; 1st press shows confirm hint, 2nd within 800 ms exits; with text: forward-delete char | same | Exact |
| Ctrl+L | force full redraw | same (`term_clear_screen`) | Exact |
| Ctrl+O | toggle transcript viewer (tool detail; expands collapsed; timestamps + model per message) | same overlay (scroll, `?`, `{`/`}`, q/Esc/Ctrl+C exit) | Exact |
| Ctrl+R | reverse search history (browser: Up/Ctrl+R older, Down newer, Ctrl+S scope everywhere/session/project) | inline search: re-filter from newest, Up/Ctrl+R older, Down newer, Enter/Tab use, Esc restore, Ctrl+S cycles the same scope labels | Equivalent |
| Ctrl+V / Alt+V | paste clipboard image → `[Image #N]` chip | the same with `wl-paste`, `xclip` or `osascript`; without them it names the package. Alt+V starts a selection | Equivalent |
| Ctrl+B, Ctrl+X Ctrl+B | background running tasks (tmux users press twice) | the running command or the wait for a subagent goes to the background, the turn goes on; `/tasks`, then `b`, shows the command | Exact |
| Ctrl+T | toggle task checklist in status area | the same: up to five tasks under the conversation, kept open for the next start; `/todos` shows all, `/tasks` is the board of agents | Exact |
| Ctrl+S | stash/restore prompt (incl. mode + pastes) | stash text | Equivalent |
| Ctrl+Z | suspend process (Unix) | same | Exact |
| Ctrl+G / Ctrl+X Ctrl+E | open prompt in `$EDITOR` | the draft in `$VISUAL`/`$EDITOR` (fallback `vi`); in the hub the task for a new session | Exact |
| Left on an empty prompt | agent view | Agents Hub; asks for a second press within 2 s of a deletion or of a walk through the history. Right does the same | Equivalent |
| Left/Right in dialogs | cycle dialog tabs | permission dialog tabs | Equivalent |
| Tab | accept autocomplete; on permission prompt opens comment field | same | Exact |
| Up/Down (Ctrl+P/N) | cursor in wrapped/multiline first, then history; Up takes back queued messages | same (multi-row aware, column kept; history persists per project directory) | Exact |
| Esc | interrupt mid-turn (work kept); close dialogs; on permission prompt = No; deselect footer items | same | Exact |
| Esc Esc | clear draft (saved to history, Up recalls); empty input → rewind menu | same (rewind menu P2) | Equivalent |
| Ctrl+Enter / Ctrl+X Ctrl+S | send queued messages now | what runs goes to the background and the model reads them in this turn; an answer that is being written ends. Ctrl+Enter needs a terminal that reports it | Exact |
| Ctrl+X Enter | queue the draft, also while a suggestion is marked | same | Exact |
| Ctrl+X Ctrl+K | stop the background subagents, twice within 3 s | same | Exact |
| Shift+Tab | cycle permission modes default→acceptEdits→plan→bypass(→auto); on file prompts closes comment / session-allow; approves plan | cycles manual→accept-edits→plan→auto (destructive ops always prompt) | Adapted |
| Alt+T / Option+T | thinking on / off | the same for the session; says so where a model always thinks | Equivalent |
| Shift+Up / Shift+Down, Ctrl+X then `=` / `-` | effort level | next level up or down, this session only | Equivalent |
| Alt+P / Option+P | switch model without clearing prompt | model picker overlay | Equivalent |
| Alt+O / Option+O | toggle fast mode | unsupported (provider-specific) | Unsupported |
| `?` on empty input | toggle shortcut help panel | same | Exact |
| `!` / `/` / `@` / `#` / `:` | mode prefixes | same (see input spec; `:` emoji shortcodes P3) | Exact/Pending |

## Text editing `[DOCS]` → `[FDX]`

Ctrl+A/E (logical-line) Exact · Ctrl+K/U/W kill ring Exact · Ctrl+Y yank
Exact · Alt+Y yank-pop cycles the kill ring (wraps; unit-tested)
Equivalent · Alt+B/F/D word ops Exact ·
Ctrl+_ undo Exact · word-boundary rules (punctuation vs whitespace split)
Exact (unit-tested).

## Multiline `[DOCS]` → `[FDX]`

`\`+Enter Exact · Ctrl+J Exact · Alt+Enter Exact (ESC-prefixed parse) ·
Shift+Enter terminal-dependent Exact (same constraint) · paste mode Exact.

## Transcript viewer keys `[DOCS]` → `[FDX]`

`?` help Equivalent · `{`/`}` jump prev/next user prompt Exact · Ctrl+E
show-all Equivalent (fdx expands all detail in overlay) · `[` dump to
native scrollback Equivalent (dumps the expanded transcript on the normal screen, Enter returns) ·
`v` open in $EDITOR Equivalent (read-only view) · `q`/Ctrl+C/Esc exit Exact.

## keybindings.json `[DOCS]` → `[FDX]`

`~/.claude/keybindings.json` (or in `$CLAUDE_CONFIG_DIR`) changes keys, in the
form Claude Code documents. `/keybindings` makes and opens it; a change counts at
once. A project has no such file.

```json
{
  "bindings": [
    { "context": "Chat",
      "bindings": { "ctrl+e": "chat:externalEditor", "ctrl+s": null,
                    "ctrl+k ctrl+s": "chat:stash", "meta+g": "command:compact" } }
  ]
}
```

- `null` unbinds a key. A chord keeps its first key until every chord with that
  prefix is unbound, and waits 3 seconds for the next key.
- A binding wins over the default keys. Between two bindings of the same key the
  one of the narrower context counts, `Global` last. An action counts only where it
  can do something.
- Ctrl+C, D, M, I, H and `[` cannot be bound. Mistakes are named in the log.
- Actions for things fdx does not have leave the key as it is.
- A full-page scroll moves as far as a page key does.

The older table in `settings.json` still works, for the actions `hub`,
`transcript`, `search`, `model`, `tasks` and `paste_yank`:

```json
{ "keybindings": { "hub": "ctrl+g", "paste_yank": "alt+l" } }
```

## fdx-specific keys `[DEVIATION]`

`Ctrl+N`, `Alt+P/T/D/A/S/J/K` in the hub ·
`P`/`R`/`S`/`F` in the team panel · `A`/`R` in change review · digits
`1-3` in permission prompts (reference also numbers options `[DOCS]`).

## Context sensitivity (mission §13) `[FDX]`

The same key changes meaning by context — implemented and tested:
`Esc` (interrupt vs close dialog vs decline permission vs clear draft vs
deselect), `Tab` (autocomplete vs comment field vs pill close),
`Up/Down` (cursor vs history vs popup selection vs queued recall),
`Enter` (submit vs accept selection vs confirm permission vs run
reverse-search match), `?` (insert char vs help overlay), digits (insert
vs select permission option).

## Known deviations `[DEVIATION]`

1. Fast mode (`Alt+O`) — provider-specific, N/A to fdx's
   provider-independent runtime.
2. Vim editing mode exists (`/vim`), with a part of the documented keys.
