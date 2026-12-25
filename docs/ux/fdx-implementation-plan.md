# fdx implementation plan (Claude Code fidelity)

> History: a note of a finished stage (December 2026). What fdx does today: [parity.md](parity.md).

Basis: the observed reference in this directory and the current fdx code.
The runtime architecture (independent session processes, UDS IPC, TUI as a
disposable client) is fixed; all work below is in the rendering/interaction
layer or the session status payload it consumes.

## Completed in this delivery

1. Input framed by full-width `─` rules; input anchored while menus open.
2. Menu layout matched to measurements (marker field, description column,
   overflow badge, wrapping, `…`).
3. Agents Hub sections, urgency order, responsive fallback, text statuses.
4. Spinner frame set and ~250 ms cadence matched to measured frames.
5. Assistant response marker `●`.
6. Mode pill moved to the footer with the reference's mode names/order.
7. Status line `{spin} {Verb}… ({n}s)` and `esc to interrupt` in the footer.
8. Permission dialog restructured to the measured layout (no card box,
   `╌` fence, `│` reason gutter, `⚠`, numbered options, single footer).
9. Crash-durable flat storage; runtime-directory validation fix.
10. UTF-8 encoder fix; regression tests.

## Remaining, prioritized

### P0 - visible in every session

- **Input growth cap.** fdx caps the editor at 3 rows; the reference grows to
  11 rows then shows `↑/↓ N more`. Implement a height budget and indicators.
- **Completion line.** Append `✻ {Verb} for {n}s · done {time}` when a turn
  completes (needs a TUI-side turn record; must not duplicate on reattach).
- **Token counter.** The reference shows `↓ N tokens` in the working status.
  fdx does not track output tokens in the TUI; add a counter from streamed
  deltas or omit the field explicitly.
- **Header scroll-away.** The reference header is part of the transcript.
  fdx keeps a fixed header row. Decide whether session identity justifies the
  deviation; if not, fold it into the scrollable content.
- **User prompt glyph.** Reference `❯`; fdx product convention `>`. The
  directive explicitly preserves fdx's `>` for the input area; keep `>` and
  document the deviation, or switch to `❯` for full fidelity.

### P1 - interaction depth

- **Tool summary consolidation.** Reference default view is `  Read 1 file`
  with no bullet; fdx shows `⏺ Tool(args)` + `⎿`. Keep fdx detail but
  consider a compact default and Ctrl+O expansion.
- **Permission details.** Align option wording/scope with the reference,
  add an auto-block note only if the security model wants it, and compare
  the trust dialog.
- **Agents Hub details.** Expandable per-agent view with role, task,
  progress, latest activity, output, errors, and message/cancel actions.
- **Agent states.** Surface queued/planning/blocked/retrying through the
  session status event (runtime change, not TUI invention).
- **Mention indexing.** Reference `@` needs ~2 s to index; fdx builds its
  file popup from the project listing. Compare latency and filtering.

### P2 - long tail

- Rewind menu (double Esc on empty input).
- Effort line (`◐ medium · /effort`) and `/effort`.
- Startup notice gutter (`▎`) and one-time dialogs.
- Resume picker (fdx has `fdx session attach` and `/resume`; compare).
- Ctrl+G conflict: Claude uses `$EDITOR`, fdx uses Agents Hub (deliberate).
- `⏵⏵ auto mode` (Claude) vs fdx's bypass mode naming.

## Verification method

Each item: run the same key script in a Claude tmux lab (`tools/launch_cc_lab.sh`
+ `tools/mock_anthropic_server.py`) and in fdx at identical dimensions,
capture both, diff, fix, and add a golden or invariant to
`tests/visual_capture.py`.
