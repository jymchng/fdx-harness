# Plugins

A plugin is a folder that brings skills, commands, agents, hooks, MCP servers and
programs along. fdx reads the format of Claude Code, and its marketplaces.

```
my-plugin/
  .claude-plugin/plugin.json    name, version, description, other places (may be absent)
  skills/deploy/SKILL.md        /my-plugin:deploy
  commands/db/migrate.md        /my-plugin:db:migrate
  agents/reviewer.md            my-plugin:reviewer
  hooks/hooks.json              {"hooks": {...}}, as in settings.json
  .mcp.json                     the server db is plugin:my-plugin:db,
                                its tools are mcp__plugin_my-plugin_db__...
  bin/                          behind the PATH of the Bash tool
```

## Which plugins load

| Where | Id | |
| --- | --- | --- |
| `fdx --plugin-dir <folder>` (can be repeated), `CLAUDE_CODE_PLUGIN_DIRS` (absolute paths, `:` between them) | `NAME@inline` | for this session; a folder of plugins works, too |
| `fdx plugin install` | `NAME@MARKETPLACE` | in every session, or in those of one project |
| installed with Claude Code (`~/.claude/plugins`) | `NAME@MARKETPLACE` | once you said yes to it in fdx, see below |
| `~/.claude/skills/<folder>/` with a `.claude-plugin/plugin.json` | `NAME@skills-dir` | in every session |
| the same in the `.claude/skills/` of the project | `NAME@skills-dir` | when exactly this folder is trusted, `.claude/` included |

- Of two plugins with one name the upper row counts.
- `"enabledPlugins": {"NAME@inline": false}` in a settings file turns one off,
  `true` turns one on whose manifest says `"defaultEnabled": false`. A project that
  is not trusted has no say in it.
- `/reload-plugins` brings a running session up to date. When the MCP servers of
  plugins would change in the middle of a conversation it says so and waits for
  `--force`, because the model then reads the whole conversation again. Hooks,
  servers and `bin/` wait for the reload; skills and agents are read at each message.
- `--bare` loads only what `--plugin-dir` names, and no hooks.
- `fdx plugin list` shows all of them and why one does not load,
  `fdx plugin details <name>` what it brings, `fdx plugin validate <folder>`
  checks one. None of the three starts anything of a plugin.

## Marketplaces and installing

```sh
fdx plugin marketplace add owner/repo          # or a git address, or a folder
fdx plugin install formatter@acme              # --scope user (default), project or local
fdx plugin update formatter
fdx plugin disable formatter                   # enable, uninstall [--keep-data]
fdx plugin marketplace list                    # update [name], remove <name>
```

`/plugin` does the same in a session: Discover, Installed, Marketplaces and Errors,
`Tab` between them, letters filter the list. `Enter` shows what a plugin brings
before it offers to install it; closing the panel runs `/reload-plugins`.

- **The command is the consent.** `fdx plugin install` and `/plugin install
  name@marketplace` install at once and print the hooks, servers and programs that
  came along. To look first, use the panel or `/plugin install name`.
- Adding a marketplace installs nothing and runs nothing.
- A marketplace is a repository or a folder with `.claude-plugin/marketplace.json`.
  fdx fetches repositories with your `git`, so your access to private ones holds;
  `#branch` behind the source picks a branch or tag. A folder is used where it is.
- A plugin comes from a folder of its marketplace, or from a repository (`github`,
  `url`, `git-subdir`, with `ref` and `sha`). `npm`, archives and single web
  addresses are refused with a message.
- The version is that of the manifest, else that of the marketplace, else the
  commit. `update` changes nothing while it stays the same. Nothing is updated by
  itself.
- Scope `project` writes to `.fdx/settings.json`, `local` to
  `.fdx/settings.local.json`; both count when the folder is trusted.
- Names that belong to the marketplaces of Anthropic are kept for its repositories.

Everything is in `~/.config/fdx/plugins`: `known_marketplaces.json`,
`installed_plugins.json`, `marketplaces/`, `cache/`, `data/`.

### Plugins that Claude Code installed

fdx reads `~/.claude/plugins` and never writes there. A plugin that is enabled in
Claude Code is not used silently: at the start fdx asks once, with the names and
what each brings. A yes covers the files as they are then; after an update it asks
again. `fdx -p` uses only what has a yes and names the others on stderr. `/plugin`
or `fdx plugin enable <name>` and `disable <name>` change the answer.

## What a plugin may do

**A plugin runs programs with your rights:** its hooks, its MCP servers, and what
the model starts from `bin/`. Look at `fdx plugin details` before you use one.

- A plugin of a project does not load before you trust the folder, also not with
  `fdx -p`, and trust in the folder above does not count. Each of its MCP servers
  needs your yes, as those of `.mcp.json` do.
- Nothing outside its folder is read, neither through `..` nor through a link.
- `permissionMode`, `mcpServers`, `hooks` and `initialPrompt` of its agents have no
  effect.
- `disableAllHooks`, `deniedMcpServers`, `--strict-mcp-config` and
  `--disable-slash-commands` hold for plugins, too.

`${CLAUDE_PLUGIN_ROOT}` is the folder of the plugin and `${CLAUDE_PLUGIN_DATA}` one
for its own files, `~/.config/fdx/plugins/data/<id>/`. Both work in skills,
commands, agents, hooks and MCP servers. fdx writes nothing to `~/.claude`.

## What fdx leaves out

Mods, LSP servers, monitors, channels, output styles, themes, workflows, MCP
bundles (`.mcpb`), `userConfig` and `dependencies`: the rest of the plugin works,
and `fdx plugin list` names the part. A marketplace that a project declares is not
offered at the start; add it yourself. `--plugin-dir` takes no `.zip`, and
`--plugin-url` is not there.
