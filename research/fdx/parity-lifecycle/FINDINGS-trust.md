# Workspace trust parity study

Date: 2026-12-22. Reference: Claude Code 2.1.336, tmux 3.5a, socket
`fdx-parity-u`. A throwaway `HOME=/data/tmp/trust-home` kept the real config
untouched. No key is written to this directory.

## Reference flow (captures 60-71)

1. Fresh HOME: theme picker, custom-key confirmation and security notes come
   before trust. With an existing HOME the trust dialog is the first screen.
2. Prompt (63):
   `Accessing workspace: /path`
   `Quick safety check: Is this a project you created or one you trust? ...`
   `Claude Code'll be able to read, edit, and execute files here.`
   Options: `❯ No, exit` (default) and `Yes, I trust this folder`.
3. Declining (64) prints
   `Claude Code didn't start because this folder isn't trusted.`
   and exits to the shell. Esc does the same (71).
4. Declining is not remembered: the prompt returns next launch (65).
5. Accepting enters the main UI (66) and writes
   `~/.claude.json` -> `projects["/abs/dir"].hasTrustDialogAccepted = true`.
6. A relaunch in that directory skips the prompt (68); another directory
   still prompts (69); clearing the flag prompts again (70).
7. There is no restricted read-only mode: No/Esc exits. Trust is per
   canonical directory.

## fdx before (72)

fdx had no workspace-trust gate: it started the Agents Hub and could create a
session that reads, edits and executes files in any directory.

## fdx after (73-76)

- First interactive run in an untrusted directory shows a trust screen with
  the same wording and default `No, exit`.
- Yes remembers the canonical directory in
  `$FDX_TRUST_FILE` or `~/.config/fdx/trust.json`
  (`{"version":1,"trusted":["/abs/dir"]}`) and continues to the hub.
- No/Esc exits with
  `fdx did not start because this folder isn't trusted.`
- A trusted relaunch skips the screen (75); `fdx trust revoke <dir>` prompts
  again; `fdx trust list|grant|status|reset` manage the sidecar.
- Headless `-p` runs and non-interactive subcommands are unchanged.
