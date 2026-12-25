# MCP servers

`mcpServers` in any of the [settings files](settings.md), with the entries of Claude Code:

```json
{ "mcpServers": {
    "files": { "command": "npx", "args": ["-y", "some-server"], "env": { "ROOT": "${HOME}/notes" } },
    "docs":  { "type": "http", "url": "https://mcp.example.com/mcp",
               "headers": { "Authorization": "Bearer ${DOCS_KEY}" } } } }
```

- `type` is `stdio` (a command, the default), `http` (streamable HTTP, also
  written `streamable-http`) or `sse`. An `http` server that knows only the older
  transport is found all the same. A fixed key goes into a header; for a server
  with a sign-in see below.
- `${VAR}` and `${VAR:-default}` are filled in from the environment. The keys of
  model providers and clouds, `NPM_TOKEN` and the proxy variables are never sent
  to a remote server, as in Claude Code: copy one into a variable of your own if a
  server is to have it. `GITHUB_TOKEN` goes to your own servers and to those you
  approved. A variable that is held back is named by `/mcp`, `fdx mcp list` and,
  with `-p`, on stderr. `/mcp`, `fdx mcp list` and the log show a variable by its
  name and a header without its value.
- `/mcp` lists the servers of the session with their state. Enter opens the page of
  one: its command or address, what is wrong with it, its tools, and sign-in,
  reconnect, disable or enable. `/mcp <action> <server>` does the same without it.
- Servers that only you use in one project belong in your own
  `~/.config/fdx/settings.json`, under `"projects": { "/path/of/the/project": {
  "mcpServers": ... } }`.
- `fdx mcp add` writes these entries: `fdx mcp add files -e ROOT=/srv -- npx -y
  some-server`, `fdx mcp add -t http docs https://mcp.example.com/mcp -H
  'Authorization: Bearer ${DOCS_KEY}'`, or `fdx mcp add-json <name> '<json>'` (`-`
  reads it from stdin, so that it is not in the history of the shell). `--scope`
  is `local` (you, in this project; the default), `user` (you, everywhere) or
  `project` (`.mcp.json`, for the team: put `${VAR}` there, not a key). `fdx mcp
  remove <name>` takes a server out of these places (not out of
  `.fdx/settings.json`); `fdx mcp list` and `get` show them. A session that is
  running keeps the servers it started with.
- `@server:uri` in a message sends the text of that resource along (the `@` menu
  lists them), and the model can list and read resources itself with
  `ListMcpResourcesTool` and `ReadMcpResourceTool`, without asking; a `deny` rule
  forbids it. A server's prompts are commands: `/server:prompt` in the `/` menu,
  or `/mcp__server__prompt`, with the arguments behind it. With `fdx -p` both stay
  plain text.
- When a server says that its tools, prompts or resources have changed, fdx
  fetches the new list before the next request.
- **Tool search.** The model gets only the names of the MCP tools and what the
  servers say about their use; it loads a tool with `ToolSearch` when a task needs
  it. fdx does this itself, with every provider, and a loaded tool stays loaded
  through a compaction and `--continue`. `"alwaysLoad": true` in the entry of a
  server has its tools there from the start, `false` never; a server can ask for
  it for one tool (`_meta["anthropic/alwaysLoad"]`). `ENABLE_TOOL_SEARCH`: `false`
  declares every tool from the start, `auto` and `auto:N` only while they take
  less than 10 or N percent of the context window. A `deny` rule for `ToolSearch`
  switches it off as well. Descriptions are cut at 4096 characters, those of
  loaded tools at 16384 (`CLAUDE_CODE_MAX_MCP_DESCRIPTION_LENGTH`).
  OpenAI-compatible providers take 128 tools: the one loaded first makes room, and
  a tool that has no room at all is named in the conversation.
- A remote server connects in the background: one that is away does not hold up
  the start. It gets three more tries, and later calls connect anew. `MCP_TIMEOUT`
  (30 s) limits the connection, `MCP_TOOL_TIMEOUT` a call, and a call without a
  sign of life for five minutes ends (`CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT`, in ms,
  0 for never).
- **Protocol.** fdx asks each server first whether it speaks revision 2026-07-28
  of the protocol, which has no handshake and no session, and uses the handshake
  of before with the others (not with `"type": "sse"`). A local server that says
  nothing to that is waited for up to 3 s, one that ends at it is started again,
  and neither is asked again for 7 days (`~/.config/fdx/mcp-older.json`).
  `MCP_PROTOCOL_NEGOTIATION=legacy` asks no server, `auto` asks also those;
  `MCP_SDK_GENERATION=v1` is as `legacy`.
- Redirects are followed only at the same scheme, host and port.
- **What you see.** A call shows the server and the tool, several in a row are one
  line (Ctrl+O shows all), and the model sees pictures that a server returns.
- **Questions of a server.** A server can ask you something during a call: fdx shows
  its name and a form with its fields (`*`: has to be
  filled in), or a link (`http://` or `https://`) that opens
  after your yes. `Decline` says no, Esc cancels. With `-p` nobody can answer, so it
  is cancelled; the hooks `Elicitation` and `ElicitationResult` can answer.
- **Long calls.** A call of the main conversation that takes more than two minutes
  goes on in the background: `/tasks`, then `b`, shows it, and the model gets the
  result when it is there. `CLAUDE_CODE_MCP_AUTO_BACKGROUND_MS` sets the time, `0`
  turns it off. A local server may be silent for 30 minutes. `"timeout"` in the entry
  of a server (ms, at least 1000) is the most that one of its calls may take.

**Signing in.** A remote server that answers 401 or 403 is shown as `needs
authentication`. `fdx mcp login <name>`, or `/mcp login <name>` in a session,
opens your browser and waits for the answer on `127.0.0.1`. Over SSH, without a
display or with `--no-browser` it shows the address: open it anywhere, then paste
the address that the browser ends at. `fdx mcp logout <name>` (or `/mcp logout`)
forgets the sign-in and tells the authorization server.

- The tokens are in the file of `fdx auth` (`0600`), for the name and address of
  that server only, and are renewed when they end. An answer with a wrong `state`
  or issuer is refused, and credentials go only over `https://` or to this
  machine.
- A server that does not let fdx register itself needs a client of yours: `fdx mcp
  add -t http --client-id ID --client-secret --callback-port 8080 <name> <url>`,
  with `http://localhost:8080/callback` as its redirect address. The secret is
  asked for, or read from `MCP_CLIENT_SECRET`, and is not in the settings. In the
  JSON of an entry: `"oauth": { "clientId", "callbackPort", "scopes",
  "authServerMetadataUrl" }`. `MCP_OAUTH_CALLBACK_PORT` sets the port for all
  servers.
- An `Authorization` header in the entry is used instead of a sign-in; when the
  server refuses it, the server has failed.
- `"headersHelper": "command"` in an entry runs a command at each connection, 10 s
  at most, that prints a JSON object of headers. For a server in the project's
  files, or of yours for this project, it runs only when you have trusted this
  very folder; one from a repository gets no variable that looks like a key. When
  the server refuses a call the helper runs once more.
- `fdx -p` cannot sign in: it names the server on stderr and goes on without its tools.

**The project's `.mcp.json`** holds servers that a repository shares, in the form
`{"mcpServers": {"name": {"command": "...", "args": [], "env": {}}}}`, or with
`type`, `url` and `headers`. An entry of the same name in
`.fdx/settings.local.json` or `.fdx/settings.json` replaces it, and it replaces
one of your own settings. A variable that is not set and has no default stays as
it is written, with a warning in the log.

- In the terminal fdx asks about each new server of the file before it starts, and
  shows the whole command. It asks the same about a remote server in the project's
  `.fdx/settings.json`, before anything is sent: the question names the host, the
  headers, and says when the host is on this machine or in the private network.
  You can say yes to the others of the file as well, as they are now; one at such
  a private address is still asked about. The answer is kept in
  `~/.config/fdx/mcp-approvals.json` for this folder, this text of the entry and
  the host it leads to: when one of them changes, fdx asks again. `Esc` leaves the
  question for the next start. Until then one of your own servers with the same
  name stays in use, and the server is `pending approval` in `/mcp` and `fdx mcp
  list`, and `/mcp enable` does not start it.
- `fdx mcp reset-project-choices` forgets the answers for the current folder.
- `"enableAllProjectMcpServers": true` or `"enabledMcpjsonServers": ["name"]` in
  your own settings (`~/.claude/settings.json`, `~/.config/fdx/settings.json` or
  `$FDX_SETTINGS`) approve without a question. In a project's files they have no
  effect.
- **`fdx -p` cannot ask, so it starts the servers of the project, also remote
  ones, without your approval,** as Claude Code does, and names on stderr each one
  that has none. In a folder you do not know, do not use it, or add `--bare`. What
  you refused stays closed, also after the entry changed, and so does what
  `disabledMcpjsonServers` or `deniedMcpServers` names; `allowedMcpServers` holds.
  In a folder that you never trusted it fills in no variable for a remote server
  whose name looks like a secret. In one that you said no to it starts none.
