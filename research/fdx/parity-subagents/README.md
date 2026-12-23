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

### Follow-up: management actions

Claude's background-task rows are manageable (open, stop, message, expand);
fdx's team panel now exposes the actions its agent manager supports safely:

- `S` stop/cancel: two-step (`stop <name>? press S again`), then
  `agent.stop`; `Esc` cancels the confirmation.
- `M` message: inline composer, sent with `agent.message` (the session queues
  it when the agent is busy).
- `R` resume/retry: `agent.resume` for paused or stopped agents; disabled for
  running/completed ones with the reason shown.
- `A` acknowledge completion: marks the row `✓ack` locally for completed or
  failed agents.
- Disabled states come from `ux_agent_action_enabled(status, action)`
  (`tests/test_ux` covers running/completed/paused/stopped), and the expanded
  row prints `S stop on · M message off · …`.

There is no restart-from-scratch action: `agent.resume` is the safe retry the
manager offers, and completed agents are acknowledged instead. Token status
is still absent (no token accounting in the agent model).

Visual golden `47-team-subagent-expanded` covers the expanded row and its
action states.

### Follow-up: subagent transcript

Claude's subagent view (`claude-subagent-view-100x32.ansi`) opens from the
`/tasks` row with `Enter`: a `› From main` breadcrumb, the delegated prompt,
a read-only status strip (`● claude  Write socket haiku  16s · ↓ 24.7k tokens`)
and a `Message @claude…` input.

fdx now has the read-only half:

- `V` on a team row fetches that agent's conversation through
  `agent.get_history` (new optional `agent` field backed by
  `engine_agent_history_json`).
- `ST_SUBAGENT` renders a breadcrumb (`From main / lead-1 / coder-2`),
  elapsed status, the message/activity lines, `↑↓/PgUp/PgDn` scrolling and
  `Esc` back to the team panel.
- The view is explicitly read-only (header + footer); replying is still done
  from the team panel's `M` composer.
- No token counters: fdx's agent model has no token accounting.

`tests/test_subagents` checks that a child's history is retrievable and
contains its delegated prompt; `tests/test_ux` covers the breadcrumb helper.
Visual golden `48-subagent-transcript` captures the view.

### Follow-up: transcript navigation

On top of the read-only view:

- `/` or `Ctrl+F` opens a find prompt; `Enter` applies it, `n`/`N` cycle
  matching lines (wrapping), the current hit is reverse-video and the window
  scrolls to keep it visible. The footer shows the query and hit number.
- `y` pushes the current hit (or the last visible line) onto the editor's
  kill ring; `Ctrl+Y` pastes it into any prompt and `Alt+Y` cycles older
  entries (`ed_kill_push` in `src/input.c`, covered by `tests/test_input`).
- `p` opens the parent agent, `g` the lead (depth-0 agent), and `[`/`]` cycle
  through that agent's nested children; the breadcrumb is rebuilt each time.
- Scrolling stays on arrows/PgUp/PgDn and the header/footer stay read-only.

Visual golden `48-subagent-transcript` is regenerated (and the elapsed values
in the team/task goldens are normalized so the captures stay deterministic).

### Follow-up: transcript tools

- `w` toggles wrapping of long transcript lines; the footer shows
  `wrap on|off` and the offset window is computed over display lines, so a
  wrapped line cannot push the footer off screen.
- `Y` joins the whole transcript and pushes it onto the editor kill ring
  (`Ctrl+Y` pastes it anywhere).
- `s` opens a save prompt with a default `subagent-<name>.txt`; `Enter`
  validates and arms the confirmation, a second `Enter` writes it, `Esc`
  cancels. Paths must stay inside the project root: absolute paths and
  `..` escapes are rejected by `ux_safe_project_path` (normalized first, so
  `a/../b.txt` is accepted as `b.txt`).

Search, scrolling, parent/lead jumps, child cycling and the read-only framing
are unchanged. Focused tests: `ux_safe_project_path` in `tests/test_ux`, the
kill-ring push in `tests/test_input`. Visual golden
`49-subagent-save-confirm` captures the armed save prompt.

### Follow-up: live transcript

The transcript used to be a snapshot. The background sweep now also asks the
focused session for `agent.get_history` of the open subagent
(`SweepEntry.has_history/history_agent`), and the UI merges each snapshot:

- **Follow mode** (default): new lines scroll the view to the bottom.
- **Paused:** scrolling turns follow off; the viewport stays put and the footer
  shows `paused +N new`. `f` toggles back and clears the counter.
- Search re-runs against the merged lines, and copy/save/parent/child actions
  use the current buffer. Updates pause while a search or save prompt owns the
  keys.
- The sweep is the existing 1s-ish background probe, so updates are batched,
  not token-by-token; a completed/failed agent simply stops producing lines.

`ux_follow_label` formats the indicator (`tests/test_ux`); the golden
`48-subagent-transcript` shows the new `wrap off · follow` status.

### Follow-up: structured summary

`S` in the transcript builds a Markdown digest from the current buffer:
status, elapsed, task, tool-call count, error count and up to 20 timeline
entries (activity/error lines). It is pushed onto the yank ring
(`Ctrl+Y` pastes it) and shown as `summary copied · s saves Markdown · S
clears`.

While a summary is held, live history fetching pauses so the digest cannot
go stale; `S` again clears it and resumes updates. `s` saves the summary as
`subagent-<name>-summary.md`, or the plain transcript as
`subagent-<name>.txt` when no summary is held. `ux_subagent_summary` is
covered in `tests/test_ux`, and golden `49-subagent-save-confirm` now shows
the Markdown save confirmation.

### Follow-up: summary formats

`F` cycles the summary format (Markdown -> JSON -> plain text) and re-copies
a held summary immediately; `S` builds/copies in the current format and `S`
again clears it. Every format includes the status, elapsed seconds, task,
per-tool counts (derived from the activity labels, e.g. `Listed 1, Read 1`),
total tool calls, errors and a short timeline. Per-tool timing is not
available - the agent model has no per-call timers - so only total elapsed is
reported. `s` saves with the matching extension
(`subagent-<name>-summary.md|json|txt`); the plain transcript remains `.txt`.
`y` copies the held summary, `Y` still copies the whole transcript.

`ux_subagent_summary` now takes a format and is covered for all three in
`tests/test_ux`; golden `49-subagent-save-confirm` shows the JSON save
confirmation.

### Follow-up: controls from the transcript

The transcript content stays read-only, but the viewed agent can now be
managed without leaving it:

- `P` pauses (`agent.pause`), `R` resumes (`agent.resume`), `X` stops
  (`agent.stop`). Stop is two-step (`stop coder-2? press X again`, 4s window);
  `Esc` cancels the armed stop before leaving the view.
- The header shows `Completed · Ns · read-only` (status + elapsed), and the
  footer reports the result (`paused …`, `resumed …`, `stopped …` or the
  failure).
- Availability uses `ux_agent_action_enabled`: pause is offered while the
  agent runs, resume when paused/stopped, stop unless already stopped.
- Actions refresh the team snapshot and the header through
  `subagent_refresh`.

`tests/test_ux` covers the pause predicate; `tests/test_subagents` pauses and
resumes a live child through the engine APIs. New golden
`50-subagent-stop-confirm` captures the armed stop.

### Follow-up: message composer

`m` in the transcript opens an inline composer for the viewed agent:
`Enter` sends through `agent.message` (the session queues it when the agent
is busy) and the footer confirms `message queued for <name>`; `Esc` cancels.
The action is unavailable for completed/stopped agents (`ux_agent_action_enabled
(status, 'm')`), which shows `message unavailable while Completed` instead of
opening an input that cannot deliver.

Pause/resume/stop, search, copy/save, parent/child navigation and live updates
are unchanged. `tests/test_subagents` checks that a message reaches an agent's
mailbox; golden `51-subagent-message-disabled` covers the disabled state.

### Follow-up: message history

Messages sent from the transcript are kept in a small TUI-side outbox and
rendered at the end of the transcript under `Messages`:

```
↳ 17:42:10 queued follow up
↳ 17:43:02 failed second attempt
```

- A successful `agent.message` is recorded as `queued` (the session queues it
  when the agent is busy); a rejected one as `failed`.
- `t` retries the newest failed entry, updating its timestamp and status.
- `ux_subagent_msg_line` formats the rows (`tests/test_ux`); the mailbox
  delivery itself stays covered by `tests/test_subagents`.
- Entries are per transcript view and are cleared when another agent is
  opened; they are not a server-side delivery log.

### Follow-up: team search and filter

The team panel now keeps a filtered index list instead of walking the raw
`agent.list` array:

- `/` searches name, task and status (live, case-insensitive); `Enter`
  applies, `Esc` clears.
- `F` cycles `all -> running -> paused -> stopped -> completed`; `C` clears
  the query and filter. The footer shows `filter: <query> · <category>`.
- Selection follows the agent by name across rebuilds, and every action
  (expand, pause/resume/stop, message, view transcript, acknowledge) uses the
  selected row of the filtered view.
- `ux_team_matches` / `ux_team_filter_name` live in `ux.c` and are covered by
  `tests/test_ux`.

Visual golden `52-team-filter-search` shows the team panel narrowed to
`coder` with the search prompt.

### Follow-up: team sorting and grouping

- `O` cycles the sort: default (delegation order), status, elapsed
  (longest first) or name.
- `G` cycles grouping: off, parent (root agents under `main`) or status
  (`running`/`paused`/`completed`/`stopped`). Group headers are rendered
  above their rows and are not selectable.
- Sorting happens after the search/filter step over the filtered indices;
  the selection is preserved by agent name and every action still reads the
  selected filtered row.
- `ux_team_sort_name`, `ux_team_group_name` and `ux_team_status_group` are
  covered in `tests/test_ux`.

Visual golden `53-team-grouped` shows the parent-grouped panel with the
expanded coder row and its action states.

### Follow-up: batch actions

- `Space` marks/unmarks the selected agent (`▣`/`▢`); `U` clears all marks.
  Marks are kept by agent name, so search/filter/sort/group changes do not
  lose them.
- `P`/`R`/`S` apply pause/resume/stop to every marked agent, or to the
  selected row when nothing is marked.
- Stop uses one batch confirmation (`stop N agents? press S again`); `Esc`
  cancels it.
- The footer summarizes each result (`stopped 2/2 · lead-1: ok · coder-2:
  ok`) and is red when any agent failed. The panel refreshes afterwards.
- `tests/test_subagents` pauses/resumes two children through the same engine
  APIs the batch uses; `tests/test_ux` covers the status matching the filter
  uses.

Visual golden `54-team-batch-confirm` shows two marked rows and the armed
batch stop; the earlier team goldens are regenerated for the mark column.

### Follow-up: batch message and acknowledge

- `M` with marks present opens one composer addressed to all marked agents
  (`Message 2 agents:`) instead of the single selected one. `Enter` sends to
  each and the footer reports `messaged 2/2 · lead-1: ok · coder-2: ok`
  (red when any failed).
- `A` acknowledges every marked completed/failed agent and reports
  `acknowledged 2/2`, or how many were skipped as not completed/failed. With
  no marks it still acknowledges the selected row.
- Marks survive search/filter/sort/group changes; `U` clears them.
- `tests/test_subagents` exercises pause/resume over two children through the
  same engine calls; `tests/test_ux` covers the status matching.

Visual golden `55-team-batch-message` shows the two-agent composer.

### Follow-up: team roster export

- `E` exports the currently visible roster (after search/filter/sort/group)
  as Markdown and copies it to the yank ring; `J` switches to JSON and
  re-copies, `M` switches back, `C` copies again.
- Each row carries name, status, parent (`main` for roots when present),
  elapsed seconds, task and queued-message count. The JSON form is an array of
  objects (`{"name":...,"status":...,"parent":...,"elapsed_seconds":...,
  "task":...,"queued":...}`).
- `S` opens a save prompt with `team-roster.md|json`; `Enter` validates with
  `ux_safe_project_path` and arms the confirmation, a second `Enter` writes it.
- `ux_team_roster` is covered in `tests/test_ux` (Markdown escaping, JSON
  fields, format names/extensions).
- The visual harness now sends Ctrl+L before the team-panel sweep so stale
  cells from an earlier approval card cannot leak into goldens.

Visual golden `56-team-export` shows the export bar over the grouped team view.

### Follow-up: roster import and diff

- `I` opens a paste prompt; a Markdown table or JSON array (the two export
  formats) is accepted, including bracketed multi-line paste.
- `Enter` parses it and shows a read-only diff against the **full current
  team**, independent of the current filter:
  `+` new in import, `-` missing from import, `~` changed status/task, and an
  unchanged count. No agent is created, modified or stopped.
- `PgUp/PgDn` scrolls the diff, `Esc` closes it and returns to the panel.
- `ux_roster_parse` / `ux_roster_diff` live in `ux.c` and are covered in
  `tests/test_ux` (Markdown pipe unescaping, JSON parsing, bad input, all diff
  categories).

Visual golden `57-team-import-diff` imports a roster with one changed, one
missing and one new agent.

### Follow-up: roster diff detail and formats

- Imported rows now carry parent, elapsed and queued count as well as
  name/status/task (Markdown cells and JSON fields).
- The Markdown diff lists every changed field for a matched agent
  (`~ lead-1  status Completed -> Running parent  -> main queued 0 -> 2 ...`),
  keeps `+`/`-` rows, and ends with a `Summary:` bar.
- `J`/`M` in the diff view re-render it as JSON or Markdown; `C` copies the
  current text to the yank ring. Nothing is ever created, modified or stopped.
- `ux_roster_diff_fmt` is covered in `tests/test_ux` for both formats.

Visual goldens: `57-team-import-diff` (Markdown detail + summary) and
`58-team-import-json`.

### Follow-up: import validation

`ux_roster_parse_ex` keeps the parsed rows and also fills a warning buffer:

- duplicate agent names (the first row is kept, later ones are skipped);
- unknown JSON fields (`"bogus" ignored`) and missing `name` rows;
- missing or unrecognized statuses (matched against the run/wait/pause/
  complete/fail/stop vocabulary);
- mixed formats (Markdown rows in a JSON import, JSON lines in a Markdown
  import);
- short Markdown rows (fewer than the six exported columns).

The diff view prints up to three warning lines above the diff; import is still
strictly read-only. `tests/test_ux` covers Markdown duplicates, a bad status,
mixed rows, and JSON unknown/missing fields. Visual golden
`59-team-import-warnings` imports a roster with an unknown field, a duplicate,
a bad status and a missing name.

### Follow-up: duplicate-name policy

`D` in the import diff cycles the duplicate policy and re-renders from the
stored pasted text:

- **keep-first** (default): later duplicates are ignored;
- **keep-last**: the later row replaces the earlier one;
- **merge-fields**: later non-empty status/parent/task (and nonzero
  elapsed/queued) fill the kept row, and the warning prints a preview of the
  merged result.

The import remains strictly read-only. `ux_roster_parse_policy` is covered in
`tests/test_ux` for all three policies; visual golden `60-team-import-merge`
shows the merged preview.

### Follow-up: per-agent notes

- `N` in the team panel opens an inline editor for the selected agent's note;
  `Enter` saves, `Esc` cancels. Notes live in the TUI's local state for the
  session (not in the agent process), keyed by agent name.
- The expanded team row shows `note: …` (or `(none)`), and the subagent
  transcript header appends `· note: …` to the breadcrumb.
- Roster export includes a `Note` column / `"note"` field, the import parser
  reads it back, and the diff reports note changes like the other fields.

`tests/test_ux` covers export/parse/diff of notes; goldens 47 (expanded row)
and 48-51 (transcript header) are regenerated with `needs follow-up`.

### Follow-up: persisting agent notes

Notes used to live only in the TUI process. They are now stored per project in
`.fdx/settings.local.json` under `agentNotes`:

- `config_settings_object_update` merges one JSON object key into the file:
  every unrelated key is preserved, an invalid root or a non-object value
  under the key is refused instead of clobbered, and the file is written to a
  0600 temp file, fsynced and renamed atomically (parent directory fsynced).
- The object is capped at 32 notes; the oldest inserted entry is pruned. The
  in-memory list does the same when a 33rd agent gets a note.
- Loading ignores a corrupt `agentNotes` value (starts empty) and never
  crashes; a later save reports the refusal in the team footer.
- The team editor, transcript header and roster export/import all read the
  same in-memory list, so they stay in sync after a save.

`tests/test_config` covers merge preservation, pruning, invalid JSON and a
non-object `agentNotes`; `tests/test_ux` covers note export/parse/diff. Golden
47 now shows `note saved for coder-2 (project settings)`.
