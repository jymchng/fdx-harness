/* fdx - plugins.h: what a plugin folder contains.
 *
 * A plugin is a folder with skills, commands, agents, hooks and MCP servers;
 * .claude-plugin/plugin.json is optional and can name other places for them.
 * Reading one starts nothing and changes nothing. Nothing outside the folder
 * counts, neither through ".." nor through a link.
 * See https://code.claude.com/docs/en/plugins/manifest-reference */
#ifndef FDX_PLUGINS_H
#define FDX_PLUGINS_H

#include "ipc/json.h"

typedef struct { char **v; size_t n; } PluginPaths;   /* absolute */

typedef struct {
    char *root;              /* the folder, links resolved */
    char *name;              /* its components are called <name>:... */
    char *display, *version, *desc;   /* or NULL */
    int default_enabled;
    PluginPaths skills;      /* folders of skills, or a folder with one SKILL.md */
    PluginPaths commands;    /* .md files, or folders of them */
    PluginPaths agents;      /* .md files, or the folder agents/ */
    JVal *inline_commands;   /* name -> {source (absolute) or content, description, ...} */
    JVal *hooks;             /* array of event maps, as "hooks" in settings.json */
    JVal *servers;           /* name -> configuration, as "mcpServers" */
    char *bin;               /* its folder of programs, or NULL */
    Sb errors, warnings;     /* one a line: what is wrong and is left out */
    Sb unsupported;          /* "monitors, lspServers": there, but fdx has no use for it */
} Plugin;

/* `entry`: what a marketplace says about it, or NULL. Without a manifest it is
 * the manifest, else its parts are added, unless it says "strict": false.
 * Read the plugin in `dir`. `name`: its name when no manifest gives one, NULL:
 * the name of the folder. 0: it can be loaded, perhaps without the parts that
 * `errors` names. -1: it cannot, and `errors` says why. plugin_free() in both
 * cases. */
int  plugin_read(Plugin *p, const char *dir, const char *name, const JVal *entry);
void plugin_free(Plugin *p);

/* A name without blanks, '@', ':', separators and invisible characters. */
int  plugin_name_ok(const char *name);
/* Does this file belong to the plugin once its links are followed? */
int  plugin_has(const Plugin *p, const char *path);

#endif
