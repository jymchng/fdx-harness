# Scheduled prompts, self-paced loops, Monitor (card 381)

The real binary in tmux at 100 and 60 columns, with a local stand-in model that
calls the tools it is told to call.

| Capture | Shows |
| --- | --- |
| `schedule-*` | a reminder made with `CronCreate`, and `/loop 7m …` |
| `tasks-*` | both in `/tasks`, `b` |
| `self-paced-*` | `/loop` without an interval: the model names the time of the next iteration |
| `stopped-*` | Esc on the empty prompt ends that loop |
| `monitor-asks-*` | the question before a command is monitored |
| `monitor-*` | two lines of the command start a turn of their own |

Tests: `tests/test_schedule.c`, `tests/test_background.c`, `tests/pty_schedule.py`.
