/* fdx - cmdtext.h: commands that end in a text and need no screen: what they
 * do and say, for the window (app.c) and for `fdx -p` (headless_cmd.c). */
#ifndef FDX_CMDTEXT_H
#define FDX_CMDTEXT_H

#include "config.h"
#include "styles.h"
#include "tui_client.h"

/* What /model and --model take ("sonnet", "provider/model", a model id): the
 * provider goes to prov, *model points into spec or a constant. */
void cmdtext_model_split(const Config *c, const char *spec, char *prov, size_t pn, const char **model);
/* Point c at it, with the address and the key of its provider. */
void cmdtext_model_config(Config *c, const char *prov, const char *model);

/* All of these return malloc'd text; *bad (0 before) says that it is an error. */
char *cmdtext_usage(TuiSession *t);     /* of the session, then by day */
char *cmdtext_context(TuiSession *t, const char *arg, int width, int *bad);
char *cmdtext_mcp(TuiSession *t, int *bad);
/* level 0 = auto. path: the settings file that keeps it, NULL = this session only. */
char *cmdtext_effort(TuiSession *t, int level, const char *path, int *bad);
char *cmdtext_effort_status(TuiSession *t, int *bad);
char *cmdtext_effort_usage(const char *arg);
char *cmdtext_style_about(const Style *s);
char *cmdtext_styles(const StyleSet *s, const char *now);
/* Switches, and keeps it for the project; used gets the name that counts now. */
char *cmdtext_style(TuiSession *t, const char *project, const StyleSet *s, const char *name,
                    char *used, size_t n, int *bad);

/* A session name as a person may give it: one line, no control or invisible
 * characters, at most 200. NULL when nothing is left of it. */
char *cmdtext_name(const char *arg);
#define CMDTEXT_NAME_USAGE "Usage: /rename <name>"
#define CMDTEXT_NAME_EMPTY "That name is empty once invisible characters are removed. " CMDTEXT_NAME_USAGE

#endif
