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

## Directory mentions and ranking (round J)

Captures: `claude-j/01-empty..17-src-main`, `fdx-j/01-empty..17-src-main`
(the fdx set was re-captured after the fix). Same socket, pane size and lab
project; the lab gained `notes/inside.txt` and `src/main/helper.c` for the
prefix probes.

| Observation | Claude Code 2.1.336 | fdx before | fdx after |
|---|---|---|---|
| Empty query order | `README.md`, `notes.txt`, `src/`, then non-project rows | files only (`README.md`, `notes.txt`, `src/main.c`) | `README.md`, `notes.txt`, `src/`, `src/main.c`, `src/main/`, ... (path order) |
| `@src` | `src/` first, then `src/main.c` | only `src/main.c` | `src/`, then `src/main/`, `src/main.c`, ... |
| `@src/` | `src/` first | only `src/main.c` | `src/` first |
| `@note` | `notes/` (menu caps at 5 rows, so `notes.txt` is below it) | `notes.txt`, `notes/inside.txt` | `notes/`, `notes.txt`, `notes/inside.txt` |
| `@main` | `src/main.c` (no `src/main/` row observed) | `src/main.c` | `src/main/`, `src/main.c`, `src/main/helper.c` |
| Tab on `@src` | inserts `@src/` (directory) | inserted `@src/main.c` | inserts `@src/ ` (directory) |
| Row label | `+ ` prefix, no group text | `file` | `file` / `directory` |

Implementation: `FileList` now carries directories as paths with a trailing
slash. The plain walk adds every directory it queues, and the git listing
synthesizes each file's parent prefixes, so both index kinds agree. Directory
basenames keep the slash (`src/`), which lets the existing ranker
(prefix > basename substring > path substring > subsequence, then shorter
path) put a directory ahead of its children without a special case.
Directories are collected separately and do not consume the file cap. The
reference's menu is a 5-row window that also mixes in agent/skill/topic rows;
fdx shows only project entries, and it lists every matching directory prefix
(the reference omitted `src/main/` in these captures), which is the one
remaining ranking nuance.

## Row types and mixed ranking (round N)

Captures: `claude-n/01-empty..21-empty-tall`, `fdx-n/01-empty..09-agent`
(fdx captured after the change). The reference mixes three row types in one
ranked menu; fdx now does the same.

| Row type | Reference | fdx |
|---|---|---|
| File / directory | `+ README.md`, `+ src/` | `+ README.md`, `+ src/` (same) |
| Agent | `* general-purpose (agent)` + description; `(agent)` is part of the matchable name, so `@a` and `@gen` list every agent | `* lead (agent)` + description for the nine `AgentRole` names; same suffix matching |
| Skill | ordinary path rows under the skills directory (`+ /data/home/.claude/skills/instabox/`, `.../SKILL.md`) | ordinary path rows for every discovered skill (`<dir>/` and `<dir>/SKILL.md`); fdx skills live under `~/.config/fdx/skills` and `<project>/.fdx/skills` |
| Topic (MCP resource) | `◇ instabox:instabox://topic/desktop` + description | `◇ <uri>` + description from `resources/list` on the session's MCP servers |

Other observations and decisions:

- Empty query: the reference lists paths (and a topic) but no agents. fdx
  does the same: paths first, topics last, agents only for a non-empty query.
- Ordering is one rank for every row type - basename prefix, basename
  substring, path substring, subsequence, then shorter text and byte order -
  so `src/` stays ahead of `src/main.c` and the `(agent)` suffix makes agents
  match "agent" exactly like the reference.
- Tab completes the longest common prefix of the visible rows when it is
  longer than the typed token (`@topic` -> `@instabox://topic/topic_`), and
  otherwise accepts the selected row; Enter always accepts the selection.
  Agent rows are inserted quoted with their label (`@"lead (agent)"`), as the
  reference does.
- The reference menu shows at most 5 rows and mixes in Claude-only rows
  (skills, agents, MCP topics from `~/.claude`); fdx shows up to 17 project
  rows plus its own agents/skills/topics. Row counts therefore differ, not
  the row semantics.

## Ctrl+R history search (round AB)

Captures: `claude-ab/01-initial..13-ctrl-s-scope` (real tmux, 100x32,
Claude Code 2.1.336) and `fdx-ab/01-initial..13-ctrl-s-scope` (before),
`fdx-ab-fixed/` (after). In a fresh session with no conversation checkpoints
Ctrl+R opens the reference's history browser; once the conversation has
checkpoints, Ctrl+R is Rewind, so the study used a fresh second session.

| Behaviour | Reference | fdx before | fdx after |
|---|---|---|---|
| UI | full browser: `Search prompts · everywhere`, aged list, preview box, `⌕ Filter history…` | inline `reverse-search:` label over the input | same inline UI |
| Empty query | list of all prompts, newest selected | empty input | newest entry shown |
| Incremental query | case-insensitive substring filter, newest match selected on every edit | continued searching older entries from the previous match (typing `a`,`l`,`p`,`h`,`a` walked five entries back) | restarts from the newest match on every edit (`ux_hist_search`) |
| Next/prev match | Up or Ctrl+R older, Down newer, no wrapping | Up/Ctrl+R older only, no Down | Up/Ctrl+R older, Down newer, no wrapping |
| Backspace | re-filters; empty query shows the full list | re-searched older, cancelled on empty | re-filters from newest |
| Accept | Enter or Tab puts the entry in the input (does not run it) | Enter accepted **and ran** the prompt | Enter/Tab accept only |
| Cancel | Esc restores the draft | same | same |
| No match | `No prompts match "query"`, empty preview | previous match stayed in the input, no notice | input cleared, `(no match · esc cancel)` |
| Multiline entry | first line in the list, full text in the preview box | rendered as a multiline input | same |
| Scope | Ctrl+S cycles everywhere -> session -> project -> everywhere; the query survives the switch and a new Ctrl+R starts at everywhere | Ctrl+S stashed the draft (search-mode key was unhandled) | same cycle with explicit labels: session = prompts from this TUI session, project = the persisted project history, everywhere = every `history-*` file; query preserved, state dropped on Esc |

Scope captures: `claude-ab/14-scope-everywhere..17-scope-reopen` and
`fdx-ab-fixed/r5-scope-*`.

The reference's full browser and scope switch are UI surfaces beyond the
inline editor; the matching semantics (newest-first re-filter, bidirectional
stepping, accept-without-run, no-match state, draft restore) are implemented.

## Kill ring / yank (round AM)

Captures: `claude-am/01-before-ck..32-xy-ck-cu-cy` and `fdx-am/` (same key
script, unique socket `tmux -L fdx-parity-am`, 100x32).

| Behaviour | Reference (2.1.336) | fdx |
|---|---|---|
| `Ctrl+K` / `Ctrl+U` / `Ctrl+W` then `Ctrl+Y` | restores the killed text | same |
| `Alt+Y` after a yank | cycles older ring entries and wraps | same |
| Consecutive backward kills then yank | `abc def` -> `C-w C-w C-y` gives `abc def` | gave `defabc` (kills appended newest-last) |
| Mixed forward+backward kills | `XY` with cursor between, `C-k C-u C-y` gives `XY` | gave `YX` |
| Multiline `Ctrl+K` at EOL | joins the next line; `Ctrl+Y` restores the newline | same (line-scoped kills from round AB) |
| Kill keys with a menu open | `Ctrl+W` on `/he` clears the token; the menu updates | keys were swallowed |
| Kill/yank during `Ctrl+R` | `Ctrl+W` clears the query, `Ctrl+Y` restores it | keys were swallowed |

Fixed: backward kills now prepend to the kill-ring head (forward kills still
append), so yanked text keeps buffer order; kill/yank keys are routed to the
input while a popup is open and to the search query during `Ctrl+R`. The
command menu also resets its selection to the best match when the filter
changes (found by the PTY test).

## Bracketed paste (round AF)

Captures: `claude-af/01-small-single..16b-enter-after` and
`fdx-af/` (same tmux paste-buffer script). Unique socket
`tmux -L fdx-parity-af`, 100x32, no secrets.

| Behaviour | Reference (2.1.336) | fdx |
|---|---|---|
| Small single-line paste | inserted inline | same |
| Multiline short paste (2-3 lines) | inserted inline | same |
| 4-line paste | chip `[Pasted text #1 +3 lines]` | same |
| 799 / 800 chars | inline | same |
| 801 chars | chip `[Pasted text #2]` | same |
| Chip ids | increment globally (`#1`, `#2`, ... even after clearing) | same |
| `+K lines` | K = lines beyond the first | same |
| Second paste while a chip exists | appends another chip (same text also gives a new id) | same |
| Chip hint | `paste again to expand` shown under the input | no hint |
| Trailing newline in a small paste | inserted, does not submit | same |
| Enter after a chip | submits the expanded content and clears the input | same |
| Paste with `/` menu open | text feeds the command token (e.g. `/help`) | paste was dropped |
| Paste with `@` menu open | text feeds the mention token and the menu keeps filtering | text was inserted but the menu closed |
| Paste during Ctrl+R search | text becomes the search query | paste was dropped |

The chip hint is the only unexplained reference affordance: in these captures
a second paste never expanded the existing chip in either client, so the hint
is not backed by an observed action. The routing gap was fixed in
`src/app.c` (`paste_insert` is shared by the normal input, popups and the
history search); `tests/pty_file_picker.py` covers all three surfaces.

## History-search edge cases (round AL)

Evidence: the Ctrl+R captures above (`claude-ab/16b-scope-query-ctrls1`,
`16c-...`, `17-scope-reopen`; `fdx-ab-fixed/r5-scope-*`) plus the history-file
unit cases in `tests/test_ux.c`.

| Edge case | Behaviour |
|---|---|
| Very long entry | kept whole (a 200 KB entry round-trips; the input view caps at 11 rows and the reference truncates the list row with an ellipsis) |
| Duplicate entries | the file keeps every line; loading dedupes only consecutive identical entries, so a prompt repeated after another one still appears twice (the reference shows duplicate rows too) |
| Case sensitivity | matching is case-insensitive in both (`ux_hist_match` uses `strcasestr`) |
| Special characters | quotes, backslashes, tabs, CR, newline and UTF-8 round-trip through the `\\`, `\n`, `\r` line escaping |
| Corrupted / truncated history | only complete newline-terminated lines are loaded; CRLF endings are accepted; entries containing an embedded NUL are skipped (previously a truncated tail or CRLF residue could become a bogus prompt) |
| Scope switch mid-query | the query survives `Ctrl+S`, the match list is re-filtered in the new scope and the selection restarts at the newest match; state is dropped on Esc and the scope reopens at `everywhere` |

The file hardening lives in `hist_read_entries()` (`src/input.c`), shared by
`ed_history_load` and the `everywhere` scope reader.
