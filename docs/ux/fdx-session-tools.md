# FDXSession tools

Model-owned fdx sessions, spoken over Unix domain sockets. The model calls
`LocalFDXSession`; the session-owned tool layer (not the pure agent engine)
does the process and IPC work in `src/session/fdxsession.c`.

## LocalFDXSession

| action | arguments | result |
| --- | --- | --- |
| `spawn` | `project`, optional `task` | handle, session id, socket, pid |
| `spawn_ssh` | `host`, `project`, optional `task`, `ssh_options` | the same on another machine ([remote sessions](../remote-sessions.md)) |
| `send` | `handle`, `text` | `{"sent":true}` |
| `receive` | `handle`, optional `timeout_ms` | next event as JSON |
| `ack` | `handle`, `allow` | answers the last approval, or acknowledges it |
| `stop` | `handle` | ends the process and removes its private tree |
| `attach` | `handle` | metadata for the TUI to attach |
| `list` | - | live handles |

A handle owns an fdx-session process, a controller IPC connection and a
private runtime directory. `FDX_SESS_FULL_IPC` is the capability set
(attach/send/receive/ack/stop).

## Security

- The project path is normalized with `realpath` and must be a directory.
- The private runtime tree is created under the runtime base as
  `fdxsessions/<id>`, with every component 0700 and owned by the caller;
  existing components with another owner or mode are refused.
- The session socket must be a Unix socket, owned by the caller and 0600.
  After connecting, `SO_PEERCRED` is checked too - path trust is not enough.
- Model arguments are bounded before parsing: 64 KiB, nesting depth 16,
  array count 64 (`fdxs_args_allowed`).
- Nothing secret is put in argv: the child gets the project, task, id and
  runtime directory only; provider keys come from the inherited environment.
- Every wait is bounded (socket 10 s, connect/hello 2 s, requests 5 s),
  and stop escalates to SIGTERM/SIGKILL and removes the socket and tree.

## Tests

`tests/test_sessions.c` spawns a real local session, verifies the socket
policy (0600 accepted, 0644 refused), sends a message, receives an event,
acknowledges it, stops the session and checks the process is gone, and
fuzzes the argument bounds (oversized, deeply nested, many arrays).

## RemoteFDXSession

Connects to a session that already runs, through a local, forwarded socket.
`connect` takes `socket`, an absolute path without `..`; the socket has to be yours
and 0600. Then `send`, `receive`, `ack`, `attach` and `list` work as above. `stop`
only disconnects: the other session goes on.

Starting a session on another machine over SSH:
[remote-sessions.md](../remote-sessions.md).
