# Conversation rendering study

Same prompt in real tmux (120x40) against Claude Code 2.1.336 and fdx, with the
gateway from `/data/workspace/.fdx-gw.env` (never printed). Prompt: read a
missing file, read README.md, then reply in three short paragraphs ending in a
very long wrapping line.

Captures:

- `claude-conv-01.txt`
- `fdx-conv-01.txt`

Observed:

- Both wrap the user prompt with a two-space continuation and both wrap the
  long final line to the same width.
- Claude consolidates the two reads into `Read 2 files · 1 failed`; fdx shows
  the failed read and the successful read as separate tool rows with an error
  detail.
- The clear rendering defect: the completed fdx read still carried
  `⎿ Waiting for the model` under its ✓ marker. That text is request status,
  not a tool result.

Fix: the TUI mirror no longer falls back to a transient
`Waiting for the model/provider` operation under a completed activity, and a
reloaded history drops that detail too. `ux_transient_activity` is unit tested.
Remaining differences (tool-row verbosity and the assistant-text bullet after
tool results) are larger presentation changes left for follow-up.
