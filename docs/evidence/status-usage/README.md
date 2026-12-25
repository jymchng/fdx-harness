# /status, /usage, titles, /rename, /export and /copy

The real binary in tmux at 100 and 60 columns, with a local stand-in model that
also gives the titles. The two earlier days of `/usage` were laid there for the
capture.

| Capture | Shows |
| --- | --- |
| `copy-*` | `/copy` for a reply with a code block and a quote |
| `export-*` | `/export` without a name, after `w` in the list of `/copy` |
| `usage-*` | `/usage`: this session, then all sessions by day |
| `resume-title-*` | `/resume`: the first conversation has the title that the model gave |
| `status-working-*` | `/status` while the model still writes |
| `rename-*` | `/rename` without a name |

Tests: `tests/pty_status_usage.py`, `tests/test_copyblocks.c`.
