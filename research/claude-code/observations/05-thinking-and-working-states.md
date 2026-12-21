# 05 - Thinking and working states

## Status: UNKNOWN (not observable)

A running reference session is required. The agents view only ever showed
`nothing running` because no background session could be created without
authentication. No spinner, thinking block, progress indicator or status
verb was observed.

Observed empty-state text (`captures/07-agents-view-trusted-100x32.txt`):

```
▝▜██████▀  New sessions: Opus 5.5 · medium effort · ~/fdx
 ▝▝   ▝▝   nothing running
```

## fdx side (own conventions, unverified against the reference)

fdx animates a 5-frame spinner (`· ✢ ✳ ✿ ❀`, 120 ms tick) with a verb
derived from the running operation (`Thinking`, `Reading`, `Editing`,
`Running commands`) and an elapsed counter
(`✢ Reading… (esc to interrupt · 3s)`). The frames are documented as an
assumption; they cannot be checked against the reference without a session.
