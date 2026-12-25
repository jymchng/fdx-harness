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
| Ctrl+B | background running tasks (tmux users press twice) | back to the Agents Hub, the session keeps running; does not send a running command to the background | Adapted |
| Ctrl+T | toggle task checklist in status area | the same: up to five tasks under the conversation, kept open for the next start; `/todos` shows all, `/tasks` is the board of agents | Exact |
| Ctrl+S | stash/restore prompt (incl. mode + pastes) | stash text | Equivalent |
| Ctrl+Z | suspend process (Unix) | same | Exact |
| Ctrl+G / Ctrl+X Ctrl+E | open prompt in `$EDITOR` | Ctrl+G = Agents Hub (fdx multi-session core, kept); Ctrl+X Ctrl+E opens the draft in `$VISUAL`/`$EDITOR` (fallback `vi`) | Adapted |
| Left/Right in dialogs | cycle dialog tabs | permission dialog tabs | Equivalent |
| Tab | accept autocomplete; on permission prompt opens comment field | same | Exact |
| Up/Down (Ctrl+P/N) | cursor in wrapped/multiline first, then history; Up takes back queued messages | same (multi-row aware, column kept; history persists per project directory) | Exact |
| Esc | interrupt mid-turn (work kept); close dialogs; on permission prompt = No; deselect footer items | same | Exact |
| Esc Esc | clear draft (saved to history, Up recalls); empty input → rewind menu | same (rewind menu P2) | Equivalent |
| Ctrl+Enter / Ctrl+X Ctrl+S | send queued messages now | Ctrl+X prefix binds only Ctrl+E (external editor); queued messages reach the model after its current step (tool calls), without interrupting it | Adapted |
| Shift+Tab | cycle permission modes default→acceptEdits→plan→bypass(→auto); on file prompts closes comment / session-allow; approves plan | cycles manual→accept-edits→plan→auto (destructive ops always prompt) | Adapted |
| Alt+T / Option+T | thinking on / off | the same for the session; says so where a model always thinks | Equivalent |
| Shift+Up / Shift+Down, Ctrl+X then `=` / `-` | effort level | next level up or down, this session only | Equivalent |
| Alt+P / Option+P | switch model without clearing prompt | model picker overlay | Equivalent |
| Alt+T / Option+T | toggle extended thinking | no key in the conversation; in the hub: trusted directories | Unsupported |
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

## User keybindings `[FDX]`

`settings.json` may remap the global actions, and a user binding wins over
the built-in key:

```json
{ "keybindings": { "hub": "ctrl+g", "transcript": "ctrl+o", "paste_yank": "alt+l" } }
```

Actions: `hub`, `transcript`, `search`, `model`, `tasks`, `paste_yank`.
Specs: `ctrl+<letter>`, `alt+<char>`, a single character, or a named key
(`esc`, `enter`, `tab`, `up`, `down`, `left`, `right`, `home`, `end`,
`pageup`, `pagedown`, `backspace`, `delete`, `space`). Unknown actions and
unparseable specs are ignored.

## fdx-specific keys (kept intentionally; nothing CC-defined is shadowed
except Ctrl+G, documented above) `[DEVIATION]`

`Ctrl+G` Agents Hub (multi-session core) · `Ctrl+N`, `Alt+P/T/D/A/S/J/K` in the hub ·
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

1. `Ctrl+G` — fdx repurposes for the Agents Hub (CC: external editor).
   The external-editor flow is on `Ctrl+X Ctrl+E` (`$VISUAL`/`$EDITOR`,
   terminal handed over and restored; the draft survives editor failure).
2. Fast mode (`Alt+O`) — provider-specific, N/A to fdx's
   provider-independent runtime.
3. Vim editing mode exists (`/vim`), with a part of the documented keys.
