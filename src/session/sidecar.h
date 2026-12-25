/* fdx - sidecar.h: what is kept in a small file beside a conversation: the
 * title somebody gave it, the UUID it was started under, whether it is
 * archived, and the worktree it is in. Both programs use it. */
#ifndef FDX_SIDECAR_H
#define FDX_SIDECAR_H

#include "../runtime/runtime.h"

#include <limits.h>

typedef struct {
    char title[512];
    char uuid[40];       /* the --session-id it was started under, or empty */
    int archived;
    char tree[PATH_MAX]; /* the worktree the session went into, or empty */
    char branch[128];    /* the git branch of its last prompt, or empty */
} Sidecar;

void sidecar_path(const char *project, const char *id, char *out, size_t n);
/* 0 when a sidecar exists; *sc is always filled */
int sidecar_read(const char *project, const char *id, Sidecar *sc);
int sidecar_write(const char *project, const char *id, const Sidecar *sc);

/* The worktree that a session entered (EnterWorktree), kept beside its
 * conversation. NULL or "": none. smgr_tree() is 1 when there is one. */
int smgr_note_tree(const char *project, const char *id, const char *tree);
int smgr_tree(const char *project, const char *id, char *out, size_t n);
/* Somebody writes to the session: it is on this branch now (that of its
 * worktree, or of its project), and it is not archived any more. */
int smgr_note_prompt(const char *project, const char *id);
/* The branch that is checked out where path is, "" without one. Reads .git/HEAD, runs no git. */
void smgr_branch_of(const char *path, char *out, size_t n);
/* 1 when a session that runs, other than `except`, works in tree */
int smgr_tree_used(const FdxRuntimeDir *rt, const char *tree, const char *except);

#endif
