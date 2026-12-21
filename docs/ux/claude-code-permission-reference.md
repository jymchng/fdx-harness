# Claude Code permission reference

Reference: Claude Code v2.1.336, 100x32, tmux.
Captures: `captures/42..49`, `47-plan-permission-after-notice.raw.txt`.
The permission dialog was reached by running a `Bash` tool call in plan mode
against the local mock API.

## The dialog (OBSERVED)

```
 Bash command
 Create a marker file
╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌
 touch /data/tmp/perm-demo
╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌
 │ Auto mode needs your confirmation for this command.
 │ 3 consecutive actions were blocked. Please review the transcript before continuing.
 │
 │ Latest blocked action: Auto mode could not evaluate this action and is blocking it for
 │ safety — run with --debug for details
 ⚠ Claude Code will automatically block this request in 1:59, to avoid holding up an unattended
 session

 Do you want to proceed?
 ❯ 1. Yes
   2. Yes, and always allow access to /data/tmp from this project
   3. No

 Esc to cancel · Tab to amend · ctrl+x r to report unwanted prompt
```

Measured structure:

- No box. A 1-column left margin for the headline, question and options.
- Headline: tool kind (`Bash command`) then a human description.
- `╌` (U+254C) fences, full width, around the exact command.
- Reason block in a ` │ ` gutter (space, U+2502, space), wrapped.
- ` ⚠ ` warning line, wrapped with a hanging margin.
- Blank line, ` Do you want to proceed?`, numbered options, `❯` marker.
- One footer line: `Esc to cancel · Tab to amend · ctrl+x r to report unwanted prompt`.
- A countdown auto-block (`1:59`) exists for unattended sessions.
- Default selection is `1. Yes` here (the safe default was `No` in the
  workspace-trust dialog).
- Up/Down moved the marker; option 3 selected; Enter on option 1 executed
  the command (the marker file was created).
- No SGR escapes were present in the raw capture: the dialog is rendered
  with default colors and box-drawing structure.

## Related confirmations

- **Workspace trust** (`captures/05`): top rule only, `❯ No, exit` default,
  `Yes, I trust this folder`, footer `Enter to confirm · Esc to cancel`.
- **Mode cycle**: auto -> manual -> accept edits -> plan -> auto, shown as
  `⏵⏵` / `⏸` pills in the footer.
- **Gateway notice**: with a non-Anthropic base URL the app explained that
  auto-mode classifier billing does not apply to `127.0.0.1:8978`.

## fdx comparison

fdx's dialog was restyled in this delivery to this structure: headline,
`╌` fence, fenced command/path, `│` reason gutter, optional `⚠`,
`Do you want to proceed?`, numbered options and a single footer
(`Esc to cancel · Tab to amend · Enter to confirm`). Differences:
fdx keeps its permission header row, uses `(session)` scope wording, and
has no auto-block countdown. fdx's security policy (always prompt for
destructive operations) is unchanged.
