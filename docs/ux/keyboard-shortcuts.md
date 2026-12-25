# Keyboard shortcuts

`?` on an empty prompt shows the keys of the screen you are on. The keys can be
changed in [keybindings.json](#keybindingsjson).

The first tables compare with Claude Code's documentation (`[DOCS]`); the keys only
fdx has stand [below](#keys-only-fdx-has). [parity.md](parity.md#keyboard) keeps the
same comparison; where the two differ, that table is right.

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
| Ctrl+B, Ctrl+X Ctrl+B | background running tasks (tmux users press twice) | the running command or the wait for a subagent goes to the background, the turn goes on; `/tasks` shows the command | Exact |
| Ctrl+T | toggle task checklist in status area | the same: up to five tasks under the conversation, kept open for the next start; `/todos` shows all | Exact |
| Ctrl+S | stash/restore prompt (incl. mode + pastes) | stash text | Equivalent |
| Ctrl+Z | suspend process (Unix) | same | Exact |
| Ctrl+G / Ctrl+X Ctrl+E | open prompt in `$EDITOR` | the draft in `$VISUAL`/`$EDITOR` (fallback `vi`); in the hub the task for a new session | Exact |
| Left on an empty prompt | agents view | the same; asks for a second press within 2 s of a deletion or of a walk through the history. Right does the same | Equivalent |
| Left/Right in dialogs | cycle dialog tabs | permission dialog tabs | Equivalent |
| Tab | accept autocomplete; on permission prompt opens comment field | same | Exact |
| Up/Down (Ctrl+P/N) | cursor in wrapped/multiline first, then history; Up takes back queued messages | same (multi-row aware, column kept; history persists per project directory). Queued messages come back one per line, ahead of the draft; a `/command` comes back alone, into an empty input | Exact |
| Esc | interrupt mid-turn (work kept); close dialogs; on permission prompt = No; deselect footer items | same | Exact |
| Esc Esc | clear draft (saved to history, Up recalls); empty input → rewind menu | same: the menu of [/rewind](claude-code-session-lifecycle.md#going-back-to-a-prompt) | Exact |
| Ctrl+Enter / Ctrl+X Ctrl+S | send queued messages now | what runs goes to the background and the model reads them in this turn; an answer that is being written ends. Ctrl+Enter needs a terminal that reports it | Exact |
| Ctrl+X Enter | queue the draft, also while a suggestion is marked | same | Exact |
| Ctrl+X Ctrl+K | stop the background subagents, twice within 3 s | same | Exact |
| Shift+Tab | cycle permission modes | manual → accept edits → plan → bypass → auto; don't ask only with `/permissions mode`, the option or a setting ([modes](mode-mapping.md)) | Adapted |
| Alt+T / Option+T | thinking on / off | the same for the session; says so where a model always thinks | Equivalent |
| Shift+Up / Shift+Down, Ctrl+X then `=` / `-` | effort level | next level up or down, this session only | Equivalent |
| Alt+P / Option+P | switch model without clearing prompt | model dialog | Equivalent |
| Alt+O / Option+O | toggle fast mode | unsupported (provider-specific) | Unsupported |
| `?` on empty input | toggle shortcut help panel | same | Exact |
| `!` / `/` / `@` / `#` / `:` | shell mode, commands, mentions, note, emoji | same ([input](input-interaction-specification.md)) | Exact |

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

## keybindings.json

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
- The page keys move by half of what is shown, `scroll:fullPageUp` and
  `scroll:fullPageDown` by all of it.
- There are actions for selected text (`selection:...`), the pickers of models,
  effort and themes, and `/diff`, too.

The older table in `settings.json` still works, for the actions `hub`,
`transcript`, `search`, `model`, `tasks` and `paste_yank`:

```json
{ "keybindings": { "hub": "ctrl+g", "paste_yank": "alt+l" } }
```

## Keys only fdx has

In a conversation:

| Key | |
| --- | --- |
| `Alt+C` | copy the block that is shown, or the selection |
| `Alt+V` | select text with the keyboard |
| `Alt+L` | paste from the texts you cut; `Alt+Shift+L` forgets them |
| `Alt+X` | dismiss the notices |

In the agents view. Any other text you type is the task for a new session:

| Key | |
| --- | --- |
| `Up`/`Down`, `Alt+Up`/`Alt+Down` | next session, next group |
| `Enter`, `Right` | open it |
| `Space` | answer without opening it |
| `Tab` | details; there `Alt+J`/`Alt+K` choose an agent, `Alt+A` starts one, `Alt+S` twice stops it |
| `Ctrl+N` | a new session |
| `Ctrl+F` | filter |
| `Ctrl+R` | rename |
| `Ctrl+X` twice | stop the session |
| `Ctrl+S` | short list or sections |
| `Alt+P` | the model for new sessions |
| `Alt+T` | trusted folders |
| `Alt+D`, `Ctrl+C` twice | leave; sessions keep running |
| `Esc` | back to the conversation |

Lists and panels:

| Where | Keys |
| --- | --- |
| Background (`/tasks`) | `Enter` shows one (a subagent's conversation, a command's output), `←` goes back, `x` stops it, `a` opens the board of agents |
| Subagents below the prompt | `↓` from the last row of the prompt goes in; `↑`/`↓` select, `Enter` opens the conversation, `x` stops one, or takes away the row of one that failed or was stopped, `Esc` goes back. With only commands in the background, `↓` then `Enter` opens `/tasks` |
| Board of agents (`/tasks`, then `a`) | `Enter` more about it, `V` its conversation, `M` a message, `R` resume, `S` stop, `A` seen, `/` search, `B` commands in the background |
| Commands in the background | `x` stop, `X` stop all shown, `s`/`a` filter by state or agent, `o` sort, `g` group, `r` refresh |
| Changes (`/diff`) | `Up`/`Down` or `k`/`j` file, `Enter` its diff, `A` accept, `R` revert, which `Ctrl+X` confirms |
| Conversations (`/resume`) | type to search, `Space` show, `Ctrl+R` rename, `Ctrl+E` archive, `Tab` agents view ([all](claude-code-session-lifecycle.md#the-list-of-past-conversations)) |
| Models (`/model`) | `Up`/`Down` or `1`-`9`, `Left`/`Right` effort, `Enter` to save, `s` (or `Ctrl+S`) for this session only |
| Question of an MCP server | `Up`/`Down` or `Tab` field, `Left`/`Right` or `Space` choose, `Enter` next, `Esc` cancel |
| Permission question | the number of an answer, `Tab` for a comment |

## One key, several meanings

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
