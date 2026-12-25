# Claude Code first screen

Reference: Claude Code v2.1.336 in tmux, fresh main UI at 100x32.
Capture: `startup/first-screen-*.txt`, `captures/24-main-ready-100x32.txt`.

## 100x32 (OBSERVED)

```
 ▐▛███▛█   Claude Code v2.1.336
▝▜██████▀  Opus 5.5 · API Usage Billing
 ▝▝   ▝▝   ~/fdx

▎ Auto mode is now Claude Code's default permission mode.
▎ Auto mode lets Claude handle permission prompts automatically. ...
▎ https://code.claude.com/docs/en/permission-modes
...
                                                                                ◐ medium · /effort
────────────────────────────────────────────────────────────────────────────────────────────────────
❯ Try "how does <filepath> work?"
────────────────────────────────────────────────────────────────────────────────────────────────────
  ⏵⏵ auto mode on (shift+tab to cycle) · ← for agents
```

Measured structure:

- Header art occupies 3 rows with left margins 1/0/1; the second line
  carries the model, billing mode and project path separated by ` · `.
- A startup notice is rendered in a `▎` (U+258E) gutter, wrapped at width-2.
- The model/effort line `◐ medium · /effort` is right-aligned just above the
  input rule, 2 columns from the right.
- Input zone: full-width `─` rule, `❯ ` prompt + rotating placeholder,
  full-width rule.
- Footer: mode pill first, then context hints (`· ← for agents`).

## Responsive (OBSERVED)

| size | header |
|---|---|
| 100x32 | 3-row logo, project on its own row |
| 80x24 | 3-row logo |
| 60x20 | 3-row logo, no margin changes |
| 40x16 | logo shifted: `Claude Code v2.1.336` starts at column 11; model/path wrap to 3 rows |

The input zone and footer are always kept at the bottom.

## What changes after the first prompt (OBSERVED)

- The header is part of the scrollback: after content, `❯ hello` is the top
  row and the logo/notice are gone.
- The `◐ medium · /effort` line also disappears once the transcript fills.
- The input rules, input line and footer stay fixed.
- The placeholder is randomized per launch (`Try "..."` variants).

## fdx comparison

fdx keeps a fixed 1-row header (`✻ fdx · session-... ✓`) above the viewport
instead of scrolling it away. fdx's input is `❯ ` with the `◐ medium · /effort` line above it until a
turn has ended. It has no startup notice gutter.
The input rules and bottom-anchored footer were added in this delivery and
match the reference geometry.
