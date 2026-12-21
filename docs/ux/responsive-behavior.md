# fdx UX — Responsive Terminal Behavior

Sources: fresh multi-size captures of the reference this session
(`captures/ref-connect-80x24.txt`, `-100x30`, `-120x40`) `[OBSERVED]`;
official docs (resize/rendering) `[DOCS]`; fdx code `src/term.c`
(resize), `src/render.c` (layout math) + visual screens 21/22 `[FDX]`.

## Reference behavior

- `[OBSERVED]` The connection screen wraps at width−2 at all three
  captured sizes; the ASCII splash renders at 100×30 and 120×40 but is
  suppressed at 80×24 (height-adaptive decoration).
- `[DOCS]` Layout recomputes on SIGWINCH; transcript re-wraps; the input
  keeps the cursor cell; synchronized output prevents resize flicker.
- `[DOCS]` Fullscreen rendering owns the screen and recalculates visible
  conversation lines on resize.

## fdx behavior `[FDX]`

- `term_check_resize()` runs every loop tick (50 ms): compares
  `ioctl(TIOCGWINSZ)` against the current cell buffers; on change it
  reallocates front/back buffers, clears, and forces one full repaint
  (single flip — no flicker, no repeated clears).
- State preserved across resize: input text + cursor cell, conversation
  scroll offset, transcript offset, popup geometry (recomputed), approval
  card layout (re-rendered at the new width).
- **During active generation** (mission §17): the repaint happens while
  the stream continues — visual screen 21-part-B resizes 100×30 → 80×24
  mid-greet and asserts `esc to interrupt` + live `⏺` content after the
  resize; the run completes normally afterward (golden 24 is the
  post-resize reflowed screen).
- Held-state resize: visual screen 21-part-A resizes while an approval
  card waits — the card re-renders correctly at 100×30 (deterministic
  golden).

## Measured sizes `[FDX]`

| Size | Verification |
| --- | --- |
| 80×24 | main run: 19 golden frames (all except 21, 22 and 26) |
| 100×30 | screen 21 (approval card re-rendered after resize) |
| 60×20 | screens 22 and 26 (narrow terminal conversation + hub details) |
| 40×16 | screen 27 (compact hub details, subagent spawn) |
| 120×40 | reference-side capture only (`ref-connect-120x40.txt`) |

Minimum practical floor for fdx: ~56×16 (input + footer remain usable);
popups clamp to available body height; the permission card clamps its
option list. There is no hard maximum.

## Wrap reflow `[FDX]`

Message render caches are width-keyed (`cache_w`); a resize invalidates
every cache and re-wraps at the new width — CJK-safe via display-width
wrap. Scroll offsets survive (lines-above semantics re-clamp to the new
content height).

## Known deviations `[DEVIATION]`

1. fdx has no splash-art height adaptation (its banner is one line by
   design).
2. fdx's scroll hint occupies a dedicated right-aligned segment of the
   status area instead of the reference's footer-integrated hint (kept as
   fdx adaptation at narrow widths; noted in the gap analysis).
