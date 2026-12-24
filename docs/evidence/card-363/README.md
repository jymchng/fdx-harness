# Card 363: the command line starts a conversation

The real binary in tmux (100x22 and 60x22) with a local stand-in model.
`before` is main at fce893d, `after` this branch. `.ansi` keeps the colours;
paths of the temporary folder are shown as `/work`.

| Files | Command | Before | After |
|---|---|---|---|
| `1-prompt` | `fdx "what is in this folder?"` | "is not a directory" | a session starts with it |
| `2-continue-with-prompt` | `fdx -c "and the tests?"` | "is not a directory" | the last conversation goes on |
| `3-restricting-option` | `fdx --max-budget-usd 1 "tidy up"` | `1` taken for a folder | refused by name, exit code 2 |
| `4-unknown-option` | `fdx --nonsense` | ignored, the hub opens | named, exit code 2 |
| `5-doctor` | `fdx doctor` | "is not a directory" | the text of `/doctor` |
| `6-ambiguous-name` | two sessions named `plan`, then `fdx -r plan` | "is not a directory" | the picker with the name typed in |

Tests: `tests/test_cli.c`, `tests/test_headless.c`, `tests/pty_command_line.py`
(all its tests fail before).
