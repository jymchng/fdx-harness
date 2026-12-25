# Transient notices (toasts)

fdx stacks short notices above the footer. The model lives in
`src/ux.c` (`UxToastStack`) and is unit-tested in `test_ux`; the TUI mirrors
it in `src/app.c` and draws it in `src/render.c`.

## Kinds and lifetimes

| kind | default lifetime | raised when |
| --- | --- | --- |
| turn done | 3 s | a session you are not viewing finishes its turn |
| retry | 2.5 s | a provider retry is reported (not raised: the status line counts down to the next try) |
| error | 6 s | `sys_msg_error` shows an error |
| background | 4 s | a background shell command finishes |
| permission | sticky | an approval is waiting; it clears when the session leaves `WAITING` |

The stack is bounded to four entries and ordered newest first. Pushing the
same kind and text refreshes the existing entry instead of duplicating it, so
re-renders never pile up copies. A push past the cap drops the oldest entry
and increments the overflow counter, shown as `+N more` above the stack.

## Interaction

- **Click** (SGR left press) on a notice activates it: the notice is
  dismissed and its target session is opened (or the hub when the session is
  gone). Notices without a target are simply dismissed.
- **Alt+X** dismisses all notices (and clears the overflow badge).
- **Esc** with an idle agent and an empty draft dismisses the top notice.
- **Pause**: expiry is suspended while a reading surface is focused
  (approval, help overlay, transcript viewer). Resuming shifts every
  deadline by the paused time, so nothing disappears while being read.
- **Announcements**: the stack keeps the newest notice text
  (`ux_toast_announcement`) for a front end that can expose it as a live
  region.

## Terminal limits

A terminal only reports wheel events and button presses: there is no hover
or pointer-motion input, so "pause on hover" cannot be observed; pausing is
tied to focus instead. Terminals also have no ARIA live regions - the
announcement string is the accessible equivalent the UI can expose, while the
rendered notice is already part of the screen text a screen reader reads.
