# Mouse interaction

fdx enables SGR mouse reporting and parses wheel events (`K_WHEELUP` /
`K_WHEELDOWN`) plus left-button presses (`K_MOUSE`, cell coordinates in
`Key.cp`). Claude Code 2.1.336 also runs with SGR mouse enabled
(`mouse_sgr_flag=1` in the pane); a raw sequence injected into its agents view
produced no visible row-selection change, so fdx keeps explicit, testable
routing instead of imitating an unobservable state.

## Routing

| surface | single click | double click |
| --- | --- | --- |
| notice toast | dismiss and open its target session | same |
| Agents Hub row | select the row (refreshes the details pane) | open the session |
| approval option | select the option | confirm it (same as Enter) |
| popup / menu / picker row (commands, files, mentions, models, themes) | select the row | accept it (same as Enter/Tab) |
| task manager row | select the row | run the row action (`x`: stop/confirm) |
| conversation tool row | toggle its expanded detail | same |
| conversation link | copy the link (OSC52, or the yank register) | same |

Wheel events scroll the conversation, transcript, hub list and other lists
that already handle `K_WHEELUP`/`K_WHEELDOWN`.

Rows are recorded by the renderer (`HubRow.screen_y`, `App.appr_opt_y`,
`App.popup_hit_*`, `App.tasks_hit_*`) so the input path never duplicates layout
logic. Double clicks use a 500 ms window on the same row
(`ux_is_double_click`), and row lookup is `ux_hit_row` / `ux_hit_target`; all
are unit-tested in `test_ux`.

## Conversation transcript

`conv_build_lines` keeps returning the same borrowed line array, but now also
maintains parallel maps (`conv_line_msg`, `conv_line_link`) for the lines it
flattens. The renderer records the row each line landed on, so a click never
duplicates layout logic. Clicking a tool row flips that message's
`force_expand` override (the global transcript mode is untouched); clicking a
link copies it with OSC52 after an http(s)/mailto scheme check
(`ux_link_scheme_allowed`) - fdx never launches a browser or another program
from a click. Wheel scrolling is unchanged.

Copying always stores the link in an internal yank register (paste it with
Alt+L in the prompt). OSC52 is used only when the clipboard is enabled
(`[ui] clipboard`, `FDX_CLIPBOARD=0` opts out) and the terminal can take it
(`FDX_OSC52=0/1`, else the `TERM` guess in `term_osc52_enabled`); otherwise the
notice says the link was saved to the register. The notice names the scheme:
`copied https link`.

## Copying blocks

`Alt+C` copies the block being viewed: in the task manager the selected row,
in an approval the dialog text (or the plan itself), in the help overlay what
it shows, in the transcript viewer the visible transcript, and otherwise the
newest copyable conversation message (expanded tool detail, diff, error text,
agent text or code fence). Panes other than the conversation record their text
in `App.pane_copy` while drawing, so the copy path never re-implements their
layout. Copies go into a bounded ring (up to eight
entries, most recent first; an identical text is moved to the front instead of
duplicated). `Alt+L` pastes the next ring entry and cycles through them;
`Alt+Shift+L` clears the ring. Pasting targets the prompt, the inline history
search and the hub/rename prompts. Both follow the same policy as link
copying: OSC52 when the clipboard is enabled and supported, always the
internal yank register, with a kind-aware notice (`copied diff`, `pasted
https link`, `error saved to the yank register (clipboard off)`). No external
program is launched.

## Visual selection

`Alt+V` starts a selection over the current copyable text (the flattened
conversation, or the recorded text of the help/transcript/task/approval pane).
The footer switches to `VISUAL · N chars` with the keys:

| key | effect |
| --- | --- |
| `h`/`l` or ←/→ | extend by one character |
| `j`/`k` or ↓/↑ | extend by one line |
| `w` / `b` | extend by one word |
| `y` | copy the selection into the yank ring (kind `selection`) |
| `a` | append the selection to the active prompt |
| `s` | search the buffer for the next occurrence of the selection |
| `r` | enter a bounded POSIX regex (prefilled with the selection); Enter searches |
| `n` / `N` | next / previous regex match |
| `A` | select the whole buffer |
| `R` | replace prompt (needs a regex): Enter replaces one, Tab all |
| `u` / Ctrl+R | undo / redo a selection edit (bounded stack) |
| `U` / `L` / `T` | uppercase / lowercase / title case |
| `W` | trim surrounding whitespace |
| `O` / `D` | sort lines / sort and drop duplicates |
| `(` `[` `{` `"` `'` | surround every range with the matching pair |
| `P` | custom pair: type it (e.g. `<>`) and press Enter |
| `>` / `<` | indent / outdent every selected line |
| `#` | toggle a line comment on every selected line |
| Ctrl+D | duplicate the selection (or its line) |
| Ctrl+K / Ctrl+J | move the selected lines up / down |
| `J` | join lines |
| `S` | split the line at the cursor |
| `e` | trim trailing whitespace |
| `t` / `V` | tabs → spaces / spaces → tabs (`[ui] tab_width`, default 4) |
| `F` | normalize line endings (CRLF→LF, or LF→CRLF when already LF) |
| `B` | collapse runs of blank lines |
| Esc | cancel |
| any other key | leaves visual mode |

Mouse and keyboard share one selection:

- **Press-drag-release:** holding and dragging starts a selection anchored at
  the press cell and extends it to the pointer, mapped through the same
  recorded row layout as normal click routing. Dragging within one row of the
  top/bottom edge auto-scrolls the conversation. Release keeps the selection
  so `y` (or Esc) still applies.
- **Double click** selects the word under the pointer; **triple click** selects
  the whole line (500 ms window on the same row).
- **Several ranges:** `g` adds the next occurrence of the primary selection,
  `G` adds every occurrence, Alt+click adds the word under the pointer,
  Alt+↑/↓ adds a cursor on the line above/below at the same column and width,
  and `x` drops the most recently added range. The set is bounded to eight and
  deduped. The action bar shows the count, and copy, append and transforms
  apply to every range (edits run last-to-first so the offsets stay valid).
  The undo stack still restores the buffer and the primary range.
- Keyboard extension (`h/j/k/l`, arrows, `w/b`) and the yank-ring copy are
  unchanged. The footer action bar lists the keys while a selection is active,
  and the regex match count once a pattern has run. Replacement is literal,
  stays inside the selected range, previews the match count in the action bar,
  and edits only the selection buffer (use `y` to copy it or `a` to append it);
  Surround, indent, comment, the line operations (duplicate, move, join,
  split) and the whitespace operations (trailing trim, tabs/spaces, line
  endings, blank-line collapse) apply to every range with stable offsets and
  are each one undo step. `u` walks a bounded (16-entry) undo stack and Ctrl+R
  redoes; a new edit
  clears the redo stack and a new selection resets the history, while the
  saved selection range is restored with each step. Transforms (case, trim, sort,
  sort+dedupe) edit the same selection buffer, each as one undo step, and the
  action bar lists their keys. Regexes are bounded
  (128-byte pattern, 256 matches, the already-capped buffer) and compiled with
  POSIX extended syntax; an invalid pattern is reported instead of matching
  nothing silently.

Copying follows the usual policy (OSC52 when enabled and supported, always
the internal yank register) and the selection is not highlighted on screen -
the footer shows its length.

## Not routed

- **Task drawer:** there is no TUI task drawer; it exists only in the web app.

## Terminal limits

Terminals report button presses and wheel events only - there is no hover or
pointer-motion stream, so hover states cannot exist. Click coordinates are
1-based on the wire and converted to 0-based cells when parsed.
