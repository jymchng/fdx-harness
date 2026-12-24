# Card 353: a day with `fdx -p`

The real binaries against a stand-in model on 127.0.0.1 and stand-in MCP
servers; a home and a runtime folder of their own; no network and no key.
"Before" is 4.0.139. `before.txt` and `after.txt` are the runs of
`python3 tests/test_print_mode.py` against both.

| Tried | Expected (Claude Code's documentation, or plain sense) | Before | Now |
| --- | --- | --- | --- |
| text, json, stream-json | answer, exit 0 | as expected | same |
| prompt after other options, `fdx -p --resume ID "x"` | it is the prompt | waited for stdin for ever, or "empty prompt" | works |
| unknown option, second prompt, bad `--resume` value | refused | ignored; the bad id continued the latest conversation | exit 2, named |
| `git diff \| fdx -p "review"` | both are sent | the pipe was ignored | both |
| a pipe that says nothing, with a prompt | no endless wait | ignored | warning after 3 s |
| more than 10 MB on stdin | clear error | sent, or ignored | exit 1, clear |
| 2 to 4 MB in the prompt | an answer | "could not send the prompt", or fdx crashed | an answer |
| `fdx --resume ID -p "x"` | the new answer | sometimes nothing, exit 0 | the new answer |
| resume while the session runs elsewhere | the session goes on | it was stopped | goes on |
| Ctrl+C in a turn | exit 130 | as expected | same |
| Ctrl+C in the first moments, SIGTERM, SIGHUP | 130, 143, 129; nothing left | killed; session, curl and commands stayed | as expected |
| `kill -9` of fdx | the session ends too | stayed | ends after 5 s |
| 401 | exit 1, `is_error`, subtype `success` | other subtype, text began with a line break | as documented |
| 429, 500, connection cut | tried again, then exit 1 with the reason | as expected | same |
| no answer at all, with a limit | exit 1 with the reason | `result` empty | reason in `result` |
| a turn of more than 2 minutes | no limit | ended after 120 s | goes on; 15 min of silence end it |
| output on a full disk, reader gone | exit 1 | exit 0; went on for nobody | exit 1, stops |
| text before a tool call | not in `result` | glued to the answer | only the final text |
| two MCP servers that need 6.5 s | their tools are there | the run failed after 10 s | there after 7 s |
| MCP server that never starts | the run goes on without | failed with two of them | goes on |
| MCP server that exits in the run | started again at the next call | "not connected" to the end | started again |
| 40,000 characters from an MCP tool | whole | cut at 16 KiB | whole; cut at 50,000 |
| hooks that block, fail, hang | as documented | two differences, reported to card 362 | not changed here |
| a long conversation is compacted | the note is no part of the answer | it was | it is not |
| resuming a compacted conversation | the summary is kept | the whole history again, compacted again each time | not changed, see the PR |

`after-100.*` and `after-60.*` show the messages in a terminal of that width.
