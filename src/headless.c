/* fdx - headless.c: non-interactive print mode (Claude-Code parity).
 *
 * Runs turns against a session in the project directory, reusing the TUI's
 * IPC client (attach / send / pump) but never touching the terminal: no
 * term_init, no alternate screen, no TERM/DISPLAY requirement.
 *
 * Surface:
 *   -p/--print                 one-shot prompt (argument or stdin text)
 *   --output-format            text | json | stream-json
 *   --input-format             text | stream-json (NDJSON user messages)
 *   --max-turns                cap the answers of the model to one prompt
 *   --allowed/--disallowed-tools  answer approval requests by policy
 *   --permission-mode          bypassPermissions / acceptEdits / dontAsk
 *   --session-id/--resume/--continue  continue a saved conversation
 *   --fork-session             ... in a copy of it
 *   --name, --model            of the session */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "auth.h"
#include "agent/sandbox.h"
#include "agents.h"
#include "managed.h"
#include "pluginset.h"
#include "headless.h"
#include "headless_cmd.h"
#include "skills.h"
#include "runopts.h"
#include "session/manager.h"
#include "session/session.h"
#include "tui_client.h"
#include "config.h"
#include "permissions.h"
#include "trust.h"
#include "skills.h"
#include "styles.h"
#include "ux.h"
#include "util.h"
#include "agent/effort.h"
#include "agent/tool_search.h"
#include "agent/mcp.h"
#include "agent/media.h"
#include "agent/provider.h"
#include "engine/engine.h"
#include "engine/hooks.h"
#include "ipc/json.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* without FDX_PRINT_TIMEOUT_MS a turn may take as long as it needs, but not go
 * on when nothing at all was heard for this long (a command may run 10 min) */
#define HEADLESS_SILENCE_MS (15 * 60 * 1000)
#define HEADLESS_STDIN_WAIT_MS 3000
#define HEADLESS_STDIN_MAX (10u * 1024 * 1024)
#define HEADLESS_PUMP_MS 100
#define HEADLESS_MAX_RULES 64
#define HEADLESS_MAX_DENIALS 64

typedef struct { char *tool; char *id; JVal *input; } Denial;

typedef struct {
    const HeadlessOpts *o;
    const char *project;
    const char *from;            /* where the conversation to resume is */
    UxMode mode;            /* the permission mode in force, which the session has too */
    char style[FDX_STYLE_NAME_MAX];     /* the output style */
    Config *cfg;             /* provider and model that /model starts from */
    const char *host;        /* the MCP tool that is asked in place of a person, or NULL */
    int none;                /* nobody is asked: --permission-prompts none, denyInsteadOfPrompting */
    const char *command;     /* the command that ends without the model, or NULL */
    TuiSession *t;
    int stream_out;
    int turns;
    int64_t started;
    unsigned uuid_seq;
    int shared;              /* the session ran before: it is not ours to stop */
    JVal *used;              /* tokens of the main agent up to the last result, or NULL */
    int limited;             /* the last turn ended at a limit that is per prompt */
    const char *error;       /* why this turn ended, for "errors", or NULL */
    JVal *structured;        /* the answer to --json-schema of this turn, or NULL */
    int part;                /* --include-partial-messages: messages of this turn begun, */
    int part_open;           /* the last of them is not closed */
    char *part_said;         /* and what of it has been given out, or NULL */
    const char *parent;      /* of the messages given out now: the call that started their agent, or NULL */
    int said;                /* messages of the main agent up to this one have been given out, */
    int texts, thoughts;     /* and of this turn so many */
    JVal *forked;            /* what a skill in an agent did, while it runs, or NULL */
    char *stopped;           /* what a hook said that ended this turn, or NULL */
    JVal *stop;              /* the same as the session told it, until the line for it is out */
    int stopped_early;       /* and it was not at its end */
    int by_itself;           /* this turn began because a command in the background ended, */
    unsigned begun;          /* after so many turns */
    size_t seen;             /* items of the history that have been given out */
    int one_result;          /* --output-format json: */
    JVal *held;              /* the last result, while another may follow, or NULL */
    JVal *earlier;           /* and what the ones before said */
    int no_host;             /* the tool `host` is not there: the run has ended */
    JVal *pictures;          /* of the message that is about to be sent, or NULL */
    int out_lost;            /* nobody can read the output any more */
    char session_id[FDX_SESSION_ID_LEN + 1];
    char *allow[HEADLESS_MAX_RULES]; size_t nallow;
    char *deny[HEADLESS_MAX_RULES];  size_t ndeny;
    Denial denials[HEADLESS_MAX_DENIALS]; size_t ndenial;
} Run;

static volatile sig_atomic_t g_interrupted = 0;

static void on_signal(int sig) {
    g_interrupted = sig;
}

/* SIGINT ends the turn, with its result. SIGTERM and SIGHUP end the run at
 * once; whichever comes, the session and its commands do not stay behind. */
static void catch_signals(void) {
    static const int SIGS[] = { SIGINT, SIGTERM, SIGHUP };
    struct sigaction sa, was;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    g_interrupted = 0;
    for (size_t i = 0; i < sizeof SIGS / sizeof SIGS[0]; i++)
        if (sigaction(SIGS[i], NULL, &was) == 0 && was.sa_handler != SIG_IGN)   /* nohup */
            sigaction(SIGS[i], &sa, NULL);
}

void headless_opts_init(HeadlessOpts *o) {
    if (!o) return;
    memset(o, 0, sizeof *o);
    o->format = "text";
    o->input_format = "text";
}

static long timeout_ms(void) {
    const char *e = getenv("FDX_PRINT_TIMEOUT_MS");
    long v = e && *e ? atol(e) : 0;
    return v > 0 ? v : 0;
}

/* ------------------------------------------------------------------ */
/* tool policy: Claude-style rules ("Bash(git *)", "Edit", "mcp__s__t") */
/* ------------------------------------------------------------------ */

/* Split on commas/whitespace, but keep "Name(spec with spaces)" intact. */
/* 0, or -1 when a rule cannot be kept: running without it is no choice */
static int rules_parse(const char *option, const char *list, char **out, size_t *n) {
    if (!list || !out || !n) return 0;
    const char *p = list;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == '\n') p++;
        if (!*p) break;
        const char *start = p;
        int depth = 0;
        while (*p) {
            if (*p == '(') depth++;
            else if (*p == ')') { if (depth) depth--; }
            else if (depth == 0 &&
                     (*p == ',' || *p == ' ' || *p == '\t' || *p == '\n')) break;
            p++;
        }
        char *rule = xstrndup(start, (size_t)(p - start));
        if (*n == HEADLESS_MAX_RULES || !config_perm_valid(rule)) {
            if (*n == HEADLESS_MAX_RULES)
                fprintf(stderr, "fdx: %s takes at most %d rules\n", option, HEADLESS_MAX_RULES);
            else
                fprintf(stderr, "fdx: %s: '%s' is not a tool rule\n", option, rule);
            free(rule);
            return -1;
        }
        out[(*n)++] = rule;
    }
    return 0;
}

static void rules_free(char **v, size_t n) {
    for (size_t i = 0; i < n; i++) free(v[i]);
    return;
}

static void warn_flag_rules(const char *list, const char *flag, char **v, size_t n) {
    char why[200];
    for (size_t i = 0; i < n; i++)
        if (perm_rule_problem(list, v[i], why, sizeof why))
            fprintf(stderr, "fdx: warning: %s rule %s is not understood: %s\n", flag, v[i], why);
}

/* An administrator who lets only the rules of the managed settings allow
 * something means these too; those that deny stay. */
static void managed_rules(Run *r) {
    if (!r->nallow || !managed_flag(managed_settings(0), "allowManagedPermissionRulesOnly")) return;
    fprintf(stderr, "fdx: warning: --allowed-tools allows nothing on this machine: only the rules of the managed settings do\n");
    rules_free(r->allow, r->nallow);
    r->nallow = 0;
}

static int approval_rule_decision(Run *r) {
    TuiSession *t = r->t;
    const char *tool = t->appr_tool ? t->appr_tool : "";
    const char *target = t->appr_target ? t->appr_target : "";

    if (!strcmp(tool, PERM_NETWORK_TOOL)) {
        /* as in the settings, only a rule with a domain opens the sandbox */
        char *host = perm_network_host(target), *url = xstrdupf("http://%s/", host);
        int says = perm_rules_hit((const char *const *)r->deny, r->ndeny, r->project, "web.fetch", url) ? 0 : 2;
        for (size_t i = 0; i < r->nallow && says == 2; i++)
            if (strstr(r->allow[i], "(domain:") &&
                perm_rules_allow((const char *const *)&r->allow[i], 1, r->project, "web.fetch", url)) says = 1;
        free(host);
        free(url);
        return says;
    }
    /* an explicit deny always wins */
    if (perm_rules_hit((const char *const *)r->deny, r->ndeny, r->project, tool, target)) return 0;
    if (t->appr_by_rule == 1 && !t->appr_unsandboxed) return 2;            /* nobody is there to be asked */
    if (perm_writes_protected(tool, target, r->project)) return t->appr_unsandboxed ? 2 : -1;    /* only bypass mode */
    /* In auto mode a broad rule counts no more than one of the settings. The rest
     * is looked at together: the parts of one command may need a rule each. */
    const char **kept = xmalloc((r->nallow + 1) * sizeof *kept);
    size_t n = 0;
    for (size_t i = 0; i < r->nallow; i++)
        if (r->mode != UX_MODE_AUTO || !perm_rule_broad(r->allow[i], 0)) kept[n++] = r->allow[i];
    int allowed = perm_rules_allow(kept, n, r->project, tool, target);
    free(kept);
    if (allowed) return 1;
    if (t->appr_unsandboxed) return 2;        /* no mode answers that */
    return -1;   /* no explicit rule: fall back to the permission mode */
}

/* ------------------------------------------------------------------ */
/* output events                                                       */
/* ------------------------------------------------------------------ */

static void out_flush(Run *r) {
    if ((fflush(stdout) != 0 || ferror(stdout)) && !r->out_lost) {
        r->out_lost = 1;
        fprintf(stderr, "fdx: could not write the output: %s\n", strerror(errno));
    }
}

static void out_line(Run *r, JVal *o) {
    char *s = j_dump(o);
    if (s) {
        fputs(s, stdout);
        fputc('\n', stdout);
        out_flush(r);
        free(s);
    }
    j_free(o);
}

/* UUID-shaped opaque id (SDK consumers treat it as opaque) */
static void uuid_for(Run *r, char *buf, size_t n) {
    unsigned seq = ++r->uuid_seq;
    snprintf(buf, n, "%08lx-%04lx-4%03x-8%03x-%012llx",
             (unsigned long)time(NULL) & 0xffffffffUL, (unsigned long)getpid() & 0xffff,
             seq & 0xfff, (seq >> 12) & 0xfff,
             (((unsigned long long)now_ms() << 20) ^ seq) & 0xffffffffffffULL);
}

static const char *model_name(const Run *r) {
    return r->t && r->t->model[0] ? r->t->model : "mock";     /* the simulator names none */
}

/* Tools and MCP servers as the session has them now. */
static void init_tools(Run *r, JVal *o) {
    JVal *resp = NULL, *servers = j_arr();
    int ok = 0;
    if (ipc_client_request(r->t->cl, "tool.list", j_obj(), 3000, &ok, &resp) == 0 && ok) {
        JVal *offered = j_obj_take(resp, "offered");
        if (offered) j_obj_set(o, "tools", offered);
    }
    j_free(resp);
    resp = NULL;
    if (ipc_client_request(r->t->cl, "mcp.status", j_obj(), 3000, &ok, &resp) == 0 && ok)
        for (size_t i = 0; i < j_arr_len(resp); i++) {
            JVal *s = j_arr_get(resp, i), *v = j_obj();
            j_obj_set(v, "name", j_str(j_as_str(j_obj_get(s, "name"), "")));
            j_obj_set(v, "status", j_str(j_as_bool(j_obj_get(s, "disabled"), 0) ? "disabled"
                                         : j_as_bool(j_obj_get(s, "needs_auth"), 0) ? "needs-auth"
                                         : j_as_bool(j_obj_get(s, "initialized"), 0) ? "connected" : "failed"));
            j_arr_add(servers, v);
        }
    j_free(resp);
    j_obj_set(o, "mcp_servers", servers);
}

static void emit_init(Run *r) {
    JVal *stats = tui_context_stats(r->t);
    r->used = j_obj_take(stats, "usage");
    j_free(stats);
    if (!r->stream_out) return;
    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("system"));
    j_obj_set(o, "subtype", j_str("init"));
    j_obj_set(o, "session_id", j_str(r->session_id));
    j_obj_set(o, "cwd", j_str(r->project));
    j_obj_set(o, "model", j_str(model_name(r)));
    j_obj_set(o, "permissionMode", j_str(ux_mode_ipc_name(r->mode)));
    init_tools(r, o);
    headless_command_names(r->project, r->cfg, o);
    j_obj_set(o, "apiKeySource", j_str("none"));
    j_obj_set(o, "output_style", j_str(r->style));
    char u[48];
    uuid_for(r, u, sizeof u);
    j_obj_set(o, "uuid", j_str(u));
    out_line(r, o);
}

/* One Anthropic stream event. Takes `event`. */
static void emit_part(Run *r, JVal *event) {
    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("stream_event"));
    j_obj_set(o, "event", event);
    j_obj_set(o, "parent_tool_use_id", j_null());
    j_obj_set(o, "session_id", j_str(r->session_id));
    char u[48];
    uuid_for(r, u, sizeof u);
    j_obj_set(o, "uuid", j_str(u));
    out_line(r, o);
}

static JVal *part_event(const char *type, int block) {
    JVal *e = j_obj();
    j_obj_set(e, "type", j_str(type));
    if (block) j_obj_set(e, "index", j_num(0));
    return e;
}

static void part_close(Run *r) {
    if (!r->part_open) return;
    r->part_open = 0;
    emit_part(r, part_event("content_block_stop", 1));
    emit_part(r, part_event("message_stop", 0));
}

/* Gives out what is new of message `idx` (from 1) of this turn. Only whole
 * characters; `last`: nothing more comes. */
static void part_text(Run *r, int idx, const char *text, int last) {
    if (!r->o->partial || !text || idx < r->part) return;
    if (idx == r->part && r->part_said && strncmp(text, r->part_said, strlen(r->part_said))) {
        part_close(r);              /* the answer began anew: what was given out is void */
        r->part--;
    }
    if (idx > r->part) {
        if (!*text) return;
        part_close(r);
        r->part = idx;
        free(r->part_said);
        r->part_said = xstrdup("");
        r->part_open = 1;
        JVal *e = part_event("message_start", 0), *m = j_obj(), *b = j_obj();
        char mid[64];
        snprintf(mid, sizeof mid, "msg_%s_%d", r->session_id, idx);
        j_obj_set(m, "id", j_str(mid));
        j_obj_set(m, "type", j_str("message"));
        j_obj_set(m, "role", j_str("assistant"));
        j_obj_set(m, "model", j_str(model_name(r)));
        j_obj_set(m, "content", j_arr());
        j_obj_set(e, "message", m);
        emit_part(r, e);
        e = part_event("content_block_start", 1);
        j_obj_set(b, "type", j_str("text"));
        j_obj_set(b, "text", j_str(""));
        j_obj_set(e, "content_block", b);
        emit_part(r, e);
    }
    size_t n = strlen(text);
    if (!last) {                    /* the rest of a character may be on its way */
        size_t k = n;
        while (k && n - k < 3 && ((unsigned char)text[k - 1] & 0xc0) == 0x80) k--;
        if (k && (unsigned char)text[k - 1] >= 0xc0) n = k - 1;
    }
    if (r->part_open && n > strlen(r->part_said)) {
        JVal *e = part_event("content_block_delta", 1), *d = j_obj();
        char *s = xstrndup(text + strlen(r->part_said), n - strlen(r->part_said));
        j_obj_set(d, "type", j_str("text_delta"));
        j_obj_set(d, "text", j_str(s));
        j_obj_set(e, "delta", d);
        emit_part(r, e);
        free(s);
        free(r->part_said);
        r->part_said = xstrndup(text, n);
    }
    if (last) part_close(r);
}

/* The messages of this turn as far as they have come. */
static void part_pump(Run *r, size_t base) {
    if (!r->o->partial) return;
    int idx = 0;
    const char *text = NULL;
    for (size_t i = base; i < r->t->conv.n; i++) {
        const Msg *m = r->t->conv.msgs[i];
        if (m->type != MSG_AGENT) continue;
        if (text && idx >= r->part) part_text(r, idx, text, 1);
        idx++;
        text = m->text;
    }
    if (text) part_text(r, idx, text, 0);
}

/* One line around a message, or a system line. Takes `o`. */
static void emit_line(Run *r, JVal *o, int parent) {
    if (parent) j_obj_set(o, "parent_tool_use_id", r->parent ? j_str(r->parent) : j_null());
    j_obj_set(o, "session_id", j_str(r->session_id));
    if (!j_obj_get(o, "uuid")) {        /* a replay has that of the message */
        char u[48];
        uuid_for(r, u, sizeof u);
        j_obj_set(o, "uuid", j_str(u));
    }
    out_line(r, o);
}

/* The requests that failed and are sent again, as they come. Returns the ms
 * until the last of them. */
static long emit_retries(Run *r) {
    static const char *const KEYS[] = { "attempt", "max_retries", "retry_delay_ms", "error_status", "no_response", "error" };
    JVal *all = r->t->run_retries;
    long wait = 0;
    r->t->run_retries = NULL;
    for (size_t i = 0; i < j_arr_len(all); i++) {
        JVal *n = j_arr_get(all, i), *o = j_obj();
        wait = j_as_long(j_obj_get(n, "retry_delay_ms"), 0);
        j_obj_set(o, "type", j_str("system"));
        j_obj_set(o, "subtype", j_str("api_retry"));
        for (size_t k = 0; k < sizeof KEYS / sizeof *KEYS; k++) {
            JVal *v = j_obj_take(n, KEYS[k]);
            if (v) j_obj_set(o, KEYS[k], v);
        }
        if (r->stream_out) emit_line(r, o, 0);
        else j_free(o);
    }
    j_free(all);
    return wait;
}

/* One assistant message with one block. Takes `block`. */
static void emit_block(Run *r, JVal *block, const char *id, const char *stop) {
    JVal *msg = j_obj();
    j_obj_set(msg, "id", j_str(id));
    j_obj_set(msg, "type", j_str("message"));
    j_obj_set(msg, "role", j_str("assistant"));
    j_obj_set(msg, "model", j_str(model_name(r)));
    JVal *content = j_arr();
    j_arr_add(content, block);
    j_obj_set(msg, "content", content);
    j_obj_set(msg, "stop_reason", j_str(stop));

    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("assistant"));
    j_obj_set(o, "message", msg);
    emit_line(r, o, 1);
}

/* `kind`: "text", or "thinking", which is never a part of the result */
static void emit_assistant(Run *r, const char *text, int idx, const char *kind) {
    if (!r->stream_out || !text || !*text) return;
    char mid[64];
    snprintf(mid, sizeof mid, "msg_%s_%s%d", r->session_id, strcmp(kind, "text") ? "t" : "", idx);
    JVal *block = j_obj();
    j_obj_set(block, "type", j_str(kind));
    j_obj_set(block, kind, j_str(text));
    emit_block(r, block, mid, "end_turn");
}

static void add_denial(Run *r, const char *name, const char *id, JVal *input) {
    if (r->ndenial < HEADLESS_MAX_DENIALS)
        r->denials[r->ndenial++] = (Denial){ .tool = xstrdup(name), .id = xstrdup(id), .input = input };
    else j_free(input);
}

/* One user message. Takes `content`. */
static void emit_user(Run *r, JVal *content) {
    JVal *msg = j_obj(), *o = j_obj();
    j_obj_set(msg, "role", j_str("user"));
    j_obj_set(msg, "content", content);
    j_obj_set(o, "type", j_str("user"));
    j_obj_set(o, "message", msg);
    emit_line(r, o, 1);
}

static void emit_use(Run *r, JVal *call) {
    const char *id = j_as_str(j_obj_get(call, "id"), "");
    JVal *use = j_obj(), *input = j_obj_take(call, "input");
    j_obj_set(use, "type", j_str("tool_use"));
    j_obj_set(use, "id", j_str(id));
    j_obj_set(use, "name", j_str(j_as_str(j_obj_get(call, "name"), "")));
    j_obj_set(use, "input", input ? input : j_obj());
    char mid[120];
    snprintf(mid, sizeof mid, "msg_%s_%s", r->session_id, id);
    emit_block(r, use, mid, "tool_use");
}

static void emit_tool_result(Run *r, JVal *call) {
    JVal *res = j_obj(), *content = j_arr();
    j_obj_set(res, "type", j_str("tool_result"));
    j_obj_set(res, "tool_use_id", j_str(j_as_str(j_obj_get(call, "id"), "")));
    j_obj_set(res, "content", j_str(j_as_str(j_obj_get(call, "output"), "")));
    j_obj_set(res, "is_error", j_bool(j_as_bool(j_obj_get(call, "is_error"), 0)));
    j_arr_add(content, res);
    emit_user(r, content);
}

/* What the main agent said or thought, each once: message `id` of the session. */
static void emit_said(Run *r, int id, const char *text, int thought) {
    if (id <= r->said || !text || !*text) return;
    r->said = id;
    if (thought) { emit_assistant(r, text, ++r->thoughts, "thinking"); return; }
    part_text(r, ++r->texts, text, 1);
    emit_assistant(r, text, r->texts, "text");
}

/* What an agent did: `parent` is the call that started it, NULL = the main one. */
static void emit_told(Run *r, JVal *d, const char *parent) {
    const char *kind = j_as_str(j_obj_get(d, "kind"), ""), *text = j_as_str(j_obj_get(d, "text"), "");
    int thought = j_as_bool(j_obj_get(d, "thinking"), 0);
    if (!parent && !strcmp(kind, "result") && j_as_bool(j_obj_get(d, "refused"), 0)) {
        JVal *input = j_obj_take(d, "input");
        add_denial(r, j_as_str(j_obj_get(d, "name"), ""), j_as_str(j_obj_get(d, "id"), ""), input ? input : j_obj());
    }
    if (!parent && !strcmp(kind, "said")) { emit_said(r, (int)j_as_long(j_obj_get(d, "id"), 0), text, thought); return; }
    if (!r->stream_out) return;
    r->parent = parent;
    if (!strcmp(kind, "use")) emit_use(r, d);
    else if (!strcmp(kind, "result")) emit_tool_result(r, d);
    else if (!strcmp(kind, "said")) emit_assistant(r, text, (int)++r->uuid_seq, thought ? "thinking" : "text");
    else if (!strcmp(kind, "prompt")) {
        JVal *content = j_arr(), *b = j_obj();
        j_obj_set(b, "type", j_str("text"));
        j_obj_set(b, "text", j_str(text));
        j_arr_add(content, b);
        emit_user(r, content);
    }
    r->parent = NULL;
}

/* A skill that the prompt itself started in an agent: as documented its
 * messages come together, after it has ended. */
static void emit_forked(Run *r) {
    JVal *all = r->forked;
    r->forked = NULL;
    for (size_t i = 0; i < j_arr_len(all); i++) {
        JVal *d = j_arr_get(all, i);
        char *parent = xstrdup(j_as_str(j_obj_get(d, "parent"), ""));
        emit_told(r, d, parent);
        free(parent);
    }
    j_free(all);
}

/* The hook that ended the turn: the last line before the result. */
static void emit_stopped(Run *r) {
    JVal *stop = r->stop;
    if (!stop) return;
    const char *text = j_as_str(j_obj_get(stop, "content"), "");
    free(r->stopped);
    r->stopped = xstrdup(text);
    r->stopped_early = strcmp(j_as_str(j_obj_get(stop, "event"), ""), "Stop") != 0;
    r->stop = NULL;
    if (!r->stream_out) { j_free(stop); return; }
    JVal *o = j_obj(), *use = j_obj_get(stop, "id");
    j_obj_set(o, "type", j_str("system"));
    j_obj_set(o, "subtype", j_str("informational"));
    j_obj_set(o, "content", j_str(text));
    j_obj_set(o, "level", j_str("warning"));
    if (use) j_obj_set(o, "tool_use_id", j_str(j_as_str(use, "")));
    j_obj_set(o, "prevent_continuation", j_bool(1));
    j_free(stop);
    emit_line(r, o, 0);
}

static void emit_hook(Run *r, JVal *d) {
    static const char *const KEYS[] = { "hook_id", "hook_name", "hook_event", "output", "stdout", "stderr", "exit_code",
                                        "outcome" };
    if (!r->stream_out) return;
    char sub[40];
    snprintf(sub, sizeof sub, "hook_%s", j_as_str(j_obj_get(d, "what"), ""));
    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("system"));
    j_obj_set(o, "subtype", j_str(sub));
    for (size_t i = 0; i < sizeof KEYS / sizeof *KEYS; i++) {
        JVal *v = j_obj_take(d, KEYS[i]);
        if (v) j_obj_set(o, KEYS[i], v);
    }
    emit_line(r, o, 0);
}

/* A call that was not allowed: it is in the result and, as documented, a line
 * of its own, though not with a --permission-prompt-tool. */
static void emit_denied(Run *r, JVal *d) {
    const char *id = j_as_str(j_obj_get(d, "id"), ""), *name = j_as_str(j_obj_get(d, "name"), "");
    const char *agent = j_as_str(j_obj_get(d, "agent_id"), ""), *why = j_as_str(j_obj_get(d, "reason"), "");
    add_denial(r, name, id, j_obj_take(d, "input"));
    if (!r->stream_out || r->host || j_as_bool(j_obj_get(d, "by_hook"), 0)) return;
    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("system"));
    j_obj_set(o, "subtype", j_str("permission_denied"));
    j_obj_set(o, "tool_name", j_str(name));
    j_obj_set(o, "tool_use_id", j_str(id));
    if (*agent) j_obj_set(o, "agent_id", j_str(agent));
    j_obj_set(o, "decision_reason_type", j_str(j_as_str(j_obj_get(d, "type"), "other")));
    if (*why) j_obj_set(o, "decision_reason", j_str(why));
    j_obj_set(o, "message", j_str(j_as_str(j_obj_get(d, "message"), "")));
    emit_line(r, o, 0);
}

/* What the session has told of the run since the last time, in its order. */
static void take_told(Run *r) {
    JVal *all = r->t->run_told;
    if (!j_arr_len(all)) return;
    r->t->run_told = j_arr();
    for (size_t i = 0; i < j_arr_len(all); i++) {
        JVal *one = j_arr_get(all, i), *d = j_obj_get(one, "payload");
        const char *ev = j_as_str(j_obj_get(one, "event"), "");
        if (!strcmp(ev, "agent.hook_told")) { emit_hook(r, d); continue; }
        if (!strcmp(ev, "agent.tool_denied")) { emit_denied(r, d); continue; }
        if (!strcmp(ev, "agent.hook_stopped")) { j_free(r->stop); r->stop = j_obj_take(one, "payload"); continue; }
        const char *parent = j_as_str(j_obj_get(d, "parent"), NULL);
        if (parent && (r->forked || !strncmp(parent, "forked-command-", 15))) {
            if (!r->forked) r->forked = j_arr();
            j_arr_add(r->forked, j_obj_take(one, "payload"));
            continue;
        }
        if (!parent) emit_forked(r);
        emit_told(r, d, parent);
    }
    j_free(all);
}

/* ------------------------------------------------------------------ */
/* questions                                                           */
/* ------------------------------------------------------------------ */

/* Nobody sits here: the tool of --permission-prompt-tool is asked, or the
 * answer is no. 1 = the tool is asked, -1 = there is no such tool. */
static int nobody_answers(Run *r, const char *no) {
    TuiSession *t = r->t;
    if (r->none) {
        char *why = xstrdupf("nobody can approve anything in this run (%s). Do not try it again; find another way or go on "
                             "without it.", no);
        tui_reject_ex(t, why);
        free(why);
        return 0;
    }
    if (!r->host) { tui_reject_ex(t, no); return 0; }
    for (int64_t end = now_ms() + mcp_start_timeout(FDX_MCP_PRINT_TIMEOUT_MS); ; tui_pump(t, HEADLESS_PUMP_MS)) {
        int starting = 0;
        char *there = NULL;
        int told = tui_ask_host(t, r->host, &starting, &there);
        if (told > 0) return 1;
        if (told == 0 && starting && now_ms() < end && !g_interrupted) { free(there); continue; }
        if (told < 0) { tui_reject_ex(t, no); return 0; }
        fprintf(stderr, "Error: MCP tool %s (passed via --permission-prompt-tool) not found. Available MCP tools: %s\n",
                r->host, there);
        free(there);
        return -1;
    }
}

/* The question that is open: explicit tool rules first, then the permission
 * mode (bypass/acceptEdits may approve, dontAsk declines). What is left is for
 * a person. As nobody_answers(). */
static int answer_question(Run *r) {
    TuiSession *t = r->t;
    if (r->mode == UX_MODE_PLAN && t->mode[0] && strcmp(t->mode, "plan")) {     /* the plan was approved */
        int now = ux_mode_from_name(t->mode);
        if (now >= 0) r->mode = (UxMode)now;
    }
    int rule = approval_rule_decision(r);
    /* no rule and no mode stands in for a person here */
    if (!strcmp(t->appr_kind, "plan"))
        return nobody_answers(r, "nobody can approve a plan in this run; give it as your answer and stop");
    if (!strcmp(t->appr_kind, "question") && rule != 0 && r->mode != UX_MODE_DONT_ASK)
        return nobody_answers(r, "nobody is here to answer");
    if (rule == 2) {
        char *why = xstrdupf("this needs the answer of a person, and nobody is here: %s", t->appr_reason ? t->appr_reason : "");
        int told = 0;
        if (r->mode == UX_MODE_DONT_ASK) tui_reject_ex(t, why);
        else told = nobody_answers(r, why);
        free(why);
        return told;
    }
    if (rule == 1) { tui_approve_ex(t, 0, "allowed by headless policy"); return 0; }
    if (rule == 0) { tui_reject_ex(t, "denied by headless policy"); return 0; }
    UxMode pm = (r->mode == UX_MODE_BYPASS && t->appr_no_bypass) ||
                (r->mode == UX_MODE_AUTO && t->appr_no_auto) ? UX_MODE_MANUAL : r->mode;
    int is_edit = perm_accept_edits(t->appr_tool, t->appr_target, r->project);
    int guarded = pm != UX_MODE_BYPASS && pm != UX_MODE_DONT_ASK &&
                  perm_writes_protected(t->appr_tool, t->appr_target, r->project);
    int unjudged = pm == UX_MODE_AUTO && t->appr_by_rule != APPROVAL_JUDGED;
    int dec = guarded || unjudged ? UX_DECIDE_ASK : ux_mode_decide(pm, is_edit, t->appr_destructive);
    if (dec == UX_DECIDE_APPROVE) { tui_approve(t, 0); return 0; }
    if (dec == UX_DECIDE_DECLINE) { tui_reject_ex(t, "declined by permission mode"); return 0; }
    if (pm == UX_MODE_AUTO && !r->host) { tui_reject_ex(t, UX_AUTO_REFUSED); return 0; }
    return nobody_answers(r, "headless mode: approval not available");
}

/* Tokens of this turn, tokens and cost of the whole session. What nobody
 * told us is null: a 0 would look like a number. */
static void add_usage(Run *r, JVal *o) {
    static const char *const KEYS[] = { "input_tokens", "output_tokens",
                                        "cache_creation_input_tokens", "cache_read_input_tokens" };
    JVal *stats = tui_context_stats(r->t), *now = j_obj_take(stats, "usage");
    JVal *total = j_obj_take(stats, "total_usage"), *usage = j_obj();
    int known = now && r->used &&
                j_as_num(j_obj_get(now, "unknown"), 0) == j_as_num(j_obj_get(r->used, "unknown"), 0);
    for (size_t i = 0; i < sizeof KEYS / sizeof *KEYS; i++) {
        double n = j_as_num(j_obj_get(now, KEYS[i]), 0) - j_as_num(j_obj_get(r->used, KEYS[i]), 0);
        j_obj_set(usage, KEYS[i], known && n >= 0 ? j_num(n) : j_null());
    }
    if (now && !r->one_result) { j_free(r->used); r->used = now; }     /* one result has it all */
    else j_free(now);
    j_free(stats);
    JVal *cost = j_obj_take(total, "total_cost_usd"), *ms = j_obj_take(total, "api_ms");
    JVal *models = j_obj_take(total, "models");
    j_free(total);
    j_obj_set(o, "usage", usage);
    j_obj_set(o, "modelUsage", models ? models : j_obj());
    j_obj_set(o, "total_cost_usd", cost ? cost : j_null());
    j_obj_set(o, "duration_api_ms", ms ? ms : j_null());
}

static void emit_result(Run *r, const char *subtype, const char *text,
                        int is_error, int num_turns) {
    take_told(r);
    if (run_options()->init_only) return;
    if (!strcmp(r->o->format, "text")) {
        if (text && *text) {
            fputs(text, stdout);
            size_t n = strlen(text);
            if (text[n - 1] != '\n') fputc('\n', stdout);
        }
        out_flush(r);
        return;
    }

    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("result"));
    j_obj_set(o, "subtype", j_str(subtype));
    j_obj_set(o, "result", j_str(text ? text : ""));
    j_obj_set(o, "session_id", j_str(r->session_id));
    j_obj_set(o, "is_error", j_bool(is_error));
    j_obj_set(o, "permissionMode", j_str(ux_mode_ipc_name(r->mode)));
    add_usage(r, o);
    if (r->structured) j_obj_set(o, "structured_output", r->structured);
    r->structured = NULL;
    if (r->error) {
        JVal *errors = j_arr();
        j_arr_add(errors, j_str(r->error));
        j_obj_set(o, "errors", errors);
    }
    if (r->command && !is_error) {
        char *name = xstrdup(r->command);
        for (char *p = name; *p; p++) if (*p == '-') *p = '_';
        j_obj_set(o, "local_command", j_str(name));
        free(name);
    }
    if (r->stopped_early) j_obj_set(o, "terminal_reason", j_str("hook_stopped"));
    j_obj_set(o, "num_turns", j_num(num_turns));
    j_obj_set(o, "duration_ms", j_num((double)(now_ms() - r->started)));
    JVal *pd = j_arr();
    for (size_t i = 0; i < r->ndenial; i++) {
        JVal *d = j_obj();
        j_obj_set(d, "tool_name", j_str(r->denials[i].tool));
        j_obj_set(d, "tool_use_id", j_str(r->denials[i].id));
        char *same = r->denials[i].input ? j_dump(r->denials[i].input) : NULL;
        JVal *in = same ? j_parse(same, strlen(same)) : j_obj();
        free(same);
        j_obj_set(d, "tool_input", in);
        j_arr_add(pd, d);
    }
    j_obj_set(o, "permission_denials", pd);
    char u[48];
    uuid_for(r, u, sizeof u);
    j_obj_set(o, "uuid", j_str(u));
    if (!r->one_result) { out_line(r, o); return; }
    /* json has one result: it waits for what the background still brings */
    if (r->held) {
        const char *before = j_as_str(j_obj_get(r->held, "result"), "");
        if (!r->earlier) r->earlier = j_arr();
        if (*before) j_arr_add(r->earlier, j_str(before));
        JVal *fits = j_obj_take(r->held, "structured_output");
        if (fits && !j_obj_get(o, "structured_output")) j_obj_set(o, "structured_output", fits);
        else j_free(fits);
        j_free(r->held);
    }
    r->held = o;
}

static void emit_held(Run *r) {
    if (!r->held) return;
    if (j_arr_len(r->earlier)) { j_obj_set(r->held, "earlier_results", r->earlier); r->earlier = NULL; }
    out_line(r, r->held);
    r->held = NULL;
}

/* ------------------------------------------------------------------ */
/* prompt input                                                        */
/* ------------------------------------------------------------------ */

/* All of stdin (malloc'd, trailing newlines trimmed). With a prompt from the
 * command line, stdin may be a pipe that nobody writes to: the first byte is
 * waited for a moment only. NULL: too much. */
static char *read_stdin_all(int have_prompt) {
    Sb sb;
    sb_init(&sb);
    char buf[65536];
    ssize_t n = 0;
    struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
    int64_t until = now_ms() + HEADLESS_STDIN_WAIT_MS;
    int ready = !have_prompt;
    while (!ready && !g_interrupted && now_ms() < until)
        ready = poll(&pfd, 1, (int)(until - now_ms())) > 0;
    if (!ready && !g_interrupted)
        fprintf(stderr, "fdx: warning: nothing came on stdin in %d seconds, going on without it "
                        "(use < /dev/null to skip this wait)\n", HEADLESS_STDIN_WAIT_MS / 1000);
    while (ready && !g_interrupted) {
        n = read(STDIN_FILENO, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        sb_addn(&sb, buf, (size_t)n);
        if (sb.len > HEADLESS_STDIN_MAX) {
            fprintf(stderr, "fdx: more than 10 MB on stdin: write it to a file and name the file in the prompt\n");
            sb_free(&sb);
            return NULL;
        }
    }
    if (n < 0) fprintf(stderr, "fdx: warning: could not read stdin: %s\n", strerror(errno));
    if (sb.len && memchr(sb.s, 0, sb.len)) {
        fprintf(stderr, "fdx: stdin is not text: write it to a file and name the file in the prompt\n");
        sb_free(&sb);
        return NULL;
    }
    while (sb.len && (sb.s[sb.len - 1] == '\n' || sb.s[sb.len - 1] == '\r'))
        sb.s[--sb.len] = 0;
    if (!sb.s) sb_add(&sb, "");
    return sb.s;   /* caller frees; Sb buffer is a plain malloc'd string */
}

/* A picture of a message, as an attachment of the session (see tui_send). Its
 * bytes decide what it is. NULL, with the reason in `why`: it cannot be sent. */
static JVal *picture(JVal *block, size_t *sent, char *why, size_t whyn) {
    JVal *src = j_obj_get(block, "source");
    const char *data = j_as_str(j_obj_get(src, "data"), "");
    if (strcmp(j_as_str(j_obj_get(src, "type"), ""), "base64")) {
        snprintf(why, whyn, "its source is not of the type base64");
        return NULL;
    }
    const char *type = NULL;
    char *b64 = media_check_image(data, &type, why, whyn);
    if (b64 && *sent + strlen(b64) > IMAGES_MESSAGE_MAX) {
        snprintf(why, whyn, "the pictures of one message are too large together; send it with the next one");
        free(b64);
        b64 = NULL;
    }
    if (!b64) return NULL;
    *sent += strlen(b64);
    JVal *o = j_obj();
    j_obj_set(o, "name", j_str("image"));
    j_obj_set(o, "kind", j_str("image"));
    j_obj_set(o, "media_type", j_str(type));
    j_obj_set(o, "data", j_str(b64));
    free(b64);
    return o;
}

/* A user message of stream-json input. */
typedef struct { char *text; JVal *pictures; JVal *replay; } UserLine;

/* Reads one line. 1 = user message (*out owned), 0 = valid JSON but not a user
 * message, -1 = invalid JSON. */
static int user_line(Run *r, const char *line, UserLine *out) {
    memset(out, 0, sizeof *out);
    JVal *o = j_parse(line, strlen(line));
    if (!o) return -1;
    if (o->t != J_OBJ) { j_free(o); return 0; }

    JVal *msg = j_obj_get(o, "message");
    JVal *content = msg ? j_obj_get(msg, "content") : j_obj_get(o, "content");
    const char *type = j_as_str(j_obj_get(o, "type"), "");
    if (!*type && msg) type = j_as_str(j_obj_get(msg, "role"), "");
    if ((strcmp(type, "user") != 0 && strcmp(type, "human") != 0) || !content) {
        j_free(o);
        return 0;
    }

    Sb sb;
    sb_init(&sb);
    size_t sent = 0;
    int images_ok = config_supports_images(r->cfg);
    if (content->t == J_STR) sb_add(&sb, j_as_str(content, ""));
    for (size_t i = 0; content->t == J_ARR && i < j_arr_len(content); i++) {
        JVal *b = j_arr_get(content, i);
        const char *kind = j_as_str(j_obj_get(b, "type"), "");
        if (b->t == J_STR) sb_add(&sb, j_as_str(b, ""));
        else if (!strcmp(kind, "text")) sb_add(&sb, j_as_str(j_obj_get(b, "text"), ""));
        else if (!strcmp(kind, "image")) {
            char why[400] = "the current provider does not support image input";
            JVal *at = images_ok ? picture(b, &sent, why, sizeof why) : NULL;
            if (at) {
                if (!out->pictures) out->pictures = j_arr();
                j_arr_add(out->pictures, at);
                continue;
            }
            fprintf(stderr, "fdx: warning: a picture was not sent: %s\n", why);
            sb_addf(&sb, "\n\n[Image: not sent: %s]", why);
        } else fprintf(stderr, "fdx: warning: a block of the type '%.40s' in a message was left out\n", kind);
    }
    if (r->o->replay && !j_as_bool(j_obj_get(o, "isSynthetic"), 0)) {
        JVal *same = msg ? j_obj_take(o, "message") : j_obj(), *uuid = j_obj_take(o, "uuid");
        if (!msg) j_obj_set(same, "content", j_obj_take(o, "content"));
        if (!j_obj_get(same, "role")) j_obj_set(same, "role", j_str("user"));
        out->replay = j_obj();
        j_obj_set(out->replay, "type", j_str("user"));
        j_obj_set(out->replay, "message", same);
        j_obj_set(out->replay, "isReplay", j_bool(1));
        if (uuid && uuid->t == J_STR) j_obj_set(out->replay, "uuid", uuid);
        else j_free(uuid);
    }
    j_free(o);
    if (!sb.s) sb_add(&sb, "");
    out->text = sb.s;
    return 1;
}

/* ------------------------------------------------------------------ */
/* one turn                                                            */
/* ------------------------------------------------------------------ */

/* Adds one text of the agent to the answer. After a tool call a new text
 * replaces what was said before it; fdx's own note is left out. */
static void add_answer(Sb *sb, const char *text, int *after_tool) {
    const char *p = text ? text : "";
    while (*p == '\n') p++;
    if (!*p || !strncmp(p, FDX_COMPACT_NOTE, sizeof FDX_COMPACT_NOTE - 1)) return;
    if (!strncmp(p, FDX_SWITCH_NOTE, sizeof FDX_SWITCH_NOTE - 1)) return;
    if (*after_tool) sb_clear(sb);
    *after_tool = 0;
    if (sb->len) sb_add(sb, "\n\n");
    sb_add(sb, text);
}

static char *collect_answer_mirror(TuiSession *t, size_t base) {
    Sb last;
    sb_init(&last);
    int after_tool = 0;
    for (size_t i = base; i < t->conv.n; i++) {
        Msg *m = t->conv.msgs[i];
        if (m->type == MSG_ACTIVITY) after_tool = 1;
        if (m->type == MSG_AGENT) add_answer(&last, m->text, &after_tool);
    }
    if (!last.s) sb_add(&last, "");
    return last.s;
}

/* Authoritative final text: the session's own history (the live delta stream
 * can still have an unsent tail when the completed event is observed). Also
 * emits one assistant event per agent message for stream-json output. */
static char *collect_answer(Run *r, size_t base) {
    TuiSession *t = r->t;
    JVal *hist = NULL;
    int ok = 0;
    if (t->cl &&
        ipc_client_request(t->cl, "agent.get_history", j_obj(), 3000, &ok, &hist) == 0 && ok) {
        tui_pump(t, 0);             /* what the session told before that answer */
        take_told(r);
        emit_forked(r);
        size_t n = j_arr_len(hist), start = 0;
        for (size_t i = 0; i < n; i++) {
            JVal *m = j_arr_get(hist, i);
            if (!strcmp(j_as_str(j_obj_get(m, "type"), ""), "user")) start = i + 1;
        }
        if (r->by_itself && r->seen <= n && r->seen > start) start = r->seen;    /* no prompt began it */
        r->seen = n;
        /* as documented, the result is the final text: what was said between
         * the tool calls is in the assistant events */
        Sb last;
        sb_init(&last);
        int after_tool = 0;
        for (size_t i = start; i < n; i++) {
            JVal *m = j_arr_get(hist, i);
            const char *type = j_as_str(j_obj_get(m, "type"), "");
            if (!strcmp(type, "activity")) {
                const char *row = j_as_str(j_obj_get(m, "summary"), "");
                if (strstr(row, TOOLS_LEFT_OUT)) fprintf(stderr, "fdx: warning: %s\n", row);
                else after_tool = 1;
            }
            int thought = !strcmp(type, "thinking");
            if (!thought && strcmp(type, "agent")) continue;
            const char *text = j_as_str(j_obj_get(m, "text"), "");
            if (!thought) 
                add_answer(&last, strcmp(r->o->format, "text") ? text : j_as_str(j_obj_get(m, "shown"), text), &after_tool);
            emit_said(r, (int)j_as_long(j_obj_get(m, "id"), 0), text, thought);     /* what it did not tell */
        }
        emit_stopped(r);
        j_free(hist);
        if (!last.s) sb_add(&last, "");
        return last.s;
    }
    j_free(hist);
    take_told(r);
    emit_forked(r);
    emit_stopped(r);
    return collect_answer_mirror(t, base);
}

/* Why the prompt did not reach the model (malloc'd), or NULL. */
static char *prompt_blocked(TuiSession *t) {
    int ok = 0;
    JVal *resp = NULL;
    char *why = NULL;
    if (ipc_client_request(t->cl, "agent.get_status", j_obj(), 2000, &ok, &resp) == 0 && ok) {
        const char *e = j_as_str(j_obj_get(resp, "last_error"), "");
        if (!strncmp(e, HOOK_BLOCKED_PROMPT, strlen(HOOK_BLOCKED_PROMPT)) ||
            !strncmp(e, SKILL_NOT_RUN, strlen(SKILL_NOT_RUN))) why = xstrdup(e);
    }
    j_free(resp);
    return why;
}

/* A command that did its work here: its text is the result. */
static int command_done(Run *r, const HeadlessCmdOut *o) {
    int bad = o->kind == HCMD_ERROR;
    r->error = bad ? o->text : NULL;
    r->command = o->name;
    if (o->compacted >= 0 && r->stream_out) {
        JVal *line = j_obj(), *meta = j_obj();
        j_obj_set(meta, "trigger", j_str("manual"));
        j_obj_set(meta, "pre_tokens", j_num((double)o->compacted));
        j_obj_set(line, "type", j_str("system"));
        j_obj_set(line, "subtype", j_str("compact_boundary"));
        j_obj_set(line, "compact_metadata", meta);
        emit_line(r, line, 0);
    }
    if (bad) fprintf(stderr, "fdx: %s\n", o->text);
    else emit_assistant(r, o->text, (int)++r->uuid_seq, "text");
    emit_result(r, bad ? "error_during_execution" : "success", bad && !strcmp(r->o->format, "text") ? "" : o->text, bad, 0);
    r->error = r->command = NULL;
    return bad || r->out_lost;
}

/* prompt NULL: the turn began by itself (wait_background) */
static int run_turn(Run *r, const char *prompt, int turn_no) {
    TuiSession *t = r->t;
    size_t base = t->conv.n;
    int queued = 0;
    unsigned begun = prompt ? t->turns_begun : r->begun;
    r->part = r->part_open = 0;
    free(r->part_said);
    r->part_said = NULL;
    r->error = NULL;
    r->texts = r->thoughts = 0;
    free(r->stopped);
    r->stopped = NULL;
    r->stopped_early = 0;
    if (prompt) t->status = AG_IDLE;             /* the end of an earlier turn is not the end of this one */
    char refused[256] = "";          /* why a skill or a goal cannot run */
    int send_rc = 0;
    if (prompt) {
        HeadlessCmd at = { t, r->project, r->session_id, r->cfg, r->style };
        HeadlessCmdOut cmd = headless_command(&at, prompt);
        if (cmd.kind == HCMD_TEXT || cmd.kind == HCMD_ERROR) {
            int rc = command_done(r, &cmd);
            headless_command_free(&cmd);
            return rc;
        }
        if (cmd.kind == HCMD_SKILL) send_rc = tui_run_skill(t, cmd.name, cmd.text, refused, sizeof refused);
        else if (cmd.kind == HCMD_GOAL) {               /* the turns toward it are one run */
            JVal *set = tui_goal(t, NULL, cmd.text, refused, sizeof refused);
            send_rc = set ? 0 : -1;
            j_free(set);
        } else { send_rc = tui_send(t, cmd.text ? cmd.text : prompt, NULL, r->pictures, &queued); r->pictures = NULL; }
        headless_command_free(&cmd);
        if (r->pictures) fprintf(stderr, "fdx: warning: a command takes no pictures: those of this message were not sent\n");
        j_free(r->pictures);
        r->pictures = NULL;
    }

    int done = 0, failed = 0, interrupted = 0, timed_out = 0, lost = 0, no_host = 0;
    if (send_rc != 0) {
        failed = 1;
    } else {
        long limit = timeout_ms();
        int64_t deadline = now_ms() + (limit ? limit : HEADLESS_SILENCE_MS);
        struct pollfd out = { .fd = STDOUT_FILENO, .events = POLLOUT };   /* macOS tells nothing without one */
        while (now_ms() < deadline) {
            if (g_interrupted) { interrupted = 1; tui_interrupt(t); break; }
            if (tui_pump(t, HEADLESS_PUMP_MS) && !limit) deadline = now_ms() + HEADLESS_SILENCE_MS;
            long wait = emit_retries(r);
            if (wait && !limit) deadline = now_ms() + wait + HEADLESS_SILENCE_MS;
            part_pump(r, base);
            /* the reader of the pipe has gone */
            if (poll(&out, 1, 0) > 0 && (out.revents & (POLLERR | POLLHUP))) {
                r->out_lost = 1;
                interrupted = 1;
                tui_interrupt(t);
                break;
            }
            if (t->appr_pending) {
                int told = answer_question(r);
                if (told < 0) { no_host = 1; tui_interrupt(t); break; }
                if (told && !limit) deadline = INT64_MAX;       /* a person may take their time */
            }
            take_told(r);
            /* until ours has begun, an end is that of the turn before: a
             * resumed session still reports how it was left */
            if (t->turns_begun == begun && !queued && t->responds) continue;
            if (t->status == AG_DONE) { done = 1; break; }
            if (t->status == AG_FAILED) { failed = 1; break; }
            if (t->status == AG_STOPPED) { interrupted = 1; break; }
            if (!t->responds) { lost = 1; break; }
        }
        if (!done && !failed && !interrupted && !lost && !no_host) timed_out = 1;
    }

    /* flush the final deltas after an interrupt/timeout before reading text */
    if (no_host) { r->no_host = 1; return 1; }      /* as documented: no answer */
    if (interrupted || timed_out) {
        for (int i = 0; i < 10; i++) tui_pump(t, 0);
        if (timed_out) tui_interrupt(t);
    }

    if (g_interrupted == SIGTERM || g_interrupted == SIGHUP) return 128 + g_interrupted;
    char *answer = collect_answer(r, base);
    const char *why = send_rc != 0 && *refused ? refused
                    : send_rc != 0 ? (strlen(prompt) > 4000000 ? "the prompt is too long to send" :
                                      t->is_controller ? "could not send the prompt" :
                                      "this conversation is open in another terminal")
                    : timed_out   ? "timed out waiting for the agent"
                    : lost        ? "the session stopped responding"
                    : failed      ? "the agent failed"
                    : r->out_lost ? "nothing reads the output any more"
                    : interrupted ? "interrupted"
                    : NULL;
    TurnLimit hit = failed && send_rc == 0 ? (TurnLimit)t->turn_limit : LIMIT_NOT;
    r->limited = hit == LIMIT_TURNS || hit == LIMIT_SCHEMA;
    if (t->turns > 0) turn_no = t->turns;       /* as documented: the answers of the model */
    if (hit != LIMIT_NOT) {
        static const char *const SUBTYPE[] = {
            [LIMIT_TURNS] = "error_max_turns", [LIMIT_BUDGET] = "error_max_budget_usd",
            [LIMIT_PRICE] = "error_during_execution", [LIMIT_SCHEMA] = "error_max_structured_output_retries",
        };
        char text[200];
        if (hit == LIMIT_TURNS) snprintf(text, sizeof text, "reached --max-turns (%d)", r->o->max_turns);
        else if (hit == LIMIT_BUDGET) snprintf(text, sizeof text, "reached --max-budget-usd (%g)", run_options()->max_budget);
        else if (hit == LIMIT_SCHEMA) snprintf(text, sizeof text, "the model gave no answer that fits --json-schema");
        else snprintf(text, sizeof text, "--max-budget-usd cannot be kept: the price of %s is not known; "
                      "set it with modelPricing in your settings", model_name(r));
        fprintf(stderr, "fdx: %s\n", text);
        r->error = text;
        emit_result(r, SUBTYPE[hit], "", 1, turn_no);
        r->error = NULL;
        free(answer);
        return 1;
    }
    if (done && run_options()->schema) {
        JVal *stats = tui_context_stats(t);
        r->structured = j_obj_take(stats, "structured_output");
        j_free(stats);
        /* nobody reads the text beside it, but a script may read the text */
        if (r->structured && (!*answer || !strcmp(r->o->format, "text"))) {
            free(answer);
            answer = j_dump(r->structured);
        }
        if (!strcmp(r->o->format, "text")) { j_free(r->structured); r->structured = NULL; }
    }
    /* a prompt that a hook refused says so: there is no answer to look at */
    char *blocked = failed && send_rc == 0 ? prompt_blocked(t) : NULL;
    if (blocked) why = blocked;
    if (why) fprintf(stderr, "fdx: %s\n", why);

    if (r->stopped) fprintf(stderr, "fdx: %s\n", r->stopped);

    /* a failure begins with a line break in the history; one without a text
     * says what it was */
    const char *said = answer;
    while (!done && *said == '\n') said++;
    if (why && !*said && strcmp(r->o->format, "text")) said = why;
    if (r->stopped && !*said && strcmp(r->o->format, "text")) said = r->stopped;
    /* as documented, an error of the API has the subtype "success" */
    emit_result(r, done || (failed && send_rc == 0) ? "success" : "error_during_execution",
                said, !done, turn_no);
    free(answer);
    free(blocked);
    if (g_interrupted) return 130;
    return done && !r->out_lost ? 0 : 1;
}

/* Between two turns a subagent may still work, and ask. -1: the run ends. */
static int look_after(Run *r, int ms) {
    tui_pump(r->t, ms);
    if (r->t->appr_pending && answer_question(r) < 0) r->no_host = 1;
    if (r->t->turns_begun == r->begun) take_told(r);    /* else it belongs to the turn that began */
    return r->no_host ? -1 : 0;
}

/* The next line of stdin (malloc'd) without its end; NULL: there is none. */
static char *next_line(Run *r, Sb *in) {
    r->begun = r->t->turns_begun;
    for (int over = 0; !g_interrupted; ) {
        char *nl = in->len ? memchr(in->s, '\n', in->len) : NULL;
        if (nl || (over && in->len)) {
            size_t n = nl ? (size_t)(nl - in->s) : in->len, gone = nl ? n + 1 : n;
            char *line = xstrndup(in->s, n);
            memmove(in->s, in->s + gone, in->len - gone);
            in->len -= gone;
            in->s[in->len] = 0;
            return line;
        }
        if (over) break;
        struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
        if (poll(&pfd, 1, HEADLESS_PUMP_MS) <= 0) {
            if (look_after(r, 0) < 0) break;
            continue;
        }
        char buf[65536];
        ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) over = 1;
        else sb_addn(in, buf, (size_t)n);
    }
    return NULL;
}

/* As documented, the run stays while commands of the main agent are in the
 * background, each until its time limit, and up to 10 minutes after the last
 * turn for subagents and Monitors. The model answers once more when one ends;
 * what still runs at the limit is stopped, which is no failure. */
static int wait_background(Run *r, int rc) {
    TuiSession *t = r->t;
    const char *given = getenv("CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS");
    long ceiling = given && !strcmp(given, "0") ? 0 : env_number("CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS", 600000);
    int64_t since = now_ms(), told = 0;
    while (t->cl && t->responds && !r->out_lost) {
        JVal *owed = NULL;
        int ok = 0;
        r->begun = t->turns_begun;
        t->status = AG_IDLE;
        if (g_interrupted || ipc_client_request(t->cl, "agent.await_background", j_obj(), 3000, &ok, &owed) != 0 || !ok) {
            j_free(owed);
            break;
        }
        long commands = j_as_long(j_obj_get(owed, "commands"), 0), watches = j_as_long(j_obj_get(owed, "watches"), 0);
        long agents = j_as_long(j_obj_get(owed, "agents"), 0);
        int working = j_as_bool(j_obj_get(owed, "working"), 0);
        char *names = xstrdup(j_as_str(j_obj_get(owed, "names"), ""));
        j_free(owed);
        for (int i = 0; i < 5 && t->turns_begun == r->begun && !g_interrupted; i++)
            if (look_after(r, HEADLESS_PUMP_MS) < 0) { free(names); return 1; }
        if (t->turns_begun != r->begun || working) free(names);
        if (t->turns_begun != r->begun) {
            r->by_itself = 1;
            rc = run_turn(r, NULL, ++r->turns);
            if (rc != 0) return rc;         /* also a limit such as --max-budget-usd */
            since = now_ms();
            told = 0;
            continue;
        }
        if (working) continue;                  /* it is about to say so */
        int over = !commands && ceiling && now_ms() - since > ceiling;
        if (over && watches + agents)
            fprintf(stderr, "Background tasks still running after %g s, stopped: %s\n", (double)ceiling / 1000, names);
        if (over || !(commands + watches + agents)) { free(names); break; }
        if (!told && now_ms() - since > 5000 && isatty(STDERR_FILENO) && (!strcmp(r->o->format, "text") || !isatty(STDOUT_FILENO))) {
            told = 1;
            fprintf(stderr, "Waiting for background work to finish: %s\n", names);
        }
        free(names);
        struct pollfd out = { .fd = STDOUT_FILENO, .events = POLLOUT };
        if (poll(&out, 1, 0) > 0 && (out.revents & (POLLERR | POLLHUP))) {
            fprintf(stderr, "fdx: nothing reads the output any more\n");
            r->out_lost = 1;
        }
    }
    return g_interrupted ? 128 + g_interrupted : rc;
}

/* ------------------------------------------------------------------ */
/* session setup                                                       */
/* ------------------------------------------------------------------ */

static int session_lives(SessionManager *mgr, const char *id) {
    ManagedSession *s = smgr_find(mgr, id);
    return s && s->responds;
}

/* The session of this run ends with it; one that ran before goes on. */
static void end_session(Run *r, SessionManager *mgr) {
    if (r->t) { tui_detach(r->t); tui_free(r->t); r->t = NULL; }
    if (r->session_id[0] && !r->shared) smgr_stop(mgr, r->session_id, 5000);
}

/* The setting "agent", for a new conversation. */
static void warn_setting_agent(const char *project, const char *name) {
    AgentSet set;
    char *passed;
    if (!*name || run_options()->agent) return;
    agents_discover(&set, project, project_trust_level(project, 1), 1, NULL);
    if ((passed = agents_passed_over(&set, name))) fprintf(stderr, "fdx: warning: %s\n", passed);
    free(passed);
    agents_free(&set);
}

/* The conversation ran as an agent whose limits do not hold any more: the
 * session says it in its transcript, which nobody sees here. */
static void warn_agent(const char *project, const char *name) {
    if (!name || !*name || run_options()->agent) return;        /* main() has looked at --agent */
    AgentSet set;
    agents_discover(&set, project, project_trust_level(project, 1), 1, NULL);
    if (!agents_find(&set, name)) {
        char *said = agents_gone_text(name, project);
        fprintf(stderr, "fdx: warning: %s\n", said);
        free(said);
    }
    char *passed = agents_passed_over(&set, name);
    if (passed) fprintf(stderr, "fdx: warning: %s\n", passed);
    free(passed);
    agents_free(&set);
}

/* Says which remote server of the project this run cannot reach, and which
 * server does not get a variable that its entry names. */
static void tell_project_servers(TuiSession *t) {
    int ok = 0;
    JVal *st = NULL;
    if (ipc_client_request(t->cl, "mcp.status", j_obj(), 3000, &ok, &st) == 0 && ok)
        for (size_t i = 0; i < j_arr_len(st); i++) {
            JVal *s = j_arr_get(st, i);
            const char *origin = j_as_str(j_obj_get(s, "origin"), ""), *why = j_as_str(j_obj_get(s, "problem"), "");
            int project = j_as_bool(j_obj_get(s, "project"), 0);
            if (j_as_bool(j_obj_get(s, "helper_off"), 0) && !j_as_bool(j_obj_get(s, "disabled"), 0))
                fprintf(stderr, "fdx: warning: MCP server '%s': headersHelper not run: this folder has not been trusted itself; "
                        "start fdx here and agree, or `fdx trust grant`\n", j_as_str(j_obj_get(s, "name"), ""));
            if (j_as_bool(j_obj_get(s, "needs_auth"), 0)) {
                fprintf(stderr, "fdx: warning: MCP server '%s' (%s) needs authentication, so this run is without its tools; "
                        "`fdx mcp login %s` signs in\n", j_as_str(j_obj_get(s, "name"), ""), origin,
                        j_as_str(j_obj_get(s, "name"), ""));
                continue;
            }
            if (*origin && !j_as_bool(j_obj_get(s, "disabled"), 0) &&
                ((project && !j_as_bool(j_obj_get(s, "alive"), 0)) || j_as_bool(j_obj_get(s, "withheld"), 0)))
                fprintf(stderr, "fdx: warning: MCP server '%s'%s (%s): %s\n", j_as_str(j_obj_get(s, "name"), ""),
                        project ? " of this project" : "", origin, *why ? why : "not connected");
        }
    j_free(st);
}

static int open_session(Run *r, SessionManager *mgr) {
    const HeadlessOpts *o = r->o;
    char id[FDX_SESSION_ID_LEN + 1] = "";
    int src, unknown = 0;
    smgr_discover(mgr);              /* what runs now is somebody's session */

    if (o->resume_id || o->continue_latest) {
        char from[FDX_SESSION_ID_LEN + 1] = "";
        if (o->resume_id) {
            src = smgr_find_ref(mgr, r->from, o->resume_id, from);
            unknown = src == SMGR_ERR_NOTFOUND;      /* no id, and nobody's name */
        } else {
            StoredSession *v = NULL;
            size_t n = 0;
            if (smgr_list_persisted(mgr, r->project, &v, &n) < 0 || n == 0) {
                free(v);
                fprintf(stderr, "fdx: no saved conversation to continue in %s\n",
                        r->project);
                return 1;
            }
            snprintf(from, sizeof from, "%.8s", v[0].id);
            free(v);
            src = SMGR_OK;
        }
        if (src == SMGR_OK && o->fork) {
            char copy[FDX_SESSION_ID_LEN + 1];
            src = smgr_fork(r->from, from, r->project, o->session_id, copy);
            if (src == SMGR_OK) epersist_copy_terms(r->project, from, copy);
            memcpy(from, copy, sizeof from);
        }
        r->shared = src == SMGR_OK && session_lives(mgr, from);
        if (src == SMGR_OK && run_prompt_kept(r->project, from))
            fprintf(stderr, "fdx: warning: this conversation keeps the system prompt it began with until "
                            "it is compacted (--system-prompt-snapshot off changes that)\n");
        char *agent = src == SMGR_OK && !r->shared ? epersist_agent(r->project, from) : NULL;
        warn_agent(r->project, agent);
        free(agent);
        if (src == SMGR_OK) src = smgr_resume(mgr, r->project, from, id);
        if (src != SMGR_OK && o->resume_id && !g_interrupted) {
            fprintf(stderr, "fdx: cannot resume '%s': %s\n", o->resume_id, smgr_strerror(src));
            return unknown ? 2 : 1;
        }
    } else if (o->session_id) {
        char want[FDX_SESSION_ID_LEN + 1];
        src = smgr_id_from_text(r->project, o->session_id, want);
        r->shared = src == SMGR_OK && session_lives(mgr, want);
        if (src == SMGR_OK) src = smgr_start_id(mgr, r->project, NULL, want, id);
        if (src == SMGR_OK && !run_options()->no_save) smgr_note_uuid(r->project, id, o->session_id);
    } else {
        src = smgr_create(mgr, r->project, NULL, id);
    }

    if (src != SMGR_OK && g_interrupted) return 128 + g_interrupted;
    if (src != SMGR_OK) {
        fprintf(stderr, "fdx: session creation failed: %s\n", smgr_strerror(src));
        return 1;
    }
    snprintf(r->session_id, sizeof r->session_id, "%s", id);

    char sock[700] = "";
    if (smgr_socket_path(mgr, id, sock, sizeof sock) != SMGR_OK) {
        fprintf(stderr, "fdx: session %s has an invalid socket path\n", id);
        end_session(r, mgr);
        return 1;
    }

    r->t = tui_new(id, r->project, "", 0);
    char err[256] = "";
    if (tui_attach(r->t, sock, err, sizeof err) != 0) {
        fprintf(stderr, "fdx: %s\n", err[0] ? err : "could not attach to the session");
        end_session(r, mgr);
        return 1;
    }
    TuiEffort e;                    /* documented: with plain text, a level that is cut is named */
    if (run_options()->effort && !strcmp(r->o->format, "text") && tui_effort(r->t, NULL, &e) == 0 &&
        e.wanted == run_options()->effort && e.level && e.level < e.wanted)
        fprintf(stderr, "fdx: warning: --effort %s is not available here, this run works at %s\n",
                effort_name(e.wanted), effort_name(e.level));
    return 0;
}

/* The permission mode of the run: the option, else the setting. The caller has
 * checked the option; a setting that names no mode counts as manual, with a
 * warning, as in the interactive program. */
static UxMode run_mode(const HeadlessOpts *o, const Config *eff) {
    int m = ux_mode_from_name(o->permission_mode ? o->permission_mode : eff->perm_default_mode);
    if (m < 0) {
        if (eff->perm_default_mode[0])
            fprintf(stderr, "fdx: warning: unknown permission mode '%s' in the settings; using manual\n",
                    eff->perm_default_mode);
        return UX_MODE_MANUAL;
    }
    if (m == UX_MODE_BYPASS && eff->perm_disable_bypass) {
        fprintf(stderr, "fdx: warning: bypass permissions is disabled by settings; using manual\n");
        return UX_MODE_MANUAL;
    }
    if (m == UX_MODE_AUTO && eff->perm_disable_auto) {
        fprintf(stderr, "fdx: warning: auto mode is disabled by settings; using manual\n");
        return UX_MODE_MANUAL;
    }
    return (UxMode)m;
}

/* ------------------------------------------------------------------ */
/* entry point                                                         */
/* ------------------------------------------------------------------ */

int headless_main(const char *project, const char *prompt_arg,
                  const HeadlessOpts *opts) {
    HeadlessOpts defaults;
    if (!opts) { headless_opts_init(&defaults); opts = &defaults; }

    Run r;
    memset(&r, 0, sizeof r);
    catch_signals();
    r.o = opts;
    r.started = now_ms();
    r.stream_out = opts->format && !strcmp(opts->format, "stream-json");
    const char *format = opts->format && *opts->format ? opts->format : "text";
    const char *input_format = opts->input_format && *opts->input_format
                             ? opts->input_format : "text";

    if (strcmp(format, "text") != 0 && strcmp(format, "json") != 0 &&
        strcmp(format, "stream-json") != 0) {
        fprintf(stderr, "fdx: unknown --output-format '%s' "
                        "(expected text, json or stream-json)\n", format);
        return 2;
    }
    if (strcmp(input_format, "text") != 0 && strcmp(input_format, "stream-json") != 0) {
        fprintf(stderr, "fdx: unknown --input-format '%s' "
                        "(expected text or stream-json)\n", input_format);
        return 2;
    }
    if (opts->max_turns < 0) {
        fprintf(stderr, "fdx: --max-turns must be a positive number\n");
        return 2;
    }

    if (opts->permission_mode && ux_mode_from_name(opts->permission_mode) < 0) {
        fprintf(stderr, "fdx: unknown --permission-mode '%s' (expected default, manual, acceptEdits, "
                        "plan, auto, dontAsk or bypassPermissions)\n", opts->permission_mode);
        return 2;
    }

    if (rules_parse("--allowed-tools", opts->allowed_tools, r.allow, &r.nallow) != 0 ||
        rules_parse("--disallowed-tools", opts->disallowed_tools, r.deny, &r.ndeny) != 0) {
        rules_free(r.allow, r.nallow);
        rules_free(r.deny, r.ndeny);
        return 2;
    }

    /* ---- resolve the prompt up front in text mode ---- */
    char *prompt = NULL;
    int stream_in = !strcmp(input_format, "stream-json");
    if (!stream_in) {
        if (prompt_arg && strcmp(prompt_arg, "-") != 0) {
            prompt = xstrdup(prompt_arg);
            /* what is piped in belongs to the prompt */
            char *piped = isatty(STDIN_FILENO) ? NULL : read_stdin_all(1);
            if (!piped && !isatty(STDIN_FILENO)) {
                free(prompt);
                rules_free(r.allow, r.nallow);
                rules_free(r.deny, r.ndeny);
                return g_interrupted ? 128 + g_interrupted : 1;
            }
            if (piped && *piped) {
                char *both = xstrdupf("%s\n\n%s", prompt, piped);
                free(prompt);
                prompt = both;
            }
            free(piped);
        } else {
            if (isatty(STDIN_FILENO)) {
                fprintf(stderr, "fdx: no prompt given "
                                "(pass one as an argument or pipe it on stdin)\n");
                rules_free(r.allow, r.nallow);
                rules_free(r.deny, r.ndeny);
                return 2;
            }
            prompt = read_stdin_all(0);
            if (!prompt || g_interrupted) {
                free(prompt);
                rules_free(r.allow, r.nallow);
                rules_free(r.deny, r.ndeny);
                return g_interrupted ? 128 + g_interrupted : 1;
            }
        }
        if (!prompt || !*prompt) {
            fprintf(stderr, "fdx: empty prompt\n");
            free(prompt);
            rules_free(r.allow, r.nallow);
            rules_free(r.deny, r.ndeny);
            return 2;
        }
    } else if (prompt_arg && strcmp(prompt_arg, "-") != 0) {
        fprintf(stderr, "fdx: --input-format stream-json reads its prompts from stdin; "
                        "the prompt '%s' would not be sent\n", prompt_arg);
        rules_free(r.allow, r.nallow);
        rules_free(r.deny, r.ndeny);
        return 2;
    } else if (isatty(STDIN_FILENO)) {
        fprintf(stderr, "fdx: --input-format stream-json needs piped stdin\n");
        rules_free(r.allow, r.nallow);
        rules_free(r.deny, r.ndeny);
        return 2;
    }

    /* ---- project directory ---- */
    char proj[PATH_MAX];
    if (!project || !*project) project = ".";
    if (!realpath(project, proj) || !fs_is_dir(proj)) {
        fprintf(stderr, "fdx: '%s' is not a directory\n", project);
        free(prompt);
        rules_free(r.allow, r.nallow);
        rules_free(r.deny, r.ndeny);
        return 1;
    }
    char launch[PATH_MAX], home[PATH_MAX];
    snprintf(launch, sizeof launch, "%s", proj);
    snprintf(home, sizeof home, "%s", proj);
    if (opts->resume_id) {
        /* an id works from any folder: the settings, the trust and the tools
         * are then those of the session's own */
        Config none;
        SessionManager look;
        config_load(&none, NULL);
        int rc = smgr_init(&look, &none);
        if (rc == SMGR_OK) {
            rc = smgr_locate(&look, launch, opts->resume_id, home, sizeof home);
            smgr_free(&look);
        }
        if (rc == SMGR_ERR_NOTFOUND || rc == SMGR_ERR_AMBIGUOUS) {
            if (rc == SMGR_ERR_NOTFOUND) fprintf(stderr, "No conversation found with session ID: %s\n", opts->resume_id);
            else fprintf(stderr, "fdx: cannot resume '%s': %s\n", opts->resume_id, smgr_strerror(rc));
            free(prompt);
            rules_free(r.allow, r.nallow);
            rules_free(r.deny, r.ndeny);
            return 1;
        }
        if (opts->fork) {
            /* the copy works here */
        } else if (fs_is_dir(home)) {
            snprintf(proj, sizeof proj, "%s", home);
            if (strcmp(proj, launch))
                fprintf(stderr, "fdx: the session works in its own folder, %s\n", proj);
        } else if (smgr_bring(home, opts->resume_id, launch) == SMGR_OK) {
            fprintf(stderr, "fdx: the session's folder %s is gone; it goes on in %s\n", home, launch);
            snprintf(home, sizeof home, "%s", launch);
        }
    }
    r.project = proj;
    static Config model;
    r.cfg = &model;
    r.from = home;

    /* ---- runtime + session ---- */
    Config cfg;
    config_load(&cfg, NULL);
    {
        /* what the session will resolve; scripts must not mistake the
         * simulator's text for a model's answer */
        static Config eff;
        config_load(&eff, NULL);
        eff.print_mode = 1;
        int trusted = trust_is_trusted(proj);
        int level = project_trust_level(proj, 1), refused = trust_refused(proj);
        config_load_settings(&eff, proj, level);
        ProjectHooks ph = project_brings(proj);
        ph.styles = 0;                  /* these wait here too, see below */
        if (run_options()->safe) {
            ph.n = ph.helper;
            ph.skills = ph.agents = ph.plugins = ph.status = 0;
        }
        Sb has; sb_init(&has);
        if (level == PROJECT_PRINT) {   /* nobody has said yes to these */
            ProjectHooks runs = ph;
            runs.n = runs.allow = runs.dirs = runs.mode = runs.other = runs.status = runs.agents = runs.plugins = runs.styles = 0;
            runs.skills = skills_project_acting(proj);
            if (run_options()->safe) runs.skills = 0;
            runs.helper = 0;                /* it waits for a yes to the folder */
            if (hooks_trusted(&eff.hooks, HOOK_SRC_PROJECT) && !hooks_off(&eff.hooks, HOOK_SRC_PROJECT)) runs.n = ph.n - ph.helper;
            config_project_has(&runs, &has);
            int taken = agents_replacing(proj, level);
            if (taken) sb_addf(&has, "%s%d agent%s in place of your own or a built-in one", has.len ? ", " : "", taken,
                               taken == 1 ? "" : "s");
            if (has.len) fprintf(stderr, "fdx: used from this project, though nobody has trusted it: %s; "
                                         "--bare leaves it out\n", has.s);
            sb_clear(&has);
        }
        if (eff.project_denied[0])
            fprintf(stderr, "⚠ settings of this project: not used: %s. " PROJECT_DENIED_WHY "\n", eff.project_denied);
        config_project_has(&ph, &has);
        if (level == PROJECT_PRINT && ph.plugins)
            fprintf(stderr, "fdx: warning: %d plugin%s of this project %s not loaded: it is not trusted; see `fdx trust grant`\n",
                    ph.plugins, ph.plugins == 1 ? "" : "s", ph.plugins == 1 ? "is" : "are");
        PluginSet plugins;
        Sb theirs;
        sb_init(&theirs);
        plugins_discover(&plugins, proj);
        for (size_t i = 0; i < plugins.n; i++) {
            const PluginEntry *e = &plugins.v[i];
            if (e->from == PLUGIN_SESSION && e->p.errors.len)
                fprintf(stderr, "fdx: warning: plugin %s: %.*s%s\n", e->id, (int)strcspn(e->p.errors.s, "\n"), e->p.errors.s,
                        e->on ? "" : " (not loaded)");
            if (e->ask) {
                char *seen = utf8_visible(e->id);
                sb_addf(&theirs, "%s%s", theirs.len ? ", " : "", seen);
                free(seen);
            }
        }
        if (theirs.len)
            fprintf(stderr, "fdx: not used, installed in Claude Code: %s; start fdx to decide, or `fdx plugin enable <name>`\n",
                    theirs.s);
        sb_free(&theirs);
        plugins_free(&plugins);
        if (!has.len) ph.waiting = 0;
        if (refused)
            fprintf(stderr, "fdx: you said no to this folder, so nothing that its files bring along is used, only what "
                            "they forbid; `fdx trust grant` opens it\n");
        if (ph.waiting && trust_hooks(proj) == TRUST_HOOKS_OFF)
            fprintf(stderr, "fdx: not used from this project: %s (%s), as you said no to its hooks; start fdx here "
                            "to decide, or `fdx trust grant` to agree\n", has.s, ph.files);
        else if (ph.waiting && (!ph.n || ph.helper || strchr(has.s, ',')))
            fprintf(stderr, "fdx: used from this project: %s (%s), though it was trusted before that covered this; "
                            "start fdx here to keep it off, or `fdx trust grant` to agree\n", has.s, ph.files);
        else if (ph.waiting)
            fprintf(stderr, "fdx: %d hook%s of this project run%s (%s), though it was trusted before that covered "
                            "hooks; start fdx here to keep them off, or `fdx trust grant` to agree\n",
                    ph.n, ph.n == 1 ? "" : "s", ph.n == 1 ? "s" : "", ph.files);
        else if (!trusted && !refused && ph.n && level == PROJECT_UNTRUSTED && !hooks_trusted(&eff.hooks, HOOK_SRC_PROJECT))
            fprintf(stderr, "fdx: %d %s%s of this project %s not run (%s): it is not trusted; see `fdx trust grant`\n",
                    ph.n, ph.helper ? "command" : "hook", ph.n == 1 ? "" : "s", ph.n == 1 ? "does" : "do", ph.files);
        sb_free(&has);
        if (!trusted && !refused && eff.project_held)
            fprintf(stderr, "fdx: warning: this directory has not been trusted, so %d setting%s "
                            "in its own files (allow rules, added folders, permission mode) "
                            "%s not used; see `fdx trust grant`\n",
                    eff.project_held, eff.project_held == 1 ? "" : "s",
                    eff.project_held == 1 ? "is" : "are");
        char *unasked = level == PROJECT_UNTRUSTED ? NULL : mcp_unasked(proj, !trusted, 1);
        if (unasked)
            fprintf(stderr, "fdx: warning: MCP servers of this project that you have not approved "
                            "start without a question: %s\n", unasked);
        free(unasked);
        unasked = level != PROJECT_UNTRUSTED || run_options()->bare ? NULL : mcp_unasked(proj, 1, 0);
        if (unasked)
            fprintf(stderr, "fdx: warning: not started from .mcp.json: %s\n", unasked);
        free(unasked);
        r.mode = run_mode(opts, &eff);
        r.none = eff.perm_deny_prompts;
        r.host = r.none ? NULL : run_options()->prompt_tool;
        model = eff;
        if (opts->model) {
#define TAKE(f) memcpy(model.f, opts->model->f, sizeof model.f)
            TAKE(provider); TAKE(default_model); TAKE(provider_base_url); TAKE(dialect); TAKE(api_key_env);
#undef TAKE
        }
        agents_announce(proj, eff.project_level, 1);
        Sb bad; sb_init(&bad);
        if (managed_settings(0)->notes)
            fprintf(stderr, "fdx: warning: about the managed settings of this machine:\n%s", managed_settings(0)->notes);
        if (perm_rules_report(&eff, &bad))
            fprintf(stderr, "fdx: warning: permission rules that are not understood:\n%s", bad.s);
        sb_clear(&bad);
        if (config_unread_report(&eff, &bad))
            fprintf(stderr, "fdx: warning: settings that restrict something and have no effect in fdx:\n%s",
                    bad.s);
        sb_free(&bad);
        if (sandbox_start_refused(&eff)) {
            fprintf(stderr, "fdx: %s\n", sandbox_start_refused(&eff));
            free(prompt);
            rules_free(r.allow, r.nallow);
            rules_free(r.deny, r.ndeny);
            return 1;
        }
        Sb box; sb_init(&box);
        if (sandbox_start_note(&eff, &box)) fprintf(stderr, "fdx: warning: %s\n", box.s);
        sb_free(&box);
        if (!opts->resume_id && !opts->continue_latest) warn_setting_agent(proj, eff.agent);
        {
            StyleSet styles;
            styles_discover(&styles, proj, eff.project_level, 1, NULL);
            const Style *style = styles_find(&styles, eff.output_style);
            char *why = styles_missing(&styles, eff.output_style);
            if (why) fprintf(stderr, "fdx: warning: %s\n", why);
            free(why);
            snprintf(r.style, sizeof r.style, "%s", style ? style->name : "default");
            styles_free(&styles);
        }
        warn_flag_rules("deny", "--disallowed-tools", r.deny, r.ndeny);
        warn_flag_rules("allow", "--allowed-tools", r.allow, r.nallow);
        if (model.login == LOGIN_NONE && !strcmp(model.provider, "mock")) {
            char *problem = provider_problem(&model, model.provider);
            fprintf(stderr, "fdx: %s\n", problem);
            free(problem);
            free(prompt);
            rules_free(r.allow, r.nallow);
            rules_free(r.deny, r.ndeny);
            return 1;
        }
        if (!strcmp(model.provider, "mock"))
            fprintf(stderr, "fdx: the built-in simulator answers, not a model.\n");
        char *order = provider_order_notice(&model);
        if (order) fprintf(stderr, "fdx: %s\n", order);
        free(order);
    }
    managed_rules(&r);
    SessionManager mgr;
    if (smgr_init(&mgr, &cfg) != 0) {
        fprintf(stderr, "fdx: runtime directory unavailable "
                        "(check FDX_RUNTIME_DIR / XDG_RUNTIME_DIR)\n");
        free(prompt);
        rules_free(r.allow, r.nallow);
        rules_free(r.deny, r.ndeny);
        return 1;
    }
    mgr.print_mode = 1;
    mgr.print_wait_ms = mcp_start_timeout(FDX_MCP_PRINT_TIMEOUT_MS);
    mgr.stop = &g_interrupted;
    /* in auto mode the session asks the classifier before us: our narrow rules
     * save that. The answer stays with us. */
    JVal *narrow = j_arr();
    for (size_t i = 0; i < r.nallow && r.mode == UX_MODE_AUTO; i++)
        if (!perm_rule_broad(r.allow[i], 0)) j_arr_add(narrow, j_str(r.allow[i]));
    mgr.unjudged = narrow;
    int rc = open_session(&r, &mgr);
    mgr.unjudged = NULL;
    j_free(narrow);
    if (rc != 0) {
        smgr_free(&mgr);
        free(prompt);
        rules_free(r.allow, r.nallow);
        rules_free(r.deny, r.ndeny);
        return rc;
    }

    tell_project_servers(r.t);
    char why[400] = "";
    if (tui_add_env_dirs(r.t, why, sizeof why) != 0) {
        fprintf(stderr, "fdx: --add-dir: %s\n", why);
        rc = 1;
    }
    tui_use_dirs(r.t);
    /* the session runs some calls without asking us: it must know what is
     * not allowed before the first prompt */
    const char *refused = NULL;
    for (size_t i = 0; i < r.ndeny && !refused; i++)
        if (tui_add_rule(r.t, NULL, "deny", r.deny[i]) != 0)
            refused = "--disallowed-tools";
    /* one that was already running did not start with our model */
    char hook[512] = "";
    if (!refused && opts->model &&
        tui_set_model(r.t, opts->model, "command", opts->model->default_model, hook, sizeof hook) != 0)
        refused = "--model";
    /* plan mode is a gate in the session, ahead of every rule */
    if (!refused && tui_set_mode(r.t, ux_mode_ipc_name(r.mode)) != 0) refused = "the permission mode";
    if (refused) {
        rc = 1;
        fprintf(stderr, "fdx: the session did not accept %s%s%s\n", refused, hook[0] ? ": " : "", hook);
        end_session(&r, &mgr);
        smgr_free(&mgr);
        free(prompt);
        rules_free(r.allow, r.nallow);
        rules_free(r.deny, r.ndeny);
        return rc;
    }

    if (opts->name) {
        char sock[700] = "", *name = name_clean(opts->name);
        smgr_socket_path(&mgr, r.session_id, sock, sizeof sock);
        if (tui_rename(r.t, sock, name) != 0 ||
            (!run_options()->no_save && smgr_rename_persisted(r.project, r.session_id, name) != 0))
            fprintf(stderr, "fdx: warning: the session could not be named\n");
        free(name);
    }

    r.t->max_turns = opts->max_turns;
    r.t->run_told = j_arr();
    emit_init(&r);

    if (g_interrupted) {
        rc = 128 + g_interrupted;
    } else if (!stream_in) {
        r.turns = 1;
        r.one_result = !strcmp(opts->format, "json");
        rc = run_turn(&r, prompt, 1);
        if (rc == 0) rc = wait_background(&r, rc);
        emit_held(&r);
    } else {
        rc = 0;
        int turns = 0, limited = 0;
        char *line = NULL;
        Sb in; sb_init(&in);
        for (; (line = next_line(&r, &in)); free(line)) {
            size_t len = strlen(line);
            while (len > 0 && line[len - 1] == '\r') line[--len] = 0;
            if (len == 0) continue;
            UserLine msg;
            int kind = user_line(&r, line, &msg);
            if (kind < 0) {
                fprintf(stderr, "fdx: invalid stream-json input line\n");
                rc = 2;
                break;
            }
            if (kind == 0) continue;   /* control/other message: ignore */
            turns++;
            r.turns = turns;
            if (msg.replay) emit_line(&r, msg.replay, 1);
            j_free(r.pictures);
            r.pictures = msg.pictures;
            rc = run_turn(&r, msg.text, turns);
            free(msg.text);
            /* the limit is that of one message: the next one has its own */
            if (rc != 0 && !r.limited) break;
            limited |= r.limited;
        }
        free(line);
        sb_free(&in);
        if (r.no_host) rc = 1;
        if (rc == 0 && turns && !g_interrupted && !r.out_lost) rc = wait_background(&r, rc);
        if (rc == 0 && turns == 0) {
            fprintf(stderr, "fdx: empty prompt\n");
            rc = 2;
        }
        if (rc == 0 && limited) rc = 1;
        if (g_interrupted) rc = 128 + g_interrupted;
        else if (r.out_lost && !rc) rc = 1;
    }

    end_session(&r, &mgr);
    smgr_free(&mgr);
    free(prompt);
    j_free(r.used);
    j_free(r.held);
    j_free(r.earlier);
    j_free(r.forked);
    j_free(r.stop);
    j_free(r.pictures);
    free(r.stopped);
    free(r.part_said);
    rules_free(r.allow, r.nallow);
    rules_free(r.deny, r.ndeny);
    for (size_t i = 0; i < r.ndenial; i++) {
        free(r.denials[i].tool);
        free(r.denials[i].id);
        j_free(r.denials[i].input);
    }
    return rc;
}

ProjectHooks project_brings(const char *project_root) {
    ProjectHooks ph = config_project_hooks(project_root);
    int trusted = trust_is_trusted(project_root), asked = trust_claude(project_root) != TRUST_HOOKS_NOT_ASKED;
    if (trusted && asked) return ph;
    ph.skills = skills_claude_acting(project_root);
    ph.agents = agents_claude_acting(project_root);
    ph.plugins = plugins_of_project(project_root);
    ph.styles = styles_in_claude(project_root);
    if (!ph.skills && !ph.agents && !ph.plugins && !ph.styles) return ph;
    ph.waiting |= trusted;
    size_t at = strlen(ph.files);
    snprintf(ph.files + at, sizeof ph.files - at, "%s.claude/", at ? ", " : "");
    return ph;
}
