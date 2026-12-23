# Claude Code theme selector study (FDX parity CV)

- Date: 2026-12-22
- Claude Code: 2.1.336
- Terminal: tmux 3.5a, unique socket; captured at 60x24 and 40x20
- No environment dump, token or credential output was captured. The theme was
  temporarily switched to Dark mode to observe persistence and restored to
  Auto (match terminal) afterwards.

## Rows

At 60 columns the selector lists:

```
❯ ✔ Auto (match terminal)
    Dark mode
    Light mode
    Dark mode (colorblind-friendly)
    Light mode (colorblind-friendly)
    Dark mode (ANSI colors only)
    Light mode (ANSI colors only)
```

- `✔` marks the active row.
- `❯` is the selection marker.
- Auto/light/dark and colorblind/ANSI variants are separate rows.
- Footer at 60x24: `↑/↓ to navigate · Enter to select · Esc to go back`.

## Preview

The list is followed by a syntax-highlighted code sample:

```
1  function greet() {
2 -  console.log("Hello, World!");
2 +  console.log("Hello, Claude!");
3  }
```

Below it: `Syntax theme: Monokai Extended (ctrl+t to disable)`.
The preview colors follow the highlighted row while navigating, before the
choice is confirmed.

## Narrow width (40x20)

- The title and description wrap:
  `Choose the text style that looks / best with your terminal`.
- Only the selected row is visible; the list becomes a one-row window.
- The code sample still renders.
- The syntax-theme caption wraps:
  `Syntax theme: Monokai Extended / (ctrl+t to disable)`.
- Footer drops the arrow hint:
  `Enter to select · Esc to go back`.

## Persistence

Selecting Dark mode returns to the settings list, which then shows
`Theme  Dark mode ›`. Reopening the selector shows `❯ ✔ Dark mode`. The choice
is therefore remembered by the settings store; Auto was restored afterwards.

## Comparison with fdx

fdx today (`/theme` and `Theme` in `/config`):

- A popup lists the six fdx themes (`dark`, `light`, `dark-daltonized`,
  `light-daltonized`, `dark-ansi`, `light-ansi`) with `active` on the current
  one.
- Up/Down only moves the popup cursor. `ux_theme_set()` is called only when
  Enter accepts a row, so there is no live preview while navigating.
- Enter updates the in-process theme. Before this change the choice was not
  written to the user settings file, so it did not survive a restart.
- There is no Auto (match terminal) row and no code/syntax preview.

## Highest-value gap chosen

**Live preview plus persisted theme choice for the existing navigable picker.**

Why: fdx already has the rows and keyboard navigation, but the two properties
that make Claude's selector useful are missing: seeing the theme before
committing and keeping it across launches. The implementation:

- previews the highlighted row on Up/Down,
- restores the original theme on Esc,
- keeps the chosen theme on Enter,
- writes the choice atomically to `~/.config/fdx/settings.json`,
- applies the stored theme on startup through the existing settings loader.

The same persistence now applies to `/theme <name>` and `/config theme=<name>`.

## Custom theme definitions

Follow-up: user palettes in `settings.json` under `themes`:

```json
{"theme":"ocean","themes":{"ocean":{"accent":"cyan","mention":"blue"}}}
```

- Roles: `text`, `dim`, `accent`, `success`, `error`, `warning`, `permission`,
  `plan`, `mention`.
- Colors: `default`, `gray`, `cyan`, `green`, `red`, `yellow`, `blue`,
  `magenta` (or 0-7).
- Missing roles inherit the dark defaults; an unknown role or color skips that
  theme rather than storing a half-valid palette.
- Custom names join the picker after the built-ins, so they get the same live
  preview, `Esc` restore and persisted selection.
- Registration happens at startup after settings load; built-in name
  collisions and the custom-theme cap are rejected.
- `config_theme_save` still rewrites only the `theme` key atomically, so the
  `themes` block (and any unknown keys) survive.

## Theme editor

The picker now has an editor workflow for user palettes:

- `n` starts a new theme from the active palette; `c` clones any selected
  theme (built-ins can be cloned but not edited).
- `e` edits a custom theme: Up/Down chooses a role, Left/Right or Enter cycles
  its color, `s` saves. Every change previews live through a temporary UX
  palette; Esc cancels without touching the stored theme.
- `r` renames a custom theme inline; `d` asks for confirmation before delete.
- Saves, renames and deletes update `themes` in settings atomically and keep
  unknown keys; the active `theme` name follows a rename/delete.
- Built-ins are read-only and remain first in the picker.

## Theme transfer

- `/theme export` emits `fdx.themes/v1` with every custom theme.
- `/theme export=<name>` emits a shareable `fdx.theme/v1` snippet
  (`name` + `roles`).
- `/theme import=<json>` validates the document and prints a preview without
  writing; `import=rename:`, `import=replace:` or `import=skip:` choose how
  name conflicts are handled. `import_apply` commits and `import_cancel`
  discards.
- Rename imports keep the original theme and add the `-imported` copy; replace
  overwrites it; skip adds only non-conflicting themes.
- The settings JSON is parsed and rewritten atomically, so unrelated and
  unknown keys survive.

## Gallery search, categories and favorites

- `/` searches theme names and the color names used by their roles.
- `f` cycles `all`, `built-in`, `custom`, `recent` and `favorites`.
- `*` toggles a favorite; recent/favorites are stored in `settings.json`
  (`themeFavorites` / `themeRecent`), so they survive restarts.
- Marks are capped at 8, de-duplicated, and pruned of empty or deleted theme
  names. Corrupt entries (non-strings, blanks, duplicates, overflow) are
  dropped when settings load; saves rewrite only those two keys atomically.

## Theme scope

The effective theme follows settings precedence: user, project, project local,
then `FDX_SETTINGS`. The picker shows `scope: user`, `scope: project`,
`scope: project (local)`, `scope: env-managed` or `scope: config file`.

- `l` writes the selected theme to `<project>/.fdx/settings.local.json`.
- `u` (or `/theme reset`) removes the theme key from that file and reloads the
  lower scope.
- `/theme local=<name>` writes the same override from the command line.
- Clearing uses a targeted JSON-key removal with the atomic writer, so sibling
  and unknown keys survive (covered by `test_config`).

## Hot reload over IPC

- `session.set_theme {theme, force}` updates the running session's `Config`
  and publishes `session.theme_changed {theme, override}` through the normal
  event log/broadcast path.
- TUI views store `theme`, `theme_override` and `theme_dirty` per session. On
  the next pump, the visible session applies its theme; background sessions
  keep their state.
- `/theme session=<name>` sets a per-session pin (`force`). Global theme
  changes broadcast only to unpinned sessions, and a pinned view ignores
  non-forced events, so its override survives.
- `theme_event_payload` is covered by `test_ipc`; name application is covered
  by `test_ux`; the scope/precedence paths remain in `test_config`.

## Workspace and board scopes

- `workspaceThemes` / `boardThemes` in settings map ids to theme names, capped
  and validated like the other theme lists.
- Resolution is board → workspace → global/project theme; `/theme scope`
  prints the winner and a compact label (`board <id>`, `workspace <id>`, or the
  global source).
- `FDX_WORKSPACE_ID` / `FDX_BOARD_ID` supply the active ids; commands
  `workspace=`, `board=`, `reset-workspace` and `reset-board` manage them.
- Scoped changes go through the same hot-reload broadcast as global changes,
  so pinned sessions still keep their own palette.
- Rows carry a compact palette preview:
  `a:<accent> s:<success> e:<error> m:<mention>`.
- The filtered row map keeps selection/preview pointed at the real theme index
  rather than the filtered position.
