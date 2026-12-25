/* fdx - pluginset.h: the plugins of one project, and which of them load.
 *
 * Where they come from, the first of one name wins, as Claude Code documents:
 *   NAME@inline      --plugin-dir and $CLAUDE_CODE_PLUGIN_DIRS, for one session
 *   NAME@skills-dir  a folder with .claude-plugin/plugin.json in ~/.claude/skills,
 *                    then in the project's .claude/skills
 * "enabledPlugins" in the settings turns one on or off by that id. What a
 * repository brings along loads only when exactly this folder is trusted, also
 * in `fdx -p`. */
#ifndef FDX_PLUGINSET_H
#define FDX_PLUGINSET_H

#include "plugins.h"

typedef enum { PLUGIN_SESSION, PLUGIN_USER, PLUGIN_PROJECT } PluginFrom;

typedef struct {
    Plugin p;
    PluginFrom from;
    char *id;                /* NAME@inline, ... */
    char *data;              /* ${CLAUDE_PLUGIN_DATA}; made when it is first needed */
    int on;                  /* its parts are used */
    char *why;               /* and if not, why */
} PluginEntry;

typedef struct { PluginEntry *v; size_t n; } PluginSet;

/* All that were found, also those that do not load. plugins_free() afterwards. */
void plugins_discover(PluginSet *s, const char *project);
void plugins_free(PluginSet *s);

/* ${CLAUDE_PLUGIN_ROOT} and ${CLAUDE_PLUGIN_DATA} in a text (malloc'd). */
char *plugin_expand(const PluginEntry *e, const char *text);

/* Their hooks, behind those of the settings. */
struct HookSet;
void plugins_hooks(struct HookSet *hs, const char *project);

/* "name" -> configuration of the servers they bring, ready to start, with the
 * documented name plugin:PLUGIN:SERVER. of_project: those that the repository
 * brings, each of which needs a yes; else all others. session_only: only of
 * those named on the command line. */
JVal *plugins_servers(const char *project, int of_project, int session_only);

/* Their bin/ folders, "/a:/b" (malloc'd), or NULL. */
char *plugins_path(const char *project);

/* How many folders with a manifest the project's .claude/skills has: for the
 * question about trust. */
int  plugins_of_project(const char *project);

#endif
