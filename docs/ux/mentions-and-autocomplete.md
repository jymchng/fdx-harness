# fdx UX — Mentions and Autocomplete

Sources: official docs `[DOCS]`; fdx code `src/app.c` (`app_popup_*`),
`src/ux.c`, `src/render.c` `[FDX]`; golden screens 11/12
`tests/visual/golden/` `[FDX]`.

## Trigger inventory

| Prefix | Meaning | Candidate source | fdx status |
| --- | --- | --- | --- |
| `/` (start) | command / skill | `UX_COMMANDS`, skills and commands of your own, plugins, prompts of MCP servers | Exact UX |
| `/` (mid-prompt) | command completion | same | Exact (classic ghost + menu) |
| `@` | file path mention | workspace listing (git-aware) | Exact UX |
| `!` (start) | shell mode | — | Equivalent (fdx tool runtime) |
| `#` (start) | memory note | — | Adapted (session notes store) |
| `:` | emoji shortcode (`:heart:`) | a small table (`EMOJI` in `src/ux.c`) | Adapted |
| Ctrl+V | picture from the clipboard, `[Image #N]` | `wl-paste`, `xclip` or `osascript` | Equivalent |
| bracketed paste | `[Pasted text #N]` / `[Pasted text #N +K lines]` chip (K = lines after the first) | clipboard stream | Exact (thresholds 800/3) |

## Mention → context resolution (must not be decorative) `[FDX]`

A `@path` mention is resolved by the session at submit time: the file is
read through fdx's tool runtime and its content (plus path metadata)
ships with the message to the agent — the UI, the IPC payload and the
agent-visible context agree. If the path does not resolve, the agent's
tool run reports the failure visibly (visual screen 09 shows a failed
read) — the UI never fakes success.

**Pictures.** `@picture.png` attaches the picture itself (PNG, JPEG, GIF, WebP), and so
does pasting the path of one. If the model takes no pictures, fdx says so and does
not send it. A PDF file is not attached; the model reads it with `Read`.

## Command autocomplete behavior (`/`) `[DOCS]`+`[FDX]`

- Open: typing `/` at message start (or after a space mid-prompt).
- Menu rows: `› /name <arg-hint>` + right-aligned description.
- Filtering: prefix matches first (registry order), substring fallback
  (the reference's fuzzy behavior) `[DOCS]`.
- Ghost completion: the rest of the best prefix match is shown inline, with
  `+N` for the other matches
  `[DOCS]` `[FDX]` (unit-tested).
- Keys: ↑↓ navigate · Tab accept/insert (open list when ambiguous) ·
  Enter accept/run · Esc close · typing continues filtering.
- Empty query + Tab (mid-prompt `/`) lists every command `[DOCS]`.

## File mention autocomplete (`@`) `[FDX]`

- Trigger: `@` at the start of a word, anywhere in the prompt.
- Candidates (`src/fileindex.c`): in a git work tree, tracked plus untracked
  files with ignore rules applied, including nested repositories and
  submodules; elsewhere a directory walk that skips VCS metadata and common
  build directories. Directories are offered too, with a trailing `/`
  (`src/`), matching the reference's `+ src/` rows.
- The list also carries picker-only rows, ranked together with the paths:
  agents (`* lead (agent)` plus a description, one per `AgentRole`, and
  the kinds of [subagents](subagents.md), own ones included), skill
  paths (`<skill dir>/` and `<skill dir>/SKILL.md` for every discovered
  skill) and MCP resource topics (`◇ <uri>` plus the resource description,
  read from the session's `resources/list`). Agents are offered only for a
  non-empty query; an empty query lists paths first and topics last, like
  the reference.
- The index is built on a worker thread, cached for the session and refreshed
  each time the picker opens. The menu shows `indexing files…` until the first
  list exists.
- Limits: 50,000 files, 16 MB of path text and 30 s per build (directories are
  indexed alongside the files and do not consume the file cap). When one is
  hit the menu says that only the first N files are indexed.
- Symlinked directories are never entered; a symlink is offered only if it
  resolves to a regular file inside the project.
- Ranking: basename prefix, basename substring, path substring, subsequence;
  then shorter text, then byte order. ASCII case is ignored. Because a
  directory's basename keeps its trailing slash, `@src` ranks `src/` before
  `src/main.c`, and a deeper directory before its children. The `(agent)`
  suffix is part of the name, so `@a` or `@gen` match every agent, as in the
  reference. The best 200 are selectable; the badge counts all matches.
- Every edit filters the full list again, so Backspace widens the results.
- Keys: ↑↓ select · Tab/Enter accept · Esc close. Tab first extends the input
  to the longest common prefix of the visible rows when that is longer than
  what was typed (`@topic` -> `@instabox://topic/`) and keeps the menu open;
  otherwise it accepts the selection. Enter always accepts the selection,
  and sends the prompt when the mention is already a complete path or
  nothing matches, as in the reference. Other editing keys close the menu
  and act normally.
- Insertion: `@path` plus a space; `@"my path"` when the path has blanks. A
  directory is inserted with its trailing slash (`@src/ `), a topic as its
  URI, and an agent row quoted with its label (`@"lead (agent)" `), as the
  reference does.
- Cross-session mentions (reference v2.1.232+ suggests live sessions
  after `@`+letter): fdx's equivalent is the Agents Hub (`←` on an empty prompt) —
  different surface, same capability class `[DEVIATION]`.

## Paste chip behavior `[DOCS]`+`[FDX]`

- Thresholds: >800 chars or >3 lines collapse to
  `[Pasted text #N]` (one line) or `[Pasted text #N +K lines]` (K = lines
  after the first; reference format verified against 2.1.336; writer,
  conversation renderer and submit parser all use the
  same string so history recall resends correctly).
- Editing: deleting across a chip removes it whole; Ctrl+Y restores.
- Expansion: toggling the last attachment expands a boxed preview in the
  conversation (`ctrl+o` transcript shows full content).

## Error handling `[FDX]`

- No candidates: menu closes (commands) or shows "no matching files"
  (files; typing a space closes it) — never a dead popup.
- Failed mention resolution: visible tool-failure block (screen 09), not
  a silent drop.
- Non-existent `@path` submitted: the agent's read tool fails visibly;
  the conversation shows the failure block with the error text.

## Testing `[FDX]`

`test_ux`: command filter/ghost/count cases. PTY smoke: `@README.md`
mention flows through send → tool run. Visual screens: 11 (command menu
with descriptions + hints), 12 (file mention menu), 20 (paste chip),
09 (failed mention path).
