# fdx

[![License: MIT](https://img.shields.io/badge/license-MIT-yellow.svg)](LICENSE)
![Language: C17](https://img.shields.io/badge/language-C17-blue.svg)
![Platform: Linux | macOS](https://img.shields.io/badge/platform-Linux%20%7C%20macOS-lightgrey.svg)
![Tests: passing](https://img.shields.io/badge/tests-passing-brightgreen.svg)

**A lightweight, terminal-based agentic coding environment — single-column, keyboard-first, conversation-centric.** Version 4.0 (Phase 4: Claude Code interaction-model parity on the Phase 3 execution engine + Phase 2 multi-session runtime).

fdx lets you interact with AI agents that build, modify, debug, understand and maintain software projects. The entire application revolves around a conversational interface: you describe what you want, the agent inspects the codebase, plans the work, executes tools, modifies files, runs commands and reports back — while you observe and stay in control.

**Phase 4 (Claude Code UX parity):** the interaction model was reverse-engineered from the installed Claude Code CLI v2.1.336 and its official documentation, then reimplemented natively — slash-command registry with argument hints and ghost completion, `!` shell mode, `#` notes, `@` file mentions, `[Pasted text #N]` chips, Ctrl+R history search, Ctrl+O transcript viewer, `?` help overlay, 3-stage Ctrl+C, Esc/Esc-Esc semantics, readline kill ring (Ctrl+K/U/W/Y, Alt+B/F/D), numbered permission prompts with a Tab comment field, Shift+Tab permission modes, state-driven spinner with status verbs, `⏺/⎿` tool-call presentation with collapse and run grouping, model/theme pickers, `/context`, `/compact`, `/doctor`, `/export` and friends. Research notes: `docs/research/` (11 documents incl. the compatibility matrix) and the UX deliverable set `docs/ux/` (16 documents: layout, typography, input, keyboard, slash commands, mentions, response/tool/permission presentation, animation, scrolling, responsive behavior, visual regression tests, compatibility matrix, implementation status — each tagging observed vs documented vs inferred behavior and known deviations). Visual regression: `make visual-check` (24 screens, 20 golden frames + 4 invariant runs). fdx remains fully provider-independent and multi-session — Claude Code is the UX reference, never a runtime dependency.

**Phase 3:** every session now hosts a full **coding agent execution engine**: an orchestrator plans your objective into a task board, spawns specialized agents (coder / tester / researcher / reviewer / integration) in isolated workspaces (git worktrees or project copies), monitors them, integrates their changes with conflict detection, runs quality validation and an adversarial review, and keeps everything persistent and recoverable — while you supervise, interrupt, redirect or approve from the same small TUI.

**Phase 2:** every coding session is an *independent process* with its own Unix Domain Socket, lifecycle and persisted conversation. The TUI is a disposable IPC client: close the terminal, come back later, and reattach to any session — it kept working the whole time.

```
┌────────────────────────────────────────────────────────────┐
│ fdx / Agents Hub                                   3 sessions│
├────────────────────────────────────────────────────────────┤
│ ACTIVE                                                     │
│ › ● session-a91f4e2c                              RUNNING  │
│     Build authentication                                   │
│     ~/projects/api                                         │
│                                                            │
│   ● session-b82e1d7a                              RUNNING  │
│     Refactor frontend                                      │
│     ~/projects/web                                         │
│                                                            │
│   ! session-c73d9f10                              WAITING  │
│     Review database migration                              │
│     ~/projects/cli                                         │
├────────────────────────────────────────────────────────────┤
│ ↑↓ Navigate   ENTER Attach   N New   D Detach   Q Quit     │
│ Ctrl+G Agents Hub ← 3 sessions      sessions over UDS      │
└────────────────────────────────────────────────────────────┘
```

## Quick start

```sh
make            # builds ./fdx (TUI + CLI) and ./fdx-session (session process)
./fdx           # Agents Hub: attach to live sessions or press N to create one
./fdx ~/code    # ...rooted at a specific project directory
make test       # 17 suites: units, IPC, sessions, engine, recovery
make smoke      # headless PTY end-to-end test of the full UI flow
make milestone  # Phase 2 milestone demo (two independent sessions)
make milestone3 # Phase 3 engine milestone demo (25 end-to-end checks)

# headless session management
./fdx session create --project ~/projects/api --task "Implement auth"
./fdx session list
./fdx session attach a91f4e2c     # opens the TUI attached to that session
./fdx session inspect a91f4e2c
./fdx session stop|kill|restart <id>
./fdx runtime info

# execution engine (per session)
./fdx execution start a91f4e2c "create src/auth.c and run the build and tests"
./fdx execution status|interrupt|resume a91f4e2c
./fdx agent list|create|message|pause|resume|stop a91f4e2c [...]
./fdx task list|create|assign|cancel a91f4e2c [...]
./fdx approval list|respond a91f4e2c [approval-id approve|reject]
./fdx review list|waive a91f4e2c [finding-id]
./fdx integration report a91f4e2c
./fdx workspace list a91f4e2c
./fdx tool list|exec a91f4e2c [tool] [args...]
```

Requires: a POSIX system (Linux/macOS), a UTF-8 terminal, C17 compiler, pthreads.
SQLite is used for persistence when `sqlite3.h` is present at build time (auto-detected by the Makefile); otherwise a dependency-free session-file backend is compiled instead.

## The multi-session runtime (Phase 2)

- **One session = one process = one socket.** `fdx-session` binds its own
  endpoint under the runtime directory (`FDX_RUNTIME_DIR` →
  `$XDG_RUNTIME_DIR/fdx` → `/run/fdx/<uid>` → `/tmp/fdx-<uid>` fallback;
  mode 0700, sockets 0600, symlinks rejected).
- **Discovery is the filesystem.** `sockets/*.sock` + `sessions/*.json`
  metadata are independently verified (connect probe + lock-file flock +
  PID-reuse guard); stale entries are cleaned only when confirmed dead.
- **The TUI is disposable.** Quitting fdx detaches its clients and leaves
  every session running. Attaching again restores the conversation from the
  session and resubscribes to events (sequence-numbered replay for missed
  events).
- **Roles.** Each session serves one controller (send/interrupt/approve),
  any number of observers (read + subscribe), and administrators (lifecycle
  stop). Peer credentials (SO_PEERCRED) authenticate local clients.
- **Protocol.** Length-prefixed JSON envelopes, 8 MiB cap, versioned
  handshake (`system.hello`), request/response + streamed events with
  per-client bounded queues — a slow viewer never blocks an agent.
- **Crash safety.** Session crash → stale entries cleaned, history preserved
  in per-session storage, `fdx session restart <id>` restores identity +
  conversation. TUI crash → nothing happens to the sessions.

See `docs/PHASE2.md` for the Phase 2 PRD compliance map and
`docs/PHASE3.md` for the execution engine map, honest real-vs-simulated
account and validation evidence.

## The execution engine (Phase 3)

- **Orchestrator.** Submit an objective (`execution.start`, a task from
  the conversation, or `N` → task in the TUI); the planner splits it into
  a task board with dependencies, selects a strategy
  (`lead_workers` / `specialized` / `parallel`, config-overridable) and
  spawns agents dynamically under `max_concurrent`.
- **Isolated workspaces.** Every writable agent gets its own git worktree
  with an own branch (or a project copy when the project is not a git
  repo). All tool paths are validated against the workspace root; agents
  cannot leave it and cannot see each other's writes.
- **Continuous execution.** The monitor loop observes tool results,
  evaluates acceptance criteria, repairs failed attempts with the failure
  reason, detects stuck agents (repeated identical failures → nudge →
  reassign), restarts crashed agents and reassigns their tasks — never
  silently dropping an agent from the state.
- **Approvals.** Destructive operations and non-allowlisted commands raise
  requests in the approval center (risk + expiry) that survive TUI
  disconnects; capability tiers deny outright and cannot be bypassed by
  delegation.
- **Integration + review.** Completed contributions are collected,
  conflicting paths detected (overlap and base drift — conflicting work
  is preserved, never discarded), non-conflicting changes applied to the
  shared project, then build/test validation and the adversarial review
  run; a CRITICAL finding blocks completion until explicitly waived.
- **Persistence + recovery.** Engine state (mission, tasks, agents,
  approvals, findings, workspaces, shared context) and the full event
  stream are persisted (SQLite; dependency-free fallback). A killed
  session process resumes its mission on restart — including integrating
  work that was sitting in an agent workspace when the crash happened.

```
┌────────────────────────────────────────────────────────────┐
│ fdx / Agents (Ctrl+T inside a session)                     │
├────────────────────────────────────────────────────────────┤
│ › ● coder-2      Working · coder                           │
│     Inspecting workspace                                  │
│     workspace: ~/proj/.fdx/workspaces/coder-2             │
│   ● coder-3      Working · coder                           │
│   ● tester-4     Working · tester                          │
│   ✓ reviewer-5   Completed · reviewer                      │
├────────────────────────────────────────────────────────────┤
│ ↑↓ Agent   P Pause   R Resume   S Stop   F Refresh  Esc    │
└────────────────────────────────────────────────────────────┘
```

## What works today

| Area | Status |
|---|---|
| Orchestrator: strategies, planner, task board, dynamic spawn | done (Phase 3) |
| Agent lifecycle: roles, capability tiers, pause/resume/stop | done (Phase 3) |
| Workspace isolation: worktrees + copies + hybrid, path safety | done (Phase 3) |
| Tool runtime: fs/git/terminal/build/test/codeintel + audit log | done (Phase 3) |
| Approval center: risk, expiry, persistence, per-agent caps | done (Phase 3) |
| Agent messaging + searchable shared context | done (Phase 3) |
| Integration: conflict detection, apply, never discard | done (Phase 3) |
| Automated + adversarial review, findings, critical gate | done (Phase 3) |
| Continuous execution: acceptance, repair, stuck detection | done (Phase 3) |
| Recovery: restart/reassign, checkpoints, kill -9 resume | done (Phase 3) |
| Engine persistence (SQLite) + persistent event replay | done (Phase 3) |
| Engine CLI + in-session Agents panel (Ctrl+T) | done (Phase 3) |
| Multi-session runtime: independent session processes over UDS | done (Phase 2) |
| Filesystem discovery + stale detection + registry | done (Phase 2) |
| Versioned framed IPC protocol + handshake + event streaming | done (Phase 2) |
| Controller lease + observer/admin roles + peer auth | done (Phase 2) |
| Agents Hub of real session processes; attach/detach/reconnect | done (Phase 2) |
| Headless CLI: session list/create/stop/kill/restart/inspect | done (Phase 2) |
| Single-column TUI (header / conversation / input / footer) | done |
| Conversation: `>` user messages, `●` agent responses, wrapping | done |
| Consolidated tool activity (`✓ Read 2 files · main.c, server.c`) | done |
| Streaming-style incremental rendering + spinner (`⠋`) | done |
| Independent scrolling (PgUp/PgDn/Home/End, auto-follow, scroll hint) | done |
| Multiline input, history, Ctrl+A/E/U, bracketed paste | done |
| Pasted text → compact `[Pasted Text #N · L lines]` refs, Ctrl+O expand | done |
| Slash commands + `/` suggestion popup | done |
| `@` file references with fuzzy suggestions | done |
| Approval prompts (allow once / always / reject), destructive detection | done (over IPC in Phase 2) |
| Agents Hub (Ctrl+G): statuses, create (N), switch, independent state | done (real processes in Phase 2) |
| Change Review (`/diff`): unified diff, +/- stats, accept (A), revert (R) | done |
| Persistence across restarts (SQLite or session files, per session) | done |
| Agent engine: background threads, event queue, cancellation (Ctrl+C) | done (runs in session process) |
| Tool registry: fs / search / execution / git with path-safety | done |
| Provider abstraction + **simulated backend** (see below) | done |
| Config file (`~/.config/fdx/config.toml`) | done |
| 40×15 terminals, resize handling, no-color mode | done |

## The simulated backend

fdx ships with a **rule-based simulated provider** (`provider_mock.c`) so the entire pipeline — streaming responses, tool calls, approvals, change tracking, the Agents Hub — is fully usable **without any API key**. It really reads, searches, creates and runs things in your project:

```
list the files          inspect the project structure
read @src/main.c        read and outline a file
search TODO             search across the project
create notes.txt        create a file (asks approval)
add a comment to @src/main.c   edit a file (asks approval)
run make                execute a command (asks approval)
git status / git diff / git log
anything else           grounded plan for the task
```

### Adding a real model provider

`src/agent/provider.h` defines the abstraction (PRD §16.4): a provider drives the agent loop and emits `text` chunks, `op` status and tool calls through `AgentOps`; the engine handles permissions, execution, activity consolidation and change tracking. To add, say, an OpenAI-compatible provider:

1. Add `src/agent/provider_openai.c` implementing `Provider *provider_openai_new(const Config*)`.
2. Authenticate with `FDX_API_KEY`, stream SSE with libcurl, translate the model's tool-call JSON into `ops->tool(...)` calls, map token usage/errors.
3. Register it in `mgr_create_idle()` (`src/agent/manager.c`) behind an env/config switch.

No UI or engine changes are needed — consolidated activity, approvals and diffs work with any provider.

## Providers and settings

`/model` lists the provider catalog (Anthropic, xAI, OpenCode, OpenAI, Google and the built-in mock) and switches the attached session over IPC. External providers run over HTTP through the provider runtime (`src/agent/provider_http.c`): the Anthropic Messages dialect for Anthropic, and OpenAI-compatible `/chat/completions` for xAI/OpenCode/OpenAI/Google. Prompt caching follows the dialect (explicit `cache_control` breakpoints for Anthropic, stable prefixes for the rest). API keys come from each provider's environment variable (`ANTHROPIC_API_KEY`, `XAI_API_KEY`, `OPENCODE_API_KEY`, ...); details in `docs/ux/provider-reference.md`.

Configuration also accepts Claude-Code-style JSON settings, in precedence order: `~/.config/fdx/settings.json`, `<project>/.fdx/settings.json`, `<project>/.fdx/settings.local.json`, `$FDX_SETTINGS` (keys `model`, `provider`, `baseUrl`, `env`). Environment variables keep per-key precedence.

## Keys

| Key | Action |
|---|---|
| `Enter` | Send message / accept popup item / attach in hub / start session |
| `Alt+Enter` or `Ctrl+J` | Insert newline (Shift+Enter is terminal-dependent; most terminals cannot send it) |
| `Ctrl+C` | Interrupt the running agent, reject an approval, or clear input |
| `Ctrl+U` / `Ctrl+A` / `Ctrl+E` | Clear input / cursor to start / cursor to end |
| `Ctrl+G` | Agents Hub |
| `Ctrl+O` | Expand/collapse the most recent pasted text |
| `Ctrl+L` | Redraw screen |
| `PgUp`/`PgDn`/`Home`/`End` | Scroll conversation |
| `↑`/`↓` | Input history, popup/hub/diff navigation |
| `N` / `D` / `Q` (in hub) | New session / detach / quit |
| `@` | File reference popup (fuzzy) |
| `/` | Command popup |
| `Esc` | Close popup / leave screen / reject |

Slash commands: `/help /clear /model /agents /new /files /diff /undo /status /exit`.

## Configuration

`~/.config/fdx/config.toml` (see `config/config.example.toml`):

```toml
[general]
theme = "dark"            # "mono"/"none" disables colors
show_timestamps = false
auto_scroll = true

[agent]
default_model = "default"
max_iterations = 50
max_concurrent_agents = 4

[ui]
animation = true
show_activity = true

[permissions]
auto_approve_reads = true    # file reads/searches/listings run without prompting
auto_approve_writes = false  # writes/creates/edits/deletes ask for approval
auto_approve_commands = false

# --- Phase 3: execution engine ---
[agents]
max_concurrent = 5           # agents running at once per session
dynamic_spawn = true

[orchestration]
strategy = "dynamic"         # dynamic | lead_workers | specialized | parallel

[workspace]
strategy = "hybrid"          # hybrid (worktree, else copy) | worktree | copy | none

[execution]
max_runtime_seconds = 3600
detect_stuck_agents = true
automatic_restart = true

[review]
adversarial = true           # scan changed files for defects
block_on_critical = true     # CRITICAL findings block completion
```

Destructive commands (`rm -rf`, `git reset --hard`, `sudo`, forks bombs, …) always require explicit approval, even when `auto_approve_commands = true`.

## Architecture

```
src/
├── main.c              entry point: TUI + session CLI (fdx session ...)
├── app.c/h             state machine (ST_*), key dispatch, slash commands, event loop
├── tui_client.c/h      TUI-side IPC client: attach, event pump, conversation mirror
├── render.c            single-column composition: header/conversation/input/footer,
│                       Agents Hub, Approval, Change Review, New Session screens
├── term.c/h            termios raw mode + ANSI cell-buffer renderer (double-buffered,
│                       flicker-free diff repaint), key/bracketed-paste parsing
├── text.c/h            UTF-8 decoding, display widths (CJK-aware), word wrap
├── conversation.c/h    message model (user/agent/activity/pasted/error/system)
│                       with per-message render caches
├── input.c/h           line editor with history and multiline support
├── config.c/h          TOML-subset parser for config.toml
├── permissions.c/h     approval requests + destructive-command detection
├── events.c/h          thread-safe event queue (agent threads → UI thread)
├── diffutil.c/h        Myers O(ND) diff → unified diffs + add/del stats
├── log.c/h             leveled logging (sessions: ~/.local/state/fdx/sessions/<id>.log)
├── storage.h           persistence API
├── storage_sqlite.c    SQLite backend (agents/messages/attachments)
├── storage_flat.c      dependency-free session-file fallback
├── util.c/h            strbuf, paths, filesystem helpers, fuzzy match
├── runtime/            Phase 2 runtime subsystem
│   ├── runtime_dir.c   /run → XDG → /tmp resolution, 0700 + symlink safety
│   ├── metadata.c      atomic session metadata JSON + manager/session locks
│   └── discovery.c     registry scan, liveness probes, stale cleanup
├── ipc/                Phase 2 IPC protocol
│   ├── json.c          RFC 8259 parser/serializer
│   ├── framing.c       [4B BE length][payload], partial r/w, 8 MiB cap
│   ├── socket.c        UDS create/connect, 0600, peer credentials
│   ├── server.c        poll() server, per-client bounded queues (backpressure)
│   ├── client.c        connect + handshake + request/response + event buffer
│   ├── protocol.c      envelope helpers
│   └── events.c        session event log with sequence numbers + replay
├── session/            Phase 2 session process + manager
│   ├── session.c       socket-owning session core + lifecycle + graceful shutdown
│   ├── session_ipc.c   PRD §9 method dispatch + role authorization
│   ├── session_agent.c engine ↔ IPC bridge (deltas, activity, approvals)
│   ├── session_main.c  fdx-session executable
│   └── manager.c       spawn/discover/attach/stop/kill/restart + health pings
└── agent/
    ├── agent.h         Agent/AgentMgr models and statuses
    ├── manager.c       lifecycle, per-agent queues, change tracking
    ├── engine.c        agent thread: provider loop, approval gate,
    │                   activity consolidation, cancellation
    ├── tools.c         filesystem/search/execution/git tools with path validation
    ├── provider.h      provider abstraction (AgentOps)
    └── provider_mock.c simulated backend
```

**Execution engine model** (Phase 3): each session process hosts one
`Engine` (`src/engine/`) next to the IPC server: task board, workspace
manager, tool invocation log, background process manager, approval
center, mailbox, shared context, review log and the orchestrator thread.
Engine events are drained by the session loop into protocol events; agent
workers are threads of the session process, each confined to its
workspace root by the validated-path tool layer.

**Process model** (Phase 2, PRD §3/§5): `fdx` (TUI + manager + CLI) spawns detached
`fdx-session` processes — one per coding session, each owning one UDS endpoint under
the runtime directory. The TUI attaches as a controller (or observer) and mirrors the
conversation from IPC events; agent execution, tools and persistence live entirely in
the session process. Sessions survive TUI/manager exit.

**Threading model**: inside a session, the IPC poll loop runs on the main thread and
the agent engine executes in its own pthread, communicating through the internal
event queue which the bridge translates into protocol events. Approval requests block
the engine thread on a condition variable until a client resolves them over IPC.

**Security** (PRD §23/§15): the runtime directory is 0700 and owned by the uid;
sockets are 0600; symlinks are rejected; session ids are validated hex; peer
credentials are checked; role authorization is enforced per method; project-relative
path validation (lexical + `realpath` containment, symlink-aware) blocks traversal;
writes/commands require approval per the permission policy; commands run via
`/bin/sh -c` in the project directory with output caps, timeouts and process-group
kill; no credentials are stored or logged.

**Persistence** (PRD §11): each session persists its conversation in a per-session
storage namespace (SQLite when available, otherwise an atomic flat file); restarts
restore identity + history; storage lives in `~/.local/share/fdx/`.

## Testing

- `make test` — unit tests (string/UTF-8/wrap, diff, config, conversation,
  persistence) plus Phase 2 suites: runtime directory security
  (`test_runtime_dir`), metadata/registry/discovery (`test_registry`), JSON
  (`test_json`), framing (`test_framing`), protocol over real UDS
  (`test_ipc`), the PRD milestone with two independent session processes
  (`test_sessions`), crash recovery (`test_recovery`), security
  (`test_security`) and load (10 sessions × 3 clients, `test_stress`) —
  plus Phase 3 suites: task board (`test_taskboard`), workspaces
  (`test_workspace`), tools/processes/code intel (`test_toolreg`),
  approvals/messaging/findings (`test_approvals`), the in-process
  multi-agent mission with integration + quality gate
  (`test_orchestrator`), the PRD §21 end-to-end flows over real session
  processes (`test_engine_ipc`) and failure recovery incl. kill -9
  (`test_recovery2`).
- `make smoke` — `tests/pty_smoke.py` drives the real binary in a
  pseudo-terminal through a full multi-session flow (session creation,
  attach, tool runs, `@` references, approvals over IPC, hub of live
  sessions, second session, diff review, status, clean exit) and asserts on
  the reconstructed screen.
- `make milestone` — CLI end-to-end run of the PRD §29 milestone:
  two independent sessions, separate UDS clients, messages to both,
  disconnect, both sessions keep operating.
- Session logs land in `~/.local/state/fdx/sessions/<id>.log`
  (`FDX_LOG_LEVEL=debug` for detail).

## Known limitations

- The bundled provider is simulated (see above); no HTTP client is bundled — wire a real provider through the abstraction.
- `Shift+Enter` cannot be detected on most terminals; use `Alt+Enter` or `Ctrl+J` for multiline input.
- The change-review screen tracks file changes made through agent tools in this session; unrelated working-tree changes belong to your normal git workflow (`git status`/`git diff` are available through the agent).
- Expanded pasted text previews up to 10 lines with a `... (N more lines)` marker.
- Mouse input is intentionally unsupported.
- A future optional supervisor daemon (PRD §27) is not required; orphaned sessions keep running independently by design.
- `/compact` is deferred until provider integration lands in the session process.
- The bundled provider is simulated; the engine's planner and adversarial
  reviewer are deterministic (see `docs/PHASE3.md` section 3 for the
  honest real-vs-simulated account).

## License

MIT — see `LICENSE`.
