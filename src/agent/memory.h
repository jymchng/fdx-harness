/* fdx - memory.h: the instruction files of a user and a project.
 *
 * At the start, broad to specific: ~/.claude/CLAUDE.md, ~/.claude/rules,
 * fdx's own ~/.config/fdx/AGENTS.md (then CLAUDE.md); then for every folder
 * from below the root of the file system down to the project: CLAUDE.md,
 * .claude/CLAUDE.md, .claude/rules/ and CLAUDE.local.md, or AGENTS.md when no
 * folder has one of these. Later, when a file is used: those of the folders
 * between the project and the file, and the rules whose paths: match it.
 *
 * They are untrusted project text: they reach the model as instructions and
 * nothing else. Permission decisions never look at them. */
#ifndef FDX_MEMORY_H
#define FDX_MEMORY_H

#include "../util.h"

struct Config;

#define MEMORY_FILE_MAX (4 * 1024 * 1024)   /* a larger file is left out */
#define MEMORY_LATE_MAX 40000               /* characters of a file that is loaded later */
#define MEMORY_BIG      40000               /* /memory warns from here on */

typedef enum { MEMORY_USER, MEMORY_PROJECT, MEMORY_LOCAL, MEMORY_MANAGED } MemoryType;

typedef struct {
    char *path;                /* as it was found, absolute */
    char *why;                 /* why it is not loaded, NULL when it is */
    char *parent;              /* the file that imports it, or NULL */
    char *trigger;             /* the used file that brought it, or NULL */
    char *globs;               /* paths: of a rule, one a line, or NULL */
    MemoryType type;
    const char *reason;        /* as the InstructionsLoaded hook names it */
    int outside;               /* it waits for a yes to imports from outside */
    int withheld;              /* the user's own settings keep it back: say so */
    size_t chars;
} MemoryFile;

typedef struct {
    char *path, *base;         /* the rule, and the folder its patterns start from */
    char **globs; size_t n;
    MemoryType type;
} MemoryRule;

typedef struct Memory {
    char *root;                /* the project, a real path */
    MemoryFile *v; size_t n;   /* loaded or not, in this order */
    MemoryRule *rules; size_t nrules;     /* wait for a file that matches */
    char **seen; size_t nseen; /* real paths of what is loaded */
    char **leave; size_t nleave;          /* claudeMdExcludes */
    int which;                 /* pluginConfigs: instructionFiles */
    int agents_md;             /* AGENTS.md counts here */
    int outside_ok;            /* the person allowed imports from outside */
    int trusted;
} Memory;

/* Load what counts from the start; its text is appended to `text`. cfg (may be
 * NULL) has the Read deny rules. Never NULL. */
Memory *memory_open(const struct Config *cfg, const char *root, Sb *text);
/* A tool has read or changed `file` (absolute, or relative to the project):
 * append what belongs to it and is not loaded yet. by_read: with Read. New
 * entries are behind the old ones in m->v. */
void memory_used(Memory *m, const struct Config *cfg, const char *file, int by_read, Sb *text);
void memory_free(Memory *m);

/* For /memory: what is loaded, what waits, what is not loaded and why. */
void memory_report(const Memory *m, Sb *out);
/* A path for the person: from the project on, or with ~. malloc'd. */
char *memory_shown(const Memory *m, const char *path);
/* What the project's files import from outside of it while nobody has said yes
 * or no to that, one path a line. malloc'd, NULL for nothing. */
char *memory_outside(const struct Config *cfg, const char *root);

/* The file that this shell command shows, when it is one of cat, nl, bat, head,
 * tail, sed -n 'X,Yp', grep and rg on one file, without pipes or redirections:
 * that counts as reading it. malloc'd or NULL. */
char *memory_viewed(const char *command);

/* Does a pattern of paths: match this path below its folder? */
int memory_glob(const char *pattern, const char *path);

#endif
