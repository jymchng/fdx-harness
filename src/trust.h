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

/* 1 when the canonical project directory is trusted, 0 otherwise. */
int trust_is_trusted(const char *project);

/* Canonical absolute path of a directory (0 on success). */
int trust_canonical_path(const char *project, char *out, size_t n);

/* 1 when an ancestor of project is trusted. Fills `ancestor` with the
 * nearest trusted parent. Trust is never inherited implicitly. */
int trust_parent_trusted(const char *project, char *ancestor, size_t n);

/* Add (trusted != 0) or remove one directory. 0 on success, -1 on I/O error.
 * This trust covers the hooks that come with the project. */
int trust_set(const char *project, int trusted);

/* May the hooks of a trusted directory run, and does what its .claude/ allows
 * count? Trust given by an fdx that did not
 * say so does not cover these: the user is asked once, and the answer kept. */
enum { TRUST_HOOKS_NOT_ASKED = 0, TRUST_HOOKS_OFF, TRUST_HOOKS_ON };
int trust_hooks(const char *project);
/* Keep that answer. -1 when the directory is not trusted, or on I/O error. */
int trust_set_hooks(const char *project, int on);

/* The user's answer about one server of the project's .mcp.json ("*": all of
 * them). It is kept here and not in the project, which could answer itself. */
enum { TRUST_MCP_NOT_ASKED = 0, TRUST_MCP_NO, TRUST_MCP_YES };
int trust_mcp(const char *project, const char *server);
/* Keep it; -1 when the directory is not trusted, or on I/O error. */
int trust_set_mcp(const char *project, const char *server, int yes);
/* Forget them all, so that the question comes again. */
int trust_reset_mcp(const char *project);

/* Owned, sorted list of trusted directories. Free each entry and the array.
 * Returns the number of entries, or -1 on I/O error. */
int trust_list(char ***out, size_t *n);

/* Forget every trusted directory. 0 on success, -1 on I/O error. */
int trust_clear(void);

/* Resolve the trust file path (FDX_TRUST_FILE, else ~/.config/fdx/trust.json). */
int trust_file_path(char *buf, size_t n);

/* CLI: fdx trust list | grant [dir] | revoke [dir] | status [dir] | reset */
int trust_cli(int argc, char **argv);

#endif
