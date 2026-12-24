# Card 371: an MCP server over HTTP, named by a project

The real program in tmux, 34 rows, 100 and 60 columns, in a trusted folder
whose `.fdx/settings.json` has a server at `http://127.0.0.1:3000/mcp` with the
header `X-Key: ${DOCS_KEY}`. The server is `tests/fixtures/mcp_http_server.py`;
its port is replaced by 3000. `.txt` is the plain screen, `.ansi` has the
colours.

| Screen | What it shows |
| --- | --- |
| 1-waits | the session names the server; nothing was sent to it |
| 2-mcp | `/mcp`: where it is, and how to approve or refuse it |
| 3-approved | `/mcp approve docs`, then `/mcp`: connected, with its tool |
| 4-asks | the tool of the server asks like any other |

The value of the variable is on no screen, and in no file that fdx wrote.

A second run: servers managed from the shell, and a stdio server
(`tests/fixtures/mcp_test_server.py`, named `box`) with resources and prompts.
The model is a stand-in that repeats the end of what it was sent.

| Screen | What it shows |
| --- | --- |
| 5-shell | `fdx mcp add`, `list`, `remove`: the keys typed there are not repeated |
| 6-resources | `@` offers the resources of the server |
| 7-attached | the text of the resource went along with the message |
| 8-prompts | `/` offers the prompts of the server |
| 9-prompt | `/mcp__box__prompt_0 the harbour`: the prompt is the message |
