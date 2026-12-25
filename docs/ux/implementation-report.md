# fdx TUI replication - implementation report

> History: a note of a finished stage (December 2026). What fdx does today: [parity.md](parity.md).

Date: 2026-12-21. Reference: Claude Code v2.1.336 in tmux 3.5a.
fdx: C17, multi-session UDS runtime, TUI as pure IPC client.

## 1. What was inspected in Claude Code

The official installed build was launched in tmux at 100x32 and driven
through its unauthenticated surfaces:

- first-run theme picker (7 themes, live diff preview, `╌` fences)
- login method selector (3 options, wrapping)
- workspace trust confirmation (default-safe selection, marker movement)
- the background-agents view (`claude agents`): header, sections,
  dispatch input, hint row, `?` shortcut overlay, `Ctrl+S` view toggle
- slash-command menu: filtering, no-match, overflow, wrapping
- multiline input (`Ctrl+J`), clear/restore (`Esc Esc`, `Ctrl+Y`)
- responsive behaviour at 14 pane sizes

Captures are in `research/claude-code/captures/` (plain + ANSI), notes in
`research/claude-code/observations/01..17`.

## 2. Terminal dimensions tested

Claude: 100x32, 120x40, 80x24, 80x22, 80x20, 80x19, 80x18, 70x24, 68x24,
60x24, 60x20, 40x16, and the login screen at 80x24/60x20.

fdx: 100x32, 80x24, 60x20, 40x16 (hub, conversation, slash menu), plus the
automated harness at 80x24 and 60x20, and a 100x30/120x40 resize invariant.

## 3. Interactions reproduced

| interaction | Claude | fdx |
|---|---|---|
| Up/Down selection | observed | tested |
| Enter confirm/attach | observed | tested |
| Esc close/cancel | observed | tested |
| Slash menu open/filter/no-match | observed | tested |
| Multiline input | observed (`Ctrl+J`) | tested |
| View toggle | observed (`Ctrl+S`) | hub uses sections/fallback |
| Help overlay | observed (`?`) | tested (`?`) |
| Clear/restore draft | observed | tested (`Esc Esc`, `Ctrl+Y`) |
| Resize while open | observed | tested |
| Input framing | observed | implemented |

Conversation, tool, permission and streaming interactions could not be
reproduced in the reference (authentication boundary); see section 8.

## 4. Components modified

- `src/render.c`
  - conversation layout: full-width `─` rules above and below the input;
    the input is anchored and the popup overlays the conversation instead
    of pushing the input off-screen;
  - popup: `❯`/4-column marker field, measured description column
    (37/28/20), group prefixes, `…` truncation, selected-description
    wrapping, 16-row budget, `↓ N more` badge, full-row clearing;
  - Agents Hub: urgency-sorted sections with titles/subtitles, `❯`
    selection, text status labels, windowed flat fallback, `↓ N more`,
    progressive disclosure by height, empty-state copy;
  - footer: width-aware hint sets, singular/plural counts, the
    `Ctrl+G Agents Hub ← N agents` convention on the hub, one hint row in
    the conversation;
  - welcome tips text fixed (the `?` tip was rendered with a byte offset
    that dropped its first characters);
  - new-session input uses the observed `❯` prompt.
- `src/text.c` / `src/text.h`: one shared, correct UTF-8 encoder
  (`sb_add_cp`); the conversation input renderer had a duplicated copy with
  a wrong 3-byte branch.
- `src/storage_flat.c`: durable snapshot on every agent/message save and on
  clear, so a SIGKILLed session restarts with its history.
- `src/runtime/runtime_dir.c`: only the owned runtime directory is
  validated; ancestors are traversed, never chmod-ed.
- `tests/test_text.c`: UTF-8 encode round-trip cases (3- and 4-byte).
- `tests/test_runtime_dir.c`: deep `FDX_RUNTIME_DIR` regression case.
- `tests/visual_capture.py`: normalizer handles any temp root; two waits
  use an early greeting needle.
- `tests/pty_smoke.py`: `/status` assertion follows the status content, and
  the failure snapshot directory is created.
- `tests/visual/golden/*`: 20 golden frames regenerated for the new layout.

The runtime architecture was not changed: the TUI still consumes IPC
events and mirrors, and the Agents Hub is still a view of session
processes.

## 5. Agents Hub improvements

- Lifecycle sections (Needs input / Working / Ready / Completed / Stopped)
  with the reference's explanatory subtitle pattern.
- Stable urgency ordering.
- Status glyph plus text label (no color-only state).
- Responsive: section subtitles at >= 22 rows, sections at >= 18 rows,
  flat windowed list below that; short brand and width-aware hints.
- Selection always visible; overflow badge for long lists.
- Empty state explains creation and detach persistence.
- Singular/plural grammar fixed.
- Footer convention preserved: `Ctrl+G Agents Hub ← N agents`.

## 6. Tests executed

| command | result |
|---|---|
| `make` | clean C17 build, 0 warnings |
| `make test` | ALL TESTS PASSED (22 suites) |
| `make smoke` | SMOKE TEST PASSED |
| `make visual-check` | PASSED (25 screens: 20 golden + 5 invariant), run twice |

The first `make test` run exposed a pre-existing failure:
`test_recovery` restored 0 history messages after a SIGKILL. Root cause:
the flat storage backend only wrote at graceful close. Fixed and verified.
The visual harness also exposed the runtime-directory ancestor bug, which
is now covered by a unit test.

## 7. Remaining visual and behavioural discrepancies

- Permission prompt: fdx's boxed, numbered card differs from Claude's
  observed open trust dialog. The real in-session permission prompt was
  not observable, so this is unresolved rather than proven wrong.
- Agents Hub has no dispatch input, no per-agent detail/activity/output
  view, and no message/cancel actions. The twelve directive states are not
  all distinguishable because the IPC status is six-valued.
- Conversation, Markdown, tool calls/results, thinking/streaming
  animation, mentions, model selector, transcript and scrolling in a
  populated conversation remain unverified against the reference.
- fdx's header/brand and its `⏺`/`⎿` conversation markers are fdx
  conventions; no Claude screen was available to compare them.
- The hub lists sessions rather than individual agents, because one session
  hosts one lead agent plus workers; the footer count uses "agents" per the
  directive while rows keep session identities.

## 8. Unavoidable differences and technical reasons

- **No Claude credentials in the sandbox.** The application stops at the
  login selector. The documented reference therefore covers only
  unauthenticated surfaces; every other topic is explicitly UNKNOWN rather
  than reconstructed from memory. This is the main limitation.
- **Different products.** fdx's multi-session runtime, Agents Hub and
  IPC-owned state have no one-to-one Claude screen. Claude is the visual
  language reference, not a runtime dependency.
- **Different terminal renderer.** fdx owns the screen with a cell-buffer
  diff flip rather than an alternate-screen widget tree; the observable
  result is the same kind of full-screen TUI, verified by the PTY harness.
- **ANSI-16 theme.** fdx's semantic palette cannot reproduce Claude's
  truecolor/256-color theme tokens; the captured app chrome was
  monochrome, so no direct conflict was observed.

## 9. Deliverables

- `research/claude-code/` - captures and 17 observation documents.
- `research/fdx/` - fdx captures at the same dimensions.
- `research/comparisons/` - 10 side-by-side comparison artifacts.
- `docs/ux/claude-code-reference.md`
- `docs/ux/fdx-ux-discrepancy-report.md`
- `docs/ux/agents-hub-reference.md`
- `docs/ux/implementation-report.md` (this file)
- Updated TUI, Agents Hub, and regression tests.

---

# Update 2026-12-21 - full interaction capture via a local mock endpoint

## Method breakthrough

The official Claude Code binary was run with `claude --bare` and
`ANTHROPIC_BASE_URL` pointed at a **local mock Anthropic Messages API**
(`tools/mock_anthropic_server.py`, a test double - no real API traffic).
This unlocked the complete main UI without credentials, so streaming,
tool calls, modes, menus, the permission dialog, interruption, resize and
lifecycle behaviour could finally be observed instead of inferred.

Two subagent labs ran in parallel tmux sessions with their own Claude
instances and the same mock endpoint:

- `cc-input-lab`: input editing, multiline growth/scroll, slash and mention
  menus, help, modes, selectors, resize.
- `cc-lifecycle-lab`: launch transition, exit gestures, terminal
  restoration, reopen/resume, agents view, detach semantics.

Main-session captures additionally covered: first screen at 5 sizes,
streaming frames, spinner frames, tool execution, permission dialog,
interrupt, resize during generation, Markdown rendering and the agents
view.

## Evidence added

- `research/claude-code/startup/` - launch frames and first screens.
- `research/claude-code/animations/{spinner-01,streaming-05,tool-01}` -
  frame-by-frame captures.
- `research/claude-code/interactions/{input,menus,lifecycle,modes,responsive}/`
  - per-key interaction captures and notes.
- `research/claude-code/captures/22..50` - main UI, permission dialog,
  Markdown, interrupts.
- `tools/mock_anthropic_server.py`, `tools/launch_cc_lab.sh` - reproducible
  harness.

## fdx changes in this pass

- `src/ux.c` / `src/ux.h`: spinner frame set replaced with the measured
  ping-pong sequence (10 steps).
- `src/app.c`: spinner cadence 120 ms -> 240 ms (measured ~250 ms).
- `src/conversation.c`: assistant marker `⏺` -> `●`.
- `src/render.c`:
  - status line `{spin} {Verb}… ({n}s)`;
  - footer shows `esc to interrupt` while working;
  - mode pill moved to the footer, manual pill added, hints prioritized by
    width;
  - permission dialog restructured to the measured reference layout
    (headline, `╌` fence, fenced target, `│` reason gutter, `⚠`,
    `Do you want to proceed?`, numbered options, single footer).
- Tests: `test_ux` spinner/mode expectations, `test_conversation` marker,
  `pty_smoke` permission needle, `visual_capture.py` normalizer (tool
  elapsed suffix) and permission wait needle.

## Verification

| command | result |
|---|---|
| `make` | clean, 0 warnings |
| `make test` | ALL TESTS PASSED (22 suites) |
| `make smoke` | SMOKE TEST PASSED |
| `make visual-check` | PASSED (25 screens), twice |

## Remaining discrepancies

See the update section of `fdx-ux-discrepancy-report.md` and
`fdx-implementation-plan.md`: input growth cap, completion line, token
counter, header scroll-away, tool default-view compactness, user prompt
glyph, and the Agents Hub detail/actions.

## Limits

The mock endpoint returns scripted responses. It reproduces the transport
and rendering path, not a real model. Subagent/task rendering, image paste,
mouse and the transcript viewer were still not exercised.
