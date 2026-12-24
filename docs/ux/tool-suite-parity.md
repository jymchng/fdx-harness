# How the tools of fdx behave

Which tools of Claude Code fdx has is in [parity.md](parity.md#tools); this page
says how the ones that exist work. Code: `src/agent/tool_schema.c`
(declarations), `src/agent/provider_http.c` (`run_tool`, argument translation),
`src/agent/engine.c` (permissions, execution dispatch), `src/agent/tools.c`
(implementations). Research notes: `docs/research/claude-code-tool-ux.md`.

## The tools

### Bash

- One `command` string, run with `/bin/sh -c` in the project root.
- `timeout` is milliseconds, capped at 600 s (default 60 s). The process
  group is killed on timeout or cancel.
- stdout and stderr are merged. The first 256 KB are kept and a truncation
  line reports the total.
- Background children that keep the pipe open do not block the call; their
  later output is discarded (see `tests/test_tools_exec.c`).
- `description` is accepted and ignored (fdx derives the activity label).
- `run_in_background` starts the command as a background process and returns its
  id at once; `BashOutput` reads its output, `KillShell` stops it.

### Read

- `file_path`, optional `offset` (1-based line) and `limit` (default 2000
  lines).
- Output is line-numbered in `cat -n` form (`%6ld\t<line>`), so an `offset`
  read keeps the file's real line numbers.
- Files are capped at 256 KB; a note reports the real size when truncated.
- Paths are project-relative (absolute paths inside the project are mapped)
  and symlinks that escape the root are refused.
- PNG, JPEG, GIF and WebP pictures, by content and not by name, up to 3.75 MB,
  come back as a picture. In the chat completions format, whose tool messages
  hold only text, it follows in a user message behind all results.
- PDF files: up to 10 pages (and 10 MB) whole in the Messages API format, else
  as pictures of the pages. `pages` ("3" or "1-5", at most 20) needs
  `pdftoppm`. It is found on `PATH`; fdx does not bring it.
- `.ipynb`: all cells with their outputs, pictures too. `offset` and `limit`
  count cells there.
- Other binary files are refused with a hint.
- A model that takes no pictures gets a sentence instead. If only its provider
  knows that, fdx learns it from the refusal, takes the pictures out of the
  history and asks again. A single picture that is refused goes the same way.
- Gaps: a large picture is not made smaller; very long lines are not wrapped or
  capped.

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
no second model call is hidden inside a tool. HTML is reduced to text, output
is capped at 100k, and results are cached per process so a session re-reading
a URL does not hit the network again.

WebFetch reaches public hosts only, over http and https. The addresses of a
name are looked up and checked first, and the request goes to exactly those
addresses.

- A redirect on the same host (also with or without `www.`, or from http to
  https) is followed, at most five times, with the same check for each step. A
  redirect to another host or port is not followed: the model gets the new
  address and can call WebFetch with it, which passes the permission rules.
- A proxy in `http_proxy`, `https_proxy` or `all_proxy` is used, except for the
  hosts in `no_proxy`. It looks names up itself, so a name that this machine
  cannot resolve still works; one that resolves to an internal address here is
  refused. `~/.curlrc` is not read.
- One page may have 2 MB and take 25 seconds, redirects included.

WebSearch takes its endpoint from the environment/config, never from the
model, and form-encodes the query. Results are normalized to
`N. title / url / snippet` blocks, deduped by URL and capped at 10; domain
filters come from `FDX_WEB_SEARCH_ALLOW_DOMAINS` /
`FDX_WEB_SEARCH_DENY_DOMAINS` (or `[web] search_allow_domains` /
`search_deny_domains`; deny wins, an empty allow list means all). Successful
searches cache for 5 minutes, unlike WebFetch's session-long cache, and HTTP,
timeout and empty-result failures are reported with an actionable message.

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
