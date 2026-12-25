# Card 368: subagents of one's own

The real binary in tmux (100x24 and 60x24) with a local stand-in model that
repeats what it was told. `before` is the state this branch starts from, `after`
this branch. `.ansi` keeps the colours; the temporary folders are shown as
`/work` and `/home`
(a path cut off at the edge in `9-taken-name-60` stays as it was). The project has `.claude/agents/code-reviewer.md` (tools
Read and Grep, purple, and `memory`, which has no effect yet) and a `broken.md`
without a description.

| Files | What | Before | After |
|---|---|---|---|
| `1-agents-wrong` | `fdx -p --agents` with two mistakes | not supported | each mistake on a line, exit code 1 |
| `2-own-agent` | the model starts `code-reviewer` | refused: not one of the seven roles | it runs, and the field without effect is named |
| `3-board` | Ctrl+T | | its kind, in its colour |
| `4-picker` | `@code-rev` | | `code-reviewer (agent)` with its description |
| `5-doctor` | `/doctor` | | the agents, and what is wrong with the files |
| `6-main-agent` | `fdx --agent code-reviewer "..."` | | the session runs as that agent |
| `7-taken-name-print` | an untrusted project has a `reviewer` too: `fdx -p --agent reviewer` | | one's own runs, and a warning says so |
| `8-taken-name-question` | the question about trust in that folder | | names the agent |
| `9-taken-name` | the model started `reviewer` before that answer | | one's own ran, and the row says so |

Tests: `tests/test_own_agents.py`, `tests/test_agents.c`, `tests/test_subagents.c`,
`tests/test_cli.c`.
