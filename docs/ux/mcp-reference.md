# MCP in Claude Code: reference and fdx replication design

> History: a research note from before fdx had MCP. How fdx does it today is in
> [mcp.md](../mcp.md).

Evidence tags: **OBSERVED** (seen on this machine), **DOCS** (official
documentation), **INFERRED** (reasoned from evidence, not directly stated),
**UNKNOWN** (not established).

Primary sources:

- DOCS: <https://code.claude.com/docs/en/mcp> and
  <https://code.claude.com/docs/en/permissions.md>
- OBSERVED: `claude mcp list|get|--help|add --help|add-json --help|remove --help|serve --help`
  on this sandbox (Claude Code installed at
  `/opt/npm/lib/node_modules/@anthropic-ai/claude-code/bin/claude.exe`)
- OBSERVED: `/data/home/.claude.json` (HOME is `/data/home`)
- OBSERVED: `strings`/`grep -a` over the installed `claude.exe`
- OBSERVED: a direct JSON-RPC probe of the `instabox` stdio server

## 1. What MCP is here

MCP (Model Context Protocol) is an open standard that lets an AI client
talk to external tool providers. Claude Code is the **client/host**; each
configured **MCP server** exposes tools (and optionally prompts, resources,
skills and events). [DOCS]

### 1.1 Transports

| Transport | Config `type` | Shape | Notes |
|---|---|---|---|
| stdio | `stdio` (default when `type` is absent) | `command`, `args`, `env` | Local child process; Claude Code sets `CLAUDE_PROJECT_DIR` in its env. [DOCS] |
| Streamable HTTP | `http` (alias `streamable-http`) | `url`, `headers`, `headersHelper`, `timeout` | Recommended remote transport. [DOCS] |
| SSE | `sse` | `url`, `headers` | Deprecated; `--transport http` auto-falls back to SSE on v2.1.265+. [DOCS] |
| WebSocket | `ws` | `url`, `headers` | Only via `.mcp.json` / `add-json`; no `--transport ws`. [DOCS] |
| In-process | `sdk` | n/a | Only an SDK host app can register it; skipped from config files. [DOCS] |

A `url` entry without `type` is a configuration error: Claude Code reads a
typeless entry as stdio. [DOCS]

### 1.2 Configuration scopes

| Scope | Loads in | Shared | Stored in |
|---|---|---|---|
| `local` (default) | current project only | no | `~/.claude.json` under `projects["<path>"].mcpServers` |
| `project` | current project only | yes, via git | `.mcp.json` at project root |
| `user` | all projects | no | `~/.claude.json` top-level `mcpServers` |

Precedence when the same name appears more than once: **local > project >
user**; the whole winning entry is used, fields are not merged. [DOCS]
Duplicate matching is by name for these scopes, by endpoint for plugins and
connectors. [DOCS]

### 1.3 File shapes

Project `.mcp.json` [DOCS]:

```json
{
  "mcpServers": {
    "shared-server": { "type": "http", "url": "https://example.com/mcp" }
  }
}
```

`~/.claude.json` on this machine [OBSERVED]:

```json
"mcpServers": {
  "computer-use": { "type": "stdio", "command": "/usr/local/bin/instabox-computer-use", "args": ["mcp"] },
  "instabox":     { "type": "stdio", "command": "/usr/local/bin/instabox-mcp",            "args": ["mcp"] }
}
```

`~/.claude.json` also holds a per-project record. For `/data/home/fdx`
[OBSERVED]:

```json
{ "mcpServers": {}, "enabledMcpjsonServers": [], "disabledMcpjsonServers": [],
  "mcpContextUris": [], "hasTrustDialogAccepted": true }
```

`${VAR}` and `${VAR:-default}` are expanded in `.mcp.json` values; a missing
variable warns and is left unexpanded. [DOCS]

Some variables never reach a remote server, whoever set it up [DOCS,
<https://code.claude.com/docs/en/mcp>, "Credential variables that read as
empty"]: "In a remote server's `url` and `headers`, Claude Code reads credential
variables from your environment as empty rather than expanding them." The
covered names are "Claude Code's own credentials, such as `ANTHROPIC_API_KEY`
and `ANTHROPIC_AUTH_TOKEN`", "Your cloud provider's credentials, such as
`AWS_BEARER_TOKEN_BEDROCK`" and "Other credentials your environment carries,
such as `HTTPS_PROXY` and `NPM_TOKEN`"; "A covered name reads as empty whether
or not you have set the variable, and a `:-default` fallback on it is ignored."
The cure it gives: "copy it into a variable with a name of your own and
reference that name instead."

The full list is not published. fdx covers the names above, the keys of its own
providers and `AZURE_CLIENT_SECRET`, `NODE_AUTH_TOKEN`, `GOOGLE_APPLICATION_CREDENTIALS`
and the proxies as members of these groups. `GITHUB_TOKEN` and `GH_TOKEN` are not named on that page, so fdx
sends them where the person put them or approved it, and withholds them only
from a server of the project that nobody approved (`fdx -p`). Claude Code says
nothing on the screen about a covered variable; fdx names it in `/mcp`, in
`fdx mcp list` and with `-p` on stderr.

### 1.4 Enabled, disabled and approved servers

- `enabledMcpjsonServers` / `disabledMcpjsonServers`: approve or reject
  servers from project `.mcp.json`. `enableAllProjectMcpServers` approves all.
  `claude mcp reset-project-choices` clears the choices. [DOCS]
- `enabledMcpServers` / `disabledMcpServers`: turn an already-configured
  server on or off without removing it. [DOCS]
- Project servers require interactive approval (trust dialog) before use;
  in `-p`/SDK sessions they load without asking. [DOCS]
- Reserved server names are skipped with a warning: `workspace`,
  `claude-in-chrome`, `computer-use`, `Claude Preview`, `Claude Browser`.
  [DOCS; OBSERVED warning for `computer-use`]

## 2. Tool naming, permissions, discovery, auth

### 2.1 Naming and exposure

- A tool is exposed to the model as `mcp__<server>__<tool>`.
  [DOCS; OBSERVED in binary: `` `mcp__<server>__<tool>` ``, `` `mcp__<id>__<toolName>` ``]
- Plugin-bundled servers add the plugin: `mcp__plugin_<plugin>_<server>__<tool>`.
  [DOCS]
- Characters outside `A-Z a-z 0-9 _ -` in a server name are replaced with
  `_` (stated for prompt commands; INFERRED for tool ids, matching the
  observed template).
- Full names longer than 128 characters are omitted from the tool list sent
  to the model, so the rest of the server keeps working. [DOCS]
- Server prompts become `/mcp__<server>__<prompt>` commands. [DOCS]
- Tool search can defer MCP tool definitions; `alwaysLoad` per server and
  `_meta["anthropic/alwaysLoad"]` per tool control this. [DOCS]

### 2.2 Permissions and approval flow

- Permission rules use the same `mcp__` names: `mcp__server` (whole server),
  `mcp__server__tool` (one tool), and globs. `deny`/`ask` accept `mcp__*`;
  `allow` globs are accepted only after a literal `mcp__<server>__` prefix.
  Evaluation order is deny, then ask, then allow. [DOCS]
- A bare-name deny removes the tool from the model's context; a scoped deny
  blocks matching calls. [DOCS]
- Project-scoped servers need approval before they connect (`⏸ Pending
  approval`); `/mcp` shows status and per-server tool counts. [DOCS]
- Tool annotations: `readOnlyHint` (no changes; calls may run in parallel) and
  `idempotentHint` (safe to repeat). `_meta["anthropic/requiresUserInteraction"]`
  forces a prompt on every call. [DOCS]
- `--permission-prompt-tool` cannot approve a tool that requires user
  interaction; the SDK `canUseTool` callback can. [DOCS]
- Stdio servers are stopped with SIGINT, then SIGTERM after 100 ms, then
  SIGKILL after a further 400 ms (macOS/Linux). [DOCS]
- Default request timeout is 60 s (`MCP_TIMEOUT`); tool-call idle limits are
  30 min on stdio and 5 min on HTTP/SSE/WS; per-server `timeout` and
  `MCP_TOOL_TIMEOUT` override. [DOCS]

### 2.3 Discovery and management CLI [OBSERVED help text]

```
claude mcp add [options] <name> <commandOrUrl> [args...]
claude mcp add-json [options] <name> <json|->
claude mcp add-from-claude-desktop [options]
claude mcp get <name>
claude mcp list
claude mcp login [options] <name>      # HTTP, SSE, claude.ai connector
claude mcp logout <name>
claude mcp remove [options] <name>
claude mcp reset-project-choices
claude mcp serve [options]             # Claude Code itself as an MCP server
```

`add` options: `--transport stdio|sse|http`, `--scope local|user|project`,
`-e/--env KEY=value`, `-H/--header`, `--client-id`, `--client-secret`,
`--callback-port`, `--web`. [OBSERVED]

Status strings include `✔ Connected`, `! Needs authentication`,
`✘ Failed to connect`, `⏸ Pending approval`, `Rejected`, `⊘ Disabled for
this project`, `✘ Blocked by enterprise managed policy`. [DOCS]

### 2.4 Auth for remote servers

OAuth is the normal path for HTTP/SSE servers (`/mcp` or `claude mcp login`,
`logout` clears stored credentials). Static credentials go in `headers`;
`headersHelper` runs a command at connect time to produce headers. [DOCS]
`401/403` during connection is reported as a failed connection when an
Authorization header was configured. [DOCS]

## 3. Observed evidence on this machine

### 3.1 CLI

`claude mcp list` [OBSERVED]:

```
instabox: /usr/local/bin/instabox-mcp mcp - ✔ Connected
[Warning] [computer-use] mcpServers.computer-use: "computer-use" is a reserved MCP server name and was not loaded
```

`claude mcp get instabox` [OBSERVED]:

```
instabox:
  Scope: User config (available in all your projects)
  Status: ✔ Connected
  Type: stdio
  Command: /usr/local/bin/instabox-mcp
  Args: mcp
```

### 3.2 Direct stdio probe [OBSERVED]

Sending newline-delimited JSON-RPC (`initialize`, `notifications/initialized`,
`tools/list`) to `/usr/local/bin/instabox-mcp mcp` works and returns:

- `initialize` result: `protocolVersion: "2025-06-18"`,
  `capabilities: {"tools":{},"resources":{}}`,
  `serverInfo: {"name":"instabox","version":"0.2.0"}`, plus `instructions`.
- `tools/list`: 24 tools - `help, list_topics, how_to, get_machine_guide,
  read_machine_md, read_agents_md, whoami, list_machines, get_machine,
  list_templates, list_snapshots, get_snapshot, list_ports, get_operation,
  get_ssh_connection_info, create_machine, start_machine, stop_machine,
  suspend_machine, resume_machine, wake_machine, update_machine, exec,
  create_snapshot`.
- Each tool carries `name`, `description`, `inputSchema` (JSON Schema object).

This confirms the stdio framing is **one JSON object per line**, not
`Content-Length` framing.

### 3.3 Binary strings [OBSERVED]

- Naming templates: `mcp__<server>__<tool>`, `mcp__<id>__<toolName>`,
  `mcp__<connector>__<tool>`, `mcp__plugin_...`.
- Config keys: `mcpServers`, `.mcp.json`, `enabledMcpjsonServers`,
  `disabledMcpjsonServers`, `enableAllProjectMcpServers`, `alwaysLoad`,
  `headersHelper`, `streamable-http`, `mcp-config`.
- JSON-RPC surface: `initialize`, `tools/list`, `tools/call`,
  `resources/list`, `prompts/list`, `notifications/initialized`,
  `sampling/createMessage`, `elicitation/create`.
- Env vars: `MCP_TIMEOUT`, `MCP_TOOL_TIMEOUT`, `MCP_TOOL_IDLE_TIMEOUT`,
  `MCP_PROTOCOL_NEGOTIATION`, `MCP_DISCOVERY_CACHE`, `MCP_CLIENT_SECRET`.
- A startup constant `MCP_TIMEOUT_MS ?? 1e4` appears in the binary;
  INFERRED to be a 10 s startup wait, but its exact use is not established.

### 3.4 UNKNOWN

- Exact defaults and internal state machine of Claude Code's MCP client
  (retry counts beyond the docs, connection pooling, deferred-load details).
- Exact OAuth implementation and token storage format.
- How tool annotations map to specific permission modes beyond the docs.
- Whether `instabox`'s 24 tools are all exposed in an interactive session
  (the server is connected; the model-side list was not inspected).

## 4. fdx: gap analysis and implementation plan

### 4.1 Current fdx world [OBSERVED]

- stdio MCP client in `src/agent/mcp.c`: `mcpServers` from the settings
  chain, spawn/handshake, paginated `tools/list` and `resources/list`.
  Session IPC exposes `tool.list` (with `mcp_tools`), `mcp.resources` and
  `mcp.status`; resources appear as `@` topics and `/mcp` reports
  server/tool/resource state. `/mcp reconnect|disable|enable <server>` acts on
  the running session (`mcp.reconnect`/`mcp.disable`/`mcp.enable` controller
  methods). Disable/enable persist to `<project>/.fdx/settings.local.json`
  (`disabledMcpServers`) through an atomic merge that keeps every other key;
  `FDX_MCP_PERSIST=0` keeps it session-only. `disabledMcpServers` /
  `enabledMcpServers` are also honoured when loading settings; a project's
  files cannot enable what the user's settings (or `$FDX_SETTINGS`) disable.
  `allowedMcpServers` and `deniedMcpServers` (`serverName`, `serverCommand`)
  of all files count together; a blocked server cannot be enabled or
  reconnected in `/mcp`. `/mcp reconnect all` connects every server again that
  failed or needs a sign-in; a server that is really named `all` comes first.
- A remote server that goes away is tried again in the background: five times,
  after 1, 2, 4, 8 and 16 seconds. Then its tools go and it has failed. One that
  gave no answer or a 5xx is tried now and then for a day after that, with
  `fdx -p` for half an hour; disabling it ends the tries.
- `roots/list` is answered with the project and the folders added with
  `--add-dir`, `/add-dir` or `additionalDirectories`, as `file://` addresses. A
  server that `fdx -p` starts without anybody's yes gets an empty list. fdx does
  not announce later changes (`listChanged` is not declared).
- A server over HTTP may end the stream of an answer early and have it fetched
  with a `GET` and `Last-Event-ID` (revision 2025-11-25); the call itself is
  never sent twice.
- MCP tools are declared to the model as `mcp__<server>__<tool>`, after fdx's
  own tools, in both API dialects. The list is read again at the start of each
  prompt, so a server that was reconnected, disabled or enabled counts from the
  next one; an unchanged list keeps the prompt cache. Not declared: tools that a
  deny rule refuses whatever their arguments, and, for OpenAI-compatible
  endpoints, names over 64 characters and tools beyond the 128th.
- Agents and subagents may call tools at the same time: calls to one server run
  one after another, calls to different servers in parallel. Interrupting the
  agent ends its call (`notifications/cancelled`). `/mcp reconnect|disable` and
  `/mcp prompt` report a server as busy while a tool call is running.
- Servers get `FDX_SESSION_ID` and `FDX_RUNTIME_DIR` in their environment and
  can find the session they serve with them.
  chain, spawn/handshake, paginated `tools/list` and `resources/list`, and
  `tools/call` through `mcp_call_tool`. The session wires an MCP bridge into
  the engine (`engine_set_mcp`), so MCP tool calls go through the normal
  capability/permission gate: the approval card names the server and tool,
  previews the arguments (bounded to 512 bytes, UTF-8 safe), offers allow
  once/session/project/auto or deny with feedback, and a failed call is
  summarized inline. Tool results are flattened with type labels (text,
  resource link, embedded resource, pictures for the model, audio not rendered, unknown types,
  structured content) and capped at 50,000 characters with a truncation notice.
  Tool/resource/prompt discovery is exposed over session IPC (`tool.list`,
  `mcp.resources`, `mcp.prompts`, `mcp.status`) and the `/mcp` report lists
  prompt rows too. `mcp.prompt.get` runs a prompt
  (`/mcp prompt <server> <name> [key=value ...]`), validates its required
  arguments and inserts the returned messages into the input.
- `src/session/session_ipc.c:701-715` returns `tool.list` from a hard-coded
  string array (`fs.*`, `git.*`, `terminal.*`, `ci.*`, `test.*`...).
- `tool.execute` (`session_ipc.c:722-738`) takes `tool`, `agent` and three
  positional strings `p`, `q`, `r`, and calls `engine_tool_execute`.
- `src/engine/core.c:588-615` (`tool_requires`) maps names to capability +
  `PermClass`; `engine_tool_execute` (`617-692`) checks capability,
  destructive-command detection and `perm_allows`, then dispatches.
- `src/agent/engine.c:170-216` classifies tools for UX; `376` `eng_tool`
  gates agent calls; `517-603` dispatches them. `src/agent/provider_http.c:
  233-281` translates model tool calls into `ops->tool(name, p, q, r)`.
- `src/agent/tools.h` defines `ToolResult {ok,out,err,code}` and the
  filesystem/git/exec primitives; `src/ipc/json.h` already has a full JSON
  parser/serializer (`j_parse`, `j_dump`, `JVal`).
- `src/config.h` has a flat `Config`; `config_load_settings`
  (`src/config.c:260`) already loads user, project and local JSON settings in
  Claude-like precedence and applies `env`. No `mcpServers` key is read.
- The approval center (`engine/approvals.c`, `ApprovalRec`, `ac_respond`) and
  `engine_approval_raise` already exist for human-in-the-loop decisions.

### 4.2 Gaps

| Area | Claude Code | fdx today |
|---|---|---|
| Config | `mcpServers` in 3 scopes + approval lists | none |
| Client | stdio/HTTP/SSE/WS, JSON-RPC, auth | none |
| Tools | dynamic `mcp__server__tool` entries | static list |
| Execution | structured JSON arguments | positional `p/q/r` |
| Permissions | `mcp__` rules, annotations, per-call approval | `PC_READ/WRITE/EXEC` only |
| Model exposure | real tool schemas + tool search | no `"tools"` array is sent to the provider (`grep` in `src`) |
| Lifecycle | spawn, restart, timeouts, shutdown signals | none |
| CLI | `claude mcp ...` | none |

### 4.3 Target design

#### Config schema

Read MCP config from the existing settings chain, so scope precedence comes
for free: user `~/.config/fdx/settings.json`, project
`<root>/.fdx/settings.json`, local `<root>/.fdx/settings.local.json`,
`$FDX_SETTINGS`. Optionally add a committed project file
`<root>/.fdx/mcp.json` later (fdx's `.mcp.json` analogue).

```json
{
  "mcpServers": {
    "instabox": {
      "type": "stdio",
      "command": "/usr/local/bin/instabox-mcp",
      "args": ["mcp"],
      "env": { "INSTABOX_API_KEY": "${INSTABOX_API_KEY}" },
      "timeout": 60000,
      "enabled": true
    },
    "remote": {
      "type": "http",
      "url": "https://mcp.example.com/mcp",
      "headers": { "Authorization": "Bearer ${TOKEN}" }
    }
  },
  "enabledMcpjsonServers": [],
  "disabledMcpjsonServers": [],
  "enableAllProjectMcpServers": false,
  "disabledMcpServers": []
}
```

`src/config.h` additions (fixed-size, no dynamic ownership in `Config`):

```c
#define FDX_MCP_MAX_SERVERS 16
#define FDX_MCP_MAX_ARGS    32
typedef struct McpServerCfg {
    char name[64];
    char scope[8];      /* user | project | local */
    char transport[8];  /* stdio | http | sse */
    char command[512];
    char *args[FDX_MCP_MAX_ARGS];  int nargs;
    char *env[FDX_MCP_MAX_ARGS];   int nenv;
    char url[512];
    char *headers[FDX_MCP_MAX_ARGS]; int nheaders;
    int  timeout_ms;
    int  enabled;
} McpServerCfg;
/* in Config: */
McpServerCfg mcp[FDX_MCP_MAX_SERVERS]; int nmcp;
int mcp_enable_all_project;
char *mcp_enabled[FDX_MCP_MAX_SERVERS];  int nmcp_enabled;
char *mcp_disabled[FDX_MCP_MAX_SERVERS]; int nmcp_disabled;
```

`settings_apply_obj` merges `mcpServers` by name with local > project > user,
then applies the enabled/disabled lists. `${VAR}` / `${VAR:-default}`
expansion matches Claude Code. A typeless entry with `url` is rejected with a
warning, as in Claude Code.

#### Module layout

```
src/mcp/mcp.h            public types + API
src/mcp/mcp_config.c     settings -> McpServerCfg[], enable/disable, ${VAR}
src/mcp/mcp_stdio.c      spawn, line framing, reader thread, request table
src/mcp/mcp_client.c     initialize handshake, tools/list pagination, tools/call
src/mcp/mcp_registry.c   name sanitizing, registry add/find/list
src/mcp/mcp_tool.c       ToolResult bridge, schema/annotation mapping
```

#### JSON-RPC client over stdio

- Spawn with `fork`/`execvp`, pipes for stdin/stdout; stderr goes to the fdx
  log (`~/.local/share/fdx/logs/mcp-<server>.log`) so protocol output is
  never polluted.
- One JSON object per line on both directions (`j_dump` + `\n`); the probe
  against `instabox` confirms this framing works. Reject lines over a cap
  (for example 8 MiB) and log them.
- fdx first asks with `server/discover` for revision 2026-07-28, which has no
  handshake (`src/agent/mcp_modern.h`); what follows is for the servers of before.
- Handshake: `initialize` with `protocolVersion` (start with
  `"2025-11-25"`; a server may answer with an older one), `capabilities` with
  `elicitation` and `roots`, `clientInfo {name:"fdx",version}`;
  wait for the result; send `notifications/initialized`; then `tools/list`
  (following `cursor` until absent).
- Request table: monotonically increasing integer ids, a mutex, one
  condvar per pending request (or a slot array), and a deadline. The reader
  thread matches responses by id, routes notifications
  (`notifications/tools/list_changed`, progress, logging), and marks the
  client dead on EOF.
- Timeouts: 60 s request default, per-server `timeout`, 30 min idle for a
  tool call. On timeout send `notifications/cancelled {requestId}` and return
  an error to the caller.
- Shutdown: close stdin, send SIGINT, wait 100 ms, SIGTERM, wait 500 ms,
  SIGKILL, then join the reader. This mirrors the Claude Code behaviour.
- Tool output is capped like `MAX_CMD_OUTPUT` (256 KiB) and truncation is
  reported.

Suggested API:

```c
typedef struct McpClient McpClient;
typedef struct {
    char server[64], remote[128], full[160]; /* mcp__server__tool */
    char *description; JVal *schema;
    int read_only, destructive, idempotent;
} McpTool;

McpClient *mcp_start(const McpServerCfg *cfg, char *err, size_t errn);
int  mcp_initialize(McpClient *c, char *err, size_t errn);
int  mcp_list_tools(McpClient *c, McpTool **out, size_t *n, char *err, size_t errn);
int  mcp_call(McpClient *c, const char *remote, JVal *args,
              char **out, char *err, size_t errn);
void mcp_stop(McpClient *c);
```

#### Tool registration into the existing registry

`tool.list` today is a static array. Introduce a registry owned by the
engine (not a global, so tests stay isolated):

```c
typedef enum { TOOL_BUILTIN, TOOL_MCP } ToolSource;
typedef struct ToolEntry {
    char name[160];        /* full callable name */
    ToolSource source;
    char server[64], remote[128];
    JVal *schema;          /* inputSchema, owned */
    int read_only, destructive;
} ToolEntry;
```

- Name = `mcp__` + sanitized server + `__` + sanitized tool; sanitize
  characters outside `[A-Za-z0-9_-]` to `_`; drop names over 128 chars with a
  warning; resolve collisions deterministically (first server wins, warn).
- `tool.list` returns built-ins followed by MCP full names. To preserve
  existing clients, keep `"tools": ["..."]` and add an optional
  `"tools_detail": [{name, source, server, description}]`.
- `tool.execute` gains an optional `arguments` object:
  `{"tool":"mcp__instabox__whoami","arguments":{}}`. If absent and the tool
  is MCP, parse `p` as a JSON object (fallback `{}`). Existing `p/q/r` calls
  are unchanged.
- Agent path: `provider_http.c:run_tool` passes the raw `args_json` through
  for `mcp__*` names (for example `ops->tool(ud, name, args_json, NULL, NULL,
  ...)`); `eng_tool` and `engine_tool_execute` route `mcp__*` to
  `mcp_call` instead of the filesystem dispatch.

#### Permission integration

- `tool_requires` for `mcp__*`: capability `CAP_SHELL` for stdio,
  `CAP_NET` for HTTP/SSE; `PermClass` from annotations:
  `readOnlyHint` -> `PC_READ`, `destructiveHint` or default -> `PC_EXEC`.
- Default is to ask, never silently run. Reuse the approval center:
  agent calls go through `request_approval`; IPC `tool.execute` returns
  `approval_required` with an `approval_id`, and the caller retries after
  `approval.respond`. This keeps the existing "destructive operations require
  agent-mediated approval" rule.
- Optional allow rules `mcp__server` / `mcp__server__tool` in settings can
  pre-approve; deny always wins.
- Project-scoped servers are not auto-started in an untrusted workspace:
  require an explicit approval (stored in `settings.local.json`) before
  spawning a stdio command from a repository, because that command is
  arbitrary code execution.

#### Lifecycle

- Connect lazily on the first `tool.list`/`tool.execute`, or eagerly at
  engine start for user-scope servers; keep one client per server in the
  `Engine`.
- Refresh the registry on `notifications/tools/list_changed`.
- On crash: mark the server failed, keep other servers working, retry with
  bounded backoff (3 attempts) and surface status via `tool.list`
  (`"mcp_servers": [{name, status, tools}]`).
- Stop all clients in `engine_free`/`system.shutdown` using the signal
  sequence above.

#### Tests

- `tests/test_mcp.c`: config scope precedence, enabled/disabled, `${VAR}`
  expansion, name sanitization and the 128-char cap, 128-tool pagination.
- `tests/fixtures/mcp_test_server.c`: a tiny stdio server that implements
  `initialize`, paginated `tools/list`, `tools/call` echo, a slow tool, a
  crash command, and `notifications/tools/list_changed`.
- Framing/request-table tests with pipes: split lines, huge line, EOF,
  timeout, cancellation.
- Integration over session IPC: `tool.list` includes MCP tools;
  `tool.execute` on a read-only tool succeeds; a write tool requires an
  approval; denied approval returns `denied`; server crash leaves built-ins
  intact.
- Regression: with no `mcpServers`, `tool.list` output is byte-identical to
  today.

### 4.4 Sequenced slices (PR-sized)

**Slice 1 - read-only stdio server + `tool.list` (no execution).**
Add `mcpServers` parsing (stdio only) to `Config`, `mcp_start` +
`initialize` + `tools/list`, the registry, and merge MCP names into
`tool.list`. Do not register `tools/call` yet; only list servers whose tools
are all `readOnlyHint` (or list everything but mark it). Tests: config parse,
handshake against the fixture, pagination, `tool.list` output. No writes, no
approval path yet.

**Slice 2 - `tools/call` with structured arguments and the permission gate.**
Add `arguments` to `tool.execute`, the `mcp__*` branch in
`engine_tool_execute`, `mcp_call`, output caps, and `ToolInv` logging
(`tlog_begin`/`tlog_end`). Map annotations to `PermClass`; default ask via
the approval center; return `approval_required` + `approval_id` for IPC and
retry after `approval.respond`. Tests: echo tool, denied without approval,
approved call, destructive tool always asks, timeout/cancel.

**Slice 3 - lifecycle hardening.**
Reader-thread shutdown sequence, request timeouts and cancellation,
crash/restart with backoff, `tools/list_changed` refresh, server status in
`tool.list`, stderr log file, and bounded output. Tests: slow tool, server
crash, EOF, cleanup with no zombie processes.

**Slice 4 - model-facing exposure.** Pass MCP schemas to the provider (fdx
currently sends no `"tools"` array), route `mcp__*` tool calls from
`provider_http.c:run_tool` with raw JSON args, and show MCP activity in the
agent conversation. Optional `alwaysLoad`/tool-search-style deferral later.

**Slice 5 - scopes and CLI.** `fdx mcp add/list/get/remove/add-json`,
project `.fdx/mcp.json`, project approval prompts, `enabled/disabled` lists,
and `reset-project-choices`.

**Slice 6 - remote transports.** Streamable HTTP first, SSE fallback,
`headers`/`headersHelper`, `${VAR}` secrets, OAuth (`login`/`logout`) last.
Resources, prompts, elicitation and sampling are separate follow-ups.

### 4.5 Open questions

- Should fdx read Claude Code's `.mcp.json` directly for compatibility, or
  only `.fdx/mcp.json`? (INFERRED: support `.mcp.json` read-only at first is
  cheap and useful.)
- Where should local-scope servers live? Claude Code uses
  `~/.claude.json` keyed by project; fdx already has
  `.fdx/settings.local.json`, which is simpler and git-ignorable.
- Whether MCP tools should be ordinary `PC_*` classes or a new `PC_MCP`
  class with "always ask" semantics. Slice 2 can start with `PC_EXEC` plus
  the approval path and revisit if the policy gets muddy.
