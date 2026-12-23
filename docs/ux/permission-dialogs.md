# fdx UX — Permission and Approval Dialogs

Sources: official permissions reference `[DOCS]`; `--permission-mode`
flag values `[OBSERVED --help]`; fdx code `src/permissions.c`,
`src/engine/approvals.c`, approval UI in `src/app.c`/`src/render.c`
`[FDX]`; golden screen 10 + visual screen 21-part-A `[FDX]`.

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
  `permissions.disableBypassPermissionsMode: "disable"` refuses bypass.
- Rule evaluation: **deny → ask → allow**, first match wins; rules
  `Tool` or `Tool(specifier)`, wildcards `Bash(npm run *)`,
  `WebFetch(domain:example.com)`, `mcp__*`.

## fdx permission card (measured, golden `10-permission-request.txt`) `[FDX]`

```
✻ fdx / Permission Required
 Create file
╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌
 notes.txt
    1 created by fdx agent on <TIMESTAMP>
    2 task: create notes.txt
╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌
 │ The agent wants to create the file notes.txt.

 Do you want to proceed?
 ❯ 1. Yes
   2. Yes, and don't ask again (session)
   3. No, tell fdx what to do differently (esc)
 Tab to add a comment

  Esc to cancel · Tab to amend · Enter to confirm
```

- Placement: full-screen card in the reference's bordered style
  (`permission`-token border color), opened immediately when the approval
  arrives (mid-run approvals switch the screen without losing transcript
  state).
- Preview: the fenced block under the target shows what will change —
  numbered content for a create/write, `-`/`+` lines for an edit — bounded
  to 12 lines / 2 KiB. The reference shows the same content inside its fence,
  so the user never approves a write blind. Real tmux captures of Claude Code
  and fdx for the edit, shell and denied-command flows are in
  `research/fdx/parity-permissions/`.
- Options: file approvals keep three (Yes / session-allow / No). Exec
  approvals (`run`, validation commands) add the reference's two extra
  choices: **always allow access to the project directory from this
  project** (a `Bash(*<project dir>*)` allow rule written to the
  project's `.fdx/settings.local.json`, never the user config) and
  **switch to auto mode** (approves and sets the session mode to `auto`).
  `❯ ` marks the selection; the exec card is golden `10c-exec-approval`.
- Keys: `1-N` direct select, ↑↓ navigate, Enter confirm, **Esc =
  decline**, **option 3 opens a feedback field first**: the note is
  returned to the model with the denial (Enter sends it, empty Enter or
  Esc declines without one), matching the reference's "What should Claude
  do instead?" prompt. **Tab opens a comment field** (stored with the
  approval response, shown in the card), **Shift+Tab cycles the session
  permission mode** (pill renders in the input area:
  `⏵⏵ accept edits on` / `⏸ plan mode on` / `⏵⏵⏵ bypass permissions on`).
- Footer mirrors the available actions contextually.

## Remembered permissions `[FDX]`

- "don't ask again (session)" persists for the session only: the approval
  stores the exact invocation key (`tool:argument`, one shared
  `perm_remember_key` format) in the agent manager, so a repeated
  identical call stops prompting. Same session-scope semantics as the
  reference `[DOCS]`.
- "always allow access to <dir> from this project" is deliberately a
  different scope: it writes a `Bash(*<project dir>*)` allow rule to the
  project-local `.fdx/settings.local.json`, so it survives restarts for
  this project but does not follow the user to other projects. It does
  not override a `deny` rule, destructive commands still prompt, and
  network commands still prompt unless explicitly allowed. Covered by
  `test_permissions_engine` (dir-scoped allow runs, unrelated path does
  not) and `test_agent_loop` (session remember skips the second prompt).
- Bash-pattern allows persist via fdx's `permissions.allow` config with
  the same deny → ask → allow evaluation order (fdx engine, unit-tested
  in `test_permissions`/`test_permissions_engine`).

## Mode behavior `[FDX]`

| fdx mode | Auto-approves | Note |
| --- | --- | --- |
| manual | nothing | default |
| accept edits | non-destructive file edits/writes and `mkdir`/`touch`/`mv`/`cp`/`ln` | destructive ops still prompt |
| plan | nothing (read-only exploration) | plan approval at the end |

### Plan approval (`ExitPlanMode`) `[FDX]`

In plan mode the engine refuses every write tool and every execute tool that
is not a plain inspection command (and MCP tools that are not known read-only)
without prompting; reads, listings, searches and read-only shell commands
(`ls`, `grep`, `git status`, … - one simple command, no redirects, pipes or
write flags) keep working, as do the read-only network tools (`WebFetch`,
`WebSearch`). Network tools still follow the network policy: with
`[permissions] network = false` they prompt (or are denied by a rule) exactly
like a network shell command. The reference behaves the same way: `ls` runs in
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
| auto | everything non-destructive | fdx has no classifier; same guard as bypass |
| don't ask | nothing — auto-declines whatever would prompt | allow rules still run |
| bypass | everything non-destructive | destructive ops **always** prompt |

An explicit `deny` rule wins over every mode; an `ask` rule always
prompts, even in auto/bypass; an `allow` rule skips the prompt. Network
commands (`curl`, `wget`, `ssh`, `git push`, ...) prompt even when
commands are auto-approved, unless `[permissions] network = true` or an
allow rule covers them.

`[DEVIATION]` (security rule, mission §11): fdx's security model stays
authoritative — destructive operations (worktree deletion, `git push`,
external network in tools) prompt in EVERY mode, including bypass. The
reference's `bypassPermissions` skips prompts; fdx deliberately keeps
the stronger rule while preserving the visual/interaction conventions.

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
