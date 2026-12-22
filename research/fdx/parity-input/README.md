# Input / multiline parity study

Real terminal study behind the input-editor parity fix (FDX-PARITY-INPUT).

- Reference: Claude Code v2.1.336 (`/usr/local/bin/claude`), tmux 3.5a,
  100x32 panes, live gateway (`/data/workspace/.fdx-gw.env`, sourced - the
  key is never written to these captures).
- Client under test: `fdx` built from this worktree, same pane size and the
  same project directory (`/data/workspace/parity-input-lab`).
- Raw captures: `claude/r2-*.txt`, `fdx/r2-*.txt` (clean-state key script),
  `fdx/r3-*.txt` (targeted Ctrl+U / Ctrl+K runs) and `claude-f/`,
  `fdx-f/` (follow-up round: paste chips, `@` ranking, history rule). Every
  file starts with the section label, the exact keys sent, the tmux cursor
  position and pane size, followed by `tmux capture-pane -e -p` output.

Reproduce: start both TUIs on one private socket
(`tmux -L fdx-parity-a new-session ...`), source the gateway env for each
client, then drive the key scripts
(`/data/tmp/input_round2.sh claude|fdx` during the study). The lab project is
just `README.md`, `notes.txt` and `src/main.c`.

## Observed comparison

| Behaviour | Claude Code 2.1.336 | fdx before the fix |
|---|---|---|
| Multiline continuation indent | 2 columns | 2 columns (match) |
| Growth / cap at 100x32 | 11 content rows, `↑ N more` / `↓ N more` on the rules | 11 rows with both indicators (match) |
| `Ctrl+U` in a multiline draft | kills to the start of the **current line** (`aa\nbb\ncc` on `bb` -> `aa\n\ncc`) | killed to the start of the **buffer** (all of `aa\nbb`) |
| `Ctrl+K` on a line | kills to the line end; at EOL kills the newline and joins the next line (`l3` + `l4` -> `l3l4`) | killed to the end of the buffer (removed `cc` from another line) |
| `Ctrl+W` on a path | removes the whole path in one press | same (match) |
| `Ctrl+Y` after a kill | restores it | same (match) |
| Wrapped single line `Ctrl+U` | only the last display row is removed (reference quirk) | whole logical line; kept as the documented readline behaviour |
| 3-line paste | inserted inline | inserted inline (match) |
| >800-char or >3-line paste | chip `[Pasted text #N]` (one line) or `[Pasted text #N +K lines]` (K = lines beyond the first), ids from 1, hint `paste again to expand` | now the same chip text and numbering; no hint (hint is cosmetic) |
| `@src` mention | menu lists `src/`, `src/main.c`; Tab inserts `@src/` | menu lists `src/main.c`; Tab inserts `@src/main.c` (directories are not indexed - still different) |
| History recall | `Up` walks older entries, rule shows `History N/M` | now walks older entries and shows the same rule (was: stuck on the newest entry, no rule) |
| `\` + Enter, Alt+Enter, Ctrl+J | insert a newline | same (match) |
| Shift+Enter (tmux, no extended keys) | submits | submits (match) |
| Double `Esc` on empty input | opens Rewind | opens Rewind (match) |

## Fixed gap

`Ctrl+U` and `Ctrl+K` ignored logical line boundaries: a single `Ctrl+U`
could wipe a whole multiline prompt and `Ctrl+K` could delete text from a
later line. The reference (readline semantics, also what
`docs/ux/input-interaction-specification.md` already specifies) scopes them
to the current line, with `Ctrl+K` joining the next line when pressed at
EOL. `src/input.c` now implements exactly that; `tests/test_ux.c` covers the
multiline cases.

## Follow-up round: paste chip, mention ranking, history rule

Captures: `claude-f/01..07-paste*`, `fdx-f/01..07-paste*`,
`claude-f/01..07-mention*`, `fdx-f/01..07-mention*`,
`claude-f/01-after-submits..07-down2`, `fdx-f/01-after-submits..07-down2`
plus the live `fdx-f/r4-*` verification runs.

| Finding | Reference | fdx | Action |
|---|---|---|---|
| Chip text, one line | `[Pasted text #1]` | was `[Pasted text #1 +1 lines]` | fixed: no suffix for one line |
| Chip text, N lines | `[Pasted text #6 +1 lines]` for 2 lines, `+3` for 4 | was `+2` / `+4` (counted all lines) | fixed: counts lines beyond the first |
| Chip numbering | starts at `#1` | started at `#0` | fixed |
| "Paste again to expand" | hint shown under the chip; pasting again actually appends another chip in this version | no hint | hint not implemented (behaviour is not an expand in the reference either) |
| `@` menu rows | directories (`src/`) plus files, directories first on a prefix match | files only | deferred: file index has no directory entries; changing it affects many exact-count tests |
| History rule | `─── History N/M ───` on the rule above the input, N=1-based from oldest | no rule, and repeated Up kept re-recalling the newest entry | fixed: browsing state survives the text set, rule drawn from `ed_history_label` |

Thresholds stayed aligned: 799 chars inline, 900 chars chip, 4 short lines
chip, 3 lines inline (both clients). `Ctrl+U`/`Ctrl+K` line scoping from the
first round is unchanged.
