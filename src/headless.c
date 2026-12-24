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
 *   --max-turns                cap the number of turns
 *   --allowed/--disallowed-tools  answer approval requests by policy
 *   --permission-mode          bypassPermissions / acceptEdits / dontAsk
 *   --session-id/--resume/--continue  continue a saved conversation
 *   --fork-session             ... in a copy of it
 *   --name, --model            of the session */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "headless.h"
#include "session/manager.h"
#include "session/session.h"
#include "tui_client.h"
#include "config.h"
#include "permissions.h"
#include "trust.h"
#include "ux.h"
#include "util.h"
#include "engine/hooks.h"
#include "ipc/json.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define HEADLESS_TIMEOUT_MS_DEFAULT 120000
#define HEADLESS_PUMP_MS 100
#define HEADLESS_MAX_RULES 64
#define HEADLESS_MAX_DENIALS 64

typedef struct { char *tool; char *target; } Denial;

typedef struct {
    const HeadlessOpts *o;
    const char *project;
    UxMode mode;            /* the permission mode in force, which the session has too */
    TuiSession *t;
    int stream_out;
    int turns;
    int64_t started;
    unsigned uuid_seq;
    char session_id[FDX_SESSION_ID_LEN + 1];
    char *allow[HEADLESS_MAX_RULES]; size_t nallow;
    char *deny[HEADLESS_MAX_RULES];  size_t ndeny;
    Denial denials[HEADLESS_MAX_DENIALS]; size_t ndenial;
} Run;

static volatile sig_atomic_t g_interrupted = 0;

static void on_sigint(int sig) {
    (void)sig;
    g_interrupted = 1;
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
    return v > 0 ? v : HEADLESS_TIMEOUT_MS_DEFAULT;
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

static int approval_rule_decision(Run *r) {
    TuiSession *t = r->t;
    const char *tool = t->appr_tool ? t->appr_tool : "";
    const char *target = t->appr_target ? t->appr_target : "";

    /* an explicit deny always wins */
    if (perm_rules_hit((const char *const *)r->deny, r->ndeny, r->project, tool, target)) return 0;
    if (t->appr_by_rule) return 0;            /* nobody is there to be asked */
    if (perm_writes_protected(tool, target, r->project)) return -1;    /* only bypass mode */
    if (perm_rules_allow((const char *const *)r->allow, r->nallow, r->project, tool, target))
        return 1;
    return -1;   /* no explicit rule: fall back to the permission mode */
}

static void record_denial(Run *r) {
    if (r->ndenial >= HEADLESS_MAX_DENIALS) return;
    TuiSession *t = r->t;
    Denial *d = &r->denials[r->ndenial++];
    d->tool = xstrdup(hooks_tool_name(t->appr_tool ? t->appr_tool : ""));
    d->target = xstrdup(t->appr_target ? t->appr_target : "");
}

/* ------------------------------------------------------------------ */
/* output events                                                       */
/* ------------------------------------------------------------------ */

static void out_line(JVal *o) {
    char *s = j_dump(o);
    if (s) {
        fputs(s, stdout);
        fputc('\n', stdout);
        fflush(stdout);
        free(s);
    }
    j_free(o);
}

/* UUID-shaped opaque id (SDK consumers treat it as opaque) */
static void uuid_for(Run *r, char *buf, size_t n) {
    unsigned seq = ++r->uuid_seq;
    snprintf(buf, n, "%08lx-%04lx-4%03x-8%03x-%012llx",
             (unsigned long)time(NULL), (unsigned long)getpid(),
             seq & 0xfff, (seq >> 12) & 0xfff,
             (unsigned long long)(((unsigned long long)now_ms() << 20) ^ seq));
}

static void emit_init(Run *r) {
    if (!r->stream_out) return;
    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("system"));
    j_obj_set(o, "subtype", j_str("init"));
    j_obj_set(o, "session_id", j_str(r->session_id));
    j_obj_set(o, "cwd", j_str(r->project));
    j_obj_set(o, "model", j_str("fdx"));
    j_obj_set(o, "permissionMode", j_str(ux_mode_ipc_name(r->mode)));
    JVal *tools = j_arr();
    static const char *names[] = { "Bash", "Read", "Write", "Edit", "Glob",
                                   "Grep", "LS", "Agent", "TaskOutput", NULL };
    for (int i = 0; names[i]; i++) j_arr_add(tools, j_str(names[i]));
    j_obj_set(o, "tools", tools);
    j_obj_set(o, "mcp_servers", j_arr());
    j_obj_set(o, "apiKeySource", j_str("none"));
    char u[48];
    uuid_for(r, u, sizeof u);
    j_obj_set(o, "uuid", j_str(u));
    out_line(o);
}

static void emit_assistant(Run *r, const char *text, int idx) {
    if (!r->stream_out || !text || !*text) return;
    JVal *msg = j_obj();
    char mid[64];
    snprintf(mid, sizeof mid, "msg_%s_%d", r->session_id, idx);
    j_obj_set(msg, "id", j_str(mid));
    j_obj_set(msg, "type", j_str("message"));
    j_obj_set(msg, "role", j_str("assistant"));
    j_obj_set(msg, "model", j_str("fdx"));
    JVal *content = j_arr();
    JVal *block = j_obj();
    j_obj_set(block, "type", j_str("text"));
    j_obj_set(block, "text", j_str(text));
    j_arr_add(content, block);
    j_obj_set(msg, "content", content);
    j_obj_set(msg, "stop_reason", j_str("end_turn"));
    JVal *usage = j_obj();
    j_obj_set(usage, "input_tokens", j_num(0));
    j_obj_set(usage, "output_tokens", j_num(0));
    j_obj_set(msg, "usage", usage);

    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("assistant"));
    j_obj_set(o, "message", msg);
    j_obj_set(o, "parent_tool_use_id", j_null());
    j_obj_set(o, "session_id", j_str(r->session_id));
    char u[48];
    uuid_for(r, u, sizeof u);
    j_obj_set(o, "uuid", j_str(u));
    out_line(o);
}

static void emit_result(Run *r, const char *subtype, const char *text,
                        int is_error, int num_turns) {
    if (!strcmp(r->o->format, "text")) {
        if (text && *text) {
            fputs(text, stdout);
            size_t n = strlen(text);
            if (text[n - 1] != '\n') fputc('\n', stdout);
        }
        fflush(stdout);
        return;
    }

    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("result"));
    j_obj_set(o, "subtype", j_str(subtype));
    j_obj_set(o, "result", j_str(text ? text : ""));
    j_obj_set(o, "session_id", j_str(r->session_id));
    j_obj_set(o, "is_error", j_bool(is_error));
    j_obj_set(o, "permissionMode", j_str(ux_mode_ipc_name(r->mode)));
    JVal *usage = j_obj();
    j_obj_set(usage, "input_tokens", j_num(0));
    j_obj_set(usage, "output_tokens", j_num(0));
    j_obj_set(o, "usage", usage);
    j_obj_set(o, "num_turns", j_num(num_turns));
    if (r->stream_out) {
        int64_t dur = now_ms() - r->started;
        j_obj_set(o, "duration_ms", j_num((double)dur));
        j_obj_set(o, "duration_api_ms", j_num((double)dur));
        j_obj_set(o, "total_cost_usd", j_num(0));
        JVal *pd = j_arr();
        for (size_t i = 0; i < r->ndenial; i++) {
            JVal *d = j_obj();
            j_obj_set(d, "tool_name", j_str(r->denials[i].tool));
            JVal *in = j_obj();
            j_obj_set(in, "target", j_str(r->denials[i].target));
            j_obj_set(d, "tool_input", in);
            j_arr_add(pd, d);
        }
        j_obj_set(o, "permission_denials", pd);
        char u[48];
        uuid_for(r, u, sizeof u);
        j_obj_set(o, "uuid", j_str(u));
    }
    out_line(o);
}

/* ------------------------------------------------------------------ */
/* prompt input                                                        */
/* ------------------------------------------------------------------ */

/* read all of stdin into a malloc'd string (trailing newline trimmed) */
static char *read_stdin_all(void) {
    Sb sb;
    sb_init(&sb);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, stdin)) > 0)
        sb_addn(&sb, buf, n);
    while (sb.len && (sb.s[sb.len - 1] == '\n' || sb.s[sb.len - 1] == '\r'))
        sb.s[--sb.len] = 0;
    if (!sb.s) sb_add(&sb, "");
    return sb.s;   /* caller frees; Sb buffer is a plain malloc'd string */
}

/* Extract a user prompt from one stream-json input line.
 * 1 = user message (*out owned), 0 = valid JSON but not a user message,
 * -1 = invalid JSON. */
static int user_text_from_line(const char *line, char **out) {
    *out = NULL;
    JVal *o = j_parse(line, strlen(line));
    if (!o) return -1;
    if (o->t != J_OBJ) { j_free(o); return 0; }

    JVal *msg = j_obj_get(o, "message");
    JVal *content = msg ? j_obj_get(msg, "content") : j_obj_get(o, "content");
    const char *type = j_as_str(j_obj_get(o, "type"), "");
    if (!*type && msg) type = j_as_str(j_obj_get(msg, "role"), "");
    if (strcmp(type, "user") != 0 && strcmp(type, "human") != 0) {
        j_free(o);
        return 0;
    }
    if (!content) { j_free(o); return 0; }

    Sb sb;
    sb_init(&sb);
    if (content->t == J_STR) {
        sb_add(&sb, j_as_str(content, ""));
    } else if (content->t == J_ARR) {
        size_t n = j_arr_len(content);
        for (size_t i = 0; i < n; i++) {
            JVal *b = j_arr_get(content, i);
            if (b->t == J_STR) { sb_add(&sb, j_as_str(b, "")); continue; }
            if (b->t != J_OBJ) continue;
            if (strcmp(j_as_str(j_obj_get(b, "type"), ""), "text") != 0) continue;
            sb_add(&sb, j_as_str(j_obj_get(b, "text"), ""));
        }
    }
    j_free(o);
    if (!sb.s) sb_add(&sb, "");
    *out = sb.s;
    return 1;
}

/* ------------------------------------------------------------------ */
/* one turn                                                            */
/* ------------------------------------------------------------------ */

/* Concatenate every assistant message added after `base` in the mirror. */
static char *collect_answer_mirror(TuiSession *t, size_t base) {
    Sb sb;
    sb_init(&sb);
    for (size_t i = base; i < t->conv.n; i++) {
        Msg *m = t->conv.msgs[i];
        if (m->type != MSG_AGENT || !m->text) continue;
        sb_add(&sb, m->text);
    }
    if (!sb.s) sb_add(&sb, "");
    return sb.s;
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
        size_t n = j_arr_len(hist), start = 0;
        for (size_t i = 0; i < n; i++) {
            JVal *m = j_arr_get(hist, i);
            if (!strcmp(j_as_str(j_obj_get(m, "type"), ""), "user")) start = i + 1;
        }
        Sb sb;
        sb_init(&sb);
        int idx = 0;
        for (size_t i = start; i < n; i++) {
            JVal *m = j_arr_get(hist, i);
            if (strcmp(j_as_str(j_obj_get(m, "type"), ""), "agent")) continue;
            const char *text = j_as_str(j_obj_get(m, "text"), "");
            sb_add(&sb, text);
            emit_assistant(r, text, ++idx);
        }
        j_free(hist);
        if (!sb.s) sb_add(&sb, "");
        return sb.s;
    }
    j_free(hist);
    return collect_answer_mirror(t, base);
}

static int run_turn(Run *r, const char *prompt, int turn_no) {
    TuiSession *t = r->t;
    size_t base = t->conv.n;
    int queued = 0;
    unsigned begun = t->turns_begun;
    int send_rc = tui_send(t, prompt, NULL, &queued);

    int done = 0, failed = 0, interrupted = 0, timed_out = 0, lost = 0;
    if (send_rc != 0) {
        failed = 1;
    } else {
        int64_t deadline = now_ms() + timeout_ms();
        while (now_ms() < deadline) {
            if (g_interrupted) { interrupted = 1; tui_interrupt(t); break; }
            tui_pump(t, HEADLESS_PUMP_MS);
            /* headless mode has no human to ask: explicit tool rules first,
             * then the permission mode (bypass/acceptEdits may approve,
             * dontAsk declines) */
            if (t->appr_pending) {
                int rule = approval_rule_decision(r);
                if (!strcmp(t->appr_kind, "plan")) {
                    /* no rule and no mode stands in for a person here */
                    record_denial(r);
                    tui_reject_ex(t, "nobody can approve a plan in this run; give it as your answer and stop");
                } else if (rule == 1) {
                    tui_approve_ex(t, 0, "allowed by headless policy");
                } else if (rule == 0) {
                    record_denial(r);
                    tui_reject_ex(t, "denied by headless policy");
                } else {
                    UxMode pm = r->mode == UX_MODE_BYPASS && t->appr_no_bypass ? UX_MODE_MANUAL : r->mode;
                    int is_edit = perm_accept_edits(t->appr_tool, t->appr_target, r->project);
                    int guarded = pm != UX_MODE_BYPASS && pm != UX_MODE_DONT_ASK &&
                                  perm_writes_protected(t->appr_tool, t->appr_target, r->project);
                    int dec = guarded ? UX_DECIDE_ASK
                                      : ux_mode_decide(pm, is_edit, t->appr_destructive);
                    if (dec == UX_DECIDE_APPROVE) {
                        tui_approve(t, 0);
                    } else {
                        record_denial(r);
                        tui_reject_ex(t, dec == UX_DECIDE_DECLINE
                                             ? "declined by permission mode"
                                             : "headless mode: approval not available");
                    }
                }
            }
            /* until ours has begun, an end is that of the turn before: a
             * resumed session still reports how it was left */
            if (t->turns_begun == begun && !queued && t->responds) continue;
            if (t->status == AG_DONE) { done = 1; break; }
            if (t->status == AG_FAILED) { failed = 1; break; }
            if (t->status == AG_STOPPED) { interrupted = 1; break; }
            if (!t->responds) { lost = 1; break; }
        }
        if (!done && !failed && !interrupted && !lost) timed_out = 1;
    }

    /* flush the final deltas after an interrupt/timeout before reading text */
    if (interrupted || timed_out) {
        for (int i = 0; i < 10; i++) tui_pump(t, 0);
        if (timed_out) tui_interrupt(t);
    }

    char *answer = collect_answer(r, base);
    const char *why = send_rc != 0 ? "could not send the prompt"
                    : timed_out   ? "timed out waiting for the agent"
                    : lost        ? "the session stopped responding"
                    : failed      ? "the agent failed"
                    : interrupted ? "interrupted"
                    : NULL;
    if (why) fprintf(stderr, "fdx: %s\n", why);

    emit_result(r, done ? "success" : "error_during_execution",
                answer, !done, turn_no);
    free(answer);
    if (interrupted) return 130;
    return done ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* session setup                                                       */
/* ------------------------------------------------------------------ */

static int open_session(Run *r, SessionManager *mgr) {
    const HeadlessOpts *o = r->o;
    char id[FDX_SESSION_ID_LEN + 1] = "";
    int src;

    if (o->resume_id || o->continue_latest) {
        char from[FDX_SESSION_ID_LEN + 1] = "";
        if (o->resume_id) {
            src = smgr_find_ref(mgr, r->project, o->resume_id, from);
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
            src = smgr_fork(r->project, from, o->session_id, copy);
            memcpy(from, copy, sizeof from);
        }
        if (src == SMGR_OK) src = smgr_resume(mgr, r->project, from, id);
        if (src != SMGR_OK && o->resume_id) {
            fprintf(stderr, "fdx: cannot resume '%s': %s\n", o->resume_id, smgr_strerror(src));
            return 1;
        }
    } else if (o->session_id) {
        char want[FDX_SESSION_ID_LEN + 1];
        src = smgr_id_from_text(r->project, o->session_id, want);
        if (src == SMGR_OK) src = smgr_start_id(mgr, r->project, NULL, want, id);
        if (src == SMGR_OK) smgr_note_uuid(r->project, id, o->session_id);
    } else {
        src = smgr_create(mgr, r->project, NULL, id);
    }

    if (src != SMGR_OK) {
        fprintf(stderr, "fdx: session creation failed: %s\n", smgr_strerror(src));
        return 1;
    }
    snprintf(r->session_id, sizeof r->session_id, "%s", id);

    char sock[700] = "";
    if (smgr_socket_path(mgr, id, sock, sizeof sock) != SMGR_OK) {
        fprintf(stderr, "fdx: session %s has an invalid socket path\n", id);
        smgr_stop(mgr, id, 5000);
        return 1;
    }

    r->t = tui_new(id, r->project, "", 0);
    char err[256] = "";
    if (tui_attach(r->t, sock, err, sizeof err) != 0) {
        fprintf(stderr, "fdx: %s\n", err[0] ? err : "could not attach to the session");
        tui_free(r->t);
        r->t = NULL;
        smgr_stop(mgr, id, 5000);
        return 1;
    }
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
        } else {
            if (isatty(STDIN_FILENO)) {
                fprintf(stderr, "fdx: no prompt given "
                                "(pass one as an argument or pipe it on stdin)\n");
                rules_free(r.allow, r.nallow);
                rules_free(r.deny, r.ndeny);
                return 2;
            }
            prompt = read_stdin_all();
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
    r.project = proj;

    /* ---- runtime + session ---- */
    Config cfg;
    config_load(&cfg, NULL);
    {
        /* what the session will resolve; scripts must not mistake the
         * simulator's text for a model's answer */
        static Config eff;
        config_load(&eff, NULL);
        int trusted = trust_is_trusted(proj);
        config_load_settings(&eff, proj, trusted ? PROJECT_TRUSTED : PROJECT_PRINT);
        if (!trusted && eff.project_held)
            fprintf(stderr, "fdx: warning: this directory has not been trusted, so %d setting%s "
                            "in its .fdx folder (allow rules, permission mode, hook trust) "
                            "%s not used; see `fdx trust grant`\n",
                    eff.project_held, eff.project_held == 1 ? "" : "s",
                    eff.project_held == 1 ? "is" : "are");
        r.mode = run_mode(opts, &eff);
        Sb bad; sb_init(&bad);
        if (perm_rules_report(&eff, &bad))
            fprintf(stderr, "fdx: warning: permission rules that are not understood:\n%s", bad.s);
        sb_free(&bad);
        warn_flag_rules("deny", "--disallowed-tools", r.deny, r.ndeny);
        warn_flag_rules("allow", "--allowed-tools", r.allow, r.nallow);
        if (!eff.provider[0] || !strcmp(eff.provider, "mock"))
            fprintf(stderr, "fdx: warning: no model provider is configured; "
                            "this answer comes from the built-in simulator\n");
    }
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
    int rc = open_session(&r, &mgr);
    if (rc != 0) {
        smgr_free(&mgr);
        free(prompt);
        rules_free(r.allow, r.nallow);
        rules_free(r.deny, r.ndeny);
        return rc;
    }

    /* the session runs some calls without asking us: it must know what is
     * not allowed before the first prompt */
    const char *refused = NULL;
    for (size_t i = 0; i < r.ndeny && !refused; i++)
        if (tui_add_rule(r.t, NULL, "deny", r.deny[i]) != 0)
            refused = "--disallowed-tools";
    /* one that was already running did not start with our model */
    if (!refused && opts->model && tui_set_model(r.t, opts->model) != 0) refused = "--model";
    /* plan mode is a gate in the session, ahead of every rule */
    if (!refused && tui_set_mode(r.t, ux_mode_ipc_name(r.mode)) != 0) refused = "the permission mode";
    if (refused) {
        rc = 1;
        fprintf(stderr, "fdx: the session did not accept %s\n", refused);
        tui_detach(r.t);
        tui_free(r.t);
        smgr_stop(&mgr, r.session_id, 5000);
        smgr_free(&mgr);
        free(prompt);
        rules_free(r.allow, r.nallow);
        rules_free(r.deny, r.ndeny);
        return rc;
    }

    if (opts->name) {
        char sock[700] = "";
        smgr_socket_path(&mgr, r.session_id, sock, sizeof sock);
        if (tui_rename(r.t, sock, opts->name) != 0 ||
            smgr_rename_persisted(r.project, r.session_id, opts->name) != 0)
            fprintf(stderr, "fdx: warning: the session could not be named\n");
    }

    /* Ctrl+C interrupts the turn instead of killing us mid-cleanup */
    struct sigaction sa, old_sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, &old_sa);
    g_interrupted = 0;

    emit_init(&r);

    if (!stream_in) {
        r.turns = 1;
        rc = run_turn(&r, prompt, 1);
    } else {
        rc = 0;
        int turns = 0;
        char *line = NULL;
        size_t cap = 0;
        ssize_t len;
        while (!g_interrupted && (len = getline(&line, &cap, stdin)) >= 0) {
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
                line[--len] = 0;
            if (len == 0) continue;
            char *text = NULL;
            int kind = user_text_from_line(line, &text);
            if (kind < 0) {
                fprintf(stderr, "fdx: invalid stream-json input line\n");
                free(text);
                rc = 2;
                break;
            }
            if (kind == 0) continue;   /* control/other message: ignore */
            if (opts->max_turns > 0 && turns >= opts->max_turns) {
                fprintf(stderr, "fdx: reached --max-turns (%d)\n", opts->max_turns);
                emit_result(&r, "error_max_turns", "", 1, turns);
                free(text);
                rc = 1;
                break;
            }
            turns++;
            r.turns = turns;
            rc = run_turn(&r, text, turns);
            free(text);
            if (rc != 0) break;
        }
        free(line);
        if (rc == 0 && turns == 0) {
            fprintf(stderr, "fdx: empty prompt\n");
            rc = 2;
        }
        if (g_interrupted) rc = 130;
    }

    sigaction(SIGINT, &old_sa, NULL);
    tui_detach(r.t);
    tui_free(r.t);
    smgr_stop(&mgr, r.session_id, 5000);
    smgr_free(&mgr);
    free(prompt);
    rules_free(r.allow, r.nallow);
    rules_free(r.deny, r.ndeny);
    for (size_t i = 0; i < r.ndenial; i++) {
        free(r.denials[i].tool);
        free(r.denials[i].target);
    }
    return rc;
}
