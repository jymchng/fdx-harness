# Parity with Claude Code

What Claude Code documents, and what fdx does. This is the one table to keep up
to date: a change that closes a gap changes its row in the same pull request.

- Checked on 24 December 2026 at commit `36da006`, in the source and with the
  built `fdx` against a stand-in model; read again on 25 December with the work
  merged since.
- Claude Code: its public documentation and changelog of 25 December, version
  2.1.358 (<https://code.claude.com/docs>), nothing else.

| Status | Meaning |
| --- | --- |
| same | no difference found to what the documentation says |
| partly | there, with the difference named |
| missing | fdx has nothing for it |
| not for fdx | belongs to Anthropic's own services, to another platform, or is removed in Claude Code |

**Proof.** A function and its file, a test (`test_x` is `tests/test_x.c`) or a golden
screen (`golden 41` is `tests/visual/golden/41-*.txt`). *run* means that the
built program was started and gave that answer. Everything else was read, not
run; the tests named here run in CI. For a missing name the proof is that the place where such names are defined
does not have it: commands `UX_COMMANDS` in `src/ux.c` and `app_do_command()` in `src/app.c`, options
`src/cli.c`, tools `src/agent/tool_schema.c`, settings `src/config.c`, hook
events `src/engine/hooks.c`. What is still open stands in
[the list of gaps](#gaps-in-order-of-use).

## Slash commands

| Command | Status | Difference, and proof |
| --- | --- | --- |
| `/add-dir` | partly | adds a folder to the session, also `remove <path>`; no panel, no trust question, does not write the settings; `test_added_folder`, `docs/evidence/card-370` |
| `/agents` | partly | opens the agents view; own subagents are files, `/doctor` lists them |
| `/autocompact` | same | besides on, off and a percentage; `auto` compacts the models with 1M at 367,000 tokens, as documented; one that is set to 1M at 967,000, as documented; for windows below 400,000 nothing is documented, fdx takes 85 %; not saved to an account (`pty_context`, `test_config`) |
| `/background` | partly | goes to the hub, the session keeps running; takes no prompt (`app_do_command()` in `src/app.c`) |
| `/branch` | partly | a copy of the conversation, you are in it; work in the background stays with the original, as its turn does (`pty_branch_fork`, `docs/evidence/card-377`) |
| `/btw` | partly | a subagent that only reads answers from a copy of the conversation text (`cmd_side_agent()` in `src/app.c`) |
| `/bug`, `/feedback` | partly | writes a report to a local file, sends nothing (`cmd_bug()` in `src/app.c`); meant so |
| `/cd` | partly | moves the terminal program; the open session keeps its project (`app_do_command()` in `src/app.c`) |
| `/changelog` | partly | shows the project's `CHANGELOG.md`, not the release notes of fdx (`app_do_command()` in `src/app.c`) |
| `/clear` | same | a new session; `pty_new_conversation`, `docs/evidence/card-425` |
| `/code-review`, `/review` | partly | level (remembered), `--fix`, `--comment`, `--max-findings`, `--include-nits`, `--include-pre-existing`, target; in a background agent, waited for in `-p`; `ultra` runs here, not in the cloud; no `ReportFindings` (`pty_bundled_skills`, `test_skills`) |
| `/color` | partly | alias of `/theme`; documented is the colour of the prompt bar (`src/ux.c`, alias table) |
| `/compact` | same | with focus text (`app_do_command()` in `src/app.c`) |
| `/config` | partly | panel and `key=value`; only the settings fdx has (`SETTINGS` in `src/config.c`) |
| `/context` | same | grid, hints and `all`; the counts are estimates (`pty_context`, `test_contextview`) |
| `/copy` | same | Nth reply; a reply with code blocks or quotes opens a list of them, `w` writes the choice into a new file of the project; `test_copy` |
| `/debug` | same | turns on debug logging and lets the model read the log of the session (`pty_bundled_skills`, `test_skills`) |
| `/diff` | same | `app_do_command()` in `src/app.c` |
| `/doctor` | partly | facts, and what is wrong (`src/doctor.c`): files that are no JSON with line and column, rules that match nothing, hooks whose program is missing or whose matcher names no tool, MCP servers that cannot start, agents and skills with a name that is taken; `pty_command_line.py` doctor_names_mistakes. fdx prints it itself; the page has the model report and repair. Not done: unused extensions, slow hooks, CLAUDE.md that repeats the code, `prompt-audit` |
| `/effort` | partly | levels, `auto`, `status`, saved for the model or for the session only; with `-p` for that session only; no `ultracode` (`tests/test_effort.c`, `tests/test_thinking.py`, `test_print_run.py` commands) |
| `/exit` | partly | leaves the session running, as fdx sessions are processes of their own (`app_do_command()` in `src/app.c`) |
| `/export` | same | refuses an existing file; without a name: clipboard, or a new file in the project; `test_export` |
| `/fewer-permission-prompts` | same | `src/bundled_skills.c` |
| `/focus` | same | `app_do_command()` in `src/app.c` |
| `/fork` | partly | a copy as a session in the background; it is not told to make a worktree of its own (`pty_branch_fork`, `docs/evidence/card-377`) |
| `/goal` | same | also with `-p`; the judging model gets the newest 300,000 bytes of the conversation; when it cannot be asked, the goal waits for your next message; `test_goal`, `pty_goal`, `docs/evidence/goal` |
| `/heapdump` | not for fdx | no JavaScript heap; the command says so |
| `/help` | same | `pty_panels.py` help |
| `/hooks` | partly | a list, no menu |
| `/ide` | missing | |
| `/import` | missing | |
| `/init` | same | the model reads the project and writes `CLAUDE.md`, or improves the file that is there (`AGENTS.md` when it is the only one), also with `-p`; rules of Cursor and Copilot are read; without `CLAUDE_CODE_NEW_INIT` and the offer of `/import`; `test_tool_search.py init` |
| `/insights` | same | HTML report of the sessions on this machine (`app_do_command()` in `src/app.c`) |
| `/keybindings` | same | makes `keybindings.json` when it is not there and opens it; `tests/pty_keys.py` keybindings_command |
| `/list-agents` | partly | alias of `/agents` |
| `/loop` | same | with an interval, or paced by the model; `loop.md` or a maintenance prompt; kept by the session (`pty_schedule`, `test_schedule`) |
| `/mcp` | partly | the servers in groups, a page for each with its tools, sign-in, reconnect, enable and disable; no `cached` status, a server that waits for approval is approved at the next start; `pty_panels.py` mcp, `mcp_login_in_session` |
| `/memory` | partly | lists what is loaded, what waits, what is not loaded and why; auto memory on and off; opens a file in the editor. No "Open auto-memory folder": its files are in the list |
| `/model` | partly | picker, also for this session only; `opus`, `sonnet`, `haiku`, `fable`, `best`, `default`; no `opusplan`, no effort slider (goldens 13 and 37) |
| `/notifications` | same | `app_do_command()` in `src/app.c` |
| `/output-style` | partly | lists and switches; saved in `.fdx/settings.local.json`; also with `-p` ([Output styles](output-styles.md), `pty_output_style`) |
| `/permissions` | partly | tabs Allow, Ask, Deny and Workspace, rules added and deleted by file; no tabs Recently blocked and Auto mode; `pty_panels.py` a_rule_comes_and_goes, other_files_stay, workspace |
| `/plan` | partly | a task, or `open`; the plan is kept as a file too (`plansDirectory`), but a change made in the editor is sent as a message (`pty_branch_fork`) |
| `/plugin` | partly | Discover, Installed, Marketplaces, Errors (`src/plugin_panel.c`, `pty_plugins`); no statistics, favourites or options of a plugin |
| `/reload-plugins` | same | `pty_plugins.py` servers; no LSP |
| `/plugin-authoring` | missing | |
| `/powerup`, `/team-onboarding` | missing | |
| `/recap` | partly | put together from the conversation, not written by the model (`app_do_command()` in `src/app.c`) |
| `/reload-skills` | same | `app_do_command()` in `src/app.c` |
| `/rename` | partly | without a name the small fast model makes one from the conversation, but not with `-p`; at most 200 characters, invisible ones become spaces; `test_rename`, `test_print_run.py` commands |
| `/restart` | missing | after an update; `fdx session restart` exists |
| `/resume` | partly | the picker with all its keys but links of pull requests as a search; conversations of `fdx -p` and `/loop` are listed, too; or an id or name (`pty_new_conversation`, `pty_past_conversations.py`, `docs/evidence/past-conversations`); the mode is the one of the conversation, not of the session you come from; a folder that is not trusted has to be opened from the shell |
| `/rewind`, `/undo` | partly | the same menu; files can go back only while the session runs, and one changed outside of fdx is left alone (`pty_rewind`, `test_checkpoint`, `docs/evidence/card-425`) |
| `/run`, `/verify`, `/run-skill-generator` | partly | no `/run-skill-generator` (`src/bundled_skills.c`) |
| `/sandbox` | partly | one list with the modes, strict mode and the status, no tabs; writes `.fdx/settings.local.json`; `tests/test_sandbox_run.py` |
| `/login`, `/logout` | partly | the optional OnlyBash account, no login of Anthropic; `test_account_in_session`. Keys for providers: `fdx auth` |
| `/scroll-speed` | missing | |
| `/security-review` | same | the branch against the default branch of `origin` (`pty_bundled_skills`, `test_skills`) |
| `/simplify`, `/batch` | partly | no `/batch` (`src/bundled_skills.c`) |
| `/skill-doctor` | missing | |
| `/skills` | partly | Space changes who sees a skill, Esc saves it in `.fdx/settings.local.json`; one list in the order of the folders, no sorting by tokens (`tests/pty_skills.py`) |
| `/status` | partly | version, account of `/login`, session kind, model, provider with its host and where the key comes from, also while the model works; no check of the connection; `test_status` |
| `/statusline` | same | the model writes `~/.config/fdx/statusline.sh`; text with `{model}` `{mode}` `{cwd}` `{session}` `{project}` stays a template; `test_status_line` |
| `/stop` | same | `app_do_command()` in `src/app.c` |
| `/subtask` | partly | a subagent with the conversation as text, not a real copy of the context (`cmd_side_agent()` in `src/app.c`) |
| `/tasks`, `/bashes` | same | one panel of subagents, commands, monitors, MCP calls and scheduled prompts; `a` opens the board of agents, which Claude Code does not have; `tests/pty_keys.py` background_command, agent_rows |
| `/terminal-setup` | partly | explains, changes nothing (`app_do_command()` in `src/app.c`) |
| `/theme` | same | `Auto (match terminal)` and the six styles by the same names, asked for at the very first start; Ctrl+T turns syntax colours off; `pty_start.py` theme_question, auto_theme |
| `/tui` | missing | fdx has one renderer |
| `/update-config` | missing | |
| `/usage`, `/cost`, `/stats` | partly | one text: tokens and cost of the session by model, and of all sessions on this computer by day, 30 days back; also with `-p`; no limits of a plan and no recommendations; `test_usage` (`src/cmdtext.c`) |
| `/vim` | same | removed in Claude Code, where the setting `editorMode` took its place; kept in fdx |
| `/workflows`, `/workflow-authoring`, `/deep-research` | missing | run: `/workflows` is unknown; there are no workflows |
| `/dataviz`, `/claude-api` | missing | reference skills that come with Claude Code |
| `/ship`, `/steward` | missing | |

Commands of fdx alone: `/files`, `/findings`, `/todos`, `/trust`.

Not for fdx: `/access`, `/advisor`, `/artifact-capabilities`,
`/artifact-diagramming`, `/artifacts`, `/auto-mode-setup`, `/autofix-pr`,
`/big-bets`, `/buddy`, `/chrome`, `/claude-approvals`, `/claude-in-chrome`,
`/design`, `/design-sync`, `/desktop`, `/eval-builder`, `/fast`,
`/install-github-app`, `/install-slack-app`, `/mobile`,
`/motion`, `/passes`, `/privacy-settings`, `/project`, `/radio`,
`/rate-limit-options`, `/remote-control`, `/remote-env`, `/schedule`,
`/setup-bedrock`, `/setup-vertex`, `/slides`, `/stickers`, `/tags`,
`/teleport`, `/ultrareview`, `/upgrade`, `/usage-credits`, `/voice`,
`/web-setup`, `/whiteboard` (accounts, claude.ai, cloud sessions or Anthropic's
apps); `/pr-comments`, `/ultraplan` (removed in Claude Code). Keys for providers
are set with `fdx auth`.

## Command line

| Call | Status | Difference, and proof |
| --- | --- | --- |
| `claude` | same | `fdx` opens a conversation (golden 02, `tests/pty_start.py`) |
| `claude "query"` | same | `tests/pty_command_line.py`; an existing folder as argument is the project, `--` in front makes it a prompt |
| `claude -p "query"`, also from a pipe | same | `test_headless` |
| `claude -c`, `-c -p` | same | `test_print_run.py` |
| `claude -r ID "query"` | same | id, UUID or exact name, with a prompt; `tests/pty_command_line.py` |
| `claude update` | same | `fdx update`, `test_update` |
| `claude install` | not for fdx | the install script does it |
| `claude agents` | partly | prints the list of sessions, with `--json`; the view is `fdx` itself |
| `claude attach`, `logs`, `stop`, `respawn` | partly | `fdx session attach`, `logs`, `stop`, `restart` |
| `claude rm` | missing | |
| `claude purge` | partly | `fdx purge`, same options; it keeps a no to a folder, answers about MCP servers and `mcp add -s local`, and what a running session uses; `test_purge` in `pty_past_conversations.py` |
| `claude auth login`, `logout`, `status` | partly | `fdx auth login`, `logout`, `status`, for any provider, as in OnlyBash (`test_auth`, `test_chatgpt_login.py`) |
| `claude mcp list`, `get`, `reset-project-choices` | partly | `list` and `get` read the configuration and do not connect; `src/mcp_cli.c`, `tests/pty_mcp_json.py` |
| `claude mcp add`, `add-json`, `remove` | same | `--scope`, `--transport`, `--env`, `--header`, `--client-id`, `--client-secret`, `--callback-port`; `mcp_from_the_shell`, `mcp_client_id` |
| `claude mcp login`, `logout` | same | also `--no-browser` and pasting the answer; `mcp_login`, `docs/evidence/card-386` |
| `claude doctor` | same | `fdx doctor` prints what `/doctor` does and changes nothing; exit code 0 also with problems, as the page names none |
| `claude import` | missing | |
| `claude plugin` | partly | `install`, `uninstall`, `enable`, `disable`, `update`, `list`, `details`, `validate`, `marketplace` (`test_plugin_store.py`); no `init`, `configure`, `prune`, `eval`, `tag`, `test`, no `npm` source, no `dependencies`, no automatic updates |
| `claude daemon ...` | not for fdx | there is no supervisor process; `fdx runtime info` |
| `claude auto-mode ...` | missing | |
| `gateway`, `remote-control`, `self-hosted-agent-proxy`, `self-hosted-runner`, `ultrareview` | not for fdx | Anthropic's services |

An option marked missing, and one that does not exist, ends `fdx` with exit code 2
before anything starts; those that restrict a run say so (`src/cli.c`, `test_cli`).
[cli-reference.md](cli-reference.md) describes the options that fdx has.

| Option | Status | Difference, and proof |
| --- | --- | --- |
| `--print`, `-p` | same | `test_headless`, `test_print_run.py` |
| Skills and commands as a prompt of `-p` | same | a skill or a file of `commands/`, `/compact`, `/context`, `/cost`, `/model`, `/effort`, `/config key=value`, `/mcp`, `/output-style`, `/rename`; an unknown name goes to the model with a note; `test_print_run.py` commands |
| `slash_commands`, `skills`, `agents` in the `init` line | same | `test_print_run.py` commands |
| `--output-format`, `--input-format` | partly | see [Output of -p](#output-of--p) |
| `--max-turns` | same: the model's answers to one message | `test_run_options.py` |
| `--allowedTools`, `--disallowedTools`, `--allowed-tools`, `--disallowed-tools` | same | the rule forms are [below](#permission-modes-and-rules); a rule fdx does not understand is named on stderr; `test_headless` |
| `--permission-mode` | same | all six modes and `manual`, also with `fdx -p` (`tests/test_print_mode.py`) |
| `--dangerously-skip-permissions` | partly | destructive commands still ask; meant so |
| `--continue`, `--resume` | partly | an id is found from any folder, a name in the worktrees of the repository; the path of a transcript only in a build without SQLite, where a conversation has its own file; `tests/pty_resume_anywhere.py`, `pty_past_conversations.py`, `test_print_run.py`, `tests/pty_command_line.py` |
| `--session-id` | partly | a UUID is accepted, but goes by its first 8 hex digits, which is the id fdx prints; the id of a saved conversation continues it |
| `--version`, `-v` | same | `test_headless` |
| `--model`, `--name` | same | short names as with `/model`; `tests/pty_command_line.py`, `test_model_discovery` |
| `--verbose` | partly | whole tool calls on the screen; with `-p` accepted, `stream-json` needs no more, elsewhere a note says that it changes nothing |
| `--debug`, `--debug-file`, `DEBUG=1`, `CLAUDE_CODE_DEBUG_LOG_LEVEL`, `CLAUDE_CODE_DEBUG_LOGS_DIR` | same | `test_run_options.py` debug. The file is `~/.fdx/debug/<session>.txt`; the words of a filter are `mcp`, `hooks`, `api`, `startup`, and what else a line begins with |
| `--add-dir` | partly | files only: skills, commands and agents of the folder are not loaded; `test_added_folder` |
| `--settings`, `--setting-sources`, `--mcp-config`, `--strict-mcp-config` | same | `test_run_options.py`; what the user's own files forbid holds although they are left out |
| `--system-prompt`, `--system-prompt-file`, `--append-system-prompt`, `--append-system-prompt-file`, `--system-prompt-snapshot` | same | `test_run_options.py`, `pty_command_line.py` |
| `--append-subagent-system-prompt`, `--append-subagent-system-prompt-file`, `--exclude-dynamic-system-prompt-sections` | missing | |
| `--tools`, `--disable-slash-commands`, `--bare` | same | `test_run_options.py` |
| `--safe-mode`, `CLAUDE_CODE_SAFE_MODE` | same | `test_run_options.py` safe_mode. The page leaves open what counts with `--mcp-config`, `--agents`, `--plugin-dir`: fdx leaves them out and says so. Of managed settings the rules, hooks (also of the plugins they turn on) and the status line stay: `test_managed_run.py` safe_mode |
| `--restricted` | missing | |
| `--json-schema`, `--max-budget-usd` | partly | `test_print_mode.py` schema, budget; no `pattern` and other keywords fdx cannot check; a budget needs a known price |
| `--fallback-model`, `--no-session-persistence` | same | `test_print_mode.py` fallback, not_saved; the chain does not cover compaction |
| `--include-partial-messages` | partly | text, not the input of tools (`test_print_mode.py` partial) |
| `--include-hook-events` | partly | `test_print_run.py` told; the lines of `SessionStart` come after `system`/`init`, not before |
| `--replay-user-messages`, `--forward-subagent-text` | same | `test_print_run.py` told |
| `--prompt-suggestions` | missing | |
| `--permission-prompt-tool` | same | `test_print_run.py` host |
| `--permission-prompts` | same | `test_print_run.py` host, `test_cli` |
| `--effort` | partly | `ultracode` works as `xhigh`, with a warning (`test_thinking.py` order_of_levels) |
| `--agent`, `--agents` | same | `test_own_agents.py`, `test_agents` |
| `--fork-session` | same | `tests/pty_command_line.py`, `pty_branch_fork` |
| `--worktree` | same | `test_print_mode.py` worktree_option, worktree_of_a_change, worktree_hook, `test_worktree`, captures [380](../evidence/card-380/README.md), [R6](../evidence/card-R6/README.md) |
| `--tmux` | missing | |
| `--bg`, `--background`, `--exec` | missing | `fdx session spawn` starts a session in the background |
| `--allow-dangerously-skip-permissions` | missing | |
| `--autocompact` | same | `pty_context` |
| `--ax-screen-reader` | missing | |
| `--init`, `--init-only`, `--maintenance` | same | `hooks_events.py` setup, init_only |
| `--from-pr`, `--ide`, `--teammate-mode` | missing | |
| `--plugin-dir` | partly | folders, no `.zip`; [Plugins](plugins.md), `test_plugin_parts.py` |
| `--plugin-url` | missing | |
| `--betas` | missing | |
| `--advisor`, `--allow-account-switch`, `--channels`, `--chrome`, `--no-chrome`, `--cloud`, `--correlation-id`, `--dangerously-load-development-channels`, `--desktop`, `--environment`, `--metadata`, `--ref`, `--remote`, `--remote-control`, `--remote-control-session-name-prefix`, `--teleport`, `--enable-auto-mode` | not for fdx | Anthropic's services, or removed |

## Output of -p

| Feature | Status | Difference, and proof |
| --- | --- | --- |
| `text` | same | `test_headless` |
| `json`: `result`, `session_id`, `is_error`, `subtype`, `num_turns` | same | `emit_result()` in `src/headless.c` |
| `json`: usage and cost | partly | tokens as reported, cost at list or `modelPricing` prices, `null` when not known; the cost of earlier runs is not carried over by `--resume` (`test_print_mode.py` usage) |
| `stream-json`: `system`/`init` | partly | real model, tools and MCP servers (`test_print_mode.py` init); no agents, skills, slash commands or plugins |
| `stream-json`: messages with tool calls and results | same | text, thinking, `tool_use` and `tool_result` blocks as they happen, of subagents too (`src/headless.c`, `test_print_mode.py`, `test_print_run.py` told) |
| `stream-json`: `system`/`permission_denied` | same | the main agent and subagents (`test_print_run.py` host) |
| `stream-json`: `permission_denials`, `uuid`, `duration_ms` | same | `emit_result()` in `src/headless.c` |
| `stream-json` as input | partly | user messages with text and pictures (`test_print_run.py` told); no documents, no control requests |
| Slash commands and skills in the prompt | missing | run: `/cost` goes to the model as text |
| MCP, resume and compaction with `-p` | partly | walked through in card 353 (`docs/evidence/card-353`); a resumed conversation forgets that it was compacted |
| Time limit | same | a turn takes as long as it needs; only one from which nothing at all is heard for 15 minutes ends. `FDX_PRINT_TIMEOUT_MS` sets a limit (`timeout_ms()` in `src/headless.c`) |

## Tools

| Tool | Status | Difference, and proof |
| --- | --- | --- |
| `Read` | partly | a file outside the project asks, or needs a rule (`test_print_mode.py` outside); the answer "always" is for that file, not for its folder; pictures, PDF files with `pages`, notebooks; `test_media`, `docs/evidence/card-375`. A picture over 3.75 MB is refused with a hint, not made smaller; a longer text file is cut at 256 KB (`MAX_READ_SIZE` in `src/agent/tools.c`), a notebook refused from 60 KB of cells on; no `allow_large` |
| `Write`, `Edit` | same | outside the project they ask (`test_print_mode.py` outside); `test_tools_exec` |
| `NotebookEdit` | same | `test_notebook` |
| `Bash` | partly | background commands run with `/bin/sh` (`src/engine/procmgr.c`); `tests/test_tools_exec.c`, `tests/test_print_mode.py` |
| `Glob` | partly | passes over `node_modules`, `build`, `dist` and the like (`src/util.c`); `CLAUDE_CODE_GLOB_NO_IGNORE` and `CLAUDE_CODE_GLOB_HIDDEN` have no effect |
| `Grep` | same | with ripgrep when it is installed, else a search of its own (`src/agent/grep.c`); `test_tools_exec` |
| `WebFetch` | partly | the small fast model answers `prompt` from the page, 100,000 characters at a time with `offset`; the page is marked as a stranger's text; 15 minutes in memory, one deadline of 5 minutes. No subagent `web-fetch`, no safety check of the host name at Anthropic, no PDF or picture; `tests/test_webtools.py` |
| `WebSearch` | partly | Anthropic's search with the provider `anthropic` at its own address; elsewhere a search address of your own ([guide](../searxng-user-guide.md)), and without one the tool is not offered; `allowed_domains`, `blocked_domains`, the limit for a session with its refill; `tests/test_webtools.py` |
| `Agent` | partly | own agents, Explore, Plan, general-purpose and seven roles; `model` and `effort` for one call; no `isolation` for one; its result is collected with `TaskOutput` (`test_own_agents.py`, `tests/test_agent_messages.py`, `test_subagents`) |
| `TaskStop` | partly | subagents; a background command has `KillShell` |
| `SendMessage`, `ListAgents` | partly | the subagents of the session, also after `--resume`; a subagent cannot write to the main conversation; other sessions have `LocalFDXSession` and `RemoteFDXSession`; `tests/test_agent_messages.py` |
| `AskUserQuestion` | same | `test_agent_loop`, [captures](../evidence/card-389/README.md) |
| `ExitPlanMode` | same | golden 32, `test_plan_mode`, `test_agent_loop` |
| `EnterPlanMode` | same | asks you, then plan mode is on; not with `fdx -p` and not for subagents; `tests/pty_tasks.py`, [captures](../evidence/card-382/README.md) |
| `TodoWrite` | same | with `CLAUDE_CODE_ENABLE_TASKS=0`, in place of the four Task tools and on the same list; `tests/pty_tasks.py` |
| `TaskCreate`, `TaskGet`, `TaskList`, `TaskUpdate` | partly | offered on every model, as in background sessions of Claude Code, so `CLAUDE_CODE_ENABLE_TODO_TOOLS` is not needed; no shared list (`CLAUDE_CODE_TASK_LIST_ID`); `test_tasks`, `tests/pty_tasks.py` |
| `Skill` | same | the list, the body on use, the rules (`test_agent_loop`, [captures](../evidence/card-367/README.md)) |
| `EnterWorktree`, `ExitWorktree` | partly | the settings stay those of the folder the session was started in; the conversation stays listed there; only the main conversation has them; `test_print_mode.py` worktree_tools, worktree_rules |
| `CronCreate`, `CronList`, `CronDelete`, `ScheduleWakeup` | same | `test_schedule`, `pty_schedule`; no `.claude/scheduled_tasks.json` |
| `Monitor` | partly | `test_background`, `pty_schedule`; no WebSocket source; in `fdx -p` the lines come only while the turn runs |
| `ToolSearch`, `WaitForMcpServers` | same | `ToolSearch` also waits for a server that still connects; `WaitForMcpServers` is there while tool search is off and a server connects (`test_tool_search.py`, `pty_mcp_json.py` wait_for_servers) |
| `ListMcpResourcesTool`, `ReadMcpResourceTool` | partly | text only: an image or other data is named, not shown; `test_mcp_resources` |
| `LSP`, `Workflow`, `REPL`, `PushNotification` | missing | |
| `ReportFindings` | missing | fdx keeps findings of its own reviews: `/findings` |
| `TaskOutput` | same | removed in Claude Code; fdx collects subagents with it |
| `PowerShell` | not for fdx | Windows |
| `Artifact`, `CodeHost`, `EndConversation`, `ListConnectors`, `ListPlugins`, `ListSkills`, `McpEvents`, `ReadNotifications`, `RemoteTrigger`, `SearchMcpRegistry`, `SearchPlugins`, `SearchSkills`, `SendFeedback`, `SendUserFile`, `ShareOnboardingGuide`, `SubagentHandback`, `SuggestConnectors`, `SuggestPluginInstall`, `SuggestSkills` | not for fdx | claude.ai, cloud sessions, or removed |

Tools of fdx alone: `LS`, `BashOutput`, `KillShell`, `LocalFDXSession`, `RemoteFDXSession`.

## Hooks

All of it, with the differences: [hooks-reference.md](hooks-reference.md).

| Feature | Status | Difference, and proof |
| --- | --- | --- |
| `SessionStart`, `InstructionsLoaded`, `UserPromptSubmit`, `UserPromptExpansion`, `PreSkillShellCommand`, `PreToolUse`, `PermissionRequest`, `PostToolUse`, `PostToolUseFailure`, `PostToolBatch`, `Notification`, `SubagentStart`, `SubagentStop`, `Stop`, `StopFailure`, `Interrupt`, `PreCompact`, `PostCompact`, `PreModelSwitch`, `PostModelSwitch`, `FileChanged`, `DirectoryAdded`, `TaskCreated`, `TaskCompleted`, `SessionEnd` | partly | some fields are empty or have other values, named in the reference; `tests/hooks_events.py` |
| `Setup`, `CwdChanged`, `MessageDisplay` | same | `hooks_events.py` setup, init_only, cwd_changed, message_display, [captures](../evidence/card-R7/README.md); `-p` replaces the text only in the format `text` |
| `ConfigChange` | partly | it tells of the change; there is no reload that it could stop; `hooks_events.py` config_change |
| `PermissionDenied` | same | `hooks_events.py` permission_denied, `pty_auto_mode.py` denied_hook |
| `WorktreeCreate`, `WorktreeRemove` | same | no `session_id` in the input of `--worktree`, where there is no session yet; `test_print_mode.py` worktree_hook, worktree_hook_tools, `test_worktree` |
| `TeammateIdle` | missing | accepted and listed, never happens: the reason is in the reference |
| `Elicitation`, `ElicitationResult` | same | `test_tool_search.py` questions, `pty_mcp_json.py` answer_hook |
| Matchers, exit codes, JSON answers, `if`, `async`, `onFailure` | same | `tests/hooks_events.py`, `test_hooks` |
| Type `command` | same | `test_hooks` |
| Types `http`, `mcp_tool`, `prompt`, `agent` | partly | without a `model` the last two use Haiku at Anthropic's own address or as set, elsewhere the model of the session; `tests/hooks_events.py` |
| Hooks in skills and subagents | same | a skill's from its use to `/clear`, `once` too; an agent's while it works; `test_hooks`, `tests/test_skill_scope.py`, `tests/pty_skills.py` |
| Hooks of a project only after trust | same | trust from before it covered hooks asks once more; `test_trust`, `tests/hooks_events.py` |

## Permission modes and rules

| Feature | Status | Difference, and proof |
| --- | --- | --- |
| `default`/`manual`, `acceptEdits`, `plan`, `dontAsk` | same | `ux_mode_ipc_name()` in `src/ux.c`, `test_permissions`, `test_plan_mode` |
| The mode while no terminal has the session open | same | the session answers by it; what only a person can answer waits for one; `test_engine_ipc` |
| `auto` | partly | a model decides what no rule covers ([auto mode](auto-mode.md)). Stricter: destructive commands, protected files and a new host in the sandbox ask a person; instruction files can forbid, not permit. Missing: the review of what a subagent did, the countdown at a question, "Recently blocked" and the tab in `/permissions`, `fdx auto-mode`, the review by the server. Not the default mode until it has been tried with a real model; `test_classifier`, `tests/pty_auto_mode.py`, [captures](../evidence/auto-mode/README.md) |
| `bypassPermissions` | partly | destructive commands still ask; meant so |
| Order: deny, ask, allow | same | `test_permissions` |
| `Tool`, `*`, `mcp__server__*` | same | `test_permissions` |
| `Bash(npm run *)`, `Bash(npm run:*)`, `Bash(* --version)` | same | `test_permissions`; run with the rule functions of the program |
| Wrappers before a command (`timeout`, `sudo`, `xargs`, ...), exec wrappers and `find` actions | same | `test_permissions`; deny and ask also see `find -exec`, `eval` and every option of `xargs`, which the documentation leaves open. As documented not `/bin/rm`, `sh -c`, `npx`, `docker exec` |
| `Read(...)`, `Edit(...)` with `//`, `~/`, `/` and `**` | same | `file_tool_path()` in `src/permissions.c`; run as above; outside the project and through links: `test_print_mode.py` outside. Stricter: fdx's own keys, credentials and settings stay closed there |
| `WebFetch(...)`, `WebSearch`, `mcp__server`, `Agent(...)`, `Skill(...)`, `Cd(...)`, `Tool(param:value)` | partly | a bare `deny` of a built-in tool refuses its calls, but the model still sees the tool; `test_permissions`, `test_agent_loop`, `docs/evidence/card-373` |
| Rules by scope: person, project, local, command line, managed | partly | `test_permissions`, `test_managed` |
| "Yes, and don't ask again", a comment with the answer | same | goldens 10, 10b and 10c |
| Protected paths (`.git`, settings, shell start files) | same | `component_protected()` in `src/permissions.c` |
| Working folders outside the project | same | `test_added_folder`, `test_added_folders` |
| Sandbox for commands | partly | bubblewrap and `sandbox-exec` (this one not tried on a Mac). The network goes through a proxy in fdx (`allowedDomains`, `deniedDomains`, a question for other hosts). Stricter: auto and plan mode ask about a host, a name that leads into a private network is refused like one that leads to loopback, all of `.claude` is read-only, a bare `Bash` ask rule still asks with auto-allow, no `/tmp/claude` and `~/.npm/_logs`; `tests/test_sandbox.c` |
| Trust of a folder | same | goldens 42 and 43, `test_trust` |
| `-p` in a folder never trusted | same | documented (permissions page, "What runs before you trust a folder"): hooks, `env`, `.mcp.json`, `allowed-tools` of skills are used, `allow` rules and added folders are not. Stricter in fdx: a no to the folder is kept and closes it, `--bare` leaves out `env` too, and `acceptEdits` from a project's settings or agent does not count; `test_unknown_project.py` |

## MCP

| Feature | Status | Difference, and proof |
| --- | --- | --- |
| Servers over stdio, called by the model | same | `test_mcp`, goldens 43 to 45 |
| HTTP (`http`, `streamable-http`), SSE | partly | `test_http_transports`, `test_http_failures`, `docs/evidence/card-371`; one call at a time for each server |
| WebSocket | missing | named as not supported by `/mcp` and `fdx mcp list` |
| Approval of a project's servers | partly | each server of `.mcp.json`, and each remote one of `.fdx`, is asked about: `tests/pty_mcp_json.py`, `test_http_approval`, `docs/evidence/card-371`; the question names a private address, which the documentation does not mention; commands in `.fdx`, a place that only fdx has, run once the folder is trusted |
| `-p` loads a project's servers without asking | same | documented (mcp page, "Project scope"): "In `claude -p` runs … Claude Code can't show that prompt: it loads project-scoped servers without asking"; each one without a yes is named on stderr. In a folder never trusted no variable that looks like a secret is filled in for a remote one, which the documentation says of credential variables only; after a no to the folder none starts; `test_remote_server`, `test_mcpjson_print` |
| OAuth | partly | discovery, registration, PKCE, `state`, issuer, renewal, `oauth` object; no Client ID Metadata Document (fdx has no public page for one), and no compatibility mode that turns the issuer check off; `mcp_login`, `server_with_sign_in` |
| `headersHelper` | same | `headers_helper` |
| Scopes: local, project (`.mcp.json`), person | same | `local` is `projects["<path>"].mcpServers` in the person's file, `test_own_local_scope`; the settings files of fdx have servers too; `tests/pty_mcp_json.py` |
| `${VAR}` in the configuration | same | `test_variables`, `test_mcpjson_variables`; the names withheld from remote servers: `mcp-reference.md`, 1.3; fdx also says which |
| Enabling and disabling a server | partly | `/mcp disable` and `enable`; kept in the project's `.fdx/settings.local.json`, not in `~/.claude.json` |
| Prompts as commands | partly | `/server:prompt (MCP)` in the menu and `/mcp__server__prompt`, `mcp_in_the_prompt`; the last argument takes the rest of the line; with `-p` a prompt is plain text |
| Resources, `@server:resource` | same | `mcp_in_the_prompt`, `test_read_resource`; plain text with `-p` |
| Reconnecting by itself; `/mcp reconnect all` | same | five tries in the background, then now and then for a day (`-p`: half an hour); the next call also connects anew; `test_comes_back`, `test_http_session_lost`, `pty_mcp_json.py` reconnect_all |
| Folders for a server that asks (`roots/list`) | same | the project and the added folders; none for a server that `-p` starts without a yes; later changes are not announced; `test_roots` |
| Handshake with revision 2025-11-25 | partly | older answers are accepted; a stream that ends early is fetched on (`test_goes_on`); no tasks, no icons |
| Changed lists of tools, prompts and resources (`list_changed`) | same | fetched before the next request to the model, with `-p` only the tools; `test_changed_lists` |
| Elicitation (questions of a server) | partly | a form with the fields of the server, or a link that opens after a yes; only `http://` and `https://` links are opened and others declined, because any other kind lets a server start another program on your machine; cancelled with `-p` unless a hook answers; `pty_mcp_json.py` form, form_no, link, `test_form` |
| A call of more than two minutes goes on in the background (`CLAUDE_CODE_MCP_AUTO_BACKGROUND_MS`) | same | listed by `/tasks` like a command; not with `-p`, not in subagents; `pty_mcp_json.py` long_call |
| `CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT`, `timeout` in the entry of a server | same | `test_tool_search.py` idle |
| The row of a call: server and tool, calls in a row as `Called <server> N times`, each with its input under `Ctrl+O` | partly | the calls of one reply are counted together, those of the next reply get a new row; `test_tool_search.py rows` |
| Pictures in a result (PNG, JPEG, GIF, WebP) | same | the model sees them, and gets the path of a private file with the bytes; not kept with `--no-session-persistence`; 20 pictures and 15 MB a result, 3.75 MB a picture; `test_tool_search.py pictures`, `test_media` |
| Limits: `MCP_TIMEOUT`, `MCP_TOOL_TIMEOUT`, `MAX_MCP_OUTPUT_TOKENS` | partly | a longer result is cut, not saved to a file: at 50,000 characters, or at `MAX_MCP_OUTPUT_TOKENS` times four |
| Tool search | same | done by fdx, for every provider; loading a tool costs the prompt cache once, as the request changes (`test_tool_search.py`) |
| Protocol revision 2026-07-28 (`MCP_PROTOCOL_NEGOTIATION`, `MCP_SDK_GENERATION`) | partly | asked first, else the handshake of before; tools, questions (`input_required`), changed lists (`subscriptions/listen`), `x-mcp-header`: `test_modern_stdio`, `test_modern_http`, `test_older_servers`. Not done: `resourceSubscriptions`, `ttlMs` of lists, tasks. `v1` only stops the question; it does not weaken sign-in checks (stricter) |
| MCP tasks, channels, skills from servers, the program itself as a server | missing | |
| Connectors of claude.ai | not for fdx | |

## Subagents

| Feature | Status | Difference, and proof |
| --- | --- | --- |
| Files in `.claude/agents/`, `~/.claude/agents/`, `--agents` | same | also `.fdx/agents`; [Subagents](subagents.md), `test_agents`, `test_own_agents.py` |
| Fields `name`, `description`, `tools`, `disallowedTools`, `model`, `permissionMode`, `maxTurns`, `autoCompactWindow`, `skills`, `mcpServers`, `hooks`, `memory`, `background`, `omitClaudeMd`, `effort`, `isolation`, `color`, `initialPrompt`, `experimental` | partly | without effect, and said so: `autoCompactWindow`, `memory`, `experimental`, servers defined in `mcpServers`; every subagent runs in the background; [captures](../evidence/card-368/README.md) |
| Built-in agents Explore, Plan, general-purpose | same | and planner, researcher, architect, coder, tester, debugger, reviewer |
| Running in the background, result later | same | `test_subagents` |
| Rows of the subagents below the prompt | same | `main` and one for each, as a tree; time and tokens; a failed or stopped one stays for 30 seconds; at most six rows, then `+N more`; `tests/pty_keys.py` agent_rows |
| Nested subagents | same | three levels, `CLAUDE_CODE_MAX_SUBAGENT_SPAWN_DEPTH`; golden 46, `tests/test_agent_messages.py` |
| Limit of 64 (32) subagents at once, `CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS` | same | `tests/test_agent_messages.py` limits |
| Order of the model: call, file, `CLAUDE_CODE_SUBAGENT_MODEL`, agent above; `CLAUDE_CODE_SUBAGENT_MODEL_FORCE` | same | `tests/test_agent_messages.py` model_and_effort |
| Going on with a finished subagent | same | `SendMessage`; one that you stopped refuses; `test_subagents`, `tests/test_agent_messages.py` |
| Watching, messaging, stopping | same | goldens 47 to 55 |
| Agent teams | missing | |

## Skills and custom commands

| Feature | Status | Difference, and proof |
| --- | --- | --- |
| `SKILL.md` and command files | partly | `.claude`, `~/.claude`, `.fdx` and `~/.config/fdx`, commands in subfolders too; also from the folders above up to the repository root, and from one below once a file there is used, as `/folder:name` when the name is taken (`test_skills`, `tests/test_skill_scope.py`); not from added folders outside the project |
| The model knows names and descriptions | partly | 1% of the context window, as documented; beyond it the last descriptions go first, not the least used (`test_agent_loop`) |
| `name`, `description`, `argument-hint`, `arguments`, `user-invocable` | same | `test_skills` |
| `disable-model-invocation`, `allowed-tools`, `disallowed-tools` | partly | a `/name` in the middle of a message does not let the model run a skill that is only for the user |
| `when_to_use`, `model`, `context`, `agent`, `background`, `paths` | same | `test_skills`, `test_agent_loop`, `test_own_agents.py` |
| `effort` | same | `test_thinking.py` commands_hooks_and_skills |
| `hooks` | same | see Hooks; `tests/test_skill_scope.py` |
| `shell: powershell` | missing | named as without effect where the skill is used and in `/skills` |
| `metadata`, `license`, `compatibility` | same | information only |
| `$ARGUMENTS`, `$ARGUMENTS[N]`, `$N`, `$name` | same | `test_skills` |
| `${CLAUDE_SESSION_ID}`, `${CLAUDE_SKILL_DIR}`, `${CLAUDE_PROJECT_DIR}` | same | `test_skills` |
| `${CLAUDE_EFFORT}` | same | `test_thinking.py` commands_hooks_and_skills |
| `${CLAUDE_PLUGIN_ROOT}`, `${CLAUDE_PLUGIN_DATA}` | same | the data folder is below `~/.config/fdx/plugins` |
| `` !`command` `` | same | follows the permission rules; what would ask does not run (`test_agent_loop`) |
| Skills that come with the program | missing | |

## Memory

| Feature | Status | Difference, and proof |
| --- | --- | --- |
| `CLAUDE.md`, `.claude/CLAUDE.md`, `CLAUDE.local.md` from the top down to the project | same | `load_dir()` in `src/agent/memory.c`, `tests/test_memory.c` |
| `~/.claude/CLAUDE.md`, `~/.claude/rules/`, `CLAUDE_CONFIG_DIR` | same | `~/.config/fdx/AGENTS.md` or `CLAUDE.md` comes behind them |
| `AGENTS.md` and `.claude/AGENTS.md` when there is no `CLAUDE.md` | same | also the setting `instructionFiles`, in a settings file only, not in `/config` |
| `CLAUDE.md` in folders below, when files there are used | same | `memory_used()`; the 40,000 characters of a file do not grow with the context window |
| `@path` imports, four deep, not in code | same | |
| The question about imports from outside the project | same | asked for a trusted folder; `fdx trust revoke` forgets the answer |
| `.claude/rules/` with `paths` | same | `memory_glob()` |
| `claudeMdExcludes` | same | those of a project count when it is trusted |
| `CLAUDE_CODE_ADDITIONAL_DIRECTORIES_CLAUDE_MD`, `CLAUDE_CODE_DISABLE_CLAUDE_MDS` | missing | the second one turns auto memory off, and nothing else |
| Warning in `/status` about large files | partly | in `/memory`, for each file |
| Auto memory: `MEMORY.md` and one file for each memory, 200 lines or 25 KB of the index at the start, saved without a question | partly | fdx keeps its own under `~/.local/state/fdx/memory/`, reads those of Claude Code and never writes them. Only in a trusted folder, not for subagents, nothing is saved unless the model does it in its turn. Refuses text that looks like a password or key. `src/agent/automem.c`, `tests/test_automem.c`, `tests/pty_automem.py` |
| Memory for the whole organization | missing | |

A `#` at the start of a message is fdx's own: a note for the session.

## Keyboard

| Key | Status | Difference, and proof |
| --- | --- | --- |
| Ctrl+C, Ctrl+D | partly | interrupt, clear, leave; the last Ctrl+C ends the session, Ctrl+D twice leaves it running (`dispatch_conversation()` in `src/app.c`) |
| Ctrl+L, Ctrl+O, Ctrl+R, Ctrl+S, Ctrl+Z | same | `dispatch_conversation()` in `src/app.c`, `tests/pty_suspend.py` |
| Ctrl+G | same | the prompt in the editor, in the hub too; `tests/pty_keys.py` editor |
| Ctrl+B | same | the running command, or the wait for an agent, goes to the background and the turn goes on; `tests/pty_keys.py` background_command, background_wait. The model hears of the end of a command as well, `test_background` |
| Ctrl+T | same | the task list, up to five of them, `/todos` shows all; the board of agents is `/tasks`, then `a`; `tests/pty_tasks.py` |
| Ctrl+V for an image | partly | with `wl-paste`, `xclip` or `osascript`, else it names the package; in a session, not yet in the agents view; `docs/evidence/card-375` (macOS and Wayland not run) |
| Ctrl+X Ctrl+E | same | `src/keymap.c`, `test_keymap` |
| Ctrl+X Ctrl+K, Ctrl+X Ctrl+S, Ctrl+Enter, Ctrl+X Enter | same | `tests/pty_keys.py` kill_agents, send_now; Ctrl+Enter needs a terminal that reports it, fdx asks for that (`src/term.c`) |
| ← on an empty prompt | same | opens the agents view, with a second press after a deletion or a walk through the history; → does the same; the footer counts the sessions that wait for an answer; `tests/pty_start.py` a_session_needs_an_answer |
| Esc, Esc Esc | same | `test_rewind`; what was shown of an interrupted answer stays in the conversation: `pty_daily_use.py` interrupted_answer |
| Shift+Tab | same | manual, accept edits, plan, auto (`MODE_CYCLE` in `src/ux.c`) |
| Alt+P | same | model picker |
| Alt+T, Shift+Up, Shift+Down, Ctrl+X `=` and `-` (thinking, effort) | same | `tests/pty_thinking.py` keys |
| Alt+O (fast mode) | not for fdx | |
| Tab, arrows, Ctrl+P, Ctrl+N | same | `dispatch_conversation()` in `src/app.c` |
| Ctrl+A, Ctrl+E, Ctrl+K, Ctrl+U, Ctrl+W, Ctrl+Y, Alt+Y, Alt+B, Alt+F, Alt+D, Ctrl+_ | same | `dispatch_conversation()` in `src/app.c`, `test_input` |
| New line: `\` Enter, Ctrl+J, Alt+Enter, Shift+Enter | same | golden 19 |
| `/`, `!`, `@`, `:`, `?` at the start | same | goldens 11, 12, 14, 30 |
| Transcript: `?`, `{`, `}`, `[`, `v`, `q` | same | `src/app.c` |
| Vim mode | partly | motions, counts, `d`, `c`, `y`, text objects, registers, `.`, visual mode; not compared key by key (`vim_line_bounds()` in `src/input.c`, `test_input`) |
| `keybindings.json` | partly | contexts, chords, `null`, `command:<name>`, read again when it changes, warnings in the log; `test_keymap`, `tests/pty_keys.py` file. Actions for things fdx does not have (fast mode, voice, panes, the footer, the diff panel) are named in the log and leave the key as it is. In the model picker letters filter, so Ctrl+S and not `s` is for this session only. No cursor in the conversation without a selection: Alt+V begins one |
| Voice | not for fdx | |

## Settings

Places: fdx reads `~/.claude/settings.json`, `.claude/settings.json` and
`.claude/settings.local.json`, each just before its own file of the same scope,
which wins (`config_settings_files()` in `src/config.c`). The managed settings come
last (`src/managed.c`). `/doctor` names the keys without effect.

| Setting | Status | Difference, and proof |
| --- | --- | --- |
| `permissions.allow`, `.ask`, `.deny`, `.defaultMode` | same | `settings_apply_obj()` in `src/config.c`; the rules are [above](#permission-modes-and-rules) |
| `disableBundledSkills`, `CLAUDE_CODE_DISABLE_BUNDLED_SKILLS` | same | `pty_bundled_skills`, `test_skills` |
| `disableSkillShellExecution`, `skillListingBudgetFraction`, `skillListingMaxDescChars` | same | `test_agent_loop` |
| `permissions.disableBypassPermissionsMode` | same | also in a project's settings; `test_headless` |
| `env` | same | `settings_apply_obj()` in `src/config.c` |
| `hooks`, `disableAllHooks`, `allowedHttpHookUrls`, `httpHookAllowedEnvVars` | partly | also from the settings files of Claude Code (`config_settings_files()` in `src/config.c`) |
| `model` | partly | in a file of Claude Code only when the provider is `anthropic`; not `opusplan`; `[1m]` only where the model has that window anyway, so not for Opus and Sonnet 4.6 |
| `theme` | partly | also `auto`; own themes stand in the settings (`themes`), no files in `~/.claude/themes` and no `custom:` |
| `syntaxHighlightingDisabled`, `CLAUDE_CODE_SYNTAX_HIGHLIGHT` | same | Ctrl+T in `/theme`; the variable counts for diffs; `test_conversation` syntax |
| `statusLine` | same | with `padding`, `refreshInterval`, `hideVimModeIndicator`; `config_status_load()`, `tests/test_statusline.c`, `docs/evidence/card-378` |
| `permissions.additionalDirectories` | partly | read when a session starts, not again while it runs; `test_added_folder_of_a_project` |
| `disableAutoMode`, `permissions.denyInsteadOfPrompting`, `permissions.blockReadsOutsideWorkingDirectories`, `permissions.blockWritesOutsideWorkingDirectories` | partly | added folders count as working directories; a refusal in place of a question needs an open interface; `tests/test_print_mode.py`, `tests/pty_daily_use.py` |
| `allowedMcpServers`, `deniedMcpServers` | partly | no variables in the entries; `serverUrl` with the documented patterns; `test_server_lists`, `test_url_patterns` |
| `skillOverrides` | same | a project nobody trusted cannot show what you hid; `test_config`, `tests/test_skill_scope.py` |
| `sandbox` | partly | see the README; not followed: `network.tlsTerminate`, `network.allowMachLookup` (macOS leaves these lookups open), `enableWeakerNetworkIsolation`, the command parameter `allowed_domains` of auto mode, `credentials` with `"mask"` (taken for `"deny"`), `filesystem.ask` (closed), `ignoreViolations`; `tests/test_sandbox.c` |
| `availableModels`, `availableModelsMatch`, `deniedModels`, `enforceAvailableModels` | missing | named with a warning when set (`UNREAD` in `src/config.c`) |
| `disabledMcpjsonServers` | same | from any settings file; `test_mcp` |
| `enableAllProjectMcpServers`, `enabledMcpjsonServers` | same | from your own settings only; `test_mcp`, `tests/pty_mcp_json.py` |
| `effortLevel`, `maxEffortLevel`, `alwaysThinkingEnabled` | same | `test_thinking.py` order_of_levels, thinking_off |
| `modelSettings` | partly | `effortLevel` and `maxEffortLevel` |
| `showThinkingSummaries` | same | `tests/pty_thinking.py` folded |
| `fallbackModel` | same | `test_print_mode.py` fallback |
| `modelPricing` | partly | read from the managed settings and, without it there, from those of the person (`test_config`, `test_prompt_cache`) |
| `outputStyle` | same | `test_output_styles.py` |
| `autoMemoryEnabled` | same | `test_automem.c` |
| `autoMemoryDirectory` | partly | fdx writes to the one in fdx's own settings files, and only reads the one in those of Claude Code; no folder that holds the home folder or the project, or settings |
| `claudeMd` | same | in managed settings; `test_managed` |
| `claudeMdExcludes` | same | `take_settings()` in `src/agent/memory.c` |
| `agent` | same | in a project only when it is trusted; `test_own_agents.py` |
| `subagentPromptCacheTtl` | missing | |
| `worktree.baseRef`, `worktree.symlinkDirectories`, and the file `.worktreeinclude` | same | `test_worktree` |
| `worktree.sparsePaths`, `worktree.bgIsolation`, `worktree.location` | missing | |
| `autoCompactEnabled`, `autoCompactWindow` | partly | also for one model in `modelSettings`; fdx compacts 33,000 tokens below a window of 400,000 or more, else at 85 % (`/autocompact` changes that); no row in `/config` |
| `autoScrollEnabled` | partly | `autoScroll` |
| `editorMode` | same | `test_documented_settings.py` screen |
| `prefersReducedMotion` | same | `test_config` |
| `apiKeyHelper` | partly | also for other providers; before `ANTHROPIC_API_KEY`, as in OnlyBash; a token is not looked into for its end (JWT); never from the files of a project, `test_documented_settings.py` |
| `attribution` with `.commit` and `.pr`, `includeCoAuthoredBy` | partly | without them fdx asks for no attribution; `.sessionUrl` has no use, fdx has no sessions on claude.ai |
| `cleanupPeriodDays` | partly | only when it is set, for the saved conversations of the folder fdx starts in; not from the files of a project |
| `preferredNotifChannel`, "Local notifications" in `/config`: a bell or a desktop notification for an open question and an answer a minute old | same | iTerm2, Ghostty and Kitty are found, in tmux too (`allow-passthrough`); Terminal.app gets nothing with `auto`; no preview of the conversation; `pty_keys.py notify`, `test_ux`, `test_config` |
| `language`, `spinnerVerbs`, `terminalProgressBarEnabled`, `verbose` | same | from a project once it is trusted (the first two); `test_documented_settings.py`, `test_config` |
| `showTurnDuration` | same | shown from one second on |
| `spinnerTipsEnabled` | same | fdx has tips of its own; `spinnerTipsOverride` is not read |
| `bashOutputMaxChars` | same | `tests/test_print_mode.py` |
| `defaultShell`, `taskOutputMaxChars` | missing | no card |
| `autoContinueAtUsageLimit`, `awaySummaryEnabled`, `axScreenReader`, `bashEditDiffEnabled`, `companyAnnouncements`, `copyFullResponse`, `copyOnSelect`, `crossSessionInbound`, `customHeadersHelper`, `defaultToAgentsView`, `dialogExpiry`, `diffTool`, `disableAgentView`, `emojiCompletionEnabled`, `externalEditorContext`, `fileCheckpointingEnabled`, `fileSuggestion`, `footerLinksRegexes`, `idleCompaction`, `includeGitInstructions`, `inputNeededNotifEnabled`, `isolatePeerMachines`, `keybindingFlavor`, `leftArrowOpensAgents`, `modelOverrides`, `modelPicker`, `permissionExplainerEnabled`, `precomputeCompactionEnabled`, `processWrapper`, `promptCacheTtl`, `prStatusFooterEnabled`, `prUrlTemplate`, `respondToBashCommands`, `showNotificationPreviews`, `skipDangerousModePermissionPrompt`, `spellcheck`, `teammateDefaultModel`, `teammateMode`, `terminalTitleFromRename`, `timeZone`, `tui`, `wheelScrollAccelerationEnabled` | missing | |
| `respectGitignore`, `timeFormat`, `viewMode`, `maxProseWidth` | same | each with a row in `/config`; [captures](../evidence/screen-settings/README.md), `tests/pty_screen_settings.py`, `test_config`, `test_conversation`, `test_fileindex` |
| `vimInsertModeRemaps` | same | only `<Esc>` as the target; `/config` shows and sets `jj`, `jk`, `kj`; `test_input` |
| `askUserQuestionTimeout` | partly | a half-typed answer is not sent, the agent hears that nobody answered; the questions of a session in the background wait |
| `showClearContextOnPlanAccept` | same | the new conversation starts in accept edits |
| `plansDirectory` | partly | fdx keeps the plan there when it is shown, one file for each conversation; it does not read a change of the file back |
| `promptSuggestionEnabled` | missing | on purpose: the documentation sends a request with the whole conversation to the session's model after each turn and leaves it off for providers other than Anthropic |
| `autoUpdatesChannel`, `minimumVersion`, `requiredMinimumVersion`, `requiredMaximumVersion` | missing | `[update] auto` in `config.toml` |
| Workflows: `disableWorkflows`, `enableWorkflows`, `workflowKeywordTriggerEnabled`, `workflowSizeGuideline`, `ultracode` | missing | |
| `autoMode`, also `classifyAllShell` | same | [auto mode](auto-mode.md); `test_config`, `tests/pty_auto_mode.py` |
| `useAutoModeDuringPlan` | missing | plan mode only reads |
| `enabledPlugins` | same | [Plugins](plugins.md) |
| `extraKnownMarketplaces` | partly | written by `fdx plugin marketplace add`; one that a project declares is not offered |
| Plugins: `pluginConfigs`, `prependPlugins`, `appendPlugins`, `allowedChannelPlugins`, `pluginSuggestionMarketplaces`, `pluginTrustMessage` | missing | |
| Managed files: `managed-settings.json`, `managed-settings.d/`, `managed-mcp.json`, `CLAUDE.md` | same | in the documented folders of Linux and macOS, only when root alone can change them (stricter); a file for which that is not so is left out and named. Read again when a session loads its settings, not at every change. `test_managed`, `tests/test_managed_run.py` |
| `allowManagedPermissionRulesOnly`, `allowManagedMcpServersOnly`, `managedMcpServers` | same | also over `autoApprove...` of fdx; `test_managed` |
| `allowManagedHooksOnly`, `disableSideloadFlags`, `strictPluginOnlyCustomization` | same | with `mcp` locked `--mcp-config` brings nothing either (stricter); `test_managed`, `tests/test_managed_run.py` |
| `strictKnownMarketplaces` (`allowedMarketplaces`), `blockedMarketplaces`, `enabledPlugins`, `disableCommandPluginSources` in managed settings | partly | on adding, updating, installing and loading; the marketplaces of a managed `extraKnownMarketplaces` are not added by themselves; `test_managed` |
| `sandbox.network.allowManagedDomainsOnly`, `sandbox.filesystem.allowManagedReadPathsOnly`, `sandbox.bwrapPath` | same | `test_managed` |
| Skills and agents in the folder of the managed settings | missing | |
| `sandbox.socatPath` | not for fdx | its proxy needs no socat |
| Settings from a server, MDM profiles, `policyHelper`, `forceRemoteSettingsRefresh`, `managedSourcesBehavior`, `parentSettingsBehavior` | not for fdx | only files are read |

Not for fdx, because they belong to Anthropic's services, its apps, other
providers' sign-in or Windows: `advisorModel`, `skipAutoPermissionPrompt`, `fastMode`,
`fastModePerSessionOptIn`, `switchModelsOnFlag`, `syncClaudeAiSkills`,
`syncClaudeAiPlugins`, `channelsEnabled`, `allowAllClaudeAiMcps`,
`allowClaudeInChromeWithManagedMcp`, `desktopMcpServersListScope`,
`disableDirectMcpSkills`, `disableClaudeAiConnectors`, `agentPushNotifEnabled`,
`disableArtifact`, `enableArtifact`, `disableDeepLinkRegistration`,
`disableDesktopLocalSessions`, `disableRemoteControl`,
`disableRemotePreviewScripts`, `remote.defaultEnvironmentId`,
`remoteControlAtStartup`, `sshConfigs`, `sshHostAllowlist`, `sshHostCommands`,
`allowedAdminConsoleOrgUUIDs`, `allowedProviders`,
`allowNestedModelAccessUnderForceLogin`, `awsAuthRefresh`,
`awsCredentialExport`, `enforceAnthropicSignIn`, `forceLoginMethod`,
`forceLoginGatewayUrl`, `forceLoginOrgUUID`, `gatewayInternalNetworks`,
`gcpAuthRefresh`, `inferenceIdpOidc`, `otelHeadersHelper`,
`allowMobileSimulatorToolsOutsideSandbox`, `browserExternalPageTools`,
`disableBrowserExternalNavigation`, `disableMobileSimulatorTools`,
`attributionProject`, `attributionProjectPolicy`,
`desktopSessionCleanupPeriodDays`, `feedbackDrafts`, `feedbackSurveyRate`,
`skipWebFetchPreflight`, `disableWindowsBashCommandSplit`,
`wslInheritsWindowsSettings`, `autoConnectIde`, `autoInstallIdeExtension`,
`claudeInChromeDefaultEnabled`, `voice`, `voiceEnabled`.

## Environment variables

Claude Code documents several hundred; these are the ones a person or a script
is likely to set.

| Variable | Status | Difference, and proof |
| --- | --- | --- |
| `ANTHROPIC_API_KEY` | same | `CATALOG` in `src/agent/provider_registry.c` |
| `ANTHROPIC_BASE_URL`, `ANTHROPIC_MODEL` | partly | the address never from the files of a project, trusted or not; for the provider `anthropic`; `FDX_BASE_URL` and `FDX_MODEL` go first |
| `ANTHROPIC_AUTH_TOKEN`, `ANTHROPIC_CUSTOM_HEADERS`, `ANTHROPIC_DEFAULT_OPUS_MODEL`, `ANTHROPIC_DEFAULT_SONNET_MODEL`, `ANTHROPIC_DEFAULT_HAIKU_MODEL` | same | for the provider `anthropic`; `test_documented_settings.py` |
| `BASH_DEFAULT_TIMEOUT_MS`, `BASH_MAX_TIMEOUT_MS`, `BASH_MAX_OUTPUT_LENGTH`, `CLAUDE_ENV_FILE`, `CLAUDE_CODE_AUTO_BACKGROUND_TIMEOUT_MS`, `CLAUDE_CODE_DISABLE_BACKGROUND_TASKS` | same | `src/agent/bash.c` |
| `CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS` | same | subagents and Monitors; commands of the main agent have their own limit; `test_print_mode.py` waits_for_subagents |
| `CLAUDE_CONFIG_DIR` | partly | settings, skills and commands; fdx writes nothing there |
| `CLAUDE_CODE_DISABLE_WEB_FETCH`, `CLAUDE_CODE_WEBFETCH_CACHE_TTL_MS`, `CLAUDE_CODE_WEBFETCH_DEADLINE_MS`, `CLAUDE_CODE_WEBFETCH_SILENCE_MS`, `CLAUDE_CODE_WEB_SEARCH_MODEL`, `CLAUDE_CODE_MAX_WEB_SEARCHES_PER_SESSION`, `CLAUDE_CODE_WEB_SEARCH_REFILLS_PER_HOUR` | same | `test_webtools.py` for the first, the model and the limit |
| `CLAUDE_CODE_DISABLE_AUTO_MEMORY` | same | `test_automem.c`, `tests/pty_automem.py` off |
| `CLAUDE_CODE_EFFORT_LEVEL`, `CLAUDE_CODE_SUBAGENT_EFFORT`, `MAX_THINKING_TOKENS`, `CLAUDE_CODE_DISABLE_THINKING`, `CLAUDE_CODE_MAX_OUTPUT_TOKENS` | same | `test_thinking.py` |
| `CLAUDE_CODE_DISABLE_TERMINAL_TITLE` | same | `1`: no terminal title and no title of the session by the small fast model; `test_no_title` |
| `MCP_TIMEOUT`, `MCP_TOOL_TIMEOUT` | partly | default 30 s for remote servers and with `-p`, 5 s for a command in a session |
| `CLAUDE_CODE_SUBAGENT_MODEL`, `CLAUDE_CODE_SUBAGENT_MODEL_FORCE`, `CLAUDE_CODE_DISABLE_1M_CONTEXT` | same | `test_own_agents.py`, `test_agent_loop`, `test_effort` |
| `DISABLE_AUTO_COMPACT`, `CLAUDE_CODE_AUTO_COMPACT_WINDOW` | same | `test_config` |
| `HTTPS_PROXY`, `HTTP_PROXY`, `NO_PROXY` | same | `net_proxy()`; `test_util`, `test_documented_settings.py` proxy, company_network. An `http://` address does not take the proxy for `https://`; this machine is always reached directly; `ALL_PROXY` counts too |
| `NODE_EXTRA_CA_CERTS`, `CLAUDE_CODE_CLIENT_CERT`, `CLAUDE_CODE_CLIENT_KEY`, `CLAUDE_CODE_CLIENT_KEY_PASSPHRASE` | same | `net_curl_config()`, same tests. Stricter: never from a project that nobody trusted |
| `CLAUDE_CODE_CERT_STORE` | not for fdx | fdx ships no certificates, it always takes those of the system |
| `API_TIMEOUT_MS`, `CLAUDE_STREAM_IDLE_TIMEOUT_MS`, `CLAUDE_BYTE_STREAM_IDLE_TIMEOUT_MS`, `CLAUDE_STREAM_FIRST_BYTE_TIMEOUT_MS` | same | `http_limits()`, `test_provider_retry` |
| `CLAUDE_CODE_MAX_RETRIES`, `CLAUDE_CODE_RETRY_WATCHDOG`, `CLAUDE_CODE_RETRY_WATCHDOG_MAX_WAIT_MS`, `CLAUDE_CODE_OVERLOADED_RETRY_BASE_DELAY_MS`, `CLAUDE_CODE_OVERLOADED_RETRY_MAX_DELAY_MS` | same | `retry_again()`, `test_provider_retry`. Not: the two variables for usage limits of a subscription |
| Retries and answers that break off | partly | as documented, and `system`/`api_retry` with `-p` (`test_print_mode.py` retries). Not: a watchdog for a stream of pings only, a smaller `max_tokens` when the input leaves too little room, noticing that the computer slept. The reason of a retry is named at once, not from the third on |
| `ENABLE_TOOL_SEARCH` | same | |
| `NO_COLOR`, `EDITOR`, `VISUAL` | same | `open_external_editor()` in `src/app.c` |

## Everything else

| Feature | Status | Difference, and proof |
| --- | --- | --- |
| Checkpoints: conversation and files | same | `test_rewind`, `test_checkpoint` |
| Compaction by itself, and by hand | same | golden 44; a resume keeps it: `test_resume_compacted.py` |
| Context window of Claude models | partly | as documented at Anthropic's own address; behind another one fdx takes 200,000 tokens until `context_window` says more, where the documentation has the same window ([Provider reference](provider-reference.md)); `test_effort` |
| Extended thinking, effort | partly | asked for, sent back unchanged, dropped when refused (`test_thinking.py`), folded on the screen (`pty_thinking.py`); a thought is shown when it is complete, not while it streams |
| Prompt cache | same | `test_prompt_cache` |
| Output styles | partly | the five built-in ones in fdx's own words, own files with their three fields; none from plugins or managed settings; an untrusted project's file waits, also with `-p` ([Output styles](output-styles.md), `test_output_styles.py`, `docs/evidence/card-383`) |
| Status line from a command | partly | not in the JSON: `prompt_cache`, `rate_limits`, `pr`, `worktree`, `agent`, `thinking`, `fast_mode`, `transcript_path`; cost and duration start again when a session is resumed |
| Scheduled prompts | same | cron tools and `/loop`, seen and stopped in `/tasks`, sent only while a window is attached or after `/background`; in the terminal, not with `fdx -p` |
| Worktrees for sessions | partly | `--worktree`, `EnterWorktree`, `isolation: worktree`, pull requests, hooks in place of git, old ones removed; fdx does not refuse edits of a background session in the main checkout (`worktree.bgIsolation`); `test_worktree`, `docs/evidence/card-380` |
| Many sessions at once | same | the agents view, goldens 25, 26 and 35 to 40 |
| Images in a prompt | partly | Ctrl+V, the pasted path of the file, or `@picture.png` for one in the project; a PDF file is not attached by `@`, the model reads it; `test_agent_loop`, `docs/evidence/card-375` |
| Messages typed while the model works | same | read after the current step, or at once with Ctrl+Enter or Ctrl+X Ctrl+S; `tests/pty_keys.py` send_now |
| Up takes back what is queued | same | into the input, one message per line, ahead of the draft, with pasted texts and pictures; a message is either edited or sent, also over a connection that loses the answer. A `/command` comes back alone, so that no message becomes its argument. `!` commands do not wait in fdx: they run at once; `tests/pty_queue.py` |
| Plugins | partly | installed from marketplaces or from folders: skills, commands, agents, hooks, MCP servers, `bin/`; [Plugins](plugins.md) names what is left out |
| Marketplaces | missing | |
| Connection to an editor (IDE) | missing | |
| OpenTelemetry | missing | |
| Bedrock, Vertex, Foundry | missing | any Anthropic or OpenAI-compatible address instead |

## Gaps in order of use

Each line is one pull request.

| What | Rows |
| --- | --- |
| Commands, skills and prompts of MCP servers in `fdx -p` | Output of -p |
| Rest of the options and messages of `-p`: hook events, replayed messages, the permission tool | Command line, Output of -p |
| `Agent` with `isolation` for one call | Tools, Subagents |
| `auto`: what it refused in `/permissions`, to allow it there; try it with a real model, then make it the default | Permission modes and rules |
| `opusplan`: Opus in plan mode, Sonnet otherwise | Everything else |

Not planned: `Workflow`, `/workflows` and Code Mode, which run JavaScript. There
is no JavaScript engine in fdx; it would be a new dependency.

Without a plan so far: agent teams, `LSP`, an editor connection, the skills that
come with Claude Code, and the rows above that are missing without a word here.
