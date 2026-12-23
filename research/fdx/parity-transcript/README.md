# Ctrl+O detailed transcript study

Real Claude Code 2.1.336 in tmux (120x40), captured with
`tmux capture-pane -e -p`:

- `claude-aa-01-tools.txt` - compact tool view after read + update + bash.
- `claude-aa-02-ctrl-o.txt` - detailed transcript (Ctrl+O): per-block
  timestamps, full `Read(path)`, `Update(path)` diff and `Bash(cmd)` result
  blocks.
- `claude-aa-03-scrolled.txt` / `claude-aa-04-exit.txt` - scrolling and
  Ctrl+O exit back to the conversation.
- `fdx-aa-01-ctrl-o.txt` - fdx before this change.

The detailed view is a strict superset of the compact view: tool arguments
and results are expanded, while the normal conversation stays compact. fdx
now mirrors that with a transcript-only `expanded` field on activity rows
(bounded to 2 KB of arguments and 12 KB of result per call, 16 KB per row),
rendered only when the Ctrl+O view is active. The normal 3-line collapse
still applies to the compact detail in both views.
