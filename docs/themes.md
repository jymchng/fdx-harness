# Themes

Built in are `auto`, `dark`, `light`, `dark-daltonized`, `light-daltonized`, `dark-ansi` and
`light-ansi`. The very first start asks for one, once; not when a theme is set or a
folder was trusted before, not with `NO_COLOR`, and never in `fdx -p`. `/theme` opens the picker and shows the highlighted one at once:
`Enter` keeps it and writes it to the settings, `Esc` goes back. `/theme <name>`
switches directly. `NO_COLOR` in the environment, or `theme = "mono"` in
`config.toml`, turns colours off.

`auto` ("Auto (match terminal)") is `dark` or `light`, whichever fits: fdx asks the
terminal for its background colour (OSC 11) at the start, when it gets the focus
back and after `fg`, and a terminal that reports a change of its own (mode 2031) is
followed at once. Without an answer `COLORFGBG` decides, and without that it is dark.
Only a terminal that is attached is asked, never `fdx -p`.

Code in answers and diffs has syntax colours for C and its relatives, JavaScript and
TypeScript, Go, Rust, Python, Ruby, shell, SQL, Lua, Haskell, JSON, YAML, TOML and
CSS. `Ctrl+T` in `/theme` turns them off and on (`syntaxHighlightingDisabled` in the
settings); `CLAUDE_CODE_SYNTAX_HIGHLIGHT=false` turns them off in diffs only.

`themes` adds user palettes to the theme picker (live preview, then persisted like
a built-in). In the picker, `n` creates a theme, `c` clones the selected one, `e`
edits a custom theme (↑/↓ role, ←/→ or Enter color, `s` save), `r` renames and `d`
deletes after confirmation; built-ins stay read-only. Roles are `text`, `dim`,
`accent`, `success`, `error`, `warning`, `permission`, `plan` and `mention`;
colors are `default`, `gray`, `cyan`, `green`, `red`, `yellow`, `blue`, `magenta`,
`periwinkle`, `indigo`, `orange`, `pink`, `violet`, `teal`
(or 0-13). Missing roles inherit the dark defaults, and an invalid role/color skips
that theme.

Theme transfer: `/theme export` prints all custom themes, `/theme export=<name>`
prints a shareable single-theme snippet, and `/theme import=<json>` previews an
import without writing (`import=rename:`, `import=replace:` or `import=skip:`
chooses the conflict rule). `/theme import_apply` commits it atomically and
`/theme import_cancel` discards it; the settings file keeps its unknown keys.

The picker is also a gallery: `/` searches theme names and color roles, `f` cycles
all / built-in / custom / recent / favorites, and `*` favorites the selected
theme. Favorites and recents persist in `settings.json` (`themeFavorites`,
`themeRecent`), capped at 8, pruned of empty/duplicate/unknown names, and written
atomically without disturbing other keys. Each row shows a compact palette
(`a:accent s:success e:error m:mention`).

Theme scope follows the normal settings precedence (user → project → project local
→ `$FDX_SETTINGS`). The picker labels the effective scope; `l` writes the selected
theme as a project-local override in `<project>/.fdx/settings.local.json`, and `u`
(or `/theme reset`) removes that override and falls back to the user theme.
`/theme local=<name>` does the same from the command line. Unknown keys in each
settings file are preserved.

Theme changes propagate over IPC to already-running session views
(`session.set_theme` → `session.theme_changed`), so attached TUIs update without a
restart. A session can pin its own palette with `/theme session=<name>`; global
changes skip pinned sessions, and another client's change is ignored by a pinned
view.

A host can set `FDX_WORKSPACE_ID` / `FDX_BOARD_ID` to enable scoped overrides.
`/theme workspace=<name>` and `/theme board=<name>` store them in `settings.json`
(`workspaceThemes` / `boardThemes`), `/theme reset-workspace` and `/theme
reset-board` clear them, and `/theme scope` prints the resolved theme and scope.
Precedence is board → workspace → global/project; scoped changes propagate like
any other theme change.

A theme of your own in a settings file:

```json
{
  "theme": "ocean",
  "themes": {
    "ocean": { "accent": "cyan", "mention": "blue", "success": "green" }
  }
}
```
