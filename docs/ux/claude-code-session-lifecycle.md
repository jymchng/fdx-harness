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
- **Copies:** `/branch`, `/fork` and `--fork-session`; see
  [below](#copies-of-a-conversation).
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

## A new conversation

`/clear` (also `/reset`, `/new`) starts a new session with an empty context and
opens it. Model, effort, permission mode, added folders and the "don't ask
again" answers go along; so does a name you gave with `/rename` or `--name`.
`/clear review` gives the name to the conversation you leave instead.

The earlier conversation is saved. `/resume <id or name>` goes back to it, `/resume`
lists it. Its session finishes the turn and the background commands that are
running, then its process stops; a `/loop` ends with `/clear`. The `SessionEnd`
hooks get the reason `clear` when it stops, the `SessionStart` hooks of the new
conversation the source `clear`.

`/resume` takes what `fdx --resume` takes: an id from any folder, or an exact name
from this one. A name that several conversations have is an error. A conversation
of a folder you have not trusted is not opened from here.

## Copies of a conversation

| | `/branch [name]` | `/fork [prompt]` | `--fork-session` with `-c` or `-r` |
| --- | --- | --- | --- |
| you are | in the copy | where you were | in the copy |
| the copy | waits for you | starts with the prompt, or waits for one: attach it, or press Space on its row in the Agents Hub | waits, or starts with the prompt of the command line |
| its name | the given one, else the title or the first prompt, and `(branch)` | the title of the conversation, else the prompt, and `(fork)` | the title and `(fork)` |
| model, effort, permission mode | as in the original | as in the original | the mode, but not plan mode; the rest as for a new session |
| "don't ask again", folders of `/add-dir` | carried over | carried over | not carried over |
| deny and ask rules added meanwhile | carried over | carried over | those of the settings |

A second copy with the same name gets a number. Each copy has an id and a file
of its own: nothing said in it reaches the original, or the other way round.

A copy can be made in the middle of a turn. It gets what was said until then.
The turn itself, its commands, its subagents and an open question stay with the
original, which goes on working in the Agents Hub. Claude Code differs here:
after `/branch` the work in the background shows its output in the branch.
Checkpoints stay behind as well: `/rewind` in the copy can take back the
conversation, but not file changes the original made. After a compaction the
copy has the summary, too. A `/goal` stays with the original.

A copy works in the same folder as the original. Claude Code tells a fork to
make a git worktree of its own first; fdx only says `edits this folder`.
