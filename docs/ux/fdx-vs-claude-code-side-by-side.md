# fdx vs Claude Code — side-by-side UX/UI comparison

> A snapshot of the screens, kept for its captures. Features, commands and
> settings are compared in [parity.md](parity.md); where the two differ, that
> table is right.

Audit snapshot: 2026-12-21. The audit began at `006b2b3`; the multiline
input work landed as `532de57` while this comparison was being written, and
the comparison reflects that landed state (goldens 28/29).

Sections 3, 4, 11 and 12 and the rows about the prompt, the effort line and the
footer were compared again on 2026-12-25, in three sizes; the screens are in
[docs/evidence/ui-1](../evidence/ui-1/README.md).

Reference application: **Claude Code v2.1.336**, driven against a local mock
Anthropic endpoint (`tools/mock_anthropic_server.py`), captured in tmux at
100x32 unless a capture name says otherwise. fdx: the TUI in this repo,
observed through `tests/visual/golden/` (80x24 by default), the captures in
`research/fdx/screens/` and `research/fdx/captures/`, and the source.

Two honesty notes before the tables:

- **Version skew in the reference docs.** Some documents in `docs/ux/`
  describe Claude Code v2.1.353 (npm-installed CLI), while every captured
  Claude screen quoted here comes from **v2.1.336**. Where a doc and a
  capture disagree, the capture wins and the doc is not treated as evidence
  about the screen.
- **The repo was moving during the audit.** `src/render.c` gained multiline
  input growth and `↑/↓ N more` badges, with new goldens 28/29, in commit
  `532de57`. The multiline rows below describe that landed state. Later
  commits may add further surfaces (skills/MCP); every row is as of the
  snapshot above.

Evidence tags: **[O]** observed in a Claude Code capture · **[F]** fdx
golden/capture or fdx source · **[U]** unknown / not observable.

Verdict legend for the tables:

| Verdict | Meaning |
|---|---|
| **Match** | Same structure, labels and behaviour. |
| **Close** | Same surface and purpose; minor wording, geometry or option differences. |
| **Different** | Same surface exists but content, layout or behaviour materially differs. |
| **Missing** | The reference surface or state has no fdx equivalent. |

---

## 1. Launch / first screen

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| First-run flow | Theme picker (7 styles, live diff preview) → login method (3 options) → API-key confirmation → 2 security notes → main UI; later launches skip them **[O]** (captures 01, 03, 22, 23) | Theme picker (Auto and 6 styles, live sample) → login method (3 options) → key → trust → main UI; a key in the environment is asked about once **[F]** (`theme_question`, `login_prompt` in `src/main.c`, `draw_sign_in`). The security notes stand in the trust question. No Claude subscription: only Claude Code may use that login; a ChatGPT account takes its place | Close |
| Landing screen | Main conversation: logo header, `▎` startup notice, effort line, rule-framed `❯` input with a rotating `Try "…"` placeholder, footer pill + `← for agents` **[O]** (24) | The same conversation, from the first frame on; what is typed while the session starts goes with it **[F]** (golden 02). `startView: "agents"` opens the agents view | Match |
| Empty state | Empty hub: three sections with explanatory subtitles + a tagline. Empty conversation: input placeholder only **[O]** (17, 18) | The same sections and tagline, without "New ones default to a git worktree", which is not so in fdx; an empty conversation has only the placeholder **[F]** (`draw_hub_empty`, golden 01) | Match |
| Startup notices / effort | `▎`-gutter notice (auto-mode explanation) and right-aligned `◐ medium · /effort` above the top rule **[O]** (24) | The effort line at the same place, until a turn has ended **[F]** (`draw_effort_row`). No startup notice: fdx has nothing to announce there | Close |
| New-session entry | Type a task into the hub's dispatch input; Enter creates **[O]** (07/17/18 agents captures) | The same **[F]** (golden 30) | Match |
| Responsive | Logo art dropped below ~70 columns; sections dropped as height shrinks; input always kept **[O]** (17/18 series) | Logo from 70 columns on in the agents view and from 50 in a conversation; sections go as the height shrinks, the input stays **[F]** (`header_lines`, `draw_hub_empty`) | Match |
| Placeholder rendering | Placeholder fully visible: `❯ Try "how does <filepath> work?"` **[O]** (24) | Placeholder fully visible; the cursor is a reverse-video first hint cell, not a blank over it **[F]** (`draw_new_agent`) | Match |

## 2. Header

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Brand block | 3-row mascot, left margins 1/0/1; text column at column 11 **[O]** (24) | 3-row `▟██████▙ / █ ✻ █ / ▜██████▛`; text column at column 11 **[F]** (`logo_header`) | Close |
| Identity lines | `Claude Code v2.1.336` / `Opus 5.5 · API Usage Billing` / `~/fdx`; agents view: `New sessions: Opus 5.5 · medium effort · ~/fdx` + `nothing running` **[O]** (24, 07) | `fdx v4.0.x` / `Opus 5.6 · API Usage Billing` / folder; agents view: `New sessions: Opus 5.6 · medium effort · folder` + the count. The effort is named when a session of this window knows it **[F]** (`header_lines`) | Match |
| Conversation header | Content, not chrome: it scrolls away with the transcript **[O]** (first-screen doc) | Same: once there are messages the header lines are part of the transcript **[F]** (`build_header_lines`) | Match |
| Narrow widths | Art dropped at 68 columns in the agents view; 3 text rows remain; text wraps at 40x16 **[O]** (17/18 series; first-screen doc) | The same three rows of text without the art; below 50 columns one item to a row **[F]** (`header_lines`) | Match |
| Secondary screens | No separate chrome header: menus and dialogs overlay the transcript, whose header may still be visible above **[O]** (menus/04, 05) | No brand header: dialogs stand below the conversation; screens that need the height (`/tasks`, `/agents`, `/rewind`, `/skills`, `/trust`, diff) open with the `▔` rule and a title, but cover the conversation **[F]** (`draw_header`) | Close |

## 3. Conversation message markers

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| User message | `❯ ` at column 0, 2-column hanging indent **[O]** (28/29) | The same, on a grey ground up to the edge (`userMessageBackground`); `[HH:MM]` only in the transcript viewer **[F]** (`MSG_USER`) | Match |
| Assistant message | One `● ` at the start of a reply; later paragraphs/blocks are indented 2 columns, not re-bulleted **[O]** (29/32) | The same **[F]** (`MSG_AGENT`) | Match |
| Tool block | Consolidated summary line, 2-space indent, no bullet: `Read 1 file` **[O]** (33) | The same **[F]** (`fold_lines`) | Match |
| Turn completion | `✻ Cogitated for 2s · done 8:27 AM` **[O]** (29/32) | The same line with five verbs; not under one second, as before **[F]** (`note_turn_time`) | Match |
| Interrupt | Partial text kept, then `  ⎿ Interrupted · What should Claude do instead?` **[O]** (37/40) | `  ⎿  Interrupted · What should fdx do instead?`; Ctrl+C the same **[F]** (`FDX_INTERRUPTED_NOTE`) | Match |
| Queued message | `  ⎿ Queued · ctrl+x ctrl+s to send now`; input `Press up to edit queued messages` **[O]** (27) | The same row and the same words in the input. The messages that wait stand below what the agent adds, and the row goes as soon as the agent has read its message **[F]** (`mirror_queue`) | Match |
| System notices | Not captured inside the conversation **[U]** | `  ⎿  ` + grey text **[F]** | UNKNOWN |
| Error | Not observed in a conversation **[U]** | `  ⎿  ` + red text **[F]** (`MSG_ERROR`) | UNKNOWN |
| Spacing | Blank line between user message and reply, and before the completion line **[O]** (28/29) | One empty row between message, answer, tool, completion line and next message **[F]** (`blank_before`) | Match |

## 4. Markdown

Reference sample: `MARKDOWN` prompt, capture 50. fdx: `docs/evidence/ui-1/50-markdown-*`.

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Heading | `# Mock heading` → `Mock heading`; the first line carries `● ` **[O]** (50) | The same **[F]** (`md_render`) | Match |
| Inline styling | Bold/italic/inline-code/link markers stripped (no SGR in this terminal configuration) **[O]** (50) | The same **[F]** (`md_render`) | Match |
| Lists | Numbered markers preserved at 2-column indent; nested bullets at 5 columns **[O]** (50) | The same **[F]** (`md_render`) | Match |
| Block quote | `▎ ` bar prefix **[O]** (50) | The same **[F]** (`md_render`) | Match |
| Fenced code | Fence lines dropped; 2-column indent plus the code's own indentation **[O]** (50) | The same **[F]** (`md_render`) | Match |
| Table | Full box-drawing table with padded columns (`┌┬┐ ├┼┤ └┴┘ │`) **[O]** (50) | The same **[F]** (`md_render`) | Match |
| Overall | Structured Markdown-lite rendering | The same **[F]** (`md_render`) | Match |

## 5. Input editor + multiline

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Prompt glyph | `❯ ` at column 0 **[O]** (24) | `❯ ` everywhere **[F]** (`render_input_content`) | Match |
| Wrap geometry | 2-column gutter; 98 characters per row at 100 columns **[O]** (09 notes) | Same 2-column gutter, display-width aware wrap **[F]** (`render_input_content`) | Match |
| Growth | Grows to 11 content rows at 100x32, then caps **[O]** (05 notes) | Grows to 11 rows with a height budget that protects the conversation area **[F]** (`ui_input_rows`; goldens 28/29) | Close |
| Overflow indicators | `─── ↑ N more ───` in the top rule and `↓ N more` in the bottom **[O]** (05/06/07 notes) | Same badges embedded in the rules **[F]** (`draw_rule_more`; goldens 28/29) | Match |
| Internal scroll anchor | Cursor row pinned at the top content row while the view scrolls up **[O]** (07 notes) | Window follows the cursor: `start = cur_row - (rows - 1)`, so the cursor sits on the bottom row while scrolling **[F]** (`draw_input`) | Close |
| History | Up/Down recalls prompts, including prompts from earlier sessions in the same project directory **[O]** (03 notes; input notes preamble) | Up/Down recalls prompts from this run and from earlier runs in the same project directory (persisted per project root, newest 200, consecutive duplicates collapsed) **[F]** (`src/input.c` history load/append, `submit_input`) | Match |
| Kill ring / undo / word motion | Ctrl+K/U/W/Y, Alt+B/F/D, Ctrl+_ **[O]** (01/02/11 notes) | Same set implemented **[F]** (`ed_kill_*`, `ed_yank`, `ed_undo`, `ed_word_*`) | Match |
| Esc | First Esc shows `esc again to clear`, text kept; second clears; fast double-Esc on empty input opens Rewind **[O]** (08 notes) | Double Esc within 800 ms clears the draft into history; footer shows `esc again to clear` while armed; fast double Esc on empty input opens the Rewind menu **[F]** (`src/app.c` K_ESC, `draw_footer`) | Close |
| Ctrl+U on a wrapped line | Killed only the last display row **[O]** (11 notes) | Kills to the start of the logical line **[F]** (`ed_kill_home`) | Different |
| Newline keys | Ctrl+J; `\`+Enter advertised; Shift+Enter submitted in this tmux setup **[O]** (03 notes) | `\`+Enter, Ctrl+J and Alt+Enter insert a newline; Shift+Enter is terminal-dependent **[F]** (`src/input.c` `ed_backslash_newline`, `src/app.c`) | Match |
| Tab | Consumed for plain text; accepts a menu entry **[O]** (01 notes) | Same; `/`+Tab at message start lists all commands **[F]** (`src/app.c`) | Match |
| PageUp/PageDown | Scroll the transcript, not the input **[O]** (06 notes) | Same **[F]** (`scrolling-and-navigation.md`) | Match |
| Paste chips | Studied live: `[Pasted text #N]` for one line, `[Pasted text #N +K lines]` (K = extra lines), ids from 1, hint "paste again to expand" **[O]** | same chip text and numbering, expandable attachment box **[F]** (golden 20) | Match (hint not shown) |
| Ctrl+S stash | Stashes the prompt including mode | Stashes text only **[F]** (`src/app.c`) | Close |

## 6. Slash menu

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Open / anchor | `/` opens the menu above the input, growing upward over the transcript **[O]** (01-slash-menu; general notes) | Same: `draw_popup` anchored at `header + conv_rows` above the input **[F]** (`src/render.c`) | Match |
| Selection field | `  ❯ ` selected, 4 spaces otherwise **[O]** (01-slash-menu) | Same **[F]** (`draw_popup`) | Match |
| Row budget / overflow | 16 rows + `↓ N more` at 100x32 in the agents view; fewer when the conversation fills the pane **[O]** (09, 06-resize) | Five commands, three below 30 rows; no badge **[F]** (`draw_command_menu`). The agents view has no slash menu | Match |
| Description column | 37 / 28 / 20 at 100 / 60 / 40 columns **[O]** (06-resize) | 32 from 80 columns on, 28 from 60, half the width below **[F]** (`draw_command_menu`) | Match |
| Filtering | Fuzzy; matches words in descriptions too (`/update-config` appears for `mo`) **[O]** (01-slash-menu) | Name prefix, then name and alias, then descriptions **[F]** (`command_match_score`). Not fuzzy: letters that are not next to each other find nothing | Close |
| Group prefix | None in the main menu; `command · ` in the agents menu **[O]** (01-slash-menu vs 09-agents-slash) | None **[F]** | Match |
| Selected description | Wraps to a second line at the description column **[O]** (06-resize notes) | Every description takes up to two rows **[F]** (`draw_command_menu`) | Match |
| No-match state | `No commands match "/mozzz"`; typed text stays **[O]** (01-slash-menu) | `No commands match "/zzz"`; typed text stays **[F]** (`draw_popup`) | Match |
| Esc | Closes the menu, keeps the text **[O]** (01-slash-menu) | Same **[F]** (`app_popup_close`) | Match |
| Footer | Keeps the mode pill **[O]** (01-slash-menu) | The mode pill stays **[F]** (golden 11) | Match |

## 7. Mentions

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Trigger | `@` in the main input **[O]** (02-mentions) | `@` anywhere in the input **[F]** (`src/app.c`) | Match |
| Listing | cwd entries, directories with a trailing `/`, every row prefixed `+ `; agents (`*`) and MCP topics (`◇`) share the ranked menu **[O]** (02/05/07 mentions, round N) | One ranked list of project files/directories (`+`), agent roles (`*`), skill paths and MCP resource topics (`◇`) **[F]** (`src/mention.c`; golden 12) | Match |
| Group label | None **[O]** (02-mentions) | None **[F]** | Match |
| Filtering | Type-to-filter | Fuzzy first, then substring **[F]** (`app_popup_filter`) | Close |
| Keys | Up/Down, Enter, Esc **[O]** (02-mentions) | Up/Down, Tab/Enter, Esc **[F]** (`app_popup_accept`) | Match |
| Insertion | Path inserted (docs: plus trailing space) | Path + trailing space **[F]** (`app_popup_accept`) | Match |
| Scan timing | Menu appears after ~2 s of file indexing; the UI is not blocked **[O]** (02-mentions notes) | Synchronous directory walk (up to 4000 files) before the popup opens **[F]** (`app_build_files_popup`) | Different |
| Real context | Mention resolves to file content in the request **[O]** (docs) | Session resolves the mention at submit; failure renders visibly **[F]** (golden 09; `mentions-and-autocomplete.md`) | Match |

## 8. Help

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Trigger | `?` on empty input **[O]** (03-help) | `?` on empty input **[F]** (`draw_help`) | Match |
| Presentation | Toggles a keybinding panel in the footer; the transcript stays visible **[O]** (03-help) | The keys stand below the prompt in place of the footer; the conversation stays **[F]** (`help_panel`, golden 14). In the agents view, too, with its own keys (golden 37) | Match |
| Content | shell mode, `/`, `@`, `/btw`, esc esc, modes, transcript, tasks, `\`+Enter, effort, undo, suspend, image paste, model, stash, `$EDITOR`, keybindings **[O]** (03-help) | The same list **[F]** (`help_panel`); all keys are in `docs/ux/keyboard-shortcuts.md` | Match |
| Layout | 3 grouped columns **[O]** (03-help) | 3 columns, 2 below 80 and 1 below 60 **[F]** | Match |
| Close | `?` again **[O]** (03-help) | `?`, Esc, or any other key, which then does its own work **[F]** | Match |

### `/help`, `/permissions` and `/mcp`

There is no capture of these three screens; what is known of them comes from the
public documentation and changelog **[D]**. So the wording and the colours are fdx's.
Before and now: [`docs/evidence/ui-2-panels`](../evidence/ui-2-panels/README.md).

| Surface | Claude Code (documented) | fdx (current) | Verdict |
|---|---|---|---|
| `/help` | Tabs with general help, commands and custom commands; a search in the lists **[D]** | The same three tabs **[F]** (`draw_panel_dialog`) | Close |
| `/permissions` | Tabs Allow, Ask, Deny, Workspace, Recently blocked, Auto mode; rules added and removed, No chosen first when one is deleted **[D]** | The first four **[F]** (`perm_fill`) | Close |
| `/mcp` | Servers in groups (Plugin MCPs, Other MCPs, ...), a page for each that ends in Back **[D]** | The same; a server that waits for approval has no button for it **[F]** (`mcp_fill`) | Close |

## 9. Modes

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Cycle | auto → manual → accept edits → plan → auto **[O]** (10-modes notes; modes/cc-*) | manual → accept edits → plan → auto → manual **[F]** (`ux_mode_next`; `mode-mapping.md`) | Close |
| Default | auto in this build **[O]** (24) | manual **[F]** (`UX_MODE_MANUAL`) | Different |
| Pill set | `⏵⏵ auto mode on`, `⏸ manual mode on`, `⏵⏵ accept edits on`, `⏸ plan mode on` **[O]** (mode captures) | `⏸ manual mode on`, `⏵⏵ accept edits on`, `⏸ plan mode on`, `⏵⏵ auto mode on`, `⏵⏵⏵ bypass permissions on`, `⏵⏵ don't ask mode on` **[F]** (`ux_mode_pill`) | Close |
| Placement | Footer, pill first, hints after **[O]** (24) | Footer, pill first, hints after **[F]** (`draw_footer`) | Match |
| Auto mode | Risk classifier that blocks unsafe calls **[O]** (docs + notices) | another model checks what no rule covers, destructive calls prompt ([auto mode](auto-mode.md)) **[F]** | Same, not the default |
| Hub pill | Shortened to `⏵⏵ auto mode` **[O]** (41) | Full pill + hub hints **[F]** (golden 25) | Close |

## 10. Model / theme selectors

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Model entry | `/model` **[O]** (menus/04) | `/model` or Alt+P **[F]** (`src/app.c`) | Close |
| Model presentation | Full-width dialog with `▔` top rule, title, subtitle, numbered 1–5 options, effort row, per-model prices **[O]** (menus/04) | The same dialog in place of the prompt: `▔` rule, title, subtitle, numbered rows, effort row, keys **[F]** (`draw_model_dialog`, golden 13). The rows are `provider/model` of all providers instead of five aliases, without prices, and scroll when they do not fit | Close |
| Model scope | `s` = session only; Enter saves the default **[O]** (menus/04) | `s` = session only; Enter = this session and new ones of this window **[F]** (`app_accept_model_popup`) | Close |
| Model cancel | Prints `❯ /model` + `⎿ Kept model as Opus 5.5 (default)` **[O]** (menus/04) | `Kept model as provider/model` **[F]** | Close |
| Theme entry | `/theme` **[O]** (menus/05) | `/theme` **[F]** (`src/app.c`) | Close |
| Theme options | Auto + 6 styles + `New custom theme…` **[O]** (menus/05) | `Auto (match terminal)` and the same six styles by the same names, then own themes **[F]** (`theme_label`); `n` makes a new theme | Close |
| Theme preview | Live diff preview + `Syntax theme: … (ctrl+t to disable)` **[O]** (menus/05) | The dialog and the conversation above it take the colours at once; the same small diff between `╌` rules shows red and green and syntax colours, with `Syntax colors on (ctrl+t to disable)` **[F]** (`theme_sample`). No name of a syntax theme | Match |
| Theme keys / footer | Up/Down, Enter select, Ctrl+T, Esc **[O]** (menus/05) | `Enter to select … Esc to cancel`, Ctrl+T, with the keys for search and new themes **[F]** | Close |
| Theme visual | Captured **[O]** (menus/05) | The dialog in place of the prompt, `▔` rule and `✔` **[F]** (`draw_picker`; `docs/evidence/ui-2/`) | Match |

## 11. Streaming / working indicator

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Spinner frames | `· ✢ * ✶ ✻ ✽ ✻ ✶ * ✢` ping-pong, ~250 ms **[O]** (35/37/39) | Same set, 240 ms **[F]** (`SPIN`, `ux_spin`; `animation-specification.md`) | Match |
| Status line | Transcript row `✽ Baking… (2s · ↓ 89 tokens)` **[O]** (39) | The same row, an empty one above and below; it stands above the input, not directly under a short conversation, as in capture 28 **[F]** (`draw_status_row`) | Match |
| Verb source | Whimsical rotating verbs (Baking, Cogitated, Brewed…) **[O]** (29/37/39) | One verb for a turn, from eight of its own or `spinnerVerbs`; `Waiting for an MCP server` and the like name what is waited for **[F]** (`ux_verb_rot`) | Match |
| Token counter | `↓ N tokens` in the status line **[O]** (37/39) | `↓ N tokens` in the brackets, estimated from the text received **[F]** | Match |
| Tip line | `  ⎿ Tip: …` under the status **[O]** (37/39) | The same, with tips about fdx; not below 20 rows **[F]** (`ux_tip`) | Close |
| Footer while working | Mode pill + `esc to interrupt` **[O]** (25/37) | Mode pill + `esc to interrupt` **[F]** (`draw_footer`) | Match |
| Turn completion | `✻ {Verb} for {n}s · done {h:mm AM/PM}` **[O]** (29/32) | The same **[F]** (`note_turn_time`) | Match |
| Interrupt | Partial text + `⎿ Interrupted · What should Claude do instead?` **[O]** (37/40) | The same **[F]** | Match |
| Waiting / retry | `✻ Waiting for API response · will retry in 3m 37s · check your network` **[O]** (27) | The same words; between two tries the verb and `retrying in 8s · attempt 4/10 · HTTP 529` **[F]** (`ux_countdown`) | Close |
| Queued message | `⎿ Queued · ctrl+x ctrl+s to send now` **[O]** (27) | The same row; Up takes the messages back into the input **[F]** (`take_queued`) | Match |
| Half-written Markdown | UNKNOWN: no capture was taken while marks were open | Marks, links and tables are shown once they are certain **[F]** (`md_arriving`) | not compared |
| Commands | `❯ /cmd` as a prompt row, `⎿` with the result below **[O]** (menus/04) | The same, also for `/compact`, whose row comes back after a resume **[F]** (`command_row`, `is_command_row`) | Match |
| Resize mid-stream | Re-wraps, work continues **[O]** (39) | Same; visual screen 21-part-B asserts `esc to interrupt` and live content after a resize **[F]** | Match |

## 12. Tool call / result

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Running | `  Reading 1 file…` (2-space indent, no bullet) **[O]** (33; tool reference) | The same **[F]** (`fold_lines`) | Match |
| Done | `  Read 1 file` (past tense, no arguments) **[O]** (33) | The same **[F]** | Match |
| Failure | Not observed **[U]** | `  Read 1 file · 1 failed`; a command: red dot and `  ⎿  Error: Exit code 2` with its output **[F]** | UNKNOWN |
| Detail | No output body in the default view; Ctrl+O transcript not exercised **[U]** (tool reference) | None for what looks around. Commands: 3 lines and `… +N lines (ctrl+o to expand)`; changes: the numbered diff; all of it in Ctrl+O **[F]** | Match |
| Grouping | Documented as `Called X 3 times`; not observed **[U]** | Reading, searching and listing in one row; calls of one MCP server that follow each other are `Called X 3 times` **[F]** | Match |
| Approval gate | Tool call opens the modal permission prompt; approving resumes the same turn **[O]** (42–49) | Approval switches to `ST_APPROVAL`; approving resumes the tool call **[F]** (`test_approvals`) | Close |
| Arguments | Not shown in the default view **[O]** (33) | The same for what looks around; `● Bash(make)`, `● Update(path)` for the others **[F]** | Match |

## 13. Permission dialog

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Layout | Open layout, no box: headline, `╌` fences, `│` reason gutter, `⚠`, question, numbered options, one footer **[O]** (47/48) | Same structure in the same order **[F]** (goldens 10, 10c) | Match |
| Placement | Modal inline in the conversation; the transcript stays visible above **[O]** (47) | In place of the prompt; the conversation stays visible above **[F]** (`draw_approval_screen`) | Match |
| Headline / description | `Bash command` + `Create a marker file` **[O]** (47) | `Bash command` with the model's description below it, `Create file` **[F]** (golden 10) | Match |
| Target display | Exact command fenced (`touch /data/tmp/perm-demo`) **[O]** (47) | All of the command between fences, scrolled with PgUp/PgDn when it is longer than the screen **[F]** | Match |
| Reason gutter | Yes (auto-mode explanation) **[O]** (47) | Only when it adds something: a hook, the network, a protected file **[F]** (`reason_adds_nothing`) | Match |
| Warning / countdown | `⚠ Claude Code will automatically block this request in 1:59 …` **[O]** (47/49) | None **[F]** | Missing |
| Options | `1. Yes`, `2. Yes, and always allow access to /data/tmp from this project`, `3. No` **[O]** (47/48) | `1. Yes`, `2. Yes, and don't ask again this session`, for commands also `… in this project` and `… switch to auto mode`, last `No` **[F]** (`ux_perm_label`). A digit chooses, Enter answers | Close |
| Selection / default | `❯` marker, default option 1 **[O]** (47) | `❯` marker, default option 1 **[F]** (golden 10) | Match |
| Footer | `Esc to cancel · Tab to amend · ctrl+x r to report unwanted prompt` **[O]** (47) | `Esc to cancel · Tab to amend` **[F]**; there is nobody to report an unwanted prompt to | Close |
| Tab / comment | Tab amends / opens a comment field **[O]** (docs; footer) | Tab writes a note into the chosen answer **[F]** (golden 10b) | Match |

## 14. Agents view

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Entry | `claude agents`, or Left arrow backgrounds the session and opens the view **[O]** (41); Ctrl+G is `$EDITOR` in Claude | `fdx agents`, `←` on an empty prompt, `/agents` **[F]** (`src/main.c`, `src/app.c`) | Match |
| Header | 3-row logo; `New sessions: Opus 5.5 · medium effort · ~/fdx`; `nothing running` / `1 completed` **[O]** (07/41) | The same lines with the logo of fdx **[F]** (goldens 01, 25) | Match |
| Sections | Needs input / Working / Completed, each with a subtitle; shown at normal heights and dropped as height shrinks **[O]** (17/18 series) | Needs input / Working / Completed, a section only when it has sessions **[F]** (`hub_section_name`) | Match |
| Row | `∙ <title> … 0s` with a right-aligned age **[O]** (41) | `∙ <title>  <what it said last>  … 0s`; for a session this window has not opened the name of its folder stands in the middle. The age counts from when this window saw the change **[F]** (`draw_hub_row`) | Close |
| Selection marker | `❯` **[O]** (07/41) | `❯` **[F]** (`draw_hub_row`) | Match |
| Dispatch input | Rule-framed `❯ describe a task for a new session` + `? for shortcuts` **[O]** (07/17/18) | The same field and placeholder **[F]** (golden 01) | Match |
| Commands after `/` | List of commands and skills below the prompt, group in front of the description **[O]** (09, 10, 11, 19, 21) | The same; only commands that work without a session, and the skills **[F]** (`hub_menu`) | Close |
| Actions | Enter open/resume, Space reply, Ctrl+S switch views, Ctrl+F find, Alt+↑/↓ groups, `?` help, Esc quit/return (the header says `esc returns`, the sandbox did not), Ctrl+C twice exits **[O]** (08; lifecycle notes) | Enter/→ attach, Space reply, Ctrl+R rename, Tab details, Alt+A spawn, Ctrl+N new, Alt+D detach, Ctrl+C twice quit, Ctrl+G toggle, `?` shortcuts **[F]** (`agents-hub-reference.md`) | Close |
| Details | No details pane observed **[U]** | Details pane with project/task/status/agents; Tab toggles; Alt+A spawns a subagent **[F]** (goldens 25/26) | UNKNOWN |
| Empty state | Sections + subtitles + tagline **[O]** (17) | Sections + subtitles + tagline **[F]** (golden 01) | Match |
| Status vocabulary | Implied by section; elapsed time on the row **[O]** (41) | The section and the sign say it; a word only for `failed`, `stopped` and a session that does not answer **[F]** (`hub_status_str`) | Close |
| Responsive | Logo dropped at 68 columns; sections 3 → 2 → 0 with height; input kept **[O]** (17/18 series) | As in the reference; a long list is a window around the selection with `↓ N more` **[F]** (`draw_hub`) | Match |

## 15. Footer

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Idle conversation | `  ⏵⏵ auto mode on (shift+tab to cycle) · ← for agents` **[O]** (24) | The same, with `← for agents` until a turn has ended **[F]** (`draw_footer`) | Match |
| Working | Mode pill + `esc to interrupt` **[O]** (25) | `  ⏵⏵ auto mode on (shift+tab to cycle) · esc to interrupt`; no empty row below **[F]** | Match |
| Manual wording | `⏸ manual mode on · ? for shortcuts` **[O]** (10-modes) | The same **[F]** (`ux_mode_pill`) | Match |
| Agents view | `  ? for shortcuts` **[O]** (17) | `  ? for shortcuts`, and with sessions in the list also `enter to open · space to reply` **[F]** (`ux_hub_hints`) | Close |
| Help open | Footer is replaced by the key panel **[O]** (03-help) | The key panel replaces it **[F]** (golden 14) | Match |
| Popup open | Mode pill kept **[O]** (01-slash-menu) | Mode pill kept under the slash and file menus; other pickers are dialogs with keys of their own **[F]** (golden 11) | Match |
| Background work | Not observed **[U]** | Counts other sessions that work and shells, not the turn on the screen **[F]** (`draw_footer`) | UNKNOWN |
| Narrow width | One-line hint (`? for shortcuts`) fits at every captured width; the header wraps at 60x24 **[O]** (18-agents-sections-60x24) | Hints truncate/ellipsize at the pane width (golden 11 `esc ...`, golden 25 `tab...`) **[F]** | Close |

## 16. Exit / restore

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Ctrl+D | First press shows footer hint `Press Ctrl-D again to exit`; second within a short window exits; exact timeout UNKNOWN **[O]** (lifecycle 02) | 800 ms window; hint is a dim system line `· Press Ctrl+D again to exit.` **[F]** (`src/app.c`) | Close |
| Ctrl+C | First press (idle) shows `Press Ctrl-C again to exit`; second exits **[O]** (06/07) | 3-stage interrupt → clear input → exit, 2 s window; hints as system lines **[F]** (`src/app.c`) | Close |
| `/exit` | Immediate exit **[O]** (04/05) | Immediate (`ST_EXIT`) **[F]** | Match |
| Alternate screen | Restored on normal exit; terminal state identical **[O]** (29/30) | `?1049h` / `?1049l` restore **[F]** (`src/term.c`) | Match |
| Mid-generation exit | Prints `Resume this session with: claude --bare --resume <id>`; no process survives **[O]** (26/27) | Prints `Resume this session with: fdx --resume <id>` on exit; the session process keeps running by design (the TUI is an IPC client) **[F]** (`src/main.c`) | Close |
| Resume | `--continue` latest; `--resume` picker with search, preview, rename, archive **[O]** (15/16/17) | The same picker, on a screen of its own: `Resume session (1 of 9)`, `⌕ type to search`, the folder, then the title and a line with age, branch and size; `↓ 3 more`; the keys below. It differs in: the number of messages instead of kilobytes; Ctrl+W (other worktrees), Ctrl+S (archived ones) and Tab (agents view) stand among the keys; the folder's line says when the list is wider or narrower **[F]** (`src/render.c`, `draw_resume`; `docs/evidence/ui-2-resume`) | Close |
| Session survival | The foreground session ends with the TUI (resumable by id) **[O]** (lifecycle notes) | Sessions survive TUI exit; the TUI is disposable **[F]** (architecture) | Different |

---

# Top 10 remaining gaps (ranked by user impact)

Each entry: the gap, why it matters, the concrete fdx fix, and the files
involved. "Remaining" means still present in the committed tree at this
snapshot (`532de57`).

### 1. Markdown is not rendered

Every assistant reply is affected: `#` headings, `**bold**`, lists, `>`
quotes, code fences and tables arrive as raw markup, and a Markdown table is
unreadable as pipes. The reference strips the markers and keeps the
structure (and draws a real table).

**Fix:** add a Markdown-lite pass in the assistant-message renderer:
strip heading markers, render lists with a hanging indent, draw blockquotes
with `▎`, drop code-fence lines and indent the code, style inline
code/bold, and render pipe tables as a padded box-drawing table. Add a
`MARKDOWN` visual sample and its golden.

**Files:** `src/conversation.c` (`msg_build_cache`, `MSG_AGENT`),
`src/text.c` (wrap/segment helpers), `src/render.c`, a new
`tests/visual/samples/*markdown*`, `tests/visual/golden/`,
`tests/test_conversation.c`, `docs/ux/assistant-response-presentation.md`
(which currently claims the feature exists).

### 2. No turn completion line

The reference ends every turn with `✻ {Verb} for {n}s · done {h:mm AM/PM}`,
which gives a clear boundary and duration. fdx resets the timer at
completion and prints nothing, so a finished reply and a paused reply look
the same.

**Fix:** on `agent.completed` / `agent.failed`, compute the duration before
clearing `turn_started` and append a completion message with a past-tense
verb and the local finish time; keep it out of the agent's text so copy and
export stay clean. Add a golden and an invariant.

**Files:** `src/tui_client.c` (agent event branch), `src/conversation.c`
(message kind), `src/ux.c` (verb table), `src/render.c`,
`tests/visual/golden/`, `tests/test_conversation.c`.

### 3. The agents view had no input

Done: the field, its placeholder and the keys are those of the reference.

### 4. Mention menu lists files only

The reference lists the current directory's entries including directories
(with a trailing `/`) and prefixes every row `+ `; fdx walks files only, so
`@src/` cannot be discovered from the menu. The walk is also synchronous on
the UI thread.

**Fix:** list directories as well as files (dir rows with a `/` suffix and
the reference's `+ ` prefix), and move the walk off the UI thread or cache it
per session so a large tree cannot stall input.

**Files:** `src/util.c` (`walk_rec` / `fs_walk_files`), `src/app.c`
(`app_build_files_popup`), `src/render.c` (`draw_popup`),
`tests/visual/golden/12`.

### 5. Interrupt presentation

**Resolved:** the row below the partial reply is the reference's.

### 6. Prompt history is not persisted

The reference recalls prompts from earlier sessions in the same project
directory. fdx's `Editor.hist` lives in memory for one TUI run, so history
is lost when the TUI exits even though the session keeps running.

**Fix:** persist history per project root under the fdx state directory,
load it when a session's editor is created, append on submit (dedupe
consecutive entries), and cap the file size.

**Files:** `src/input.c` (history API), `src/app.c` (create/submit),
`src/config.c` (state paths), `tests/test_ux.c`.

### 7. Working-status detail

**Resolved:** counter, tip and the retry countdown are there.

### 8. Slash menu has no no-match state

The reference keeps the menu area and prints `No commands match "/mozzz"`
with the text still in the input. fdx closes the popup the moment the
filter is empty, so the user gets no explanation and no way to see what was
typed against the menu.

**Fix:** keep the popup open on zero matches and render the no-match line in
the menu area; Esc still closes it and keeps the text.

**Files:** `src/app.c` (`app_popup_filter`, the `popup.n == 0` close in the
key handler), `src/render.c` (`draw_popup`), `tests/test_ux.c`,
`tests/visual/golden/11`.

### 9. Theme selector has no live preview

**Resolved.** The dialog takes the colours of the highlighted theme at once, with
a sample in syntax colours; Ctrl+T turns those off. What follows is the finding of then.

The reference previews the highlighted theme (a syntax-highlighted diff) and
toggles syntax highlighting inside the picker. fdx lists six names with an
`active` label; you must accept and look at the screen to judge a theme.

**Fix:** apply the highlighted theme to the back buffer while the popup is
open (revert on Esc), add a small diff/code preview block under the list, and
add a golden for the open theme picker (its current visual is UNKNOWN).

**Files:** `src/app.c` (`app_build_theme_popup`, popup key handling,
`app_popup_accept`), `src/render.c` (`draw_popup`), `src/ux.c` (theme
setters), `tests/visual/golden/`.

### 10. Esc-to-clear is silent, and there is no Rewind

**Rewind: resolved.** `/rewind` and fast double Esc on empty input open a
checkpoint menu (user messages, newest first); Enter restores the
conversation to just before the chosen prompt and puts it back in the input,
and Tab toggles restoring the file changes made since. `agent.rewind` is a
controller IPC method; `tests/test_rewind.c` covers truncation, rejection of
an unknown checkpoint, continued use after a rewind and the persisted result
after a restart. Code restore covers checkpoints of the running process.

**Remaining:** the reference shows `esc again to clear` after the first Esc;
fdx still clears silently.

**Fix:** render the arm hint above the input while `esc_arm` is set.

**Files:** `src/app.c` (`K_ESC`, `esc_arm` state), `src/render.c` (hint row),
`tests/test_ux.c`, a visual invariant.

---

## Secondary gaps (not in the top 10)

- **Permission extras** — no auto-block countdown and no
  `ctrl+x r to report unwanted prompt`; "don't ask again" is session-scoped
  for file edits (matching the reference docs) and persists a project rule
  for Bash (`src/render.c` `draw_approval`, `src/app.c`).
- **Startup notices** — the `▎` notice has no fdx equivalent.
- **Model dialog depth** — no prices, no short names for models
  (`src/agent/model_discovery.c`).
- **Resume picker** — its look and keys are read by
  `tests/pty_past_conversations.py`; no golden covers it.
- **Placeholder clipping** — the cursor cell hides the first character of
  the New Session placeholder (`src/render.c`, `draw_new_agent`).

---

## UNKNOWN / not observable

| Area | Status | Why |
|---|---|---|
| Claude mouse behaviour | UNKNOWN | Not exercised in the captures. |
| Claude paste chips / image paste | UNKNOWN | Not exercised; documented only from official docs. |
| Claude Ctrl+O transcript content | UNKNOWN | Not exercised. |
| Claude task view | UNKNOWN | Not exercised. |
| Claude Rewind content | UNKNOWN | Only the menu was captured, then cancelled. |
| Claude model/theme persistence after selection | UNKNOWN | The selectors were cancelled in the captures. |
| Claude subagent rendering in a conversation | UNKNOWN | Not reachable with the mock setup. |
| Claude full permission matrix per tool | UNKNOWN | Only Bash/plan-mode prompts were captured. |
| Claude exact double-press timeout | UNKNOWN | Observation: ~1 s is too late; exact value unknown. |
| Claude details pane in the agents view | UNKNOWN | No such pane was observed. |
| Cause of the background session stop (`No LLM gateway`) | UNKNOWN | Esc may have caused it or it may have failed alone. |
| Role of the short-lived helper process at exit | UNKNOWN | PIDs were gone when inspected. |
| Byte-exact SGR before/after launch | UNKNOWN | Terminal mode flags matched; bytes were not compared. |
| fdx hub at 40x16 | Invariant only | Covered by visual invariant 27, not a golden frame. |

---

## Evidence index

- Claude screens: `research/claude-code/captures/` (24, 25, 26, 27, 28,
  29, 30, 32, 33, 37, 39, 40, 41, 42–50; agents 07/09/12/13/14/15/17/18;
  onboarding 01/03/05/06/23; help 08), and
  `research/claude-code/interactions/{input,menus,lifecycle,modes,responsive}/`.
- fdx screens: the 22 golden frames in `tests/visual/golden/`
  (01–03, 05, 08–22, 24–26) plus new 28/29; screen 27 is an invariant,
  `research/fdx/screens/`, `research/fdx/captures/`.
- fdx source read for the current column: `src/render.c`,
  `src/conversation.c`, `src/app.c`, `src/ux.c`, `src/input.c`,
  `src/util.c`, `src/tui_client.c`, `src/term.c`, `src/agent/provider_http.c`.
- Prior notes cross-checked (and corrected against captures where stale):
  `docs/ux/claude-code-*.md`, `agents-hub-reference.md`, `mode-mapping.md`,
  `fdx-ux-discrepancy-report.md`, `compatibility-matrix.md`,
  `implementation-status.md`.
