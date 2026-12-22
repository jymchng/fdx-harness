/* fdx - permissions.c */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "permissions.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

typedef struct { const char *pat; const char *why; } DangerRule;
static const DangerRule RULES[] = {
    { "rm -rf",        "This operation recursively deletes files and directories." },
    { "rm -r ",        "This operation recursively deletes files and directories." },
    { "rm -fr",        "This operation recursively deletes files and directories." },
    { "sudo ",         "This operation runs a command with elevated privileges." },
    { "mkfs",          "This operation formats a filesystem." },
    { "dd ",           "This operation writes raw data to a device or file." },
    { "shutdown",      "This operation shuts the system down." },
    { "reboot",        "This operation reboots the system." },
    { "kill -9 1",     "This operation kills a system process." },
    { ":(){",          "This operation is a fork bomb." },
    { "chmod -R 777",  "This operation grants unrestricted permissions recursively." },
    { "git push --force", "This operation force-overwrites remote history." },
    { "git reset --hard", "This operation discards uncommitted changes." },
    { "find",          "This command may delete files (check its arguments)." },
    { "> /dev/",       "This operation writes directly to a device." },
    { "curl | sh",     "This pipes remote content straight into a shell." },
    { "wget | sh",     "This pipes remote content straight into a shell." },
    { NULL, NULL }
};

int perm_is_destructive(const char *command) {
    if (!command) return 0;
    char *low = str_lower(command);
    int hit = 0;
    for (int i = 0; RULES[i].pat; i++) {
        if (strstr(low, RULES[i].pat)) { hit = 1; break; }
    }
    free(low);
    return hit;
}
const char *perm_destructive_reason(const char *command) {
    if (!command) return NULL;
    char *low = str_lower(command);
    const char *why = NULL;
    for (int i = 0; RULES[i].pat; i++) {
        if (strstr(low, RULES[i].pat)) { why = RULES[i].why; break; }
    }
    free(low);
    return why;
}

int perm_allows(const Config *cfg, PermClass cls) {
    switch (cls) {
        case PC_READ: return cfg->auto_approve_reads;
        case PC_WRITE: return cfg->auto_approve_writes;
        case PC_EXEC: return cfg->auto_approve_commands;
    }
    return 0;
}

Approval *approval_new(const char *tool, const char *title, const char *target,
                       const char *reason, int destructive) {
    Approval *a = xcalloc(1, sizeof *a);
    a->tool = xstrdup(tool ? tool : "");
    a->title = xstrdup(title);
    a->target = xstrdup(target ? target : "");
    a->reason = xstrdup(reason ? reason : "");
    a->destructive = destructive;
    return a;
}
void approval_free(Approval *a) {
    if (!a) return;
    free(a->tool); free(a->title); free(a->target); free(a->reason);
    free(a);
}
