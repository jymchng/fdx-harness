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
