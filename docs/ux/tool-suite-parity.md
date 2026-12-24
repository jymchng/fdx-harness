# fdx tool suite parity with Claude Code

Status of every Claude Code built-in tool in fdx, and the semantics behind
each "present" mark. Code: `src/agent/tool_schema.c` (declarations),
`src/agent/provider_http.c` (`run_tool`, argument translation),
`src/agent/engine.c` (permissions, execution dispatch),
`src/agent/tools.c` (implementations). Research notes:
`docs/research/claude-code-tool-ux.md`.

## Summary

| Claude Code tool | fdx tool | Status | Where |
| --- | --- | --- | --- |
| Bash | `Bash` | present | `tool_run_command` |
| Read | `Read` | present | `tool_read_file` + `slice_lines` |
| Edit | `Edit` | present | `tool_edit_file_once` / `_all` |
| Write | `Write` | present | `tool_write_file` |
| Glob | `Glob` | present | `tool_glob` |
| Grep | `Grep` | present (core options) | `tool_grep` |
| WebFetch | `WebFetch` | present | `tool_web_fetch` (http(s) GET of public hosts, see below; text output, session cache; network policy applies) |
| WebSearch | `WebSearch` | present | `tool_web_search` (endpoint from `FDX_WEB_SEARCH_URL` / `[web] search_url`) |
| Task / Agent | `Agent`, `TaskOutput` | present | subagent delegation (FDX-ID-5) |
| TodoWrite | — | missing | design in `docs/ux/fdx-todos-design.md` |
| NotebookEdit | `NotebookEdit` | present | replaces, inserts or deletes one cell and leaves the rest of the file as it is (`src/notebook.c`); `Edit` rules, approval, `/undo` and `/diff` apply as for a file edit |
| MCP tools | `mcp__server__tool` | partial | discovery only (`src/agent/mcp.c`) |
| AskUserQuestion | `AskUserQuestion` | present | question approval: the questions/options render in the approval pane and the typed answer returns as the tool result |
| ExitPlanMode | `ExitPlanMode` | present | plan approval tool: presents the plan through the approval channel (engine.c) |
| Skill | `Skill` | present | loads a discovered skill body with argument substitution (`skills_invoke`) |

## Present tools and their semantics

### Bash

- One `command` string, run with `/bin/sh -c` in the project root.
- `timeout` is milliseconds, capped at 600 s (default 60 s). The process
  group is killed on timeout or cancel.
- stdout and stderr are merged. The first 256 KB are kept and a truncation
  line reports the total.
- Background children that keep the pipe open do not block the call; their
  later output is discarded (see `tests/test_tools_exec.c`).
- `description` is accepted and ignored (fdx derives the activity label).
- Gap: `run_in_background` is not wired to the Bash tool. fdx has background
  processes (`terminal.start` and friends, `ProcMgr`) but Claude Code's
  background-Bash shortcut is not exposed.

### Read

- `file_path`, optional `offset` (1-based line) and `limit` (default 2000
  lines).
- Output is line-numbered in `cat -n` form (`%6ld\t<line>`), so an `offset`
  read keeps the file's real line numbers.
- Files are capped at 256 KB; a note reports the real size when truncated.
- Paths are project-relative (absolute paths inside the project are mapped)
  and symlinks that escape the root are refused.
- Gaps: images/PDFs are not read; very long lines are not wrapped or capped.

### Edit

- Exact string replacement with Claude Code's match rules: `old_string`
  must be unique unless `replace_all` is set, and `old_string` may not be
  empty or equal to `new_string`.
- `replace_all` replaces every occurrence.
- Reads before writing and validates the path again on write.

### Write

- Creates or replaces a file, creating missing parent directories. Same
  approval path as Edit.

### Glob

- Supports `*`, `?`, `[...]` (with `!`/`^` negation and ranges), `\` escapes
  and `**` crossing directory boundaries.
- A pattern with no `/` is matched against the file name at any depth
  (ripgrep behaviour); otherwise it matches the path relative to `path`.
- `path` selects the base directory (default: project root).
- Results are files only, sorted by modification time (newest first), and
  capped at 1000 with a `(N more matches)` note.

### Grep

- POSIX extended regular expressions (`regcomp`), case-sensitive by default.
- `path` (directory), `glob` (file filter), `-i` (case-insensitive),
  `-n` (line numbers, on by default in content mode),
  `output_mode` = `content` / `files_with_matches` / `count`, and
  `head_limit` (default 250).
- Skips binary and files over 256 KB, validates every path (no symlink
  escape), and reports an invalid regex as a tool error.
- Gaps: no multiline mode, context lines (`-A`/`-B`/`-C`), `type` filters,
  only-matching output or PCRE lookarounds.

### Web tool notes

The `prompt` argument is accepted but not used inside the tool: fdx returns
the fetched page text and the calling model applies its own prompt to it, so
no second model call is hidden inside a tool. Redirects are limited to
http(s) and three hops, loopback/private/link-local targets are refused, HTML
is reduced to text, output is capped at 100k, and results are cached per
process so a session re-reading a URL does not hit the network again.
WebSearch takes its endpoint from the environment/config, never from the
model, and form-encodes the query. Results are normalized to
`N. title / url / snippet` blocks, deduped by URL and capped at 10; domain
filters come from `FDX_WEB_SEARCH_ALLOW_DOMAINS` /
`FDX_WEB_SEARCH_DENY_DOMAINS` (or `[web] search_allow_domains` /
`search_deny_domains`; deny wins, an empty allow list means all). Successful
searches cache for 5 minutes, unlike WebFetch's session-long cache, and HTTP,
timeout and empty-result failures are reported with an actionable message.

## Missing tools

- **WebFetch / WebSearch** are implemented as read-only network tools that
  follow the network permission policy and deny rules. WebSearch needs an
  endpoint: set `FDX_WEB_SEARCH_URL` or `[web] search_url`; without one it
  returns an actionable error instead of failing silently.
- **Hosts of WebFetch**: only public ones. The addresses of a name are looked
  up and checked first, and the request goes to exactly those addresses.
  - A redirect on the same host (also with or without `www.`, or from http to
    https) is followed, at most five times, with the same check for each step.
    A redirect to another host or port is not followed: the model gets the new
    address and can call WebFetch with it, which passes the permission rules.
  - A proxy in `http_proxy`, `https_proxy` or `all_proxy` is used, except for
    the hosts in `no_proxy`. It looks names up itself, so a name that this
    machine cannot resolve still works; one that resolves to an internal
    address here is refused. `~/.curlrc` is not read.
  - One page may have 2 MB and take 25 seconds, redirects included.
- **TodoWrite**: the data model and TUI panel are designed in
  `docs/ux/fdx-todos-design.md`; it needs a session-owned list plus an
  `agent.todos` bridge event before the tool can have real effect.
- **NotebookEdit**: needs `.ipynb` cell handling; no other fdx feature
  models notebooks today.
- **MCP tools**: servers are configured, spawned and their tools discovered
  (`mcp__server__tool`), and the session exposes them to clients, but the
  HTTP provider does not declare or execute them yet.

## Truncation and error semantics

- Tool errors are normal tool results (text) with `is_error` set on the
  provider side; a denied call and a failed call are both paired with their
  call, so history stays valid.
- Layers of output caps: 256 KB in `tool_run_command`, 256 KB for Read, and
  64 KB for one result sent back to the model (`HTTP_RESULT_MAX`), each with
  an explicit truncation note.
- Unknown tools, missing required arguments, wrong argument types and
  invalid enum values are rejected before execution by
  `tool_schema_check`.

## Tests

- `tests/test_toolreg.c`: Glob matching, Grep options, strict Edit.
- `tests/test_agent_loop.c`: schema shape, Read line numbers, Glob/Grep
  through the real agent loop in both dialects.
- `tests/test_tools_exec.c`: command output caps, timeouts, cancellation,
  background children.
