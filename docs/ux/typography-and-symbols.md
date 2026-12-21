# fdx UX — Typography, Symbols and Visual Language

Tags: `[OBSERVED]` · `[DOCS]` · `[INFERRED]` · `[FDX]` · `[DEVIATION]`.

## Symbol inventory

Symbols used by the reference (from official docs and screen captures
community-wide) and fdx's adoption status:

| Symbol | Reference meaning | fdx usage |
| --- | --- | --- |
| `✻` | brand glyph / spinner / banner | header brand, welcome banner, static spinner `[FDX]` |
| `⏺` | assistant turn marker + tool-call bullet | agent messages + tool blocks `[FDX]` `[DOCS]` |
| `⎿` | tool result continuation / nested detail | tool detail lines (indent 2) `[FDX]` `[DOCS]` |
| `✓` | success / completion marker | tool completion + header status `[FDX]` `[DOCS]` |
| `✗` | failure marker | tool failure + header status `[FDX]` `[DOCS]` |
| `·` | dim bullet / separator | system notices, separators, spinner frame `[FDX]` |
| `❯` / `›` | selection indicator | pickers, permission card, command menu `[FDX]` |
| `⏵⏵` | accept-edits mode pill | mode pill `[FDX]` `[DOCS]` |
| `⏸` | plan mode pill | mode pill `[FDX]` `[DOCS]` |
| `⏵⏵⏵` | bypass pill | mode pill `[FDX]` `[DOCS]` |
| `╭ ╮ ╰ ╯ ─ │` | box borders (permission card) | permission/diff/approval cards `[FDX]` |
| `↑ ↓` | scroll/selection hints | scroll hint row, menus `[FDX]` |
| `+N` | extra-match count badge | command ghost completion `[FDX]` `[DOCS]` |

`[INFERRED]` The reference's spinner frame glyph set could not be read
from the v2.1.353 binary (no plain UTF-8 literals for the spinner; only
`spinnerVerbs`/`spinnerTips` identifiers are recoverable). fdx uses the
widely documented set `· ✢ ✳ ✿ ❀` (animated) with static `✻` — carried as
an explicit `[ASSUMPTION]` in `animation-specification.md`.

## Typography rules `[FDX]`

- **Bold**: message prefixes (`⏺`, `> `), markers (`✓`/`✗`), tool headers,
  brand glyph.
- **Dim**: tool result detail, hints, timestamps, collapse notes, footer
  hints, separators.
- **Wrapping**: display-width aware (UTF-8/CJK safe via `text.c`), word
  wrap for prose; continuation indent 2 spaces under `⏺`/`>` prefixes;
  ellipsize single over-long tool detail lines.
- **Blank line** between messages; tool detail lines tightly grouped under
  their `⏺` header.
- No emoji in UI chrome; the reference's emoji shortcodes (`:name:`) are
  input-level (P3 in fdx).

## Color system

Reference tokens (official terminal-config docs) `[DOCS]`: `claude`,
`claudeShimmer`, `text`, `inverseText`, `inactive`, `subtle`, `suggestion`,
`permission`, `remember`, `success`, `error`, `warning`, `merged`,
`promptBorder`, `planMode`, `autoAccept`, `bashBorder`, `ide`, `fastMode`,
`effortUltra`, `diffAdded`, `diffRemoved`, `diffAddedDimmed`,
`diffRemovedDimmed`, `diffAddedWord`, `diffRemovedWord`,
`userMessageBackground`, `selectionBg`, shimmer variants, 8
`<color>_FOR_SUBAGENTS_ONLY`, 7 `rainbow_*` + shimmers. Six built-in
themes: `dark`, `light`, `dark-daltonized`, `light-daltonized`,
`dark-ansi`, `light-ansi` `[DOCS]`.

fdx slot system (`UxColorSlot`, `src/ux.c`) `[FDX]`:

| fdx slot | Used for | CC token analogue |
| --- | --- | --- |
| `UXC_TEXT` | default foreground | `text` |
| `UXC_DIM` | hints/secondary | `inactive`/`subtle` |
| `UXC_ACCENT` | spinner, assistant marker, brand | `claude` |
| `UXC_SUCCESS` | ✓ markers | `success` |
| `UXC_ERROR` | ✗/errors | `error` |
| `UXC_WARNING` | warnings | `warning` |
| `UXC_PERMISSION` | permission card border | `permission` |
| `UXC_PLAN` | plan mode accents | `planMode` |
| `UXC_MENTION` | file mentions, autocomplete | `suggestion` |

fdx ships the same six theme names with ANSI-16 palettes (dark/light ×
daltonized × ansi) and degrades to no-color under `NO_COLOR` or non-tty
`[FDX]` — mirroring the reference's ansi theme variants and its
screen-reader/no-decoration mode `[DOCS]`.

`[DEVIATION]` fdx palettes are ANSI-16 (portable across terminals); the
reference defaults to truecolor token values with ansi variants as
fallback. Custom JSON theme files are P3.

## Markdown-lite in agent text `[FDX]`

- `` `code` `` spans: dim/accent styling.
- `**bold**`: bold attribute.
- Bullet lists render as-is (the agent emits `- ` / `1. ` text).
- Code blocks keep literal text with a dim left rail (full syntax
  highlighting is P2; the reference toggles it with Ctrl+T inside
  `/theme` `[DOCS]`).

## Diff presentation `[FDX]`

- Line-level `+`/`-` coloring (added green / removed red) in the change
  review screen and edit tool blocks.
- Word-level highlight and dimmed-after-reject variants: P2/P3 (tokens
  documented here for the roadmap).
- The permission card shows the edit target + reason text before the diff
  appears (matches the reference's approval-first flow `[DOCS]`).

## Consistency rule (§4.1) `[FDX]`

Every screen draws from the same slots/symbols — verified by golden
frames: the permission card, pickers, help overlay and transcript all use
`❯/›` selection, dim hints, accent selection color, and identical box
drawing.
