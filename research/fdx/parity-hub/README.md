# Agents Hub & subagent navigation - tmux parity study

Tools: Claude Code 2.1.336, tmux 3.5a, fdx 4.0.36. The gateway came from
`/data/workspace/.fdx-gw.env`; the key is never recorded here. A local
throwaway proxy was used only to drop request fields that this gateway
rejects (`thinking`, `context_management`, `output_config`, `temperature`)
and to normalize Claude's trailing system-role message; it is not part of
the product.

All panes were captured with `tmux -L fdx-parity-d capture-pane -e -p` at
100x32 (plus 80x24, 60x20, 40x16 for progressive disclosure). The `*.ansi`
files keep colour escapes; read them with `cat -v` or a terminal.

## Claude Code flow

1. Started three background sessions with `claude --bg -n <name> "<task>"`.
2. `claude agents` shows `Working` / `Completed` sections, counts, age, a
   framed dispatch input and adaptive hints.
3. `Down` moves the selection; `Enter` opens the selected session; `Left`
   returns to the agents view; `Ctrl+S` toggles the compact flat list;
   `?` shows the key map; `Ctrl+X` stops the selected session.
4. At 80x24 the logo art and sections remain; at 60x20 the art is gone and
   the header wraps to text; at 40x16 only the counts, sections and a short
   hint remain.

Captures: `claude-agents-*.ansi`, `claude-attach-long-essay-100x32.ansi`.

## fdx flow

Same sizes with three live sessions: hub list, `Tab` details, `A` spawn,
`Enter` attach, `Ctrl+G` return. fdx keeps the three-line logo at 60
columns (Claude drops it), and its details pane lists agents but had no way
to select or act on one.

Captures: `fdx-hub-*.ansi`, `fdx-attach-100x32.ansi`.

## Chosen discrepancy

Claude's agents view is an actionable list (open, reply, stop). The fdx hub
could open and reply, and could spawn a subagent from the details pane, but
the agent list itself was read-only: no selection, no stop. That is the
highest-value gap for subagent navigation.

## Fix

- `J`/`K` move the selected agent in the details pane (`❯` marker).
- `X` calls `agent.stop` for it (claiming the controller lease for the
  request when no controller client is attached, like `A`/`agent.create`).
- The mirror refreshes in place: the row shows `Stopped`, and the pane notes
  `stopped <name>`; failures keep the pane and show the reason.
- Covered by visual golden 25/26 (selection + hint) and the tiny-screen run
  (spawn, select, stop) in `tests/visual_capture.py`.

Captures: `fdx-hub-agent-selected-100x32.ansi`,
`fdx-hub-spawned-100x32.ansi`.

## Follow-up study: metadata, actions and compact mode

Second tmux run (`tmux -L fdx-parity-i`, 100x32) with three fresh Claude
background sessions (`meta-long`, `meta-quick`, `meta-file`):

- **Metadata.** The agents view itself shows name, one-line summary, age and
  the Working/Completed counts, plus the model/effort/cwd header. Per-session
  model and token details live inside an attached session: `/status` shows the
  model, session id/kind, cwd and key source; `/context` shows
  `55.4k/1m tokens (6%)` with a category breakdown and the autocompact buffer.
- **Actions.** `Ctrl+R` renames inline (the cursor starts at the end of the
  old name), `Space` opens an inline reply composer in the hub rather than
  attaching, `Ctrl+S` toggles the compact flat view, `Ctrl+X` stops, and
  `Enter` attaches. `/status` is refused in the agents view ("Open a session
  and run it there"). `/compact` inside the session reports
  `Compacted (ctrl+o to see full summary)`. Restart is CLI-only
  (`claude respawn`), not a hub key.

Captures: `claude-agents-metadata-initial-100x32.ansi`,
`claude-agents-rename-prompt-100x32.ansi`, `claude-agents-renamed-100x32.ansi`,
`claude-reply-meta-file-100x32.ansi`,
`claude-agents-compact-metadata-100x32.ansi`,
`claude-status-overlay-100x32.ansi`, `claude-attached-status-100x32.ansi`,
`claude-attached-context-100x32.ansi`, `claude-attached-compact-100x32.ansi`,
`claude-attached-compacted-100x32.ansi`.

### Chosen gap

fdx already has rename (`Ctrl+R`), reply-by-attach (`Space`) and `/context`
in a conversation, but its hub had no compact view. Claude's `Ctrl+S` flattens
the sections and puts `Working/Done · summary` on each row, which is the
cheapest way to scan many sessions and the only hub action from the list that
was missing entirely. Implemented as `hub_compact`: `Ctrl+S` toggles between
lifecycle sections and one flat row per session with `STATUS · task` inline.
Visual golden `35-hub-compact` covers it.

Not implemented here: per-session model/token metadata in the hub (the session
status IPC carries no model or usage, and context stats are only meaningful
for an attached provider), and hub restart (a process-lifecycle action already
available as `fdx session restart`).

### Follow-up: inline reply composer

Claude's `Space` opens a composer in the hub (`enter to open · space to
close · ctrl+x to remove`) instead of attaching. fdx now opens the same kind
of composer targeted at the selected session: `Enter` sends through
`agent.send_message`, `Esc` cancels, and stopped/failed/unreachable sessions
explain why it did not open. The send path claims the controller lease when
no controller client is attached, like spawn/stop. Visual golden
`36-hub-reply` covers the typed composer.

Captures: `fdx-hub-reply-composer-100x32.ansi`, `fdx-hub-reply-sent-100x32.ansi`,
`fdx-hub-reply-stopped-100x32.ansi`.

## Follow-up study: many-session list ergonomics

Third tmux run (`tmux -L fdx-parity-w`, 100x32) with six fresh Claude
background sessions beside the existing ones (3 working · 10 completed):

- **Grouping and sorting.** Sections are `Working` then `Completed` (and
  `Needs input` when present), with a count on each header and a total in the
  header. Rows inside a section read newest/active first.
- **Collapsed groups.** With many completed sessions the section collapses to
  `Completed 10`; `Alt+Down` jumps the selection between groups and `Enter` on
  the header expands it (`Enter` again collapses).
- **Filter/search.** `Ctrl+F` opens `⌕ n:`; typing narrows the whole list to
  matches (`list-05` showed only that row, all sections gone), a non-match
  shows `No sessions match "zzzz"`, and `Esc` clears it.
- **Selection.** The selection is a row, so it can sit on a section header;
  `Alt+↓` moved it from a working row to the `Completed` header.
- **Compact.** `Ctrl+S` flattens the list with `Done/Working · summary` on
  each row (captured in the earlier metadata study).

Captures: `claude-agents-many-initial-100x32.ansi`,
`claude-agents-many-find-100x32.ansi`,
`claude-agents-many-find-list05-100x32.ansi`,
`claude-agents-many-find-empty-100x32.ansi`,
`claude-agents-many-groupjump-100x32.ansi`,
`claude-agents-many-completed-enter-100x32.ansi`.

### Chosen gap

fdx already groups by lifecycle with a stable urgency sort and a compact view,
but had no filter and its selection was a bare index: a status change that
reordered the list could move the highlight to a different session. Added
`Ctrl+F` filter over id/task/project/state/section with an explicit empty
state, and made the view rebuild preserve the selected session's id across
reorders. Captures: `fdx-hub-many-initial-100x32.ansi`,
`fdx-hub-filter-beta-100x32.ansi`, `fdx-hub-filter-empty-100x32.ansi`,
`fdx-hub-filter-applied-100x32.ansi`; visual golden `39-hub-filter`.

### Follow-up: grouping, collapse and group jumps

The many-session study also showed that Claude's section headers are
selectable: `Alt+↓` moved the highlight from a working row onto the
`Completed` header, `Enter` expanded the collapsed `Completed 11` group, and
the selection follows the row identity while sections re-sort.

fdx now models the hub as rows (header or session) instead of a session
array:

- headers are selectable and collapsible; a collapsed header shows the count
  of matching sessions (`Completed 6`);
- `Alt+↑/↓` jumps to the previous/next group header;
- `Enter` toggles a header and attaches a session;
- session actions (details, reply, rename, spawn, stop, model, detach) act
  only when the selected row is a session;
- the row rebuild keys on the selected row (session id or header rank), so a
  status change or filter edit keeps the highlight on the same row.

Captures: `fdx-hub-grouped-initial-100x32.ansi`,
`fdx-hub-group-collapsed-100x32.ansi`. Visual golden `39-hub-filter` now
shows the filtered list with the group header selected and collapsed.

## Follow-up study: empty, dead, unreachable and reconnect states

Fourth tmux run (`tmux -L fdx-parity-ae` for Claude, `fdx-parity-ae2` for
fdx, 100x32), using an isolated Claude config dir and an isolated fdx runtime:

- **Zero sessions (Claude).** All lifecycle blocks stay on screen with their
  explanations (`Needs input`, `Working`, `Completed`), the header says
  `nothing running`, the dispatch input is framed by rules and the footer is
  `? for shortcuts`. fdx showed only two terse lines.
- **Dead session (Claude).** Killing a background session's process showed
  `SIGKILL (137); respawning`, then the session came back and continued with
  `Continue from where you left off.` (automatic respawn).
- **Dead session (fdx).** The row stays in the list marked `dead` (red) and
  the header count excludes it (`Agents Hub · 1 session` for two rows); there
  is no automatic respawn.
- **Unreachable session.** `SIGSTOP` on the process: Claude's list stayed
  clean and kept rendering; fdx showed `not responding`, but each failed
  probe printed `WARN client: timeout waiting for response to system.hello`
  over the TUI, corrupting rows and accumulating after reconnect.
- **Reconnect.** `SIGCONT`: Claude's list reordered but the selection stayed
  on the same header; fdx recovered the row to `DONE`, with the same log
  corruption still on screen.

Captures: `claude-agents-zero-sessions-100x32.ansi`,
`claude-agents-two-bg-100x32.ansi`, `claude-agents-dead-session-100x32.ansi`,
`claude-agents-after-respawn-100x32.ansi`,
`claude-agents-unreachable-100x32.ansi`,
`claude-agents-unreachable-late-100x32.ansi`,
`claude-attach-unreachable-100x32.ansi`,
`claude-agents-after-reconnect-100x32.ansi`,
`fdx-hub-zero-sessions-100x32.ansi`, `fdx-hub-two-sessions-100x32.ansi`,
`fdx-hub-dead-session-100x32.ansi`,
`fdx-hub-unreachable-session-100x32.ansi`,
`fdx-hub-unreachable-clean-100x32.ansi`,
`fdx-hub-after-reconnect-100x32.ansi`.

### Chosen gaps

1. **TUI log corruption on unreachable/reconnect (highest value).** The TUI
   now redirects logging to `<runtime>/logs/fdx.log`; a stopped session still
   shows `not responding`, but the screen stays clean and the warnings are
   inspectable in the file. Covered by a `log_set_file` round-trip in
   `tests/test_util`.
2. **Empty-state parity.** Zero sessions now keeps the lifecycle blocks and
   their explanations visible (at enough height) instead of two terse lines.
   Visual golden `01-initial-screen` is updated.

Not implemented: automatic respawn of a killed background session (`fdx` keeps
the dead row for review; `fdx session restart` is explicit).

### Follow-up: automatic respawn

Claude's agents view showed `SIGKILL (137); respawning` and resumed the killed
background session with `Continue from where you left off.` (captures
`claude-agents-dead-session-100x32.ansi`,
`claude-agents-after-respawn-100x32.ansi`).

fdx now does the same for a hub session whose socket disappears without a
clean `session.shutdown`:

- `src/session/respawn.c` is a pure bounded policy: at most three attempts,
  exponential backoff from 2s (2s, 4s, 8s, capped at 30s), a 15s startup grace
  after a successful restart, and a one-line note for the hub row.
- The TUI restarts the session in a background thread with `smgr_restart`, so
  the id and history are preserved and the UI stays responsive; the row shows
  `SIGKILL; respawning (n/3)…`, then `respawned (n/3)` or the failure reason.
- Opt out with `[sessions] auto_respawn = false` or `FDX_AUTO_RESPAWN=0`.
  Explicit `fdx session restart` is unchanged.

Live evidence: `fdx-hub-respawn-killed-100x32.ansi` (killed process shown with
`respawned (1/3)`) and `fdx-hub-respawn-recovered-100x32.ansi` (same session
id back as `DONE`).

## Follow-up study: session action menu

Fifth tmux run (`tmux -L fdx-parity-ai`, 100x32) on a selected session in
Claude's agents view:

- `Enter` opens the session, `Space` opens the inline reply composer,
  `Ctrl+R` renames inline, `Ctrl+S` toggles the compact view, `Ctrl+F` finds,
  `Alt+1-3` opens directly and `Alt+↑/↓` jumps groups.
- `Ctrl+X` is the destructive action and is **two-step**: the first press only
  changes the footer to `ctrl+x to confirm`; a second press within the window
  stops the session. There is no undo prompt. The stopped row stays in the
  list with a `∙` marker rather than disappearing.
- `claude respawn` is a CLI action, not a hub key.

Captures: `claude-agents-actions-initial-100x32.ansi`,
`claude-agents-stop-confirm-100x32.ansi`,
`claude-agents-stopped-after-confirm-100x32.ansi`.

fdx already had attach, reply, rename, details, filter and compact view, but
no way to stop a session from the hub. Implemented:

- `Ctrl+X` arms a per-session confirmation (`ctrl+x to confirm`, four-second
  timeout, `Esc` cancels); a second press stops it in a background thread via
  `smgr_stop`, so the UI stays responsive.
- The row moves to `Stopped` and the pane/footer reports the result; failures
  keep the row and show the reason.
- `src/session/actions.c` holds the pure confirmation state (id match,
  timeout, consume-on-hit), covered in `tests/test_sessions`.

Captures: `fdx-hub-stop-confirm-100x32.ansi`, `fdx-hub-stopped-100x32.ansi`.
Visual golden `40-hub-stop-confirm` covers the armed state. No undo is offered
(restart is `fdx session restart`), matching the reference.
