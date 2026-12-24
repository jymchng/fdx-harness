# Card 367: the model knows the skills, and the fields of a skill work

The real binary in tmux (100x34 and 60x34) with a local stand-in model. `.ansi`
keeps the colours; the temporary folder is shown as `/tmp/demo`. The project is
trusted and has four skills: `greet` (`allowed-tools: Bash(touch *)`), `deploy`
(`disable-model-invocation`, `effort`), `review` (`context: fork`, `agent:
Explore`) and `state` (a command that no rule allows). The stand-in repeats what
it was sent.

| Files | What was done | What it shows |
|---|---|---|
| `1-menu` | typed `/de` | a skill in the `/` menu, `deploy` is there for the person |
| `2-skills` | `/skills` | the list, with what is restricted and what has no effect |
| `3-model-asks` | the model picks `greet` | the question names what the skill lets run |
| `4-model-used` | Yes | the row of the skill, and the text as the result |
| `5-person` | `/deploy api` | the text with the argument; `effort` is named |
| `6-command-refused` | `/state` | the command did not run, and why |
| `7-fork` | `/review` | an agent of its own; its report comes back as a message |

Tests: `test_skill_list`, `test_skill_rules` and `test_skill_by_person` in
`tests/test_agent_loop.c` (both dialects), `tests/test_skills.c`, and
`tests/pty_daily_use.py skills`.
