# 12 - Responsive layout

Measured by resizing the same tmux pane and re-capturing. "yes/no" means the
element was/wasn't present in the capture.

## Agents view

| size | logo art | sections | tagline wrapping |
|---|---|---|---|
| 100x32 | yes | 3 | width-2 |
| 80x24 | yes | 3 | width-2 |
| 80x22 | yes | 3 | - |
| 80x20 | yes | 2 (Needs input, Working) | - |
| 80x19 | yes | 2 | - |
| 80x18 | yes | 2 | - |
| 70x24 | yes | 3 | - |
| 68x24 | **no** | 3 | - |
| 60x20 | no | 2 | width-2 |
| 40x16 | no | **0** | width-2 |

Derived rules (thresholds are measured brackets, not exact constants):

- Logo art is dropped between 68 and 70 columns. (69 not tested.)
- Section blocks are dropped progressively as height shrinks: 3 at
  height >= 22, 2 at 18-20, 0 at 16. (17 and 21 not tested.)
- At width 60 the header loses its 1-column margin; text starts at column 0.
- The input zone (rule, input, rule, hint) is always kept at the bottom,
  even at 40x16.
- The tagline wraps at `width - 2`, never overflowing.

## Login screen

At 100x32 the ASCII illustration is drawn; at 80x24 it is absent. The rest
of the screen (welcome line, wrapped explanation, numbered options) is
preserved. The exact threshold is UNKNOWN.

## Slash menu

Description column and visible rows adapt to the pane:

| width x height | description column | visible rows | badge |
|---|---|---|---|
| 100x32 | 37 | 16 | ↓ 50 more |
| 60x20 | 28 | 9 | ↓ 57 more |
| 40x16 | 20 | 6 | ↓ 59 more |

## fdx side (after this directive's changes)

- 100x32: full 1-row header, section headings + descriptions, task lines.
- 60x20: short brand, section heading without description, short hint row.
- 40x16: brand `✻ fdx` only, flat list, no task line, minimal hints.
- Input rules and the input row are kept at every size; the footer never
  truncates mid-hint (width-aware hint sets).
