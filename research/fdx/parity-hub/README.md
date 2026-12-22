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
