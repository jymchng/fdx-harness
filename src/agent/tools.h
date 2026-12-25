/* fdx - tools.h: modular tool registry with path-safety enforcement. */
#ifndef FDX_TOOLS_H
#define FDX_TOOLS_H

#include <stddef.h>
#include <sys/types.h>
#include <stdint.h>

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

/* for grep.c */
#define TOOL_PATTERN_MAX 4096                       /* bytes of a glob or regular expression */
int tools_hidden(const char *base, const char *rel);    /* base: the searched folder, or NULL */
int tools_glob_path(const char *pat, const char *s);    /* the whole path, no {a,b} */
int tools_glob_match(const char *pattern, const char *rel);
int tools_glob_ok(const char *pattern);
int tools_regex_too_heavy(const char *p);
/* grep.c: where PATH has this program, outside root and the added folders */
char *tools_find_program(const char *root, const char *name);

/* The folder of this session's long results (NULL: none), which Read and Grep
 * may look at although it is outside the project; for this thread. */
void tools_set_results(const char *dir);
/* From now on this log of the session can be read as well: /debug asks for it. */
void tools_open_log(const char *path);
/* The call that runs is about this note of the auto memory (a real path that
 * automem_file() gave) and nothing else; NULL: it is an ordinary one. */
void tools_set_note(const char *file);
int tools_validate_read(const char *root, const char *rel, char **abs_out);
/* Where a path of a call leads. TOOLS_INSIDE: into the project, an added folder
 * or the long results, or it is no path. TOOLS_SPELLED: there as well, by a name
 * that needs tools_permit(). TOOLS_OUTSIDE: elsewhere; TOOLS_LOST: elsewhere,
 * and it cannot be followed (a link in a circle or to nothing).
 * full: the path as it was asked for, absolute; real: with every link followed.
 * Both malloc'd or NULL. */
typedef enum { TOOLS_INSIDE, TOOLS_SPELLED, TOOLS_OUTSIDE, TOOLS_LOST } ToolsPlace;
ToolsPlace tools_place(const char *root, const char *rel, char **full, char **real);
/* The rules or a person have agreed to this real path: until NULL the file
 * tools of this thread take it, and nothing else. */
void tools_permit(const char *real);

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

enum { GREP_CONTENT, GREP_FILES, GREP_COUNT };
typedef struct {
    const char *path;        /* file or directory to search (NULL = project root) */
    const char *glob;        /* optional file-name/path filter */
    const char *type;        /* a language of ripgrep: "py", "rust" */
    int case_insensitive;    /* -i */
    int mode;                /* GREP_CONTENT, ... */
    int line_numbers;        /* 0 = none, else in content mode */
    int only_matching;       /* -o */
    int before, after, context;     /* lines around a match */
    int multiline;           /* a match may go over lines, and . takes a line break */
    int head_limit;          /* <=0 = default cap */
    int offset;              /* entries to pass over */
    volatile int *cancel;
} GrepOpts;
/* Regex content search (grep.c), with ripgrep when it is installed. Files
 * that a .gitignore names are passed over unless `path` is the file. */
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
typedef struct {
    const char *const *argv;    /* the first is a path */
    const char *cwd;
    int64_t timeout_ms;
    volatile int *cancel;
    int close_fds;              /* nothing that fdx has open goes along */
    int pass_fd;                /* with close_fds: but this, as number 3; 0 or -1 = none */
    const int *hold;            /* while it is not 0 (atomic) the time does not run, or NULL */
    size_t keep;                /* bytes of its output that come back */
    const char *spill;          /* a file to make for the whole output when it is longer, or NULL */
    size_t total;               /* out: bytes it wrote */
    int spilled;                /* out: the file is there */
    /* It can go on without the caller: when *move is not 0 (move may be NULL),
     * after move_after_ms (0: never), and at its time limit. adopt takes it over. */
    volatile int *move;
    int64_t move_after_ms;
    int move_at_limit;
    /* pid leads its process group, fd is the pipe with its output, out what it
     * wrote so far, file (or NULL) has all of that. Returns its number, or -1
     * when it has no room: it goes on here. */
    int (*adopt)(void *ud, pid_t pid, int fd, const char *out, size_t n, const char *file);
    void *adopt_ud;
    int moved;                  /* out: that number + 1, 0: it ended here */
    enum { MOVED_BY_USER, MOVED_AFTER, MOVED_AT_LIMIT } moved_why;
} ExecSpec;
ToolResult tool_exec(ExecSpec *x);
/* In a child before exec: close everything above stderr. */
void tools_close_fds(int pass_fd);
/* Another way to run a command; file: one it writes to for fdx, or NULL. While
 * one is set, tool_run_command() of this thread goes through it. */
typedef ToolResult (*ToolRunner)(void *ud, ExecSpec *x, const char *file);
void tools_set_runner(ToolRunner run, void *ud);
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
ToolResult tool_web_fetch(const char *url, volatile int *cancel);     /* code 1: not the page, but where it is now */
/* Characters from..from + max of a page (malloc'd), NULL when it is shorter;
 * *end is where the part ends, *all how long the page is. */
char *web_page_part(const char *page, size_t from, size_t max, size_t *end, size_t *all);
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
