# MCP surface parity study

Tools: Claude Code 2.1.336, fdx 4.0.54. Gateway env from
`/data/workspace/.fdx-gw.env` (never recorded); the local request-normalizing
proxy was used only for this gateway. Unique tmux sockets (`fdx-parity-aw` for
Claude, `fdx-parity-aw2` for fdx), 100x32.

## Claude Code (captures `claude-mcp-*.ansi`)

- `/mcp` opens a management menu: MCP config diagnostics (a warning for the
  reserved `computer-use` server), a link to the docs, and server rows such as
  `✔ instabox   24 tools`. `Enter` views a server, `Esc` closes.
- Server detail: `Status: ✔ connected`, `Command: /usr/local/bin/instabox-mcp
  mcp`, `Config location: /data/home/.claude.json`,
  `Capabilities: 24 tools · 11 resources`, and actions
  `View tools`, `Reconnect`, `Disable in this project`, `Back`.
- `View tools` lists every tool name; tool descriptions and schemas are
  available per row.
- In manual permission mode a tool call raises an approval card:
  `Tool use / instabox — List Topics Tool: (MCP)`, its description, and
  `1. Yes`, `2. Yes, and don't ask again ...`, `3. No`, with
  `Esc to cancel · Tab to amend`.
- A failing MCP call is shown inline: `Called instabox · 1 failed` followed by
  the server's error text (`INSTABOX_API_KEY is not set`).
- Resources are part of the server's capabilities; prompts/resources are
  browsed through the same MCP surface.

## fdx (captures `fdx-mcp-*.ansi`)

- stdio discovery already exists (`src/agent/mcp.c`): servers from the
  settings chain, initialize handshake, paginated tools/list and
  resources/list.
- MCP tools are exposed over session IPC (`tool.list` carries `mcp_tools`)
  and resources appear as `@` topics. MCP tools are **not executable**.
- Before this change there was no `/mcp` command and no UI to see server
  status, tool rows or resources together.

## Chosen gap

A read-only `/mcp` report in the TUI, since it surfaces everything the study
showed (server state, command, tool rows with descriptions, resources,
disconnects) without inventing an execution path:

- New `mcp.status` session IPC method returning
  `{name, scope, command, disabled, alive, initialized, tools, resources}` per
  server (`mcp_status_json`, covered in `tests/test_mcp`).
- `/mcp` in the conversation combines that with `tool.list`'s `mcp_tools`
  and `mcp.resources` and prints a compact report:
  `MCP servers: 1 · 3 tools · 2 resources`, one block per server
  (`study-mcp [local] connected · 3 tools · 2 resources`, command), then
  `tool mcp__… - description` and `topic uri - name` rows.
- No servers prints `MCP: no servers configured.`; a failed request prints an
  error instead of a blank screen.

Visual golden `41-mcp-status` runs a mock MCP server (3 tools, 2 resources)
against a real fdx session.

### Follow-up: server actions

Claude's server detail offers `View tools`, `Reconnect`, `Disable in this
project` and `Back`. fdx now supports the first three in a text form:

- `View tools`: `/mcp` lists every discovered tool (and resource topic).
- `Reconnect`: `/mcp reconnect <server>` stops, clears and restarts that
  server, then re-lists its tools/resources (`mcp.reconnect` controller IPC).
- `Disable`/`Enable`: `/mcp disable|enable <server>` stops/starts it for the
  running session (`mcp.disable`/`mcp.enable`). Disable/enable are persisted to
  `<project>/.fdx/settings.local.json` as `disabledMcpServers` by
  `mcp_persist_disabled`: it merges into the existing JSON (refusing invalid
  JSON rather than clobbering it), writes a 0600 temp file, fsyncs and renames
  atomically, and leaves every unrelated key intact. `FDX_MCP_PERSIST=0` opts
  out (session-only). `disabledMcpServers`/`enabledMcpServers` are honoured on
  load, so the state survives a session restart.

Captures: `fdx-mcp-disabled-100x32.ansi`, `fdx-mcp-enabled-100x32.ansi`,
`fdx-mcp-reconnected-100x32.ansi`,
`fdx-mcp-disabled-persisted-100x32.ansi`,
`fdx-mcp-persisted-after-restart-100x32.ansi`; visual golden
`42-mcp-disabled`.

Not implemented: MCP tool execution (needs structured JSON arguments and a
permission/approval bridge in the engine) and OAuth. Those are the remaining
Claude parity gaps.
