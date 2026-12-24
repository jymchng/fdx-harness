# Card 364: options for one run

The real binary in tmux (100x22 and 60x22) with a local stand-in model that
repeats what it was told. `before` is c188410, `after` this branch. `.ansi` keeps
the colours; paths of the temporary folder are shown as `/work`.

| Files | Command | Before | After |
|---|---|---|---|
| `1-commands-off` | `fdx --disable-slash-commands --tools Read "hello"`, then `/help` | refused | the session starts, commands are off |
| `2-resumed-prompt` | `fdx -r <id> --append-system-prompt "..." "and now?"` | refused | the conversation keeps the prompt it began with, and says so |
| `3-wrong-json` | `fdx --settings '{"model": oops}' "tidy up"` | refused | named, nothing starts |
| `4-max-turns` | `fdx -p --max-turns 1` with a tool call | answers after two rounds, exit code 0 | ends after one round, exit code 1 |
| `5-tools` | `fdx -p --tools Read`, the model calls Bash all the same | refused | the call is not run |

Tests: `tests/test_run_options.py` (all nine fail before), `tests/test_cli.c`,
`tests/test_config.c`, `tests/pty_command_line.py`.
