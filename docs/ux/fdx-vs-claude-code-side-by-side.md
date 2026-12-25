# fdx vs Claude Code — side-by-side UX/UI comparison

> A snapshot of the screens, kept for its captures. Features, commands and
> settings are compared in [parity.md](parity.md); where the two differ, that
> table is right.

Audit snapshot: 2026-12-21. The audit began at `006b2b3`; the multiline
input work landed as `532de57` while this comparison was being written, and
the comparison reflects that landed state (goldens 28/29).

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
| First-run flow | Theme picker (7 styles, live diff preview) → login method (3 options) → API-key confirmation → 2 security notes → main UI; later launches skip them **[O]** (captures 01, 03, 22, 23) | No onboarding: starts directly in the Agents Hub. Theme/model come from config, `/theme` and `/model` **[F]** (`src/app.c`) | Different |
| Landing screen | Main conversation: logo header, `▎` startup notice, effort line, rule-framed `❯` input with a rotating `Try "…"` placeholder, footer pill + `← for agents` **[O]** (24) | Agents Hub list or its empty state (default launch); `--attach` opens the conversation directly. The hub has no input; `N` opens a separate `✻ fdx / New Session` page **[F]** (golden 01; `main.c`, `draw_hub`) | Different |
| Empty state | Empty hub: three sections with explanatory subtitles + a tagline. Empty conversation: input placeholder only **[O]** (17, 18) | Hub: `No live sessions discovered.` / `Press N to create one…` / detach tip. Empty conversation: centred `✻ Welcome to fdx` + 5 tips **[F]** (`draw_welcome`) | Close |
| Startup notices / effort | `▎`-gutter notice (auto-mode explanation) and right-aligned `◐ medium · /effort` above the top rule **[O]** (24) | No startup notice and no effort line in any captured fdx screen **[F]** | Missing |
| New-session entry | Type a task into the hub's dispatch input; Enter creates **[O]** (07/17/18 agents captures) | `N` → `✻ fdx / New Session` page with `❯` input, footer `↵ create · esc back` **[F]** (golden 02) | Close |
| Responsive | Logo art dropped below ~70 columns; sections dropped as height shrinks; input always kept **[O]** (17/18 series) | 3-row logo at ≥60 columns, 1-row below; hub sections at H≥18, subtitles at H≥22; input only on conversation/new-session screens **[F]** (`logo_header`, `draw_hub`) | Close |
| Placeholder rendering | Placeholder fully visible: `❯ Try "how does <filepath> work?"` **[O]** (24) | Placeholder fully visible; the cursor is a reverse-video first hint cell, not a blank over it **[F]** (`draw_new_agent`) | Match |

## 2. Header

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Brand block | 3-row mascot, left margins 1/0/1; text column at column 11 **[O]** (24) | 3-row `▟██████▙ / █ ✻ █ / ▜██████▛`; text column at column 11 **[F]** (`logo_header`) | Close |
| Identity lines | `Claude Code v2.1.336` / `Opus 5.5 · API Usage Billing` / `~/fdx`; agents view: `New sessions: Opus 5.5 · medium effort · ~/fdx` + `nothing running` **[O]** (24, 07) | `fdx 4.0` / `Agents Hub · N sessions` or `session-<id> ✓` / project root **[F]** (golden 01, 25) | Close |
| Conversation header | Content, not chrome: it scrolls away with the transcript **[O]** (first-screen doc) | Same: `draw_header` returns early once `conv.n > 0`; header lines are prepended to the transcript **[F]** (`build_header_lines`; golden 03 shows the logo partly scrolled off) | Match |
| Narrow widths | Art dropped at 68 columns in the agents view; 3 text rows remain; text wraps at 40x16 **[O]** (17/18 series; first-screen doc) | Art kept down to 60 columns, then a 1-row `✻ fdx · session … /root` header **[F]** (`logo_header`) | Close |
| Secondary screens | No separate chrome header: menus and dialogs overlay the transcript, whose header may still be visible above **[O]** (menus/04, 05) | Every state gets a header: `✻ fdx / Transcript`, `/Keyboard shortcuts`, `/New Session`, `/Agents Hub` **[F]** (`draw_header`) | Different |

## 3. Conversation message markers

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| User message | `❯ ` at column 0, 2-column hanging indent **[O]** (28/29) | `> ` bold at column 0, 2-column hanging indent; `[HH:MM]` only in the transcript viewer **[F]** (`MSG_USER`) | Different |
| Assistant message | One `● ` at the start of a reply; later paragraphs/blocks are indented 2 columns, not re-bulleted **[O]** (29/32) | `● ` on every paragraph bucket, because the session splits replies at paragraph breaks into separate messages; continuation indent 2 **[F]** (`MSG_AGENT`) | Different |
| Tool block | Consolidated summary line, 2-space indent, no bullet: `Read 1 file` **[O]** (33) | `⏺ Read README.md  ✓` + `  ⎿ Reading README.md`; failure adds `✗` **[F]** (goldens 08/09) | Different |
| Turn completion | `✻ Cogitated for 2s · done 8:27 AM` **[O]** (29/32) | No completion line **[F]** (`src/tui_client.c` resets `turn_started` without emitting one) | Missing |
| Interrupt | Partial text kept, then `  ⎿ Interrupted · What should Claude do instead?` **[O]** (37/40) | Partial text kept; a separate dim system line `· Interrupted — completed work is kept.`; Ctrl+C adds `· Interrupt sent — stopping the agent.` **[F]** (`src/app.c`) | Different |
| Queued message | `  ⎿ Queued · ctrl+x ctrl+s to send now`; input `Press up to edit queued messages` **[O]** (27) | `· Message queued — it will run when the current task finishes.`; no send-now and no recall **[F]** (`src/tui_client.c`, `src/app.c`) | Close |
| System notices | Not captured inside the conversation **[U]** | `· ` dim prefix, e.g. `· Press Ctrl+C again to exit.` **[F]** (golden 20) | UNKNOWN |
| Error | Not observed in a conversation **[U]** | `✗ ` red + text **[F]** (`MSG_ERROR`) | UNKNOWN |
| Spacing | Blank line between user message and reply, and before the completion line **[O]** (28/29) | No blank line between `> hello` and `● Hi`; consecutive messages are packed **[F]** (golden 03) | Different |

## 4. Markdown

Reference sample: `MARKDOWN` prompt, capture 50. fdx has no Markdown capture;
the rendering path is `msg_build_cache` → `MSG_AGENT` → `wrap_text` only.

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Heading | `# Mock heading` → `Mock heading`; the first line carries `● ` **[O]** (50) | Raw text, `#` kept **[F]** (`src/conversation.c` MSG_AGENT) | Different |
| Inline styling | Bold/italic/inline-code/link markers stripped (no SGR in this terminal configuration) **[O]** (50) | Raw markers kept (`**`, `` ` ``, `[]()`) **[F]** | Different |
| Lists | Numbered markers preserved at 2-column indent; nested bullets at 5 columns **[O]** (50) | Raw text lines, no list layout **[F]** | Different |
| Block quote | `▎ ` bar prefix **[O]** (50) | Raw `> ` text (which visually collides with fdx's own user-message marker) **[F]** | Different |
| Fenced code | Fence lines dropped; 2-column indent plus the code's own indentation **[O]** (50) | Raw fence lines and code **[F]** | Different |
| Table | Full box-drawing table with padded columns (`┌┬┐ ├┼┤ └┴┘ │`) **[O]** (50) | Raw pipe text; no table renderer exists in `src/` **[F]** | Missing |
| Overall | Structured Markdown-lite rendering | Plain wrapped text | Different |

Doc drift worth fixing: `docs/ux/typography-and-symbols.md` and
`docs/ux/assistant-response-presentation.md` both claim fdx has
"markdown-lite" styling (code spans, bold). The conversation renderer does
not implement it; only tool/activity lines get any structural treatment.

## 5. Input editor + multiline

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Prompt glyph | `❯ ` at column 0 **[O]** (24) | `> ` in the conversation; `❯ ` on the New Session page **[F]** (`render_input_content`, `draw_new_agent`) | Different |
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
| Presentation | Toggles a keybinding panel in the footer; the transcript stays visible **[O]** (03-help) | The keys stand below the prompt in place of the footer; the conversation stays **[F]** (`help_panel`, golden 14). In the agents view still a page | Match |
| Content | shell mode, `/`, `@`, `/btw`, esc esc, modes, transcript, tasks, `\`+Enter, effort, undo, suspend, image paste, model, stash, `$EDITOR`, keybindings **[O]** (03-help) | The same list **[F]** (`help_panel`); all keys are in `docs/ux/keyboard-shortcuts.md` | Match |
| Layout | 3 grouped columns **[O]** (03-help) | 3 columns, 2 below 80 and 1 below 60 **[F]** | Match |
| Close | `?` again **[O]** (03-help) | `?`, Esc, or any other key, which then does its own work **[F]** | Match |

## 9. Modes

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Cycle | auto → manual → accept edits → plan → auto **[O]** (10-modes notes; modes/cc-*) | manual → accept edits → plan → auto → manual **[F]** (`ux_mode_next`; `mode-mapping.md`) | Close |
| Default | auto in this build **[O]** (24) | manual **[F]** (`UX_MODE_MANUAL`) | Different |
| Pill set | `⏵⏵ auto mode on`, `⏸ manual mode on`, `⏵⏵ accept edits on`, `⏸ plan mode on` **[O]** (mode captures) | `⏸ manual mode on`, `⏵⏵ accept edits on`, `⏸ plan mode on`, `⏵⏵ auto mode on`, `⏵⏵⏵ bypass permissions on`, `⏵⏵ don't ask mode on` **[F]** (`ux_mode_pill`) | Close |
| Placement | Footer, pill first, hints after **[O]** (24) | Footer, pill first, hints after **[F]** (`draw_footer`) | Match |
| Auto mode | Risk classifier that blocks unsafe calls **[O]** (docs + notices) | `auto` mode exists (non-destructive calls run, destructive ones prompt) but there is no classifier **[F]** (`ux_mode_decide`) | Partial |
| Hub pill | Shortened to `⏵⏵ auto mode` **[O]** (41) | Full pill + hub hints **[F]** (golden 25) | Close |

## 10. Model / theme selectors

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Model entry | `/model` **[O]** (menus/04) | `/model` or Alt+P **[F]** (`src/app.c`) | Close |
| Model presentation | Full-width dialog with `▔` top rule, title, subtitle, numbered 1–5 options, effort row, per-model prices **[O]** (menus/04) | The same dialog in place of the prompt: `▔` rule, title, subtitle, numbered rows, effort row, keys **[F]** (`draw_model_dialog`, golden 13). The rows are `provider/model` of all providers instead of five aliases, without prices, and scroll when they do not fit | Close |
| Model scope | `s` = session only; Enter saves the default **[O]** (menus/04) | `s` = session only; Enter = this session and new ones of this window **[F]** (`app_accept_model_popup`) | Close |
| Model cancel | Prints `❯ /model` + `⎿ Kept model as Opus 5.5 (default)` **[O]** (menus/04) | `Kept model as provider/model` **[F]** | Close |
| Theme entry | `/theme` **[O]** (menus/05) | `/theme` **[F]** (`src/app.c`) | Close |
| Theme options | Auto + 6 styles + `New custom theme…` **[O]** (menus/05) | The same six styles by the same names, then own themes **[F]** (`theme_label`). No `Auto (match terminal)`; `n` makes a new theme | Close |
| Theme preview | Live diff preview + `Syntax theme: … (ctrl+t to disable)` **[O]** (menus/05) | The dialog and the conversation above it take the colours at once; a small diff shows red and green **[F]** (`theme_sample`), without syntax colours | Close |
| Theme keys / footer | Up/Down, Enter select, Ctrl+T, Esc **[O]** (menus/05) | `Enter to select … Esc to cancel`, with the scope and the keys for search and new themes **[F]** | Close |
| Theme visual | Captured **[O]** (menus/05) | The dialog in place of the prompt, `▔` rule and `✔` **[F]** (`draw_picker`; `docs/evidence/ui-2/`) | Match |

## 11. Streaming / working indicator

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Spinner frames | `· ✢ * ✶ ✻ ✽ ✻ ✶ * ✢` ping-pong, ~250 ms **[O]** (35/37/39) | Same set, 240 ms **[F]** (`SPIN`, `ux_spin`; `animation-specification.md`) | Match |
| Status line | Transcript row `✽ Baking… (2s · ↓ 89 tokens)` **[O]** (39) | Above the rules: `✻ Thinking… (2s)` **[F]** (`draw_status_row`) | Close |
| Verb source | Whimsical rotating verbs (Baking, Cogitated, Brewed…) **[O]** (29/37/39) | Operation-derived Reading / Editing / Running commands / Thinking **[F]** (`ux_verb`) | Different |
| Token counter | `↓ N tokens` in the status line **[O]** (37/39) | None; provider usage is parsed but not surfaced **[F]** (`src/agent/provider_http.c`) | Missing |
| Tip line | `  ⎿ Tip: …` under the status **[O]** (37/39) | None **[F]** | Missing |
| Footer while working | Mode pill + `esc to interrupt` **[O]** (25/37) | Mode pill + `esc to interrupt` **[F]** (`draw_footer`) | Match |
| Turn completion | `✻ {Verb} for {n}s · done {h:mm AM/PM}` **[O]** (29/32) | None **[F]** | Missing |
| Interrupt | Partial text + `⎿ Interrupted · What should Claude do instead?` **[O]** (37/40) | Partial text + `· Interrupted — completed work is kept.` **[F]** (`src/app.c`) | Different |
| Waiting / retry | `✻ Waiting for API response · will retry in 3m 37s · check your network` **[O]** (27) | No waiting/retry state; no retry loop in the provider **[F]** (`src/agent/provider_http.c`) | Missing |
| Queued message | `⎿ Queued · ctrl+x ctrl+s to send now` **[O]** (27) | System note only **[F]** | Close |
| Resize mid-stream | Re-wraps, work continues **[O]** (39) | Same; visual screen 21-part-B asserts `esc to interrupt` and live content after a resize **[F]** | Match |

## 12. Tool call / result

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Running | `  Reading 1 file…` (2-space indent, no bullet) **[O]** (33; tool reference) | `⏺ Read README.md  <spinner>` **[F]** (`MSG_ACTIVITY` running) | Different |
| Done | `  Read 1 file` (past tense, no arguments) **[O]** (33) | `⏺ Read README.md  ✓` + `  ⎿ Reading README.md` **[F]** (golden 08) | Different |
| Failure | Not observed **[U]** | `⏺ Read missing.txt · cannot read file: missing.txt  ✗` + `⎿` **[F]** (golden 09) | UNKNOWN |
| Detail | No output body in the default view; Ctrl+O transcript not exercised **[U]** (tool reference) | 3 detail lines + `… +N lines (ctrl+o to expand)`; full detail in Ctrl+O **[F]** (goldens 15/16) | Different |
| Grouping | Documented as `Called X 3 times`; not observed **[U]** | `⏺ <summary> ×N (ctrl+o to expand)` for runs ≥3 **[F]** (`src/conversation.c`) | Close |
| Approval gate | Tool call opens the modal permission prompt; approving resumes the same turn **[O]** (42–49) | Approval switches to `ST_APPROVAL`; approving resumes the tool call **[F]** (`test_approvals`) | Close |
| Arguments | Not shown in the default view **[O]** (33) | Target shown in the header (`Read README.md`) **[F]** | Different |

## 13. Permission dialog

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Layout | Open layout, no box: headline, `╌` fences, `│` reason gutter, `⚠`, question, numbered options, one footer **[O]** (47/48) | Same structure in the same order **[F]** (goldens 10, 10c) | Match |
| Placement | Modal inline in the conversation; the transcript stays visible above **[O]** (47) | In place of the prompt; the conversation stays visible above **[F]** (`draw_approval_screen`) | Match |
| Headline / description | `Bash command` + `Create a marker file` **[O]** (47) | `Bash command`, `Create file` **[F]** (golden 10). No description line: fdx does not pass on the one the model gives | Close |
| Target display | Exact command fenced (`touch /data/tmp/perm-demo`) **[O]** (47) | All of the command between fences, scrolled with PgUp/PgDn when it is longer than the screen **[F]** | Match |
| Reason gutter | Yes (auto-mode explanation) **[O]** (47) | Only when it adds something: a hook, the network, a protected file **[F]** (`reason_adds_nothing`) | Match |
| Warning / countdown | `⚠ Claude Code will automatically block this request in 1:59 …` **[O]** (47/49) | None **[F]** | Missing |
| Options | `1. Yes`, `2. Yes, and always allow access to /data/tmp from this project`, `3. No` **[O]** (47/48) | `1. Yes`, `2. Yes, and don't ask again this session`, for commands also `… in this project` and `… switch to auto mode`, last `No` **[F]** (`ux_perm_label`). A digit chooses, Enter answers | Close |
| Selection / default | `❯` marker, default option 1 **[O]** (47) | `❯` marker, default option 1 **[F]** (golden 10) | Match |
| Footer | `Esc to cancel · Tab to amend · ctrl+x r to report unwanted prompt` **[O]** (47) | `Esc to cancel · Tab to amend` **[F]**; there is nobody to report an unwanted prompt to | Close |
| Tab / comment | Tab amends / opens a comment field **[O]** (docs; footer) | Tab writes a note into the chosen answer **[F]** (golden 10b) | Match |

## 14. Agents Hub

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Entry | `claude agents`, or Left arrow backgrounds the session and opens the view **[O]** (41); Ctrl+G is `$EDITOR` in Claude | Starts in the hub; `Ctrl+G` toggles hub ↔ conversation; `/agents`, `/resume` also reach it **[F]** (`src/app.c`) | Close |
| Header | 3-row logo; `New sessions: Opus 5.5 · medium effort · ~/fdx`; `nothing running` / `1 completed` **[O]** (07/41) | 3-row logo; `Agents Hub · N sessions`; project root **[F]** (golden 01/25) | Close |
| Sections | Needs input / Working / Completed, each with a subtitle; shown at normal heights and dropped as height shrinks **[O]** (17/18 series) | Needs input / Working / Ready / Completed / Stopped with subtitles; shown only when sessions exist **[F]** (`hub_section_name`) | Close |
| Row | `∙ <title> … 0s` with a right-aligned age **[O]** (41) | `❯ ✓ session-<id> … DONE` + task line at column 6 **[F]** (golden 25) | Different |
| Selection marker | `❯` **[O]** (07/41) | `❯` **[F]** (`draw_hub_row`) | Match |
| Dispatch input | Rule-framed `❯ describe a task for a new session` + `? for shortcuts` **[O]** (07/17/18) | No visible field; the first character typed opens `✻ fdx / New Session` with it **[F]** (golden 02) | Close |
| Actions | Enter open/resume, Space reply, Ctrl+S switch views, Ctrl+F find, Alt+↑/↓ groups, `?` help, Esc quit/return (the header says `esc returns`, the sandbox did not), Ctrl+C twice exits **[O]** (08; lifecycle notes) | Enter/→ attach, Space reply, Ctrl+R rename, Tab details, Alt+A spawn, Ctrl+N new, Alt+D detach, Ctrl+C twice quit, Ctrl+G toggle, `?` shortcuts **[F]** (`agents-hub-reference.md`) | Close |
| Details | No details pane observed **[U]** | Details pane with project/task/status/agents; Tab toggles; Alt+A spawns a subagent **[F]** (goldens 25/26) | UNKNOWN |
| Empty state | Sections + subtitles + tagline **[O]** (17) | `No live sessions discovered.` + `Press N…` + detach tip **[F]** (golden 01) | Close |
| Status vocabulary | Implied by section; elapsed time on the row **[O]** (41) | Explicit READY / RUNNING / WAITING / DONE / FAILED / STOPPED + `dead` **[F]** (`hub_status_str`) | Different |
| Responsive | Logo dropped at 68 columns; sections 3 → 2 → 0 with height; input kept **[O]** (17/18 series) | Logo ≥60 columns; sections at H≥18; subtitles at H≥22; flat windowed fallback with `↓ N more` **[F]** (`draw_hub`) | Close |

## 15. Footer

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Idle conversation | `  ⏵⏵ auto mode on (shift+tab to cycle) · ← for agents` **[O]** (24) | `  ⏸ manual mode on (shift+tab to cycle) · ? for shortcuts` **[F]** (golden 03) | Close |
| Working | Mode pill + `esc to interrupt` **[O]** (25) | Mode pill + `esc to interrupt` **[F]** | Match |
| Manual wording | `⏸ manual mode on · ? for shortcuts` **[O]** (10-modes) | `⏸ manual mode on (shift+tab to cycle) · ? for shortcuts` **[F]** | Close |
| Agents view | `  ? for shortcuts` **[O]** (17) | Pill + `enter to resume · space to reply · tab details · ? for shortcuts · ctrl+r rename` **[F]** (golden 25, truncated at width) | Different |
| Help open | Footer is replaced by the key panel **[O]** (03-help) | The key panel replaces it **[F]** (golden 14) | Match |
| Popup open | Mode pill kept **[O]** (01-slash-menu) | Mode pill kept under the slash and file menus; other pickers are dialogs with keys of their own **[F]** (golden 11) | Match |
| Background work | Not observed **[U]** | Appends `N background tasks` / `N shells` **[F]** (`draw_footer`) | UNKNOWN |
| Narrow width | One-line hint (`? for shortcuts`) fits at every captured width; the header wraps at 60x24 **[O]** (18-agents-sections-60x24) | Hints truncate/ellipsize at the pane width (golden 11 `esc ...`, golden 25 `tab...`) **[F]** | Close |

## 16. Exit / restore

| Surface | Claude Code (observed) | fdx (current) | Verdict |
|---|---|---|---|
| Ctrl+D | First press shows footer hint `Press Ctrl-D again to exit`; second within a short window exits; exact timeout UNKNOWN **[O]** (lifecycle 02) | 800 ms window; hint is a dim system line `· Press Ctrl+D again to exit.` **[F]** (`src/app.c`) | Close |
| Ctrl+C | First press (idle) shows `Press Ctrl-C again to exit`; second exits **[O]** (06/07) | 3-stage interrupt → clear input → exit, 2 s window; hints as system lines **[F]** (`src/app.c`) | Close |
| `/exit` | Immediate exit **[O]** (04/05) | Immediate (`ST_EXIT`) **[F]** | Match |
| Alternate screen | Restored on normal exit; terminal state identical **[O]** (29/30) | `?1049h` / `?1049l` restore **[F]** (`src/term.c`) | Match |
| Mid-generation exit | Prints `Resume this session with: claude --bare --resume <id>`; no process survives **[O]** (26/27) | Prints `Resume this session with: fdx --resume <id>` on exit; the session process keeps running by design (the TUI is an IPC client) **[F]** (`src/main.c`) | Close |
| Resume | `--continue` latest; `--resume` picker with search, preview, rename, archive **[O]** (15/16/17) | `--continue` latest; `--resume [<id>]` and `/resume` open a persisted-session picker (filter, title, age, message count, last-message preview; Ctrl+R rename, Ctrl+D archive, Ctrl+A archived view; Tab reaches the live hub) **[F]** (`src/app.c`, `src/main.c`, `src/session/persisted.c`) | Close |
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

### 3. The Agents Hub shows no dispatch input

Since card 346 text typed in the hub is a task (it opens the New Session
prompt with it), so only the visible field is still missing. As first seen:

The hub is the landing screen, but you cannot start a task from it: `N`
opens a separate page. The reference lets you type a task directly in the
agents view and press Enter, which is the primary entry point of that
screen.

**Fix:** add a rule-framed input to the hub (reuse the `Editor` and
`draw_input` path), with Enter creating and attaching a session, `N` kept as
the expanded form, and the reference placeholder `describe a task for a new
session` plus `? for shortcuts`.

**Files:** `src/render.c` (`draw_hub`, `ui_render`), `src/app.c` (hub key
dispatch, new-session path), `tests/visual/golden/01`, `25`,
`docs/ux/agents-hub-reference.md`.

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

The reference keeps the partial reply and appends
`⎿ Interrupted · What should Claude do instead?` under it. fdx adds a
separate `· Interrupted — completed work is kept.` system line (and a
second `· Interrupt sent` line on Ctrl+C), which detaches the notice from
the reply and duplicates it.

**Fix:** on Esc/Ctrl+C during a turn, append an interrupted detail line to
the current assistant message instead of a system message, and drop the
duplicate Ctrl+C notice. Add an invariant asserting the interrupted line and
the kept partial text.

**Files:** `src/app.c` (`K_ESC`, Ctrl+C branch), `src/conversation.c`
(message model), `tests/visual/samples/`, `tests/test_conversation.c`.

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

The reference status line carries the token counter and a rotating tip, and
has a distinct waiting/retry state. fdx shows only spinner + verb + elapsed,
so long turns give no progress signal and provider waits look like work.

**Fix:** surface provider usage tokens in the status row, add the
`⎿ Tip: …` line, and add a waiting/backoff state (with retry countdown) when
the provider is not responding. Keep the elapsed timer and the state-driven
spinner.

**Files:** `src/render.c` (`draw_status_row`), `src/tui_client.c` (event
payload), `src/session/session_agent.c` (usage events),
`src/agent/provider_http.c` (usage/backoff), `src/ux.c` (tips),
`tests/visual/` invariants.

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
- **Queued messages** — fdx has no send-now (`ctrl+x ctrl+s`) and no
  Up-to-recall of queued messages (`src/app.c`, `src/tui_client.c`).
- **Effort line and startup notices** — `◐ medium · /effort` and the `▎`
  startup notice have no fdx equivalent (provider-independent runtime;
  `src/render.c`).
- **Model dialog depth** — no prices, no short names for models
  (`src/agent/model_discovery.c`).
- **Resume picker** — preview, rename and archive now match the reference
  (`src/app.c`, `draw_resume`, `src/session/persisted.c`); the picker's
  visual is still not covered by a golden.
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
| fdx theme-picker visual | UNKNOWN | No capture; code path only. |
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
