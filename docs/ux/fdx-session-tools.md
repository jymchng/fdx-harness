# FDXSession tools

Model-owned fdx sessions, spoken over Unix domain sockets. The model calls
`LocalFDXSession`; the session-owned tool layer (not the pure agent engine)
does the process and IPC work in `src/session/fdxsession.c`.

## LocalFDXSession

| action | arguments | result |
| --- | --- | --- |
| `spawn` | `project`, optional `task` | handle, session id, socket, pid |
| `send` | `handle`, `text` | `{"sent":true}` |
| `receive` | `handle`, optional `timeout_ms` | next event as JSON |
| `ack` | `handle`, `allow` | answers the last approval, or acknowledges it |
| `stop` | `handle` | ends the process and removes its private tree |
| `attach` | `handle` | metadata for the TUI to attach |
| `list` | - | live handles |

A handle owns an fdx-session process, a controller IPC connection and a
private runtime directory. `FDX_SESS_FULL_IPC` is the capability set
(attach/send/receive/ack/stop).

## RemoteFDXSession

`RemoteFDXSession` uses the same actions against an already-running remote
session/bridge UDS. It opens an ssh local forward
(`ssh -N -L <local.sock>:<remote.sock> -- <host>`) and reuses the local
protocol. `spawn` takes `host`, optional `user`, `remote_socket` and optional
`ssh_options` (argv-style, allowlisted).

The ssh child belongs to the handle: `stop` closes the forward and reaps ssh,
but never interrupts the remote session. `attach`/`list` report
`transport: remote`.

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
It also builds the remote ssh argv (asserting `--` before the host, the
`-L` forward and strict host keys), rejects leading-`-` hosts/users and
non-allowlisted options, and runs a mock ssh that exits 255 to prove the
forward directory is cleaned up.

## Planned

- Reconnect for the remote preset after the ssh forward drops.
- A capability/status row in the UI for remote handles.
- Mock-ssh end-to-end forwarding against a live bridge (current tests cover
  argv validation, allowlisting and failure cleanup).
- Sessions are provider-agnostic: the same flow is exercised against mock
  Anthropic and OpenAI dialects.
