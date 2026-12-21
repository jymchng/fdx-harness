# Claude Code Prompt Syntax & Mentions — fdx Research

Source: official docs (interactive-mode, terminal-config) `[DOCS]`;
paste behavior partially verifiable offline `[OBSERVED]` via fdx-side tests
only. Tags as in claude-code-overview.md.

## Trigger inventory

| Prefix | Meaning | Completion UI | What the agent receives |
| --- | --- | --- | --- |
| `/` at start | Command or skill | menu w/ descriptions; filter as you type; Tab/Enter accept | the command's effect; trailing text = arguments |
| `/` mid-prompt (after space) | Command completion | fullscreen: list, no row highlighted (Enter still sends); classic: ghost text + `+N` count | command runs only when it starts the message |
| `!` at start | Shell mode | border/prompt tint (`bashBorder` token) | raw command runs; output enters session; Claude responds |
| `@` | File path mention | file path autocomplete; fuzzy; Tab accepts; cross-session suggestions after ≥1 letter (v2.1.232+) | the referenced file content/context |
| `#` at start | Memory shortcut | — | saves to CLAUDE.md (memory); rendered with `memoryBackgroundColor` |
| `:` | Emoji shortcode | `:name:` insert; ≥2 chars → suggestions | literal emoji |
| `[Pasted text #N +K lines]` | Collapsed paste chip | bracketed-paste detection | full pasted content, marked as pasted-from-elsewhere |
| `[Image #N]` | Clipboard image chip (Ctrl+V) | chip at cursor | image attachment, position-referenced |

## Multiline input `[DOCS]`

| Method | Binding | Availability |
| --- | --- | --- |
| Quick escape | `\` + Enter | all terminals |
| Ctrl+J | literal newline | all terminals, no setup |
| Option/Alt+Enter | newline | after Option-as-Meta |
| Shift+Enter | newline | native in iTerm2/WezTerm/Ghostty/Kitty/Warp/Windows Terminal 1.25+; `/terminal-setup` writes bindings for VS Code/Zed/older Alacritty |
| Paste mode | bracketed paste | code blocks/logs |

In vim INSERT mode Enter still submits; use `o`/`O`/Ctrl+J for newlines.

## Paste collapse `[DOCS]`

- Threshold: **>800 chars or >3 lines** → collapsed to
  `[Pasted text #1 +120 lines]`.
- Deleting across a chip removes it whole; Ctrl+Y (or `p` in vim NORMAL)
  restores it.
- Content cached under `~/.claude/paste-cache/` so history recall resends the
  full paste. If the cached paste is gone: plain prompts send remaining text;
  commands where removal changes semantics cancel submission and keep the
  original input.
- Invisible Unicode characters are stripped on Enter.
- fdx note: fdx already implements bracketed-paste chips
  (`[Pasted Text #N · K lines]`, thresholds 300 chars/3 lines) — adjusted to
  800/3 for parity in the Phase 4 work.

## Command/mention insertion rules `[DOCS]`

- Accepting a suggestion **replaces the typed token** and inserts the picked
  string plus a trailing space (fdx matches this already).
- Tab on a bare mid-prompt `/` lists every command.
- File path suggestions: partial paths accepted via Tab; most `.claude/`
  config is NOT discovered from `/add-dir` paths; network shares refused.

## Shell mode `!` `[DOCS]`

- Output of `!cmd` is added to the session; Claude responds to it.
- Ctrl+S stashes/restores a draft; a stashed `!` command restores in shell
  mode.
- fdx adaptation: `!` runs through fdx's own tool runtime (`tool exec`) in the
  session process — same UX, fdx security/permission boundary enforced.

## Memory `#` `[DOCS]`

- `#` at start opens memory save (CLAUDE.md / project / user choice).
- fdx adaptation: `#` adds a project note to the session's task board memory
  (fdx has no CLAUDE.md; the equivalent persistent store is the session
  metadata + `#`-notes file under the session's state dir).

## Word boundaries `[DOCS]`

- Alt+B/F/D and Option+Delete/Ctrl+Backspace treat words as runs of
  letters+digits (punctuation separates) — `src/utils/foo.ts` stops at ts,
  foo, utils, src.
- Ctrl+W ignores punctuation: one press removes all of `src/utils/foo.ts`.
- CJK text still moves/deletes one "word" per press.

## fdx disposition summary

Implemented in Phase 4 UX: `/` menu + mid-prompt ghost completion (classic
style), `!` shell mode, `@` mentions (already present, kept), `#` notes,
paste chip thresholds aligned, word-boundary rules for Ctrl+W vs Alt+D,
Ctrl+V image chip → **Adapted** (fdx accepts image chip placeholder only when
the provider supports attachments; otherwise shows unsupported notice).
