# Slash-command menu parity study

Real terminal study behind the `/` menu parity work (FDX-PARITY-SLASH).

- Reference: Claude Code v2.1.336 (`/usr/local/bin/claude`), tmux 3.5a,
  100x32 panes (one 100x50 probe), gateway env sourced from
  `/data/workspace/.fdx-gw.env` - the key is never written to these captures.
- Client under test: `fdx` built from this worktree, same socket
  (`tmux -L fdx-parity-s`), pane size and project directory
  (`/data/workspace/parity-input-lab`).
- Raw captures: `claude/*.txt`, `fdx/*.txt`. Every file starts with the
  section label, the exact keys sent, the tmux cursor position and pane size,
  followed by `tmux capture-pane -e -p` output. `claude/20-scroll-all.txt`
  walks the whole reference list with Down.

## Observed comparison (before the fix)

| Behaviour | Claude Code 2.1.336 | fdx |
|---|---|---|
| Menu size | fixed 5-row window, even at 100x50 | up to 17 rows |
| Ordering | flat list, alphabetical command names | registry order (`UX_COMMANDS`) |
| Group headers | none in this environment (no custom/MCP commands configured) | none |
| Rows | `name` + description; aliases shown as `/clear (reset)`, `/exit (quit)`, `/config (settings)` | `name args` + `command · description`; aliases hidden |
| Alias matching | yes: `/quit` finds `/exit (quit)`, `/res` finds `/clear (reset)`, `/set` finds `/config (settings)` | no: `/quit` and `/set` had no match |
| Filtering | matches command names, aliases and descriptions, ranked by quality | name matches first, description matches only when no name matched |
| Empty query | first five commands alphabetically | all commands in registry order |
| Argument hint | not in the menu; after Tab it is shown dim in the input: `/rename  [<name>]` | in the menu (`/rename <name>`); nothing after Tab |
| Tab | completes the command, adds two spaces and the argument hint | accepts the row, adds one space |
| Enter on an exact command (`/help`) | runs it immediately | accepts the menu row first (needs a second Enter) |
| Unknown `/zzz` | `No commands match "/zzz"` while typing; Enter clears the input | `No commands match "/zzz"`; Enter submits and dispatch prints `Unknown command '/zzz' — try /help.` |

## Fixed gaps

- Alias annotation in the menu (`/clear (reset)`) and alias-aware matching.
- One ranked filter pass: command-name prefix, name/alias substring, rest of
  the row, then description - descriptions now match even when a name match
  exists, and better matches sort first.
- `Enter` on an exact command name or alias runs it instead of accepting the
  row.
- `Tab` inserts two spaces and the input renders the dim argument hint
  (`[<name>]`) for the accepted command.

## Deferred

- The reference's fixed 5-row window and alphabetical base order. fdx keeps
  its 17-row view and registry order, which groups related commands; the
  ranking within a filter now follows match quality.
- The reference silently clears an unknown slash command on Enter, while fdx
  keeps the explicit unknown-command error (documented as an intentional
  difference in `docs/ux/slash-commands.md`).
