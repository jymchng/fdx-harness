# Claude Code Commands & Slash Commands — fdx Research

Sources: installed CLI v2.1.353 `--help` `[OBSERVED]`; official Commands
reference `[DOCS]` (code.claude.com/docs/en/commands). Verified against the
documentation only where marked; live verification behind auth is pending.

## Dispatch rules `[DOCS]`

- A command is recognized **only at the start** of the message; trailing text
  becomes its arguments.
- Typing `/` opens the command menu (built-ins + bundled skills + plugin
  commands + MCP prompts). Some commands are hidden from the menu and run
  only when the full name is typed (e.g. `/heapdump`).
- Mid-prompt `/` completion: in fullscreen, a list appears while typing with
  **no row highlighted**, so Enter still sends the prompt as typed; Tab
  inserts the top match. Outside fullscreen, ghost text shows the completion
  with a `+N` count; Tab inserts when unambiguous, opens the list when not.
- Chaining: up to **six** skills can start one message (`/skill-a /skill-b do
  XYZ`).
- If sent while Claude responds: queued after the turn; `/status`, `/tasks`,
  `/usage` (and dialogs like `/theme`, `/help` in fullscreen) run
  **immediately** without interrupting.

## Built-in command table (verbatim purposes, condensed) `[DOCS]`

| Command | Purpose (verified text) |
| --- | --- |
| `/add-dir <path>` | Add a working directory; partial path suggestions, Tab accepts |
| `/agents` | Print reminder to manage subagents (older: interactive manager) |
| `/autocompact [auto\|<tokens>]` | Set auto-compact window |
| `/background [prompt]` | Detach session as background agent; alias `/bg` |
| `/branch [name]` | Branch the conversation at this point |
| `/btw [question]` | Side question not added to conversation |
| `/bug` / `/share` / `/feedback` | Report a bug with consent screen |
| `/cd <path>` | Move session cwd keeping conversation |
| `/changelog` | Browse release notes; alias `/release-notes` |
| `/clear [name]` | New empty-context conversation; aliases `/reset`, `/new` |
| `/code-review [effort] [pr#]` | Skill; review diff/PR; `--fix` applies findings |
| `/color [color]` | Session prompt-bar color |
| `/compact [instructions]` | Summarize conversation to free context |
| `/config [key=value]` | Settings UI; also works in `-p`; alias `/settings` |
| `/context [all]` | Colored context-usage grid + optimization hints |
| `/copy [N]` | Copy last response (picker per code block; `w` = write file) |
| `/cost` | Alias for `/usage` |
| `/doctor` | Skill; setup checkup, proposes fixes; alias `/checkup` |
| `/effort [level]` | low…xhigh, max, auto, ultracode on/off |
| `/exit` | Exit; in attached background session, detaches; alias `/quit` |
| `/export [file]` | Export conversation as plain text |
| `/fast [on\|off]` | Toggle fast mode |
| `/focus` | Focus view: last prompt + one-line tool summary + final response |
| `/fork [prompt]` | Copy conversation into new background session |
| `/goal [condition]` | Keep working until condition met |
| `/help` | Show help and available commands |
| `/hooks` | View hook configurations |
| `/ide` | IDE integrations status |
| `/import [codex\|gemini\|cursor]` | Import config from other agents |
| `/init` | Generate starter CLAUDE.md |
| `/insights` | HTML report of recent sessions |
| `/install-github-app` | GitHub App setup for repo |
| `/keybindings` | Open keybindings file |
| `/list-agents` | List subagents/teammates/peers; alias `/peers` |
| `/login` / `/logout` | Account sign in/out |
| `/loop [interval] [prompt]` | Run a prompt on a schedule; alias `/proactive` |
| `/mcp [(reconnect\|enable\|disable) (server\|all)]` | MCP servers + OAuth |
| `/memory` | Edit CLAUDE.md files, auto memory |
| `/mobile` | QR code for mobile app; aliases `/ios`, `/android` |
| `/model [model]` | Switch model (picker; arrows adjust effort) |
| `/notifications` | List session notifications |
| `/output-style [style]` | Switch output style |
| `/permissions` | Interactive allow/ask/deny rule editor; alias `/allowed-tools` |
| `/plan [description]` | Write a plan first (plan mode / sidebar) |
| `/plugin` | Plugin manager (list/install/enable/disable) |
| `/pr-comments` | (GitHub PR comments viewer; part of review flow) |
| `/recap` | One-line session summary |
| `/reload-plugins` / `/reload-skills` | Reload without restart |
| `/remote-control` | Continue session from claude.ai; alias `/rc` |
| `/rename <name>` | Rename session; auto-generates without arg |
| `/resume` | Resume earlier conversation (picker with search) |
| `/review` | Alias of `/code-review` |
| `/rewind` | Restore code/conversation to a checkpoint (also Esc Esc) |
| `/security-review` | Check diff for security vulnerabilities |
| `/skills` | List skills |
| `/status` | Session status panel |
| `/statusline` | Configure custom status line |
| `/subtask [prompt]` | Side task to a subagent reporting back |
| `/tasks` | List background shells/subagents |
| `/teleport` | Pull a cloud session into terminal |
| `/terminal-setup` | Install Shift+Enter keybinding for VS Code/Zed/iTerm2 |
| `/theme` | Theme picker |
| `/todos` | Show Claude's task checklist |
| `/usage` | Usage/rate-limit view (alias `/cost`) |
| `/vim` | Toggle vim editing mode |

Bundled skills: `/doctor`, `/code-review`, `/batch`, `/debug`, `/loop`,
`/deep-research`, `/dataviz`, `/design`, `/claude-api`, etc.

## fdx disposition

fdx implements its own equivalent set (see
`fdx-ux-gap-analysis.md` for the mapping). Commands whose behavior depends on
Anthropic-only infrastructure (`/login`, `/usage` quota, `/teleport`,
`/remote-control`, cloud skills) are **Not applicable** for fdx — fdx keeps
its provider-independent runtime and multi-session model instead. Commands
with direct equivalents: `/help`, `/clear`, `/compact`, `/config`, `/context`,
`/model`, `/status`, `/exit`, `/agents`, `/tasks`, `/permissions`, `/theme`,
`/resume`, `/rename`, `/cd`, `/add-dir`, `/export`, `/doctor`, `/memory`,
`/diff` — implemented in the Phase 4 UX work with fdx semantics.

## MCP prompts `[DOCS]`

MCP servers contribute prompts addressable as `/mcp__<server>__<prompt>`
(namespaced); plugin skills match on bare name too (`/deploy` finds
`myplugin:deploy-app`). fdx equivalent: tool/agent namespaces
`agent.<name>` commands — adapted, not identical.

## Errors

Unknown command inside a trusted TTY shows a menu; unknown subcommand with
piped output shows the trust-guard message quoted in the overview
`[OBSERVED]`. fdx: `Unknown command '<cmd>' — try /help.` (existing behavior,
kept).
