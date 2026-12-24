# fdx documentation

Index of the `docs/` tree. The product overview is the repository
`README.md`; this page is the map for the reference set, research notes and
phase records.

## Getting started

| Document | What it covers |
| --- | --- |
| [TESTING.md](TESTING.md) | Build/test entry points: 39 unit/integration suites, PTY smoke, visual harness, shell regression. |
| [VERIFICATION_LOG.txt](VERIFICATION_LOG.txt) | Dated verification runs (Phase 2, Phase 3, Phase 4). |
| [searxng-user-guide.md](searxng-user-guide.md) | Setting up and using SearXNG with fdx. |

Phase records are listed under [Phases](#phases) below.

## UX reference (`ux/`)

Start with [reference-overview.md](ux/reference-overview.md) - it explains the
reference model and the `[OBSERVED]`/`[DOCS]`/`[FDX]` evidence tags used
throughout the set.

### Status and evidence

| Document | What it covers |
| --- | --- |
| [parity.md](ux/parity.md) | Claude Code and fdx, feature by feature: same, partly, missing, with the proof and the open cards. The one table to keep up to date. |
| [tool-suite-parity.md](ux/tool-suite-parity.md) | How the tools of fdx behave: arguments, limits, errors. |
| [implementation-status.md](ux/implementation-status.md) | Acceptance checklist: visual, interaction, animation and functional claims with current counts. |
| [visual-regression-tests.md](ux/visual-regression-tests.md) | The 27-entry visual harness (22 golden + 5 invariant) and what each screen asserts. |
| [mode-mapping.md](ux/mode-mapping.md) | Why the permission-mode pills differ: Claude's cycle vs fdx's. |
| [provider-reference.md](ux/provider-reference.md) | `/model` provider catalog, HTTP runtime, and JSON settings precedence. |
| [custom-providers.md](ux/custom-providers.md) | Free-form provider ids, wire-dialect precedence, `apiKeyEnv`, and custom `providers` definitions. |
| [model-discovery.md](ux/model-discovery.md) | Opt-in live `GET <baseUrl>/models` discovery for the `/model` picker: settings keys, parsing, fallback and caching. |
| [auth.md](ux/auth.md) | `fdx auth`: credential store, masking, OAuth/token-paste login, runtime precedence. |

### Interaction and layout

| Document | What it covers |
| --- | --- |
| [keyboard-shortcuts.md](ux/keyboard-shortcuts.md) | Full key table, including hub and transcript keys. |
| [slash-commands.md](ux/slash-commands.md) | Command registry, filtering, aliases and semantics. |
| [mentions-and-autocomplete.md](ux/mentions-and-autocomplete.md) | `@` mentions, file/command menus, ghost completion. |
| [input-interaction-specification.md](ux/input-interaction-specification.md) | Editing, multiline, paste chips, kill ring, word rules, undo. |
| [layout-specification.md](ux/layout-specification.md) | Screen zones and geometry. |
| [typography-and-symbols.md](ux/typography-and-symbols.md) | Glyphs, styles, wrapping and indentation. |
| [responsive-behavior.md](ux/responsive-behavior.md) | Small-terminal fallbacks, down to 40x16. |
| [scrolling-and-navigation.md](ux/scrolling-and-navigation.md) | Follow model, transcript jumps, wheel scrolling, no auto-jump. |
| [interaction-state-machine.md](ux/interaction-state-machine.md) | TUI states and transitions. |

### Presentation

| Document | What it covers |
| --- | --- |
| [assistant-response-presentation.md](ux/assistant-response-presentation.md) | Message markers, streaming text and response blocks. |
| [tool-execution-presentation.md](ux/tool-execution-presentation.md) | `⏺`/`⎿`/`✓`/`✗` tool blocks, collapse and grouping. |
| [permission-dialogs.md](ux/permission-dialogs.md) | Approval cards, numbered options, comment field and modes. |
| [animation-specification.md](ux/animation-specification.md) | Spinner, shimmer, cadence and stop rules. |
| [agents-hub-reference.md](ux/agents-hub-reference.md) | Agents Hub layout, sections and responsive rules. |
| [agents-hub-interaction-reference.md](ux/agents-hub-interaction-reference.md) | Claude's agents-view behaviour compared with the fdx hub implementation. |

### Claude Code reference set (`ux/claude-code-*.md`)

Consolidated references first:
[claude-code-reference.md](ux/claude-code-reference.md) (terminal),
[claude-code-interaction-reference.md](ux/claude-code-interaction-reference.md)
(interaction). Detailed slices:
[first screen](ux/claude-code-first-screen.md),
[launch lifecycle](ux/claude-code-launch-lifecycle.md),
[session lifecycle](ux/claude-code-session-lifecycle.md),
[input](ux/claude-code-input-reference.md),
[conversation](ux/claude-code-conversation-reference.md),
[tool interaction](ux/claude-code-tool-interaction-reference.md),
[permissions](ux/claude-code-permission-reference.md),
[keyboard](ux/claude-code-keyboard-reference.md),
[navigation map](ux/claude-code-navigation-map.md),
[animation inventory](ux/claude-code-animation-inventory.md),
[animation timelines](ux/claude-code-animation-timelines.md).

### Planning and reports

| Document | What it covers |
| --- | --- |
| [fdx-implementation-plan.md](ux/fdx-implementation-plan.md) | Phased plan for Claude Code fidelity work. |
| [implementation-report.md](ux/implementation-report.md) | What was implemented in the 2026-12-21 reference audit and how it was verified. |
| [fdx-ux-discrepancy-report.md](ux/fdx-ux-discrepancy-report.md) | Reference vs fdx gaps, with before/after evidence. |
| [fdx-todos-design.md](ux/fdx-todos-design.md) | TodoWrite findings and the design for a per-turn todo panel. |

## Research (`research/`)

The research notes behind the consolidated `ux/` reference set:

- [claude-code-overview.md](research/claude-code-overview.md) - what Claude Code is and how it is structured.
- [claude-code-commands.md](research/claude-code-commands.md) - CLI and slash-command inventory.
- [claude-code-mentions.md](research/claude-code-mentions.md) - prompt syntax, `@` mentions, `#` memory.
- [claude-code-keyboard-shortcuts.md](research/claude-code-keyboard-shortcuts.md) - key bindings by context.
- [claude-code-tui.md](research/claude-code-tui.md) - terminal UI, rendering and lifecycle.
- [claude-code-animations.md](research/claude-code-animations.md) - spinner, streaming and tool animation notes.
- [claude-code-permissions.md](research/claude-code-permissions.md) - permission model and approval UX.
- [claude-code-tool-ux.md](research/claude-code-tool-ux.md) - how tool calls and results are presented.
- [claude-code-compatibility-matrix.md](research/claude-code-compatibility-matrix.md) - the first compatibility pass (superseded by [ux/parity.md](ux/parity.md)).
- [fdx-ux-gap-analysis.md](research/fdx-ux-gap-analysis.md) - fdx gaps against Claude Code.
- [fdx-implementation-roadmap.md](research/fdx-implementation-roadmap.md) - prioritised roadmap and design sketches for the backlog.

## Phases

- [PHASE2.md](PHASE2.md) - multi-session runtime and IPC.
- [PHASE3.md](PHASE3.md) - coding-agent execution engine: orchestrator, workspaces, review, integration, persistence.
- [PHASE4.md](PHASE4.md) - Claude Code interaction-model parity: scope, verification log, 4.0.2 update. Current release line.
