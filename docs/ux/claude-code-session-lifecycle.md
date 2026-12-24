# Claude Code session lifecycle

Reference: Claude Code v2.1.336. Evidence:
`research/claude-code/interactions/lifecycle/notes.md` and captures.

## Foreground session

- The TUI runs in the alternate screen; on normal exit the shell screen is
  restored byte-for-state (cursor/mode flags), with scrollback intact.
- Exiting the TUI (double Ctrl+D, double Ctrl+C, `/exit`) ends the
  foreground session. No process for that session survives, even when the
  exit happens mid-generation; the app prints
  `Resume this session with: claude --bare --resume <id>`.
- Plain relaunch starts a fresh conversation. `--continue` restores the
  latest conversation in the directory. `--resume` (or `--resume <id>`)
  restores by picker/id.
- A short-lived helper process referencing the session id was observed
  during exit; its role is UNKNOWN.

## Background sessions

- `Left arrow` in the main UI moves the session to the background and opens
  the agents screen. The notice: `Your session moved to the background ·
  enter opens it · esc returns to it · ctrl+c twice exits and ends it`.
- `claude agents` (or the agents screen) groups sessions into Needs input /
  Working / Completed; `Enter` opens, `Space` replies, and the CLI offers
  `attach`, `logs`, `respawn`, `rm`.
- `claude agents --json` lists active sessions with pid, cwd, kind, name and
  status.
- In this sandbox the backgrounded session failed with
  `No LLM gateway: session stopped` and could not be restarted. Causation
  UNKNOWN.
- A daemon (`claude daemon run`) and spare PTY hosts exist to keep
  background sessions alive.

## fdx model (for contrast)

fdx's TUI is a disposable IPC client and each session is an independent
process owning its UDS endpoint. Closing the TUI never stops a session;
`fdx session stop|kill|restart` and `fdx session attach` are explicit.
This is a stronger survival guarantee than Claude's foreground session and
maps to Claude's background-session concept. fdx should keep the UI's
detach/stop distinctions explicit; the Agents Hub is the natural place.

## fdx implementation (parity status)

- **Resume/continue:** `--continue` reopens the most recent saved
  conversation of the directory; `--resume [<id>]` and `/resume` open the
  picker. Live ids attach instead of spawning a duplicate.
- **Picker quality:** each entry shows age and message count, the selected
  entry's last-message preview, and supports `Ctrl+R` rename and `Ctrl+D`
  archive (`Ctrl+A` shows archived entries again). The title/archive overlay
  is a sidecar file, so it works for both storage backends and never rewrites
  a conversation. `--continue` skips archived entries.
- **Checkpoints / rewind:** every accepted user message is a checkpoint.
  `/rewind` (or fast double Esc on empty input) lists them newest first and
  restores the conversation to just before the chosen prompt, putting that
  prompt back in the input; Tab also restores the file changes made since
  (each change is reverted to its pre-change content). Code restore is
  available for checkpoints of the running session process; the conversation
  restore survives restarts because the truncated history is persisted.
- **Rename:** `/rename <name>` now goes through `session.rename`, so the
  title persists in the session metadata and the picker instead of only in
  the TUI's local copy.
- **Export:** `/export [file]` writes the conversation as plain text.
- **Crash recovery:** the session snapshots its conversation at turn
  boundaries and on shutdown; runtime entries of dead processes are cleaned
  only when confirmed stale, and `fdx session restart` recreates the same id
  (identity + history restored). A conversation is always resumable by id
  even when its process died.
- **Multi-session runtime:** one process and one socket per session; the
  manager discovers, adopts, pings and reaps them, and the TUI can hold many
  sessions (Agents Hub) while owning no agent state.
- **Workspace trust:** the first interactive run in a directory asks before
  fdx reads or executes project files, remembers Yes per canonical directory
  (`~/.config/fdx/trust.json`, override `FDX_TRUST_FILE`) and exits on
  No/Esc. `/trust` (or `Alt+T` in the Agents Hub) opens the settings view: it
  shows the current canonical path and remembered flag, lists trusted
  directories, and supports revoke (`r`) and reset all (`R`), each confirmed with `Ctrl+X`, and trusting
  the current directory (`g`). Trust is exact per directory: a trusted parent
  is reported in the prompt but never inherited by a nested project; trusting
  the child is the explicit opt-in. The reference has no management UI (only
  the startup prompt and the persisted flag), so this view is an FDX
  extension.
- **Exit semantics (detach vs end):** `Ctrl+D` twice, `/exit` (`/detach`,
  `/quit`) and `q` in the Agents Hub **detach**: the TUI exits and every
  session keeps running. `Ctrl+C` twice or `/stop` **ends** the attached
  session first (graceful `system.shutdown`, `SIGKILL` only when it cannot
  stop) and then exits; other sessions keep running. A double press only
  counts while it is the very next key, and the hint says which gesture
  detaches. Both paths restore the terminal and print
  `Resume this session with: fdx --resume <id>`; an ended session stays
  resumable from its saved history.
