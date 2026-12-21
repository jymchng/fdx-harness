# 16 - Empty, loading and error states

## Observed (Claude Code)

Empty agents view (100x32, `07-agents-view-trusted-100x32`):

```
▝▜██████▀  New sessions: Opus 5.5 · medium effort · ~/fdx
 ▝▝   ▝▝   nothing running

  Needs input
  Sessions that have a question or need your decision land here

  Working
  Sessions at work, even after you exit. New ones default to a git worktree

  Completed
  Finished sessions wait here for you to review
```

- Empty sections are still rendered with their explanatory subtitles.
- The header states "nothing running".
- A tagline explains the model above the input.

Slash no-match (`/zzz`, `21-agents-slash-nomatch`): the menu disappears, the
input keeps the text, the hint row returns to the content state. No error
line is shown.

Login screen: a gate, not an error. No loading spinner or error banner was
observed in any captured state.

## Unknown

- Conversation loading/streaming placeholders, retry and error banners,
  interrupted-turn state, tool failure rendering, empty search results.
- What the agents view looks like while sessions are starting.

## fdx side (own states)

fdx has an explicit empty hub state, popup-with-no-matches (menu hidden),
error messages in the conversation (`MSG_ERROR`, red `✗`), a `dead` session
label in the hub, and a `Working…` status row. Its visual regression set
includes tool failure (`09-tool-failure.txt`) and interrupted response
invariants.
