# fdx UX — Layout Specification

Tags: `[OBSERVED]` captured live this session · `[DOCS]` official docs ·
`[INFERRED]` deduced · `[FDX]` fdx implementation (code-verified) ·
`[DEVIATION]` known difference.

## Reference layout (Claude Code, classic renderer)

Claude Code's classic renderer prints into normal terminal scrollback:
`[DOCS]`

- conversation transcript flows top-down;
- the prompt sits at the bottom (`> ` in classic; a bordered composer in
  fullscreen rendering);
- transient status (spinner + verb + elapsed + `esc to interrupt`) appears
  while working;
- hints live in a bottom footer line, not a permanent panel;
- permission prompts render inline above the prompt.

`[OBSERVED]` The connection-failure screen (the only full screen reachable
without credentials) renders as plain lines — no boxes, no decoration, one
leading space of indent, wrapped at width−2, and a friendly full-sentence
suggestion. Captures: `captures/ref-connect-80x24.txt`,
`ref-connect-100x30.txt`, `ref-connect-120x40.txt`. The ASCII splash art
between dotted rules appears at 100×30 and 120×40 but is suppressed at
80×24 — the reference adapts decoration to available height `[OBSERVED]`.

## fdx layout (all screens, code-verified)

fdx renders the whole screen from double-buffered cell arrays with a diff
flip (`term_flip`) — no alternate screen, matching the reference's
anti-flicker goal `[FDX]` (`src/render.c`, `src/term.c`).

Vertical zones at any size (`ui_render`, `src/render.c`):

| Zone | Rows | Content |
| --- | --- | --- |
| Header | 1 | `✻ fdx` (or `✻ fdx / <Screen>`), mid: `· session-<id> <status glyph>` when attached, right: workspace label |
| Body | flexible | conversation / hub / approval / diff / transcript / help / pickers |
| Status row (conversation only, while working) | 0–1 | `✻ <Verb>… (esc to interrupt · Ns)`; hidden when idle |
| Input | 1–5 | bordered box; 1 empty row, grows with content, scrolls windowed beyond 3 rows |
| Footer | 2 | row 1: context hints; row 2: `Ctrl+G Agents Hub` + session count |

Conversation screen at 80×24 (measured from golden frames
`tests/visual/golden/03-user-message.txt`): header 1 row, conversation 19
rows, input 2 rows (border + content), footer 2 rows. `[FDX]`

### Header (`draw_header`) `[FDX]`

- Left: `✻ fdx` brand glyph (spinner glyph reused, accent color);
  screen-qualified variants: `✻ fdx / Agents Hub`,
  `✻ fdx / Permission Required`, `✻ fdx / Changes`, `✻ fdx / Transcript
  (ctrl+o to close)`, `✻ fdx / Keyboard shortcuts`.
- Mid (attached): ` · session-<8-hex> <status glyph>` — glyph mirrors the
  session state (`○ idle ● working ! waiting ✓ done ✗ failed ■ stopped`).
- Right: runtime root label (`workspace path · sessions over UDS`).

### Conversation body (`draw_conversation`) `[FDX]`

- User messages: `❯ ` on a grey ground (timestamp dim-prefixed in transcript
  view), wrapped continuation with 2-space indent; paste chips render
  cyan `[Pasted text #N]` / `[Pasted text #N +K lines]` inline, expandable.
- Agent messages: one `● ` + wrapped text (continuation
  indent 2 spaces); one message per paragraph bucket; markdown-lite
  (code spans, bold) styled.
- Tool activity: see `tool-execution-presentation.md`.
- System notices: `  ⎿  ` + grey text (e.g. `  ⎿  Interrupted · What should fdx
  do instead?`); the end of a turn is `✻ Worked for 2s · done 8:27 AM`.
- Scroll state row (when scrolled up): right-aligned
  `↑ N lines above · End = latest` `[FDX]`.

### Status row (`draw_status_row`) `[FDX]`

While a session or local shell runs, with an empty row above and below:

```
✽ Baking… (3s · ↓ 9 tokens)
  ⎿  Tip: Run fdx --continue or fdx --resume to resume a session
```

The spinner and the verb have the accent color. The verb and the tip stay the
same for a turn; `spinnerVerbs` sets other verbs, `spinnerTipsEnabled: false`
or a window of less than 20 rows takes the tip away. The rows disappear the
moment work stops.

### Input (`draw_input`) `[FDX]`

- 1-row box when empty; grows to 3 content rows; beyond that a windowed
  view keeps the cursor visible (multi-row cursor-first navigation).
- Prompt column: `❯ `; the row above the upper rule is empty or has
  `◐ medium · /effort` on its right until a turn has ended; mode pills right-aligned above the border when
  active: `⏵⏵ accept edits on`, `⏸ plan mode on`,
  `⏵⏵⏵ bypass permissions on` (CC pill shapes `[DOCS]`).
- Reverse-search mode replaces the border label with
  `reverse-search: <query> (esc cancel · enter run)`.
- Autocomplete popups (commands `› /name desc`, files) overlay the
  conversation above the input with a `+N` count badge when more matches
  exist.

### Footer (`draw_footer`) `[FDX]`

- Conversation: `? for shortcuts   ↵ Send   ! shell   @ files   / commands`
  (contextual: `Esc Deny`, `1-3 Select`, `↑↓ Navigate …` on other screens).
- Second row: `Ctrl+G Agents Hub ← N sessions` (left) +
  `workspace · sessions over UDS` (right).

### Screen inventory (all consistent with the same design system) `[FDX]`

Agents Hub · New Session · Conversation · Approval card · Change review
(diff) · Transcript viewer · Help overlay · Model picker · Theme picker ·
Status panel. Every screen reuses the header brand, footer conventions,
selection indicator (`›`/`❯`), and color slots — no per-screen design
forks (4.1 Layout Consistency).

## Small-terminal compatibility (§4.2) `[FDX]`

- Resize is handled via `term_check_resize()` each loop tick (SIGWINCH →
  `ioctl TIOCGWINSZ`): cell buffers reallocate, `term_clear_screen()` +
  full repaint, input/cursor/conversation state preserved; during active
  generation the repaint happens without losing the streaming state
  (visual screen 21).
- Narrow floor: usable at 60×20 (golden `22-narrow-terminal.txt`); popups
  clamp to the body height; input never disappears (min 1 content row).
- The reference suppresses its splash art at 80×24 `[OBSERVED]`; fdx has
  no splash art to suppress (its welcome banner is 1 line) `[FDX]`.

## Known deviations `[DEVIATION]`

1. fdx owns the whole screen (cell-diff renderer) instead of printing into
   native scrollback — the reference's classic mode prints incrementally.
   Chosen for flicker-free parity with the reference's fullscreen/`NO_
   FLICKER` goal and to keep the pre-existing fdx renderer; the transcript
   viewer (`[`-style dump) is P3.
2. fdx's welcome banner is `✻ Welcome to fdx` + one tips line; the
   reference shows a larger ASCII splash with stars when height allows
   `[OBSERVED]`. fdx keeps the compact banner (brand + terminal height
   adaptation intentionally simpler).
