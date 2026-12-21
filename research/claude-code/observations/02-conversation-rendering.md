# 02 - Conversation rendering

## Status: UNKNOWN (not observable)

Claude Code in this sandbox reaches the login screen only. No account, API
key or subscription is available, and the sandbox does not provide
credentials for `api.anthropic.com`. The running TUI therefore never shows
a conversation, so none of the following could be observed:

- user-message boundaries, markers or background
- assistant-message markers, paragraphs, indentation or continuation lines
- Markdown headings, lists, tables, quotes, links, inline code
- fenced code blocks, syntax highlighting, wrapping
- long-line wrapping and truncation
- blank-line rules between messages
- attachment / pasted-text rendering

Nothing is asserted here from memory. The only rendered Markdown that was
actually captured is the theme picker's static diff preview
(`captures/01-onboarding-theme-100x32.txt`), which is a preview widget, not
conversation output.

## What is known from the running app

- Assistant and tool blocks in the agents view are plain default-color text;
  the only SGR sequence in that capture is the reverse-video cursor.
- The app uses `…` (U+2026) for truncation and box-drawing rules around the
  input (see `01-screen-layout.md`, `15-colors-and-terminal-styling.md`).

## fdx side (not a reference observation)

fdx renders user messages with a `> ` prefix, agent messages with `⏺`,
tool results with `⎿`, continuation lines indented by two columns, and
Markdown through `src/conversation.c`. These are fdx's own conventions;
they have not been verified against a running Claude Code conversation.

## Official documentation

The public Claude Code documentation (https://code.claude.com/docs) was
used only for orientation, never to fill in a claimed observation. Any
future authenticated inspection should replace this file.
