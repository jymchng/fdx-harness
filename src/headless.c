/* fdx - headless.c: non-interactive print mode (Claude-Code parity).
 *
 * Runs one turn against a fresh session in the project directory, reusing the
 * TUI's IPC client (attach / send / pump) but never touching the terminal:
 * no term_init, no alternate screen, no TERM/DISPLAY requirement. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "headless.h"
#include "session/manager.h"
#include "session/session.h"
#include "tui_client.h"
#include "config.h"
#include "permissions.h"
#include "ux.h"
#include "util.h"
#include "ipc/json.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HEADLESS_TIMEOUT_MS_DEFAULT 120000
#define HEADLESS_PUMP_MS 100

static volatile sig_atomic_t g_interrupted = 0;

static void on_sigint(int sig) {
    (void)sig;
    g_interrupted = 1;
}

static long timeout_ms(void) {
    const char *e = getenv("FDX_PRINT_TIMEOUT_MS");
    long v = e && *e ? atol(e) : 0;
    return v > 0 ? v : HEADLESS_TIMEOUT_MS_DEFAULT;
}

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
 * can still have an unsent tail when the completed event is observed). */
static char *collect_answer(TuiSession *t, size_t base) {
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
        for (size_t i = start; i < n; i++) {
            JVal *m = j_arr_get(hist, i);
            if (strcmp(j_as_str(j_obj_get(m, "type"), ""), "agent")) continue;
            sb_add(&sb, j_as_str(j_obj_get(m, "text"), ""));
        }
        j_free(hist);
        if (!sb.s) sb_add(&sb, "");
        return sb.s;
    }
    j_free(hist);
    return collect_answer_mirror(t, base);
}

static void print_result(const char *format, const char *text, const char *session_id,
                         int is_error, int num_turns) {
    if (!strcmp(format, "json")) {
        JVal *o = j_obj();
        JVal *usage = j_obj();
        j_obj_set(usage, "input_tokens", j_num(0));
        j_obj_set(usage, "output_tokens", j_num(0));
        j_obj_set(o, "type", j_str("result"));
        j_obj_set(o, "subtype", j_str(is_error ? "error" : "success"));
        j_obj_set(o, "result", j_str(text ? text : ""));
        j_obj_set(o, "session_id", j_str(session_id ? session_id : ""));
        j_obj_set(o, "is_error", j_bool(is_error));
        j_obj_set(o, "usage", usage);
        j_obj_set(o, "num_turns", j_num(num_turns));
        char *s = j_dump(o);
        if (s) { printf("%s\n", s); free(s); }
        j_free(o);
    } else {
        if (text && *text) {
            fputs(text, stdout);
            size_t n = strlen(text);
            if (text[n - 1] != '\n') fputc('\n', stdout);
        }
        fflush(stdout);
    }
}

int headless_main(const char *project, const char *prompt_arg, const char *format) {
    if (!format || !*format) format = "text";
    if (strcmp(format, "text") != 0 && strcmp(format, "json") != 0) {
        fprintf(stderr, "fdx: unknown --output-format '%s' (expected text or json)\n", format);
        return 2;
    }

    /* ---- resolve the prompt: argument, or stdin when piped ---- */
    char *prompt = NULL;
    if (prompt_arg && strcmp(prompt_arg, "-") != 0) {
        prompt = xstrdup(prompt_arg);
    } else {
        if (isatty(STDIN_FILENO)) {
            fprintf(stderr, "fdx: no prompt given (pass one as an argument or pipe it on stdin)\n");
            return 2;
        }
        prompt = read_stdin_all();
    }
    if (!prompt || !*prompt) {
        fprintf(stderr, "fdx: empty prompt\n");
        free(prompt);
        return 2;
    }

    /* ---- project directory ---- */
    char proj[PATH_MAX];
    if (!project || !*project) project = ".";
    if (!realpath(project, proj) || !fs_is_dir(proj)) {
        fprintf(stderr, "fdx: '%s' is not a directory\n", project);
        free(prompt);
        return 1;
    }

    /* ---- runtime + session ---- */
    Config cfg;
    config_load(&cfg, NULL);
    {
        /* what the session will resolve; scripts must not mistake the
         * simulator's text for a model's answer */
        static Config eff;
        config_load(&eff, NULL);
        config_load_settings(&eff, proj);
        if (!eff.provider[0] || !strcmp(eff.provider, "mock"))
            fprintf(stderr, "fdx: warning: no model provider is configured; "
                            "this answer comes from the built-in simulator\n");
    }
    SessionManager mgr;
    if (smgr_init(&mgr, &cfg) != 0) {
        fprintf(stderr, "fdx: runtime directory unavailable "
                        "(check FDX_RUNTIME_DIR / XDG_RUNTIME_DIR)\n");
        free(prompt);
        return 1;
    }

    char id[FDX_SESSION_ID_LEN + 1] = "";
    int src = smgr_create(&mgr, proj, NULL, id);
    if (src != SMGR_OK) {
        fprintf(stderr, "fdx: session creation failed: %s\n", smgr_strerror(src));
        smgr_free(&mgr);
        free(prompt);
        return 1;
    }

    char sock[700] = "";
    if (smgr_socket_path(&mgr, id, sock, sizeof sock) != SMGR_OK) {
        fprintf(stderr, "fdx: session %s has an invalid socket path\n", id);
        smgr_stop(&mgr, id, 5000);
        smgr_free(&mgr);
        free(prompt);
        return 1;
    }

    TuiSession *t = tui_new(id, proj, "", 0);
    char err[256] = "";
    if (tui_attach(t, sock, err, sizeof err) != 0) {
        fprintf(stderr, "fdx: %s\n", err[0] ? err : "could not attach to the session");
        tui_free(t);
        smgr_stop(&mgr, id, 5000);
        smgr_free(&mgr);
        free(prompt);
        return 1;
    }

    /* Ctrl+C interrupts the turn instead of killing us mid-cleanup */
    struct sigaction sa, old_sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, &old_sa);
    g_interrupted = 0;

    size_t base = t->conv.n;
    int queued = 0;
    int send_rc = tui_send(t, prompt, NULL, &queued);

    int done = 0, failed = 0, interrupted = 0, timed_out = 0, lost = 0;
    long limit = timeout_ms();
    int64_t deadline = now_ms() + limit;

    if (send_rc != 0) {
        failed = 1;
    } else {
        while (now_ms() < deadline) {
            if (g_interrupted) { interrupted = 1; tui_interrupt(t); break; }
            tui_pump(t, HEADLESS_PUMP_MS);
            /* headless mode cannot ask a human: apply the permission mode
             * (auto/bypass/acceptEdits may approve, dontAsk declines) */
            if (t->appr_pending) {
                int pm = ux_mode_from_name(cfg.perm_default_mode);
                if (pm == UX_MODE_BYPASS && cfg.perm_disable_bypass) pm = UX_MODE_MANUAL;
                int is_edit = (t->appr_title &&
                               (strcasestr(t->appr_title, "file") ||
                                strcasestr(t->appr_title, "edit") ||
                                strcasestr(t->appr_title, "write") ||
                                strcasestr(t->appr_title, "create"))) ||
                              perm_is_fs_edit_command(t->appr_target);
                int dec = pm >= 0
                    ? ux_mode_decide((UxMode)pm, is_edit, t->appr_destructive)
                    : UX_DECIDE_ASK;
                if (dec == UX_DECIDE_APPROVE)
                    tui_approve(t, 0);
                else
                    tui_reject_ex(t, dec == UX_DECIDE_DECLINE
                                         ? "declined by permission mode"
                                         : "headless mode: approval not available");
            }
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

    char *answer = collect_answer(t, base);
    int is_error = !done;
    const char *why = send_rc != 0 ? "could not send the prompt"
                    : timed_out   ? "timed out waiting for the agent"
                    : lost        ? "the session stopped responding"
                    : failed      ? "the agent failed"
                    : interrupted ? "interrupted"
                    : NULL;
    if (why) fprintf(stderr, "fdx: %s\n", why);

    print_result(format, answer, id, is_error, send_rc == 0 ? 1 : 0);

    free(answer);
    sigaction(SIGINT, &old_sa, NULL);
    tui_detach(t);
    tui_free(t);
    smgr_stop(&mgr, id, 5000);
    smgr_free(&mgr);
    free(prompt);

    if (interrupted) return 130;
    return done ? 0 : 1;
}
