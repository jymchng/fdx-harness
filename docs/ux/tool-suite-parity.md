# How the tools of fdx behave

Which tools of Claude Code fdx has is in [parity.md](parity.md#tools); this page
says how the ones that exist work. Code: `src/agent/tool_schema.c`
(declarations), `src/agent/provider_http.c` (`run_tool`, argument translation),
`src/agent/engine.c` (permissions, execution dispatch), `src/agent/tools.c`
(implementations). Research notes: `docs/research/claude-code-tool-ux.md`.

## The tools

### Bash

- One `command` string, run with your bash or zsh: `CLAUDE_CODE_SHELL`, else
  `$SHELL`, else the first zsh or bash that is found; `/bin/sh` when there is
  none. The aliases, functions and shell options of `~/.bashrc` or `~/.zshrc`
  hold in it. fdx reads that file once, in a shell of its own that is not
  interactive; variables from it are not taken over.
- `timeout` is in milliseconds: 2 minutes by default, at most 10.
  `BASH_DEFAULT_TIMEOUT_MS` and `BASH_MAX_TIMEOUT_MS` change that; the larger
  of the two is the limit. The process group is killed on cancel.
- At its limit a command goes on in the background: the result has the id, the
  file that gets the output, and what it wrote so far, and the model is told of
  the end. In a session with a person a subagent's command moves after 3 minutes,
  and the subagent answers again when it ends, for up to 10 minutes.
  `CLAUDE_CODE_AUTO_BACKGROUND_TIMEOUT_MS` moves those of the main agent earlier.
  With `CLAUDE_CODE_DISABLE_BACKGROUND_TASKS=1` or `--bare` the limit ends it.
- With `fdx -p` commands in the background have a time limit: 10 minutes, or 30
  with `--input-format stream-json`, or the `timeout` of a `run_in_background`, up
  to 2 hours. The run waits for them, and up to 10 minutes for subagents
  and Monitors (`CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS`); the model answers once
  more when one ends. `json` output has the answers before that in `earlier_results`.
- A `cd` of the main agent holds for its next commands when the command ends
  with exit code 0 in the project or a folder added to it. Anywhere else the
  result says `Shell cwd was reset to <dir>`.
  `CLAUDE_BASH_MAINTAIN_PROJECT_WORKING_DIR=1` switches this off, and subagents
  never keep a folder. Such a command is checked and shown as
  `cd '<dir>' && <command>`, so a rule for a path means the same file as before.
  The file tools still start from the project.
- stdout and stderr are merged. Up to 30,000 bytes come back
  (`bashOutputMaxChars` in the settings, 4,000 to 128,000, else
  `BASH_MAX_OUTPUT_LENGTH`, at most 150,000). A longer output goes to
  `~/.local/share/fdx/tool-results/<session>/`, up to 64 MiB, and the model gets
  the path and the first 2,000 bytes; Read and Grep may open files there. Of a
  failed command the model gets 10,000 bytes, head and tail, and no file. More
  than 5 GB of output ends the command.
- Exit code 1 is no failure of `grep`, `rg`, `egrep`, `fgrep`, `find`, `diff`,
  `test`, `[`, `git diff` and `git grep`.
- Background children that keep the pipe open do not block the call; their
  later output is discarded (see `tests/test_tools_exec.c`).
- `description` is accepted and ignored (fdx derives the activity label).
- `run_in_background` starts the command as a background process, with
  `/bin/sh`, and returns its id at once; `BashOutput` reads its output,
  `KillShell` stops it.
- Gaps: fdx does not clear out `tool-results`.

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

- Supports `*`, `?`, `[...]` (with `!`/`^` negation and ranges), `{a,b}`, `\`
  escapes and `**` crossing directory boundaries.
- A pattern with no `/` is matched against the file name at any depth
  (ripgrep behaviour); otherwise it matches the path relative to `path`.
- `path` selects the base directory (default: project root).
- Results are files only, sorted by modification time (newest first), and
  capped at 1000 with a `(N more matches)` note.

### Grep

- Searches with `rg` when it is installed, else with a search of its own that
  gives the same output. A program inside the project is never taken for `rg`,
  and ripgrep's configuration file is not read.
- The regular expressions are those of ripgrep. The built-in search knows the
  common part of them (`\d`, `\w`, `\s`, `\b`, `(?:...)`, `(?i)` at the start) and
  says when a pattern needs ripgrep.
- `output_mode`: `files_with_matches` (default), `content`, or `count` with a
  total at the end. `head_limit` (default 250) and `offset` page through the
  result; past the end it says `No entries at this offset`.
- `-A`, `-B`, `-C` or `context`, `-i`, `-n` (on by default), `-o`, `multiline`,
  `glob` (with `{a,b}`), `type` (the names of ripgrep; the built-in search knows
  the usual ones), and `path`, a folder or one file.
- Files that a `.gitignore` names are skipped, also outside a git repository;
  one that `path` names is searched. `.git/info/exclude`, a global ignore file
  and `.ignore` do not count. `Glob` does not look at
  `.gitignore`.
- Skips binary files, files over 16 MB, links, and what a Read rule denies.
  Lines over 2,000 bytes are cut. A search ends after 20 seconds
  (`CLAUDE_CODE_GLOB_TIMEOUT_SECONDS`).

### Web tool notes

WebFetch gives the page to the small fast model, as a stranger's text, with the
`prompt` of the call; only its answer goes into the conversation. That is one more
model request for each part of a page. HTML is reduced to text, a long page is read
100,000 characters at a time (`offset`), and a page is kept for 15 minutes.
`CLAUDE_CODE_DISABLE_WEB_FETCH=1` turns the tool off.

WebFetch reaches public hosts only, over http and https. The addresses of a
name are looked up and checked first, and the request goes to exactly those
addresses.

- A redirect on the same host (also with or without `www.`, or from http to
  https) is followed, at most five times, with the same check for each step. A
  redirect to another host or port is not followed: the model gets the new
  address and can call WebFetch with it, which passes the permission rules.
- The proxy of the environment ([order](provider-reference.md#a-companys-network)) is used, except for the
  hosts in `NO_PROXY`. It looks names up itself, so a name that this machine
  cannot resolve still works; one that resolves to an internal address here is
  refused. `~/.curlrc` is not read.
- One page may have 2 MB, and one download take 5 minutes, redirects included (`CLAUDE_CODE_WEBFETCH_DEADLINE_MS`).

WebSearch uses the search tool of the API with the provider `anthropic` at
Anthropic's own address, with `allowed_domains` or `blocked_domains` of the call.
Otherwise it takes its endpoint from the environment/config, never from the
model, and form-encodes the query. Results are normalized to
`N. title / url / snippet` blocks, deduped by URL and capped at 10; domain
filters come from `FDX_WEB_SEARCH_ALLOW_DOMAINS` /
`FDX_WEB_SEARCH_DENY_DOMAINS` (or `[web] search_allow_domains` /
`search_deny_domains`; deny wins, an empty allow list means all). Successful
searches cache for 5 minutes, and HTTP,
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
