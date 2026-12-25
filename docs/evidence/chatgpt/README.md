# ChatGPT with a subscription

From an empty home, with the stand-in of `tests/test_chatgpt_wire.py` instead of
the service; at 100 and 60 columns, as `.txt` and `.ansi`. No real account and no
real token.

| Capture | What it shows |
|---|---|
| `browser-1-login` | `fdx auth login codex` with a browser |
| `device-1-login` | `fdx auth login codex --device-auth`, the code for another device |
| `first-start-1-question` | `fdx` when nobody has signed in; answer 2 is ChatGPT |
| `*-2-start` | the conversation after it |
| `*-3-tools` | an answer with two tool calls |
| `device-4-model` | `/model` with the models of the plan |
| `device-5-limit` | the plan's limit, with the time it ends |
| `device-6-status` | `/status` |
