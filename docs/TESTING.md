# fdx Testing Guide

## Unit / integration suites

```sh
make test          # all 22 suites
```

| Suite | Covers |
| --- | --- |
| test_util | string/path/fs helpers, xstrdupf |
| test_text | UTF-8 width/decode, segments, wrap |
| test_diff | diff parsing/rendering |
| test_config | TOML config loading, defaults |
| test_conversation | message model, caches, render invariants |
| test_ux | Phase 4 UX layer: commands, ghost completion, permission model, modes, spinner, paste chips, kill ring, word rules, tool-block rendering, grouping |
| test_storage | SQLite/flat persistence |
| test_runtime_dir | runtime dir resolution + symlink rejection |
| test_registry | session registry |
| test_json | IPC JSON codec |
| test_framing | length-prefixed frames |
| test_ipc | UDS server/client |
| test_sessions | session lifecycle |
| test_recovery / test_recovery2 | crash recovery, disconnect-during-mission |
| test_security | permission enforcement, path boundaries |
| test_stress | bounded queues under load |
| test_taskboard / test_workspace / test_toolreg / test_approvals / test_orchestrator / test_engine_ipc | execution engine |

## End-to-end

```sh
make smoke      # PTY-driven UI flow with on-screen assertions
make milestone  # two independent sessions over UDS (PRD milestone)
```

The smoke test reconstructs the visible screen from the ANSI stream and
asserts: hub contents, session creation, `/help` output, file mentions,
the Claude Code-style permission card (numbered options), tool blocks
(`⏺` header, `⎿` result), footer hints and the status panel. Its escape
emulator buffers incomplete sequences so read boundaries cannot corrupt
frames; leaked session processes are cleaned up with
`pkill -f -- '--runtime-dir …'`.

## Visual regression (mission section 20 — 24 screens)

```sh
make visual         # (re)capture goldens + invariant samples
make visual-check   # verify (CI): 20 golden byte-diffs + 5 live invariants
```

`tests/visual_capture.py` drives the real fdx binary in a PTY (80x24 main
run + 60x20 narrow run) through all 24 directive screens: initial screen,
empty conversation, user message, assistant streaming, long response, tool
invocation/execution/completion/failure, permission request, command and
mention autocomplete, model selector, help view, expanded/collapsed tool
output, long/scrolled conversation, multiline input, pasted content,
terminal resize (held state + during active generation), narrow terminal,
interrupted response, completed response.

Two verification modes: deterministic screens are compared byte-for-byte
against `tests/visual/golden/` (normalized for session ids, temp dirs,
elapsed seconds, timestamps); streaming-timing screens (04, 06, 07,
21-live, 23) are verified with repeated-sample invariant assertions. The
harness gates captures on the runtime idle signal (header status glyph)
and screen stability, making the check robust under machine load.
Screens are documented in `docs/ux/visual-regression-tests.md`.

## Notes on flakiness

All PTY tests tolerate slow CI machines (waits are generous); unit suites
are deterministic. If `make smoke` fails once under heavy parallel load,
re-run it serially before investigating. Session processes outlive the TUI
by design (PRD Rule 2) — the test harness stops them explicitly.
