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

/* A path of the project, relative to root, or one of a folder that was added to
   it (workdirs_add), absolute or with ../. A link may not lead out of them.
   Returns 0 and sets *abs_out (malloc'd) on success. */
int tools_validate_path(const char *root, const char *rel, char **abs_out);
/* 1 when the path is below root itself, not in an added folder */
int tools_path_own(const char *root, const char *path);
/* Files the search tools must pass over on this thread (paths below the root,
 * NULL: none): what a rule denies to read must not show up in a search. */
void tools_set_hidden(int (*hidden)(void *ud, const char *rel), void *ud);

ToolResult tool_list_dir(const char *root, const char *rel);
ToolResult tool_read_file(const char *root, const char *rel);
ToolResult tool_write_file(const char *root, const char *rel, const char *data);
ToolResult tool_create_file(const char *root, const char *rel, const char *data);
ToolResult tool_edit_file(const char *root, const char *rel, const char *old, const char *new);
ToolResult tool_delete_file(const char *root, const char *rel);
ToolResult tool_search_content(const char *root, const char *term, int *nmatch);

/* ---- Claude Code parity tools ---- */
/* Find files under `base` (project-relative, NULL = root) whose relative path
 * matches `pattern`. Supports *, ?, [...] and ** (crossing directories); a
 * pattern without '/' is matched against the file name at any depth. Results
 * are sorted by modification time (newest first) and capped. */
ToolResult tool_glob(const char *root, const char *pattern, const char *base);

typedef struct {
    const char *path;        /* directory to search (NULL = project root) */
    const char *glob;        /* optional file-name/path filter */
    int case_insensitive;    /* -i */
    int mode;                /* 0 content, 1 files_with_matches, 2 count */
    int line_numbers;        /* -1 = default (on for content mode) */
    int head_limit;          /* <=0 = default cap */
} GrepOpts;
/* Regex content search (POSIX extended regular expressions) with the option
 * set Claude Code's Grep exposes that fdx implements. */
ToolResult tool_grep(const char *root, const char *pattern, const GrepOpts *opts,
                     int *nmatch);

/* Edit variants with Claude Code's match semantics: `once` refuses an
 * ambiguous old_string (more than one match), `all` replaces every match. */
ToolResult tool_edit_file_once(const char *root, const char *rel,
                               const char *old, const char *new);
ToolResult tool_edit_file_all(const char *root, const char *rel,
                              const char *old, const char *new);
/* runs a command in cwd via /bin/sh; output = merged stdout+stderr, capped at
 * 256 KB plus a truncation line. Returns once the shell exits: background
 * children that keep stdout open are left running, their later output is
 * discarded. Timeout and cancel kill the whole process group. */
ToolResult tool_run_command(const char *cwd, const char *cmd, int timeout_s,
                            volatile int *cancel, int *exit_code);
ToolResult tool_git(const char *root, const char *sub); /* "status" | "diff" | "log" */
/* WebFetch: http(s) GET, read-only, public hosts only: the addresses of a name
 * are checked and are the ones used, for each redirect again. A redirect to
 * another site is reported, not followed. HTML is reduced to text and the
 * result is cached per process. web_fetch_url_allowed() is the part of the
 * check that needs no network. */
int web_fetch_url_allowed(const char *url);
char *web_html_to_text(const char *html);   /* owned */
void web_fetch_cache_clear(void);
size_t web_fetch_cache_count(void);
ToolResult tool_web_fetch(const char *url);
/* WebSearch: read-only query against a configured endpoint ("" = not
 * configured -> an actionable error). Results are parsed, deduped and capped;
 * allow/deny are comma-separated domain lists (deny wins, empty allow = all).
 * Successful searches cache for WEB_SEARCH_CACHE_TTL_S, unlike WebFetch. */
#define WEB_SEARCH_CACHE_TTL_S 300
#define WEB_SEARCH_MAX_RESULTS 10
char *web_search_format(const char *raw, const char *allow, const char *deny,
                        int *count);   /* owned; count -1 = unstructured text */
int web_search_domain_allowed(const char *url, const char *allow, const char *deny);
ToolResult tool_web_search(const char *endpoint, const char *query,
                           const char *allow_domains, const char *deny_domains);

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
