# Subagent delegation UI parity study

Tools: Claude Code 2.1.336, fdx 4.0.54. Gateway env from
`/data/workspace/.fdx-gw.env` (never recorded), local normalizing proxy only
for the gateway. Unique tmux socket `fdx-parity-bm`, 100x32.

## Claude Code (captures `claude-*.ansi`)

Asked the main agent to launch two subagents in parallel:

- In the conversation, a subagent row is `● claude(Write socket haiku)` with
  an indented detail line: `⎿ Backgrounded agent (↓ to manage · ctrl+o to
  expand)`.
- A failed launch is a row too: `● claude(Count tmp files)` /
  `⎿ Not run · auto mode's check had no usable answer`.
- Completion is announced in place: `● Agent "Write socket haiku" finished ·
  16s`, and the footer adds `/tasks to see subagents`.
- `/tasks` opens the `Background` panel:
  `Completed` → `❯ ✔ Write socket haiku   done · gpt-6-luna`, with
  `↑/↓ to navigate · Enter to view · Esc to close`.
- `Enter` opens the subagent transcript:
  `› From main` breadcrumb, the delegated prompt, and a bottom status strip
  `◯ main` / `● claude  Write socket haiku   16s · ↓ 24.7k tokens`, plus a
  `Message @claude…` input and `↓ to manage` hint.

Captures: `claude-subagents-running-100x32.ansi`,
`claude-subagents-after-100x32.ansi`, `claude-tasks-subagents-100x32.ansi`,
`claude-subagent-view-100x32.ansi`.

## fdx

The engine already records parent/child linkage and delegation depth
(`agent.list` carries `parent`, `subagent`, `delegation_depth`, `task`,
`operation`, `status`), and the Agents Hub details pane can stop an agent. The
UI was flat: every agent row looked identical, with no depth indent and no
elapsed time, and the in-session team panel (`Ctrl+T`) showed only name, role
and status.

### Implemented

- `agent.list` now includes `elapsed_seconds` (from the agent's creation
  time), consumed by the team panel.
- The team panel indents subagents under their parent (`└`), shows the status
  and elapsed seconds, and appends the current operation or task.
- Hub details agent rows indent delegated agents by `delegation_depth`
  (`└ coder-2` under `lead-1`), so nesting is visible in both compact and full
  layouts.

`tests/test_subagents` checks the new `elapsed_seconds` field and the depth of
listed subagents. Visual golden `46-hub-subagent-nested` covers the nested hub
details row.

Not implemented: token counters per subagent (the agent model has no token
accounting), subagent transcript browsing in the TUI, and expand/collapse of
subagent output (the conversation already folds tool output with Ctrl+O).

### Follow-up: task panel expansion

Claude's `/tasks` panel lists background work (`❯ ✔ Write socket haiku  done ·
gpt-6-luna`) with `↑/↓ navigate · Enter view · Esc close`, and `ctrl+o` expands
agent output in the conversation.

fdx's `Ctrl+T` team panel now supports the expand flow:

- rows stay nested and carry status + elapsed;
- `Enter` (or `Ctrl+O`) toggles details for the selected agent: breadcrumb
  parent (`From lead-1`), workspace, task, operation, restart count and
  queued messages;
- the footer advertises `enter expand`, and `P/R/S/B/Esc` management keys are
  unchanged.

Token counters are not shown because fdx's agent model has no token
accounting; elapsed time and queued work are the available status data.

Visual golden `47-team-subagent-expanded` covers the expanded coder under its
lead.
