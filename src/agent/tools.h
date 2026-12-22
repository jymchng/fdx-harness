/* fdx - tools.h: modular tool registry with path-safety enforcement. */
#ifndef FDX_TOOLS_H
#define FDX_TOOLS_H

#include <stddef.h>

typedef struct {
    int ok;
    char *out;    /* output text (malloc'd, may be NULL) */
    char *err;    /* error text (malloc'd, may be NULL) */
    int code;     /* tool-specific (e.g. command exit status) */
} ToolResult;

ToolResult tr_ok(char *out_owned);          /* takes ownership */
ToolResult tr_err(const char *fmt, ...);
void tr_free(ToolResult *t);

/* validates a project-relative path: no absolute paths, no escapes from root,
   symlink-safe when the target exists. Returns 0 and sets *abs_out (malloc'd)
   on success. */
int tools_validate_path(const char *root, const char *rel, char **abs_out);

ToolResult tool_list_dir(const char *root, const char *rel);
ToolResult tool_read_file(const char *root, const char *rel);
ToolResult tool_write_file(const char *root, const char *rel, const char *data);
ToolResult tool_create_file(const char *root, const char *rel, const char *data);
ToolResult tool_edit_file(const char *root, const char *rel, const char *old, const char *new);
ToolResult tool_delete_file(const char *root, const char *rel);
ToolResult tool_search_content(const char *root, const char *term, int *nmatch);
/* runs a command in cwd via /bin/sh; output = merged stdout+stderr, capped at
 * 256 KB plus a truncation line. Returns once the shell exits: background
 * children that keep stdout open are left running, their later output is
 * discarded. Timeout and cancel kill the whole process group. */
ToolResult tool_run_command(const char *cwd, const char *cmd, int timeout_s,
                            volatile int *cancel, int *exit_code);
ToolResult tool_git(const char *root, const char *sub); /* "status" | "diff" | "log" */

/* ---- Phase 3: extended filesystem tools (PRD 5.2) ---- */
ToolResult tool_move_file(const char *root, const char *from, const char *to);
ToolResult tool_copy_file(const char *root, const char *from, const char *to);
ToolResult tool_stat_file(const char *root, const char *rel);
/* patch-based editing (PRD 5.2 fs.patch): `ops_json` is a JSON array of
 * sequential operations: {"find": "...", "replace": "..."} (replace first
 * occurrence), {"insert_after": "...", "text": "..."}, {"append": "..."}.
 * Every operation must apply cleanly or nothing is written. */
ToolResult tool_patch_file(const char *root, const char *rel, const char *ops_json);
/* unified diff of a file against empty text is avoided; use diff stats */
ToolResult tool_diff_file(const char *root, const char *rel, const char *old_text);

/* ---- Phase 3: extended git tools (PRD 5.5) ----
 * sub: status|diff|log|branch|add|commit|stash|worktree|checkout|reset.
 * checkout/reset may discard work: callers must gate them behind approvals. */
ToolResult tool_git_ext(const char *root, const char *sub, const char *arg);

/* ---- Phase 3: build/test/lint detection + execution (PRD 5.6) ---- */
/* detected build system: fills cmd buffer ("make", "npm run build", ...).
 * Returns 0 when a build system was detected. */
int  tool_detect_build(const char *root, char *cmd, size_t n);
int  tool_detect_test(const char *root, char *cmd, size_t n);
ToolResult tool_build_run(const char *root, volatile int *cancel, int *exit_code);
ToolResult tool_test_run(const char *root, volatile int *cancel, int *exit_code);
/* list discoverable test files (relative paths, one per line) */
ToolResult tool_test_discover(const char *root);
/* collect diagnostics from a build output: counts + first lines */
ToolResult tool_diagnostics_collect(const char *root, char *report, size_t rn);

#endif
