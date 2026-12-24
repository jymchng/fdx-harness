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
/* Evaluate deny -> ask -> allow, first match wins. PERM_NONE = no rule. */
PermDecision perm_evaluate(const Config *cfg, const char *tool, const char *arg);
const char *perm_decision_name(PermDecision d);

/* destructive-command detection */
int perm_is_destructive(const char *command);
const char *perm_destructive_reason(const char *command);

/* 1 when the command reaches the network (curl, wget, ssh, ...). */
int perm_is_network(const char *command);
/* 1 for filesystem commands that accept-edits mode may auto-approve
 * (mkdir, touch, mv, cp, ln); never true for destructive rm. */
int perm_is_fs_edit_command(const char *command);
/* True for a single simple command that only inspects (no chaining,
 * redirects, substitutions or write flags). Plan mode uses it to stay
 * read-only without blocking `ls`, `git status`, `grep`, ... */
int perm_command_read_only(const char *command);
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
