# Permission rules and modes

What each mode asks about, the permission card and added folders:
[ux/permission-dialogs.md](ux/permission-dialogs.md).

`Shift+Tab` goes from manual to accept edits, plan, bypass permissions and auto.
On the way from plan to auto, bypass mode holds until you press the key again.
`permissions.disableBypassPermissionsMode: "disable"` and `disableAutoMode:
"disable"` take one out. `dontAsk` is chosen with `--permission-mode`,
`permissions.defaultMode` or `/permissions mode <name>`. Destructive commands (`rm -rf`, `git reset --hard`,
`sudo`, ...) ask in every mode, also in bypass mode.

## Rules

`permissions.allow`, `permissions.deny` and `permissions.ask` accept string arrays
in any of the [settings files](settings.md) (and in `[permissions]` in `config.toml`, one
rule per key). Rules use Claude Code's syntax: `Tool` or `Tool(specifier)`, with
`*` wildcards; in `deny` and `ask`, `"*"` is every tool. They are evaluated **deny
→ ask → allow, first match wins**, before the mode/class policy; a `deny` stops
the tool even in bypass mode, `ask` always prompts (in every mode; `dontAsk` and
`fdx -p`, where nobody can answer, decline) and `allow` skips the prompt
(destructive commands still prompt). With no matching rule the normal mode/class
behaviour applies. A rule that fdx does not understand has no effect and is named
with the reason: when a session opens, in `/permissions`, and on stderr by `fdx
-p`.

A `Bash(...)` rule is about one command. fdx splits a line at `;`, `&&`, `||`,
`|`, `&` and newlines: `allow` needs every command to be covered by a rule or to
only inspect files of the project (`head`, `grep`, `git status`, ...), and output
redirected into the project's unprotected files. A line it does not follow
completely (substitutions, subshells, loops, here-documents) asks. `deny` and
`ask` apply when any command in the line matches, nested ones included. Only
`Bash`, `Bash(*)` and a rule that is the whole line word for word allow a line
without this check. Without any rule, a line that only looks at files of a trusted
project (`ls`, `cat a.c | head`, `git status`) runs without a question in every
mode; an `ask` rule brings the question back. Details:
[ux/permission-dialogs.md](ux/permission-dialogs.md).

**Programs that run others.** `deny` and `ask` also find a command behind a program
that runs its arguments: `sudo`, `doas`, `env`, `xargs`, `watch`, `setsid`,
`ionice`, `flock`, `exec`, `eval`, `nohup`, `nice`, `timeout`, `stdbuf`, `time`,
`command`, `builtin`, `busybox` and `find -exec`, with their options and several in
a row. In `allow`, a prefix rule such as `Bash(find *)` or `Bash(watch *)` does not
cover `watch`, `setsid`, `ionice`, `flock` or a `find` that runs, deletes or writes
something; that takes a rule with the whole command.

**A Bash rule is not a wall around a program.** As in Claude Code, `Bash(rm *)` does
not stop `/bin/rm x`, `sh -c 'rm x'`, or a runner such as `npx`, `docker exec` or
`ssh`, nor what a script or a variable (`$X`) runs. For that, use the
[sandbox](sandbox.md), or let a `PreToolUse` [hook](ux/hooks-reference.md) look at
the whole command.

**Files outside the project.** Read, Grep, Glob, LS, Write, Edit and NotebookEdit ask
before they touch a file outside the project and its [added
folders](ux/permission-dialogs.md). Bypass answers that itself, and in
[auto mode](ux/auto-mode.md) the classifier does; accept edits does not. In `fdx -p` the call is refused, and the answer names the rule
that would allow it.

| `allow` rule | Outside the project |
|---|---|
| `Read`, `Edit` | every file |
| `Read(*)`, `Edit(*)`, `Read(docs/**)` | none: a pattern without `//` or `~/` is about the project |
| `Read(//srv/data/**)`, `Edit(~/notes/**)` | that folder. `Read(...)` is also for Grep, Glob and LS, `Edit(...)` also for Write and NotebookEdit |

A symbolic link counts by its own path and by the file it leads to: `allow` needs a
rule for both, `deny` and `ask` for one. fdx does not write through a link out there
and names the target instead. If a path leads elsewhere by the time the file is
opened, nothing is read. The keys, credentials and settings of fdx, `settings.json`
and `settings.local.json` in any `.fdx` or `.claude`, `/proc` and `/dev` stay closed
whatever the rules and answers say, and a search leaves them out.

Files with the secrets of other programs, such as `~/.aws`, `~/.vault-token` or a
private key in `~/.ssh` ([the list](sandbox.md)), need a yes or a rule also when they
are in the project, because it is your home folder or has it as an added folder.
Searches leave them out.

```json
{
  "permissions": {
    "allow": ["Bash(git diff:*)", "Bash(npm run *)", "Read(./docs/**)"],
    "ask":   ["Edit(./src/**)"],
    "deny":  ["Bash(rm -rf *)", "mcp__github__delete_*"]
  }
}
```

| Rule | Covers |
|---|---|
| `WebFetch(domain:example.com)` | pages of exactly this host; `*.example.com` is every subdomain (not the host itself), `*` elsewhere stays between two dots |
| `WebSearch` | web searches |
| `mcp__github`, `mcp__github__*` | every tool of one MCP server; `mcp__github__get_*` some of them; `mcp__*` (only `deny` and `ask`) every server |
| `Agent`, `Agent(researcher)` | starting subagents, or those of one type; Claude Code's names (`Explore`, `Plan`, `general-purpose`) stand for the matching role |
| `Skill(deploy)`, `Skill(deploy *)` | one skill, without or with arguments; a `deny` or `ask` covers both |
| `Bash(run_in_background:true)`, `mcp__db__query(env:prod*)` | a call with this value of a parameter; only `deny` and `ask`. The command, path or URL of a tool has its own form above |
| `Cd(~/work/**)` | where `/cd` may go: `deny` refuses, and with an `allow` rule only allowed folders are left. `//` is an absolute path, `/` or no prefix the project |

An `allow` rule needs the name of its tool: `*` in the name works only after
`mcp__<server>__`. `"disableBypassPermissionsMode": "disable"` under `permissions`
turns bypass mode off, also from a project's settings.

Other settings of Claude Code that restrict something. A project's file can add
one, never lift yours:

| Setting | Effect in fdx |
|---|---|
| `disableAutoMode: "disable"` (also under `permissions`) | no [auto mode](ux/auto-mode.md): not at the start, not with `Shift+Tab`, `/permissions mode` or a permission card |
| `permissions.denyInsteadOfPrompting` (not from a project) | what would ask is refused and the turn goes on; the model has no `AskUserQuestion` and `ExitPlanMode` |
| `permissions.blockReadsOutsideWorkingDirectories` | a command that may read outside the project, or that fdx cannot follow, asks in every mode, whatever the rules allow; the file tools are refused outside the project |
| `permissions.blockWritesOutsideWorkingDirectories` | the file tools write nothing outside the project, and do not change a `settings.json` or `settings.local.json` in `.fdx` or `.claude` either. It does not limit commands |
| `allowedMcpServers`, `deniedMcpServers` | entries `{"serverName": "x"}`, `{"serverCommand": ["cmd", "arg"]}` and `{"serverUrl": "https://*.example.com/*"}`; the lists of all files count together, a denied server never starts, and an empty allow list leaves none |
| `disabledMcpServers` in your own settings | the server stays off, whatever a project's `enabledMcpServers` or `mcpServers` says |
| `disabledMcpjsonServers` | these servers of a `.mcp.json` never start; wins over every approval |

The `sandbox` settings are in [sandbox.md](sandbox.md). A setting that fdx knows and
does not follow, such as `availableModels` or `deniedModels`, is named with its
file and what to do instead: when a session opens, in `/doctor`, and on stderr by
`fdx -p`.

## Names of tools in rules

Tool names accept fdx's own names and the Claude Code aliases: `Bash` (`run`,
`terminal.*`, `test.run`, `build.run`, `git.*`), `Read` (`read`, `list`, `search`,
`glob`, `grep`, `fs.stat`, `ci.*`), `Edit` (every tool that changes a file; as an
`allow` rule not `delete`), `NotebookEdit` (`notebook.edit`), `Write` (`write`,
`create`), `Delete` (`delete`), `Task` (`spawn_agent`, `wait_agent`) and
`WebFetch` (`web.*`; as an `allow` rule only `web.fetch`). Every other tool has
the name the model sees (`Agent`, `WebSearch`, `TodoWrite`, `LS`, ...). MCP tools
keep their `mcp__server__tool` names, so `mcp__github__get_*` works directly. A
`Bash(...)` specifier matches the command line (`git diff:*` is the legacy prefix
form; `ls *` is also the bare `ls`); `Read`/`Edit`/`Write` specifiers match the
path below the project, however it is written, and the file a link leads to;
`deny` and `ask` also match a bare name at any depth, everything in a folder, the
results of searches and the files that commands like `cat` name. `/permissions`
opens a dialog with the rules that count here and the folders of the workspace: a
new rule is typed and saved in the file you choose, and Enter on a rule names its
file and deletes it. Rules of Claude Code's own files, of managed settings, of
`config.toml` and of the command line are only shown. `/permissions allow|deny|ask
[user|project|local] <rule>` adds one without the dialog. A rule that would do
nothing is refused with the reason. A deleted rule ends at once in this session, in
others when they start again. A
`deny` or `ask` rule also holds at once in every running session of the project
(of every project for `user`), whoever has it open; a session that did not take it
is named.
