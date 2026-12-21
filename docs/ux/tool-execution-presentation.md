# fdx UX — Tool Execution Presentation

Sources: official tools reference + interactive-mode docs `[DOCS]`; fdx
code `src/conversation.c` (`MSG_ACTIVITY` rendering), `src/agent/tools.c`
/ `src/engine/toolreg.c` (runtime) `[FDX]`; golden screens 06–09/15/16
`[FDX]`.

## Visual lifecycle (§10, all stages) `[FDX]`

| Stage | Rendering |
| --- | --- |
| Invocation | `⏺ <Verb> <target>` in accent color + spinner glyph at line end (state-driven; static `✻` when animation off) |
| Running | row updates in place; live detail under `⎿ ` (dim) when the tool reports progress |
| Completion | `⏺ <Verb> <target>  ✓` (✓ success color; `✓ Ns` when elapsed > 0) + `⎿ ` result lines (dim), grouped under the header |
| Failure | `⏺ <Verb> <target>  ✗` (error color) + `⎿ ` error text in error color (e.g. `cannot read file: missing.txt`) |
| Pending | `⏺ <Verb> <target>  ·` (dim dot) while queued for approval |

Golden `08-tool-completion.txt` (measured): `⏺ List . ✓` header with
`⎿ Listing files` detail; golden `09-tool-failure.txt`:
`⏺ Read missing.txt · cannot read file: missing.txt  ✗`.

## Collapse / expansion (§10) `[DOCS]`+`[FDX]`

- Detail longer than 3 lines shows the first 3 + `… +N lines
  (ctrl+o to expand)` (exact reference note format `[DOCS]`).
- Ctrl+O transcript viewer renders ALL detail with timestamps; conversation
  stays compact (golden 15 expanded vs 16 collapsed).
- Repeated same-tool runs group into `⏺ <Verb> … ×N (ctrl+o to expand)`
  when intermediate details are unexpanded — the reference's
  `Called slack 3 times` pattern `[DOCS]` `[FDX]`.

## Presentation rules (mission §10) `[FDX]`

- Tool calls never render as raw JSON blocks: headers are human verb
  phrases (`List .`, `Read src/main.c`, `Create notes.txt`,
  `Run make`), args shown as short targets.
- Output is readable and compact: single over-long detail lines ellipsize;
  multi-line results collapse.
- Tool rows own a consistent indent geometry: `⏺ ` header, `  ⎿ `
  first detail line, 4-space continuation — identical to the reference's
  bullet/result nesting `[DOCS]`.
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
blocks contain `⎿` and a `✓`/`✗` marker headlessly. Visual screens 06/07
(invariants while running), 08 (completion), 09 (failure), 15 (expanded),
16 (collapsed).
