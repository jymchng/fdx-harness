/* fdx - engine.c: agent execution threads.
 *
 * The engine owns the agent loop: it feeds queued prompts to the provider,
 * streams text into the conversation, executes tool calls (with the
 * capability + approval gates), consolidates consecutive tool activity into
 * compact lines, tracks file changes and reports status.
 *
 * Phase 3 additions (Execution Engine PRD):
 *   - per-agent capability tiers gate every tool (PRD 6.2/6.3): a missing
 *     capability denies outright and cannot be approved around
 *   - tool calls run inside the agent's isolated workspace root (PRD 4)
 *   - pause/resume between prompts (PRD 8.2)
 *   - extended tool set: fs.move/copy/stat/patch/diff, git.*, build/test
 *     runners, code intelligence, background terminal processes (PRD 5)
 *   - stuck detection signals (PRD 10.4) and tool invocation auditing
 *     (PRD 5.1) through the execution engine */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "agent.h"
#include "provider.h"
#include "usage.h"
#include "../runopts.h"
#include "tools.h"
#include "mcp.h"
#include "events.h"
#include "config.h"
#include "../storage.h"
#include "../util.h"
#include "../log.h"
#include "../engine/engine.h"
#include "../engine/hooks.h"
#include "../ipc/json.h"
#include "../diffutil.h"
#include "../ux.h"
#include "../skills.h"
#include "../notebook.h"
#include "../auth.h"
#include "../shellwords.h"
#include "prompt_cache.h"
#include "provider_registry.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>

typedef struct {
    char verb[16];
    char **targets; size_t n, cap;
    Msg *live;         /* running activity message (or NULL) */
    int fail;
    int fail_count;
    char *fail_note;
    char *detail;      /* bounded content/diff preview for the activity */
    ActDetailKind detail_kind;
    char *expanded;    /* bounded full args/results for the transcript view */
} Bucket;

/* permission rules that hold for one prompt */
typedef struct { PermRuleSet allow, deny; } TurnRules;

typedef struct {
    AgentMgr *mgr;
    Agent *a;
    const Config *cfg;
    AgentOps ops;
    Bucket bucket;
    Msg *cur_msg;      /* streaming agent message */
    int text_open;
    int tool_calls;
    int retry_note;    /* the live row currently shows a retry line */
    /* the terms of the running prompt, from the skills used in it */
    TurnRules *rules;  /* or NULL */
    char *model;       /* or NULL: the session's */
    SkillSet skills;   /* as found at the start of the prompt */
    int skills_new;    /* one more is available since the model was told */
} EngCtx;

static void eng_lock(Agent *a) { pthread_mutex_lock(&a->mx); }
static void eng_unlock(Agent *a) { pthread_mutex_unlock(&a->mx); }
static const char *a_root(EngCtx *c) { return engine_agent_root(c->a->mgr->eng, c->a); }

/* ---- bounded tool-result previews ---- */
/* The activity detail is both rendered (3 lines collapsed, all expanded in
 * the transcript) and persisted, so previews are capped by lines, line width
 * and total bytes. */
#define ACT_PREVIEW_MAX_LINES 40
#define ACT_PREVIEW_MAX_LINE_CHARS 200
#define ACT_PREVIEW_MAX_BYTES 4096

/* Whole-file tools get a numbered content preview; edits get a diff. */
static int preview_is_content_tool(const char *name) {
    return !strcmp(name, "write") || !strcmp(name, "create") ||
           !strcmp(name, "fs.write") || !strcmp(name, "fs.create");
}

static char *preview_numbered(const char *content) {
    Sb s; sb_init(&s);
    const char *p = content ? content : "";
    int line = 1;
    while (*p && line <= ACT_PREVIEW_MAX_LINES && s.len < ACT_PREVIEW_MAX_BYTES) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        size_t take = len > ACT_PREVIEW_MAX_LINE_CHARS ? ACT_PREVIEW_MAX_LINE_CHARS : len;
        sb_addf(&s, "%d ", line);
        sb_addn(&s, p, take);
        if (take < len) sb_add(&s, "\xe2\x80\xa6");
        sb_addch(&s, '\n');
        line++;
        if (!nl) break;
        p = nl + 1;
    }
    if (*p) {
        int rest = 1;
        for (const char *q = p; *q; q++) if (*q == '\n') rest++;
        sb_addf(&s, "\xe2\x80\xa6 (%d more lines)\n", rest);
    }
    return s.s;
}

static char *preview_diff(const char *before, const char *after, const char *path) {
    char *uni = diff_unified(before, after, NULL, path ? path : "");
    Sb s; sb_init(&s);
    int lines = 0;
    if (uni) {
        const char *p = uni;
        while (*p && lines < ACT_PREVIEW_MAX_LINES && s.len < ACT_PREVIEW_MAX_BYTES) {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            int keep = 0;
            if (len > 0) {
                char ch = p[0];
                if (ch == '+' && !(len >= 3 && p[1] == '+' && p[2] == '+')) keep = 1;
                else if (ch == '-' && !(len >= 3 && p[1] == '-' && p[2] == '-')) keep = 1;
                else if (ch == '@') keep = 1;
            }
            if (keep) {
                size_t take = len > ACT_PREVIEW_MAX_LINE_CHARS ? ACT_PREVIEW_MAX_LINE_CHARS : len;
                sb_addn(&s, p, take);
                if (take < len) sb_add(&s, "\xe2\x80\xa6");
                sb_addch(&s, '\n');
                lines++;
            }
            if (!nl) break;
            p = nl + 1;
        }
        free(uni);
    }
    if (lines == 0) {
        int add = 0, del = 0;
        diff_stats(before, after, &add, &del);
        if (add || del) sb_addf(&s, "+%d -%d\n", add, del);
    }
    if (s.len == 0) { sb_free(&s); return NULL; }
    return s.s;
}

/* Append one preview to the consolidated bucket, staying under the byte cap. */
static void bucket_set_detail(Bucket *b, char *detail, ActDetailKind kind) {
    if (!detail) return;
    if (b->detail) {
        size_t old = strlen(b->detail), add = strlen(detail);
        if (old + add + 2 < ACT_PREVIEW_MAX_BYTES) {
            b->detail = xrealloc(b->detail, old + add + 2);
            b->detail[old] = '\n';
            memcpy(b->detail + old + 1, detail, add + 1);
            free(detail);
        } else {
            free(b->detail);
            b->detail = detail;
        }
    } else {
        b->detail = detail;
    }
    b->detail_kind = kind;
}

char *terminal_activity_detail(const char *name, const char *arg,
                               const char *input, const char *output, int ok) {
    if (!name || strncmp(name, "terminal.", 9)) return NULL;
    Sb d; sb_init(&d);
    if (!strcmp(name, "terminal.start"))
        sb_addf(&d, "$ %s\nstatus: %s", arg ? arg : "",
                ok ? "running in background" : "failed to start");
    else if (!strcmp(name, "terminal.read"))
        sb_addf(&d, "%s", output && *output ? output : "(no output yet)");
    else if (!strcmp(name, "terminal.stop") || !strcmp(name, "terminal.signal"))
        sb_addf(&d, "status: %s", ok ? "stopped" : "stop failed");
    else if (!strcmp(name, "terminal.list"))
        sb_add(&d, output ? output : "[]");
    else if (!strcmp(name, "terminal.write"))
        sb_addf(&d, "wrote %zu bytes", input ? strlen(input) : 0);
    if (d.len == 0) { sb_free(&d); return NULL; }
    return d.s;
}

/* Caps for the transcript-only expansion: enough to inspect a file or a
 * command result, still safe to persist and send over IPC. */
#define TRANSCRIPT_ARG_MAX 2000
#define TRANSCRIPT_RESULT_MAX 12000
#define TRANSCRIPT_TOTAL_MAX 16000

static void sb_add_capped(Sb *b, const char *text, size_t max) {
    if (!text) return;
    size_t len = strlen(text);
    if (len > max) {
        sb_addn(b, text, max);
        sb_addf(b, "\n\xe2\x80\xa6 (%zu bytes truncated)", len - max);
    } else {
        sb_add(b, text);
    }
}

/* Full arguments and result of one tool call, for the Ctrl+O transcript. */
char *tool_transcript_detail(const char *name, const char *p, const char *q,
                             const char *r, const char *out, int ok) {
    Sb s; sb_init(&s);
    sb_addf(&s, "args: %s", name && *name ? name : "tool");
    if (p && *p) { sb_add(&s, " "); sb_add_capped(&s, p, TRANSCRIPT_ARG_MAX); }
    if (q && *q) { sb_add(&s, "\ninput:\n"); sb_add_capped(&s, q, TRANSCRIPT_ARG_MAX); }
    if (r && *r) { sb_add(&s, "\nreplacement:\n"); sb_add_capped(&s, r, TRANSCRIPT_ARG_MAX); }
    if (out && *out) {
        sb_add(&s, "\nresult:\n");
        sb_add_capped(&s, out, TRANSCRIPT_RESULT_MAX);
    } else {
        sb_addf(&s, "\nresult: %s", ok ? "(ok)" : "(failed)");
    }
    return s.s;
}

static void bucket_add_expanded(Bucket *b, char *text) {
    if (!text || !*text) { free(text); return; }
    if (!b->expanded) { b->expanded = text; return; }
    size_t old = strlen(b->expanded), add = strlen(text);
    if (old + add + 2 > TRANSCRIPT_TOTAL_MAX) {
        free(text);
        return;
    }
    b->expanded = xrealloc(b->expanded, old + add + 2);
    b->expanded[old] = '\n';
    memcpy(b->expanded + old + 1, text, add + 1);
    free(text);
}

/* ---- bucket (activity consolidation, PRD section 6.4) ---- */
static void bucket_reset(EngCtx *c) {
    for (size_t i = 0; i < c->bucket.n; i++) free(c->bucket.targets[i]);
    free(c->bucket.targets);
    free(c->bucket.fail_note);
    free(c->bucket.detail);
    free(c->bucket.expanded);
    memset(&c->bucket, 0, sizeof c->bucket);
}

static char *bucket_summary(EngCtx *c) {
    Bucket *b = &c->bucket;
    Sb s; sb_init(&s);
    if (b->n == 0) { sb_free(&s); return xstrdup(""); }
    if (b->n == 1) {
        sb_addf(&s, "%s %s", b->verb, b->targets[0]);
    } else {
        sb_addf(&s, "%s %zu files · ", b->verb, b->n);
        size_t show = b->n < 3 ? b->n : 3;
        for (size_t i = 0; i < show; i++) {
            if (i) sb_add(&s, ", ");
            sb_add(&s, b->targets[i]);
        }
        if (b->n > show) sb_add(&s, ", ...");
    }
    if (b->fail_note) sb_addf(&s, " · %s", b->fail_note);
    return s.s;
}

static void bucket_flush(EngCtx *c, ActStatus force_status) {
    Bucket *b = &c->bucket;
    if (b->n == 0 && !b->live) { bucket_reset(c); return; }
    char *summary = bucket_summary(c);
    ActStatus st = force_status != (ActStatus)-1 ? force_status
                   : (b->fail ? ACT_FAIL : ACT_DONE);
    Msg *m = NULL;
    eng_lock(c->a);
    if (b->live) {
        if (b->n > 0) conv_set_activity(b->live, summary, b->detail, st);
        else conv_set_activity(b->live, NULL, b->detail, st); /* keep shown summary */
        if (b->detail) conv_set_activity_kind(b->live, b->detail_kind);
        if (b->expanded) conv_set_activity_expanded(b->live, b->expanded);
        m = b->live;
    } else if (b->n > 0) {
        m = conv_add_activity(&c->a->conv, summary, b->detail, st);
        if (b->detail) conv_set_activity_kind(m, b->detail_kind);
        if (b->expanded) conv_set_activity_expanded(m, b->expanded);
    }
    eng_unlock(c->a);
    if (m) {
        storage_note_activity(c->a, m);
        ev_post(EV_ACT, c->a->id);
    }
    free(summary);
    bucket_reset(c);
}

static void bucket_ensure_live(EngCtx *c) {
    Bucket *b = &c->bucket;
    if (b->live) return;
    char *summary = bucket_summary(c);
    eng_lock(c->a);
    b->live = conv_add_activity(&c->a->conv,
                                summary && *summary ? summary : "Working",
                                c->a->op, ACT_RUNNING);
    eng_unlock(c->a);
    free(summary);
    ev_post(EV_ACT, c->a->id);
}

/* ---- ops callbacks ---- */
static void clear_retry_note(EngCtx *c);

static void eng_text(void *ud, const char *s, size_t n) {
    EngCtx *c = ud;
    if (c->bucket.n) bucket_flush(c, (ActStatus)-1);
    clear_retry_note(c);
    eng_lock(c->a);
    if (!c->text_open || !c->cur_msg) {
        c->cur_msg = conv_add_agent(&c->a->conv);
        c->text_open = 1;
    }
    msg_append(c->cur_msg, s, n);
    eng_unlock(c->a);
    ev_post(EV_MSG, c->a->id);
}

static void eng_brk(void *ud) {
    EngCtx *c = ud;
    bucket_flush(c, (ActStatus)-1);
    eng_lock(c->a);
    if (c->text_open && c->cur_msg) {
        Msg *m = c->cur_msg;
        c->text_open = 0;
        c->cur_msg = NULL;
        eng_unlock(c->a);
        storage_save_message(c->a, m);
        return;
    }
    eng_unlock(c->a);
}

static void eng_op(void *ud, const char *desc) {
    EngCtx *c = ud;
    int live_update = 0;
    clear_retry_note(c);
    eng_lock(c->a);
    free(c->a->op);
    c->a->op = desc && *desc ? xstrdup(desc) : NULL;
    /* update the live activity row under the agent lock: the conversation
     * is also touched by the pump path and the approval resume path */
    if (c->bucket.live && desc && *desc) {
        conv_set_activity(c->bucket.live, NULL, desc, ACT_RUNNING);
        live_update = 1;
    }
    eng_unlock(c->a);
    ev_post(EV_ACT, c->a->id);
    if (live_update) ev_post(EV_ACT, c->a->id);
}

/* The retry line is transient: the first sign of a successful attempt (text
 * or the next operation) removes it again. */
static void clear_retry_note(EngCtx *c) {
    if (!c->retry_note) return;
    c->retry_note = 0;
    free(c->a->op);
    c->a->op = NULL;
    if (c->bucket.live) conv_set_activity(c->bucket.live, NULL, "", ACT_RUNNING);
}

/* Visible retry progress (attempt, delay, reason), matching the reference's
 * "retrying in Ns · attempt X/Y" line. The provider's wait stays cancellable
 * (Esc sets the agent's cancel flag), so this never traps the user. */
static void eng_retry(void *ud, int attempt, int max_attempts, long delay_ms,
                      const char *reason) {
    EngCtx *c = ud;
    char msg[256];
    snprintf(msg, sizeof msg, "retrying in %lds · attempt %d/%d%s%s",
             (delay_ms + 999) / 1000, attempt, max_attempts,
             reason && reason[0] ? " · " : "", reason ? reason : "");
    eng_lock(c->a);
    free(c->a->op);
    c->a->op = xstrdup(msg);
    if (c->bucket.live) conv_set_activity(c->bucket.live, NULL, msg, ACT_RUNNING);
    c->retry_note = 1;
    eng_unlock(c->a);
    ev_post(EV_ACT, c->a->id);
}

/* classify tools (canonical engine names and short provider names) */
static void classify_tool(const char *name, PermClass *cls, const char **verb,
                          const char **title, int *single_line) {
    *single_line = 0;
    if (!strcmp(name, "read"))       { *cls = PC_READ;  *verb = "Read";     *title = "Read file"; }
    else if (!strcmp(name, "list"))  { *cls = PC_READ;  *verb = "Listed";   *title = "List directory"; }
    else if (!strcmp(name, "search")){ *cls = PC_READ;  *verb = "Searched"; *title = "Search code"; }
    else if (!strcmp(name, "git"))   { *cls = PC_READ;  *verb = "Checked";  *title = "Run git"; }
    else if (!strcmp(name, "web.fetch")) { *cls = PC_READ; *verb = "Fetched"; *title = "Fetch URL"; }
    else if (!strcmp(name, "web.search")) { *cls = PC_READ; *verb = "Searched"; *title = "Web search"; }
    else if (!strcmp(name, "local_fdx_session")) { *cls = PC_EXEC; *verb = "Ran"; *title = "FDX session"; *single_line = 1; }
    else if (!strcmp(name, "remote_fdx_session")) { *cls = PC_EXEC; *verb = "Ran"; *title = "FDX remote session"; *single_line = 1; }
    else if (!strcmp(name, "glob") || !strcmp(name, "grep")) {
        *cls = PC_READ; *verb = "Searched"; *title = "Search files";
    }
    else if (!strcmp(name, "write")) { *cls = PC_WRITE; *verb = "Modified"; *title = "Write file"; }
    else if (!strcmp(name, "notebook.edit")) { *cls = PC_WRITE; *verb = "Modified"; *title = "Edit notebook"; }
    else if (!strcmp(name, "edit") || !strcmp(name, "edit_once") ||
             !strcmp(name, "edit_all")) { *cls = PC_WRITE; *verb = "Modified"; *title = "Edit file"; }
    else if (!strcmp(name, "create")){ *cls = PC_WRITE; *verb = "Created";  *title = "Create file"; }
    else if (!strcmp(name, "delete")){ *cls = PC_WRITE; *verb = "Deleted";  *title = "Delete file"; }
    else if (!strcmp(name, "run"))   { *cls = PC_EXEC;  *verb = "Ran";      *title = "Execute command"; *single_line = 1; }
    /* canonical engine tool names (PRD 5) */
    else if (!strncmp(name, "fs.", 3)) {
        const char *sub = name + 3;
        if (!strcmp(sub, "read") || !strcmp(sub, "list") || !strcmp(sub, "search") ||
            !strcmp(sub, "stat") || !strcmp(sub, "diff")) {
            *cls = PC_READ; *verb = "Read"; *title = "Inspect file";
        } else {
            *cls = PC_WRITE; *verb = "Modified"; *title = "Modify file";
        }
    }
    else if (!strncmp(name, "git.", 4)) {
        const char *sub = name + 4;
        if (!strcmp(sub, "status") || !strcmp(sub, "diff") || !strcmp(sub, "log") ||
            !strcmp(sub, "branch") || !strcmp(sub, "worktree")) {
            *cls = PC_READ; *verb = "Checked"; *title = "Run git";
        } else {
            *cls = PC_EXEC; *verb = "Committed"; *title = "Git operation";
            *single_line = 1;
        }
    }
    else if (!strncmp(name, "ci.", 3)) { *cls = PC_READ; *verb = "Analyzed"; *title = "Code intelligence"; }
    else if (!strcmp(name, "test.run") || !strcmp(name, "build.run") ||
             !strcmp(name, "lint.run") || !strcmp(name, "format.run") ||
             !strcmp(name, "diagnostics.collect")) {
        *cls = PC_EXEC; *verb = "Ran"; *title = "Validation"; *single_line = 1;
    }
    else if (!strncmp(name, "mcp__", 5)) {
        *cls = PC_EXEC; *verb = "Called"; *title = "MCP tool";
    }
    else if (!strncmp(name, "terminal.", 9)) {
        *cls = PC_EXEC; *verb = "Terminal"; *title = "Terminal process"; *single_line = 1;
    }
    else if (!strcmp(name, "test.discover")) { *cls = PC_READ; *verb = "Found"; *title = "Discover tests"; }
    else if (!strcmp(name, "spawn_agent")) { *cls = PC_READ; *verb = "Spawned"; *title = "Spawn subagent"; *single_line = 1; }
    else if (!strcmp(name, "wait_agent")) { *cls = PC_READ; *verb = "Waited"; *title = "Wait for subagent"; *single_line = 1; }
    else if (!strcmp(name, "stop_agent")) { *cls = PC_READ; *verb = "Stopped"; *title = "Stop subagent"; *single_line = 1; }
    else if (!strcmp(name, "todo.write")) { *cls = PC_READ; *verb = "Updated"; *title = "Todo list"; *single_line = 1; }
    else if (!strcmp(name, "AskUserQuestion")) { *cls = PC_READ; *verb = "Asked"; *title = "User question"; *single_line = 1; }
    else if (!strcmp(name, "Skill")) { *cls = PC_READ; *verb = "Loaded"; *title = "Skill"; *single_line = 1; }
    else { *cls = PC_READ; *verb = "Did"; *title = "Operation"; }
}

/* capability required per tool (PRD 6.2); network tools would require
 * CAP_NET (none are bundled; the capability is enforced when they land) */
static unsigned cap_for_tool(const char *name) {
    if (!strncmp(name, "git.", 4)) {
        const char *sub = name + 4;
        if (!strcmp(sub, "status") || !strcmp(sub, "diff") || !strcmp(sub, "log") ||
            !strcmp(sub, "branch") || !strcmp(sub, "worktree"))
            return CAP_READ;
        return CAP_GIT;
    }
    if (!strncmp(name, "terminal.", 9)) return CAP_SHELL;
    if (!strcmp(name, "run") || !strcmp(name, "test.run") || !strcmp(name, "build.run") ||
        !strcmp(name, "lint.run") || !strcmp(name, "format.run") ||
        !strcmp(name, "diagnostics.collect")) return CAP_SHELL;
    if (!strncmp(name, "fs.", 3)) {
        const char *sub = name + 3;
        if (!strcmp(sub, "read") || !strcmp(sub, "list") || !strcmp(sub, "search") ||
            !strcmp(sub, "stat") || !strcmp(sub, "diff")) return CAP_READ;
        return CAP_WRITE;
    }
    if (!strcmp(name, "write") || !strcmp(name, "create") || !strcmp(name, "edit") ||
        !strcmp(name, "edit_once") || !strcmp(name, "edit_all") ||
        !strcmp(name, "notebook.edit") || !strcmp(name, "delete")) return CAP_WRITE;
    if (!strcmp(name, "test.discover") || !strncmp(name, "ci.", 3)) return CAP_READ;
    if (!strcmp(name, "spawn_agent") || !strcmp(name, "wait_agent") ||
        !strcmp(name, "stop_agent")) return CAP_READ;
    return CAP_READ;
}

static void record_tool_call(EngCtx *c, const char *tool, const char *args,
                             int status, const char *out) {
    if (c->a->mgr->eng)
        engine_record_tool(c->a->mgr->eng, c->a, tool, args, status, out ? out : "");
}

/* The FDXSession tool lives in the session layer (src/session/fdxsession.c).
 * Builds without it (pure unit tests) resolve to this stub. */
#if defined(__GNUC__)
__attribute__((weak))
#endif
int fdxsession_tool(const Config *cfg, const char *args_json, char **out,
                    char *err, size_t errn) {
    (void)cfg; (void)args_json; (void)out;
    snprintf(err, errn, "FDXSession tools are not available in this build");
    return -1;
}

static int request_approval(EngCtx *c, const char *tool, const char *title,
                            const char *target, const char *reason,
                            const char *preview, int destructive, int by_rule,
                            const char *remember_key, char **comment_out) {
    Agent *a = c->a;
    Approval *ap = approval_new(tool, title, target, reason, preview, destructive);
    ap->by_rule = by_rule;
    eng_lock(a);
    a->req = ap;
    a->status = AG_WAITING;
    a->updated = time(NULL);
    eng_unlock(a);
    ev_post(EV_APPROVAL, a->id);
    ev_post(EV_STATUS, a->id);
    /* approval center (PRD 6.4): persists beyond any UI, carries risk
     * classification + expiry */
    if (a->mgr->eng)
        engine_approval_raise(a->mgr->eng, a, title, target, reason,
                              perm_risk_level(tool, target, destructive));

    eng_lock(a);
    while (!ap->resolved && !a->cancel)
        pthread_cond_wait(&a->cv, &a->mx);
    a->req = NULL;
    int allow = ap->resolved && ap->allow;
    int always = ap->always;
    if (comment_out)
        *comment_out = ap->comment && ap->comment[0] ? xstrdup(ap->comment) : NULL;
    eng_unlock(a);

    if (allow && always) mgr_always_add(c->mgr, remember_key ? remember_key : target);

    eng_lock(a);
    if (!a->cancel) a->status = AG_WORKING;
    a->updated = time(NULL);
    eng_unlock(a);
    ev_post(EV_STATUS, a->id);
    approval_free(ap);
    return allow;
}

/* ---- plan mode (read-only until the plan is approved) ---- */

static void note_fail(EngCtx *c, const char *tool, const char *target);

static int agent_plan_mode(Agent *a) {
    eng_lock(a);
    int plan = a->mode == AGM_PLAN;
    eng_unlock(a);
    return plan;
}

/* Tools the engine knows are harmless without a filesystem write. Unknown
 * MCP tools are not on this list: their read-only intent is not known. */
static int tool_known_read_only(const char *name) {
    static const char *ro[] = {
        "read", "list", "search", "glob", "grep",
        "fs.read", "fs.list", "fs.search", "fs.stat", "fs.diff",
        "git.status", "git.diff", "git.log", "git.branch", "git.worktree",
        "ci.symbols", "ci.definition", "ci.references", "test.discover",
        "spawn_agent", "wait_agent", "terminal.list", "terminal.read",
        "web.fetch", "web.search",
        NULL
    };
    if (!strcmp(name, "git")) return 1;   /* tool_git runs a read subcommand */
    for (int i = 0; ro[i]; i++)
        if (!strcmp(ro[i], name)) return 1;
    return 0;
}

static int is_mcp_tool(const char *name) {
    return !strncmp(name, "mcp__", 5) || !strncmp(name, "mcp.", 4);
}

/* What the model is told of plan mode, before it runs into a refusal. */
static PlanTold eng_plan(void *ud) {
    EngCtx *c = ud;
    if (!agent_plan_mode(c->a)) return PLAN_OFF;
    if (c->mgr->n && c->a != c->mgr->a[0]) return PLAN_REPORT;     /* a subagent */
    return c->cfg->print_mode || c->cfg->perm_deny_prompts ? PLAN_ANSWER : PLAN_ASK;
}

/* Refuse one tool call in plan mode: no prompt, no side effect. */
static int plan_refuse(EngCtx *c, const char *name, const char *p,
                       const char *title, char **out, size_t *outlen, int *fail) {
    Agent *a = c->a;
    const char *msg = c->cfg->print_mode || c->cfg->perm_deny_prompts
        ? "plan mode: read-only; nobody can approve a plan in this run, so give it as your answer"
        : "plan mode: read-only; present a plan with ExitPlanMode";
    *fail = 1;
    *out = xstrdup(msg);
    *outlen = strlen(*out);
    record_tool_call(c, name, p ? p : "", TI_DENIED, msg);
    if (c->bucket.live || c->bucket.n) bucket_flush(c, (ActStatus)-1);
    char summary[512];
    snprintf(summary, sizeof summary, "Denied %s · %s (plan mode)", title, p ? p : "");
    eng_lock(a);
    Msg *m = conv_add_activity(&a->conv, summary, NULL, ACT_FAIL);
    eng_unlock(a);
    storage_note_activity(a, m);
    ev_post(EV_ACT, a->id);
    note_fail(c, name, p);
    return 0;
}

/* ExitPlanMode: present the plan through the ordinary approval channel with
 * kind "plan". Approval leaves plan mode (accept edits / manual); rejection
 * keeps planning and hands the user's comment back to the model. */
static int eng_plan_tool(EngCtx *c, const char *p, char **out, size_t *outlen,
                         int *fail) {
    Agent *a = c->a;
    const char *plan = p ? p : "";
    char *parsed = NULL;
    if (plan[0] == '{') {
        JVal *args = j_parse(plan, strlen(plan));
        if (args && args->t == J_OBJ) {
            const char *t = j_as_str(j_obj_get(args, "plan"), NULL);
            if (t) parsed = xstrdup(t);
        }
        j_free(args);
        if (parsed) plan = parsed;
    }
    if (!agent_plan_mode(a)) {
        free(parsed);
        *fail = 1;
        *out = xstrdup("ExitPlanMode is only available in plan mode");
        *outlen = strlen(*out);
        record_tool_call(c, "ExitPlanMode", plan, TI_FAILED, *out);
        return 0;
    }

    Approval *ap = approval_new_plan(plan);
    eng_lock(a);
    a->req = ap;
    a->status = AG_WAITING;
    a->updated = time(NULL);
    eng_unlock(a);
    ev_post(EV_APPROVAL, a->id);
    ev_post(EV_STATUS, a->id);
    if (a->mgr->eng)
        engine_approval_raise(a->mgr->eng, a, "ExitPlanMode", "",
                              "Plan ready for review", 1);

    eng_lock(a);
    while (!ap->resolved && !a->cancel)
        pthread_cond_wait(&a->cv, &a->mx);
    int allow = ap->resolved && ap->allow;
    int choice = ap->choice;
    char *comment = ap->comment ? xstrdup(ap->comment) : NULL;
    a->req = NULL;
    if (!a->cancel) a->status = AG_WORKING;
    a->updated = time(NULL);
    eng_unlock(a);
    ev_post(EV_STATUS, a->id);
    approval_free(ap);

    if (allow) {
        AgentMode next = choice == 2 ? AGM_MANUAL : AGM_ACCEPT_EDITS;
        mgr_set_mode(c->mgr, next);
        if (c->mgr->eng) engine_terms_save(c->mgr->eng);
        Sb s; sb_init(&s);
        sb_addf(&s, "Plan approved; proceeding in %s mode.", agent_mode_str(next));
        if (comment && *comment) sb_addf(&s, "\nUser note: %s", comment);
        *out = s.s;
        *outlen = s.len;
        record_tool_call(c, "ExitPlanMode", plan, TI_OK, *out);
        eng_lock(a);
        Msg *m = conv_add_activity(&a->conv, "Plan approved", NULL, ACT_DONE);
        eng_unlock(a);
        storage_note_activity(a, m);
    } else {
        Sb s; sb_init(&s);
        sb_add(&s, "Plan rejected; keep planning.");
        if (comment && *comment) sb_addf(&s, "\nUser comment: %s", comment);
        *out = s.s;
        *outlen = s.len;
        *fail = 0;   /* the tool ran; the plan was declined */
        record_tool_call(c, "ExitPlanMode", plan, TI_OK, *out);
        eng_lock(a);
        Msg *m = conv_add_activity(&a->conv, "Rejected the plan", plan, ACT_DONE);
        conv_set_activity_kind(m, ACT_DETAIL_PLAN);
        eng_unlock(a);
        storage_note_activity(a, m);
    }
    ev_post(EV_ACT, a->id);
    free(comment);
    free(parsed);
    return a->cancel ? -2 : 0;
}

/* AskUserQuestion: present the model's question(s) through the approval
 * channel and return the user's typed answer. Asking is read-only: only a deny
 * rule stops it; the approval itself is the interaction. */
static int eng_question_tool(EngCtx *c, const char *p, char **out, size_t *outlen,
                             int *fail) {
    Agent *a = c->a;
    char *text = ux_questions_text(p ? p : "");
    if (!text) {
        *fail = 1;
        *out = xstrdup("AskUserQuestion: questions must be a non-empty array of {question, options}");
        *outlen = strlen(*out);
        record_tool_call(c, "AskUserQuestion", p ? p : "", TI_FAILED, *out);
        return 0;
    }
    char title[256];
    size_t tl = strcspn(text, "\n");
    if (tl >= sizeof title) tl = sizeof title - 1;
    memcpy(title, text, tl);
    title[tl] = 0;

    Approval *ap = approval_new("AskUserQuestion", title, "Type an answer with Tab, then Enter",
                                "The agent asked a question.", NULL, 0);
    snprintf(ap->kind, sizeof ap->kind, "question");
    ap->plan = text;                       /* owned by the approval now */
    eng_lock(a);
    a->req = ap;
    a->status = AG_WAITING;
    a->updated = time(NULL);
    eng_unlock(a);
    ev_post(EV_APPROVAL, a->id);
    ev_post(EV_STATUS, a->id);
    if (a->mgr->eng)
        engine_approval_raise(a->mgr->eng, a, "AskUserQuestion", "",
                              "Waiting for an answer", 0);

    eng_lock(a);
    while (!ap->resolved && !a->cancel)
        pthread_cond_wait(&a->cv, &a->mx);
    int allow = ap->resolved && ap->allow;
    char *answer = ap->comment ? xstrdup(ap->comment) : NULL;
    a->req = NULL;
    if (!a->cancel) a->status = AG_WORKING;
    a->updated = time(NULL);
    eng_unlock(a);
    ev_post(EV_STATUS, a->id);
    approval_free(ap);

    Sb reply; sb_init(&reply);
    if (allow && answer && answer[0]) sb_add(&reply, answer);
    else sb_add(&reply, "The user did not answer the question.");
    *out = reply.s;
    *outlen = reply.len;
    *fail = 0;
    record_tool_call(c, "AskUserQuestion", p ? p : "",
                     allow && answer && answer[0] ? TI_OK : TI_FAILED, *out);
    eng_lock(a);
    Msg *m = conv_add_activity(&a->conv, allow ? "Answered the question" : "Question dismissed",
                               title, ACT_DONE);
    eng_unlock(a);
    storage_note_activity(a, m);
    ev_post(EV_ACT, a->id);
    free(answer);
    return a->cancel ? -2 : 0;
}

static void note_fail(EngCtx *c, const char *tool, const char *target) {
    Agent *a = c->a;
    char sig[128];
    snprintf(sig, sizeof sig, "%s:%s", tool, target ? target : "");
    eng_lock(a);
    if (strcmp(sig, a->last_fail_sig) == 0) {
        if (a->stuck_count < 100) a->stuck_count++;
    } else {
        snprintf(a->last_fail_sig, sizeof a->last_fail_sig, "%s", sig);
        a->stuck_count = 1;
    }
    eng_unlock(a);
    ev_post(EV_STATUS, a->id);
}

/* ---- subagent delegation tools (PRD 3.2D) ----
 * spawn_agent starts a worker and returns its name immediately; wait_agent
 * blocks (bounded) until it finishes and returns its result message. The
 * worker's state lives in the AgentMgr/Engine, never in the tool. */
/* Model tool bridge for model-owned local sessions. */
static int eng_session_tool(EngCtx *c, const char *args, char **out,
                            size_t *outlen, int *fail) {
    char *result = NULL, err[256] = "";
    *fail = 0;
    if (fdxsession_tool(c->cfg, args ? args : "{}", &result, err, sizeof err) != 0) {
        *fail = 1;
        *out = xstrdup(err[0] ? err : "FDXSession failed");
        *outlen = strlen(*out);
        return 0;
    }
    *out = result;
    *outlen = result ? strlen(result) : 0;
    return 0;
}

/* A prompt for another agent with the rules it runs under (either may be NULL). */
static JVal *prompt_item(const char *text, const PermRuleSet *allow, const PermRuleSet *deny) {
    const PermRuleSet *sets[] = { allow, deny };
    JVal *item = j_obj();
    j_obj_set(item, "text", j_str(text));
    for (int s = 0; s < 2; s++) {
        JVal *l = j_arr();
        for (int i = 0; sets[s] && i < sets[s]->n; i++) j_arr_add(l, j_str(sets[s]->v[i].text));
        j_obj_set(item, s ? "deny" : "allow", l);
    }
    return item;
}

static int eng_subagent_tool(EngCtx *c, const char *name, const char *p,
                             const char *q, const char *r, char **out,
                             size_t *outlen, int *fail) {
    Agent *a = c->a;
    Engine *e = a->mgr->eng;
    *out = NULL; *outlen = 0; *fail = 0;
    if (!e) {
        *fail = 1;
        *out = xstrdup("subagent tools require the execution engine");
        *outlen = strlen(*out);
        record_tool_call(c, name, p ? p : "", TI_FAILED, *out);
        return 0;
    }

    if (!strcmp(name, "spawn_agent") && run_options()->max_budget > 0 && usage_spent(run_options()->max_budget)) {
        *fail = 1;
        *out = xstrdup("Budget limit reached");
        *outlen = strlen(*out);
        record_tool_call(c, name, p ? p : "", TI_FAILED, *out);
        return 0;
    }

    char summary[256];
    if (!strcmp(name, "spawn_agent"))
        snprintf(summary, sizeof summary, "Spawning subagent%s%s",
                 r && *r ? " · " : "", r && *r ? r : "");
    else if (!strcmp(name, "stop_agent"))
        snprintf(summary, sizeof summary, "Stopping subagent %s",
                 p && *p ? p : "");
    else
        snprintf(summary, sizeof summary, "Waiting for subagent %s",
                 p && *p ? p : "all");

    eng_lock(a);
    Msg *live = conv_add_activity(&a->conv, summary, NULL, ACT_RUNNING);
    eng_unlock(a);
    ev_post(EV_ACT, a->id);

    char err[256] = "";
    char *result = NULL;
    int ok = 0;
    if (!strcmp(name, "spawn_agent")) {
        char nm[32] = "";
        /* what a skill forbids for this prompt is not to be had through an agent */
        JVal *item = c->rules && c->rules->deny.n && p && *p ? prompt_item(p, NULL, &c->rules->deny) : NULL;
        int rc = item ? engine_agent_spawn_item(e, a, item, q, r, nm, sizeof nm, err, sizeof err)
                      : engine_agent_spawn(e, a, p, q, r, nm, sizeof nm, err, sizeof err);
        j_free(item);
        if (rc == 0) {
            Agent *child = mgr_by_name(c->mgr, nm);
            char ws[80] = "shared";
            if (child && child->ws_id[0]) snprintf(ws, sizeof ws, "%s", child->ws_id);
            result = xstrdupf("spawned %s (workspace %s) - running in the background; "
                              "use wait_agent to collect its result", nm, ws);
            ok = 1;
        }
    } else if (!strcmp(name, "stop_agent")) {
        if (engine_agent_stop(e, p && *p ? p : "", err, sizeof err) == 0) {
            result = xstrdupf("stopped %s", p && *p ? p : "");
            ok = 1;
        }
    } else {
        int timeout = q && *q ? atoi(q) : 30000;
        ok = engine_agent_wait(e, a, p && *p ? p : "all", timeout, &result,
                               err, sizeof err) == 0;
    }
    if (!ok)
        result = xstrdupf("error: %s", err[0] ? err : "subagent operation failed");

    eng_lock(a);
    conv_set_activity(live, summary, NULL, ok ? ACT_DONE : ACT_FAIL);
    eng_unlock(a);
    storage_note_activity(a, live);
    ev_post(EV_ACT, a->id);

    record_tool_call(c, name, p ? p : "", ok ? TI_OK : TI_FAILED,
                     result ? result : "");
    if (!ok) {
        note_fail(c, name, p);
    } else {
        eng_lock(a);
        a->stuck_count = 0;
        a->last_fail_sig[0] = 0;
        eng_unlock(a);
    }
    *out = result;
    *outlen = result ? strlen(result) : 0;
    *fail = ok ? 0 : 1;
    return 0;
}

/* TodoWrite: keep the model's checklist as validated JSON on the engine.
 * Touches no files: only a permission rule stops it or asks. */
static int eng_todo_tool(EngCtx *c, const char *args, char **out, size_t *outlen, int *fail) {
    JVal *in = args && *args ? j_parse(args, strlen(args)) : NULL;
    JVal *arr = in ? j_obj_get(in, "todos") : NULL;
    if (!arr || arr->t != J_ARR) {
        j_free(in);
        *fail = 1;
        *out = xstrdup("TodoWrite: todos must be an array of {content, status, activeForm}");
        *outlen = strlen(*out);
        record_tool_call(c, "todo.write", args ? args : "", TI_FAILED, *out);
        note_fail(c, "todo.write", args);
        return 0;
    }
    JVal *clean = j_arr();
    int count = 0;
    for (size_t i = 0; i < j_arr_len(arr) && count < 64; i++) {
        JVal *it = j_arr_get(arr, i);
        const char *content = j_as_str(j_obj_get(it, "content"), "");
        const char *status = j_as_str(j_obj_get(it, "status"), "pending");
        const char *active = j_as_str(j_obj_get(it, "activeForm"), "");
        if (!content[0]) continue;
        if (strcmp(status, "pending") && strcmp(status, "in_progress") && strcmp(status, "completed"))
            status = "pending";
        JVal *o = j_obj();
        j_obj_set(o, "content", j_str(content));
        j_obj_set(o, "status", j_str(status));
        if (active[0]) j_obj_set(o, "activeForm", j_str(active));
        j_arr_add(clean, o);
        count++;
    }
    char *dump = j_dump(clean);
    j_free(clean);
    j_free(in);
    Engine *e = c->a->mgr->eng;
    if (e && dump) {
        pthread_mutex_lock(&e->todos_mx);
        free(e->todos_json);
        e->todos_json = xstrdup(dump);
        pthread_mutex_unlock(&e->todos_mx);
        engine_terms_save(e);
    }
    free(dump);
    *out = xstrdupf("Todo list updated (%d item%s).", count, count == 1 ? "" : "s");
    *outlen = strlen(*out);
    record_tool_call(c, "todo.write", args ? args : "", TI_OK, *out);
    return 0;
}

/* NotebookEdit: p is the notebook, args the call's arguments as JSON. */
static ToolResult notebook_tool(const char *root, const char *p, const char *args_json) {
    char msg[256], *full = NULL;
    if (tools_validate_path(root, p, &full) != 0 || !full)
        return tr_err("path is outside the project");
    JVal *args = args_json ? j_parse(args_json, strlen(args_json)) : NULL;
    int rc = notebook_edit(full, j_as_str(j_obj_get(args, "cell_id"), NULL),
                           j_as_long(j_obj_get(args, "cell_index"), -1),
                           j_as_str(j_obj_get(args, "new_source"), NULL),
                           j_as_str(j_obj_get(args, "cell_type"), NULL),
                           j_as_str(j_obj_get(args, "edit_mode"), NULL),
                           msg, sizeof msg);
    j_free(args);
    free(full);
    return rc == 0 ? tr_ok(xstrdup(msg)) : tr_err("%s", msg);
}

/* The approval card: which cell, what happens to it, and the new source. */
static char *notebook_preview(const char *args_json) {
    JVal *args = args_json ? j_parse(args_json, strlen(args_json)) : NULL;
    const char *mode = j_as_str(j_obj_get(args, "edit_mode"), "replace");
    const char *id = j_as_str(j_obj_get(args, "cell_id"), "");
    long at = j_as_long(j_obj_get(args, "cell_index"), -1);
    int insert = !strcmp(mode, "insert");
    Sb b; sb_init(&b);
    sb_addf(&b, "%s cell", mode);
    if (id[0]) sb_addf(&b, "%s %.80s", insert ? " after" : "", id);
    else if (at >= 0) sb_addf(&b, " %s%ld", insert ? "at " : "", at);
    sb_addch(&b, '\n');
    if (strcmp(mode, "delete")) {
        char *src = perm_approval_preview(NULL, j_as_str(j_obj_get(args, "new_source"), ""));
        if (src) sb_add(&b, src);
        free(src);
    }
    j_free(args);
    return b.s;
}

/* ---- skills ----
 *
 * The model learns the names and descriptions through ops.skills; the text of
 * a skill only enters the conversation when it is used: by the model through
 * the Skill tool, by the person as a queued item (agent_push_item). */

static void skill_row(EngCtx *c, const char *summary, const char *detail, ActStatus st) {
    if (c->bucket.live || c->bucket.n) bucket_flush(c, (ActStatus)-1);
    eng_lock(c->a);
    Msg *m = conv_add_activity(&c->a->conv, summary, detail, st);
    eng_unlock(c->a);
    storage_note_activity(c->a, m);
    ev_post(EV_ACT, c->a->id);
}

static SkillVars skill_vars(EngCtx *c) {
    return (SkillVars){ c->mgr->root, c->mgr->eng ? c->mgr->eng->session_id : NULL };
}

/* May what this skill says loosen a rule or start a command? What comes with
 * a project does so only when the person trusts the directory. */
static int skill_trusted(EngCtx *c, const Skill *sk) {
    return sk->source == SKILL_SRC_USER || c->cfg->project_level == PROJECT_TRUSTED;
}

static void note(Sb *b, const char *text) { sb_addf(b, "%s%s", b->len ? "; " : "", text); }

/* Rules of one field into a set; what is no rule is named. */
static void skill_rules(EngCtx *c, const Skill *sk, const SkillList *l, const char *field,
                        PermRuleSet *set, Sb *notes) {
    SkillVars vars = skill_vars(c);
    for (size_t i = 0; i < l->n; i++) {
        char *rule = skills_expand_vars(sk, &vars, l->v[i]);
        if (!config_perm_valid(rule) || config_perm_add(set, rule, PERM_SRC_RUNTIME) != 0) {
            char *why = xstrdupf("%s: %.120s is not used", field, rule);
            note(notes, why);
            free(why);
        }
        free(rule);
    }
}

static void rules_append(PermRuleSet *to, const PermRuleSet *from) {
    for (int i = 0; i < from->n; i++) config_perm_add(to, from->v[i].text, PERM_SRC_RUNTIME);
}

/* exit 1 of these says "nothing found" or "they differ" */
static int exit_one_is_an_answer(const char *cmd) {
    static const char *const OK[] = { "grep", "egrep", "fgrep", "rg", "find", "diff", "cmp",
                                      "test", "[", NULL };
    ShellLine l;
    shell_split(cmd, &l);
    int ok = 0;
    if (!l.opaque && l.n) {
        const ShellCmd *last = &l.c[l.n - 1];
        size_t k = shell_skip_wrappers(last, 0);
        for (int i = 0; OK[i] && k < last->nw; i++) ok |= !strcmp(path_base(last->w[k].s), OK[i]);
    }
    shell_line_free(&l);
    return ok;
}

/* The rules for one call: the session's, then those of the skill in use. The
 * skill's deny always counts; its allow only where the session has no rule. */
static PermDecision decide(EngCtx *c, const char *name, const char *p, const char *input) {
    PermDecision pd = perm_evaluate_call(c->cfg, a_root(c), name, p ? p : "", input);
    if (pd == PERM_DENY || !c->rules) return pd;
    Config *t = xcalloc(1, sizeof *t);
    t->perm_deny = c->rules->deny;
    t->perm_allow = c->cfg->perm_allow;
    rules_append(&t->perm_allow, &c->rules->allow);
    PermDecision own = perm_evaluate_call(t, a_root(c), name, p ? p : "", input);
    free(t);
    return own == PERM_DENY || pd == PERM_NONE ? own : pd;
}

/* The call the model asked for. */
static PermDecision call_decision(EngCtx *c, const char *name, const char *p) {
    char *input = c->ops.input ? j_dump((JVal *)c->ops.input) : NULL;
    PermDecision pd = decide(c, name, p, input);
    free(input);
    return pd;
}

/* The model a skill names, as this provider knows it (malloc'd). NULL keeps
 * the session's: another provider's model cannot answer here. */
static char *skill_model(EngCtx *c, const char *spec, Sb *notes) {
    const char *mine = c->cfg->provider, *slash = strchr(spec, '/');
    const ProviderModel *pm = provider_catalog_find(spec);
    if (pm && !strcmp(pm->provider, mine)) return xstrdup(pm->model);
    static const char *const ALIASES[] = { "opus", "sonnet", "haiku", "fable", NULL };
    int alias = 0;
    for (int i = 0; ALIASES[i]; i++) alias |= !strcasecmp(spec, ALIASES[i]);
    size_t n = 0;
    const ProviderModel *all = provider_catalog(&n);
    for (size_t i = 0; alias && i < n; i++)
        if (!strcmp(all[i].provider, mine) && strcasestr(all[i].model, spec)) return xstrdup(all[i].model);
    if (slash && strlen(mine) == (size_t)(slash - spec) && !strncmp(spec, mine, strlen(mine)))
        return xstrdup(slash + 1);
    char prov[FDX_PROVIDER_ID_MAX] = "";
    if (slash) snprintf(prov, sizeof prov, "%.*s", (int)(slash - spec), spec);
    if (!pm && !alias && !(prov[0] && (auth_provider_valid(prov) || config_provider_find(c->cfg, prov))))
        return xstrdup(spec);           /* a model fdx does not know, as with /model */
    char *why = xstrdupf("model: %.80s is not one of %s, the model stays", spec, mine);
    note(notes, why);
    free(why);
    return NULL;
}

typedef struct { EngCtx *c; const Skill *sk; } SkillUse;

/* May !`cmd` of a skill run? There is nobody to ask while a skill is put
 * together: what would need a question is a no. Returns why not, or NULL. */
static const char *skill_command_refused(SkillUse *u, const char *cmd) {
    EngCtx *c = u->c;
    const char *root = a_root(c);
    if (!skill_trusted(c, u->sk))
        return "commands in a skill of this project need a trusted directory (fdx trust grant)";
    if (!(c->a->caps & cap_for_tool("run"))) return "this agent may not run commands";
    JVal *in = j_obj();
    j_obj_set(in, "command", j_str(cmd));
    char *input = j_dump(in);
    j_free(in);
    PermDecision pd = decide(c, "run", cmd, input);
    free(input);
    if (pd == PERM_DENY) return "a permission rule denies it";
    if (pd == PERM_ASK) return "a permission rule asks before it runs";
    if (perm_is_destructive(cmd)) return "it may be destructive";
    if (c->cfg->perm_block_reads && perm_may_read_outside(root, cmd))
        return "it may read files outside the project";
    int looks = perm_reads_unasked(c->cfg, root, cmd);
    if (agent_plan_mode(c->a) && !looks &&
        !(pd == PERM_ALLOW && perm_command_read_only(cmd)))
        return "plan mode only reads";
    if (pd == PERM_ALLOW || looks) return NULL;
    eng_lock(c->a);
    int bypass = c->a->mode == AGM_BYPASS && !c->cfg->perm_disable_bypass;
    eng_unlock(c->a);
    if (bypass) return NULL;
    if (perm_allows(c->cfg, PC_EXEC) && (c->cfg->perm_network || !perm_is_network(cmd))) return NULL;
    char *key = perm_remember_key("run", cmd);
    int always = mgr_always_allows(c->mgr, key);
    free(key);
    return always ? NULL : "no permission rule allows it; add one, or name it in the "
                           "skill's allowed-tools";
}

static char *skill_command(void *ud, const char *cmd, int run, char **err) {
    SkillUse *u = ud;
    EngCtx *c = u->c;
    if (c->cfg->skill_shell_off) return xstrdup("[shell command execution disabled by policy]");
    if (!run) {
        const char *why = skill_command_refused(u, cmd);
        if (!why) return xstrdup("");
        *err = xstrdupf("Shell command permission check failed for pattern \"%.300s\": %s", cmd, why);
        record_tool_call(c, "run", cmd, TI_DENIED, *err);
        return NULL;
    }
    eng_op(c, "Running a command of the skill");
    int code = 0;
    ToolResult tr = tool_run_command(a_root(c), cmd, 120, &c->a->cancel, &code);
    int ok = tr.ok || (code == 1 && exit_one_is_an_answer(cmd));
    record_tool_call(c, "run", cmd, ok ? TI_OK : TI_FAILED, tr.err ? tr.err : tr.out);
    char *out = NULL;
    if (ok) {
        size_t n = tr.out ? strlen(tr.out) : 0;
        while (n && (tr.out[n - 1] == '\n' || tr.out[n - 1] == '\r')) n--;
        out = xstrndup(tr.out ? tr.out : "", n);
    } else {
        *err = xstrdupf("Shell command failed for pattern \"%.300s\": %s\n%.2000s", cmd,
                        tr.err ? tr.err : "failed", tr.out ? tr.out : "");
    }
    tr_free(&tr);
    return out;
}

/* Put a skill together. Its permission rules hold from its own commands to the
 * end of the prompt; for a skill that runs in an agent of its own they go into
 * *item with the text, and hold there. NULL with *err when it did not work. */
static char *skill_open(EngCtx *c, const Skill *sk, const char *args, Sb *notes,
                        JVal **item, char **err) {
    TurnRules *own = xcalloc(1, sizeof *own), *before = c->rules;
    if (sk->problems) sb_addf(notes, "not supported, without effect: %s", sk->problems);
    if (skill_trusted(c, sk)) skill_rules(c, sk, &sk->allowed, "allowed-tools", &own->allow, notes);
    else if (sk->allowed.n) note(notes, "allowed-tools needs a trusted directory");
    skill_rules(c, sk, &sk->disallowed, "disallowed-tools", &own->deny, notes);

    c->rules = xcalloc(1, sizeof *c->rules);
    if (before) *c->rules = *before;
    rules_append(&c->rules->allow, &own->allow);
    rules_append(&c->rules->deny, &own->deny);

    SkillUse use = { c, sk };
    SkillVars vars = skill_vars(c);
    char *text = skills_render_run(sk, args, &vars, skill_command, &use, err);
    if (text && sk->fork) {
        *item = prompt_item(text, &own->allow, &c->rules->deny);
        char *model = sk->model ? skill_model(c, sk->model, notes) : NULL;
        if (model) j_obj_set(*item, "model", j_str(model));
        free(model);
    }
    free(own);
    if (!text || sk->fork) { free(c->rules); c->rules = before; }
    else free(before);
    return text;
}

/* Start the agent of a context: fork skill. Its name is put in nm; with *wait
 * its result (malloc'd) is returned. NULL otherwise; err says why it failed. */
static char *skill_fork(EngCtx *c, const Skill *sk, const JVal *item, int *wait,
                        char *nm, size_t n, char *err, size_t errn) {
    Engine *e = c->mgr->eng;
    nm[0] = err[0] = 0;
    if (!e) { snprintf(err, errn, "a skill with context: fork needs the execution engine"); return NULL; }
    *wait = !sk->background || c->cfg->print_mode;
    char *label = xstrdupf("skill %s", sk->name);
    int rc = engine_agent_spawn_item(e, c->a, item, perm_agent_role(sk->agent), label,
                                     nm, n, err, errn);
    free(label);
    if (rc != 0 || !*wait) return NULL;
    char op[96];
    snprintf(op, sizeof op, "Waiting for %s", nm);
    eng_op(c, op);
    Agent *child = mgr_by_name(c->mgr, nm);
    char *out = NULL;
    for (int going = 1; going && child;) {
        free(out);
        out = NULL;
        if (c->a->cancel) { engine_agent_stop(e, nm, err, errn); break; }
        if (engine_agent_wait(e, c->a, nm, 1000, &out, err, errn) != 0) break;
        eng_lock(child);
        going = child->status != AG_DONE && child->status != AG_FAILED && child->status != AG_STOPPED;
        eng_unlock(child);
    }
    return out;
}

/* The row of a skill in use. Its detail is the text the model got, from which
 * a restored session is told again (sagent_restore_model). */
static void skill_loaded_row(EngCtx *c, const Skill *sk, const char *text, const Sb *notes) {
    char *s = xstrdupf(SKILL_ROW "%s%s%.300s%s", sk->name, notes->len ? " (" : "",
                       notes->len ? notes->s : "", notes->len ? ")" : "");
    skill_row(c, s, text, ACT_DONE);
    free(s);
}

static void skill_started_row(EngCtx *c, const Skill *sk, const char *agent, const Sb *notes) {
    char *s = xstrdupf("Started %s for the skill %s%s%.300s%s", agent, sk->name,
                       notes->len ? " (" : "", notes->len ? notes->s : "", notes->len ? ")" : "");
    skill_row(c, s, NULL, ACT_DONE);
    free(s);
}

/* A skill of the project that brings permissions along: ask, unless a rule or
 * the person said so before. */
static int skill_agreed(EngCtx *c, const Skill *sk, const char *args, char **feedback) {
    if (sk->source != SKILL_SRC_PROJECT || !sk->allowed.n || !skill_trusted(c, sk) ||
        c->cfg->print_mode || decide(c, "Skill", args, args) != PERM_NONE) return 1;
    char *key = xstrdupf("Skill:%s", sk->name);
    int ok = mgr_always_allows(c->mgr, key);
    if (!ok) {
        Sb why; sb_init(&why);
        sb_add(&why, "This skill comes with the project. While it is used, these run without a question:");
        for (size_t i = 0; i < sk->allowed.n; i++) sb_addf(&why, "%s %s", i ? "," : "", sk->allowed.v[i]);
        ok = request_approval(c, "Skill", "Use skill", sk->name, why.s, NULL, 0, 0, key, feedback);
        sb_free(&why);
    }
    free(key);
    return ok;
}

/* The Skill tool. A skill's text comes back as the result. */
static int eng_skill_tool(EngCtx *c, const char *args, char **out, size_t *outlen, int *fail) {
    JVal *in = args && *args ? j_parse(args, strlen(args)) : NULL;
    const char *name = j_as_str(j_obj_get(in, "skill"), "");
    if (*name == '/') name++;
    const char *sargs = j_as_str(j_obj_get(in, "args"), "");
    char *said = NULL, *text = NULL, *feedback = NULL;
    Sb notes; sb_init(&notes);
    JVal *item = NULL;
    SkillSet set;
    skills_init(&set);
    skills_discover(&set, a_root(c));
    const Skill *sk = skills_find(&set, name);
    if (!sk) {
        said = xstrdupf("unknown skill '%.100s'", name);
    } else if (sk->no_model) {
        said = xstrdupf("Only the user can run the skill '%s' (disable-model-invocation). "
                        "When it is needed, ask them to type /%s.", sk->name, sk->name);
    } else if (!skill_agreed(c, sk, args, &feedback)) {
        said = xstrdupf("Operation denied by the user.%s%s", feedback ? " User feedback: " : "",
                        feedback ? feedback : "");
    } else {
        text = skill_open(c, sk, sargs, &notes, &item, &said);
    }
    free(feedback);
    if (text && sk->fork) {
        char nm[32], err[256];
        int wait = 0;
        free(text);
        text = skill_fork(c, sk, item, &wait, nm, sizeof nm, err, sizeof err);
        if (*nm) skill_started_row(c, sk, nm, &notes);
        if (*nm && !text)
            text = xstrdupf("The skill runs in the agent %s, in the background; use wait_agent "
                            "to collect its result.", nm);
        if (!text) said = xstrdup(*err ? err : "the skill's agent did not start");
    } else if (text) {
        skill_loaded_row(c, sk, text, &notes);
    }
    j_free(item);
    sb_free(&notes);
    skills_free(&set);
    j_free(in);                     /* name and sargs point into it */
    if (c->a->cancel) { free(text); free(said); return -2; }
    *fail = !text;
    *out = text ? text : said ? said : xstrdup("Skill failed");
    *outlen = strlen(*out);
    record_tool_call(c, "Skill", args ? args : "", text ? TI_OK : TI_FAILED,
                     text ? "skill loaded" : *out);
    if (text) return 0;
    note_fail(c, "Skill", args);
    return 0;
}

/* A queued item becomes the text of a prompt; NULL when there is nothing to
 * ask the model. */
static char *prompt_from_item(EngCtx *c, const char *json) {
    JVal *in = j_parse(json, strlen(json));
    const char *name = j_as_str(j_obj_get(in, "skill"), NULL);
    const char *model = j_as_str(j_obj_get(in, "model"), NULL);
    char *prompt = NULL;
    if (!name) {
        c->rules = xcalloc(1, sizeof *c->rules);
        for (int s = 0; s < 2; s++) {
            JVal *l = j_obj_get(in, s ? "deny" : "allow");
            for (size_t i = 0; i < j_arr_len(l); i++)
                config_perm_add(s ? &c->rules->deny : &c->rules->allow,
                                j_as_str(j_arr_get(l, i), ""), PERM_SRC_RUNTIME);
        }
        if (model) c->model = xstrdup(model);
        prompt = xstrdup(j_as_str(j_obj_get(in, "text"), ""));
        j_free(in);
        return prompt;
    }
    Sb notes; sb_init(&notes);
    char *text = NULL, *why = NULL;
    JVal *item = NULL;
    SkillSet set;
    skills_init(&set);
    skills_discover(&set, a_root(c));
    const Skill *sk = skills_find(&set, name);
    if (!sk) why = xstrdup("there is no such skill any more");
    else if (!sk->user_invocable) why = xstrdup("only the model can run it (user-invocable: false)");
    else text = skill_open(c, sk, j_as_str(j_obj_get(in, "args"), ""), &notes, &item, &why);
    if (text && sk->fork) {
        char nm[32], err[256];
        int wait = 0;
        free(text);
        text = skill_fork(c, sk, item, &wait, nm, sizeof nm, err, sizeof err);
        if (*nm) skill_started_row(c, sk, nm, &notes);
        if (text) {
            char *all = xstrdupf("The user ran the skill '%s'; an agent of its own worked on it. "
                                 "Tell the user what came out:\n\n%s", sk->name, text);
            free(text);
            text = all;
        } else if (*nm && !wait) {
            Agent *child = mgr_by_name(c->mgr, nm);
            if (child) { eng_lock(child); child->report_due = 2; eng_unlock(child); }
        } else if (!c->a->cancel) {
            why = xstrdup(*err ? err : "its agent did not start");
        }
    } else if (text) {
        if (sk->model) c->model = skill_model(c, sk->model, &notes);
        skill_loaded_row(c, sk, text, &notes);
    }
    if (why) {
        char *s = xstrdupf("The skill %.100s did not run", name);
        skill_row(c, s, why, ACT_FAIL);
        free(s);
        free(why);
    }
    const char *frame = j_as_str(j_obj_get(in, "frame"), "\x03"), *at = strchr(frame, 3);
    if (text) prompt = at ? xstrdupf("%.*s%s%s", (int)(at - frame), frame, text, at + 1) : xstrdup(text);
    free(text);
    j_free(item);
    sb_free(&notes);
    skills_free(&set);
    j_free(in);
    return prompt;
}

/* the terms of a prompt end with it */
static void turn_reset(EngCtx *c) {
    free(c->rules);
    c->rules = NULL;
    c->ops.model = NULL;
    free(c->model);
    c->model = NULL;
}

/* ---- the list of skills for the model ---- */

static int skill_path_on(const Agent *a, const Skill *sk) {
    char *line = xstrdupf("\n%s\n", sk->name);
    int on = a->skill_paths && strstr(a->skill_paths, line);
    free(line);
    return on;
}

static int skill_offered(void *ud, const Skill *sk) {
    EngCtx *c = ud;
    if (sk->paths.n && !skill_path_on(c->a, sk)) return 0;
    JVal *in = j_obj();
    j_obj_set(in, "skill", j_str(sk->name));
    char *args = j_dump(in);
    j_free(in);
    int denied = decide(c, "Skill", args, args) == PERM_DENY;
    free(args);
    return !denied;
}

static char *eng_skills(void *ud, long window, int start) {
    EngCtx *c = ud;
    if (start) {
        skills_free(&c->skills);
        skills_discover(&c->skills, a_root(c));
    } else if (!c->skills_new) {
        return NULL;
    }
    c->skills_new = 0;
    double part = c->cfg->skill_budget > 0 ? c->cfg->skill_budget : 0.01;
    size_t budget = (size_t)(part * 4 * (double)(window > 0 ? window : 200000));
    char *l = skills_listing(&c->skills, skill_offered, c,
                             c->cfg->skill_desc_max > 0 ? (size_t)c->cfg->skill_desc_max : 1536, budget);
    return l ? l : xstrdup("");
}

/* A file was read or changed: skills with paths: for it are offered from now on. */
static void skills_note_path(EngCtx *c, const char *tool, const char *p) {
    static const char *const FILES[] = { "read", "write", "create", "edit", "edit_once", "edit_all",
        "notebook.edit", "fs.read", "fs.write", "fs.create", "fs.edit", NULL };
    int is_file = 0;
    for (int i = 0; FILES[i]; i++) is_file |= !strcmp(tool, FILES[i]);
    if (!is_file || !p) return;
    const char *root = a_root(c);
    size_t n = strlen(root);
    if (!strncmp(p, root, n) && p[n] == '/') p += n + 1;
    for (size_t i = 0; i < c->skills.n; i++) {
        const Skill *sk = &c->skills.v[i];
        if (!sk->paths.n || skill_path_on(c->a, sk) || !skills_path_matches(sk, p)) continue;
        char *all = xstrdupf("%s%s\n", c->a->skill_paths ? c->a->skill_paths : "\n", sk->name);
        free(c->a->skill_paths);
        c->a->skill_paths = all;
        c->skills_new = 1;
    }
}

/* search tools leave out what a rule denies to read */
static int eng_hidden(void *ud, const char *rel) {
    EngCtx *c = ud;
    if (perm_read_denied(c->cfg, a_root(c), rel)) return 1;
    return c->rules && c->rules->deny.n && decide(c, "read", rel, NULL) == PERM_DENY;
}

/* One call that does not run: the model reads `said` (owned by the caller of
 * the tool afterwards), the conversation gets a line. */
static int call_refused(EngCtx *c, const char *name, const char *title, const char *p,
                        const char *note, char *said, char **out, size_t *outlen, int *fail) {
    Agent *a = c->a;
    *fail = 1;
    *out = said;
    *outlen = strlen(said);
    record_tool_call(c, name, p ? p : "", TI_DENIED, said);
    if (c->bucket.live || c->bucket.n) bucket_flush(c, (ActStatus)-1);
    char summary[512];
    snprintf(summary, sizeof summary, "Denied %s · %s%s", title, p ? p : "", note);
    eng_lock(a);
    Msg *m = conv_add_activity(&a->conv, summary, NULL, ACT_FAIL);
    eng_unlock(a);
    storage_note_activity(a, m);
    ev_post(EV_ACT, a->id);
    note_fail(c, name, p);
    return 0;
}

/* The user's note on "No" (owned) is the retry hint the model needs. */
static int user_refused(EngCtx *c, const char *name, const char *title, const char *p,
                        char *feedback, char **out, size_t *outlen, int *fail) {
    char *said = feedback && *feedback
        ? xstrdupf("Operation denied by the user. User feedback: %s", feedback)
        : xstrdup("Operation denied by the user.");
    free(feedback);
    return call_refused(c, name, title, p, "", said, out, outlen, fail);
}

static int rule_refused(EngCtx *c, const char *name, const char *title, const char *p,
                        char **out, size_t *outlen, int *fail) {
    return call_refused(c, name, title, p, " (permission rule)",
                        xstrdup("Operation denied by a permission rule."), out, outlen, fail);
}

/* An ask rule for a tool that has no gate of its own: 1 when the call may go on. */
static int rule_asks(EngCtx *c, const char *name, const char *title, const char *p,
                     char **feedback) {
    return request_approval(c, name, title, p ? p : "", "A permission rule asks before this tool runs.",
                            NULL, 0, 1, NULL, feedback);
}

static int eng_tool_inner(void *ud, const char *name, const char *p, const char *q,
                    const char *r, char **out, size_t *outlen, int *fail) {
    EngCtx *c = ud;
    Agent *a = c->a;
    *out = NULL; *outlen = 0; *fail = 0;

    if (a->cancel) return -2;
    PermClass cls; const char *verb, *title; int single;
    classify_tool(name, &cls, &verb, &title, &single);

    /* --- permission rules (deny -> ask -> allow, first match wins) ---
     * They come before anything a tool does: a deny always stops it, even in
     * bypass mode or when the TUI would auto-accept; ask forces a prompt;
     * allow skips it. With no matching rule the behaviour below applies. */
    PermDecision pd = call_decision(c, name, p);
    int outside = c->cfg->perm_block_reads && cls == PC_EXEC && strncmp(name, "git.", 4) &&
                  perm_may_read_outside(a_root(c), p);
    if (outside && pd != PERM_DENY) pd = PERM_ASK;      /* in every mode */

    /* tools that touch no file and need no approval of their own; the last two
     * are a prompt to the user themselves, which is what an ask rule wants */
    int planmode = agent_plan_mode(a);
    int todo = !strcmp(name, "todo.write"), skill = !strcmp(name, "Skill");
    int question = !strcmp(name, "AskUserQuestion");
    int plan = !strcmp(name, "ExitPlanMode");   /* outside plan mode it says so */
    if (todo || skill || question || plan) {
        if (pd == PERM_DENY) return rule_refused(c, name, title, p, out, outlen, fail);
        char *feedback = NULL;
        if (pd == PERM_ASK && (todo || skill) && !rule_asks(c, name, title, p, &feedback))
            return user_refused(c, name, title, p, feedback, out, outlen, fail);
        free(feedback);
        if (todo) return eng_todo_tool(c, p, out, outlen, fail);
        if (skill) return eng_skill_tool(c, p, out, outlen, fail);
        if (question) return eng_question_tool(c, p, out, outlen, fail);
        return eng_plan_tool(c, p, out, outlen, fail);
    }
    if (++c->tool_calls > c->cfg->max_iterations && !c->ops.max_turns) {
        *fail = 1;
        *out = xstrdup("max tool-call iterations reached");
        *outlen = strlen(*out);
        record_tool_call(c, name, p ? p : "", TI_FAILED, *out);
        note_fail(c, name, p);
        return 0;
    }

    /* --- plan mode gate: read-only until the plan is approved. Runs before
     * capability/always-allow/auto-approve so no configuration can bypass it.
     * Subagents inherit the mode, so the same check covers them. --- */
    int plan_read_only = 0;
    if (planmode) {
        /* the reference allows inspection commands in plan mode (ls runs,
         * touch is blocked); everything else keeps the read-only gate */
        plan_read_only = cls == PC_EXEC &&
                         (perm_command_read_only(p ? p : "") ||
                          (!strcmp(name, "run") && perm_reads_unasked(c->cfg, a_root(c), p)));
        int refuse = (cls == PC_WRITE || cls == PC_EXEC) && !plan_read_only;
        if (!refuse && is_mcp_tool(name) && !tool_known_read_only(name))
            refuse = 1;
        if (refuse)
            return plan_refuse(c, name, p, title, out, outlen, fail);
    }

    /* --- capability gate (PRD 6.2/6.3): denied outright, no approval --- */
    unsigned need = cap_for_tool(name);
    int destructive = (cls == PC_EXEC && perm_is_destructive(p ? p : "")) ||
                      (!strcmp(name, "delete")) ||
                      (!strncmp(name, "git.", 4) &&
                       (!strncmp(name, "git.reset", 9) || !strncmp(name, "git.checkout", 12)));
    if (!(a->caps & need)) {
        *fail = 1;
        char msg[256];
        snprintf(msg, sizeof msg,
                 "denied: agent '%s' (role %s) does not hold the required capability",
                 a->name, agent_role_str(a->role));
        *out = xstrdup(msg);
        *outlen = strlen(*out);
        record_tool_call(c, name, p ? p : "", TI_DENIED, msg);
        if (c->bucket.live || c->bucket.n) bucket_flush(c, (ActStatus)-1);
        char summary[512];
        snprintf(summary, sizeof summary, "Denied %s · %s (missing capability)", title, p ? p : "");
        eng_lock(a);
        Msg *m = conv_add_activity(&a->conv, summary, NULL, ACT_FAIL);
        eng_unlock(a);
        storage_note_activity(a, m);
        ev_post(EV_ACT, a->id);
        note_fail(c, name, p);
        return 0;
    }

    /* a move or copy writes to its second path */
    const char *target = p;
    if ((!strcmp(name, "fs.move") || !strcmp(name, "fs.copy")) && q && *q) {
        PermDecision to = call_decision(c, name, q);
        PermDecision from = eng_hidden(c, p) ? PERM_DENY : pd;
        if (from == PERM_DENY || to == PERM_DENY) pd = PERM_DENY;
        else if (from == PERM_ASK || to == PERM_ASK) pd = PERM_ASK;
        else if (from != to) pd = PERM_NONE;
        if (!perm_writes_protected(name, p, a_root(c))) target = q;
    }
    int guarded = perm_writes_protected(name, target, a_root(c));
    if (pd == PERM_DENY) return rule_refused(c, name, title, p, out, outlen, fail);
    if (c->cfg->perm_block_writes && cls == PC_WRITE &&
        (perm_is_settings_file(a_root(c), p) || perm_is_settings_file(a_root(c), q)))
        return call_refused(c, name, title, p, " (settings file)",
                            xstrdup("A settings file cannot be changed here: the settings block writes outside "
                                    "the project (permissions.blockWritesOutsideWorkingDirectories), and a "
                                    "settings file could lift that. Ask the user to edit it."),
                            out, outlen, fail);

    /* --- subagent delegation (PRD 3.2D): no filesystem target, handled by
     * the execution engine; permissions are inherited by the child --- */
    if (!strcmp(name, "spawn_agent") || !strcmp(name, "wait_agent") ||
        !strcmp(name, "stop_agent")) {
        char *feedback = NULL;
        if (pd == PERM_ASK && !rule_asks(c, name, title, p, &feedback))
            return user_refused(c, name, title, p, feedback, out, outlen, fail);
        free(feedback);
        return eng_subagent_tool(c, name, p, q, r, out, outlen, fail);
    }

    /* --- permission gate (PRD section 14 / 6.3) ---
     * Combined policies: writes inside the agent's own isolated workspace
     * are automatic ("Write: automatic within workspace"); allowlisted
     * validation commands (detected build/test runners, no arbitrary shell)
     * run automatically; everything else follows the configured policy;
     * destructive operations always require explicit approval. */
    /* enter the gate for every class that needs it: main's class policy,
     * plus any explicit permission rule (ask must prompt, allow may skip) */
    int is_web = !strcmp(name, "web.fetch") || !strcmp(name, "web.search");
    if (cls == PC_EXEC || cls == PC_WRITE || is_web ||
        pd == PERM_ASK || pd == PERM_ALLOW || !perm_allows(c->cfg, cls)) {
        /* autonomous-with-guardrails applies inside a worker's OWN isolated
         * workspace only (PRD 6.3 example: "Write: automatic within
         * workspace"; local git ops on its own branch). The primary agent
         * working on the shared project keeps the existing defaults. */
        int in_own_workspace = (a->root && a->root[0]);
        /* network access is a sandbox boundary: without an explicit allow
         * rule (or [permissions] network = true) it prompts even when
         * commands are otherwise auto-approved */
        int network = !c->cfg->perm_network &&
                      (is_web || (cls == PC_EXEC && perm_is_network(p ? p : "")));
        int allowlisted = in_own_workspace && !destructive && !network &&
                          (!strcmp(name, "test.run") || !strcmp(name, "build.run") ||
                           !strcmp(name, "lint.run") || !strcmp(name, "format.run") ||
                           !strcmp(name, "diagnostics.collect") ||
                           !strncmp(name, "git.", 4));
        char *remember_key = perm_remember_key(name, p);
        int allowed = (in_own_workspace && cls == PC_WRITE && !destructive) ||
                      allowlisted ||
                      (plan_read_only && !destructive && !network &&
                       perm_command_inside(p ? p : "", a_root(c))) ||
                      (!destructive && !network && perm_allows(c->cfg, cls));
        /* a command that only looks at the project is like the read tools */
        if (!allowed && !strcmp(name, "run") && perm_reads_unasked(c->cfg, a_root(c), p)) allowed = 1;
        if (pd == PERM_ALLOW && !destructive) allowed = 1;
        if (pd == PERM_ASK || guarded) allowed = 0;
        int always_ok = mgr_always_allows(c->mgr, remember_key);
        if (pd == PERM_ASK) always_ok = 0;   /* ask always prompts */
        if (!allowed && !always_ok) {
            char mcp_title[192];
            if (is_mcp_tool(name)) {
                const char *srv = name + 5;
                const char *sep = strstr(srv, "__");
                snprintf(mcp_title, sizeof mcp_title, "MCP tool · %.*s · %s",
                         sep ? (int)(sep - srv) : (int)strlen(srv), srv,
                         sep ? sep + 2 : srv);
                title = mcp_title;
            }
            Sb reason; sb_init(&reason);
            if (is_web) {
                sb_addf(&reason, "The agent wants to fetch %s over the network.",
                        p && *p ? p : "a URL");
            } else if (is_mcp_tool(name)) {
                sb_addf(&reason, "The agent wants to call this MCP tool with the "
                                 "arguments below. Approve once, remember it, or deny "
                                 "with a note.");
            } else if (cls == PC_EXEC) {
                if (destructive) {
                    const char *why = perm_destructive_reason(p);
                    sb_addf(&reason, "%s", why ? why : "This command may be destructive.");
                } else if (network) {
                    sb_addf(&reason, "The agent wants to access the network. "
                                     "Approve once, add an allow rule, or set "
                                     "[permissions] network = true.");
                } else if (outside) {
                    sb_add(&reason, "This command may read files outside the project "
                                    "(permissions.blockReadsOutsideWorkingDirectories).");
                } else {
                    sb_addf(&reason, "The agent wants to run this command in the project directory.");
                }
            } else {
                sb_addf(&reason, "The agent wants to %s %s%s.",
                        cls == PC_READ ? "inspect" :
                        !strcmp(name, "create") ? "create" :
                        !strcmp(name, "delete") ? "delete" : "modify",
                        cls == PC_READ ? "" : "the file ", target);
                if (target != p) sb_addf(&reason, " Its content comes from %s.", p);
                if (guarded) sb_add(&reason, " Other programs run or trust what is in it.");
            }
            /* Show the pending change itself, like the reference: content
             * for a create/write, removed and added lines for an edit. */
            char *preview = NULL;
            if (is_mcp_tool(name)) {
                preview = mcp_preview_args(p, 512);
            } else if (cls == PC_WRITE) {
                if (!strcmp(name, "write") || !strcmp(name, "create") ||
                    !strcmp(name, "fs.write") || !strcmp(name, "fs.create"))
                    preview = perm_approval_preview(NULL, q);
                else if (!strcmp(name, "edit") || !strcmp(name, "fs.edit") ||
                         !strcmp(name, "edit_once") || !strcmp(name, "edit_all"))
                    preview = perm_approval_preview(q, r);
                else if (!strcmp(name, "notebook.edit"))
                    preview = notebook_preview(q);
            }
            char *feedback = NULL;
            int ok = request_approval(c, name, title, target, reason.s, preview,
                                      destructive, pd == PERM_ASK, remember_key, &feedback);
            free(preview);
            free(remember_key);
            remember_key = NULL;
            sb_free(&reason);
            if (!ok) return user_refused(c, name, title, p, feedback, out, outlen, fail);
            free(feedback);
        }
        free(remember_key);
    }

    /* --- activity bookkeeping --- */
    if (single) {
        if (c->bucket.live || c->bucket.n) bucket_flush(c, (ActStatus)-1);
        Sb s; sb_init(&s);
        sb_addf(&s, "Running `%s`", p);
        eng_lock(a);
        Msg *live = conv_add_activity(&a->conv, s.s, a->op, ACT_RUNNING);
        eng_unlock(a);
        free(s.s);
        ev_post(EV_ACT, a->id);
        snprintf(c->bucket.verb, sizeof c->bucket.verb, "%s", verb);
        c->bucket.live = live;
        c->bucket.n = 0;
    } else {
        if (c->bucket.n && strcmp(c->bucket.verb, verb) != 0)
            bucket_flush(c, (ActStatus)-1);
        snprintf(c->bucket.verb, sizeof c->bucket.verb, "%s", verb);
        bucket_ensure_live(c);
    }

    /* --- capture "before" state for change tracking --- */
    const char *root = a_root(c);
    char *before = NULL; size_t before_len = 0;
    int is_write = (cls == PC_WRITE);
    if (is_write && p) {
        char *abs = NULL;
        if (tools_validate_path(root, p, &abs) == 0 && fs_exists(abs))
            fs_read_file(abs, &before, &before_len);
        free(abs);
    }

    /* --- execute --- */
    ProcMgr *pm = a->mgr->eng ? engine_procmgr(a->mgr->eng) : NULL;
    ToolResult tr = { 0 };
    tools_set_hidden(c->cfg->perm_deny.n || (c->rules && c->rules->deny.n) ? eng_hidden : NULL, c);
    if (!strcmp(name, "list")) tr = tool_list_dir(root, p);
    else if (!strcmp(name, "read")) tr = tool_read_file(root, p);
    else if (!strcmp(name, "search")) tr = tool_search_content(root, p, NULL);
    else if (!strcmp(name, "git")) tr = tool_git(root, p);
    else if (!strcmp(name, "web.fetch")) tr = tool_web_fetch(p);
    else if (!strcmp(name, "web.search")) tr = tool_web_search(c->cfg->web_search_url, p, c->cfg->web_search_allow, c->cfg->web_search_deny);
    else if (!strcmp(name, "local_fdx_session")) {
        int f = 0;
        size_t len = 0;
        eng_session_tool(c, p, &tr.out, &len, &f);
        tr.ok = !f;
        tr.code = 0;
    }
    else if (!strcmp(name, "remote_fdx_session")) {
        int f = 0;
        size_t len = 0;
        eng_session_tool(c, p, &tr.out, &len, &f);
        tr.ok = !f;
        tr.code = 0;
    }
    else if (!strcmp(name, "write")) tr = tool_write_file(root, p, q ? q : "");
    else if (!strcmp(name, "create")) tr = tool_create_file(root, p, q ? q : "");
    else if (!strcmp(name, "edit")) tr = tool_edit_file(root, p, q ? q : "", r ? r : "");
    else if (!strcmp(name, "edit_once")) tr = tool_edit_file_once(root, p, q ? q : "", r ? r : "");
    else if (!strcmp(name, "edit_all")) tr = tool_edit_file_all(root, p, q ? q : "", r ? r : "");
    else if (!strcmp(name, "notebook.edit")) tr = notebook_tool(root, p, q);
    else if (!strcmp(name, "delete")) tr = tool_delete_file(root, p);
    else if (!strcmp(name, "run")) {
        int tmo = q && *q ? atoi(q) / 1000 : 60;   /* Bash timeout is in ms */
        if (tmo < 1) tmo = 1;
        if (tmo > 600) tmo = 600;
        tr = tool_run_command(root, p, tmo, &a->cancel, NULL);
    }
    else if (!strcmp(name, "glob")) {
        JVal *args = p ? j_parse(p, strlen(p)) : NULL;
        if (args && args->t == J_OBJ)
            tr = tool_glob(root, j_as_str(j_obj_get(args, "pattern"), ""),
                           j_as_str(j_obj_get(args, "path"), NULL));
        else
            tr = tool_glob(root, p, q);
        j_free(args);
    }
    else if (!strcmp(name, "grep")) {
        JVal *args = p ? j_parse(p, strlen(p)) : NULL;
        if (args && args->t == J_OBJ) {
            GrepOpts o;
            memset(&o, 0, sizeof o);
            o.path = j_as_str(j_obj_get(args, "path"), NULL);
            o.glob = j_as_str(j_obj_get(args, "glob"), NULL);
            o.case_insensitive = j_as_bool(j_obj_get(args, "-i"), 0);
            const char *mode = j_as_str(j_obj_get(args, "output_mode"), "content");
            o.mode = !strcmp(mode, "files_with_matches") ? 1
                   : !strcmp(mode, "count") ? 2 : 0;
            o.line_numbers = j_obj_get(args, "-n")
                            ? (j_as_bool(j_obj_get(args, "-n"), 1) ? 1 : 0) : -1;
            o.head_limit = (int)j_as_long(j_obj_get(args, "head_limit"), 0);
            tr = tool_grep(root, j_as_str(j_obj_get(args, "pattern"), ""), &o, NULL);
        } else {
            tr = tool_grep(root, p, NULL, NULL);
        }
        j_free(args);
    }
    /* canonical engine tools (PRD 5.2/5.4/5.5/5.6/5.3) */
    else if (!strcmp(name, "fs.move")) tr = tool_move_file(root, p, q);
    else if (!strcmp(name, "fs.copy")) tr = tool_copy_file(root, p, q);
    else if (!strcmp(name, "fs.stat")) tr = tool_stat_file(root, p);
    else if (!strcmp(name, "fs.patch")) tr = tool_patch_file(root, p, q ? q : "[]");
    else if (!strcmp(name, "fs.diff")) tr = tool_diff_file(root, p, q ? q : "");
    else if (!strcmp(name, "fs.write")) tr = tool_write_file(root, p, q ? q : "");
    else if (!strcmp(name, "fs.create")) tr = tool_create_file(root, p, q ? q : "");
    else if (!strcmp(name, "fs.edit")) tr = tool_edit_file(root, p, q ? q : "", r ? r : "");
    else if (!strcmp(name, "fs.delete")) tr = tool_delete_file(root, p);
    else if (!strcmp(name, "fs.read")) tr = tool_read_file(root, p);
    else if (!strcmp(name, "fs.list")) tr = tool_list_dir(root, p);
    else if (!strcmp(name, "fs.search")) tr = tool_search_content(root, p, NULL);
    else if (!strcmp(name, "test.run")) tr = tool_test_run(root, &a->cancel, NULL);
    else if (!strcmp(name, "test.discover")) tr = tool_test_discover(root);
    else if (!strcmp(name, "build.run")) tr = tool_build_run(root, &a->cancel, NULL);
    else if (!strcmp(name, "lint.run"))
        tr = tool_run_command(root, "make lint 2>/dev/null || npm run lint --if-present", 120, &a->cancel, NULL);
    else if (!strcmp(name, "format.run"))
        tr = tool_run_command(root, "make fmt 2>/dev/null || npm run format --if-present", 120, &a->cancel, NULL);
    else if (!strcmp(name, "diagnostics.collect")) {
        char report[1024];
        tr = tool_diagnostics_collect(root, report, sizeof report);
    }
    else if (!strcmp(name, "ci.symbols")) tr = ci_symbols(root, p);
    else if (!strcmp(name, "ci.definition")) tr = ci_definition(root, p);
    else if (!strcmp(name, "ci.references")) tr = ci_references(root, p);
    else if (!strcmp(name, "terminal.start")) {
        if (!pm) tr = tr_err("terminal tools require the execution engine");
        else {
            char err[256];
            int id = pm_start(pm, root, p ? p : "", a->name, err, sizeof err);
            if (id >= 0) {
                char buf[32];
                snprintf(buf, sizeof buf, "proc-%d", id);
                tr = tr_ok(xstrdup(buf));
            } else tr = tr_err("%s", err);
        }
    }
    else if (!strcmp(name, "terminal.read")) {
        if (!pm || strncmp(p, "proc-", 5) != 0) tr = tr_err("terminal.read needs a proc id");
        else {
            char buf[4096];
            size_t n = pm_output(pm, atoi(p + 5), buf, sizeof buf);
            tr = tr_ok(xstrndup(buf, n));
        }
    }
    else if (!strcmp(name, "terminal.write")) {
        if (!pm || strncmp(p, "proc-", 5) != 0) tr = tr_err("terminal.write needs a proc id");
        else tr = pm_write_input(pm, atoi(p + 5), q ? q : "") == 0 ? tr_ok(NULL) : tr_err("write failed");
    }
    else if (!strcmp(name, "terminal.signal")) {
        if (!pm || strncmp(p, "proc-", 5) != 0) tr = tr_err("terminal.signal needs a proc id");
        else tr = pm_signal(pm, atoi(p + 5), q ? atoi(q) : SIGTERM) == 0 ? tr_ok(NULL) : tr_err("signal failed");
    }
    else if (!strcmp(name, "terminal.stop")) {
        if (!pm || strncmp(p, "proc-", 5) != 0) tr = tr_err("terminal.stop needs a proc id");
        else tr = pm_stop(pm, atoi(p + 5)) == 0 ? tr_ok(NULL) : tr_err("stop failed");
    }
    else if (!strcmp(name, "terminal.list")) {
        if (!pm) tr = tr_err("terminal tools require the execution engine");
        else {
            JVal *arr = pm_list_json(pm);
            char *json = j_dump(arr);
            j_free(arr);
            tr = tr_ok(json);
        }
    }
    else if (!strcmp(name, "git.status") || !strcmp(name, "git.diff") ||
             !strcmp(name, "git.log") || !strcmp(name, "git.branch") ||
             !strcmp(name, "git.worktree"))
        tr = tool_git_ext(root, name + 4, p);
    else if (!strncmp(name, "git.", 4))
        tr = tool_git_ext(root, name + 4, p);
    else if (!strncmp(name, "mcp__", 5)) {
        Engine *eng = a->mgr ? a->mgr->eng : NULL;
        if (!eng || !eng->mcp_call) tr = tr_err("MCP is not available in this session");
        else {
            char *mout = NULL;
            char merr[256] = "";
            int mrc = eng->mcp_call(eng->mcp_ud, name, p ? p : "{}", &a->cancel,
                                    &mout, merr, sizeof merr);
            if (mrc == 0) {
                tr = tr_ok(mout);          /* takes ownership */
            } else {
                tr = tr_err("%s", merr[0] ? merr : "MCP call failed");
                /* merr is short: give the model the tool's whole error text */
                if (mout && *mout) { free(tr.err); tr.err = mout; }
                else free(mout);
            }
        }
    }
    else tr = tr_err("unknown tool '%s'", name);
    tools_set_hidden(NULL, NULL);

    if (a->cancel) {
        record_tool_call(c, name, p ? p : "", TI_CANCELLED, "cancelled");
        tr_free(&tr);
        free(before);
        if (c->bucket.live || c->bucket.n) bucket_flush(c, (ActStatus)-1);
        return -2;
    }

    /* --- change tracking (PRD section 15) --- */
    if (is_write && tr.ok) {
        char *after = NULL; size_t after_len = 0;
        if (strcmp(name, "delete") != 0 && strcmp(name, "fs.delete") != 0 && p) {
            char *abs = NULL;
            if (tools_validate_path(root, p, &abs) == 0 && fs_exists(abs))
                fs_read_file(abs, &after, &after_len);
            free(abs);
        }
        eng_lock(a);
        agent_changes_add(a, p, before, before_len, after, after_len);
        eng_unlock(a);
        /* Show what changed inline: numbered content for a whole-file write,
         * a red/green diff for edits and deletes. */
        char *preview = NULL;
        ActDetailKind preview_kind = ACT_DETAIL_TEXT;
        /* Prefer the file on disk; fall back to the tool arguments when the
         * target lives outside the readable root. */
        const char *new_content = after ? after
            : preview_is_content_tool(name) ? q : r;
        if (preview_is_content_tool(name)) {
            if (new_content) preview = preview_numbered(new_content);
        } else {
            preview = preview_diff(before ? before : q, new_content, p);
            preview_kind = ACT_DETAIL_DIFF;
        }
        if (preview) bucket_set_detail(&c->bucket, preview, preview_kind);
        free(after);
        ev_post(EV_CHANGES, a->id);
    }
    free(before);

    log_msg(LOG_DEBUG, "tool %s by %s ok=%d%s%s", name, a->name, tr.ok ? 1 : 0,
            tr.err ? " err=" : "", tr.err ? tr.err : "");
    /* --- audit + stuck detection (PRD 5.1/10.4) --- */
    record_tool_call(c, name, p ? p : "",
                     tr.ok ? TI_OK : TI_FAILED,
                     tr.err ? tr.err : (tr.out ? tr.out : ""));
    if (!tr.ok) note_fail(c, name, p);
    else {
        eng_lock(a);
        a->stuck_count = 0;
        a->last_fail_sig[0] = 0;
        eng_unlock(a);
    }

    /* --- record activity --- */
    /* Background terminal tools are long-lived resources, not one-shot
     * commands: show what was started, what it printed and whether it was
     * stopped instead of leaving the request status as the row's detail. */
    char *term_detail = terminal_activity_detail(name, p, q, tr.out, tr.ok);
    bucket_add_expanded(&c->bucket,
                        tool_transcript_detail(name, p, q, r, tr.out, tr.ok));

    if (tr.ok) {
        if (single) {
            Sb s; sb_init(&s);
            if (!strncmp(name, "terminal.", 9)) {
                if (!strcmp(name, "terminal.start")) sb_addf(&s, "Started terminal `%s`", p ? p : "");
                else if (!strcmp(name, "terminal.read")) sb_addf(&s, "Read terminal %s", p ? p : "");
                else if (!strcmp(name, "terminal.stop")) sb_addf(&s, "Stopped terminal %s", p ? p : "");
                else if (!strcmp(name, "terminal.signal")) sb_addf(&s, "Signalled terminal %s", p ? p : "");
                else if (!strcmp(name, "terminal.write")) sb_addf(&s, "Wrote to terminal %s", p ? p : "");
                else if (!strcmp(name, "terminal.list")) sb_add(&s, "Listed terminal processes");
                else sb_addf(&s, "%s %s", verb, p ? p : "");
            } else if (tr.code > 0) sb_addf(&s, "Ran `%s` · exit %d", p, tr.code);
            else sb_addf(&s, "Ran `%s`", p);
            eng_lock(a);
            if (c->bucket.live) {
                conv_set_activity(c->bucket.live, s.s, term_detail, ACT_DONE);
                conv_set_activity_expanded(c->bucket.live, c->bucket.expanded);
            }
            eng_unlock(a);
            storage_note_activity(a, c->bucket.live);
            free(s.s);
            ev_post(EV_ACT, a->id);
            /* bucket_flush also completes the row; hand it the detail so a
             * NULL completion does not clear what we just set. */
            if (term_detail) {
                free(c->bucket.detail);
                c->bucket.detail = term_detail;
                c->bucket.detail_kind = ACT_DETAIL_TEXT;
                term_detail = NULL;
            }
            bucket_flush(c, (ActStatus)-1);
        } else {
            if (c->bucket.n == c->bucket.cap) {
                c->bucket.cap = c->bucket.cap ? c->bucket.cap * 2 : 4;
                c->bucket.targets = xrealloc(c->bucket.targets, c->bucket.cap * sizeof *c->bucket.targets);
            }
            c->bucket.targets[c->bucket.n++] = xstrdup(p);
            char *summary = bucket_summary(c);
            eng_lock(a);
            if (c->bucket.live) {
                conv_set_activity(c->bucket.live, summary, c->bucket.detail, ACT_RUNNING);
                if (c->bucket.detail)
                    conv_set_activity_kind(c->bucket.live, c->bucket.detail_kind);
                conv_set_activity_expanded(c->bucket.live, c->bucket.expanded);
            }
            eng_unlock(a);
            free(summary);
            ev_post(EV_ACT, a->id);
        }
    } else if (cls == PC_READ && c->bucket.live) {
        /* One consolidated row for a read batch, even when one read fails:
         * the reference shows `Read 2 files · 1 failed`, not two rows. */
        if (c->bucket.n == c->bucket.cap) {
            c->bucket.cap = c->bucket.cap ? c->bucket.cap * 2 : 4;
            c->bucket.targets = xrealloc(c->bucket.targets, c->bucket.cap * sizeof *c->bucket.targets);
        }
        c->bucket.targets[c->bucket.n++] = xstrdup(p ? p : "");
        c->bucket.fail = 1;
        c->bucket.fail_count++;
        free(c->bucket.fail_note);
        char note[32];
        snprintf(note, sizeof note, "%d failed", c->bucket.fail_count);
        c->bucket.fail_note = xstrdup(note);
        char *summary = bucket_summary(c);
        Sb d; sb_init(&d);
        if (tr.err) sb_addf(&d, "Error: %s\n", tr.err);
        if (tr.out && tr.out[0]) sb_add(&d, tr.out);
        if (d.len > ACT_PREVIEW_MAX_BYTES) { d.len = ACT_PREVIEW_MAX_BYTES; d.s[d.len] = 0; }
        /* Keep the error on the bucket: the completion flush would otherwise
         * clear a detail that only lived on the live row. */
        if (d.len) bucket_set_detail(&c->bucket, xstrdup(d.s), ACT_DETAIL_TEXT);
        eng_lock(a);
        conv_set_activity(c->bucket.live, summary, d.len ? d.s : NULL, ACT_RUNNING);
        eng_unlock(a);
        sb_free(&d);
        free(summary);
        ev_post(EV_ACT, a->id);
    } else {
        Sb s; sb_init(&s);
        sb_addf(&s, "%s %s", verb, p);
        if (tr.err) sb_addf(&s, " · %s", tr.err);
        /* Keep the failure output visible, like the reference's
         * "Error: Exit code N" block: the reason first, then what the
         * command printed, bounded. It used to be dropped here, so a failed
         * command showed a red row with no explanation anywhere. */
        Sb d; sb_init(&d);
        if (tr.err) sb_addf(&d, "Error: %s\n", tr.err);
        if (tr.out && tr.out[0]) sb_add(&d, tr.out);
        if (d.len > ACT_PREVIEW_MAX_BYTES) {
            d.len = ACT_PREVIEW_MAX_BYTES;
            d.s[d.len] = 0;
        }
        const char *detail = d.len ? d.s : NULL;
        eng_lock(a);
        if (c->bucket.live) {
            conv_set_activity(c->bucket.live, s.s, detail, ACT_FAIL);
        } else {
            Msg *m = conv_add_activity(&a->conv, s.s, detail, ACT_FAIL);
            eng_unlock(a);
            storage_note_activity(a, m);
            ev_post(EV_ACT, a->id);
            eng_lock(a);
        }
        eng_unlock(a);
        sb_free(&d);
        free(s.s);
        ev_post(EV_ACT, a->id);
        bucket_reset(c);
    }
    free(term_detail);

    /* hand output to provider (ownership of *out transfers to caller) */
    if (tr.out && !tr.ok && tr.err) {
        /* keep the reason ("exit 2", "command timed out") next to the output */
        Sb s; sb_init(&s);
        sb_add(&s, tr.out);
        if (s.len && s.s[s.len - 1] != '\n') sb_addch(&s, '\n');
        sb_addf(&s, "(%s)", tr.err);
        *out = s.s;
        *outlen = s.len;
    } else if (tr.out) {
        *out = tr.out;
        *outlen = strlen(tr.out);
        tr.out = NULL;
    } else if (!tr.ok && tr.err) {
        *out = xstrdup(tr.err);
        *outlen = strlen(*out);
    }
    *fail = !tr.ok;
    tr_free(&tr);
    return 0;
}

/* ---- user-configurable lifecycle hooks (Claude Code parity) ---- */

static const char *hook_session_id(EngCtx *c) {
    return (c->mgr && c->mgr->eng) ? c->mgr->eng->session_id : "";
}

static void input_set(JVal *o, const char *key, const char *val) {
    if (val) j_obj_set(o, key, j_str(val));
}

/* tool_input object in the Claude Code payload style: tool-specific keys
 * (command / file_path / content / old_string / new_string / ...). */
static char *tool_input_json(const char *name, const char *p, const char *q,
                             const char *r) {
    /* Glob/Grep already receive their full argument object as JSON. */
    if ((!strcmp(name, "glob") || !strcmp(name, "grep")) && p && *p)
        return xstrdup(p);
    if (!strcmp(name, "notebook.edit") && q && *q) return xstrdup(q);
    if ((!strcmp(name, "todo.write") || !strcmp(name, "Skill") || !strcmp(name, "AskUserQuestion") ||
         !strcmp(name, "ExitPlanMode")) && p && *p) return xstrdup(p);
    JVal *in = j_obj();
    if (!strcmp(name, "run") || !strcmp(name, "test.run") ||
        !strcmp(name, "build.run") || !strcmp(name, "lint.run") ||
        !strcmp(name, "format.run") || !strcmp(name, "diagnostics.collect") ||
        !strncmp(name, "git", 3) || !strncmp(name, "terminal.", 9)) {
        input_set(in, "command", p);
    } else if (!strcmp(name, "read") || !strcmp(name, "fs.read") ||
               !strcmp(name, "fs.stat") || !strcmp(name, "list") ||
               !strcmp(name, "fs.list")) {
        input_set(in, "file_path", p);
    } else if (!strcmp(name, "search") || !strcmp(name, "fs.search")) {
        input_set(in, "pattern", p);
    } else if (!strcmp(name, "write") || !strcmp(name, "create") ||
               !strcmp(name, "fs.write") || !strcmp(name, "fs.create")) {
        input_set(in, "file_path", p);
        input_set(in, "content", q);
    } else if (!strcmp(name, "edit") || !strcmp(name, "fs.edit") ||
               !strcmp(name, "edit_once") || !strcmp(name, "edit_all")) {
        input_set(in, "file_path", p);
        input_set(in, "old_string", q);
        input_set(in, "new_string", r);
    } else if (!strcmp(name, "fs.patch")) {
        input_set(in, "file_path", p);
        input_set(in, "patch", q);
    } else if (!strcmp(name, "fs.diff")) {
        input_set(in, "file_path", p);
        input_set(in, "other", q);
    } else if (!strcmp(name, "fs.move") || !strcmp(name, "fs.copy")) {
        input_set(in, "source", p);
        input_set(in, "destination", q);
    } else if (!strcmp(name, "delete") || !strcmp(name, "fs.delete")) {
        input_set(in, "file_path", p);
    } else if (!strcmp(name, "spawn_agent")) {
        input_set(in, "prompt", p);
        input_set(in, "role", q);
        input_set(in, "label", r);
    } else if (!strcmp(name, "wait_agent")) {
        input_set(in, "agent", p);
        input_set(in, "timeout", q);
    } else if (!strcmp(name, "stop_agent")) {
        input_set(in, "agent", p);
    } else {
        input_set(in, "arg", p);
        input_set(in, "arg2", q);
        input_set(in, "arg3", r);
    }
    char *dump = j_dump(in);
    j_free(in);
    return dump;
}

/* hook stdout/stderr/exit code in the transcript, like Claude Code */
static void hook_activity(EngCtx *c, const char *label, const HookOutcome *ho) {
    if (!ho || (!ho->ran && !ho->untrusted)) return;
    Sb s; sb_init(&s);
    if (ho->blocked) sb_addf(&s, "%s hook blocked", label);
    else if (ho->timed_out) sb_addf(&s, "%s hook timed out", label);
    else if (ho->warned) sb_addf(&s, "%s hook failed", label);
    else sb_addf(&s, "%s hook ran", label);
    if (ho->exit_code) sb_addf(&s, " · exit %d", ho->exit_code);
    if (ho->untrusted) sb_addf(&s, " · %d untrusted skipped", ho->untrusted);
    Sb d; sb_init(&d);
    if (ho->stdout_text && ho->stdout_text[0]) sb_add(&d, ho->stdout_text);
    if (ho->stderr_text && ho->stderr_text[0]) {
        if (d.len) sb_addch(&d, '\n');
        sb_add(&d, ho->stderr_text);
    }
    eng_lock(c->a);
    Msg *m = conv_add_activity(&c->a->conv, s.s, d.len ? d.s : NULL,
                              (ho->blocked || ho->warned) ? ACT_FAIL : ACT_DONE);
    eng_unlock(c->a);
    storage_note_activity(c->a, m);
    ev_post(EV_ACT, c->a->id);
    sb_free(&s);
    sb_free(&d);
}

/* SessionStart hooks, before the first prompt of the session's own agent.
 * Their context goes to the model in front of that prompt, not into the
 * visible conversation. Takes and returns an owned prompt. */
static char *session_start(EngCtx *c, char *prompt) {
    Engine *e = c->mgr->eng;
    if (!e || !e->start_source || c->mgr->n == 0 || c->mgr->a[0] != c->a) return prompt;
    const char *source = e->start_source;
    e->start_source = NULL;
    if (!c->cfg) return prompt;
    HookOutcome o;
    char *ctx = hooks_session_start(&c->cfg->hooks, source, c->ops.root,
                                    hook_session_id(c), &o);
    hook_activity(c, "SessionStart", &o);
    hooks_outcome_free(&o);
    if (!ctx) return prompt;
    Sb full; sb_init(&full);
    sb_addf(&full, "<session-start-hook>\n%s\n</session-start-hook>\n\n", ctx);
    sb_add(&full, prompt);
    free(ctx);
    free(prompt);
    return full.s;
}

/* PreToolUse/PostToolUse wrapper around the tool execution path. */
static int eng_tool(void *ud, const char *name, const char *p, const char *q,
                    const char *r, char **out, size_t *outlen, int *fail) {
    EngCtx *c = ud;
    const char *hook_name = hooks_tool_name(name);
    const char *sid = hook_session_id(c);
    const char *root = a_root(c);
    char *input = tool_input_json(name, p, q, r);

    if (c->cfg && hooks_configured(&c->cfg->hooks, HOOK_PRE_TOOL_USE)) {
        HookOutcome pre;
        hooks_run(&c->cfg->hooks, HOOK_PRE_TOOL_USE, hook_name, input, NULL, 0,
                  root, sid, "", &pre);
        hook_activity(c, "PreToolUse", &pre);
        if (pre.blocked) {
            *fail = 1;
            *out = xstrdup(pre.stderr_text && pre.stderr_text[0]
                           ? pre.stderr_text : "Blocked by PreToolUse hook.");
            *outlen = strlen(*out);
            record_tool_call(c, name, p ? p : "", TI_DENIED, *out);
            hooks_outcome_free(&pre);
            free(input);
            return 0;
        }
        hooks_outcome_free(&pre);
    }

    int rc = eng_tool_inner(ud, name, p, q, r, out, outlen, fail);
    if (rc == 0 && !*fail) skills_note_path(c, name, p);

    if (rc != -2 && c->cfg && hooks_configured(&c->cfg->hooks, HOOK_POST_TOOL_USE)) {
        HookOutcome post;
        hooks_run(&c->cfg->hooks, HOOK_POST_TOOL_USE, hook_name, input,
                  *out ? *out : "", 0, root, sid, "", &post);
        hook_activity(c, "PostToolUse", &post);
        hooks_outcome_free(&post);
    }
    free(input);
    return rc;
}

/* Structured arguments: the tool dispatcher parses the JSON object itself
 * (Glob, Grep). Everything else keeps using the positional tool() path. */
/* A message enters the conversation when it is sent and its prompt the queue
 * under the same lock: the rows of those that still wait are the last ones. */
static int eng_prompt_msg(void *ud) {
    EngCtx *c = ud;
    int id = 0;
    eng_lock(c->a);
    size_t wait = c->a->nq;
    for (size_t i = c->a->conv.n; i > 0 && !id; i--) {
        const Msg *m = c->a->conv.msgs[i - 1];
        if (m->type != MSG_USER) continue;
        if (wait) wait--; else id = m->id;
    }
    eng_unlock(c->a);
    return id;
}

static void eng_compacted(void *ud, const char *summary, int from) {
    agent_set_summary(((EngCtx *)ud)->a, summary, from);
}

static char *eng_next_message(void *ud) {
    EngCtx *c = ud;
    eng_lock(c->a);
    /* paused: messages wait for the resume, like prompts do */
    /* a skill the person runs is a prompt of its own, with its own terms */
    int stays = c->a->paused || c->a->cancel || (c->a->nq && c->a->queue[0][0] == AGENT_ITEM);
    char *m = stays ? NULL : agent_pop_queue(c->a);
    eng_unlock(c->a);
    if (m) c->tool_calls = 0;   /* the call budget is per message */
    return m;
}

static int eng_tool_json(void *ud, const char *name, const char *args_json,
                         char **out, size_t *outlen, int *fail) {
    return eng_tool(ud, name, args_json, NULL, NULL, out, outlen, fail);
}

/* MCP tools for the model: all of the session's, minus those a permission
 * rule denies whatever their arguments are. */
static JVal *eng_mcp_tools(void *ud) {
    EngCtx *c = ud;
    Engine *e = c->mgr ? c->mgr->eng : NULL;
    if (!e || !e->mcp_call || !e->mcp_tools) return NULL;
    JVal *all = e->mcp_tools(e->mcp_ud), *arr = j_arr();
    for (size_t i = 0; i < j_arr_len(all); i++) {
        JVal *t = j_arr_get(all, i);
        const char *name = j_as_str(j_obj_get(t, "name"), "");
        if (perm_evaluate(c->cfg, name, "") == PERM_DENY) continue;
        j_arr_add(arr, prompt_cache_clone(t));
    }
    j_free(all);
    return arr;
}

static char *limit_text(const AgentOps *ops) {
    switch ((TurnLimit)ops->turn_limit) {
        case LIMIT_BUDGET: return xstrdup("reached the limit of --max-budget-usd");
        case LIMIT_PRICE:  return xstrdup("--max-budget-usd cannot be kept: the price of the model is not known "
                                          "(modelPricing in your settings sets it)");
        case LIMIT_SCHEMA: return xstrdup("the model gave no answer that fits --json-schema");
        default:           return xstrdupf("reached the limit of %d turn%s (--max-turns)", ops->max_turns,
                                           ops->max_turns == 1 ? "" : "s");
    }
}

/* ---- thread body ---- */
typedef struct { AgentMgr *mgr; Agent *a; } EngArg;

static void *engine_main(void *arg) {
    EngArg *earg = arg;
    EngCtx c;
    memset(&c, 0, sizeof c);
    c.mgr = earg->mgr;
    c.a = earg->a;
    c.cfg = c.mgr->cfg;
    free(earg);

    c.ops.ud = &c;
    c.ops.prov_ctx = c.a->prov ? c.a->prov->ctx : NULL;
    c.ops.text = eng_text;
    c.ops.brk = eng_brk;
    c.ops.next_message = eng_next_message;
    c.ops.prompt_msg = eng_prompt_msg;
    c.ops.compacted = eng_compacted;
    c.ops.op = eng_op;
    c.ops.retry = eng_retry;
    c.ops.tool = eng_tool;
    c.ops.tool_json = eng_tool_json;
    c.ops.mcp_tools = eng_mcp_tools;
    c.ops.skills = eng_skills;
    c.ops.plan = eng_plan;
    c.ops.cancel = &c.a->cancel;
    c.ops.root = a_root(&c);
    c.ops.subagent = c.mgr->n && c.mgr->a[0] != c.a;

    int run_rc = 0;
next_prompt:
    for (;;) {
        /* pause between prompts (PRD 8.2): wait until resumed */
        eng_lock(c.a);
        while (c.a->paused && !c.a->cancel)
            pthread_cond_wait(&c.a->cv, &c.a->mx);
        eng_unlock(c.a);

        eng_lock(c.a);
        char *prompt = agent_pop_queue(c.a);
        eng_unlock(c.a);
        if (!prompt) {
            /* paused with an empty queue: keep waiting instead of exiting */
            eng_lock(c.a);
            if (c.a->paused && !c.a->cancel) {
                pthread_cond_wait(&c.a->cv, &c.a->mx);
                eng_unlock(c.a);
                continue;
            }
            eng_unlock(c.a);
            break;
        }
        if (c.a->cancel) { free(prompt); break; }
        c.ops.root = a_root(&c);
        c.tool_calls = 0;   /* the call budget is per prompt */
        c.ops.turns = c.ops.turn_limit = 0;
        eng_lock(c.a);
        c.ops.max_turns = c.a->max_turns;
        eng_unlock(c.a);
        turn_reset(&c);
        if (prompt[0] == AGENT_ITEM) {
            char *text = prompt_from_item(&c, prompt + 1);
            free(prompt);
            if (c.a->cancel) { free(text); break; }
            if (!text) { run_rc = 0; continue; }
            prompt = text;
            c.ops.model = c.model;
        }
        prompt = session_start(&c, prompt);
        int stop_active = 0, stop_rounds = 0;
        for (;;) {
            run_rc = c.a->prov->run(&c.ops, prompt);
            free(prompt);
            prompt = NULL;
            if (c.a->cancel) break;
            eng_lock(c.a);
            c.a->turns = c.ops.turns;
            c.a->turn_limit = c.ops.turn_limit;
            if (c.text_open && c.cur_msg) {
                Msg *m = c.cur_msg;
                c.cur_msg = NULL; c.text_open = 0;
                eng_unlock(c.a);
                storage_save_message(c.a, m);
                eng_lock(c.a);
            }
            eng_unlock(c.a);

            /* Stop hook: exit 2 feeds stderr back and keeps the turn going,
             * bounded so a hook can never trap the session in a loop. */
            if (c.ops.turn_limit || !c.cfg || !hooks_configured(&c.cfg->hooks, HOOK_STOP)) break;
            HookOutcome stop;
            hooks_run(&c.cfg->hooks, HOOK_STOP, NULL, NULL, NULL, stop_active,
                      c.ops.root, hook_session_id(&c), "", &stop);
            hook_activity(&c, "Stop", &stop);
            char *feedback = NULL;
            if (stop.blocked && stop_rounds < 3 &&
                stop.stderr_text && stop.stderr_text[0])
                feedback = xstrdup(stop.stderr_text);
            hooks_outcome_free(&stop);
            if (!feedback) break;
            stop_rounds++;
            stop_active = 1;
            prompt = xstrdupf("Stop hook feedback:\n%s", feedback);
            free(feedback);
        }
        if (c.a->cancel) break;
    }
    bucket_flush(&c, (ActStatus)-1);
    turn_reset(&c);
    skills_free(&c.skills);

    eng_lock(c.a);
    /* A message queued since the queue was found empty was accepted as "queued"
     * and nobody else would start it. Checked under the lock that sets the
     * final status, so there is no gap. */
    if (c.a->nq && !c.a->cancel) {
        eng_unlock(c.a);
        goto next_prompt;
    }
    free(c.a->op); c.a->op = NULL;
    AgentStatus st;
    if (c.a->cancel) st = AG_STOPPED;
    else if (run_rc != 0) {
        st = AG_FAILED;
        if (!c.a->last_error)
            c.a->last_error = c.ops.turn_limit
                ? limit_text(&c.ops)
                : xstrdup("provider error");
        Msg *m = conv_add_activity(&c.a->conv, "Run failed", c.a->last_error, ACT_FAIL);
        eng_unlock(c.a);
        storage_note_activity(c.a, m);
        eng_lock(c.a);
    } else st = AG_DONE;
    c.a->status = st;
    c.a->updated = time(NULL);
    /* together with the status: engine_start() does nothing while this thread
     * counts as running, so a message sent in between would never start */
    c.a->thread_state = 2;
    pthread_cond_broadcast(&c.a->cv);
    eng_unlock(c.a);
    ev_post(EV_STATUS, c.a->id);
    return NULL;
}

void engine_start(AgentMgr *m, Agent *a) {
    eng_lock(a);
    if (a->thread_state == 1) { eng_unlock(a); return; }
    a->cancel = 0;
    free(a->last_error); a->last_error = NULL;
    a->status = AG_WORKING;
    a->updated = time(NULL);
    a->mgr = m;
    eng_unlock(a);
    ev_post(EV_STATUS, a->id);

    EngArg *arg = xmalloc(sizeof *arg);
    arg->mgr = m; arg->a = a;
    if (pthread_create(&a->th, NULL, engine_main, arg) != 0) {
        free(arg);
        eng_lock(a);
        a->status = AG_FAILED;
        a->last_error = xstrdup("could not start agent thread");
        eng_unlock(a);
        ev_post(EV_STATUS, a->id);
        return;
    }
    a->thread_state = 1;
}
