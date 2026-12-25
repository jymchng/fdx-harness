/* fdx - worktree.h: git worktrees for sessions and subagents.
 *
 * --worktree, EnterWorktree and `isolation: worktree` make them under
 * <main checkout>/.claude/worktrees/NAME on the branch worktree-NAME. git runs
 * without a shell, without a terminal, and without the filter programs that
 * the repository's own config names. */
#ifndef FDX_WORKTREE_H
#define FDX_WORKTREE_H

#include "util.h"

#include <limits.h>
#include <stddef.h>

/* What the settings say (config.h): worktree.baseRef is "head", and the names
 * of worktree.symlinkDirectories, one on each line. change: a pull or merge
 * request to begin at (wt_change), or NULL. lock: hold it with a git lock while
 * this process lives. */
typedef struct WtChange { long number; enum { WT_ANY, WT_PULL, WT_MERGE } kind; } WtChange;
typedef struct {
    int from_head;
    const char *links;
    const WtChange *change;
    int lock;
} WtOptions;

typedef struct {
    char name[80];              /* the folder's name: a '/' of the given one is a '+' */
    char path[PATH_MAX];
    char main[PATH_MAX];
    char branch[96];            /* the branch made with it */
    char base[72];              /* the commit it began at */
    int created;                /* 0: it was there already */
    int hooked;                 /* a WorktreeCreate hook made it: git may not know it, and it has no name and branch here */
} Worktree;

/* For a folder that nobody trusts (config.h: PROJECT_UNTRUSTED), for the whole
 * process: git runs no hook, filter or other program that the repository names,
 * and nothing goes over the network. A new worktree then begins at the
 * origin/HEAD that is there already, or at HEAD. */
void wt_careful(int on);

/* 1 when name may name a worktree: letters, digits, '.', '_', '-' and '/'
 * between parts, 64 characters, no part that leads elsewhere. */
int wt_name_ok(const char *name);
/* "#12", or the address of a pull request of GitHub or a merge request of GitLab:
 * 1 and *c. The name of its worktree is "pr-12". */
int wt_change(const char *text, WtChange *c);
/* "bright-running-fox"; at least 40 bytes */
void wt_random_name(char *out, size_t n);

/* Make the worktree, or open the one of that name. `from` is the folder that
 * the session is in. -1: nothing was made, err says why. */
int wt_open(Worktree *w, const char *from, const char *name, const WtOptions *o,
            char *err, size_t errn);

/* The worktree at path, made by fdx. -1 when it is not one. */
int wt_load(Worktree *w, const char *path);

/* The same for one that a WorktreeCreate hook made (util.h: wt_hook_note). */
int wt_load_hooked(Worktree *w, const char *path);
/* Take what a WorktreeCreate hook printed for the worktree of a session in
 * `from`. `cwd` is where the hook ran. -1: it is refused, err says why. */
int wt_adopt(Worktree *w, const char *said, const char *cwd, const char *from, char *err, size_t errn);

/* 1 when path is <main>/.claude/worktrees/NAME itself */
int wt_ours(const char *main, const char *path);

typedef struct {
    int files;                  /* changed and untracked ones, those of submodules included */
    int commits;                /* since the base, on what is checked out */
    int unknown;                /* git could not tell */
    char branch[256];           /* what is checked out; "" = a detached HEAD */
} WtWork;

/* 1 when there is work in it, or when that cannot be told */
int wt_work(const Worktree *w, WtWork *k);
/* "2 changed files and 1 commit" */
void wt_work_text(const WtWork *k, char *out, size_t n);

/* Remove the folder and its own branch, with all the work in them. Of a worktree
 * that a hook made only the folder, and only when git knows it. */
int wt_remove(const Worktree *w, char *err, size_t errn);

/* Hold it with a git lock in the name of this process, unless somebody holds it
 * already; let go of what this process holds. */
void wt_lock(const Worktree *w);
void wt_unlock(const Worktree *w);
/* A session goes on in it with nobody attached: one day it may be swept. */
void wt_background(const Worktree *w);
/* Remove the old worktrees of subagents and of background sessions of the
 * repository that `from` is in: untouched for so many days, without changed
 * files, without commits that are only here or not pushed, locked by nobody and
 * in use by no session (`used`). A lock of fdx whose process is gone goes, too.
 * The number removed. */
int wt_sweep(const char *from, int days, int (*used)(void *ud, const char *path), void *ud);

/* 1 when a file at path, taken from cwd, is in the main checkout and not in
 * the worktree `tree` or another one */
int wt_path_leaves(const char *path, const char *cwd, const char *tree, const char *main);

/* 1 when the line would run git in the main checkout, or runs in it, as far
 * as its text says. `cwd` is where it starts. */
int wt_line_leaves(const char *line, const char *cwd, const char *tree, const char *main);

#endif
