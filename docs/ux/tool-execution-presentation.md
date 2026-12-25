# fdx UX — Tool Execution Presentation

Sources: official tools reference + interactive-mode docs `[DOCS]`; fdx
code `src/conversation.c` (`MSG_ACTIVITY` rendering), `src/agent/tools.c`
/ `src/engine/toolreg.c` (runtime) `[FDX]`; golden screens 06–09/15/16
`[FDX]`.

## Visual lifecycle (§10, all stages) `[FDX]`

| Stage | Looking around | Commands, changes, other tools |
| --- | --- | --- |
| Running | `  Reading 1 file…` | `● Bash(make)` with a grey dot, `  ⎿  Running…` |
| Done | `  Read 1 file` | the dot in the success color, the result behind `  ⎿  ` |
| Failed | `  Read 1 file · 1 failed` | the dot in the error color, `  ⎿  Error: …` |
| Denied | | `● Bash(make install)`, `  ⎿  Denied` |

| Tool | Row | Result |
| --- | --- | --- |
| Read, Grep, Glob, git status and the like | folded, whatever their order: `  Searched for 1 pattern, read 2 files` | in Ctrl+O |
| Bash | `● Bash(command)`, at most two lines of it | three lines of the output, or `(No output)` |
| Edit | `● Update(path)` | `Added 2 lines, removed 1 line` and the hunks: line numbers, a green or red ground up to the edge |
| Write | `● Write(path)` | `Wrote 3 lines to path` and the first ten |
| WebFetch, WebSearch | `● Fetch(url)`, `● Web Search(query)` | |
| MCP | `● server - tool (MCP)` | |
| `!command` of the person | `! command` on a grey ground | the output |

## Collapse / expansion (§10) `[DOCS]`+`[FDX]`

- Detail longer than 3 lines shows the first 3 + `… +N lines
  (ctrl+o to expand)` (exact reference note format `[DOCS]`).
- Ctrl+O transcript viewer renders ALL detail with timestamps; conversation
  stays compact (golden 15 expanded vs 16 collapsed).
- The session still stores a call as one line (``Ran `make` · exit 2``,
  `Read 2 files · a.c, b.c`); `src/conversation.c` turns it into the row, so
  saved conversations show the new rows too.

## Presentation rules (mission §10) `[FDX]`

- Tool calls never render as raw JSON blocks: the header is the
  tool and its short target (`Bash(make)`, `Update(src/main.c)`).
- Output is readable and compact: single over-long detail lines ellipsize;
  multi-line results collapse.
- Tool rows own a consistent indent geometry: `● ` header, `  ⎿  `
  first result line, 5-space continuation.
- Elapsed seconds stamp on completion (stop-condition: set when status
  leaves RUNNING — `conv_set_activity`), never on running rows.

## Architectural boundary (§10.1) `[FDX]`

fdx executes tools through its own runtime: tool invocation, execution,
output capture and approval live in the session process
(`src/agent/tools.c`, `src/engine/*`); the TUI only mirrors IPC events
(`agent.activity`, `agent.message.*`). Claude Code is never invoked,
spawned or depended upon at runtime.

## Inline output caps `[DOCS]` vs fdx `[DEVIATION]`

The reference caps inline tool output (~30,000 chars success /
~10,000 failure) and streams Bash output to a working file. fdx caps
display via the collapse mechanism (3 lines + expand) and bounds IPC
payloads by config; the numeric caps differ — classified Equivalent in
the matrix (user-visible behavior — compact inline + expandable —
matches).

## Testing `[FDX]`

`test_ux`: symbol selection per status, collapse threshold, group
counting, elapsed formatting. `tests/pty_smoke.py`: asserts rendered
blocks contain `●` and `⎿` headlessly; `test_conversation` compares whole
turns with their expected rows. Visual screens 06/07
(invariants while running), 08 (completion), 09 (failure), 15 (expanded),
16 (collapsed).
