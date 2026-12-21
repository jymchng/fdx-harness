# fdx UX — Animation Specification

Tags: `[DOCS]` · `[OBSERVED]` · `[INFERRED]` · `[ASSUMPTION]` (explicit)
· `[FDX]` · `[DEVIATION]`.

## Where animation appears (reference) `[DOCS]`

1. **Working spinner** beside the status verb while the model thinks/works,
   colored with the `claude` token; `claudeShimmer` supplies an animated
   two-color gradient sweep.
2. **Status verbs** rotate with activity type (Thinking…, Reading files…,
   Editing…, Running commands…); event/state-driven, not purely
   time-driven.
3. **Shimmer variants** reuse the sweep on mode pills and pending prompt
   borders (`warningShimmer`, `permissionShimmer`, `promptBorderShimmer`,
   `inactiveShimmer`, `fastModeShimmer`).
4. **Ultrathink rainbow** gradient on the input keyword.
5. Completion/error transitions: spinner stops the moment the operation
   stops; success `✓` / failure `✗` styling.
6. Screen-reader mode renders flat text with no decoration or animation
   (`--ax-screen-reader`).

## Frame-level data — honesty note

`[OBSERVED]` The installed binary (v2.1.353) contains the full spinner
verb vocabulary (all classic CC verbs verified present, each exactly once:
`Reticulating`, `Germinating`, `Moseying`, `Smooshing`, `Honking`, …) and
the `spinnerVerbs`/`spinnerTips` identifiers, but the frame glyphs are not
stored as plain UTF-8 literals (Bun-compiled bundle; glyph constants
unrecoverable by string scan).

The later tmux capture pass measured the live sequence from the mock-driven
reference: `· ✢ * ✶ ✻ ✽ ✻ ✶ * ✢` (a ping-pong through six phases, ~250 ms
per step; see `claude-code-animation-inventory.md` and
`claude-code-animation-timelines.md`). fdx uses the same ping-pong set at a
240 ms frame cadence. This supersedes the earlier five-frame
`· ✢ ✳ ✿ ❀` / 120 ms assumption, which was not verifiable at the time.

## fdx animation architecture (§12.1) `[FDX]`

Single centralized mechanism (`app_run` loop + `ux.c`):

```
IDLE ──request──> THINKING/WORKING ──tool──> TOOL RUNNING
   ▲                    │                        │
   │              (streaming)            done/fail
   └──── completed ◄─────┘──────────────────────┘
```

- **State-driven visibility**: the spinner frame advances only while a
  session (`AG_WORKING`/`AG_WAITING`) or a local shell command actually
  runs (`working > 0`); with zero working sessions the frame index does
  not move (unit-tested in `test_ux` — "never animates when idle").
- **Timing**: 240 ms frame tick (`ap->last_spin` gate) — no independent
  spinner threads/loops anywhere.
- **Stop conditions**: the row disappears when work stops (event-driven
  status, not timer); cancelled runs stop the spinner in the same tick
  (visual screen 23 asserts `esc to interrupt` ABSENT after interrupt).
- **Tool linkage**: verbs derive from the actual running operation
  (`ux_verb`: read/search/list → "Reading", edit/write → "Editing",
  bash/run/build → "Running commands", else "Thinking"/"Working") — the
  wording always follows real tool state.
- **Resize**: animation continues across resize (state preserved);
  repaint via the same dirty-flag path.
- **CPU**: the loop sleeps on `term_read_key(50 ms)`; the spinner is one
  frame increment + one dirty flag — no busy rendering.

## Status row format (measured) `[FDX]`

`✻ <Verb>… (esc to interrupt · Ns)` — accent color, elapsed seconds live;
rendered only while working; hidden at idle (golden frames show no status
row when idle).

## Shimmer equivalence `[DEVIATION]`

The reference sweeps a two-color gradient (`claude`/`claudeShimmer`) over
spinner, pills and pending borders. fdx alternates the spinner foreground
between the accent and its dim variant per frame (no per-cell gradient in
this phase; a full gradient sweep is P2 and documented in the roadmap).
Visually equivalent "alive" feedback; not pixel-identical.

## Degradation `[FDX]`

- `animation = false` (config) → static `✻` glyph, no frame ticks.
- `NO_COLOR` env or non-tty stdout → color stripped, animation off.
- Narrow terminals: the status row truncates gracefully (right-aligned
  elapsed keeps priority).

## Timing portability (§12.2) `[FDX]`

The 240 ms tick is wall-clock gated (`now_ms()`), immune to terminal
speed; rendering uses synchronized diff flips so tmux/SSH/slow terminals
see at most one flip per tick — no tear, no flicker (verified headless in
PTY runs and under tmux).
