# Card 384: tool search

The real program in tmux, 44 rows, 100 and 60 columns, with a stand-in model and
an MCP server of 30 tools. `.txt` is the plain screen, `.ansi` has the colours.
The temporary path is replaced.

| Screen | What it shows |
| --- | --- |
| loaded | the model loads two tools by name, then calls one |
| context | `/context all`: what is loaded, and what is known only by name |

One server with 300 tools, first request of `fdx -p` (`tests/test_tool_search.py`):

| Build | Tools the model knows | Request |
| --- | --- | --- |
| before (at most 64 tools of a server) | 64 | 38387 bytes |
| now | 300, by name | 23307 bytes |
| now, `ENABLE_TOOL_SEARCH=false` (128 is the most for this kind of provider) | 128 | 55552 bytes |
