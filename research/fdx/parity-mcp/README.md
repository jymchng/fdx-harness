# MCP approval UX parity study

Tools: Claude Code 2.1.336, fdx 4.0.54. Gateway env from
`/data/workspace/.fdx-gw.env` (never recorded); the local request-normalizing
proxy was used only for this gateway. Unique tmux sockets, 100x32.

## Claude Code (captures `claude-mcp-*.ansi`)

- `/mcp` lists servers (`✔ instabox 24 tools`); the server detail shows
  Status/Command/Config location/Capabilities and View tools / Reconnect /
  Disable / Back.
- In manual mode an MCP tool call raises a card:
  `Tool use`, `instabox — List Topics Tool: (MCP)`, the tool description, and
  `1. Yes`, `2. Yes, and don't ask again ...`, `3. No`, with
  `Esc to cancel · Tab to amend`.
- A failed MCP call is summarized inline: `Called instabox · 1 failed`
  followed by the server's error text.

## fdx (captures `fdx-mcp-*.ansi`)

Before this change MCP tools were discovered and listed but could not run, so
no MCP approval card ever appeared. Now `mcp__server__tool` calls go through
the engine's normal permission gate and execute with `tools/call`:

- approval card: `MCP tool · study-mcp · tool_0`, the JSON target, a bounded
  argument preview (512 bytes, UTF-8 safe with an ellipsis and byte count),
  an MCP-specific reason, and the standard options
  `1 Yes · 2 Yes, session · 3 Yes, project · 4 auto · 5 No with feedback`;
- deny with feedback is carried back to the agent (`User feedback: ...`);
- the result/failure comes back through the normal tool activity row.

Captures: `fdx-mcp-approval-card-100x32.ansi`,
`fdx-mcp-approval-result-100x32.ansi`, plus the Claude references
`claude-mcp-approval-manual-100x32.ansi`, `claude-mcp-approval-100x32.ansi`,
`claude-mcp-menu-100x32.ansi`, `claude-mcp-instabox-detail-100x32.ansi`.

Visual goldens `43-mcp-approval` (card) and `44-mcp-denied` (deny with
feedback). `tests/test_mcp` covers `mcp_call_tool` and the bounded preview;
`tests/test_ux` covers the project/session options for `mcp__` tools.
