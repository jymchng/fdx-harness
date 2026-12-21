# Claude Code tool interaction reference

Reference: Claude Code v2.1.336, 100x32, local mock API emitting a `Read`
tool call (`captures/33`, `animations/tool-01`).

## Observed sequence

1. Assistant text: `● I'll read the README file now.`
2. Tool running: `  Reading 1 file…` (2-space indent, no bullet, present
   participle + ellipsis).
3. Global spinner continues: `✢ Beaming… (0s · ↓ 3 tokens)`.
4. Tool done: `  Read 1 file` (past tense, no ellipsis).
5. Follow-up assistant text streams (`● I'm a local mock ...`).
6. Completion line `✻ Brewed for 2s · done 8:29 AM`.

Notable: the tool call is consolidated into one line; no arguments, paths,
output body or result marker are shown in the default view. "Reads are
consolidated" (the directive's fdx convention) matches this.

## Tool with a permission gate (Bash)

When the tool needs approval, the conversation shows the assistant text and
then a modal permission dialog (see `claude-code-permission-reference.md`).
Approving continues the same turn; the command output does not appear in the
transcript in the captured view (it is summarized).

## Not observed

- Failures and error text.
- Parallel or consecutive tool calls.
- Expanded tool details (Ctrl+O transcript was not exercised).
- Write/Edit diffs.
- Subagent tool calls.

## fdx comparison

fdx renders `⏺ Tool(args)` plus a `⎿` result line and groups repeated tool
calls (`⏺ Read ×3 (ctrl+o to expand)`), with expandable details. The
reference's default view is more compact (summary only). fdx keeps richer
detail by design; where the directive requires "consolidated into one
line", fdx's grouped form is the analogous behaviour.
