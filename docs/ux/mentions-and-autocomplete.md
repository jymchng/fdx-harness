# fdx UX — Mentions and Autocomplete

Sources: official docs `[DOCS]`; fdx code `src/app.c` (`app_popup_*`),
`src/ux.c`, `src/render.c` `[FDX]`; golden screens 11/12
`tests/visual/golden/` `[FDX]`.

## Trigger inventory

| Prefix | Meaning | Candidate source | fdx status |
| --- | --- | --- | --- |
| `/` (start) | command / skill | `UX_COMMANDS` registry | Exact UX |
| `/` (mid-prompt) | command completion | same | Exact (classic ghost + menu) |
| `@` | file path mention | workspace listing (git-aware) | Exact UX |
| `!` (start) | shell mode | — | Equivalent (fdx tool runtime) |
| `#` (start) | memory note | — | Adapted (session notes store) |
| `:` | emoji shortcode | emoji table | Pending (P3) |
| Ctrl+V | clipboard image chip | clipboard | Adapted (chip + provider notice) |
| bracketed paste | `[Pasted text #N +K lines]` chip | clipboard stream | Exact (thresholds 800/3) |

## Mention → context resolution (must not be decorative) `[FDX]`

A `@path` mention is resolved by the session at submit time: the file is
read through fdx's tool runtime and its content (plus path metadata)
ships with the message to the agent — the UI, the IPC payload and the
agent-visible context agree. If the path does not resolve, the agent's
tool run reports the failure visibly (visual screen 09 shows a failed
read) — the UI never fakes success.

## Command autocomplete behavior (`/`) `[DOCS]`+`[FDX]`

- Open: typing `/` at message start (or after a space mid-prompt).
- Menu rows: `› /name <arg-hint>` + right-aligned description.
- Filtering: prefix matches first (registry order), substring fallback
  (the reference's fuzzy behavior) `[DOCS]`.
- Ghost completion: single prefix match → unmatched remainder rendered
  inline; ambiguous → no ghost, menu only; extra matches → `+N` badge
  `[DOCS]` `[FDX]` (unit-tested).
- Keys: ↑↓ navigate · Tab accept/insert (open list when ambiguous) ·
  Enter accept/run · Esc close · typing continues filtering.
- Empty query + Tab (mid-prompt `/`) lists every command `[DOCS]`.

## File mention autocomplete (`@`) `[FDX]`

- Trigger: `@` typed anywhere in the input.
- Candidates: workspace files/directories (relative paths, git-aware
  listing, `src/` directories included), filtered as you type.
- Selection: ↑↓ / Tab / Enter / Esc as above; acceptance replaces the
  typed token and inserts `path` + trailing space (reference insertion
  rule `[DOCS]`).
- Preview/insertion: chip-free inline path (matches the reference's file
  mention style); context loading happens at submit (see above).
- Cross-session mentions (reference v2.1.232+ suggests live sessions
  after `@`+letter): fdx's equivalent is the Agents Hub (Ctrl+G) —
  different surface, same capability class `[DEVIATION]`.

## Paste chip behavior `[DOCS]`+`[FDX]`

- Thresholds: >800 chars or >3 lines collapse to
  `[Pasted text #N +K lines]` (exact reference format; aligned this
  session — writer, conversation renderer and submit parser all use the
  same string so history recall resends correctly).
- Editing: deleting across a chip removes it whole; Ctrl+Y restores.
- Expansion: toggling the last attachment expands a boxed preview in the
  conversation (`ctrl+o` transcript shows full content).

## Error handling `[FDX]`

- No candidates: menu closes (commands) or shows "no matches" state
  (files) — never a dead popup.
- Failed mention resolution: visible tool-failure block (screen 09), not
  a silent drop.
- Non-existent `@path` submitted: the agent's read tool fails visibly;
  the conversation shows the failure block with the error text.

## Testing `[FDX]`

`test_ux`: command filter/ghost/count cases. PTY smoke: `@README.md`
mention flows through send → tool run. Visual screens: 11 (command menu
with descriptions + hints), 12 (file mention menu), 20 (paste chip),
09 (failed mention path).
