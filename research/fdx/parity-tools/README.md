# Tool interaction study: Claude Code vs fdx

Environment: Claude Code 2.1.336, tmux 3.5a, 120x40 panes, gateway from
`/data/workspace/.fdx-gw.env` (never printed). Claude Code was driven through a
local request-rewriting proxy because this gateway rejects a few of its
optional request fields (`context_management`, `thinking`, `output_config`,
`temperature`) and its environment context arrives as a `system` message.
The proxy only drops those fields and relabels that message as `user`; the UI
and tool loop are the real Claude Code ones. fdx ran against the same gateway.

`claude-NN-*.txt` / `fdx-NN-*.txt` are `tmux capture-pane -e -p` captures.

## Claude Code (real tmux session)

| Flow | Capture | What the block shows |
| --- | --- | --- |
| Read a file | `claude-01-read.txt` | `Read 1 file` (one indented result line, no arguments) |
| Write a file | `claude-02-write.txt` | `Write(hello.txt)` then `⎿ Wrote 1 line to hello.txt` and a numbered content preview |
| Run a command | `claude-03-bash.txt` | `Listed 1 directory` then the command output |
| Edit + diff | `claude-04-diff.txt` | `Update(math.py)` then a red/green diff of the changed lines |
| Long output | `claude-05-long-output.txt` | command output in the normal view |
| Expand/collapse | `claude-06-ctrl-o*.txt`, `claude-07-ctrl-o-collapsed.txt` | `ctrl+o` opens the detailed transcript (`Bash(seq 1 200)` with the full `⎿` output), `ctrl+o` again closes it |

## fdx (same flows, same gateway)

| Flow | Capture | What the block shows |
| --- | --- | --- |
| Read a file | `fdx-01-read.txt` | `⏺ Read README.md ✓` then `⎿ Waiting for the model` |
| Write a file | `fdx-02-write.txt` | `⏺ Modified hello2.txt ✓` then `⎿ Waiting for the model` |
| Run a command | `fdx-03-bash.txt` | `⏺ Ran \`ls -la\` ✓` then `⎿ Waiting for the model` and the output |
| Edit + diff | `fdx-04-diff*.txt`, `fdx-04-edit*.txt` | `⏺ Modified math.py ✓` then `⎿ Waiting for the model`, no inline diff |
| Expand | `fdx-06-ctrl-o.txt` | transcript view repeats the same rows; no extra tool details |

## Gap fixed

The `⎿ Waiting for the model` line is transient running text. When the tool
completed, `conv_set_activity` was called with a `NULL` detail, which it
interpreted as "keep the old detail", so every completed fdx tool row kept a
misleading waiting line. Claude Code's completed rows show the result (or
nothing) instead.

Fix: a `DONE`/`FAIL` activity update without an explicit detail now clears the
detail. An explicit completion detail (for example shell output) is still
kept, and running updates still preserve their detail.

Remaining, larger parity gap (not fixed here): Claude Code renders write/edit
results as an inline content preview or diff, while fdx only names the file.

## Follow-up: inline write/edit previews

The larger gap above is now closed in the tool block itself:

- Write/create results show numbered file content (`1 …`), capped at 40
  lines / 200 columns / 4 KiB; the normal 3-line collapse and `ctrl+o`
  expansion still apply.
- Edit/patch/delete results show the unified diff's `@@`, `-` and `+` lines,
  with removed lines red and added lines green. Oversized diffs fall back to
  `+N -M` stats.
- The session → TUI activity event now carries the detail and its kind, so the
  preview is live, not only in the history snapshot.
- Visual goldens: `33-write-preview` (numbered content) and `34-edit-diff`
  (red/green diff), plus `test_ux` coverage for diff line colors.

## Background / terminal tools (task Q)

Captures: `claude-q-*.txt` (Claude Code 2.1.336, tmux socket `fdx-parity-q`)
and `fdx-q-*.txt` (fdx with the same gateway).

Claude Code:
- A background Bash call renders `$ <command>` while running, then a
  completion line (`Background command "..." completed (exit code 0)`).
- The footer shows `N shell · ↓ to manage`; the task view (`↓`, Enter) shows
  `Status: running`, `Runtime`, the full `Command`, the `Output` section and
  the keys `x to stop · Enter/Space to close · Esc to close`.
- `x` stops the shell and closes the task view.

fdx:
- Background terminal tools are plain activity rows: `⏺ Ran \`sleep 120\` ✓`
  followed by the request's transient `⎿ Waiting for the model`, and only a
  footer counter (`1 background task`). There is no tasks view with status,
  runtime, output or a stop action.

Gap fixed here (presentation): terminal tool rows now carry their own state
instead of the request status:

- `Started terminal \`<cmd>\`` with `$ <cmd>` and `status: running in background`
- `Read terminal proc-N` with the captured output (normal 3-line collapse,
  full text in `ctrl+o`)
- `Stopped terminal proc-N` / `Signalled terminal proc-N` with `status: stopped`
- `terminal.list` / `terminal.write` show the process list / bytes written

Visual golden `37-background-terminal` pins the start → read → stop
transitions, the collapsed output and the stopped status. The remaining
larger gap is a live task-manager view with a kill action; fdx still exposes
the process through the terminal tools rather than a dedicated pane.

## Task-manager round 2

The Claude Code task view captured earlier (`claude-q-09-tasks-kill.txt`)
exposes Status, Runtime, Command, Output and the keys `x to stop`,
`Enter/Space to close`, `Esc to close`; it does not expose status/agent
filters, grouping, sorting or batch stop. fdx extends its pane with those
controls anyway:

- `s` cycles status (all/running/finished), `a` cycles the agent filter,
  `g` groups by agent, `o` sorts by runtime/status, `c` clears.
- `x` stops the selected task after confirmation; `X` stops every running
  task in the current view after a batch confirmation.
- Rows show runtime, agent, command, bounded output and exit status.

Goldens: `38-task-manager-empty`, `39-task-manager-running`,
`40-task-manager-confirm`, `41-task-manager-grouped`,
`42-task-manager-batch-confirm`, `43-task-manager-batch-stopped`.
