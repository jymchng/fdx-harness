# Claude Code input reference

Reference: Claude Code v2.1.336, 100x32 unless noted.
Evidence: `research/claude-code/interactions/input/`.

## Geometry

- Prompt `❯ ` at column 0; one space after the glyph.
- Text starts at column 2; every continuation row is indented 2 columns.
- Wrap width = pane width; at 100 columns each row holds 98 characters.
- The input sits between two full-width `─` rules; the footer is below.

## Growth and scrolling (OBSERVED)

- One newline adds one input row; the top rule moves up while the bottom
  rule stays fixed.
- The input grows to **11 content rows** at 100x32, then stops growing.
- When capped, the top rule becomes `── ↑ N more ──` and the bottom can
  show `↓ N more`; N updates as the cursor moves out of the window.
- Moving the cursor inside the multiline buffer scrolls the input, keeping
  the cursor row pinned while indicators change.
- PageUp/PageDown scroll the transcript, not the input.

## Editing semantics (OBSERVED)

- Standard readline motions (see keyboard reference).
- `Ctrl+U` on a wrapped line removed only the last display row; on a
  single-line input it cleared the line. `Ctrl+Y` restored all of it.
- History: Up/Down recalls prompts, including prompts from earlier sessions
  in the same project directory. While browsing, the rule above the input
  reads `─── History N/M ───` (N counts from the oldest, M is the total) and
  updates on every Up/Down.
- `Esc` arms a clear; a second `Esc` clears the entire buffer. On empty
  input, a fast double Esc opens Rewind.
- `Ctrl+J` inserts a newline. `Shift+Enter` acted as Enter in tmux without
  extended-key support.
- Submitted content moves into the transcript as `❯ <text>` and the input
  clears.

## Special syntax

| trigger | observed |
|---|---|
| `/` | command menu (fuzzy, includes description matches) |
| `@` | mention menu after ~2 s indexing; `+` files/directories (skills are paths), `*` agents, `◇` MCP topics |
| `?` (empty input) | help panel |
| `Esc Esc` | clear / rewind |

Paste was studied later (round AF, `research/fdx/parity-input/`):
bracketed paste is inline up to 800 chars / 3 lines, then becomes a
`[Pasted text #N]` / `[Pasted text #N +K lines]` chip with ids from 1; with a
menu open it feeds the active token and during Ctrl+R it becomes the search
query. Image paste and URL/file special-casing were not exercised.

## fdx comparison

fdx's editor matches the reference on multiline growth (11 content rows at
100x32, capped by the height budget), `↑ N more` / `↓ N more` rule
indicators, 2-column continuation indent, history, kill ring, undo and
paste chips. `Ctrl+U`/`Ctrl+K` are scoped to the current logical line like
the reference (readline); the reference's wrapped-row `Ctrl+U` quirk (only
the last display row is removed) is not copied. fdx's prompt is `> ` by
product convention (the reference uses `❯`). fdx has a Rewind menu on
double-Esc, same as the reference.

Evidence for this comparison: `research/fdx/parity-input/` (real tmux
captures of both clients).

