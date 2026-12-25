# The reference captures, one by one

Every screen that was captured from Claude Code 2.1.336
(`research/claude-code/captures`, 01 to 51), and what `fdx` shows in the same
place. `fdx` was started in tmux at 100x32, 80x24 and 60x20 with a new home
folder and a local model stand-in, so every row was looked at on a real screen.
The screens that changed last are in [evidence/ui-rest](../evidence/ui-rest/README.md); how single
elements compare is in
[fdx-vs-claude-code-side-by-side.md](fdx-vs-claude-code-side-by-side.md).

- **same**: the same rows in the same places. Name, logo, version and the names of
  the model are fdx's own everywhere and are not counted.
- **on purpose**: it differs, and the reason is given.
- **different**: it differs and could still be brought closer.

The reference captures hold no colours, so colours are not compared here.

## Start

| Capture | fdx | What differs, and why |
| --- | --- | --- |
| 01 theme | different | Asked at the very first start, with the sample below it. Still missing: `Auto (match terminal)`, as fdx does not ask the terminal for its background, and colours for the syntax of the sample. On purpose: the logo is one of three rows, no picture; without the height for all rows it is left out |
| 02, 03, 04, 20 login | on purpose | The same question. A Claude subscription can only be used by Claude Code itself; in its place stands a ChatGPT account |
| 22 key in the environment | same | |
| 23 security notes | on purpose | No page of its own. What it warns of stands in the question about the folder, where the decision is made |
| 06 folder | on purpose | The same question. It names hooks, MCP servers and commands of the project, because they run by themselves; `No, exit` is chosen first |
| 24 ready | on purpose | No notice about auto mode: manual is fdx's default mode, so its footer says `manual mode on · ? for shortcuts` |
| 31 autocompact default | on purpose | fdx has not changed this default, so there is nothing to ask |

## Conversation

| Capture | fdx | What differs, and why |
| --- | --- | --- |
| 25, 28 at work | same | |
| 26 command menu | same | |
| 27 waiting messages | on purpose | `Press up to edit queued messages` is there. In the capture `/clear` waits for the end of the turn; in fdx it opens the new conversation at once, and the earlier one finishes its turn |
| 29, 30, 32 answer | same | |
| 28, 32 `/clear` | on purpose | Below the row stands how to get back to the conversation that was left |
| 33 tool | same | |
| 34 to 40 slow answer, Esc, other sizes | same | |
| 50 Markdown | same | |
| 51 to-do list | on purpose | The reference shows an error, as the tool was switched off there; in fdx it works and has no row |

## Approval and modes

| Capture | fdx | What differs, and why |
| --- | --- | --- |
| 42, 43, 45 modes | same | |
| 46 notice about the price of auto mode | on purpose | It is about Claude Code's own service |
| 44 plan mode, at work | same | |
| 47, 48 question for a command | on purpose | The answers name what they allow: this session, this project, auto mode. No key to report a question: nobody would receive it. No countdown: fdx never decides for you |
| 49 | same as 47 | The capture shows the next question of the same kind |

## Agents view

| Capture | fdx | What differs, and why |
| --- | --- | --- |
| 05, 07, 15, 17, 18 empty | on purpose | `Working` does not say that new sessions get a git worktree, because in fdx they do not. |
| 08 keys after `?` | on purpose | The same place and the same first keys, then those that only fdx has |
| 09, 10, 11, 19 commands after `/` | on purpose | Only the commands that work without a session, and the skills; Claude Code lists all |
| 21 no command matches | on purpose | The menu goes away, the text stays. The footer also names the mode of the new session |
| 12 `@` | on purpose | No list, as in the capture; the footer also names the mode |
| 13, 16 other view | same | |
| 14 two rows | on purpose | The second row stands below the text of the first, not at the edge |
| 41 with sessions | on purpose | The footer also says `enter to open · space to reply` while nothing is typed. A session that was interrupted says `stopped` |
