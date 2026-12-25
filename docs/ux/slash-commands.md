# Slash commands

Type `/` for the menu, letters to filter it, `Tab` to complete and `Enter` to run.
The table is `UX_COMMANDS` in `src/ux.c`, what they do `app_do_command()` in
`src/app.c`.

Marks in the text below: `[DOCS]` Claude Code's documentation, `[OBSERVED]` seen in
Claude Code, `[FDX]` how fdx does it.

## The commands

### Conversation

| Command | |
| --- | --- |
| `/clear [name]` | a new conversation as a new session; the name is for the one you leave. `/resume` goes back ([details](claude-code-session-lifecycle.md#a-new-conversation)) |
| `/resume [id\|name]` | an earlier conversation, or the list of them ([keys](claude-code-session-lifecycle.md#the-list-of-past-conversations)) |
| `/rename [name]` | name this session; without a name the small fast model makes one from the conversation ([titles](../settings.md#titles)) |
| `/rewind` | go back to one of your prompts: code, conversation or both, or a summary; also Esc twice on an empty input. A file changed outside of fdx is left alone ([details](claude-code-session-lifecycle.md#going-back-to-a-prompt)) |
| `/branch [name]` | go on in a copy; the original stays in `/resume` ([details](claude-code-session-lifecycle.md#copies-of-a-conversation)) |
| `/fork [prompt]` | a copy as a session in the background: with a prompt it begins, without one it waits |
| `/compact [focus]` | replace the older turns by a summary of the model; Ctrl+O shows it |
| `/autocompact [auto\|<tokens>]` | the size at which fdx compacts by itself, from 100k on (`200000`, `500k`, `1M`), saved for the model; also `on`, `off` or a percentage |
| `/context [all]` | a grid of the context window with hints; `all` lists every tool, file and result. The counts are estimates |
| `/recap` | the conversation so far in short, put together without the model |
| `/export [file]` | write the conversation to a new file; one that exists is refused. Without a name you choose: clipboard or file |
| `/copy [N]` | the Nth latest answer to the clipboard: all of it, or one of its code blocks and quotes. `w` writes the choice into a file |
| `/focus` | show only the last prompt, a summary of the tools and the answer |

### Work

| Command | |
| --- | --- |
| `/plan [open\|task]` | plan mode on; a task starts at once. `open` opens the last plan in `$VISUAL` or `$EDITOR`, and a changed one comes back as a draft |
| `/goal [condition\|clear]` | works on, turn after turn, until a condition is met, see [below](#goal) |
| `/loop [<interval>] [<prompt>]` | send a prompt again and again, see [below](#loop) |
| `/todos` | the whole task list of the agent (Ctrl+T shows the first tasks) |
| `/tasks`, `/bashes` | what runs in the background: subagents, commands, monitors, MCP calls and scheduled prompts, then what has ended. `Enter` shows one, `x` stops it, `a` opens the board of agents |
| `/subtask <task>` | a subagent works on the task and knows the conversation |
| `/btw <question>` | a subagent that only reads answers a question on the side |
| `/diff` | go through the changes: accept or revert files |
| `/files` | the files of the project |
| `/code-review [level] [flags] [target]` | an agent in the background looks for bugs in this branch, a pull request, a range or a path ([details](skills-reference.md#skills-that-come-with-fdx)) |
| `/security-review [focus]` | what this branch adds, for security |
| `/simplify [target]` | clean up the changed code and apply the fixes |
| `/verify`, `/run` | start the app and see a change work |
| `/findings [id\|waive <id>]` | what the reviews of the engine found; waive one |

### Model and rules

| Command | |
| --- | --- |
| `/model [name]` | the picker, or switch: a model id, `provider/model`, `opus`, `sonnet`, `haiku`, `fable`, `best`, `default` |
| `/effort [level\|auto\|status]` | how much the model thinks ([details](cli-reference.md#thinking-and-effort)) |
| `/output-style [style]` | list the output styles, or switch from the next message on ([details](output-styles.md)) |
| `/permissions` | a dialog: allow, ask and deny rules and the folders of the workspace, to look at, add and remove; `/permissions mode <name>`, `/permissions allow\|deny\|ask [user\|project\|local] <rule>` ([rules](../permissions.md)) |
| `/sandbox [auto-allow\|regular\|off\|strict\|retry\|status]` | the sandbox for commands, without a word a list ([details](../sandbox.md)) |
| `/add-dir [path]` | one more folder for the tools; `/add-dir remove <path>` ([details](permission-dialogs.md#added-folders)) |
| `/trust` | trusted folders: show, trust, revoke |

### Extensions

| Command | |
| --- | --- |
| `/mcp [login\|logout\|reconnect\|enable\|disable <server>]` | MCP servers ([details](../mcp.md)) |
| `/plugin [install\|marketplace\|list ...]` | plugins ([details](plugins.md)) |
| `/reload-plugins [--force]` | use the plugins as they are now |
| `/skills` | skills with their source and restrictions ([details](skills-reference.md)) |
| `/reload-skills` | read them again |
| `/hooks` | the hooks and what fdx did not understand ([details](hooks-reference.md)) |
| `/memory` | instruction files and notes: what is loaded, what waits, what is not loaded and why; Enter opens one in your editor. Turns [auto memory](../auto-memory.md) on and off |
| `/fewer-permission-prompts` | allow the read-only commands you are asked about again and again |
| `/init [focus]` | the model reads the project and writes `CLAUDE.md`, or improves the file that is there. Also `fdx -p /init` |

### Screen and settings

| Command | |
| --- | --- |
| `/config [key=val]` | settings panel, profiles, export and import ([details](../settings.md#config)) |
| `/theme [name]` | colours ([details](../themes.md)) |
| `/statusline [description\|clear]` | the status line ([details](../settings.md#status-line)) |
| `/keybindings` | open `keybindings.json` ([keys](keyboard-shortcuts.md#keybindingsjson)) |
| `/vim [on\|off]` | vim keys in the input |
| `/terminal-setup` | how to get Shift+Enter in your terminal; changes nothing |
| `/notifications` | the notices of this session |

### Session and program

| Command | |
| --- | --- |
| `/agents` | the agents view |
| `/background` | go to the hub; the session keeps running. `/bg` is the same |
| `/cd [dir]` | another project folder for the terminal program; the open session keeps its own |
| `/exit` | leave fdx; the session keeps running |
| `/stop` | end this session and leave |
| `/login`, `/logout` | your OnlyBash account, optional ([details](auth.md#your-onlybash-account-fdx-login)) |
| `/status` | version, account, provider and its host, model, where the key comes from (never the key), kind of the session, task, mode, settings files, sandbox; also while the agent works |
| `/usage` | tokens and cost of the session by model, then of all sessions on this computer by day ([details](../settings.md#usage-by-day)). `/cost` and `/stats` are the same |
| `/insights` | an HTML report of the sessions on this machine |
| `/doctor` | runtime folder, model, settings, and what is wrong with them: files that are no JSON, rules, hooks, MCP servers and skills that cannot work |
| `/debug [what goes wrong]` | the model looks for the fault in the log of this session |
| `/bug [description]` | write a report to a local file; nothing is sent |
| `/changelog [N]` | the `CHANGELOG.md` of your project |
| `/help` | a dialog: the keys, the commands with a search, your own commands and skills |

`/code-review`, `/security-review`, `/simplify`, `/verify`, `/run`, `/debug` and
`/fewer-permission-prompts` are skills that come with fdx; yours of the same name
replace them.

Besides these there are your [skills and commands](skills-reference.md), the prompts of
MCP servers (`/server:prompt`) and `/heapdump`, which is not in the menu and only
says that fdx has nothing to dump.

### /goal

`/goal npm test exits 0` starts work toward the condition. After each turn another
model says whether it holds, cannot hold, or a limit you named is reached; "not yet"
starts the next turn with what is missing. The other model judges by the
conversation alone, so name a check in the condition. The footer shows
`/goal active`.

- `/goal` alone: time, turns, tokens and the last answer. `/goal clear` ends it.
- A goal allows nothing: commands and files are asked about as always. For work
  without questions choose a [mode or rules](../permissions.md) first.
- An error you have to mend clears the goal; after others fdx tries three more times.
- After several turns without any tool call fdx waits for you, and the goal stays.
- While a subagent or a command runs in the background the goal is not judged. After
  30 minutes (`CLAUDE_CODE_GOAL_CHECKIN_MINUTES`) fdx asks the model how that is.
- It comes back with `--resume`, and works as `fdx -p "/goal ..."`.
- Not in a folder you do not trust, and not with `disableAllHooks`.

### /loop

`/loop 5m check the build` sends the prompt every 5 minutes, between turns, for at
most 30 days. The interval stands first (`5m`) or last (`every 2 hours`) and becomes
the nearest one that cron can say. `/loop stop` ends all.

- The session does it while a window is attached or after `/background`. Closing
  the window stops it, a resume brings it back.
- Without an interval the model says after each iteration when the next runs, 1
  minute to 1 hour later, or stops. Esc on an empty prompt ends such a loop while it
  waits.
- Without a prompt it takes `.claude/loop.md` (of a trusted project),
  `~/.claude/loop.md`, or a built-in maintenance prompt.
- `CLAUDE_CODE_LOOP_KEEPALIVE=1`: one more iteration after 20 minutes when nothing
  was scheduled. `CLAUDE_CODE_DISABLE_CRON=1`: none of this.

## Other names

The menu shows them next to the command and finds them while you type.

| Name | Command |
| --- | --- |
| `/reset`, `/new` | `/clear` |
| `/continue` | `/resume` |
| `/undo` | `/rewind` |
| `/proactive` | `/loop` |
| `/feedback` | `/bug` |
| `/quit`, `/detach` | `/exit` |
| `/settings` | `/config` |
| `/color` | `/theme` |
| `/checkup` | `/doctor` |
| `/review` | `/code-review` |
| `/allowed-tools` | `/permissions` |
| `/list-agents`, `/peers` | `/agents` |
| `/plugins`, `/marketplace` | `/plugin` |

Where a command differs from that of Claude Code, and which are missing:
[parity.md](parity.md#slash-commands).

## How a command is recognized

- A command is recognized **only at message start**; trailing text becomes
  its arguments.
- Typing `/` opens the menu: built-ins + bundled skills + plugin commands
  + MCP prompts. Some commands are hidden from the menu and run only when
  the full name is typed (e.g. `/heapdump`).
- Mid-prompt completion: fullscreen renderer shows a list with **no row
  highlighted** (Enter still sends as typed; Tab inserts the top match);
  classic renderer shows **ghost text** with a `+N` count. fdx implements
  the classic ghost + menu pair: the top prefix match is ghosted even when
  the prefix is ambiguous, followed by `+N` for the other matches `[FDX]`.
- Up to six skills can chain in one message; `/status`, `/tasks`,
  `/usage`-class commands run immediately without interrupting a running
  turn `[DOCS]`.
- Unknown command: the reference keeps `No commands match "/<typed>"` in
  the menu and, on Enter, silently clears the input `[OBSERVED]`
  (`research/fdx/parity-slash/claude/19-zzz-enter.txt`). fdx deliberately
  deviates: it keeps the menu open and dispatch answers
  `Unknown command '<cmd>' — try /help.` (`fdx/19-zzz-enter.txt`), because a
  typo should not disappear without feedback `[FDX]`.
- Menu filtering ranks one pass over every row: command-name prefix first,
  then a name or alias substring, then the rest of the row, then the
  description. Description matches are kept even when a name match exists
  (the reference behaves the same way) `[OBSERVED]`+`[FDX]`.
- Enter on a token that already is an exact command name or alias runs the
  command immediately instead of accepting the selected menu row; otherwise
  Enter accepts the row `[OBSERVED]`+`[FDX]`.
- The menu is the reference's fixed 5-row scrolling window with the
  selection kept visible (no `↑/↓` badge, as in the reference), and the base
  order is alphabetical; scored filtering reorders matches within it
  `[OBSERVED]`+`[FDX]`.

## Command execution semantics `[FDX]`

- Commands execute real operations through the TUI→session IPC or the
  runtime manager (no simulated success): `/model` switches the
  provider-runtime model (persisted), `/theme` switches + persists the
  palette, `/export` writes a new file, `/doctor` probes the runtime dir
  and checks settings files, rules, hooks, MCP servers and skills, `/context` reports the session's live context
  breakdown (system prompt, memory files, tool declarations, history,
  prompt-cache usage and window), `/compact` asks the model for a summary of
  the oldest turns, keeps the newest complete turns and the summary (viewable
  with Ctrl+O), `/clear` also empties the model's history, `/memory` lists the loaded
  memory files and the session notes, `/exit` detaches while sessions keep
  running.
- When fdx does not implement a reference command it is simply not in the
  registry (typing it yields the unknown-command error) — the interface
  never pretends an unsupported command succeeded.

## Testing `[FDX]`

`test_ux`: registry lookup, alias resolution, argument hints, hidden-command
visibility, prefix/substring filtering, ghost completion + `+N` count
(including the ambiguous-prefix ghost), help alias text. `test_skills`:
command files (`.fdx/commands/*.md`), `$ARGUMENTS`/`$N` interpolation and the
argument fallback. PTY smoke: `/help` output, `/status` panel, `/model`
picker. Visual screens 11 (command autocomplete), 13 (model selector), 14
(help view), 08 (status panel area). Real terminal captures of the reference
menu are in `research/fdx/parity-slash/`.
