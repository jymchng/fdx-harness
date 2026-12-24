# Card 351: rules for every running session, and two keys that lost work

The real binary in tmux (100x26 and 60x26) with the local stand-in model of
`tests/pty_daily_use.py`. `.ansi` keeps the colours; the temporary folder is
shown as `/tmp/demo`.

| Files | What was done | What it shows |
|---|---|---|
| `1-esc-asks` | Esc in the New Session form with a text | the text stays, Esc again clears it |
| `2-ctrl-y-brings-it-back` | Esc twice, then Ctrl+Y | the cleared text is back |
| `3-revert-asks` | `r` in the `/diff` review | nothing is reverted yet, Ctrl+X confirms |
| `4-rule-not-taken` | `/permissions deny ...` while another session of the project is halted | that session is named |

Tests: `tests/pty_daily_use.py rules_everywhere`,
`tests/pty_hub_typing.py esc_keeps_the_task revert_asks`,
`tests/test_engine_ipc.c`.
