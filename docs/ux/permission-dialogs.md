# Permission questions and modes

What fdx asks, how you answer, and what each mode lets through. How to write rules:
[permissions.md](../permissions.md). In the code: `src/permissions.c`,
`src/engine/approvals.c`; the dialog is in `src/app.c` and `src/render.c`.

Marks: `[DOCS]` Claude Code's documentation, `[FDX]` how fdx does it.

## Reference prompt interaction `[DOCS]`

- The prompt states what Claude is about to do (tool + parameters);
  options typically: **Yes** / **Yes, and don't ask again** / **No**;
  file-modification "don't ask again" lasts for the session; Bash/WebFetch
  "don't ask again" saves a rule.
- Keys: arrows move; **Tab on Yes/No opens a comment field**; Enter
  submits; Tab again closes; Shift+Tab closes the field or selects
  session-allow; **Esc = No (decline)**; Left/Right cycle dialog tabs.
- Permission modes: `default (Manual)` / `acceptEdits` / `plan` /
  `auto` / `dontAsk` / `bypassPermissions`; Shift+Tab cycles the common
  four in the observed order (`manual -> accept edits -> plan -> auto`),
  and the other two are reachable with `--permission-mode`, the
  `permissions.defaultMode` setting or `/permissions mode <name>`.
  `permissions.disableBypassPermissionsMode: "disable"` refuses bypass,
  `disableAutoMode: "disable"` auto (the cycle skips it, and the dialog has no
  "switch to auto mode").
- Rule evaluation: **deny → ask → allow**, first match wins; rules
  `Tool` or `Tool(specifier)`, wildcards `Bash(npm run *)`,
  `WebFetch(domain:example.com)`, `mcp__*`.

## fdx permission dialog (golden `10c-exec-approval.txt`) `[FDX]`

```
● I'll create the marker file.

────────────────────────────────────────────────────────────────────────────────
 Bash command
╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌
 touch hello
╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌

 Do you want to proceed?
 ❯ 1. Yes
   2. Yes, and don't ask again this session
   3. Yes, and don't ask again in this project
   4. Yes, and switch to auto mode
   5. No

 Esc to cancel · Tab to amend
```

- Placement: at the bottom, where the prompt was, as high as its text; the
  conversation it belongs to stays visible above. The status line and notices
  wait until it is answered. A question of another conversation than the open
  one (in the agents view) names its session in the heading.
- All of the command is there. When it does not fit on the screen, a line says
  how many rows are missing, and PgUp and PgDn scroll it.
- Only an answer to what is on the screen counts. Keys typed before the
  question was drawn are not taken for one: text goes to the prompt, Enter does
  nothing. Every new question starts at `1. Yes` with an empty note.
- Preview: the fenced block under the target shows what will change: numbered
  content for a create or write, `-` and `+` lines in red and green for an edit.
  Up to 32 KB of it scroll; of more, the first line says how much is `NOT SHOWN`.
  A question about `Agent` or `SendMessage` has the task or message and the other
  arguments, one about a project's skill the rules it brings, one on each row. Real tmux captures of Claude Code
  and fdx for the edit, shell and denied-command flows are in
  `research/fdx/parity-permissions/`; those of this dialog in
  `docs/evidence/ui-2/`.
- A `│` note gives a reason only when it says more than the title and the
  command: a hook, a protected file, the network, a way out of the sandbox.
- Options: file approvals keep three (Yes / session-allow / No). Exec
  approvals (`run`, validation commands) add the reference's two extra
  choices: **don't ask again in this project** (an allow rule for exactly
  this command, or for this MCP tool, written to the project's
  `.fdx/settings.local.json`, never the user config) and
  **switch to auto mode** (approves and sets the session mode to `auto`).
  `❯ ` marks the selection; the exec card is golden `10c-exec-approval`.
- Keys: `1-N` direct select, ↑↓ navigate, Enter confirm, **Esc =
  decline**, **No opens a note first**, written into the answer itself
  (`3. No, use a safer path`): it is
  returned to the model with the denial (Enter sends it, empty Enter or
  Esc declines without one), matching the reference's "What should Claude
  do instead?" prompt. **Tab does the same on a Yes** (stored with the
  approval response), **Shift+Tab cycles the session
  permission mode** (pill renders in the input area:
  `⏵⏵ accept edits on` / `⏸ plan mode on` / `⏵⏵⏵ bypass permissions on`).

## Remembered permissions `[FDX]`

- "don't ask again this session" persists for the session only: the approval
  stores the exact invocation key (`tool:argument`, one shared
  `perm_remember_key` format) in the agent manager, so a repeated
  identical call stops prompting. Same session-scope semantics as the
  reference `[DOCS]`.
- "don't ask again in this project" is deliberately a different scope: it
  writes a `Bash(<command>)` allow rule to the project-local
  `.fdx/settings.local.json`, so it survives restarts for this project but does not follow the user to other projects. It does
  not override a `deny` rule, destructive commands still prompt, and
  network commands still prompt unless explicitly allowed. Covered by
  `test_permissions_engine` (the saved command runs, another one in the
  same directory does not) and `test_agent_loop` (session remember skips the second prompt).
- Bash-pattern allows persist via fdx's `permissions.allow` config with
  the same deny → ask → allow evaluation order (fdx engine, unit-tested
  in `test_permissions`/`test_permissions_engine`).

## Mode behavior `[FDX]`

What happens to a call that no rule mentions. "runs" is without a question.

| Call | manual | accept edits | plan | auto | don't ask | bypass |
| --- | --- | --- | --- | --- | --- | --- |
| read, list, search in the project | runs | runs | runs | runs | runs | runs |
| write or edit a file | asks | runs | refused | runs | declined | runs |
| write to a protected path (below) | asks | asks | refused | asks | declined | runs |
| file tool outside the project and its [added folders](#added-folders), or through a link that leads outside | refused | refused | refused | refused | refused | refused |
| command line that only looks at files of a trusted project (below) | runs | runs | runs | runs | runs | runs |
| `mkdir`, `touch`, `mv`, `cp` on unprotected paths of the project | asks | runs | refused | runs | declined | runs |
| any other command | asks | asks | refused | runs | declined | runs |
| network command, `WebFetch`, `WebSearch` | asks | asks | the tools ask, commands are refused | runs | declined | runs |
| MCP tool | asks | asks | refused unless known to be read-only | runs | declined | runs |
| destructive command (`rm -rf`, `git reset --hard`, `sudo`, ...) | asks | asks | refused | asks | declined | asks |
| question to the user | asks | asks | asks | asks | declined | asks |

- A `deny` rule stops the call in every mode, an `ask` rule asks in every mode.
  An `allow` rule lets a call run, except a destructive command and a write to
  a protected path.
- `fdx -p` has nobody to ask: what would ask is declined.
- Protected paths are what other programs run or trust: `.git`, `.fdx`,
  `.claude`, `.vscode`, `.idea`, `.husky` and similar folders, shell start
  files, `.gitconfig`, `.npmrc`, `.mcp.json` (`perm_path_protected`).
- A command line is judged by each command in it; one fdx cannot follow
  completely asks. Commands get the environment of fdx, like in Claude Code:
  a key exported in the shell is visible to them. Hooks do not get variables
  that look like secrets.

#### Commands that only look

`ls`, `cat`, `grep`, `git status` and the like are treated as the read tools are:
they run without a question in every mode, also in `fdx -p` and in a pipe or a
list (`git log --oneline | head`, `cd src && ls`). One function decides
(`perm_reads_unasked`), and only when all of this holds:

- the directory is trusted (`fdx trust`), and neither `auto_approve_reads = false`
  nor `mode = "always_ask"` is set;
- no rule speaks about the line. An `ask` rule brings the question back
  (`/permissions ask Bash(ls *)`), a `deny` rule stops it;
- every command in the line is one that only looks, with options fdx knows to be
  harmless. An option it does not know asks. So does one that writes, starts a
  program, follows links (`grep -R`, `find -L`) or takes file names from a file;
- every path is inside the project once links are followed, and not protected.
  Patterns are expanded first (`cat *.c`), and are not taken at all by commands
  with an option that writes or runs something (`find`, `sort`, `sed`, `git`);
- nothing is written: only `/dev/null` and `2>&1` may follow a `>`;
- fdx can follow the whole line: no variables, substitutions, loops, subshells or
  here-documents, and at most 10,000 characters;
- `git` runs in the project's own repository, not after a `cd`;
- if a `deny` or `ask` rule is about reading files, commands that show files they
  do not name (`grep -r`, `rg`, `git diff`, `cat *`) ask.

fdx asks where Claude Code's documentation does not: for paths that are protected,
for variables in general, in a directory that is not trusted, for `git config` and
`git remote show`, for `diff` on folders, and for a search text that looks like a
path outside the project (`grep /etc`). `awk` and `jq` ask as well, because their
programs can read other files or the environment.

#### Added folders

A session can work in more folders than its project:

- `fdx --add-dir ../lib ../docs`, also with `-p`: for the session it starts or resumes;
- `/add-dir ../lib` while it runs, `/add-dir remove ../lib` to take it back;
- `permissions.additionalDirectories` in the settings: for every session. In a
  project's own files it counts only after you trusted the folder.

An added folder is treated like the project: the file tools read and write there,
commands that only look run without a question, and each mode does what the table
above says. Protected paths stay protected, also when you add one of them
(`~/.config/fdx`), a link may not lead out of it,
and `deny`, `ask` and `allow` rules with a relative path (`Read(secrets/**)`)
count in each folder. `/path` means the project only, `//path` any place.

The session keeps the folders after a restart, and its subagents have them. A
subagent with a workspace of its own asks before it writes there. Files in an
added folder are named by their absolute path; a search of the project does not
cover them. `CLAUDE.md`, settings, hooks and skills in it are not loaded. `/`,
network paths under `/net` and a folder inside the project cannot be added.

#### Differences

Where this differs from Claude Code's documentation: it also approves `rm`, `rmdir`
and `sed` in accept edits mode; in auto
mode its classifier also decides about destructive commands and protected files,
where fdx still asks ([auto mode](auto-mode.md)); its bypass mode asks only for critical removals.

### Plan approval (`ExitPlanMode`) `[FDX]`

In plan mode the engine refuses every write tool and every execute tool that
is not a plain inspection command (and MCP tools that are not known read-only)
without prompting; reads, listings, searches and read-only shell commands
(`ls`, `grep`, `git status`, … - one simple command, no redirects, pipes or
write flags) keep working, as do the read-only network tools (`WebFetch`,
`WebSearch`). Those two ask first. The reference behaves the same way: `ls` runs in
plan mode while `touch` is blocked (`research/fdx/parity-plan-policy/`). The model ends its turn with `ExitPlanMode(plan)`, shown as
`Ready to code?` with the plan text (PgUp/PgDn scroll) and three choices:

| choice | effect |
| --- | --- |
| 1. Yes, manually approve edits | leaves plan mode, switches the session to `manual` (the safe default, matching the reference's "Yes, and switch to default (ask each time)") |
| 2. Yes, and accept edits | leaves plan mode, switches the session to `acceptEdits` |
| 3. No, keep planning (or Esc) | stays in plan mode; the optional Tab comment is returned to the model |

Press `e` on the plan dialog to edit the plan text in `$VISUAL`/`$EDITOR`
before deciding. The edited plan and any Tab comment are sent to the model
with the decision (`ux_plan_note`), so a revision request carries the exact
changes the user wants. The reference (Claude Code 2.1.336, tmux captures in
`research/fdx/parity-plan/`) offers no in-dialog editing - Tab, `e` and Ctrl+G
do nothing there - it only prints the plan in a box after `No` and takes
feedback as the next message; fdx keeps that feedback path and adds the edit.
It also shows the plan in the dialog (scrollable) and offers the extra
accept-edits choice, but defaults to the same conservative manual approval.

A rejection leaves the plan visible in the transcript as a bordered block under
`Rejected the plan` (golden-tested in `test_plan_mode`), so the next message can
refer to it. The mode stays `plan`, which makes that next message planning
feedback: the model revises instead of acting. This mirrors the reference
capture (`cc-plan-02-rejected`, `research/fdx/parity-plan/`), which boxes the
plan and stays in plan mode after `No`.

While a plan is being revised the dialog keeps every revision: the header
shows `Revision N/M`, ←/→ switch between them, and `d` shows the diff against
the previous one. The decision applies to the revision on screen: when it is
not the newest, the note sent to the model carries the selected plan so the
next planning turn works from exactly what the user approved or rejected.

Subagents inherit the mode, so a delegated worker cannot write either.

### What is shown is what runs

A question shows all of a command, of the arguments of an MCP tool and of the
command of a project's MCP server: what does not fit is counted and scrolls with
PgUp and PgDn. A `↳` in the first column, where no text of the command can stand,
marks a row that goes on from the one above because the window is narrow; without
it a new line begins. `fdx approval list` prints the operation with all of its command or
path, but not the content of a file: read that in the question itself. The tool of
`--permission-prompt-tool` gets the arguments unchanged. Blanks stay as they are. A tab, a control character, an invisible
character, one that turns the writing direction, a blank that is not a space and
a mark on another letter stand as their number, `<0009>` or `<202E>`. Letters of
scripts that are written from right to left are shown as they are, and the
terminal orders them. Keys that were typed before the question was drawn do not
answer it: letters go to the prompt, the others are dropped.

### Stricter than Claude Code

Destructive commands ask in every mode, also in bypass mode; Claude Code's bypass
mode asks only for critical removals. `[permissions] network = false` in
`config.toml` (the default) makes network commands (`curl`, `ssh`, `git push`, ...)
ask in manual and accept edits mode also where commands are approved; an `allow`
rule or `network = true` lets them run.

## Mid-run approval arrival `[FDX]`

Approvals arrive over the session's event stream; the card opens without
interrupting the rest of the run; declining (Esc/3) returns to the
conversation with completed work kept; approving resumes the exact tool
call (approval state machine unit-tested in `test_approvals`).

## Testing `[FDX]`

`test_approvals` (approval lifecycle over IPC), `test_security`
(permission enforcement, path boundaries), PTY smoke (approval card with
numbered options; allow-once flow creates the file), visual screens 10
(card) and 21 (card after resize — held-state determinism).
