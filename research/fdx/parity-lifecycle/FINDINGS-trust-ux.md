# Trust management UX: reference vs FDX extension

Reference: Claude Code 2.1.336. Evidence for its trust behavior is the
earlier trust study in this directory (`60-71`, `FINDINGS-trust.md`).

## What the reference exposes

- Only the startup prompt (`No, exit` / `Yes, I trust this folder`), plus the
  post-decline message.
- Trust is stored per canonical directory as
  `projects[<path>].hasTrustDialogAccepted` in `~/.claude.json`.
- There is no in-TUI trust manager: no list, revoke or reset command was
  found; revoking means clearing the stored flag (capture `70` shows the
  prompt returning after doing that).
- Nested projects are independent: only the exact directory entry is read.

No new tmux capture is needed for this card because the previous study
already established that the reference has no management surface to capture.

## FDX extension

- `/trust` in a conversation, or `T` in the Agents Hub, opens
  `ST_TRUST_MANAGER`.
- It shows the current project's canonical path and whether it is trusted,
  explains that trust is per canonical directory, and lists every trusted
  directory.
- Keys: `↑↓` select, `r` revoke the selected directory, `R` twice reset all,
  `g` trust the current directory, `Esc`/`q` back.
- Nested handling is explicit: a trusted parent is reported in the startup
  prompt but never inherited. Trusting the child directory is the opt-in and
  survives revoking the parent (`tests/test_trust.c` covers this).
- Visual golden `43-trust-manager` pins the view; the startup prompt remains
  golden `42-workspace-trust`.
