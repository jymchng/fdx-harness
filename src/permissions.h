/* fdx - permissions.h: approval requests + destructive command detection. */
#ifndef FDX_PERMISSIONS_H
#define FDX_PERMISSIONS_H

#include "config.h"

typedef enum { PC_READ, PC_WRITE, PC_EXEC } PermClass;

/* 1 = this class of operation may run without prompting (per config) */
int perm_allows(const Config *cfg, PermClass cls);

/* destructive-command detection */
int perm_is_destructive(const char *command);
const char *perm_destructive_reason(const char *command);

typedef struct Approval {
    char *tool;     /* fdx tool name that triggered it ("run", "create", ...) */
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

Approval *approval_new(const char *tool, const char *title, const char *target,
                       const char *reason, int destructive);
void approval_free(Approval *a);

#endif
