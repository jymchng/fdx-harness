# Claude Code Animations — fdx Research

Source: official docs (terminal-config theme tokens; spinner behavior
referenced across docs) `[DOCS]`; behavior when offline/unauthenticated
`[OBSERVED]`; frame-level timing `[ASSUMPTION]` (needs credential-gated
session for frame capture — flagged in compatibility matrix).

## Where animation appears `[DOCS]`

1. **Working spinner** next to the status verb while the model thinks/works:
   glyph cycles; colored with the `claude` token; a paired `claudeShimmer`
   token supplies the lighter color of an **animated gradient** — i.e. the
   spinner is drawn with a two-color shimmer sweep.
2. **Status verbs** rotate with activity type: Thinking…, Pondering…,
   Reading files…, Editing…, Running commands… — event/state-driven, not
   time-driven alone.
3. **Token/context meter** in the status line ticks as tokens stream.
4. **Shimmer variants** exist for several tokens (`warningShimmer`,
   `permissionShimmer`, `promptBorderShimmer`, `inactiveShimmer`,
   `fastModeShimmer`) — the same gradient sweep is reused on mode pills and
   prompt border while an action is pending.
5. **Ultrathink rainbow**: when ultrathink can raise effort, the word in the
   input renders with a 7-color rainbow gradient (`rainbow_*` tokens).
6. **Completion**: spinner stops the moment the operation stops (event-
   driven stop; explicitly "animations must stop when the operation stops"
   per mission); success shows `✓`, failure `✗` / error styling.
7. **Powerup lessons** (`/powerup`): animated interactive demos (out of
   scope for fdx).

## Design constraints encoded in docs `[DOCS]`

- Time-based only for the spinner *frame advance*; visibility is
  **state-driven**: no spinner when nothing runs, regardless of timer.
- Graceful degradation: `--ax-screen-reader` renders flat text with no
  decorative borders or animations; `animation` disabled → static glyph.
- No flicker: synchronized output + diff rendering.

## fdx implementation (this phase)

fdx's existing animation system (`spin_frame`, 120 ms tick, `cfg.animation`)
already: advances only while sessions are working, stops with the work,
respects resize, avoids flicker (cell diff flip), and degrades to a static
glyph. Phase 4 upgrades:

- **Frames** switched to the CC-like set `· ✢ ✳ ✿ ❀` (5 frames @ ~120 ms)
  with a static fallback glyph `✻` when animations are off.
- **State-driven verbs**: status row shows "Thinking…/Reading…/Editing…/
  Running…" derived from the actual session/tool state (event-driven), plus
  elapsed seconds and `(esc to interrupt)`.
- **Shimmer equivalent**: alternate the spinner fg between the accent color
  and its dim variant on alternating frames (no per-cell gradient in phase 4
  — full gradient is P2; documented).
- **Never animates when idle**: verified by unit test (`test_ux`): with zero
  working sessions the frame index does not advance.
- Animation can be disabled via config (`animation = false`) and
  automatically when `NO_COLOR` is set or the terminal is not a tty.

## What was measured vs assumed

- Frame advance interval in CC is not published; fdx keeps 120 ms
  (`[ASSUMPTION]` documented, adjust after live comparison).
- Spinner frame set `·✢✳✿❀` matches widely documented CC spinner frames;
  treat as best-known value `[ASSUMPTION]` pending live capture.
- Everything else above is doc-grounded.
