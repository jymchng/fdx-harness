# Changelog

All notable changes to fdx are documented here.
The format follows [Keep a Changelog](https://keepachangelog.com/) and the
project uses [Semantic Versioning](https://semver.org/).

Every merge is a release of its own; the number in brackets is the pull request.

## Unreleased

### Changed
- **Subagents have rows below the prompt**, as in Claude Code: kind, task, time and
  tokens. `↓` goes in, `Enter` opens the conversation, `x` stops one.
- **`/tasks` is one panel of what runs in the background**: subagents, commands,
  monitors, MCP calls and scheduled prompts, then what has ended. `Enter` shows the
  output, `x` stops. The board of agents is behind `a`.
- The result of a subagent comes to the main agent by itself when it is done, also
  while you do something else. Before, the agent had to ask for it.
- The mode line counts commands in the background (`1 shell · ↓ to manage`).
- `Shift+Tab` also reaches bypass permissions mode, between plan and auto.
  `permissions.disableBypassPermissionsMode: "disable"` takes it out.
- **Providers are set up as in OnlyBash**: the same built-in ones with the same names,
  addresses and variables (Mistral, DeepSeek, Groq, OpenRouter, Ollama, LM Studio
  and others are new), and every field under `"providers"`
  ([custom-providers.md](docs/ux/custom-providers.md)). `google` is now `gemini`
  and `codex` is `chatgpt`; the old names still work.
- **A key is looked for in OnlyBash's order**: `FDX_API_KEY`, `apiKey`,
  `apiKeyHelper`, `apiKeyEnv`, `fdx auth login`. The helper now goes before the
  variables. When that gives you another key, fdx says so once.
- **The files of a project never say where requests go, what they carry or how a
  key is found**, trusted or not. fdx names what it left out. Put it into
  `.fdx/settings.local.json`, not committed, or into your own settings.
- Without a chosen provider: `anthropic` if it has a key, else the only one with a
  key. With several, fdx asks which.
- A command typed at the prompt has a row of its own above what it says, as in
  Claude Code. `/compact` shows its row at once, then `Compacting conversation…`
  with the time, and row and result are there again after a resume.
- While an answer arrives, its Markdown is shown only as far as it is certain: no
  open backtick or asterisk, no half link, and a table from its first whole row.
- Code in answers and diffs has syntax colours, and the theme `auto` follows the
  background of the terminal, also when it changes. Ctrl+T in `/theme` turns the
  syntax colours off.
- The very first start asks for the theme, with a sample of its colours. It is
  asked once, not when a theme is set or a folder was trusted before, and never
  in `fdx -p`.
- The agents view lists its commands and the skills after `/`, shows its keys below
  the prompt after `?` instead of on a page of their own, and names the effort of
  new sessions from the start.
- The footer says `manual mode on` without a key, and no hint about the agents
  view while an answer is written.
- Other keys in the list of past conversations, as in Claude Code: Ctrl+E archives
  (was Ctrl+D), Ctrl+S shows the archived ones (was Ctrl+A). `j` and `k` move;
  any other letter, or `/`, begins a search, and Esc ends it first.
- A prompt to an archived conversation brings it back into the list.
- `/export <file>` refuses a file that exists already instead of replacing it.
- `WebFetch` answers the question it was called with: the small fast model reads
  the page and only its answer goes into the conversation. A long page is read in
  parts of 100,000 characters, a page is kept for 15 minutes, and Esc ends a
  download.
- Auto mode asks another model before a call runs that no rule covers and that
  does more than read or change a file of the project. It sees your messages and
  the calls, not what they returned; without an answer the call does not run.
  `autoMode` in your settings adds rules, `CLAUDE_CODE_AUTO_MODE_MODEL` names the
  model, and no file of the project chooses it. An `allow` rule with a wildcard
  counts in this mode only for a plain program such as `ls` or `grep`. Before,
  everything ran that was not destructive.
- **API keys are in `~/.fdx/auth.json`, in OnlyBash's form, and `fdx auth` has
  OnlyBash's commands**: `login`, `logout`, `status`. Your keys are taken over from
  `~/.fdx/auth/credentials.json` once; that file stays as it is. `set`, `remove`
  and `refresh` still work. `fdx auth login PROVIDER` stores an API key;
  `fdx auth login codex` signs in to ChatGPT in the browser or with a code.
- **fdx answers over a ChatGPT subscription**
  after `fdx auth login codex`, with the models of your plan: tools, pictures,
  `/compact` and the prompt cache work as with an API key. When the limit of the
  plan is reached fdx says when it ends.
- **`fdx` opens a new conversation with its prompt**, no longer the agents view.
  `fdx agents`, `←` on an empty prompt and `/agents` show all sessions.
  `"startView": "agents"` or `FDX_START_VIEW=agents` keeps the old start. A
  conversation in which nothing was sent leaves no session behind.
- The start, the header and the agents view look like those of Claude Code: logo,
  version, model, how it is paid and folder; one line per session under Needs
  input, Working and Completed; the prompt for a new session is always there.
- fdx uses `ANTHROPIC_API_KEY` from the environment after asking once. Without any
  login it asks for one, and `fdx -p` ends with an error; the simulated model
  answers only with `FDX_PROVIDER=mock`.
- Approvals, plan approval and questions stand below the conversation, in place
  of the prompt, instead of on a page of their own. A command that is longer than
  the screen scrolls with PgUp and PgDn, a note is written into the answer, and
  keys typed before a question appeared no longer answer it. The command is
  shown as it will run: every blank, and characters that are invisible or turn
  the writing direction as `<202E>`.
- `/model`, `/theme`, `/config`, `/effort` and the other pickers are dialogs in
  the same place. Models are numbered, those with a key first, and `s` takes the choice for this session
  only; `/theme` shows a sample. The slash menu lists names and descriptions
  without `command · `, five at a time.
- `?` shows the keys below the prompt, and the conversation stays.
- `/tasks`, `/agents`, `/rewind`, `/skills`, `/trust`, plugins and the diff view open
  with the same rule and title instead of `✻ fdx / …`.
- The questions about trust, imports, MCP servers and plugins are shorter and
  look the same.
- The conversation and the input look like Claude Code's: `❯` and `●`, empty rows
  between messages, what was read or searched in one line, `● Bash(make)` with its
  output, edits as a numbered diff, `✻ Worked for 2s · done 8:27 AM`, tips while
  working (`spinnerTipsEnabled`), the effort above the input.
- Up on the first line of the input takes back the messages you queued, one per
  line, ahead of what you had typed, with their pictures and pasted texts. Until the
  model reads a message, it stays at the end of the conversation.
- `/resume` looks like Claude Code's: a screen of its own with the title, age,
  branch and number of messages of each conversation, and the keys below.
- `Agent` without a type starts `general-purpose`, which works in the project itself,
  not `coder` in a copy. 64 subagents may work at once (32 with 4 GB of memory or
  less), three levels deep; `CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS` and
  `CLAUDE_CODE_MAX_SUBAGENT_SPAWN_DEPTH` change that.
- A project's skill with hooks, and an agent file with hooks, count as something that
  asks for trust. In a folder nobody has decided about, `fdx -p` runs such hooks of
  skills and says so on stderr.
- Documentation: a short README for new users; settings, permissions, sandbox, MCP
  servers, themes, worktrees, auto memory and architecture have pages of their own;
  the pages on the command line, commands, keys, providers, print mode, skills and
  web search describe the program as it is now. (#368)
- An MCP call that takes more than two minutes goes on in the background, and one
  without a sign of life ends after a limit (5 minutes for remote servers, 30 for
  local ones). `timeout` in the entry of a server limits each call.
- MCP calls name their server and tool, and several in a row are one line.
- `/init` lets the model read the project and write or improve `CLAUDE.md`, also in
  `fdx -p`. Before, it wrote a template of `AGENTS.md`.
- `/goal` works on until its condition is met: after each turn another model
  judges by the conversation, and "not yet" starts the next turn with what is
  missing. Also with `fdx -p "/goal ..."`. Before, the text only went along with
  your messages.
- `/autocompact 1M` compacts at 967,000 tokens, and every window from 400,000 on
  33,000 below its size. When the provider counts more tokens than fdx had
  estimated, its count decides.
- Claude's current models: `opus`, `sonnet`, `haiku`, `fable` and `best` mean
  Opus 5.6, Sonnet 5.6, Haiku 5.5 and Fable 5.2, and `/model default` goes back.
  At Anthropic's own address the models with 1M tokens have that window, and fdx
  compacts at 367,000 tokens; `/autocompact 1M` uses more of it. Behind another
  address it stays at 200,000 until `context_window` says more. (#363)
- `CLAUDE_CODE_SUBAGENT_MODEL` (and `_FORCE`) sets the model of subagents. Hooks
  of type `prompt` and `agent` without a model use Haiku where it is known to be
  there.
- Ctrl+T shows the task list. The board of agents is `/tasks`. (#356)
- Keys as Claude Code documents them: Ctrl+B sends what runs to the background,
  Ctrl+Enter or Ctrl+X Ctrl+S sends queued messages now, Ctrl+X Ctrl+K twice
  stops the subagents, Ctrl+G opens the editor, and `←` on an empty prompt opens
  the agents view (before: Ctrl+G and Ctrl+B). `"keybindings": {"hub": "ctrl+g"}`
  in fdx's own settings brings Ctrl+G back.
- `/code-review` (`/review`) works in the background and takes a level from `low`
  to `max`, which it remembers, `--fix`, `--comment`, `--max-findings` and a pull
  request, branch, range or path. Before, it only looked at uncommitted changes.
- `/security-review` is about the branch against the default branch of `origin`.
- `/debug` lets the model look for the fault in the log of the session. `/doctor`
  shows the runtime folder, the settings files and the model.
- `/undo` and Esc Esc open the menu of `/rewind`; `/undo` no longer takes back
  the last change at once. (#357)

### Added
- `fdx config providers`, `add-provider`, `get`, `set`, `unset`, `check` and `path`,
  as in OnlyBash. Wrong values are refused and nothing is written.
- `/model` shows what the provider lists, without waiting for it, and without a
  chosen model the first of that list is used.
- The list of past conversations (`/resume`, `fdx --resume`): Space shows a
  conversation, Ctrl+A widens the list to all projects, Ctrl+W to the other
  worktrees of the repository, Ctrl+B narrows it to the current git branch. A
  conversation of another project puts the command that opens it into the
  clipboard.
- `--resume` and `/resume` find a name in the other worktrees of the repository,
  too. `--resume` takes the path of a conversation's file (without SQLite).
- `fdx purge [path]` deletes what fdx keeps about a project on this computer:
  conversations with their notes, tool results and logs, typed prompts, auto
  memory, trust. It shows a plan and asks. `--dry-run`, `--yes`,
  `--interactive`, `--all`. A session that runs keeps its files.
- A conversation gets a title from its first prompt, by the small fast model, so
  that `/resume` and the Agents Hub show what it is about. A name you gave stays;
  `/rename` without a name makes one from the conversation.
  `CLAUDE_CODE_DISABLE_TERMINAL_TITLE=1` turns titles off.
- `/usage`, with `/cost` and `/stats` as other names, also shows tokens and cost
  by day for all sessions on this computer, up to 30 days back, from this version
  on.
- `/status` shows the version, the model, the provider, where the key comes from
  and the kind of the session.
- `/copy` offers the code blocks and quotes of a reply one by one; `w` writes the
  choice into a file. `/export` without a name asks: clipboard or file.
- `/permissions`, `/mcp` and `/help` are dialogs below the conversation, with tabs
  and a search. Rules can be deleted there, folders added and removed, and each MCP
  server has a page of its own. `/permissions allow ...` refuses a rule that would do
  nothing, and no rule is written over a settings file that cannot be read.
- `fdx login`, `fdx logout`, `/login` and `/logout`: your OnlyBash account, with
  Google or GitHub. It is optional: fdx asks for it nowhere and works the same
  without it. `fdx setup-token` makes a token for scripts, and `/status` shows
  who is signed in ([auth.md](docs/ux/auth.md#your-onlybash-account-fdx-login)).
- MCP servers that speak only protocol revision 2026-07-28, which has no
  handshake: tools, questions, prompts, resources and changed lists, over stdio
  and HTTP. fdx asks each server first and uses the handshake with the others;
  `MCP_PROTOCOL_NEGOTIATION=legacy` turns the question off.
- A remote MCP server that goes away is connected again in the background, and
  `/mcp reconnect all` tries every server that failed or needs a sign-in. A
  server may ask for the project's folders (`roots/list`), and the handshake
  offers protocol revision 2025-11-25.
- Read, Grep, Glob, LS, Write, Edit and NotebookEdit reach files outside the project:
  they ask first, or a rule such as `Read(//srv/data/**)` answers. Until now they said
  "invalid path". A link counts by its own path and by its target, and the keys,
  credentials and settings of fdx stay closed. An `allow` rule with one leading `/` is
  about the project only, as documented; an absolute path takes `//`.
- `fdx -p --permission-prompt-tool mcp__<server>__<tool>`: an MCP tool answers what
  a person would be asked. It allows, denies with a message or changes the input,
  and answers `AskUserQuestion` and plans. `--permission-prompts none` denies
  instead and tells the model not to try again. `stream-json` has a
  `permission_denied` line for each call that was not allowed.
- `stream-json` of `fdx -p` tells of a tool call when it begins, of what subagents do
  and of `SessionStart` hooks. `--include-hook-events` adds the other hooks,
  `--forward-subagent-text` what subagents say and think, `--replay-user-messages`
  the messages of stdin. Those may have pictures.
- An MCP tool that its server marks with `anthropic/requiresUserInteraction` asks a
  person on every call, whatever rules, hooks and modes allow; in `fdx -p` it is
  denied.
- `--worktree "#12"`, or the address of a pull or merge request, starts at that
  change. Hooks for `WorktreeCreate` and `WorktreeRemove` make worktrees without
  git. fdx removes old worktrees of subagents and background sessions that hold
  no work after `cleanupPeriodDays`, and holds those in use with a git lock.
- More hook events: `Setup` with `--init`, `--maintenance` and `--init-only`,
  `CwdChanged`, `ConfigChange`, `MessageDisplay`, which can replace what the
  screen shows of an answer, and `PermissionDenied` for what auto mode refuses
  in `fdx -p`.
- Settings that Claude Code documents, each with a row in `/config`:
  `askUserQuestionTimeout`, `respectGitignore`, `timeFormat`, `viewMode`,
  `maxProseWidth`, `vimInsertModeRemaps`, `showClearContextOnPlanAccept` and
  `plansDirectory`. Plans are kept as files, by default in `~/.config/fdx/plans`.
- `/loop` without an interval: the model says after each iteration when the next
  one runs, 1 minute to 1 hour later, or ends the loop; Esc on an empty prompt
  stops one that waits. Without a prompt it takes `loop.md` or a built-in
  maintenance prompt.
- `Monitor`: the model watches a background command, whose lines reach it as they
  come, for 5 minutes by default and 30 at most. The rules for `Bash` apply.
- Auto memory: in a trusted folder the model keeps notes about the project for
  later conversations, in `~/.local/state/fdx/memory/`, and reads those that
  Claude Code kept. The first 200 lines or 25 KB of `MEMORY.md` are sent with
  every conversation, as notes and not as instructions. `/memory`,
  `autoMemoryEnabled: false` or `CLAUDE_CODE_DISABLE_AUTO_MEMORY=1` turns it off.
- `/memory` opens an instruction file or a note in your editor.
- `/rewind` restores code and conversation, only one of them, or summarizes from
  or up to the prompt you choose. It names the files that would go back first.
  (#357)
- `/context` draws the context window as a grid, and `/context all` lists every
  tool, file and result. `/autocompact <tokens>` and `--autocompact` set the size
  at which fdx compacts by itself. (#357)
- Tool search: the model gets the names of the MCP tools and loads the
  definitions it needs, with every provider. `ENABLE_TOOL_SEARCH` and
  `alwaysLoad` count as documented. (#357)
- The model is told when a command in the background ends, during a turn or with a
  turn of its own, also one that Ctrl+B moved there or that you stopped in
  `/tasks`.
- `~/.claude/keybindings.json` changes keys, and `/keybindings` opens it.
- Plugins: skills, agents, hooks, MCP servers and programs from a folder
  (`--plugin-dir`) or a marketplace. `fdx plugin` and `/plugin` install and manage
  them, `/reload-plugins` takes changes into the session. Plugins of Claude Code
  are used only after you agree. (#354, #361)
- Task tools: the model keeps a task list with dependencies; Ctrl+T shows it,
  `/todos` all of it. It can propose plan mode with `EnterPlanMode`. The hooks
  `TaskCreated` and `TaskCompleted` run. (#356)
- Sandbox for commands: `/sandbox` or `sandbox.enabled` keeps the commands of the
  model, also `Monitor` and those in the background, inside the project, with
  bubblewrap on Linux and `sandbox-exec` on macOS. They write only there and in
  the folders you add, and do not read saved credentials. It is off by default.
  `enableWeakerNestedSandbox`, for containers, protects less. (#355)
- Commands in the sandbox reach the network through a proxy that checks the host:
  `sandbox.network.allowedDomains` and `deniedDomains`, and a question for every
  other host, which `strictAllowlist` refuses instead. It filters by name and does
  not look into TLS.
- `WebSearch` works without a search address when the provider is `anthropic` at
  Anthropic's own address: it uses the search tool of the API (10 USD for 1,000
  searches, counted in `/cost`), at most 200 calls a session, and takes
  `allowed_domains` or `blocked_domains`. Where nothing can search, the tool is
  no longer offered.
- An answer survives a bad network: a request that fails on the way or finds no
  room is sent again up to 10 times instead of 2, with growing waits
  (`CLAUDE_CODE_MAX_RETRIES`, `CLAUDE_CODE_RETRY_WATCHDOG`). When the connection
  breaks in the middle, what was complete is kept and a complete tool call runs
  once; a subagent and `fdx -p` go on by themselves.
- The status line says when nothing comes from the provider and counts down to the
  next try. `API_TIMEOUT_MS`, `CLAUDE_STREAM_IDLE_TIMEOUT_MS` and their relatives
  set the times; `fdx -p` tells of each retry with `system`/`api_retry`.
- Behind a company's proxy: `NODE_EXTRA_CA_CERTS` adds its certificate to those of
  the system, `CLAUDE_CODE_CLIENT_CERT` and its relatives show one of yours to the
  provider. Every request of fdx takes the same proxy, now also from `HTTP_PROXY`;
  this machine is reached without one. `/doctor` names proxy and certificates.
- `--debug`, `--debug=mcp,hooks` and `--debug-file <path>` write what a session does
  into a file: settings that count, each hook with its result and time, what MCP
  servers say, each request. Keys are left out. `DEBUG=1` and Claude Code's
  variables for level and folder count.
- `--safe-mode` and `CLAUDE_CODE_SAFE_MODE=1` start fdx without your and the
  project's CLAUDE.md, skills, plugins, hooks, agents, MCP servers, output styles,
  themes, keys and status line, to find which of them causes trouble. Permission
  rules, model, sign-in and the hooks of managed settings stay.
- `/doctor` and `fdx doctor` say what is wrong: settings files that are no JSON,
  with line and column, rules that match nothing, hooks whose program is missing
  or whose matcher names no tool, MCP servers that cannot start, and skills whose
  name is taken.
- Skills come from every folder up to the root of the repository, and from a
  folder below once a file there is used; `/folder:name` when the name is taken.
- `hooks` in the front matter of skills and agents. Those of a skill run from its
  use to `/clear`, those of an agent while it works. A project's skill follows the
  rule for its settings files; hooks of its agents always take your trust.
- `/skills` changes who sees a skill: Space, then Esc saves it as `skillOverrides`
  in the project's local settings.
- `model` and `effort` for one `Agent` call.
- `SendMessage`: the model goes on with a subagent that has finished, with all it
  knew, or tells one at work something; also after `--resume`. One that you stopped
  takes messages from you only. `ListAgents` names them.
- Managed settings: rules for everybody on a machine from
  `/etc/claude-code/` (macOS: `/Library/Application Support/ClaudeCode/`), as
  Claude Code documents them: `managed-settings.json`, `managed-settings.d/`,
  `managed-mcp.json` and `CLAUDE.md`. They win over every file and option, and the
  keys that count only there work, such as `allowManagedHooksOnly` and
  `strictKnownMarketplaces`. Only files that nobody but root can change count, and
  one that cannot be read ends the start with its name. `/status` shows that they
  are in force.
- A command that reaches its time limit goes on in the background instead of being
  stopped; the model gets the file with its output and hears of its end. A
  subagent's command moves after 3 minutes. `fdx -p` waits for commands in the
  background, 10 minutes each unless the model asks for more, and prints what the
  model says about their end; `json` output has the earlier answers in
  `earlier_results`.
- `bashOutputMaxChars`: how much of a good command's output the model gets.
- MCP servers can ask you something during a call, with a form or a link; the hooks
  `Elicitation` and `ElicitationResult` can answer. Only `http://` and `https://`
  links are opened.
- The model sees pictures that MCP servers return.
- fdx rings the bell or sends a desktop notification when a question or an answer
  waits for you: `preferredNotifChannel`, or "Local notifications" in `/config`.
- `keybindings.json` also has the actions for selected text, pages, the pickers and
  `/diff`.
- `fdx -p "/name ..."` runs a skill or a command of your own, and `/compact`,
  `/context`, `/cost`, `/model`, `/effort`, `/config`, `/mcp`, `/output-style` and
  `/rename`. The first line of `stream-json` names the `slash_commands`, `skills`
  and `agents`.
- Skills that come with fdx: `/simplify`, `/verify`, `/run` and
  `/fewer-permission-prompts`. Yours of the same name replace them;
  `disableBundledSkills` or `CLAUDE_CODE_DISABLE_BUNDLED_SKILLS=1` turns them off.
- `WaitForMcpServers` lets the model wait for a server that still connects, when
  tool search is off.

### Fixed
- Asterisks and underscores with blanks around them stay in an answer: `0 5 * * *`
  was shown as `0 5   *`.
- `/background` says so when the session does not answer and it is not known
  whether its scheduled prompts go on.
- A damaged or unreadable file with credentials is reported and never written over.
  Before, the next stored key replaced it, and all others were lost.
- Files with keys and passwords stay closed when the project is your home folder or
  you add it: no tool opens those of fdx, and those of other programs, such as
  `~/.aws` or `~/.vault-token`, need a yes or a rule. Searches, instruction
  files and copies for subagents leave them out.
- A command that can read the stored keys of fdx or Claude Code needs your yes each
  time, in every mode, also in auto and bypass mode. With `fdx -p` it does not run.
- A stored key or token with more than 2047 characters is no longer cut off.
- Commands in the sandbox cannot read a key that is stored while they run, and a
  project's settings cannot set an `FDX_AUTH_...` variable.
- `fdx -p` waits for subagents in the background, up to 10 minutes after the last
  answer (`CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS`), and the main agent answers with
  their results. What they said after its turn was lost.
- The database of the engine keeps at most about 4096 events for each conversation, as
  it was meant to; it grew without end. A long conversation from before loses only the
  oldest ones when it is opened, not its messages.
- The question for an edit shows the change as the file will have it: with line
  numbers and the lines around it. A line that stays is no longer shown as removed
  and added.
- A command for the background is asked about like one in the foreground: with its
  description, for the session, for the project and with auto mode. A yes for the
  session counts for both.
- Rows of subagents and background commands: no stray `·`, whole names, how a
  subagent ended instead of "Waiting for", and no text that is meant for the model.
- A conversation that was last open before 22 December (v4.0.35 or earlier) has its
  todo list, scheduled prompts, permission mode and agents again when you resume it.
  Later releases looked for them in another place and began without them. What was
  saved since then stays: for each conversation the newer one counts. Of such an old
  state nothing runs on its own: scheduled prompts whose time has passed are left
  out, those that are back are named once, and a goal, added folders and a looser
  permission mode are only named, so that you can set them again.
- Reading the output of a background command, or stopping it, no longer asks for a
  permission: starting it did.
- "Worked for 9s" counts the whole turn. The clock began anew after every question.
- After Esc in the middle of an answer the model still knows what it had said, also
  after a restart. The text was on the screen, but the next request left it out.
- `fdx -p --input-format stream-json` answers a subagent that asks for a permission
  between two messages; it waited for the next message. `permission_denials` has the
  id and the whole input of every call.
- Conversations in a folder with an apostrophe in its name, or with a very long
  path, are saved.
- `/debug` can read the log of the session, and Read the files that fdx keeps of long
  results. Both are outside the project, and Read refused them.
- The model learns that it can start a session on another machine over SSH
  (`spawn_ssh`), which its tool could do without saying so. (#368)
- `/rewind` could go back to a later prompt than the chosen one, or fail, when
  fdx had shown notices of its own. A file edited in several turns stayed as it
  was when going back to a later one of them. (#357)
- A server's MCP tools after the 64th were dropped without a word. The limit is
  1024 now. (#357)

### Security
- Questions for approval show more exactly what they are about, and all of it can
  be read: new files, subagents, the rules of a project's skill, the command of a
  project's MCP server. `↳` marks a row that only the width of the window broke.
  `fdx approval list` prints the whole operation.
- `deny` and `ask` rules such as `Bash(rm *)` missed the command behind `doas`,
  `watch`, `ionice`, `flock`, `eval` and `find -exec`, and behind options with a
  value of their own (`sudo -u bob rm`, `xargs -n 1 rm`, `env -u X rm`). They
  find it now, also with several in a row.
- `allow` rules such as `Bash(find *)` and `Bash(watch *)` no longer cover
  `find` with `-exec`, `-delete` and the like, nor what `watch`, `setsid`,
  `ionice` and `flock` run. A rule with the whole command does.

## 4.0.171 - 2026-12-25

### Added
- Prompts for later: the model can schedule them (CronCreate, CronList,
  CronDelete), once or repeated. `/loop` runs in the session. They are sent only
  while a window is attached or after `/background`; otherwise they wait, and
  `/resume` brings them back. `/tasks` lists and stops them. (#350)
- Output styles: `/output-style` lists and switches them. Five are built in, and
  your own Markdown files in `.claude/output-styles/` or `.fdx/output-styles/`
  work. A project's own styles wait for your trust. (#351)

## 4.0.170 - 2026-12-25

### Added
- `fdx mcp login NAME`, `fdx mcp logout NAME` and `/mcp login`: sign in to MCP
  servers with OAuth in the browser, or by pasting the address over SSH.
  `headersHelper` runs a command that prints the headers. (#352)

## 4.0.169 - 2026-12-25

### Changed
- `/clear` starts a new conversation as a new session instead of emptying this
  one, and `/resume` goes back. `/clear name` names the one you leave, `/new`
  does the same as `/clear`, and `/resume <id or name>` opens that conversation.
  (#353)

## 4.0.168 - 2026-12-25

### Added
- Settings of Claude Code that count now: `autoCompactEnabled`,
  `autoCompactWindow`, `attribution`, `includeCoAuthoredBy`, `language`,
  `editorMode`, `apiKeyHelper`, `verbose`, `showTurnDuration`,
  `terminalProgressBarEnabled`, `spinnerVerbs`, `prefersReducedMotion` and
  `cleanupPeriodDays`. For the provider `anthropic` also the variables
  `ANTHROPIC_BASE_URL`, `ANTHROPIC_MODEL`, `ANTHROPIC_DEFAULT_*_MODEL`,
  `ANTHROPIC_AUTH_TOKEN` and `ANTHROPIC_CUSTOM_HEADERS`. (#349)
- Under a turn of a second or more stands how long it took.
  `"showTurnDuration": false` takes that away. (#349)

### Changed
- Old conversations are deleted only when you set `cleanupPeriodDays`. (#349)

## 4.0.167 - 2026-12-25

### Added
- Instruction files work as in Claude Code: `~/.claude/CLAUDE.md`, `CLAUDE.md`
  and `.claude/CLAUDE.md` from the top folder down, `.claude/rules/` with
  `paths:`, and `@path` imports. fdx asks once before it reads an import from
  outside the project. `/memory` shows what was loaded, and why the rest was
  not. (#338)
- Git worktrees: `fdx --worktree [name]` (or `-w`) works in a checkout and branch
  of its own. One without work is removed at the end, one with work only after
  your yes. The model can enter and leave worktrees when you ask, and subagents
  with `isolation: worktree` get their own. A worktree has the trust and the
  local settings of its main checkout. (#347)

### Changed
- `AGENTS.local.md` is no longer read. (#338)

## 4.0.166 - 2026-12-25

### Added
- `/plan` turns plan mode on, `/plan <task>` also starts with the task, and
  `/plan open` opens the last plan in your editor. (#346)
- `/branch [name]` goes on in a copy of the conversation, and `/fork [prompt]`
  starts a copy as a session in the background. The original keeps its running
  turn, questions and checkpoints. (#346)

## 4.0.165 - 2026-12-25

### Fixed
- A session no longer stops answering after a turn that ends at once, such as a
  refused skill or a prompt that a hook blocks. (#348)

## 4.0.164 - 2026-12-25

### Changed
- `fdx -p` in a folder nobody has decided about uses the project's hooks,
  variables, MCP servers, skill commands and agents, as Claude Code does, and
  says so. Allow rules, added folders and permission modes still wait for your
  trust. In a folder you do not know, use `--bare` or do not use `-p`: a
  project's hook is a program with your rights. (#345)
- "No, exit" and `fdx trust revoke` are kept: `fdx -p` then uses nothing of that
  folder but what it forbids. `fdx trust grant` opens it. (#345)

## 4.0.163 - 2026-12-25

### Added
- Subagents of your own: files in `.claude/agents` or `.fdx/agents`, `--agents`
  and `--agent`. Explore, Plan and general-purpose are built in. (#335)

### Fixed
- Rows such as "Ran ..." are all shown while they happen, once each and in their
  place. (#343)

## 4.0.162 - 2026-12-25

### Added
- A status line from your own command: the `statusLine` setting, with several
  rows, colours and links. `/statusline <what it should show>` lets the model
  write it, `/statusline clear` removes it. A project's own status line runs only
  after your yes. (#341)

## 4.0.161 - 2026-12-25

### Changed
- Releases have no ready-made files for Macs any more. fdx still supports macOS:
  build it there from source. `install.sh` and `fdx update` say how, and a
  release that has Mac files can still be named. (#344)

## 4.0.160 - 2026-12-25

### Fixed
- A session you start works in the mode you asked for from its first message:
  `--permission-mode`, `--dangerously-skip-permissions` and `defaultMode` were
  lost between the start screen and the session. (#342)

## 4.0.159 - 2026-12-25

### Added
- `Read` shows the model pictures, PDF files and notebooks, and `@picture.png`
  attaches a picture. (#337)

### Fixed
- A picture attached in the terminal really reaches the model. (#337)

## 4.0.158 - 2026-12-25

### Changed
- A session that nobody has open answers permission requests by its mode, so one
  in `auto`, `acceptEdits` or bypass mode goes on working after you detach. What
  only a person can answer still waits. (#332)

### Fixed
- An answered permission request no longer expires after five minutes and denies
  what the agent asks at that moment. (#332)

## 4.0.157 - 2026-12-25

### Fixed
- A message of another session or program that names its sender arrives also
  while a terminal is attached. (#330)

## 4.0.156 - 2026-12-25

### Changed
- Bash runs in your own shell with your aliases, stops after 2 minutes (10 at
  most), keeps long output in a file, and a `cd` stays for the next command.
  (#339)
- Grep has context lines, `multiline`, `type` and `offset`, uses ripgrep when it
  is installed, and skips what `.gitignore` names. (#339)

## 4.0.155 - 2026-12-25

### Fixed
- Many events at once no longer crash an attached terminal or `fdx -p`. (#340)

## 4.0.154 - 2026-12-25

### Added
- The model's thinking shows as one line, and Ctrl+O opens it. Shift+Up and
  Shift+Down change the effort. Alt+T turns the thinking off or on where the
  model allows that. (#334)

## 4.0.153 - 2026-12-25

### Added
- MCP servers over HTTP, and `fdx mcp add`, `get`, `list` and `remove`. `/mcp`
  turns servers off and on. A server of the project asks before it is used, and
  again when its entry changes; the question names the variables it gets. As in
  Claude Code, some credentials are never sent to remote servers, and fdx says
  which. A server's prompts are commands. (#324, #327)
- fdx reads the settings, skills and commands a project or you have in
  `.claude/`. fdx's own file of the same scope wins. What loosens or redirects
  there waits for your yes, in folders you trusted before too. (#336)

## 4.0.152 - 2026-12-24

### Added
- You choose how much the model thinks: `/effort`, `--effort` or `effortLevel` in
  the settings, also for one skill or agent. "ultrathink" in a message asks for
  more once. (#333)

## 4.0.151 - 2026-12-24

### Changed
- `/compact` shows one line, with the summary behind Ctrl+O. The trust question
  names the folder once. (#331)

### Fixed
- An answer with one item on each line keeps its lines. (#331)
- "Interrupted" and "Compacted" stay in the conversation after a restart, and
  without SQLite a failed command no longer comes back with a green check. (#331)

## 4.0.150 - 2026-12-24

### Added
- `--add-dir`, `/add-dir` and `permissions.additionalDirectories` let a session
  read, edit, search and run commands in more folders than its project, under the
  same permission rules, also after a restart. (#321)
- Options for one run: `--system-prompt`, `--append-system-prompt` (both also
  with `-file`), `--settings`, `--setting-sources`, `--mcp-config`,
  `--strict-mcp-config`, `--tools`, `--disable-slash-commands` and `--bare`.
  (#322)
- `fdx -p` has `--json-schema`, `--max-budget-usd`, `--fallback-model`,
  `--include-partial-messages` and `--no-session-persistence`. (#326)
- `fdx -p` and `/cost` report the tokens and the cost the provider counted, and
  `null` for what is not known. `modelPricing` sets prices of your own. (#325)
- `--resume <id>` works from any folder, and fdx asks before it starts a server
  of the project's `.mcp.json`. (#328)

### Changed
- `--max-turns` counts the model's answers to one message, no longer the prompts
  from stdin. (#322)

### Fixed
- The model is told of plan mode before it tries anything. (#319)
- Deny and ask rules about files also apply to a command after `cd`. (#321)
- A long deny list for web search is no longer cut. One over 4 KB turns web
  search off and says why. (#321)
- When a new session does not open at once, fdx tries again and says why, and the
  text typed next is no longer taken for a new session's task. (#321)

## 4.0.149 - 2026-12-24

### Security
- Trusting a folder covers its hooks, and the question says so. In a folder you
  trusted before, fdx asks once and keeps them off until you say yes. (#320)

### Added
- Hooks work as in Claude Code: 23 events, and the types command, http,
  mcp_tool, prompt and agent, also from `.claude/settings.json`. (#314, #320)

## 4.0.148 - 2026-12-24

### Added
- `fdx "do this"` starts with that prompt, also with `-c` and `-r <id|name>`.
  `--model`, `--name`, `--session-id` (also a UUID) and `--fork-session` work in
  the terminal and with `-p`. New: `-v` and `fdx doctor`. (#312, #317)
- Settings that restrict a session hold: `disableAutoMode`,
  `permissions.denyInsteadOfPrompting`,
  `permissions.blockReadsOutsideWorkingDirectories` and its Writes twin,
  `allowedMcpServers` and `deniedMcpServers`. With `sandbox.enabled` and
  `failIfUnavailable` fdx does not start, because it has no sandbox. Other
  restrictions are named with their file and what to do instead. (#318)

### Changed
- No option is ignored any more: an unknown or unsupported one ends with a
  message and exit code 2 before anything starts, with `-p` too. `--session-id`
  with `--resume` or `--continue` needs `--fork-session`. (#312, #317)
- With `-p` an API error has `subtype` `success` with `is_error` true. (#312)
- A project can no longer turn on an MCP server that your own settings turned
  off. (#318)

### Fixed
- `fdx -p`: the prompt may stand anywhere, and piped input is added to it.
  Signals leave no session or command behind, and a session that was already
  running is not stopped. The limit of 2 minutes is gone. Lost output is an
  error, failures say why, and `result` is the final text. Very long prompts no
  longer fail. (#312)
- With `-p`, MCP servers start together, have 30 seconds (`MCP_TIMEOUT`,
  `MCP_TOOL_TIMEOUT`), are started again after they exit, and may return 50,000
  characters. (#312)
- `fdx -p --resume` could end with "interrupted" at once, and listing an empty
  folder was reported as an error. (#317)

## 4.0.147 - 2026-12-24

### Fixed
- A resumed conversation keeps its compaction: it starts from the newest summary
  and what came after it. The screen still shows everything, and `/rewind` to
  before the summary brings the turns back. (#323)
- The todo list and the permission mode survive the end of the session's process.
  Bypassing the permissions has to be asked for again. (#323)
- `fdx --resume ID` shows the permission mode the session is really in, and
  `--permission-mode` given with it takes effect. (#323)
- With the SQLite store, some sessions came back empty after `/clear` or
  `/rewind` and a restart. (#323)
- Longer prompts get through on a Mac. (#323)

## 4.0.146 - 2026-12-24

### Added
- `make fuzz`, and a CI job that runs every suite under AddressSanitizer and
  UndefinedBehaviorSanitizer. (#296)

### Changed
- WebFetch fetches public hosts only, reports a redirect to another host instead
  of following it, and stops at 2 MB or 25 seconds with a clear error. (#304)

### Fixed
- Broken or hostile text from models, MCP servers, files and the terminal can no
  longer hang, crash or mislead fdx. The approval shows the whole command, or how
  much is missing. Alt+[ no longer blocks the keyboard, and long pastes always
  end. Settings and tool rules that are too long are refused, not cut. (#296)
- One change in a long file is shown as one change. (#304)

## 4.0.145 - 2026-12-24

### Added
- The model knows which skills there are and loads one when it fits.
  `allowed-tools`, `disallowed-tools`, `disable-model-invocation`, `model`,
  `context: fork`, `paths`, `` !`command` `` and the documented variables except
  `${CLAUDE_EFFORT}` work in skills; a field without effect is named. New
  settings: `disableSkillShellExecution`, `skillListingMaxDescChars` and
  `skillListingBudgetFraction`. (#316)

### Fixed
- `/skills` shows its list again. (#316)

## 4.0.144 - 2026-12-24

### Fixed
- `fdx -p` runs in the permission mode it was given by `--permission-mode` or
  `permissions.defaultMode`, and plan mode is read-only there whatever is
  allowed. An unknown mode name is an error, and the output names the mode in
  force. (#315)
- `fdx -p --continue` no longer ends with an empty answer now and then. (#315)
- With a real provider the model can use Skill, TodoWrite, AskUserQuestion and
  ExitPlanMode. Skills of the project are found, and the footer of a question
  says what Enter does. (#313)

## 4.0.143 - 2026-12-24

### Added
- `docs/ux/parity.md` is the one table of what Claude Code documents and what fdx
  does. (#310)

## 4.0.142 - 2026-12-24

### Security
- Every documented permission rule works for deny, ask and allow: WebFetch
  domains, whole MCP servers, WebSearch, Agent types, Skill and Cd, and call
  parameters for deny and ask. An ask rule asks in every mode, also from a
  project's settings, and a project can turn bypass mode off. A rule that is not
  understood is named at the start, in `/permissions` and by `fdx -p`. (#311)

### Changed
- `--allowed-tools "*"` no longer approves everything. Use
  `--permission-mode bypassPermissions`. (#311)

## 4.0.141 - 2026-12-24

### Fixed
- What fdx itself had said in a conversation (answers of commands, errors,
  notices) stays after a visit to the Agents Hub or a restarted session. (#309)

## 4.0.126 to 4.0.140 - 2026-12-24

### Security
Use 4.0.135 or later: it has all of these.
- Permission rules look at every command of a line. A line with substitutions,
  loops, here-documents or output outside the project asks. A rule sees a
  command to its end, however long it is. (#294, #298)
- `Edit(...)` rules hold for the edits a model makes. (#292)
- Rules for files hold for every spelling of a path, for the file a link leads
  to, and for search results. (#299)
- A file tool that writes to a protected path (`.git`, `.fdx`, shell start
  files, `.mcp.json`) always asks, except in bypass mode. (#299)
- What a project's own settings allow waits until you trust the directory:
  allow rules, permission mode, hooks, key bindings, environment, provider and
  MCP servers. `fdx -p` still uses environment, provider and MCP servers, and
  warns about the settings it did not use. (#295)
- WebFetch checks the host that curl really connects to, on macOS too. (#294,
  #300)
- The arguments of the git tools are passed as text, never run by the shell.
  (#299)
- fdx's state folders are readable by you only, also those an earlier version
  made. (#299)

### Added
- Release files for Linux on arm64 and for Macs, arm64 and Intel. (#291, #293)
- `NotebookEdit` replaces, inserts or deletes one cell of a Jupyter notebook
  and leaves the rest of the file as it is. (#297)
- `/goal <text>` goes to the agent with every message until `/goal clear`.
  `/subtask <task>` gives a task to an agent of its own. `/btw <question>` asks
  an agent that can only read. Their reports come back into the conversation.
  (#297)
- `fdx agents [--json]`, `fdx session list --json` and
  `fdx mcp list|get [--json]`. (#297)
- Exit names the sessions that go on running. While fdx waits to try a request
  again, the status row shows the wait, the attempt and the HTTP status. (#301)
- Without a provider, the hub and the first answer say that answers are
  simulated, and how to connect one. (#306)
- The TUI sets the terminal window title (`✳ fdx · <project>`) and clears it on
  exit. (#282)

### Changed
- Any text typed in the hub is a task for a new session, so the shortcuts there
  are Ctrl and Alt keys now: Ctrl+N new, Alt+P model, Alt+T trust, Alt+D
  detach, Alt+A spawn, Alt+S twice stops an agent, Ctrl+X twice stops a session,
  Ctrl+C twice quits. Taking trust away asks first. (#306)
- Commands that only look at files of a trusted project (`ls`,
  `cat a.c | head`, `git status`) run without a question, in `fdx -p` too. An
  `ask` rule brings the question back. (#303)
- A session nobody is attached to and that has nothing to do ends its process
  after 60 minutes. The conversation stays, and `fdx --resume <id>` continues
  it. `[sessions] idle_stop_minutes` sets the time, 0 is never. (#301)
- "Always allow access to <dir>" is now "don't ask again (this project)" and
  saves a rule for the command shown, or for the MCP tool, only. (#299)
- In the New Session form Esc clears a text only when pressed twice, and Ctrl+Y
  brings it back. `r` in `/diff` asks before it reverts a file. (#308)
- A release is "latest" only once its Linux files are there. The Mac files
  follow some minutes later. (#293)
- `install.sh` and `fdx update` take the newest release that has the file for
  this platform when the latest has none yet, and say so. `fdx update` never
  goes back to an older version for that. (#293)
- `install.sh` says when a download was not checked, and why. (#291)

### Fixed
- fdx builds on macOS, starts sessions there, and checks who is on the other end
  of a session socket. (#291)
- A resumed, restarted or rewound session gives the model the conversation on
  the screen. (#301)
- A permission question asked before the TUI was attached is shown, a
  subagent's too, and the answer reaches the agent that asked. After an
  automatic answer no empty permission card stays. (#297, #299, #301)
- A session process that dies no longer traps the terminal or loses the prompt.
  `fdx session stop` is not undone by an open hub. (#301)
- Esc ends a request at once also while the model is silent, and queued messages
  go next. (#301)
- A long first prompt is no longer cut at 511 bytes, and a long answer no longer
  after 180 seconds. (#301)
- Keys typed before the first screen or while a session starts are kept, and so
  is text said while a terminal attaches. (#306)
- An answer that the server cut off is marked as incomplete. (#306)
- A killed session leaves no files with text of the conversation behind, and on
  Linux its request ends with it. (#306)
- `--disallowed-tools`, and deny and ask rules added with `/permissions`, reach
  the session that is already running. (#303)
- A deny or ask rule given with `/permissions` reaches every running session of
  the project, and one that did not take it is named. (#308)
- The rest of an answer is shown when you queue a message in the middle of it.
  (#308)
- Subagents that have ended no longer count against `max_concurrent`, and their
  end no longer shows the main turn as finished. (#297)
- Reading a folder or a named pipe as a file no longer ends or blocks the
  session. (#294)
- `fdx update --version <tag>` and `fdx update --help` work: they printed the
  version and the general help. With `--force` it also goes back to an older
  version.
- `make test` leaves the sessions of the user alone. (#301)

## 4.0.3 to 4.0.125

### Added
- `AskUserQuestion` lets the model ask up to four short questions. The
  question and options render in the approval pane, the answer field opens for
  typing, and the answer (or a dismissal notice) returns as the tool result.
  `ux_questions_text` is covered by `test_ux`.
- `/background` moves the current session to the Agents Hub, matching the
  Ctrl+B action: the TUI detaches from the conversation and the session keeps
  running.
- `/changelog [N]` shows the first N lines (default 40, capped at 500) of the
  project's `CHANGELOG.md`, falling back to `~/.config/fdx/CHANGELOG.md`.
  `ux_excerpt_lines` is covered by `test_ux`.
- The `Skill` model tool loads a discovered skill (project or user) into the
  conversation with its arguments substituted. `skills_invoke` is shared with
  the slash-command path and covered by `test_skills`.
- `/autocompact` opens an overlay with the current threshold and context usage;
  ←/→ picks off or 50-95% and Enter applies (Esc cancels). `/autocompact
  [on|off|N|status]` still sets it directly. Applying pushes the value to the
  attached session (`session.set_autocompact`) and the provider's live copy.
  `ux_autocompact_parse` and the slider helpers are covered by `test_ux`.
- `/copy [N]` copies the Nth latest agent reply (1 = latest, empty replies
  skipped) to the terminal clipboard via OSC 52 and reports the reply kind and
  size. `conv_nth_agent_reply` is covered by `test_conversation`.
- Ctrl+Z suspends the TUI: it restores the terminal first and repaints when
  the shell resumes it. `tests/pty_suspend.py` asserts the alternate-screen
  handoff and that the TUI still exits cleanly afterwards.
- `/color` resolves to `/theme` (Claude Code's color command maps to the
  fdx theme picker).

- The working status row shows an output-token counter (`↓ N tokens`) as the
  reply streams, estimated from streamed characters; `ux_estimate_tokens` and
  `ux_token_counter` are covered by `test_ux`.

- `ExitPlanMode` is declared to the model, so a real provider can present a
  plan and request approval instead of only the mock doing it. The engine
  already enforced plan mode and the approval channel; `test_agent_loop`
  checks the declaration.

- `/add-dir <path>` offers another directory's files in the `@` picker (shown
  by full path, walked in the background-free bounded way, max 8 dirs),
  `/add-dir remove <path>` drops one and `/add-dir` lists them.
- `fdx session logs <id>` takes `-n N` (show only the last N lines) and
  `-f`/`--follow` (keep printing appended lines until Ctrl+C), like tail.
- Shift+Enter sends a newline when the terminal reports it (kitty keyboard
  protocol `CSI 13;2 u` or xterm modifyOtherKeys `CSI 27;2;13 ~`), alongside
  Alt+Enter and Ctrl+J. `/terminal-setup` explains how to enable it in iTerm2,
  VS Code, Zed, kitty/WezTerm/ghostty and what to do on Terminal.app
  (`ux_terminal_setup_text`, covered by `test_ux`).
- `TodoWrite` tool and `/todos` command: the agent records a step checklist
  (content, status pending/in_progress/completed, optional activeForm) and the
  user sees it as `☐/◐/☑` rows with a done/in-progress summary. The list lives
  on the session engine (`todo.list` over IPC), is capped at 64 items and is
  validated before it is stored; `ux_todo_list_text` is covered by `test_ux`.
- The model can call the tools of connected MCP servers
  (`mcp__<server>__<tool>`), in both API dialects and through the usual
  approval gate. Agents can use a server at the same time, interrupting the
  agent ends its call, and servers get `FDX_SESSION_ID`.
- `/insights` writes a self-contained HTML report of recent session logs
  (`~/.local/state/fdx/sessions/*.log`, newest first, up to 100): per-session
  size, modified time and ERROR-line count, plus totals. The page builder is
  `ux_insights_html` (covered by `test_ux`); the report path is printed.
- `agent.send_message` takes `from` and `reply_to` for a message of another
  session or program: the model sees who sent it and that it has no authority of
  the user, and the conversation shows `Message from …`.
- `/focus` toggles a focus view of the conversation: the last user prompt,
  one line summarizing the tool runs after it, the final reply and any errors
  (`conv_focus_view`, covered by `test_conversation`).
- A message sent while the agent works reaches it after its current step
  instead of when the whole turn is over.
- `/loop <interval> <prompt>` repeats a prompt while the session is idle
  (`30s`, `5m`, `1h` or plain seconds; `/loop stop` ends it). The interval
  parser is `ux_interval_ms`, covered by `test_ux`.
- `fdx session logs <id>` takes `-n N` (show only the last N lines) and
  `-f`/`--follow` (keep printing appended lines until Ctrl+C), like tail.
- `SessionStart` hooks run (source `startup`, `resume` or `clear`), and what they
  print becomes context for the model.
- `/code-review [focus]` and `/security-review [focus]` send a review request
  for the working-tree diff to the agent (correctness/style vs security
  lenses), asking for file:line, risk and a suggested fix without editing.
  The prompts are `ux_review_prompt`, covered by `test_ux`.
- `/bug [description]` writes a pre-filled bug report (description, fdx
  version, OS, project, runtime, log path, provider/model, session) to
  `~/.local/state/fdx/bug-reports/` and points at the issue tracker;
  `ux_bug_report_text` is covered by `test_ux`.
- `/notifications` lists the current session notifications (newest first,
  sticky ones marked, dropped ones counted); `ux_toast_list_text` is covered
  by `test_ux`.
- `/statusline <template>` replaces the footer with your own text, using
  `{model}`, `{mode}`, `{cwd}`, `{session}` and `{project}` placeholders
  (`/statusline clear` restores the mode line). The template is saved to
  `~/.config/fdx/settings.json`; `ux_statusline_format` is covered by
  `test_ux`.
- `/findings` surfaces the session's code-review findings: no argument lists
  them (severity, file:line, description, waived marker, critical count),
  `/findings <id>` shows one with evidence and the suggested correction, and
  `/findings waive <id>` waives it. Formatting lives in `ux_review_list_text` /
  `ux_review_finding_text` (covered by `test_ux`).
- `/cd [dir]` changes the project directory the TUI works in (file `@`
  mentions, skills, memory, new sessions); bare `/cd` prints the current one.
  The attached session keeps its own project, and the message says so.
- The help overlay (`?`) scrolls with ↑↓/PgUp/PgDn/Home/End and says which
  rows are shown when the list does not fit, instead of silently cutting the
  last entries off on a short terminal (`ux_help_start_row`, covered by
  `test_ux`).
- `/reload-skills` re-scans `SKILL.md` files and rebuilds the slash-command menu
  without restarting, reporting how many skills are loaded.
- `/reload-skills` re-scans `SKILL.md` files and rebuilds the slash-command menu
  without restarting, reporting how many skills are loaded.
- `/focus` toggles a focus view of the conversation: the last user prompt,
  one line summarizing the tool runs after it, the final reply and any errors
  (`conv_focus_view`, covered by `test_conversation`).
- `fdx session logs <id>` prints a session's log file
  (`~/.local/state/fdx/sessions/<id>.log`, the same file the session process
  writes), completing the documented `logs` parity gap for background
  sessions. The id is validated, so no path traversal reaches the path.

### Fixed
- SSH fdx sessions now include the ssh child's own last error when forwarding
  fails (e.g. an sshd without Unix-socket forwarding reports
  `direct-streamlocal`), instead of only a generic connect message. The tail
  is bounded, has ANSI/control bytes stripped and the home directory redacted.
- The TUI restores the terminal (alternate screen, cursor, termios) on
  SIGTERM/SIGHUP/SIGQUIT as well as on normal exit, covered by a PTY test.
- SSH fdx sessions no longer fail with `handshake failed: connection error`
  when the forwarded socket is up before the remote session is listening:
  the connect, peer check and hello are retried for up to 3 seconds.
- The exit hint (`Resume this session with: fdx --resume <id>`) printed a
  garbled id because it read `ap.cur->id` after the session array had been
  freed. The id is copied before the frees; `tests/pty_smoke.py` now asserts
  the hint names a valid session.
- The TUI now distinguishes detaching from ending a session: `Ctrl+D` twice,
  `/exit` (also `/detach`, `/quit`) and `q` in the Agents Hub detach and leave
  sessions running, while `Ctrl+C` twice or `/stop` ends the attached session
  before exiting. Both paths restore the terminal and print the resume hint;
  a double press no longer survives other typing.
- Real endpoints (FDX-FIX-REAL-LLM): fdx no longer answers from the simulator
  when a provider is configured but incomplete; it uses the catalog's base URL
  or reports what is missing. OpenAI-compatible endpoints that reject
  `max_tokens` work. A listed provider keeps its own dialect and key variable
  for models outside the catalog. Error messages spread over several lines are
  shown, and 401/403 explain how to set the key. `fdx -p` warns when the
  answer is simulated, and a typed `/model NAME` switches the attached session
  and keeps a configured base URL.
  Switching the model keeps the conversation; the model used to start blank.
- `make` rebuilds the session program when a header changes; an incremental
  build after an update could produce sessions that exit at startup.

### Added
- `/recap` summarizes the conversation so far: message counts by kind, the
  tools that ran, and the last few prompts (`conv_recap_text`, covered by
  `test_conversation`).
- Mouse hover: moving the pointer highlights the row under it in popups,
  the Agents Hub, the task manager and the approval dialog, using the same
  hit-test tables as clicks (SGR any-motion tracking).

- Command surface parity: `/debug` prints the project, runtime and log paths,
  log level, provider/model/dialect and the attached session; `/cost` reports
  the session's token usage (provider-reported when available) and prompt-cache
  counts, noting that fdx has no price table; `/bg` sends the current session
  to the background like Ctrl+B.

- `/skills` lists the discovered skills with their source (`user`/`project`)
  and description, or explains where it looked when there are none
  (`skills_list_text`, covered by `test_skills`).
- Custom themes from files: `~/.config/fdx/themes/*.json` and
  `<project>/.fdx/themes/*.json` are loaded on startup (sorted by name, project
  after user so it wins on a clash). Each file is a `fdx.theme/v1` snippet or
  an `fdx.themes/v1` document; malformed files are skipped.
- `/init`: creates a starter `AGENTS.md` in the project root (project name,
  README excerpt, top-level layout, detected build/test command from
  Makefile/package.json/Cargo.toml/pyproject.toml/go.mod). It refuses to
  overwrite an existing `AGENTS.md` or `CLAUDE.md`; `text_project_memory()`
  builds the draft and is covered by `test_text`.

- User keybindings: the settings.json `keybindings` table remaps the global
  actions (`hub`, `transcript`, `search`, `model`, `tasks`, `paste_yank`),
  with a user binding winning over the built-in key.
- Transcript overlay (Ctrl+O): `[` dumps the fully expanded conversation to
  the terminal scrollback for native search, and `v` opens it in `$EDITOR` as
  a read-only view. Both share `conv_export_text`.
- MCP prompt argument UX: `/mcp prompt <server> <name>` shows each argument's required/optional marker, description and current value, validates unknown and missing arguments before calling the server, offers metadata-based completions for bare prefixes, and accepts `cancel` to abort. Golden 62 covers the form.
- MCP prompt invocation: `/mcp prompt <server> <name> [key=value ...]` calls `prompts/get` and inserts the returned messages into the input; required arguments, disabled/disconnected servers and server errors are reported instead. `mcp.prompt.get` is the IPC method behind it.
- MCP prompts are discovered (`prompts/list`, paginated), counted in `mcp.status`, exposed as `mcp.prompts` over IPC, and listed in the `/mcp` report as `prompt <name> - <description>` rows.
- Per-agent notes: `N` in the team panel edits a short note for the selected agent, persisted per project in `.fdx/settings.local.json` (`agentNotes`) with an atomic, merge-preserving write, unknown-key preservation and a 32-note cap (oldest pruned); corrupt entries are ignored on load and refused on save. Notes appear in the expanded row, the subagent transcript header, and Markdown/JSON roster exports/import diffs.
- Roster import duplicate policy: `D` in the diff view cycles keep-first (default), keep-last and merge-fields; merge-fields shows a preview of the resulting row in the warning line. `ux_roster_parse_policy` is covered in `tests/test_ux` and the import stays read-only.
- Team roster import validation: the diff view now warns precisely about duplicate agent names, unknown or missing fields, unrecognized statuses and mixed Markdown/JSON rows, without applying anything (first duplicate kept, bad rows skipped). `ux_roster_parse_ex` collects the warnings and `tests/test_ux` covers each case.
- Team roster diff detail: `I` imports a roster and now shows field-level changes per agent (status, task, parent, queued count) plus a summary bar. In the diff view `M`/`J` switch the rendered diff between Markdown and JSON and `C` copies it to the yank ring; it stays strictly read-only.
- Team roster import/diff: `I` opens a paste prompt for an exported roster (Markdown table or JSON); Enter shows a read-only diff against the current team (`+` new, `-` missing, `~` changed status/task, unchanged count). It never creates or modifies agents; `Esc` closes, PgUp/PgDn scrolls.
- Team roster export: `E` exports the current filtered/sorted/grouped view as Markdown (or `J` for JSON) with agent name, status, parent, elapsed, task and queued-message count. The result is copied to the yank ring; `C` copies again and `S` saves it to a project-relative file with confirmation.
- Team panel batch message and acknowledge: `M` composes one message for every marked agent (or the selected one) and reports per-agent results; `A` acknowledges all marked completed/failed agents and reports how many were acknowledged or skipped. Marks, filters, sorting and grouping stay intact.
- Team panel batch actions: `Space` marks agents (marks persist across search/filter/sort/group), `U` clears them, and `P`/`R`/`S` apply pause/resume/stop to every marked agent (or the selected one). Stop uses one batch confirmation and the footer reports each agent's result (`paused 2/2 · lead-1: ok · coder-2: ok`).
- Team panel sorting and grouping: `O` cycles default/status/elapsed/name and `G` cycles off/parent/status. Group headers are drawn above their rows, the selection follows the agent by name, and search/filter plus all actions keep working.
- Team panel search and filter: `/` searches agent name/task/status, `F` cycles all/running/paused/stopped/completed, `C` clears both, and the filtered rows keep their expanded details and actions (the selected agent is followed by name).
- Subagent message history: sends from the transcript are recorded with a timestamp and `queued`/`failed` status in the transcript's `Messages` section; `t` retries the newest failed message and updates its status. The inline composer is unchanged.
- Message from the subagent transcript: `m` opens an inline composer; `Enter` queues the text for the viewed agent (`agent.message`, which the session queues when the agent is busy) and `Esc` cancels. Completed/stopped agents show the message action as unavailable instead of opening it.
- Subagent transcript controls: `P` pauses, `R` resumes and `X` stops the viewed subagent (second `X` confirms, `Esc` cancels), using the existing agent manager APIs while the transcript content stays read-only. The header carries the agent's status and elapsed time, and action results appear in the footer.
- Structured subagent summary: `S` in the transcript builds a digest (status, elapsed, task, per-tool and total tool-call counts, errors, short timeline) in Markdown, JSON or plain text (`F` cycles the format), copies it to the yank ring, and toggles it off again; `s` saves it with the matching extension (`subagent-<name>-summary.md|json|txt`), while the plain transcript still saves as `.txt`. Live updates pause while the summary is held.
- Live subagent transcript: while the view is open, the background sweep fetches the selected agent's history and merges new messages/activity. Follow mode auto-scrolls; scrolling pauses it and shows `paused +N new`, and `f` toggles it back. Search, copy, save and parent/child navigation keep working on the updated lines.
- Subagent transcript tools: `w` toggles line wrapping, `Y` copies the whole transcript to the yank ring, and `s` saves it to a project-relative file with a two-step confirmation (absolute paths and `..` escapes are rejected by `ux_safe_project_path`).
- Subagent transcript navigation: `/` or `Ctrl+F` searches the read-only transcript (`n`/`N` cycle hits, matches highlighted and kept in view), `y` copies the current line onto the editor's yank ring (paste with `Ctrl+Y`), `p` opens the parent agent, `g` the lead, and `[`/`]` cycle nested child agents. Scrolling stays on `↑↓/PgUp/PgDn`.
- Subagent transcript view: `V` on a `Ctrl+T` row opens that agent's own conversation read-only, with a `From main / parent / agent` breadcrumb, elapsed status, `↑↓/PgUp/PgDn` scrolling and `Esc` back to the team panel. `engine_agent_history_json` serves the per-agent history over `agent.get_history`.
- Subagent task-panel actions: `S` stops (second press confirms), `M` composes a message that is queued through `agent.message`, `R` resumes when the agent is paused/stopped, and `A` acknowledges a completed agent. Each action is enabled or disabled from the agent's status, and the expanded row lists the states.
- Subagent task panel expansion: `Enter`/`Ctrl+O` on a `Ctrl+T` row shows the selected agent's parent, workspace, task, operation, restarts and queued messages, alongside its nested position and elapsed time.
- Subagent UI nesting: `agent.list` carries `elapsed_seconds`, the in-session team panel indents delegated agents under their parent and shows status, elapsed time and the current task/operation, and Agents Hub details rows indent by delegation depth.
- Agents Hub empty state now mirrors Claude's agents view: the lifecycle
  blocks stay visible with their explanations when nothing is running, above
  the create/detach hint.
- TUI warnings go to `<runtime>/logs/fdx.log` instead of the terminal, so an
  unreachable session's hello timeout no longer scribbles over the Agents Hub.
- MCP server actions: `/mcp reconnect|disable|enable <server>` reconnects a server, or stops/starts it. `mcp.reconnect`/`mcp.disable`/`mcp.enable` are controller IPC methods, and `mcp_reconnect`/`mcp_set_disabled` are covered in `test_mcp`. Disable/enable persist to `<project>/.fdx/settings.local.json` as `disabledMcpServers` with an atomic, merge-preserving write (`mcp_persist_disabled`); `FDX_MCP_PERSIST=0` opts out and keeps them session-only. Invalid existing JSON is refused rather than clobbered, and the file is written 0600.
- MCP visibility parity: `/mcp` reports configured servers (scope, connected/starting/disabled/disconnected), their command, discovered `mcp__server__tool` rows with descriptions, and resource topics. MCP tools are still discovery-only (not callable).
- Skills menu parity: `/` rows now show the skill's source (`(project)` or
  `(user)`) like Claude Code, and the frontmatter `argument-hint` appears
  beside the command name (`/arg-skill [name]`).
- Skill named arguments: `arguments: [first, second]` (inline or block list)
  in `SKILL.md` frontmatter maps typed words to `$first`/`$second`. Missing
  names render empty, indexed `$N` still stays literal when absent, quoting
  follows shell rules for both, and `$ARGUMENTS` keeps the raw typed string.
- Skills visibility parity: `user-invocable: false` in `SKILL.md` frontmatter
  now hides the skill from the `/` menu, as Claude Code does.
- Skill name conflicts now follow Claude Code precedence: a user skill wins
  over a project skill with the same name (within one source the first sorted
  directory wins), and `/` rows label the winner's source (`(user)` or
  `(project)`).
- Automatic respawn of a dead Agents Hub session: when a session's socket
  disappears without a clean shutdown, the TUI restarts it under the same id
  in the background (history and logs preserved), shows `SIGKILL; respawning
  (n/3)…` / `respawned` on its row, and backs off exponentially (2s, 4s, up to
  30s) for at most three attempts. Opt out with `[sessions] auto_respawn =
  false` or `FDX_AUTO_RESPAWN=0`; the explicit `fdx session restart` path is
  unchanged.
- Agents Hub session stop (`Ctrl+X`): the first press arms a confirmation
  (`ctrl+x to confirm`, four-second timeout, `Esc` cancels) and the second
  stops the selected session in the background, keeping its row under
  `Stopped`. Restart remains `fdx session restart`.
- MCP result rendering: `tools/call` output now labels and bounds every content type - text, resource links, embedded resources, images/audio (size + "not rendered"), unknown types, and `structuredContent` - capped at 16 KiB with a truncation notice. Errors keep the server text inline.
- MCP tool calls: `mcp__<server>__<tool>` invocations now execute through the
  engine's normal permission gate and reach the stdio server
  (`mcp_call_tool`). The approval card names the server and tool, previews the
  JSON arguments (bounded, UTF-8 safe), offers allow once/session/project/auto
  or deny with feedback, and a failed call is summarized inline.
- Agents Hub grouping parity: lifecycle headers are selectable rows,
  `Alt+↑/↓` jumps between groups, `Enter` collapses or expands one (collapsed
  headers show their count), and the selection follows its row by identity
  when status changes re-sort the list.
- Agents Hub filter (`Ctrl+F`): narrows the session list by id, task,
  project, state or lifecycle section, keeps the selection on its session
  when the list reorders, and shows an explicit "no sessions match" state.
- Agents Hub model picker (`M`): the same catalog rows as `/model` (context
  hints, current `✔`) plus `default · Reset to configured default`, applying
  only to new sessions started from that window and never to the attached
  session.
- `/model` parity: catalog rows show the model's context window (e.g.
  `Anthropic · 200k ctx · ...`) and the current row shows its base URL plus
  context; `Ctrl+S` applies the pick to the attached session only, leaving the
  process default (new sessions) unchanged.
- Agents Hub inline reply composer (`Space`): the message is addressed to the
  session it was opened on, `Enter` sends it through `agent.send_message`
  (claiming the controller lease when needed), and `Esc` cancels. Stopped,
  failed or unreachable sessions explain why the composer did not open.
- Agents Hub `Ctrl+S` compact view: one flat row per session with its status
  and current task inline, mirroring Claude's toggled agents view.
- Agents Hub details pane: `J`/`K` select a subagent and `X` stops it via
  `agent.stop`, with the row's status refreshed in place (`Stopped`). The
  pane's controller lease is claimed for the request when no controller
  client is attached, like the existing spawn path.
- Enforced plan mode with plan approval: the permission mode is owned by the
  session (`session.set_mode`, shown in hello/status so reattach reflects it)
  and the engine refuses writes, commands, `git.commit` and non-read-only MCP
  tools while in plan mode - before always-allow rules or auto-approve config,
  and for subagents, which inherit the mode. `ExitPlanMode` presents the plan
  through the approval channel; approving switches to accept-edits or manual,
  rejecting keeps planning and returns the user's comment to the model.
- Headless/SDK surface (`docs/ux/headless-sdk-reference.md`):
  `--output-format stream-json` (init, assistant and result events),
  `--input-format stream-json` (NDJSON user messages, one turn each),
  `--max-turns`, `--allowed-tools`/`--disallowed-tools` and
  `--permission-mode` (headless approvals answered by policy), and
  `--session-id`/`--resume`/`--continue` in print mode. Covered by
  `tests/test_headless`.
- Tool suite parity with Claude Code (`docs/ux/tool-suite-parity.md`): a
  `Glob` tool with `*`/`?`/`[...]`/`**` matching and newest-first results;
  `Grep` gains regular expressions, `path`, `glob`, `-i`, `-n`, `output_mode`
  and `head_limit`; `Edit` now requires a unique match and supports
  `replace_all`; `Read` returns `cat -n` line numbers; `Bash` accepts a
  `timeout`.
- Working agent loop for external models: requests declare fdx's tools with
  JSON schemas and carry a system prompt, in both dialects. Tool calls and
  results are recorded as valid pairs, including parallel, failed, denied and
  cancelled calls.
- Project memory with Claude Code's precedence: user memory
  (`~/.config/fdx/AGENTS.md`/`CLAUDE.md`), project memory from every parent
  directory down to the root (`CLAUDE.md` or `AGENTS.md`, nearest last), and
  local memory (`CLAUDE.local.md`/`AGENTS.local.md`). Files may import others
  with `@path` lines (depth 5, cycle-safe); each file is capped at 32 KB and
  never read from outside the project (or `$HOME` for user memory).
- Context management: provider history auto-compacts at a configurable share
  of the context window (`[agent] context_window`, `autocompact`, default 85%),
  asking the model for a structured summary (goal, decisions, files, state,
  next step) and replacing the oldest turns with it while keeping the newest
  complete turns and every tool call/result pair intact. `/compact [focus]`
  does it on demand (the summary stays in the Ctrl+O transcript), `/clear`
  resets the model history too, and `/context` shows the live breakdown
  (system prompt, memory, tools, history, prompt cache, window) with the
  provider-reported input tokens next to the estimates; `/memory` lists the
  loaded memory files. The context limit comes from the model catalog unless
  `context_window` overrides it.
- The Messages mock rejects unpaired tool history, gains `--strict` (tools and
  system prompt required) and `MOCK_STEPS` for scripted agent loops; covered by
  `tests/test_agent_loop`.
- User-configurable lifecycle hooks from `settings.json` (Claude Code
  parity): `PreToolUse`, `PostToolUse` and `Stop` matcher groups, JSON
  stdin payloads, exit-code semantics (0 proceed, 2 block, other non-zero
  warn), timeout kill, regex matchers on tool names, project-hook trust
  gating and a `/hooks` listing. See `docs/ux/hooks-reference.md`.
- External editor for the prompt (`Ctrl+X Ctrl+E`): opens the draft in
  `$VISUAL`/`$EDITOR` (fallback `vi`) with the terminal suspended and
  restored afterwards; a failing editor or an empty result keeps the draft.
- Multi-entry kill ring in the prompt editors: consecutive kills append,
  identical repeats are deduped, and `Alt+Y` yank-pops through older kills
  (wrapping) after a `Ctrl+Y` yank.
- Provider HTTP retries: transient failures (HTTP 429, retryable 5xx and
  curl transport errors) are retried up to 3 attempts with bounded
  exponential backoff and jitter, honoring `Retry-After` and cancellation.
  A failed attempt never appends a partial assistant turn to the history.
- `MOCK_FAULT=<status>x<count>[:ra=<seconds>]` fault injection in the local
  Messages mock, covered by `make mock-check` and `tests/test_provider_retry`
  (part of `make test`).
- `@` file picker backed by a background project index (up to 50,000 files):
  `git ls-files` with ignore rules inside a work tree, a bounded walk
  elsewhere. Matches are ranked, the true match count is shown, and partial
  indexes are labelled.

- Session rewind/checkpoints: `/rewind` (or fast double Esc on empty input)
  lists the conversation's user messages and restores the conversation to
  just before one, putting that prompt back in the input; Tab also reverts
  the file changes made since. `agent.rewind` is a controller IPC method,
  covered by `tests/test_rewind`.
- Saved-conversation picker: the selected entry's last message is previewed,
  `Ctrl+R` renames it, `Ctrl+D` archives it and `Ctrl+A` shows archived
  entries. The title/archive overlay is a sidecar, so it works for both
  storage backends and never rewrites a conversation.

### Changed
- The release version now comes from the latest git tag at build time:
  `fdx --version`, `fdx-session --version`, `--help` and the TUI header print
  the full release (for example `4.0.35`) instead of the hardcoded `4.0`.
  Builds without git fall back to `4.0`, and `make FDX_VERSION=...` overrides
  it. Consecutive agent responses in the conversation view are separated by a
  blank line.
- External models: `Write` replaces existing files, `Read` takes `offset` and
  `limit`, `Grep` searches file content, and `Glob` is no longer mapped to a
  directory list. A task may take `max_iterations` steps (was 12) and ends with
  a clear message at the limit. HTTP errors show the server's message.
- `auto_approve_reads = false` now asks before read tools too.
- Accepting a file mention keeps the `@` and quotes paths with blanks
  (`@"my notes.txt"`); Enter on a complete or unmatched mention sends the
  prompt.

### Fixed
- `/rename` persists through `session.rename`, so a renamed session keeps its
  title in the session metadata and the resume picker instead of only in the
  TUI's local copy.
- The provider API key is passed to `curl` through a pipe instead of its command
  line, where other local processes could read it.
- `@` picker: files past the first 200 were unreachable, and the picker never
  opened in the middle of a prompt.
- Backspace in the `@` and `/` menus brings filtered-out entries back.
- The `@` picker no longer follows symlinks out of the project.
- `src/engine/core.c` is no longer hidden by the `core.*` ignore pattern, so
  a fresh checkout builds again (CI had been failing on the missing file).
- Command tool (`run`, build, test, git) reads output as fast as the command
  writes it; it was limited to about 150 KB/s, so large logs hit the timeout.
- `server & echo started` returns when the shell exits instead of when the
  background child does, and the child keeps running.
- Output over 256 KB ends with a truncation line instead of being cut silently.
- `!` shell mode runs the whole command line (only the first word was run) and
  shows stderr in the transcript; over-long commands are refused, not cut off.
- Content search works when the process cwd is not the project root, and no
  longer reads through symlinks that leave the root.
- A session that accepts connections but never answers no longer freezes the
  TUI. Discovery and health probes run on a background worker with short
  timeouts; such a session is shown as `not responding` in the Agents Hub,
  probed less often, and picked up again when it recovers. Startup and quitting
  no longer wait for it either.
- Discovery no longer blocks on a session whose connection backlog is full, and
  no longer leaks its result list on every scan.

## [4.0.2] - 2026-12-21

### Changed
- Release workflow now always cuts a patch release on every merge to main.

## [4.0.1] - 2026-12-21

### Added
- Subagent spawning (`spawn_agent` / `wait_agent`): parent linkage, isolated
  workspaces, inherited capabilities and delegation-depth limits.
- Agents Hub details pane (`Tab`) and inline subagent spawn (`A`).
- PTY regression for the background-shell crash (`make shell-check`).
- Repo-wide provider reference and mode-mapping documentation.

### Fixed
- Shell worker empty-output underflow and self-aliased summary use-after-free.
- Shell and session-creation workers are joined before TUI teardown.
- `fdx session attach <id>` CLI routing, Ctrl+End variants, wheel scrolling,
  Shift+Tab dispatch and 3-byte UTF-8 input encoding.

## [4.0.0] - 2026-12-21

Claude Code interaction-model parity on the Phase 3 execution engine and
the Phase 2 multi-session runtime.

### Added

- FDXSession SSH transport: `spawn_ssh` starts a remote `fdx-session` in a
  private runtime directory and forwards its Unix socket with `ssh -L` only.
  The local socket is checked for owner and `0600` after binding, SSH options
  are allowlisted, and the handle advertises ephemeral/no-registry/
  no-reconnect capabilities. Host-key, auth and timeout failures clean up the
  socket, child and directory; see `docs/remote-sessions.md`.
- Rule-framed input area with the input anchored between its separators.
- Slash-command and file-mention menus with measured columns, overflow
  badges (`↓ N more`), wrapped selected descriptions and `…` truncation.
- Permission-mode pills in the footer and Shift+Tab cycling
  (manual -> accept edits -> plan -> bypass permissions).
- Help overlay (`?`), transcript viewer (`Ctrl+O`) with line/page/keyboard
  scrolling and a `lines X-Y of Z` readout.
- Agents Hub lifecycle sections (Needs input / Working / Ready / Completed /
  Stopped), urgency ordering, responsive fallback, `Space` to reply and
  `Ctrl+R` to rename a session (persisted through the session IPC).
- `/model` provider catalog: Anthropic, xAI, OpenCode, OpenAI, Google and
  the built-in mock, switchable on the running session over IPC.
- HTTP provider runtime for the Anthropic Messages dialect and
  OpenAI-compatible `chat/completions` endpoints, with per-dialect prompt
  caching (explicit Anthropic breakpoints, stable prefixes elsewhere).
- Claude-Code-style JSON settings support (`~/.config/fdx/settings.json`,
  project and local `.fdx/settings*.json`, `$FDX_SETTINGS`).
- fdx ASCII mascot header in the Claude Code header style.
- SGR mouse-wheel/touch scrolling across transcript, conversation, hub and
  menus.
- Local mock Anthropic/OpenAI endpoint and tmux lab tooling for reference
  capture (`tools/`).

### Fixed

- Flat-file storage now snapshots at turn boundaries, so a killed session
  restores its conversation history on restart.
- Runtime-directory validation no longer inspects or chmods ancestors of an
  explicit `FDX_RUNTIME_DIR`.
- 3-byte UTF-8 code points were mis-encoded in the input renderer.
- Provider environment overrides were ignored when no config file existed.
- Modified `~` key sequences (Ctrl+End/Ctrl+Home) were mis-parsed.
- Shift+Tab was never dispatched.
- New Session screen is framed and shows a placeholder; Right arrow
  attaches from the Agents Hub.

### Changed

- Assistant responses use `●`; spinner frames and cadence match the
  captured Claude Code sequence.
- Conversation footer is a single Claude-style mode/hint row.

## Earlier milestones

- **3.0** - coding-agent execution engine: orchestrator, task board,
  isolated workspaces, quality review, integration and persistence.
- **2.0** - multi-session runtime: one independent session process per
  session over Unix domain sockets, with a reattachable TUI client.
