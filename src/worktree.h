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
 * of worktree.symlinkDirectories, one on each line. */
typedef struct {
    int from_head;
    const char *links;
} WtOptions;

typedef struct {
    char name[80];              /* the folder's name: a '/' of the given one is a '+' */
    char path[PATH_MAX];
    char main[PATH_MAX];
    char branch[96];            /* the branch made with it */
    char base[72];              /* the commit it began at */
    int created;                /* 0: it was there already */
} Worktree;

/* For a folder that nobody trusts (config.h: PROJECT_UNTRUSTED), for the whole
 * process: git runs no hook, filter or other program that the repository names,
 * and nothing goes over the network. A new worktree then begins at the
 * origin/HEAD that is there already, or at HEAD. */
void wt_careful(int on);

/* 1 when name may name a worktree: letters, digits, '.', '_', '-' and '/'
 * between parts, 64 characters, no part that leads elsewhere. */
int wt_name_ok(const char *name);
/* "bright-running-fox"; at least 40 bytes */
void wt_random_name(char *out, size_t n);

/* Make the worktree, or open the one of that name. `from` is the folder that
 * the session is in. -1: nothing was made, err says why. */
int wt_open(Worktree *w, const char *from, const char *name, const WtOptions *o,
            char *err, size_t errn);

/* The worktree at path, made by fdx. -1 when it is not one. */
int wt_load(Worktree *w, const char *path);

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

/* Remove the folder and its own branch, with all the work in them. */
int wt_remove(const Worktree *w, char *err, size_t errn);

/* 1 when a file at path, taken from cwd, is in the main checkout and not in
 * the worktree `tree` or another one */
int wt_path_leaves(const char *path, const char *cwd, const char *tree, const char *main);

/* 1 when the line would run git in the main checkout, or runs in it, as far
 * as its text says. `cwd` is where it starts. */
int wt_line_leaves(const char *line, const char *cwd, const char *tree, const char *main);

#endif
