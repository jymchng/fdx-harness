# 04 - Tool execution

## Status: UNKNOWN (not observable)

No authenticated Claude Code session is available, so no tool call was ever
executed in the reference application. The following could not be observed:

- tool invocation presentation (name, description, arguments)
- running / completed / failed states
- result text, collapse/expand, grouping, parallel calls
- the relationship between tool blocks and assistant text

The only tool-adjacent evidence is the static theme preview, which shows a
syntax-highlighted diff widget (`captures/01-onboarding-theme-100x32.txt`),
not a tool result.

## fdx side (own conventions, unverified against the reference)

fdx uses `⏺` for a tool/agent block, `⎿` for the result line, `✓`/`✗` for
completion, and a status row (`✢ Reading… (esc to interrupt)`) while a tool
runs. `tests/visual/golden/08-tool-completion.txt`,
`09-tool-failure.txt`, `15-expanded-tool-output.txt` and
`16-collapsed-tool-output.txt` pin those screens; `make smoke` exercises a
real file read, a shell command and an approval round-trip.

These are documented as fdx behaviour only. Whether they resemble Claude
Code is unverified until an authenticated reference run is possible.
