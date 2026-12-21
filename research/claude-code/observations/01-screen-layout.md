# 01 - Screen layout

Reference: Claude Code v2.1.336, launched in tmux (`claude-reference`).
Every number below was measured from `tmux capture-pane` output, not from
documentation or memory. Terminal: `screen-256color`, fixed pane sizes.

## Observed screens

| screen | capture | dimensions |
|---|---|---|
| First-run theme picker | `captures/01-onboarding-theme-100x32.txt` | 100x32 |
| Login method selector | `captures/20-login-80x24.txt`, `02-login-method-100x32.raw.txt` | 80x24, 100x32 |
| Workspace trust dialog | `captures/05-agents-view-100x32.txt`, `06-trust-dialog-yes-selected.txt` | 100x32 |
| Agents view ("Agents Hub" analogue) | `captures/07-agents-view-trusted-100x32.txt` | 100x32 |
| Agents view, responsive | `captures/17-agents-sections-{80x24,60x20,40x16}.txt` | 80x24, 60x20, 40x16 |

## Agents view, 100x32 (measured)

Row numbers 1-based, from `captures/07-agents-view-trusted-100x32.txt`:

```
 1  (blank)
 2   ▐▛███▛█   Claude Code v2.1.336          <- logo line 1, 1-space margin
 3  ▝▜██████▀  New sessions: Opus 5.5 · ...   <- logo line 2, 0-space margin
 4   ▝▝   ▝▝   nothing running               <- logo line 3, 1-space margin
 5  (blank)
 6    Needs input
 7    Sessions that have a question or need your decision land here
 8  (blank)
 9    Working
10    Sessions at work, even after you exit. New ones default to a git worktree
11  (blank)
12    Completed
13    Finished sessions wait here for you to review
14-25 (flexible blank space)
26-27 tagline, wrapped at width-2, 2-space left margin
28  (blank)
29  ──────────────────────────────  full-width rule (U+2500)
30  ❯ describe a task for a new session
31  ──────────────────────────────  full-width rule
32    ? for shortcuts                  2-space left margin
```

Composition rules that follow from the measurements:

- The app is a single column: header, content, tagline, input zone, hint.
- The input zone is always the last three rows before the hint: rule,
  input, rule. The input row has no left padding (`❯` at column 0).
- Content and the hint use a 2-column left margin. The logo is 1/0/1.
- The tagline is right above the input zone; it wraps at `width - 2`.
- The header is decorative: it disappears before the sections do on small
  panes (see `12-responsive-layout.md`).

## Login screen, 80x24 (measured)

```
 1  Welcome to Claude Code v2.1.336
 2  (blank)
 3   Claude Code can be used with your Claude subscription or billed based on API
 4  usage through your Console account.
 5  (blank)
 6   Select login method:
 7  (blank)
 8   ❯ 1. Claude account with subscription · Individual, Team, or Enterprise
 ...
```

At 100x32 the same screen is preceded by a 15-row ASCII illustration; at
80x24 the illustration is not drawn (exact threshold unknown). Option text
wraps with a hanging indent aligned under the label (6 columns).

## fdx comparison (same 100x32 pane)

fdx's Agents Hub uses a 1-row header (`✻ fdx / Agents Hub` + right count),
a flat/sectioned list and a 2-row footer. It has no tagline and no input in
the hub. Its conversation screen uses a 1-row header, a conversation
viewport, the input, and (after this directive's changes) the same
rule/input/rule framing with a 1-row hint.

## Unknown

- Main conversation composition after authentication (no account or API
  credentials are available in this sandbox; see `02-conversation-rendering.md`).
