# fdx UX Reference — Claude Code Overview

> History: how Claude Code was studied in December 2026. The comparison of today: [parity.md](parity.md).

Reference application: **Claude Code CLI v2.1.353** (official npm package
`@anthropic-ai/claude-code`, installed in this sandbox via
`npm install -g @anthropic-ai/claude-code`). Verified this session with
`claude --version` → `2.1.353 (Claude Code)`.

## Reference-availability note (read first)

The sandbox running this work reaches npm and the official documentation
sites but **blocks `api.anthropic.com` (HTTP 403 in ~28 ms)**. The
reference application therefore stops at its connectivity gate before
onboarding; interactive, credential-gated screens (authenticated
conversation, streaming, live permission prompts) could not be exercised
live. Per the mission this is reported, not faked.

What this means for the documents in this directory:

- Every fact is tagged with its evidence class (below).
- Everything that runs **locally without credentials** was re-observed
  live this session (2026-12-21, tmux 3.5a built from source in this
  sandbox): `--version`, `--help` + all subcommand helps, the
  connection-failure screen at three terminal sizes, and the installed
  binary's embedded UI strings. Raw captures: `captures/`.
- Everything behind credentials is documented from the **official
  documentation** (code.claude.com/docs, fetched live this session) and
  is marked `[DOCS]`. These claims must be re-verified against a logged-in
  session before being upgraded to `Exact` in the compatibility matrix.

## Evidence tags used across docs/ux/

| Tag | Meaning |
| --- | --- |
| `[OBSERVED]` | Captured directly from the installed CLI in this sandbox (see `captures/`) |
| `[DOCS]` | Quoted/summarized from official Claude Code documentation (fetched live) |
| `[INFERRED]` | Deduced from observed/doc'd behavior; not directly confirmed |
| `[FDX]` | fdx implementation decision (grounded in the repo's code) |
| `[DEVIATION]` | fdx knowingly differs from the reference; reason stated |

## How the reference was inspected this session

1. **Install**: official npm package (`@anthropic-ai/claude-code@2.1.353`),
   `claude --version` / `claude --help` verified `[OBSERVED]`
   (`captures/cli-help-fresh.txt`, `captures/version-fresh.txt`).
2. **tmux exploration**: tmux 3.5a compiled from source in-userspace for
   this task (ncurses 6.5 + libevent 2.1.12, `scripts/build_tmux.sh` in
   the delivery zip). `claude` launched at 80×24, 100×30, 120×40 and the
   locally-reachable screen captured at each size
   (`captures/ref-connect-*.txt`) `[OBSERVED]`.
3. **Binary string verification**: the installed binary's embedded strings
   were searched to confirm UI vocabulary — all documented CC spinner
   verbs (`Reticulating`, `Germinating`, `Moseying`, `Smooshing`, …) are
   present; `spinnerVerbs` / `spinnerTips` / `Pasted text #` /
   `ctrl+o to expand` identifiers exist. The spinner frame glyphs are NOT
   stored as plain literals in the Bun-compiled binary, so the exact frame
   sequence remains `[ASSUMPTION]` in `animation-specification.md`
   (honestly flagged, not fabricated).
4. **Official documentation**: interactive-mode, slash-commands and
   terminal-config pages fetched live this session and used as the
   `[DOCS]` basis for keyboard, command, theme and rendering claims.

## Product surface (what fdx parity covers)

- A terminal-first conversational coding agent: scrolling transcript +
  bottom input + hint footer; one process owns one conversation;
  background sessions with attach (`--bg`, `attach`, `stop`, `logs`, `rm`)
  `[DOCS]`+`[OBSERVED --help]`.
- Input grammar (order-sensitive, at message start): `/command`,
  `!shell`, `@mention`, `#memory`, `:emoji:`, paste chips
  `[Pasted text #N]` / `[Pasted text #N +K lines]`, `[Image #N]` `[DOCS]`.
- Permission engine with modes `default / acceptEdits / plan / auto /
  dontAsk / bypassPermissions`; per-tool rules `Tool(specifier)`;
  deny → ask → allow `[DOCS]`.
- Tools (Bash, Edit, Read, Write, Glob, Grep, WebFetch, WebSearch, Agent,
  Task tools, AskUserQuestion, …) presented as `⏺ Tool(args)` blocks with
  `⎿` result lines, collapse/expand, run grouping `[DOCS]`.
- Two renderers: classic (native scrollback) and fullscreen
  (`/tui fullscreen`, `CLAUDE_CODE_NO_FLICKER=1`, synchronized output)
  `[DOCS]`.
- Theme system: 6 built-ins + custom JSON themes with named tokens
  (`claude`, `claudeShimmer`, `text`, `error`, `success`, `permission`,
  `promptBorder`, `diffAdded`, `diffRemoved`, `userMessageBackground`,
  shimmer variants, `*_FOR_SUBAGENTS_ONLY`, `rainbow_*`) `[DOCS]`.
- State-driven animation: spinner + rotating status verbs during work;
  everything stops with the work; screen-reader mode removes decoration
  (`--ax-screen-reader`) `[DOCS]`.

## fdx disposition

fdx (C17, this repo) implements the observable interaction model of the
reference natively on its own runtime — provider-independent, multi-session
(one session = one process = one UDS socket), with its own agent execution
engine and tool runtime. Claude Code is never a runtime dependency and no
proprietary code was copied; only observable behavior was reproduced.
The mapping per area is documented in the 15 companion documents, with
`parity.md` as the summary and `implementation-status.md` as
the acceptance checklist.
