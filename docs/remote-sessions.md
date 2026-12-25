# Remote FDX sessions over SSH

The agent can start a session on another machine with the action `spawn_ssh` of its
tool `LocalFDXSession`. The description of the tool does not name this action yet,
so tell the agent the call below, with the host and the project. fdx starts an
`fdx-session` there in a private temporary runtime directory and forwards that
session's Unix socket back over SSH. `fdx` and `fdx-session` have to be installed
on the host. The other actions: [fdx-session-tools.md](ux/fdx-session-tools.md).

```json
{"action":"spawn_ssh","host":"build-box","project":"/srv/app","task":"optional task"}
```

Optional `ssh_options` is an array of allowlisted OpenSSH flags: `-p`, `-i`,
`-l`, `-J`, `-4`, `-6`, `-v`, `-q`. Host targets beginning with `-` are
rejected, as are forwarding/redirecting options such as `-L`, `-R`, `-D`, `-o`,
`-W` and `-F`.

## Security model

- The forward is always local-to-remote: `ssh -L <local.sock>:<remote.sock>`.
  FDX never creates a reverse or dynamic forward.
- The local socket lives in a fresh directory created with mode `0700`.
- SSH is told `StreamLocalBindUnlink=no` and `ExitOnForwardFailure=yes`; after
  the bind, FDX `lstat`s the socket and requires a Unix socket owned by the
  caller with mode `0600` before connecting.
- No credential is placed in the SSH argv. The `/proc/<ssh pid>/cmdline` test
  checks that the command line contains `-L`, never `-R`, and no token/secret
  markers.
- The remote command uses single-quoted shell words for project and task, and
  the remote runtime directory is a `mktemp`-style private `/tmp` tree.

## Capabilities and lifetime

An SSH handle advertises `attach`, `send`, `receive`, `ack`, `stop`, plus:

- `ephemeral`
- `no_registry`
- `no_reconnect`

There is no reconnect: the local UI must warn **“session ends when the
connection closes.”** Closing the SSH child removes the local socket and
private directory; the remote shell trap kills the remote session and removes
its runtime directory.

## Failure handling

`spawn_ssh` returns a bounded error for:

- host-key verification failures,
- authentication failures,
- connection timeouts or an unavailable forward,
- a local socket that is not owned by the caller or is not mode `0600`.

On any of these, the SSH child is terminated and reaped, the local socket is
unlinked and the private runtime tree is removed.

## Tests

The focused session test uses `tests/mock_ssh.py`: it parses the `-L` forward,
starts a real local `fdx-session` in the remote runtime path, binds the local
socket with mode `0600`, proxies the connection, and cleans up on `SIGTERM`.
The test covers the IPC round trip, socket permissions, attach metadata,
capability flags, host/option rejection, `/proc/<pid>/cmdline` secret scanning
and complete cleanup.

Run only the focused suite:

```sh
make tests/test_sessions fdx-session
./tests/test_sessions
```
