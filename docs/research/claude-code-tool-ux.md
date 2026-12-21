# Claude Code Tool Execution UX — fdx Research

Sources: official Tools reference (code.claude.com/docs/en/tools)
`[DOCS]`; interactive-mode doc (Ctrl+O transcript, collapse behavior)
`[DOCS]`. fdx tool runtime: `src/agent/tools.c`, `src/engine/toolreg.c`,
executed in the session process over its own IPC — **Claude Code is never a
runtime dependency**.

## Built-in tools (name — presentation notes) `[DOCS]`

| Tool | Presentation / behavior |
| --- | --- |
| Bash | Streams output to a working file while running; inline result capped ≈30,000 chars (success) / ≈10,000 (failure); 2-min default timeout (`BASH_DEFAULT_TIMEOUT_MS`); 5 GB kill; background-able (Ctrl+B), unique task IDs, output retrievable by Read |
| Edit | "Makes targeted edits … exact string replacement"; shown as file header + hunk diff; `Edit(...)` allow grants read too |
| Read | File read; asks before most files outside working dirs in Manual mode |
| Write | Creates/overwrites; same approval UX as Edit |
| Glob | Find files by pattern; absent by default on mac/linux/WSL (Read-based search used instead) |
| Grep | Content search; same default-absence note |
| NotebookEdit | Jupyter cell edits; replacing a cell clears saved outputs |
| WebFetch | Domain-restricted permissions (`WebFetch(domain:example.com)`) |
| WebSearch | Session search limit |
| Agent | Spawns subagent with own context; runs in background by default; 8 named colors |
| TaskCreate/Get/List/Stop/Update | Task checklist tools (replaced TodoWrite as default) |
| TodoWrite | Legacy checklist tool (disabled by default) |
| AskUserQuestion | Multiple-choice question UI; stays open until answered |
| ExitPlanMode / EnterPlanMode | Plan approval gate |
| Skill | Executes a skill; may ask approval when skill declares allowed-tools/hooks |

## Transient presentation (conversation) `[DOCS]`+`[ASSUMPTION]`

- While running: spinner + tool label with short args
  (`⏺ Bash(npm test)` style in modern builds), indented `⎿` result preview
  when done; running rows keep updating in place (no transcript spam).
- Collapsed by default: long outputs, repeated MCP calls
  (`Called slack 3 times`), cross-session messages (`Message from @sender`).
- Expand: Ctrl+O transcript view shows everything incl. timestamps + model.
- Errors: `⎿` + `Error: …` in error color; permission denials say why.
- File edits show accept/reject affordances and diff; rejected edits render
  dimmed diff (`diffAddedDimmed/diffRemovedDimmed`).

## fdx implementation (Phase 4)

fdx already stores tool runs as `MSG_ACTIVITY` messages with
summary/detail/status and expand toggling (Ctrl+O currently toggles the
last attachment only). Phase 4 changes:

1. **Symbols**: running `⏺ <Tool>(<short-args>)` + spinner on the right;
   done `⏺` + `⎿` detail lines; fail `⎿ Error: …` red; success marker `✓`
   with elapsed seconds.
2. **Collapse**: detail >6 lines shows first 3 + `… +N lines (Ctrl+O for
   all)`; Ctrl+O opens the transcript overlay where all detail renders.
3. **Grouping**: consecutive runs of the same tool collapse into one row
   `⏺ <Tool> ×N (Ctrl+O)` when the intermediate details are unexpanded.
4. **Diff blocks** for edit/write: `+`/`-` colored lines (existing
   diffutil) with word-diff highlight P2.
5. Ownership unchanged: display state lives in the TUI; tool execution
   state lives in the session process; the UI only mirrors IPC events.

## Regression tests (this phase)

`tests/test_ux.c` covers: symbol selection per status, collapse threshold,
group counting, and elapsed formatting. `tests/pty_smoke.py` extended to
assert the rendered tool block contains `⎿` and a `✓`/`✗` marker in
headless PTY runs (deterministic, no timing dependency).
