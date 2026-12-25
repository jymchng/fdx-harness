# fdx Phase 3 — Coding Agent Execution Engine

> History: the record of a finished phase (December 2026). How fdx is built today: [architecture.md](architecture.md).

**Status: implemented and verified** — this document maps the Execution
Engine PRD to the shipped code, states what is real, what is simulated, and
what is not implemented, and records the validation evidence.

Phase 3 builds the multi-agent execution engine **on top of the Phase 2
multi-session runtime** without touching its architecture: one session =
one process = one socket, the TUI stays a disposable IPC client, and IPC
remains the only control boundary (PRD rules 1-10, section 24).

---

## 1. What was built

New module layer `src/engine/` (all C17, zero new third-party dependencies
beyond SQLite which was already used for persistence):

| Module | Responsibility | PRD |
|---|---|---|
| `task_board.c` | structured tasks, 9-state machine, dependency graph with cycle prevention, assignment/reassignment, priorities | §7.2 |
| `workspace.c` | workspace manager: git worktrees (own branch), project copies with content-hash manifest, hybrid fallback, reuse of preserved workspaces, change collection | §4 |
| `toolreg.c` | tool invocation log (id, tool, agent, args, status, capped output) | §5.1, §13 |
| `procmgr.c` | background terminal processes: process groups, nonblocking output caps, stdin write, signals, stop, exit codes | §5.3 |
| `codeintel.c` | symbol index, definition and reference lookup (heuristic, dependency-free) | §5.4 |
| `approvals.c` | approval center: risk classification, expiry, explicit approve/reject/cancel, resolves the requesting agent's gate | §6.4 |
| `comm.c` | direct agent messaging (message/help/delegate/report/notify) + searchable shared context | §7.2/7.3 |
| `review.c` | automated review (build/test/diagnostics) + adversarial scan over actually changed files + findings with severities | §11 |
| `integration.c` | change collection, conflict detection (overlap + base drift), apply, workspace-level fallback, never discards | §9 |
| `persist.c` | SQLite engine persistence (snapshots, persistent event stream, tool audit) with PRAGMA-user_version migration; flat-file fallback | §13, §12.5 |
| `orchestrator.c` | strategy selection, planner, dynamic spawn, monitor loop, acceptance criteria, repair, stuck detection, restart/reassign, integration and review phases, checkpoints | §3, §10, §12 |
| `core.c` | engine lifecycle, internal event queue, IPC-facing operations | §14 |

Extensions to existing modules:

- `agent/agent.h` + `manager.c`: per-agent workspace root, role enum
  (planner/researcher/architect/coder/tester/debugger/reviewer/integration),
  capability bitmask (read / workspace-write / shell / git / network),
  pause/resume, restart counter, stuck signature. PRD §3.2B, §6.2/6.3.
- `agent/engine.c`: capability gate (a missing capability denies outright —
  it cannot be approved around, PRD §6.2/19), workspace-aware tool
  execution, combined permission policies (workspace-write automatic,
  allowlisted validation commands, destructive always asks — §6.3), new
  tool dispatch (fs.move/copy/stat/patch/diff, git.*, ci.*, test/build/
  lint/format/diagnostics, terminal.*), tool auditing, stuck signals.
- `agent/tools.c`: extended filesystem tools, git toolset, build/test
  detection (Makefile/package.json/Cargo.toml/pyproject/CMake/meson) and
  runners, path validator accepts creating files in new subdirectories
  while staying symlink-safe.
- `agent/provider_mock.c`: deterministic executor for orchestrator
  directives (`@do: task|message|fail`) so the whole pipeline is usable
  without an API key; `fail` is a test hook for crash recovery.
- `session/*`: engine lifecycle inside the session process, mission-aware
  session state, multi-agent approval/status pumps, engine event bridge,
  persistent event replay across restarts.
- `session/session_ipc.c`: PRD §14.2 method surface (see below) with role
  authorization for every method.
- `main.c`: CLI command groups `execution`, `agent`, `task`, `approval`,
  `review`, `integration`, `workspace`, `tool`.
- `app.c`/`render.c`/`tui_client.c`: in-session Agents panel (Ctrl+T):
  agent list with role/status/workspace, pause/resume/stop, refresh;
  small-screen-first, no permanent dashboard (§15).

## 2. IPC surface (PRD 14.2)

Observer-readable: `agent.list`, `agent.get`, `agent.get_messages`,
`task.list`, `task.get`, `workspace.list`, `tool.list`,
`tool.get_invocations`, `approval.list`, `approval.get`, `review.list`,
`review.get`, `integration.get`, `execution.status`, `context.search`,
`context.list`, `terminal.list` plus the Phase 2 read methods.

Controller-only: `agent.create`, `agent.message`, `agent.pause`,
`agent.resume`, `agent.stop`, `task.create`, `task.assign`,
`task.cancel`, `task.priority`, `tool.execute`, `approval.respond`,
`execution.start`, `execution.interrupt`, `execution.resume`,
`context.publish`, `review.waive` plus the Phase 2 controller methods.

Events (persistent, sequence-numbered, replayable via
`session.get_events_since`, retained across restarts in SQLite):
`mission.started/planned/state/completed/failed/blocked`,
`task.created/assigned/completed/failed/cancelled/repair/reassigned`,
`agent.created/started/progress/completed/failed/stopped/stuck/message`,
`tool.*` (via invocation log), `approval.requested/granted/rejected/
cancelled/expired`, `workspace.modified/conflict`, `integration.started/
completed`, `validation.started/completed`, `review.finding/waived`,
`context.published`, `execution.interrupted/resumed`.

## 3. Honest account: real vs simulated

**Real, executed code:** task board and dependency scheduling; agent
threads with capability and approval gates; isolated workspaces (real
`git worktree add` with own branches; real filtered project copies with a
content-hash manifest); all filesystem tools (write/create/edit/patch/
move/copy/stat/diff) with path-safety; background process manager with
process groups; git tools running real git; build/test/lint/format
detection and execution against real build systems; code intelligence
over real files; the approval center (records, expiry, resolution,
persistence); direct messaging and shared context; integration with
overlap + base-drift conflict detection and content-level merging;
automated review running real builds/tests; the deterministic adversarial
scan (secrets, unsafe C string calls, swallowed exceptions, debug
leftovers, unfinished-work markers); SQLite persistence with migrations
and event replay; crash recovery of session processes (kill -9) with
mission resume.

**Simulated (documented design):** the "model" behind agents is the
rule-based simulated provider (`provider_mock.c`) executing structured
plans; the planner is a heuristic clause splitter/classifier, not an LLM;
the adversarial reviewer is a deterministic scanner, not a model. These
exercise the full orchestration/integration/recovery machinery honestly
and deterministically; wiring a real provider through `provider.h`
(see README Phase 2 section) plugs it into the same engine without
changes.

**Not implemented in this phase (explicit):**
- LSP server integration (PRD 5.4 "LSP integration"): code intelligence
  is heuristic in-process; no external LSP client.
- Network-capable tools: the `network` capability exists and is enforced
  (default off, PRD 6.2), but no network tool is bundled.
- Delegated sub-agent spawning by workers (PRD 3.2D delegation): the
  orchestrator spawns and reassigns dynamically; worker-initiated
  delegation messages arrive in the worker's queue and are answered, but
  they do not spawn nested agents. `max_delegation_depth` is enforced at
  the config level and the guard is in place for the spawn path.
- A deterministic repair loop that reads arbitrary compiler errors and
  edits code: repair currently re-runs the task with the failure reason
  (PRD 10.2 REPAIR) and escalates after the configured attempts.

## 4. Validation evidence

`make test` — 17 suites, all passing:

```
test_util test_text test_diff test_config test_conversation test_storage      (Phase 1)
test_runtime_dir test_registry test_json test_framing test_ipc                (Phase 2)
test_sessions            (PRD §29 milestone: two independent sessions)
test_recovery test_security test_stress                                   (Phase 2)
test_taskboard test_workspace test_toolreg test_approvals                 (Phase 3 units)
test_orchestrator      (multi-agent mission e2e, conflict, quality gate)
test_engine_ipc        (PRD §21.3 Tests 1/2/4/7 over real UDS sessions)
test_recovery2         (PRD Test 5 + §12: crash restart, persistence, kill -9)
ALL TESTS PASSED
```

`make smoke` — PTY-driven UI flow: SMOKE TEST PASSED.

`make milestone` — Phase 2 milestone: two independent session processes,
separate UDS clients, disconnect, sessions keep operating: VERIFIED.

`make milestone3` — Phase 3 milestone demo (25 checks, 0 failures):
basic task → multi-agent parallel mission with isolated workspaces →
integration report → build/test validation → permission gate →
interrupt/resume → TUI-disconnect survival → adversarial review blocks a
CRITICAL finding until explicitly waived → clean shutdown.

Key behaviours demonstrated by the suites:

- Multi-agent runtime: parallel strategy spawns coder + tester agents
  under `max_concurrent`; each coder works in its own workspace; tasks
  carry dependencies (validation depends on code tasks); the mission
  report records applied changes and validation results.
- Workspace isolation: two worktrees/copy workspaces cannot see each
  other's writes; `tools_validate_path` blocks traversal and symlink
  escapes from every workspace root.
- Conflicts: two contributions to the same path with different content →
  one applied, the other recorded as a workspace conflict and preserved
  (never discarded).
- Quality gate: a hardcoded secret in an agent artifact yields a
  CRITICAL finding → mission BLOCKED → explicit waive → resume →
  COMPLETED.
- Permission enforcement: an approval request appears, is rejected, and
  the operation does not execute; a missing capability denies without an
  approval offer (cannot be bypassed through delegation).
- Failure recovery: a crashed agent (provider test hook) is detected,
  the task is reattempted by a fresh agent with context, the crashed
  agent remains visible as FAILED, and the artifact still lands.
- Crash of the whole session process (kill -9) mid-mission: on restart
  the engine snapshot restores mission/tasks/findings/context, unfinished
  tasks become re-assignable, the persistent event stream is replayed,
  the mission completes and the artifact is integrated via the
  workspace-level collection fallback.
- TUI disconnection: with zero clients attached the mission keeps
  running and completes; a reconnecting client reconstructs state and
  replays events published during the disconnect.

## 5. Configuration

New sections in `config/config.example.toml` (all validated, invalid
values fall back to documented defaults — PRD §16):

```toml
[agents]          max_concurrent, dynamic_spawn, max_delegation_depth
[orchestration]   strategy = dynamic|lead_workers|specialized|parallel, continuous_execution
[workspace]       strategy = hybrid|worktree|copy|none, preserve_on_failure, cleanup_completed
[permissions]     mode = autonomous|allowlist|always_ask|tiers, network
[execution]       max_runtime_seconds, detect_stuck_agents, automatic_restart
[review]          automated, adversarial, block_on_critical
[integration]     strategy, require_validation
```

Engine persistence lives in `~/.local/share/fdx/engine/engine.db`
(tables `engine_snapshots`, `engine_events`, `engine_tools`, `engine_taken`;
`PRAGMA user_version = 2`). When SQLite is unavailable the same data is
kept under `~/.local/share/fdx/engine/` as atomic JSON snapshots and
JSONL streams.

## 6. Known limitations

- One active mission per session at a time (PRD: the orchestrator
  determines completion; queued submission is rejected with a clear
  error until the mission finishes).
- Agents are threads inside the session process (PRD §2 architecture);
  an agent "crash" is a failed provider run, recovered by the restart
  policy. Process-level isolation is at the session boundary, as in
  Phase 2.
- The adversarial reviewer is deterministic; it inspects the changed
  files with the checks listed above and cannot reason about intent.
- `cleanup_completed = true` removes workspaces after success; the
  default keeps them (PRD §16 example default is `false`).
- Background processes are capped (16 running, 256 KiB output ring per
  process) and are killed with the session.
