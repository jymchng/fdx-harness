# fdx UX — Input Interaction Specification

Tags: `[DOCS]` official interactive-mode reference · `[OBSERVED]` where
noted · `[FDX]` fdx implementation (code + tests) · `[DEVIATION]`.

## Editor model `[FDX]`

fdx uses a per-session line editor (`Editor`, `src/input.c`/`src/app.c`)
with: cursor within a logical line buffer supporting embedded newlines;
visual multi-row wrapping; cursor-first vertical movement (Up/Down move
within the wrapped/multiline rows first, then walk command history —
matching the reference `[DOCS]`); render cache rebuilt on width change.

## Submission rules `[DOCS]`+`[FDX]`

- `Enter` submits. With autocomplete open: Enter accepts the selection
  (menu) or submits as typed when no row is highlighted (mid-prompt list).
- Newline insertion (matching the reference's multiline table): `\`+Enter
  (all terminals, replaces the trailing backslash with a newline),
  `Ctrl+J` (any terminal), `Alt+Enter` (meta-capable
  terminals), `Shift+Enter` (terminal-dependent, same constraint as the
  reference), bracketed paste for blocks.
- A command (`/…`) is recognized only at message start; `!` and `#`
  likewise. Mid-prompt `/` triggers completion but submission runs the
  command only when it starts the message `[DOCS]`.

## Special prefixes `[FDX]`

| Prefix | Behavior |
| --- | --- |
| `/` | slash command (registry: `src/ux.c`; menu + ghost completion) |
| `!` | shell mode: runs through fdx's tool runtime in the session process; output enters the conversation; border label `! shell`; input text, caret and rule use the warning ink (`ux_shell_ink`) instead of the normal accent. The cell renderer has no background-color field, so there is no background tint; the persistent `! shell` badge is kept through history/scroll labels (`ux_shell_badge`) and Bash activity output uses the same warning ink. Tab completes the first word from executable names on `PATH` and later words from the file index (strict path prefix); ambiguous matches open the normal popup, Esc cancels, and normal-mode completion is unchanged. `!` lines are stored in the normal history with their prefix, Ctrl+R searches them in every scope, and Up/Down while the prompt starts with `!` recall shell lines only. A trailing `&` starts a local background job; `jobs` lists them (plus session task count), `fg %N` waits and opens its paged output, `jobs show %N` pages a finished job, and `kill %N` sends SIGTERM (`kill -KILL %N` / `kill -9 %N` falls back to SIGKILL). Each job records its exit status, completion raises a toast, and the output pager scrolls with ↑/↓ and PgUp/PgDn. `cd dir` persists as the shell working directory (shown on the `! shell` badge with the export count), `cd -` returns to the previous directory, and `export NAME=value` persists for later shell commands and background jobs in this session. `pwd` prints the cwd, `env` lists exports with secret-looking names redacted, `unset NAME` removes one, and `reset-shell` restores the project cwd and clears exports. With `persistShell` enabled, the cwd and up to eight non-secret exports are saved atomically in the session runtime dir and restored on the next attach with a `shell restored` notice; `reset-shell` deletes the saved state. `profile save NAME`, `profile list`, `profile apply NAME`, `profile delete NAME`, `profile rename OLD NEW`, `profile default NAME` and `profile export [NAME]` manage named cwd/export profiles in the user config dir; `profile import=<json>` validates and previews, then `profile import_apply` or `profile import_cancel` decides. Imports reuse the JSON/shellstate validation, redaction and caps, and a configured default profile is applied on attach when no session state is restored. The shell badge shows the active profile or `custom` |
| `@` | file, directory, agent or MCP-topic mention with path autocomplete; the resolved file context is attached to the message (not decorative) |
| `#` | memory note: saved to the session's notes (`/memory` lists them) |
| `[Pasted text #N]` | paste chip (see below) |

## Pasted content (§6.2) `[DOCS]`+`[FDX]`

- Bracketed-paste detection (`term.c`: `\x1b[200~…\x1b[201~`, CR→LF).
- The paste goes to the active surface: normally the input, but with the
  `/` or `@` menu open it is inserted into that token and the menu
  refilters, and during `Ctrl+R` search it becomes the search query
  (reference behavior, verified in `research/fdx/parity-input/`, round AF).
- The reference shows `paste again to expand` under a paste chip; a second
  paste appended a new chip in 2.1.336 (both clients), so fdx does not show
  that hint.
- Collapse thresholds aligned to the reference: **>800 chars or >3 lines**
  → chip `[Pasted text #N]` (one line) or `[Pasted text #N +K lines]`
  (K = lines after the first) `[DOCS]` (thresholds `ux.h`:
  `UX_PASTE_MAX_CHARS 800`, `UX_PASTE_MAX_LINES 3`; chip format fixed to
  the reference's exact spelling this session — see compatibility matrix).
- The displayed chip and the submitted content agree: on submit the chip
  expands to the full paste in the message payload
  (`app_send_user_message`), conversation renders the chip; deletion
  removes the chip whole; expanding shows a boxed preview.
- `[Image #N]`: a picture pasted with Ctrl+V or as the path of a file. It goes to
  the model; when the model takes no pictures, the conversation says so.

## Autocomplete interaction model (§6.3) `[DOCS]`+`[FDX]`

- Commands: typing `/` (start or mid-prompt after space) opens the menu
  with name, argument hint and description columns; filter as you type
  (prefix first, then substring — the reference's menu rules); ↑↓ select,
  Tab accepts (or opens the list when ambiguous), Enter accepts, Esc
  closes. Ghost completion (classic renderer): the unmatched remainder of
  the single prefix match renders inline with a `+N` count badge for
  additional matches `[DOCS]`.
- Files (`@`): partial path suggestions, fuzzy filtering, Tab accepts and
  inserts with a trailing space (insertion replaces the typed token —
  reference rule `[DOCS]`).
- Empty input `?` toggles the keyboard-shortcut overlay (typing `?` with
  text inserts the character) `[DOCS]`.

## History `[DOCS]`+`[FDX]`

- Per-session history; Up/Down recall after cursor reaches the first/last
  logical line (column preserved across lines); consecutive duplicate
  submissions record once. While browsing, the rule above the input shows
  `History N/M` (N = 1-based position from the oldest entry, M = entries),
  like the reference.
- **Persistent per-project history:** submitted prompts are appended to
  `~/.local/state/fdx/history-<hash of the project root>` and loaded into
  every session editor (and the New Session input) when it is created, so
  a new run in the same directory recalls earlier prompts, like the
  reference. Entries are stored one per line with `\\`, `\n`, `\r` escapes
  so multiline prompts round-trip; the newest `ED_HISTORY_MAX` (200)
  entries are kept. Reading is defensive: only complete newline-terminated
  lines load, CRLF endings are accepted, and entries with an embedded NUL
  are skipped, so a truncated write cannot inject a partial prompt. Paste
  chips are expanded before storing, because attachments are session-scoped:
  a recalled prompt keeps the pasted content (as plain text, not a chip).
- `Ctrl+R` reverse search: inline match renders in the input; every query
  edit re-filters from the newest entry; `Ctrl+R`/Up step older and Down
  newer (no wrapping); Tab/Enter accept into the input without running it;
  Esc or Ctrl+C cancels and restores the original input; a query with no
  match clears the match and shows `(no match)`. Multiline entries are
  inserted as multiline text. `Ctrl+S` cycles the search scope
  `everywhere` -> `session` -> `project` (the scope is labelled on the
  reverse-search line), keeping the query; the scope resets to `everywhere`
  when search reopens and the temporary list is dropped when it closes
  `[DOCS]`+`[FDX]` (verified in `research/fdx/parity-input/`, round AB).
- Cleared-draft recovery: a draft cleared by Ctrl+C is recalled with Up
  (10 most recent, session-scoped) `[DOCS]` `[FDX]`.

## Editing keys (readline semantics) `[DOCS]`+`[FDX]`

`Ctrl+A/E` line start/end (logical line) · `Ctrl+P/N` line up/down in a
multiline buffer (falls back to history at the edges, like Up/Down) ·
`Ctrl+K/U/W` kill-to-end /
kill-to-start / kill-previous-whitespace-run (multi-entry kill ring;
consecutive kills combine into the newest entry in buffer order - backward
kills prepend, forward kills append - and identical repeats are not
pushed) · `Ctrl+Y` yank newest kill · `Alt+Y` cycle older kills (yank-pop;
wraps, only while the cursor is still at the end of the yanked text) ·
`Alt+B/F` word motion · `Alt+D` delete-to-word-end · `Ctrl+_` undo input
edit · `Ctrl+D` forward-delete when input has text (exit-confirm when empty).
The same kill/yank keys work while a menu is open (the input is edited and
the menu refilters) and during `Ctrl+R` search, where they edit the search
query (verified against Claude Code 2.1.336 in
`research/fdx/parity-input/`, round AM).

Word boundaries follow the reference exactly: Alt+B/F/D treat
letters+digits as words (punctuation separates: `src/utils/foo.ts` stops
at ts, foo, utils, src); `Ctrl+W` ignores punctuation (one press removes
the whole path) `[DOCS]`. Unit-tested in `test_ux` (word-rule cases).
`Ctrl+U`/`Ctrl+K` respect logical line boundaries (a multiline draft is not
wiped by one `Ctrl+U`) `[OBSERVED]` - verified against Claude Code 2.1.336
in the tmux study under `research/fdx/parity-input/`.

## Stash and interrupt `[FDX]`

- `Ctrl+S` stashes the draft (text) and clears the input; pressed again on
  an empty prompt restores it. (Reference also restores mode/paste state;
  fdx restores text — minor `[DEVIATION]`.)
- `Esc` interrupts a running turn (work kept); `Esc Esc` clears the draft
  (saved to history, Up recalls). With an input draft present, the first
  Esc arms the clear and the footer shows `esc again to clear` (the arm
  expires after 800 ms or on the next key). On an empty prompt it opens the menu of
  [/rewind](claude-code-session-lifecycle.md#going-back-to-a-prompt).

## Functional-integrity notes `[FDX]`

- Every input feature is wired to real behavior: shell mode executes via
  the session's tool runtime over IPC; mentions resolve real file context
  through the session; commands run the registry handlers; nothing is
  simulated. Streaming deltas are mirrored from the session process with
  delivery-ordering guarantees (see `assistant-response-presentation.md`).
- Session state (input text, cursor, scroll) survives terminal resize
  (visual screen 21) and detach/reattach.

## Unicode and grapheme editing `[FDX]`

- Cursor movement, Backspace and Delete step over extended grapheme
  clusters (`utf8_next_grapheme` / `utf8_prev_grapheme`), so a combining
  sequence (`e` + U+0301), a ZWJ emoji (`👨👩👧👦`) or a flag is never split
  in half.
- Display width gives zero columns to the zero-width joiner, variation
  selectors, bidi/zero-width marks and emoji skin-tone modifiers; CJK and
  emoji stay double-width. This keeps ZWJ sequences from showing gaps.
- The cluster rules are a pragmatic subset of UAX #29 (enough for input
  editing), not a full grapheme-break table; invalid UTF-8 bytes are still
  consumed one byte at a time as U+FFFD.
- **Canonical equivalence:** search and history matching compare NFC and NFD
  spellings as the same text (`utf8_nfd_simple` covers Latin-1/Extended-A
  precomposed letters and orders combining marks canonically; `ux_hist_match`
  then compares case-insensitively). Pasted text is not rewritten, so it keeps
  the user's own spelling.
- **East Asian Ambiguous width:** characters such as box drawing are one
  column by default and two with `[ui] ambiguous_width = "wide"` (or
  `FDX_AMBIGUOUS_WIDTH=wide`); `"auto"` follows a CJK locale. CJK and emoji are
  always double-width, independent of the setting.
- **Bidirectional text:** Hebrew/Arabic ranges are classified
  (`utf8_cp_rtl`, `utf8_has_rtl`). Editing stays in logical order and stays
  grapheme-aware; fdx does not reorder the display itself, so visual order is
  whatever the terminal's bidi support produces. Every prompt - including New
  Session - now shares `ed_key()` for arrows, Home/End, Delete and the kill
  keys, so mixed RTL/LTR text can be edited everywhere (the tmux study in
  `research/fdx/parity-input/` found the New Session prompt ignored arrows).
- **Bidi display:** for display only, LTR code/path runs inside RTL text are
  isolated with LRI/PDI (the buffer is never changed), brackets are mirrored
  in RTL context, and the cursor column comes from a simplified visual mapping
  - an offset inside an RTL run is measured from the run's right edge. Every
  prompt and row uses it through `ux_bidi_clip()`: the conversation and New
  Session input, the hub rename/spawn/reply bars, the resume rename, the
  reverse-search line, popup rows and the approval comment/feedback field.
  This is not full UAX #9; it covers mixed input on one line, and the terminal
  still decides final visual order.
  - Wrapped text is mapped per row: the cursor is recorded after the wrap
    decision, so a character that starts a new row puts the cursor at column 0
    of that row, and a selection span is mapped with `utf8_bidi_span()`.
  - Markdown replies rendered in the transcript get the same display-only
    isolation per line (`seglines_bidi_isolate` in `conversation.c`), so code
    spans and paths inside an RTL paragraph are kept together; the stored
    message text is unchanged.
  - Remaining limits: one paragraph per row, no explicit embeddings/overrides
    (LRE/RLE/PDF/LRO/RLO), no weak/neutral resolution beyond treating digits as
    ending an RTL run, mirroring only for ASCII brackets, and no reordering by
    fdx itself. The regression matrix lives in `test_text`.
