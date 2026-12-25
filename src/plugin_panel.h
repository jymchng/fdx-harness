/* fdx - plugin_panel.h: the /plugin panel. */
#ifndef FDX_PLUGIN_PANEL_H
#define FDX_PLUGIN_PANEL_H

#include "term.h"

enum { PANEL_DISCOVER, PANEL_INSTALLED, PANEL_MARKETS, PANEL_ERRORS, PANEL_TABS };

typedef struct PluginPanel PluginPanel;

PluginPanel *plugin_panel_new(const char *project);
/* Waits for a command that still runs. */
void plugin_panel_free(PluginPanel *pp);
/* Go to a tab, and with a name to the details of that plugin or marketplace. */
void plugin_panel_show(PluginPanel *pp, int tab, const char *name);
/* Do at once what was typed as a command: "install", "uninstall", "enable",
 * "disable", "add" (a marketplace), "update", "remove" (one). NULL as name with
 * "add" opens the input. */
void plugin_panel_do(PluginPanel *pp, const char *what, const char *name);
/* 1: the person leaves the panel. */
int  plugin_panel_key(PluginPanel *pp, const Key *k);
/* Take over what a finished command said; 1 when something is new. */
int  plugin_panel_poll(PluginPanel *pp);
/* Something was changed that the running session does not have yet. */
int  plugin_panel_changed(const PluginPanel *pp);
void plugin_panel_draw(const PluginPanel *pp, int y0, int rows);
const char *plugin_panel_hints(const PluginPanel *pp);

#endif
