# fdx UX discrepancy report

> History: a note of a finished stage (December 2026). What fdx does today: [parity.md](parity.md).

Reference: Claude Code v2.1.336, tmux captures in
`research/claude-code/captures/`. fdx captures:
`research/fdx/captures/`. Side-by-side artifacts:
`research/comparisons/`. Dimensions are identical for each pair
(100x32, 80x24, 60x20, 40x16).

Status legend: **[fixed]** corrected in this delivery, **[open]**
remaining, **[unverifiable]** reference screen could not be reached
without authentication.

---

## 1. Agents Hub - header, sections and empty state

```
Component: Agents Hub (startup screen)
Reference state: Claude agents view, empty ("nothing running")
Reference terminal dimensions: 100x32, 80x24, 60x20, 40x16
fdx terminal dimensions: 100x32, 80x24, 60x20, 40x16

Visual discrepancies:
- [fixed] fdx had a flat list; no lifecycle sections or subtitles.
- [fixed] fdx printed "1 sessions" (plural bug); now "1 session".
- [fixed] selection marker was "›"; reference uses "❯".
- [fixed] right-hand label said READY while the glyph was ✓; now the
  label follows AgentStatus (DONE/FAILED/RUNNING/WAITING/...).
- [open] fdx has no dispatch input in the hub; Claude's agents view does.
- [open] fdx's header is one row with its own brand; Claude uses a
  3-line logo block. fdx branding is intentionally different.
Behavioral discrepancies:
- [fixed] Hints truncated mid-word at 40 columns; hint sets are now
  width-aware.
- [fixed] Long lists could push the selection off-screen; the flat
  fallback now windows around the selection and shows "↓ N more".
Required corrections:
- [open] Add a hub-level agent detail/expansion view.
- [done] Section grouping, responsive fallback, singular/plural,
  status labels.

Verification:
- [x] Visual comparison at 100x32 / 80x24 / 60x20 / 40x16
- [x] Keyboard behavior tested (↑↓, Enter, N, Ctrl+G, Q)
- [x] Resize behavior tested while the hub is open
- [x] Regression test added (visual goldens 01/02/21/22/24 + smoke)
```

## 2. Input framing and editor

```
Component: Input area
Reference state: agents dispatch input
Reference terminal dimensions: 100x32, 80x24, 60x20, 40x16
fdx terminal dimensions: same

Visual discrepancies:
- [fixed] No rules above/below the input; reference always draws two
  full-width "─" rules with the hint row below.
- [fixed] The menu pushed the input off-screen; the input now stays
  anchored between its rules while the menu overlays the conversation.
- [fixed] 3-byte UTF-8 code points were mis-encoded when typed (a
  duplicated byte in the editor renderer) - fixed by sharing one
  encoder in src/text.c.
- [open] Reference input glyph in the agents view is "❯"; fdx's main
  conversation keeps ">" (fdx also echoes user messages with ">"). The
  agents-screen input uses "❯".
Behavioral discrepancies:
- [open] Main-conversation wrapping/history/paste could not be compared.
Required corrections:
- [done] Rule framing, fixed input position, UTF-8 encoder.
Verification:
- [x] Visual comparison of the framing
- [x] Keyboard behavior (multiline, Enter, Esc)
- [x] Resize behavior
- [x] Regression test (test_text round-trip; goldens 19/20)
```

## 3. Slash-command menu

```
Component: Command menu
Reference state: "/" menu in the agents input
Reference terminal dimensions: 100x32, 60x20, 40x16
fdx terminal dimensions: same

Visual discrepancies:
- [fixed] Marker was "›" at column 0 with reverse-video name; reference is
  a 4-column field: "  ❯ " selected, "    " otherwise.
- [fixed] Description column was hard-coded at 28; now 37/28/20 at
  100/60/40 columns, measured from the reference.
- [fixed] Only 8 rows and a "+N" badge; now up to 16 rows plus
  "↓ N more", matching the reference's row budget.
- [fixed] Descriptions lacked the "<group> · " prefix; commands now show
  "command · ", files "file · ", models "model · ", themes "theme · ".
- [fixed] Selected descriptions truncate; they now wrap to a second line
  aligned at the description column, like the reference.
- [fixed] Truncation used "..."; the menu now uses "…".
Behavioral discrepancies:
- [open] Claude's menu can contain several groups (e.g. "model" and
  "command" entries for /model); fdx's registry is one group.
Required corrections:
- [done] Columns, marker, row budget, overflow badge, wrapping.
Verification:
- [x] Visual comparison at 3 sizes
- [x] Keyboard (↓, filtering, Esc)
- [x] Resize behavior
- [x] Regression test (goldens 11/12)
```

## 4. Permission prompt

```
Component: Permission / confirmation
Reference state: workspace trust dialog (closest observable)
Reference terminal dimensions: 100x32
fdx terminal dimensions: 100x32

Visual discrepancies:
- [open] Claude's trust dialog is an open layout: one top rule, no box,
  plain options with "❯", footer "Enter to confirm · Esc to cancel".
- [open] fdx uses a bordered card with numbered options, an
  "always allow" option and a Tab comment field.
Behavioral discrepancies:
- [unverifiable] In-session Claude permission prompts were not reachable;
  the trust dialog is not the same component.
Required corrections:
- [open] Re-compare once an authenticated Claude permission prompt can be
  captured. Do not change fdx's security semantics to imitate the trust
  dialog.
Verification:
- [x] Visual comparison against the trust dialog only
- [ ] In-session permission prompt compared
- [x] fdx keyboard behavior covered by test_approvals
```

## 5. Conversation, Markdown, messages

```
Component: Conversation rendering
Reference state: NOT OBSERVABLE (login required)
Reference terminal dimensions: -
fdx terminal dimensions: 80x24, 100x32

Visual discrepancies:
- [unverifiable] No reference screen exists to compare against.
Behavioral discrepancies:
- [unverifiable]
Required corrections:
- [open] Capture with an authenticated Claude Code, then diff message
  prefixes, indentation, blank lines and Markdown.
Verification:
- [ ] Visual comparison completed
```

## 6. Tool calls and results

```
Component: Tool execution presentation
Reference state: NOT OBSERVABLE
Visual discrepancies:
- [unverifiable]
Required corrections:
- [open] Authenticated capture required.
Verification:
- [ ] Visual comparison completed
```

## 7. Thinking / working indicator and animation

```
Component: Working states
Reference state: NOT OBSERVABLE (agents view only said "nothing running")
Visual discrepancies:
- [unverifiable]
Required corrections:
- [open] Authenticated capture of thinking, streaming and tool progress.
Verification:
- [ ] Visual comparison completed
```

## 8. Colors, symbols and Unicode

```
Component: Terminal styling
Reference state: agents view / theme preview
Reference terminal dimensions: 100x32
fdx terminal dimensions: 100x32

Visual discrepancies:
- [fixed] fdx's menu/selection style used reverse video; the reference
  uses a plain "❯" marker with default text.
- [open] fdx's ANSI-16 palette vs the reference's 256-color theme tokens
  (the app chrome observed was monochrome, so no direct conflict).
- [fixed] Shared characters now include "─" rules, "❯", "…" and "↓".
Behavioral discrepancies:
- none observed.
Required corrections:
- [done] Marker/truncation/rule characters.
Verification:
- [x] Raw ANSI captures compared
- [x] Golden frames updated
```

## 9. Responsive layout

```
Component: Resize behavior
Reference terminal dimensions: 100x32, 80x24, 70x24, 68x24, 60x20, 40x16
fdx terminal dimensions: same

Visual discrepancies:
- [fixed] fdx hints and header overflowed/truncated at narrow widths.
- [fixed] fdx did not progressively disclose the hub.
Behavioral discrepancies:
- [fixed] No selection loss on resize; layout is recomputed per frame.
Required corrections:
- [done] Width-aware hints, short brand, flat-list fallback, sections.
Verification:
- [x] Visual comparison at 4 sizes
- [x] Resize during active screens
- [x] Golden 21/22 and live-resize invariant
```

## 10. Session reattachment / crash recovery

```
Component: Reattachment state restore (behind the UX)
Reference state: n/a (Claude background sessions keep running)
Reference terminal dimensions: -
fdx terminal dimensions: -

Visual discrepancies:
- none.
Behavioral discrepancies:
- [fixed] A SIGKILLed fdx session restored ZERO history: the flat storage
  backend buffered writes until graceful close. It now writes a durable
  snapshot on every agent/message save and on clear.
Required corrections:
- [done] Durable flat persistence.
Verification:
- [x] test_recovery (was failing, now passes)
- [x] Full suite
```

## 11. Runtime directory validation (found while capturing)

```
Component: FDX_RUNTIME_DIR validation
Behavioral discrepancy:
- [fixed] An explicit runtime directory below a deep path caused every
  ancestor to be validated (and potentially chmod-ed). Only the owned
  directory is validated now; ancestors are traversed.
Verification:
- [x] New regression case in tests/test_runtime_dir.c
- [x] test_runtime_dir
```

## 12. Keyboard interactions

```
Component: Keys
Reference state: agents view / selectors
Visual discrepancies: none (keys are behavioral).
Behavioral discrepancies:
- [open] Main conversation keys (Ctrl+R, Ctrl+O, Shift+Tab, ...) cannot be
  compared without a reference session.
- [open] Tab is reserved for the permission comment in fdx; the reference's
  Tab semantics in its agents input were not established.
Required corrections:
- [open] Compare the main editor keymap in an authenticated session.
Verification:
- [x] Hub/menu keys exercised in tmux
- [ ] Main editor keys compared
```

## Remaining unverifiable set

Conversation rendering, Markdown, tool execution, thinking/streaming
animation, permission prompt, mentions, model selector, transcript,
scrolling in a populated conversation, and agent sub-conversations. These
are limited by missing Claude credentials in the sandbox, not by fdx.

---

# Update 2026-12-21 - full-UI reference run (mock endpoint)

The main Claude UI became observable by running the official app with
`--bare` against a **local mock Anthropic endpoint** (a test double; no real
API). This supersedes the "unverifiable" status of some earlier sections.

## Newly fixed

```
Component: Assistant message marker
Reference: ● at column 0 (captures/28, 29, 50)
fdx before: ⏺
fdx after: ● (src/conversation.c)
Verification: [x] visual goldens regenerated; [x] test_conversation updated
```

```
Component: Working indicator
Reference: spinner frames · ✢ * ✶ ✻ ✽ ✻ ✶ * ✢ at ~250 ms, then
           "✻ {Verb} for {n}s · done {time}"
fdx before: assumed 5 frames (· ✢ ✳ ✿ ❀) at 120 ms
fdx after: measured 10-step ping-pong at 240 ms; status line "{spin} {Verb}… ({n}s)";
           footer shows "esc to interrupt" while working
Verification: [x] ux spinner unit test; [x] goldens/invariants
```

```
Component: Mode indicator
Reference: footer pill ⏵⏵ auto / ⏸ manual / ⏵⏵ accept edits / ⏸ plan
fdx before: pill drawn at the right of the input row; no manual pill
fdx after: footer pill first, manual pill added, hints follow by width
Verification: [x] test_ux; [x] goldens
```

```
Component: Permission dialog
Reference: open layout, ╌ fences, │ reason gutter, ⚠ warning, numbered options,
           footer "Esc to cancel · Tab to amend · ctrl+x r to report"
fdx before: boxed card with yellow border, no command fence
fdx after: measured structure (no box), fenced target, wrapped reason gutter,
           numbered options, footer "Esc to cancel · Tab to amend · Enter to confirm"
Verification: [x] golden 10; [x] smoke; [x] test_approvals
```

## Still open (newly measurable)

- Input growth: reference 11 rows + `↑/↓ N more`; fdx caps at 3 rows.
- Completion line: reference prints it; fdx does not.
- Token counter in the working status: present (estimated from streamed reply characters, `↓ N tokens`).
- Header scroll-away: reference header scrolls; fdx is fixed.
- Tool default view: reference `  Read 1 file`; fdx `⏺ Read(...)` + `⎿`.
- User prompt glyph: reference `❯`; fdx `>` (product convention).
- Agents Hub per-agent detail/message/cancel views.
- Rewind menu, effort line, startup notices.

## Unchanged unverifiable set

Subagent rendering inside a conversation, image paste, mouse, transcript
viewer, and the full permission matrix for every tool.
