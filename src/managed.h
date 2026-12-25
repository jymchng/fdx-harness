/* fdx - managed.h: what an organization decides for everybody on a machine.
 *
 * Read from one folder that only the system administrator can write to, as
 * Claude Code documents it: managed-settings.json, then every *.json of
 * managed-settings.d in the order of their names, managed-mcp.json and
 * CLAUDE.md. A file that somebody other than root could change is not one of
 * the organization and is left out, with a word about it. A file that is there
 * and cannot be understood ends the start.
 *
 * What the settings mean is in config.c (PERM_SRC_MANAGED), like that of every
 * other settings file. */
#ifndef FDX_MANAGED_H
#define FDX_MANAGED_H

#include "ipc/json.h"

typedef struct ManagedSettings {
    JVal *root;             /* the files together, repaired; NULL: there are none */
    int   file, dropins;    /* how many of each are in it */
    JVal *mcp;              /* managed-mcp.json, or NULL */
    char *memory;           /* CLAUDE.md, or NULL */
    char *memory_path;
    char *notes;            /* what the person has to know, a line each, or NULL */
    char *fatal;            /* why fdx must not start, or NULL */
    char *read;             /* (managed.c) the texts, to see a change */
    struct ManagedSettings *older;
} ManagedSettings;

/* What is in force. Read again when `again` is not 0; when the files have
 * become unreadable since, the last good ones stay in force and `notes` says
 * so. Never NULL, valid until the program ends, safe from every thread. */
const ManagedSettings *managed_settings(int again);

/* The folder they are in, for who watches it. */
const char *managed_dir(void);

/* "Enterprise managed settings (file)", "(drop-ins)", "(file + drop-ins)" or NULL. */
const char *managed_source_name(const ManagedSettings *m);

/* "allowManagedHooksOnly" and its like at the top level */
int managed_flag(const ManagedSettings *m, const char *key);
/* does "strictPluginOnlyCustomization" lock "skills", "agents", "hooks" or "mcp"? */
int managed_locks(const ManagedSettings *m, const char *surface);

/* ---- plugins ----
 *
 * Why no plugin may come from this source of a marketplace (malloc'd), or NULL:
 * "blockedMarketplaces", then "strictKnownMarketplaces". source NULL: nobody
 * knows where the marketplace is from. */
char *managed_market_refused(const ManagedSettings *m, const char *market, const JVal *source);
/* What the managed "enabledPlugins" says about an id: 1, 0 or -1 for nothing. */
int managed_plugin(const ManagedSettings *m, const char *id);
/* Do folders in .claude/skills that have a manifest load as plugins? */
int managed_skills_plugins(const ManagedSettings *m);
/* May the hooks of this plugin run? */
int managed_plugin_hooks(const ManagedSettings *m, const char *id);
/* No plugin whose folder a command makes? */
int managed_no_command_plugins(const ManagedSettings *m);

/* 0, or -1 after a line on stderr that says why fdx does not start. */
int managed_start(void);
/* The same for the options of this start that bring agents (--agents), MCP
 * servers (--mcp-config), only those servers (--strict-mcp-config) or plugins
 * (--plugin-dir). It looks at $CLAUDE_CODE_PLUGIN_DIRS, too. */
int managed_options(int agents, int mcp, int strict_mcp, int plugins);

#endif
