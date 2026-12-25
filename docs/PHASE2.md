# fdx Phase 2 — Multi-Session Agentic Coding Runtime

> History: the record of a finished phase (December 2026). How fdx is built today: [architecture.md](architecture.md).

Implementation notes and PRD compliance map. Phase 2 separates the user
interface from agent execution: every coding session is an independent
process with its own Unix Domain Socket, lifecycle, working directory and
conversation persistence. The TUI is a replaceable, disposable IPC client.

## What was built

| PRD area | Implementation |
|---|---|
| Runtime directory (§4) | `src/runtime/runtime_dir.c` — resolution order `FDX_RUNTIME_DIR` → `$XDG_RUNTIME_DIR/fdx` → `/run/fdx/<uid>` → `/tmp/fdx-<uid>`, secure creation (component-wise `lstat`, owner == uid, mode 0700 enforced, symlinks rejected, explicit env var never silently falls back) |
| Socket naming (§4.5) | unique unpredictable 8-hex session ids (`/dev/urandom`), `sockets/<id>.sock`, never project names |
| Metadata (§4.6, 21.3) | `src/runtime/metadata.c` — `<id>.json` written atomically (tmp + fsync + rename + dir fsync), strict validation on read, corrupt content rejected |
| Registry (§4.6) | `registry.json` best-effort index + `manager.lock` (flock); never the only source of truth |
| Discovery + stale detection (§6.3, 6.4) | `src/runtime/discovery.c` — connect-probe is authoritative; lock-file `flock` proves owner death; PID reuse guarded via `/proc/<pid>/cmdline`; cleanup never touches a responding socket (Rule 7) |
| Session process (§5) | `src/session/session_main.c` (`fdx-session`) — detached spawn (fork + setsid + execv, fds closed, stdout/stderr → per-session log), owns its socket end to end (Rule 1), graceful shutdown (§21.1) |
| Session lifecycle (§5.3) | CREATE → INITIALIZING → STARTING → READY → RUNNING ⇄ WAITING/APPROVAL → COMPLETED → READY → STOPPING → STOPPED (+ FAILED), exposed over IPC |
| IPC protocol (§8) | `src/ipc/` — length-prefixed framing `[4B BE length][JSON]` with partial read/write handling and an 8 MiB cap; versioned JSON envelopes; mandatory `system.hello` handshake; graceful unsupported-version rejection |
| Server (§7, 10.4) | `ipc/server.c` — poll()-driven, non-blocking, multiple clients, per-client bounded output queues; a slow client gets drops, never blocks the session (Rule 6) |
| Client (§14) | `ipc/client.c` + `tui_client.c` — connect/handshake/request-response with timeouts, buffered event pump |
| Events (§10) | `ipc/events.c` — monotonically increasing sequence numbers, bounded replay ring, `session.get_events_since` for reconnect resync |
| Roles + lease (§7.3, 15.3) | observer / controller / administrator; single controller lease acquired at hello, released on disconnect/detach; per-method authorization table enforced in the session |
| Peer auth (§15.2) | SO_PEERCRED (Linux) / LOCAL_PEERCRED fallback captured at accept |
| Session manager (§6, 12, 16) | `src/session/manager.c` — create (bounded handshake wait, not just socket appearance), discover, adopt, ping health sweeps, stop/kill/restart, stale cleanup, max_sessions limit |
| Persistence (§11) | per-session storage namespace (`storage_set_namespace`), SQLite or flat backend; restart restores identity + conversation; destructive operations are never auto-replayed |
| CLI (§20) | `fdx session list/create/attach/stop/kill/restart/inspect`, `fdx runtime info`; headless `session create` |
| TUI (§13, 14) | Agents Hub renders real session processes (short id, status, task, project — no pids/socket paths); footer count = discoverable sessions; attach/detach/reconnect; conversation mirror updated from streamed events; approvals, interrupts, diffs and undo all flow through IPC |
| Logging (§22) | per-session logs at `~/.local/state/fdx/sessions/<id>.log`, levels ERROR…TRACE via `FDX_LOG_LEVEL`; the TUI never floods the terminal |
| Resource limits (§17) | `[sessions]` / `[ipc]` / `[process]` config sections enforced (max_sessions, max_clients_per_session, max_message_size, client_queue_limit, timeouts) |

## Architecture rules — how they are upheld

1. **The session owns the socket** — only `fdx-session` calls bind/listen;
   the manager and TUI only connect (`ipc/socket.c`).
2. **The TUI is disposable** — app exit detaches clients; sessions are
   separate processes (setsid) and keep running; verified in tests.
3. **Sessions are independent** — no shared state between session processes;
   SIGKILL of one leaves the others serving (test_sessions).
4. **Filesystem discovery is authoritative enough to recover** — sockets are
   probed; metadata/lock files corroborate; corrupted registry.json is
   ignored (test_registry).
5. **IPC is the only control boundary** — the TUI mirror holds no agent
   internals; every operation is an IPC request (tui_client.c).
6. **No blocking IPC** — the server never writes synchronously to a slow
   client; the agent engine runs in its own thread; the TUI pumps events
   with 0-timeout polls inside its render loop.
7. **No unsafe socket cleanup** — cleanup requires a failed connect probe
   AND a released lock file (or a dead, non-fdx-session PID); responding
   sockets are never removed.
8. **Preserve execution state** — disconnect does not cancel the agent
   (test_recovery: client crash mid-run → turn completes).
9. **Multiple clients** — controller + observers per session with explicit
   roles (test_stress: 10 sessions × 3 clients).
10. **Extensible** — the session binary speaks only the protocol; a future
    supervisor/daemon plugs in at the manager layer.

## The PRD milestone (§29)

`tests/test_sessions.c` and `tests/milestone_demo.sh` verify:

1. Two independent `fdx-session` processes are created (distinct PIDs,
   distinct sockets).
2. Two separate clients connect through the two UDS endpoints and perform
   the versioned handshake.
3. `agent.send_message` reaches both sessions; both conversations advance
   independently and complete.
4. Both clients disconnect abruptly — no detach, no goodbye.
5. Both sessions continue operating: pings succeed, state is queryable, the
   controller lease is released, a reconnect restores history.
6. Failure isolation: SIGKILL of session A leaves session B serving.

## Layout added in Phase 2

```
src/
├── runtime/           runtime_dir.c metadata.c discovery.c  (+ runtime.h)
├── ipc/               json.c framing.c socket.c server.c client.c protocol.c events.c
├── session/           session.c session_ipc.c session_agent.c session_main.c manager.c
├── tui_client.c/h     TUI-side IPC client + conversation mirror
└── log.c/h            leveled logging
tests/
├── test_runtime_dir.c  test_registry.c  test_json.c  test_framing.c
├── test_ipc.c          test_sessions.c (milestone)
├── test_recovery.c     test_security.c test_stress.c
└── milestone_demo.sh   CLI end-to-end milestone run
```

## Protocol extensions beyond §9

These extra methods keep feature parity with fdx 1.0 while everything runs
in the session process (documented deviations from the minimal §9 list):

- `agent.get_changes` / `agent.revert_change` — change review + undo in the
  TUI operate on session-side change records.
- `agent.clear_history` — `/clear`.
- `agent.send_message {text, typed?, attachments?, from?, reply_to?}`. A client that
  passes on a message of another session or program names it in `from` (one
  line, up to 256 bytes) and may give the address for answers in `reply_to`.
  The model then gets the text inside `<cross-session-message from="…"
  reply-to="…">` with a note that it is not from the user and cannot approve
  anything; clients show `Message from …`, and `agent.user_message` carries
  both fields. Without `from` the message is the user's, as before, and only
  the controller may send it. One with `from` is taken from every client, so it
  arrives while a terminal has the session open; it gives no control.
- `agent.take_queued {id, commands?}` — takes back the messages that the user
  queued and the agent has not read: out of the queue, the conversation and the
  storage at once, so a message is either edited or sent. The answer has
  `messages`, the oldest first, each with its `text` as it was typed (`typed` of
  `agent.send_message`, when `text` was an expanded form) and, for another client
  than the sender, its `attachments`. With `commands` a queued `/command` may
  come, alone, when nothing else waits. `id` is chosen by the client: the same one
  again gives the same answer, for when the first was lost on the way. Messages
  with `from` stay. Needs the controller role.
- `agent.queue {waiting, editable}` and `agent.queue_taken {id, rows, waiting,
  editable}` events — how many messages wait, and which rows left, counted from
  the last one that waits (0); a short text comes with `messages` too, for a client
  that has stopped waiting for the answer. `session.subscribe` with `history` answers with
  the same numbers as `queue`; rows that wait are marked `queued` and come last.
- `session.copy_terms` — saves the conversation and returns what a copy of the
  session goes on with (model, effort, thinking, mode, grants of this session, added
  folders, rules added while it ran) and `messages`. `session.adopt_terms`
  gives that to the copy, which must be idle. Both need the controller role;
  `/branch` and `/fork` use them.
- `agent.user_message` event — keeps observer mirrors in sync with user
  input.
- `session.get_events_since` — named in §10.3, implemented as a method.
- `session.set_mode {mode}` — the permission mode belongs to the session. The
  controller answers `agent.approval_required` by it, as the TUI does. While
  there is no controller the session does so itself: `acceptEdits` and `auto`
  approve, `dontAsk` declines. Plans, questions of the model, `ask` rules,
  destructive commands and protected paths wait for a person (`dontAsk`
  declines them too, except plans).
