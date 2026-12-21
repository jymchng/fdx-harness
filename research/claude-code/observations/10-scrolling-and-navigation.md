# 10 - Scrolling and navigation

## Agents view

- `alt+↑/↓` is advertised to jump between groups; `ctrl+f` to find.
- With an empty list nothing scrolls, so no scrollbar, offset hint or
  smooth-scroll behaviour could be observed.
- The slash menu is windowed: it shows as many rows as fit and reports the
  remainder with `↓ N more` (16+50, 9+57, 6+59 at 100x32, 60x20, 40x16).
  When Down moved the selection inside the window the list did not jump;
  the exact scroll trigger (selection past the last row) was not captured.
- `Esc` closes the menu; `Esc Esc` clears the input.

## Conversation

UNKNOWN. No authenticated conversation was available, so paging,
follow mode, scroll hints and mouse behaviour could not be observed.

## fdx side (own conventions)

fdx keeps a follow model with no auto-jump while reading, PgUp/PgDn, an
`↑ N lines above · End = latest` hint when scrolled, and a transcript
viewer on Ctrl+O. `tests/visual/golden/18-scrolled-conversation.txt` pins
the scrolled screen.
