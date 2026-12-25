# fdx Testing Guide

## Unit / integration suites

```sh
make test          # all 72 suites
```

The suite list is the `TESTS` variable in the `Makefile` (72 entries).

`make docs-check` verifies that the suite and visual-screen counts quoted in
the docs match the `Makefile` and `tests/visual_capture.py`.

| Suite | Covers |
| --- | --- |
| test_util | string/path/fs helpers, xstrdupf |
| test_text | UTF-8 width/decode, segments, wrap |
| test_diff | diff parsing/rendering |
| test_config | TOML config loading, defaults, Claude-style JSON settings + precedence |
| test_permissions | rule syntax, tool aliases, wildcards, deny→ask→allow precedence, destructive/network classification, settings persistence |
| test_conversation | message model, caches, render invariants |
| test_ux | Phase 4 UX layer: commands, ghost completion, permission model, modes, spinner, paste chips, kill ring, word rules, tool-block rendering, grouping |
| test_input | input modes: `!` shell mode state + rule label, leaving via Escape/Backspace, submission routing (`/`, `!`, `#`, plain and mid-line `!`) |
| test_fileindex | `@` picker index: git and plain projects, file+directory rows, mention list (agents/topics/ranking), limits, symlink containment, cancellation |
| test_storage | SQLite/flat persistence |
| test_runtime_dir | runtime dir resolution + symlink rejection |
| test_registry | session registry |
| test_json | IPC JSON codec |
| test_framing | length-prefixed frames |
| test_ipc | UDS server/client |
| test_sessions | session lifecycle |
| test_sweep | background session probes: a mute session never blocks the caller, back-off, recovery, full backlog, cancel on exit |
| test_spawn | robust session spawning: bad paths, concurrent distinct sockets, IPC, survival after creator exits, startup timeout, CLI aliases |
| test_recovery / test_recovery2 | crash recovery, disconnect-during-mission |
| test_persist | engine state in the database and in the files of releases without it: the newer one counts, damaged ones, old states that must not act |
| test_security | permission enforcement, path boundaries |
| pty_queue.py | messages that wait, and Up, which takes them back: never sent twice, never lost |
| test_stress | bounded queues under load |
| test_tools_exec | command tool: 4 MB throughput, 256 KB cap + truncation line, background children, timeout/cancel, exit codes, fd leaks; search outside the cwd |
| test_media | what `Read` makes of pictures, PDF files (stand-ins for `pdftoppm` and `pdfinfo`), notebooks and other binary files; which answers of a provider mean that a model takes no pictures |
| test_boxnet | the proxy of the sandbox with real programs and a web server on this machine: names and addresses in every spelling, the lists, redirects, private and loopback addresses, questions, the person's and the company's proxy. No network |
| test_managed | managed settings: merging, broken files and values, who may write them, and for each lock that person, project, `--settings` and options do not get around it |
| test_sandbox | the sandbox for commands with real commands in it: writes, hidden files, network, sockets, ways out, settings, `excludedCommands`. Without a working bubblewrap that part is skipped with a message; `FDX_NEED_SANDBOX=1` makes it a failure (CI). In the real program, with a stand-in for bubblewrap: `tests/test_sandbox_run.py` |
| test_hooks | the hook runner: settings, matchers, exit codes, JSON answers, hooks that hang, trust. Each event in the real program: `tests/hooks_events.py` |
| test_taskboard / test_workspace / test_toolreg / test_approvals / test_orchestrator / test_subagents / test_engine_ipc | execution engine (subagents: spawn/wait, delegation depth, capability inheritance) |
| test_permissions_engine | allow/ask/deny rules applied to real tool calls through the engine |
| test_provider_retry | provider HTTP retry policy: 429/5xx retry-then-success, exhaustion, fail-fast 401, cancel during backoff, waits and time limits, answers that break off or never come (against the mock Messages API) |
| test_auth | credential store: roundtrip, permissions, atomic rewrites, damaged files, taking over the file of an earlier fdx, the commands, masking, env > file precedence, OAuth exchange stub, and no secret in any captured CLI output |
| test_memory | which instruction files are loaded, in which order, at the start or with a file that is used, their imports, rules with `paths:`, and what is held back and why |
| test_automem | auto memory: where the notes are, what is written and refused, the limits, what of Claude Code is read |
| test_goal | the state of `/goal`: counts, retries, check-ins |
| test_form | a question of an MCP server as a form |
| test_agent_loop | the agent loop for external models in both dialects against the strict mock: tool schemas, system prompt, paired tool history (parallel, failed, denied, cancelled calls), stable cache prefix, step limit |
| test_model_discovery | live `/models` discovery (opt-in): `discoverModels`/`discover_models` settings key + `FDX_DISCOVER_MODELS`, the three response shapes, dedupe/sort, malformed/empty/HTTP-error/timeout fallback, dialect auth header, no-key short circuit, process cache, and the `/model` rows (configured model always first and current, no catalog duplicate) |

## Platforms

CI runs everything on Linux x64. On Linux arm64 it runs all suites,
`make install-check`, `make mock-check` and the smoke scripts; `make visual-check` is
left out there, because the golden frames are the same on every platform.

fdx supports macOS, but nothing is built or tested on a Mac, and releases have no
files for Macs any more: fdx is built there from source with `make`. Older
releases keep the Mac files they have. Some tests skip on macOS what cannot work there:
in `test_sweep` the listener with a full backlog, whose `connect()` the kernel
refuses, and the memory figure of `pty_file_picker.py --bench`, read from `/proc`.

`make tests` only builds the suites. `make test RUN="perl -e 'alarm 180; exec @ARGV'"` stops a suite that hangs.

## End-to-end

```sh
make -j3 -k -Otarget smoke      # as CI runs it: three scripts at a time, goes on after a failure
make smoke      # one after the other: PTY-driven UI flow with on-screen assertions, then @ picker, ! shell-mode, exit and theme hot-reload tests
python3 tests/pty_hub_typing.py [name…]  # typed text is never lost or a shortcut; cut answers say so (part of smoke)
python3 tests/pty_start.py [name…]       # start in a conversation, API key question, sign-in, `fdx agents` (part of smoke)
python3 tests/pty_command_line.py [name…]  # fdx "do this", -c/-r with a prompt, names, forks, models; no option is ignored (part of smoke)
python3 tests/test_documented_settings.py [name…]  # keys and variables under Claude Code's names: address, token, headers, apiKeyHelper, proxy, screen, cleanup (part of mock-check)
python3 tests/test_providers.py [name…]  # providers of the settings files: every field, `fdx config`, a project that wants a key (part of mock-check)
python3 tests/test_sandbox_run.py [name…]  # the sandbox in the real program: what runs where, who is asked, /sandbox (part of mock-check)
python3 tests/pty_past_conversations.py [name…]  # the list of past conversations, names in worktrees, fdx purge (part of smoke)
python3 tests/pty_resume_anywhere.py [name…]  # --resume ID from another folder, a worktree, a folder that is gone (part of smoke)
python3 tests/pty_mcp_json.py [name…]  # the project's .mcp.json: approval, change, refusal, -p, trust (part of smoke)
python3 tests/pty_schedule.py [name…]   # CronCreate, /loop and /tasks in the terminal; one test waits for the next minute, with its windows closed (part of smoke)
python3 tests/pty_status_usage.py [name…]  # /status, /usage, titles, /rename, /copy, /export (part of smoke)
python3 tests/test_webtools.py [name…]  # WebFetch with its question, WebSearch with the search tool of the API, limits (part of smoke)
python3 tests/pty_automem.py [name…]    # auto memory: saved, recalled, over the limit, /memory, off (part of smoke)
python3 tests/pty_daily_use.py [name…]  # a day of real use: crash, hang, 429, resume, late attach, idle stop (part of smoke)
python3 tests/hooks_events.py [name…]  # every hook event in the real program: what it is told, what its answer does (part of smoke)
python3 tests/test_run_options.py [name…]  # system prompt, settings, MCP, tools, --bare, --safe-mode, --debug and --max-turns of one run (part of smoke)
python3 tests/test_own_agents.py [name…]  # kinds of subagents: files, --agents, --agent, never more than the parent (part of smoke)
python3 tests/test_agent_messages.py [name…]  # SendMessage, ListAgents, model and effort of one Agent call, limits (part of smoke)
python3 tests/test_skill_scope.py [name…]  # hooks in skills and agent files, skills above and below the folder, skillOverrides (part of smoke)
python3 tests/pty_skills.py [name…]     # /skills, hooks of a skill you run, /add-dir of a folder below (part of smoke)
python3 tests/pty_bundled_skills.py [name…]  # the skills that come with fdx: /code-review, /security-review, /debug, disableBundledSkills (part of smoke)
python3 tests/test_plugin_parts.py [name…]  # plugins: each part of one in the real program, and what keeps it out
python3 tests/test_plugin_store.py [name…]  # marketplaces and installed plugins, with local git repositories
python3 tests/pty_plugins.py [name…]        # /plugin, /reload-plugins, and the question about plugins of Claude Code
python3 tests/test_unknown_project.py [name…]  # fdx -p in a folder nobody decided about: what is used, what is not, after a no, with --bare (part of smoke)
python3 tests/test_print_run.py [name…]  # fdx -p from outside: arguments, piped input, resume, commands and skills, signals, failures, lost output, MCP (part of smoke)
FDX_PROVIDER=… FDX_MODEL=… ANTHROPIC_API_KEY=… python3 tests/real_model.py [name…]  # 30 tasks for fdx -p with a real model; by hand only, never in CI: it costs money
make mock-check # mock Messages API: SSE, validation, MOCK_FAULT injection
python3 tests/test_resume_compacted.py [name…]  # compact, resume, and what the next request holds, in both dialects (part of mock-check)
python3 tests/pty_file_picker.py --bench 50000  # @ picker latency on a big tree
make milestone  # two independent sessions over UDS (PRD milestone)
make shell-check # PTY regression: Ctrl+L during a running ! shell must not crash
```

The smoke test reconstructs the visible screen from the ANSI stream and
asserts: hub contents, session creation, `/help` output, file mentions,
the Claude Code-style permission card (numbered options), tool blocks
(`●` header, `⎿` result), `!` shell commands with arguments, quotes, a pipe and stderr, footer
hints and the status panel. Its escape
emulator buffers incomplete sequences so read boundaries cannot corrupt
frames; leaked session processes are cleaned up with
`pkill -f -- '--runtime-dir …'`.

## Sanitizers

`make -j4 asan` builds the suites with AddressSanitizer + UndefinedBehaviorSanitizer
and runs every one, failing on any memory error or UB report (logs in
`/tmp/asan-tests`). `tools/cc-once.sh` compiles each source file once for all
suites. CI runs it as a job of its own.
`ASAN_LEAKS=1 make asan` also fails on leaks (some suites intentionally keep
fixtures alive, so this is opt-in). The tree is left sanitizer-built - run
`make clean` afterwards.

## Fuzz runs

```sh
make fuzz                                 # 20 seconds for each reader
make fuzz FUZZ_SECONDS=300 FUZZ_SEED=7    # longer, with other inputs
```

What reads text from outside has a harness in `tests/fuzz/`: `json` (the JSON
reader), `sse` (a model's answer in both dialects and its tool calls), `ipc`
(frames and envelopes), `mcp` (the output of an MCP server), `config`
(`config.toml` and `settings.json`), `keys` (terminal bytes, pastes, the
editor) and `shell` (a command line, and whether it runs without a question). They need only a C compiler: `tests/fuzz/fuzz.h` changes the files of
`tests/fuzz/seeds/` at random with a fixed random seed. An input that ends the
program is saved as `crash-fuzz_<name>-<pid>`; run the harness with that file as
its only argument to see it again, mend the fault, and add the file to the seeds.

## Visual regression (mission section 20 — 79 screen entries)

```sh
make visual         # (re)capture goldens + invariant samples
make visual-check   # verify (CI): 73 golden byte-diffs + 6 live invariants
```

`tests/visual_capture.py` drives the real fdx binary in a PTY (80×24 main
run + 60×20 narrow run + 40×16 tiny run) through all 79 entries: initial
screen, empty conversation, user message, assistant streaming, long
response, tool invocation/execution/completion/failure, permission
request, command and mention autocomplete, model selector, help view,
expanded/collapsed tool output, long/scrolled conversation, multiline
input, pasted content, terminal resize (held state + during active
generation), narrow terminal, interrupted response, completed response,
hub details at 80x24 / 60x20 / 40x16 (with subagent spawn).

Two verification modes: deterministic screens are compared byte-for-byte
against `tests/visual/golden/` (normalized for session ids, temp dirs,
elapsed seconds, timestamps); streaming-timing and live-list screens
(04, 06, 21-live, 23, 27) are verified with repeated-sample invariant
assertions. Screen 07 is covered deterministically by goldens 08/09.
The harness gates captures on the working footer disappearing
(`esc to interrupt`) and screen stability, making the check robust under
machine load. Screens are documented in
`docs/ux/visual-regression-tests.md`.

## Notes on flakiness

All PTY tests tolerate slow CI machines (waits are generous); unit suites
are deterministic. If `make smoke` fails once under heavy parallel load,
run it again without `-j` before investigating. `test_spawn` waits up to 10 s for
a spawned session to answer IPC; a startup timeout has been observed once
under load and passed standalone and on rerun. Session processes outlive
the TUI by design (PRD Rule 2) — the test harness stops them explicitly.
