/* fdx - permissions.h: approval requests + destructive command detection. */
#ifndef FDX_PERMISSIONS_H
#define FDX_PERMISSIONS_H

#include "config.h"

typedef enum { PC_READ, PC_WRITE, PC_EXEC } PermClass;

/* Result of evaluating the allow/deny/ask rule lists for one tool call. */
typedef enum { PERM_NONE = 0, PERM_ALLOW, PERM_ASK, PERM_DENY } PermDecision;

/* 1 = this class of operation may run without prompting (per config) */
int perm_allows(const Config *cfg, PermClass cls);

/* Does `pattern` (a rule's tool part, e.g. "Bash", "mcp__*") match this fdx
 * tool name? Both the fdx name and its Claude Code alias are considered. */
int perm_tool_matches(const char *pattern, const char *tool);
/* Does one rule ("Tool" or "Tool(spec)") match a concrete invocation? */
int perm_rule_matches(const char *rule, const char *tool, const char *arg);
/* Evaluate deny -> ask -> allow, first match wins. PERM_NONE = no rule.
 * A command line is split first: deny and ask apply when any command in it
 * matches, allow only when every one is covered and its output stays inside
 * `root` (NULL: only relative paths can be checked). */
PermDecision perm_evaluate_in(const Config *cfg, const char *root, const char *tool,
                              const char *arg);
PermDecision perm_evaluate(const Config *cfg, const char *tool, const char *arg);
/* The two halves of it, for a caller with rule lists of its own. */
int perm_rules_hit(const char *const *rules, size_t n, const char *root,
                   const char *tool, const char *arg);
int perm_rules_allow(const char *const *rules, size_t n, const char *root,
                     const char *tool, const char *arg);
/* Does `path`, as the shell or a tool would open it from `root`, stay inside
 * root once links are followed? */
int perm_path_inside(const char *root, const char *path);
/* Files that make other programs run something or hold fdx's own settings
 * (.git, .fdx, shell start files, ...), looked at from `root`. */
int perm_path_protected(const char *root, const char *path);
/* 1 when a file tool would write to such a path. Only the user (or bypass
 * mode) can agree to that: no allow rule and no other mode does. */
int perm_writes_protected(const char *tool, const char *target, const char *root);
/* 1 when a deny rule keeps this file from being read. */
int perm_read_denied(const Config *cfg, const char *root, const char *path);
const char *perm_decision_name(PermDecision d);

/* destructive-command detection */
int perm_is_destructive(const char *command);
const char *perm_destructive_reason(const char *command);

/* 1 when the command reaches the network (curl, wget, ssh, ...). */
int perm_is_network(const char *command);
/* 1 when accept-edits mode may auto-approve the line: every command in it is
 * mkdir, touch, mv or cp (or only inspects), on unprotected paths in root. */
int perm_is_fs_edit_command(const char *command, const char *root);
/* 1 when accept-edits mode covers this call: a file tool, or such a line.
 * Decided by the tool's name, never by a title an MCP server can choose. */
int perm_accept_edits(const char *tool, const char *target, const char *root);
/* True for a single simple command that only inspects (no chaining,
 * redirects, substitutions or write flags). Plan mode uses it to stay
 * read-only without blocking `ls`, `git status`, `grep`, ... */
int perm_command_read_only(const char *command);
/* 1 when every path the command names is inside root. */
int perm_command_inside(const char *command, const char *root);
/* 1 when the line runs without a question in every mode, as nobody would learn
 * anything from it: a trusted project, every command in it only looks, at
 * files of the project that are not protected, with options that are known.
 * Rules come first: ask for this only after perm_evaluate_in() found none. */
int perm_reads_unasked(const Config *cfg, const char *root, const char *command);
/* Risk level recorded with an approval: 0 read-only, 1 write,
 * 2 command/network, 3 destructive. */
int perm_risk_level(const char *tool, const char *arg, int destructive);
/* Session "don't ask again" key for one invocation ("tool:argument"),
 * shared by the permission gate and the approval that remembers it.
 * Returns an owned string: a cut key would also allow every other command
 * that starts the same way. */
char *perm_remember_key(const char *tool, const char *arg);

typedef struct Approval {
    char *tool;     /* fdx tool name that triggered it ("run", "create", ...) */
    char *title;    /* "Execute command", "Create file", ... */
    char *target;   /* the command line or path */
    char *reason;   /* human explanation */
    char *preview;  /* optional content/diff of the pending write */
    int destructive;
    int must_ask;   /* a hook wants a person to look: no mode or rule answers */
    /* resolution (guarded by the owning agent's mutex) */
    int resolved;
    int allow;
    int always;     /* always allow this exact target */
    int published;  /* approval_required event already sent (session IPC) */
    /* plan approval (ExitPlanMode): kind "plan" carries the plan text; the
     * response may pick a follow-up mode and return a comment to the model. */
    char kind[16];  /* "tool" (default) or "plan" */
    char *plan;
    char *comment;
    int choice;     /* plan: 1 = accept edits, 2 = manual, 0 = keep planning */
} Approval;

Approval *approval_new(const char *tool, const char *title, const char *target,
                       const char *reason, const char *preview, int destructive);
Approval *approval_new_plan(const char *plan);
/* Bounded, line-oriented preview of a pending write (old_text NULL) or edit. */
char *perm_approval_preview(const char *old_text, const char *new_text);
void approval_free(Approval *a);

#endif
