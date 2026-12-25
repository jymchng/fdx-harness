# fdx Phase 4 — Claude Code Interaction-Model Parity

> History: the record of a finished phase (December 2026). What fdx does today: [ux/parity.md](ux/parity.md).

## Mission

Reverse-engineer Anthropic's Claude Code CLI (installed: official npm package
`@anthropic-ai/claude-code` v2.1.353) and reproduce its UX and interaction
model in fdx through an independent implementation: terminal UI, layout,
keyboard interactions, slash commands, autocomplete, conversation behavior,
tool execution presentation, permission prompts, approvals, context
management, streaming status, animations, scrolling, resize, error
presentation — while preserving fdx's own architecture (multi-session UDS
runtime, provider-independent providers, multi-agent execution engine,
security boundaries).

## What was done

1. **Installed and verified** Claude Code 2.1.353 (`claude --version`,
   `--help`, subcommand helps, `doctor`, `auth status`).
2. **Built the controlled environment**: tmux 3.5a was compiled from source
   (with libevent 2.1.12, ncurses 6.5, byacc) to run the tmux-based
   exploration plan (`tmux new-session -s claude-study -x 80 -y 24`).
3. **Observed everything observable without credentials**: startup
   connectivity-gate screen, doctor output, trust-guard messages, CLI verb
   inventory — raw captures under `docs/research/captures/`.
4. **Environment limitation (documented)**: the sandbox network blocks
   `api.anthropic.com` (HTTP 403 in ~26 ms), so authenticated interactive
   exploration (streaming, tool runs, permission prompts) could not be
   driven live. Those behaviors were reconstructed from the official
   documentation (interactive-mode, commands, permissions, terminal-config,
   tools references) and are tagged `[DOCS]` in every research document, vs
   `[OBSERVED]` for captured facts. Screens behind authentication should be
   re-verified by a user with credentials before claiming `Exact` status.
5. **Wrote the 11 research deliverables** in `docs/research/`:
   overview, commands, mentions, keyboard shortcuts, TUI, animations,
   permissions, tool UX, compatibility matrix, fdx gap analysis,
   implementation roadmap.
6. **Implemented Phase 4** (P0–P2 of the roadmap):

   | Area | Implementation |
   | --- | --- |
   | UX layer | new `src/ux.[ch]`: command registry (22 commands incl. hidden `/heapdump`), prefix+substring filtering, ghost completion with `+N` count, permission model, mode cycle, state-driven spinner (`· ✢ ✳ ✿ ❀` / static `✻`), status verbs, 6 theme presets (dark/light/daltonized/ANSI), collapse notes, paste thresholds (800 chars / 3 lines), history matcher |
   | Editor | kill ring (Ctrl+K/U/W/Y), word motion with CC's two word rules (Alt+B/F/D punctuation-aware, Ctrl+W whitespace), Ctrl+_ undo with bounded snapshot stack |
   | Terminal | Alt-chord parsing (ESC+letter → `K_ALT`) |
   | App | 3-stage Ctrl+C, Ctrl+D double-press exit, Esc interrupt / Esc-Esc draft clear, Ctrl+R inline reverse search (accept/run/cancel semantics), Ctrl+O transcript overlay, `?` help overlay, Ctrl+S stash, Ctrl+T task board, Ctrl+B hub, `!` shell mode (TUI-local exec, output into the session mirror), `#` notes (persisted per session under `~/.local/state/fdx/notes-<id>.md`), Shift+Tab mode cycle with accept-edits/bypass auto-approval (destructive ops always prompt), model/theme pickers, multi-row-aware Up/Down |
   | Commands | /help /clear /compact /context /model /config /status /theme /permissions /agents /tasks /files /diff /undo /memory /rename /resume /export /doctor /new /exit (+ hidden /heapdump) — CC names, fdx semantics |
   | Rendering | `✻` banner header, welcome tips, status row (`✻ <verb>… (esc to interrupt · Ns)`), `⏺/⎿` tool blocks with `✓ Ns`/`✗` markers, detail collapse (>3 lines → `… +N lines (ctrl+o to expand)`), run grouping (`⏺ X ×N`), transcript viewer with `{`/`}` prompt jumps and `?` in-viewer help, CC-style permission card (numbered options, Tab comment field), mode pills (`⏵⏵ accept edits on`), CC footer (`? for shortcuts`, model · cwd · session) |
   | Hardening | `eng_op` conversation update now happens under the agent lock (pre-existing lock gap fixed); smoke-test session cleanup (`pkill --` guard) no longer leaks session processes |

7. **Tests**
   - New suite `tests/test_ux` (registry, ghost/filter, permission model,
     mode cycle, spinner statefulness, paste thresholds, history matcher,
     kill ring/word rules/undo, `⏺/⎿/✓/✗` rendering, collapse, ×N grouping,
     stop-condition stamping).
   - `tests/pty_smoke.py` extended: split-safe escape emulator, proper
     session cleanup, wider boot tolerances, new assertions (CC footer,
     tool-block glyphs, permission card content, footer cwd).
   - New visual harness `tests/visual_capture.py` (8 deterministic golden
     frames at 80×24 with volatile-content normalization; `make visual`
     captures, `make visual-check` verifies).

## Verification log (2026-12-20)

- `make` — clean build, C17, `-Wall -Wextra -Wshadow`, both binaries.
- `make test` — **ALL TESTS PASSED** (22 suites: util, text, diff, config,
  conversation, storage, runtime_dir, registry, json, framing, ipc,
  sessions, recovery, security, stress, taskboard, workspace, toolreg,
  approvals, orchestrator, engine_ipc, recovery2, **ux**).
- `make smoke` — PTY end-to-end flow PASSED (hub → create → run → approval
  card → tool blocks → change review → status), 9+ consecutive passes.
- `make milestone` — two independent sessions over UDS, disconnect, both
  continue — VERIFIED.
- `make visual-check` — 8/8 golden frames identical.

## 4.0.2 update

The current release is the latest `v4.0.N` tag; `fdx --version` prints that
release version (for example `fdx 4.0.35`). Builds without git fall back to
`fdx 4.0`.
What changed since the 4.0.0 Phase 4 delivery is in `CHANGELOG.md` (the
4.0.1 and 4.0.2 entries), and the exact patch commits are in
`git log v4.0.0..v4.0.2`. Current counts and verified status are kept in
`docs/ux/implementation-status.md`.

## Architecture invariants preserved

- One session = one process = one UDS socket; the TUI is a disposable client.
- Sessions survive TUI exit; conversation survives restarts (SQLite/flat).
- Claude Code is not a runtime dependency; no CC code was copied —
  observable interaction patterns only, reimplemented independently in C17.
- Provider runtime, permission engine (deny→ask→allow), multi-agent
  orchestrator and security boundaries untouched (fdx defaults stay
  stricter than CC where they differ: destructive operations always prompt).
