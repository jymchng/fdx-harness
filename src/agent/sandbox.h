/* fdx - sandbox.h: the operating system keeps the model's commands inside the
 * project ("sandbox" in the settings, /sandbox).
 *
 * Linux: bubblewrap, when it is installed. macOS: sandbox-exec. A command in it
 * writes to the project, the added folders and a temporary folder, reads what
 * the user can read except saved credentials, and has no network but the proxy
 * of boxnet.h. */
#ifndef FDX_SANDBOX_H
#define FDX_SANDBOX_H

#include "../config.h"
#include "../util.h"
#include "tools.h"

/* Why the sandbox that the settings ask for cannot run here, or NULL. The first
 * call tries it; the answer is kept. */
const char *sandbox_problem(const Config *c);
/* 1 when commands of the model run in it. */
int sandbox_active(const Config *c);
int sandbox_strict(const Config *c);            /* nothing runs outside on the model's wish */
int sandbox_auto_allows(const Config *c);       /* it runs, and commands in it need no approval */
/* From now on the "sandbox" of this Config counts, whichever is given. */
void sandbox_reload(const Config *c);
unsigned sandbox_version(void);                 /* another number after that */
/* No command may look into this folder: the one with fdx's own sockets. */
void sandbox_hide(const char *path);
/* fdx starts this outside of the sandbox (a server): commands cannot write the
 * files of the project that it names. For good; the hooks, the status line and
 * apiKeyHelper of the settings count without this. */
void sandbox_keep(const char *dir, const char *command);
/* Why fdx must not start with these settings, or NULL: they demand a sandbox. */
const char *sandbox_start_refused(const Config *c);
/* 1 when excludedCommands takes the whole of this line out of it. */
int sandbox_excluded(const Config *c, const char *command);

typedef struct {
    const char *write;          /* one more file it may write, or NULL */
    const char *read;           /* one it reads, wherever that is, or NULL */
} BoxFiles;

/* One command line made ready to run in it. */
typedef struct {
    char **argv;
    char **made;                /* what had to be there while it runs, see sandbox_done() */
    size_t nmade;
    char *never;                /* removed afterwards when the command made it */
    int lock, locked;
    struct BoxNet *net;
    int pass_fd;                /* the command gets it as number 3, or -1 */
} BoxedCommand;
/* argv in the sandbox of this root. -1: it cannot be made; err says why, and
 * the command must not run. The child closes everything above stderr but
 * pass_fd. who can be asked about a host (boxnet.h), or NULL. */
int sandbox_wrap(const Config *c, const char *root, const char *cwd, const char *const *argv, const BoxFiles *files,
                 void *who, BoxedCommand *out, char *err, size_t errn);
/* After it ended. */
void sandbox_done(BoxedCommand *b);

struct ProcMgr;
/* tool_exec() in the sandbox; ud is a SandboxUse (a ToolRunner of tools.h). pm
 * has the command when it moves to the background, who is asked about hosts. */
typedef struct { const Config *c; const char *root, *env_file; struct ProcMgr *pm; void *who; } SandboxUse;
ToolResult sandbox_exec(void *ud, ExecSpec *x, const char *file);

/* 1 for the tools behind which a command of the project runs. */
int sandbox_covers(const char *tool);
/* pm_start() in the sandbox; with watch, pm_watch(). */
int sandbox_start(const Config *c, struct ProcMgr *pm, const char *root, const char *cwd, const char *cmd,
                  const char *agent, const char *watch, long ms, void *who, char *err, size_t errn);

/* For the model: what the sandbox means to it. Nothing when there is none. */
void sandbox_prompt(const Config *c, Sb *out);
/* For the person: /sandbox, /status and /doctor. */
void sandbox_report(const Config *c, Sb *out);
/* What must be said at the start: that it does not run, or does less than the
 * settings say. 0: nothing. */
int sandbox_start_note(const Config *c, Sb *out);

#endif
