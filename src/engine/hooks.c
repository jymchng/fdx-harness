/* fdx - hooks.c: settings-driven lifecycle hooks. See hooks.h.
 *
 * Execution model: one short-lived `/bin/sh -c <command>` child per hook,
 * with a JSON payload on stdin, separate stdout/stderr pipes and a
 * wall-clock timeout enforced with poll(2) + kill(-pgid, SIGKILL). The
 * parent never blocks indefinitely on a misbehaving hook. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hooks.h"
#include "../compat.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* configuration                                                      */
/* ------------------------------------------------------------------ */

static const char *const EVENT_NAMES[HOOK_EVENT_COUNT] = {
    "PreToolUse", "PostToolUse", "Stop", "UserPromptSubmit", "Notification",
    "SubagentStop", "PreCompact", "SessionStart", "SessionEnd"
};

const char *hook_event_name(HookEvent ev) {
    if (ev < 0 || ev >= HOOK_EVENT_COUNT) return "?";
    return EVENT_NAMES[ev];
}

int hook_event_from_name(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < HOOK_EVENT_COUNT; i++)
        if (!strcmp(name, EVENT_NAMES[i])) return i;
    return -1;
}

int hook_event_dispatched(HookEvent ev) {
    return ev == HOOK_PRE_TOOL_USE || ev == HOOK_POST_TOOL_USE || ev == HOOK_STOP || ev == HOOK_SESSION_START;
}

const char *hook_source_str(HookSource s) {
    switch (s) {
        case HOOK_SRC_USER:     return "user";
        case HOOK_SRC_PROJECT:  return "project";
        case HOOK_SRC_LOCAL:    return "local";
        case HOOK_SRC_EXPLICIT: return "explicit";
    }
    return "?";
}

void hooks_init(HookSet *hs) {
    if (!hs) return;
    memset(hs, 0, sizeof *hs);
}

void hooks_clear_source(HookSet *hs, HookSource src) {
    if (!hs) return;
    size_t w = 0;
    for (size_t i = 0; i < hs->ngroups; i++) {
        if (hs->groups[i].source == src) continue;
        if (w != i) hs->groups[w] = hs->groups[i];
        w++;
    }
    hs->ngroups = w;
}

static int hook_timeout(JVal *v) {
    long t = 0;
    if (!v) return 0;
    if (v->t == J_NUM) t = j_as_long(v, 0);
    else if (v->t == J_STR) t = atol(v->str ? v->str : "");
    if (t <= 0) return 0;
    if (t > FDX_HOOK_MAX_TIMEOUT) t = FDX_HOOK_MAX_TIMEOUT;
    return (int)t;
}

int hooks_parse_event(HookSet *hs, const char *event_name, JVal *groups,
                      HookSource src) {
    int ev = hook_event_from_name(event_name);
    if (!hs || ev < 0 || !groups) return 0;
    size_t added = 0;
    /* tolerate a single group object as well as the documented array */
    size_t n = (groups->t == J_ARR) ? j_arr_len(groups) :
               (groups->t == J_OBJ) ? 1 : 0;
    for (size_t i = 0; i < n; i++) {
        JVal *g = groups->t == J_ARR ? j_arr_get(groups, i) : groups;
        if (!g || g->t != J_OBJ) continue;
        if (hs->ngroups >= FDX_HOOK_MAX_GROUPS) break;
        JVal *cmds = j_obj_get(g, "hooks");
        if (!cmds || cmds->t != J_ARR) continue;

        HookGroup *hg = &hs->groups[hs->ngroups];
        memset(hg, 0, sizeof *hg);
        hg->event = (HookEvent)ev;
        hg->source = src;
        snprintf(hg->matcher, sizeof hg->matcher, "%s",
                 j_as_str(j_obj_get(g, "matcher"), ""));

        for (size_t k = 0; k < j_arr_len(cmds) && hg->ncmds < FDX_HOOK_MAX_CMDS; k++) {
            JVal *h = j_arr_get(cmds, k);
            if (!h || h->t != J_OBJ) continue;
            const char *type = j_as_str(j_obj_get(h, "type"), "command");
            if (type[0] && strcmp(type, "command") != 0) continue;
            const char *command = j_as_str(j_obj_get(h, "command"), "");
            if (!command[0]) continue;
            HookCmd *hc = &hg->cmds[hg->ncmds++];
            snprintf(hc->command, sizeof hc->command, "%s", command);
            hc->timeout_seconds = hook_timeout(j_obj_get(h, "timeout"));
        }
        if (!hg->ncmds) continue;
        hs->ngroups++;
        added++;
    }
    return (int)added;
}

int hooks_trusted(const HookSet *hs, HookSource src) {
    if (src == HOOK_SRC_USER || src == HOOK_SRC_EXPLICIT) return 1;
    if (hs && hs->trust_project) return 1;
    const char *env = getenv("FDX_TRUST_PROJECT_HOOKS");
    return env && (!strcmp(env, "1") || !strcasecmp(env, "true") ||
                   !strcasecmp(env, "yes"));
}

int hooks_match(const char *matcher, const char *tool_name) {
    if (!matcher || !matcher[0] || !strcmp(matcher, "*")) return 1;
    const char *name = tool_name ? tool_name : "";
    regex_t re;
    if (regcomp(&re, matcher, REG_EXTENDED | REG_NOSUB) != 0)
        return !strcmp(matcher, name);      /* invalid regex: literal fallback */
    int ok = regexec(&re, name, 0, NULL, 0) == 0;
    regfree(&re);
    return ok;
}

int hooks_count(const HookSet *hs, HookEvent ev) {
    int n = 0;
    if (!hs) return 0;
    for (size_t i = 0; i < hs->ngroups; i++)
        if (hs->groups[i].event == ev) n += (int)hs->groups[i].ncmds;
    return n;
}

int hooks_configured(const HookSet *hs, HookEvent ev) {
    if (!hs) return 0;
    for (size_t i = 0; i < hs->ngroups; i++)
        if (hs->groups[i].event == ev) return 1;
    return 0;
}

const char *hooks_tool_name(const char *fdx_tool) {
    if (!fdx_tool) return "";
    if (!strcmp(fdx_tool, "run") || !strcmp(fdx_tool, "test.run") ||
        !strcmp(fdx_tool, "build.run") || !strcmp(fdx_tool, "lint.run") ||
        !strcmp(fdx_tool, "format.run") || !strcmp(fdx_tool, "diagnostics.collect") ||
        !strncmp(fdx_tool, "git", 3) || !strncmp(fdx_tool, "terminal.", 9))
        return "Bash";
    if (!strcmp(fdx_tool, "read") || !strcmp(fdx_tool, "fs.read") ||
        !strcmp(fdx_tool, "fs.stat"))
        return "Read";
    if (!strcmp(fdx_tool, "write") || !strcmp(fdx_tool, "create") ||
        !strcmp(fdx_tool, "fs.write") || !strcmp(fdx_tool, "fs.create"))
        return "Write";
    if (!strcmp(fdx_tool, "edit") || !strcmp(fdx_tool, "fs.edit") ||
        !strcmp(fdx_tool, "edit_once") || !strcmp(fdx_tool, "edit_all") ||
        !strcmp(fdx_tool, "fs.patch"))
        return "Edit";
    if (!strcmp(fdx_tool, "notebook.edit")) return "NotebookEdit";
    if (!strcmp(fdx_tool, "todo.write")) return "TodoWrite";
    if (!strcmp(fdx_tool, "list") || !strcmp(fdx_tool, "fs.list") ||
        !strcmp(fdx_tool, "glob"))
        return "Glob";
    if (!strcmp(fdx_tool, "search") || !strcmp(fdx_tool, "fs.search") ||
        !strcmp(fdx_tool, "grep"))
        return "Grep";
    return fdx_tool;
}

/* ------------------------------------------------------------------ */
/* payload                                                            */
/* ------------------------------------------------------------------ */

char *hooks_payload(const char *event_name, const char *session_id,
                    const char *transcript_path, const char *cwd,
                    const char *tool_name, const char *tool_input_json,
                    const char *tool_response, int stop_hook_active) {
    JVal *o = j_obj();
    j_obj_set(o, "hook_event_name", j_str(event_name ? event_name : ""));
    j_obj_set(o, "session_id", j_str(session_id ? session_id : ""));
    j_obj_set(o, "transcript_path", j_str(transcript_path ? transcript_path : ""));
    j_obj_set(o, "cwd", j_str(cwd ? cwd : ""));
    j_obj_set(o, "stop_hook_active", j_bool(stop_hook_active));

    if (tool_name) j_obj_set(o, "tool_name", j_str(tool_name));
    if (tool_input_json) {
        JVal *in = j_parse(tool_input_json, strlen(tool_input_json));
        if (!in || in->t != J_OBJ) { j_free(in); in = j_obj(); }
        j_obj_set(o, "tool_input", in);
    }
    if (tool_response) j_obj_set(o, "tool_response", j_str(tool_response));

    char *dump = j_dump(o);
    j_free(o);
    return dump;
}

/* ------------------------------------------------------------------ */
/* execution                                                          */
/* ------------------------------------------------------------------ */

void hooks_outcome_init(HookOutcome *o) {
    if (o) memset(o, 0, sizeof *o);
}

void hooks_outcome_free(HookOutcome *o) {
    if (!o) return;
    free(o->stdout_text);
    free(o->stderr_text);
    memset(o, 0, sizeof *o);
}

static void append_text(char **dst, const char *src) {
    if (!src || !src[0]) return;
    if (!*dst) { *dst = xstrdup(src); return; }
    char *joined = xstrdupf("%s\n%s", *dst, src);
    free(*dst);
    *dst = joined;
}

/* Keep credentials out of hook processes: the parent environment minus
 * variables whose names look like secrets. CLAUDE_PROJECT_DIR is always
 * (re)set to the project root. */
static int env_sensitive(const char *entry) {
    static const char *const markers[] = {
        "TOKEN", "SECRET", "PASSWORD", "PASSWD", "API_KEY", "APIKEY",
        "CREDENTIAL", "PRIVATE_KEY", NULL
    };
    const char *eq = strchr(entry, '=');
    size_t nl = eq ? (size_t)(eq - entry) : strlen(entry);
    char name[128];
    if (nl >= sizeof name) nl = sizeof name - 1;
    for (size_t i = 0; i < nl; i++)
        name[i] = (char)toupper((unsigned char)entry[i]);
    name[nl] = 0;
    for (int i = 0; markers[i]; i++)
        if (strstr(name, markers[i])) return 1;
    return 0;
}

static char **hook_env(const char *project_dir) {
    extern char **environ;
    size_t cap = 16, n = 0;
    char **env = xmalloc(cap * sizeof *env);
    for (char **e = environ; e && *e; e++) {
        if (env_sensitive(*e)) continue;
        const char *eq = strchr(*e, '=');
        size_t nl = eq ? (size_t)(eq - *e) : strlen(*e);
        if (nl == strlen("CLAUDE_PROJECT_DIR") &&
            !strncmp(*e, "CLAUDE_PROJECT_DIR", nl))
            continue;
        if (n + 2 >= cap) { cap *= 2; env = xrealloc(env, cap * sizeof *env); }
        env[n++] = xstrdup(*e);
    }
    if (project_dir)
        env[n++] = xstrdupf("CLAUDE_PROJECT_DIR=%s", project_dir);
    env[n] = NULL;
    return env;
}

/* write() without letting a closed reader deliver SIGPIPE to the agent
 * thread: block it, write, consume any pending instance, restore mask. */
static void write_payload(int fd, const char *s) {
    if (!s) return;
    size_t n = strlen(s), off = 0;
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &set, &old);
    while (off < n) {
        ssize_t w = write(fd, s + off, n - off);
        if (w > 0) { off += (size_t)w; continue; }
        if (w < 0 && errno == EINTR) continue;
        break;
    }
    sigset_t pending;
    sigpending(&pending);
    if (sigismember(&pending, SIGPIPE)) {
        compat_take_pending(&set);
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
}

static void close_fd(int *fd) {
    if (*fd >= 0) { close(*fd); *fd = -1; }
}

/* read one chunk into b (bounded); returns 0 at EOF/error, 1 to keep going */
static int read_chunk(int fd, Sb *b, size_t *kept) {
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof buf);
    if (n > 0) {
        if (*kept < FDX_HOOK_OUTPUT_MAX) {
            size_t room = FDX_HOOK_OUTPUT_MAX - *kept;
            size_t take = (size_t)n < room ? (size_t)n : room;
            sb_addn(b, buf, take);
            *kept += take;
        }
        return 1;
    }
    if (n == 0) return 0;
    return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 1 : 0;
}

/* Run one command. Fills one->exit_code, one->timed_out and the text
 * buffers. Returns -1 when the process could not be started. */
static int run_one(const char *cmd, const char *payload, const char *cwd,
                   int timeout_s, HookOutcome *one) {
    int in_pipe[2] = { -1, -1 }, out_pipe[2] = { -1, -1 }, err_pipe[2] = { -1, -1 };
    if (pipe(in_pipe) != 0) return -1;
    if (pipe(out_pipe) != 0) { close_fd(&in_pipe[0]); close_fd(&in_pipe[1]); return -1; }
    if (pipe(err_pipe) != 0) {
        close_fd(&in_pipe[0]); close_fd(&in_pipe[1]);
        close_fd(&out_pipe[0]); close_fd(&out_pipe[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close_fd(&in_pipe[0]); close_fd(&in_pipe[1]);
        close_fd(&out_pipe[0]); close_fd(&out_pipe[1]);
        close_fd(&err_pipe[0]); close_fd(&err_pipe[1]);
        return -1;
    }
    if (pid == 0) {
        setpgid(0, 0);
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        if (cwd && cwd[0] && chdir(cwd) != 0) _exit(126);
        char **env = hook_env(cwd);
        execle("/bin/sh", "sh", "-c", cmd, (char *)NULL, env);
        _exit(127);
    }
    setpgid(pid, pid);           /* race-safe with the child's own call */
    close_fd(&in_pipe[0]);
    close_fd(&out_pipe[1]);
    close_fd(&err_pipe[1]);

    write_payload(in_pipe[1], payload);
    close_fd(&in_pipe[1]);

    int ofd = out_pipe[0], efd = err_pipe[0];
    out_pipe[0] = err_pipe[0] = -1;
    fcntl(ofd, F_SETFL, fcntl(ofd, F_GETFL, 0) | O_NONBLOCK);
    fcntl(efd, F_SETFL, fcntl(efd, F_GETFL, 0) | O_NONBLOCK);

    Sb ob, eb;
    sb_init(&ob);
    sb_init(&eb);
    size_t okept = 0, ekept = 0;
    int64_t deadline = now_ms() + (int64_t)timeout_s * 1000;
    int timedout = 0;

    while (ofd >= 0 || efd >= 0) {
        int64_t remain = deadline - now_ms();
        if (remain <= 0) { timedout = 1; break; }
        struct pollfd pfds[2];
        int nf = 0;
        if (ofd >= 0) { pfds[nf].fd = ofd; pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++; }
        if (efd >= 0) { pfds[nf].fd = efd; pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++; }
        int pr = poll(pfds, (nfds_t)nf, (int)(remain > 1000 ? 1000 : remain));
        if (pr < 0) { if (errno == EINTR) continue; break; }
        if (pr == 0) continue;
        int idx = 0;
        if (ofd >= 0) {
            if (pfds[idx].revents && !read_chunk(ofd, &ob, &okept)) close_fd(&ofd);
            idx++;
        }
        if (efd >= 0 && pfds[idx].revents && !read_chunk(efd, &eb, &ekept))
            close_fd(&efd);
    }
    close_fd(&ofd);
    close_fd(&efd);

    if (timedout) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
    }
    int status = 0;
    int reaped = 0;
    int64_t waitdl = now_ms() + (timedout ? 3000 : 5000);
    for (;;) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) { reaped = 1; break; }
        if (w < 0) break;
        if (now_ms() > waitdl) {
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            reaped = 1;
            break;
        }
        msleep(5);
    }

    one->ran = 1;
    one->timed_out = timedout;
    one->stdout_text = ob.s;
    one->stderr_text = eb.s;
    if (timedout) one->exit_code = 124;
    else if (reaped && WIFEXITED(status)) one->exit_code = WEXITSTATUS(status);
    else if (reaped && WIFSIGNALED(status)) one->exit_code = 128 + WTERMSIG(status);
    else one->exit_code = -1;
    return 0;
}

static void merge_outcome(HookOutcome *dst, const HookOutcome *one, HookEvent ev) {
    dst->ran += one->ran;
    dst->timed_out |= one->timed_out;
    append_text(&dst->stdout_text, one->stdout_text);
    append_text(&dst->stderr_text, one->stderr_text);
    if (one->timed_out) {
        dst->warned = 1;
        if (!dst->blocked) dst->exit_code = 124;
    } else if (one->exit_code == 2) {
        if (ev == HOOK_PRE_TOOL_USE || ev == HOOK_STOP) {
            dst->blocked = 1;
            dst->exit_code = 2;
        } else {
            dst->warned = 1;
            if (!dst->exit_code) dst->exit_code = 2;
        }
    } else if (one->exit_code != 0) {
        dst->warned = 1;
        if (!dst->blocked) dst->exit_code = one->exit_code;
    }
}

int hooks_run(const HookSet *hs, HookEvent ev, const char *tool_name,
              const char *tool_input_json, const char *tool_response,
              int stop_hook_active, const char *project_dir,
              const char *session_id, const char *transcript_path,
              HookOutcome *out) {
    hooks_outcome_init(out);
    if (!hs || !hooks_configured(hs, ev)) return 0;

    char *payload = hooks_payload(hook_event_name(ev), session_id,
                                  transcript_path, project_dir, tool_name,
                                  tool_input_json, tool_response,
                                  stop_hook_active);
    for (size_t i = 0; i < hs->ngroups; i++) {
        const HookGroup *g = &hs->groups[i];
        if ((int)g->event != (int)ev) continue;
        if (!hooks_match(g->matcher, tool_name)) continue;
        if (!hooks_trusted(hs, g->source)) {
            out->untrusted += (int)g->ncmds;
            continue;
        }
        for (size_t k = 0; k < g->ncmds; k++) {
            int timeout = g->cmds[k].timeout_seconds > 0
                        ? g->cmds[k].timeout_seconds : FDX_HOOK_DEFAULT_TIMEOUT;
            HookOutcome one;
            hooks_outcome_init(&one);
            if (run_one(g->cmds[k].command, payload, project_dir, timeout, &one) == 0)
                merge_outcome(out, &one, ev);
            hooks_outcome_free(&one);
            if (out->blocked) break;
        }
        if (out->blocked) break;
    }
    free(payload);
    return out->blocked ? 1 : 0;
}

/* What one SessionStart hook has to tell the model (malloc'd), or NULL. */
static char *hook_context(const char *stdout_text) {
    if (!stdout_text) return NULL;
    const char *p = stdout_text + strspn(stdout_text, " \t\r\n");
    if (!*p) return NULL;
    JVal *v = *p == '{' ? j_parse(p, strlen(p)) : NULL;
    if (!v || v->t != J_OBJ) { j_free(v); return xstrdup(p); }
    const char *c = j_as_str(j_obj_get(j_obj_get(v, "hookSpecificOutput"),
                                       "additionalContext"), "");
    char *ctx = *c ? xstrdup(c) : NULL;
    j_free(v);
    return ctx;
}

char *hooks_session_start(const HookSet *hs, const char *source,
                          const char *project_dir, const char *session_id,
                          HookOutcome *out) {
    hooks_outcome_init(out);
    if (!hs || !hooks_configured(hs, HOOK_SESSION_START)) return NULL;
    char *base = hooks_payload(hook_event_name(HOOK_SESSION_START), session_id, "",
                               project_dir, NULL, NULL, NULL, 0);
    JVal *pl = j_parse(base, strlen(base));
    free(base);
    j_obj_set(pl, "source", j_str(source));
    char *payload = j_dump(pl), *ctx = NULL;
    j_free(pl);
    for (size_t i = 0; i < hs->ngroups; i++) {
        const HookGroup *g = &hs->groups[i];
        if (g->event != HOOK_SESSION_START || !hooks_match(g->matcher, source)) continue;
        if (!hooks_trusted(hs, g->source)) { out->untrusted += (int)g->ncmds; continue; }
        for (size_t k = 0; k < g->ncmds; k++) {
            int timeout = g->cmds[k].timeout_seconds > 0
                        ? g->cmds[k].timeout_seconds : FDX_HOOK_DEFAULT_TIMEOUT;
            HookOutcome one;
            hooks_outcome_init(&one);
            if (run_one(g->cmds[k].command, payload, project_dir, timeout, &one) == 0) {
                merge_outcome(out, &one, HOOK_SESSION_START);
                char *c = one.exit_code == 0 ? hook_context(one.stdout_text) : NULL;
                append_text(&ctx, c);
                free(c);
            }
            hooks_outcome_free(&one);
        }
    }
    free(payload);
    if (ctx && strlen(ctx) > FDX_HOOK_CONTEXT_MAX) {
        size_t cut = FDX_HOOK_CONTEXT_MAX;
        while (cut > 0 && ((unsigned char)ctx[cut] & 0xC0) == 0x80) cut--;
        ctx[cut] = 0;
        append_text(&ctx, "(truncated)");
    }
    return ctx;
}

/* ------------------------------------------------------------------ */
/* /hooks listing                                                     */
/* ------------------------------------------------------------------ */

void hooks_describe(const HookSet *hs, Sb *out) {
    if (!hs || hs->ngroups == 0) {
        sb_add(out, "No hooks configured.\n");
        sb_add(out, "Add a \"hooks\" block to ~/.config/fdx/settings.json, "
                    "<project>/.fdx/settings.json or .fdx/settings.local.json "
                    "(see docs/ux/hooks-reference.md).\n");
        return;
    }
    sb_add(out, "Hooks (settings.json):\n");
    int any_untrusted = 0;
    for (int ev = 0; ev < HOOK_EVENT_COUNT; ev++) {
        int printed_header = 0;
        for (size_t i = 0; i < hs->ngroups; i++) {
            const HookGroup *g = &hs->groups[i];
            if ((int)g->event != (int)ev) continue;
            if (!printed_header) {
                sb_addf(out, "  %s%s\n", hook_event_name((HookEvent)ev),
                        hook_event_dispatched((HookEvent)ev) ? "" : " (not dispatched)");
                printed_header = 1;
            }
            int trusted = hooks_trusted(hs, g->source);
            if (!trusted) any_untrusted = 1;
            sb_addf(out, "    matcher \"%s\" [%s]%s\n",
                    g->matcher[0] ? g->matcher : "*",
                    hook_source_str(g->source),
                    trusted ? "" : " - untrusted, not run");
            for (size_t k = 0; k < g->ncmds; k++) {
                sb_addf(out, "      command: %s", g->cmds[k].command);
                if (g->cmds[k].timeout_seconds > 0)
                    sb_addf(out, " (timeout %ds)", g->cmds[k].timeout_seconds);
                sb_add(out, "\n");
            }
        }
    }
    if (any_untrusted)
        sb_add(out, "Project/local hooks are untrusted. Approve them with "
                    "\"trustProjectHooks\": true in settings or "
                    "FDX_TRUST_PROJECT_HOOKS=1.\n");
}
