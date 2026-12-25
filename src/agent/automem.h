/* fdx - automem.h: auto memory, the notes the model keeps for itself.
 *
 * One folder for a repository, the same for its worktrees and the folders in
 * it: ~/.local/state/fdx/memory/<name>, or "autoMemoryDirectory" of fdx's own
 * settings. MEMORY.md is the index, every other file one memory. The first
 * 200 lines or 25 KB of the index go into the system prompt, as notes.
 *
 * What Claude Code keeps for the project is read, too, and never written.
 *
 * Only in a trusted folder, and only for the main conversation. The model may
 * write Markdown files there without a question; nothing else follows from it. */
#ifndef FDX_AUTOMEM_H
#define FDX_AUTOMEM_H

#include "../util.h"

struct Config;

#define AUTOMEM_LINES 200
#define AUTOMEM_BYTES 25000

typedef struct {
    char dir[PATH_MAX];         /* fdx's; it may not exist yet */
    char other[PATH_MAX];       /* Claude Code's, "" when there is none */
} AutoMem;

/* Where the notes for `root` are. 0: it is off, and why says for whom. */
int automem_place(const struct Config *cfg, const char *root, AutoMem *m, char *why, size_t n);
/* fdx's own folder for the notes about a repository, by the real path of its
 * main checkout. -1: too long. */
int automem_dir_of(const char *repo, char *out, size_t n);
/* /memory in a running session: 1 on, 0 off, instead of the setting. */
void automem_turn(int on);
/* Changes when the system prompt has to be built again. */
unsigned automem_version(void);

/* What the system prompt says about it; nothing when it is off. */
void automem_prompt(const struct Config *cfg, const char *root, Sb *out);
/* "MEMORY.md is over its limit: ...", malloc'd, or NULL when all of it is loaded. */
char *automem_warning(const AutoMem *m);

/* The real path (malloc'd) of a note at `path`, or NULL when it is none that
 * may be read, or with `write` written: that is a Markdown file in fdx's
 * folder that no program takes for instructions. */
char *automem_file(const AutoMem *m, const char *path, int write);

/* A tool is about to write `text` to the note; whole: instead of all that is
 * in it. Why it must not, malloc'd, or NULL: then the folder is there, and
 * only its owner may look into it. */
char *automem_refuse(const AutoMem *m, const char *file, const char *text, int whole);
/* It was read as a whole. */
void automem_seen(const char *file);
/* It was written: set `modified`, look at the size of the index. What the
 * model has to know, malloc'd, or NULL. */
char *automem_saved(const char *file);

/* The text of a note as the model gets it: nothing invisible, and no tag that
 * looks like one of fdx's own. malloc'd. */
char *automem_clean(const char *text);
/* Does it look like a password or key? What it looks like, or NULL. */
const char *automem_secret(const char *text);

#endif
