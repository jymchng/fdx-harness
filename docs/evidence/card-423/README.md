# Two activity rows right after each other (card 423)

The real binary in tmux at 100 and 60 columns, a local stand-in model, and a
`PreToolUse` prompt hook that says no. It writes two rows at once: the turn was
stopped, and the call was blocked.

| Capture | Shows |
| --- | --- |
| `before-*` | only the second row, until the session is opened again |
| `after-*` | both, in the order in which the session has them |

Tests: `tests/test_engine_ipc.c` (attaching at every step of such a turn) and
`test_prompt_ends_the_turn_on_screen` in `tests/hooks_events.py`; both fail before.
