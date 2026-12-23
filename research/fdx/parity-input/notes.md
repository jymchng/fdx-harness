# Claude Code vim-mode study (FDX parity ED)

- Date: 2026-12-23
- Claude Code: 2.1.336
- Terminal: tmux 3.5a, unique socket, 80x24
- No secrets or environment dumps were captured. `Editor mode` was restored to
  `normal` after the study.

## Entry point

`/vim` is **not** a command in this build:

```
● Unknown command: /vim
```

Editor mode lives in `/config`:

```
⌕ Editor mode
❯ Editor mode  ‹ vim ›
```

The row is an inline choice (`normal` / `vim`), auto-saved immediately.

## Modes and visible indicators

| Mode | Indicator | Observed |
| --- | --- | --- |
| insert | `-- INSERT --` in the footer | typing inserts text |
| normal | no mode word | `0 x u dw yw p` act as commands |
| visual | `-- VISUAL --` in the footer | entered with `v` |

Cursor shape could not be observed: tmux reported an empty `#{cursor_shape}`
with `#{cursor_flag}` = 1, so shape changes are not captured in the pane text.
No claim is made about block vs bar cursors.

## Keys exercised

Starting from the line `hello world`:

- `Esc` -> normal mode.
- `0` -> start of line; `x` deleted `h` (`ello world`).
- `u` -> restored `hello world`.
- `0 dw` -> `world`.
- `0 yw p` -> `wworldorld` (operator + motion + put).
- `i X` -> insert mode inserted `X` at the cursor.
- `v` -> `-- VISUAL --`.

The visible footer is the reliable indicator; selection highlighting is
rendered with reverse video and is not represented in the captured text.

## Search and popups

- In **normal** mode `/` opened the prompt-history search:
  `Search prompts · everywhere`, `⌕ <query>`,
  `ctrl+s to change scope · Esc i / for commands · Esc to cancel`.
- In **insert** mode a `/` in the middle of text was inserted literally.
  At an empty prompt the normal command menu still applies.
- `Esc` cancels the search and returns to the prior mode.

## Comparison with fdx

fdx's single-line editor is Emacs/readline-style:

- `Ctrl+K/U/W/Y`, `Alt+B/F/D`, `Ctrl+_` undo, history search `Ctrl+R`.
- No vim mode state, no normal/visual mode, no vim motions or operators.
- `[` / `v` transcript actions are separate, and `/vim` is not a command.

## Highest-value subset chosen

Implement a small vim layer in the editor:

- `Esc` -> normal, `i`/`a` -> insert, `v` -> visual indicator.
- Motions `h l 0 $ w b`.
- `x`, `dd`/`dw`, `yy`/`yw`, `p`, `u`.
- `/` in normal mode keeps its fdx meaning (command/history surface), so the
  vim layer never steals the slash commands.
- `/vim on|off` toggles the mode and the footer shows `-- INSERT --`,
  `-- NORMAL --` or `-- VISUAL --`.

Visual-range operators are intentionally out of the first subset; the mode
indicator and motions are in place for a follow-up.

## Round 2

Added after the first subset:

- Counts before motions/operators: `3w`, `2dd`, `2x`, `3p`, `2u`.
- `r<c>` replaces the character under the cursor (count replaces several).
- `c` uses the same motion vocabulary as `d` and enters insert mode
  (`cw`, `cc`, `c$`).
- `o` / `O` open a line below/above and enter insert mode.
- `gg` goes to the start and `G` to the last character.
- Visual polish: `v` is charwise, `V` is linewise (`-- VISUAL LINE --`),
  `o` swaps the ends, and `d`/`y` honor the selection kind.

Still intentionally simple: no `/`-based vim search (the fdx slash
surface keeps its own meaning).

## Round 3

- Registers `"a`-`"z` keep their own text and linewise flag; `"+` and `"*`
  alias the shared kill ring (clipboard ring).
- `.` repeats the last simple change: `x`, `r<c>`, `d` + motion and `p`.
- Text objects after `d`/`y`/`c`: `iw`, `aw`, `i"`/`a"`, `i'`/`a'`, `` i` ``/`` a` ``,
  `i(`/`a(`, `i[`/`a[`, `i{`/`a{` (and `ib`/`iB` aliases).
- Named-register deletes still update the kill ring, so the clipboard path
  and undo stack stay consistent.
- Not yet: numbered/special registers beyond `+`/`*`, macro recording,
  `.` repeat of insert/visual changes, and `/` vim search.
