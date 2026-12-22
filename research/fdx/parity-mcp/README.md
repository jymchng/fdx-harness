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

### Follow-up: result rendering

The MCP bridge now flattens every result part with a label instead of
printing only text:

- `text` parts stay plain prose;
- `resource_link` becomes `[resource link] <name> <uri> - <description>`;
- embedded `resource` text becomes `[resource <uri>]` plus the body, and a
  blob is reported as `[resource <uri> <mime>, N base64 bytes - not rendered]`;
- `image` / `audio` become `[image|audio <mime>, ~N bytes - not rendered]`;
- unknown types become `[unsupported content: <type>]`;
- `structuredContent` is appended as `[structured] <compact JSON>`.

The whole result is capped at 16 KiB with `[MCP result truncated at 16 KiB]`,
and the engine keeps the server's error text inline when `isError` is set.
`tests/test_mcp` covers every branch (the fixture returns a rich result for
`{"rich":true}`, a huge one for `{"huge":true}` and an error for
`{"error":true}`).

This also fixed a use-after-free: the bridge handed the result to `tr_ok`
(which takes ownership) and then freed it, which produced blank output and a
stuck agent after an approved MCP call.

Capture: `fdx-mcp-rich-result-100x32.ansi`; visual golden
`45-mcp-rich-result`.
