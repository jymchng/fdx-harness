# 11 - Animations and transitions

## Observed

- The only dynamic attribute in the captured frames is the reverse-video
  cursor cell in the input placeholder (SGR `7m`).
- No spinner, progress bar or animated transition was visible in the
  agents view (`nothing running`) or on the login/theme screens.
- Menu navigation (`Up`/`Down`) redraws the marker; captures show the end
  state only, so timing and easing are UNKNOWN.
- The theme picker preview is static.

## Unknown

All working/thinking/streaming animations, menu open/close transitions and
tool progress indicators require an authenticated session.

## fdx side (own conventions, unverified)

fdx uses a 120 ms spinner tick with five documented frames, a status verb
and an elapsed counter; animations stop when the agent is idle. The frame
set is an assumption, explicitly flagged because the reference could not be
observed. The diff-flip renderer guarantees one terminal flip per frame.
