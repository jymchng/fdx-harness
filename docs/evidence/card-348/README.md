# Card 348: WebFetch and answers without end

The real binary in tmux (100x30 and 60x30) with a local stand-in that is both
the model and, through `http_proxy`, the web. `before` is the branch this one
starts from, `after` this branch. `.ansi` keeps the colours.

| Files | What was done | Before | After |
|---|---|---|---|
| `2-redirect` | the page redirects to another host | the other host's page is fetched | nothing more is fetched, the model gets the new address |
| `3-endless` | the model sends one line that never ends | keeps reading, 70 MB in the session after 9 s | stopped with an error, 4 MB |

The tests are in `tests/test_tools_exec.c`, `tests/test_provider_retry.c`,
`tests/test_mcp.c` and `tests/test_diff.c`.
