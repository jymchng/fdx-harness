# Menu captures (Claude Code v2.1.336, lab instance `cc-input-lab`)

Plain captures are `tmux capture-pane -p`; the matching `*.raw.txt` files are ANSI captures
(`tmux capture-pane -p -e`). Each section header records the exact keys sent, the tmux cursor
position (0-based) and the pane size. All captures at 100x32 unless stated.

## 01-slash-menu.txt (+ 01-slash-menu.raw.txt)
Empty input.

| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| `/` | slash menu opens above the input; list starts `/add-dir` (selected `❯`), `/advisor`, `/auto-mode-setup`, `/autocompact`, `/background`, ...; 5 items visible, menu scrolls | 3,29 | OBSERVED |
| `Down` #1 | selection moves to `/advisor` | 3,29 | OBSERVED |
| `Down` #2 | selection `/auto-mode-setup` | 3,29 | OBSERVED |
| `Down` #3 | selection `/autocompact`; list scrolled by one (`/advisor` is now top visible) | 3,29 | OBSERVED |
| `mo` | filter: `/model` selected (currently Opus 5.5), then `/mobile`, `/auto-mode-setup`, `/memory`, `/update-config` (fuzzy match, also matches words in descriptions) | 5,29 | OBSERVED |
| `zzz` | no matches: menu replaced by `No commands match "/mozzz"` | 8,29 | OBSERVED |
| `Escape` | menu closed; the text `/mozzz` stays in the input (and the no-match message remained visible in this capture) | 8,29 | OBSERVED |

No command was executed. The raw capture was taken with the unfiltered menu open.

## 02-mentions.txt (+ 02-mentions.raw.txt)
| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| `@` | mention menu appears **after ~2 s** (file indexing): list of cwd entries with `+ ` prefix, dirs with trailing `/` (`bin/`, `src/`, `fdx-session`, `config/`, `MANIFEST.txt`, ...) | 3,29 | OBSERVED |
| `to` | filters: `src/agent/tools.h`, `tools.d`, `tools.c`, `tools.o`, ... | 6,29 | OBSERVED |
| `Down` #1 | selection scrolls list | 6,29 | OBSERVED |
| `Down` #2 | selection scrolls (`tools/` appears at top) | 5,29 | OBSERVED |
| `Escape` | menu closed, text `@to` kept | 5,29 | OBSERVED |

Earlier attempt with a 0.4 s wait showed no menu at all - the menu needs the file scan time.
The raw capture was taken with the unfiltered `@` menu open.

## 03-help.txt (+ 03-help.raw.txt)
| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| `?` (empty input) | toggles the footer keybinding help panel (columns: `! for shell mode`, `/ for commands`, `@ for file paths`, `/btw for side question`, `esc esc to clear input`, `shift+tab to cycle modes`, `ctrl+o to see full transcript`, `ctrl+t to toggle tasks`, `backslash (\) then enter for newline`, `ctrl+x =/- to change effort`, `ctrl+shift+_ to undo`, `ctrl+z to suspend`, `ctrl+v to paste images`, `alt+p to switch model`, `ctrl+s to stash prompt`, `ctrl+g to edit in $EDITOR`, `/keybindings to customize`, ...) | 2,23 | OBSERVED |
| `?` again | help panel closes, normal footer returns | 2,29 | OBSERVED |

## 04-model-selector.txt
| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| `/model` | menu filters to `/model` (Switch model, currently Opus 5.5) and `/effort` | 8,29 | OBSERVED |
| `Enter` | opens `Select model` dialog: 1. Default (recommended) ✔, 2. Opus, 3. Fable, 4. Sonnet, 5. Haiku, with prices; footer `s to use this session only · Enter to save · Esc to cancel` | 2,21 | OBSERVED |
| `Down` #1 | selection to Opus | 2,22 | OBSERVED |
| `Down` #2 | selection to Fable | 2,23 | OBSERVED |
| `Escape` #1 | dialog cancelled; transcript shows `❯ /model` / `⎿ Kept model as Opus 5.5 (default)`; input empty. Model unchanged. | 2,29 | OBSERVED |
| `Escape` #2 | no visible change | 2,29 | OBSERVED |

## 05-theme-selector.txt
| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| `/theme` | slash menu filters to `/theme` | 7,29 | OBSERVED |
| `Enter` | opens `Theme` dialog: `Auto (match terminal)` selected ✔, Dark/Light mode, colorblind variants, ANSI-only variants, `New custom theme…`; live diff preview (`Syntax theme: Monokai Extended (ctrl+t to disable)`); footer `Enter to select · Esc to cancel` | 2,14 | OBSERVED |
| `Escape` | dialog cancelled, back to input | 2,29 | OBSERVED |

Theme was not changed.

## 06-resize-with-slash-menu.txt
Slash menu open (`/` typed), then the window was resized with
`tmux resize-window -t cc-input-lab -x W -y H`.

| Step | Pane | Effect observed | Cursor | Tag |
|---|---|---|---|---|
| `/` typed, before resize | 100x32 | menu open, 5+ items visible | 3,29 | OBSERVED |
| resize to 80x24 | 80x24 | separators 80 cols; menu shows 3 items; descriptions wrap (`Add a working directory` fits, `.advisor` desc wraps to 2 rows) | 3,21 | OBSERVED |
| resize to 60x20 | 60x20 | separators 60 cols; transcript text re-wraps; menu still 3 items with wrapped descriptions | 3,17 | OBSERVED |
| resize back to 100x32 | 100x32 | full layout restored; menu still open, more items visible again | 3,29 | OBSERVED |

The first section in the file (`type /`) is the pre-resize baseline; the section originally
labelled `resize to 80x24` was renamed `baseline before resize (still 100x32)` because it was
captured before the resize command took effect.

## General notes / anomalies
- The menu is anchored to the input and grows upward, overlapping the transcript; it is capped
  by available screen space and scrolls internally as the selection moves.
- In the mention capture, `@` needed ~2 s before the menu appeared (file indexing).
- `Escape` closes a menu but keeps the typed text; `Escape` on an empty input (twice, quickly)
  opens the Rewind menu (see input/notes.md, 08-escape-behavior.txt).
- Raw ANSI captures were taken for 01-slash-menu, 02-mentions and 03-help.
