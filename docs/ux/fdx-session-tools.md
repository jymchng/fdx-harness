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

## Planned

- **Remote preset** (`RemoteFDXSession`): connect to an already-running
  remote session/bridge UDS through local forwarding. `connect` takes an
  absolute socket path with no `..` component, verifies the socket (Unix,
  owned, 0600) and then `SO_PEERCRED`, and reuses the same send/receive/ack/
  attach/list operations. `stop` only disconnects - it never kills the peer
  or removes its socket - and the preset keeps reconnect support
  (`FDX_SESS_FULL_IPC`), unlike SSH-only sessions.
- **SSH-only transport**: `ssh -L <local.sock>:<remote.sock>` (no `-R`),
  started inside a fresh 0700 directory with `StreamLocalBindUnlink=no`,
  then `lstat` requiring 0600; host/user/options reject a leading `-`,
  ssh options are allowlisted and `--` precedes the host; host-key, auth and
  timeout handling; mock-ssh tests, including a `/proc/<ssh pid>/cmdline`
  check for keys/tokens. SSH-only has no reconnect (only preset/local do).
- **SSH transport** (already on main): the forward socket is bound inside a
  fresh 0700 directory with `StreamLocalBindUnlink=no`, and after bind it is
  `lstat`-checked to require 0600 (`ExitOnForwardFailure=yes` too). Host and
  options are allowlisted (a leading `-` is rejected) and `--` precedes the
  host so it can never be read as a flag. The ssh argv carries no key or
  token - credentials stay in the environment - which the mock-ssh test
  asserts by reading `/proc/<ssh pid>/cmdline`. Host-key, auth and timeout
  failures are classified from stderr and leave nothing behind. SSH-only
  handles are marked no-reconnect (`FDX_SESS_NO_RECONNECT`).
- Sessions are provider-agnostic: the same flow is exercised against mock
  Anthropic and OpenAI dialects.
