# Thinking and effort (card 372)

The real binary in tmux at 100 and 60 columns, with the local stand-in model of
`tests/test_thinking.py --serve PORT`, asked for as `claude-opus-5-5`.

| Capture | Shows |
| --- | --- |
| `1-choice-*` | `/effort`: the levels of the model, one step to the right |
| `2-saved-*` | after Enter: saved for this model |
| `3-commands-*` | `/effort max`, `/effort status`, `/effort auto` |
| `4-folded-*` | with `showThinkingSummaries`: one line for each thought |
| `5-open-*` | the same with Ctrl+O |
| `6-key-*` | Shift+Up: the next level for this session |

`/effort` was an unknown command before, and `--effort` was refused.

Tests: `tests/test_thinking.py` (what the requests hold, both dialects; all but
the parts about unchanged models fail before), `tests/pty_thinking.py`
(`/effort`, "ultrathink", the thoughts and the keys in the terminal), `tests/test_effort.c`,
`tests/test_config.c`, `tests/test_skills.c`.
