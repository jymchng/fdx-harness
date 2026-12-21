# fdx UX — Implementation Status (Acceptance Checklist)

Status as of this delivery (repo main). Every claim links to in-repo
evidence: unit suites (`make test`, 22 suites), headless PTY smoke
(`make smoke`), visual harness (`make visual-check`, 25 screens), or
golden frames (`tests/visual/golden/`).

> 2026-12-21 update: a fresh tmux-based reference audit and implementation
> pass is documented in `docs/ux/implementation-report.md`. It adds
> rule-framed input, a measured menu layout, a sectioned responsive Agents
> Hub, a durable flat-storage fix (crash recovery), a runtime-directory
> validation fix, and regenerated golden frames. The reference limitation
> is unchanged: no Claude credentials are available in the sandbox.

## Visual fidelity (mission §22)

- [x] Overall layout matches — zones header/body/status/input/footer;
      goldens 01–03, 17, 24
- [x] Typography (bold/dim/wrap/indent geometry) — `src/render.c`,
      `src/text.c`; goldens 03/05
- [x] Symbols (`✻ ⏺ ⎿ ✓ ✗ ❯ ⏵⏵ ⏸ ╭─╮`) — `src/ux.c`, conversation
      renderer; goldens 08/09/10
- [x] Spacing (message blank-lines, tool grouping, card padding) —
      goldens 08/10
- [x] Message presentation (user `>`, agent `⏺`, system `·`) — goldens 03/17
- [x] Tool presentation — goldens 08/09/15/16
- [x] Input presentation (bordered box, pills, chips) — goldens 19/20,
      mode pills in 21-part-A
- [x] Selectors (model/theme/files/commands) — goldens 11–13
- [x] Permission prompts — golden 10 (numbered card, comment hint)
- [x] Status indicators — status row + header state glyphs (goldens 03 vs 04)
- [x] Responsive behavior — goldens 21/22/24 + live-resize invariant

## Interaction fidelity

- [x] Keyboard shortcuts — full table in `keyboard-shortcuts.md`;
      `test_ux` + smoke
- [x] Input behavior (editing, kill ring, word rules, undo) — `test_ux`
- [x] Multiline input — golden 19
- [x] Paste behavior (800/3, exact chip format, expand) — golden 20;
      chip format aligned to the reference this session
- [x] Slash command discovery — golden 11; `test_ux` registry/filter/ghost
- [x] Autocomplete (commands + files) — goldens 11/12
- [x] Mention interaction with real context resolution — smoke
      (`read @README.md` flows to the tool runtime)
- [x] Scrolling (follow model, no auto-jump, hints) — goldens 05/18
- [x] Expansion/collapse — goldens 15/16
- [x] Permission interaction (1-3/↑↓/Tab/Esc/Shift+Tab) — golden 10;
      `test_approvals`

## Animation fidelity

- [x] Thinking indicators — status row (invariant 04)
- [x] Streaming behavior — goldens 03/24 + invariants 04/06/07
- [x] Tool progress indicators — invariants 06/07 (`⏺` running → `✓`/`⎿`)
- [x] Completion transitions — golden 08 (✓ + elapsed)
- [x] Error transitions — golden 09 (✗ + error line)
- [x] Timing comparable — 120 ms tick; frame set carried as documented
      `[ASSUMPTION]` (reference glyphs unverifiable in this sandbox)
- [x] Animations stop correctly — invariant 23 asserts the spinner is
      GONE after interrupt; unit test: no frame advance when idle
- [x] No unnecessary flicker — diff-flip renderer; single flip per tick

## Functional integrity

- [x] All implemented commands perform real operations (registry → IPC →
      runtime; no simulated success) — smoke + suites
- [x] Tool calls connect to the fdx tool runtime — `src/agent/tools.c`;
      smoke runs real tools
- [x] Mentions resolve real context — session-side resolution; failure
      renders visibly (golden 09)
- [x] Permission dialogs connect to the fdx permission system —
      `test_approvals`/`test_security`
- [x] Model selection connects to the provider runtime — `/model`
      persists + switches
- [x] Agent interactions connect to the execution engine — engine suites
- [x] Session state correct — persistence/recovery suites
- [x] IPC functional — IPC/framing/events/stress suites; **hardened this
      session**: delta coalescing + tail-flush ordering + attach adoption
      (three streaming-integrity fixes, harness-verified)
- [x] Existing fdx features intact — full suite green after every change

## Runtime fixes shipped in this session (caught by the visual harness)

1. `src/session/session_agent.c` — delta coalescing per drain burst
   (backpressure can no longer drop mid-message text).
2. `src/session/session_agent.c` — turn-end flushes the unsent tail
   BEFORE publishing `agent.message.completed`.
3. `src/tui_client.c` + `src/session/session_ipc.c` — mid-stream attach
   adopts the session's streamed message id (`delta_msg_id`/`delta_open`
   in the subscribe response); late same-message tails reopen the
   mirrored message instead of splitting it; delta appends target the
   streamed agent message (never an activity row).
4. `src/app.c` / `src/conversation.c` — paste chip format aligned to the
   reference's exact `[Pasted text #N +K lines]` (writer, renderer,
   parser).

## Known deviations (documented, deliberate)

- Ctrl+G = Agents Hub (fdx multi-session core) — CC uses it for the
  external editor; editor flow planned as Ctrl+X Ctrl+E (P3).
- ANSI-16 theme palettes vs the reference's truecolor tokens; custom
  theme files P3.
- Spinner frame set is the documented community set — exact reference
  frames unverifiable without credentials (flagged, not fabricated).
- Destructive operations always prompt, even in bypass mode (fdx
  security rule takes precedence per mission §11).
- No mouse; no fullscreen alternate-screen renderer (fdx owns the screen
  with diff flips instead); `[`/`v` transcript export P3.
- Vim mode, `/rewind` checkpointing, emoji shortcodes, custom
  keybindings — P2/P3 backlog with design sketches in
  `docs/research/fdx-implementation-roadmap.md`.

## Verification commands

```sh
make            # clean C17 build (-Wall -Wextra -Wshadow)
make test       # 22 suites — ALL PASSED
make smoke      # headless PTY end-to-end — PASSED
make visual-check   # 25 screens (20 golden + 5 invariant) — PASSED
```
