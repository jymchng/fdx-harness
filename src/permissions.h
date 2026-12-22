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

typedef struct Approval {
    char *title;    /* "Execute command", "Create file", ... */
    char *target;   /* the command line or path */
    char *reason;   /* human explanation */
    int destructive;
    /* resolution (guarded by the owning agent's mutex) */
    int resolved;
    int allow;
    int always;     /* always allow this exact target */
    int published;  /* approval_required event already sent (session IPC) */
} Approval;

Approval *approval_new(const char *title, const char *target, const char *reason, int destructive);
void approval_free(Approval *a);

#endif
