/* fdx - plugin_store.h: marketplaces, and the plugins installed from them.
 *
 * Everything is below ~/.config/fdx/plugins, laid out as Claude Code's own
 * folder, which fdx never writes to:
 *   known_marketplaces.json   name -> {source, installLocation, lastUpdated}
 *   installed_plugins.json    {"version": 2, "plugins": {ID: [{scope, ...}]}}
 *   marketplaces/NAME         the clone of one
 *   cache/MARKETPLACE/PLUGIN/VERSION
 * What is declared and enabled is in the settings files of fdx:
 * "extraKnownMarketplaces" and "enabledPlugins".
 * Repositories are fetched with the git of the person. */
#ifndef FDX_PLUGIN_STORE_H
#define FDX_PLUGIN_STORE_H

#include "ipc/json.h"

/* All return the exit code and write what happened to `out`, for a person.
 * scope: "user", "project" or "local"; NULL: as documented for the command. */
int store_market_add(const char *source, const char *scope, const char *project, Sb *out);
int store_market_remove(const char *name, const char *scope, const char *project, Sb *out);
int store_market_update(const char *name, Sb *out);          /* NULL: all */
int store_install(const char *spec, const char *scope, const char *project, Sb *out);
int store_uninstall(const char *spec, const char *scope, const char *project, int keep_data, Sb *out);
int store_update(const char *spec, const char *scope, const char *project, Sb *out);
int store_enable(const char *spec, const char *scope, const char *project, int on, Sb *out);

/* The known marketplaces, name -> record. j_free() it. */
JVal *store_markets(void);
/* The catalog of one, or NULL with a reason. */
JVal *store_catalog(const char *name, Sb *why);
/* What an entry of a catalog would install, for a person (malloc'd). Nothing is
 * downloaded for it. */
char *store_describe(const char *market, const JVal *entry);

#endif
