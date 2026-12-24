# Card 389: four tools that never ran with a real provider

The real binary in tmux (100x30 and 60x30) with a local stand-in model
(OpenAI-compatible) that calls the tool by the documented name. `.ansi` keeps
the colours; the temporary folder is shown as `/tmp/demo`. The stand-in repeats
what the tool returned.

| Files | The model calls | What it shows |
|---|---|---|
| `1-skill` | `Skill` with a skill of the project | the body of the skill, with the argument filled in |
| `2-todo` | `TodoWrite` with a list | the list is stored |
| `3-question`, `3-question-answered` | `AskUserQuestion` | the question with its options, then the typed answer as the result |
| `4-plan`, `4-plan-approved` | `ExitPlanMode` in plan mode | the plan to approve, then the mode after it |

Before, the model got "unsupported tool" for `Skill`, and "must be a string"
for the arrays of `TodoWrite` and `AskUserQuestion`.

Tests, for both dialects: `test_every_tool` and `test_tools_of_the_talk` in
`tests/test_agent_loop.c`.
