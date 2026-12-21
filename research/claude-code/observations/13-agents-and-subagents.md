# 13 - Agents and subagents

## Observed: background-agent management ("agents view")

Entry: `claude agents` (a CLI subcommand). Before the view opens, the
workspace-trust dialog appears for a new directory. After trusting:

```
 ▐▛███▛█   Claude Code v2.1.336
▝▜██████▀  New sessions: Opus 5.5 · medium effort · ~/fdx
 ▝▝   ▝▝   nothing running

  Needs input
  Sessions that have a question or need your decision land here

  Working
  Sessions at work, even after you exit. New ones default to a git worktree

  Completed
  Finished sessions wait here for you to review

  A different way to work with Claude: hand off a bigger task than you would
  chat through, and Claude organizes it in the sections above so you know when
  it needs you.

────────────────────────────────────────────────────────────────────────────────
❯ describe a task for a new session
────────────────────────────────────────────────────────────────────────────────
  ? for shortcuts
```

Observed properties:

- Agents are grouped into three lifecycle sections with explanatory
  subtitles: Needs input, Working, Completed.
- The subtitle of Working says sessions keep working after you exit, and
  new ones default to a git worktree.
- The header shows the default model/effort for new sessions and a live
  "nothing running" count.
- A dispatch input creates a new session from the same screen.
- `Ctrl+S` toggles between the sectioned view and a compact view with no
  section headings.
- `?` shows the shortcut overlay (see `07-menus-and-selectors.md`).
- The `claude --help` surface exposes `agents`, `attach`, `logs`,
  `respawn`, `rm`, and `--json` for scripted access.

## Not observed

- Subagents inside a conversation (delegation, progress, results,
  multiple agents, navigation between them).
- Background sessions with actual content (lists were empty).
- Attaching to a background session.
- Agent creation, messages to agents, cancellation.

Those require an authenticated session. Nothing is inferred about their
visual representation.
