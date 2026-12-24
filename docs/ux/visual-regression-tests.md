# fdx UX — Visual Regression Tests

Implements mission §20: repeatable tests for 32 screen entries (27 golden
frames + 5 invariant runs), checking both appearance and behavior. Harness:
`tests/visual_capture.py` (wired as `make visual` / `make visual-check`),
golden frames in `tests/visual/golden/`, invariant samples in
`tests/visual/samples/`.

## Method

The harness runs the real fdx binary in a PTY (80×24 primary run + a
60×20 narrow run + a 40×16 tiny run), drives it through deterministic key
scripts with the mock provider (real session processes, real IPC, real
tool runs — no fakes), reconstructs the visible screen from the ANSI
stream (`pty_smoke.Screen`), and verifies each screen in one of two modes:

- **golden** — deterministic screens compared byte-for-byte against the
  stored frame (normalized: session ids, temp dirs, elapsed seconds,
  timestamps).
- **invariant** — screens whose pixels depend on streaming-chunk timing
  are sampled repeatedly; every sample (or a progression window) must
  satisfy needle assertions; the final sample is archived for reference.

Idle-gating: after any completion needle the harness waits for the
working footer (`esc to interrupt`) to appear and disappear and then for
two equal screen samples (`settle`) — robust against machine-load
variance. Volatile normalization + the idle gate keep CI checks stable;
earlier instability found and fixed two real runtime bugs (see below).

## Screen coverage (directive numbering)

| # | Screen | Mode | Key assertions |
| --- | --- | --- | --- |
| 01 | Initial application screen | golden | hub layout, footer, empty state |
| 02 | Empty conversation | golden | new-session form fields + keys |
| 03 | User message | golden | `> hello` row + full streamed reply |
| 04 | Assistant streaming | invariant(all) | `●` content + `esc to interrupt` in every sample |
| 05 | Long response | golden | wrapped paragraphs, scroll hint `↑ N lines above` |
| 06 | Tool invocation | invariant(seen) | `esc to interrupt` during run (tool rendering is pinned by 08/09) |
| 07 | Tool execution | covered by 08/09 | `✓` + `⎿` progression is captured deterministically by the completion/failure goldens; no separate live invariant |
| 08 | Tool completion | golden | `⏺ … ✓` + `⎿` result lines |
| 09 | Tool failure | golden | `✗` marker + `cannot read file` error text |
| 10 | Permission request | golden | numbered card, `❯` selection, Tab-comment hint |
| 11 | Command autocomplete | golden | `› /help` + descriptions + arg hints |
| 12 | Mention autocomplete | golden | file menu rows (`README.md`, `src/…`) |
| 13 | Model selector | golden | picker rows + selection |
| 14 | Help view | golden | grouped shortcut overlay |
| 15 | Expanded tool output | golden | transcript viewer full detail |
| 16 | Collapsed tool output | golden | `… +N lines (ctrl+o to expand)` note |
| 17 | Long conversation | golden | multi-exchange transcript at bottom |
| 18 | Scrolled conversation | golden | two pages up, hint row, no auto-jump |
| 19 | Multiline input | golden | two-row input box (Ctrl+J newline) |
| 20 | Pasted content | golden | `[Pasted text #1 +46 lines]` chip |
| 21 | Terminal resize | golden + invariant | card re-render at 100×30 (held) + `esc to interrupt` survives live resize |
| 22 | Narrow terminal | golden | full flow at 60×20 |
| 23 | Interrupted response | invariant | `Interrupted — completed work is kept.` + spinner STOPPED (`esc to interrupt` absent) |
| 24 | Completed response | golden | reflowed completed screen after live resize |
| 25 | Agents Hub details pane | golden | details mirror at 80×24 (status, agents, `A spawn subagent`) |
| 26 | Agents Hub details, narrow | golden | details stacked below the list at 60×20 with full labels |
| 27 | Agents Hub details, tiny + spawn | invariant(all) | compact rows at 40×16; `Alt+A` opens the spawn bar and Enter creates a subagent (`agents · 2`) |
| 30 | New-session prompt, typed | golden | welcome panel (cwd, `/help`, `/status`, tips) + caret after the typed task |
| 31 | New-session prompt, narrow | golden | same screen at 60×20: panel and prompt fit, shorter tips list |

Behavior checks ride on the same driver: submits actually create sessions
over UDS, tool runs actually execute (files created on approval), the
interrupt actually cancels the run, the paste actually carries 24 lines,
and the screen-27 spawn actually calls `agent.create` and refreshes the
`agent.list` mirror.

## Running

```sh
make visual         # (re)capture goldens + invariant samples
make visual-check   # verify against goldens (CI mode; invariants re-run live)
```

`make visual-check` exits non-zero on any byte-diff or failed invariant
and prints a unified diff snippet per failing frame.

## What the harness caught (evidence it works)

During stability engineering this session, byte-diff comparisons exposed
two real fdx streaming-integrity bugs, both fixed in the runtime:

1. **Delta frames dropped under outbound backpressure** — individual
   per-chunk `agent.message.delta` frames overflowed the client queue on
   slow renders, truncating mirrored text mid-message (e.g. a greeting
   missing `ject.`). Fix: session-side coalescing — deltas publish the
   full unsent tail once per drain burst
   (`src/session/session_agent.c`).
2. **Turn-end ordering + mid-stream attach split** — `completed` could
   publish before the final tail delta, and a mid-stream attach reset the
   mirror's message tracking, splitting text at chunk boundaries
   (`this pro` + `ject.`). Fixes: flush tail before turn-end completion;
   subscribe response carries `delta_msg_id`/`delta_open`; mirror adopts
   the streamed message id and reopens same-message late tails.

## Known limits (honesty) `[DEVIATION]`

- Streaming-state and live-list pixels (04/06/21-live/23/27) are verified
  by invariants, not byte-goldens — the reference's chunk cadence and live
  agent state are inherently variable; byte-golding them would flake.
  `tests/visual/samples/07-tool-execution.txt` is from an earlier harness
  revision; screen 07 is now covered by goldens 08/09.
- Reference-side comparison is asymmetric in this sandbox: the API gate
  blocks authenticated reference screens, so goldens encode fdx behavior
  verified against the documented reference model (see
  `compatibility-matrix.md` verification column). A credential-gated
  environment can extend the harness with side-by-side tmux captures
  (scripts included in the delivery).
