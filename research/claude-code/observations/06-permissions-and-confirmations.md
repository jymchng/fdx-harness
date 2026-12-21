# 06 - Permissions and confirmations

Reference: Claude Code v2.1.336, tmux captures at 100x32. In-session
permission prompts could not be reached; the workspace-trust confirmation
and the login flow were observed instead.

## Workspace trust dialog (observed)

Capture: `captures/05-agents-view-100x32.txt`,
`06-trust-dialog-yes-selected.txt`.

```
────────────────────────────────────────────────────────────────────────────
 Accessing workspace:

 /data/home/fdx

 Quick safety check: Is this a project you created or one you trust? (Like
 your own code, a well-known open source project, or work from your team). If
 not, take a moment to review what's in this folder first.

 Claude Code'll be able to read, edit, and execute files here.

 Security guide

 ❯ No, exit
   Yes, I trust this folder

 Enter to confirm · Esc to cancel
```

Measured structure:

- One full-width rule at the top; no bottom rule and no box.
- A 1-column left margin on all text.
- Options: `❯ ` marker on the selected row, 2-space indent for the other.
- Default selection is the safe choice (`No, exit`).
- Down moved the marker to `Yes, I trust this folder`; Enter confirmed.
- Footer `Enter to confirm · Esc to cancel` is 1-space indented.

This is the only confirmation dialog actually observed. Numbered
allow/deny prompts, "always allow", scope selection and risk styling are
UNKNOWN.

## Login method selector (observed)

`❯ 1. ...` numbered list with descriptions separated by ` · `; Up/Down moved
the marker. See `07-menus-and-selectors.md`.

## fdx comparison

fdx's permission screen (`research/fdx/captures/20-approval-100x32.txt`) is
a bordered card:

```
✻ fdx / Permission Required

 ╭─ Permission required ──────────────────────────────────────╮
   Create file
   notes.txt
   The agent wants to create the file notes.txt.

   ❯  1. Yes
      2. Yes, and don't ask again (session)
      3. No, tell fdx what to do differently (esc)
   Tab to add a comment
 ╰────────────────────────────────────────────────────────────╯
```

Differences from the observed Claude trust dialog: boxed card vs open
rule; numbered options vs plain options; extra action (always allow);
comment field. Because the in-session Claude permission prompt was not
observable, these are recorded as differences from the trust dialog, not
as proven deviations from the permission prompt.
