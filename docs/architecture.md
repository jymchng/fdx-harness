# How fdx is built

For people who work on fdx. Phase records with more detail:
[PHASE2.md](PHASE2.md) (sessions), [PHASE3.md](PHASE3.md) (engine).

## Sessions

- **One session = one process = one socket.** `fdx-session` binds its own
  endpoint under the runtime directory (`FDX_RUNTIME_DIR` →
  `$XDG_RUNTIME_DIR/fdx` → `/run/fdx/<uid>` → `/tmp/fdx-<uid>` fallback;
  mode 0700, sockets 0600, symlinks rejected). Session ids are random 8-hex.
- **Discovery is the filesystem.** `sockets/*.sock` + `sessions/*.json`
  metadata are independently verified (connect probe + lock-file flock +
  PID-reuse guard); stale entries are cleaned only when confirmed dead.
- **The TUI is disposable.** Quitting fdx detaches its clients and leaves
  every session running. Attaching again restores the conversation from the
  session and resubscribes to events (sequence-numbered replay for missed
  events).
- **Nothing stays behind silently.** On exit fdx prints the sessions that are
  still running. A finished session that nobody has been attached to for
  `idle_stop_minutes` (60) ends its process; the conversation stays on disk
  and `fdx --resume <id>` continues it, with the model's memory of it: after a
  compaction the summary and what came after it, while the screen shows it all.
  The todo list and the permission mode come back too, except that bypassing
  the permissions has to be asked for again; `fdx -p` sets its own mode. Work,
  an open question or a background command keeps a session alive.
- **An id works from any folder.** `fdx --resume <id>` and `fdx -p --resume
  <id>` look in the current folder, in the other git worktrees of its
  repository and then in every other project. The session goes on in its own
  folder, with the settings and the trust of that folder. If the folder is
  gone, the conversation is copied here and fdx says so; `--fork-session`
  always works here. When no folder, or more than one, has the id, fdx says
  `No conversation found with session ID: <id>`. A name is
  looked for in the current folder and in the other worktrees of its
  repository; `--continue` stays with the current folder. A build without SQLite finds the
  conversations that were saved since this came in.
- **Roles.** Each session serves one controller (send/interrupt/approve),
  any number of observers (read + subscribe), and administrators (lifecycle
  stop, rules that restrict). Peer credentials (SO_PEERCRED) authenticate local clients.
- **Protocol.** Length-prefixed JSON envelopes, 8 MiB cap, versioned
  handshake (`system.hello`), request/response + streamed events with
  per-client bounded queues - a slow viewer never blocks an agent.
- **Crash safety.** Session crash → stale entries cleaned, history preserved
  in per-session storage, `fdx session restart <id>` restores identity +
  conversation. TUI crash → nothing happens to the sessions.

Limits are configurable (`[sessions]`, `[ipc]`, `[process]`). See
[PHASE2.md](PHASE2.md) for the PRD compliance map.

## The execution engine

- **Orchestrator.** Submit an objective with `execution.start` (CLI or IPC);
  the planner splits it into a task board with dependencies, selects a
  strategy (`lead_workers` / `specialized` / `parallel`, config-overridable)
  and spawns agents dynamically under `max_concurrent`.
- **Isolated workspaces.** Every writable agent gets its own git worktree
  with its own branch (or a project copy when the project is not a git
  repo). All tool paths are validated against the workspace root; agents
  cannot leave it and cannot see each other's writes.
- **Continuous execution.** The monitor loop observes tool results,
  evaluates acceptance criteria, repairs failed attempts with the failure
  reason, detects stuck agents (repeated identical failures → nudge →
  reassign), restarts crashed agents and reassigns their tasks - never
  silently dropping an agent from the state.
- **Subagents.** Agents delegate with the `Agent` tool, if they want with a
  `model` and an `effort` for that call, and collect results with `TaskOutput`.
  Without a type it is `general-purpose`, which works in the project itself; a
  child inherits its parent's capabilities. `SendMessage` goes on with one that
  has finished. 64 may work at once (32 with 4 GB of memory or less), three
  levels deep ([subagents](ux/subagents.md)).
- **Approvals.** Destructive operations and non-allowlisted commands raise
  requests in the approval center that survive TUI
  disconnects; capability tiers deny outright and cannot be bypassed by
  delegation.
- **Integration + review.** Completed contributions are collected,
  conflicting paths detected (overlap and base drift - conflicting work is
  preserved, never discarded), non-conflicting changes applied to the shared
  project, then build/test validation and the adversarial review run; a
  CRITICAL finding blocks completion until explicitly waived.
- **Persistence + recovery.** Engine state (mission, tasks, agents,
  approvals, findings, workspaces, shared context) and the full event stream
  are persisted (SQLite; dependency-free fallback). A killed session process
  resumes its mission on restart - including integrating work that was
  sitting in an agent workspace when the crash happened.

Inside a session, the subagents have rows below the prompt, `/tasks` lists everything in the background, and `a` there opens the board of agents: `Enter` expands one, `V` shows its conversation, `M` sends it a message, `R` resumes and `S` stops it. See [PHASE3.md](PHASE3.md).

## Adding a provider

Add an entry to `CATALOG` in `src/agent/provider_registry.c` (provider id, label,
suggested model, description, key env var, base URL, dialect). If it speaks one of
the two existing dialects, no transport work is needed. Otherwise implement the
dialect in `src/agent/provider_http.c`, or a new module behind
`src/agent/provider.h`. The engine, UI and permission layers need no changes.

## Source tree

| Path | What is there |
| --- | --- |
| `src/main.c`, `cli.c`, `mcp_cli.c`, `plugin_cli.c`, `update.c` | the command line |
| `src/headless.c` | print mode (`fdx -p`) |
| `src/app.c`, `keymap.c`, `input.c`, `mention.c`, `fileindex.c` | the terminal program: states, keys, commands, editor, `@` picker |
| `src/render.c`, `term.c`, `ux.c`, `statusline.c`, `contextview.c` | drawing, terminal, command table, themes |
| `src/tui_client.c`, `src/ipc/` | the connection to a session |
| `src/session/`, `src/runtime/` | session processes, runtime folder, discovery, sessions over SSH |
| `src/agent/` | model providers, tools, Bash, sandbox, MCP, memory files and notes, compaction, checkpoints |
| `src/engine/` | task board, workspaces, hooks, schedule, approvals, review, integration, persistence |
| `src/config.c`, `managed.c`, `permissions.c`, `trust.c`, `auth.c` | settings, those of the organization, rules, trusted folders, credentials |
| `src/skills.c`, `agents.c`, `plugins.c`, `plugin_store.c`, `styles.c` | what you and projects bring along |
| `src/storage_sqlite.c`, `storage_flat.c` | saved conversations, with SQLite or without |
| `tests/`, `tools/` | [tests](TESTING.md), the stand-in model `tools/mock_anthropic_server.py` |

**Process model:** `fdx` (TUI + manager + CLI) spawns detached `fdx-session`
processes - one per coding session, each owning one UDS endpoint under the runtime
directory. The TUI attaches as a controller (or observer) and mirrors the
conversation from IPC events; agent execution, tools and persistence live entirely
in the session process. Sessions survive TUI/manager exit.

**Execution engine model:** each session process hosts one `Engine`
(`src/engine/`) next to the IPC server: task board, workspace manager, tool
invocation log, background process manager, approval center, mailbox, shared
context, review log and the orchestrator thread. Engine events are drained by the
session loop into protocol events; agent workers are threads of the session
process, each confined to its workspace root by the validated-path tool layer.

**Threading model:** inside a session, the IPC poll loop runs on the main thread,
the agent engine runs in its own pthread, and the orchestrator drives agent
workers through the internal event queue, which the bridge translates into
protocol events. Approval requests block the requesting agent on a condition
variable until a client resolves them over IPC.

**Security:** the runtime directory is 0700 and owned by the uid; sockets are
0600; symlinks are rejected; session ids are validated hex; peer credentials are
checked; role authorization is enforced per method; project-relative path
validation (lexical + `realpath` containment, symlink-aware) blocks traversal;
writes/commands require approval per the permission policy; commands run in your own shell with output caps, timeouts and process-group kill, and in a [sandbox](sandbox.md) if you turn it on; provider credentials are stored only in `~/.fdx/auth/credentials.json`
(0600) and never logged or printed unmasked.

**Persistence:** each session persists its conversation in a per-session storage
namespace (SQLite when available, otherwise an atomic flat file); restarts restore
identity + history. Storage lives in `~/.local/share/fdx/`, engine state in
`~/.local/share/fdx/engine/` (`engine.db`, or atomic JSON snapshots/JSONL streams
without SQLite). v4.0.36 and later releases wrote those files with SQLite, too; a file
that is newer than the database is taken over once and stays where it is.

**Role mapping (MVC + Service):** fdx fits the classic roles, but not inside one process.

| Role | Where it lives | What it does |
|---|---|---|
| Controller | `src/app.c` (IPC calls in `src/tui_client.c`) | event loop, key dispatch, screen/popup state |
| View | `src/render.c`, `src/term.c`, `src/ux.c` | frame composition, cell diff + flip, visual primitives |
| Model | `src/conversation.c`, `src/agent/*`, `src/engine/*`, `src/storage_*.c` | conversation, agent manager, execution engine/task board, storage |
| Service | `src/session/*`, `src/agent/engine.c`, tool runtime, provider runtime | performs work, enforces permissions, persists state |

Controller and View run in the TUI process; Model and Service live in the
independent `fdx-session` process, connected by the versioned IPC protocol over
its Unix domain socket. The TUI holds only a read mirror of the Model. That is not
classic single-process MVC - and that split is exactly what makes the TUI
disposable and lets sessions keep running after it exits.

## Limits

- The built-in provider is simulated and the engine's planner and adversarial
  reviewer are deterministic heuristics - see [PHASE3.md](PHASE3.md) §3. The adversarial reviewer inspects changed
  files but cannot reason about intent.
- CI tests both dialects against stand-ins, not against the real services. What was
  tried by hand is in [ux/provider-reference.md](ux/provider-reference.md#verification-status).
- `Shift+Enter` cannot be detected on most terminals; use `Alt+Enter` or `Ctrl+J`
  for multiline input.
- The change-review screen tracks file changes made through agent tools in this
  session; unrelated working-tree changes belong to your normal git workflow (`git
  status`/`git diff` are available through the agent).
- Pasted text becomes a `[Pasted text #N +K lines]` chip and is expanded into the
  prompt; the expanded box shows at most 10 lines, then a `... (N more lines)`
  marker.
- Mouse support is SGR-based: wheel/touch scrolling, pointer clicks, press-drag
  selection and hover highlighting. There is no alternate fullscreen renderer (fdx
  owns the screen with diff flips).
- The execution engine runs one active mission per session, and agents are threads
  inside the session process - isolation is at the session boundary, as in Phase
  2.
- Code intelligence is heuristic and in-process; there is no LSP client.
- No supervisor daemon is required: orphaned sessions keep running independently by design.
