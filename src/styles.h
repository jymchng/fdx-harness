/* fdx - styles.h: output styles, instructions for every answer of the main
 * conversation. Built in, or a Markdown file in an output-styles folder of the
 * person or of a trusted project. How the model gets one: agent/sysprompt.h. */
#ifndef FDX_STYLES_H
#define FDX_STYLES_H

#include "config.h"

typedef enum { STYLE_SRC_PROJECT, STYLE_SRC_USER, STYLE_SRC_BUILTIN } StyleSource;

typedef struct {
    char *name, *desc;           /* shown to people: utf8_visible() first */
    char *text;                  /* "" for the default style */
    char *path;                  /* NULL: built in */
    StyleSource source;
    int keep_coding;             /* fdx's own instructions for software work stay */
} Style;

typedef struct {
    Style *v;                    /* names differ; the one that counts of each */
    size_t n;
    Style *held;                 /* of a project nobody has trusted: not used */
    size_t nheld;
} StyleSet;

/* level: PROJECT_* of the project; print: `fdx -p`. problems (or NULL) gets a
 * line for each file that cannot be used. */
void styles_discover(StyleSet *s, const char *project, int level, int print, Sb *problems);
void styles_free(StyleSet *s);
/* "" is the default style. The exact name first, then without regard to case;
 * NULL when there is none. */
const Style *styles_find(const StyleSet *s, const char *name);
const char *styles_source_label(StyleSource src);
/* The style with this name that waits for trust, or NULL. */
const Style *styles_held(const StyleSet *s, const char *name);

/* Style files in the .claude folders of a project, for the trust question. */
int styles_in_claude(const char *project);

/* Make the style `name` the one of this process. When it is not there the
 * default one counts, and *why says so in one line (malloc'd, else NULL). */
void styles_use(const char *name, const char *project, int level, int print, char **why);
/* That line without any other effect. */
char *styles_missing(const StyleSet *s, const char *name);

#endif
