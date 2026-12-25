# Questions and long calls of MCP servers

The real binary in tmux at 100 and 60 columns, with a stand-in model and the test
server, `CLAUDE_CODE_MCP_AUTO_BACKGROUND_MS=2000`.

| Capture | What it shows |
| --- | --- |
| 01-form | the fields that the server asks for |
| 02-form-needs-a-title | Submit without a field that is needed |
| 03-form-sent | the values that the server got |
| 04-link | a link, which opens only after a yes |
| 05-long-call-in-tasks | the call in the background (`/tasks`, then `b`) |
| 06-long-call-ended | its result, told in a turn of its own |
