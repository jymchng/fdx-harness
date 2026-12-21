# Input-editing captures (Claude Code v2.1.336, lab instance `cc-input-lab`)

All captures are plain `tmux capture-pane -p` output taken from the single tmux session
`cc-input-lab` at 100x32 unless a section header says otherwise. Each section header in the
`.txt` files records: label, exact keys sent, tmux cursor position (`cursor_x,cursor_y`,
0-based), and pane size. Cursor coordinates below are 0-based as reported by tmux; the input
prompt row is y=29 when the input is a single row.

History context: this project directory (`/data/home/fdx`) had prior prompts in Claude Code's
input history from earlier sessions ("SLOW"), so Up/Down history is not limited to prompts sent
in this session.

## 01-editing-basics.txt
Sequential single keys, starting from an empty input.

| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| `h` | inserted | 3,29 | OBSERVED |
| `i` | inserted | 4,29 | OBSERVED |
| `!` | inserted | 5,29 | OBSERVED |
| `BSpace` (Backspace) | deleted `!` | 4,29 | OBSERVED |
| `xyz` | appended | 7,29 | OBSERVED |
| `Left` | no text change, cursor left | 6,29 | OBSERVED |
| `Left` | cursor left | 5,29 | OBSERVED |
| `DC` (Delete) | deleted char under cursor (`y`): `hixyz` -> `hixz` | 5,29 | OBSERVED |
| `Right` | cursor right | 6,29 | OBSERVED |
| `Home` | cursor to start of text | 2,29 | OBSERVED |
| `End` | cursor to end | 6,29 | OBSERVED |
| `C-a` (Ctrl+A) | same as Home | 2,29 | OBSERVED |
| `C-e` (Ctrl+E) | same as End | 6,29 | OBSERVED |
| `C-w` (Ctrl+W) | deleted whole word `hixz`, input empty, placeholder shown | 2,29 | OBSERVED |
| `C-u` (Ctrl+U) | no visible change (input already empty) | 2,29 | OBSERVED |
| `C-k` (Ctrl+K) | no visible change (input already empty) | 2,29 | OBSERVED |
| `keep` | inserted | 6,29 | OBSERVED |
| `C-l` (Ctrl+L) | no visible change in captured screen content | 6,29 | OBSERVED |
| `Tab` | consumed, no completion / no text change for plain text | 6,29 | OBSERVED |
| `Escape` | text kept, right-aligned hint `esc again to clear` appears above input | 6,29 | OBSERVED |

Note: the `◐ medium · /effort` pill seen on the initial empty screen was not present in any of
these captures; whether it is tied to an empty input is UNKNOWN (not tested systematically).

## 02-editing-more-and-history.txt
Continues with the text left from 01 (`keep`).

| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| `alpha beta gamma` | appended: `keepalpha beta gamma` | 22,29 | OBSERVED |
| `C-w` | deleted the word `gamma` -> `keepalpha beta` | 17,29 | OBSERVED |
| `C-u` | cleared the whole (single) line, placeholder shown | 2,29 | OBSERVED |
| `kill me now` | inserted | 13,29 | OBSERVED |
| `Home` | cursor to start | 2,29 | OBSERVED |
| `C-k` | killed to end of line, input empty | 2,29 | OBSERVED |
| `Escape` | hint `esc again to clear` (nothing to clear) | 2,29 | OBSERVED |
| `Escape` | no visible change | 2,29 | OBSERVED |
| `history probe` | inserted | 15,29 | OBSERVED |
| `Enter` | submitted: user message added to transcript, input cleared | 2,29 | OBSERVED |

## 03-history-and-newlines.txt
After the `history probe` prompt was answered by the mock API.

| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| `Up` | recalled `history probe` into input | 15,29 | OBSERVED |
| `Up` | recalled older `SLOW` (from prior-session history) | 6,29 | OBSERVED |
| `Down` | back to `history probe` | 2,29 (cursor reported at line start; text not measured per-char) | OBSERVED |
| `Down` | empty input | 2,29 | OBSERVED |
| `line1` | inserted | 7,29 | OBSERVED |
| `C-j` (Ctrl+J) | inserted a newline; input becomes 2-row box, second row empty | 2,29 (second row) | OBSERVED |
| `line2` | inserted on second row | 7,29 | OBSERVED |
| `S-Enter` (Shift+Enter via tmux) | **submitted the prompt** (message sent, reply streamed, footer showed `esc to interrupt`), i.e. it acted as Enter in this terminal/tmux setup, no newline | 2,29 | OBSERVED |
| `line3` | typed while the reply streamed; accepted into input (queued) | 7,29 | OBSERVED |

## 04-multiline.txt
Eight-line input built with `line-1` .. `line-8`, `Ctrl+J` between each line
(`C-u` first cleared the leftover single-line `line3`). Each capture shows the input box one row
taller than the previous one. Final input: 8 visible rows.

## 05-multiline-growth.txt
Fresh input `A1` .. `A16`, one per line (`Ctrl+J` between). Border line numbers are in each
section header (`border_rows`, 1-based capture lines). Result:
- input grows 1 row per newline: top border moves 29 -> 28 -> ... -> 19 while the bottom border stays 31;
- at 11 content rows the input is capped (top border row 19) and the top border turns into
  `─── ↑ N more ───` (N grows with hidden lines: `↑ 5 more` at 16 lines). Pane 100x32.

## 06-multiline-scroll.txt
16-line input, cursor at the last line (`A16`, cursor 5,29).

| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| (none) | baseline, `↑ 5 more` | 5,29 | OBSERVED |
| `Up` | cursor to previous input line (not history) | 5,28 | OBSERVED |
| `Up` | again | 5,27 | OBSERVED |
| `Down` | one line down | 5,28 | OBSERVED |
| `C-p` | same as Up (line up) | 5,27 | OBSERVED |
| `C-n` | same as Down | 5,28 | OBSERVED |
| `PPage` (PageUp) | scrolled the **conversation transcript**, input unchanged | 5,28 | OBSERVED |
| `NPage` (PageDown) | scrolled transcript back | 5,28 | OBSERVED |
| `Home` | cursor to start of current line | 2,28 | OBSERVED |
| `End` | cursor to end of current line | 5,28 | OBSERVED |

## 07-multiline-internal-scroll.txt
`Up` pressed 11 times from the last line of the 16-line input. Once the cursor passes the top
visible row the input view scrolls: `↑ 5 more` shrinks (`↑ 4 more` + new bottom `↓ 1 more`,
`↑ 3 more`/`↓ 2 more`, ...) until `↓ 5 more` with no top indicator. The cursor row stays pinned at
the top content row (y=24) while scrolling. Tag: OBSERVED.

## 08-escape-behavior.txt
Note: at the start the input still held the A1..A16 buffer from 05/06/07, so `abc` was appended to
the current line rather than typed into a fresh input; the Escape semantics below are still valid.

| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| `abc` | appended to current line | 7,22 | OBSERVED |
| `Escape` #1 | hint `esc again to clear`, text kept | 7,22 | OBSERVED |
| `Escape` #2 | cleared the **entire** multiline buffer (input back to 1 empty row) | 2,29 | OBSERVED |
| `Escape` #3 | no visible change | 2,29 | OBSERVED |
| `m1`, `C-j`, `m2` | two-line input | 4,29 | OBSERVED |
| `Escape` #1 (multiline) | hint, text kept | 4,29 | OBSERVED |
| `Escape` #2 | whole buffer cleared | 2,29 | OBSERVED |
| `Escape` #3 | no visible change | 2,29 | OBSERVED |
| `Escape Escape` (two keys in one send) on empty input | opened the **Rewind** menu (`Restore the code and/or conversation...`, `Enter to continue · Esc to cancel`) | 2,27 | OBSERVED |

Anomaly: double-Escape opens Rewind on an empty input, but a spaced second Escape did not always
trigger it in these captures (timing-dependent). Exact timing threshold is UNKNOWN; the menu
itself was captured and then cancelled with Escape.

## 09-long-line-wrapping.txt
Typed 100 `x`, 200 `y`, 60 `z` (360 chars total).

| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| 100 `x` | wraps after 98 chars, continuation rows indented 2 cols | 98,29 | OBSERVED |
| 200 `y` | continues wrapping, 98 chars per display row | 98,29 (reported) | OBSERVED |
| 60 `z` | 4 display rows total for 360 chars (98+98+98+66) | 68,32 | OBSERVED |

Wrap width = pane width; each row holds 98 chars because of the 2-column prompt/continuation
gutter.

## 10-modes-shifttab.txt
`Shift+Tab` (`BTab`) pressed 6 times, footer captured after each. 4-state cycle:

1. baseline: `⏵⏵ auto mode on (shift+tab to cycle)`
2. `BTab` #1: `⏸ manual mode on · ? for shortcuts`
3. `BTab` #2: `⏵⏵ accept edits on (shift+tab to cycle)`
4. `BTab` #3: `⏸ plan mode on (shift+tab to cycle)`
5. `BTab` #4: back to `⏵⏵ auto mode on ...`
6. #5/#6 repeat the same order (manual, accept edits)

Tag: OBSERVED. The input pill itself did not change shape in these captures; only the footer
text/prefix changed. The session was returned to auto mode afterwards with two more `BTab`.

## 11-ctrl-u-wrapped-and-ctrl-y.txt
Typed 250 `w` chars (3 display rows).

| Keys sent | Effect observed | Cursor after | Tag |
|---|---|---|---|
| 250 `w` | 3 rows (98+98+54) | 60,29 (reported) | OBSERVED |
| `C-u` | removed only the **last display row** (52 chars), leaving 2 full rows - not the whole logical line | 60,29 (reported; likely stale) | OBSERVED |
| `C-y` | restored all 250 chars (hint `ctrl+y to paste deleted text`) | 60,29 (reported) | OBSERVED |

Note: on a single-line input `C-u` kills the whole line (02); on a wrapped line only the current
display row was removed. Cursor coordinates after these operations may be stale because the TUI
hides the terminal cursor; treat them as UNKNOWN-accuracy.
