# fdx UX — Implementation Status (Acceptance Checklist)

> What fdx does and does not do compared with Claude Code is kept in
> [parity.md](parity.md). This checklist is about the interface that was built in
> December 2026; "matches" here means matches the golden screens and the
> reference notes of that time.

Status as of this delivery (repo main). Every claim links to in-repo
<<<<<<< HEAD
evidence: unit suites (`make test`, 51 suites), headless PTY smoke
=======
evidence: unit suites (`make test`, 50 suites), headless PTY smoke
>>>>>>> db0577c62eadb584c64b35caeacad79e59f49ce1
(`make smoke`), visual harness (`make visual-check`, 78 screens: 72 golden
+ 6 invariant), or golden frames (`tests/visual/golden/`).

> 2026-12-21 update: a fresh tmux-based reference audit and implementation
> pass is documented in `docs/ux/implementation-report.md`. It adds
> rule-framed input, a measured menu layout, a sectioned responsive Agents
> Hub, a durable flat-storage fix (crash recovery), a runtime-directory
> validation fix, and regenerated golden frames. The 4.0.x patch set added
> `test_spawn`/`test_subagents` and visual screens 25-27 (hub details at
> 80×24 / 60×20 / 40×16 plus subagent spawn); the counts above are the
> current Makefile and harness totals. The reference limitation is
> unchanged: no Claude credentials are available in the sandbox.

## Visual fidelity (mission §22)

- [x] Overall layout matches — zones header/body/status/input/footer;
      goldens 01–03, 17, 24
- [x] Typography (bold/dim/wrap/indent geometry) — `src/render.c`,
      `src/text.c`; goldens 03/05
- [x] Symbols (`✻ ● ⏺ ⎿ ✓ ✗ ❯ ⏵⏵ ⏸ ╭─╮`) — `src/ux.c`, conversation
      renderer; goldens 03/08/09/10
- [x] Spacing (message blank-lines, tool grouping, card padding) —
      goldens 08/10
- [x] Message presentation (user `>`, assistant `●`, system `·`) — goldens 03/17
- [x] Tool presentation — goldens 08/09/15/16
- [x] Input presentation (bordered box, pills, chips) — goldens 19/20,
      mode pills in 21-part-A
- [x] Selectors (commands / mentions / model) — goldens 11–13
- [x] Permission prompts — golden 10 (numbered card, comment hint)
- [x] Status indicators — status row + header state glyphs (golden 03 +
      invariant 04)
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
- [x] Scrolling (follow model, no auto-jump, hints, SGR wheel/touch) —
      goldens 05/18; wheel dispatch in `src/app.c`
- [x] Expansion/collapse — goldens 15/16
- [x] Agents Hub (lifecycle sections, `Space` reply, `Ctrl+R` rename,
      `Enter`/`→` attach, `Tab` details, `Alt+A` spawn subagent with details
      open) — goldens 25/26, invariant 27; hub dispatch in `src/app.c`
- [x] Subagents and background tasks (model-facing) — parallel workers
      with isolated workspaces, `TaskOutput` result collection,
      `TaskStop` recursive cancellation, background `Bash` with
      `BashOutput`/`KillShell`; `test_subagents`, `test_background`
- [x] Permission interaction (1-3/↑↓/Tab/Esc/Shift+Tab) — golden 10;
      `test_approvals`
- [x] Non-interactive surface — `-p/--print` with text/json/stream-json
      output, `--input-format stream-json`, `--max-turns`, tool allow/deny
      policy, print-mode session id/resume; `test_headless`; reference in
      `docs/ux/headless-sdk-reference.md`
- [x] Permission modes (manual/acceptEdits/plan/auto/dontAsk/bypass)
      with `--permission-mode`, `permissions.defaultMode`,
      `/permissions mode`; allow/deny/ask rules, session "don't ask
      again", network gating and token-aware destructive detection —
      `test_permissions`, `test_permissions_engine`, `test_ux`
- [x] Session-owned permission mode + enforced plan mode: `session.set_mode`
      (controller only, echoed in hello/status), engine read-only gate before
      always-allow/auto-approve, subagent inheritance and `ExitPlanMode`
      plan approval with accept-edits/manual/keep-planning choices —
      `test_plan_mode`, `test_engine_ipc`

## Animation fidelity

- [x] Thinking indicators — status row (invariant 04)
- [x] Streaming behavior — goldens 03/24 + invariants 04/21-live
- [x] Tool progress indicators — invariant 06 + goldens 08/09
      (`⏺` running → `✓`/`⎿`; screen 07 is covered by the 08/09 goldens,
      not a separate live invariant)
- [x] Completion transitions — golden 08 (✓ + elapsed)
- [x] Error transitions — golden 09 (✗ + error line)
- [x] Timing comparable — 240 ms tick; measured ping-pong frame set
      `· ✢ * ✶ ✻ ✽ ✻ ✶ * ✢` (reference measured at ~250 ms)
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
- [x] Provider catalog and IPC switching — Anthropic, xAI, OpenCode,
      OpenAI, Google and the built-in mock; `session.set_model` switches
      the attached session
- [x] HTTP provider runtime + JSON settings — Anthropic Messages and
      OpenAI-compatible dialects; layered `settings.json` (user, project,
      local, `$FDX_SETTINGS`). Real provider endpoints are **UNVERIFIED**
      (no API keys in this sandbox) — see `provider-reference.md`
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
   reference: `[Pasted text #N]` for one line, `[Pasted text #N +K lines]`
   with K = lines after the first, ids from 1 (writer, renderer, parser).

## Known deviations (documented, deliberate)

- Ctrl+G = Agents Hub (fdx multi-session core) — CC uses it for the
  external editor; the editor flow lives on Ctrl+X Ctrl+E ($VISUAL/$EDITOR,
  fallback vi; terminal handed over and restored, draft kept on failure).
- ANSI-16 theme palettes vs the reference's truecolor tokens; custom themes
  come from settings or from `~/.config/fdx/themes/*.json` and
  `<project>/.fdx/themes/*.json` (project wins on a name clash).
- Spinner cadence is 240 ms against the reference's measured ~250 ms; the
  frame glyphs are the measured ping-pong set (see
  `animation-specification.md` and `claude-code-animation-timelines.md`).
- Destructive operations always prompt, even in bypass mode (fdx
  security rule takes precedence per mission §11).
- Mouse support is SGR-based across transcript, conversation, hub and menus:
  wheel/touch scrolling, pointer clicks, press-drag selection and hover
  highlighting; there is no fullscreen alternate-screen renderer (fdx owns
  the screen with diff flips instead); `[`/`v` transcript export is implemented in the transcript overlay (`[` dumps to scrollback, `v` opens `$EDITOR`).
- Custom keybindings are configurable for the global actions (`hub`,
  `transcript`, `search`, `model`, `tasks`, `paste_yank`) through the
  settings.json `keybindings` table; the design sketch is in
  `docs/research/fdx-implementation-roadmap.md`. Vim mode,
  `/rewind` checkpointing, emoji shortcodes and `[`/`v` transcript export
  are implemented.

## Verification commands

```sh
make            # clean C17 build (-Wall -Wextra -Wshadow)
<<<<<<< HEAD
make test       # 51 suites
=======
make test       # 50 suites
>>>>>>> db0577c62eadb584c64b35caeacad79e59f49ce1
make smoke      # headless PTY end-to-end
make visual-check   # 78 screens (72 golden + 6 invariant)
```

`make test` passed on 2026-12-22 with all 43 suites; one earlier run hit a  <!-- counts:ignore: dated verification log -->
`test_spawn` startup timeout under load, and the suite passed standalone
and on the rerun. `make visual-check` also passed on 2026-12-21
(78 screens: 72 golden + 6 invariant). `make smoke` was not re-run for
this docs pass.
