# Card 371: an MCP server over HTTP, named by a project

The real program in tmux, 34 rows, 100 and 60 columns, in a trusted folder
whose `.fdx/settings.json` has a server at `http://127.0.0.1:3000/mcp` with the
header `X-Key: ${DOCS_KEY}`. The server is `tests/fixtures/mcp_http_server.py`;
its port is replaced by 3000. `.txt` is the plain screen, `.ansi` has the
colours.

| Screen | What it shows |
| --- | --- |
| 1-asks | the question at the start names the host, that it is on this machine, and the header; nothing was sent |
| 2-later | after Esc: `/mcp` says that the approval is pending, and still nothing was sent |
| 3-approved | the next start, answered with yes, then `/mcp`: connected, with its tool |
| 4-tool | the tool of the server asks like any other |

The value of the variable is on no screen, and in no file that fdx wrote.
