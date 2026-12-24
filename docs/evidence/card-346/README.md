# Cards 346 and 345: typing is typing

The real binary in tmux (100x26 and 60x26) with a local stand-in model.
`before` is `card-340-daily-use` at 37cf14d, `after` this branch. `.ansi`
keeps the colours; paths of the temporary folder are shown as `/work`.

| Files | What was done | Before | After |
|---|---|---|---|
| `1-typing-in-the-hub` | `hello, what is in this folder?` typed in the hub | trust view open, the folder's trust revoked (`.trust.txt`) | a task for a new session |
| `2-typed-at-once` | `fdx`, Enter, and text at once | the text is gone | the text is in the prompt |
| `8-four-seconds-after-start` | `open the file` typed 4 s after start | `o`, `p`, `e` ignored, `n` opened New Session: "open" is lost | whole |
| `3-cut-answer` | the server closes in the middle of an answer | looks complete | marked as incomplete |
| `4-killed-session` | `kill -9` of a session that waits for the model | curl and two files with conversation text stay | nothing stays |
| `5-first-start-hub`, `6-first-start-answer` | first start without a provider | no word | says answers are simulated and how to connect one |
| `7-revoke-trust` | `r` in the trust view | revoked at once | asks, Ctrl+X confirms |

Tests: `tests/pty_hub_typing.py`, `tests/test_provider_retry.c`,
`tests/test_agent_loop.c`.

`9-notices-stay`: `/theme session=dark` in a session, Ctrl+G to the hub, Enter
back. The notice "Session theme override set" is still in the conversation;
before, everything the terminal itself had said was gone after the visit.
