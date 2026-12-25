/* fdx - trust.h: per-directory workspace trust.
 *
 * fdx may read, edit and execute files in the project directory, so a
 * directory is only used interactively after the user trusted it once. Trust
 * is remembered per canonical directory in a small JSON file (override with
 * FDX_TRUST_FILE for tests).
 */
#ifndef FDX_TRUST_H
#define FDX_TRUST_H

#include <stddef.h>

/* 1 when the canonical project directory is trusted, 0 otherwise. A git
 * worktree goes by its main checkout, here and below, see wt_main_of(). */
int trust_is_trusted(const char *project);

/* Canonical absolute path of a directory (0 on success). */
int trust_canonical_path(const char *project, char *out, size_t n);

/* 1 when an ancestor of project is trusted. Fills `ancestor` with the
 * nearest trusted parent. Trust is never inherited implicitly. */
int trust_parent_trusted(const char *project, char *ancestor, size_t n);

/* Add (trusted != 0) or remove one directory. 0 on success, -1 on I/O error.
 * This trust covers the hooks that come with the project. */
int trust_set(const char *project, int trusted);

/* Did the user say no to this folder ("No, exit", `fdx trust revoke`)? Then
 * `fdx -p` uses nothing of it either. The next grant ends it. */
int trust_refused(const char *project);

/* May the hooks of a trusted directory run, and does what its .claude/ allows
 * count? Trust given by an fdx that did not say so covers neither, and an
 * answer covers what its question named: the user is asked once about each. */
enum { TRUST_HOOKS_NOT_ASKED = 0, TRUST_HOOKS_OFF, TRUST_HOOKS_ON };
int trust_hooks(const char *project);
int trust_claude(const char *project);
/* Keep the answer to a question about `what`. -1 when the directory is not
 * trusted, or on I/O error. */
enum { TRUST_HOOKS = 1, TRUST_CLAUDE = 2 };
int trust_answer(const char *project, int what, int on);
/* What the user said no to in a trusted directory, for a sentence, or NULL. */
const char *trust_kept_off(const char *project);

/* The person's answer to imports from outside of a trusted directory in its
 * instruction files, with the same values. Taking the trust back forgets it. */
int trust_imports(const char *project);
int trust_set_imports(const char *project, int on);

/* Owned, sorted list of trusted directories. Free each entry and the array.
 * Returns the number of entries, or -1 on I/O error. */
int trust_list(char ***out, size_t *n);

/* Forget every trusted directory. 0 on success, -1 on I/O error. */
int trust_clear(void);
/* Forget that this very folder is trusted (fdx purge); it may be gone. A no,
 * also one to a part of it, stays: 0. 1: it was, or with do_it 0 would be,
 * forgotten. -1: the file cannot be written. */
int trust_forget(const char *dir, int do_it);

/* Resolve the trust file path (FDX_TRUST_FILE, else ~/.config/fdx/trust.json). */
int trust_file_path(char *buf, size_t n);

/* CLI: fdx trust list | grant [dir] | revoke [dir] | status [dir] | reset */
int trust_cli(int argc, char **argv);

#endif
