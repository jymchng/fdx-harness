/* fdx - app.c: application state machine and the UI event loop.
 *
 * Phase 2 (PRD 13/14): the Agents Hub is a view of actual session processes.
 * Attaching connects over UDS, takes (or requests) the controller lease,
 * restores the conversation snapshot and subscribes to events. Detaching or
 * quitting leaves every session process running (Rules 2, 8).
 *
 * Phase 4 (Claude Code UX parity): slash-command registry with argument
 * hints and ghost completion, `!` shell mode, `#` notes, Ctrl+R reverse
 * history search, Ctrl+O transcript viewer, "?" help overlay, 3-stage
 * Ctrl+C, double-Esc draft clear, readline kill ring keys, numbered
 * permission prompts with a Tab comment field, Shift+Tab permission-mode
 * cycling and model/theme pickers. All UX state lives in the TUI; agent
 * state stays in the session processes. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "syntax.h"
#include "agent/sandbox.h"
#include "session/sidecar.h"
#include "agents.h"
#include "cmdtext.h"
#include "managed.h"
#include "pluginset.h"
#include "worktree.h"
#include "session/sidecar.h"
#include "plugin_panel.h"
#include "plugin_store.h"
#include "styles.h"
#include "app.h"
#include "doctor.h"
#include "runopts.h"
#include "engine/engine.h"
#include "render.h"
#include "term.h"
#include "events.h"
#include "util.h"
#include "conversation.h"
#include "diffutil.h"
#include "shellstate.h"
#include "agent/provider_registry.h"
#include "account.h"
#include "mcp_login.h"
#include "form.h"
#include "keymap.h"
#include "auth.h"
#include "log.h"
#include "trust.h"
#include "agent/model_discovery.h"
#include "providers.h"
#include "agent/agent_hooks.h"
#include "agent/bash.h"
#include "agent/effort.h"
#include "agent/sysprompt.h"
#include "agent/media.h"
#include "permissions.h"
#include "copyblocks.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <ctype.h>
#include <sys/wait.h>
#include <signal.h>

/* ---- helpers ---- */
static void toast(App *ap, UxToastKind kind, const char *text);
static void sh_quote(char *out, size_t n, const char *s);
static void app_shell_state_save(App *ap);
static void app_shell_state_restore(App *ap);
static void app_shell_profiles_path(char *buf, size_t n);
static int shell_cwd_valid(const char *path, char *out, size_t n);

static JVal *team_agent_by_name(App *ap, const char *name);
static void team_mark_acked(App *ap, const char *name);
static void start_session_resume(App *ap, const char *project, const char *id);
static void start_session_create(App *ap, const char *task);
/* A command stands above what it says, as a prompt stands above its answer. */
static void command_row(App *ap) {
    if (!ap->typed_command || !ap->cur) return;
    char *row = xstrdupf("❯ %.*s", (int)strcspn(ap->typed_command, "\n"), ap->typed_command);
    conv_add_system(&ap->cur->conv, row);
    free(row);
    free(ap->typed_command);
    ap->typed_command = NULL;
}

static void sys_msg(App *ap, const char *text) {
    if (!ap->cur) return;
    command_row(ap);
    conv_add_system(&ap->cur->conv, text);
    ap->dirty = 1;
}

static void sys_msg_error(App *ap, const char *text) {
    if (!ap->cur) return;
    command_row(ap);
    conv_add_error(&ap->cur->conv, text);
    toast(ap, UX_TOAST_ERROR, text);
    ap->dirty = 1;
}

/* What a command answered. Takes text. */
static void say(App *ap, char *text, int bad) {
    if (bad) sys_msg_error(ap, text);
    else sys_msg(ap, text);
    free(text);
}

/* transient notice helper: bounded stack, newest first */
static void toast(App *ap, UxToastKind kind, const char *text) {
    if (ux_toast_push(&ap->toasts, kind, text, now_ms())) ap->dirty = 1;
}

/* Session lifecycle -> notices. Called after every status source; the
 * seen_status field makes it idempotent across re-renders. */
static int app_project_level(const App *ap);

/* How the settings of the project want the screen: the start read only those of
 * the person, before the question whether the project is trusted. */
static void app_look(App *ap) {
    const Config *c = &ap->cfg;
    clock_format_set(c->time_format);
    conv_look(atoi(c->prose_width));
    ed_vim_remaps(c->vim_remaps);
    if (ap->files && ap->files_ignored == c->respect_gitignore && ap->popup.kind != POPUP_FILES) {
        fileindex_free(ap->files);      /* made again with the next "@" */
        ap->files = NULL;
    }
    ap->dirty = 1;
}

static void app_screen_settings(App *ap) {
    Config *c = xcalloc(1, sizeof *c), *to = &ap->cfg;
    c->ui_only = 1;
    config_load_settings(c, ap->root, app_project_level(ap));
    to->vim = c->vim;
    to->hide_turn_time = c->hide_turn_time;
    to->hide_tips = c->hide_tips;
    to->hide_progress = c->hide_progress;
    int row = config_setting_find("notifications");
    to->notif = c->notif;
    to->setting_source[row] = c->setting_source[row];
    to->verbose = c->verbose;
    for (int i = 0; i < config_setting_count(); i++) config_screen_copy(to, c, i);
    if (c->view_mode[0]) {              /* before "verbose" */
        to->verbose = !strcmp(c->view_mode, "verbose");
        ap->focus = !strcmp(c->view_mode, "focus");
    }
    to->nverbs = c->nverbs;
    to->verbs_only = c->verbs_only;
    memcpy(to->verbs, c->verbs, sizeof to->verbs);
    if (c->reduced_motion) to->animation = 0;
    free(c);
    if (ap->verbose_asked) { to->verbose = 1; ap->focus = 0; }
    app_look(ap);
    ux_verbs_set(to->verbs, to->nverbs, to->verbs_only);
    ap->new_ed.vim = to->vim;
    for (size_t i = 0; i < ap->nsess; i++) ap->sess[i]->ed.vim = to->vim;
}

typedef struct { FdxRuntimeDir rt; char *project, *keep; int days, tree_days; } Cleanup;

static int tree_used(void *rt, const char *path) { return smgr_tree_used(rt, path, NULL); }

static void *cleanup_main(void *arg) {
    Cleanup *c = arg;
    int trees = wt_sweep(c->project, c->tree_days, tree_used, &c->rt);
    if (trees) log_msg(LOG_INFO, "%d old worktree%s of %s removed", trees, trees == 1 ? "" : "s", c->project);
    int n = !c->days ? 0 : smgr_cleanup(&c->rt, c->project, c->days, c->keep, epersist_forget);
    if (n) log_msg(LOG_INFO, "cleanupPeriodDays %d: %d saved session%s of %s deleted", c->days, n,
                   n == 1 ? "" : "s", c->project);
    free(c->project);
    free(c->keep);
    free(c);
    return NULL;
}

/* In the background. Conversations go only when the person set the key; old
 * worktrees with nothing in them after 30 days without it, as documented. */
static void app_cleanup(App *ap) {
    pthread_t th;
    int days = ap->cfg.cleanup_days < 1 ? 0 : ap->cfg.cleanup_days;
    int trees = app_project_level(ap) == PROJECT_TRUSTED ? days ? days : 30 : 0;
    if ((!days && !trees) || run_options()->no_save) return;
    Cleanup *c = xcalloc(1, sizeof *c);
    c->rt = ap->smgr.rt;
    c->project = xstrdup(ap->root);
    c->keep = ap->attach_id ? xstrdup(ap->attach_id) : NULL;
    c->days = days;
    c->tree_days = trees;
    if (pthread_create(&th, NULL, cleanup_main, c) == 0) pthread_detach(th);
    else { free(c->project); free(c->keep); free(c); }
}

/* The mark on the tab or in the taskbar, for terminals that have one. */
static void app_progress(App *ap, int working) {
    int on = working && !ap->cfg.hide_progress && ux_progress_supported();
    if (on == ap->progress_on) return;
    ap->progress_on = on;
    term_pass(on ? "\033]9;4;3\007" : "\033]9;4;0\007");
}

/* Tell a person who is away that a session waits: a question that has been
 * open for six seconds without a key, an answer from a minute ago. The session
 * measures the minute, for this and for the Notification hooks. */
#define NOTIFY_ASKED_MS 6000
#define NOTIFY_IDLE_MS 59000        /* the prompt of that answer is older than a minute */

static void notify(App *ap, const char *text) {
    char *seq = ux_notif_sequence(ap->cfg.notif, text);
    if (seq) term_pass(seq);
    free(seq);
}

static void notify_away(App *ap, TuiSession *t) {
    int64_t now = now_ms();
    int here = term_focus() == 1;
    if (!t->appr_pending) t->asked_at = 0;
    else if (!t->asked_at || (here && t->asked_at > 0)) t->asked_at = now;
    if (t->asked_at > 0 && now - (t->asked_at > ap->last_input ? t->asked_at : ap->last_input) >= NOTIFY_ASKED_MS) {
        t->asked_at = -1;                                   /* once for each question */
        const char *tool = t->appr_tool && t->appr_tool[0] ? agent_hook_tool(t->appr_tool) : "a tool";
        char *say = !strcmp(t->appr_kind, "plan") ? xstrdup("fdx needs your approval for the plan")
                  : t->form ? xstrdupf("%s has a question for you", t->form->server)
                  : !strcmp(t->appr_kind, "question") ? xstrdup("fdx has a question for you")
                  : xstrdupf("fdx needs your permission to use %s", tool);
        notify(ap, say);
        free(say);
    }
    if (!t->idle_long) return;
    t->idle_long = 0;
    if (!here && t->status != AG_STOPPED && now - ap->last_input >= NOTIFY_IDLE_MS) notify(ap, "fdx is waiting for your input");
}

static void note_turn_time(App *ap, TuiSession *t) {
    int64_t took = t->turn_took;
    t->turn_took = 0;
    if (took < 1000 || ap->cfg.hide_turn_time) return;      /* the row of a quick one says nothing */
    static const char *const DID[] = { "Worked", "Brewed", "Crunched", "Baked", "Cogitated" };
    char how_long[32], at[64];
    ux_duration((long)(took / 1000), how_long, sizeof how_long);
    clock_text(at, sizeof at, time(NULL), "%I:%M %p");
    char *text = xstrdupf("✻ %s for %s · done %s", DID[took % 5], how_long, at + (at[0] == '0'));
    conv_add_system(&t->conv, text);
    free(text);
    ap->dirty = 1;
}

static void note_session_toast(App *ap, TuiSession *t) {
    if (!t || t->status == t->seen_status) return;
    AgentStatus before = t->seen_status;
    t->seen_status = t->status;
    /* answered, whatever came next: a short turn can be over by now */
    if (before == AG_WAITING && ux_toast_dismiss(&ap->toasts, UX_TOAST_PERMISSION))
        ap->dirty = 1;
    if (t->status == AG_DONE) {
        /* the open session already shows its own result, and the agents view
         * lists them all; a toast is for the sessions the user does not see */
        if (t != ap->cur && ap->state != ST_AGENTS_HUB && (ap->state != ST_NEW_AGENT || ap->opening)) {
            char b[220];
            snprintf(b, sizeof b, "session-%s finished", t->id);
            ux_toast_push_ex(&ap->toasts, UX_TOAST_TURN_DONE, b, t->id, now_ms());
            ap->dirty = 1;
        }
    } else if (t->status == AG_WAITING) {
        char b[220];
        snprintf(b, sizeof b, "session-%s needs input", t->id);
        ux_toast_push_ex(&ap->toasts, UX_TOAST_PERMISSION, b, t->id, now_ms());
        ap->dirty = 1;
    }
}

TuiSession *app_session_by_id(App *ap, const char *id) {
    for (size_t i = 0; i < ap->nsess; i++)
        if (strcmp(ap->sess[i]->id, id) == 0) return ap->sess[i];
    return NULL;
}

int app_session_count(App *ap) {
    int n = 0;
    for (size_t i = 0; i < ap->nsess; i++)
        if (ap->sess[i]->responds || ap->sess[i]->hung) n++;
    return n;
}

int app_session_blank(const App *ap, const TuiSession *t) {
    if (!ap->blank_id[0] || strcmp(ap->blank_id, t->id) || t->status == AG_WORKING || t->status == AG_WAITING || t->task[0]) return 0;
    for (size_t i = 0; i < t->conv.n; i++) if (t->conv.msgs[i]->type == MSG_USER) return 0;
    return 1;
}

TuiSession *app_pending_approval_session(App *ap) {
    if (ap->cur && ap->cur->appr_pending) return ap->cur;
    for (size_t i = 0; i < ap->nsess; i++)
        if (ap->sess[i]->appr_pending) return ap->sess[i];
    return NULL;
}

/* Is the question of an MCP server on the screen? */
static int form_open(const App *ap) {
    const TuiSession *t = app_pending_approval_session((App *)ap);
    return t && t->form;
}

/* adopt discovered sessions as TuiSession records (metadata + tile state) */
void app_sync_sessions(App *ap) {
    /* held for seconds while a session is being created: the next sweep
     * picks up whatever this call would have found */
    if (pthread_mutex_trylock(&ap->smgr_mx) != 0) return;
    smgr_adopt(&ap->smgr);
    for (size_t i = 0; i < ap->smgr.n; i++) {
        ManagedSession *r = &ap->smgr.v[i];
        if (!r->responds) continue;
        if (app_session_by_id(ap, r->id)) continue;
        TuiSession *t = tui_new(r->id, r->project, r->task, r->pid);
        respawn_init(&t->respawn, ap->cfg.auto_respawn);
        if (ap->hist_path) ed_history_load(&t->ed, ap->hist_path);
        t->ed.vim = ap->cfg.vim;
        t->ed.hist_base = t->ed.nh;   /* entries after this are session prompts */
        snprintf(t->state, sizeof t->state, "%.23s", r->state);
        if (ap->nsess == ap->sesscap) {
            ap->sesscap = ap->sesscap ? ap->sesscap * 2 : 8;
            ap->sess = xrealloc(ap->sess, ap->sesscap * sizeof *ap->sess);
        }
        ap->sess[ap->nsess++] = t;
    }
    pthread_mutex_unlock(&ap->smgr_mx);
}

/* ---- persisted-conversation picker (--resume, /resume) ---- */

static StoredSession *resume_at(App *ap) {
    return ap->resume_m ? &ap->resume_v[ap->resume_idx[ap->resume_sel]] : NULL;
}

static void resume_filter(App *ap) {
    free(ap->resume_idx);
    ap->resume_idx = NULL;
    ap->resume_m = 0;
    const char *q = ap->resume_ed.buf.s;
    size_t cap = 0;
    for (size_t i = 0; i < ap->resume_n; i++) {
        StoredSession *s = &ap->resume_v[i];
        if (ap->resume_branch[0] && strcmp(s->branch, ap->resume_branch)) continue;
        if (q[0]) {
            char hay[640];
            snprintf(hay, sizeof hay, "%s %s", s->id, s->title);
            if (!fuzzy_match(q, hay) && !strcasestr(hay, q) && !strcasestr(s->branch, q)) continue;
        }
        if (ap->resume_m == cap) {
            cap = cap ? cap * 2 : 16;
            ap->resume_idx = xrealloc(ap->resume_idx, cap * sizeof *ap->resume_idx);
        }
        ap->resume_idx[ap->resume_m++] = (int)i;
    }
    if (ap->resume_sel >= (int)ap->resume_m)
        ap->resume_sel = ap->resume_m ? (int)ap->resume_m - 1 : 0;
    if (ap->resume_sel < 0) ap->resume_sel = 0;
}

static void resume_reload(App *ap) {
    char id[64] = "", project[PATH_MAX] = "";
    const StoredSession *was = resume_at(ap);
    if (was) {                                   /* the same row stays chosen */
        snprintf(id, sizeof id, "%s", was->id);
        snprintf(project, sizeof project, "%s", was->project);
    }
    free(ap->resume_v);
    ap->resume_v = NULL;
    ap->resume_n = 0;
    if (ap->resume_scope == RESUME_TREES)
        smgr_list_worktrees(ap->root, ap->resume_show_archived, &ap->resume_v, &ap->resume_n);
    else
        smgr_list_persisted_ex(&ap->smgr, ap->resume_scope == RESUME_ALL ? NULL : ap->root, ap->resume_show_archived,
                               &ap->resume_v, &ap->resume_n);
    resume_filter(ap);
    for (size_t i = 0; id[0] && i < ap->resume_m; i++) {
        const StoredSession *s = &ap->resume_v[ap->resume_idx[i]];
        if (!strcmp(s->id, id) && !strcmp(s->project, project)) ap->resume_sel = (int)i;
    }
}

static void resume_show(App *ap, char *text, const char *title) {
    free(ap->resume_text);
    ap->resume_text = text;
    ap->resume_text_top = ap->resume_text_talk = 0;
    char *shown = utf8_visible(title);
    snprintf(ap->resume_text_title, sizeof ap->resume_text_title, "%s", shown);
    free(shown);
}

/* 1 when the repository of path has worktrees beside its main checkout */
static int has_worktrees(const char *path) {
    WtPlace at;
    if (wt_place(path, &at) != 0) return 0;
    if (at.linked) return 1;
    size_t n = 0;
    char *dir = path_join(at.gitdir, "worktrees"), **names = fs_list_dir(dir, &n);
    if (names) fs_free_list(names, n);
    free(dir);
    return n > 0;
}

void app_open_resume_picker(App *ap) {
    ed_clear(&ap->resume_ed);
    ap->resume_sel = 0;
    ap->resume_note[0] = 0;
    ap->resume_rename_active = 0;
    ap->resume_show_archived = 0;
    ap->resume_searching = 0;
    ap->resume_scope = RESUME_HERE;
    ap->resume_trees = has_worktrees(ap->root);
    ap->resume_branch[0] = 0;
    free(ap->resume_text);
    ap->resume_text = NULL;
    free(ap->resume_v);
    ap->resume_v = NULL;
    ap->resume_n = ap->resume_m = 0;
    resume_reload(ap);
    ap->state = ST_RESUME;
    ap->dirty = 1;
}

void app_open_resume_picker_for(App *ap, const char *name) {
    app_open_resume_picker(ap);
    if (!name) return;
    ap->resume_searching = 1;
    if (ap->resume_trees) ap->resume_scope = RESUME_TREES;     /* where a name is looked for */
    ed_set_text(&ap->resume_ed, name);
    resume_reload(ap);
}

static void cmd_resume(App *ap, const char *ref);
static void sys_msg_owned(App *ap, char *text);

/* ---- rewind menu (/rewind, /undo, fast double Esc on empty input) ----
 * First the prompts, then what can be done at the chosen one. */

const char *app_rewind_action(int act) {
    static const char *const NAMES[RW_N] = {
        "Restore code and conversation", "Restore conversation", "Restore code",
        "Summarize from here", "Summarize up to here", "Never mind",
    };
    return NAMES[act];
}

static void rewind_add(App *ap, int msg_id, const char *text) {
    ap->rewind_v = xrealloc(ap->rewind_v, (ap->rewind_n + 1) * sizeof *ap->rewind_v);
    RewindItem *it = &ap->rewind_v[ap->rewind_n++];
    memset(it, 0, sizeof *it);
    it->msg_id = msg_id;
    size_t w = strcspn(text, "\n");
    char *line = xstrncut(text, w < sizeof it->label ? w : sizeof it->label - 1);
    snprintf(it->label, sizeof it->label, "%s", line[0] ? line : "(empty message)");
    free(line);
}

void app_open_rewind(App *ap) {
    free(ap->rewind_v);
    ap->rewind_v = NULL;
    ap->rewind_n = 0;
    ap->rewind_sel = 0;
    ap->rewind_open = 0;
    ap->rewind_note[0] = 0;
    TuiSession *t = ap->cur;
    if (!t) { sys_msg(ap, "No session attached."); return; }
    if (ap->cleared_from[0] && !strcmp(ap->cleared_in, t->id))
        rewind_add(ap, 0, "/resume  (previous session)");
    size_t top = ap->rewind_n;
    /* newest checkpoint first: rewinding usually targets the last turn */
    JVal *got = tui_rewind_points(t, 0), *points = j_obj_get(got, "points");
    if (!got) { sys_msg_error(ap, "The session did not say what it can go back to."); return; }
    for (size_t i = j_arr_len(points); i > 0; i--) {
        const JVal *p = j_arr_get(points, i - 1);
        rewind_add(ap, (int)j_as_long(j_obj_get(p, "msg_id"), 0), j_as_str(j_obj_get(p, "label"), ""));
        RewindItem *it = &ap->rewind_v[ap->rewind_n - 1];
        it->turn = j_as_bool(j_obj_get(p, "turn"), 0);
        it->files = (int)j_as_long(j_obj_get(p, "files"), 0);
    }
    j_free(got);
    if (ap->rewind_n == 0) {
        sys_msg(ap, "Nothing to rewind to yet.");
        return;
    }
    if (ap->rewind_n > top) ap->rewind_sel = (int)top;
    ap->state = ST_REWIND;
    ap->dirty = 1;
}

/* The chosen prompt: which files would change is said before anything is done. */
static void rewind_choose(App *ap) {
    RewindItem *it = &ap->rewind_v[ap->rewind_sel];
    ap->rewind_note[0] = 0;
    if (!it->msg_id) {
        char id[sizeof ap->cleared_from];
        snprintf(id, sizeof id, "%s", ap->cleared_from);
        ap->state = ST_CONVERSATION;
        cmd_resume(ap, id);
        return;
    }
    j_free(ap->rewind_files);
    JVal *got = tui_rewind_points(ap->cur, it->msg_id);
    ap->rewind_files = j_obj_take(got, "files");
    free(ap->rewind_text);
    ap->rewind_text = xstrdup(j_as_str(j_obj_get(got, "text"), it->label));
    j_free(got);
    int restorable = 0;
    for (size_t i = 0; i < j_arr_len(ap->rewind_files); i++)
        restorable |= !strcmp(j_as_str(j_obj_get(j_arr_get(ap->rewind_files, i), "state"), ""), "restore");
    ap->rewind_nact = 0;
    for (int a = 0; a < RW_N; a++)
        if (restorable || (a != RW_BOTH && a != RW_CODE)) ap->rewind_act[ap->rewind_nact++] = a;
    ap->rewind_at = 0;
    ap->rewind_open = 1;
    ed_clear(&ap->rewind_ed);
}

/* The path of one file of a rewind, short where it is in the project. */
static const char *rewind_path(const App *ap, const JVal *f) {
    const char *path = j_as_str(j_obj_get(f, "path"), ""), *project = ap->cur ? ap->cur->project : "";
    size_t n = strlen(project);
    return n && !strncmp(path, project, n) && path[n] == '/' ? path + n + 1 : path;
}

char *app_rewind_file(const App *ap, const JVal *f) {
    const char *state = j_as_str(j_obj_get(f, "state"), ""), *path = rewind_path(ap, f);
    if (!strcmp(state, "outside")) return xstrdupf("%s (changed outside of fdx)", path);
    if (!strcmp(state, "link")) return xstrdupf("%s (a link)", path);
    if (!strcmp(state, "failed")) return xstrdupf("%s (could not be written)", path);
    if (j_as_bool(j_obj_get(f, "deletes"), 0)) return xstrdupf("%s  is deleted: it was new", path);
    return xstrdupf("%s  +%ld -%ld", path, j_as_long(j_obj_get(f, "add"), 0), j_as_long(j_obj_get(f, "del"), 0));
}

/* "Restored the code (2 files), but left 1 file alone: src/a.c (changed outside of fdx)" */
static char *restored_text(App *ap, const JVal *got, int conversation) {
    const JVal *skipped = j_obj_get(got, "skipped");
    int n = (int)j_as_long(j_obj_get(got, "code_reverted"), 0);
    size_t left = j_arr_len(skipped);
    Sb b;
    sb_init(&b);
    sb_addf(&b, "Restored the code%s (%d file%s)", conversation ? " and the conversation" : "", n, n == 1 ? "" : "s");
    if (left) sb_addf(&b, ", but left %zu file%s alone:", left, left == 1 ? "" : "s");
    for (size_t i = 0; i < left && i < 5; i++) {
        char *file = app_rewind_file(ap, j_arr_get(skipped, i));
        sb_addf(&b, "%s %s", i ? "," : "", file);
        free(file);
    }
    if (left > 5) sb_addf(&b, " and %zu more", left - 5);
    return b.s;
}

static void rewind_do(App *ap, int act, const char *focus) {
    TuiSession *t = ap->cur;
    RewindItem *it = &ap->rewind_v[ap->rewind_sel];
    char err[256] = "";
    if (act == RW_NEVER || !t) { ap->rewind_open = 0; return; }
    int summary = act == RW_SUM_LATER || act == RW_SUM_EARLIER;
    int code = act == RW_BOTH || act == RW_CODE, conversation = act != RW_CODE && act != RW_SUM_EARLIER;
    JVal *got = summary ? tui_summarize(t, focus, it->msg_id, act == RW_SUM_LATER, err, sizeof err)
                        : tui_rewind(t, it->msg_id, code, conversation, err, sizeof err);
    if (got && summary && !j_as_bool(j_obj_get(got, "compacted"), 0)) {
        snprintf(err, sizeof err, "%s", j_as_str(j_obj_get(got, "error"), "no summary was made"));
        j_free(got);
        got = NULL;
    }
    if (!got) {
        snprintf(ap->rewind_note, sizeof ap->rewind_note, "Nothing was changed: %.200s.", err);
    } else {
        ap->state = ST_CONVERSATION;
        ap->rewind_open = 0;
        /* put the prompt back in the editor, like Claude Code */
        if (conversation) ed_set_text(&t->ed, ap->rewind_text);
        if (code) sys_msg_owned(ap, restored_text(ap, got, conversation));
        else if (!summary) sys_msg(ap, "Restored the conversation; the files stay as they are.");
    }
    j_free(got);
}

/* One key for a field of one line. */
static void line_key(Editor *e, const Key *k) {
    switch (k->code) {
        case K_CHAR: ed_insert_cp(e, k->cp); break;
        case K_BSP: ed_backspace(e); break;
        case K_DEL: ed_delete(e); break;
        case K_LEFT: ed_left(e); break;
        case K_RIGHT: ed_right(e); break;
        case K_HOME: case CTRL_KEY('a'): ed_home(e); break;
        case K_END: case CTRL_KEY('e'): ed_end(e); break;
        case CTRL_KEY('u'): ed_kill_home(e); break;
        case CTRL_KEY('k'): ed_kill_end(e); break;
        case CTRL_KEY('w'): ed_kill_word(e); break;
        case CTRL_KEY('y'): ed_yank(e); break;
        case K_PASTE: {
            size_t len = 0;
            const char *paste = term_paste(&len);
            for (size_t i = 0; i < len; i++) ed_insert(e, paste[i] == '\n' || paste[i] == '\r' ? " " : paste + i, 1);
            break;
        }
        default: break;
    }
}

static void rewind_key(App *ap, const Key *k) {
    int back = k->code == K_ESC || k->code == CTRL_KEY('c') || k->code == CTRL_KEY('g');
    int *sel = ap->rewind_open ? &ap->rewind_at : &ap->rewind_sel;
    int n = ap->rewind_open ? ap->rewind_nact : (int)ap->rewind_n;
    int move = k->code == K_UP ? -1 : k->code == K_DOWN ? 1 : k->code == K_PGUP ? -10 : k->code == K_PGDN ? 10 : 0;
    ap->dirty = 1;
    if (move) {
        *sel += move;
        if (*sel >= n) *sel = n - 1;
        if (*sel < 0) *sel = 0;
        return;
    }
    if (!ap->rewind_open) {
        if (back) ap->state = ST_CONVERSATION;
        else if (k->code == K_HOME) *sel = 0;
        else if (k->code == K_END) *sel = n ? n - 1 : 0;
        else if (k->code == K_ENTER) rewind_choose(ap);
        return;
    }
    int act = ap->rewind_act[ap->rewind_at];
    int field = act == RW_SUM_LATER || act == RW_SUM_EARLIER;
    if (back) {
        ap->rewind_open = 0;
        ap->rewind_note[0] = 0;
    } else if (k->code == K_ENTER) {
        rewind_do(ap, act, field ? ap->rewind_ed.buf.s : NULL);
    } else if (k->code == K_CHAR && k->cp >= '1' && k->cp < (uint32_t)('1' + n) &&
               !(field && ap->rewind_ed.buf.len)) {
        rewind_do(ap, ap->rewind_act[k->cp - '1'], NULL);
    } else if (field) {
        line_key(&ap->rewind_ed, k);
    }
}

/* ---- Agents Hub details pane ---- */

static TuiSession *hub_selected(App *ap) {
    hub_refresh(ap);
    if (ap->hub_rows_n == 0) return NULL;
    if (ap->hub_sel < 0) ap->hub_sel = 0;
    if (ap->hub_sel >= (int)ap->hub_rows_n) ap->hub_sel = (int)ap->hub_rows_n - 1;
    HubRow *row = &ap->hub_rows[ap->hub_sel];
    return row->header ? NULL : row->sess;
}

/* Is the task list open? Kept over the sessions: a file that is there or not. */
static void tasks_view(App *ap, int open) {
    char *home = fs_home_dir(), *dir = path_join(home, ".local/state/fdx"), *path = path_join(dir, "tasks-open");
    if (open < 0) ap->tasks_open = access(path, F_OK) == 0;
    else {
        ap->tasks_open = open;
        if (!open) unlink(path);
        else if (fs_mkdir_p(dir) == 0) (void)fs_write_file(path, "", 0);
    }
    free(path);
    free(dir);
    free(home);
}

/* Enter the hub on a session when one is visible, never on a section header
 * (headers are selectable, but only after the user moves onto them). */
static void hub_enter(App *ap) {
    app_sync_sessions(ap);
    ap->state = ST_AGENTS_HUB;
    ap->hub_sel = 0;
    ap->hub_moved = ap->cur && !app_session_blank(ap, ap->cur);
    hub_refresh(ap);
    if (ap->hub_rows_n && ap->hub_rows[ap->hub_sel].header)
        for (size_t i = 0; i < ap->hub_rows_n; i++)
            if (!ap->hub_rows[i].header) { ap->hub_sel = (int)i; break; }
}

/* refresh the agent.list mirror for the selected session (details pane) */
static void hub_fetch_agents(App *ap) {
    char prev_id[16];
    snprintf(prev_id, sizeof prev_id, "%s", ap->hub_agents_id);
    j_free(ap->hub_agents);
    ap->hub_agents = NULL;
    ap->hub_agents_id[0] = 0;
    if (!ap->hub_details) { ap->hub_agent_sel = 0; return; }
    TuiSession *t = hub_selected(ap);
    if (!t || t->hung) { ap->hub_agent_sel = 0; return; }
    char sock[700];
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
    pthread_mutex_unlock(&ap->smgr_mx);
    ap->hub_agents = tui_hub_agents(t, sock);
    snprintf(ap->hub_agents_id, sizeof ap->hub_agents_id, "%s", t->id);
    if (strcmp(prev_id, t->id) != 0) ap->hub_agent_sel = 0;
    size_t na = ap->hub_agents ? j_arr_len(ap->hub_agents) : 0;
    if (ap->hub_agent_sel >= (int)na) ap->hub_agent_sel = na ? (int)na - 1 : 0;
    if (ap->hub_agent_sel < 0) ap->hub_agent_sel = 0;
}

/* The person leaves: what becomes of the scheduled prompts. Shown after the
 * screen is gone (main.c). */
static void note_scheduled(App *ap, TuiSession *t) {
    int background, n = tui_scheduled(t, &background);
    if (n <= 0) return;
    char *old = ap->sched_note;
    ap->sched_note = background
        ? xstrdupf("%s%d scheduled prompt%s of session %s go%s on in the background; /loop stop or /tasks ends %s.\n",
                   old ? old : "", n, n == 1 ? "" : "s", t->id, n == 1 ? "es" : "", n == 1 ? "it" : "them")
        : xstrdupf("%s%d scheduled prompt%s of session %s stop%s now; fdx --resume %s brings %s back.\n",
                   old ? old : "", n, n == 1 ? "" : "s", t->id, n == 1 ? "s" : "", t->id, n == 1 ? "it" : "them");
    free(old);
}

/* /background, ← on an empty prompt: unlike closing the window this is said on purpose. */
static void send_to_background(App *ap) {
    int n = ap->cur ? tui_background(ap->cur) : 0;
    hub_enter(ap);
    if (n > 0) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "%d scheduled prompt%s go%s on in the background", n,
                 n == 1 ? "" : "s", n == 1 ? "es" : "");
        ap->hub_note_err = 0;
    } else if (n == -2) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "The session does not answer: unknown whether its scheduled prompts go on");
        ap->hub_note_err = 1;
    }
}

/* End the attached session instead of detaching from it: the manager stops
 * the session process (kill only if it cannot stop), then the TUI exits.
 * Other sessions in the runtime keep running. */
static void app_end_current_session(App *ap) {
    TuiSession *t = ap->cur;
    if (!t) { ap->state = ST_EXIT; return; }
    char id[16];
    snprintf(id, sizeof id, "%s", t->id);
    note_scheduled(ap, t);
    pthread_mutex_lock(&ap->smgr_mx);
    if (smgr_stop(&ap->smgr, id, 5000) != 0) smgr_kill(&ap->smgr, id);
    pthread_mutex_unlock(&ap->smgr_mx);
    ap->state = ST_EXIT;
}

/* ---- trusted-directory settings view ---- */

static void trust_manager_reload(App *ap) {
    for (size_t i = 0; i < ap->trust_n; i++) free(ap->trust_v[i]);
    free(ap->trust_v);
    ap->trust_v = NULL;
    ap->trust_n = 0;
    int n = trust_list(&ap->trust_v, &ap->trust_n);
    if (n < 0) {
        ap->trust_v = NULL;
        ap->trust_n = 0;
    }
    if (ap->trustm_sel >= (int)ap->trust_n)
        ap->trustm_sel = ap->trust_n ? (int)ap->trust_n - 1 : 0;
    ap->dirty = 1;
}

static void trust_manager_open(App *ap) {
    ap->trustm_sel = 0;
    ap->trustm_reset_ms = 0;
    ap->trustm_ask = 0;
    ap->state = ST_TRUST_MANAGER;
    trust_manager_reload(ap);
}

/* Taking trust away needs a second key that is no letter, so that a sentence
 * typed into this view cannot do it: r, R or Del ask, Ctrl+X or Del confirm. */
static void trust_manager_ask(App *ap, char what) {
    if (ap->trust_n == 0) return;
    ap->trustm_ask = what;
    ap->trustm_reset_ms = now_ms();
    ap->dirty = 1;
}

static void trust_manager_confirm(App *ap) {
    if (now_ms() - ap->trustm_reset_ms < STOP_CONFIRM_TIMEOUT_MS) {
        if (ap->trustm_ask == 'R') trust_clear();
        else trust_set(ap->trust_v[ap->trustm_sel], 0);
    }
    ap->trustm_ask = 0;
    trust_manager_reload(ap);
}

static void dispatch_trust_manager(App *ap, Key *k) {
    int n = (int)ap->trust_n;
    if (ap->trustm_ask && k->code != CTRL_KEY('x') && k->code != K_DEL) {
        ap->trustm_ask = 0;                 /* any other key withdraws the question */
        ap->dirty = 1;
        if (k->code == K_ESC) return;
    }
    switch (k->code) {
        case K_UP: case K_DOWN:
            if (n > 0) ap->trustm_sel = (ap->trustm_sel + (k->code == K_DOWN ? 1 : -1) + n) % n;
            ap->dirty = 1;
            break;
        case K_HOME: ap->trustm_sel = 0; ap->dirty = 1; break;
        case K_END: ap->trustm_sel = n ? n - 1 : 0; ap->dirty = 1; break;
        case K_DEL: case CTRL_KEY('x'):
            if (ap->trustm_ask) trust_manager_confirm(ap);
            else trust_manager_ask(ap, 'r');
            break;
        case K_CHAR:
            if (k->cp == 'r' || k->cp == 'R') {
                trust_manager_ask(ap, (char)k->cp);
            } else if (k->cp == 'g' || k->cp == 'G') {
                trust_set(ap->root, 1);
                trust_manager_reload(ap);
            } else if (k->cp == 'q' || k->cp == 'Q') {
                ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
                ap->dirty = 1;
            }
            break;
        case K_ESC:
            ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
            ap->dirty = 1;
            break;
        default:
            break;
    }
}

/* Alt+S twice in the details pane: stop the selected agent. */
static void hub_agent_stop(App *ap) {
    ap->hub_note[0] = 0;
    ap->hub_note_err = 0;
    TuiSession *t = hub_selected(ap);
    if (!t) return;
    if (!ap->hub_agents || strcmp(ap->hub_agents_id, t->id) != 0) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "agent list unavailable");
        ap->hub_note_err = 1;
        ap->dirty = 1;
        return;
    }
    size_t na = j_arr_len(ap->hub_agents);
    if (ap->hub_agent_sel < 0 || (size_t)ap->hub_agent_sel >= na) return;
    char name[128];
    snprintf(name, sizeof name, "%s",
             j_as_str(j_obj_get(j_arr_get(ap->hub_agents, (size_t)ap->hub_agent_sel), "name"), ""));
    if (!name[0]) return;
    char what[16], key[160];
    snprintf(key, sizeof key, "%s/%s", t->id, name);
    snprintf(what, sizeof what, "%08x", (unsigned)hash_str(key));
    if (stop_confirm_hit(&ap->hub_agent_ask, what, now_ms()) != 1) {
        stop_confirm_arm(&ap->hub_agent_ask, what, now_ms());
        snprintf(ap->hub_note, sizeof ap->hub_note, "stop %s? alt+s to confirm", name);
        ap->hub_note_err = 1;
        ap->dirty = 1;
        return;
    }
    char sock[700];
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
    pthread_mutex_unlock(&ap->smgr_mx);
    char err[160] = "";
    if (tui_hub_stop(t, sock, name, err, sizeof err) == 0)
        snprintf(ap->hub_note, sizeof ap->hub_note, "stopped %s", name);
    else {
        snprintf(ap->hub_note, sizeof ap->hub_note, "%s", err[0] ? err : "agent.stop failed");
        ap->hub_note_err = 1;
    }
    hub_fetch_agents(ap);
    ap->dirty = 1;
}

/* Space in the hub: compose a reply without attaching. A stopped, failed or
 * unreachable session cannot take a message, so say why instead of opening a
 * dead input. */
static void hub_reply_open(App *ap) {
    ap->hub_note[0] = 0;
    ap->hub_note_err = 0;
    TuiSession *t = hub_selected(ap);
    if (!t) return;
    const char *why = NULL;
    if (!t->responds) why = "not running";
    else if (t->hung) why = "not responding";
    else if (t->status == AG_STOPPED) why = "stopped";
    else if (t->status == AG_FAILED) why = "failed";
    if (why) {
        snprintf(ap->hub_note, sizeof ap->hub_note,
                 "session-%s is %s - restart it from the CLI (fdx session restart)", t->id, why);
        ap->hub_note_err = 1;
        ap->dirty = 1;
        return;
    }
    ap->hub_reply_active = 1;
    snprintf(ap->hub_reply_id, sizeof ap->hub_reply_id, "%s", t->id);
    ed_clear(&ap->hub_reply_ed);
    ap->dirty = 1;
}

/* Enter in the reply composer: agent.send_message to the session the composer
 * was opened on, even if the hub selection moved since. */
static void hub_reply_submit(App *ap) {
    ap->hub_note[0] = 0;
    ap->hub_note_err = 0;
    if (ap->hub_reply_ed.buf.len == 0) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "type a message first");
        ap->hub_note_err = 1;
        ap->dirty = 1;
        return;
    }
    TuiSession *t = app_session_by_id(ap, ap->hub_reply_id);
    if (!t || !t->responds || t->hung) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "session is gone or stopped");
        ap->hub_note_err = 1;
        ap->hub_reply_active = 0;
        ap->dirty = 1;
        return;
    }
    char sock[700];
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
    pthread_mutex_unlock(&ap->smgr_mx);
    char err[160] = "";
    int queued = 0;
    if (tui_hub_reply(t, sock, ap->hub_reply_ed.buf.s, &queued, err, sizeof err) == 0) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "sent%s to session-%s",
                 queued ? " (queued)" : "", t->id);
        ed_clear(&ap->hub_reply_ed);
        ap->hub_reply_active = 0;
    } else {
        snprintf(ap->hub_note, sizeof ap->hub_note, "%s", err[0] ? err : "send failed");
        ap->hub_note_err = 1;
    }
    ap->dirty = 1;
}

/* Enter in the spawn bar: agent.create on the selected session, then
 * refresh the details mirror. Failures keep the typed prompt. */
static void hub_spawn_submit(App *ap) {
    TuiSession *t = app_session_by_id(ap, ap->hub_spawn_id);
    ap->hub_note[0] = 0;
    ap->hub_note_err = 0;
    if (!t) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "session is gone");
        ap->hub_note_err = 1;
        ap->hub_spawn_active = 0;
        return;
    }
    if (ap->hub_spawn_ed.buf.len == 0) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "type a prompt first");
        ap->hub_note_err = 1;
        return;
    }
    char sock[700], name[64], err[256];
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
    pthread_mutex_unlock(&ap->smgr_mx);
    if (tui_hub_spawn(t, sock, "coder", NULL, 0, ap->hub_spawn_ed.buf.s,
                      name, sizeof name, err, sizeof err) == 0) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "spawned %s", name);
        ed_clear(&ap->hub_spawn_ed);
        ap->hub_spawn_active = 0;
        hub_fetch_agents(ap);
    } else {
        snprintf(ap->hub_note, sizeof ap->hub_note, "%s",
                 err[0] ? err : "agent.create failed");
        ap->hub_note_err = 1;
    }
    ap->dirty = 1;
}

/* The permission settings that hold in `project`: ap->cfg knows only those of
 * the user, the project's own are read by its session. */
static Config *app_rules_of(const App *ap, const char *project) {
    Config *c = xmalloc(sizeof *c);
    config_load(c, NULL);
    for (int i = 0; i < ap->cfg.perm_deny.n; i++)
        if (ap->cfg.perm_deny.v[i].source == PERM_SRC_RUNTIME)
            config_perm_add(&c->perm_deny, ap->cfg.perm_deny.v[i].text, PERM_SRC_RUNTIME);
    for (int i = 0; i < ap->cfg.perm_ask.n; i++)
        if (ap->cfg.perm_ask.v[i].source == PERM_SRC_RUNTIME)
            config_perm_add(&c->perm_ask, ap->cfg.perm_ask.v[i].text, PERM_SRC_RUNTIME);
    for (int i = 0; i < ap->cfg.perm_allow.n; i++)
        if (ap->cfg.perm_allow.v[i].source == PERM_SRC_RUNTIME)
            config_perm_add(&c->perm_allow, ap->cfg.perm_allow.v[i].text, PERM_SRC_RUNTIME);
    c->permissions_only = 1;
    config_load_settings(c, project, project && trust_is_trusted(project) ? PROJECT_TRUSTED
                                                                          : PROJECT_UNTRUSTED);
    agents_announce(project, c->project_level, 0);
    return c;
}

/* The setting that keeps the session of this project out of a mode, or NULL. */
static const char *app_mode_off(const App *ap, UxMode mode, const char *project) {
    if (mode != UX_MODE_BYPASS && mode != UX_MODE_AUTO) return NULL;
    Config *c = app_rules_of(ap, project);
    int bypass = ap->cfg.perm_disable_bypass || c->perm_disable_bypass;
    int no_auto = ap->cfg.perm_disable_auto || c->perm_disable_auto;
    free(c);
    if (mode == UX_MODE_BYPASS) return bypass ? "permissions.disableBypassPermissionsMode" : NULL;
    return no_auto ? "disableAutoMode" : NULL;
}

/* Say which permission rules are not understood and which restricting settings
 * have no effect: they protect nothing. */
#define SAFE_MODE_OFF "CLAUDE.md, skills, plugins, hooks, agents, MCP servers, output styles, themes, keys and " \
                      "status line of yours and of the project are off"

static void app_report_rules(App *ap, const char *project) {
    Config *c = app_rules_of(ap, project);
    Sb b; sb_init(&b);
    if (perm_rules_report(c, &b)) {
        b.s[--b.len] = 0;
        char *text = xstrdupf("Permission rules that are not understood:\n%s", b.s);
        sys_msg_error(ap, text);
        free(text);
    }
    sb_clear(&b);
    if (config_unread_report(c, &b)) {
        b.s[--b.len] = 0;
        char *text = xstrdupf("These settings restrict something and have no effect in fdx:\n%s", b.s);
        sys_msg_error(ap, text);
        free(text);
    }
    if (c->project_denied[0]) {
        char *text = xstrdupf("Settings of this project, not used: %s. " PROJECT_DENIED_WHY, c->project_denied);
        sys_msg_error(ap, text);
        free(text);
    }
    char *order = provider_order_notice(&ap->cfg);
    if (order) sys_msg(ap, order);
    free(order);
    const char *notes = managed_settings(0)->notes;
    if (notes) {
        char *text = xstrdupf("About the managed settings of this machine:\n%.*s", (int)strlen(notes) - 1, notes);
        sys_msg_error(ap, text);
        free(text);
    }
    sb_clear(&b);
    if (sandbox_start_note(c, &b)) sys_msg_error(ap, xstrdup(b.s));
    sb_free(&b);
    free(c);
}

const char *app_start_refused(const App *ap) {
    Config *c = app_rules_of(ap, ap->root);
    const char *why = sandbox_start_refused(c);     /* static text */
    free(c);
    return why;
}

void app_rules_at_start(App *ap) {
    const char *project = ap->cur ? ap->cur->project : ap->root;
    if (app_mode_off(ap, ap->mode, project)) ap->mode = UX_MODE_MANUAL;
    if (run_options()->safe) {
        if (ap->cur) sys_msg(ap, "Safe mode: " SAFE_MODE_OFF ".");
        else snprintf(ap->hub_note, sizeof ap->hub_note, "Safe mode: /doctor in a session names what is off");
    }
    if (ap->cur) { app_report_rules(ap, project); return; }
    Config *c = app_rules_of(ap, project);
    Sb b; sb_init(&b);
    int n = perm_rules_report(c, &b), m = config_unread_report(c, &b);
    if (managed_settings(0)->notes && !ap->hub_note[0]) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "Something is wrong with the managed settings of this machine: "
                 "a session names it, and /doctor there");
        ap->hub_note_err = 1;
    } else if (n && !ap->hub_note[0]) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "%d permission rule%s not understood: "
                 "a session names %s, and /permissions there", n, n == 1 ? " is" : "s are",
                 n == 1 ? "it" : "them");
        ap->hub_note_err = 1;
    } else if (m && !ap->hub_note[0]) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "%d restricting setting%s no effect in fdx: "
                 "a session names %s, and /doctor there", m, m == 1 ? " has" : "s have",
                 m == 1 ? "it" : "them");
        ap->hub_note_err = 1;
    }
    sb_clear(&b);
    if (sandbox_start_note(c, &b) && !ap->hub_note[0]) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "%s", b.s);
        ap->hub_note_err = 1;
    }
    sb_free(&b);
    free(c);
}

/* attach helper: connect a session and open its conversation */
static int attach_and_open(App *ap, TuiSession *t) {
    char sock[700], err[256];
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
    pthread_mutex_unlock(&ap->smgr_mx);
    if (tui_attach(t, sock, err, sizeof err) != 0) {
        if (ap->state == ST_CONVERSATION) sys_msg_error(ap, err);
        else {                        /* there is no conversation on the screen to say it in */
            snprintf(ap->hub_note, sizeof ap->hub_note, "session-%s did not open: %.120s", t->id, err);
            ap->hub_note_err = 1;
            ap->dirty = 1;
        }
        t->responds = 0;
        return -1;
    }
    if (ap->cur && ap->cur != t && app_session_blank(ap, ap->cur)) {
        pthread_mutex_lock(&ap->smgr_mx);
        if (smgr_stop(&ap->smgr, ap->blank_id, 2000) == 0) ap->cur->status = AG_STOPPED;
        pthread_mutex_unlock(&ap->smgr_mx);
    }
    ap->cur = t;
    ap->unopened[0] = 0;
    app_add_start_dirs(ap, t);
    ap->state = ST_CONVERSATION;
    /* A pinned session keeps its palette; otherwise the global theme wins. */
    (void)ux_theme_apply_name(t->theme[0] ? t->theme : ap->cfg.theme);
    app_shell_state_restore(ap);
    int um = ux_mode_from_name(t->mode);
    if (um >= 0) ap->mode = (UxMode)um;   /* reattach shows the true mode */
    if (app_mode_off(ap, ap->mode, t->project)) ap->mode = UX_MODE_MANUAL;
    app_popup_close(ap);
    ap->search_active = 0;
    ap->esc_arm = 0;
    term_clear_screen();          /* never leave cells from the previous session */
    ap->dirty = 1;
    return 0;
}

void app_add_start_dirs(App *ap, TuiSession *t) {
    char why[400] = "";
    if (tui_add_env_dirs(t, why, sizeof why) != 0) {
        char *text = xstrdupf("--add-dir: %s", why);
        sys_msg_error(ap, text);
        free(text);
    }
}

/* /add-dir [path | remove path] */
static void cmd_add_dir(App *ap, const char *arg) {
    TuiSession *t = ap->cur;
    if (!t) { sys_msg(ap, "No session attached."); return; }
    int remove = !strncmp(arg, "remove ", 7);
    if (remove) arg += 7;
    while (*arg == ' ') arg++;
    if (!*arg) {
        char *text = t->dirs ? xstrdupf("Folders added to this session:\n%s"
                                        "/add-dir remove <path> takes one back.", t->dirs)
                             : xstrdup("No added folders. Usage: /add-dir <path>");
        sys_msg(ap, text);
        free(text);
        return;
    }
    /* a path that was dragged in or copied can be in quotes */
    size_t n = strlen(arg);
    while (n && arg[n - 1] == ' ') n--;
    int quoted = n > 1 && (arg[0] == '\'' || arg[0] == '"') && arg[n - 1] == arg[0];
    char *path = xstrndup(arg + quoted, n - 2 * (size_t)quoted), said[400], real[PATH_MAX] = "";
    if (remove) {                       /* by the name it has in the list */
        char *home = !strncmp(path, "~/", 2) ? fs_home_dir() : NULL;
        char *full = home ? path_join(home, path + 2) : path_join(path[0] == '/' ? "" : t->project, path);
        if (realpath(full, real)) { free(path); path = xstrdup(real); }
        free(home);
        free(full);
    }
    int rc = tui_change_dir_list(t, !remove, path, said, sizeof said);
    char *text = rc ? xstrdup(said)
               : remove ? xstrdupf("Removed %s from this session.", path)
               : xstrdupf("Added %s to this session. The tools work in it as in the project.\n"
                          "To keep it for every session of this project, name it in "
                          "permissions.additionalDirectories of .fdx/settings.local.json.", path);
    if (rc < 0) sys_msg_error(ap, text);
    else sys_msg(ap, text);
    free(text);
    free(path);
}

/* @server:uri in a message: the resource goes along like a pasted text. Any
 * other word with an @ and a colon is left alone. `said` gets a line on each. */
static void attach_resources(App *ap, TuiSession *t, const char *text, JVal *payload, Sb *said) {
    JVal *st = NULL;
    for (const char *p = text; (p = strchr(p, '@')) != NULL; p++) {
        if (p > text && !isspace((unsigned char)p[-1]) && p[-1] != '(' && p[-1] != '"') continue;
        size_t sn = strspn(p + 1, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_");
        const char *uri = p + 1 + sn + 1;
        if (!sn || p[1 + sn] != ':') continue;
        size_t un = strcspn(uri, " \t\r\n\"");
        while (un && strchr(".,;:!?)", uri[un - 1])) un--;
        if (!memchr(uri, ':', un)) continue;
        int ok = 0, known = 0;
        if (!st && (ipc_client_request(t->cl, "mcp.status", j_obj(), 1500, &ok, &st) != 0 || !ok)) break;
        for (size_t i = 0; i < j_arr_len(st); i++) {
            const char *name = j_as_str(j_obj_get(j_arr_get(st, i), "name"), "");
            size_t k = 0;                        /* other characters are written as _ */
            while (k < sn && name[k] && (name[k] == p[1 + k] ||
                   (p[1 + k] == '_' && !isalnum((unsigned char)name[k]) && name[k] != '-'))) k++;
            if (k == sn && !name[k]) known = 1;
        }
        if (!known) continue;
        char *server = xstrndup(p + 1, sn), *addr = xstrndup(uri, un);
        char *name = xstrdupf("@%s:%s", server, addr);
        int have = 0;
        for (size_t i = 0; i < j_arr_len(payload); i++)
            if (!strcmp(j_as_str(j_obj_get(j_arr_get(payload, i), "name"), ""), name)) have = 1;
        JVal *pl = j_obj(), *resp = NULL;
        j_obj_set(pl, "server", j_str(server));
        j_obj_set(pl, "uri", j_str(addr));
        ok = 0;
        if (have) j_free(pl);
        else if (ipc_client_request(t->cl, "mcp.resource.read", pl, 10000, &ok, &resp) == 0 && ok) {
            JVal *o = j_obj();
            j_obj_set(o, "name", j_str(name));
            const char *body = j_as_str(j_obj_get(resp, "text"), "");
            j_obj_set(o, "content", j_str(body));
            j_arr_add(payload, o);
            sb_addf(said, "%sAttached %s (%zu bytes)", said->len ? "\n" : "", name, strlen(body));
        } else {
            char *why = xstrdupf("%s is not attached: %s", name,
                                 j_as_str(j_obj_get(resp, "message"), "the server did not answer in time"));
            sys_msg_error(ap, why);
            free(why);
        }
        j_free(resp);
        free(server);
        free(addr);
        free(name);
    }
    j_free(st);
}

/* `/mcp__server__prompt a b` and `/server:prompt a b`: the server's prompt
 * becomes the message. 0 = there is no such prompt. */
static int run_mcp_prompt(App *ap, const char *cmd, const char *arg) {
    TuiSession *t = ap->cur;
    int full = !strncmp(cmd, "/mcp__", 6), ok = 0, found = 0;
    if (!t || !t->cl || (!full && !strchr(cmd, ':'))) return 0;
    JVal *list = NULL, *resp = NULL;
    if (ipc_client_request(t->cl, "mcp.prompts", j_obj(), 1500, &ok, &list) != 0 || !ok) { j_free(list); return 0; }
    for (size_t i = 0; i < j_arr_len(list) && !found; i++) {
        JVal *pr = j_arr_get(list, i);
        const char *server = j_as_str(j_obj_get(pr, "server"), ""), *name = j_as_str(j_obj_get(pr, "name"), "");
        char *word = xstrdupf(full ? "/mcp__%s__%s" : "/%s:%s", server, name);
        found = !strcmp(word, cmd);
        free(word);
        if (!found) continue;
        /* one word for each argument, the rest of the line for the last */
        JVal *decl = j_obj_get(pr, "arguments"), *args = j_obj(), *pl = j_obj();
        const char *p = arg;
        for (size_t k = 0; k < j_arr_len(decl); k++) {
            while (*p == ' ') p++;
            if (!*p) break;
            size_t n = k + 1 < j_arr_len(decl) ? strcspn(p, " ") : strlen(p);
            char *v = xstrndup(p, n);
            j_obj_set(args, j_as_str(j_obj_get(j_arr_get(decl, k), "name"), ""), j_str(v));
            free(v);
            p += n;
        }
        j_obj_set(pl, "server", j_str(server));
        j_obj_set(pl, "name", j_str(name));
        j_obj_set(pl, "arguments", args);
        ok = 0;
        if (ipc_client_request(t->cl, "mcp.prompt.get", pl, 10000, &ok, &resp) == 0 && ok)
            app_send_user_message(ap, t, j_as_str(j_obj_get(resp, "text"), ""), NULL, 0);
        else {
            char *said = xstrdupf("%s: %s", cmd, j_as_str(j_obj_get(resp, "message"), "the server did not answer in time"));
            sys_msg_error(ap, said);
            free(said);
        }
        j_free(resp);
    }
    j_free(list);
    return found;
}

/* What goes to the model for text and its attachments: prompt gets the pasted
 * texts (PRD 14.1), the result is the list of the attachments. *images: the
 * pictures that are only named. */
static JVal *prompt_expand(App *ap, const char *text, Attachment **atts, size_t natt,
                           Sb *prompt, int *images) {
    char *emoji = NULL;
    if (text && strchr(text, ':')) {
        size_t cap = strlen(text) * 4 + 1;
        emoji = xmalloc(cap);
        if (ux_emoji_expand(text, emoji, cap) < 0) { free(emoji); emoji = NULL; }
    }
    sb_add(prompt, emoji ? emoji : text);
    free(emoji);
    JVal *payload = j_arr();
    size_t sent = 0;                    /* one message to the session holds 8 MB */
    int images_ok = config_supports_images(&ap->cfg);
    for (size_t i = 0; i < natt; i++) {
        Attachment *at = atts[i];
        if (at->image) {
            const char *type = NULL;
            char err[400] = "the current provider does not support image input";
            char *b64 = images_ok ? media_load_image(at->path, &type, err, sizeof err) : NULL;
            if (b64 && sent + strlen(b64) > IMAGES_MESSAGE_MAX) {
                snprintf(err, sizeof err, "the pictures of one message are too large together; send it with the next one");
                free(b64);
                b64 = NULL;
            }
            if (b64) {
                sent += strlen(b64);
                JVal *o = j_obj();
                j_obj_set(o, "name", j_str(at->id));
                j_obj_set(o, "kind", j_str("image"));
                j_obj_set(o, "media_type", j_str(type));
                j_obj_set(o, "data", j_str(b64));
                j_arr_add(payload, o);
                free(b64);
                continue;
            }
            sb_addf(prompt, "\n\n[Image #%s: %s (%zu bytes) - not sent as an image: %s]",
                    at->id, at->path, at->bytes, err);
            if (images_ok) {
                char said[480];
                snprintf(said, sizeof said, "Image #%s was not sent: %s", at->id, err);
                sys_msg_error(ap, said);
            } else ++*images;
            continue;
        }
        sb_addf(prompt, "\n\n--- Pasted text #%s (+%zu lines) ---\n%s\n--- end pasted text ---",
                at->id, at->lines, at->content);
        JVal *o = j_obj();
        j_obj_set(o, "name", j_str(at->id));
        j_obj_set(o, "content", j_str(at->content));
        j_arr_add(payload, o);
    }
    return payload;
}

int app_send_user_message(App *ap, TuiSession *t, const char *text, Attachment **atts, size_t natt) {
    if (!t) return -1;
    Sb prompt; sb_init(&prompt);
    int images = 0;
    JVal *payload = prompt_expand(ap, text, atts, natt, &prompt, &images);
    Sb attached; sb_init(&attached);
    if (text && strchr(text, '@')) attach_resources(ap, t, text, payload, &attached);
    int queued = 0;
    if (tui_send(t, prompt.s, text, payload, &queued) != 0) {
        j_free(payload);   /* freed by tui_send on success (consumed) */
        sb_free(&prompt);
        sb_free(&attached);
        sys_msg_error(ap, "Failed to send: session not attached or not controller.");
        return -1;
    }
    sb_free(&prompt);
    if (attached.len) conv_add_system(&t->conv, attached.s);
    sb_free(&attached);
    if (images)
        conv_add_system(&t->conv,
                        "Image input is not supported by the current provider; "
                        "the image was sent as a text reference.");
    (void)queued;       /* the session's own event says so in the conversation */
    ap->dirty = 1;
    return 0;
}

Attachment *app_add_attachment(App *ap, const char *content) {
    char idbuf[16];
    snprintf(idbuf, sizeof idbuf, "%d", ++ap->next_att_id);
    Attachment *at = att_new(idbuf, content);
    if (ap->natt == ap->attcap) { ap->attcap = ap->attcap ? ap->attcap * 2 : 4; ap->atts = xrealloc(ap->atts, ap->attcap * sizeof *ap->atts); }
    ap->atts[ap->natt++] = at;
    return at;
}

Attachment *app_add_image_attachment(App *ap, const char *path) {
    char idbuf[16];
    snprintf(idbuf, sizeof idbuf, "%d", ++ap->next_att_id);
    struct stat st;
    size_t bytes = stat(path, &st) == 0 ? (size_t)st.st_size : 0;
    Attachment *at = att_new_image(idbuf, path, bytes);
    if (ap->natt == ap->attcap) { ap->attcap = ap->attcap ? ap->attcap * 2 : 4; ap->atts = xrealloc(ap->atts, ap->attcap * sizeof *ap->atts); }
    ap->atts[ap->natt++] = at;
    return at;
}

/* ---- popups ---- */
#define POPUP_VIEW_MAX 200

void app_popup_close(App *ap) {
    Popup *p = &ap->popup;
    if (p->kind == POPUP_THEME) {
        if (p->theme_preview) ux_theme_set((size_t)p->theme_before);
        ux_theme_preview_end();
    }
    fs_free_list(p->all_items, p->nall);
    fs_free_list(p->all_descs, p->nall);
    fs_free_list(p->payload, p->npayload);
    if (p->files) fileindex_release(ap->files, p->files);
    mention_list_free(&p->mentions);
    mention_extra_free(p->extras, p->nextra);
    free(p->items);
    free(p->descs);
    free(p->kinds);
    memset(p, 0, sizeof *p);
    p->kind = POPUP_NONE;
    ap->hub_model_pick = 0;
}

/* build a picker popup: takes ownership of the lists and shows all of them */
static void popup_set_owned(App *ap, int kind, char **items, char **descs, size_t n) {
    app_popup_close(ap);
    Popup *p = &ap->popup;
    p->kind = kind;
    p->all_items = items;
    p->all_descs = descs;
    p->n = p->nall = p->total = n;
    p->items = xmalloc((n + 1) * sizeof *p->items);
    p->descs = xmalloc((n + 1) * sizeof *p->descs);
    memcpy(p->items, items, n * sizeof *items);
    memcpy(p->descs, descs, n * sizeof *descs);
}

void app_build_emoji_popup(App *ap) {
    size_t total = ux_emoji_count();
    size_t cap = total + 8 + 1;
    char **items = xmalloc(cap * sizeof *items);
    char **descs = xmalloc(cap * sizeof *descs);
    int k = 0;
    for (int r = 0; r < ap->emoji_nrecent; r++) {
        const char *code = ap->emoji_recent[r];
        int idx = -1;
        for (size_t i = 0; i < total; i++) if (!strcmp(ux_emoji_code(i), code)) { idx = (int)i; break; }
        if (idx < 0) continue;
        items[k] = xstrdup(code);
        descs[k] = xstrdupf("Recent · %s · %s", ux_emoji_glyph((size_t)idx),
                            ux_emoji_description((size_t)idx));
        k++;
    }
    for (size_t i = 0; i < total; i++) {
        int seen = 0;
        for (int r = 0; r < ap->emoji_nrecent; r++) if (!strcmp(ap->emoji_recent[r], ux_emoji_code(i))) seen = 1;
        if (seen) continue;
        items[k] = xstrdup(ux_emoji_code(i));
        descs[k] = xstrdupf("%s · %s · %s", ux_emoji_category(i), ux_emoji_glyph(i),
                            ux_emoji_description(i));
        k++;
    }
    popup_set_owned(ap, POPUP_EMOJI, items, descs, (size_t)k);
}

void app_build_command_popup(App *ap) {
    size_t n = run_options()->no_commands ? 0 : ux_command_count();
    JVal *prompts = NULL;
    int pok = 0;
    if (!run_options()->no_commands && ap->cur && ap->cur->cl &&
        (ipc_client_request(ap->cur->cl, "mcp.prompts", j_obj(), 500, &pok, &prompts) != 0 || !pok)) {
        j_free(prompts);
        prompts = NULL;
    }
    size_t np = j_arr_len(prompts);
    char **items = xmalloc((n + np + 1) * sizeof *items);
    char **descs = xmalloc((n + np + 1) * sizeof *descs);
    size_t k = 0;
    for (size_t i = 0; i < np; i++) {
        JVal *pr = j_arr_get(prompts, i);
        items[k] = xstrdupf("/%s:%s (MCP)", j_as_str(j_obj_get(pr, "server"), ""), j_as_str(j_obj_get(pr, "name"), ""));
        descs[k++] = xstrdup(j_as_str(j_obj_get(pr, "description"), ""));
    }
    j_free(prompts);
    for (size_t i = 0; i < n; i++) {
        const UxCmd *c = ux_command_at(i);
        if (!c || c->hidden) continue;
        char abuf[96] = "";
        int na = ux_command_aliases(c->name, abuf, sizeof abuf);
        /* the menu shows the reference's `/clear (reset)` annotation; the
         * leading slash of each alias is dropped */
        char aliases[96] = "";
        if (na > 0) {
            size_t w = 0;
            for (size_t j = 0; abuf[j] && w + 1 < sizeof aliases; j++)
                if (abuf[j] != '/') aliases[w++] = abuf[j];
            aliases[w] = 0;
        }
        if (c->args && c->args[0])
            items[k] = aliases[0] ? xstrdupf("%s %s (%s)", c->name, c->args, aliases)
                                 : xstrdupf("%s %s", c->name, c->args);
        else
            items[k] = aliases[0] ? xstrdupf("%s (%s)", c->name, aliases)
                                 : xstrdup(c->name);
        descs[k] = xstrdup(c->desc);
        k++;
    }
    /* the reference's base menu order is alphabetical (aliases and argument
     * hints stay attached to their command) */
    for (size_t i = 1; i < k; i++) {
        char *it = items[i], *de = descs[i];
        size_t j = i;
        while (j > 0 && strcasecmp(items[j - 1], it) > 0) {
            items[j] = items[j - 1];
            descs[j] = descs[j - 1];
            j--;
        }
        items[j] = it;
        descs[j] = de;
    }
    popup_set_owned(ap, POPUP_COMMANDS, items, descs, k);
    app_popup_filter(ap);
}

static void files_indexed(void *ud) {     /* index worker thread */
    (void)ud;
    ev_post(EV_FILES_INDEXED, 0);
}

/* agent rows: fdx's subagent roles, labelled like the reference */
static const struct { AgentRole role; const char *desc; } AGENT_ROWS[] = {
    { ROLE_LEAD,       "Coordinates the mission and delegates work to other agents." },
    { ROLE_PLANNER,    "Breaks an objective into an ordered task plan." },
    { ROLE_RESEARCHER, "Explores the project and gathers the context a task needs." },
    { ROLE_ARCHITECT,  "Designs the implementation approach before code is written." },
    { ROLE_CODER,      "Writes and edits code in an isolated workspace." },
    { ROLE_TESTER,     "Runs tests and verifies that a change behaves as intended." },
    { ROLE_DEBUGGER,   "Diagnoses failures and fixes their root cause." },
    { ROLE_REVIEWER,   "Reviews changes adversarially before they are integrated." },
    { ROLE_INTEGRATOR, "Integrates agent changes back into the project." },
};

/* Walk the folders added to the current session for the @ picker. */
static void extra_dirs_index(App *ap) {
    for (size_t i = 0; i < ap->nextra_files; i++) free(ap->extra_files[i]);
    free(ap->extra_files);
    ap->extra_files = NULL;
    ap->nextra_files = 0;
    size_t cap = 0;
    char *all = xstrdup(ap->cur && ap->cur->dirs ? ap->cur->dirs : ""), *save = NULL;
    free(ap->extra_dirs);
    ap->extra_dirs = xstrdup(all);
    for (char *dir = strtok_r(all, "\n", &save); dir; dir = strtok_r(NULL, "\n", &save)) {
        size_t n = 0;
        char **v = fs_walk_files(dir, &n, 2000);
        for (size_t i = 0; i < n; i++) {
            if (ap->nextra_files == cap) {
                cap = cap ? cap * 2 : 64;
                ap->extra_files = xrealloc(ap->extra_files, cap * sizeof *ap->extra_files);
            }
            ap->extra_files[ap->nextra_files++] = path_join(dir, v[i]);
        }
        fs_free_list(v, n);
    }
    free(all);
}

/* Fills the picker-only rows: agents, skill paths and MCP resource topics. */
static void mention_extras_build(App *ap, MentionExtra **v, size_t *n, size_t *cap) {
    for (size_t i = 0; i < sizeof AGENT_ROWS / sizeof *AGENT_ROWS; i++) {
        char text[80];
        snprintf(text, sizeof text, "%s (agent)", agent_role_str(AGENT_ROWS[i].role));
        mention_extra_push(v, n, cap, text, AGENT_ROWS[i].desc, MENT_AGENT);
    }
    const char *project = ap->cur ? ap->cur->project : ap->root;
    AgentSet set;
    agents_discover(&set, project, project && trust_is_trusted(project) ? PROJECT_TRUSTED : PROJECT_UNTRUSTED, 0, NULL);
    for (size_t i = 0; i < set.n; i++) {
        char *name = xstrdupf("%s (agent)", set.v[i].name), *shown = utf8_visible(name);
        char *desc = utf8_visible(set.v[i].desc);
        AgentRole r;                    /* the name of a role has its row above */
        if (agent_role_from_str(set.v[i].name, &r) != 0)
            mention_extra_push(v, n, cap, shown, desc, MENT_AGENT);
        free(name);
        free(shown);
        free(desc);
    }
    agents_free(&set);
    for (size_t i = 0; i < skills_own(&ap->skills); i++) {
        const Skill *sk = &ap->skills.v[i];
        char *dir = xstrdupf("%s/", sk->dir);
        mention_extra_push(v, n, cap, dir, NULL, MENT_DIR);
        free(dir);
        if (sk->path) mention_extra_push(v, n, cap, sk->path, NULL, MENT_FILE);
    }
    /* files of the added folders, shown by their full path */
    if (strcmp(ap->extra_dirs ? ap->extra_dirs : "", ap->cur && ap->cur->dirs ? ap->cur->dirs : ""))
        extra_dirs_index(ap);
    for (size_t i = 0; i < ap->nextra_files; i++)
        mention_extra_push(v, n, cap, ap->extra_files[i], "added dir", MENT_FILE);
    /* MCP resources are the reference's `◇ topic` rows; a session without
     * a connected MCP server simply contributes none */
    if (ap->cur && ap->cur->cl) {
        int ok = 0;
        JVal *resp = NULL;
        if (ipc_client_request(ap->cur->cl, "mcp.resources", j_obj(), 1500,
                               &ok, &resp) == 0 && ok) {
            for (size_t i = 0; i < j_arr_len(resp); i++) {
                JVal *r = j_arr_get(resp, i);
                const char *uri = j_as_str(j_obj_get(r, "uri"), "");
                const char *desc = j_as_str(j_obj_get(r, "description"), "");
                const char *name = j_as_str(j_obj_get(r, "name"), "");
                if (!uri[0]) continue;
                char *text = xstrdupf("%s:%s", j_as_str(j_obj_get(r, "server"), ""), uri);
                mention_extra_push(v, n, cap, text, desc[0] ? desc : name, MENT_TOPIC);
                free(text);
            }
        }
        j_free(resp);
    }
}

static void popup_mentions_rebuild(App *ap) {
    Popup *p = &ap->popup;
    mention_list_free(&p->mentions);
    mention_extra_free(p->extras, p->nextra);
    p->extras = NULL;
    p->nextra = p->extracap = 0;
    mention_extras_build(ap, &p->extras, &p->nextra, &p->extracap);
    mention_list_build(&p->mentions, p->files, p->extras, p->nextra);
    p->mentions_live = 1;
}

/* The folder the session works in now: its worktree, or where it began. */
static const char *app_place(App *ap) {
    return ap->cur && ap->cur->tree ? ap->cur->tree : ap->root;
}

static void app_index_files(App *ap) {
    if (ap->files) return;
    snprintf(ap->files_place, sizeof ap->files_place, "%s", app_place(ap));
    ap->files = fileindex_new(ap->files_place, FILEINDEX_MAX_FILES, files_indexed, NULL);
    ap->files_ignored = !ap->cfg.respect_gitignore;
    if (ap->files_ignored) fileindex_with_ignored(ap->files);
}

static void skills_load(App *ap);   /* defined with the main loop */

/* The mode changed by a tool of the agent or in another terminal. */
static void app_follow_mode(App *ap) {
    TuiSession *t = ap->cur;
    const char *dirs = t && t->skill_dirs ? t->skill_dirs : "";
    if (strcmp(dirs, ap->skill_dirs ? ap->skill_dirs : "") && ap->state != ST_SKILLS) {
        free(ap->skill_dirs);               /* the skills of folders below that it uses */
        ap->skill_dirs = xstrdup(dirs);
        skills_nested_set(dirs);
        skills_load(ap);
    }
    if (!t || !t->mode_moved) return;
    t->mode_moved = 0;
    int mode = ux_mode_from_name(t->mode);
    if (mode >= 0) ap->mode = (UxMode)mode;
    ap->dirty = 1;
}

/* The session went into a worktree or left it: `!` commands and @ go along. */
static void app_follow_tree(App *ap) {
    TuiSession *t = ap->cur;
    if (ap->files && strcmp(ap->files_place, app_place(ap))) {
        if (ap->popup.kind == POPUP_FILES) app_popup_close(ap);
        fileindex_free(ap->files);
        ap->files = NULL;
    }
    if (!t || !t->tree_moved) return;
    t->tree_moved = 0;
    snprintf(ap->shell_cwd, sizeof ap->shell_cwd, "%s", app_place(ap));
    snprintf(ap->shell_prev_cwd, sizeof ap->shell_prev_cwd, "%s", ap->shell_cwd);
}

/* Shows the cached list at once and refreshes it in the background. The
 * caller sets token_start and filters. */
void app_build_files_popup(App *ap) {
    app_popup_close(ap);          /* wipes popup state */
    app_index_files(ap);
    ap->popup.kind = POPUP_FILES;
    ap->popup.files = fileindex_acquire(ap->files);
    popup_mentions_rebuild(ap);
    fileindex_refresh(ap->files);
}

/* a new file list arrived: swap it in, keeping the highlighted path */
static void popup_files_refreshed(App *ap) {
    Popup *p = &ap->popup;
    if (p->kind != POPUP_FILES) return;
    char *was = p->n ? xstrdup(p->items[p->sel]) : NULL;
    FileList *old = p->files;
    p->files = fileindex_acquire(ap->files);
    popup_mentions_rebuild(ap);
    app_popup_filter(ap);
    for (size_t i = 0; was && i < p->n; i++)
        if (!strcmp(p->items[i], was)) { p->sel = (int)i; break; }
    free(was);
    fileindex_release(ap->files, old);
}

/* `with_default` adds the hub picker's reset row (Claude's detached modal). */
static void model_popup_build(App *ap, int with_default) {
    /* Asked for in the settings, the request runs before the picker is shown and
     * what goes wrong is said. A provider that has a list by itself is asked
     * beside it: model_popup_refreshed. */
    char **live = NULL;
    size_t nlive = 0;
    if (ap->cfg.discover_models < 0) {
        const ProviderDef *d = provider_def(&ap->cfg, ap->cfg.provider);
        if (!d || !d->discover) nlive = 0;
        else if (model_discovery_cached(&ap->cfg, &live, &nlive) != 0 && provider_configured(&ap->cfg, d->id))
            model_discovery_start(&ap->cfg);
        ap->models_seen = model_discovery_count();
    } else if (ap->cfg.discover_models) {
        char err[160];
        if (model_discovery_fetch(&ap->cfg, &live, &nlive, err, sizeof err) != 0) {
            if (ap->cur)
                sys_msg_error(ap, xstrdupf(
                    "/model discovery: %s; showing the catalog.", err));
            nlive = 0;
        }
    }
    char **items = NULL, **descs = NULL;
    size_t n = model_discovery_rows(&ap->cfg, live, nlive, &items, &descs);
    model_discovery_free(live, nlive);
    if (with_default) {
        items = xrealloc(items, (n + 1) * sizeof *items);
        descs = xrealloc(descs, (n + 1) * sizeof *descs);
        items[n] = xstrdup("default");
        descs[n] = xstrdup("Reset to configured default");
        n++;
    }
    popup_set_owned(ap, POPUP_MODEL, items, descs, n);
}

static void app_build_model_popup_ex(App *ap, int with_default) {
    ap->models_default = with_default;
    model_popup_build(ap, with_default);
}

static void model_popup_effort(App *ap);
/* The provider's own list came while the picker was open: the row that was
 * chosen stays chosen. */
static void model_popup_refreshed(App *ap) {
    if (ap->popup.kind != POPUP_MODEL || ap->models_seen == model_discovery_count()) return;
    Popup *p = &ap->popup;
    char *was = p->n ? xstrdup(p->items[p->sel]) : NULL;
    size_t start = p->token_start;
    int hub = ap->hub_model_pick;
    model_popup_build(ap, ap->models_default);
    ap->hub_model_pick = hub;
    p->token_start = start;
    app_popup_filter(ap);
    for (size_t i = 0; was && i < p->n; i++)
        if (!strcmp(p->items[i], was)) { p->sel = (int)i; break; }
    if (!hub) model_popup_effort(ap);
    free(was);
    ap->dirty = 1;
}

/* Replace [start,cur) in the editor; the shell popup owns this small edit. */
static void replace_token(Editor *e, size_t start, const char *text) {
    size_t tlen = strlen(text);
    size_t newlen = e->buf.len - (e->cur - start) + tlen;
    while (newlen + 1 > e->buf.cap) {
        e->buf.cap = e->buf.cap ? e->buf.cap * 2 : 64;
        e->buf.s = xrealloc(e->buf.s, e->buf.cap);
    }
    memmove(e->buf.s + start + tlen, e->buf.s + e->cur, e->buf.len - e->cur);
    memcpy(e->buf.s + start, text, tlen);
    e->buf.len = newlen;
    e->buf.s[newlen] = 0;
    e->cur = start + tlen;
}

void app_build_shell_popup(App *ap, Editor *e) {
    size_t start = 0;
    int is_command = 0;
    if (!ed_shell_token(e, &start, &is_command)) return;
    char prefix[256];
    size_t plen = e->cur - start;
    if (plen >= sizeof prefix) plen = sizeof prefix - 1;
    memcpy(prefix, e->buf.s + start, plen);
    prefix[plen] = 0;

    char **items = NULL, **descs = NULL;
    int n = 0;
    if (is_command) {
        char commands[ED_COMPLETION_MAX][ED_COMPLETION_LEN];
        int count = ed_path_commands(prefix, commands, ED_COMPLETION_MAX);
        items = xmalloc((size_t)(count + 1) * sizeof *items);
        descs = xmalloc((size_t)(count + 1) * sizeof *descs);
        for (int i = 0; i < count; i++) {
            items[n] = xstrdup(commands[i]);
            descs[n++] = xstrdup("command");
        }
    } else {
        app_index_files(ap);
        FileList *files = fileindex_acquire(ap->files);
        if (files) {
            uint32_t hit[ED_COMPLETION_MAX];
            size_t total = 0;
            size_t count = filelist_prefix(files, prefix, hit, ED_COMPLETION_MAX, &total);
            items = xmalloc((count + 1) * sizeof *items);
            descs = xmalloc((count + 1) * sizeof *descs);
            for (size_t i = 0; i < count; i++) {
                const char *path = filelist_path(files, hit[i]);
                items[n] = xstrdup(path);
                descs[n++] = xstrdup("file");
            }
            fileindex_release(ap->files, files);
        }
    }
    if (n == 0) { free(items); free(descs); return; }
    if (n == 1) {
        char completed[300];
        snprintf(completed, sizeof completed, "%s%s", items[0],
                 items[0][strlen(items[0]) - 1] == '/' ? "" : " ");
        replace_token(e, start, completed);
        free(items[0]);
        free(descs[0]);
        free(items); free(descs);
        return;
    }
    char common[256];
    if (ux_common_prefix(items, (size_t)n, common, sizeof common) > plen)
        replace_token(e, start, common);
    popup_set_owned(ap, POPUP_SHELL, items, descs, (size_t)n);
    ap->popup.token_start = start > 0 ? start - 1 : 0;
    app_popup_filter(ap);
}

void app_build_model_popup(App *ap) {
    app_build_model_popup_ex(ap, 0);
    model_popup_effort(ap);
}

static void perm_scope_path(App *ap, const char *scope, char *buf, size_t n);

static const char *const THEME_ROLE_LABELS[] = {
    "Text", "Dim", "Accent", "Success", "Error", "Warning", "Permission", "Plan", "Mention",
};
static const char *const THEME_COLOR_LABELS[] = {
    "default", "gray", "cyan", "green", "red", "yellow", "blue", "magenta",
};

static void app_theme_update_notice(App *ap) {
    Popup *p = &ap->popup;
    switch (p->theme_mode) {
        case 1:
            snprintf(p->notice, sizeof p->notice,
                     "Editing \"%s\" · ↑/↓ role · ←/→ color · s save · Esc cancel", p->theme_name);
            break;
        case 2:
            snprintf(p->notice, sizeof p->notice,
                     "Rename \"%s\" to: %s_ · Enter save · Esc cancel", p->theme_original, p->theme_name);
            break;
        case 3:
            snprintf(p->notice, sizeof p->notice,
                     "Delete \"%s\"? Enter delete · Esc cancel", p->theme_original);
            break;
        default: {
            /* the other keys of the list are in docs/themes.md */
            if (p->theme_searching || p->theme_query[0])
                snprintf(p->notice, sizeof p->notice, "Search: %s_ · Enter to select · Esc to clear", p->theme_query);
            else
                snprintf(p->notice, sizeof p->notice, "%s%sEnter to select · / to search · n for a new theme · Esc to cancel",
                         p->theme_category ? ux_theme_category_name(p->theme_category) : "", p->theme_category ? " · " : "");
            break;
        }
    }
}

static int app_custom_theme_index(Config *c, const char *name) {
    for (int i = 0; i < c->ncustom_themes; i++)
        if (!strcmp(c->custom_themes[i].name, name)) return i;
    return -1;
}

static void app_custom_theme_put(Config *c, const char *name, const int slots[9]) {
    int at = app_custom_theme_index(c, name);
    if (at < 0) {
        if (c->ncustom_themes >= FDX_MAX_CUSTOM_THEMES) return;
        at = c->ncustom_themes++;
        snprintf(c->custom_themes[at].name, sizeof c->custom_themes[at].name, "%s", name);
    }
    memcpy(c->custom_themes[at].slot, slots, sizeof c->custom_themes[at].slot);
}

static void app_custom_theme_remove(Config *c, const char *name) {
    int at = app_custom_theme_index(c, name);
    if (at < 0) return;
    for (int i = at; i + 1 < c->ncustom_themes; i++) c->custom_themes[i] = c->custom_themes[i + 1];
    c->ncustom_themes--;
}

static void app_theme_scope_put(Config *c, int workspace, const char *id, const char *theme) {
    ThemeScopeDef *list = workspace ? c->workspace_themes : c->board_themes;
    int *count = workspace ? &c->nworkspace_themes : &c->nboard_themes;
    for (int i = 0; i < *count; i++)
        if (!strcmp(list[i].id, id)) {
            snprintf(list[i].theme, sizeof list[i].theme, "%s", theme);
            return;
        }
    if (*count >= FDX_MAX_THEME_SCOPES) return;
    snprintf(list[*count].id, sizeof list[*count].id, "%s", id);
    snprintf(list[*count].theme, sizeof list[*count].theme, "%s", theme);
    (*count)++;
}

static void app_theme_scope_remove(Config *c, int workspace, const char *id) {
    ThemeScopeDef *list = workspace ? c->workspace_themes : c->board_themes;
    int *count = workspace ? &c->nworkspace_themes : &c->nboard_themes;
    for (int i = 0; i < *count; i++)
        if (!strcmp(list[i].id, id)) {
            for (int j = i; j + 1 < *count; j++) list[j] = list[j + 1];
            (*count)--;
            return;
        }
}

static void app_theme_register_custom(App *ap) {
    ux_theme_clear_custom();
    for (int i = 0; i < ap->cfg.ncustom_themes; i++) {
        char err[128];
        (void)ux_theme_add_custom(ap->cfg.custom_themes[i].name, ap->cfg.custom_themes[i].slot,
                                 err, sizeof err);
    }
    int active = ux_theme_find(ap->cfg.theme);
    if (active >= 0) ux_theme_set((size_t)active);
}

static void app_theme_begin_edit(App *ap, const char *name, const int slots[9], const char *original) {
    Popup *p = &ap->popup;
    p->theme_mode = 1;
    p->theme_role = 0;
    memcpy(p->theme_slots, slots, sizeof p->theme_slots);
    snprintf(p->theme_name, sizeof p->theme_name, "%s", name);
    snprintf(p->theme_original, sizeof p->theme_original, "%s", original ? original : "");
    app_build_theme_popup(ap);
}

void app_build_theme_popup(App *ap) {
    Popup *p = &ap->popup;
    int sel = p->sel, before = p->theme_before, preview = p->theme_preview;
    int mode = p->theme_mode, role = p->theme_role, slots[9];
    memcpy(slots, p->theme_slots, sizeof slots);
    char name[32], original[32], query[32];
    snprintf(name, sizeof name, "%s", p->theme_name);
    snprintf(original, sizeof original, "%s", p->theme_original);
    snprintf(query, sizeof query, "%s", p->theme_query);
    int searching = p->theme_searching, category = p->theme_category;
    char favorites[8][32], recent[8][32];
    memcpy(favorites, p->theme_favorites, sizeof favorites);
    memcpy(recent, p->theme_recent, sizeof recent);
    int nfavorites = p->theme_nfavorites, nrecent = p->theme_nrecent;

    size_t n;
    int rows[32] = { 0 }, row_count = 0;
    char **items;
    char **descs;
    if (mode == 1) {
        n = UXC_SLOT_COUNT;
        items = xmalloc((n + 1) * sizeof *items);
        descs = xmalloc((n + 1) * sizeof *descs);
        for (size_t i = 0; i < n; i++) {
            items[i] = xstrdup(THEME_ROLE_LABELS[i]);
            descs[i] = xstrdupf("%s%s", THEME_COLOR_LABELS[slots[i] & 7],
                               (int)i == role ? " · editing" : "");
        }
    } else {
        const char *favorite_names[8], *recent_names[8];
        for (int i = 0; i < nfavorites; i++) favorite_names[i] = favorites[i];
        for (int i = 0; i < nrecent; i++) recent_names[i] = recent[i];
        for (size_t i = 0; i < ux_theme_count() && row_count < 32; i++) {
            if (!ux_theme_matches(i, query)) continue;
            if (!ux_theme_in_category(i, category, recent_names, nrecent,
                                      favorite_names, nfavorites))
                continue;
            rows[row_count++] = (int)i;
        }
        n = (size_t)row_count;
        items = xmalloc((n + 1) * sizeof *items);
        descs = xmalloc((n + 1) * sizeof *descs);
        for (size_t j = 0; j < n; j++) {
            size_t i = (size_t)rows[j];
            char palette[96];
            ux_theme_preview_label(i, palette, sizeof palette);
            int favorite = 0;
            for (int f = 0; f < nfavorites; f++) if (!strcmp(favorites[f], ux_theme_name(i))) favorite = 1;
            items[j] = xstrdup(ux_theme_name(i));
            descs[j] = xstrdupf("%s · %s%s%s", palette, ux_theme_is_custom(i) ? "custom" : "built-in",
                               ux_theme_get() == i ? " · active" : "", favorite ? " · ★" : "");
        }
    }
    popup_set_owned(ap, POPUP_THEME, items, descs, n);

    p = &ap->popup;
    p->theme_before = before;
    p->theme_preview = preview;
    p->theme_mode = mode;
    p->theme_role = role;
    memcpy(p->theme_slots, slots, sizeof slots);
    snprintf(p->theme_name, sizeof p->theme_name, "%s", name);
    snprintf(p->theme_original, sizeof p->theme_original, "%s", original);
    snprintf(p->theme_query, sizeof p->theme_query, "%s", query);
    p->theme_searching = searching;
    p->theme_category = category;
    memcpy(p->theme_favorites, favorites, sizeof favorites);
    memcpy(p->theme_recent, recent, sizeof recent);
    p->theme_nfavorites = nfavorites;
    p->theme_nrecent = nrecent;
    p->theme_count = row_count;
    for (int i = 0; i < row_count; i++) p->theme_rows[i] = rows[i];
    p->sel = (int)n == 0 ? 0 : (sel >= (int)n ? (int)n - 1 : sel);
    if (mode == 1) ux_theme_preview(p->theme_slots);
    else ux_theme_preview_end();
    app_theme_update_notice(ap);
}

static int app_selected_theme_index(Popup *p) {
    return p->theme_count > 0 && p->sel >= 0 && p->sel < p->theme_count ? p->theme_rows[p->sel] : -1;
}

static void app_theme_recent_add(Popup *p, const char *name) {
    for (int i = 0; i < p->theme_nrecent; i++)
        if (!strcmp(p->theme_recent[i], name)) {
            for (int j = i; j + 1 < p->theme_nrecent; j++) memcpy(p->theme_recent[j], p->theme_recent[j + 1], 32);
            p->theme_nrecent--;
            break;
        }
    if (p->theme_nrecent >= 8) p->theme_nrecent = 7;
    for (int i = p->theme_nrecent; i > 0; i--) memcpy(p->theme_recent[i], p->theme_recent[i - 1], 32);
    snprintf(p->theme_recent[0], 32, "%s", name);
    p->theme_nrecent++;
}

static void app_broadcast_theme(App *ap, const char *name) {
    for (size_t i = 0; ap->sess && i < ap->nsess; i++) {
        TuiSession *t = ap->sess[i];
        if (!t || t->theme_override) continue;      /* keep per-session pin */
        (void)tui_set_theme(t, name, 0);
    }
}

static void app_theme_sync_marks(App *ap) {
    Popup *p = &ap->popup;
    ux_theme_mark_prune(p->theme_favorites, &p->theme_nfavorites, UX_THEME_MARK_MAX);
    ux_theme_mark_prune(p->theme_recent, &p->theme_nrecent, UX_THEME_MARK_MAX);
    ap->cfg.ntheme_favorites = p->theme_nfavorites;
    ap->cfg.ntheme_recent = p->theme_nrecent;
    memcpy(ap->cfg.theme_favorites, p->theme_favorites, sizeof ap->cfg.theme_favorites);
    memcpy(ap->cfg.theme_recent, p->theme_recent, sizeof ap->cfg.theme_recent);
    const char *favorites[FDX_MAX_THEME_MARKS], *recent[FDX_MAX_THEME_MARKS];
    for (int i = 0; i < p->theme_nfavorites; i++) favorites[i] = p->theme_favorites[i];
    for (int i = 0; i < p->theme_nrecent; i++) recent[i] = p->theme_recent[i];
    char path[1024];
    perm_scope_path(ap, "user", path, sizeof path);
    (void)config_theme_marks_save(path, favorites, p->theme_nfavorites, recent, p->theme_nrecent);
}

static void app_theme_favorite_toggle(Popup *p, const char *name) {
    for (int i = 0; i < p->theme_nfavorites; i++)
        if (!strcmp(p->theme_favorites[i], name)) {
            for (int j = i; j + 1 < p->theme_nfavorites; j++) memcpy(p->theme_favorites[j], p->theme_favorites[j + 1], 32);
            p->theme_nfavorites--;
            return;
        }
    if (p->theme_nfavorites >= 8) p->theme_nfavorites = 7;
    for (int i = p->theme_nfavorites; i > 0; i--) memcpy(p->theme_favorites[i], p->theme_favorites[i - 1], 32);
    snprintf(p->theme_favorites[0], 32, "%s", name);
    p->theme_nfavorites++;
}

static void app_open_theme_popup(App *ap) {
    app_popup_close(ap);
    term_ask_ground(0);                     /* for "Auto" in the list */
    Popup *p = &ap->popup;
    p->theme_before = (int)ux_theme_get();
    p->theme_mode = 0;
    memcpy(p->theme_recent, ap->cfg.theme_recent, sizeof p->theme_recent);
    p->theme_nrecent = ap->cfg.ntheme_recent;
    memcpy(p->theme_favorites, ap->cfg.theme_favorites, sizeof p->theme_favorites);
    p->theme_nfavorites = ap->cfg.ntheme_favorites;
    app_build_theme_popup(ap);
}

static void app_theme_unique_name(const char *base, char *out, size_t n) {
    snprintf(out, n, "%s", base);
    for (int i = 2; ux_theme_find(out) >= 0 && i < 100; i++) snprintf(out, n, "%s-%d", base, i);
}

static void app_theme_save_edit(App *ap) {
    Popup *p = &ap->popup;
    char path[1024];
    perm_scope_path(ap, "user", path, sizeof path);
    if (config_custom_theme_save(path, p->theme_name, p->theme_slots) != 0) {
        sys_msg_error(ap, "Could not save the custom theme.");
        return;
    }
    app_custom_theme_put(&ap->cfg, p->theme_name, p->theme_slots);
    snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%s", p->theme_name);
    (void)config_theme_save(path, p->theme_name);
    app_broadcast_theme(ap, p->theme_name);
    p->theme_mode = 0;
    ux_theme_preview_end();
    app_theme_register_custom(ap);
    app_theme_sync_marks(ap);
    app_build_theme_popup(ap);
    ap->dirty = 1;
}

static void app_theme_commit_rename(App *ap) {
    Popup *p = &ap->popup;
    char path[1024];
    perm_scope_path(ap, "user", path, sizeof path);
    if (!strcmp(p->theme_original, p->theme_name)) { p->theme_mode = 0; app_build_theme_popup(ap); return; }
    if (config_custom_theme_rename(path, p->theme_original, p->theme_name) != 0) {
        sys_msg_error(ap, "Could not rename the theme (the name may already exist).");
        return;
    }
    int at = app_custom_theme_index(&ap->cfg, p->theme_original);
    if (at >= 0) snprintf(ap->cfg.custom_themes[at].name, sizeof ap->cfg.custom_themes[at].name, "%s", p->theme_name);
    if (!strcmp(ap->cfg.theme, p->theme_original)) {
        snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%s", p->theme_name);
        (void)config_theme_save(path, p->theme_name);
    app_broadcast_theme(ap, p->theme_name);
    }
    p->theme_mode = 0;
    app_theme_register_custom(ap);
    app_theme_sync_marks(ap);
    app_build_theme_popup(ap);
    ap->dirty = 1;
}

static void app_theme_commit_delete(App *ap) {
    Popup *p = &ap->popup;
    char path[1024];
    perm_scope_path(ap, "user", path, sizeof path);
    if (config_custom_theme_delete(path, p->theme_original) != 0) {
        sys_msg_error(ap, "Could not delete the theme.");
        return;
    }
    app_custom_theme_remove(&ap->cfg, p->theme_original);
    if (!strcmp(ap->cfg.theme, p->theme_original)) {
        snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "dark");
        (void)config_theme_save(path, "dark");
        app_broadcast_theme(ap, "dark");
    }
    p->theme_mode = 0;
    app_theme_register_custom(ap);
    app_theme_sync_marks(ap);
    app_build_theme_popup(ap);
    ap->dirty = 1;
}

/* defined with the permission scope helpers below */
static void perm_scope_path(App *ap, const char *scope, char *buf, size_t n);
static void profiles_path(char *buf, size_t n);

/* ---- output styles ---- */

#define STYLE_ROW config_setting_count()         /* the row of /config behind the settings */

static const char *app_project(const App *ap) { return ap->cur ? ap->cur->project : ap->root; }

static void app_styles(const App *ap, StyleSet *s) {
    const char *project = app_project(ap);
    styles_discover(s, project, project && trust_is_trusted(project) ? PROJECT_TRUSTED : PROJECT_UNTRUSTED, 0, NULL);
}

static void app_style_now(App *ap, char *buf, size_t n) {
    if (ap->cur && tui_style(ap->cur, NULL, buf, n) == 0 && buf[0]) return;
    snprintf(buf, n, "%s", ap->cfg.output_style[0] ? ap->cfg.output_style : "default");
}

/* Switch to a style, and keep it for this project. */
static void app_set_style(App *ap, const char *name) {
    StyleSet s;
    int bad = 0;
    app_styles(ap, &s);
    say(ap, cmdtext_style(ap->cur, app_project(ap), &s, name, ap->cfg.output_style, sizeof ap->cfg.output_style, &bad), bad);
    styles_free(&s);
}

/* The picker behind the row of /config. */
static void app_open_styles(App *ap) {
    StyleSet s;
    char now[FDX_STYLE_NAME_MAX];
    app_styles(ap, &s);
    app_style_now(ap, now, sizeof now);
    const Style *cur = styles_find(&s, now);
    char **items = xmalloc(s.n * sizeof *items), **descs = xmalloc(s.n * sizeof *descs);
    int sel = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (&s.v[i] == cur) sel = (int)i;
        items[i] = utf8_visible(s.v[i].name);
        descs[i] = cmdtext_style_about(&s.v[i]);
    }
    popup_set_owned(ap, POPUP_STYLE, items, descs, s.n);
    ap->popup.sel = sel;
    snprintf(ap->popup.notice, sizeof ap->popup.notice, "now %.80s · enter choose · esc", cur ? items[sel] : "default");
    ap->dirty = 1;
    styles_free(&s);
}

static void app_accept_memory(App *ap);
static void app_accept_text(App *ap, int to_file);

static void app_accept_style(App *ap) {
    char *name = xstrdup(ap->popup.items[ap->popup.sel]);
    app_popup_close(ap);
    app_set_style(ap, name);
    free(name);
}

static int app_settings_changed_count(App *ap) {
    Popup *p = &ap->popup;
    int changed = 0;
    for (int i = 0; i < config_setting_count(); i++) {
        char one[160];
        if (config_setting_diff(&ap->cfg, i, p->settings_before[i], one, sizeof one))
            changed++;
    }
    return changed;
}

/* Bottom-line status: search matches, pending before→after diff, or the
 * leave confirmation. */
static void app_settings_update_notice(App *ap) {
    Popup *p = &ap->popup;
    char diff[360] = "";
    int changed = 0;
    for (int i = 0; i < config_setting_count(); i++) {
        char one[160];
        if (!config_setting_diff(&ap->cfg, i, p->settings_before[i], one, sizeof one))
            continue;
        changed++;
        if (strlen(diff) + strlen(one) + 4 < sizeof diff) {
            if (diff[0]) strcat(diff, " · ");
            strcat(diff, one);
        }
    }
    if (p->confirm_leave) {
        char prompt[128];
        ux_settings_leave_prompt(changed, prompt, sizeof prompt);
        snprintf(p->notice, sizeof p->notice, "%s%s%s", prompt, changed ? " · " : "", diff);
    } else if (p->searching || p->query[0]) {
        snprintf(p->notice, sizeof p->notice, "Search: %s · %d match%s%s%s",
                 p->query, (int)p->n, p->n == 1 ? "" : "es",
                 changed ? " · pending: " : "", diff);
    } else if (changed) {
        snprintf(p->notice, sizeof p->notice, "Pending: %d change%s · %s",
                 changed, changed == 1 ? "" : "s", diff);
    } else {
        p->notice[0] = 0;
    }
}

void app_build_settings_popup(App *ap) {
    Popup *p = &ap->popup;
    /* popup_set_owned wipes the popup, so carry the settings-only state. */
    int sel = p->sel;
    char query[64];
    snprintf(query, sizeof query, "%s", p->query);
    char before[FDX_SETTING_ROWS][64];
    memcpy(before, p->settings_before, sizeof before);
    int searching = p->searching;
    int confirm_leave = p->confirm_leave;

    int matches[FDX_SETTING_ROWS];
    int n = config_setting_filter(&ap->cfg, query, matches, FDX_SETTING_ROWS - 1);
    char style[FDX_STYLE_NAME_MAX], hay[FDX_STYLE_NAME_MAX + 40];
    app_style_now(ap, style, sizeof style);
    snprintf(hay, sizeof hay, "output_style Output style %s", style);
    if (!query[0] || strcasestr(hay, query)) matches[n++] = STYLE_ROW;
    char **items = xmalloc((size_t)(n + 1) * sizeof *items);
    char **descs = xmalloc((size_t)(n + 1) * sizeof *descs);
    for (int i = 0; i < n; i++) {
        int row = matches[i];
        char value[64], desc[128];
        if (row == STYLE_ROW) {         /* it has a list of its own */
            items[i] = xstrdup("Output style");
            descs[i] = utf8_visible(style);
            continue;
        }
        config_setting_value(&ap->cfg, row, value, sizeof value);
        snprintf(desc, sizeof desc, "%s · %s", value, config_setting_scope_label(&ap->cfg, row));
        items[i] = xstrdup(config_setting_label(row));
        descs[i] = xstrdup(desc);
    }
    popup_set_owned(ap, POPUP_SETTINGS, items, descs, (size_t)n);

    p = &ap->popup;
    snprintf(p->query, sizeof p->query, "%s", query);
    memcpy(p->settings_before, before, sizeof before);
    p->settings_count = n;
    for (int i = 0; i < n; i++) p->settings_rows[i] = matches[i];
    p->searching = searching;
    p->confirm_leave = confirm_leave;
    p->sel = n == 0 ? 0 : (sel >= n ? n - 1 : sel);
    app_settings_update_notice(ap);
}

static void app_open_settings_popup(App *ap) {
    app_popup_close(ap);
    Popup *p = &ap->popup;
    for (int i = 0; i < config_setting_count(); i++)
        config_setting_value(&ap->cfg, i, p->settings_before[i], sizeof p->settings_before[i]);
    app_build_settings_popup(ap);
}

static void app_settings_adjust(App *ap, int delta) {
    Popup *p = &ap->popup;
    if (p->sel < 0 || p->sel >= p->settings_count) return;
    int row = p->settings_rows[p->sel];
    if (row == STYLE_ROW) { app_open_styles(ap); return; }
    if (!config_setting_adjust(&ap->cfg, row, delta)) return;
    char path[1024], ppath[1024];
    perm_scope_path(ap, "user", path, sizeof path);
    (void)config_setting_save(&ap->cfg, row, path);
    app_look(ap);
    profiles_path(ppath, sizeof ppath);
    (void)config_profile_clear_active(ppath);
    app_build_settings_popup(ap);
    ap->dirty = 1;
}

static void app_settings_reset(App *ap, int all) {
    Popup *p = &ap->popup;
    int row = p->sel >= 0 && p->sel < p->settings_count ? p->settings_rows[p->sel] : -1;
    char path[1024], ppath[1024];
    perm_scope_path(ap, "user", path, sizeof path);
    if (all) {
        config_setting_reset_all(&ap->cfg);
        (void)config_settings_save_all(&ap->cfg, path);
    } else {
        if (row < 0 || row == STYLE_ROW) return;
        config_setting_reset(&ap->cfg, row);
        (void)config_setting_save(&ap->cfg, row, path);
    }
    app_look(ap);
    profiles_path(ppath, sizeof ppath);
    (void)config_profile_clear_active(ppath);
    app_build_settings_popup(ap);
    ap->dirty = 1;
}

static void app_profiles_update_notice(App *ap) {
    Popup *p = &ap->popup;
    char path[1024], active[FDX_PROFILE_NAME_MAX] = "", err[192] = "";
    char names[FDX_PROFILE_MAX][FDX_PROFILE_NAME_MAX];
    profiles_path(path, sizeof path);
    int count = config_profile_list(path, names, FDX_PROFILE_MAX, active, sizeof active, err, sizeof err);
    char active_label[96];
    ux_settings_profile_label(active, active_label, sizeof active_label);
    if (count < 0) {
        snprintf(p->notice, sizeof p->notice, "Profiles error: %s", err);
        return;
    }
    switch (p->profile_mode) {
        case 1:
            snprintf(p->notice, sizeof p->notice, "Save as: %s_ · Enter = save · Esc = cancel", p->profile_input);
            break;
        case 2:
            snprintf(p->notice, sizeof p->notice, "Rename %s to: %s_ · Enter = rename · Esc = cancel",
                     p->profile_pending, p->profile_input);
            break;
        case 3:
            snprintf(p->notice, sizeof p->notice, "Delete \"%s\"? Enter = delete · Esc = cancel", p->profile_pending);
            break;
        case 4:
            snprintf(p->notice, sizeof p->notice, "Apply \"%s\"? Enter = apply · Esc = cancel\n%.380s",
                     p->profile_pending, p->profile_preview);
            break;
        default:
            if (p->profile_searching || p->profile_query[0])
                snprintf(p->notice, sizeof p->notice, "Search: %s · %d match%s · Esc clears",
                         p->profile_query, (int)p->n, p->n == 1 ? "" : "es");
            else
                snprintf(p->notice, sizeof p->notice,
                         "Profiles (%s) · Enter apply · s save-as · n rename · d delete · / search · Esc close",
                         active_label);
            break;
    }
}

void app_build_profiles_popup(App *ap) {
    Popup *p = &ap->popup;
    int sel = p->sel;
    char query[FDX_PROFILE_NAME_MAX], input[FDX_PROFILE_NAME_MAX], pending[FDX_PROFILE_NAME_MAX], preview[512];
    snprintf(query, sizeof query, "%s", p->profile_query);
    snprintf(input, sizeof input, "%s", p->profile_input);
    snprintf(pending, sizeof pending, "%s", p->profile_pending);
    snprintf(preview, sizeof preview, "%s", p->profile_preview);
    int searching = p->profile_searching, mode = p->profile_mode;
    int before_sel = p->sel;

    char path[1024], active[FDX_PROFILE_NAME_MAX] = "", err[192] = "";
    char names[FDX_PROFILE_MAX][FDX_PROFILE_NAME_MAX];
    profiles_path(path, sizeof path);
    int count = config_profile_list(path, names, FDX_PROFILE_MAX, active, sizeof active, err, sizeof err);
    if (count < 0) count = 0;
    char **items = xmalloc((size_t)(count + 1) * sizeof *items);
    char **descs = xmalloc((size_t)(count + 1) * sizeof *descs);
    int n = 0;
    for (int i = 0; i < count; i++) {
        if (query[0] && !strcasestr(names[i], query)) continue;
        char row[160];
        ux_profile_row(names[i], active, row, sizeof row);
        items[n] = xstrdup(names[i]);
        descs[n] = xstrdup(row);
        n++;
    }
    popup_set_owned(ap, POPUP_PROFILES, items, descs, (size_t)n);
    p = &ap->popup;
    snprintf(p->profile_query, sizeof p->profile_query, "%s", query);
    snprintf(p->profile_input, sizeof p->profile_input, "%s", input);
    snprintf(p->profile_pending, sizeof p->profile_pending, "%s", pending);
    snprintf(p->profile_preview, sizeof p->profile_preview, "%s", preview);
    p->profile_searching = searching;
    p->profile_mode = mode;
    p->sel = n == 0 ? 0 : (before_sel >= n ? n - 1 : before_sel);
    (void)sel;
    app_profiles_update_notice(ap);
}

static void app_open_profiles_popup(App *ap) {
    app_popup_close(ap);
    app_build_profiles_popup(ap);
}

static void app_profiles_enter(App *ap) {
    Popup *p = &ap->popup;
    if (p->profile_mode == 0) {
        if (p->n == 0) return;
        const char *name = p->items[p->sel];
        snprintf(p->profile_pending, sizeof p->profile_pending, "%s", name);
        char path[1024], err[192] = "";
        profiles_path(path, sizeof path);
        int changes = config_profile_preview(&ap->cfg, path, name, p->profile_preview,
                                             sizeof p->profile_preview, err, sizeof err);
        if (changes < 0) {
            sys_msg_error(ap, xstrdupf("Could not preview profile: %s", err));
            return;
        }
        p->profile_mode = 4;
        app_profiles_update_notice(ap);
        return;
    }
    char path[1024], settings[1024], err[192] = "";
    profiles_path(path, sizeof path);
    int rc = 0;
    if (p->profile_mode == 1) {
        rc = config_profile_save(&ap->cfg, path, p->profile_input, err, sizeof err);
    } else if (p->profile_mode == 2) {
        rc = config_profile_rename(path, p->profile_pending, p->profile_input, err, sizeof err);
    } else if (p->profile_mode == 3) {
        rc = config_profile_delete(path, p->profile_pending, err, sizeof err);
    } else if (p->profile_mode == 4) {
        perm_scope_path(ap, "user", settings, sizeof settings);
        rc = config_profile_apply(&ap->cfg, path, p->profile_pending, settings,
                                  p->profile_preview, sizeof p->profile_preview, err, sizeof err);
    }
    if (rc < 0) sys_msg_error(ap, xstrdupf("Profile action failed: %s", err));
    p->profile_mode = 0;
    p->profile_input[0] = 0;
    app_build_profiles_popup(ap);
    ap->dirty = 1;
}

/* the text after the "/" or "@" up to the cursor; malloc'd */
static char *popup_token(App *ap) {
    Editor *e = ap->cur ? &ap->cur->ed : &ap->new_ed;
    size_t ts = ap->popup.token_start;
    if (e->cur <= ts || ts > e->buf.len) return xstrdup("");
    return xstrndup(e->buf.s + ts + 1, e->cur - ts - 1);
}

/* Command-menu match quality: prefix of the command word, then a substring
 * of it (or of an alias), then the rest of the row (argument hint), then the
 * description. -1 = no match. */
static int command_match_score(const char *item, const char *desc, const char *token) {
    if (!token[0]) return 0;
    const char *name = item[0] == '/' ? item + 1 : item;
    size_t nl = strcspn(name, " ");
    size_t tl = strlen(token);
    if (strncasecmp(name, token, tl) == 0) return 0;
    for (size_t i = 0; i + tl <= nl; i++)
        if (!strncasecmp(name + i, token, tl)) return 1;
    char cmd[96], abuf[96];
    snprintf(cmd, sizeof cmd, "/%.*s", (int)nl, name);
    if (ux_command_aliases(cmd, abuf, sizeof abuf) > 0 && strcasestr(abuf, token))
        return 1;
    if (strcasestr(item, token)) return 2;
    if (desc && strcasestr(desc, token)) return 3;
    return -1;
}

/* rebuild the visible view from the full list; safe after any edit */
void app_popup_filter(App *ap) {
    Popup *p = &ap->popup;
    if (p->kind == POPUP_NONE) return;
    char *token = popup_token(ap);
    p->n = p->total = 0;
    if (p->kind == POPUP_FILES) {
        p->sel = 0;                       /* the best match */
        p->n = 0;
        p->descs = xrealloc(p->descs, (POPUP_VIEW_MAX + 1) * sizeof *p->descs);
        p->kinds = xrealloc(p->kinds, (POPUP_VIEW_MAX + 1) * sizeof *p->kinds);
        if (p->mentions_live) {
            uint32_t hit[POPUP_VIEW_MAX];
            p->n = mention_search(&p->mentions, token, hit, POPUP_VIEW_MAX, &p->total);
            p->items = xrealloc(p->items, (p->n + 1) * sizeof *p->items);
            for (size_t i = 0; i < p->n; i++) {
                const MentionItem *it = mention_item(&p->mentions, hit[i]);
                p->items[i] = (char *)it->text;
                p->descs[i] = (char *)it->desc;
                p->kinds[i] = (int)it->kind;
            }
        }
    } else if (p->kind == POPUP_COMMANDS) {
        /* A new filter starts from the best match: the old selection index
         * must not leak onto a different command list. */
        p->sel = 0;
        /* One ranked pass: command-name prefix, name/alias substring, the
         * rest of the row, then description. Stable within a score, so the
         * registry order is kept for equal matches. The reference also
         * matches descriptions even when a name match exists. */
        size_t *idx = xmalloc((p->nall + 1) * sizeof *idx);
        int *score = xmalloc((p->nall + 1) * sizeof *score);
        size_t nh = 0;
        for (size_t i = 0; i < p->nall; i++) {
            int sc = command_match_score(p->all_items[i], p->all_descs[i], token);
            if (sc < 0) continue;
            size_t j = nh++;
            while (j > 0 && score[j - 1] > sc) {
                score[j] = score[j - 1];
                idx[j] = idx[j - 1];
                j--;
            }
            score[j] = sc;
            idx[j] = i;
        }
        p->items = xrealloc(p->items, (nh + 1) * sizeof *p->items);
        p->descs = xrealloc(p->descs, (nh + 1) * sizeof *p->descs);
        for (size_t i = 0; i < nh; i++) {
            p->items[i] = p->all_items[idx[i]];
            p->descs[i] = p->all_descs[idx[i]];
        }
        p->n = p->total = nh;
        free(idx);
        free(score);
        if (p->sel >= (int)p->n) p->sel = p->n > 0 ? (int)p->n - 1 : 0;
    } else {
        for (size_t i = 0; i < p->nall; i++) {
            int hit = !token[0] || strcasestr(p->all_items[i], token);
            if (!hit && p->kind == POPUP_EMOJI && p->all_descs[i])
                hit = strcasestr(p->all_descs[i], token) != NULL;
            if (!hit) continue;
            p->items[p->n] = p->all_items[i];
            p->descs[p->n++] = p->all_descs[i];
        }
        p->total = p->n;
        if (p->sel >= (int)p->n) p->sel = p->n > 0 ? (int)p->n - 1 : 0;
    }
    free(token);
}

/* 1 when Enter should send the prompt instead of picking a file: nothing to
 * pick, or the mention is already a complete path */
static int popup_mention_done(App *ap) {
    char *token = popup_token(ap);
    int done = ap->popup.n == 0;
    for (size_t i = 0; !done && i < ap->popup.n; i++)
        done = !strcmp(ap->popup.items[i], token);
    free(token);
    return done;
}

/* 1 when Enter should run the command instead of accepting the menu row:
 * the typed token is already an exact command name (or alias), with or without
 * arguments: those of "/loop stop" also stand in a description. */
static int popup_command_done(App *ap) {
    char *token = popup_token(ap);
    int done = 0;
    if (token[0]) {
        char name[160];
        snprintf(name, sizeof name, "/%.*s", (int)strcspn(token, " "), token);
        done = ux_command_find(name) != NULL;
    }
    free(token);
    return done;
}

/* after an edit: a file mention stays open without matches (so Backspace can
 * recover) until a space shows that the text moved on */
static void popup_after_edit(App *ap) {
    app_popup_filter(ap);
    if (ap->popup.n) return;
    char *token = popup_token(ap);
    /* the command menu stays open with a "No commands match" row so the
     * typed text is never silently swallowed (Claude Code behavior); once
     * arguments follow the command word the menu closes */
    if (ap->popup.kind == POPUP_COMMANDS && !strchr(token, ' ')) {
        free(token);
        return;
    }
    if (ap->popup.kind != POPUP_FILES || strchr(token, ' ')) app_popup_close(ap);
    free(token);
}

/* Backspace inside a command word whose menu closed for lack of matches */
static void popup_reopen_command(App *ap, Editor *e) {
    if (!e->buf.len || e->buf.s[0] != '/' || e->cur != e->buf.len ||
        strpbrk(e->buf.s, " \n")) return;
    app_build_command_popup(ap);          /* token_start 0 */
    if (ap->popup.n == 0) app_popup_close(ap);
}

/* publish the model choice to the environment new sessions inherit */
static void app_export_model_env(const Config *c) {
    setenv("FDX_PROVIDER", c->provider, 1);
    setenv("FDX_MODEL", c->default_model, 1);
    if (c->provider_base_url[0]) setenv("FDX_BASE_URL", c->provider_base_url, 1);
    if (c->dialect[0]) setenv("FDX_DIALECT", c->dialect, 1);
    if (c->api_key_env[0]) setenv("FDX_API_KEY_ENV", c->api_key_env, 1);
}

void app_choose_model(Config *c, const char *spec) {
    char prov[FDX_PROVIDER_ID_MAX];
    const char *model;
    cmdtext_model_split(c, spec, prov, sizeof prov, &model);
    cmdtext_model_config(c, prov, model);
    app_export_model_env(c);
}

/* Switch provider/model for this process, for sessions it starts and, when it
 * is idle, for the attached one. `session_only` leaves the process default
 * untouched and only updates the attached session (Claude's `s` in /model). */
static void app_set_model_ex(App *ap, const char *prov, const char *model, int session_only,
                             const char *source) {
    if (!prov[0] || !model[0]) return;
    Config next = ap->cfg;
    cmdtext_model_config(&next, prov, model);
    char refused[512] = "";
    int live = ap->cur ? tui_set_model(ap->cur, &next, source, model, refused, sizeof refused) : -1;
    if (refused[0]) {
        sys_msg_error(ap, xstrdupf("A PreModelSwitch hook blocked the switch to %s: %s",
                                   next.default_model, refused));
        return;
    }
    const char *result;
    if (session_only) {
        result = live == 0 ? "session only"
                           : "session only: no idle attached session";
    } else {
        ap->cfg = next;
        app_export_model_env(&ap->cfg);
        result = live == 0 ? "session updated"
                           : "applies to new sessions (session busy or detached)";
    }
    sys_msg(ap, xstrdupf("Model set to %s/%s · %s", next.provider, next.default_model, result));
}

/* Hub picker: change only the model new sessions from this window use. */
static void app_set_model_default(App *ap, const char *prov, const char *model) {
    if (!prov[0] || !model[0]) return;
    cmdtext_model_config(&ap->cfg, prov, model);
    app_export_model_env(&ap->cfg);
}

/* Hub picker "default" row: restore the model configuration loaded at start. */
static void app_reset_model_default(App *ap) {
    snprintf(ap->cfg.provider, sizeof ap->cfg.provider, "%s", ap->launch_provider);
    snprintf(ap->cfg.default_model, sizeof ap->cfg.default_model, "%s", ap->launch_model);
    snprintf(ap->cfg.provider_base_url, sizeof ap->cfg.provider_base_url, "%s", ap->launch_base_url);
    snprintf(ap->cfg.dialect, sizeof ap->cfg.dialect, "%s", ap->launch_dialect);
    snprintf(ap->cfg.api_key_env, sizeof ap->cfg.api_key_env, "%s", ap->launch_key_env);
    app_export_model_env(&ap->cfg);
}

static void app_set_model(App *ap, const char *prov, const char *model) {
    app_set_model_ex(ap, prov, model, 0, "command");
}

/* Apply the highlighted /model row. session_only leaves the process default
 * alone and updates only the attached session (Claude's `s` shortcut). */
static void app_accept_model_popup(App *ap, int session_only) {
    if (ap->popup.kind != POPUP_MODEL || ap->popup.n == 0) return;
    char spec[FDX_PROVIDER_ID_MAX + 72];
    snprintf(spec, sizeof spec, "%s", ap->popup.items[ap->popup.sel]);
    char *mark = strstr(spec, " ✔");
    if (mark) *mark = 0;
    /* Live entries keep the configured base URL; catalog entries carry
     * their own default endpoint. */
    int is_live = !strncmp(ap->popup.descs[ap->popup.sel], "live", 4);
    const ProviderModel *pm = is_live ? NULL : provider_catalog_find(spec);
    const char *slash = strchr(spec, '/');
    char prov[FDX_PROVIDER_ID_MAX];
    const char *model;
    if (pm) {
        snprintf(prov, sizeof prov, "%s", pm->provider);
        model = pm->model;
    } else if (slash) {
        snprintf(prov, sizeof prov, "%.*s", (int)(slash - spec), spec);
        model = slash + 1;
    } else {
        snprintf(prov, sizeof prov, "%s", ap->cfg.provider);
        model = spec;
    }
    if (ap->hub_model_pick) {
        /* Hub modal: only the model new sessions from this window use. */
        if (!strcmp(spec, "default")) {
            app_reset_model_default(ap);
            snprintf(ap->hub_note, sizeof ap->hub_note, "new sessions: %s/%s (configured default)",
                     ap->cfg.provider, ap->cfg.default_model);
        } else {
            app_set_model_default(ap, prov, model);
            snprintf(ap->hub_note, sizeof ap->hub_note, "new sessions: %s/%s",
                     ap->cfg.provider, ap->cfg.default_model);
        }
        ap->hub_note_err = 0;
    } else {
        app_set_model_ex(ap, prov, model, session_only, "picker");
    }
    app_popup_close(ap);
    ap->dirty = 1;
}

static size_t items_common_prefix(char **items, size_t n) {
    if (!n || !items[0]) return 0;
    size_t l = strlen(items[0]);
    for (size_t i = 1; i < n && l; i++) {
        size_t k = 0;
        while (k < l && items[i][k] && items[i][k] == items[0][k]) k++;
        l = k;
    }
    return l;
}

static void sys_msg_owned(App *ap, char *text);

/* /autocompact auto|<tokens>: the size of the context at which fdx compacts by
 * itself, saved for the model. */
static void app_set_compact_window(App *ap, long tokens) {
    TuiSession *t = ap->cur;
    char path[1024], model[128], size[32], real[32];
    model_plain_name(t && t->model[0] ? t->model : ap->cfg.default_model, model, sizeof model);
    ux_tokens_short(tokens, size, sizeof size);
    if (ap->cfg.autocompact_env) {
        ux_tokens_short(ap->cfg.autocompact_fixed, real, sizeof real);
        sys_msg_owned(ap, xstrdupf("CLAUDE_CODE_AUTO_COMPACT_WINDOW is set: the auto-compact window is %s tokens. "
                                   "Nothing was saved.", real));
        return;
    }
    perm_scope_path(ap, "user", path, sizeof path);
    if (config_window_save(path, model, tokens) != 0) {
        sys_msg_error(ap, xstrdupf("Could not save the auto-compact window in %s.", path));
        return;
    }
    Config *c = xcalloc(1, sizeof *c);          /* does another file say something else? */
    config_defaults(c);
    c->ui_only = 1;
    config_load_settings(c, t ? t->project : ap->root, app_project_level(ap));
    long now = compact_window_saved(c, model), window = t ? t->context_window : 0;
    free(c);
    if (t) (void)tui_set_compact_window(t, model, now);
    Sb b;
    sb_init(&b);
    if (tokens) sb_addf(&b, "Auto-compact window: %s tokens · saved for %s", size, model);
    else if (window && !ap->cfg.context_window_set && compact_window_auto(model, window) < window) {
        ux_tokens_short(compact_window_auto(model, window), real, sizeof real);
        sb_addf(&b, "Auto-compact window: auto, %s tokens for %s", real, model);
    } else sb_addf(&b, "Auto-compact window: auto, the whole window of %s", model);
    if (ap->cfg.autocompact_fixed) {
        ux_tokens_short(ap->cfg.autocompact_fixed, real, sizeof real);
        sb_addf(&b, " · in this run --autocompact counts: %s", real);
    } else if (now != tokens) {
        ux_tokens_short(now, real, sizeof real);
        sb_addf(&b, " · another settings file sets %s, which counts here", real);
    } else if (tokens && window && window < tokens) {
        ux_tokens_short(window, real, sizeof real);
        sb_addf(&b, " · the model has only %s", real);
    }
    if (ap->cfg.autocompact_pct == 0) sb_add(&b, " · compacting by itself is off (/autocompact on)");
    sys_msg_owned(ap, b.s);
}

/* /autocompact overlay: threshold slider matching the reference dialog,
 * plus an explicit off entry. */
static void app_open_autocompact(App *ap) {
    int n = ux_autocompact_slider_count();
    char **items = xmalloc((size_t)n * sizeof *items);
    char **descs = xmalloc((size_t)n * sizeof *descs);
    for (int i = 0; i < n; i++) {
        items[i] = xstrdup(ux_autocompact_slider_label(i));
        int pct = ux_autocompact_slider_pct(i);
        if (pct == 0) descs[i] = xstrdup("no automatic compaction");
        else if (pct == 85) descs[i] = xstrdup("default: compact at 85% of the window");
        else descs[i] = xstrdupf("compact at %d%% of the window", pct);
    }
    popup_set_owned(ap, POPUP_AUTOCOMPACT, items, descs, (size_t)n);
    ap->popup.sel = ux_autocompact_slider_index(ap->cfg.autocompact_pct);
    long ctx = ap->cur ? ap->cur->context_tokens : 0;
    long win = ap->cur ? ap->cur->context_window : 0;
    if (win > 0)
        snprintf(ap->popup.notice, sizeof ap->popup.notice,
                 "Auto-compact · now %d%% · context %ld/%ld · ←/→ choose · enter apply · esc cancel",
                 ap->cfg.autocompact_pct, ctx, win);
    else
        snprintf(ap->popup.notice, sizeof ap->popup.notice,
                 "Auto-compact · now %d%% · context window unknown · ←/→ choose · enter apply · esc cancel",
                 ap->cfg.autocompact_pct);
    ap->dirty = 1;
}

static void sys_msg_owned(App *ap, char *text) { sys_msg(ap, text); free(text); }

/* Set the effort of this session and, unless it is only for the session, save
 * it for the model. `level` 0: auto. */
static void app_set_effort(App *ap, int level, int session_only) {
    char path[1024];
    int bad = 0;
    perm_scope_path(ap, "user", path, sizeof path);
    say(ap, cmdtext_effort(ap->cur, level, session_only ? NULL : path, &bad), bad);
}

/* /effort: the levels the model has. */
static void app_open_effort(App *ap) {
    static const char *const WHAT[] = { "", "fast and cheap", "balanced", "work that needs care",
                                        "long, hard tasks", "this session only" };
    TuiEffort e;
    if (!ap->cur || tui_effort(ap->cur, NULL, &e) != 0) { sys_msg_error(ap, "No session attached."); return; }
    if (!e.levels) { sys_msg_owned(ap, xstrdupf("%s has no effort levels.", e.model[0] ? e.model : "This model")); return; }
    char **items = xmalloc(EFFORT_MAX * sizeof *items), **descs = xmalloc(EFFORT_MAX * sizeof *descs);
    size_t n = 0, sel = 0;
    for (int l = EFFORT_LOW; l <= EFFORT_MAX; l++) {
        if (!(e.levels & (1u << l))) continue;
        if (l == e.level || (!e.level && l == EFFORT_MEDIUM)) sel = n;
        items[n] = xstrdup(effort_name(l));
        descs[n++] = xstrdup(WHAT[l]);
    }
    popup_set_owned(ap, POPUP_EFFORT, items, descs, n);
    ap->popup.sel = (int)sel;
    snprintf(ap->popup.notice, sizeof ap->popup.notice,
             "now %s · enter save · s this session only · esc",
             e.level ? effort_name(e.level) : "auto");
    ap->dirty = 1;
}

/* The next level up or down, for this session only. */
/* The line of the model dialog about the effort of this session. */
static void model_popup_effort(App *ap) {
    static const char *const MARK[] = { "○", "◐", "●" };
    TuiEffort e;
    ap->popup.notice[0] = 0;
    if (!ap->cur || tui_effort(ap->cur, NULL, &e) != 0 || !e.levels) return;
    int level = e.level ? e.level : EFFORT_MEDIUM;
    char name[32];
    snprintf(name, sizeof name, "%s", effort_name(level));
    name[0] = (char)toupper((unsigned char)name[0]);
    snprintf(ap->popup.notice, sizeof ap->popup.notice, "%s %s effort%s ←/→ to adjust",
             MARK[level < EFFORT_MEDIUM ? 0 : level == EFFORT_MEDIUM ? 1 : 2], name, e.level ? "" : " (default)");
}

static void app_step_effort(App *ap, int by) {
    TuiEffort e;
    if (!ap->cur || tui_effort(ap->cur, NULL, &e) != 0) { toast(ap, UX_TOAST_ERROR, "No session attached."); return; }
    char note[160];
    if (!e.levels) {
        snprintf(note, sizeof note, "%.100s has no effort levels", e.model);
        toast(ap, UX_TOAST_TURN_DONE, note);
        return;
    }
    int now = e.level ? e.level : EFFORT_MEDIUM, to = now + by;
    while (to > EFFORT_NOT && to <= EFFORT_MAX && !(e.levels & (1u << to))) to += by;
    if (to > EFFORT_NOT && to <= EFFORT_MAX && tui_effort(ap->cur, effort_name(to), &e) != 0) return;
    if (e.level == now) snprintf(note, sizeof note, "Effort stays %s", effort_name(now));
    else snprintf(note, sizeof note, "Effort %s · this session only", effort_name(e.level));
    toast(ap, UX_TOAST_TURN_DONE, note);
}

static void app_toggle_thinking(App *ap) {
    TuiEffort e;
    if (!ap->cur || tui_toggle_thinking(ap->cur, &e) != 0) { toast(ap, UX_TOAST_ERROR, "No session attached."); return; }
    toast(ap, UX_TOAST_TURN_DONE, !e.can_stop ? "Thinking can't be turned off or on for this model"
                             : e.stop ? "Thinking off · this session only" : "Thinking on · this session only");
}

static void cmd_sandbox(App *ap, const char *arg);
static void app_accept_effort(App *ap, int session_only) {
    int level = effort_parse(ap->popup.items[ap->popup.sel]);
    app_popup_close(ap);
    app_set_effort(ap, level, session_only);
    ap->dirty = 1;
}

/* The commands of the agents view */
static const char *const HUB_COMMANDS[] = { "/exit", "/help", "/model", "/resume", "/trust" };
static int hub_own_command(const char *name) {
    for (size_t i = 0; i < sizeof HUB_COMMANDS / sizeof *HUB_COMMANDS; i++) if (!strcmp(HUB_COMMANDS[i], name)) return 1;
    return 0;
}

void app_popup_accept(App *ap) {
    if (ap->popup.kind == POPUP_NONE || ap->popup.n == 0) return;
    if (ap->popup.kind == POPUP_HUB) {
        char *text = xstrdupf("%s ", ap->popup.items[ap->popup.sel]);
        text[strlen(text) - (hub_own_command(ap->popup.items[ap->popup.sel]) ? 1 : 0)] = 0;
        ed_set_text(&ap->new_ed, text);
        free(text);
        app_popup_close(ap);
        return;
    }
    if (ap->popup.kind == POPUP_SHELL) {
        Editor *e = ap->cur ? &ap->cur->ed : &ap->new_ed;
        const char *pick = ap->popup.items[ap->popup.sel];
        char completed[300];
        snprintf(completed, sizeof completed, "%s%s", pick,
                 pick[0] && pick[strlen(pick) - 1] == '/' ? "" : " ");
        replace_token(e, ap->popup.token_start + 1, completed);
        app_popup_close(ap);
        return;
    }
    if (ap->popup.kind == POPUP_SETTINGS) {
        app_settings_adjust(ap, 1);
        return;
    }
    if (ap->popup.kind == POPUP_EMOJI) {
        Editor *e = ap->cur ? &ap->cur->ed : &ap->new_ed;
        char completed[64];
        if (ux_emoji_complete(ap->popup.items[ap->popup.sel], completed, sizeof completed) == 0 &&
            ed_complete_emoji(e, ap->popup.token_start, completed) == 0) {
            ux_theme_mark_add(ap->emoji_recent, &ap->emoji_nrecent,
                              ap->popup.items[ap->popup.sel], 8);
        }
        app_popup_close(ap);
        return;
    }
    if (ap->popup.kind == POPUP_AUTOCOMPACT) {
        int pct = ux_autocompact_slider_pct(ap->popup.sel);
        ap->cfg.autocompact_pct = pct;
        int live = ap->cur && ap->cur->attached ? tui_set_autocompact(ap->cur, pct) : -1;
        char label[64];
        if (pct == 0) snprintf(label, sizeof label, "off");
        else snprintf(label, sizeof label, "at %d%%", pct);
        sys_msg(ap, xstrdupf("autocompact %s · %s", label,
                             live == 0 ? "session updated" : "applies to new sessions"));
        app_popup_close(ap);
        ap->dirty = 1;
        return;
    }
    if (ap->popup.kind == POPUP_EFFORT) { app_accept_effort(ap, 0); return; }
    if (ap->popup.kind == POPUP_SANDBOX) {
        static const char *const DO[] = { "auto-allow", "regular", "off", "strict", "status" };
        int row = ap->popup.sel;
        const char *what = row == 3 && strstr(ap->popup.items[3], ": on") ? "retry" : row >= 0 && row < 5 ? DO[row] : "status";
        app_popup_close(ap);
        cmd_sandbox(ap, what);
        return;
    }
    if (ap->popup.kind == POPUP_STYLE) { app_accept_style(ap); return; }
    if (ap->popup.kind == POPUP_MEMORY) { app_accept_memory(ap); return; }
    if (ap->popup.kind == POPUP_COPY || ap->popup.kind == POPUP_EXPORT) { app_accept_text(ap, 0); return; }
    if (ap->popup.kind == POPUP_MODEL) {
        app_accept_model_popup(ap, 0);
        return;
    }
    if (ap->popup.kind == POPUP_THEME) {
        for (size_t i = 0; i < ux_theme_count(); i++)
            if (strcmp(ux_theme_name(i), ap->popup.items[ap->popup.sel]) == 0) {
                ux_theme_set(i);
                snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%s", ux_theme_name(i));
                app_theme_recent_add(&ap->popup, ux_theme_name(i));
                app_theme_sync_marks(ap);
                char path[1024];
                perm_scope_path(ap, "user", path, sizeof path);
                (void)config_theme_save(path, ux_theme_name(i));
                app_broadcast_theme(ap, ux_theme_name(i));
                sys_msg(ap, xstrdupf("Theme set to '%s'.", ux_theme_name(i)));
                break;
            }
        ap->popup.theme_preview = 0;      /* keep the chosen theme */
        app_popup_close(ap);
        ap->dirty = 1;
        return;
    }
    Editor *e = ap->cur ? &ap->cur->ed : &ap->new_ed;
    const char *pick = ap->popup.items[ap->popup.sel];

    /* Path-style completion first: when every visible row shares a longer
     * prefix than what was typed, extend to it and keep the menu open
     * (`@topic` -> `@instabox://topic/`), like the reference. */
    if (ap->popup.kind == POPUP_FILES && ap->popup.n > 1) {
        size_t cp = items_common_prefix(ap->popup.items, ap->popup.n);
        char *tok = popup_token(ap);
        if (cp > strlen(tok)) {
            char *prefix = xstrndup(ap->popup.items[0], cp);
            int quote = strpbrk(prefix, " \t\n") != NULL;
            size_t ts = ap->popup.token_start;
            size_t remove = e->cur > ts ? e->cur - ts : 0;
            if (remove) {
                memmove(e->buf.s + ts, e->buf.s + e->cur, e->buf.len - e->cur);
                e->buf.len -= remove;
                e->buf.s[e->buf.len] = 0;
                e->cur = ts;
            }
            Sb ins; sb_init(&ins);
            sb_addf(&ins, quote ? "@\"%s\"" : "@%s", prefix);
            ed_insert(e, ins.s, ins.len);
            sb_free(&ins);
            free(prefix);
            free(tok);
            app_popup_filter(ap);
            return;
        }
        free(tok);
    }

    size_t ts = ap->popup.token_start;
    size_t remove = e->cur > ts ? e->cur - ts : 0;
    if (remove) {
        memmove(e->buf.s + ts, e->buf.s + e->cur, e->buf.len - e->cur);
        e->buf.len -= remove;
        e->buf.s[e->buf.len] = 0;
        e->cur = ts;
    }
    if (ap->popup.kind == POPUP_FILES) {   /* @path, quoted when it has blanks */
        int quote = strpbrk(pick, " \t\n") != NULL;
        Sb ins; sb_init(&ins);
        sb_addf(&ins, quote ? "@\"%s\" " : "@%s ", pick);
        ed_insert(e, ins.s, ins.len);
        sb_free(&ins);
        app_popup_close(ap);
        return;
    }
    /* insert only the command word (strip the argument hint) */
    char pickword[96];
    { const char *sp = strchr(pick, ' ');
      size_t l = sp ? (size_t)(sp - pick) : strlen(pick);
      if (l >= sizeof pickword) l = sizeof pickword - 1;
      memcpy(pickword, pick, l); pickword[l] = 0; }
    ed_insert(e, pickword, strlen(pickword));
    ed_insert(e, "  ", 2);            /* room for the argument hint */
    app_popup_close(ap);
}

/* ---- `!` shell mode (TUI-local; output added to the session mirror) ---- */

static void *shell_thread_main(void *arg) {
    App *ap = arg;
    Sb out; sb_init(&out);
    /* popen() already runs `sh -c <string>`: pass the command line unchanged.
     * The first line keeps stderr off the TUI screen and the command off its
     * keyboard input. */
    char cmdline[sizeof ap->shell_cmd + 32];
    snprintf(cmdline, sizeof cmdline, "exec </dev/null 2>&1\n%s", ap->shell_cmd);
    FILE *fp = popen(cmdline, "r");
    int code = -1;
    if (fp) {
        char buf[4096];
        size_t r;
        while ((r = fread(buf, 1, sizeof buf, fp)) > 0) {
            if (out.len < 60000) sb_addn(&out, buf, r);   /* display cap ~30k chars */
            else break;
        }
        code = pclose(fp);
    }
    sb_add(&out, "");
    sb_clear(&ap->shell_out);
    /* strip the trailing newline; an empty capture must not underflow */
    if (out.len > 0)
        sb_addn(&ap->shell_out, out.s, out.len - (out.s[out.len - 1] == '\n'));
    sb_free(&out);
    ap->shell_code = code;
    ap->shell_busy = 0;
    ev_post(EV_SHELL_DONE, 0);
    return NULL;
}

/* ---- shell-mode background jobs (TUI-local process table) ---- */

static ShellJob *shell_job_by_id(App *ap, int id) {
    for (int i = 0; i < FDX_MAX_SHELL_JOBS; i++)
        if (ap->shell_jobs[i].id == id) return &ap->shell_jobs[i];
    return NULL;
}

static void shell_job_capture(ShellJob *job) {
    if (job->outfd < 0) return;
    lseek(job->outfd, 0, SEEK_SET);
    ssize_t n = read(job->outfd, job->output, sizeof job->output - 1);
    job->output[n > 0 ? (size_t)n : 0] = 0;
    close(job->outfd);
    job->outfd = -1;
}

static void shell_jobs_poll(App *ap) {
    for (int i = 0; i < FDX_MAX_SHELL_JOBS; i++) {
        ShellJob *job = &ap->shell_jobs[i];
        if (!job->running) continue;
        int status = 0;
        pid_t done = waitpid(job->pid, &status, WNOHANG);
        if (done != job->pid) continue;
        job->running = 0;
        job->exit_code = WIFEXITED(status) ? WEXITSTATUS(status)
                         : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1;
        shell_job_capture(job);
        char msg[128];
        snprintf(msg, sizeof msg, "shell %%%d finished (exit %d)", job->id, job->exit_code);
        toast(ap, UX_TOAST_BACKGROUND, msg);
    }
}

static void shell_job_start(App *ap, const char *cmd) {
    char tmpl[] = "/tmp/fdx-shell-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) { sys_msg_error(ap, "Could not create shell output."); return; }
    unlink(tmpl);
    pid_t pid = fork();
    if (pid == 0) {
        if (ap->shell_cwd[0]) (void)chdir(ap->shell_cwd);
        for (int i = 0; i < ap->shell_nexports; i++) {
            char tmp[256];
            snprintf(tmp, sizeof tmp, "%s", ap->shell_exports[i]);
            char *eq = strchr(tmp, '=');
            if (!eq) continue;
            *eq = 0;
            setenv(tmp, eq + 1, 1);
        }
        dup2(fd, 1);
        dup2(fd, 2);
        close(fd);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) { close(fd); sys_msg_error(ap, "Could not start the shell job."); return; }
    ShellJob *slot = NULL;
    for (int i = 0; i < FDX_MAX_SHELL_JOBS; i++)
        if (!ap->shell_jobs[i].running && ap->shell_jobs[i].outfd < 0) { slot = &ap->shell_jobs[i]; break; }
    if (!slot) {
        kill(pid, SIGTERM);
        close(fd);
        sys_msg_error(ap, "Too many shell jobs; wait or kill one first.");
        return;
    }
    memset(slot, 0, sizeof *slot);
    slot->id = ++ap->shell_job_next;
    slot->pid = pid;
    slot->running = 1;
    slot->outfd = fd;
    snprintf(slot->cmd, sizeof slot->cmd, "%s", cmd);
    sys_msg(ap, xstrdupf("Background %%%d started: %s", slot->id, cmd));
}

static void shell_job_list(App *ap) {
    shell_jobs_poll(ap);
    Sb b; sb_init(&b);
    int any = 0;
    for (int i = 0; i < FDX_MAX_SHELL_JOBS; i++) {
        ShellJob *job = &ap->shell_jobs[i];
        if (!job->id) continue;
        any = 1;
        char label[320];
        ux_job_row(job->id, job->running, job->exit_code, job->cmd, label, sizeof label);
        sb_addf(&b, "\n%s", label);
    }
    if (!any) sb_add(&b, "\nNo background shell jobs.");
    /* Reuse the session process list for the other background work. */
    JVal *procs = tui_terminal_list(ap->cur);
    JVal *arr = procs ? j_obj_get(procs, "processes") : NULL;
    if (arr && j_arr_len(arr) > 0)
        sb_addf(&b, "\nSession tasks: %zu (open /tasks)", j_arr_len(arr));
    j_free(procs);
    sys_msg(ap, b.s);
    sb_free(&b);
}

static void shell_job_kill(App *ap, int id, int sig) {
    shell_jobs_poll(ap);
    ShellJob *job = shell_job_by_id(ap, id);
    if (!job) { sys_msg_error(ap, xstrdupf("No shell job %%%d.", id)); return; }
    if (job->running) kill(job->pid, sig);
    sys_msg(ap, xstrdupf("Sent %s to %%%d (%s).", sig == SIGKILL ? "SIGKILL" : "SIGTERM", id, job->cmd));
}

/* Paged output viewer: reuses the popup list with Up/Down and PgUp/PgDn. */
static void shell_job_show(App *ap, int id) {
    shell_jobs_poll(ap);
    ShellJob *job = shell_job_by_id(ap, id);
    if (!job) { sys_msg_error(ap, xstrdupf("No shell job %%%d.", id)); return; }
    if (job->running) { sys_msg_error(ap, xstrdupf("%%%d is still running; use fg %%%d to wait for it.", id, id)); return; }
    char *copy = xstrdup(job->output[0] ? job->output : "(no output)");
    size_t lines = 1;
    for (const char *q = copy; *q; q++) if (*q == '\n') lines++;
    if (lines > 1000) lines = 1000;
    char **items = xmalloc((lines + 1) * sizeof *items);
    char **descs = xmalloc((lines + 1) * sizeof *descs);
    size_t n = 0;
    char *p = copy;
    while (p && n < lines) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        items[n] = xstrdup(p);
        descs[n] = xstrdup("");
        n++;
        p = nl ? nl + 1 : NULL;
    }
    free(copy);
    popup_set_owned(ap, POPUP_JOB_OUTPUT, items, descs, n);
    snprintf(ap->popup.notice, sizeof ap->popup.notice,
             "%%%d · %s · exit %d · ↑/↓ PgUp/PgDn scroll · Esc close",
             id, job->cmd, job->exit_code);
}

static void shell_job_foreground(App *ap, int id) {
    shell_jobs_poll(ap);
    ShellJob *job = shell_job_by_id(ap, id);
    if (!job) { sys_msg_error(ap, xstrdupf("No shell job %%%d.", id)); return; }
    if (job->running) {
        int status = 0;
        (void)waitpid(job->pid, &status, 0);
        job->running = 0;
        job->exit_code = WIFEXITED(status) ? WEXITSTATUS(status)
                         : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1;
        shell_job_capture(job);
    }
    shell_job_show(ap, id);
}

static void app_shell_state_path(App *ap, char *buf, size_t n) {
    if (!ap->cur || !ap->smgr.rt.base[0]) { if (buf && n) buf[0] = 0; return; }
    snprintf(buf, n, "%s/shell-%s.json", ap->smgr.rt.base, ap->cur->id);
}

static void app_shell_state_save(App *ap) {
    if (!ap->cfg.persist_shell) return;
    char path[1200];
    app_shell_state_path(ap, path, sizeof path);
    if (!path[0]) return;
    (void)shellstate_save(path, ap->shell_cwd, ap->shell_exports, ap->shell_nexports);
}

/* Per-session state: start from the project root, then opt in to the stored
 * file. Switching sessions therefore never leaks another session's cwd. */
static void app_shell_state_restore(App *ap) {
    ap->shell_profile[0] = 0;
    /* Bring back the profile name the user last applied (the file's active
     * pointer); editing the state later marks it custom and clears this. */
    char profiles[1024];
    app_shell_profiles_path(profiles, sizeof profiles);
    char names[SHELLSTATE_MAX_PROFILES][SHELLSTATE_PROFILE_NAME], active[SHELLSTATE_PROFILE_NAME] = "";
    if (shellstate_profile_list(profiles, names, SHELLSTATE_MAX_PROFILES, active, sizeof active) >= 0 && active[0])
        snprintf(ap->shell_profile, sizeof ap->shell_profile, "%s", active);
    if (ap->root && ap->root[0]) snprintf(ap->shell_cwd, sizeof ap->shell_cwd, "%s", ap->root);
    else if (!getcwd(ap->shell_cwd, sizeof ap->shell_cwd)) snprintf(ap->shell_cwd, sizeof ap->shell_cwd, ".");
    snprintf(ap->shell_prev_cwd, sizeof ap->shell_prev_cwd, "%.1023s", ap->shell_cwd);
    ap->shell_nexports = 0;
    if (ap->cfg.persist_shell) {
        char path[1200];
        app_shell_state_path(ap, path, sizeof path);
        if (path[0] && access(path, F_OK) == 0) {
            char cwd[1024], exports[SHELLSTATE_MAX_EXPORTS][SHELLSTATE_EXPORT_LEN];
            int n = shellstate_load(path, cwd, sizeof cwd, exports, SHELLSTATE_MAX_EXPORTS);
            if (n < 0) {
                sys_msg_error(ap, "saved shell state is corrupt; starting from the project root.");
            } else {
                char resolved[4096];
                if (cwd[0] && shell_cwd_valid(cwd, resolved, sizeof resolved))
                    snprintf(ap->shell_cwd, sizeof ap->shell_cwd, "%.1023s", resolved);
                else if (cwd[0])
                    sys_msg_error(ap, "saved shell cwd is gone; using the project root.");
                snprintf(ap->shell_prev_cwd, sizeof ap->shell_prev_cwd, "%.1023s", ap->shell_cwd);
                for (int i = 0; i < n && i < SHELLSTATE_MAX_EXPORTS; i++)
                    snprintf(ap->shell_exports[i], sizeof ap->shell_exports[i], "%.255s", exports[i]);
                ap->shell_nexports = n;
                if (cwd[0] || n > 0) {
                    char notice[1200];
                    ux_shell_restored_notice(ap->shell_cwd, n, notice, sizeof notice);
                    sys_msg(ap, notice);
                }
                return;      /* saved session state wins over the default */
            }
        }
    }
    char def[SHELLSTATE_PROFILE_NAME] = "";
    if (ap->cfg.persist_shell &&
        shellstate_profile_default(profiles, def, sizeof def) == 0 && def[0]) {
        char cwd[1024], exports[SHELLSTATE_MAX_EXPORTS][SHELLSTATE_EXPORT_LEN];
        int n = shellstate_profile_apply(profiles, def, cwd, sizeof cwd, exports, SHELLSTATE_MAX_EXPORTS);
        if (n >= 0) {
            char resolved[4096];
            if (cwd[0] && shell_cwd_valid(cwd, resolved, sizeof resolved))
                snprintf(ap->shell_cwd, sizeof ap->shell_cwd, "%.1023s", resolved);
            else if (cwd[0])
                sys_msg_error(ap, xstrdupf("default shell profile cwd is gone (%s); using the project root.", cwd));
            snprintf(ap->shell_prev_cwd, sizeof ap->shell_prev_cwd, "%.1023s", ap->shell_cwd);
            for (int i = 0; i < n && i < SHELLSTATE_MAX_EXPORTS; i++)
                snprintf(ap->shell_exports[i], sizeof ap->shell_exports[i], "%.255s", exports[i]);
            ap->shell_nexports = n;
            snprintf(ap->shell_profile, sizeof ap->shell_profile, "%s", def);
            (void)shellstate_profile_set_active(profiles, def);
            sys_msg(ap, xstrdupf("default shell profile \"%s\" applied (cwd %s, %d exports).", def, ap->shell_cwd, n));
        }
    }
}

/* 1 when path is an existing directory; writes its canonical form. */
static int shell_cwd_valid(const char *path, char *out, size_t n) {
    char resolved[4096];
    struct stat st;
    if (!path || !path[0] || !realpath(path, resolved)) return 0;
    if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;
    size_t len = strlen(resolved);
    if (len >= n) return 0;
    memcpy(out, resolved, len + 1);
    return 1;
}

static void app_shell_profiles_path(char *buf, size_t n) {
    char *home = fs_home_dir();
    snprintf(buf, n, "%s/.config/fdx/shell-profiles.json", home);
    free(home);
}

/* Editing cwd/exports while a profile is active makes the state custom: the
 * badge and the persisted active pointer must agree, so both are cleared. */
static void app_shell_profile_mark_custom(App *ap) {
    if (!ap->shell_profile[0]) return;
    char path[1024];
    app_shell_profiles_path(path, sizeof path);
    (void)shellstate_profile_set_active(path, "");
    ap->shell_profile[0] = 0;
}

static void app_shell_profile_handle(App *ap, int action, const char *name) {
    char path[1024], clean[SHELLSTATE_PROFILE_NAME];
    snprintf(clean, sizeof clean, "%s", name ? name : "");
    char *end = clean + strlen(clean);
    while (end > clean && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
    app_shell_profiles_path(path, sizeof path);
    if (action == ED_SHELL_PROFILE_LIST) {
        char names[SHELLSTATE_MAX_PROFILES][SHELLSTATE_PROFILE_NAME], active[SHELLSTATE_PROFILE_NAME] = "";
        int count = shellstate_profile_list(path, names, SHELLSTATE_MAX_PROFILES, active, sizeof active);
        if (count < 0) { sys_msg_error(ap, "Could not read shell profiles."); return; }
        Sb b; sb_init(&b);
        sb_addf(&b, "Shell profiles (active: %s):", active[0] ? active : "custom");
        for (int i = 0; i < count; i++) sb_addf(&b, "\n  %s%s", names[i], !strcmp(names[i], active) ? " (active)" : "");
        if (count == 0) sb_add(&b, "\n  (none)");
        sys_msg(ap, b.s);
        sb_free(&b);
        return;
    }
    if (action == ED_SHELL_PROFILE_EXPORT) {
        char json[4096];
        if (shellstate_profile_export(path, clean[0] ? clean : NULL, json, sizeof json) == 0)
            sys_msg(ap, json);
        else
            sys_msg_error(ap, "Could not export shell profiles.");
        return;
    }
    if (action == ED_SHELL_PROFILE_IMPORT) {
        if (strlen(name) >= SHELLSTATE_IMPORT_MAX) {
            sys_msg_error(ap, xstrdupf("Profile import is too large (max %d bytes).",
                                       SHELLSTATE_IMPORT_MAX - 1));
            return;
        }
        char err[192] = "";
        int changes = shellstate_profile_import_preview(path, name, ap->profile_import_preview,
                                                        sizeof ap->profile_import_preview,
                                                        err, sizeof err);
        if (changes < 0) { sys_msg_error(ap, xstrdupf("Profile import rejected: %s", err)); return; }
        snprintf(ap->profile_import_json, sizeof ap->profile_import_json, "%s", name);
        ap->profile_import_ready = 1;
        sys_msg(ap, xstrdupf("Profile import preview (%d change%s):\n%sRun /profile import_apply to apply or /profile import_cancel to discard.",
                             changes, changes == 1 ? "" : "s", ap->profile_import_preview));
        return;
    }
    if (action == ED_SHELL_PROFILE_IMPORT_APPLY) {
        if (!ap->profile_import_ready) { sys_msg_error(ap, "No profile import preview is pending."); return; }
        char err[192] = "";
        int changes = shellstate_profile_import(path, ap->profile_import_json,
                                                ap->profile_import_preview,
                                                sizeof ap->profile_import_preview, err, sizeof err);
        ap->profile_import_ready = 0;
        if (changes < 0) sys_msg_error(ap, xstrdupf("Profile import failed: %s", err));
        else sys_msg(ap, xstrdupf("Imported %d profile change%s:\n%s", changes, changes == 1 ? "" : "s",
                                  ap->profile_import_preview));
        return;
    }
    if (action == ED_SHELL_PROFILE_IMPORT_CANCEL) {
        ap->profile_import_ready = 0;
        ap->profile_import_preview[0] = 0;
        sys_msg(ap, "Pending profile import discarded.");
        return;
    }
    if (!clean[0]) { sys_msg_error(ap, "A profile name is required."); return; }
    if (action == ED_SHELL_PROFILE_DEFAULT) {
        if (shellstate_profile_set_default(path, clean) != 0) sys_msg_error(ap, xstrdupf("No shell profile named \"%s\".", clean));
        else sys_msg(ap, xstrdupf("Default shell profile set to \"%s\".", clean));
        return;
    }
    if (action == ED_SHELL_PROFILE_RENAME) {
        char *space = strchr(clean, ' ');
        if (!space) { space = strchr(clean, '\t'); }
        if (!space) { sys_msg_error(ap, "Usage: profile rename OLD NEW"); return; }
        *space = 0;
        char *to = space + 1;
        while (*to == ' ' || *to == '\t') to++;
        if (!*to) { sys_msg_error(ap, "Usage: profile rename OLD NEW"); return; }
        if (shellstate_profile_rename(path, clean, to) != 0) {
            sys_msg_error(ap, "Could not rename the profile (name may already exist).");
            return;
        }
        if (!strcmp(ap->shell_profile, clean)) snprintf(ap->shell_profile, sizeof ap->shell_profile, "%s", to);
        sys_msg(ap, xstrdupf("Renamed shell profile \"%s\" to \"%s\".", clean, to));
        return;
    }
    if (action == ED_SHELL_PROFILE_SAVE) {
        if (!ap->shell_cwd[0]) { sys_msg_error(ap, "Shell state is not initialized yet."); return; }
        if (shellstate_profile_save(path, clean, ap->shell_cwd, ap->shell_exports, ap->shell_nexports) != 0) {
            sys_msg_error(ap, "Could not save the shell profile.");
            return;
        }
        snprintf(ap->shell_profile, sizeof ap->shell_profile, "%s", clean);
        sys_msg(ap, xstrdupf("Saved shell profile \"%s\".", clean));
    } else if (action == ED_SHELL_PROFILE_APPLY) {
        char cwd[1024], exports[SHELLSTATE_MAX_EXPORTS][SHELLSTATE_EXPORT_LEN];
        int n = shellstate_profile_apply(path, clean, cwd, sizeof cwd, exports, SHELLSTATE_MAX_EXPORTS);
        if (n < 0) { sys_msg_error(ap, xstrdupf("No shell profile named \"%s\".", clean)); return; }
        char resolved[4096];
        if (cwd[0] && !shell_cwd_valid(cwd, resolved, sizeof resolved)) {
            sys_msg_error(ap, xstrdupf("Shell profile \"%s\" points at a missing directory: %s", clean, cwd));
            return;
        }
        if (cwd[0]) snprintf(ap->shell_cwd, sizeof ap->shell_cwd, "%.1023s", resolved);
        snprintf(ap->shell_prev_cwd, sizeof ap->shell_prev_cwd, "%s", ap->shell_cwd);
        ap->shell_nexports = 0;
        for (int i = 0; i < n; i++) snprintf(ap->shell_exports[i], sizeof ap->shell_exports[i], "%.255s", exports[i]);
        ap->shell_nexports = n;
        snprintf(ap->shell_profile, sizeof ap->shell_profile, "%s", clean);
        app_shell_state_save(ap);
        sys_msg(ap, xstrdupf("Applied shell profile \"%s\" (cwd %s, %d exports).", clean, ap->shell_cwd, n));
    } else if (action == ED_SHELL_PROFILE_DELETE) {
        if (shellstate_profile_delete(path, clean) != 0) {
            sys_msg_error(ap, xstrdupf("No shell profile named \"%s\".", clean));
            return;
        }
        if (!strcmp(ap->shell_profile, clean)) ap->shell_profile[0] = 0;
        sys_msg(ap, xstrdupf("Deleted shell profile \"%s\".", clean));
    }
}

void app_start_shell(App *ap, TuiSession *t, const char *cmd) {
    int profile_action = ED_SHELL_PROFILE_NONE;
    const char *profile_name = "";
    if (ed_shell_profile_parse(cmd, &profile_action, &profile_name)) {
        app_shell_profile_handle(ap, profile_action, profile_name);
        return;
    }
    int job_kind = ED_SHELL_RUN, job_id = 0;
    ed_shell_job_parse(cmd, &job_kind, &job_id);
    if (job_kind == ED_SHELL_JOBS) { shell_job_list(ap); return; }
    if (job_kind == ED_SHELL_SHOW) { shell_job_show(ap, job_id); return; }
    if (job_kind == ED_SHELL_KILL) { shell_job_kill(ap, job_id, SIGTERM); return; }
    if (job_kind == ED_SHELL_KILL9) { shell_job_kill(ap, job_id, SIGKILL); return; }
    if (job_kind == ED_SHELL_FG) { shell_job_foreground(ap, job_id); return; }
    if (job_kind == ED_SHELL_BG) {
        char bg[sizeof ap->shell_cmd];
        snprintf(bg, sizeof bg, "%s", cmd);
        size_t len = strlen(bg);
        while (len > 0 && (bg[len - 1] == ' ' || bg[len - 1] == '\t' || bg[len - 1] == '&')) bg[--len] = 0;
        if (!bg[0]) { sys_msg_error(ap, "Empty background command."); return; }
        shell_job_start(ap, bg);
        return;
    }
    if (!ap->shell_cwd[0]) {
        if (ap->root && ap->root[0]) snprintf(ap->shell_cwd, sizeof ap->shell_cwd, "%s", ap->root);
        else if (!getcwd(ap->shell_cwd, sizeof ap->shell_cwd)) snprintf(ap->shell_cwd, sizeof ap->shell_cwd, ".");
    }
    int builtin = ED_SHELL_BUILTIN_NONE;
    const char *builtin_arg = "";
    if (ed_shell_builtin_parse(cmd, &builtin, &builtin_arg)) {
        if (builtin == ED_SHELL_BUILTIN_CD) {
            char candidate[1024], resolved[4096], old[1024];
            int from_prev = 0;
            snprintf(old, sizeof old, "%s", ap->shell_cwd);
            if (ed_shell_cd_resolve(ap->shell_cwd, ap->shell_prev_cwd, builtin_arg,
                                    candidate, sizeof candidate, &from_prev) != 0) {
                sys_msg_error(ap, xstrdupf("cd: cannot resolve %s", builtin_arg));
                return;
            }
            struct stat st;
            if (!realpath(candidate, resolved) || stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) {
                sys_msg_error(ap, xstrdupf("cd: not a directory: %s", candidate));
                return;
            }
            snprintf(ap->shell_cwd, sizeof ap->shell_cwd, "%.1023s", resolved);
            snprintf(ap->shell_prev_cwd, sizeof ap->shell_prev_cwd, "%s", old);
            app_shell_profile_mark_custom(ap);
            app_shell_state_save(ap);
            sys_msg(ap, xstrdupf("shell cwd = %s%s", ap->shell_cwd, from_prev ? " (previous)" : ""));
            return;
        }
        if (builtin == ED_SHELL_BUILTIN_PWD) {
            sys_msg(ap, ap->shell_cwd);
            return;
        }
        if (builtin == ED_SHELL_BUILTIN_ENV) {
            Sb b; sb_init(&b);
            if (ap->shell_nexports == 0) sb_add(&b, "(no exported variables)");
            for (int i = 0; i < ap->shell_nexports; i++) {
                char tmp[256], shown[256];
                snprintf(tmp, sizeof tmp, "%s", ap->shell_exports[i]);
                char *eq = strchr(tmp, '=');
                if (!eq) continue;
                *eq = 0;
                ux_env_redact(tmp, eq + 1, shown, sizeof shown);
                sb_addf(&b, "%s%s=%s", i ? "\n" : "", tmp, shown);
            }
            sys_msg(ap, b.s);
            sb_free(&b);
            return;
        }
        if (builtin == ED_SHELL_BUILTIN_UNSET) {
            char name[64];
            snprintf(name, sizeof name, "%s", builtin_arg);
            char *space = strchr(name, ' ');
            if (space) *space = 0;
            if (!ed_shell_env_name_valid(name)) { sys_msg_error(ap, "unset: invalid variable name."); return; }
            int found = -1;
            size_t nlen = strlen(name);
            for (int i = 0; i < ap->shell_nexports; i++)
                if (!strncmp(ap->shell_exports[i], name, nlen) && ap->shell_exports[i][nlen] == '=') { found = i; break; }
            if (found < 0) { sys_msg(ap, xstrdupf("%s was not exported.", name)); return; }
            for (int i = found; i + 1 < ap->shell_nexports; i++)
                memcpy(ap->shell_exports[i], ap->shell_exports[i + 1], sizeof ap->shell_exports[i]);
            ap->shell_nexports--;
            app_shell_profile_mark_custom(ap);
            app_shell_state_save(ap);
            sys_msg(ap, xstrdupf("unset %s", name));
            return;
        }
        if (builtin == ED_SHELL_BUILTIN_RESET) {
            ap->shell_nexports = 0;
            if (ap->root && ap->root[0]) snprintf(ap->shell_cwd, sizeof ap->shell_cwd, "%s", ap->root);
            else snprintf(ap->shell_cwd, sizeof ap->shell_cwd, ".");
            snprintf(ap->shell_prev_cwd, sizeof ap->shell_prev_cwd, "%.1023s", ap->shell_cwd);
            char path[1200];
            app_shell_state_path(ap, path, sizeof path);
            if (path[0]) (void)shellstate_clear(path);
            app_shell_profile_mark_custom(ap);
            sys_msg(ap, xstrdupf("shell state reset: cwd = %s, exports cleared", ap->shell_cwd));
            return;
        }
        if (builtin == ED_SHELL_BUILTIN_EXPORT) {
            char name[64], value[192];
            if (ed_shell_export_parse(builtin_arg, name, sizeof name, value, sizeof value) != 0) {
                sys_msg_error(ap, "export: use NAME=value with a valid name and a value under 192 bytes.");
                return;
            }
            char entry[256];
            snprintf(entry, sizeof entry, "%s=%s", name, value);
            int at = -1;
            size_t nlen = strlen(name);
            for (int i = 0; i < ap->shell_nexports; i++)
                if (!strncmp(ap->shell_exports[i], name, nlen) && ap->shell_exports[i][nlen] == '=') { at = i; break; }
            if (at < 0) {
                if (ap->shell_nexports >= SHELLSTATE_MAX_EXPORTS) {
                    memmove(ap->shell_exports[0], ap->shell_exports[1],
                            sizeof ap->shell_exports[0] * (SHELLSTATE_MAX_EXPORTS - 1));
                    ap->shell_nexports = SHELLSTATE_MAX_EXPORTS - 1;
                    sys_msg(ap, "Export limit reached; the oldest export was dropped.");
                }
                at = ap->shell_nexports++;
            }
            snprintf(ap->shell_exports[at], sizeof ap->shell_exports[at], "%s", entry);
            app_shell_profile_mark_custom(ap);
            app_shell_state_save(ap);
            char shown[256];
            ux_env_redact(name, value, shown, sizeof shown);
            sys_msg(ap, xstrdupf("exported %s=%s", name, shown));
            return;
        }
    }
    if (ap->shell_busy) { sys_msg_error(ap, "A shell command is already running."); return; }
    if (!t) { sys_msg_error(ap, "No session attached — open one first (/agents)."); return; }
    if (strlen(cmd) >= sizeof ap->shell_cmd) {   /* never run a cut-off command */
        sys_msg_error(ap, "Shell command too long.");
        return;
    }
    Sb wrapped; sb_init(&wrapped);
    char quoted[1200];
    sh_quote(quoted, sizeof quoted, ap->shell_cwd);
    sb_addf(&wrapped, "cd %s || exit 1;", quoted);
    for (int i = 0; i < ap->shell_nexports; i++) {
        char tmp[256];
        snprintf(tmp, sizeof tmp, "%s", ap->shell_exports[i]);
        char *eq = strchr(tmp, '=');
        if (!eq) continue;
        *eq = 0;
        sh_quote(quoted, sizeof quoted, eq + 1);
        sb_addf(&wrapped, "export %s=%s;", tmp, quoted);
    }
    sb_add(&wrapped, cmd);
    if (wrapped.len >= sizeof ap->shell_cmd) {
        sys_msg_error(ap, "Shell command too long after cwd/exports.");
        sb_free(&wrapped);
        return;
    }
    snprintf(ap->shell_cmd, sizeof ap->shell_cmd, "%s", wrapped.s);
    sb_free(&wrapped);
    snprintf(ap->shell_id, sizeof ap->shell_id, "%s", t->id);
    sb_clear(&ap->shell_out);
    ap->shell_busy = 1;
    /* local mirror: the command itself shows immediately */
    char label[560];
    snprintf(label, sizeof label, "! %.*s", (int)sizeof label - 16, cmd);
    Msg *m = conv_add_activity(&t->conv, label, NULL, ACT_RUNNING);
    (void)m;
    ap->dirty = 1;
    if (pthread_create(&ap->shell_thread, NULL, shell_thread_main, ap) != 0) {
        shell_thread_main(ap);   /* fallback: inline */
        ap->shell_busy = 0;
    } else {
        ap->shell_thread_live = 1;
    }
}

static void finish_shell(App *ap) {
    if (ap->shell_busy) return;
    /* the worker posted this event as its last action: join it before the
     * activity update so a later shell can never reuse a live pthread_t */
    if (ap->shell_thread_live) {
        pthread_join(ap->shell_thread, NULL);
        ap->shell_thread_live = 0;
        toast(ap, UX_TOAST_BACKGROUND, "shell command finished");
    }
    TuiSession *t = app_session_by_id(ap, ap->shell_id);
    if (!t) return;
    ActStatus st = ap->shell_code == 0 ? ACT_DONE : ACT_FAIL;
    /* find the running shell activity and complete it */
    for (size_t i = t->conv.n; i > 0; i--) {
        Msg *m = t->conv.msgs[i - 1];
        if (m->type == MSG_ACTIVITY && m->act.status == ACT_RUNNING) {
            /* NULL keeps the existing summary: passing m->act.summary here
             * would be a use-after-free (conv_set_activity frees it first) */
            conv_set_activity(m, NULL,
                              ap->shell_out.len ? ap->shell_out.s : "(No output)", st);
            break;
        }
    }
    ap->dirty = 1;
}

/* ---- external editor for the prompt (Ctrl+X Ctrl+E) ---- */

/* POSIX shell single-quote (paths come from the runtime dir; still escape). */
static void sh_quote(char *out, size_t n, const char *s) {
    size_t o = 0;
    if (n == 0) return;
    out[o++] = '\'';
    for (; *s && o + 5 < n; s++) {
        if (*s == '\'') { memcpy(out + o, "'\\''", 4); o += 4; }
        else out[o++] = *s;
    }
    out[o++] = '\'';
    out[o < n ? o : n - 1] = 0;
}

/* The person's editor on this file, with the terminal. 0: it ended well. */
static int run_editor(App *ap, const char *path) {
    const char *ed = getenv("VISUAL");
    if (!ed || !*ed) ed = getenv("EDITOR");
    if (!ed || !*ed) ed = "vi";
    char *q = bash_quote(path), *cmd = xstrdupf("%s %s", ed, q);
    term_suspend();
    int rc = system(cmd);
    term_resume();
    ap->dirty = 1;
    free(q);
    free(cmd);
    return rc;
}

/* Open the draft in $VISUAL/$EDITOR (fallback vi). The terminal is handed over
 * while the editor runs and always restored afterwards; on failure or an empty
 * result the draft is kept and the temp file is removed in every path. */
static void open_external_editor(App *ap, Editor *e) {
    char tmpl[1024];
    pthread_mutex_lock(&ap->smgr_mx);
    const char *base = ap->smgr.rt.base;
    snprintf(tmpl, sizeof tmpl, "%s/fdx-edit-XXXXXX", base[0] ? base : "/tmp");
    pthread_mutex_unlock(&ap->smgr_mx);

    int fd = mkstemp(tmpl);
    if (fd < 0) { sys_msg_error(ap, "Editor: could not create a temp file."); return; }
    (void)fchmod(fd, 0600);   /* mkstemp already uses 0600; keep it explicit */
    int wrote = ed_draft_write(e, fd);
    close(fd);
    if (wrote != 0) {
        unlink(tmpl);
        sys_msg_error(ap, "Editor: could not write the draft.");
        return;
    }

    int rc = run_editor(ap, tmpl);
    int loaded = -1;
    if (rc == 0) loaded = ed_draft_load(e, tmpl);
    unlink(tmpl);

    if (rc != 0) sys_msg_error(ap, "Editor exited with an error; draft kept.");
    else if (loaded < 0) sys_msg_error(ap, "Editor: could not read the result; draft kept.");
    else if (loaded == 0) sys_msg(ap, "Editor returned an empty draft; draft kept.");
    else sys_msg(ap, "Draft updated in the editor (Ctrl+_ undoes).");
}

/* Open an arbitrary text block in the editor (plan editing). Returns 1 when
 * it was replaced, 0 when unchanged, empty or failed. */
static int open_text_in_editor(App *ap, char **text, const char *what, int read_only) {
    const char *label = (what && *what) ? what : "text";
    char note[256];
    if (!text || !*text) return 0;
    const char *ed = getenv("VISUAL");
    if (!ed || !*ed) ed = getenv("EDITOR");
    if (!ed || !*ed) ed = "vi";
    char tmpl[1024];
    pthread_mutex_lock(&ap->smgr_mx);
    const char *base = ap->smgr.rt.base;
    snprintf(tmpl, sizeof tmpl, "%s/fdx-edit-XXXXXX", base[0] ? base : "/tmp");
    pthread_mutex_unlock(&ap->smgr_mx);
    int fd = mkstemp(tmpl);
    if (fd < 0) { sys_msg_error(ap, "Editor: could not create a temp file."); return 0; }
    (void)fchmod(fd, 0600);
    const char *src = *text;
    size_t len = strlen(src), off = 0;
    int failed = 0;
    while (off < len) {
        ssize_t n = write(fd, src + off, len - off);
        if (n < 0) { if (errno == EINTR) continue; failed = 1; break; }
        if (n == 0) { failed = 1; break; }
        off += (size_t)n;
    }
    close(fd);
    if (failed) {
        unlink(tmpl);
        snprintf(note, sizeof note, "Editor: could not write the %s.", label);
        sys_msg_error(ap, note);
        return 0;
    }
    char qpath[1200];
    sh_quote(qpath, sizeof qpath, tmpl);
    char cmd[1600];
    snprintf(cmd, sizeof cmd, "%s %s", ed, qpath);
    term_suspend();
    int rc = system(cmd);
    term_resume();
    ap->dirty = 1;
    char *data = NULL;
    size_t dlen = 0;
    int read_ok = rc == 0 && fs_read_file(tmpl, &data, &dlen) == 0;
    unlink(tmpl);
    if (!read_ok) {
        free(data);
        snprintf(note, sizeof note, "Editor exited with an error; %s kept.", label);
        sys_msg_error(ap, note);
        return 0;
    }
    while (dlen > 0 && (data[dlen - 1] == '\n' || data[dlen - 1] == '\r')) data[--dlen] = 0;
    if (read_only) { free(data); return 0; }
    if (dlen == 0) {
        free(data);
        snprintf(note, sizeof note, "Editor returned an empty %s; %s kept.", label, label);
        sys_msg(ap, note);
        return 0;
    }
    free(*text);
    *text = data;
    snprintf(note, sizeof note, "%s updated in the editor.", label);
    sys_msg(ap, note);
    return 1;
}

/* ---- help overlay ---- */
void app_show_help(App *ap) {
    if (ap->state != ST_HELP) ap->help_return = ap->state;
    ap->help_off = 0;
    ap->state = ST_HELP;
    ap->dirty = 1;
}

/* ---- slash commands ---- */

static void panel_open(App *ap, int kind);
static void cmd_help(App *ap) { panel_open(ap, PANEL_HELP); }

/* /bug: collect the environment into a report file the user can attach. */
static void cmd_bug(App *ap, const char *desc) {
    struct utsname un;
    char system[256] = "";
    if (uname(&un) == 0)
        snprintf(system, sizeof system, "%s %s (%s)", un.sysname, un.release, un.machine);
    pthread_mutex_lock(&ap->smgr_mx);
    const char *rt = ap->smgr.rt.base[0] ? ap->smgr.rt.base : "";
    char logs[1200];
    snprintf(logs, sizeof logs, "%s/fdx.log", ap->smgr.rt.logs);
    pthread_mutex_unlock(&ap->smgr_mx);
    char *home = fs_home_dir();
    char dir[1200], path[1300];
    snprintf(dir, sizeof dir, "%s/.local/state/fdx/bug-reports", home);
    snprintf(path, sizeof path, "%s/report-%lld.txt", dir, (long long)time(NULL));
    free(home);
    fs_mkdir_p(dir);
    char *text = ux_bug_report_text(desc, FDX_VERSION, system,
                                    ap->root ? ap->root : "", rt, logs,
                                    ap->cfg.provider, ap->cfg.default_model,
                                    ap->cur ? ap->cur->id : "");
    FILE *f = fopen(path, "w");
    if (!f) {
        free(text);
        sys_msg_error(ap, "Could not write the bug report.");
        return;
    }
    fputs(text, f);
    fclose(f);
    free(text);
    sys_msg(ap, xstrdupf("Bug report written to %s", path));
    sys_msg(ap, "Attach it to an issue at https://github.com/jymchng/fdx-harness/issues");
}

void app_doctor_text(Sb *b, const Config *c, const Config *rules, const char *project,
                     const char *runtime_dir, int sessions) {
    int have = runtime_dir[0] && fs_is_dir(runtime_dir);
    sb_addf(b, "%s fdx runtime: %s", have ? "✓" : "✗", runtime_dir[0] ? runtime_dir : "(unset)");
    sb_add(b, have ? "\n✓ runtime directory present" : "\n✗ runtime directory missing");
    sb_addf(b, "\n· sessions discovered: %d", sessions);
    sb_addf(b, "\n· model: %s (provider: %s)", c->default_model, c->provider);
    sb_addf(b, "\n· theme: %s · animation: %s", ux_theme_name(ux_theme_get()),
            c->animation ? "on" : "off");
    char *home = fs_home_dir();
    char *path = path_join(home, ".config/fdx/config.toml");
    sb_addf(b, "\n· config: %s", fs_exists(path) ? path : "(defaults) (none loaded)");
    free(path);
    free(home);
    char wrong[300];
    const char *way = net_proxy(c->provider_base_url[0] ? c->provider_base_url : "https://api.anthropic.com/");
    if (way) {
        const char *login = strrchr(way, '@'), *host = strstr(way, "://");
        char *shown = utf8_visible(login ? login + 1 : host ? host + 3 : way);
        sb_addf(b, "\n· proxy to the provider: %s%s", shown, login ? " (with a login)" : "");
        free(shown);
    }
    if (net_ca_problem(wrong, sizeof wrong)) sb_addf(b, "\n✗ certificates: %s", wrong);
    else if (getenv("NODE_EXTRA_CA_CERTS") && *getenv("NODE_EXTRA_CA_CERTS"))
        sb_addf(b, "\n· certificates: the system's and those of %s", getenv("NODE_EXTRA_CA_CERTS"));
    if (run_options()->safe) sb_add(b, "\n· safe mode: " SAFE_MODE_OFF);
    sb_add(b, "\n· settings files: ");
    config_sources_report(rules, project, b);
    const ManagedSettings *org = managed_settings(0);
    if (org->notes) sb_addf(b, "\n✗ managed settings:\n%.*s", (int)strlen(org->notes) - 1, org->notes);
    if (org->fatal) sb_addf(b, "\n✗ managed settings that keep fdx from starting:\n%.*s", (int)strlen(org->fatal) - 1, org->fatal);
    sb_add(b, sandbox_problem(rules) ? "\n✗ sandbox: " : "\n· sandbox: ");
    sandbox_report(rules, b);
    if (rules->unused_keys[0])
        sb_addf(b, "\n· no effect in fdx, from the settings files:\n%.*s",
                (int)strlen(rules->unused_keys) - 1, rules->unused_keys);
    if (rules->project_denied[0])
        sb_addf(b, "\n· not used from the project's settings (addresses, keys): %s", rules->project_denied);
    char *problem = provider_problem(c, c->provider);
    if (problem) sb_addf(b, "\n✗ provider: %s", problem);
    free(problem);
    Sb unread; sb_init(&unread);
    if (config_unread_report(rules, &unread))
        sb_addf(b, "\n✗ settings that restrict something and have no effect in fdx:\n%.*s",
                (int)unread.len - 1, unread.s);
    sb_free(&unread);
}

void app_doctor_agents(Sb *b, const char *project, int level) {
    AgentSet set;
    Sb bad;
    sb_init(&bad);
    agents_discover(&set, project, level, 0, &bad);
    int own = 0;
    for (size_t i = 0; i < set.n; i++) {
        if (set.v[i].source == AGENT_SRC_BUILTIN) continue;
        char *name = utf8_visible(set.v[i].name);
        sb_addf(b, "%s%s (%s)", own++ ? ", " : "\n· agents: ", name, agents_source_label(set.v[i].source));
        free(name);
    }
    for (size_t i = 0; i < set.n; i++)
        if (set.v[i].problems) sb_addf(&bad, "%s: not supported, without effect: %s\n", set.v[i].name, set.v[i].problems);
    if (bad.len) {
        sb_add(b, "\n✗ agents:");
        for (char *save = NULL, *l = strtok_r(bad.s, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
            char *shown = utf8_visible(l);
            sb_addf(b, "\n  %s", shown);
            free(shown);
        }
    }
    sb_free(&bad);
    agents_free(&set);
}

void app_doctor_styles(Sb *b, const char *project, int level) {
    StyleSet set;
    Sb bad;
    sb_init(&bad);
    styles_discover(&set, project, level, 0, &bad);
    int own = 0;
    for (size_t i = 0; i < set.n; i++) {
        if (set.v[i].source == STYLE_SRC_BUILTIN) continue;
        char *name = utf8_visible(set.v[i].name);
        sb_addf(b, "%s%s (%s)", own++ ? ", " : "\n· output styles: ", name, styles_source_label(set.v[i].source));
        free(name);
    }
    if (bad.len) sb_add(b, "\n✗ output styles:");
    for (char *save = NULL, *l = bad.len ? strtok_r(bad.s, "\n", &save) : NULL; l; l = strtok_r(NULL, "\n", &save)) {
        char *shown = utf8_visible(l);
        sb_addf(b, "\n  %s", shown);
        free(shown);
    }
    sb_free(&bad);
    styles_free(&set);
}

static void cmd_doctor(App *ap) {
    Sb b; sb_init(&b);
    Config *c = app_rules_of(ap, ap->cur ? ap->cur->project : ap->root);
    pthread_mutex_lock(&ap->smgr_mx);
    app_doctor_text(&b, &ap->cfg, c, ap->cur ? ap->cur->project : ap->root, ap->smgr.rt.base, app_session_count(ap));
    pthread_mutex_unlock(&ap->smgr_mx);
    app_doctor_agents(&b, ap->cur ? ap->cur->project : ap->root, c->project_level);
    app_doctor_styles(&b, ap->cur ? ap->cur->project : ap->root, c->project_level);
    doctor_problems(&b, c, ap->cur ? ap->cur->project : ap->root);
    free(c);
    sys_msg(ap, b.s);
    sb_free(&b);
}

static void cmd_context(App *ap, const char *arg) {
    TuiSession *t = ap->cur;
    if (!t) { sys_msg(ap, "No session attached."); return; }
    int bad = 0;
    char *text = cmdtext_context(t, arg, term_w() - 2, &bad);
    if (bad) { say(ap, text, 1); return; }
    command_row(ap);
    conv_add_system(&t->conv, text)->act.detail_kind = ACT_DETAIL_GRID;
    free(text);
    ap->dirty = 1;
}

/* ---- plugins ---- */

/* 1: the session has them now */
static void reload_plugins(App *ap, int force) {
    skills_load(ap);
    TuiSession *t = ap->cur;
    if (!t || !t->cl) { sys_msg(ap, "New sessions use the plugins as they are now."); return; }
    JVal *ask = j_obj(), *r = NULL;
    int ok = 0;
    j_obj_set(ask, "force", j_bool(force));
    if (ipc_client_request(t->cl, "plugins.reload", ask, 60000, &ok, &r) != 0 || !ok) {
        sys_msg_error(ap, "The session did not reload its plugins; a new session has them.");
        j_free(r);
        return;
    }
    const char *mcp = j_as_str(j_obj_get(r, "mcp"), ""), *err = j_as_str(j_obj_get(r, "error"), "");
    if (*err) {
        sys_msg_error(ap, err);
    } else if (*mcp) {
        sys_msg_owned(ap, xstrdupf("This reload changes MCP tools (%s) — your next message will re-read the whole conversation "
                                   "instead of using the cache. Run /reload-plugins --force to apply.", mcp));
    } else {
        static const char *const PARTS[][3] = { { "plugins", "plugin", "plugins" }, { "skills", "skill", "skills" },
                                                { "agents", "agent", "agents" }, { "hooks", "hook", "hooks" },
                                                { "servers", "plugin MCP server", "plugin MCP servers" } };
        Sb b; sb_init(&b);
        for (size_t i = 0; i < sizeof PARTS / sizeof *PARTS; i++) {
            long n = j_as_long(j_obj_get(r, PARTS[i][0]), 0);
            sb_addf(&b, "%s%ld %s", i ? " · " : "Reloaded: ", n, PARTS[i][n == 1 ? 1 : 2]);
        }
        long bad = j_as_long(j_obj_get(r, "errors"), 0);
        if (bad) sb_addf(&b, "\n%ld error%s during load. Run /plugin for details.", bad, bad == 1 ? "" : "s");
        sys_msg(ap, b.s);
        sb_free(&b);
    }
    j_free(r);
}

static void dispatch_plugins(App *ap, Key *k) {
    ap->dirty = 1;
    if (!plugin_panel_key(ap->plugins, k)) return;
    int changed = plugin_panel_changed(ap->plugins);
    plugin_panel_free(ap->plugins);
    ap->plugins = NULL;
    ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
    if (changed) reload_plugins(ap, 0);
}

static void plugins_inline(App *ap, const char *flag) {
    PluginSet s;
    Sb b; sb_init(&b);
    plugins_discover(&s, ap->root);
    for (size_t i = 0; i < s.n; i++) {
        const PluginEntry *e = &s.v[i];
        if ((!strcmp(flag, "--enabled") && !e->on) || (!strcmp(flag, "--disabled") && e->on)) continue;
        sb_addf(&b, "%s%s %s (%s): %s", b.len ? "\n" : "", e->id, e->p.version ? e->p.version : "unknown",
                e->scope ? e->scope : e->from == PLUGIN_SESSION ? "session" : e->from == PLUGIN_USER ? "user" : "project",
                e->on ? "enabled" : e->why);
    }
    char *seen = utf8_visible(b.len ? b.s : "No plugins.");
    sys_msg_owned(ap, seen);
    sb_free(&b);
    plugins_free(&s);
}

static void cmd_plugin(App *ap, const char *arg) {
    char *copy = xstrdup(arg ? arg : ""), *save = NULL;
    const char *word[4] = { "", "", "", "" };
    int n = 0;
    for (char *w = strtok_r(copy, " ", &save); w; w = strtok_r(NULL, " ", &save)) if (n++ < 4) word[n - 1] = w;
    const char *what = word[0], *name = word[1];
    int market = !strcmp(what, "marketplace") || !strcmp(what, "market");
    if (market) { what = word[1]; name = word[2]; n--; }
    int tab = -1, now = 0;
    const char *does = what;
    if (market) {
        if (!strcmp(what, "list") && n == 1) {
            JVal *all = store_markets();
            Sb b; sb_init(&b);
            for (size_t i = 0; i < all->n; i++) sb_addf(&b, "%s%s", i ? "\n" : "", all->keys[i]);
            sys_msg(ap, b.len ? b.s : "No marketplaces configured");
            sb_free(&b);
            j_free(all);
            free(copy);
            return;
        }
        if (!strcmp(what, "rm")) does = "remove";
        if (!strcmp(what, "add") && n <= 2) now = 1;
        else if ((!strcmp(does, "update") || !strcmp(does, "remove")) && n <= 2) { tab = PANEL_MARKETS; now = *name != 0; }
        else n = -1;
    } else if (!n) {
        tab = PANEL_DISCOVER;
    } else if ((!strcmp(what, "list") || !strcmp(what, "ls")) && n <= 2) {
        plugins_inline(ap, name);
        free(copy);
        return;
    } else if ((!strcmp(what, "install") || !strcmp(what, "i")) && n <= 2) {
        does = "install";
        tab = PANEL_DISCOVER;
        now = strchr(name, '@') != NULL;             /* with its marketplace: at once, for the user */
    } else if (!strcmp(what, "manage") && n == 1) {
        tab = PANEL_INSTALLED;
    } else if (!strcmp(what, "errors") && n == 1) {
        tab = PANEL_ERRORS;
    } else if ((!strcmp(what, "enable") || !strcmp(what, "disable") || !strcmp(what, "uninstall")) && n == 2) {
        now = 1;
    } else {
        n = -1;
    }
    if (n < 0) {
        sys_msg(ap, "/plugin                                  the panel\n"
                    "/plugin list [--enabled|--disabled]\n"
                    "/plugin install [<plugin>[@<marketplace>]]\n"
                    "/plugin enable|disable|uninstall <plugin>\n"
                    "/plugin manage | errors\n"
                    "/plugin marketplace add|update|remove [<source or name>]\n"
                    "/plugin marketplace list\n"
                    "`fdx plugin` in the shell has details, validate, update and the scopes.");
    } else {
        ap->plugins = plugin_panel_new(ap->root);
        ap->state = ST_PLUGINS;
        if (now) plugin_panel_do(ap->plugins, does, name);
        else plugin_panel_show(ap->plugins, tab, name);
        ap->dirty = 1;
    }
    free(copy);
}

/* login, logout, reconnect, disable or enable; what came of it, for the caller to free. */
static char *mcp_do(App *ap, const char *action, const char *server, int *bad) {
    TuiSession *t = ap->cur;
    int signs = !strcmp(action, "login") ? 1 : !strcmp(action, "logout") ? 2 : 0;
    char said[900] = "";
    *bad = 1;
    if (signs && server[0]) {
        int rc;
        if (signs == 1) {
            term_suspend();             /* as an editor: the address must be easy to copy */
            rc = mcp_login(t->project, server, 0, said, sizeof said);
            term_resume();
        } else rc = mcp_logout(t->project, server, said, sizeof said);
        if (rc) return xstrdup(said);
        action = "reconnect";           /* with the new token, or without */
    }
    const char *method = !strcmp(action, "reconnect") ? "mcp.reconnect"
                       : !strcmp(action, "disable") ? "mcp.disable"
                       : !strcmp(action, "enable") ? "mcp.enable" : NULL;
    if (!method || !server[0]) {
        *bad = 0;
        return xstrdup("usage: /mcp login|logout|reconnect|disable|enable <server>");
    }
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "server", j_str(server));
    int ok = 0;
    const char *gap = said[0] ? "\n" : "";
    char *text;
    if (ipc_client_request(t->cl, method, pl, signs ? 15000 : 5000, &ok, &resp) != 0 || !ok) {
        text = xstrdupf("%s%sMCP %s failed.", said, gap, action);
    } else {
        const char *err = j_as_str(j_obj_get(resp, "error"), ""), *msg = j_as_str(j_obj_get(resp, "message"), "ok");
        *bad = err[0] && signs != 2;                /* signed out it is without a token */
        text = err[0] && signs == 2 ? xstrdup(said) : xstrdupf("%s%sMCP %s: %s", said, gap, action, err[0] ? err : msg);
    }
    j_free(resp);
    return text;
}

static void cmd_mcp(App *ap, const char *arg) {
    TuiSession *t = ap->cur;
    if (!t || !t->cl) { sys_msg(ap, "No session attached."); return; }
    if (arg && *arg) {
        char action[16] = "", server[64] = "";
        const char *sp = strchr(arg, ' ');
        if (sp) {
            snprintf(action, sizeof action, "%.*s", (int)(sp - arg), arg);
            snprintf(server, sizeof server, "%s", sp + 1);
            while (*server == ' ') memmove(server, server + 1, strlen(server));
        } else {
            snprintf(action, sizeof action, "%s", arg);
        }
        if (!strcmp(action, "prompt")) {
            char *copy = xstrdup(sp ? sp + 1 : "");
            char *save = NULL;
            char *srv = strtok_r(copy, " ", &save);
            char *name = strtok_r(NULL, " ", &save);
            if (!srv || !name) {
                sys_msg(ap, "usage: /mcp prompt <server> <name> [key=value ...]");
                free(copy);
                return;
            }
            JVal *args = j_obj();
            char bare[16][64]; int nbare = 0;
            char *tok;
            while ((tok = strtok_r(NULL, " ", &save)) != NULL) {
                char *eq = strchr(tok, '=');
                if (eq) { *eq = 0; j_obj_set(args, tok, j_str(eq + 1)); }
                else if (nbare < 16) snprintf(bare[nbare++], sizeof bare[0], "%s", tok);
            }
            int cancel = 0;
            for (int i = 0; i < nbare; i++) if (!strcmp(bare[i], "cancel")) cancel = 1;
            if (cancel) {
                sys_msg(ap, "prompt invocation cancelled");
                j_free(args); free(copy);
                return;
            }

            int pok = 0;
            JVal *plist = NULL;
            if (ipc_client_request(t->cl, "mcp.prompts", j_obj(), 1500, &pok, &plist) != 0 || !pok) {
                sys_msg_error(ap, "MCP: could not read prompt metadata.");
                j_free(plist); j_free(args); free(copy);
                return;
            }
            JVal *entry = NULL;
            for (size_t i = 0; i < j_arr_len(plist) && !entry; i++) {
                JVal *o = j_arr_get(plist, i);
                if (!strcmp(j_as_str(j_obj_get(o, "server"), ""), srv) &&
                    !strcmp(j_as_str(j_obj_get(o, "name"), ""), name)) entry = o;
            }
            if (!entry) {
                sys_msg_error(ap, xstrdupf("unknown prompt '%s' on '%s'", name, srv));
                j_free(plist); j_free(args); free(copy);
                return;
            }
            JVal *meta = j_obj_get(entry, "arguments");
            const char *anames[32]; int nmeta = 0;
            for (size_t i = 0; i < j_arr_len(meta) && nmeta < 32; i++)
                anames[nmeta++] = j_as_str(j_obj_get(j_arr_get(meta, i), "name"), "");

            char unknown[128] = "";
            for (size_t i = 0; i < args->n && !unknown[0]; i++) {
                int known = 0;
                for (int k = 0; k < nmeta; k++)
                    if (!strcmp(args->keys[i], anames[k])) known = 1;
                if (!known) snprintf(unknown, sizeof unknown, "%.120s", args->keys[i]);
            }
            char completions[256] = "";
            for (int i = 0; i < nbare && !unknown[0]; i++) {
                char cbuf[64];
                if (ux_arg_complete(bare[i], anames, (size_t)nmeta, cbuf, sizeof cbuf)) {
                    if (completions[0]) strncat(completions, " ", sizeof completions - strlen(completions) - 1);
                    strncat(completions, cbuf, sizeof completions - strlen(completions) - 1);
                } else {
                    snprintf(unknown, sizeof unknown, "%.60s", bare[i]);
                }
            }
            if (unknown[0]) {
                sys_msg_error(ap, xstrdupf("unknown argument '%s' (known: %s)",
                                           unknown, nmeta ? anames[0] : "-"));
                j_free(plist); j_free(args); free(copy);
                return;
            }

            Sb form; sb_init(&form);
            sb_addf(&form, "prompt %s on %s\n", name, srv);
            int missing = 0;
            for (int i = 0; i < nmeta; i++) {
                JVal *d = j_arr_get(meta, (size_t)i);
                const char *nm = anames[i];
                const char *desc = j_as_str(j_obj_get(d, "description"), "");
                int req = j_as_bool(j_obj_get(d, "required"), 0);
                const char *cur = j_obj_get(args, nm) ? j_as_str(j_obj_get(args, nm), "") : NULL;
                sb_addf(&form, "  %s%s  %s  current: %s\n", nm, req ? "*" : "",
                        desc[0] ? desc : "(no description)", cur ? cur : "-");
                if (req && !cur) missing++;
            }
            if (completions[0]) sb_addf(&form, "completion: %s\n", completions);
            if (missing) {
                sb_addf(&form, "usage: /mcp prompt %s %s %s=... (missing %d required; "
                               "add cancel to abort)\n", srv, name,
                        nmeta ? anames[0] : "arg", missing);
                sys_msg(ap, form.s);
                sb_free(&form);
                j_free(plist); j_free(args); free(copy);
                return;
            }
            sb_free(&form);

            JVal *pl = j_obj();
            j_obj_set(pl, "server", j_str(srv));
            j_obj_set(pl, "name", j_str(name));
            j_obj_set(pl, "arguments", args);
            int aok = 0;
            JVal *resp = NULL;
            if (ipc_client_request(t->cl, "mcp.prompt.get", pl, 5000, &aok, &resp) != 0 || !aok) {
                const char *msg = j_as_str(j_obj_get(resp, "message"), "");
                if (!msg[0]) msg = j_as_str(j_obj_get(resp, "error"), "");
                sys_msg_error(ap, xstrdupf("MCP prompt: %s", msg[0] ? msg : "could not run it"));
            } else {
                const char *text = j_as_str(j_obj_get(resp, "text"), "");
                ed_insert(&t->ed, text, strlen(text));
                sys_msg(ap, xstrdupf("prompt %s inserted into the input (%zu bytes)",
                                     name, strlen(text)));
            }
            j_free(resp);
            j_free(plist);
            free(copy);
            return;
        }
        int bad = 0;
        char *said = mcp_do(ap, action, server, &bad);
        say(ap, said, bad);
        return;
    }
    panel_open(ap, PANEL_MCP);
}

/* ---- /export and /copy: a text for the clipboard or a file ---- */

static size_t utf8_len(const char *s) {
    size_t n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}

/* The text goes into a file that does not exist yet. 0, or errno. */
static int new_file(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600), bad = 0;
    if (fd < 0) return errno;
    for (size_t left = strlen(text); left && !bad; ) {
        ssize_t n = write(fd, text, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) bad = n < 0 ? errno : EIO;
        else text += n, left -= (size_t)n;
    }
    if (close(fd) != 0 && !bad) bad = errno;
    if (bad) unlink(path);
    return bad;
}

/* The same as `name` in the project, or with a number when that is taken. */
static void text_to_new_file(App *ap, const char *name, const char *text) {
    char *path = NULL;
    int rc = EEXIST;
    for (int i = 1; i < 1000 && rc == EEXIST; i++) {
        const char *dot = strrchr(name, '.');
        char *file = i == 1 ? xstrdup(name) : xstrdupf("%.*s-%d%s", (int)(dot - name), name, i, dot);
        free(path);
        path = path_join(ap->cur->project, file);
        free(file);
        rc = new_file(path, text);
    }
    char *shown = path_tilde(path);
    if (rc == 0) sys_msg_owned(ap, xstrdupf("Saved %zu characters in %s", utf8_len(text), shown));
    else {
        char *said = xstrdupf("Could not write %s: %s", shown, strerror(rc));
        sys_msg_error(ap, said);
        free(said);
    }
    free(shown);
    free(path);
}

/* A terminal does not say whether it took the text. Here on this computer that
 * is nearly sure; through SSH it depends on the terminal at the other end. */
static void text_to_clipboard(App *ap, const char *what, const char *text) {
    UxClipMode mode = ux_clip_mode(ap->cfg.clipboard, term_osc52_enabled());
    ux_yank_push(&ap->yank, text, what);
    if (mode != UX_CLIP_OSC52) {
        char *said = xstrdupf("Nothing was sent to the clipboard: it is off here, or the terminal cannot do it. ctrl+y inserts the %s.", what);
        sys_msg_error(ap, said);
        free(said);
        return;
    }
    term_copy(text);
    const char *ssh = getenv("SSH_CONNECTION"), *tty = getenv("SSH_TTY");
    int remote = (ssh && *ssh) || (tty && *tty);
    sys_msg_owned(ap, xstrdupf(remote ? "Sent the %s (%zu characters) to your terminal for its clipboard. If it is not there, /copy with w or /export saves a file."
                                      : "Copied the %s (%zu characters) to the clipboard.", what, utf8_len(text)));
}

static char *export_text(const Conv *c) {
    Sb b; sb_init(&b);
    for (size_t i = 0; i < c->n; i++) {
        const Msg *m = c->msgs[i];
        const char *who = m->type == MSG_USER ? "You" :
                          m->type == MSG_AGENT ? "fdx" :
                          m->type == MSG_ACTIVITY ? "tool" :
                          m->type == MSG_ERROR ? "error" : "system";
        sb_addf(&b, "[%s]\n%s%s\n\n", who,
                m->act.summary && m->type == MSG_ACTIVITY ? m->act.summary : "",
                m->type == MSG_ACTIVITY && m->act.detail ? m->act.detail :
                (m->text ? m->text : ""));
    }
    return b.s ? b.s : xstrdup("");
}

/* Rows of a picker, each with the text it stands for. */
typedef struct { char **items, **descs, **texts; size_t n; } TextRows;

static void text_row(TextRows *r, char *item, char *desc, char *text) {
    r->items = xrealloc(r->items, (r->n + 1) * sizeof *r->items);
    r->descs = xrealloc(r->descs, (r->n + 1) * sizeof *r->descs);
    r->texts = xrealloc(r->texts, (r->n + 1) * sizeof *r->texts);
    r->items[r->n] = item;
    r->descs[r->n] = desc;
    r->texts[r->n++] = text;
}

/* A text to read in the place of the prompt. Takes it. */
static void show_text(App *ap, int kind, char *text) {
    char **items = NULL, **descs = NULL;
    size_t n = 0;
    for (char *p = text, *end; p; p = end ? end + 1 : NULL) {
        end = strchr(p, '\n');
        items = xrealloc(items, (n + 1) * sizeof *items);
        descs = xrealloc(descs, (n + 1) * sizeof *descs);
        items[n] = end ? xstrndup(p, (size_t)(end - p)) : xstrdup(p);
        descs[n++] = xstrdup("");
    }
    free(text);
    popup_set_owned(ap, kind, items, descs, n);
    snprintf(ap->popup.notice, sizeof ap->popup.notice, "↑/↓ to scroll · Esc to close");
    ap->dirty = 1;
}

static void open_text_popup(App *ap, int kind, TextRows *r, const char *notice) {
    popup_set_owned(ap, kind, r->items, r->descs, r->n);
    ap->popup.payload = r->texts;
    ap->popup.npayload = r->n;
    snprintf(ap->popup.notice, sizeof ap->popup.notice, "%s", notice);
    ap->dirty = 1;
}

/* Enter on a row, or `w`: into a file. */
static void app_accept_text(App *ap, int to_file) {
    Popup *p = &ap->popup;
    if (!ap->cur || p->sel < 0 || (size_t)p->sel >= p->npayload) { app_popup_close(ap); return; }
    int export = p->kind == POPUP_EXPORT;
    char *text = p->payload[p->sel], *item = xstrdup(p->items[p->sel]);
    p->payload[p->sel] = NULL;
    if (export) to_file |= p->sel == 1;
    app_popup_close(ap);
    char name[80];
    if (export) snprintf(name, sizeof name, "fdx-session-%.40s.txt", ap->cur->id);
    else snprintf(name, sizeof name, "fdx-reply.%s", !strncmp(item, "Full", 4) ? "md" : "txt");
    if (to_file) text_to_new_file(ap, name, text);
    else text_to_clipboard(ap, export ? "conversation" : !strncmp(item, "Full", 4) ? "reply" : !strncmp(item, "Quote", 5) ? "quote" : "code", text);
    free(item);
    free(text);
}

static void copy_reply(App *ap, const char *arg) {
    if (!ap->cur) { sys_msg_error(ap, "No session attached."); return; }
    int which = 1;
    if (arg[0]) {
        char *end = NULL;
        long value = strtol(arg, &end, 10);
        while (end && (*end == ' ' || *end == '\t')) end++;
        if (value < 1 || value > 1000000 || (end && *end)) {
            sys_msg_error(ap, "Usage: /copy [N] (1 = latest reply)");
            return;
        }
        which = (int)value;
    }
    Msg *reply = conv_nth_agent_reply(&ap->cur->conv, which);
    if (!reply) {
        char *said = xstrdupf("No reply #%d to copy.", which);
        sys_msg_error(ap, said);
        free(said);
        return;
    }
    char *text = conv_copy_block(reply, NULL);
    if (!text || !text[0]) { free(text); sys_msg_error(ap, "That reply has no text to copy."); return; }
    CopyBlock *v = NULL;
    size_t n = copy_blocks(text, &v);
    if (!n) text_to_clipboard(ap, "reply", text);
    else {
        TextRows rows = { 0 };
        text_row(&rows, xstrdup("Full response"), xstrdupf("%zu characters", utf8_len(text)), text);
        text = NULL;
        for (size_t i = 0; i < n; i++) {
            size_t lines = 1;
            for (const char *p = v[i].text; *p; p++) lines += *p == '\n';
            const char *line = v[i].text + strspn(v[i].text, " \t\n");
            char *first = xstrndup(line, strcspn(line, "\n")), *safe = utf8_visible(first);
            text_row(&rows, xstrdupf("%s · %zu line%s", v[i].quote ? "Quote" : v[i].lang[0] ? v[i].lang : "Code", lines, lines == 1 ? "" : "s"),
                     safe, v[i].text);
            v[i].text = NULL;
            free(first);
        }
        open_text_popup(ap, POPUP_COPY, &rows, "Enter to copy · w to write a file · Esc to cancel");
    }
    copy_blocks_free(v, n);
    free(text);
}

static void cmd_export(App *ap, const char *arg) {
    TuiSession *t = ap->cur;
    if (!t) { sys_msg(ap, "No session attached."); return; }
    char *name = str_trim(xstrdup(arg)), *text = export_text(&t->conv);
    size_t n = strlen(name);
    if (n > 1 && (name[0] == '"' || name[0] == '\'') && name[n - 1] == name[0]) {
        name[n - 1] = 0;
        memmove(name, name + 1, n - 1);
    }
    if (!name[0]) {
        TextRows rows = { 0 };
        text_row(&rows, xstrdup("Copy to clipboard"), xstrdupf("%zu characters", utf8_len(text)), xstrdup(text));
        text_row(&rows, xstrdup("Save to a file"), xstrdupf("fdx-session-%.40s.txt in the project", t->id), text);
        open_text_popup(ap, POPUP_EXPORT, &rows, "Enter to select · /export <file> names it · Esc to cancel");
        free(name);
        return;
    }
    char *home = fs_home_dir();
    char *path = !strncmp(name, "~/", 2) ? path_join(home, name + 2)
               : name[0] == '/' ? xstrdup(name) : path_join(t->project, name);
    int rc = new_file(path, text);
    char *shown = path_tilde(path);
    if (rc == 0) sys_msg_owned(ap, xstrdupf("Conversation exported to %s", shown));
    else {
        char *said = rc == EEXIST ? xstrdupf("%s exists already and was not changed. Choose another name, or run /export.", shown)
                                  : xstrdupf("Could not write %s: %s", shown, strerror(rc));
        sys_msg_error(ap, said);
        free(said);
    }
    free(shown);
    free(path);
    free(home);
    free(text);
    free(name);
}

/* settings file for a /permissions scope: user | project | local */
static void perm_scope_path(App *ap, const char *scope, char *buf, size_t n) {
    char main_dir[PATH_MAX];
    if (!strcmp(scope, "user") || !(ap->root && ap->root[0])) {
        char *home = fs_home_dir();
        snprintf(buf, n, "%s/.config/fdx/settings.json", home);
        free(home);
    } else if (!strcmp(scope, "project")) {
        snprintf(buf, n, "%s/.fdx/settings.json", ap->root);
    } else {
        snprintf(buf, n, "%s/.fdx/settings.local.json", config_local_root(ap->root, main_dir, sizeof main_dir));
    }
}

/* "auto" looks like the terminal, also when that changes */
int app_follow_ground(App *ap) {
    int light = term_ground();
    if (light < 0 || !ux_theme_light(light)) return 0;
    ap->dirty = 1;
    return 1;
}

void app_toggle_syntax(App *ap) {
    char path[1024];
    perm_scope_path(ap, "user", path, sizeof path);
    ap->cfg.no_syntax = syntax_enabled();
    syntax_enable(!ap->cfg.no_syntax);
    if (config_syntax_save(path, ap->cfg.no_syntax) != 0 && ap->state == ST_CONVERSATION)
        sys_msg_error(ap, "Syntax colors could not be saved.");
    ap->dirty = 1;
}

void app_save_theme(App *ap, const char *name) {
    char path[1024];
    perm_scope_path(ap, "user", path, sizeof path);
    snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%s", name);
    (void)config_theme_save(path, name);
}

static void tell_sessions(App *ap, const char *scope, const char *list, const char *rule);

static int app_project_level(const App *ap) {
    return ap->root && trust_is_trusted(ap->root) ? PROJECT_TRUSTED : PROJECT_UNTRUSTED;
}

static void profiles_path(char *buf, size_t n) {
    char *home = fs_home_dir();
    snprintf(buf, n, "%s/.config/fdx/profiles.json", home);
    free(home);
}

static const char *approval_tool_name(const char *title) {
    if (!title) return "run";
    if (strcasestr(title, "create")) return "create";
    if (strcasestr(title, "delete")) return "delete";
    if (strcasestr(title, "file") || strcasestr(title, "edit") ||
        strcasestr(title, "write")) return "edit";
    if (strcasestr(title, "validation")) return "test.run";
    return "run";
}

/* "don't ask again (this project)": a rule for exactly this command, or for
 * this MCP tool, in the project's local settings. */
static void persist_approval_rule(App *ap, TuiSession *t) {
    if (!t || t->appr_destructive || !t->appr_tool) return;
    const char *what = t->appr_target ? t->appr_target : "";
    char rule[FDX_PERM_RULE_MAX];
    char *host = !strcmp(t->appr_tool, PERM_NETWORK_TOOL) ? perm_network_host(what) : NULL;
    int n = host ? snprintf(rule, sizeof rule, "WebFetch(domain:%s)", host)
          : !strncmp(t->appr_tool, "mcp__", 5) ? snprintf(rule, sizeof rule, "%s", t->appr_tool)
                                               : snprintf(rule, sizeof rule, "Bash(%s)", what);
    free(host);
    /* a `*` would make it a rule for other commands as well */
    if (n < 0 || (size_t)n >= sizeof rule || strpbrk(rule, "*\n") || !strcmp(rule, "Bash()") ||
        !config_perm_valid(rule) || !(ap->root && ap->root[0])) {
        sys_msg_error(ap, xstrdup("Approved once: this cannot be saved as a rule. See /permissions."));
        return;
    }
    config_perm_add(&ap->cfg.perm_allow, rule, PERM_SRC_RUNTIME);
    char path[1024];
    perm_scope_path(ap, "local", path, sizeof path);
    if (config_perm_settings_add(path, "allow", rule) == 0) {
        char *seen = plain_sight(rule, 1);
        sys_msg(ap, xstrdupf("Saved permission rule %s to %s", seen, path_tilde(path)));
        free(seen);
    }
}

/* Resolve one approval with the chosen option. The scope matters: the
 * session option lives in the agent manager, the project option in the
 * project's local settings, and the auto option changes the session mode. */
/* A long command or plan: the drawing keeps the place within the text. */
static void approval_scroll(App *ap, int key) {
    ap->appr_plan_off += key == K_PGUP ? -5 : 5;
    if (ap->appr_plan_off < 0) ap->appr_plan_off = 0;
    ap->dirty = 1;
}

/* Another question than the one that was shown: it starts from its first
 * answer, whatever was chosen or typed for the one before. */
static void approval_follow(App *ap) {
    TuiSession *t = ap->state == ST_APPROVAL ? app_pending_approval_session(ap) : NULL;
    if (t == ap->appr_shown && (!t || t->appr_seq == ap->appr_shown_seq)) return;
    ap->appr_shown = t;
    if (!t) return;
    ap->appr_shown_seq = t->appr_seq;
    ap->appr_sel = 0;
    ap->appr_plan_off = 0;
    ap->appr_plan_edited = 0;
    ap->appr_comment_open = !strcmp(t->appr_kind, "question");
    sb_clear(&ap->appr_comment);
    ap->appr_fresh = 1;
    ap->dirty = 1;
}

static void paste_insert(App *ap, Editor *e, const char *paste, size_t len);
/* What was typed before the question was on the screen was not meant for it:
 * text goes to the prompt, and no other key counts. */
static void approval_drop_early_keys(App *ap) {
    Key k;
    ap->appr_fresh = 0;
    for (int i = 0; i < 4096 && term_read_key(&k, 0); i++) {
        if (!ap->cur) continue;
        if (k.code == K_CHAR) ed_insert_cp(&ap->cur->ed, k.cp);
        else if (k.code == K_PASTE) {
            size_t len = 0;
            const char *paste = term_paste(&len);
            paste_insert(ap, &ap->cur->ed, paste, len);
        }
    }
}

static void apply_perm_option(App *ap, TuiSession *t, UxPermOption option, const char *comment) {
    switch (option) {
        case UX_PERM_YES_SESSION:
            tui_approve_ex(t, 1, comment);
            break;
        case UX_PERM_YES_PROJECT:
            persist_approval_rule(ap, t);
            tui_approve_ex(t, 0, comment);
            break;
        case UX_PERM_YES_AUTO:
            if (!app_mode_off(ap, UX_MODE_AUTO, t->project) && tui_set_mode(t, "auto") == 0)
                ap->mode = UX_MODE_AUTO;
            tui_approve_ex(t, 0, comment);
            break;
        case UX_PERM_YES:
            tui_approve_ex(t, 0, comment);
            break;
        case UX_PERM_NO:
        default:
            tui_reject_ex(t, comment);
            break;
    }
}

/* What the model receives with a plan decision: the note, and the shown
 * revision when it is not the newest one (approval applies to what is shown). */
static char *plan_decision_note(App *ap, TuiSession *t) {
    const char *comment = ap->appr_comment.s;
    int older = t && t->plan_hist.n > 0 && t->plan_hist.sel + 1 != t->plan_hist.n;
    /* the edited plan and/or the comment, as the edit dialog builds it */
    char *base = ux_plan_note(comment, t ? t->appr_plan : NULL, ap->appr_plan_edited);
    if (!older) return base;
    /* an older revision is on screen: say which one the decision applies to */
    Sb s; sb_init(&s);
    if (base && base[0]) sb_addf(&s, "%s\n\n", base);
    sb_addf(&s, "Selected plan (revision %zu/%zu):\n%s",
            t->plan_hist.sel + 1, t->plan_hist.n, t->appr_plan ? t->appr_plan : "");
    free(base);
    return s.s;
}

/* A plan approval changes the mode in the engine; mirror it in the TUI so the
 * pill and the session record agree without waiting for another event. */
static void plan_approval_mode(App *ap, TuiSession *t, int accept_edits) {
    ap->mode = ux_plan_approval_mode(accept_edits);
    if (t) snprintf(t->mode, sizeof t->mode, "%s", accept_edits ? "acceptEdits" : "manual");
    ap->dirty = 1;
}

/* /rename, the hub and --name: the running session and its saved conversation
 * get the name, so that --resume <name> finds it. */
#define NAME_EMPTY (-2)
static int rename_session(App *ap, TuiSession *t, const char *given) {
    char sock[700], *name = name_clean(given);
    if (!name[0]) { free(name); return NAME_EMPTY; }
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
    pthread_mutex_unlock(&ap->smgr_mx);
    int rc = tui_rename(t, sock, name) == 0 ? 0 : -1;
    if (rc == 0) {
        char *fits = xstrncut(name, sizeof t->task - 1);
        snprintf(t->task, sizeof t->task, "%s", fits);
        free(fits);
        smgr_rename_persisted(t->project, t->id, t->task);
    }
    free(name);
    return rc;
}

/* Every mode-changing path goes through here: the session owns the mode, so
 * a TUI-only change leaves the engine enforcing the old one. Returns 0 when
 * the mode took effect. */
static int app_set_mode(App *ap, UxMode mode) {
    const char *off = app_mode_off(ap, mode, ap->cur ? ap->cur->project : ap->root);
    if (off) {
        sys_msg_error(ap, xstrdupf("%s is disabled by settings (%s).",
                                   mode == UX_MODE_AUTO ? "Auto mode" : "Bypass permissions", off));
        return -1;
    }
    if (ap->cur && ap->cur->attached) {
        if (tui_set_mode(ap->cur, ux_mode_ipc_name(mode)) != 0) {
            sys_msg_error(ap, "Could not change the session permission mode.");
            return -1;
        }
    }
    ap->mode = mode;
    ap->dirty = 1;
    return 0;
}

/* A deny or ask rule holds at once in every running session it is for: those
 * of this project, or all for a rule of the user. The person hears of each one
 * that did not take it. */
static void send_rule(App *ap, const char *scope, const char *list, const char *rule) { tell_sessions(ap, scope, list, rule); }

/* list NULL: they read the settings of the sandbox again */
static void tell_sessions(App *ap, const char *scope, const char *list, const char *rule) {
    app_sync_sessions(ap);
    Sb missed; sb_init(&missed);
    for (size_t i = 0; i < ap->nsess; i++) {
        TuiSession *t = ap->sess[i];
        if (!t->attached && !t->responds && !t->hung) continue;
        if (!t->attached && strcmp(scope, "user") &&
            (!ap->root || strcmp(t->project, ap->root))) continue;
        char sock[700];
        pthread_mutex_lock(&ap->smgr_mx);
        session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
        pthread_mutex_unlock(&ap->smgr_mx);
        if ((list ? tui_add_rule(t, sock, list, rule) : tui_reload_sandbox(t, sock)) != 0 && fs_exists(sock))
            sb_addf(&missed, "%ssession-%s", missed.len ? ", " : "", t->id);
    }
    if (missed.len)
        sys_msg_error(ap, xstrdupf("Did not take %s: %s. Stop and resume to apply it there.",
                                   list ? "the rule" : "the sandbox setting", missed.s));
    sb_free(&missed);
}

/* Adds a rule here, in the settings of `scope` ("" = the usual one) and in the
 * sessions that run; what came of it, for the caller to free. */
static char *rule_save(App *ap, const char *list, const char *scope, const char *rule, int *bad) {
    char why[200], path[1024];
    *bad = 1;
    if (!config_perm_valid(rule)) return xstrdupf("Malformed rule '%s' (use Tool or Tool(specifier)).", rule);
    int allow = !strcmp(list, "allow");
    if (allow && ap->cfg.managed_rules_only)
        return xstrdup("Not added: on this machine only the allow rules of the managed settings count "
                       "(allowManagedPermissionRulesOnly).");
    if (perm_rule_problem(list, rule, why, sizeof why))
        return xstrdupf("Not added: %s. This rule would do nothing.", why);
    config_perm_add(!strcmp(list, "deny") ? &ap->cfg.perm_deny : allow ? &ap->cfg.perm_allow : &ap->cfg.perm_ask,
                    rule, PERM_SRC_RUNTIME);
    if (!scope[0]) scope = ap->root && ap->root[0] ? "local" : "user";
    perm_scope_path(ap, scope, path, sizeof path);
    char *file = path_tilde(path), *text;
    *bad = config_perm_settings_add(path, list, rule) != 0;
    text = *bad ? xstrdupf("Added %s rule %s for this session, but could not write %s.", list, rule, file)
                : xstrdupf("Added %s rule %s to %s settings (%s).", list, rule, scope, file);
    free(file);
    /* after the file: a session that starts now reads the rule there */
    if (!allow) send_rule(ap, scope, list, rule);
    return text;
}

static void cmd_permissions(App *ap, const char *arg) {
    if (arg && *arg) {
        /* /permissions mode [name]: show or switch the permission mode */
        if (!strncmp(arg, "mode", 4) && (!arg[4] || arg[4] == ' ' || arg[4] == '\t')) {
            const char *p = arg + 4;
            while (*p == ' ' || *p == '\t') p++;
            char name[32] = "";
            size_t n = 0;
            while (*p && *p != ' ' && *p != '\t' && n + 1 < sizeof name) name[n++] = *p++;
            name[n] = 0;
            if (!name[0]) {
                sys_msg(ap, xstrdupf("Permission mode: %s (Shift+Tab cycles the common modes).\n"
                                     "Set: /permissions mode manual|acceptEdits|plan|auto|dontAsk|bypassPermissions",
                                     ux_mode_label(ap->mode)));
                return;
            }
            int m = ux_mode_from_name(name);
            if (m < 0) {
                sys_msg_error(ap, xstrdupf("Unknown permission mode '%s' (manual, acceptEdits, plan, auto, dontAsk, bypassPermissions).", name));
                return;
            }
            if (app_set_mode(ap, (UxMode)m) == 0)
                sys_msg(ap, xstrdupf("Permission mode set to %s.", ux_mode_label(ap->mode)));
            return;
        }
        /* /permissions allow|deny|ask [user|project|local] <rule> */
        char list[16] = "", tok[FDX_PERM_RULE_MAX] = "";
        const char *p = arg;
        while (*p == ' ' || *p == '\t') p++;
        size_t n = 0;
        while (*p && *p != ' ' && *p != '\t' && n + 1 < sizeof list) list[n++] = *p++;
        list[n] = 0;
        while (*p == ' ' || *p == '\t') p++;
        const char *rest = p;
        n = 0;
        while (*p && *p != ' ' && *p != '\t' && n + 1 < sizeof tok) tok[n++] = *p++;
        tok[n] = 0;
        char scope[16] = "";
        if (!strcmp(tok, "user") || !strcmp(tok, "project") || !strcmp(tok, "local")) {
            snprintf(scope, sizeof scope, "%s", tok);
            while (*p == ' ' || *p == '\t') p++;
            rest = p;
        }
        if (strcmp(list, "allow") && strcmp(list, "deny") && strcmp(list, "ask")) {
            sys_msg_error(ap, "Usage: /permissions [allow|deny|ask] [user|project|local] <rule>");
            return;
        }
        if (!rest[0]) {
            sys_msg_error(ap, "Usage: /permissions [allow|deny|ask] [user|project|local] <rule>");
            return;
        }
        int bad = 0;
        char *said = rule_save(ap, list, scope, rest, &bad);
        say(ap, said, bad);
        return;
    }
    panel_open(ap, PANEL_PERMISSIONS);
}

/* ---- /help, /permissions and /mcp (panel.h) ---- */

enum { PERM_LIST, PERM_ADD, PERM_WHERE, PERM_RULE, PERM_DIR_ADD, PERM_DIR };
enum { MCP_LIST, MCP_SERVER, MCP_OFFER, MCP_TOOL };
enum { DO_BACK = 1, DO_TOOLS, DO_LOGIN, DO_LOGOUT, DO_RECONNECT, DO_DISABLE, DO_ENABLE };
#define ROW_ADD -1
static const char *const RULE_LISTS[] = { "allow", "ask", "deny" };

static void help_fill(Panel *p) {
    p->ntabs = 3;
    p->title = "Help";
    p->tabs[0] = "General"; p->tabs[1] = "Commands"; p->tabs[2] = "Custom commands";
    if (!p->tab) {                          /* the keys are drawn as below the prompt */
        p->about = xstrdup("fdx understands your project, makes edits with your permission, and runs commands, "
                           "right in your terminal. Sessions keep running when you exit.");
        return;
    }
    p->search = p->columns = 1;
    p->about = xstrdup(p->tab == 1 ? "Browse the commands of fdx:" : "Browse your commands and skills:");
    size_t own = ux_command_builtin(), n = ux_command_count();
    for (size_t i = p->tab == 1 ? 0 : own; i < (p->tab == 1 ? own : n); i++) {
        const UxCmd *c = ux_command_at(i);
        if (!c || c->hidden) continue;
        char others[96] = "";
        char *text = ux_command_aliases(c->name, others, sizeof others) > 0
                   ? xstrdupf("%s (also %s)", c->desc, others) : xstrdup(c->desc);
        panel_add(p, PR_CHOICE, (int)i, c->name, text, TONE_GREY);
        free(text);
    }
    if (!p->n) panel_add(p, PR_LINE, 0, "No custom commands found", NULL, TONE_GREY);
}

/* Where a rule comes from, and the settings file that has it, if one does. */
static int rule_home(App *ap, const Panel *p, int source, SettingsFile *f, char *said, size_t n) {
    int found = source != PERM_SRC_MANAGED && source != PERM_SRC_FLAG && source != PERM_SRC_CONFIG &&
                config_perm_file(app_project(ap), p->list, p->arg, f);
    if (found) {
        char *file = path_tilde(f->path);
        snprintf(said, n, "%s settings, %s", config_perm_source_name(f->source), file);
        free(file);
    } else snprintf(said, n, "%s", source == PERM_SRC_RUNTIME ? "this session only" : source == PERM_SRC_FLAG
                    ? "the command line" : source == PERM_SRC_MANAGED ? "managed settings" : config_perm_source_name(source));
    return found;
}

static const PermRuleSet *rules_named(const Config *c, const char *list) {
    return !strcmp(list, "allow") ? &c->perm_allow : !strcmp(list, "ask") ? &c->perm_ask : &c->perm_deny;
}

static int rule_source(App *ap, const Panel *p) {
    Config *now = app_rules_of(ap, app_project(ap));
    const PermRuleSet *set = rules_named(now, p->list);
    int source = -1;
    for (int i = 0; i < set->n; i++) if (!strcmp(set->v[i].text, p->arg)) source = set->v[i].source;
    free(now);
    return source;
}

static void rules_fill(App *ap, Panel *p) {
    static const char *const ABOUT[] = {
        "fdx won't ask before using allowed tools.",
        "fdx will always ask for confirmation before using these tools.",
        "fdx will always reject requests to use denied tools.",
    };
    snprintf(p->list, sizeof p->list, "%s", RULE_LISTS[p->tab]);
    p->about = xstrdup(ABOUT[p->tab]);
    p->search = 1;
    panel_add(p, PR_FIXED, ROW_ADD, "Add a new rule…", NULL, 0);
    Config *now = app_rules_of(ap, app_project(ap));
    const PermRuleSet *set = rules_named(now, p->list);
    for (int i = 0; i < set->n; i++) {
        char why[200];
        if (!set->v[i].text[0]) continue;
        int no = perm_rule_problem(p->list, set->v[i].text, why, sizeof why);
        char *note = no ? xstrdupf("does nothing: %s", why) : NULL;
        panel_add(p, PR_CHOICE, i, set->v[i].text, note, TONE_WARN);
        free(note);
    }
    if (!p->tab && (now->auto_approve_writes || now->auto_approve_commands))
        panel_add(p, PR_LINE, 0, now->auto_approve_commands ? "Commands run without a question (auto_approve_commands)."
                                                            : "Edits run without a question (auto_approve_writes).", NULL, TONE_WARN);
    free(now);
}

static void perm_fill(App *ap, Panel *p) {
    const char *project = app_project(ap);
    SettingsFile f;
    char home[1300];
    if (p->page == PERM_LIST) {
        p->title = "Permissions:";
        p->ntabs = 4;
        p->tabs[0] = "Allow"; p->tabs[1] = "Ask"; p->tabs[2] = "Deny"; p->tabs[3] = "Workspace";
        if (p->tab < 3) { rules_fill(ap, p); return; }
        p->about = xstrdup("fdx can read files in the workspace, and make edits when accept edits is on.");
        panel_add(p, PR_FIXED, ROW_ADD, "Add directory…", NULL, 0);
        panel_add(p, PR_LINE, 0, project && *project ? project : "(no project)", "the project", TONE_GREY);
        char *all = xstrdup(ap->cur && ap->cur->dirs ? ap->cur->dirs : ""), *save = NULL;
        for (char *d = strtok_r(all, "\n", &save); d; d = strtok_r(NULL, "\n", &save)) panel_add(p, PR_CHOICE, 1, d, NULL, 0);
        free(all);
    } else if (p->page == PERM_ADD) {
        p->title = !strcmp(p->list, "allow") ? "Add allow permission rule" : !strcmp(p->list, "ask")
                 ? "Add ask permission rule" : "Add deny permission rule";
        p->about = xstrdup("Permission rules are a tool name, optionally followed by a specifier in parentheses.\n"
                           "e.g., WebFetch or Bash(ls *)");
        p->typing = 1;
        p->hint = "Enter permission rule…";
    } else if (p->page == PERM_WHERE) {
        p->title = !strcmp(p->list, "allow") ? "Add allow permission rule" : !strcmp(p->list, "ask")
                 ? "Add ask permission rule" : "Add deny permission rule";
        p->about = xstrdupf("%s\n\nWhere should this rule be saved?", p->arg);
        p->columns = 1;
        if (project && *project) {
            panel_add(p, PR_CHOICE, 0, "Project settings (local)", "Saved in .fdx/settings.local.json", TONE_GREY);
            panel_add(p, PR_CHOICE, 1, "Project settings", "Checked in at .fdx/settings.json", TONE_GREY);
        }
        panel_add(p, PR_CHOICE, 2, "User settings", "Saved in ~/.config/fdx/settings.json", TONE_GREY);
    } else if (p->page == PERM_RULE) {
        int source = rule_source(ap, p), found = rule_home(ap, p, source, &f, home, sizeof home);
        int mine = found ? !f.claude && f.source != PERM_SRC_ENV : source == PERM_SRC_RUNTIME;
        p->title = !mine ? "Rule details" : !strcmp(p->list, "allow") ? "Delete allowed tool?" : !strcmp(p->list, "ask")
                 ? "Delete ask rule?" : "Delete denied tool?";
        p->about = xstrdupf("%s\nFrom %s\n\n%s", p->arg, home,
                            mine ? "Are you sure you want to delete this permission rule?"
                                 : found ? "fdx does not change this file. Take the rule out of it there."
                                         : "This rule cannot be changed here.");
        if (mine) panel_add(p, PR_CHOICE, 1, "Yes", NULL, 0);
        panel_add(p, PR_CHOICE, 0, mine ? "No" : "Back", NULL, 0);
    } else if (p->page == PERM_DIR_ADD) {
        p->title = "Add directory to workspace";
        p->about = xstrdup("fdx will be able to read files in this directory, and make edits when accept edits is on.");
        p->typing = 1;
        p->hint = "Enter a path…";
    } else {
        p->title = "Remove directory from workspace?";
        p->about = xstrdupf("%s\n\nfdx will no longer have access to files in this directory.", p->arg);
        panel_add(p, PR_CHOICE, 1, "Yes", NULL, 0);
        panel_add(p, PR_CHOICE, 0, "No", NULL, 0);
    }
}

/* ✔ connected · 3 tools */
static const char *mcp_state(const JVal *s, int *tone) {
    static const struct { const char *key, *says; int tone; } IS[] = {
        { "pending", "… pending approval", TONE_WARN }, { "rejected", "⊘ rejected", TONE_GREY },
        { "disabled", "⊘ disabled", TONE_GREY }, { "connecting", "… connecting", TONE_GREY },
        { "needs_auth", "! needs authentication", TONE_WARN }, { "initialized", "✔ connected", TONE_GOOD },
        { "alive", "… connecting", TONE_GREY },
    };
    for (size_t i = 0; i < sizeof IS / sizeof *IS; i++)
        if (j_as_bool(j_obj_get(s, IS[i].key), 0) && (strcmp(IS[i].key, "initialized") || j_as_bool(j_obj_get(s, "alive"), 0))) {
            *tone = IS[i].tone;
            return IS[i].says;
        }
    *tone = TONE_BAD;
    return "✘ failed";
}

static JVal *mcp_ask_session(App *ap, const char *method) {
    int ok = 0;
    JVal *got = NULL;
    if (!ap->cur || !ap->cur->cl || ipc_client_request(ap->cur->cl, method, j_obj(), 1500, &ok, &got) != 0 || !ok) {
        j_free(got);
        return NULL;
    }
    return got;
}

static char *count_of(long n, const char *what) { return xstrdupf("%ld %s%s", n, what, n == 1 ? "" : "s"); }

static void mcp_list_fill(Panel *p, const JVal *all) {
    static const struct { const char *scope, *head; } GROUP[] = {
        { "project", "Project MCPs" }, { "local", "Local MCPs" }, { "user", "User MCPs" }, { "plugin", "Plugin MCPs" },
        { NULL, "Other MCPs" },
    };
    size_t n = j_arr_len(all);
    p->title = "Manage MCP servers";
    if (!n) {
        p->about = xstrdup("No MCP servers configured. `fdx mcp add` adds one, or name it under mcpServers in .mcp.json; "
                           "a session takes new ones when it starts.");
        return;
    }
    p->about = count_of((long)n, "server");
    for (size_t g = 0; g < sizeof GROUP / sizeof *GROUP; g++) {
        int head = 0;
        for (size_t i = 0; i < n; i++) {
            const JVal *s = j_arr_get(all, i);
            const char *scope = j_as_str(j_obj_get(s, "scope"), "");
            size_t at = 0;
            while (GROUP[at].scope && strcmp(GROUP[at].scope, scope)) at++;
            if (at != g) continue;
            if (!head++) panel_add(p, PR_HEAD, 0, GROUP[g].head, NULL, 0);
            int tone;
            const char *state = mcp_state(s, &tone);
            char *tools = count_of(j_as_long(j_obj_get(s, "tools"), 0), "tool");
            char *note = tone == TONE_GOOD ? xstrdupf("%s · %s", state, tools) : xstrdup(state);
            panel_add(p, PR_CHOICE, (int)i, j_as_str(j_obj_get(s, "name"), "?"), note, tone);
            free(note);
            free(tools);
        }
    }
}

static void mcp_server_fill(Panel *p, const JVal *s) {
    static const struct { const char *key, *what; } HAS[] = { { "tools", "tool" }, { "resources", "resource" }, { "prompts", "prompt" } };
    int tone, off = j_as_bool(j_obj_get(s, "disabled"), 0), remote = j_as_str(j_obj_get(s, "origin"), "")[0] != 0;
    int waits = j_as_bool(j_obj_get(s, "pending"), 0), no = j_as_bool(j_obj_get(s, "rejected"), 0);
    int auth = j_as_bool(j_obj_get(s, "needs_auth"), 0);
    const char *problem = j_as_str(j_obj_get(s, "problem"), ""), *state = mcp_state(s, &tone);
    p->title = p->server;
    panel_add(p, PR_LINE, 0, "Status:", state, tone);
    panel_add(p, PR_LINE, 0, remote ? "URL:" : "Command:", j_as_str(j_obj_get(s, "command"), ""), TONE_PLAIN);
    panel_add(p, PR_LINE, 0, "Scope:", j_as_str(j_obj_get(s, "scope"), ""), TONE_PLAIN);
    Sb has; sb_init(&has);
    for (int i = 0; i < 3; i++) {
        long n = j_as_long(j_obj_get(s, HAS[i].key), 0);
        if (n) sb_addf(&has, "%s%ld %s%s", has.len ? " · " : "", n, HAS[i].what, n == 1 ? "" : "s");
    }
    panel_add(p, PR_LINE, 0, "Capabilities:", has.len ? has.s : "none", TONE_PLAIN);
    if (problem[0]) panel_add(p, PR_LINE, 0, "Issue:", problem, TONE_BAD);
    if (waits) panel_add(p, PR_LINE, 0, "fdx asks about this server when it starts the next time.", NULL, TONE_GREY);
    if (no) panel_add(p, PR_LINE, 0, "You refused it. `fdx mcp reset-project-choices` lets fdx ask again.", NULL, TONE_GREY);
    panel_add(p, PR_LINE, 0, "", NULL, 0);
    if (has.len) panel_add(p, PR_CHOICE, DO_TOOLS, "View tools, resources and prompts", NULL, 0);
    sb_free(&has);
    if (!waits && !no && !off) {
        if (remote) panel_add(p, PR_CHOICE, DO_LOGIN, auth ? "Authenticate" : "Re-authenticate", NULL, 0);
        if (remote && !auth) panel_add(p, PR_CHOICE, DO_LOGOUT, "Clear authentication", NULL, 0);
        panel_add(p, PR_CHOICE, DO_RECONNECT, "Reconnect", NULL, 0);
        panel_add(p, PR_CHOICE, DO_DISABLE, "Disable", NULL, 0);
    } else if (off) panel_add(p, PR_CHOICE, DO_ENABLE, "Enable", NULL, 0);
    panel_add(p, PR_CHOICE, DO_BACK, "Back", NULL, 0);
}

/* What the server offers; with `one` only the description of that. */
static void mcp_items_fill(App *ap, Panel *p, const char *one) {
    static const struct { const char *method, *head, *name; } KIND[] = {
        { "tool.list", "Tools", "tool" }, { "mcp.resources", "Resources", "uri" }, { "mcp.prompts", "Prompts", "name" },
    };
    p->title = one ? p->arg : p->server;
    p->search = !one;
    for (int k = 0; k < 3; k++) {
        JVal *got = mcp_ask_session(ap, KIND[k].method);
        const JVal *all = k ? got : j_obj_get(got, "mcp_tools");
        int head = 0;
        for (size_t i = 0; i < j_arr_len(all); i++) {
            const JVal *o = j_arr_get(all, i);
            const char *name = j_as_str(j_obj_get(o, KIND[k].name), ""), *about = j_as_str(j_obj_get(o, "description"), "");
            if (!name[0]) name = j_as_str(j_obj_get(o, "name"), "?");
            if (strcmp(j_as_str(j_obj_get(o, "server"), ""), p->server)) continue;
            if (one) {
                if (strcmp(name, one) || p->about) continue;
                char *first = xstrndup(about, 1000), *lines = ux_excerpt_lines(first, 12), *clean = panel_visible(lines);
                p->about = xstrdupf("%s\n\n%s", p->server, *clean ? clean : "(no description)");
                free(clean); free(lines); free(first);
                continue;
            }
            if (!head++) panel_add(p, PR_HEAD, 0, KIND[k].head, NULL, 0);
            panel_add(p, PR_CHOICE, 1, name, NULL, 0);
        }
        j_free(got);
    }
    if (one) panel_add(p, PR_CHOICE, DO_BACK, "Back", NULL, 0);
    else if (!p->n) panel_add(p, PR_LINE, 0, "It offers nothing now.", NULL, TONE_GREY);
}

static void mcp_fill(App *ap, Panel *p) {
    if (p->page == MCP_OFFER || p->page == MCP_TOOL) { mcp_items_fill(ap, p, p->page == MCP_TOOL ? p->arg : NULL); return; }
    JVal *all = mcp_ask_session(ap, "mcp.status");
    const JVal *s = NULL;
    for (size_t i = 0; p->page == MCP_SERVER && i < j_arr_len(all) && !s; i++)
        if (!strcmp(j_as_str(j_obj_get(j_arr_get(all, i), "name"), ""), p->server)) s = j_arr_get(all, i);
    if (!all) {
        p->title = "Manage MCP servers";
        p->about = xstrdup("The session does not say which servers it has.");
    } else if (s) mcp_server_fill(p, s);
    else {
        if (p->page) panel_go(p, MCP_LIST);          /* it is gone */
        mcp_list_fill(p, all);
    }
    j_free(all);
}

/* ---- /tasks: what runs in the background, and what ended there ---- */

static void bg_row(Panel *p, const char *key, const char *text, const char *note, int tone) {
    char *seen = utf8_visible(text);
    seen[strcspn(seen, "\n")] = 0;
    int room = term_w() - 8 - (int)strlen(note);
    char *cut = ellipsize(seen, room > 12 ? room : 12);
    panel_add(p, PR_CHOICE, 0, cut, note, tone);
    snprintf(p->v[p->n - 1].key, sizeof p->v[0].key, "%s", key);
    free(cut);
    free(seen);
}

/* part: 0 at work, 1 scheduled, 2 over */
static void bg_part(App *ap, Panel *p, int part, const char *head, const JVal *team, const JVal *procs) {
    UxAgentRow r[FOOT_AGENTS_MAX];
    int done, begun = 0;
    int64_t since = now_ms() - ap->cur->agents_at;
    size_t n = ux_agent_rows(ap->cur->agents, since, NULL, r, FOOT_AGENTS_MAX, &done);
    for (size_t i = 1; part != 1 && i < j_arr_len(team); i++) {      /* the first is the main one */
        const JVal *a = j_arr_get(team, i);
        const char *name = j_as_str(j_obj_get(a, "name"), ""), *st = j_as_str(j_obj_get(a, "status"), "");
        int works = !strcmp(st, "Working") || !strcmp(st, "Awaiting approval");
        if (works != (part == 0) || !strcmp(st, "Idle")) continue;
        char note[120], key[48];
        snprintf(note, sizeof note, "%s", !strcmp(st, "Completed") ? "done" : works ? "running" : !strcmp(st, "Failed") ? "failed" : "stopped");
        for (size_t k = 0; k < n && works; k++)
            if (!strcmp(j_as_str(j_obj_get(r[k].a, "name"), ""), name)) ux_agent_state(&r[k], since, note, sizeof note);
        if (!begun++) panel_add(p, PR_HEAD, 0, head, NULL, 0);
        snprintf(key, sizeof key, "agent:%s", name);
        const char *type = j_as_str(j_obj_get(a, "type"), j_as_str(j_obj_get(a, "role"), "agent"));
        char *text = xstrdupf("%s%s  %s", works ? "" : !strcmp(st, "Completed") ? "✔ " : "✘ ", type, j_as_str(j_obj_get(a, "task"), ""));
        bg_row(p, key, text, note, !strcmp(st, "Failed") ? TONE_BAD : TONE_GREY);
        free(text);
    }
    for (size_t i = 0; i < j_arr_len(procs); i++) {
        const JVal *o = j_arr_get(procs, i);
        int runs = j_as_bool(j_obj_get(o, "running"), 0), waits = j_as_bool(j_obj_get(o, "waiting"), 0);
        if ((waits ? 1 : runs ? 0 : 2) != part) continue;
        long s = j_as_long(j_obj_get(o, "runtime_seconds"), 0), code = j_as_long(j_obj_get(o, "exit_code"), 0);
        const char *watch = j_as_str(j_obj_get(o, "monitor"), NULL);
        int cut = j_as_bool(j_obj_get(o, "stopped"), 0);
        char note[80], took[32];
        if (s < 60) snprintf(took, sizeof took, "%lds", s);
        else snprintf(took, sizeof took, "%ldm %lds", s / 60, s % 60);
        if (waits) snprintf(note, sizeof note, "scheduled");
        else if (runs || cut || !code) snprintf(note, sizeof note, "%s · %s", runs ? "running" : cut ? "stopped" : "done", took);
        else snprintf(note, sizeof note, "exit %ld · %s", code, took);
        if (!begun++) panel_add(p, PR_HEAD, 0, head, NULL, 0);
        char *text = xstrdupf("%s%s%s", runs || waits ? "" : code ? "✘ " : "✔ ", watch ? "Monitor: " : "",
                              watch ? watch : j_as_str(j_obj_get(o, "command"), ""));
        bg_row(p, j_as_str(j_obj_get(o, "proc_id"), ""), text, note, !runs && code && !cut ? TONE_BAD : TONE_GREY);
        free(text);
    }
}

static void bg_command_fill(Panel *p, const JVal *o) {
    int runs = j_as_bool(j_obj_get(o, "running"), 0), waits = j_as_bool(j_obj_get(o, "waiting"), 0);
    long s = j_as_long(j_obj_get(o, "runtime_seconds"), 0), code = j_as_long(j_obj_get(o, "exit_code"), 0);
    const char *watch = j_as_str(j_obj_get(o, "monitor"), NULL), *out = j_as_str(j_obj_get(o, "output"), "");
    char buf[64];
    p->title = waits ? "Scheduled prompt" : watch ? "Monitor details" : j_obj_get(o, "mcp") ? "MCP call details" : "Shell details";
    if (runs) snprintf(buf, sizeof buf, waits ? "scheduled" : "running");
    else if (j_as_bool(j_obj_get(o, "stopped"), 0)) snprintf(buf, sizeof buf, "stopped");
    else if (code) snprintf(buf, sizeof buf, "failed (exit code %ld)", code);
    else snprintf(buf, sizeof buf, "completed (exit code 0)");
    panel_add(p, PR_LINE, 0, "Status:", buf, runs ? TONE_WARN : code ? TONE_BAD : TONE_GOOD);
    if (!waits) {
        if (s < 60) snprintf(buf, sizeof buf, "%lds", s);
        else if (s < 3600) snprintf(buf, sizeof buf, "%ldm %lds", s / 60, s % 60);
        else snprintf(buf, sizeof buf, "%ldh %ldm", s / 3600, s / 60 % 60);
        panel_add(p, PR_LINE, 0, "Runtime:", buf, 0);
    }
    if (watch) panel_add(p, PR_LINE, 0, "Description:", watch, 0);
    panel_add(p, PR_LINE, 0, waits ? "Prompt:" : "Command:", j_as_str(j_obj_get(o, "command"), ""), 0);
    if (waits) return;
    size_t len = strlen(out);
    while (len && out[len - 1] == '\n') len--;
    if (!len) { panel_add(p, PR_LINE, 0, "Output:", "No output yet", 0); return; }
    panel_add(p, PR_LINE, 0, "Output:", NULL, 0);
    size_t from = len;
    for (int lines = 0; from && lines < 8; from--)       /* the last eight lines */
        if (out[from - 1] == '\n' && ++lines == 8) break;
    while (from < len) {
        size_t n = strcspn(out + from, "\n");
        if (n > len - from) n = len - from;
        char *line = xstrndup(out + from, n), *cut = ellipsize(line, term_w() - 6);
        char *in = xstrdupf("  %s", cut);
        panel_add(p, PR_LINE, 0, in, NULL, TONE_GREY);
        free(in); free(cut); free(line);
        from += n + 1;
    }
}

static const JVal *bg_find(const JVal *procs, const char *id) {
    for (size_t i = 0; i < j_arr_len(procs); i++)
        if (!strcmp(j_as_str(j_obj_get(j_arr_get(procs, i), "proc_id"), ""), id)) return j_arr_get(procs, i);
    return NULL;
}

static void bg_fill(App *ap, Panel *p) {
    JVal *all = tui_terminal_list(ap->cur);
    const JVal *procs = j_obj_get(all, "processes");
    const JVal *one = p->page == BG_COMMAND ? bg_find(procs, p->arg) : NULL;
    if (p->page == BG_COMMAND && !one) panel_go(p, BG_LIST);         /* a scheduled prompt that was stopped */
    if (one) bg_command_fill(p, one);
    else {
        JVal *resp = tui_team_fetch(ap->cur);
        const JVal *team = resp && resp->t == J_ARR ? resp : j_obj_get(resp, "agents");
        p->title = "Background";
        bg_part(ap, p, 0, "Running", team, procs);
        bg_part(ap, p, 1, "Scheduled", team, procs);
        bg_part(ap, p, 2, "Completed", team, procs);
        j_free(resp);
        if (!p->n) p->about = xstrdup("Nothing runs in the background.");
        for (int i = 0; i < p->n; i++)               /* rows come and go: the choice stays on its own */
            if (p->arg[0] && !strcmp(p->v[i].key, p->arg)) p->sel = i;
    }
    j_free(all);
}

static void panel_fill(App *ap) {
    Panel *p = &ap->panel;
    if (p->kind == PANEL_BACKGROUND && p->page == BG_LIST && p->sel >= 0 && p->sel < p->n)
        snprintf(p->arg, sizeof p->arg, "%s", p->v[p->sel].key);
    panel_clear(p);
    if (p->kind == PANEL_HELP) help_fill(p);
    else if (p->kind == PANEL_MCP) mcp_fill(ap, p);
    else if (p->kind == PANEL_BACKGROUND) bg_fill(ap, p);
    else perm_fill(ap, p);
    panel_settle(p);
    p->at = now_ms();
    ap->dirty = 1;
}

static void panel_open(App *ap, int kind) {
    if (!ap->cur) return;
    panel_free(&ap->panel);
    panel_init(&ap->panel, kind);
    ap->state = ST_PANEL;
    panel_fill(ap);
}

static void panel_to(App *ap, int page) {
    panel_go(&ap->panel, page);
    panel_fill(ap);
}

/* /tasks. With one command alone, that one. */
static void bg_open(App *ap) {
    Panel *p = &ap->panel;
    panel_open(ap, PANEL_BACKGROUND);
    if (p->n == 2 && p->v[1].kind == PR_CHOICE && strncmp(p->v[1].key, "agent:", 6)) {
        snprintf(p->arg, sizeof p->arg, "%s", p->v[1].key);
        panel_to(ap, BG_COMMAND);
    }
}

/* A server that connects says so by itself. */
static void panel_follow(App *ap) {
    Panel *p = &ap->panel;
    if (ap->state == ST_PANEL && p->kind == PANEL_BACKGROUND && now_ms() - p->at >= 1000) { panel_fill(ap); return; }
    if (ap->state != ST_PANEL || p->kind != PANEL_MCP || p->page > MCP_SERVER || now_ms() - p->at < 1000) return;
    panel_fill(ap);
}

/* Out of the settings file, out of this program and out of the open session. */
static char *rule_delete(App *ap, const Panel *p, int *bad) {
    SettingsFile f;
    int went = 0;
    *bad = 1;
    while (config_perm_file(app_project(ap), p->list, p->arg, &f)) {
        if (f.claude || f.source == PERM_SRC_ENV) break;              /* another program's or a named file: it stays */
        if (config_perm_settings_remove(f.path, p->list, p->arg) != 0) {
            char *file = path_tilde(f.path), *text = xstrdupf("Could not write %s: the rule stays.", file);
            free(file);
            return text;
        }
        went++;
    }
    PermRuleSet *set = (PermRuleSet *)rules_named(&ap->cfg, p->list);
    for (int i = 0; i < set->n; i++) {
        if (set->v[i].source == PERM_SRC_MANAGED || set->v[i].source == PERM_SRC_FLAG || strcmp(set->v[i].text, p->arg)) continue;
        memmove(&set->v[i], &set->v[i + 1], (size_t)(set->n - i - 1) * sizeof set->v[0]);
        set->n--;
        break;
    }
    int told = tui_drop_rule(ap->cur, p->list, p->arg) == 0;
    int left = rule_source(ap, p) >= 0;
    *bad = !told || left;
    return left ? xstrdupf("%s also stands in another file and still holds.", p->arg)
         : told ? xstrdupf("Deleted %s rule %s.%s", p->list, p->arg,
                           ap->nsess > 1 && went ? " Other open sessions keep it until they start again." : "")
         : xstrdupf("Deleted %s rule %s, but this session keeps it until it starts again.", p->list, p->arg);
}

static void perm_enter(App *ap, Panel *p, const PanelRow *r) {
    int bad = 0;
    char *said = NULL;
    switch (p->page) {
        case PERM_LIST:
            if (p->tab == 3) {
                if (r->id != ROW_ADD) snprintf(p->arg, sizeof p->arg, "%s", r->text);
                panel_to(ap, r->id == ROW_ADD ? PERM_DIR_ADD : PERM_DIR);
                if (p->page == PERM_DIR) { p->sel = 1; ap->dirty = 1; }
                return;
            }
            if (r->id != ROW_ADD) {                    /* as it is written, not as it is shown */
                Config *now = app_rules_of(ap, app_project(ap));
                const PermRuleSet *set = rules_named(now, p->list);
                snprintf(p->arg, sizeof p->arg, "%s", r->id < set->n ? set->v[r->id].text : "");
                free(now);
            }
            panel_to(ap, r->id == ROW_ADD ? PERM_ADD : PERM_RULE);
            if (p->page == PERM_RULE) p->sel = p->n - 1;             /* No */
            return;
        case PERM_ADD: {
            char why[200] = "";
            if (p->ed.buf.len >= sizeof p->arg || !config_perm_valid(p->ed.buf.s))
                said = xstrdup("That is no rule. Write Tool or Tool(specifier).");
            else if (perm_rule_problem(p->list, p->ed.buf.s, why, sizeof why))
                said = xstrdupf("This rule would do nothing: %s.", why);
            if (said) { panel_say(p, said, 1); ap->dirty = 1; return; }          /* it can be corrected in place */
            snprintf(p->arg, sizeof p->arg, "%s", p->ed.buf.s);
            panel_to(ap, PERM_WHERE);
            return;
        }
        case PERM_WHERE: {
            static const char *const SCOPE[] = { "local", "project", "user" };
            said = rule_save(ap, p->list, SCOPE[r->id], p->arg, &bad);
            break;
        }
        case PERM_RULE: if (r->id) said = rule_delete(ap, p, &bad); break;
        case PERM_DIR_ADD: case PERM_DIR: {
            int add = p->page == PERM_DIR_ADD;
            char why[400];
            if (!add && !r->id) break;
            if (add) snprintf(p->arg, sizeof p->arg, "%s", p->ed.buf.s);
            bad = tui_change_dir_list(ap->cur, add, p->arg, why, sizeof why) < 0;
            if (bad && add) { panel_say(p, xstrdup(why), 1); ap->dirty = 1; return; }
            said = bad ? xstrdup(why) : xstrdupf("%s %s %s this session.", add ? "Added" : "Removed", p->arg, add ? "to" : "from");
            break;
        }
        default: break;
    }
    panel_to(ap, PERM_LIST);
    if (said) panel_say(p, said, bad);
}

static void mcp_enter(App *ap, Panel *p, const PanelRow *r) {
    static const char *const ACTION[] = { [DO_LOGIN] = "login", [DO_LOGOUT] = "logout", [DO_RECONNECT] = "reconnect",
                                          [DO_DISABLE] = "disable", [DO_ENABLE] = "enable" };
    if (p->page == MCP_LIST) {
        snprintf(p->server, sizeof p->server, "%s", r->text);
        panel_to(ap, MCP_SERVER);
    } else if (p->page == MCP_OFFER) {
        snprintf(p->arg, sizeof p->arg, "%s", r->text);
        panel_to(ap, MCP_TOOL);
    } else if (r->id == DO_BACK) panel_to(ap, p->page == MCP_TOOL ? MCP_OFFER : MCP_LIST);
    else if (r->id == DO_TOOLS) panel_to(ap, MCP_OFFER);
    else {
        int bad = 0;
        char *said = mcp_do(ap, ACTION[r->id], p->server, &bad);
        panel_to(ap, MCP_SERVER);                    /* the page stays, with what came of it */
        panel_say(p, said, bad);
    }
}

static void board_open(App *ap);
static void open_subagent_named(App *ap, const char *name);

/* The keys of /tasks that no other panel has. 0: it is one of the common ones. */
static int bg_key(App *ap, Panel *p, const Key *k) {
    char key[sizeof p->arg];
    if (p->page == BG_COMMAND) snprintf(key, sizeof key, "%s", p->arg);
    else snprintf(key, sizeof key, "%s", p->sel >= 0 && p->sel < p->n ? p->v[p->sel].key : "");
    const char *agent = !strncmp(key, "agent:", 6) ? key + 6 : NULL;
    int ch = k->code == K_CHAR ? (int)k->cp : 0;
    if (p->page == BG_COMMAND && (k->code == K_ESC || k->code == K_ENTER || ch == ' ')) {
        panel_free(p);
        ap->state = ST_CONVERSATION;
        return 1;
    }
    if (k->code == K_LEFT && p->page) { panel_to(ap, BG_LIST); return 1; }
    if (ch == 'x' && key[0]) {
        int bad = (agent ? tui_team_op(ap->cur, "agent.stop", agent) : tui_terminal_stop(ap->cur, key)) != 0;
        panel_fill(ap);
        if (bad) panel_say(p, xstrdup("It does not run any more."), 0);
        return 1;
    }
    if (ch == 'a' && p->page == BG_LIST) { panel_free(p); board_open(ap); return 1; }
    if (k->code != K_ENTER || p->page || !key[0]) return 0;
    if (!agent) { snprintf(p->arg, sizeof p->arg, "%s", key); panel_to(ap, BG_COMMAND); return 1; }
    j_free(ap->team);
    ap->team = tui_team_fetch(ap->cur);
    ap->subagent_note[0] = 0;
    open_subagent_named(ap, agent);
    if (ap->state == ST_SUBAGENT) { ap->from_prompt = 2; panel_free(p); }
    else panel_say(p, xstrdup("Its transcript could not be opened."), 1);
    return 1;
}

/* Back from the transcript of a subagent. */
static void subagent_leave(App *ap) {
    ap->state = ap->from_prompt ? ST_CONVERSATION : ST_TEAM;
    if (ap->from_prompt == 2) panel_open(ap, PANEL_BACKGROUND);
    ap->from_prompt = 0;
}

static void panel_back(App *ap) {
    Panel *p = &ap->panel;
    if (p->page) {
        int to = p->kind == PANEL_MCP ? p->page - 1 : p->page == PERM_WHERE ? PERM_ADD : PERM_LIST;
        panel_to(ap, to);
        return;
    }
    panel_free(p);
    ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
    ap->dirty = 1;
}

static void dispatch_panel(App *ap, Key *k) {
    Panel *p = &ap->panel;
    ap->dirty = 1;
    if (p->kind == PANEL_BACKGROUND && bg_key(ap, p, k)) return;
    PanelDid did = panel_key(p, k->code, k->cp);
    if (did == PANEL_BACK) panel_back(ap);
    else if (did == PANEL_TAB) panel_fill(ap);
    else if (did == PANEL_ENTER && (p->typing || p->sel >= 0)) {
        PanelRow none = { 0 }, *r = p->typing ? &none : &p->v[p->sel];
        if (p->kind == PANEL_PERMISSIONS) perm_enter(ap, p, r);
        else if (p->kind == PANEL_MCP) mcp_enter(ap, p, r);
    }
}

/* ---- /skills ---- */

static void skills_open(App *ap) {
    size_t n = skills_own(&ap->skills);
    if (!n) {
        char *text = skills_list_text(&ap->skills);
        sys_msg(ap, text);
        free(text);
        return;
    }
    ap->skills_state = xrealloc(ap->skills_state, n);
    for (size_t i = 0; i < n; i++) ap->skills_state[i] = (unsigned char)ap->skills.v[i].state;
    ap->skills_sel = 0;
    ap->state = ST_SKILLS;
    ap->dirty = 1;
}

/* What was changed goes into the project's own local settings. */
static void skills_close(App *ap) {
    Sb now; sb_init(&now);
    int n = 0;
    for (size_t i = 0; i < skills_own(&ap->skills); i++) {
        if (ap->skills_state[i] == ap->skills.v[i].state) continue;
        sb_addf(&now, "%s %s\n", skill_state_name((SkillState)ap->skills_state[i]), ap->skills.v[i].name);
        n++;
    }
    ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
    ap->dirty = 1;
    if (!n) { sb_free(&now); return; }
    char path[1100];
    perm_scope_path(ap, "local", path, sizeof path);
    int saved = config_skill_states_save(path, now.s) == 0;
    int told = tui_set_skills(ap->cur, now.s) == 0;
    char *text = xstrdupf("%d skill%s changed%s%s", n, n == 1 ? "" : "s",
                          told ? "" : " · this session keeps its list until it is restarted",
                          saved ? " · saved in .fdx/settings.local.json" : " · it could not be saved in .fdx/settings.local.json");
    if (saved) sys_msg(ap, text);
    else sys_msg_error(ap, text);
    free(text);
    sb_free(&now);
    skills_load(ap);
}

static void dispatch_skills(App *ap, Key *k) {
    int n = (int)skills_own(&ap->skills);
    unsigned char *st = &ap->skills_state[ap->skills_sel];
    ap->dirty = 1;
    switch (k->code) {
        case K_UP: case K_DOWN: ap->skills_sel = (ap->skills_sel + (k->code == K_DOWN ? 1 : -1) + n) % n; break;
        case K_HOME: ap->skills_sel = 0; break;
        case K_END: ap->skills_sel = n - 1; break;
        case K_CHAR:
            if (k->cp == ' ' && skills_can_override(&ap->skills.v[ap->skills_sel]))
                *st = (unsigned char)((*st + 1) % SKILL_STATES);
            break;
        case K_ESC: skills_close(ap); break;
        default: break;
    }
}

/* /sandbox. As documented for Claude Code it writes the project's own file,
 * here .fdx/settings.local.json; the sessions of the project read it at once. */
static void app_open_sandbox_popup(App *ap) {
    Config *c = app_rules_of(ap, ap->cur ? ap->cur->project : ap->root);
    const char *no = c->sandbox_enabled ? sandbox_problem(c) : NULL;
    int now = !c->sandbox_enabled ? 2 : c->box.auto_allow ? 0 : 1;
    char **items = xmalloc(6 * sizeof *items), **descs = xmalloc(6 * sizeof *descs);
    static const char *const ROW[] = { "Sandbox, auto-allow", "Sandbox, regular permissions", "No sandbox" };
    static const char *const SAY[] = { "commands in it run without a question", "commands in it follow rules and mode",
                                       "commands run with your own access" };
    for (int i = 0; i < 3; i++) {
        items[i] = xstrdupf("%s%s", ROW[i], i == now ? " (now)" : "");
        descs[i] = xstrdup(i == now && no ? no : SAY[i]);
    }
    items[3] = xstrdupf("Strict sandbox mode: %s", c->box.strict ? "on" : "off");
    descs[3] = xstrdup(c->box.strict ? "nothing runs outside it" : "the agent may ask to run a command outside it");
    items[4] = xstrdup("Status");
    descs[4] = xstrdup("what is in force");
    free(c);
    popup_set_owned(ap, POPUP_SANDBOX, items, descs, 5);
    ap->popup.sel = now;
}

static void cmd_sandbox(App *ap, const char *arg) {
    const char *project = ap->cur ? ap->cur->project : ap->root;
    if (!arg || !*arg) { app_open_sandbox_popup(ap); return; }
    int on = -1, allow = -1, strict = -1, status = !strcmp(arg, "status");
    if (!strcmp(arg, "auto-allow")) on = allow = 1;
    else if (!strcmp(arg, "regular") || !strcmp(arg, "on")) { on = 1; allow = 0; }
    else if (!strcmp(arg, "off")) on = 0;
    else if (!strcmp(arg, "strict")) strict = 1;
    else if (!strcmp(arg, "retry")) strict = 0;
    else if (!status) {
        sys_msg_error(ap, "Usage: /sandbox [auto-allow|regular|off|strict|retry|status]");
        return;
    }
    char path[1024];
    perm_scope_path(ap, "local", path, sizeof path);
    if (!status && config_sandbox_set(path, on, allow, strict) != 0) {
        sys_msg_error(ap, xstrdupf("Could not write %s; nothing was changed.", path_tilde(path)));
        return;
    }
    Config *c = app_rules_of(ap, project);
    Sb b; sb_init(&b);
    if (on == 1 && sandbox_active(c))
        sb_addf(&b, "✓ Sandbox enabled with %s\n", allow ? "auto-allow for bash commands" : "regular bash permissions");
    else if (on == 0 && !c->sandbox_enabled) sb_add(&b, "Sandbox disabled\n");
    sb_add(&b, "Sandbox: ");
    sandbox_report(c, &b);
    if (!status) sb_addf(&b, "\nSaved in %s", path_tilde(path));
    int bad = sandbox_problem(c) != NULL || (on == 0 && c->sandbox_enabled) || (on == 1 && !c->sandbox_enabled);
    if (on == 0 && c->sandbox_enabled) sb_add(&b, "\nAnother settings file or --settings keeps it on.");
    free(c);
    if (bad) sys_msg_error(ap, xstrdup(b.s));
    else sys_msg(ap, b.s);
    sb_free(&b);
    if (!status) tell_sessions(ap, "local", NULL, NULL);
}

static void cmd_hooks(App *ap) {
    Sb b; sb_init(&b);
    HookSet all = ap->cfg.hooks;
    plugins_hooks(&all, ap->root);
    int ok = 0;                     /* those of skills are in the session alone */
    JVal *resp = NULL;
    const char *used = "";
    if (ap->cur && ap->cur->cl && ap->cur->attached &&
        ipc_client_request(ap->cur->cl, "session.skill_hooks", j_obj(), 1500, &ok, &resp) == 0 && ok)
        used = j_as_str(j_obj_get(resp, "text"), "");
    hooks_describe(&all, &b);
    if (*used && !strncmp(b.s, NO_HOOKS, strlen(NO_HOOKS))) sb_clear(&b);
    sb_add(&b, used);
    j_free(resp);
    sys_msg(ap, b.s);
    sb_free(&b);
}

/* /init: the model looks at the project and writes its memory file. */
static void cmd_init(App *ap, const char *arg) {
    if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
    char *prompt = ux_init_prompt(ap->cur->project, arg);
    app_send_user_message(ap, ap->cur, prompt, NULL, 0);
    free(prompt);
}

/* The session keeps the loops, so that they go on without this window. */
static void cmd_loop(App *ap, const char *arg) {
    char err[256] = "", *prompt = NULL;
    if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
    int stop = !strcmp(arg, "stop") || !strcmp(arg, "off");
    long seconds = stop ? 0 : sched_loop_args(arg, &prompt);
    JVal *r = tui_loop(ap->cur, stop ? TUI_LOOP_STOP : TUI_LOOP_START, seconds, prompt, err, sizeof err);
    if (!r) sys_msg_error(ap, xstrdupf("/loop: %s", err));
    else if (stop) {
        long n = j_as_long(j_obj_get(r, "stopped"), 0);
        sys_msg(ap, n ? xstrdupf("%ld loop%s stopped.", n, n == 1 ? "" : "s") : "No loop runs.");
    } else if (seconds > 0) {
        long got = j_as_long(j_obj_get(r, "seconds"), seconds), unit = got % 86400 == 0 ? 86400 : got % 3600 == 0 ? 3600 : 60;
        sys_msg(ap, xstrdupf("Every %ld %s%s%s: %s\nTask %s (%s), for 30 days, while a window is open or after /background. /loop stop ends it, /tasks lists it.",
                             got / unit, unit == 60 ? "minute" : unit == 3600 ? "hour" : "day", got == unit ? "" : "s",
                             got == seconds ? "" : " (the nearest that a schedule can say)", sched_prompt_shown(prompt),
                             j_as_str(j_obj_get(r, "id"), "?"), j_as_str(j_obj_get(r, "schedule"), "")));
    } else {
        sys_msg(ap, xstrdupf("Loop %s starts; the model chooses when each iteration runs: %s\n"
                             "Esc while it waits, or /loop stop, ends it. /tasks lists it.",
                             j_as_str(j_obj_get(r, "id"), "?"), sched_prompt_shown(prompt)));
    }
    j_free(r);
    free(prompt);
}

static void cmd_goal(App *ap, const char *arg) {
    char err[256] = "";
    if (!ap->cur) { sys_msg_error(ap, "No session attached."); return; }
    int clear = ux_goal_clears(arg);
    JVal *r = tui_goal(ap->cur, clear ? "goal.clear" : "goal.status", *arg && !clear ? arg : NULL, err, sizeof err);
    if (!r) sys_msg_error(ap, xstrdupf("/goal: %s", err));
    else if (clear) {
        const char *was = j_as_str(j_obj_get(r, "cleared"), NULL);
        sys_msg(ap, was ? xstrdupf("Goal cleared: %s", was) : "No goal set");
    } else if (!*arg) sys_msg_owned(ap, ux_goal_text(r));
    j_free(r);
}

/* Esc on an empty prompt: 1 = it stopped a self-paced loop that waited. The
 * session shows the notice. */
static int stop_wakeup(App *ap) {
    char err[256];
    JVal *r = tui_loop(ap->cur, TUI_LOOP_STOP_WAKEUP, 0, NULL, err, sizeof err);
    int n = (int)j_as_long(j_obj_get(r, "stopped"), 0);
    j_free(r);
    return n > 0;
}

/* ---- /memory ----
 * A list: the switch of auto memory, the instruction files, also those that
 * are not there yet, and the notes. The path of a file is its description. */

static void memory_row(char ***items, char ***descs, size_t *n, const char *what, const char *path) {
    char *shown = path_tilde(path), *safe = utf8_visible(shown);
    int known = strcmp(shown, safe) != 0;              /* a name that cannot be shown is not opened by it */
    for (size_t i = 0; i < *n; i++) known |= !strcmp((*descs)[i], shown);
    free(safe);
    if (known) { free(shown); return; }
    *items = xrealloc(*items, (*n + 1) * sizeof **items);
    *descs = xrealloc(*descs, (*n + 1) * sizeof **descs);
    (*items)[*n] = fs_exists(path) ? xstrdup(what) : xstrdupf("%s (new)", what);
    (*descs)[(*n)++] = shown;
}

static void app_open_memory(App *ap, const JVal *resp, int sel) {
    const JVal *mem = j_obj_get(resp, "auto"), *files = j_obj_get(resp, "files"), *notes = j_obj_get(mem, "notes");
    int on = j_as_bool(j_obj_get(mem, "on"), 0);
    char **items = xmalloc(sizeof *items), **descs = xmalloc(sizeof *descs);
    size_t n = 1;
    items[0] = xstrdupf("Auto memory: %s", on ? "on" : "off");
    descs[0] = on ? xstrdup("enter turns it off") : utf8_visible(j_as_str(j_obj_get(mem, "why"), ""));
    const char *moved = getenv("CLAUDE_CONFIG_DIR");
    char *home = fs_home_dir(), *std = path_join(home, ".claude");
    const struct { const char *what, *dir, *name; } FIRST[] = {
        { "User instructions", moved && *moved ? moved : std, "CLAUDE.md" },
        { "Project instructions", ap->cur->project, "CLAUDE.md" },
        { "Local instructions", ap->cur->project, "CLAUDE.local.md" },
    };
    for (size_t i = 0; i < sizeof FIRST / sizeof *FIRST; i++) {
        char *path = path_join(FIRST[i].dir, FIRST[i].name);
        memory_row(&items, &descs, &n, FIRST[i].what, path);
        free(path);
    }
    free(std);
    free(home);
    for (size_t i = 0; i < j_arr_len(files); i++)
        memory_row(&items, &descs, &n, "Loaded", j_as_str(j_arr_get(files, i), ""));
    for (size_t i = 0; i < j_arr_len(notes); i++) {
        const char *path = j_as_str(j_arr_get(notes, i), "");
        char *name = utf8_visible(path_base(path)), *what = xstrdupf("Memory: %s", name);
        memory_row(&items, &descs, &n, what, path);
        free(what);
        free(name);
    }
    popup_set_owned(ap, POPUP_MEMORY, items, descs, n);
    ap->popup.sel = sel < (int)n ? sel : 0;
    snprintf(ap->popup.notice, sizeof ap->popup.notice, "enter opens a file in your editor · esc");
    ap->dirty = 1;
}

/* Enter on a row. ← and → on the switch do the same. */
static void app_accept_memory(App *ap) {
    int sel = ap->popup.sel;
    if (sel == 0) {
        int on = !strstr(ap->popup.items[0], ": on");
        char *home = fs_home_dir(), *path = path_join(home, ".config/fdx/settings.json");
        int saved = config_automem_save(path, on) == 0;
        free(path);
        free(home);
        JVal *resp = tui_memory(ap->cur, on);
        const JVal *mem = j_obj_get(resp, "auto");
        app_popup_close(ap);
        if (!resp) sys_msg_error(ap, "The session did not answer.");
        else {
            int is = j_as_bool(j_obj_get(mem, "on"), 0);
            char *why = utf8_visible(j_as_str(j_obj_get(mem, "why"), ""));
            sys_msg_owned(ap, xstrdupf("Auto memory: %s%s%s%s", is ? "on" : "off", is || !on ? "" : " · ",
                                       is || !on ? "" : why,
                                       saved ? " · saved in ~/.config/fdx/settings.json" : " · it could not be saved"));
            free(why);
            app_open_memory(ap, resp, 0);
        }
        j_free(resp);
        return;
    }
    const char *shown = ap->popup.descs[sel];
    char *home = fs_home_dir();
    char *path = !strncmp(shown, "~/", 2) ? path_join(home, shown + 2) : xstrdup(shown);
    free(home);
    app_popup_close(ap);
    int made = !fs_exists(path);
    char *dir = xstrdup(path), *cut = strrchr(dir, '/');
    if (cut) *cut = 0;
    if (made && (fs_mkdir_p(dir) != 0 || fs_write_file(path, "", 0) != 0)) {
        char *said = xstrdupf("Could not make %s.", path);
        sys_msg_error(ap, said);
        free(said);
    } else {
        int rc = run_editor(ap, path);
        if (made && fs_size(path) == 0) { unlink(path); made = 0; }        /* nothing was written */
        sys_msg_owned(ap, xstrdupf("%s %s%s · instruction files are read again after /compact or in a new conversation",
                                   made ? "Made" : "Opened", path, rc ? "; the editor ended with an error" : ""));
    }
    free(dir);
    free(path);
}

static void cmd_memory(App *ap) {
    TuiSession *t = ap->cur;
    if (!t) { sys_msg(ap, "No session attached."); return; }
    Sb b; sb_init(&b);
    JVal *resp = tui_memory(t, -1);
    if (resp) sb_add(&b, j_as_str(j_obj_get(resp, "text"), ""));
    else sb_add(&b, "The session did not say which memory files it has loaded.\n");
    const JVal *mem = j_obj_get(resp, "auto");
    const char *warning = j_as_str(j_obj_get(mem, "warning"), "");
    if (*warning) sb_addf(&b, "\n%s.\n", warning);
    char path[1024];
    snprintf(path, sizeof path, "%s/.local/state/fdx/notes-%s.md",
             fs_home_dir(), t->id);
    char *data = NULL; size_t len = 0;
    if (fs_read_file(path, &data, &len) == 0 && data && len) {
        char *shown = path_tilde(path);
        sb_addf(&b, "\nSession notes (%s):\n%s", shown, data);
        free(shown);
    } else {
        sb_add(&b, "\nSession notes: none yet. Start a line with # to save one.");
    }
    free(data);
    sys_msg(ap, b.s);
    sb_free(&b);
    if (resp) app_open_memory(ap, resp, 0);
    j_free(resp);
}

static void app_run_skill(App *ap, const Skill *sk, const char *arg) {
    TuiSession *t = ap->cur;
    if (!t) {
        sys_msg_error(ap, "No session attached - open one to use a skill.");
        return;
    }
    /* The session reads the skill and puts it together: the permission rules
     * and the working directory are there. */
    char err[256] = "";
    if (tui_run_skill(t, sk->name, arg, err, sizeof err) != 0) sys_msg_error(ap, err);
    ap->dirty = 1;
}

/* /btw and /subtask: hand the text to an agent of its own. Its conversation is
 * empty, so it gets the last exchange of this one with it; the session puts
 * its report into this conversation. A side question may only read. */
static void cmd_side_agent(App *ap, const char *arg, int question) {
    TuiSession *t = ap->cur;
    if (!t) { sys_msg_error(ap, "No session attached."); return; }
    if (!arg[0]) { sys_msg_error(ap, question ? "Usage: /btw <question>" : "Usage: /subtask <task>"); return; }
    char *task = ux_side_prompt(&t->conv, question, arg);
    char sock[700], name[64], err[256] = "";
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
    pthread_mutex_unlock(&ap->smgr_mx);
    int rc = tui_hub_spawn(t, sock, question ? "planner" : "coder", question ? "read" : NULL,
                           1, task, name, sizeof name, err, sizeof err);
    free(task);
    if (rc != 0) { sys_msg_error(ap, err[0] ? err : "Could not start a subagent."); return; }
    sys_msg(ap, xstrdupf(question ? "Asked %s. Its answer will show here."
                                  : "Started %s. Its report will show here; /agents has its progress.",
                         name));
}

/* ---- /plan, /branch and /fork ---- */

/* The plan presented last. It is a part of the conversation, so a copy of the
 * session has one of its own. */
static const char *plan_of(const TuiSession *t) {
    for (size_t i = t->conv.n; i > 0; i--) {
        const Msg *m = t->conv.msgs[i - 1];
        if (m->type == MSG_ACTIVITY && m->act.detail && *m->act.detail && m->act.summary &&
            (!strcmp(m->act.summary, "Plan approved") || !strcmp(m->act.summary, "Rejected the plan")))
            return m->act.detail;
    }
    return NULL;
}

static void cmd_plan(App *ap, const char *arg) {
    TuiSession *t = ap->cur;
    if (!t) { sys_msg_error(ap, "No session attached."); return; }
    int was = ap->mode == UX_MODE_PLAN;
    if (!was && app_set_mode(ap, UX_MODE_PLAN) != 0) return;
    if (!strcmp(arg, "open")) {
        const char *plan = plan_of(t);
        if (!plan) { sys_msg(ap, "Plan mode is on. There is no plan in this conversation yet."); return; }
        char *text = xstrdup(plan);
        if (open_text_in_editor(ap, &text, "plan", 0)) {
            char *draft = xstrdupf("Go on from the plan as I changed it:\n\n%s", text);
            ed_set_text(&t->ed, draft);
            free(draft);
            sys_msg(ap, "The changed plan is in the prompt; Enter sends it.");
        }
        free(text);
    } else if (arg[0]) {
        app_send_user_message(ap, t, arg, ap->cmd_atts, ap->cmd_natt);
    } else {
        sys_msg(ap, was ? "Plan mode is already on. /plan open shows the plan, Shift+Tab leaves the mode."
                        : "Plan mode is on: the agent reads and plans, and asks before it changes anything.");
    }
}

static void copy_forget(App *ap) {
    j_free(ap->copy.terms);
    j_free(ap->copy.attachments);
    free(ap->copy.prompt);
    memset(&ap->copy, 0, sizeof ap->copy);
}

static void session_socket(App *ap, const TuiSession *t, char *sock, size_t n) {
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, n);
    pthread_mutex_unlock(&ap->smgr_mx);
}

/* The copy is made from what the session has just saved, also in the middle of
 * a turn: that turn, its commands and its questions stay with the original.
 * The rest happens in copy_started(), when its process is there. */
static void cmd_copy(App *ap, const char *arg, int kind) {
    TuiSession *t = ap->cur;
    const char *what = kind == COPY_BRANCH ? "branch" : "fork";
    char sock[700], err[256] = "", id[FDX_SESSION_ID_LEN + 1];
    if (!t) { sys_msg_error(ap, "No session attached."); return; }
    if (ap->pending_create || ap->pending_respawn) {
        sys_msg_error(ap, "Another session is being started; try again in a moment.");
        return;
    }
    session_socket(ap, t, sock, sizeof sock);
    JVal *terms = tui_copy_terms(t, sock, err, sizeof err);
    if (!terms) { sys_msg_error(ap, xstrdupf("Could not %s the conversation: %s.", what, err)); return; }
    if (j_as_long(j_obj_get(terms, "messages"), 0) == 0) {
        sys_msg_error(ap, xstrdupf("No conversation to %s.", what));
        j_free(terms);
        return;
    }
    copy_forget(ap);
    ap->copy.terms = terms;
    const char *given = kind == COPY_BRANCH && arg[0] ? arg : NULL;
    smgr_copy_name(t->project, t->id, given, kind == COPY_FORK && arg[0] ? arg : NULL, what,
                   ap->copy.name, sizeof ap->copy.name);
    int rc = smgr_fork(t->project, t->id, t->project, NULL, id);
    if (rc != SMGR_OK) {
        sys_msg_error(ap, xstrdupf("Could not %s the conversation: %s.", what, smgr_strerror(rc)));
        copy_forget(ap);
        return;
    }
    epersist_copy_terms(t->project, t->id, id);
    smgr_rename_persisted(t->project, id, ap->copy.name);
    ap->copy.kind = kind;
    ap->copy.was_working = t->status == AG_WORKING || t->status == AG_WAITING;
    snprintf(ap->copy.from, sizeof ap->copy.from, "%s", t->id);
    if (kind == COPY_FORK && arg[0]) {
        Sb prompt; sb_init(&prompt);
        int named = 0;
        ap->copy.attachments = prompt_expand(ap, arg, ap->cmd_atts, ap->cmd_natt, &prompt, &named);
        ap->copy.prompt = prompt.s;
    }
    start_session_resume(ap, t->project, id);
}

/* The process of the copy t runs. A branch is open already (opened), a fork
 * stays in the background. */
/* /clear [name]: go on in a new session that has nothing but the terms of this
 * one. Until it is open the prompt of the new conversation takes what is typed. */
static void cmd_clear(App *ap, const char *arg) {
    TuiSession *t = ap->cur;
    char sock[700], err[256] = "";
    if (!t) return;
    if (ap->pending_create || ap->pending_respawn) {
        sys_msg_error(ap, "Another session is being started; try again in a moment.");
        return;
    }
    session_socket(ap, t, sock, sizeof sock);
    JVal *terms = tui_copy_terms(t, sock, err, sizeof err);
    if (!terms) { sys_msg_error(ap, xstrdupf("Could not start a new conversation: %s.", err)); return; }
    if (j_as_long(j_obj_get(terms, "messages"), 0) == 0) {
        j_free(terms);
        conv_free_msgs(&t->conv);           /* notices of this terminal */
        sys_msg(ap, "This conversation is empty already.");
        return;
    }
    if (arg[0] && rename_session(ap, t, arg) != 0) {
        j_free(terms);
        sys_msg_error(ap, "Could not name this conversation, so it was not left.");
        return;
    }
    int background, scheduled = tui_scheduled(t, &background);
    copy_forget(ap);
    ap->copy.scheduled = scheduled;
    /* as documented, a name given with --name or /rename goes along */
    if (!arg[0]) snprintf(ap->copy.name, sizeof ap->copy.name, "%s", j_as_str(j_obj_get(terms, "name"), ""));
    j_obj_set(terms, "source", j_str("clear"));
    ap->copy.terms = terms;
    ap->copy.kind = COPY_CLEAR;
    ap->copy.was_working = t->status == AG_WORKING || t->status == AG_WAITING;
    snprintf(ap->copy.from, sizeof ap->copy.from, "%s", t->id);
    snprintf(ap->create_project, sizeof ap->create_project, "%s", t->project);
    ed_clear(&ap->new_ed);
    ap->unopened[0] = 0;
    ap->send_on_open = 0;
    ap->state = ST_NEW_AGENT;
    term_clear_screen();
    ap->dirty = 1;
    start_session_create(ap, NULL);
}

/* The plan alone goes on, in a conversation of its own. */
static void plan_in_new_conversation(App *ap, TuiSession *t) {
    if (ap->pending_create || ap->pending_respawn || ap->cur != t) {
        sys_msg_error(ap, "The context cannot be cleared just now; choose again in a moment.");
        return;
    }
    const char *note = ap->appr_comment.len ? ap->appr_comment.s : "";
    char *prompt = xstrdupf("Carry out this plan, which the user has approved:\n\n%s%s%s", t->appr_plan ? t->appr_plan : "",
                            *note ? "\n\nUser note: " : "", note);
    tui_reject_ex(t, "The user has approved the plan and carries it out in a new conversation. Do nothing more.");
    tui_interrupt(t);
    cmd_clear(ap, "");
    if (ap->copy.kind == COPY_CLEAR && ap->copy.terms) {
        j_obj_set(ap->copy.terms, "mode", j_str("acceptEdits"));
        ed_set_text(&ap->new_ed, prompt);
        ap->send_on_open = 1;
    }
    free(prompt);
    sb_clear(&ap->appr_comment);
    ap->appr_comment_open = 0;
}

/* The choice on the plan. 1: the screen is not to go back to the conversation. */
static int plan_decide(App *ap, TuiSession *t) {
    UxPlanOption opts[UX_PLAN_OPTION_COUNT + 1];
    int n = ux_plan_options(ap->cfg.clear_on_plan, opts);
    UxPlanOption o = ap->appr_sel >= 0 && ap->appr_sel < n ? opts[ap->appr_sel] : UX_PLAN_KEEP;
    if (o == UX_PLAN_CLEAR) { plan_in_new_conversation(ap, t); return 1; }
    char *note = plan_decision_note(ap, t);
    if (o == UX_PLAN_KEEP) tui_reject_ex(t, note);
    else {
        tui_approve_ex(t, o == UX_PLAN_ACCEPT_EDITS, note);
        plan_approval_mode(ap, t, o == UX_PLAN_ACCEPT_EDITS);
    }
    free(note);
    return 0;
}

static void clear_started(App *ap, TuiSession *t, int opened) {
    char sock[700], err[256] = "";
    int mode = ux_mode_from_name(j_as_str(j_obj_get(ap->copy.terms, "mode"), ""));
    session_socket(ap, t, sock, sizeof sock);
    int rc = tui_copy_begin(t, sock, ap->copy.terms, NULL, NULL, err, sizeof err);
    ap->copy.terms = NULL;                  /* consumed */
    if (ap->copy.name[0]) rename_session(ap, t, ap->copy.name);
    snprintf(ap->cleared_from, sizeof ap->cleared_from, "%s", ap->copy.from);
    snprintf(ap->cleared_in, sizeof ap->cleared_in, "%s", t->id);
    TuiSession *old = app_session_by_id(ap, ap->copy.from);
    if (old) {
        session_socket(ap, old, sock, sizeof sock);
        tui_leave(old, sock);
    }
    if (opened && rc != 0) {
        sys_msg_error(ap, xstrdupf("The new conversation has not taken over the model, mode and permissions of the "
                                   "earlier one: %s.", err));
    } else if (opened) {
        if (mode >= 0 && !app_mode_off(ap, (UxMode)mode, t->project)) ap->mode = (UxMode)mode;
        free(ap->typed_command);
        ap->typed_command = xstrdup("/clear");
        sys_msg_owned(ap, xstrdupf("New conversation · /resume %s goes back to the earlier one%s%s", ap->copy.from,
                                   ap->copy.was_working ? ", which finishes its turn" : "",
                                   ap->copy.scheduled ? "; its scheduled prompts wait there" : ""));
    }
    copy_forget(ap);
}

/* Nothing was started: back to the conversation, with what was typed. */
static void clear_failed(App *ap) {
    if (!ap->cur || ap->state != ST_NEW_AGENT) return;
    if (ap->new_ed.buf.len && !ap->cur->ed.buf.len) {
        ed_set_text(&ap->cur->ed, ap->new_ed.buf.s);
        ed_clear(&ap->new_ed);
    }
    ap->state = ST_CONVERSATION;
}

/* /resume <id or name>: what `fdx --resume` finds, opened here. */
static void cmd_resume(App *ap, const char *ref) {
    char home[PATH_MAX], id[FDX_SESSION_ID_LEN + 1] = "";
    const char *project = ap->cur ? ap->cur->project : ap->root;
    if (ap->pending_create || ap->pending_respawn) {
        sys_msg_error(ap, "Another session is being started; try again in a moment.");
        return;
    }
    pthread_mutex_lock(&ap->smgr_mx);
    int rc = smgr_locate(&ap->smgr, project, ref, home, sizeof home);
    if (rc == SMGR_OK && !fs_is_dir(home) && (rc = smgr_bring(home, ref, project)) == SMGR_OK)
        snprintf(home, sizeof home, "%s", project);
    if (rc == SMGR_OK) rc = smgr_find_ref(&ap->smgr, home, ref, id);
    pthread_mutex_unlock(&ap->smgr_mx);
    if (rc == SMGR_ERR_AMBIGUOUS) {
        sys_msg_error(ap, xstrdupf("Several conversations are named \"%s\". /resume lists them.", ref));
    } else if (rc == SMGR_ERR_NOTFOUND) {
        sys_msg_error(ap, xstrdupf("No conversation found with the id or name \"%s\".", ref));
    } else if (rc != SMGR_OK) {
        sys_msg_error(ap, xstrdupf("Could not resume \"%s\": %s.", ref, smgr_strerror(rc)));
    } else if (ap->cur && !strcmp(ap->cur->id, id)) {
        sys_msg(ap, "You are in this conversation.");
    } else if (!trust_is_trusted(home)) {       /* fdx asks at its start, about that folder only */
        char *shown = path_tilde(home);
        sys_msg_error(ap, xstrdupf("That conversation belongs to %s, which you have not trusted. "
                                   "Run fdx --resume %s in a shell to decide.", shown, id));
        free(shown);
    } else {
        TuiSession *t = app_session_by_id(ap, id);
        char sock[700];
        if (t) session_socket(ap, t, sock, sizeof sock);
        /* one that has just stopped is started again */
        if (t && t->responds && fs_exists(sock) && attach_and_open(ap, t) == 0) return;
        start_session_resume(ap, home, id);
    }
}

static void copy_started(App *ap, TuiSession *t, int opened) {
    char sock[700], err[256] = "";
    int branch = ap->copy.kind == COPY_BRANCH;
    char *mode = xstrdup(j_as_str(j_obj_get(ap->copy.terms, "mode"), ""));
    session_socket(ap, t, sock, sizeof sock);
    int rc = tui_copy_begin(t, sock, ap->copy.terms, ap->copy.prompt, ap->copy.attachments, err, sizeof err);
    ap->copy.terms = ap->copy.attachments = NULL;            /* consumed */
    if (rc == 0) rename_session(ap, t, ap->copy.name);
    if (rc != 0) {
        sys_msg_error(ap, xstrdupf("The copy session-%s is there, but without the model, mode and permissions of "
                                   "the original%s: %s.", t->id,
                                   ap->copy.prompt ? ", and its prompt may not have been sent" : "", err));
    } else if (branch && opened) {
        int m = ux_mode_from_name(mode);
        if (m >= 0 && !app_mode_off(ap, (UxMode)m, t->project)) ap->mode = (UxMode)m;
        sys_msg_owned(ap, xstrdupf("Branched: you are in \"%s\" (%s).\nThe original is %s; /resume opens it%s.",
                             ap->copy.name, t->id, ap->copy.from,
                             ap->copy.was_working ? ", and it goes on with its turn" : ""));
    } else if (!branch) {
        sys_msg_owned(ap, xstrdupf("%s · %s · fdx session attach %s · edits this folder%s",
                             ap->copy.prompt ? "Session running" : "Session waits for a prompt",
                             ap->copy.name, t->id,
                             ap->copy.prompt ? "" : " · /agents, then Space sends it one"));
    }
    free(mode);
    copy_forget(ap);
}

/* Open ~/.claude/keybindings.json in the editor; it is made when it is not there. */
static void cmd_keybindings(App *ap) {
    static const char FIRST[] =
        "{\n"
        "  \"$schema\": \"https://www.schemastore.org/claude-code-keybindings.json\",\n"
        "  \"$docs\": \"https://code.claude.com/docs/en/keybindings\",\n"
        "  \"bindings\": [\n"
        "    {\n"
        "      \"context\": \"Chat\",\n"
        "      \"bindings\": {}\n"
        "    }\n"
        "  ]\n"
        "}\n";
    char *path = keymap_path(), *dir = xstrdup(path), *cut = strrchr(dir, '/');
    if (cut) *cut = 0;
    int made = !fs_exists(path);
    if (made && (fs_mkdir_p(dir) != 0 || fs_write_file(path, FIRST, sizeof FIRST - 1) != 0)) {
        sys_msg_error(ap, "Could not write keybindings.json.");
    } else {
        int rc = run_editor(ap, path);
        if (!run_options()->safe) keymap_refresh();
        sys_msg_owned(ap, xstrdupf("%s %s%s\n%s", made ? "Made" : "Opened", path,
                                   rc ? "; the editor ended with an error" : "", ux_keybinding_help()));
    }
    free(dir);
    free(path);
}

/* The screen while the session waits for the summary */
static void compact_tick(void *ud) {
    App *ap = ud;
    int64_t now = now_ms();
    if (now - ap->last_spin < 240) return;
    ap->last_spin = now;
    ap->spin++;
    ap->dirty = 1;
    ui_render(ap);
}

static void run_command(App *ap, const char *line) {
    char cmd[64] = "";
    const char *sp = strchr(line, ' ');
    const char *arg = "";
    if (sp) {
        size_t l = (size_t)(sp - line);
        if (l >= sizeof cmd) l = sizeof cmd - 1;
        memcpy(cmd, line, l); cmd[l] = 0;
        arg = sp + 1;
        while (*arg == ' ') arg++;
    } else {
        snprintf(cmd, sizeof cmd, "%s", line);
    }
    /* aliases dispatch as their target (/reset -> /clear, /quit -> /exit …) */
    const char *canon = ux_command_alias(cmd);
    const Skill *mine = canon && !strcmp(canon, "/code-review") ? skills_find(&ap->skills, cmd + 1) : NULL;
    if (mine && mine->source != SKILL_SRC_BUNDLED) canon = NULL;      /* a skill of one's own called review */
    if (canon) snprintf(cmd, sizeof cmd, "%s", canon);

    if (run_options()->no_commands)
        sys_msg_error(ap, "Commands and skills are off for this run (--disable-slash-commands).");
    else if (!strcmp(cmd, "/help")) cmd_help(ap);
    else if (!strcmp(cmd, "/keybindings")) cmd_keybindings(ap);
    else if (!strcmp(cmd, "/clear")) {
        cmd_clear(ap, arg);
    } else if (!strcmp(cmd, "/compact")) {
        if (ap->cur) {
            char err[256] = "";
            command_row(ap);
            Conv *c = &ap->cur->conv;
            c->scroll_off = 0;
            ap->compacting = now_ms();
            if (ap->cur->cl) ipc_client_set_tick(ap->cur->cl, compact_tick, ap);
            JVal *st = tui_compact(ap->cur, arg, err, sizeof err);
            if (ap->cur->cl) ipc_client_set_tick(ap->cur->cl, NULL, NULL);
            ap->compacting = 0;
            const char *perr = st ? j_as_str(j_obj_get(st, "error"), "") : "";
            if (st && j_as_bool(j_obj_get(st, "compacted"), 0)) {
                /* history is now the model summary plus recent turns; the
                 * session sends the mark, with the summary behind it (Ctrl+O) */
                if (j_as_bool(j_obj_get(st, "noted"), 0)) conv_truncate(c, c->n - 1);      /* the mark has the command, too */
                conv_compact(c, 4);
                if (!j_as_bool(j_obj_get(st, "noted"), 0))     /* of an earlier fdx */
                    msg_set_detail(conv_add_system(c, "Compacted (ctrl+o to see full summary)."),
                                   j_as_str(j_obj_get(st, "summary"), ""));
                ap->dirty = 1;
            } else {
                sys_msg_error(ap, perr[0] ? perr
                                         : (err[0] ? err : "Compaction failed."));
            }
            j_free(st);
        }
    } else if (!strcmp(cmd, "/context")) cmd_context(ap, arg);
    else if (!strcmp(cmd, "/mcp")) cmd_mcp(ap, arg);
    else if (!strcmp(cmd, "/plugin")) cmd_plugin(ap, arg);
    else if (!strcmp(cmd, "/reload-plugins")) {
        int force = arg && (!strcmp(arg, "--force") || !strcmp(arg, "force"));
        if (arg && *arg && !force) sys_msg_error(ap, "Usage: /reload-plugins [--force]");
        else reload_plugins(ap, force);
    }
    else if (!strcmp(cmd, "/model")) {
        if (arg[0]) {
            char prov[FDX_PROVIDER_ID_MAX];
            const char *model;
            cmdtext_model_split(&ap->cfg, arg, prov, sizeof prov, &model);
            app_set_model(ap, prov, model);
        } else {
            app_build_model_popup(ap);
        }
    } else if (!strcmp(cmd, "/config")) {
        if (!strcmp(arg, "export")) {
            char json[4096];
            if (config_settings_export_json(&ap->cfg, json, sizeof json) == 0)
                sys_msg(ap, xstrdupf("Effective settings (secrets and env-managed values redacted):\n%s", json));
            else
                sys_msg_error(ap, "Could not export settings.");
            return;
        }
        if (!strncmp(arg, "import=", 7)) {
            const char *json = arg + 7;
            const char *conflict = "replace";
            if (!strncmp(json, "keep:", 5)) { conflict = "keep"; json += 5; }
            if (strlen(json) >= sizeof ap->config_import_json) {
                sys_msg_error(ap, "Import document is too long.");
                return;
            }
            char err[192] = "";
            int changes = config_settings_preview_json(&ap->cfg, json, conflict,
                                                       ap->config_import_preview,
                                                       sizeof ap->config_import_preview, err, sizeof err);
            if (changes < 0) {
                sys_msg_error(ap, xstrdupf("Import rejected: %s", err));
                return;
            }
            snprintf(ap->config_import_json, sizeof ap->config_import_json, "%s", json);
            snprintf(ap->config_import_conflict, sizeof ap->config_import_conflict, "%s", conflict);
            ap->config_import_ready = 1;
            sys_msg(ap, xstrdupf("Import preview (%d change%s, conflict=%s):\n%sRun /config import_apply to apply or /config import_cancel to discard.",
                                 changes, changes == 1 ? "" : "s", conflict, ap->config_import_preview));
            return;
        }
        if (!strcmp(arg, "import_apply")) {
            if (!ap->config_import_ready) { sys_msg_error(ap, "No import preview is pending."); return; }
            char path[1024], err[192] = "";
            perm_scope_path(ap, "user", path, sizeof path);
            int applied = config_settings_import_save(&ap->cfg, ap->config_import_json,
                                                      ap->config_import_conflict, path,
                                                      ap->config_import_preview,
                                                      sizeof ap->config_import_preview, err, sizeof err);
            ap->config_import_ready = 0;
            if (applied < 0) {
                sys_msg_error(ap, xstrdupf("Import failed and was rolled back: %s", err));
            } else {
                char ppath[1024];
                profiles_path(ppath, sizeof ppath);
                (void)config_profile_clear_active(ppath);
                char summary[96];
                ux_settings_import_summary(applied, summary, sizeof summary);
                sys_msg(ap, xstrdupf("%s:\n%s", summary, ap->config_import_preview));
            }
            ap->dirty = 1;
            return;
        }
        if (!strcmp(arg, "import_cancel")) {
            ap->config_import_ready = 0;
            ap->config_import_preview[0] = 0;
            sys_msg(ap, "Pending settings import discarded.");
            return;
        }
        if (!strcmp(arg, "profiles")) {
            char path[1024], active[FDX_PROFILE_NAME_MAX] = "", err[192] = "";
            char names[FDX_PROFILE_MAX][FDX_PROFILE_NAME_MAX];
            profiles_path(path, sizeof path);
            int count = config_profile_list(path, names, FDX_PROFILE_MAX, active, sizeof active, err, sizeof err);
            if (count < 0) { sys_msg_error(ap, xstrdupf("Could not read profiles: %s", err)); return; }
            Sb b; sb_init(&b);
            char active_label[96];
            ux_settings_profile_label(active, active_label, sizeof active_label);
            sb_addf(&b, "Profiles (%s):", active_label);
            for (int i = 0; i < count && i < FDX_PROFILE_MAX; i++) sb_addf(&b, "\n  %s%s", names[i],
                !strcmp(names[i], active) ? " (active)" : "");
            if (count == 0) sb_add(&b, "\n  (none)");
            sys_msg(ap, b.s);
            sb_free(&b);
            return;
        }
        if (!strncmp(arg, "profile=", 8)) {
            char path[1024], err[192] = "";
            profiles_path(path, sizeof path);
            if (config_profile_save(&ap->cfg, path, arg + 8, err, sizeof err) != 0)
                sys_msg_error(ap, xstrdupf("Could not save profile: %s", err));
            else
                sys_msg(ap, xstrdupf("Saved profile \"%s\".", arg + 8));
            return;
        }
        if (!strncmp(arg, "profile_apply=", 14)) {
            char profiles[1024], settings[1024], preview[512], err[192] = "";
            profiles_path(profiles, sizeof profiles);
            perm_scope_path(ap, "user", settings, sizeof settings);
            int changes = config_profile_apply(&ap->cfg, profiles, arg + 14, settings,
                                               preview, sizeof preview, err, sizeof err);
            if (changes < 0) {
                sys_msg_error(ap, xstrdupf("Could not apply profile (rolled back): %s", err));
            } else {
                char summary[96];
                ux_settings_import_summary(changes, summary, sizeof summary);
                sys_msg(ap, xstrdupf("Profile \"%s\" applied. %s:\n%s", arg + 14, summary, preview));
                ap->dirty = 1;
            }
            return;
        }
        if (!strncmp(arg, "profile_delete=", 15)) {
            char path[1024], err[192] = "";
            profiles_path(path, sizeof path);
            if (config_profile_delete(path, arg + 15, err, sizeof err) != 0)
                sys_msg_error(ap, xstrdupf("Could not delete profile: %s", err));
            else
                sys_msg(ap, xstrdupf("Deleted profile \"%s\".", arg + 15));
            return;
        }
        if (arg[0]) {
            char key[64] = "", val[128] = "";
            const char *eq = strchr(arg, '=');
            if (eq) {
                size_t kl = (size_t)(eq - arg);
                if (kl >= sizeof key) kl = sizeof key - 1;
                memcpy(key, arg, kl); key[kl] = 0;
                snprintf(val, sizeof val, "%s", eq + 1);
            }
            if (!strcmp(key, "theme")) {
                for (size_t i = 0; i < ux_theme_count(); i++)
                    if (!strcasecmp(ux_theme_name(i), val)) {
                        ux_theme_set(i);
                        snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%s", ux_theme_name(i));
                        char path[1024];
                        perm_scope_path(ap, "user", path, sizeof path);
                        (void)config_theme_save(path, ux_theme_name(i));
                app_broadcast_theme(ap, ux_theme_name(i));
                        sys_msg(ap, xstrdupf("theme = %s", ux_theme_name(i)));
                        ap->dirty = 1;
                        return;
                    }
                sys_msg_error(ap, "Unknown theme — try /theme for the list.");
            } else if (!strcmp(key, "output_style") || !strcmp(key, "outputStyle")) {
                app_set_style(ap, val);
            } else if (!strcmp(key, "model")) {
                snprintf(ap->cfg.default_model, sizeof ap->cfg.default_model, "%.63s", val);
                sys_msg(ap, xstrdupf("model = %s", ap->cfg.default_model));
            } else {
                int setting = config_setting_find(key);
                char err[192] = "";
                if (setting >= 0 && config_setting_validate(setting, val, err, sizeof err) == 0 &&
                    config_setting_set(&ap->cfg, setting, val)) {
                    char path[1024];
                    perm_scope_path(ap, "user", path, sizeof path);
                    (void)config_setting_save(&ap->cfg, setting, path);
                    app_look(ap);
                    char ppath[1024];
                    profiles_path(ppath, sizeof ppath);
                    (void)config_profile_clear_active(ppath);
                    char shown[64];
                    config_setting_value(&ap->cfg, setting, shown, sizeof shown);
                    sys_msg(ap, xstrdupf("%s = %s", key, shown));
                    ap->dirty = 1;
                } else if (err[0]) {
                    sys_msg_error(ap, err);
                } else {
                    sys_msg_error(ap, "Usage: /config [key=value] — animation, timestamps, auto_scroll, activity, auto_approve_reads, auto_approve_writes, auto_approve_commands, network, permission_mode, notifications, output_style, theme, model");
                }
            }
        } else {
            app_open_settings_popup(ap);
        }
    } else if (!strcmp(cmd, "/vim")) {
        Editor *ve = ap->cur ? &ap->cur->ed : &ap->new_ed;
        int on = !ve->vim;
        if (!strcmp(arg, "on")) on = 1;
        else if (!strcmp(arg, "off")) on = 0;
        ve->vim = on;
        ve->vim_mode = 0;
        ve->vim_pending = 0;
        sys_msg(ap, xstrdupf("vim mode %s", on ? "on (Esc for normal)" : "off"));
    } else if (!strcmp(cmd, "/theme")) {
        if (!strncmp(arg, "session=", 8)) {
            if (!ap->cur) { sys_msg_error(ap, "No session attached."); return; }
            int idx = ux_theme_find(arg + 8);
            if (idx < 0) { sys_msg_error(ap, "Unknown theme — try /theme for the list."); return; }
            if (tui_set_theme(ap->cur, ux_theme_name((size_t)idx), 1) != 0) {
                sys_msg_error(ap, "The session did not accept the theme override.");
                return;
            }
            ap->cur->theme_override = 1;
            ux_theme_set((size_t)idx);
            snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%s", ux_theme_name((size_t)idx));
            sys_msg(ap, xstrdupf("Session theme override set to '%s'.", ux_theme_name((size_t)idx)));
            ap->dirty = 1;
            return;
        }
        if (!strncmp(arg, "workspace=", 10) || !strncmp(arg, "board=", 6)) {
            int workspace = !strncmp(arg, "workspace=", 10);
            const char *id = workspace ? ap->workspace_id : ap->board_id;
            const char *name = arg + (workspace ? 10 : 6);
            if (!id[0]) { sys_msg_error(ap, workspace ? "No active workspace id." : "No active board id."); return; }
            int idx = ux_theme_find(name);
            if (idx < 0) { sys_msg_error(ap, "Unknown theme — try /theme for the list."); return; }
            char path[1024];
            perm_scope_path(ap, "user", path, sizeof path);
            if (config_theme_scope_save(path, workspace ? "workspace" : "board", id, ux_theme_name((size_t)idx)) != 0) {
                sys_msg_error(ap, "Could not save the scoped theme override.");
                return;
            }
            app_theme_scope_put(&ap->cfg, workspace, id, ux_theme_name((size_t)idx));
            ux_theme_set((size_t)idx);
            app_broadcast_theme(ap, ux_theme_name((size_t)idx));
            sys_msg(ap, xstrdupf("%s %s theme set to '%s'.", workspace ? "Workspace" : "Board", id,
                                 ux_theme_name((size_t)idx)));
            ap->dirty = 1;
            return;
        }
        if (!strcmp(arg, "reset-workspace") || !strcmp(arg, "reset-board")) {
            int workspace = !strcmp(arg, "reset-workspace");
            const char *id = workspace ? ap->workspace_id : ap->board_id;
            if (!id[0]) { sys_msg_error(ap, workspace ? "No active workspace id." : "No active board id."); return; }
            char path[1024];
            perm_scope_path(ap, "user", path, sizeof path);
            (void)config_theme_scope_save(path, workspace ? "workspace" : "board", id, NULL);
            app_theme_scope_remove(&ap->cfg, workspace, id);
            char scope_name[96];
            const char *resolved = config_theme_resolve(&ap->cfg, ap->workspace_id, ap->board_id,
                                                        scope_name, sizeof scope_name);
            (void)ux_theme_apply_name(resolved);
            app_broadcast_theme(ap, resolved);
            sys_msg(ap, xstrdupf("Scoped theme cleared; now '%s' (%s).", resolved, scope_name));
            ap->dirty = 1;
            return;
        }
        if (!strcmp(arg, "scope")) {
            char scope_name[96];
            const char *resolved = config_theme_resolve(&ap->cfg, ap->workspace_id, ap->board_id,
                                                        scope_name, sizeof scope_name);
            char scope_line[192];
            ux_theme_scope_notice(resolved, scope_name, scope_line, sizeof scope_line);
            sys_msg(ap, scope_line);
            return;
        }
        if (!strncmp(arg, "local=", 6)) {
            if (!ap->root || !ap->root[0]) { sys_msg_error(ap, "No project directory for a local override."); return; }
            int idx = ux_theme_find(arg + 6);
            if (idx < 0) { sys_msg_error(ap, "Unknown theme — try /theme for the list."); return; }
            char path[1024];
            perm_scope_path(ap, "local", path, sizeof path);
            if (config_theme_save(path, ux_theme_name((size_t)idx)) != 0) {
                sys_msg_error(ap, "Could not write the project-local settings file.");
                return;
            }
            ux_theme_set((size_t)idx);
            snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%s", ux_theme_name((size_t)idx));
            ap->cfg.theme_source = PERM_SRC_LOCAL;
            app_broadcast_theme(ap, ux_theme_name((size_t)idx));
            sys_msg(ap, xstrdupf("Project-local theme set to '%s'.", ux_theme_name((size_t)idx)));
            ap->dirty = 1;
            return;
        }
        if (!strcmp(arg, "unpin")) {
            if (!ap->cur) { sys_msg_error(ap, "No session attached."); return; }
            if (tui_unpin_theme(ap->cur) != 0) {
                sys_msg_error(ap, "The session did not clear its theme override.");
                return;
            }
            ap->cur->theme_override = 0;
            sys_msg(ap, "Session theme pin cleared; it will follow global theme changes.");
            ap->dirty = 1;
            return;
        }
        if (!strcmp(arg, "reset")) {
            if (!ap->root || !ap->root[0]) { sys_msg_error(ap, "No project directory: nothing to reset."); return; }
            char path[1024];
            perm_scope_path(ap, "local", path, sizeof path);
            (void)config_theme_clear(path);
            config_load_settings(&ap->cfg, ap->root, app_project_level(ap));
            app_theme_register_custom(ap);
            app_broadcast_theme(ap, ap->cfg.theme);
            sys_msg(ap, xstrdupf("Project-local theme override cleared; scope is now %s.",
                                 config_theme_scope_label(&ap->cfg)));
            ap->dirty = 1;
            return;
        }
        if (!strcmp(arg, "export")) {
            char json[4096];
            if (config_themes_export_json(&ap->cfg, json, sizeof json) == 0)
                sys_msg(ap, xstrdupf("Custom themes:\n%s", json));
            else
                sys_msg_error(ap, "Could not export themes.");
            return;
        }
        if (!strncmp(arg, "export=", 7)) {
            char json[2048];
            if (config_theme_snippet_export(&ap->cfg, arg + 7, json, sizeof json) == 0)
                sys_msg(ap, xstrdupf("Shareable theme snippet:\n%s", json));
            else
                sys_msg_error(ap, xstrdupf("No custom theme named \"%s\".", arg + 7));
            return;
        }
        if (!strncmp(arg, "import=", 7)) {
            const char *json = arg + 7;
            const char *conflict = "rename";
            const char *names[] = { "rename", "replace", "skip", NULL };
            for (int i = 0; names[i]; i++) {
                size_t len = strlen(names[i]);
                if (!strncmp(json, names[i], len) && json[len] == ':') {
                    conflict = names[i];
                    json += len + 1;
                    break;
                }
            }
            if (strlen(json) >= sizeof ap->theme_import_json) {
                sys_msg_error(ap, "Theme import is too long.");
                return;
            }
            char err[192] = "";
            int changes = config_themes_preview_json(&ap->cfg, json, conflict,
                                                    ap->theme_import_preview,
                                                    sizeof ap->theme_import_preview, err, sizeof err);
            if (changes < 0) {
                sys_msg_error(ap, xstrdupf("Theme import rejected: %s", err));
                return;
            }
            snprintf(ap->theme_import_json, sizeof ap->theme_import_json, "%s", json);
            snprintf(ap->theme_import_conflict, sizeof ap->theme_import_conflict, "%s", conflict);
            ap->theme_import_ready = 1;
            sys_msg(ap, xstrdupf("Theme import preview (%d change%s, conflict=%s):\n%sRun /theme import_apply to apply or /theme import_cancel to discard.",
                                 changes, changes == 1 ? "" : "s", conflict, ap->theme_import_preview));
            return;
        }
        if (!strcmp(arg, "import_apply")) {
            if (!ap->theme_import_ready) { sys_msg_error(ap, "No theme import preview is pending."); return; }
            char path[1024], err[192] = "";
            perm_scope_path(ap, "user", path, sizeof path);
            int applied = config_themes_import_apply(path, ap->theme_import_json,
                                                     ap->theme_import_conflict,
                                                     ap->theme_import_preview,
                                                     sizeof ap->theme_import_preview, err, sizeof err);
            ap->theme_import_ready = 0;
            if (applied < 0) {
                sys_msg_error(ap, xstrdupf("Theme import failed: %s", err));
            } else {
                config_load_settings(&ap->cfg, ap->root, app_project_level(ap));
                app_theme_register_custom(ap);
                char summary[96];
                ux_theme_import_summary(applied, summary, sizeof summary);
                sys_msg(ap, xstrdupf("%s:\n%s", summary, ap->theme_import_preview));
                ap->dirty = 1;
            }
            return;
        }
        if (!strcmp(arg, "import_cancel")) {
            ap->theme_import_ready = 0;
            ap->theme_import_preview[0] = 0;
            sys_msg(ap, "Pending theme import discarded.");
            return;
        }
        if (arg[0]) {
            for (size_t i = 0; i < ux_theme_count(); i++)
                if (!strcasecmp(ux_theme_name(i), arg)) {
                    ux_theme_set(i);
                    snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%s", ux_theme_name(i));
                    char path[1024];
                    perm_scope_path(ap, "user", path, sizeof path);
                    (void)config_theme_save(path, ux_theme_name(i));
                app_broadcast_theme(ap, ux_theme_name(i));
                    sys_msg(ap, xstrdupf("Theme set to '%s'.", ux_theme_name(i)));
                    ap->dirty = 1;
                    return;
                }
            sys_msg_error(ap, "Unknown theme — try /theme for the list.");
        } else app_open_theme_popup(ap);
    } else if (!strcmp(cmd, "/login") || !strcmp(cmd, "/logout")) {
        char said[900] = "";
        int bad;
        if (!strcmp(cmd, "/login")) {
            term_suspend();                 /* as an editor: the address must be easy to copy */
            bad = account_login(said, sizeof said);
            term_resume();
        } else bad = account_logout(said, sizeof said);
        if (bad) sys_msg_error(ap, said);
        else sys_msg(ap, said);
    } else if (!strcmp(cmd, "/status")) {
        TuiSession *t = ap->cur;
        if (!t) { sys_msg(ap, "No session attached."); return; }
        Config *rules = app_rules_of(ap, t->project);
        Sb files; sb_init(&files);
        config_sources_report(rules, t->project, &files);
        const char *notes = managed_settings(0)->notes;
        if (notes) sb_addf(&files, "\nManaged settings:\n%.*s", (int)strlen(notes) - 1, notes);
        JVal *mem = tui_memory(t, -1);
        const char *over = j_as_str(j_obj_get(j_obj_get(mem, "auto"), "warning"), "");
        if (*over) sb_addf(&files, "\n%s", over);
        j_free(mem);
        if (rules->unused_keys[0])
            sb_addf(&files, "\nNo effect in fdx:\n%.*s", (int)strlen(rules->unused_keys) - 1, rules->unused_keys);
        if (rules->project_denied[0]) sb_addf(&files, "\nNot used from the project's settings: %s", rules->project_denied);
        sb_add(&files, "\nSandbox: ");
        sandbox_report(rules, &files);
        free(rules);
        JVal *about = tui_about(t);         /* it answers while the model works, too */
        const char *key = j_as_str(j_obj_get(about, "key_from"), ""), *at = j_as_str(j_obj_get(about, "address"), "");
        const char *model = j_as_str(j_obj_get(about, "model"), ""), *kind = j_as_bool(j_obj_get(about, "background"), 0)
            ? "background job · attached" : "interactive";
        char *account = account_status();
        Sb msg; sb_init(&msg);
        sb_addf(&msg, "Version: %s\nSession kind: %s\n", j_as_str(j_obj_get(about, "version"), FDX_VERSION), kind);
        if (about)
            sb_addf(&msg, "Model: %s\nProvider: %s%s%s\nKey: %s\n", *model ? model : "(none)",
                    j_as_str(j_obj_get(about, "provider"), ""), *at ? " · " : "", at, *key ? key : "none found");
        j_free(about);
        sb_addf(&msg,
                 "session-%.8s · %s %s\nAccount: %.300s\nTask: %.300s\nCurrent: %.200s\nSession state: %.23s\nProject: %.300s\nMode: %s\nSettings files: %s",
                 t->id, agent_status_sym(t->status), agent_status_str(t->status), account,
                 t->task[0] ? t->task : "(none)",
                 t->op[0] ? t->op : "-",
                 t->state, t->project, ux_mode_label(ap->mode), files.s);
        sb_free(&files);
        free(account);
        show_text(ap, POPUP_STATUS, msg.s);
    } else if (!strcmp(cmd, "/permissions")) cmd_permissions(ap, arg);
    else if (!strcmp(cmd, "/hooks")) cmd_hooks(ap);
    else if (!strcmp(cmd, "/sandbox")) cmd_sandbox(ap, arg);
    else if (!strcmp(cmd, "/agents")) {
        hub_enter(ap);
    } else if (!strcmp(cmd, "/tasks")) {
        if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
        bg_open(ap);
    } else if (!strcmp(cmd, "/files")) {
        size_t n = 0;
        char **files = fs_walk_files(ap->root, &n, 4000);
        if (!files || n == 0) { sys_msg(ap, "No files found in the project."); }
        else {
            Sb b; sb_init(&b);
            sb_addf(&b, "Project files (%zu):\n", n);
            size_t show = n < 40 ? n : 40;
            for (size_t i = 0; i < show; i++) { sb_addf(&b, "  %s\n", files[i]); }
            if (n > show) sb_addf(&b, "  ... (%zu more)", n - show);
            sys_msg(ap, b.s);
            sb_free(&b);
        }
        fs_free_list(files, n);
    } else if (!strcmp(cmd, "/diff")) {
        if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
        if (tui_refresh_changes(ap->cur, -1) != 0 || ap->cur->nch == 0)
            sys_msg(ap, "No file changes recorded for this session yet.");
        else { ap->state = ST_CHANGE_REVIEW; ap->diff_sel = 0; ap->diff_open = 0; ap->diff_off = 0; ap->diff_ask = 0; }
    } else if (!strcmp(cmd, "/focus")) {
        ap->focus = !ap->focus;
        sys_msg(ap, ap->focus ? "Focus view on (/focus to exit)." : "Focus view off.");
        ap->dirty = 1;
    } else if (!strcmp(cmd, "/notifications")) {
        char *text = ux_toast_list_text(&ap->toasts);
        sys_msg(ap, text);
        free(text);
    } else if (!strcmp(cmd, "/add-dir")) {
        cmd_add_dir(ap, arg);
    } else if (!strcmp(cmd, "/terminal-setup")) {
        const char *prog = getenv("TERM_PROGRAM");
        char *text = ux_terminal_setup_text(prog && *prog ? prog : getenv("TERM"));
        sys_msg(ap, text);
        free(text);
    } else if (!strcmp(cmd, "/todos")) {
        if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
        JVal *resp = tui_todos(ap->cur);
        if (!resp) { sys_msg(ap, "The session did not answer."); return; }
        char *text = ux_todo_list_text(resp);
        sys_msg(ap, text);
        free(text);
        j_free(resp);
    } else if (!strcmp(cmd, "/insights")) {
        char *home = fs_home_dir();
        char dir[1200], odir[1200], opath[1300];
        snprintf(dir, sizeof dir, "%s/.local/state/fdx/sessions", home);
        snprintf(odir, sizeof odir, "%s/.local/state/fdx/insights", home);
        size_t nfiles = 0;
        char **names = fs_list_dir(dir, &nfiles);
        UxInsightSession *v = xcalloc(nfiles ? nfiles : 1, sizeof *v);
        size_t n = 0;
        for (size_t i = 0; i < nfiles && n < 100; i++) {
            const char *nm = names[i];
            size_t len = strlen(nm);
            if (len < 5 || nm[len - 1] == '/' || strcmp(nm + len - 4, ".log")) continue;
            char path[1400];
            snprintf(path, sizeof path, "%s/%s", dir, nm);
            struct stat st;
            if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            UxInsightSession *row = &v[n++];
            snprintf(row->id, sizeof row->id, "%.*s", (int)(len - 4), nm);
            row->bytes = (long)st.st_size;
            row->mtime = (long)st.st_mtime;
            FILE *f = fopen(path, "r");
            if (f) {
                char buf[8192];
                size_t r;
                long scanned = 0;
                while ((r = fread(buf, 1, sizeof buf, f)) > 0 && scanned < (1 << 20)) {
                    scanned += (long)r;
                    for (size_t q = 0; q + 7 < r; q++)
                        if (!memcmp(buf + q, " ERROR ", 7)) row->errors++;
                }
                fclose(f);
            }
        }
        for (size_t i = 0; i < nfiles; i++) free(names[i]);
        free(names);
        /* newest first */
        for (size_t i = 1; i < n; i++) {
            UxInsightSession key = v[i];
            size_t j = i;
            while (j > 0 && v[j - 1].mtime < key.mtime) { v[j] = v[j - 1]; j--; }
            v[j] = key;
        }
        time_t now = time(NULL);
        char when[32];
        struct tm tm;
        if (localtime_r(&now, &tm)) strftime(when, sizeof when, "%Y-%m-%d %H:%M", &tm);
        else snprintf(when, sizeof when, "?");
        char *html = ux_insights_html(v, n, when);
        free(v);
        fs_mkdir_p(odir);
        snprintf(opath, sizeof opath, "%s/report-%lld.html", odir, (long long)now);
        FILE *of = fopen(opath, "w");
        if (!of) { free(html); free(home); sys_msg_error(ap, "Could not write the insights report."); return; }
        fputs(html, of);
        fclose(of);
        free(html);
        free(home);
        sys_msg(ap, xstrdupf("Insights for %zu sessions written to %s", n, opath));
    } else if (!strcmp(cmd, "/cd")) {
        if (!arg[0]) {
            sys_msg(ap, xstrdupf("Project: %s", ap->root ? ap->root : "(none)"));
            return;
        }
        char real[4096];
        if (!realpath(arg, real) || !fs_is_dir(real)) {
            sys_msg_error(ap, "Not a directory (or it does not exist).");
            return;
        }
        Config *rules = app_rules_of(ap, ap->root);
        int refused = perm_cd_refused(rules, ap->root, arg);
        free(rules);
        if (refused) {
            sys_msg_error(ap, "A permission rule keeps /cd from going there.");
            return;
        }
        if (ap->root && !strcmp(real, ap->root)) {
            sys_msg(ap, "Already working in that directory.");
            return;
        }
        free(ap->root);
        ap->root = xstrdup(real);
        free(ap->root_label);
        ap->root_label = path_tilde(ap->root);
        if (ap->files) { fileindex_free(ap->files); ap->files = NULL; }
        skills_load(ap);           /* the new project's SKILL.md files */
        sys_msg(ap, xstrdupf("Now working in %s (the attached session keeps its own project).",
                             real));
        ap->dirty = 1;
    } else if (!strcmp(cmd, "/background")) {
        send_to_background(ap);
    } else if (!strcmp(cmd, "/changelog")) {
        long want = 40;
        if (arg[0]) {
            char *end = NULL;
            want = strtol(arg, &end, 10);
            while (end && (*end == ' ' || *end == '\t')) end++;
            if (want < 1 || (end && *end)) { sys_msg_error(ap, "Usage: /changelog [N] (lines, default 40)"); return; }
        }
        if (want > 500) want = 500;
        char path[1200], *data = NULL;
        size_t len = 0;
        snprintf(path, sizeof path, "%s/CHANGELOG.md", ap->root ? ap->root : ".");
        if (fs_read_file(path, &data, &len) != 0 || !data) {
            char *home = fs_home_dir();
            snprintf(path, sizeof path, "%s/.config/fdx/CHANGELOG.md", home);
            free(home);
            data = NULL;
            if (fs_read_file(path, &data, &len) != 0 || !data) {
                sys_msg_error(ap, "No CHANGELOG.md found in the project or config directory.");
                return;
            }
        }
        char *excerpt = ux_excerpt_lines(data, (size_t)want);
        sys_msg(ap, excerpt);
        free(excerpt);
        free(data);

    } else if (!strcmp(cmd, "/autocompact")) {
        if (!arg[0]) { app_open_autocompact(ap); return; }
        long tokens = config_window_parse(arg, 1);
        if (!strcmp(arg, "auto") || tokens >= COMPACT_WINDOW_MIN) {
            app_set_compact_window(ap, tokens);
            return;
        }
        int pct = ap->cfg.autocompact_pct;
        int change = ux_autocompact_parse(arg, pct, &pct);
        if (change < 0) {
            sys_msg_error(ap, "Usage: /autocompact [auto|<tokens>|on|off|<percent>|status], with 100k tokens or more");
            return;
        }
        char label[64];
        if (pct == 0) snprintf(label, sizeof label, "off");
        else snprintf(label, sizeof label, "at %d%%", pct);
        if (change == 0) {
            sys_msg(ap, xstrdupf("autocompact %s", label));
            return;
        }
        ap->cfg.autocompact_pct = pct;
        int live = ap->cur && ap->cur->attached ? tui_set_autocompact(ap->cur, pct) : -1;
        sys_msg(ap, xstrdupf("autocompact %s · %s", label,
                             live == 0 ? "session updated" : "applies to new sessions"));
    } else if (!strcmp(cmd, "/effort")) {
        int level = effort_parse(arg);
        if (!arg[0]) { app_open_effort(ap); return; }
        if (!strcmp(arg, "status")) {
            int bad = 0;
            say(ap, cmdtext_effort_status(ap->cur, &bad), bad);
        } else if (level || !strcmp(arg, "auto")) {
            app_set_effort(ap, level, 0);
        } else {
            say(ap, cmdtext_effort_usage(arg), 1);
        }
    } else if (!strcmp(cmd, "/goal")) cmd_goal(ap, arg);
    else if (!strcmp(cmd, "/plan")) cmd_plan(ap, arg);
    else if (!strcmp(cmd, "/branch")) cmd_copy(ap, arg, COPY_BRANCH);
    else if (!strcmp(cmd, "/fork")) cmd_copy(ap, arg, COPY_FORK);
    else if (!strcmp(cmd, "/subtask")) cmd_side_agent(ap, arg, 0);
    else if (!strcmp(cmd, "/btw")) cmd_side_agent(ap, arg, 1);
    else if (!strcmp(cmd, "/memory")) cmd_memory(ap);
    else if (!strcmp(cmd, "/loop")) {
        cmd_loop(ap, arg);
    }
    else if (!strcmp(cmd, "/findings")) {
        if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
        char err[160] = "";
        if (!strncmp(arg, "waive ", 6)) {
            const char *id = arg + 6;
            while (*id == ' ') id++;
            JVal *pl = j_obj();
            j_obj_set(pl, "finding_id", j_str(id));
            JVal *resp = tui_review_request(ap->cur, "review.waive", pl, err, sizeof err);
            if (!resp) sys_msg_error(ap, err);
            else {
                sys_msg(ap, xstrdupf("Waived finding %s.", id));
                j_free(resp);
            }
        } else if (arg[0]) {
            JVal *pl = j_obj();
            j_obj_set(pl, "finding_id", j_str(arg));
            JVal *resp = tui_review_request(ap->cur, "review.get", pl, err, sizeof err);
            if (!resp) sys_msg_error(ap, err);
            else {
                char *text = ux_review_finding_text(resp);
                sys_msg(ap, text);
                free(text);
                j_free(resp);
            }
        } else {
            JVal *resp = tui_review_request(ap->cur, "review.list", j_obj(), err, sizeof err);
            if (!resp) sys_msg_error(ap, err);
            else {
                char *text = ux_review_list_text(resp);
                sys_msg(ap, text);
                free(text);
                j_free(resp);
            }
        }
    }
    else if (!strcmp(cmd, "/output-style")) {
        if (arg[0]) app_set_style(ap, arg);
        else {
            StyleSet s;
            char now[FDX_STYLE_NAME_MAX];
            app_styles(ap, &s);
            app_style_now(ap, now, sizeof now);
            say(ap, cmdtext_styles(&s, now), 0);
            styles_free(&s);
        }
    }
    else if (!strcmp(cmd, "/statusline")) {
        int clear = !strcmp(arg, "clear") || !strcmp(arg, "delete") || !strcmp(arg, "remove") ||
                    !strcmp(arg, "remove it") || !strcmp(arg, "off");
        if (!clear && !ux_statusline_is_template(arg)) {
            if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
            char *prompt = ux_statusline_prompt(arg);
            app_send_user_message(ap, ap->cur, prompt, NULL, 0);
            free(prompt);
            return;
        }
        if (clear && config_status_clear() != 0) {
            sys_msg_error(ap, "The status line could not be taken out of settings.json.");
            return;
        }
        if (clear) {
            ap->cfg.statusline[0] = 0;
            config_status_load(&ap->cfg.status, ap->root);
        }
        else snprintf(ap->cfg.statusline, sizeof ap->cfg.statusline, "%s", arg);
        char path[1024];
        char *home = fs_home_dir();
        snprintf(path, sizeof path, "%s/.config/fdx/settings.json", home);
        free(home);
        if (config_statusline_save(path, ap->cfg.statusline) != 0)
            sys_msg_error(ap, "Status line set, but it could not be saved to settings.json.");
        else if (clear && ap->cfg.status.command[0])
            sys_msg(ap, "Your status line is removed; the one shown now comes from the settings of this project.");
        else sys_msg(ap, clear ? "Status line removed." : "Status line updated.");
        ap->dirty = 1;
    }
    else if (!strcmp(cmd, "/usage")) {
        if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
        char *text = cmdtext_usage(ap->cur);
        if (!strncmp(text, "Usage\n", 6)) memmove(text, text + 6, strlen(text + 6) + 1);     /* the title says it */
        show_text(ap, POPUP_USAGE, text);
    }
    else if (!strcmp(cmd, "/bg")) send_to_background(ap);
    else if (!strcmp(cmd, "/recap")) {
        if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
        char *text = conv_recap_text(&ap->cur->conv);
        sys_msg(ap, text);
        free(text);
    }
    else if (!strcmp(cmd, "/init")) cmd_init(ap, arg);
    else if (!strcmp(cmd, "/reload-skills")) {
        /* pick up SKILL.md files added or edited since startup */
        skills_load(ap);
        char note[96];
        snprintf(note, sizeof note, "Reloaded %zu skill%s.",
                 skills_own(&ap->skills), skills_own(&ap->skills) == 1 ? "" : "s");
        sys_msg(ap, note);
    } else if (!strcmp(cmd, "/skills")) {
        skills_open(ap);
    }
    else if (!strcmp(cmd, "/rename")) {
        if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
        if (!arg[0]) {
            char err[200], *said = NULL;
            if (tui_make_name(ap->cur, err, sizeof err) == 0) sys_msg(ap, "Making a name from the conversation…");
            else sys_msg_error(ap, said = xstrdupf("No name was made: %s", err));
            free(said);
            return;
        }
        char *name = cmdtext_name(arg);
        if (!name) sys_msg_error(ap, CMDTEXT_NAME_EMPTY);
        else if (rename_session(ap, ap->cur, name) == 0) sys_msg_owned(ap, xstrdupf("Session renamed to: %s", name));
        else sys_msg_error(ap, "Could not rename the session.");
        free(name);
    } else if (!strcmp(cmd, "/resume")) {
        if (arg[0]) cmd_resume(ap, arg);
        else app_open_resume_picker(ap);   /* Tab in the picker opens the live hub */
    } else if (!strcmp(cmd, "/rewind")) {
        app_open_rewind(ap);
    } else if (!strcmp(cmd, "/copy")) {
        copy_reply(ap, arg);
    } else if (!strcmp(cmd, "/export")) cmd_export(ap, arg);
    else if (!strcmp(cmd, "/doctor")) cmd_doctor(ap);
    else if (!strcmp(cmd, "/bug")) cmd_bug(ap, arg);
    else if (!strcmp(cmd, "/heapdump")) {
        sys_msg(ap, "Heap dumps are not supported in fdx (no V8 runtime).");
    } else if (!strcmp(cmd, "/trust")) {
        trust_manager_open(ap);
    } else if (!strcmp(cmd, "/exit")) {
        ap->state = ST_EXIT;                     /* detach: sessions keep running */
    } else if (!strcmp(cmd, "/stop")) {
        app_end_current_session(ap);             /* end the attached session */
    } else {
        const Skill *sk = cmd[0] == '/' ? skills_find(&ap->skills, cmd + 1) : NULL;
        if (sk && sk->state == SKILL_OFF) {
            char *off = xstrdupf("/%s is turned off (skillOverrides). /skills turns it on again.", sk->name);
            sys_msg_error(ap, off);
            free(off);
        } else if (sk) {
            app_run_skill(ap, sk, arg);
        } else if (!run_mcp_prompt(ap, cmd, arg)) {
            char msg[128];
            snprintf(msg, sizeof msg, "Unknown command '%s' — try /help.", cmd);
            sys_msg_error(ap, msg);
        }
    }
}

/* A picker says later what became of the command, until it is closed. */
static void forget_command(App *ap) {
    if (ap->popup.kind != POPUP_NONE) return;
    free(ap->typed_command);
    ap->typed_command = NULL;
}

void app_do_command(App *ap, const char *line) {
    free(ap->typed_command);
    ap->typed_command = xstrdup(line);
    run_command(ap, line);
    forget_command(ap);
}

/* ---- submit ---- */
/* The process of the open session is gone and the prompt needs it: start it
 * again under the same id. The prompt stays in the editor until then. */
static int submit_restarts(App *ap) {
    TuiSession *t = ap->cur;
    if (t->attached || !t->ed.buf.len) return 0;
    if (ed_send_kind(t->ed.buf.s) != ED_SEND_AGENT) return 0;
    free(ap->resend);
    ap->resend = xstrdup(t->ed.buf.s);
    if (ap->pending_create || ap->pending_respawn) return 1;    /* on its way */
    sys_msg(ap, "Starting the session again…");
    start_session_resume(ap, t->project, t->id);
    return 1;
}

static void submit_input(App *ap) {
    if (!ap->cur) return;
    if (submit_restarts(ap)) return;
    Editor *e = &ap->cur->ed;
    char *text = ed_submit(e);
    if (!text) return;

    Attachment **picked = NULL; size_t npick = 0;
    const char *p = text;
    while ((p = strstr(p, "[Pasted text #")) != NULL) {
        int num = atoi(p + strlen("[Pasted text #"));
        for (size_t i = 0; i < ap->natt; i++) {
            Attachment *at = ap->atts[i];
            if (atoi(at->id) == num) {
                int already = 0;
                for (size_t k = 0; k < npick; k++) if (picked[k] == at) already = 1;
                if (!already) {
                    picked = xrealloc(picked, (npick + 1) * sizeof *picked);
                    picked[npick++] = at;
                }
                break;
            }
        }
        p += strlen("[Pasted text #");
    }
    /* by the whole chip: a prompt recalled from another run names other pictures */
    for (size_t i = 0; i < ap->natt; i++) {
        char ref[160];
        if (!ap->atts[i]->image) continue;
        att_ref(ref, sizeof ref, ap->atts[i]);
        if (!strstr(text, ref)) continue;
        picked = xrealloc(picked, (npick + 1) * sizeof *picked);
        picked[npick++] = ap->atts[i];
    }

    /* Persistent per-project history. Paste chips are expanded first so a
     * prompt recalled in a later run keeps the pasted content (attachments
     * are session-scoped). */
    if (ap->hist_path) {
        Sb hb; sb_init(&hb);
        for (const char *q = text; *q; ) {
            if (strncmp(q, "[Pasted text #", strlen("[Pasted text #")) == 0) {
                int num = atoi(q + strlen("[Pasted text #"));
                Attachment *at = NULL;
                for (size_t i = 0; i < ap->natt; i++)
                    if (atoi(ap->atts[i]->id) == num) { at = ap->atts[i]; break; }
                if (at) {
                    sb_add(&hb, at->content);
                    const char *close = strchr(q, ']');
                    q = close ? close + 1 : q + strlen("[Pasted text #");
                    continue;
                }
            }
            sb_addch(&hb, *q++);
        }
        ed_history_append(ap->hist_path, hb.s);
        sb_free(&hb);
    }

    switch (ed_send_kind(text)) {
    case ED_SEND_COMMAND:
        ap->cmd_atts = picked;
        ap->cmd_natt = npick;
        app_do_command(ap, text);
        ap->cmd_atts = NULL;
        ap->cmd_natt = 0;
        break;
    case ED_SEND_SHELL:
        /* shell mode: run directly, add its output to the session */
        app_start_shell(ap, ap->cur, text + 1);
        break;
    case ED_SEND_NOTE: {
        /* note mode: save a session note (# memory equivalent) */
        char path[1024];
        snprintf(path, sizeof path, "%s/.local/state/fdx", fs_home_dir());
        fs_mkdir_p(path);
        snprintf(path, sizeof path, "%s/.local/state/fdx/notes-%s.md",
                 fs_home_dir(), ap->cur->id);
        FILE *fp = fopen(path, "a");
        if (fp) {
            fprintf(fp, "- %s\n", text + 1);
            fclose(fp);
            sys_msg(ap, "Note saved (see /memory).");
        } else {
            sys_msg_error(ap, "Could not write the note file.");
        }
        break;
    }
    case ED_SEND_AGENT:
    default:
        app_send_user_message(ap, ap->cur, text, picked, npick);
        break;
    }
    free(picked);
    free(text);
}

/* ---- Up and Down: the rows of the input first, then what is queued, then the history ---- */

/* The attachment that a chip of a message names, as this terminal has it or as
 * the session gave it back: another terminal may have sent it. */
static Attachment *chip_attachment(App *ap, const char *chip, int image, int num, const JVal *files) {
    char ref[160], id[16];
    for (size_t i = 0; i < ap->natt && !j_arr_len(files); i++) {
        att_ref(ref, sizeof ref, ap->atts[i]);
        if (ap->atts[i]->image == image && !strncmp(chip, ref, strlen(ref))) return ap->atts[i];
    }
    snprintf(id, sizeof id, "%d", num);
    for (size_t i = 0; i < j_arr_len(files); i++) {
        JVal *f = j_arr_get(files, i);
        if (strcmp(j_as_str(j_obj_get(f, "name"), ""), id) ||
            image != !strcmp(j_as_str(j_obj_get(f, "kind"), ""), "image")) continue;
        if (!image) return app_add_attachment(ap, j_as_str(j_obj_get(f, "content"), ""));
        char *home = fs_home_dir(), *dir = path_join(home, ".local/state/fdx/images");
        char *path = media_save_picture(dir, j_as_str(j_obj_get(f, "data"), ""));
        Attachment *at = path ? app_add_image_attachment(ap, path) : NULL;
        free(path);
        free(dir);
        free(home);
        return at;
    }
    return NULL;
}

/* The text of a message that came back, its chips naming what this terminal has. */
static char *with_own_chips(App *ap, const char *text, const JVal *files) {
    Sb b; sb_init(&b);
    while (*text) {
        int image = !strncmp(text, "[Image #", 8);
        const char *end = image || !strncmp(text, "[Pasted text #", 14) ? strchr(text, ']') : NULL;
        Attachment *at = end ? chip_attachment(ap, text, image, atoi(text + (image ? 8 : 14)), files) : NULL;
        if (!at) { sb_addch(&b, *text++); continue; }
        char ref[160];
        att_ref(ref, sizeof ref, at);
        sb_add(&b, ref);
        text = end + 1;
    }
    return b.s ? b.s : xstrdup("");
}

/* Up on the first line: what is queued comes back into the input, one message
 * per line, ahead of what was typed. 0 = there is nothing to take. */
static int take_queued(App *ap, TuiSession *t) {
    Editor *e = &t->ed;
    if (!t->take_id[0] && (t->queue_editable <= 0 || ed_send_kind(e->buf.s) != ED_SEND_AGENT || ed_shell_mode(e)))
        return 0;
    JVal *msgs = tui_take_queued(t, !e->buf.len);
    if (!msgs) {
        toast(ap, UX_TOAST_ERROR, "The session did not answer. Queued messages come back when it does.");
        ap->dirty = 1;
        return 1;
    }
    size_t n = j_arr_len(msgs), cur = e->cur;
    Sb b; sb_init(&b);
    for (size_t i = 0; i < n; i++) {
        const JVal *m = j_arr_get(msgs, i);
        char *text = with_own_chips(ap, j_as_str(j_obj_get(m, "text"), ""), j_obj_get(m, "attachments"));
        ed_history_keep(e, text);
        if (i) sb_addch(&b, '\n');
        sb_add(&b, text);
        free(text);
    }
    j_free(msgs);
    if (n) {
        if (e->buf.len) {
            sb_addch(&b, '\n');
            cur += b.len;
            sb_add(&b, e->buf.s);
        } else cur = b.len;
        ed_set_text(e, b.s);
        e->cur = cur;
        ap->dirty = 1;
    }
    sb_free(&b);
    return n > 0;
}

static void key_up(App *ap, Editor *e) {
    if (!ed_line_up(e) && !take_queued(ap, ap->cur)) ed_history_prev(e);
}

static void key_down(Editor *e) {
    if (!ed_line_down(e)) ed_history_next(e);
}

/* ---- Ctrl+R inline reverse history search ---- */
static void search_refresh(App *ap);   /* defined below */

static void search_all_free(App *ap) {
    for (size_t i = 0; i < ap->search_all_n; i++) free(ap->search_all[i]);
    free(ap->search_all);
    ap->search_all = NULL;
    ap->search_all_n = 0;
}

typedef struct { char *path; time_t mtime; } HistFile;
static int hist_file_cmp(const void *a, const void *b) {
    const HistFile *x = a, *y = b;
    return x->mtime < y->mtime ? -1 : x->mtime > y->mtime ? 1 : 0;
}

/* Loads every persisted project history (oldest file first) for the
 * "everywhere" scope. Built on demand and dropped when search ends, so the
 * scope switch never mutates the editor's own history. */
static void search_all_load(App *ap) {
    search_all_free(ap);
    char *home = fs_home_dir();
    char *dir = path_join(home, ".local/state/fdx");
    size_t nf = 0;
    char **names = fs_list_dir(dir, &nf);
    HistFile *files = NULL;
    size_t nv = 0, cap = 0;
    for (size_t i = 0; i < nf; i++) {
        if (strncmp(names[i], "history-", 8) != 0 || strchr(names[i], '/')) continue;
        char *p = path_join(dir, names[i]);
        struct stat st;
        if (stat(p, &st) == 0) {
            if (nv == cap) { cap = cap ? cap * 2 : 16; files = xrealloc(files, cap * sizeof *files); }
            files[nv].path = p;
            files[nv].mtime = st.st_mtime;
            nv++;
        } else {
            free(p);
        }
    }
    fs_free_list(names, nf);
    free(dir);
    free(home);
    qsort(files, nv, sizeof *files, hist_file_cmp);
    char **all = NULL;
    size_t total = 0, acap = 0;
    for (size_t i = 0; i < nv; i++) {
        size_t n = 0;
        char **ents = ed_history_read(files[i].path, &n);
        for (size_t k = 0; k < n; k++) {
            if (total == acap) { acap = acap ? acap * 2 : 64; all = xrealloc(all, acap * sizeof *all); }
            all[total++] = ents[k];
        }
        free(ents);
        free(files[i].path);
    }
    free(files);
    ap->search_all = all;
    ap->search_all_n = total;
}

/* The entries of the active scope. Borrowed pointers only. */
static void search_scope_entries(App *ap, char ***list, size_t *n) {
    Editor *e = ap->cur ? &ap->cur->ed : NULL;
    *list = NULL;
    *n = 0;
    if (!e) return;
    switch (ap->search_scope) {
        case 1: {   /* session: prompts submitted in this TUI session */
            size_t base = e->hist_base <= e->nh ? e->hist_base : e->nh;
            *list = e->hist + base;
            *n = e->nh - base;
            break;
        }
        case 2:     /* project: the persisted per-project history + session */
            *list = e->hist;
            *n = e->nh;
            break;
        default:    /* everywhere: every persisted project history */
            if (!ap->search_all) search_all_load(ap);
            *list = ap->search_all;
            *n = ap->search_all_n;
            break;
    }
}

static void search_start(App *ap) {
    Editor *e = ap->cur ? &ap->cur->ed : NULL;
    if (!e || e->nh == 0) return;
    ap->search_active = 1;
    sb_clear(&ap->search_query);
    sb_clear(&ap->search_orig);
    sb_addn(&ap->search_orig, e->buf.s, e->buf.len);   /* save pre-search draft */
    ap->search_scope = 0;         /* the reference reopens at "everywhere" */
    ap->search_pos = 0;
    ap->search_found = 0;
    ed_clear(e);
    search_refresh(ap);
}

static void search_stop(App *ap, int accept, int run) {
    Editor *e = ap->cur ? &ap->cur->ed : NULL;
    ap->search_active = 0;
    search_all_free(ap);          /* no scope state survives the search */
    if (!accept && e) ed_set_text(e, ap->search_orig.s);  /* restore original */
    if (accept && run && e) {
        char *text = ed_submit(e);
        if (text && text[0] == '/') app_do_command(ap, text);
        else if (text) { app_send_user_message(ap, ap->cur, text, NULL, 0); }
        free(text);
    }
}

/* Moves to the next older/newer matching entry; keeps the current match
 * when there is none (the reference does not wrap). */
static void search_step_dir(App *ap, int dir) {
    Editor *e = ap->cur ? &ap->cur->ed : NULL;
    if (!e) return;
    char **hist; size_t n;
    search_scope_entries(ap, &hist, &n);
    int idx = ux_hist_search(hist, n, ap->search_pos, ap->search_query.s, dir);
    if (idx < 0) return;
    ap->search_pos = idx;
    ap->search_found = 1;
    ed_set_text(e, hist[idx]);
    e->cur = e->buf.len;
}

/* A changed query always restarts from the newest entry, like the
 * reference's incremental filter (fdx used to continue from the old match). */
static void search_refresh(App *ap) {
    Editor *e = ap->cur ? &ap->cur->ed : NULL;
    if (!e) return;
    char **hist; size_t n;
    search_scope_entries(ap, &hist, &n);
    ap->search_pos = (int)n;
    int idx = ux_hist_search(hist, n, ap->search_pos, ap->search_query.s, -1);
    if (idx < 0) {
        ap->search_found = 0;
        ed_clear(e);
        return;
    }
    ap->search_pos = idx;
    ap->search_found = 1;
    ed_set_text(e, hist[idx]);
    e->cur = e->buf.len;
}

/* Applies a kill/yank command to the search query (the reference edits the
 * query with the same keys). The temporary editor shares the process kill
 * ring, so consecutive kills and Alt+Y keep working across presses. */
static void search_kill(App *ap, void (*op)(Editor *)) {
    Editor t;
    ed_init(&t);
    if (ap->search_query.s) sb_add(&t.buf, ap->search_query.s);
    t.cur = t.buf.len;
    op(&t);
    sb_clear(&ap->search_query);
    sb_add(&ap->search_query, t.buf.s ? t.buf.s : "");
    ed_free(&t);
    search_refresh(ap);
}

/* Insert a bracketed paste into the editor, collapsing large pastes into the
 * attachment chip. Shared by the normal input and open popups. */
static void paste_insert(App *ap, Editor *e, const char *paste, size_t len) {
    if (!paste || !len) return;
    size_t lines = 1;
    for (size_t i = 0; i < len; i++) if (paste[i] == '\n') lines++;
    if (ux_paste_should_collapse(len, lines)) {
        Attachment *at = app_add_attachment(ap, paste);
        char ref[128];
        att_ref(ref, sizeof ref, at);
        ed_insert(e, ref, strlen(ref));
    } else {
        ed_insert(e, paste, len);
    }
}

/* Attach a picture at the cursor. 0 = it cannot be, and the person was told. */
static int attach_image(App *ap, Editor *e, const char *path) {
    char err[400] = "";
    const char *type;
    const char *project = ap->cur ? ap->cur->project : ap->root;
    Config *rules = app_rules_of(ap, project);
    if (perm_path_secret(project, path)) snprintf(err, sizeof err, "it holds keys or passwords");
    else if (perm_read_denied(rules, project, path)) snprintf(err, sizeof err, "a permission rule denies reading it");
    else free(media_load_image(path, &type, err, sizeof err));
    free(rules);
    if (err[0]) {
        char said[600];
        snprintf(said, sizeof said, "%.150s was not attached: %s", path_base(path), err);
        sys_msg_error(ap, said);
        return 0;
    }
    Attachment *at = app_add_image_attachment(ap, path);
    char ref[160];
    att_ref(ref, sizeof ref, at);
    ed_insert(e, ref, strlen(ref));
    if (!config_supports_images(&ap->cfg))
        sys_msg(ap, "Image input is not supported by the current provider; "
                    "it will be sent as a text reference.");
    return 1;
}

/* Ctrl+V: the picture on the clipboard. Programs of the system read it. */
static void paste_clipboard_image(App *ap, Editor *e) {
    static const char SCRIPT[] =
        "umask 077; mkdir -p %s && cd %s || exit 1\n"
        "find . -name 'clipboard-*.png' -mtime +1 -exec rm -f {} + 2>/dev/null\n"
        "if [ \"$(uname)\" = Darwin ]; then\n"
        "  osascript -e 'set d to the clipboard as «class PNGf»' "
        "-e 'set f to open for access POSIX file \"'\"$PWD\"'/%s\" with write permission' "
        "-e 'write d to f' -e 'close access f' >/dev/null 2>&1\n"
        "elif [ -n \"$WAYLAND_DISPLAY\" ]; then\n"
        "  command -v wl-paste >/dev/null || exit 126\n"
        "  wl-paste -t image/png > %s 2>/dev/null\n"
        "elif [ -n \"$DISPLAY\" ]; then\n"
        "  command -v xclip >/dev/null || exit 127\n"
        "  xclip -selection clipboard -t image/png -o > %s 2>/dev/null\n"
        "else exit 125; fi\n"
        "[ -s %s ] || { rm -f %s; exit 124; }\n";
    char *home = fs_home_dir(), *dir = path_join(home, ".local/state/fdx/images");
    char name[64], q[PATH_MAX + 64];
    snprintf(name, sizeof name, "clipboard-%lld.png", (long long)now_ms());
    sh_quote(q, sizeof q, dir);
    char *cmd = xstrdupf(SCRIPT, q, q, name, name, name, name, name);
    int code = -1;
    ToolResult r = tool_run_command("/", cmd, 5, NULL, &code);
    if (r.ok) {
        char *path = path_join(dir, name);
        attach_image(ap, e, path);
        free(path);
    } else {
        sys_msg(ap, code == 126 ? "To paste a picture with Ctrl+V, install wl-clipboard."
                  : code == 127 ? "To paste a picture with Ctrl+V, install xclip."
                  : code == 125 ? "There is no clipboard on this machine. Copy the picture file over and paste its path."
                  : code == 124 ? "There is no picture on the clipboard."
                                : "The clipboard could not be read.");
    }
    tr_free(&r);
    free(cmd);
    free(dir);
    free(home);
}

/* ---- key dispatch ---- */
/* Shift with an arrow means something of its own only in the prompt. */
static void arrow_only(Key *k) {
    if (k->code == K_SHIFTUP) k->code = K_UP;
    else if (k->code == K_SHIFTDOWN) k->code = K_DOWN;
}

/* A list that follows what is typed: the cursor keys belong to the text. */
static int popup_over_prompt(const Popup *p) {
    return p->kind == POPUP_COMMANDS || p->kind == POPUP_FILES || p->kind == POPUP_EMOJI || p->kind == POPUP_SHELL;
}

static void popup_move(App *ap, int by) {
    Popup *p = &ap->popup;
    int to = p->sel + by, last = (int)p->n - 1;
    p->sel = to > last ? last : to;
    if (p->sel < 0) p->sel = 0;
    if (p->kind == POPUP_THEME && p->theme_mode == 1) {
        p->theme_role = p->sel;
        app_build_theme_popup(ap);
    } else if (p->kind == POPUP_THEME && p->theme_mode == 0) {
        int selected_theme = app_selected_theme_index(p);
        if (selected_theme >= 0) ux_theme_set((size_t)selected_theme);
        p->theme_preview = 1;
    }
    if (p->kind == POPUP_PROFILES) app_profiles_update_notice(ap);
    ap->dirty = 1;
}

static void open_subagent_named(App *ap, const char *name);

/* The rows of the subagents below the prompt: down from its last row goes in,
 * then arrows, Enter, x and Esc are theirs. Any other key goes to the prompt. */
static int agent_rows_key(App *ap, const Key *k) {
    UxAgentRow r[FOOT_AGENTS_MAX];
    int done, at = -1;                          /* -1 = main */
    size_t n = app_agent_rows(ap, r, &done);
    if (!ap->foot_on) return 0;
    if (!ui_agent_rows(ap)) {                   /* the count in the mode line */
        char what[96];
        int any = app_background(ap, what, sizeof what) || n;
        if (k->code != K_BTAB && k->code != K_MOUSEMOVE) ap->foot_on = 0;
        if (any && k->code == K_ENTER) { bg_open(ap); return 1; }
        return any && (k->code == K_ESC || k->code == K_UP || k->code == K_DOWN);
    }
    for (size_t i = 0; i < n; i++)
        if (!strcmp(j_as_str(j_obj_get(r[i].a, "name"), ""), ap->foot_agent)) at = (int)i;
    if (!n || (at < 0 && ap->foot_agent[0])) { ap->foot_on = 0; return 0; }     /* it has ended */
    int up = k->code == K_UP || k->code == CTRL_KEY('p'), down = k->code == K_DOWN || k->code == CTRL_KEY('n');
    if (up || down) {
        if (up && at < 0) { ap->foot_on = 0; return 1; }
        at += down ? 1 : -1;
        if (at >= (int)n) at = (int)n - 1;
        snprintf(ap->foot_agent, sizeof ap->foot_agent, "%s", at < 0 ? "" : j_as_str(j_obj_get(r[at].a, "name"), ""));
        return 1;
    }
    if (k->code == K_ESC) { ap->foot_on = 0; return 1; }
    if (k->code == K_ENTER) {
        ap->foot_on = 0;
        if (at < 0) return 1;
        j_free(ap->team);
        ap->team = tui_team_fetch(ap->cur);
        team_refresh_view(ap);
        ap->team_note[0] = 0;
        ap->subagent_note[0] = 0;
        open_subagent_named(ap, ap->foot_agent);
        if (ap->state == ST_SUBAGENT) ap->from_prompt = 1;
        else toast(ap, UX_TOAST_ERROR, "Its transcript could not be opened.");
        return 1;
    }
    if (k->code == K_CHAR && k->cp == 'x' && at >= 0) {
        char *gone = ap->cur->agents_gone;
        size_t len = strlen(gone), room = sizeof ap->cur->agents_gone;
        if (!r[at].over) {
            if (tui_team_op(ap->cur, "agent.stop", ap->foot_agent) != 0)
                toast(ap, UX_TOAST_ERROR, "The subagent could not be stopped.");
        } else if (len + strlen(ap->foot_agent) + 3 < room) {
            snprintf(gone + len, room - len, "\n%s\n", ap->foot_agent);
            ap->foot_on = 0;
        }
        return 1;
    }
    if (k->code != K_BTAB && k->code != K_MOUSEMOVE) ap->foot_on = 0;
    return 0;
}

static void dispatch_conversation(App *ap, Key *k) {
    if (!ap->cur) { ap->state = ST_AGENTS_HUB; return; }
    if (ap->popup.kind == POPUP_NONE && !ap->search_active && agent_rows_key(ap, k)) { ap->dirty = 1; return; }
    if (ap->popup.kind != POPUP_NONE || ap->search_active) arrow_only(k);
    Editor *e = &ap->cur->ed;
    int W = term_w();
    int rows = ui_input_rows(ap);
    TuiSession *t = ap->cur;

    /* the double-Esc arm only lives until the next key (the hint in the
     * footer is shown while it is armed) */
    if (k->code != K_ESC) ap->esc_arm = 0;
    int panel = ap->help_panel;             /* any key closes it; Esc does nothing else */
    ap->help_panel = 0;
    if (panel && k->code == K_ESC) return;
    /* Likewise a double-press confirmation (Ctrl+C ends, Ctrl+D detaches)
     * only counts while it is the very next key: typing or pasting between
     * the two presses withdraws it. */
    if (k->code != CTRL_KEY('c')) ap->ctrlc_stage = 0;
    if (k->code != CTRL_KEY('d')) ap->last_ctrld_ms = 0;

    /* empty prompt: arrow keys navigate instead of editing (Claude: ← for
     * agents; fdx also accepts →) */
    if (!ap->search_active && ap->popup.kind == POPUP_NONE && e->buf.len == 0 &&
        (k->code == K_LEFT || k->code == K_RIGHT)) {
        /* Not by one press too many: after a deletion that emptied the prompt
         * or a walk through the history it takes a second one, a second later. */
        int64_t now = now_ms();
        if (!ap->left_arm_ms && now - ap->prompt_emptied_ms < 2000) {
            ap->left_arm_ms = now;
            toast(ap, UX_TOAST_TURN_DONE, k->code == K_LEFT ? "Press ← again to open agents" : "Press → again to open agents");
            return;
        }
        if (ap->left_arm_ms && now - ap->left_arm_ms < 1000) return;
        ap->left_arm_ms = 0;
        send_to_background(ap);
        if (ap->hub_details) hub_fetch_agents(ap);
        return;
    }
    ap->left_arm_ms = 0;

    /* Ctrl+R search mode swallows keys until accept/cancel */
    if (ap->search_active) {
        switch (k->code) {
            case K_PASTE: {
                /* the reference routes a paste into the search query */
                size_t len = 0;
                const char *paste = term_paste(&len);
                if (paste && len) {
                    sb_addn(&ap->search_query, paste, len);
                    search_refresh(ap);   /* query changed: restart from the newest entry */
                }
                return;
            }
            case K_CHAR: {
                char tmp[8]; int tl = 0;
                uint32_t cp = k->cp;
                if (cp < 0x80) tmp[tl++] = (char)cp;
                else if (cp < 0x800) { tmp[tl++] = (char)(0xC0 | (cp >> 6)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                else if (cp < 0x10000) { tmp[tl++] = (char)(0xE0 | (cp >> 12)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                else { tmp[tl++] = (char)(0xF0 | (cp >> 18)); tmp[tl++] = (char)(0x80 | ((cp >> 12) & 0x3F)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                sb_addn(&ap->search_query, tmp, tl ? tl : 1);
                search_refresh(ap);
                return;
            }
            case K_BSP:
                if (ap->search_query.len) {
                    ap->search_query.len--;
                    ap->search_query.s[ap->search_query.len] = 0;
                    search_refresh(ap);
                }
                return;
            case CTRL_KEY('r'): search_step_dir(ap, -1); return;
            case K_UP: search_step_dir(ap, -1); return;
            case K_DOWN: search_step_dir(ap, 1); return;
            case CTRL_KEY('s'):
                ap->search_scope = ux_hist_scope_next(ap->search_scope);
                search_refresh(ap);
                return;
            case CTRL_KEY('w'): search_kill(ap, ed_kill_word); return;
            case CTRL_KEY('u'): search_kill(ap, ed_kill_home); return;
            case CTRL_KEY('k'): search_kill(ap, ed_kill_end); return;
            case CTRL_KEY('y'): search_kill(ap, ed_yank); return;
            case K_ALT:
                if (k->cp == 'y') search_kill(ap, ed_yank_pop);
                return;
            case K_TAB: search_stop(ap, 1, 0); return;
            case K_ESC: search_stop(ap, 0, 0); return;
            case CTRL_KEY('c'): search_stop(ap, 0, 0); return;
            case K_ENTER: search_stop(ap, 1, 0); return;   /* use, do not run */
            default: return;
        }
    }

    if (ap->popup.kind != POPUP_NONE) {
        if (ap->popup.kind == POPUP_SETTINGS && ap->popup.confirm_leave &&
            k->code != K_ESC && k->code != K_ENTER) {
            ap->popup.confirm_leave = 0;
            app_settings_update_notice(ap);
        }
        switch (k->code) {
            case K_UP:
                popup_move(ap, -1);
                return;
            case K_DOWN:
                popup_move(ap, 1);
                return;
            case K_PGUP: case K_PGDN: case K_HOME: case K_END: {
                if (popup_over_prompt(&ap->popup)) break;       /* the text is what they move in */
                int page = popup_is_text(&ap->popup) ? 15 : 8;
                popup_move(ap, k->code == K_PGUP ? -page : k->code == K_PGDN ? page
                             : k->code == K_HOME ? -(int)ap->popup.n : (int)ap->popup.n);
                return;
            }
            case K_LEFT:
                if ((ap->popup.kind == POPUP_AUTOCOMPACT || ap->popup.kind == POPUP_EFFORT) && ap->popup.sel > 0) { ap->popup.sel--; ap->dirty = 1; return; }
                if (ap->popup.kind == POPUP_MODEL && ap->cur) { app_step_effort(ap, -1); model_popup_effort(ap); return; }
                if (ap->popup.kind == POPUP_SETTINGS) { app_settings_adjust(ap, -1); return; }
                if (ap->popup.kind == POPUP_MEMORY && ap->popup.sel == 0) { app_accept_memory(ap); return; }
                if (ap->popup.kind == POPUP_THEME && ap->popup.theme_mode == 1) {
                    int role = ap->popup.theme_role;
                    ap->popup.theme_slots[role] = (ap->popup.theme_slots[role] + 7) % 8;
                    app_build_theme_popup(ap);
                    return;
                }
                break;
            case K_RIGHT:
                if ((ap->popup.kind == POPUP_AUTOCOMPACT || ap->popup.kind == POPUP_EFFORT) && ap->popup.sel < (int)ap->popup.n - 1) { ap->popup.sel++; ap->dirty = 1; return; }
                if (ap->popup.kind == POPUP_MODEL && ap->cur) { app_step_effort(ap, 1); model_popup_effort(ap); return; }
                if (ap->popup.kind == POPUP_SETTINGS) { app_settings_adjust(ap, 1); return; }
                if (ap->popup.kind == POPUP_MEMORY && ap->popup.sel == 0) { app_accept_memory(ap); return; }
                if (ap->popup.kind == POPUP_THEME && ap->popup.theme_mode == 1) {
                    int role = ap->popup.theme_role;
                    ap->popup.theme_slots[role] = (ap->popup.theme_slots[role] + 1) % 8;
                    app_build_theme_popup(ap);
                    return;
                }
                break;
            case K_ENTER:
                if (popup_is_text(&ap->popup)) { app_popup_close(ap); return; }
                if (ap->popup.kind == POPUP_THEME) {
                    if (ap->popup.theme_mode == 1) {
                        int role = ap->popup.theme_role;
                        ap->popup.theme_slots[role] = (ap->popup.theme_slots[role] + 1) % 8;
                        app_build_theme_popup(ap);
                        return;
                    }
                    if (ap->popup.theme_mode == 2) { app_theme_commit_rename(ap); return; }
                    if (ap->popup.theme_mode == 3) { app_theme_commit_delete(ap); return; }
                }
                if (ap->popup.kind == POPUP_PROFILES) { app_profiles_enter(ap); return; }
                if (ap->popup.kind == POPUP_SETTINGS && ap->popup.confirm_leave) {
                    app_popup_close(ap);
                    return;
                }
                if (ap->popup.kind == POPUP_COMMANDS && ap->popup.n == 0) {
                    app_popup_close(ap);
                    break;                      /* submit the text as typed */
                }
                if (ap->popup.kind == POPUP_COMMANDS && popup_command_done(ap)) {
                    app_popup_close(ap);
                    break;                      /* exact command: run it */
                }
                if (ap->popup.kind == POPUP_FILES && popup_mention_done(ap)) {
                    app_popup_close(ap);
                    break;                      /* submit below */
                }
                /* fall through */
            case K_TAB: app_popup_accept(ap); return;
            case CTRL_KEY('t'):
                if (ap->popup.kind != POPUP_THEME) break;
                app_toggle_syntax(ap);
                return;
            case K_ESC:
                if (ap->popup.kind == POPUP_THEME && ap->popup.theme_mode == 0 &&
                    (ap->popup.theme_searching || ap->popup.theme_query[0])) {
                    ap->popup.theme_searching = 0;
                    ap->popup.theme_query[0] = 0;
                    ap->popup.sel = 0;
                    app_build_theme_popup(ap);
                    return;
                }
                if (ap->popup.kind == POPUP_THEME && ap->popup.theme_mode != 0) {
                    ap->popup.theme_mode = 0;
                    ux_theme_preview_end();
                    app_build_theme_popup(ap);
                    return;
                }
                if (ap->popup.kind == POPUP_PROFILES) {
                    Popup *p = &ap->popup;
                    if (p->profile_mode != 0) {
                        p->profile_mode = 0;
                        p->profile_input[0] = 0;
                        app_profiles_update_notice(ap);
                    } else if (p->profile_searching || p->profile_query[0]) {
                        p->profile_searching = 0;
                        p->profile_query[0] = 0;
                        app_build_profiles_popup(ap);
                    } else {
                        app_popup_close(ap);
                    }
                    return;
                }
                if (ap->popup.kind == POPUP_SETTINGS) {
                    Popup *p = &ap->popup;
                    if (p->confirm_leave) {
                        p->confirm_leave = 0;
                        app_settings_update_notice(ap);
                        return;
                    }
                    if (p->searching || p->query[0]) {
                        p->searching = 0;
                        p->query[0] = 0;
                        app_build_settings_popup(ap);
                        return;
                    }
                    if (app_settings_changed_count(ap) > 0) {
                        p->confirm_leave = 1;
                        app_settings_update_notice(ap);
                        return;
                    }
                }
                if (ap->popup.kind == POPUP_MODEL && ap->cur && !ap->hub_model_pick)
                    sys_msg(ap, xstrdupf("Kept model as %s/%s", ap->cfg.provider, ap->cfg.default_model));
                app_popup_close(ap);
                return;
            case K_PASTE: {
                /* paste feeds the open menu instead of being dropped */
                size_t len = 0;
                const char *paste = term_paste(&len);
                paste_insert(ap, e, paste, len);
                popup_after_edit(ap);
                return;
            }
            case CTRL_KEY('s'):
                if (ap->popup.kind == POPUP_MODEL) app_accept_model_popup(ap, 1);
                return;
            case CTRL_KEY('w'): ed_kill_word(e); popup_after_edit(ap); return;
            case CTRL_KEY('u'): ed_kill_home(e); popup_after_edit(ap); return;
            case CTRL_KEY('k'): ed_kill_end(e); popup_after_edit(ap); return;
            case CTRL_KEY('y'): ed_yank(e); popup_after_edit(ap); return;
            case K_ALT:
                if (k->cp == 'y') { ed_yank_pop(e); popup_after_edit(ap); }
                return;
            case K_CHAR: {
                if (ap->popup.kind == POPUP_COPY || ap->popup.kind == POPUP_EXPORT) {
                    if (k->cp == 'w') app_accept_text(ap, 1);
                    return;
                }
                if (ap->popup.kind == POPUP_EFFORT) {
                    if (k->cp == 's') app_accept_effort(ap, 1);
                    return;
                }
                if (ap->popup.kind == POPUP_MODEL) {        /* a dialog: nothing is typed into the prompt */
                    if (k->cp == 's') app_accept_model_popup(ap, 1);
                    else if (k->cp >= '1' && k->cp <= '9' && k->cp - '0' <= ap->popup.n) {
                        ap->popup.sel = (int)(k->cp - '1');
                        ap->dirty = 1;
                    }
                    return;
                }
                if (ap->popup.kind == POPUP_THEME) {
                    Popup *p = &ap->popup;
                    if (p->theme_mode == 1) {
                        if (k->cp == 's') app_theme_save_edit(ap);
                    } else if (p->theme_mode == 2) {
                        if (k->cp >= 32 && k->cp < 127 && strlen(p->theme_name) + 1 < sizeof p->theme_name) {
                            size_t len = strlen(p->theme_name);
                            p->theme_name[len] = (char)k->cp;
                            p->theme_name[len + 1] = 0;
                            app_build_theme_popup(ap);
                        }
                    } else if (p->theme_mode == 0) {
                        if (p->theme_searching) {
                            if (k->cp >= 32 && k->cp < 127 && strlen(p->theme_query) + 1 < sizeof p->theme_query) {
                                size_t len = strlen(p->theme_query);
                                p->theme_query[len] = (char)k->cp;
                                p->theme_query[len + 1] = 0;
                                p->sel = 0;
                                app_build_theme_popup(ap);
                            }
                        } else if (k->cp == '/') {
                            p->theme_searching = 1;
                            app_theme_update_notice(ap);
                        } else if (k->cp == 'f') {
                            p->theme_category = (p->theme_category + 1) % UX_THEME_CATEGORY_COUNT;
                            p->sel = 0;
                            app_build_theme_popup(ap);
                        } else if (k->cp == '*') {
                            int selected_theme = app_selected_theme_index(p);
                            if (selected_theme >= 0) {
                                app_theme_favorite_toggle(p, ux_theme_name((size_t)selected_theme));
                                app_theme_sync_marks(ap);
                                app_build_theme_popup(ap);
                            }
                        } else if (k->cp == 'l') {
                            int selected_theme = app_selected_theme_index(p);
                            if (selected_theme < 0) return;
                            if (!ap->root || !ap->root[0]) {
                                sys_msg_error(ap, "No project directory: cannot write a project-local override.");
                                return;
                            }
                            char path[1024];
                            perm_scope_path(ap, "local", path, sizeof path);
                            const char *name = ux_theme_name((size_t)selected_theme);
                            if (config_theme_save(path, name) == 0) {
                                snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%s", name);
                                ap->cfg.theme_source = PERM_SRC_LOCAL;
                                ux_theme_set((size_t)selected_theme);
                                app_broadcast_theme(ap, name);
                                sys_msg(ap, xstrdupf("Project-local theme set to '%s'.", name));
                            } else {
                                sys_msg_error(ap, "Could not write the project-local settings file.");
                            }
                        } else if (k->cp == 'u') {
                            if (!ap->root || !ap->root[0]) {
                                sys_msg_error(ap, "No project directory: nothing to reset.");
                                return;
                            }
                            char path[1024];
                            perm_scope_path(ap, "local", path, sizeof path);
                            (void)config_theme_clear(path);
                            config_load_settings(&ap->cfg, ap->root, app_project_level(ap));
                            app_theme_register_custom(ap);
                            app_broadcast_theme(ap, ap->cfg.theme);
                            app_build_theme_popup(ap);
                            sys_msg(ap, xstrdupf("Project-local theme override cleared; scope is now %s.",
                                                 config_theme_scope_label(&ap->cfg)));
                        } else if (p->n > 0) {
                            int selected_theme = app_selected_theme_index(p);
                            if (selected_theme < 0) return;
                            const char *name = ux_theme_name((size_t)selected_theme);
                            int slots[UXC_SLOT_COUNT];
                            if (k->cp == 'n') {
                                (void)ux_theme_slots(ux_theme_get(), slots);
                                char unique[32];
                                app_theme_unique_name("custom", unique, sizeof unique);
                                app_theme_begin_edit(ap, unique, slots, "");
                            } else if (k->cp == 'c') {
                                (void)ux_theme_slots((size_t)selected_theme, slots);
                                char base[32], unique[32];
                                snprintf(base, sizeof base, "%s-copy", name);
                                app_theme_unique_name(base, unique, sizeof unique);
                                app_theme_begin_edit(ap, unique, slots, "");
                            } else if (k->cp == 'e' && ux_theme_is_custom((size_t)selected_theme)) {
                                (void)ux_theme_slots((size_t)selected_theme, slots);
                                app_theme_begin_edit(ap, name, slots, name);
                            } else if (k->cp == 'r' && ux_theme_is_custom((size_t)selected_theme)) {
                                p->theme_mode = 2;
                                snprintf(p->theme_original, sizeof p->theme_original, "%s", name);
                                snprintf(p->theme_name, sizeof p->theme_name, "%s", name);
                                app_build_theme_popup(ap);
                            } else if (k->cp == 'd' && ux_theme_is_custom((size_t)selected_theme)) {
                                p->theme_mode = 3;
                                snprintf(p->theme_original, sizeof p->theme_original, "%s", name);
                                app_build_theme_popup(ap);
                            }
                        }
                    }
                    return;
                }
                if (ap->popup.kind == POPUP_PROFILES) {
                    Popup *p = &ap->popup;
                    if (p->profile_mode == 1 || p->profile_mode == 2) {
                        if (k->cp >= 32 && k->cp < 127 && strlen(p->profile_input) + 1 < sizeof p->profile_input) {
                            size_t len = strlen(p->profile_input);
                            p->profile_input[len] = (char)k->cp;
                            p->profile_input[len + 1] = 0;
                            app_profiles_update_notice(ap);
                        }
                    } else if (p->profile_searching) {
                        if (k->cp >= 32 && k->cp < 127 && strlen(p->profile_query) + 1 < sizeof p->profile_query) {
                            size_t len = strlen(p->profile_query);
                            p->profile_query[len] = (char)k->cp;
                            p->profile_query[len + 1] = 0;
                            app_build_profiles_popup(ap);
                        }
                    } else if (k->cp == '/') {
                        p->profile_searching = 1;
                        app_profiles_update_notice(ap);
                    } else if (k->cp == 's') {
                        p->profile_mode = 1;
                        p->profile_input[0] = 0;
                        app_profiles_update_notice(ap);
                    } else if ((k->cp == 'n' || k->cp == 'd' || k->cp == 'a') && p->n > 0) {
                        snprintf(p->profile_pending, sizeof p->profile_pending, "%s", p->items[p->sel]);
                        if (k->cp == 'n') {
                            p->profile_mode = 2;
                            snprintf(p->profile_input, sizeof p->profile_input, "%s", p->profile_pending);
                            app_profiles_update_notice(ap);
                        } else if (k->cp == 'd') {
                            p->profile_mode = 3;
                            app_profiles_update_notice(ap);
                        } else {
                            app_profiles_enter(ap);
                        }
                    }
                    return;
                }
                if (ap->popup.kind == POPUP_SETTINGS) {
                    Popup *p = &ap->popup;
                    if (p->searching) {
                        if (k->cp >= 32 && k->cp < 127 && strlen(p->query) + 1 < sizeof p->query) {
                            size_t len = strlen(p->query);
                            p->query[len] = (char)k->cp;
                            p->query[len + 1] = 0;
                            app_build_settings_popup(ap);
                        }
                    } else if (k->cp == '/') {
                        p->searching = 1;
                        app_settings_update_notice(ap);
                    } else if (k->cp == ' ') app_settings_adjust(ap, 1);
                    else if (k->cp == 'r') app_settings_reset(ap, 0);
                    else if (k->cp == 'R') app_settings_reset(ap, 1);
                    else if (k->cp == 'p') app_open_profiles_popup(ap);
                    else if (k->cp == '?') ux_settings_key_help(p->notice, sizeof p->notice);
                    return;
                }
                char tmp[8]; int tl = 0;
                uint32_t cp = k->cp;
                if (cp < 0x80) tmp[tl++] = (char)cp;
                else if (cp < 0x800) { tmp[tl++] = (char)(0xC0 | (cp >> 6)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                else if (cp < 0x10000) { tmp[tl++] = (char)(0xE0 | (cp >> 12)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                else { tmp[tl++] = (char)(0xF0 | (cp >> 18)); tmp[tl++] = (char)(0x80 | ((cp >> 12) & 0x3F)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                ed_insert(e, tmp, tl ? tl : 1);
                popup_after_edit(ap);
                return;
            }
            case K_BSP:
                if (ap->popup.kind == POPUP_THEME && ap->popup.theme_mode == 0 &&
                    ap->popup.theme_searching) {
                    size_t len = strlen(ap->popup.theme_query);
                    if (len > 0) ap->popup.theme_query[len - 1] = 0;
                    ap->popup.sel = 0;
                    app_build_theme_popup(ap);
                    return;
                }
                if (ap->popup.kind == POPUP_THEME && ap->popup.theme_mode == 2) {
                    size_t len = strlen(ap->popup.theme_name);
                    if (len > 0) ap->popup.theme_name[len - 1] = 0;
                    app_build_theme_popup(ap);
                    return;
                }
                if (ap->popup.kind == POPUP_PROFILES) {
                    Popup *p = &ap->popup;
                    char *field = (p->profile_mode == 1 || p->profile_mode == 2)
                                      ? p->profile_input
                                      : p->profile_searching ? p->profile_query : NULL;
                    if (field && field[0]) {
                        field[strlen(field) - 1] = 0;
                        if (field == p->profile_query) app_build_profiles_popup(ap);
                        else app_profiles_update_notice(ap);
                    }
                    return;
                }
                if (ap->popup.kind == POPUP_SETTINGS) {
                    Popup *p = &ap->popup;
                    if (p->searching && p->query[0]) {
                        p->query[strlen(p->query) - 1] = 0;
                        app_build_settings_popup(ap);
                    }
                    return;
                }
                ed_backspace(e);
                if (e->cur <= ap->popup.token_start) { app_popup_close(ap); return; }
                popup_after_edit(ap);
                return;
            default:
                if (ap->popup.kind != POPUP_FILES) return;
                app_popup_close(ap);            /* paste, cursor keys, Ctrl+U ... */
                break;
        }
    }

    if (e->vim && ed_vim_key(e, k->code, k->cp)) {
        ap->dirty = 1;
        return;
    }

    switch (k->code) {
        case K_PGUP: case K_PGDN: {             /* half of what is shown, cp: all of it */
            int by = (term_h() - rows - ui_agent_rows(ap) - 4) / (k->cp ? 1 : 2);
            if (by < 1) by = 1;
            ap->cur->conv.scroll_off += k->code == K_PGUP ? by : -by;
            if (ap->cur->conv.scroll_off < 0) ap->cur->conv.scroll_off = 0;
            return;
        }
        case K_HOME: ap->cur->conv.scroll_off = 1000000; return;
        case K_END: ap->cur->conv.scroll_off = 0; return;
        case CTRL_KEY('o'):
            ap->state = ST_TRANSCRIPT;
            ap->transcript_off = 0;
            ap->transcript_help = 0;
            ap->dirty = 1;
            return;
        case CTRL_KEY('r'): search_start(ap); return;
        case CTRL_KEY('t'):
            tasks_view(ap, !ap->tasks_open);
            ap->dirty = 1;
            return;
        case CTRL_KEY('l'): term_clear_screen(); return;
        case CTRL_KEY('s'):
            /* stash/restore prompt */
            if (e->buf.len) {
                sb_clear(&ap->stash);
                sb_addn(&ap->stash, e->buf.s, e->buf.len);
                ed_clear(e);
                sys_msg(ap, "Prompt stashed (Ctrl+S restores).");
            } else if (ap->stash.len) {
                ed_set_text(e, ap->stash.s);
                sb_clear(&ap->stash);
            }
            return;
        case CTRL_KEY('c'):
            /* 3-stage: interrupt -> clear input -> exit (Claude Code) */
            if (t->status == AG_WORKING || t->status == AG_WAITING) {
                tui_interrupt(t);
                t->appr_pending = 0;
                sys_msg(ap, "Interrupt sent — stopping the agent.");
                ap->ctrlc_stage = 0;
            } else if (e->buf.len) {
                ed_clear(e);
                ap->last_ctrlc_ms = now_ms();
                ap->ctrlc_stage = 1;
                sys_msg(ap, "Press Ctrl+C again to end this session (Ctrl+D detaches instead).");
            } else if (ap->ctrlc_stage == 1 && now_ms() - ap->last_ctrlc_ms < 2000) {
                app_end_current_session(ap);
            } else {
                ap->last_ctrlc_ms = now_ms();
                ap->ctrlc_stage = 1;
                sys_msg(ap, "Press Ctrl+C again to end this session (Ctrl+D detaches instead).");
            }
            return;
        case CTRL_KEY('d'):
            if (e->buf.len) { ed_delete(e); return; }        /* fwd delete with text */
            if (ap->last_ctrld_ms && now_ms() - ap->last_ctrld_ms < 800)
                ap->state = ST_EXIT;              /* detach: the session keeps running */
            else
                sys_msg(ap, "Press Ctrl+D again to detach (the session keeps running).");
            ap->last_ctrld_ms = now_ms();
            return;
        case CTRL_KEY('u'): ed_kill_home(e); return;
        case CTRL_KEY('k'): ed_kill_end(e); return;
        case CTRL_KEY('w'): ed_kill_word(e); return;
        case CTRL_KEY('y'): ed_yank(e); return;
        case CTRL_KEY('_'): ed_undo(e); return;
        case CTRL_KEY('v'): paste_clipboard_image(ap, e); return;
        case K_ALT:
            if (k->cp == 'b') ed_word_left(e);
            else if (k->cp == 'f') ed_word_right(e);
            else if (k->cp == 'd') ed_kill_word_end(e);
            else if (k->cp == 'y') ed_yank_pop(e);
            else if (k->cp == 'p') app_build_model_popup(ap);
            else if (k->cp == 't') app_toggle_thinking(ap);
            return;
        case K_SHIFTUP: app_step_effort(ap, 1); return;
        case K_SHIFTDOWN: app_step_effort(ap, -1); return;
        case CTRL_KEY('a'): ed_home(e); return;
        case CTRL_KEY('e'): ed_end(e); return;
        case K_CTRLJ: ed_insert(e, "\n", 1); return;
        case K_ALTENTER: ed_insert(e, "\n", 1); return;
        case K_ESC:
            /* in shell mode Esc leaves the mode and restores agent input */
            if (ed_shell_mode(e)) { ed_shell_leave(e); ap->esc_arm = 0; return; }
            /* Esc: interrupt work; Esc Esc: clear draft (saved to history) */
            if (ap->toasts.n > 0 && t->status != AG_WORKING &&
                t->status != AG_WAITING && !e->buf.len) {
                if (ux_toast_dismiss_top(&ap->toasts)) ap->dirty = 1;
                ap->esc_arm = 0;
                return;
            }
            if (t->status == AG_WORKING || t->status == AG_WAITING) {
                tui_interrupt(t);          /* the session puts the mark */
                ap->esc_arm = 0;
            } else if (e->buf.len && ap->esc_arm && now_ms() - ap->esc_arm_ms < 800) {
                char *draft = xstrndup(e->buf.s, e->buf.len);
                ed_clear(e);
                /* push draft into history so Up recalls it */
                if (e->nh == e->hcap) { e->hcap = e->hcap ? e->hcap * 2 : 16; e->hist = xrealloc(e->hist, e->hcap * sizeof *e->hist); }
                e->hist[e->nh++] = draft;
                ap->esc_arm = 0;
            } else if (!e->buf.len && ap->esc_arm && now_ms() - ap->esc_arm_ms < 800) {
                /* fast double Esc on empty input opens Rewind (Claude Code) */
                ap->esc_arm = 0;
                app_open_rewind(ap);
            } else if (e->buf.len) {
                ap->esc_arm = 1;
                ap->esc_arm_ms = now_ms();
            } else if (!stop_wakeup(ap)) {
                ap->esc_arm = 1;             /* second Esc opens Rewind */
                ap->esc_arm_ms = now_ms();
            }
            return;
        case K_ENTER: if (ed_backslash_newline(e)) return; submit_input(ap); return;
        case K_UP: key_up(ap, e); return;
        case K_DOWN: {
            UxAgentRow r[FOOT_AGENTS_MAX];
            size_t was = e->cur;
            int done, last = !e->browsing;
            key_down(e);
            char what[96];
            if (last && was == e->cur && (app_agent_rows(ap, r, &done) || app_background(ap, what, sizeof what))) {
                ap->foot_on = 1;
                snprintf(ap->foot_agent, sizeof ap->foot_agent, "%s",
                         ui_agent_rows(ap) ? j_as_str(j_obj_get(r[0].a, "name"), "") : "");
            }
            return;
        }
        case CTRL_KEY('p'): key_up(ap, e); return;
        case CTRL_KEY('n'): key_down(e); return;
        case K_BSP:
            /* Backspace on the bare `!` prefix leaves shell mode */
            if (ed_shell_mode(e) && e->buf.len == 1 && e->cur > 0) {
                ed_clear(e);
                ap->esc_arm = 0;
                return;
            }
            ed_backspace(e); popup_reopen_command(ap, e); return;
        case K_DEL: ed_delete(e); return;
        case K_LEFT: ed_left(e); return;
        case K_RIGHT: ed_right(e); return;
        case K_TAB:
            if (ed_shell_mode(e)) { app_build_shell_popup(ap, e); return; }
            /* mid-prompt bare '/'+Tab lists every command (CC) */
            if (e->buf.len == 1 && e->buf.s[0] == '/') {
                size_t ts = ed_token_start(e);
                app_build_command_popup(ap);
                ap->popup.token_start = ts;
                return;
            }
            return;
        case K_PASTE: {
            size_t len = 0;
            const char *paste = term_paste(&len);
            if (paste && len) {
                char imgpath[1024];
                if (!ed_shell_mode(e) && ux_image_path(paste, imgpath, sizeof imgpath) && fs_exists(imgpath) &&
                    attach_image(ap, e, imgpath)) return;
                paste_insert(ap, e, paste, len);
            }
            return;
        }
        case K_CHAR: {
            if (k->cp == '/' && e->buf.len == 0) {
                ed_insert_cp(e, k->cp);
                size_t ts = ed_token_start(e);
                app_build_command_popup(ap);
                ap->popup.token_start = ts;
                app_popup_filter(ap);
                return;
            }
            if (k->cp == ':' &&
                (e->cur == 0 || strchr(" \t\n", e->buf.s[e->cur - 1]))) {
                size_t ts = e->cur;
                ed_insert_cp(e, k->cp);
                app_build_emoji_popup(ap);
                ap->popup.token_start = ts;
                app_popup_filter(ap);
                return;
            }
            if (k->cp == '@') {
                size_t ts = ed_token_start(e);
                if (ts == e->cur) {
                    ed_insert_cp(e, k->cp);
                    app_build_files_popup(ap);
                    ap->popup.token_start = ts;
                    app_popup_filter(ap);
                    return;
                }
            }
            if (k->cp == '?' && e->buf.len == 0) {
                ap->help_panel = !panel;
                return;
            }
            if (k->cp == '!' && e->buf.len == 0) {
                ed_insert_cp(e, k->cp);   /* shell-mode prefix; submit handles it */
                return;
            }
            if (k->cp == '#' && e->buf.len == 0) {
                ed_insert_cp(e, k->cp);   /* note-mode prefix */
                return;
            }
            ed_insert_cp(e, k->cp);
            return;
        }
        default: return;
    }
    (void)W;
    (void)rows;
}

/* ---- background session creation (PRD 6.2: the TUI stays responsive) ---- */

static void *create_thread_main(void *arg) {
    App *ap = arg;
    char id[9] = "";
    pthread_mutex_lock(&ap->smgr_mx);
    smgr_adopt(&ap->smgr);     /* the session limit counts what is live now */
    int rc;
    if (ap->create_resume_id[0])
        rc = smgr_resume(&ap->smgr, ap->create_project, ap->create_resume_id, id);
    else if (ap->start_id)
        rc = smgr_start_id(&ap->smgr, ap->root, ap->create_task, ap->start_id, id);
    else
        rc = smgr_create(&ap->smgr, ap->copy.kind == COPY_CLEAR ? ap->create_project : ap->root,
                         ap->create_task, id);
    pthread_mutex_unlock(&ap->smgr_mx);
    snprintf(ap->create_id, sizeof ap->create_id, "%s", id);
    if (rc != 0) {
        if (rc == SMGR_ERR_LIMIT)
            snprintf(ap->create_err, sizeof ap->create_err,
                     "Session limit reached — stop one first (agents view: ctrl+x twice).");
        else
            snprintf(ap->create_err, sizeof ap->create_err, "%s", smgr_strerror(rc));
    }
    ap->create_done = 1;
    ev_post(EV_SESS_CREATED, 0);
    return NULL;
}

static void start_session_create(App *ap, const char *task) {
    if (ap->pending_create) return;
    ap->pending_create = 1;
    ap->create_done = 0;
    ap->create_id[0] = 0;
    ap->create_err[0] = 0;
    ap->create_resume_id[0] = 0;
    free(ap->create_task);
    ap->create_task = task && *task ? xstrdup(task) : NULL;
    if (pthread_create(&ap->create_thread, NULL, create_thread_main, ap) != 0) {
        create_thread_main(ap);   /* fallback: run inline */
        ap->pending_create = 0;
    }
}

/* reopen a persisted conversation (or attach when it is already live) */
static void start_session_resume(App *ap, const char *project, const char *id) {
    if (ap->pending_create) return;
    ap->pending_create = 1;
    ap->create_done = 0;
    ap->create_id[0] = 0;
    ap->create_err[0] = 0;
    free(ap->create_task);
    ap->create_task = NULL;
    snprintf(ap->create_project, sizeof ap->create_project, "%s", project);
    snprintf(ap->create_resume_id, sizeof ap->create_resume_id, "%s", id);
    if (pthread_create(&ap->create_thread, NULL, create_thread_main, ap) != 0) {
        create_thread_main(ap);
        ap->pending_create = 0;
    }
}

/* A prompt sent to a session whose process had ended: the session is back, so
 * send it, unless the person changed it meanwhile. */
static void resend_waiting(App *ap, TuiSession *t) {
    if (!ap->resend) return;
    if (ap->cur == t && t->attached && t->ed.buf.s && !strcmp(t->ed.buf.s, ap->resend))
        submit_input(ap);
    free(ap->resend);
    ap->resend = NULL;
}

static void apply_start_name(App *ap) {
    if (ap->start_name && ap->cur && rename_session(ap, ap->cur, ap->start_name) != 0)
        sys_msg_error(ap, "Could not name the session.");
    ap->start_name = NULL;
}

/* Open the session that was started here. What was typed meanwhile goes on in
 * there; while it cannot be opened, it stays in the hub's prompt. */
static int open_started(App *ap, TuiSession *t) {
    int composing = ap->state == ST_NEW_AGENT && ap->new_ed.buf.len > 0;
    /* it runs already: on a busy machine the first try can be too early */
    if (attach_and_open(ap, t) != 0 && attach_and_open(ap, t) != 0) {
        snprintf(ap->unopened, sizeof ap->unopened, "%s", t->id);
        t->responds = 1;      /* it works on its task: not to be started again for this;
                               * the sweeper finds out when it really hangs or ended */
        toast(ap, UX_TOAST_ERROR, ap->hub_note);
        return 0;
    }
    ap->hub_note[0] = 0;
    ap->hub_note_err = 0;
    apply_start_name(ap);
    if (composing && !t->ed.buf.len) {
        char *typed = xstrdup(ap->new_ed.buf.s);
        size_t cur = ap->new_ed.cur;
        ed_set_text(&t->ed, typed);
        t->ed.cur = cur;
        ed_clear(&ap->new_ed);
        free(typed);
    }
    return 1;
}

static void send_waiting(App *ap) {
    if (ap->first_message && ap->cur) {
        char *later = xstrdup(ap->cur->ed.buf.s ? ap->cur->ed.buf.s : "");
        ed_set_text(&ap->cur->ed, ap->first_message);
        free(ap->first_message);
        ap->first_message = NULL;
        submit_input(ap);
        if (ap->cur && *later) ed_set_text(&ap->cur->ed, later);
        free(later);
    }
    if (ap->send_on_open && !ap->resend) submit_input(ap);
    ap->send_on_open = 0;
}

/* Enter in the hub's prompt while the session started last is not open: the
 * text is for that one. 0 = there is none, or it was asked for in vain and
 * the next Enter starts another session. */
static int send_to_unopened(App *ap) {
    TuiSession *t = ap->unopened[0] ? app_session_by_id(ap, ap->unopened) : NULL;
    if (!t) { ap->unopened[0] = 0; return 0; }
    if (!ap->new_ed.buf.len) return 1;
    ap->send_on_open = 1;
    if (ap->pending_respawn) return 1;       /* it is started again: then it opens */
    if (open_started(ap, t)) { send_waiting(ap); return 1; }
    ap->send_on_open = 0;
    ap->unopened[0] = 0;
    char *text = xstrdupf("session-%s does not open. Enter again starts a new session.", t->id);
    toast(ap, UX_TOAST_ERROR, text);
    free(text);
    ap->dirty = 1;
    return 1;
}

static int hub_command(App *ap, const char *text);

/* The screen of an empty conversation, while its session starts. */
static void open_conversation(App *ap) {
    ap->opening = 1;
    ap->state = ST_NEW_AGENT;
    ap->dirty = 1;
}

/* fdx opens a new conversation, or the agents view for those who want that. */
static void start_from_command_line(App *ap) {
    int talk = !ap->cfg.start_agents;
    if (ap->start_resumed || (!ap->start_prompt && !ap->start_new && !talk)) return;
    char *prompt = ap->start_prompt;
    ap->start_prompt = NULL;
    if (prompt && !talk && hub_command(ap, prompt)) { free(prompt); return; }
    if (talk) open_conversation(ap);
    if (prompt && ap->hist_path) ed_history_append(ap->hist_path, prompt);
    if (prompt && ed_send_kind(prompt) != ED_SEND_AGENT) {
        /* a command needs its session first: it waits in the form */
        ed_set_text(&ap->new_ed, prompt);
        ap->state = ST_NEW_AGENT;
        ap->send_on_open = 1;
        start_session_create(ap, NULL);
    } else {
        start_session_create(ap, prompt);
    }
    free(prompt);
}

/* The same for a resumed session, once it is open: at once, or after a choice
 * in the picker. */
static void continue_from_command_line(App *ap) {
    if (!ap->start_resumed || ap->pending_create) return;
    if (ap->state == ST_CONVERSATION && ap->cur && ap->cur->attached) {
        ap->start_resumed = 0;
        ap->start_fork = 0;
        if (ap->start_prompt_kept || run_prompt_kept(ap->cur->project, ap->cur->id))
            sys_msg(ap, "This conversation keeps the system prompt it began with until it is compacted. "
                        "With --system-prompt-snapshot off the new one counts at once.");
        ap->start_prompt_kept = 0;
        apply_start_name(ap);
        /* a session that was already running has a model and a mode of its own */
        char hook[512] = "";
        if (ap->start_model && tui_set_model(ap->cur, &ap->cfg, "command", ap->cfg.default_model,
                                             hook, sizeof hook) != 0) {
            sys_msg_error(ap, xstrdupf("Could not switch the model of this session: %s. "
                                       "The prompt was not sent.", hook[0] ? hook : "it is busy"));
            if (ap->start_prompt) ed_set_text(&ap->cur->ed, ap->start_prompt);
        } else {
            int mode = ap->start_mode ? ux_mode_from_name(ap->start_mode) : -1;
            int ready = mode < 0 || (UxMode)mode == ap->mode || app_set_mode(ap, (UxMode)mode) == 0;
            if (ap->start_prompt) {
                ed_set_text(&ap->cur->ed, ap->start_prompt);
                if (ready) submit_input(ap);
            }
        }
    } else if (ap->state == ST_AGENTS_HUB || ap->state == ST_NEW_AGENT) {
        /* left the picker without a choice: keep the prompt as a draft */
        ap->start_resumed = 0;
        ap->start_fork = 0;
        ap->start_name = NULL;
        ap->start_id = NULL;
        if (ap->start_prompt && !ap->new_ed.buf.len) ed_set_text(&ap->new_ed, ap->start_prompt);
        if (!ap->cfg.start_agents) {
            open_conversation(ap);
            start_session_create(ap, NULL);
        }
    } else {
        return;
    }
    free(ap->start_prompt);
    ap->start_prompt = NULL;
    ap->dirty = 1;
}

static void finish_session_create(App *ap) {
    if (!ap->create_done) return;
    pthread_join(ap->create_thread, NULL);
    ap->create_done = 0;
    ap->pending_create = 0;
    int was_resume = ap->create_resume_id[0] != 0;
    if (!was_resume) ap->start_id = NULL;
    if (ap->create_id[0]) {
        app_sync_sessions(ap);
        TuiSession *t = app_session_by_id(ap, ap->create_id);
        if (t && ap->copy.kind == COPY_FORK) {
            copy_started(ap, t, 0);
        } else if (t) {
            int opened = open_started(ap, t);
            if (!was_resume && !ap->create_task && ap->copy.kind != COPY_BRANCH)
                snprintf(ap->blank_id, sizeof ap->blank_id, "%s", t->id);
            if (ap->copy.kind == COPY_BRANCH) copy_started(ap, t, opened);
            else if (ap->copy.kind == COPY_CLEAR) clear_started(ap, t, opened);
            if (opened) app_report_rules(ap, t->project);
            if (opened) send_waiting(ap);
            else {
                ap->send_on_open = 0;
                if (ap->first_message && !ap->new_ed.buf.len) ed_set_text(&ap->new_ed, ap->first_message);
                free(ap->first_message);
                ap->first_message = NULL;
            }
            if (!was_resume && !t->task[0])     /* it may have got a title already */
                snprintf(t->task, sizeof t->task, "%.511s",
                         ap->create_task ? ap->create_task : "");
            if (was_resume) {
                ap->hub_note[0] = 0;
                resend_waiting(ap, t);
            }
            /* the session process auto-started --task at boot (PRD 20.2);
             * the attach snapshot already carries the user message — do not
             * send it again (that would queue a duplicate run) */
        }
        ap->create_id[0] = 0;
    } else {
        const char *err = ap->create_err[0] ? ap->create_err : "Session creation failed.";
        ap->send_on_open = 0;
        if (ap->first_message) {
            ed_set_text(&ap->new_ed, ap->first_message);
            free(ap->first_message);
            ap->first_message = NULL;
        }
        if (ap->copy.kind == COPY_CLEAR) clear_failed(ap);
        copy_forget(ap);                          /* it is saved, and /resume opens it */
        if (ap->cur) sys_msg_error(ap, err);
        if (!was_resume && ap->create_task) {     /* never lose what was typed */
            ed_set_text(&ap->new_ed, ap->create_task);
            ap->new_draft_kept = 1;
        }
        if (was_resume && ap->state == ST_CONVERSATION) {
            free(ap->resend);                     /* the prompt is still in the editor */
            ap->resend = NULL;
        } else if (was_resume && ap->state == ST_AGENTS_HUB) {
            snprintf(ap->hub_note, sizeof ap->hub_note, "%.200s", err);
            ap->hub_note_err = 1;
        } else if (was_resume) {
            snprintf(ap->resume_note, sizeof ap->resume_note, "%.200s", err);
            ap->state = ST_RESUME;
        } else {
            if (!ap->cur) snprintf(ap->hub_error, sizeof ap->hub_error,
                                   "Session creation failed: %.200s", err);
            ap->state = ST_AGENTS_HUB;
        }
    }
    ap->create_resume_id[0] = 0;
    ap->create_err[0] = 0;
    int back = ap->opening == 2 && ap->state == ST_CONVERSATION;
    ap->opening = 0;
    ap->dirty = 1;
    if (back) send_to_background(ap);
}

/* ---- bounded automatic respawn of a dead hub session ---- */

static void *respawn_thread_main(void *arg) {
    App *ap = arg;
    char id2[9] = "";
    pthread_mutex_lock(&ap->smgr_mx);
    int rc = smgr_restart(&ap->smgr, ap->respawn_id, id2);
    pthread_mutex_unlock(&ap->smgr_mx);
    ap->respawn_rc = rc;
    ap->respawn_done = 1;
    ev_post(EV_SESS_CREATED, 0);
    return NULL;
}

/* ---- two-step stop of a hub session (background, like creation) ---- */

static void *hub_stop_thread_main(void *arg) {
    App *ap = arg;
    pthread_mutex_lock(&ap->smgr_mx);
    int rc = smgr_stop(&ap->smgr, ap->hub_stop_id, 5000);
    pthread_mutex_unlock(&ap->smgr_mx);
    ap->hub_stop_rc = rc;
    ap->hub_stop_done = 1;
    ev_post(EV_SESS_CREATED, 0);
    return NULL;
}

static void start_session_respawn(App *ap, const char *id) {
    ap->pending_respawn = 1;
    ap->respawn_done = 0;
    ap->respawn_rc = -1;
    snprintf(ap->respawn_id, sizeof ap->respawn_id, "%s", id);
    if (pthread_create(&ap->respawn_thread, NULL, respawn_thread_main, ap) != 0)
        respawn_thread_main(ap);   /* fallback: run inline */
}

static void finish_session_respawn(App *ap) {
    if (!ap->respawn_done) return;
    pthread_join(ap->respawn_thread, NULL);
    ap->respawn_done = 0;
    ap->pending_respawn = 0;
    TuiSession *t = app_session_by_id(ap, ap->respawn_id);
    if (t) respawn_result(&t->respawn, ap->respawn_rc == 0, now_ms());
    app_sync_sessions(ap);
    if (t && ap->respawn_rc == 0 && !strcmp(t->id, ap->unopened) &&
        (ap->state == ST_AGENTS_HUB || ap->state == ST_NEW_AGENT) && open_started(ap, t))
        send_waiting(ap);
    if (t && ap->respawn_rc == 0 && t == ap->cur && t->lost &&
        ap->state == ST_CONVERSATION && attach_and_open(ap, t) == 0) {
        sys_msg(ap, "The session process ended unexpectedly and was started again. "
                    "An answer that was being written may be incomplete.");
        resend_waiting(ap, t);
    }
    ap->dirty = 1;
}

static void start_hub_stop(App *ap, const char *id) {
    ap->hub_stop_pending = 1;
    ap->hub_stop_done = 0;
    ap->hub_stop_rc = -1;
    snprintf(ap->hub_stop_id, sizeof ap->hub_stop_id, "%s", id);
    if (pthread_create(&ap->hub_stop_thread, NULL, hub_stop_thread_main, ap) != 0)
        hub_stop_thread_main(ap);   /* fallback: run inline */
}

static void finish_hub_stop(App *ap) {
    if (!ap->hub_stop_done) return;
    pthread_join(ap->hub_stop_thread, NULL);
    ap->hub_stop_done = 0;
    ap->hub_stop_pending = 0;
    TuiSession *t = app_session_by_id(ap, ap->hub_stop_id);
    if (t) {
        if (ap->hub_stop_rc == 0) {
            t->responds = 0;
            t->hung = 0;
            t->status = AG_STOPPED;
            snprintf(t->state, sizeof t->state, "STOPPED");
            snprintf(ap->hub_note, sizeof ap->hub_note, "stopped session-%s", t->id);
            ap->hub_note_err = 0;
        } else {
            snprintf(ap->hub_note, sizeof ap->hub_note, "could not stop session-%s", t->id);
            ap->hub_note_err = 1;
        }
    }
    app_sync_sessions(ap);
    ap->dirty = 1;
}

/* A session whose socket vanished is respawned under the same id (history and
 * logs stay) with a bounded attempt budget. Hung sessions are left alone: a
 * slow answer is not a dead process. */
static void maybe_respawn(App *ap) {
    if (!ap->cfg.auto_respawn || ap->pending_respawn) return;
    int64_t now = now_ms();
    for (size_t i = 0; i < ap->nsess; i++) {
        TuiSession *t = ap->sess[i];
        if (t->attached || t->exited_cleanly || t->hung) continue;
        if (t->responds) continue;
        if (t->status == AG_STOPPED && !t->lost) continue;
        if (session_stop_marked(&ap->smgr.rt, t->id)) {   /* on purpose: stays stopped */
            t->exited_cleanly = 1;
            t->status = AG_STOPPED;
            snprintf(t->state, sizeof t->state, "STOPPED");
            continue;
        }
        if (!respawn_ready(&t->respawn, now)) continue;
        respawn_started(&t->respawn, now);
        start_session_respawn(ap, t->id);
        break;
    }
}

/* Enter in the picker: attach when live, otherwise reopen the persisted id */
static void resume_restore(App *ap) {
    StoredSession *s = resume_at(ap);
    if (!s) return;
    char home[PATH_MAX], id[FDX_SESSION_ID_LEN + 1];
    snprintf(home, sizeof home, "%s", s->project);
    snprintf(id, sizeof id, "%.8s", s->id);
    ap->dirty = 1;
    ap->resume_note[0] = 0;
    TuiSession *t = ap->start_fork ? NULL : app_session_by_id(ap, id);
    if (t && t->responds && !strcmp(t->project, home)) {
        attach_and_open(ap, t);
        return;
    }
    if (strcmp(home, ap->root)) {                       /* a conversation of another folder */
        if (!fs_is_dir(home)) {
            int rc = smgr_bring(home, id, ap->root);
            if (rc != SMGR_OK) {
                snprintf(ap->resume_note, sizeof ap->resume_note, "%s", smgr_strerror(rc));
                return;
            }
            char *said = xstrdupf("The session's folder is gone: continued here (it was %s)", home);
            toast(ap, UX_TOAST_ERROR, said);
            free(said);
            snprintf(home, sizeof home, "%s", ap->root);
        } else if (!smgr_same_repository(ap->root, home) || (!ap->start_fork && !trust_is_trusted(home))) {
            char *q = bash_quote(home);
            char *cmd = xstrdupf("cd %s && fdx --resume %s%s", q, id, ap->start_fork ? " --fork-session" : "");
            int sent = ux_clip_mode(ap->cfg.clipboard, term_osc52_enabled()) == UX_CLIP_OSC52;
            if (sent) term_copy(cmd);
            char *shown = utf8_visible(cmd);
            resume_show(ap, xstrdupf("This conversation belongs to %s. In a shell, this opens it%s:\n\n%s\n",
                                     smgr_same_repository(ap->root, home) ? "a worktree that you have not trusted" : "another project",
                                     sent ? ", and it is sent to the clipboard" : "", shown), s->title);
            free(shown);
            free(cmd);
            free(q);
            return;
        }
    }
    if (ap->start_fork) {
        char copy[FDX_SESSION_ID_LEN + 1];
        int rc = smgr_fork(home, id, ap->root, ap->start_id, copy);
        if (rc != SMGR_OK) {
            snprintf(ap->resume_note, sizeof ap->resume_note, "%s", smgr_strerror(rc));
            return;
        }
        epersist_copy_terms(ap->root, id, copy);
        ap->start_fork = 0;
        ap->start_id = NULL;
        start_session_resume(ap, ap->root, copy);
        return;
    }
    start_session_resume(ap, home, id);
}

/* Space: the conversation itself, over the list */
static void resume_preview(App *ap) {
    const StoredSession *s = resume_at(ap);
    if (!s) return;
    char *text = storage_read_text(s->project, s->id, 200000);
    resume_show(ap, text ? text : xstrdup("Nothing was said in this conversation."), s->title);
    ap->resume_text_talk = 1;
    ap->resume_text_top = INT_MAX;               /* its end */
}

static void resume_text_key(App *ap, const Key *k) {
    int page = term_h() > 10 ? term_h() - 8 : 2, *top = &ap->resume_text_top;
    if (k->code == K_ENTER) {
        free(ap->resume_text);
        ap->resume_text = NULL;
        if (ap->resume_text_talk) resume_restore(ap);
    } else if (k->code == K_UP || (k->code == K_CHAR && k->cp == 'k')) --*top;
    else if (k->code == K_DOWN || (k->code == K_CHAR && k->cp == 'j')) ++*top;
    else if (k->code == K_PGUP) *top -= page;
    else if (k->code == K_PGDN) *top += page;
    else if (k->code == K_HOME) *top = 0;
    else if (k->code == K_END) *top = INT_MAX - page - 1;
    else if (k->code == K_ESC || k->code == CTRL_KEY('c') || k->code == CTRL_KEY('g') || k->code == CTRL_KEY('v') ||
             (k->code == K_CHAR && (k->cp == ' ' || k->cp == 'q'))) {
        free(ap->resume_text);
        ap->resume_text = NULL;
    }
    if (*top < 0) *top = 0;
}

static void resume_key(App *ap, const Key *k) {
    Editor *e = &ap->resume_ed;
    StoredSession *s = resume_at(ap);
    ap->dirty = 1;
    if (ap->resume_text) { resume_text_key(ap, k); return; }
    if (ap->resume_rename_active) {              /* Ctrl+R prompt owns the keys */
        if (k->code == K_ENTER) {
            char *name = name_clean(ap->resume_rename_ed.buf.s);
            TuiSession *t = s ? app_session_by_id(ap, s->id) : NULL;
            int rc = 0;
            if (s && *name) {
                rc = t && t->attached ? rename_session(ap, t, name) : smgr_rename_persisted(s->project, s->id, name);
                if (rc != 0) snprintf(ap->resume_note, sizeof ap->resume_note, "The name was not saved.");
            }
            free(name);
            ap->resume_rename_active = 0;
            resume_reload(ap);
        } else if (k->code == K_ESC) ap->resume_rename_active = 0;
        else line_key(&ap->resume_rename_ed, k);
        return;
    }
    ap->resume_note[0] = 0;
    switch (k->code) {
        case K_CHAR:
            if (!ap->resume_searching) {
                if (k->cp == ' ') { resume_preview(ap); return; }
                if (k->cp == 'k' || k->cp == 'j') {
                    ap->resume_sel += k->cp == 'j' ? 1 : -1;
                    break;
                }
                ap->resume_searching = 1;
                if (k->cp == '/') return;
            }
            ap->resume_sel = 0;
            ed_insert_cp(e, k->cp);
            resume_filter(ap);
            break;
        case K_PASTE:
            ap->resume_searching = 1;
            ap->resume_sel = 0;
            line_key(e, k);
            resume_filter(ap);
            break;
        case K_BSP:
            if (!e->buf.len) ap->resume_searching = 0;
            ed_backspace(e);
            resume_filter(ap);
            break;
        case K_DEL: case K_LEFT: case K_RIGHT: case K_HOME: case K_END:
        case CTRL_KEY('u'): case CTRL_KEY('k'): case CTRL_KEY('y'):
            line_key(e, k);
            resume_filter(ap);
            break;
        case CTRL_KEY('v'): resume_preview(ap); break;
        case CTRL_KEY('a'):
            ap->resume_scope = ap->resume_scope == RESUME_ALL ? RESUME_HERE : RESUME_ALL;
            resume_reload(ap);
            break;
        case CTRL_KEY('w'):
            if (!ap->resume_trees) break;
            ap->resume_scope = ap->resume_scope == RESUME_TREES ? RESUME_HERE : RESUME_TREES;
            resume_reload(ap);
            break;
        case CTRL_KEY('b'):
            if (ap->resume_branch[0]) ap->resume_branch[0] = 0;
            else {
                smgr_branch_of(ap->root, ap->resume_branch, sizeof ap->resume_branch);
                if (!ap->resume_branch[0]) snprintf(ap->resume_note, sizeof ap->resume_note, "This folder is on no git branch.");
            }
            resume_reload(ap);
            break;
        case CTRL_KEY('s'):
            ap->resume_show_archived = !ap->resume_show_archived;
            resume_reload(ap);
            break;
        case CTRL_KEY('e'):
            if (!s) break;
            if (smgr_archive_persisted(s->project, s->id, !s->archived) != 0)
                snprintf(ap->resume_note, sizeof ap->resume_note, "The conversation could not be %s.",
                         s->archived ? "brought back" : "archived");
            resume_reload(ap);
            break;
        case CTRL_KEY('r'):
            if (!s) break;
            ap->resume_rename_active = 1;
            ed_set_text(&ap->resume_rename_ed, s->title);
            break;
        case K_UP: ap->resume_sel--; break;
        case K_DOWN: ap->resume_sel++; break;
        case K_PGUP: ap->resume_sel -= 10; break;
        case K_PGDN: ap->resume_sel += 10; break;
        case K_ENTER: resume_restore(ap); return;
        case K_TAB:                 /* the live Agents Hub stays reachable */
            app_sync_sessions(ap);
            ap->state = ST_AGENTS_HUB;
            ap->hub_sel = 0;
            return;
        case K_ESC:
            if (ap->resume_searching) {
                ap->resume_searching = 0;
                ed_clear(e);
                resume_filter(ap);
                break;
            }   /* fall through */
        case CTRL_KEY('c'): case CTRL_KEY('g'):
            ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
            return;
        default: break;
    }
    if (ap->resume_sel >= (int)ap->resume_m) ap->resume_sel = (int)ap->resume_m - 1;
    if (ap->resume_sel < 0) ap->resume_sel = 0;
}

/* ---- background task manager ---- */
static PmViewFilter tasks_filter(const App *ap) {
    PmViewFilter f;
    memset(&f, 0, sizeof f);
    f.status = ap->tasks_status_filter;
    snprintf(f.agent, sizeof f.agent, "%s", ap->tasks_agent_filter);
    f.group = ap->tasks_group;
    f.sort = ap->tasks_sort;
    return f;
}

static void tasks_rebuild(App *ap) {
    JVal *procs = ap->tasks ? j_obj_get(ap->tasks, "processes") : NULL;
    PmViewFilter f = tasks_filter(ap);
    free(ap->tasks_order);
    ap->tasks_order = pm_view_order(procs, &f, &ap->tasks_order_n);
    if (ap->tasks_sel >= (int)ap->tasks_order_n) ap->tasks_sel = (int)ap->tasks_order_n - 1;
    if (ap->tasks_sel < 0) ap->tasks_sel = 0;
}

static void tasks_refresh(App *ap) {
    j_free(ap->tasks);
    ap->tasks = tui_terminal_list(ap->cur);
    tasks_rebuild(ap);
    ap->last_tasks_refresh = now_ms();
}

static void tasks_cycle_agent(App *ap) {
    JVal *procs = ap->tasks ? j_obj_get(ap->tasks, "processes") : NULL;
    char agents[32][64];
    size_t na = 0;
    for (size_t i = 0; procs && i < j_arr_len(procs) && na < 32; i++) {
        const char *ag = j_as_str(j_obj_get(j_arr_get(procs, i), "agent"), "");
        if (!*ag) continue;
        int seen = 0;
        for (size_t j = 0; j < na; j++) if (!strcmp(agents[j], ag)) { seen = 1; break; }
        if (!seen) snprintf(agents[na++], sizeof agents[0], "%s", ag);
    }
    int cur = -1;
    for (size_t i = 0; i < na; i++)
        if (!strcmp(agents[i], ap->tasks_agent_filter)) { cur = (int)i; break; }
    int next = cur + 1;
    if (next >= (int)na) ap->tasks_agent_filter[0] = 0;
    else snprintf(ap->tasks_agent_filter, sizeof ap->tasks_agent_filter, "%s", agents[next]);
    ap->tasks_sel = 0;
    tasks_rebuild(ap);
}

static void tasks_stop_order(App *ap, int selectedOnly) {
    JVal *procs = ap->tasks ? j_obj_get(ap->tasks, "processes") : NULL;
    if (!procs) return;
    if (selectedOnly) {
        if (ap->tasks_sel < (int)ap->tasks_order_n) {
            JVal *p = j_arr_get(procs, (size_t)ap->tasks_order[ap->tasks_sel]);
            if (j_as_bool(j_obj_get(p, "running"), 0))
                tui_terminal_stop(ap->cur, j_as_str(j_obj_get(p, "proc_id"), ""));
        }
    } else {
        for (size_t i = 0; i < ap->tasks_order_n; i++) {
            JVal *p = j_arr_get(procs, (size_t)ap->tasks_order[i]);
            if (j_as_bool(j_obj_get(p, "running"), 0))
                tui_terminal_stop(ap->cur, j_as_str(j_obj_get(p, "proc_id"), ""));
        }
    }
    tasks_refresh(ap);
}

/* The editor keystrokes should go to in the current screen. */
static Editor *active_editor(App *ap) {
    if (ap->hub_filter_active) return &ap->hub_filter_ed;
    if (ap->hub_reply_active) return &ap->hub_reply_ed;
    if (ap->hub_spawn_active) return &ap->hub_spawn_ed;
    if (ap->rename_active) return &ap->rename_ed;
    if (ap->state == ST_NEW_AGENT) return &ap->new_ed;
    return ap->cur ? &ap->cur->ed : &ap->new_ed;
}

/* Insert the next yank-ring entry into whatever editor is active: the
 * prompt, the inline search, or one of the hub/rename prompts. */
static void paste_yank(App *ap) {
    const char *kind = NULL;
    const char *text = ux_yank_next(&ap->yank, &kind);
    if (!text) {
        toast(ap, UX_TOAST_ERROR, "the yank ring is empty");
        return;
    }
    if (ap->search_active) {
        sb_add(&ap->search_query, text);
        search_refresh(ap);
    } else {
        ed_insert(active_editor(ap), text, strlen(text));
    }
    char fb[128];
    ux_paste_feedback(kind, fb, sizeof fb);
    toast(ap, UX_TOAST_TURN_DONE, fb);
    ap->dirty = 1;
}

/* Byte offset of a terminal cell in the conversation snapshot, through the
 * same row map the click router uses. */
static size_t conversation_offset_at(App *ap, int x, int y) {
    int line = ux_hit_target(y, ap->conv_hit_y, ap->conv_hit_line, ap->conv_hit_n);
    if (line < 0) return 0;
    return ux_text_offset(ap->sel_text.s, line, x);
}

/* Snapshot the text a selection works on: the whole flattened conversation,
 * or the current pane's recorded copy text. */
static void selection_begin(App *ap) {
    sb_clear(&ap->sel_text);
    if (ap->state == ST_CONVERSATION && ap->cur) {
        SegLine **lines = NULL;
        size_t n = conv_build_lines(&ap->cur->conv, term_w(),
                                   spin_frame(ap->spin, ap->cfg.animation),
                                   ap->cfg.verbose ? CONV_VERBOSE : 0, &lines);
        for (size_t i = 0; i < n && ap->sel_text.len < 65536; i++)
            for (size_t q = 0; q < lines[i]->n; q++) {
                sb_add(&ap->sel_text, lines[i]->segs[q].text);
                if (ap->sel_text.len >= 65536) break;
            }
        sb_addch(&ap->sel_text, '\n');
    } else if (ap->pane_copy.len) {
        sb_addn(&ap->sel_text, ap->pane_copy.s, ap->pane_copy.len);
    }
    ux_undo_free(&ap->sel_undo);
    ux_undo_init(&ap->sel_undo);
    ap->nmulti = 0;
    ux_selection_start(&ap->sel, 0);
    ap->dirty = 1;
}

/* Record one undo step and swap the buffer for a multi-range edit. */
static void selection_apply_multi(App *ap, char *next, const char *what) {
    if (!next) {
        toast(ap, UX_TOAST_ERROR, "nothing to edit");
        return;
    }
    ux_undo_record(&ap->sel_undo, ap->sel_text.s, ap->sel.anchor, ap->sel.head);
    sb_clear(&ap->sel_text);
    sb_add(&ap->sel_text, next);
    free(next);
    toast(ap, UX_TOAST_TURN_DONE, what);
    ap->dirty = 1;
}

/* Record one undo step and swap the selection buffer for a transform result. */
static void selection_apply_transform(App *ap, char *next, size_t a, size_t b,
                                      UxTransform kind) {
    if (!next) {
        toast(ap, UX_TOAST_ERROR, "nothing to transform");
        return;
    }
    ux_undo_record(&ap->sel_undo, ap->sel_text.s, ap->sel.anchor, ap->sel.head);
    size_t old_total = ap->sel_text.len;
    sb_clear(&ap->sel_text);
    sb_add(&ap->sel_text, next);
    free(next);
    size_t newb = b + (ap->sel_text.len - old_total);
    if (newb > ap->sel_text.len) newb = ap->sel_text.len;
    ux_selection_start(&ap->sel, a);
    ux_selection_head(&ap->sel, newb);
    char fb[64];
    snprintf(fb, sizeof fb, "%s", ux_transform_label(kind));
    toast(ap, UX_TOAST_TURN_DONE, fb);
    ap->dirty = 1;
}

/* Replace inside the selection: the buffer is a copy workspace, so this
 * edits sel_text only (copy/append afterwards). One undo step. */
static void selection_replace(App *ap, int all) {
    size_t a = 0, b = 0;
    if (!ux_selection_range(&ap->sel, &a, &b)) {
        toast(ap, UX_TOAST_ERROR, "nothing selected");
        return;
    }
    char err[128] = "";
    size_t done = 0;
    size_t from = all ? a : ap->sel.head;
    char *next = ux_regex_replace(ap->sel_text.s, ap->sel_regex, ap->sel_replace.s,
                                  a, b, all, from, &done, err, sizeof err);
    if (!next) {
        toast(ap, UX_TOAST_ERROR, err[0] ? err : "no match in the selection");
        return;
    }
    ux_undo_record(&ap->sel_undo, ap->sel_text.s, ap->sel.anchor, ap->sel.head);
    size_t oldlen = ap->sel_text.len;
    sb_clear(&ap->sel_text);
    sb_add(&ap->sel_text, next);
    free(next);
    size_t newb = b + (ap->sel_text.len - oldlen);
    if (newb > ap->sel_text.len) newb = ap->sel_text.len;
    ux_selection_start(&ap->sel, a);
    ux_selection_head(&ap->sel, newb);
    ap->sel_replace_active = 0;
    ap->sel_match_count = ux_regex_count_range(ap->sel_text.s, ap->sel_regex, a, newb, 200);
    char fb[64];
    snprintf(fb, sizeof fb, "%zu replaced", done);
    toast(ap, UX_TOAST_TURN_DONE, fb);
    ap->dirty = 1;
}

/* Copy the visual selection into the ring with the shared policy. */
static void selection_copy(App *ap) {
    char *text = ap->nmulti > 0
        ? ux_multisel_text(&ap->sel, ap->multi, ap->nmulti, ap->sel_text.s)
        : ux_selection_text(&ap->sel, ap->sel_text.s);
    if (!text) {
        toast(ap, UX_TOAST_ERROR, "nothing selected");
        return;
    }
    ux_yank_push(&ap->yank, text, "selection");
    UxClipMode mode = ux_clip_mode(ap->cfg.clipboard, term_osc52_enabled());
    if (mode == UX_CLIP_OSC52) term_copy(text);
    char fb[128];
    ux_copy_feedback("selection", mode, fb, sizeof fb);
    toast(ap, UX_TOAST_TURN_DONE, fb);
    free(text);
    ux_selection_cancel(&ap->sel);
    ap->dirty = 1;
}

/* Copy the block the user is looking at: the plan in an approval, otherwise
 * the newest copyable message. OSC52 when allowed, always the yank register. */
static void copy_current_block(App *ap) {
    const char *text = NULL;
    const char *kind = "text";
    char *owned = NULL;
    if (ap->state == ST_APPROVAL) {
        TuiSession *t = app_pending_approval_session(ap);
        if (t) {
            owned = ux_approval_copy(t->appr_title, t->appr_target, t->appr_reason,
                                     t->appr_preview,
                                     !strcmp(t->appr_kind, "plan") ? t->appr_plan : NULL);
            if (owned) {
                text = owned;
                kind = !strcmp(t->appr_kind, "plan") ? "plan" : "approval";
            }
        }
    } else if (ap->state == ST_TASKS || ap->state == ST_HELP ||
               ap->state == ST_TRANSCRIPT) {
        /* the pane renderer recorded what it shows */
        if (ap->pane_copy.len) {
            text = ap->pane_copy.s;
            kind = ap->pane_copy_kind;
        }
    } else if (ap->cur) {
        for (size_t i = ap->cur->conv.n; i > 0; i--) {
            owned = conv_copy_block(ap->cur->conv.msgs[i - 1], &kind);
            if (owned) { text = owned; break; }
        }
    }
    if (!text || !*text) {
        toast(ap, UX_TOAST_ERROR, "nothing to copy here");
        free(owned);
        return;
    }
    ux_yank_push(&ap->yank, text, kind);
    UxClipMode mode = ux_clip_mode(ap->cfg.clipboard, term_osc52_enabled());
    if (mode == UX_CLIP_OSC52) term_copy(text);
    char fb[128];
    ux_copy_feedback(kind, mode, fb, sizeof fb);
    toast(ap, UX_TOAST_TURN_DONE, fb);
    free(owned);
    ap->dirty = 1;
}

/* ---- team panel helpers ---- */

static JVal *team_selected_agent(App *ap) {
    if (!ap->team || !ap->team_view) return NULL;
    if (ap->team_sel < 0 || (size_t)ap->team_sel >= ap->team_view_n) return NULL;
    return j_arr_get(ap->team, (size_t)ap->team_view[ap->team_sel]);
}

static int team_is_acked(App *ap, const char *name) {
    for (int i = 0; name && i < ap->team_nack; i++)
        if (!strcmp(ap->team_ack[i], name)) return 1;
    return 0;
}

int team_is_marked(App *ap, const char *name) {
    for (int i = 0; name && i < ap->team_nmarked; i++)
        if (!strcmp(ap->team_marked[i], name)) return 1;
    return 0;
}

const char *agent_note(const App *ap, const char *name) {
    for (int i = 0; name && i < ap->agent_nnotes; i++)
        if (!strcmp(ap->agent_notes[i].name, name)) return ap->agent_notes[i].note;
    return "";
}

/* Notes live in the project's local settings under "agentNotes". */
static void agent_notes_path(App *ap, char *out, size_t n) {
    perm_scope_path(ap, "local", out, n);
}

static void agent_notes_load(App *ap) {
    ap->agent_nnotes = 0;
    char path[1024];
    agent_notes_path(ap, path, sizeof path);
    SettingsKV kv[FDX_SETTINGS_KV_MAX];
    size_t n = 0;
    if (config_settings_object_read(path, "agentNotes", kv, FDX_SETTINGS_KV_MAX, &n) != 0)
        return;                            /* corrupt: start empty, never crash */
    for (size_t i = 0; i < n && ap->agent_nnotes < 32; i++) {
        snprintf(ap->agent_notes[ap->agent_nnotes].name,
                 sizeof ap->agent_notes[0].name, "%.31s", kv[i].key);
        snprintf(ap->agent_notes[ap->agent_nnotes].note,
                 sizeof ap->agent_notes[0].note, "%.127s", kv[i].value);
        ap->agent_nnotes++;
    }
}

static int agent_notes_save(App *ap) {
    char path[1024];
    agent_notes_path(ap, path, sizeof path);
    SettingsKV kv[FDX_SETTINGS_KV_MAX];
    size_t n = 0;
    for (int i = 0; i < ap->agent_nnotes && n < FDX_SETTINGS_KV_MAX; i++) {
        snprintf(kv[n].key, sizeof kv[n].key, "%s", ap->agent_notes[i].name);
        snprintf(kv[n].value, sizeof kv[n].value, "%s", ap->agent_notes[i].note);
        n++;
    }
    char err[160] = "";
    if (config_settings_object_update(path, "agentNotes", kv, n,
                                      FDX_SETTINGS_KV_MAX, err, sizeof err) != 0) {
        snprintf(ap->team_note, sizeof ap->team_note, "%s",
                 err[0] ? err : "could not save the note");
        ap->team_note_err = 1;
        return -1;
    }
    return 0;
}

static int agent_note_set(App *ap, const char *name, const char *note) {
    if (!name || !*name) return -1;
    for (int i = 0; i < ap->agent_nnotes; i++) {
        if (strcmp(ap->agent_notes[i].name, name) != 0) continue;
        snprintf(ap->agent_notes[i].note, sizeof ap->agent_notes[i].note, "%s", note ? note : "");
        return agent_notes_save(ap);
    }
    if (ap->agent_nnotes >= 32) {           /* cap: drop the oldest note */
        memmove(&ap->agent_notes[0], &ap->agent_notes[1],
                31 * sizeof ap->agent_notes[0]);
        ap->agent_nnotes = 31;
    }
    snprintf(ap->agent_notes[ap->agent_nnotes].name, sizeof ap->agent_notes[0].name, "%s", name);
    snprintf(ap->agent_notes[ap->agent_nnotes].note, sizeof ap->agent_notes[0].note, "%s",
             note ? note : "");
    ap->agent_nnotes++;
    return agent_notes_save(ap);
}

static void team_toggle_mark(App *ap, const char *name) {
    if (!name || !*name) return;
    for (int i = 0; i < ap->team_nmarked; i++) {
        if (strcmp(ap->team_marked[i], name) != 0) continue;
        memmove(&ap->team_marked[i], &ap->team_marked[i + 1],
                (size_t)(ap->team_nmarked - i - 1) * sizeof ap->team_marked[0]);
        ap->team_nmarked--;
        return;
    }
    if (ap->team_nmarked < 32)
        snprintf(ap->team_marked[ap->team_nmarked++], sizeof ap->team_marked[0], "%s", name);
}

/* Group key for the team panel: parent name ("main" for roots) or status. */
const char *team_group_key(App *ap, JVal *a) {
    if (ap->team_group == UX_TEAM_GROUP_PARENT) {
        const char *p = j_as_str(j_obj_get(a, "parent"), "");
        return p[0] ? p : "main";
    }
    return ux_team_status_group(j_as_str(j_obj_get(a, "status"), ""));
}

static int team_status_rank(const char *status) {
    const char *g = ux_team_status_group(status);
    if (!strcmp(g, "running")) return 0;
    if (!strcmp(g, "paused")) return 1;
    if (!strcmp(g, "completed")) return 2;
    return 3;   /* stopped */
}

/* Stable ordering: group, then the chosen sort, then name. */
static int team_cmp(App *ap, int ia, int ib) {
    JVal *a = j_arr_get(ap->team, (size_t)ia), *b = j_arr_get(ap->team, (size_t)ib);
    const char *na = j_as_str(j_obj_get(a, "name"), "");
    const char *nb = j_as_str(j_obj_get(b, "name"), "");
    if (ap->team_group != UX_TEAM_GROUP_NONE) {
        int c = strcasecmp(team_group_key(ap, a), team_group_key(ap, b));
        if (c) return c;
    }
    if (ap->team_sort == UX_TEAM_SORT_STATUS) {
        int c = team_status_rank(j_as_str(j_obj_get(a, "status"), "")) -
                team_status_rank(j_as_str(j_obj_get(b, "status"), ""));
        if (c) return c;
    } else if (ap->team_sort == UX_TEAM_SORT_ELAPSED) {
        long ea = j_as_long(j_obj_get(a, "elapsed_seconds"), 0);
        long eb = j_as_long(j_obj_get(b, "elapsed_seconds"), 0);
        if (ea != eb) return ea < eb ? 1 : -1;   /* longest first */
    } else if (ap->team_sort == UX_TEAM_SORT_NAME) {
        int c = strcasecmp(na, nb);
        if (c) return c;
    }
    return strcasecmp(na, nb);
}

/* Rebuild the filtered team index list; keep the selected agent by name. */
void team_refresh_view(App *ap) {
    char keep[32] = "";
    if (ap->team_view && ap->team_sel >= 0 && (size_t)ap->team_sel < ap->team_view_n) {
        JVal *a = j_arr_get(ap->team, (size_t)ap->team_view[ap->team_sel]);
        snprintf(keep, sizeof keep, "%s", j_as_str(j_obj_get(a, "name"), ""));
    }
    free(ap->team_view);
    size_t total = ap->team ? j_arr_len(ap->team) : 0;
    ap->team_view = xmalloc((total ? total : 1) * sizeof *ap->team_view);
    ap->team_view_n = 0;
    const char *q = ap->team_search_ed.buf.s;
    for (size_t i = 0; i < total; i++) {
        JVal *a = j_arr_get(ap->team, i);
        if (ux_team_matches(j_as_str(j_obj_get(a, "name"), ""),
                            j_as_str(j_obj_get(a, "task"), ""),
                            j_as_str(j_obj_get(a, "status"), ""), q, ap->team_filter))
            ap->team_view[ap->team_view_n++] = (int)i;
    }
    if (ap->team_group != UX_TEAM_GROUP_NONE || ap->team_sort != UX_TEAM_SORT_DEFAULT) {
        /* stable insertion sort over the filtered indices */
        for (size_t i = 1; i < ap->team_view_n; i++) {
            int x = ap->team_view[i];
            size_t j = i;
            while (j > 0 && team_cmp(ap, ap->team_view[j - 1], x) > 0) {
                ap->team_view[j] = ap->team_view[j - 1];
                j--;
            }
            ap->team_view[j] = x;
        }
    }
    if (keep[0])
        for (size_t i = 0; i < ap->team_view_n; i++) {
            JVal *a = j_arr_get(ap->team, (size_t)ap->team_view[i]);
            if (!strcmp(j_as_str(j_obj_get(a, "name"), ""), keep)) {
                ap->team_sel = (int)i;
                return;
            }
        }
    if (ap->team_sel >= (int)ap->team_view_n)
        ap->team_sel = ap->team_view_n ? (int)ap->team_view_n - 1 : 0;
    if (ap->team_sel < 0) ap->team_sel = 0;
}

/* Marked agents, or the selected row when nothing is marked. */
static int team_targets(App *ap, const char *targets[], int max) {
    int nt = 0;
    if (ap->team_nmarked) {
        for (int i = 0; i < ap->team_nmarked && nt < max; i++) targets[nt++] = ap->team_marked[i];
    } else {
        JVal *a = team_selected_agent(ap);
        const char *name = j_as_str(j_obj_get(a, "name"), "");
        if (name[0]) targets[nt++] = name;
    }
    return nt;
}

/* Apply one manager operation to every marked agent, or to the selected row
 * when nothing is marked, and summarize each result in the footer. */
static void team_apply(App *ap, const char *method, const char *verb) {
    const char *targets[32];
    int nt = team_targets(ap, targets, 32);
    if (!nt || !ap->cur) return;
    Sb res; sb_init(&res);
    int ok = 0, bad = 0;
    for (int i = 0; i < nt; i++) {
        int rc = tui_team_op(ap->cur, method, targets[i]);
        if (rc == 0) ok++; else bad++;
        sb_addf(&res, "%s%s: %s", i ? " · " : "", targets[i], rc == 0 ? "ok" : "failed");
    }
    snprintf(ap->team_note, sizeof ap->team_note, "%s %d/%d · %s", verb, ok, nt, res.s);
    ap->team_note_err = bad > 0;
    sb_free(&res);
    j_free(ap->team);
    ap->team = tui_team_fetch(ap->cur);
    team_refresh_view(ap);
}

/* Send the composer text to every target and summarize each result. */
static void team_message_send(App *ap) {
    if (!ap->cur || ap->team_msg_ed.buf.len == 0) return;
    Sb res; sb_init(&res);
    int ok = 0, bad = 0;
    for (int i = 0; i < ap->team_msg_nt; i++) {
        int rc = tui_team_message(ap->cur, ap->team_msg_targets[i], ap->team_msg_ed.buf.s);
        if (rc == 0) ok++; else bad++;
        sb_addf(&res, "%s%s: %s", i ? " · " : "", ap->team_msg_targets[i],
                rc == 0 ? "ok" : "failed");
    }
    snprintf(ap->team_note, sizeof ap->team_note, "messaged %d/%d · %s", ok,
             ap->team_msg_nt, res.s);
    ap->team_note_err = bad > 0;
    sb_free(&res);
    ap->team_msg_active = 0;
    ed_clear(&ap->team_msg_ed);
}

/* Acknowledge every marked completed/failed agent (or the selected one). */
static void team_ack(App *ap) {
    const char *targets[32];
    int nt = team_targets(ap, targets, 32);
    int ok = 0, skipped = 0;
    for (int i = 0; i < nt; i++) {
        JVal *a = team_agent_by_name(ap, targets[i]);
        const char *status = j_as_str(j_obj_get(a, "status"), "");
        if (!ux_agent_action_enabled(status, 'a')) { skipped++; continue; }
        team_mark_acked(ap, targets[i]);
        ok++;
    }
    if (nt == 0) {
        snprintf(ap->team_note, sizeof ap->team_note, "no agent selected");
        ap->team_note_err = 1;
    } else {
        snprintf(ap->team_note, sizeof ap->team_note, "acknowledged %d/%d%s", ok, nt,
                 skipped ? " (not completed/failed)" : "");
        ap->team_note_err = ok == 0;
    }
}

/* Export the visible team view (filtered, sorted, grouped order) and copy it
 * to the yank ring. */
static void team_export_build(App *ap) {
    size_t n = ap->team_view_n;
    UxTeamAgent *v = xcalloc(n ? n : 1, sizeof *v);
    for (size_t i = 0; i < n; i++) {
        JVal *a = j_arr_get(ap->team, (size_t)ap->team_view[i]);
        v[i].name = j_as_str(j_obj_get(a, "name"), "");
        v[i].status = j_as_str(j_obj_get(a, "status"), "");
        v[i].parent = j_as_str(j_obj_get(a, "parent"), "");
        v[i].task = j_as_str(j_obj_get(a, "task"), "");
        v[i].elapsed = j_as_long(j_obj_get(a, "elapsed_seconds"), 0);
        v[i].queued = (int)j_as_long(j_obj_get(a, "pending_messages"), 0);
        v[i].note = agent_note(ap, v[i].name);
    }
    free(ap->team_export_text);
    ap->team_export_text = ux_team_roster(v, n, ap->team_export_format);
    ed_kill_push(ap->team_export_text);
    snprintf(ap->team_note, sizeof ap->team_note, "roster copied (%s, %zu agent%s)",
             ux_roster_format_name(ap->team_export_format), n, n == 1 ? "" : "s");
    ap->team_note_err = 0;
    free(v);
}

/* Parse the pasted roster and show a read-only diff; never touches agents. */
static void team_import_apply(App *ap) {
    UxRosterEntry rows[64];
    size_t nr = 0;
    char err[128] = "";
    free(ap->team_import_diff);
    ap->team_import_diff = NULL;
    ap->team_import_n = 0;
    if (!ap->team_import_raw) return;
    if (ux_roster_parse_policy(ap->team_import_raw, rows, 64, &nr, err, sizeof err,
                               ap->team_import_warn, sizeof ap->team_import_warn,
                               ap->team_dup_policy) != 0) {
        ap->team_import_diff = xstrdupf("Import error: %s", err[0] ? err : "could not parse roster");
        return;
    }
    ap->team_import_n = nr < 64 ? nr : 64;
    memcpy(ap->team_import_rows, rows, ap->team_import_n * sizeof rows[0]);
    size_t n = ap->team ? j_arr_len(ap->team) : 0;
    UxTeamAgent *cur = xcalloc(n ? n : 1, sizeof *cur);
    for (size_t i = 0; i < n; i++) {
        JVal *a = j_arr_get(ap->team, i);
        cur[i].name = j_as_str(j_obj_get(a, "name"), "");
        cur[i].status = j_as_str(j_obj_get(a, "status"), "");
        cur[i].parent = j_as_str(j_obj_get(a, "parent"), "");
        cur[i].task = j_as_str(j_obj_get(a, "task"), "");
        cur[i].elapsed = j_as_long(j_obj_get(a, "elapsed_seconds"), 0);
        cur[i].queued = (int)j_as_long(j_obj_get(a, "pending_messages"), 0);
    }
    ap->team_import_diff = ux_roster_diff_fmt(cur, n, ap->team_import_rows,
                                               ap->team_import_n, ap->team_import_format);
    free(cur);
}

static void team_import_submit(App *ap) {
    free(ap->team_import_raw);
    ap->team_import_raw = xstrdup(ap->team_import_ed.buf.s);
    ap->team_dup_policy = UX_DUP_KEEP_FIRST;
    ap->team_import_format = UX_ROSTER_MD;
    team_import_apply(ap);
    ap->team_import_active = 0;
    ap->team_import_scroll = 0;
    ap->dirty = 1;
}

static void team_mark_acked(App *ap, const char *name) {
    if (!name || !*name || team_is_acked(ap, name) || ap->team_nack >= 32) return;
    snprintf(ap->team_ack[ap->team_nack++], sizeof ap->team_ack[0], "%s", name);
}

/* Open the selected team agent's own conversation, read-only. */
static void subagent_lines_clear(App *ap) {
    for (size_t i = 0; i < ap->subagent_nlines; i++) free(ap->subagent_lines[i]);
    free(ap->subagent_lines);
    ap->subagent_lines = NULL;
    ap->subagent_nlines = 0;
}

static void subagent_line_add(App *ap, const char *text) {
    ap->subagent_lines = xrealloc(ap->subagent_lines,
                                  (ap->subagent_nlines + 1) * sizeof *ap->subagent_lines);
    ap->subagent_lines[ap->subagent_nlines++] = xstrdup(text ? text : "");
}

static void subagent_lines_build(App *ap) {
    subagent_lines_clear(ap);
    size_t nm = j_arr_len(ap->subagent_hist);
    for (size_t i = 0; i < nm; i++) {
        JVal *m = j_arr_get(ap->subagent_hist, i);
        const char *type = j_as_str(j_obj_get(m, "type"), "agent");
        const char *text = j_as_str(j_obj_get(m, "text"), "");
        const char *prefix = "· ";
        if (!strcmp(type, "user")) prefix = "❯ ";
        else if (!strcmp(type, "agent")) prefix = "● ";
        else if (!strcmp(type, "activity")) prefix = "⏺ ";
        else if (!strcmp(type, "error")) prefix = "✗ ";
        const char *p = text;
        int first = 1;
        do {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            char *raw = xstrndup(p, len);
            char *line = first ? xstrdupf("%s%s", prefix, raw) : xstrdupf("  %s", raw);
            subagent_line_add(ap, line);
            free(line);
            free(raw);
            first = 0;
            p = nl ? nl + 1 : NULL;
        } while (p);
    }
    if (ap->subagent_nmsg) {
        subagent_line_add(ap, "");
        subagent_line_add(ap, "Messages");
        for (int i = 0; i < ap->subagent_nmsg; i++) {
            char line[700];
            ux_subagent_msg_line((long)ap->subagent_msg[i].ts,
                                 ap->subagent_msg[i].status,
                                 ap->subagent_msg[i].text, line, sizeof line);
            subagent_line_add(ap, line);
        }
    }
}

/* Record the outcome of a composer send and fold it into the transcript. */
static void subagent_msg_record(App *ap, const char *status, const char *text) {
    if (!text || !*text) return;
    if (ap->subagent_nmsg >= 32) {   /* keep the newest 31 */
        memmove(&ap->subagent_msg[0], &ap->subagent_msg[1],
                31 * sizeof ap->subagent_msg[0]);
        ap->subagent_nmsg = 31;
    }
    SubagentMsg *m = &ap->subagent_msg[ap->subagent_nmsg++];
    snprintf(m->text, sizeof m->text, "%s", text);
    snprintf(m->status, sizeof m->status, "%s", status);
    m->ts = (long)(now_ms() / 1000);
    subagent_lines_build(ap);
}

static int subagent_last_failed(App *ap) {
    for (int i = ap->subagent_nmsg - 1; i >= 0; i--)
        if (!strcmp(ap->subagent_msg[i].status, "failed")) return i;
    return -1;
}

static JVal *team_agent_by_name(App *ap, const char *name) {
    for (size_t i = 0; ap->team && name && i < j_arr_len(ap->team); i++) {
        JVal *a = j_arr_get(ap->team, i);
        if (!strcmp(j_as_str(j_obj_get(a, "name"), ""), name)) return a;
    }
    return NULL;
}

/* Refresh the team snapshot after an action and mirror the viewed agent's
 * status/elapsed into the transcript header. */
static void subagent_refresh(App *ap) {
    if (!ap->cur) return;
    j_free(ap->team);
    ap->team = tui_team_fetch(ap->cur);
        team_refresh_view(ap);
    JVal *a = team_agent_by_name(ap, ap->subagent_name);
    snprintf(ap->subagent_status, sizeof ap->subagent_status, "%s",
             j_as_str(j_obj_get(a, "status"), "?"));
    ap->subagent_elapsed = j_as_long(j_obj_get(a, "elapsed_seconds"), 0);
}

/* Open one team agent's transcript read-only. Called for the selected row,
 * a parent/lead jump, or a child cycle. */
static void open_subagent_named(App *ap, const char *name) {
    if (!ap->cur || !name || !*name) return;
    JVal *a = team_agent_by_name(ap, name);
    if (!a) return;
    JVal *hist = tui_agent_history(ap->cur, name);
    if (!hist) {
        snprintf(ap->team_note, sizeof ap->team_note, "could not open %s's transcript", name);
        ap->team_note_err = 1;
        return;
    }
    j_free(ap->subagent_hist);
    ap->subagent_hist = hist;
    snprintf(ap->subagent_name, sizeof ap->subagent_name, "%s", name);
    snprintf(ap->subagent_parent, sizeof ap->subagent_parent, "%s",
             j_as_str(j_obj_get(a, "parent"), ""));
    ap->subagent_elapsed = j_as_long(j_obj_get(a, "elapsed_seconds"), 0);
    snprintf(ap->subagent_status, sizeof ap->subagent_status, "%s",
             j_as_str(j_obj_get(a, "status"), "?"));
    ap->subagent_stop_armed = 0;
    ap->subagent_off = 0;
    ap->subagent_match = -1;
    ap->subagent_query[0] = 0;
    ap->subagent_search_active = 0;
    ap->subagent_follow = 1;
    ap->subagent_new_lines = 0;
    free(ap->subagent_summary);
    ap->subagent_summary = NULL;
    subagent_lines_build(ap);
    ap->state = ST_SUBAGENT;
    ap->dirty = 1;
}

size_t app_agent_rows(App *ap, UxAgentRow *out, int *done) {
    TuiSession *t = ap->cur;
    *done = 0;
    if (!t || !t->attached || ap->state != ST_CONVERSATION || ap->opening) return 0;
    return ux_agent_rows(t->agents, now_ms() - t->agents_at, t->agents_gone, out, FOOT_AGENTS_MAX, done);
}

int app_background(App *ap, char *buf, size_t n) {
    const TuiSession *t = ap->cur;
    buf[0] = 0;
    if (!t || !t->attached || ap->state != ST_CONVERSATION || ap->opening) return 0;
    const struct { int n; const char *name; } K[] = { { t->bg_commands, "shell" }, { t->bg_monitors, "monitor" }, { t->bg_calls, "MCP call" } };
    int all = 0;
    for (int i = 0; i < 3; i++) {
        size_t len = strlen(buf);
        if (K[i].n) snprintf(buf + len, n - len, "%s%d %s%s", len ? " · " : "", K[i].n, K[i].name, K[i].n == 1 ? "" : "s");
        all += K[i].n;
    }
    return all;
}

/* The board of all agents, with messages, notes and rosters. */
static void board_open(App *ap) {
    j_free(ap->team);
    ap->team = tui_team_fetch(ap->cur);
    team_refresh_view(ap);
    ap->team_sel = 0;
    ap->state = ST_TEAM;
}

static void open_subagent(App *ap) {
    JVal *a = team_selected_agent(ap);
    if (!a) return;
    ap->subagent_child_idx = 0;
    open_subagent_named(ap, j_as_str(j_obj_get(a, "name"), ""));
}

static int subagent_find_match(App *ap, int from, int dir) {
    if (!ap->subagent_query[0] || ap->subagent_nlines == 0) return -1;
    int n = (int)ap->subagent_nlines;
    for (int step = 1; step <= n; step++) {
        int idx = ((from + dir * step) % n + n) % n;
        if (strcasestr(ap->subagent_lines[idx], ap->subagent_query)) return idx;
    }
    return -1;
}

static void subagent_open_parent(App *ap) {
    if (!ap->subagent_parent[0]) {
        snprintf(ap->subagent_note, sizeof ap->subagent_note, "already at the lead agent");
        return;
    }
    open_subagent_named(ap, ap->subagent_parent);
}

static void subagent_open_root(App *ap) {
    for (size_t i = 0; ap->team && i < j_arr_len(ap->team); i++) {
        JVal *a = j_arr_get(ap->team, i);
        if (j_as_long(j_obj_get(a, "delegation_depth"), 0) == 0) {
            open_subagent_named(ap, j_as_str(j_obj_get(a, "name"), ""));
            return;
        }
    }
}

static void subagent_cycle_child(App *ap, int dir) {
    const char *kids[32];
    int nk = 0;
    for (size_t i = 0; ap->team && i < j_arr_len(ap->team) && nk < 32; i++) {
        JVal *a = j_arr_get(ap->team, i);
        const char *name = j_as_str(j_obj_get(a, "name"), "");
        if (strcmp(j_as_str(j_obj_get(a, "parent"), ""), ap->subagent_name) == 0 && name[0])
            kids[nk++] = name;
    }
    if (nk == 0) {
        snprintf(ap->subagent_note, sizeof ap->subagent_note, "no child agents");
        return;
    }
    ap->subagent_child_idx = ((ap->subagent_child_idx + dir) % nk + nk) % nk;
    open_subagent_named(ap, kids[ap->subagent_child_idx]);
}

/* Build/copy the summary in the current format; S toggles it, F re-renders. */
static void subagent_build_summary(App *ap) {
    JVal *a = team_agent_by_name(ap, ap->subagent_name);
    free(ap->subagent_summary);
    ap->subagent_summary = ux_subagent_summary(
        ap->subagent_name,
        j_as_str(j_obj_get(a, "status"), "?"),
        ap->subagent_elapsed,
        j_as_str(j_obj_get(a, "task"), ""),
        (const char *const *)ap->subagent_lines,
        ap->subagent_nlines, ap->subagent_summary_format);
    ed_kill_push(ap->subagent_summary);
    snprintf(ap->subagent_note, sizeof ap->subagent_note,
             "summary copied (%s) · s saves · S clears",
             ux_summary_format_name(ap->subagent_summary_format));
}

/* Merge a fresh conversation snapshot into the open transcript. Follow mode
 * jumps to the newest line; paused mode keeps the viewport and counts what
 * arrived, like Claude's "new lines" indicator. */
static void apply_subagent_history(App *ap, JVal *hist) {
    if (!hist) return;
    j_free(ap->subagent_hist);
    ap->subagent_hist = hist;
    size_t old = ap->subagent_nlines;
    subagent_lines_build(ap);
    size_t added = ap->subagent_nlines > old ? ap->subagent_nlines - old : 0;
    if (added) {
        if (ap->subagent_follow) ap->subagent_off = 0;
        else {
            ap->subagent_off += (int)added;
            ap->subagent_new_lines += (int)added;
        }
    }
    if (ap->subagent_query[0])
        ap->subagent_match = subagent_find_match(ap, ap->subagent_match, 1);
    ap->dirty = 1;
}

/* ---- user keybindings (settings "keybindings") ---- */

static int key_binding_index(App *ap, const Key *k) {
    for (int i = 0; i < ap->cfg.nkeybindings; i++) {
        const KeyBindingDef *b = &ap->cfg.keybindings[i];
        if (b->code != k->code) continue;
        if ((k->code == K_CHAR || k->code == K_ALT) && b->cp != k->cp) continue;
        return i;
    }
    return -1;
}

static void run_key_binding(App *ap, const char *action) {
    if (!strcmp(action, "hub")) {
        hub_enter(ap);
        if (ap->hub_details) hub_fetch_agents(ap);
    } else if (!strcmp(action, "transcript")) {
        if (ap->state == ST_TRANSCRIPT) ap->state = ST_CONVERSATION;
        else if (ap->cur) { ap->state = ST_TRANSCRIPT; ap->transcript_off = 0; }
        ap->dirty = 1;
    } else if (!strcmp(action, "search")) {
        if (ap->state == ST_CONVERSATION) search_start(ap);
    } else if (!strcmp(action, "model")) {
        app_build_model_popup(ap);
    } else if (!strcmp(action, "tasks")) {
        bg_open(ap);
    } else if (!strcmp(action, "paste_yank")) {
        paste_yank(ap);
    }
}
/* Pointer motion highlights the row under the cursor: the same hit-test
 * tables the click path uses, so hover and click never disagree. */
static void dispatch_mouse_move(App *ap, Key *k) {
    int y = (int)(k->cp >> 16);
    if (ap->popup.kind != POPUP_NONE) {
        int pick = ux_hit_target(y, ap->popup_hit_y, ap->popup_hit_idx, ap->popup_hit_n);
        if (pick >= 0 && pick != ap->popup.sel) { ap->popup.sel = pick; ap->dirty = 1; }
    } else if (ap->state == ST_TASKS) {
        int row = ux_hit_target(y, ap->tasks_hit_y, ap->tasks_hit_row, ap->tasks_hit_n);
        if (row >= 0 && row != ap->tasks_sel) { ap->tasks_sel = row; ap->dirty = 1; }
    } else if (ap->state == ST_AGENTS_HUB) {
        for (size_t i = 0; i < ap->hub_rows_n; i++) {
            HubRow *row = &ap->hub_rows[i];
            if (row->header || row->screen_y != y) continue;
            if (ap->hub_sel != (int)i) { ap->hub_sel = (int)i; ap->dirty = 1; }
            break;
        }
    } else if (ap->state == ST_APPROVAL) {
        for (int i = 0; i < 8; i++)
            if (ap->appr_opt_y[i] == y && ap->appr_sel != i) { ap->appr_sel = i; ap->dirty = 1; break; }
    }
}

/* Ctrl+Z: hand the terminal back, stop the process, and repaint after the
 * shell resumes us. In an orphaned process group the stop is discarded by the
 * kernel, so resume still runs immediately. */
static void app_suspend(App *ap) {
    term_suspend();
    fflush(stdout);
    signal(SIGTSTP, SIG_DFL);
    raise(SIGTSTP);
    term_resume();
    ap->dirty = 1;
}

/* Model for the sessions this window starts next. */
static void hub_model_picker(App *ap) {
    app_build_model_popup_ex(ap, 1);
    ap->hub_model_pick = 1;
    ap->hub_note[0] = 0;
    ap->dirty = 1;
}

/* The hub's prompt: what is typed there is a task for a new session. */
static void hub_compose(App *ap) {
    if (!ap->new_draft_kept) ed_clear(&ap->new_ed);
    ap->new_draft_kept = 0;
    ap->state = ST_NEW_AGENT;
    ap->dirty = 1;
}

static void compose_paste(App *ap) {
    size_t len = 0;
    const char *paste = term_paste(&len);
    if (paste && len) ed_insert(&ap->new_ed, paste, len);
    ap->dirty = 1;
}

/* The few commands that make sense without a session; the rest of the "/"
 * text is a prompt like any other (skills). Returns 1 when it ran one. */
/* The menu of what is typed: those commands and the skills, whose name begins
 * with it, then those that have it in their name. */
static void hub_menu(App *ap) {
    const Editor *e = &ap->new_ed;
    const char *typed = e->buf.len ? e->buf.s : "";
    if (ap->popup.kind == POPUP_HUB) app_popup_close(ap);
    if (ap->state != ST_NEW_AGENT || ap->opening || *typed != '/' || typed[strcspn(typed, " \n")] || run_options()->no_commands) return;
    size_t own = sizeof HUB_COMMANDS / sizeof *HUB_COMMANDS, all = own + ap->skills.n, n = 0;
    char **items = xmalloc((all + 1) * sizeof *items), **descs = xmalloc((all + 1) * sizeof *descs);
    for (int later = 0; later < 2; later++) {
        size_t from = n;
        for (size_t i = 0; i < all; i++) {
            const Skill *sk = i < own ? NULL : &ap->skills.v[i - own];
            if (sk && !skills_menu_visible(sk)) continue;
            char *name = sk ? xstrdupf("/%s", sk->name) : xstrdup(HUB_COMMANDS[i]);
            int first = !strncasecmp(name, typed, e->buf.len);
            if (later ? first || !strcasestr(name, typed + 1) : !first) { free(name); continue; }
            char *said = sk ? skills_menu_desc(sk) : NULL;
            const char *about = sk ? said ? said : sk->desc : "";
            for (size_t k = 0; !sk && k < ux_command_count(); k++)
                if (!strcmp(ux_command_at(k)->name, name)) { about = ux_command_at(k)->desc; break; }
            size_t at = n++;
            for (; at > from && strcasecmp(items[at - 1], name) > 0; at--) { items[at] = items[at - 1]; descs[at] = descs[at - 1]; }
            items[at] = name;
            descs[at] = xstrdupf("%s · %s", sk ? "skill" : "command", about ? about : "");
            free(said);
        }
    }
    popup_set_owned(ap, POPUP_HUB, items, descs, n);
    if (!n) app_popup_close(ap);
}

/* 1: the key was for the menu */
static int hub_menu_key(App *ap, int key) {
    Popup *p = &ap->popup;
    if (p->kind != POPUP_HUB || !p->n) return 0;
    int n = (int)p->n;
    if (key == K_UP) p->sel = (p->sel + n - 1) % n;
    else if (key == K_DOWN) p->sel = (p->sel + 1) % n;
    else if (key == K_ESC) app_popup_close(ap);
    else if (key == K_TAB) app_popup_accept(ap);
    else if (key == K_ENTER) {
        const char *pick = p->items[p->sel];
        int whole = hub_own_command(pick) || !strcmp(pick, ap->new_ed.buf.s);
        app_popup_accept(ap);
        if (whole) return 0;            /* it is sent */
    } else return 0;
    ap->dirty = 1;
    return 1;
}

static int hub_command(App *ap, const char *text) {
    if (run_options()->no_commands) return 0;
    if (!strcmp(text, "/trust")) trust_manager_open(ap);
    else if (!strcmp(text, "/exit") || !strcmp(text, "/quit")) ap->state = ST_EXIT;
    else if (!strcmp(text, "/resume")) app_open_resume_picker(ap);
    else if (!strcmp(text, "/help")) { ap->state = ST_AGENTS_HUB; app_show_help(ap); }
    else if (!strcmp(text, "/model")) {
        ap->state = ST_AGENTS_HUB;
        hub_model_picker(ap);
    } else return 0;
    ap->dirty = 1;
    return 1;
}

/* ---- keybindings.json ---- */

/* The contexts that are active now. *typing: a text field other than the
 * prompt has the focus, or the view takes any character as text. */
static unsigned key_contexts(const App *ap, int *typing) {
    const Popup *p = &ap->popup;
    *typing = 0;
    if (ux_selection_active(&ap->sel)) {        /* letters are its commands, or a text it asks for */
        *typing = 1;
        return ap->sel_replace_active || ap->sel_pattern_active ? 0 : KC_SCROLL | KC_SELECTION;
    }
    switch (ap->state) {
        case ST_CONVERSATION:
            if (!ap->cur) return 0;
            if (ap->search_active) { *typing = 1; return KC_GLOBAL | KC_SEARCH; }
            switch (p->kind) {
                case POPUP_NONE: return KC_GLOBAL | KC_CHAT | KC_TASK | KC_SCROLL;
                case POPUP_COMMANDS: case POPUP_FILES: case POPUP_EMOJI: case POPUP_SHELL:
                    return KC_GLOBAL | KC_CHAT | KC_TASK | KC_SCROLL | KC_AUTOCOMPLETE;
                case POPUP_THEME: *typing = p->theme_mode == 2; return KC_GLOBAL | KC_THEME | KC_SELECT;
                case POPUP_SETTINGS: *typing = p->searching; return KC_GLOBAL | KC_SETTINGS;
                case POPUP_MODEL: return KC_GLOBAL | KC_MODEL | KC_SELECT;
                case POPUP_EFFORT: return KC_GLOBAL | KC_EFFORT | KC_SELECT;
                case POPUP_PROFILES:
                    *typing = p->profile_searching || p->profile_mode == 1 || p->profile_mode == 2;
                    return KC_GLOBAL | KC_SELECT;
                default: return KC_GLOBAL | KC_SELECT;
            }
        case ST_APPROVAL:
            *typing = ap->appr_comment_open || form_open(ap);
            return KC_GLOBAL | KC_CONFIRMATION | KC_PERMISSION | KC_TABS | KC_KILL_AGENTS;
        case ST_TRANSCRIPT: return KC_GLOBAL | KC_TRANSCRIPT;
        case ST_HELP: return KC_GLOBAL | KC_HELP;
        case ST_CHANGE_REVIEW: return KC_GLOBAL | KC_DIFF;
        case ST_REWIND: *typing = ap->rewind_open; return KC_GLOBAL | KC_MESSAGES | KC_SELECT;
        case ST_RESUME: *typing = 1; return KC_GLOBAL | KC_SELECT;
        case ST_TASKS: case ST_TEAM: case ST_TRUST_MANAGER: case ST_SKILLS: case ST_SUBAGENT:
            *typing = 1;                                    /* letters are their commands */
            return KC_GLOBAL | KC_SELECT;
        case ST_AGENTS_HUB:
            *typing = 1;
            if (p->kind != POPUP_NONE) return KC_GLOBAL | KC_SELECT;
            return KC_GLOBAL | KC_AGENTS | (ap->rename_active || ap->hub_spawn_active || ap->hub_reply_active ||
                                            ap->hub_filter_active ? 0 : KC_EDITOR);
        case ST_NEW_AGENT: *typing = 1; return KC_GLOBAL | KC_EDITOR;
        case ST_PANEL: *typing = 1; return KC_GLOBAL | KC_SELECT | KC_TABS;
        default: return 0;                                  /* the questions of trust: nothing changes there */
    }
}

/* What runs goes to the background, and the turn goes on. */
static void background_now(App *ap) {
    if (!ap->cur) return;
    int moved = tui_move_work(ap->cur);
    if (moved < 0) toast(ap, UX_TOAST_ERROR, "The session did not take the request.");
    else if (!moved) toast(ap, UX_TOAST_TURN_DONE, "Nothing is running that can go to the background.");
    else toast(ap, UX_TOAST_BACKGROUND, "Moved to the background (/tasks, then b).");
}

/* The draft waits its turn in any case, also while a suggestion is marked. */
static void queue_submit(App *ap) {
    if (!ap->cur) return;
    app_popup_close(ap);
    submit_input(ap);
}

static void send_now(App *ap) {
    TuiSession *t = ap->cur;
    if (!t) return;
    int shell = ed_shell_mode(&t->ed), busy = t->status == AG_WORKING || t->status == AG_WAITING, moved = 0;
    if (t->ed.buf.len) queue_submit(ap);
    if (shell || !busy || ap->cur != t) return;
    int sent = tui_send_now(t, &moved);
    if (sent < 0) toast(ap, UX_TOAST_ERROR, "The session did not take the request.");
    else if (!sent) toast(ap, UX_TOAST_TURN_DONE, "No message is queued.");
    else if (moved) toast(ap, UX_TOAST_BACKGROUND, "Moved to the background; messages are sent.");
}

/* Every agent but the main one, the first, that still works: pressed twice, they stop. */
static void kill_agents(App *ap) {
    TuiSession *t = ap->cur;
    int sure = ap->kill_agents_ms && now_ms() - ap->kill_agents_ms < 3000, n = 0;
    ap->kill_agents_ms = 0;
    JVal *all = t ? tui_team_fetch(t) : NULL;
    const JVal *list = all && all->t == J_ARR ? all : j_obj_get(all, "agents");
    for (size_t i = 1; i < j_arr_len(list); i++) {
        const JVal *a = j_arr_get(list, i);
        const char *name = j_as_str(j_obj_get(a, "name"), ""), *st = j_as_str(j_obj_get(a, "status"), "");
        if (!*name || (strcasecmp(st, "working") && strcasecmp(st, "Awaiting approval"))) continue;
        if (!sure || tui_team_op(t, "agent.stop", name) == 0) n++;
    }
    j_free(all);
    char msg[120];
    if (!n) snprintf(msg, sizeof msg, "No subagent is running.");
    else if (sure) snprintf(msg, sizeof msg, "%d subagent%s stopped.", n, n == 1 ? "" : "s");
    else {
        snprintf(msg, sizeof msg, "Press the same keys again to stop %d subagent%s.", n, n == 1 ? "" : "s");
        ap->kill_agents_ms = now_ms();
    }
    toast(ap, UX_TOAST_TURN_DONE, msg);
}

static void edit_prompt(App *ap) {
    if (ap->state == ST_CONVERSATION && ap->cur) {
        app_popup_close(ap);
        open_external_editor(ap, &ap->cur->ed);
        return;
    }
    if (ap->state == ST_AGENTS_HUB) hub_compose(ap);
    open_external_editor(ap, &ap->new_ed);
}

static void dispatch_key(App *ap, Key *k);

/* A key for the question of an MCP server. */
static void form_question(App *ap, TuiSession *t, const Key *k) {
    Form *f = t->form;
    ap->dirty = 1;
    if (k->code == K_PASTE) {
        size_t n = 0;
        const char *text = term_paste(&n);
        form_paste(f, text, n);
        return;
    }
    FormEnd end = form_key(f, k->code, k->cp);
    if (end == FORM_STAYS) return;
    if (end == FORM_ACCEPT && f->url) {
        if (strlen(f->url) > FORM_LINK_MAX) return;
        int opened = mcp_has_browser() && mcp_open_browser(f->url) == 0;
        sys_msg(ap, xstrdupf(opened ? "Opened in the browser: %s" : "Open this address in a browser: %s", f->url));
        tui_approve(t, 0);
    } else if (end == FORM_ACCEPT) {
        JVal *v = form_content(f);
        if (!v) return;
        char *json = j_dump(v);
        j_free(v);
        tui_approve_ex(t, 0, json);
        free(json);
    } else tui_reject_ex(t, end == FORM_DECLINE ? "declined" : NULL);
    ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
}

static void dispatch(App *ap, Key *k) {
    int typing;
    unsigned contexts = key_contexts(ap, &typing);
    if (k->code != K_MOUSEMOVE && !run_options()->safe) keymap_refresh();
    /* the names of settings.json, unless the file has something for the key */
    int kb = key_binding_index(ap, k);
    if (kb >= 0 && !keymap_pending() && !(contexts && keymap_names(k, contexts, typing))) {
        run_key_binding(ap, ap->cfg.keybindings[kb].action);
        return;
    }
    KeyResult r = { .act = KA_NONE };
    if (contexts) r = keymap_feed(k, contexts, typing, now_ms());
    switch (r.act) {
        case KA_NONE: if (term_plain_key(k)) dispatch_key(ap, k); break;
        case KA_DROP: ap->esc_arm = 0; break;
        case KA_KEY: dispatch_key(ap, &r.key); break;
        case KA_COMMAND: {
            char *line = xstrdup(r.command);        /* it may read the file again */
            app_do_command(ap, line);
            free(line);
            break;
        }
        case KA_REDRAW: term_clear_screen(); break;
        case KA_KILL_AGENTS: kill_agents(ap); break;
        case KA_QUEUE_SUBMIT: queue_submit(ap); break;
        case KA_SEND_NOW: send_now(ap); break;
        case KA_EDITOR: edit_prompt(ap); break;
        case KA_BACKGROUND: background_now(ap); break;
    }
    forget_command(ap);
    ap->dirty = 1;
}

/* /diff: through the files, or through the text of the open one. */
static void diff_move(App *ap, const TuiSession *t, int key, int full) {
    int page = term_h() - 8, n = (int)t->nch;
    if (!full && ap->diff_open) page /= 2;
    if (page < 1) page = 1;
    int by = key == K_UP ? -1 : key == K_DOWN ? 1 : key == K_PGUP ? -page : key == K_PGDN ? page
           : key == K_HOME ? -1000000 : 1000000;
    int *at = ap->diff_open ? &ap->diff_off : &ap->diff_sel;
    *at += by;
    if (ap->diff_open) {                        /* the last line is as far as it goes */
        n = 0;
        for (const char *p = ap->diff_sel < (int)t->nch ? t->changes[ap->diff_sel].diff_text : NULL; p && *p; n++) {
            p = strchr(p, '\n');
            if (p) p++;
        }
    }
    if (*at >= n) *at = n - 1;
    if (*at < 0) *at = 0;
}

static void dispatch_key(App *ap, Key *k) {
    if (k->code == CTRL_KEY('z')) { app_suspend(ap); return; }
    if (k->code == K_MOUSEMOVE) { dispatch_mouse_move(ap, k); return; }
    /* notices: click opens their target, Alt+X clears the stack */
    if (k->code == K_MOUSE) {
        int x = (int)(k->cp & 0xffff), y = (int)(k->cp >> 16);
        ap->mouse_press_x = x;
        ap->mouse_press_y = y;
        int idx = ux_toast_hit(&ap->toasts, x, y, ap->toast_y, term_w());
        if (idx < 0) {
            /* popup/menu/picker rows (commands, files, mentions, models) */
            if (ap->popup.kind != POPUP_NONE) {
                int pick = ux_hit_target(y, ap->popup_hit_y, ap->popup_hit_idx,
                                         ap->popup_hit_n);
                if (pick < 0) return;
                int dbl = ux_is_double_click(ap->last_click_ms, ap->last_click_row,
                                             pick, now_ms());
                ap->last_click_ms = now_ms();
                ap->last_click_row = pick;
                ap->popup.sel = pick;
                ap->dirty = 1;
                if (dbl) app_popup_accept(ap);
                return;
            }
            /* task manager rows */
            if (ap->state == ST_TASKS) {
                int row = ux_hit_target(y, ap->tasks_hit_y, ap->tasks_hit_row,
                                        ap->tasks_hit_n);
                if (row < 0) return;
                int key = 1000 + row;        /* distinct from popup indices */
                int dbl = ux_is_double_click(ap->last_click_ms, ap->last_click_row,
                                             key, now_ms());
                ap->last_click_ms = now_ms();
                ap->last_click_row = key;
                ap->tasks_sel = row;
                ap->dirty = 1;
                if (dbl) {                  /* same as the row action key */
                    Key xk = { .code = K_CHAR, .cp = 'x' };
                    dispatch_key(ap, &xk);
                }
                return;
            }
            /* conversation: click a tool row to expand it, a link to copy it */
            if (ap->state == ST_CONVERSATION && ap->cur) {
                int line = ux_hit_target(y, ap->conv_hit_y, ap->conv_hit_line, ap->conv_hit_n);
                if (line < 0) return;
                const char *link = conv_line_link(&ap->cur->conv, (size_t)line);
                int mi = conv_line_msg(&ap->cur->conv, (size_t)line);
                if (link && *link && ux_link_scheme_allowed(link)) {
                    const char *scheme = ux_link_scheme(link);
                    char kind[24];
                    snprintf(kind, sizeof kind, "%s link", scheme ? scheme : "text");
                    ux_yank_push(&ap->yank, link, kind);
                    UxClipMode mode = ux_clip_mode(ap->cfg.clipboard, term_osc52_enabled());
                    if (mode == UX_CLIP_OSC52) term_copy(link);
                    char fb[128];
                    ux_copy_feedback(kind, mode, fb, sizeof fb);
                    toast(ap, UX_TOAST_TURN_DONE, fb);
                    return;
                }
                if (mi >= 0) {
                    Msg *m = ap->cur->conv.msgs[mi];
                    if (m->type == MSG_ACTIVITY || m->type == MSG_THINKING) {
                        m->force_expand = !m->force_expand;
                        m->dirty = 1;
                        ap->dirty = 1;
                    }
                }
                return;
            }
            /* rows and dialog options: click selects, double click acts */
            if (ap->state == ST_AGENTS_HUB) {
                for (size_t i = 0; i < ap->hub_rows_n; i++) {
                    HubRow *row = &ap->hub_rows[i];
                    if (row->header || row->screen_y != y) continue;
                    int dbl = ux_is_double_click(ap->last_click_ms, ap->last_click_row,
                                                 (int)i, now_ms());
                    ap->last_click_ms = now_ms();
                    ap->last_click_row = (int)i;
                    ap->hub_sel = (int)i;
                    if (ap->hub_details) hub_fetch_agents(ap);
                    ap->dirty = 1;
                    if (dbl && row->sess && row->sess->responds)
                        attach_and_open(ap, row->sess);
                    return;
                }
                return;
            }
            if (ap->state == ST_APPROVAL) {
                for (int i = 0; i < 8; i++) {
                    if (ap->appr_opt_y[i] != y) continue;
                    int dbl = ux_is_double_click(ap->last_click_ms, ap->last_click_row,
                                                 i, now_ms());
                    ap->last_click_ms = now_ms();
                    ap->last_click_row = i;
                    ap->appr_sel = i;
                    ap->dirty = 1;
                    if (dbl) {
                        Key enter = { .code = K_ENTER, .cp = 0 };
                        dispatch_key(ap, &enter);
                    }
                    return;
                }
                return;
            }
            return;
        }
        char target[96];
        snprintf(target, sizeof target, "%s", ap->toasts.v[idx].action);
        ux_toast_dismiss(&ap->toasts, ap->toasts.v[idx].kind);
        ap->dirty = 1;
        if (target[0]) {
            TuiSession *t = app_session_by_id(ap, target);
            if (t && t->responds) attach_and_open(ap, t);
            else ap->state = ST_AGENTS_HUB;
        }
        return;
    }
    if (k->code == K_ALT && k->cp == 'x') {
        if (ux_toast_dismiss_all(&ap->toasts)) ap->dirty = 1;
        return;
    }
    if (k->code == K_ALT && k->cp == 'c' &&
        (ap->state == ST_CONVERSATION || ap->state == ST_APPROVAL ||
         ap->state == ST_TASKS || ap->state == ST_HELP ||
         ap->state == ST_TRANSCRIPT)) {
        copy_current_block(ap);
        return;
    }
    if (k->code == K_MOUSEDRAG) {
        /* press-drag: starts a selection when none is active */
        if (ap->state == ST_CONVERSATION && ap->cur) {
            int x = (int)(k->cp & 0xffff), y = (int)(k->cp >> 16);
            if (!ux_selection_active(&ap->sel)) {
                selection_begin(ap);
                ux_selection_start(&ap->sel,
                    conversation_offset_at(ap, ap->mouse_press_x, ap->mouse_press_y));
            }
            ux_selection_head(&ap->sel, conversation_offset_at(ap, x, y));
            int delta = ux_drag_autoscroll(y, 1, term_h() - 2);
            if (delta) {
                ap->cur->conv.scroll_off -= delta;
                if (ap->cur->conv.scroll_off < 0) ap->cur->conv.scroll_off = 0;
            }
            ap->dirty = 1;
        }
        return;
    }
    if (k->code == K_MOUSEREL) return;   /* selection stays for y / esc */

    if (ux_selection_active(&ap->sel)) {
        char ch = k->code == K_CHAR ? (char)k->cp : 0;
        if (ap->sel_replace_active) {    /* replace prompt owns the keys */
            if (k->code == K_ESC) {
                ap->sel_replace_active = 0;
            } else if (k->code == K_ENTER) {
                selection_replace(ap, 0);
            } else if (k->code == K_TAB) {
                selection_replace(ap, 1);
            } else if (k->code == K_BSP) {
                if (ap->sel_replace.len) {
                    ap->sel_replace.len--;
                    ap->sel_replace.s[ap->sel_replace.len] = 0;
                }
            } else if (k->code == K_CHAR) {
                sb_add_cp(&ap->sel_replace, k->cp);
            }
            ap->dirty = 1;
            return;
        }
        if (ap->sel_pair_active) {       /* custom surround pair */
            if (k->code == K_ESC) {
                ap->sel_pair_active = 0;
            } else if (k->code == K_ENTER) {
                const char *pair = ap->sel_pair.s ? ap->sel_pair.s : "";
                size_t pl = strlen(pair);
                if (pl >= 2) {
                    char open[2] = { pair[0], 0 }, close[2] = { pair[pl - 1], 0 };
                    selection_apply_multi(ap,
                        ux_multisel_surround(&ap->sel, ap->multi, ap->nmulti,
                                             ap->sel_text.s, open, close),
                        "surrounded");
                } else {
                    toast(ap, UX_TOAST_ERROR, "type a pair like <>");
                }
                ap->sel_pair_active = 0;
            } else if (k->code == K_BSP) {
                if (ap->sel_pair.len) {
                    ap->sel_pair.len--;
                    ap->sel_pair.s[ap->sel_pair.len] = 0;
                }
            } else if (k->code == K_CHAR) {
                sb_add_cp(&ap->sel_pair, k->cp);
            }
            ap->dirty = 1;
            return;
        }
        if (ap->sel_pattern_active) {    /* regex prompt owns the keys */
            if (k->code == K_ESC) {
                ap->sel_pattern_active = 0;
            } else if (k->code == K_ENTER) {
                snprintf(ap->sel_regex, sizeof ap->sel_regex, "%s",
                         ap->sel_pattern.s ? ap->sel_pattern.s : "");
                ap->sel_match_count = ux_regex_count(ap->sel_text.s, ap->sel_regex, 200);
                size_t ma = 0, mb = 0;
                char rerr[128] = "";
                int r = ux_regex_find(ap->sel_text.s, ap->sel_regex, ap->sel.head, 1,
                                      &ma, &mb, rerr, sizeof rerr);
                if (r == 1) { ux_selection_start(&ap->sel, ma); ux_selection_head(&ap->sel, mb); }
                else if (r < 0) toast(ap, UX_TOAST_ERROR, rerr);
                else toast(ap, UX_TOAST_ERROR, "no match");
                ap->sel_pattern_active = 0;
            } else if (k->code == K_BSP) {
                if (ap->sel_pattern.len) {
                    ap->sel_pattern.len--;
                    ap->sel_pattern.s[ap->sel_pattern.len] = 0;
                }
            } else if (k->code == K_CHAR) {
                sb_add_cp(&ap->sel_pattern, k->cp);
            }
            ap->dirty = 1;
            return;
        }
        if (k->code == K_ESC) {
            ux_selection_cancel(&ap->sel);
        } else if (ch == 'y' || ch == 'Y') {
            selection_copy(ap);
        } else if (k->code == K_LEFT || ch == 'h') {
            ux_selection_move(&ap->sel, ap->sel_text.s, -1, UX_SEL_CHAR);
        } else if (k->code == K_RIGHT || ch == 'l') {
            ux_selection_move(&ap->sel, ap->sel_text.s, 1, UX_SEL_CHAR);
        } else if (k->code == K_UP || ch == 'k') {
            ux_selection_move(&ap->sel, ap->sel_text.s, -1, UX_SEL_LINE);
        } else if (k->code == K_DOWN || ch == 'j') {
            ux_selection_move(&ap->sel, ap->sel_text.s, 1, UX_SEL_LINE);
        } else if (k->code == K_HOME || k->code == K_END) {
            size_t from = ap->sel.head, to = from;
            ux_line_range(ap->sel_text.s, from, &from, &to);
            ux_selection_head(&ap->sel, k->code == K_HOME ? from : to);
        } else if (ch == 'w') {
            ux_selection_move(&ap->sel, ap->sel_text.s, 1, UX_SEL_WORD);
        } else if (ch == 'b') {
            ux_selection_move(&ap->sel, ap->sel_text.s, -1, UX_SEL_WORD);
        } else if (ch == 'r' || ch == 'R') {
            ap->sel_pattern_active = 1;
            sb_clear(&ap->sel_pattern);
            char *sel = ux_selection_text(&ap->sel, ap->sel_text.s);
            if (sel) { sb_add(&ap->sel_pattern, sel); free(sel); }
        } else if (k->code == CTRL_KEY('d') || k->code == CTRL_KEY('k') ||
                   k->code == CTRL_KEY('j') || ch == 'J' || ch == 'S') {
            UxLineOp lop = k->code == CTRL_KEY('d') ? UX_LINE_DUP
                          : k->code == CTRL_KEY('k') ? UX_LINE_MOVE_UP
                          : k->code == CTRL_KEY('j') ? UX_LINE_MOVE_DOWN
                          : ch == 'J' ? UX_LINE_JOIN : UX_LINE_SPLIT;
            selection_apply_multi(ap,
                ux_multisel_line_op(&ap->sel, ap->multi, ap->nmulti, ap->sel_text.s, lop),
                ux_line_op_label(lop));
        } else if (ch == 'e' || ch == 't' || ch == 'V' || ch == 'F' || ch == 'B') {
            UxWhitespaceOp wop = ch == 'e' ? UX_WS_TRAILING
                               : ch == 't' ? UX_WS_TABS_TO_SPACES
                               : ch == 'V' ? UX_WS_SPACES_TO_TABS
                               : ch == 'B' ? UX_WS_COLLAPSE_BLANKS : UX_WS_CRLF_TO_LF;
            if (ch == 'F') {          /* normalize: pick the opposite ending */
                size_t a = 0, b = 0;
                int crlf = 0;
                if (ux_selection_range(&ap->sel, &a, &b))
                    for (size_t i = a; i < b && !crlf; i++)
                        if (ap->sel_text.s[i] == '\r') crlf = 1;
                wop = crlf ? UX_WS_CRLF_TO_LF : UX_WS_LF_TO_CRLF;
            }
            selection_apply_multi(ap,
                ux_multisel_whitespace(&ap->sel, ap->multi, ap->nmulti, ap->sel_text.s,
                                       wop, ap->cfg.tab_width),
                ux_ws_label(wop));
        } else if (ch == 'U' || ch == 'L' || ch == 'T' || ch == 'W' ||
                   ch == 'O' || ch == 'D') {
            static const struct { char key; UxTransform kind; } X[] = {
                { 'U', UX_XFORM_UPPER }, { 'L', UX_XFORM_LOWER },
                { 'T', UX_XFORM_TITLE }, { 'W', UX_XFORM_TRIM },
                { 'O', UX_XFORM_SORT },  { 'D', UX_XFORM_SORT_UNIQUE },
            };
            size_t a = 0, b = 0;
            if (!ux_selection_range(&ap->sel, &a, &b)) {
                toast(ap, UX_TOAST_ERROR, "nothing selected");
            } else {
                for (size_t i = 0; i < sizeof X / sizeof *X; i++) {
                    if (X[i].key != ch) continue;
                    if (ap->nmulti > 0) {
                        ux_undo_record(&ap->sel_undo, ap->sel_text.s,
                                       ap->sel.anchor, ap->sel.head);
                        char *next = ux_multisel_transform(&ap->sel, ap->multi,
                                                          ap->nmulti, ap->sel_text.s,
                                                          X[i].kind);
                        if (next) {
                            sb_clear(&ap->sel_text);
                            sb_add(&ap->sel_text, next);
                            free(next);
                            toast(ap, UX_TOAST_TURN_DONE, ux_transform_label(X[i].kind));
                        } else {
                            toast(ap, UX_TOAST_ERROR, "nothing to transform");
                        }
                    } else {
                        selection_apply_transform(ap,
                            ux_transform(ap->sel_text.s, a, b, X[i].kind), a, b, X[i].kind);
                    }
                    break;
                }
            }
        } else if (ch == 'G') {
            int added = ux_multisel_all(&ap->sel, ap->multi, &ap->nmulti,
                                        UX_SEL_MAX - 1, ap->sel_text.s);
            char fb[64];
            snprintf(fb, sizeof fb, added ? "%d more selection%s" : "no further occurrence",
                     added, added == 1 ? "" : "s");
            toast(ap, added ? UX_TOAST_TURN_DONE : UX_TOAST_ERROR, fb);
        } else if (ch == 'x') {
            if (ux_multisel_remove(ap->multi, &ap->nmulti, ap->nmulti - 1))
                toast(ap, UX_TOAST_TURN_DONE, "range removed");
            else
                toast(ap, UX_TOAST_ERROR, "no extra range to remove");
        } else if (k->code == K_ALTUP || k->code == K_ALTDOWN) {
            int idx = ux_multisel_vertical(&ap->sel, ap->multi, &ap->nmulti,
                                           UX_SEL_MAX - 1, ap->sel_text.s,
                                           k->code == K_ALTUP ? -1 : 1);
            if (idx < 0) toast(ap, UX_TOAST_ERROR, "no line there");
        } else if (ch == 'g') {
            int idx = ux_multisel_next(&ap->sel, ap->multi, &ap->nmulti,
                                       UX_SEL_MAX - 1, ap->sel_text.s);
            if (idx < 0) {
                toast(ap, UX_TOAST_ERROR, "no further occurrence");
            } else {
                char fb[48];
                snprintf(fb, sizeof fb, "%d selections", ap->nmulti + 1);
                toast(ap, UX_TOAST_TURN_DONE, fb);
            }
        } else if (ch == '(' || ch == '[' || ch == '{' || ch == '"' || ch == '\'') {
            const char *open = ch == '(' ? "(" : ch == '[' ? "[" : ch == '{' ? "{" : ch == '"' ? "\"" : "'";
            const char *close = ch == '(' ? ")" : ch == ']' ? "]" : ch == '}' ? "}" : open;
            selection_apply_multi(ap,
                ux_multisel_surround(&ap->sel, ap->multi, ap->nmulti, ap->sel_text.s,
                                     open, close), "surrounded");
        } else if (ch == '>') {
            selection_apply_multi(ap, ux_multisel_indent(&ap->sel, ap->multi, ap->nmulti,
                                                         ap->sel_text.s, 0), "indented");
        } else if (ch == '<') {
            selection_apply_multi(ap, ux_multisel_indent(&ap->sel, ap->multi, ap->nmulti,
                                                         ap->sel_text.s, 1), "outdented");
        } else if (ch == '#') {
            selection_apply_multi(ap, ux_multisel_comment(&ap->sel, ap->multi, ap->nmulti,
                                                          ap->sel_text.s, "# "),
                                  "comment toggled");
        } else if (ch == 'P') {
            ap->sel_pair_active = 1;
            sb_clear(&ap->sel_pair);
        } else if (ch == 'R') {
            if (!ap->sel_regex[0]) toast(ap, UX_TOAST_ERROR, "press r first to set a pattern");
            else { ap->sel_replace_active = 1; sb_clear(&ap->sel_replace); }
        } else if (ch == 'u' || k->code == CTRL_KEY('r')) {
            /* u undoes, Ctrl+R redoes; both keep the saved range */
            size_t ua = 0, ub = 0;
            char *prev = ch == 'u'
                ? ux_undo_prev(&ap->sel_undo, ap->sel_text.s, ap->sel.anchor,
                               ap->sel.head, &ua, &ub)
                : ux_redo_next(&ap->sel_undo, ap->sel_text.s, ap->sel.anchor,
                               ap->sel.head, &ua, &ub);
            if (prev) {
                sb_clear(&ap->sel_text);
                sb_add(&ap->sel_text, prev);
                free(prev);
                ux_selection_start(&ap->sel, ua);
                ux_selection_head(&ap->sel, ub);
                toast(ap, UX_TOAST_TURN_DONE, ch == 'u' ? "undo" : "redo");
            } else {
                toast(ap, UX_TOAST_ERROR, ch == 'u' ? "nothing to undo" : "nothing to redo");
            }
        } else if (ch == 'n' || ch == 'N') {
            if (!ap->sel_regex[0]) {
                toast(ap, UX_TOAST_ERROR, "no regex yet: press r to enter one");
            } else {
                size_t ma = 0, mb = 0;
                char rerr[128] = "";
                int dir = ch == 'n' ? 1 : -1;
                size_t from = dir > 0 ? ap->sel.head : ap->sel.anchor;
                int r = ux_regex_find(ap->sel_text.s, ap->sel_regex, from, dir,
                                      &ma, &mb, rerr, sizeof rerr);
                if (r == 1) { ux_selection_start(&ap->sel, ma); ux_selection_head(&ap->sel, mb); }
                else if (r < 0) toast(ap, UX_TOAST_ERROR, rerr);
                else toast(ap, UX_TOAST_ERROR, "no match");
            }
        } else if (ch == 'A') {
            ux_selection_all(&ap->sel, ap->sel_text.s);
        } else if (ch == 'a') {
            char *text = ap->nmulti > 0
                ? ux_multisel_text(&ap->sel, ap->multi, ap->nmulti, ap->sel_text.s)
                : ux_selection_text(&ap->sel, ap->sel_text.s);
            if (text) {
                ed_insert(active_editor(ap), text, strlen(text));
                toast(ap, UX_TOAST_TURN_DONE, "selection appended to the prompt");
                free(text);
            } else {
                toast(ap, UX_TOAST_ERROR, "nothing selected");
            }
            ux_selection_cancel(&ap->sel);
        } else if (ch == 's') {
            size_t ma = 0, mb = 0;
            if (ux_selection_find(&ap->sel, ap->sel_text.s, &ma, &mb)) {
                ux_selection_start(&ap->sel, ma);
                ux_selection_head(&ap->sel, mb);
            } else {
                toast(ap, UX_TOAST_ERROR, "no other match for the selection");
            }
        } else if (k->code == K_MOUSE_ALT) {
            int x = (int)(k->cp & 0xffff), y = (int)(k->cp >> 16);
            size_t off = conversation_offset_at(ap, x, y);
            size_t wa = off, wb = off;
            ux_word_range(ap->sel_text.s, off, &wa, &wb);
            if (ux_multisel_add(ap->multi, &ap->nmulti, UX_SEL_MAX - 1, wa, wb) < 0)
                toast(ap, UX_TOAST_ERROR, "selection limit reached");
        } else if (k->code == K_MOUSE) {
            /* click extends to the cell it landed on: same layout records as
             * the normal mouse path, so both stay consistent. A second and
             * third click take the word and the line. */
            int x = (int)(k->cp & 0xffff), y = (int)(k->cp >> 16);
            int count = ux_click_count(ap->last_click_ms, ap->last_click_row,
                                       ap->mouse_click_count, y, now_ms());
            ap->mouse_click_count = count;
            ap->last_click_ms = now_ms();
            ap->last_click_row = y;
            size_t off = conversation_offset_at(ap, x, y);
            size_t wa = off, wb = off;
            if (count >= 3) ux_line_range(ap->sel_text.s, off, &wa, &wb);
            else if (count == 2) ux_word_range(ap->sel_text.s, off, &wa, &wb);
            if (count >= 2) {
                ux_selection_start(&ap->sel, wa);
                ux_selection_head(&ap->sel, wb);
            } else {
                ux_selection_head(&ap->sel, off);
            }
        } else {
            ux_selection_cancel(&ap->sel);   /* any other key leaves visual mode */
        }
        ap->dirty = 1;
        return;
    }
    if (k->code == K_ALT && k->cp == 'v' &&
        (ap->state == ST_CONVERSATION || ap->state == ST_APPROVAL ||
         ap->state == ST_TASKS || ap->state == ST_HELP ||
         ap->state == ST_TRANSCRIPT)) {
        selection_begin(ap);
        return;
    }
    if (k->code == K_ALT && (k->cp == 'l' || k->cp == 'L')) {
        if (k->cp == 'L') {
            ux_yank_clear(&ap->yank);
            toast(ap, UX_TOAST_TURN_DONE, "yank ring cleared");
            ap->dirty = 1;
        } else {
            paste_yank(ap);
        }
        return;
    }
    /* Shift+Tab cycles the permission mode everywhere except in the
     * approval dialog (Tab amends) and the hub rename prompt (text input) */
    if (k->code == K_BTAB && ap->state != ST_APPROVAL &&
        !ap->rename_active && !ap->hub_spawn_active && !ap->hub_reply_active && !ap->hub_filter_active) {
        UxMode next = ap->mode;
        do next = ux_mode_next(next);   /* manual is never off */
        while (app_mode_off(ap, next, ap->cur ? ap->cur->project : ap->root));
        app_set_mode(ap, next);
        return;
    }
    /* wheel/touch scroll: same direction as Up/PgUp (older content) */
    if (k->code == K_WHEELUP || k->code == K_WHEELDOWN) {
        int dir = k->code == K_WHEELUP ? 1 : -1;
        if (ap->state == ST_TRANSCRIPT) {
            ap->transcript_off += 3 * dir;
            if (ap->transcript_off < 0) ap->transcript_off = 0;
        } else if (ap->state == ST_AGENTS_HUB && !ap->rename_active &&
                   !ap->hub_spawn_active && !ap->hub_reply_active &&
                   !ap->hub_filter_active && ap->popup.kind == POPUP_NONE) {
            hub_refresh(ap);
            ap->hub_sel -= dir;
            if (ap->hub_sel < 0) ap->hub_sel = 0;
            if (ap->hub_sel >= (int)ap->hub_rows_n)
                ap->hub_sel = ap->hub_rows_n ? (int)ap->hub_rows_n - 1 : 0;
            if (ap->hub_details) hub_fetch_agents(ap);
        } else if (ap->state == ST_RESUME && ap->resume_text) {
            ap->resume_text_top -= 3 * dir;
            if (ap->resume_text_top < 0) ap->resume_text_top = 0;
        } else if (ap->state == ST_RESUME) {
            ap->resume_sel -= dir;
            if (ap->resume_sel < 0) ap->resume_sel = 0;
            if (ap->resume_sel >= (int)ap->resume_m)
                ap->resume_sel = ap->resume_m ? (int)ap->resume_m - 1 : 0;
        } else if (ap->state == ST_CONVERSATION) {
            if (ap->popup.kind != POPUP_NONE) {
                ap->popup.sel -= dir;
                if (ap->popup.sel < 0) ap->popup.sel = 0;
                if (ap->popup.sel >= (int)ap->popup.n) ap->popup.sel = ap->popup.n ? (int)ap->popup.n - 1 : 0;
            } else if (ap->cur) {
                ap->cur->conv.scroll_off += 3 * dir;
                if (ap->cur->conv.scroll_off < 0) ap->cur->conv.scroll_off = 0;
            }
        }
        ap->dirty = 1;
        return;
    }
    if (ap->state != ST_CONVERSATION) arrow_only(k);
    switch (ap->state) {
        case ST_CONVERSATION: {
            size_t had = ap->cur ? ap->cur->ed.buf.len : 0;
            dispatch_conversation(ap, k);
            int walk = k->code == K_UP || k->code == K_DOWN || k->code == CTRL_KEY('p') || k->code == CTRL_KEY('n');
            int sent = k->code == K_ENTER || k->code == K_ALTENTER;
            if (ap->cur && !ap->cur->ed.buf.len && !sent && (had || walk)) ap->prompt_emptied_ms = now_ms();
            break;
        }
        case ST_TRUST_MANAGER: dispatch_trust_manager(ap, k); break;
        case ST_PLUGINS: dispatch_plugins(ap, k); break;
        case ST_SKILLS: dispatch_skills(ap, k); break;
        case ST_PANEL: dispatch_panel(ap, k); break;
        case ST_AGENTS_HUB: {
            size_t n = ap->nsess;
            if (ap->popup.kind != POPUP_NONE) {   /* hub model modal */
                switch (k->code) {
                    case K_UP:
                        if (ap->popup.sel > 0) ap->popup.sel--;
                        break;
                    case K_DOWN:
                        if (ap->popup.sel < (int)ap->popup.n - 1) ap->popup.sel++;
                        break;
                    case K_ENTER:
                    case K_TAB: app_popup_accept(ap); break;
                    case K_ESC: app_popup_close(ap); break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            int panel = ap->help_panel;             /* as at the prompt of a conversation */
            ap->help_panel = 0;
            if (panel) ap->dirty = 1;
            if (panel && k->code == K_ESC) break;
            hub_refresh(ap);
            n = ap->hub_rows_n;
            if (ap->hub_filter_active) {     /* Ctrl+F prompt owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->hub_filter_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->hub_filter_ed); break;
                    case K_DEL: ed_delete(&ap->hub_filter_ed); break;
                    case K_LEFT: ed_left(&ap->hub_filter_ed); break;
                    case K_RIGHT: ed_right(&ap->hub_filter_ed); break;
                    case K_HOME: ed_home(&ap->hub_filter_ed); break;
                    case K_END: ed_end(&ap->hub_filter_ed); break;
                    case CTRL_KEY('a'): ed_home(&ap->hub_filter_ed); break;
                    case CTRL_KEY('e'): ed_end(&ap->hub_filter_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->hub_filter_ed); break;
                    case CTRL_KEY('k'): ed_kill_end(&ap->hub_filter_ed); break;
                    case CTRL_KEY('w'): ed_kill_word(&ap->hub_filter_ed); break;
                    case CTRL_KEY('y'): ed_yank(&ap->hub_filter_ed); break;
                    case K_ENTER: ap->hub_filter_active = 0; break;
                    case K_ESC:
                        ap->hub_filter_active = 0;
                        ed_clear(&ap->hub_filter_ed);
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->hub_reply_active) {       /* Space prompt owns the keys */
                switch (k->code) {
                    case K_CHAR:
                        if (k->cp == ' ' && ap->hub_reply_ed.buf.len == 0) {
                            ap->hub_reply_active = 0;
                            ap->hub_note[0] = 0;
                        } else {
                            ed_insert_cp(&ap->hub_reply_ed, k->cp);
                        }
                        break;
                    case K_BSP: ed_backspace(&ap->hub_reply_ed); break;
                    case K_DEL: ed_delete(&ap->hub_reply_ed); break;
                    case K_LEFT: ed_left(&ap->hub_reply_ed); break;
                    case K_RIGHT: ed_right(&ap->hub_reply_ed); break;
                    case K_HOME: ed_home(&ap->hub_reply_ed); break;
                    case K_END: ed_end(&ap->hub_reply_ed); break;
                    case CTRL_KEY('a'): ed_home(&ap->hub_reply_ed); break;
                    case CTRL_KEY('e'): ed_end(&ap->hub_reply_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->hub_reply_ed); break;
                    case CTRL_KEY('k'): ed_kill_end(&ap->hub_reply_ed); break;
                    case CTRL_KEY('w'): ed_kill_word(&ap->hub_reply_ed); break;
                    case CTRL_KEY('y'): ed_yank(&ap->hub_reply_ed); break;
                    case K_ALT:
                        if (k->cp == 'y') ed_yank_pop(&ap->hub_reply_ed);
                        break;
                    case K_ENTER: hub_reply_submit(ap); break;
                    case K_ESC:
                        ap->hub_reply_active = 0;
                        ap->hub_note[0] = 0;
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->hub_spawn_active) {       /* A prompt owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->hub_spawn_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->hub_spawn_ed); break;
                    case K_DEL: ed_delete(&ap->hub_spawn_ed); break;
                    case K_LEFT: ed_left(&ap->hub_spawn_ed); break;
                    case K_RIGHT: ed_right(&ap->hub_spawn_ed); break;
                    case K_HOME: ed_home(&ap->hub_spawn_ed); break;
                    case K_END: ed_end(&ap->hub_spawn_ed); break;
                    case CTRL_KEY('a'): ed_home(&ap->hub_spawn_ed); break;
                    case CTRL_KEY('e'): ed_end(&ap->hub_spawn_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->hub_spawn_ed); break;
                    case CTRL_KEY('k'): ed_kill_end(&ap->hub_spawn_ed); break;
                    case CTRL_KEY('w'): ed_kill_word(&ap->hub_spawn_ed); break;
                    case CTRL_KEY('y'): ed_yank(&ap->hub_spawn_ed); break;
                    case K_ALT:
                        if (k->cp == 'y') ed_yank_pop(&ap->hub_spawn_ed);
                        break;
                    case K_ENTER: hub_spawn_submit(ap); break;
                    case K_ESC:
                        ap->hub_spawn_active = 0;
                        ap->hub_note[0] = 0;
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->rename_active) {          /* Ctrl+R prompt owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->rename_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->rename_ed); break;
                    case K_DEL: ed_delete(&ap->rename_ed); break;
                    case K_LEFT: ed_left(&ap->rename_ed); break;
                    case K_RIGHT: ed_right(&ap->rename_ed); break;
                    case K_HOME: ed_home(&ap->rename_ed); break;
                    case K_END: ed_end(&ap->rename_ed); break;
                    case CTRL_KEY('a'): ed_home(&ap->rename_ed); break;
                    case CTRL_KEY('e'): ed_end(&ap->rename_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->rename_ed); break;
                    case CTRL_KEY('k'): ed_kill_end(&ap->rename_ed); break;
                    case CTRL_KEY('w'): ed_kill_word(&ap->rename_ed); break;
                    case CTRL_KEY('y'): ed_yank(&ap->rename_ed); break;
                    case K_ALT:
                        if (k->cp == 'y') ed_yank_pop(&ap->rename_ed);
                        break;
                    case K_ENTER: {
                        TuiSession *t = app_session_by_id(ap, ap->rename_id);
                        if (t && ap->rename_ed.buf.len) rename_session(ap, t, ap->rename_ed.buf.s);
                        ap->rename_active = 0;
                        break;
                    }
                    case K_ESC: ap->rename_active = 0; break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->hub_sel >= (int)n) ap->hub_sel = (int)n - 1;
            if (ap->hub_sel < 0) ap->hub_sel = 0;
            switch (k->code) {
                case K_UP:
                    if (ap->hub_sel > 0) ap->hub_sel--;
                    if (ap->hub_details) hub_fetch_agents(ap);
                    break;
                case K_DOWN:
                    if (ap->hub_sel < (int)n - 1) ap->hub_sel++;
                    if (ap->hub_details) hub_fetch_agents(ap);
                    break;
                case CTRL_KEY('s'):          /* compact list / sections */
                    ap->hub_compact = !ap->hub_compact;
                    ap->dirty = 1;
                    break;
                case CTRL_KEY('f'):          /* filter the hub list */
                    ap->hub_filter_active = 1;
                    ap->dirty = 1;
                    break;
                case CTRL_KEY('x'): {        /* stop, confirmed by a second press */
                    TuiSession *t = hub_selected(ap);
                    if (!t || ap->hub_stop_pending) break;
                    int64_t now = now_ms();
                    int hit = stop_confirm_hit(&ap->hub_stop, t->id, now);
                    if (hit == 1) {
                        start_hub_stop(ap, t->id);
                        snprintf(ap->hub_note, sizeof ap->hub_note,
                                 "stopping session-%s…", t->id);
                        ap->hub_note_err = 0;
                    } else if (hit == 0) {
                        stop_confirm_arm(&ap->hub_stop, t->id, now);
                        snprintf(ap->hub_note, sizeof ap->hub_note,
                                 "stop session-%s? ctrl+x to confirm", t->id);
                        ap->hub_note_err = 1;
                    } else {
                        snprintf(ap->hub_note, sizeof ap->hub_note,
                                 "stop confirmation expired");
                        ap->hub_note_err = 1;
                    }
                    ap->dirty = 1;
                    break;
                }
                case K_TAB: {                /* details pane on/off */
                    ap->hub_details = !ap->hub_details;
                    ap->hub_note[0] = 0;
                    ap->hub_note_err = 0;
                    if (ap->hub_details) hub_fetch_agents(ap);
                    else {
                        j_free(ap->hub_agents);
                        ap->hub_agents = NULL;
                        ap->hub_agents_id[0] = 0;
                        ap->hub_agent_sel = 0;
                    }
                    ap->dirty = 1;
                    break;
                }
                case K_ENTER:
                case K_RIGHT: {          /* → is equivalent to Attach */
                    if (n > 0) {
                        HubRow *row = &ap->hub_rows[ap->hub_sel];
                        if (row->header) {
                            if (k->code == K_ENTER) {
                                ap->hub_collapsed[row->rank] = !ap->hub_collapsed[row->rank];
                                hub_refresh(ap);
                                ap->dirty = 1;
                            }
                        } else if (row->sess->responds) {
                            attach_and_open(ap, row->sess);
                        } else if (!row->sess->hung && !ap->pending_create &&
                                   !ap->pending_respawn) {   /* stopped: start it again */
                            snprintf(ap->hub_note, sizeof ap->hub_note,
                                     "starting session-%s…", row->sess->id);
                            ap->hub_note_err = 0;
                            start_session_resume(ap, row->sess->project, row->sess->id);
                        }
                    }
                    break;
                }
                case K_ALTUP: hub_jump_group(ap, -1); ap->dirty = 1; break;
                case K_ALTDOWN: hub_jump_group(ap, 1); ap->dirty = 1; break;
                case CTRL_KEY('r'): {
                    TuiSession *t = hub_selected(ap);
                    if (t) {
                        ap->rename_active = 1;
                        snprintf(ap->rename_id, sizeof ap->rename_id, "%s", t->id);
                        ed_set_text(&ap->rename_ed, t->task);
                        ap->dirty = 1;
                    }
                    break;
                }
                case CTRL_KEY('n'): ap->unopened[0] = 0; hub_compose(ap); break;
                case K_PASTE: hub_compose(ap); compose_paste(ap); break;
                case CTRL_KEY('v'):
                    snprintf(ap->hub_note, sizeof ap->hub_note, "open a session to paste a picture, or name it as @picture.png");
                    ap->hub_note_err = 0;
                    ap->dirty = 1;
                    break;
                case K_CHAR:
                    /* Text typed here is a task, as in Claude Code's agents
                     * view; only these two keys mean something else, and only
                     * as the first one. Shortcuts are Ctrl and Alt chords. */
                    if (k->cp == ' ') hub_reply_open(ap);
                    else if (k->cp == '?') { ap->help_panel = !panel; ap->dirty = 1; }
                    else { hub_compose(ap); ed_insert_cp(&ap->new_ed, k->cp); hub_menu(ap); }
                    break;
                case K_ALT: {
                    if (k->cp == 'a' && ap->hub_details) {
                        TuiSession *t = hub_selected(ap);
                        if (t) {         /* spawn a subagent from the details pane */
                            ap->hub_spawn_active = 1;
                            snprintf(ap->hub_spawn_id, sizeof ap->hub_spawn_id,
                                     "%s", t->id);
                            ed_clear(&ap->hub_spawn_ed);
                            ap->hub_note[0] = 0;
                            ap->dirty = 1;
                        }
                    } else if (k->cp == 'j' && ap->hub_details) {
                        size_t na = ap->hub_agents ? j_arr_len(ap->hub_agents) : 0;
                        if (na && ap->hub_agent_sel < (int)na - 1) ap->hub_agent_sel++;
                        ap->dirty = 1;
                    } else if (k->cp == 'k' && ap->hub_details) {
                        if (ap->hub_agent_sel > 0) ap->hub_agent_sel--;
                        ap->dirty = 1;
                    } else if (k->cp == 's' && ap->hub_details) {
                        hub_agent_stop(ap);
                    } else if (k->cp == 'p') {
                        hub_model_picker(ap);
                    } else if (k->cp == 't') {
                        trust_manager_open(ap);
                    } else if (k->cp == 'd') {
                        TuiSession *t = hub_selected(ap);
                        if (t) tui_detach(t);   /* session keeps running (Rule 2) */
                    }
                    break;
                }
                case CTRL_KEY('c'):          /* Esc goes back, Ctrl+C twice leaves */
                    if (!ap->cur || now_ms() - ap->hub_quit_ms < 2000) {
                        ap->state = ST_EXIT;
                        break;
                    }
                    ap->hub_quit_ms = now_ms();
                    snprintf(ap->hub_note, sizeof ap->hub_note, "ctrl+c again to exit");
                    ap->hub_note_err = 0;
                    ap->dirty = 1;
                    break;
                case K_ESC:
                    if (ap->hub_stop.armed) {   /* cancel a pending stop */
                        stop_confirm_clear(&ap->hub_stop);
                        ap->hub_note[0] = 0;
                        ap->dirty = 1;
                    } else if (ap->hub_filter_ed.buf.len) {   /* clear the filter first */
                        ed_clear(&ap->hub_filter_ed);
                        ap->hub_filter_active = 0;
                        ap->dirty = 1;
                    } else if (ap->hub_details) {   /* close the pane first */
                        ap->hub_details = 0;
                        ap->hub_note[0] = 0;
                        j_free(ap->hub_agents);
                        ap->hub_agents = NULL;
                        ap->hub_agents_id[0] = 0;
                        ap->hub_agent_sel = 0;
                        ap->dirty = 1;
                    } else {
                        ap->state = ap->cur ? ST_CONVERSATION : ST_EXIT;
                    }
                    break;
                default: break;
            }
            break;
        }
        case ST_REWIND:
            rewind_key(ap, k);
            break;
        case ST_RESUME: resume_key(ap, k); break;
        case ST_TEAM: {
            ap->from_prompt = 0;
            team_refresh_view(ap);
            size_t n = ap->team_view_n;
            if (ap->team_sel >= (int)n) ap->team_sel = (int)n - 1;
            if (ap->team_sel < 0) ap->team_sel = 0;
            if (ap->team_import_diff) {      /* read-only diff view */
                if (k->code == K_PGUP) { ap->team_import_scroll += 10; ap->dirty = 1; break; }
                if (k->code == K_PGDN) {
                    ap->team_import_scroll -= 10;
                    if (ap->team_import_scroll < 0) ap->team_import_scroll = 0;
                    ap->dirty = 1;
                    break;
                }
                if (k->code == K_ESC || k->code == CTRL_KEY('c') || k->code == CTRL_KEY('g')) {
                    free(ap->team_import_diff);
                    ap->team_import_diff = NULL;
                    ap->team_import_warn[0] = 0;
                    ap->team_import_scroll = 0;
                    ap->dirty = 1;
                    break;
                }
                if (k->code == K_CHAR) {
                    if (k->cp == 'c' || k->cp == 'C') {
                        ed_kill_push(ap->team_import_diff);
                        snprintf(ap->team_note, sizeof ap->team_note, "diff copied to the yank ring");
                        ap->team_note_err = 0;
                    } else if (k->cp == 'd' || k->cp == 'D') {
                        ap->team_dup_policy = (ap->team_dup_policy + 1) % 3;
                        team_import_apply(ap);
                        ap->team_import_scroll = 0;
                    } else if (k->cp == 'm' || k->cp == 'M' || k->cp == 'j' || k->cp == 'J') {
                        ap->team_import_format = (k->cp == 'j' || k->cp == 'J')
                                                  ? UX_ROSTER_JSON : UX_ROSTER_MD;
                        size_t nn = ap->team ? j_arr_len(ap->team) : 0;
                        UxTeamAgent *cur = xcalloc(nn ? nn : 1, sizeof *cur);
                        for (size_t i = 0; i < nn; i++) {
                            JVal *a = j_arr_get(ap->team, i);
                            cur[i].name = j_as_str(j_obj_get(a, "name"), "");
                            cur[i].status = j_as_str(j_obj_get(a, "status"), "");
                            cur[i].parent = j_as_str(j_obj_get(a, "parent"), "");
                            cur[i].task = j_as_str(j_obj_get(a, "task"), "");
                            cur[i].elapsed = j_as_long(j_obj_get(a, "elapsed_seconds"), 0);
                            cur[i].queued = (int)j_as_long(j_obj_get(a, "pending_messages"), 0);
                            cur[i].note = agent_note(ap, cur[i].name);
                        }
                        free(ap->team_import_diff);
                        ap->team_import_diff = ux_roster_diff_fmt(
                            cur, nn, ap->team_import_rows, ap->team_import_n,
                            ap->team_import_format);
                        free(cur);
                        ap->team_import_scroll = 0;
                    }
                    ap->dirty = 1;
                    break;
                }
            }
            if (ap->team_note_active) {      /* note editor owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->team_note_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->team_note_ed); break;
                    case K_DEL: ed_delete(&ap->team_note_ed); break;
                    case K_LEFT: ed_left(&ap->team_note_ed); break;
                    case K_RIGHT: ed_right(&ap->team_note_ed); break;
                    case K_HOME: ed_home(&ap->team_note_ed); break;
                    case K_END: ed_end(&ap->team_note_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->team_note_ed); break;
                    case K_ENTER: {
                        int rc = agent_note_set(ap, ap->team_note_id, ap->team_note_ed.buf.s);
                        ap->team_note_active = 0;
                        if (rc == 0) {
                            snprintf(ap->team_note, sizeof ap->team_note,
                                     "note saved for %s (project settings)", ap->team_note_id);
                            ap->team_note_err = 0;
                        }
                        break;
                    }
                    case K_ESC:
                        ap->team_note_active = 0;
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->team_import_active) {    /* paste prompt owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->team_import_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->team_import_ed); break;
                    case K_DEL: ed_delete(&ap->team_import_ed); break;
                    case K_LEFT: ed_left(&ap->team_import_ed); break;
                    case K_RIGHT: ed_right(&ap->team_import_ed); break;
                    case K_HOME: ed_home(&ap->team_import_ed); break;
                    case K_END: ed_end(&ap->team_import_ed); break;
                    case K_CTRLJ: ed_insert(&ap->team_import_ed, "\n", 1); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->team_import_ed); break;
                    case CTRL_KEY('k'): ed_kill_end(&ap->team_import_ed); break;
                    case K_PASTE: {
                        size_t pn = 0;
                        const char *pt = term_paste(&pn);
                        if (pt && pn) ed_insert(&ap->team_import_ed, pt, pn);
                        break;
                    }
                    case K_ENTER:
                        team_import_submit(ap);
                        break;
                    case K_ESC:
                        ap->team_import_active = 0;
                        ed_clear(&ap->team_import_ed);
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->team_save_active) {      /* roster save prompt owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->team_save_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->team_save_ed); break;
                    case K_DEL: ed_delete(&ap->team_save_ed); break;
                    case K_LEFT: ed_left(&ap->team_save_ed); break;
                    case K_RIGHT: ed_right(&ap->team_save_ed); break;
                    case K_HOME: ed_home(&ap->team_save_ed); break;
                    case K_END: ed_end(&ap->team_save_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->team_save_ed); break;
                    case K_ENTER: {
                        char abs[1200];
                        if (ux_safe_project_path(ap->root, ap->team_save_ed.buf.s,
                                                 abs, sizeof abs) != 0) {
                            snprintf(ap->team_note, sizeof ap->team_note,
                                     "path must stay inside the project");
                            ap->team_note_err = 1;
                            ap->team_save_confirm = 0;
                        } else if (!ap->team_save_confirm) {
                            snprintf(ap->team_save_path, sizeof ap->team_save_path,
                                     "%s", ap->team_save_ed.buf.s);
                            ap->team_save_confirm = 1;
                            snprintf(ap->team_note, sizeof ap->team_note,
                                     "save to %.100s? enter to confirm", ap->team_save_path);
                            ap->team_note_err = 0;
                        } else {
                            int rc = ap->team_export_text
                                ? fs_write_file(abs, ap->team_export_text,
                                                strlen(ap->team_export_text))
                                : -1;
                            snprintf(ap->team_note, sizeof ap->team_note,
                                     rc == 0 ? "saved %.100s" : "could not write %.100s",
                                     ap->team_save_path);
                            ap->team_note_err = rc != 0;
                            ap->team_save_active = 0;
                            ap->team_save_confirm = 0;
                        }
                        break;
                    }
                    case K_ESC:
                        ap->team_save_active = 0;
                        ap->team_save_confirm = 0;
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->team_export_active) {    /* roster export bar owns the keys */
                switch (k->code) {
                    case K_ESC:
                        ap->team_export_active = 0;
                        ap->team_note[0] = 0;
                        break;
                    case K_CHAR:
                        if (k->cp == 'j' || k->cp == 'J') {
                            ap->team_export_format = UX_ROSTER_JSON;
                            team_export_build(ap);
                        } else if (k->cp == 'm' || k->cp == 'M') {
                            ap->team_export_format = UX_ROSTER_MD;
                            team_export_build(ap);
                        } else if (k->cp == 'c' || k->cp == 'C') {
                            if (ap->team_export_text) {
                                ed_kill_push(ap->team_export_text);
                                snprintf(ap->team_note, sizeof ap->team_note,
                                         "roster copied to the yank ring");
                                ap->team_note_err = 0;
                            }
                        } else if (k->cp == 's' || k->cp == 'S') {
                            char def[64];
                            snprintf(def, sizeof def, "team-roster.%s",
                                     ux_roster_format_ext(ap->team_export_format));
                            ap->team_save_active = 1;
                            ap->team_save_confirm = 0;
                            ed_set_text(&ap->team_save_ed, def);
                        }
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->team_search_active) {     /* / query owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->team_search_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->team_search_ed); break;
                    case K_DEL: ed_delete(&ap->team_search_ed); break;
                    case K_LEFT: ed_left(&ap->team_search_ed); break;
                    case K_RIGHT: ed_right(&ap->team_search_ed); break;
                    case K_HOME: ed_home(&ap->team_search_ed); break;
                    case K_END: ed_end(&ap->team_search_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->team_search_ed); break;
                    case K_ENTER: ap->team_search_active = 0; break;
                    case K_ESC:
                        ap->team_search_active = 0;
                        ed_clear(&ap->team_search_ed);
                        break;
                    default: break;
                }
                team_refresh_view(ap);
                ap->dirty = 1;
                break;
            }
            if (ap->team_msg_active) {        /* M compose owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->team_msg_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->team_msg_ed); break;
                    case K_DEL: ed_delete(&ap->team_msg_ed); break;
                    case K_LEFT: ed_left(&ap->team_msg_ed); break;
                    case K_RIGHT: ed_right(&ap->team_msg_ed); break;
                    case K_HOME: ed_home(&ap->team_msg_ed); break;
                    case K_END: ed_end(&ap->team_msg_ed); break;
                    case CTRL_KEY('a'): ed_home(&ap->team_msg_ed); break;
                    case CTRL_KEY('e'): ed_end(&ap->team_msg_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->team_msg_ed); break;
                    case CTRL_KEY('k'): ed_kill_end(&ap->team_msg_ed); break;
                    case CTRL_KEY('w'): ed_kill_word(&ap->team_msg_ed); break;
                    case K_ENTER:
                        team_message_send(ap);
                        break;
                    case K_ESC:
                        ap->team_msg_active = 0;
                        ed_clear(&ap->team_msg_ed);
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            switch (k->code) {
                case K_UP:
                    if (ap->team_sel > 0) ap->team_sel--;
                    ap->team_confirm_stop = 0; ap->team_batch_confirm = 0;
                    ap->team_note[0] = 0;
                    break;
                case K_DOWN:
                    if (ap->team_sel < (int)n - 1) ap->team_sel++;
                    ap->team_confirm_stop = 0; ap->team_batch_confirm = 0;
                    ap->team_note[0] = 0;
                    break;
                case K_ENTER:
                case CTRL_KEY('o'):
                    ap->team_expanded = !ap->team_expanded;
                    ap->dirty = 1;
                    break;
                case K_CHAR: {
                    if (k->cp == '/') {
                        ap->team_search_active = 1;
                        ap->dirty = 1;
                        break;
                    }
                    if (k->cp == 'f' || k->cp == 'F') {
                        ap->team_filter = (ap->team_filter + 1) % 5;
                        team_refresh_view(ap);
                        snprintf(ap->team_note, sizeof ap->team_note, "filter: %s",
                                 ux_team_filter_name(ap->team_filter));
                        ap->team_note_err = 0;
                        ap->dirty = 1;
                        break;
                    }
                    if (k->cp == 'o' || k->cp == 'O') {
                        ap->team_sort = (ap->team_sort + 1) % 4;
                        team_refresh_view(ap);
                        snprintf(ap->team_note, sizeof ap->team_note, "sort: %s",
                                 ux_team_sort_name(ap->team_sort));
                        ap->team_note_err = 0;
                        ap->dirty = 1;
                        break;
                    }
                    if (k->cp == 'g' || k->cp == 'G') {
                        ap->team_group = (ap->team_group + 1) % 3;
                        team_refresh_view(ap);
                        snprintf(ap->team_note, sizeof ap->team_note, "group: %s",
                                 ux_team_group_name(ap->team_group));
                        ap->team_note_err = 0;
                        ap->dirty = 1;
                        break;
                    }
                    if (k->cp == 'c' || k->cp == 'C') {
                        ap->team_filter = UX_TEAM_ALL;
                        ed_clear(&ap->team_search_ed);
                        team_refresh_view(ap);
                        ap->team_note[0] = 0;
                        ap->dirty = 1;
                        break;
                    }
                    if (k->cp == 'b' || k->cp == 'B') {
                        ap->tasks_sel = 0;
                        ap->tasks_confirm = 0;
                        tasks_refresh(ap);
                        ap->state = ST_TASKS;
                        ap->dirty = 1;
                        break;
                    }
                    if (!ap->cur || n == 0) break;
                    JVal *a = team_selected_agent(ap);
                    const char *name = j_as_str(j_obj_get(a, "name"), "");
                    const char *status = j_as_str(j_obj_get(a, "status"), "");
                    if (k->cp == ' ') {
                        team_toggle_mark(ap, name);
                        snprintf(ap->team_note, sizeof ap->team_note, "marked %d agent%s",
                                 ap->team_nmarked, ap->team_nmarked == 1 ? "" : "s");
                        ap->team_note_err = 0;
                    } else if (k->cp == 'u' || k->cp == 'U') {
                        ap->team_nmarked = 0;
                        ap->team_batch_confirm = 0;
                        snprintf(ap->team_note, sizeof ap->team_note, "marks cleared");
                        ap->team_note_err = 0;
                    } else if (k->cp == 'e' || k->cp == 'E') {
                        ap->team_export_active = 1;
                        ap->team_export_format = UX_ROSTER_MD;
                        team_export_build(ap);
                    } else if (k->cp == 'i' || k->cp == 'I') {
                        ap->team_import_active = 1;
                        ed_clear(&ap->team_import_ed);
                        free(ap->team_import_diff);
                        ap->team_import_diff = NULL;
                        ap->team_import_warn[0] = 0;
                    } else if (k->cp == 'p' || k->cp == 'P') {
                        team_apply(ap, "agent.pause", "paused");
                    } else if (k->cp == 'r' || k->cp == 'R') {
                        team_apply(ap, "agent.resume", "resumed");
                    } else if (k->cp == 's' || k->cp == 'S') {
                        int count = ap->team_nmarked ? ap->team_nmarked : 1;
                        if (!ap->team_batch_confirm) {
                            ap->team_batch_confirm = 1;
                            snprintf(ap->team_note, sizeof ap->team_note,
                                     "stop %d agent%s? press S again", count,
                                     count == 1 ? "" : "s");
                            ap->team_note_err = 1;
                        } else {
                            ap->team_batch_confirm = 0;
                            team_apply(ap, "agent.stop", "stopped");
                        }
                    } else if (k->cp == 'm' || k->cp == 'M') {
                        if (!ap->team_nmarked && !ux_agent_action_enabled(status, 'm')) {
                            snprintf(ap->team_note, sizeof ap->team_note,
                                     "message unavailable while %s", status);
                            ap->team_note_err = 1;
                        } else {
                            const char *tg[32];
                            int nt = team_targets(ap, tg, 32);
                            ap->team_msg_nt = 0;
                            for (int i = 0; i < nt; i++)
                                snprintf(ap->team_msg_targets[ap->team_msg_nt++],
                                         sizeof ap->team_msg_targets[0], "%s", tg[i]);
                            ap->team_msg_active = 1;
                            ed_clear(&ap->team_msg_ed);
                            ap->team_note[0] = 0;
                        }
                    } else if (k->cp == 'a' || k->cp == 'A') {
                        team_ack(ap);
                    } else if (k->cp == 'n' || k->cp == 'N') {
                        ap->team_note_active = 1;
                        snprintf(ap->team_note_id, sizeof ap->team_note_id, "%s", name);
                        ed_set_text(&ap->team_note_ed, agent_note(ap, name));
                        ap->team_note[0] = 0;
                    } else if (k->cp == 'v' || k->cp == 'V') {
                        open_subagent(ap);
                    } else if (k->cp == 'f' || k->cp == 'F') {
                        j_free(ap->team);
                        ap->team = tui_team_fetch(ap->cur);
        team_refresh_view(ap);
                    }
                    j_free(ap->team);
                    ap->team = tui_team_fetch(ap->cur);
        team_refresh_view(ap);
                    ap->dirty = 1;
                    break;
                }
                case K_ESC:
                    if (ap->team_confirm_stop || ap->team_batch_confirm) {
                        ap->team_confirm_stop = 0; ap->team_batch_confirm = 0;
                        ap->team_note[0] = 0;
                        ap->dirty = 1;
                    } else {
                        ap->state = ST_CONVERSATION;
                    }
                    break;
                case CTRL_KEY('t'): case CTRL_KEY('g'): case CTRL_KEY('c'):
                    ap->state = ST_CONVERSATION;
                    break;
                default: break;
            }
            break;
        }
        case ST_SUBAGENT: {
            if (ap->subagent_save_active) {    /* save prompt owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->subagent_save_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->subagent_save_ed); break;
                    case K_DEL: ed_delete(&ap->subagent_save_ed); break;
                    case K_LEFT: ed_left(&ap->subagent_save_ed); break;
                    case K_RIGHT: ed_right(&ap->subagent_save_ed); break;
                    case K_HOME: ed_home(&ap->subagent_save_ed); break;
                    case K_END: ed_end(&ap->subagent_save_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->subagent_save_ed); break;
                    case K_ENTER: {
                        char abs[1200];
                        if (ux_safe_project_path(ap->root, ap->subagent_save_ed.buf.s,
                                                 abs, sizeof abs) != 0) {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "path must stay inside the project");
                            ap->subagent_save_confirm = 0;
                        } else if (!ap->subagent_save_confirm) {
                            snprintf(ap->subagent_save_path, sizeof ap->subagent_save_path,
                                     "%s", ap->subagent_save_ed.buf.s);
                            ap->subagent_save_confirm = 1;
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "save to %.100s? enter to confirm", ap->subagent_save_path);
                        } else {
                            int rc;
                            if (ap->subagent_summary) {
                                rc = fs_write_file(abs, ap->subagent_summary,
                                                   strlen(ap->subagent_summary));
                            } else {
                                Sb b; sb_init(&b);
                                for (size_t i = 0; i < ap->subagent_nlines; i++)
                                    sb_addf(&b, "%s\n", ap->subagent_lines[i]);
                                rc = fs_write_file(abs, b.s, b.len);
                                sb_free(&b);
                            }
                            if (rc == 0)
                                snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                         "saved %.100s", ap->subagent_save_path);
                            else
                                snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                         "could not write %.100s", ap->subagent_save_path);
                            ap->subagent_save_active = 0;
                            ap->subagent_save_confirm = 0;
                        }
                        break;
                    }
                    case K_ESC:
                        ap->subagent_save_active = 0;
                        ap->subagent_save_confirm = 0;
                        ap->subagent_note[0] = 0;
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->subagent_msg_active) {     /* inline message owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->subagent_msg_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->subagent_msg_ed); break;
                    case K_DEL: ed_delete(&ap->subagent_msg_ed); break;
                    case K_LEFT: ed_left(&ap->subagent_msg_ed); break;
                    case K_RIGHT: ed_right(&ap->subagent_msg_ed); break;
                    case K_HOME: ed_home(&ap->subagent_msg_ed); break;
                    case K_END: ed_end(&ap->subagent_msg_ed); break;
                    case CTRL_KEY('a'): ed_home(&ap->subagent_msg_ed); break;
                    case CTRL_KEY('e'): ed_end(&ap->subagent_msg_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->subagent_msg_ed); break;
                    case CTRL_KEY('k'): ed_kill_end(&ap->subagent_msg_ed); break;
                    case CTRL_KEY('w'): ed_kill_word(&ap->subagent_msg_ed); break;
                    case K_ENTER:
                        if (ap->subagent_msg_ed.buf.len == 0) {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "type a message first");
                        } else if (tui_team_message(ap->cur, ap->subagent_name,
                                                    ap->subagent_msg_ed.buf.s) == 0) {
                            subagent_msg_record(ap, "queued", ap->subagent_msg_ed.buf.s);
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "message queued for %s", ap->subagent_name);
                            ap->subagent_msg_active = 0;
                            ed_clear(&ap->subagent_msg_ed);
                        } else {
                            subagent_msg_record(ap, "failed", ap->subagent_msg_ed.buf.s);
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "send failed · t retries");
                            ap->subagent_msg_active = 0;
                            ed_clear(&ap->subagent_msg_ed);
                        }
                        break;
                    case K_ESC:
                        ap->subagent_msg_active = 0;
                        ed_clear(&ap->subagent_msg_ed);
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            if (ap->subagent_search_active) {   /* search prompt owns the keys */
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(&ap->subagent_search_ed, k->cp); break;
                    case K_BSP: ed_backspace(&ap->subagent_search_ed); break;
                    case K_DEL: ed_delete(&ap->subagent_search_ed); break;
                    case K_LEFT: ed_left(&ap->subagent_search_ed); break;
                    case K_RIGHT: ed_right(&ap->subagent_search_ed); break;
                    case K_HOME: ed_home(&ap->subagent_search_ed); break;
                    case K_END: ed_end(&ap->subagent_search_ed); break;
                    case CTRL_KEY('a'): ed_home(&ap->subagent_search_ed); break;
                    case CTRL_KEY('e'): ed_end(&ap->subagent_search_ed); break;
                    case CTRL_KEY('u'): ed_kill_home(&ap->subagent_search_ed); break;
                    case CTRL_KEY('k'): ed_kill_end(&ap->subagent_search_ed); break;
                    case CTRL_KEY('w'): ed_kill_word(&ap->subagent_search_ed); break;
                    case K_ENTER:
                        snprintf(ap->subagent_query, sizeof ap->subagent_query, "%s",
                                 ap->subagent_search_ed.buf.s);
                        ap->subagent_match = subagent_find_match(ap, -1, 1);
                        if (ap->subagent_query[0] && ap->subagent_match < 0)
                            snprintf(ap->subagent_note, sizeof ap->subagent_note, "no match");
                        ap->subagent_search_active = 0;
                        break;
                    case K_ESC:
                        ap->subagent_search_active = 0;
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            switch (k->code) {
                case K_UP: ap->subagent_off++; ap->subagent_match = -1; ap->subagent_follow = 0; break;
                case K_DOWN: if (ap->subagent_off > 0) ap->subagent_off--; ap->subagent_match = -1; ap->subagent_follow = 0; break;
                case K_PGUP: ap->subagent_off += 10; ap->subagent_match = -1; ap->subagent_follow = 0; break;
                case K_PGDN: ap->subagent_off -= 10; if (ap->subagent_off < 0) ap->subagent_off = 0; ap->subagent_match = -1; ap->subagent_follow = 0; break;
                case CTRL_KEY('f'):
                    ap->subagent_search_active = 1;
                    ed_set_text(&ap->subagent_search_ed, ap->subagent_query);
                    break;
                case K_CHAR:
                    if (k->cp == '/') {
                        ap->subagent_search_active = 1;
                        ed_set_text(&ap->subagent_search_ed, ap->subagent_query);
                    } else if (k->cp == 'n' || k->cp == 'N') {
                        int dir = k->cp == 'n' ? 1 : -1;
                        ap->subagent_match = subagent_find_match(
                            ap, ap->subagent_match < 0 ? (dir > 0 ? -1 : 0) : ap->subagent_match, dir);
                    } else if (k->cp == 'y') {
                        if (ap->subagent_summary) {
                            ed_kill_push(ap->subagent_summary);
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "summary copied (%s)",
                                     ux_summary_format_name(ap->subagent_summary_format));
                        } else {
                            int idx = ap->subagent_match >= 0 ? ap->subagent_match
                                                              : (int)ap->subagent_nlines - 1;
                            if (idx >= 0 && (size_t)idx < ap->subagent_nlines) {
                                ed_kill_push(ap->subagent_lines[idx]);
                                snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                         "copied line %d to the yank ring", idx + 1);
                            }
                        }
                    } else if (k->cp == 'Y') {
                        Sb all; sb_init(&all);
                        for (size_t i = 0; i < ap->subagent_nlines; i++)
                            sb_addf(&all, "%s\n", ap->subagent_lines[i]);
                        ed_kill_push(all.s);
                        snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                 "copied %zu lines to the yank ring", ap->subagent_nlines);
                        sb_free(&all);
                    } else if (k->cp == 't') {
                        int idx = subagent_last_failed(ap);
                        if (idx < 0) {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "no failed message to retry");
                        } else {
                            SubagentMsg *m = &ap->subagent_msg[idx];
                            if (tui_team_message(ap->cur, ap->subagent_name, m->text) == 0) {
                                snprintf(m->status, sizeof m->status, "queued");
                                snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                         "retried message %d", idx + 1);
                            } else {
                                snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                         "retry failed again");
                            }
                            m->ts = (long)(now_ms() / 1000);
                            subagent_lines_build(ap);
                        }
                    } else if (k->cp == 'm') {
                        if (!ux_agent_action_enabled(ap->subagent_status, 'm')) {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "message unavailable while %s", ap->subagent_status);
                        } else {
                            ap->subagent_msg_active = 1;
                            ed_clear(&ap->subagent_msg_ed);
                            ap->subagent_note[0] = 0;
                        }
                    } else if (k->cp == 'P') {
                        if (!ux_agent_action_enabled(ap->subagent_status, 'p')) {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "pause unavailable while %s", ap->subagent_status);
                        } else if (tui_team_op(ap->cur, "agent.pause", ap->subagent_name) == 0) {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "paused %s (finishes the current step)", ap->subagent_name);
                            subagent_refresh(ap);
                        } else {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "could not pause %s", ap->subagent_name);
                        }
                    } else if (k->cp == 'R') {
                        if (!ux_agent_action_enabled(ap->subagent_status, 'r')) {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "resume unavailable while %s", ap->subagent_status);
                        } else if (tui_team_op(ap->cur, "agent.resume", ap->subagent_name) == 0) {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "resumed %s", ap->subagent_name);
                            subagent_refresh(ap);
                        } else {
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "could not resume %s", ap->subagent_name);
                        }
                    } else if (k->cp == 'X') {
                        int64_t now = now_ms();
                        if (ap->subagent_stop_armed && now - ap->subagent_stop_at <= 4000) {
                            ap->subagent_stop_armed = 0;
                            if (tui_team_op(ap->cur, "agent.stop", ap->subagent_name) == 0) {
                                snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                         "stopped %s", ap->subagent_name);
                                subagent_refresh(ap);
                            } else {
                                snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                         "could not stop %s", ap->subagent_name);
                            }
                        } else {
                            ap->subagent_stop_armed = 1;
                            ap->subagent_stop_at = now;
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "stop %s? press X again", ap->subagent_name);
                        }
                    } else if (k->cp == 'S') {
                        if (ap->subagent_summary) {
                            free(ap->subagent_summary);
                            ap->subagent_summary = NULL;
                            snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                     "summary cleared");
                        } else {
                            subagent_build_summary(ap);
                        }
                    } else if (k->cp == 'F') {
                        ap->subagent_summary_format = (ap->subagent_summary_format + 1) % 3;
                        if (ap->subagent_summary) subagent_build_summary(ap);
                        else snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                      "summary format: %s (S to copy)",
                                      ux_summary_format_name(ap->subagent_summary_format));
                    } else if (k->cp == 'w') {
                        ap->subagent_wrap = !ap->subagent_wrap;
                        snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                 "wrap %s", ap->subagent_wrap ? "on" : "off");
                    } else if (k->cp == 'f') {
                        ap->subagent_follow = !ap->subagent_follow;
                        if (ap->subagent_follow) { ap->subagent_off = 0; ap->subagent_new_lines = 0; }
                        snprintf(ap->subagent_note, sizeof ap->subagent_note,
                                 "follow %s", ap->subagent_follow ? "on" : "paused");
                    } else if (k->cp == 's') {
                        char def[160];
                        if (ap->subagent_summary)
                            snprintf(def, sizeof def, "subagent-%s-summary.%s",
                                     ap->subagent_name,
                                     ux_summary_format_ext(ap->subagent_summary_format));
                        else
                            snprintf(def, sizeof def, "subagent-%s.txt", ap->subagent_name);
                        ap->subagent_save_active = 1;
                        ap->subagent_save_confirm = 0;
                        ed_set_text(&ap->subagent_save_ed, def);
                        ap->subagent_note[0] = 0;
                    } else if (k->cp == 'p') {
                        subagent_open_parent(ap);
                    } else if (k->cp == 'g') {
                        subagent_open_root(ap);
                    } else if (k->cp == ']') {
                        subagent_cycle_child(ap, 1);
                    } else if (k->cp == '[') {
                        subagent_cycle_child(ap, -1);
                    }
                    break;
                case K_ESC:
                    if (ap->subagent_stop_armed) {
                        ap->subagent_stop_armed = 0;
                        snprintf(ap->subagent_note, sizeof ap->subagent_note, "stop cancelled");
                    } else {
                        subagent_leave(ap);
                    }
                    break;
                case CTRL_KEY('c'): case CTRL_KEY('g'):
                    subagent_leave(ap);
                    break;
                default: break;
            }
            ap->dirty = 1;
            break;
        }
        case ST_TASKS: {
            JVal *procs = ap->tasks ? j_obj_get(ap->tasks, "processes") : NULL;
            if (ap->tasks_confirm) {
                if (k->code == K_ESC || (k->code == K_CHAR && (k->cp == 'n' || k->cp == 'N'))) {
                    ap->tasks_confirm = 0;
                    break;
                }
                int confirm = k->code == K_ENTER ||
                              (k->code == K_CHAR && (k->cp == 'y' || k->cp == 'Y'));
                if (confirm) {
                    tasks_stop_order(ap, ap->tasks_confirm == 1);
                    ap->tasks_confirm = 0;
                }
                break;
            }
            switch (k->code) {
                case K_UP: if (ap->tasks_sel > 0) ap->tasks_sel--; break;
                case K_DOWN: if (ap->tasks_sel < (int)ap->tasks_order_n - 1) ap->tasks_sel++; break;
                case K_CHAR:
                    if (k->cp == 'x' && ap->tasks_order_n > 0) {
                        JVal *p = j_arr_get(procs, (size_t)ap->tasks_order[ap->tasks_sel]);
                        if (j_as_bool(j_obj_get(p, "running"), 0)) ap->tasks_confirm = 1;
                    } else if (k->cp == 'X') {
                        int running = pm_view_running_count(procs, ap->tasks_order, ap->tasks_order_n);
                        if (running > 0) { ap->tasks_stop_n = running; ap->tasks_confirm = 2; }
                    } else if (k->cp == 's' || k->cp == 'S') {
                        ap->tasks_status_filter = (ap->tasks_status_filter + 1) % 3;
                        ap->tasks_sel = 0;
                        tasks_rebuild(ap);
                    } else if (k->cp == 'a' || k->cp == 'A') {
                        tasks_cycle_agent(ap);
                    } else if (k->cp == 'g' || k->cp == 'G') {
                        ap->tasks_group = !ap->tasks_group;
                        tasks_rebuild(ap);
                    } else if (k->cp == 'o' || k->cp == 'O') {
                        ap->tasks_sort = (ap->tasks_sort + 1) % 3;
                        tasks_rebuild(ap);
                    } else if (k->cp == 'c' || k->cp == 'C') {
                        ap->tasks_status_filter = 0;
                        ap->tasks_agent_filter[0] = 0;
                        ap->tasks_group = 0;
                        ap->tasks_sort = 0;
                        ap->tasks_sel = 0;
                        tasks_rebuild(ap);
                    } else if (k->cp == 'r' || k->cp == 'R') {
                        tasks_refresh(ap);
                    }
                    break;
                case K_ESC: case CTRL_KEY('c'):
                    ap->state = ST_TEAM;
                    break;
                default: break;
            }
            ap->dirty = 1;
            break;
        }
        case ST_HELP: {
            switch (k->code) {
                case K_UP: case K_PGUP: if (ap->help_off > 0) ap->help_off--; ap->dirty = 1; break;
                case K_DOWN: case K_PGDN: ap->help_off++; ap->dirty = 1; break;
                case K_HOME: ap->help_off = 0; ap->dirty = 1; break;
                case K_END: ap->help_off = 1000000; ap->dirty = 1; break;
                case K_ESC: case CTRL_KEY('c'): case K_CHAR:
                    if (k->code == K_CHAR && k->cp != 'q' && k->cp != 'Q' && k->cp != '?') break;
                    ap->state = ap->help_return;
                    ap->dirty = 1;
                    break;
                default: break;
            }
            break;
        }
        case ST_TRANSCRIPT: {
            TuiSession *t = ap->cur;
            switch (k->code) {
                case K_UP: ap->transcript_off += 1; break;
                case K_DOWN: ap->transcript_off -= 1; if (ap->transcript_off < 0) ap->transcript_off = 0; break;
                case K_PGUP: ap->transcript_off += term_h() - 6 > 3 ? term_h() - 6 : 3; break;
                case K_PGDN:
                    ap->transcript_off -= term_h() - 6 > 3 ? term_h() - 6 : 3;
                    if (ap->transcript_off < 0) ap->transcript_off = 0;
                    break;
                case K_HOME: ap->transcript_off = 1000000; break;
                case K_END: ap->transcript_off = 0; break;
                case K_LEFT:                /* navigate back to the hub */
                case CTRL_KEY('g'):
                    ap->state = ST_AGENTS_HUB;
                    ap->dirty = 1;
                    break;
                case K_RIGHT: ap->state = ST_CONVERSATION; ap->dirty = 1; break;
                case K_CHAR: {
                    if (k->cp == '{' || k->cp == '}') {
                        /* jump to the previous/next user prompt header */
                        if (!t) break;
                        SegLine **lines = NULL;
                        size_t total = conv_build_lines(&t->conv, term_w(), NULL, 1, &lines);
                        size_t marks[256]; size_t nm = 0;
                        size_t acc = 0;
                        for (size_t i = 0; i < t->conv.n && nm < 256; i++) {
                            if (t->conv.msgs[i]->type == MSG_USER) marks[nm++] = acc;
                            acc += t->conv.msgs[i]->cache.n;
                        }
                        if (nm) {
                            int avail = term_h() - 6;
                            if (avail < 3) avail = 3;
                            size_t maxoff = total > (size_t)avail ? total - (size_t)avail : 0;
                            size_t top = maxoff - (size_t)(ap->transcript_off < (int)maxoff ? ap->transcript_off : (int)maxoff);
                            if (k->cp == '{') {
                                size_t best = (size_t)-1;
                                for (size_t m2 = 0; m2 < nm; m2++)
                                    if (marks[m2] < top) best = marks[m2];
                                if (best != (size_t)-1)
                                    ap->transcript_off = (int)(maxoff - best);
                            } else {
                                size_t best = (size_t)-1;
                                for (size_t m2 = nm; m2 > 0; m2--)
                                    if (marks[m2 - 1] > top) best = marks[m2 - 1];
                                if (best != (size_t)-1)
                                    ap->transcript_off = (int)(maxoff - best);
                            }
                            if (ap->transcript_off < 0) ap->transcript_off = 0;
                        }
                        ap->dirty = 1;
                    } else if (k->cp == 'k' || k->cp == 'j' || k->cp == ' ') {
                        int page = term_h() - 6 > 3 ? term_h() - 6 : 3;
                        if (k->cp == 'k') ap->transcript_off += 1;
                        else ap->transcript_off -= (k->cp == ' ') ? page : 1;
                        if (ap->transcript_off < 0) ap->transcript_off = 0;
                        ap->dirty = 1;
                    } else if (k->cp == '[') {
                        /* dump the conversation into the terminal's native
                         * scrollback: leave the alternate screen, print there,
                         * then re-enter and repaint. Printing while the
                         * alternate screen is active would be discarded. */
                        char *text = ap->cur ? conv_export_text(&ap->cur->conv, term_w()) : NULL;
                        if (text) {
                            term_suspend();
                            fputs(text, stdout);
                            fputs("\n-- end of transcript · press Enter to return --\n", stdout);
                            fflush(stdout);
                            int ch;
                            while ((ch = getchar()) != EOF && ch != '\n') { }
                            term_resume();
                            free(text);
                        }
                        ap->dirty = 1;
                    } else if (k->cp == 'v') {
                        /* open the transcript in $EDITOR (read-only view) */
                        char *text = ap->cur ? conv_export_text(&ap->cur->conv, term_w()) : NULL;
                        if (text) {
                            open_text_in_editor(ap, &text, "transcript", 1);
                            free(text);
                        }
                        ap->dirty = 1;
                    } else if (k->cp == '?') {
                        ap->transcript_help = !ap->transcript_help;
                        ap->dirty = 1;
                    } else if (k->cp == 'q' || k->cp == 'Q') {
                        ap->state = ST_CONVERSATION;
                        ap->dirty = 1;
                    }
                    break;
                }
                case K_ESC: case CTRL_KEY('c'): case CTRL_KEY('o'):
                    ap->state = ST_CONVERSATION;
                    ap->dirty = 1;
                    break;
                default: break;
            }
            break;
        }
        case ST_APPROVAL: {
            TuiSession *t = app_pending_approval_session(ap);
            if (t && t->form) { form_question(ap, t, k); break; }
            int is_plan = t && !strcmp(t->appr_kind, "plan");
            int is_question = t && !strcmp(t->appr_kind, "question");
            int is_exec = t && ux_perm_is_exec(t->appr_tool, t->appr_title), is_host = t && !strcmp(t->appr_kind, "network");
            UxPermOption opts[UX_PERM_OPTION_COUNT];
            UxPlanOption plans[UX_PLAN_OPTION_COUNT + 1];
            int nopts = is_plan ? ux_plan_options(ap->cfg.clear_on_plan, plans) : ux_perm_options(ap->cfg.managed_rules_only || (t && t->appr_once) || (t && t->appr_tool && !strcmp(t->appr_tool, "EnterPlanMode"))
                                                          ? UX_PERM_ONLY_ONCE : is_host ? UX_PERM_FOR_HOST
                                                          : is_exec && t->appr_no_auto ? 2 : is_exec, opts);
            /* Tab opens/closes the comment field (Claude Code approval UX) */
            if (ap->appr_comment_open) {
                switch (k->code) {
                    case K_TAB: ap->appr_comment_open = 0; return;
                    case K_PGUP: case K_PGDN: approval_scroll(ap, k->code); return;
                    case K_ENTER: {
                        if (t) {
                            if (is_question) {
                                if (ap->appr_comment.len) tui_approve_ex(t, 0, ap->appr_comment.s);
                                else tui_reject_ex(t, "no answer");
                            } else if (is_plan) {
                                if (plan_decide(ap, t)) return;
                            } else {
                                apply_perm_option(ap, t, opts[ap->appr_sel], ap->appr_comment.s);
                            }
                        }
                        sb_clear(&ap->appr_comment);
                        ap->appr_comment_open = 0;
                        ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
                        ap->dirty = 1;
                        return;
                    }
                    case K_BSP:
                        if (ap->appr_comment.len) {
                            ap->appr_comment.len--;
                            ap->appr_comment.s[ap->appr_comment.len] = 0;
                            ap->dirty = 1;
                        }
                        return;
                    case K_CHAR: {
                        char tmp[8]; int tl = 0;
                        uint32_t cp = k->cp;
                        if (cp < 0x80) tmp[tl++] = (char)cp;
                        else if (cp < 0x800) { tmp[tl++] = (char)(0xC0 | (cp >> 6)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                        else { tmp[tl++] = (char)(0xE0 | (cp >> 12)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                        sb_addn(&ap->appr_comment, tmp, tl ? tl : 1);
                        ap->dirty = 1;
                        return;
                    }
                    case K_ESC: case CTRL_KEY('c'):
                        sb_clear(&ap->appr_comment);
                        ap->appr_comment_open = 0;
                        if (t) tui_reject(t);
                        ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
                        ap->dirty = 1;
                        return;
                    default: return;
                }
            }
            switch (k->code) {
                case K_UP: if (ap->appr_sel > 0) ap->appr_sel--; break;
                case K_DOWN: if (ap->appr_sel < nopts - 1) ap->appr_sel++; break;
                case K_LEFT: case K_RIGHT:
                    if (is_plan && t &&
                        ux_plan_history_step(&t->plan_hist, k->code == K_LEFT ? -1 : 1)) {
                        free(t->appr_plan);
                        t->appr_plan = xstrdup(ux_plan_history_current(&t->plan_hist));
                        free(t->appr_plan_diff);
                        t->appr_plan_diff = NULL;
                        t->plan_diff = 0;
                        ap->appr_plan_off = 0;
                        ap->dirty = 1;
                    }
                    break;
                case K_PGUP: case K_PGDN: approval_scroll(ap, k->code); break;
                case K_TAB:
                    ap->appr_comment_open = 1;
                    sb_clear(&ap->appr_comment);
                    ap->dirty = 1;
                    break;
                case K_CHAR: {
                    if (is_plan && (k->cp == 'e' || k->cp == 'E')) {
                        if (t && open_text_in_editor(ap, &t->appr_plan, "plan", 0)) {
                            ap->appr_plan_edited = 1;
                            ap->appr_plan_off = 0;
                        }
                        ap->dirty = 1;
                        break;
                    }
                    if (is_plan && t && (k->cp == 'd' || k->cp == 'D')) {
                        if (t->plan_hist.sel > 0) {
                            t->plan_diff = !t->plan_diff;
                            free(t->appr_plan_diff);
                            t->appr_plan_diff = NULL;
                            if (t->plan_diff)
                                t->appr_plan_diff = diff_unified(
                                    t->plan_hist.v[t->plan_hist.sel - 1], t->appr_plan,
                                    "previous revision", "shown revision");
                            ap->appr_plan_off = 0;
                            ap->dirty = 1;
                        }
                        break;
                    }
                    if (k->cp >= '1' && k->cp <= (uint32_t)('0' + nopts))
                        ap->appr_sel = (int)(k->cp - '1');
                    break;
                }
                case K_ENTER: {
                    if (is_question) {          /* focus the answer field */
                        ap->appr_comment_open = 1;
                        ap->dirty = 1;
                        break;
                    }
                    /* "No" first opens the feedback field, like the
                     * reference's "What should Claude do instead?": the note
                     * goes back to the model with the denial. */
                    if (t && !is_plan && ap->appr_sel == nopts - 1) {
                        ap->appr_comment_open = 1;
                        sb_clear(&ap->appr_comment);
                        ap->dirty = 1;
                        break;
                    }
                    if (t) {
                        if (is_plan) {
                            if (plan_decide(ap, t)) return;
                        } else {
                            apply_perm_option(ap, t, opts[ap->appr_sel], NULL);
                        }
                    }
                    ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
                    break;
                }
                case K_ESC: case CTRL_KEY('c'): {
                    if (t) tui_reject(t);
                    ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
                    break;
                }
                default: break;
            }
            ap->dirty = 1;
            break;
        }
        case ST_CHANGE_REVIEW: {
            TuiSession *t = ap->cur;
            if (!t) { ap->state = ST_AGENTS_HUB; break; }
            if (ap->diff_ask && k->code != CTRL_KEY('x')) {
                ap->diff_ask = 0;                /* any other key withdraws the question */
                if (k->code == K_ESC) break;
            }
            switch (k->code) {
                case CTRL_KEY('x'):              /* confirms what r asked; no letter does it */
                    if (ap->diff_ask && ap->diff_sel < (int)t->nch) {
                        char msg[512];
                        int ok = tui_revert_change(t, ap->diff_sel) == 0;
                        snprintf(msg, sizeof msg, ok ? "Reverted %s" : "Could not revert %s",
                                 t->changes[ap->diff_sel].path);
                        if (ok) { tui_refresh_changes(t, -1); sys_msg(ap, msg); }
                        else sys_msg_error(ap, msg);
                    }
                    ap->diff_ask = 0;
                    break;
                case K_UP: case K_DOWN: diff_move(ap, t, k->code, 0); break;
                case K_PGUP: case K_PGDN: case K_HOME: case K_END: diff_move(ap, t, k->code, k->cp != 0); break;
                case K_ENTER:
                    if (!ap->diff_open) tui_refresh_changes(t, ap->diff_sel); /* fetch diff text */
                    ap->diff_open = !ap->diff_open;
                    ap->diff_off = 0;
                    break;
                case CTRL_KEY('c'): ap->state = ST_CONVERSATION; break;
                case K_ESC: ap->state = ST_CONVERSATION; break;
                case CTRL_KEY('g'): ap->state = ST_AGENTS_HUB; break;
                case K_CHAR: {
                    if (k->cp == 'a' || k->cp == 'A') {
                        if (ap->diff_sel < (int)t->nch) t->changes[ap->diff_sel].accepted = 1;
                    } else if (k->cp == 'j' || k->cp == 'k') {
                        diff_move(ap, t, k->cp == 'j' ? K_DOWN : K_UP, 0);
                    } else if (ap->diff_open && (k->cp == ' ' || k->cp == 'b')) {
                        diff_move(ap, t, k->cp == ' ' ? K_PGDN : K_PGUP, 1);
                    } else if (ap->diff_open && (k->cp == 'g' || k->cp == 'G')) {
                        diff_move(ap, t, k->cp == 'g' ? K_HOME : K_END, 0);
                    } else if (k->cp == 'r' || k->cp == 'R') {
                        if (ap->diff_sel < (int)t->nch && !t->changes[ap->diff_sel].reverted)
                            ap->diff_ask = 1;
                    }
                    break;
                }
                default: break;
            }
            break;
        }
        case ST_NEW_AGENT: {
            Editor *e = &ap->new_ed;
            int panel = ap->help_panel;
            ap->help_panel = 0;
            if (panel) ap->dirty = 1;
            if (panel && k->code == K_ESC) break;
            if (ap->opening && !e->buf.len && (k->code == K_ESC || k->code == CTRL_KEY('c'))) {
                if (k->code != K_ESC) ap->state = ST_EXIT;
                break;
            }
            if (ap->opening && !e->buf.len && k->code == K_LEFT) { ap->opening = 2; break; }      /* when it is there */
            if (k->code == K_CHAR && k->cp == '?' && e->buf.len == 0) {
                ap->help_panel = !panel;
                ap->dirty = 1;
                break;
            }
            if (hub_menu_key(ap, k->code)) break;
            if (e->buf.len && (k->code == K_ESC || k->code == CTRL_KEY('c') ||
                               k->code == CTRL_KEY('u'))) {
                /* as in Claude Code's agents view: Esc clears a text only when
                 * pressed twice, and Ctrl+Y brings back what was cleared */
                int64_t now = now_ms();
                int clear = k->code != K_ESC || (ap->esc_arm && now - ap->esc_arm_ms < 800);
                if (clear) { ed_kill_push(e->buf.s); ed_clear(e); }
                ap->esc_arm = !clear;
                ap->esc_arm_ms = now;
                ap->dirty = 1;
                break;
            }
            ap->esc_arm = 0;
            if (k->code == K_PASTE) { compose_paste(ap); hub_menu(ap); break; }
            /* arrows/home/end/delete/kills work like every other prompt */
            if (ed_key(e, k->code, k->cp)) {
                if (!e->buf.len && !ap->opening) ap->state = ST_AGENTS_HUB;     /* the keys of the list again */
                hub_menu(ap);
                break;
            }
            switch (k->code) {
                case K_ENTER: {
                    if (ed_backslash_newline(e)) break;
                    if (ap->pending_create) {   /* a session is just starting: send it there */
                        if (ap->opening && !ap->first_message && !ap->create_task) ap->first_message = ed_submit(e);
                        else ap->send_on_open = e->buf.len > 0;
                        break;
                    }
                    if (send_to_unopened(ap)) break;
                    char *task = ed_submit(e);
                    if (!task) break;
                    if (hub_command(ap, task)) { free(task); break; }
                    if (ap->hist_path) ed_history_append(ap->hist_path, task);
                    start_session_create(ap, task);
                    free(task);
                    ap->state = ST_AGENTS_HUB;
                    ap->dirty = 1;
                    break;
                }
                case K_ESC: case CTRL_KEY('c'): ap->state = ST_AGENTS_HUB; break;
                default: break;
            }
            break;
        }
        default: break;
    }
}

/* ---- main loop ---- */
/* discover SKILL.md files and expose each as a "/" command */
static void skills_load(App *ap) {
    ux_command_clear_dynamic();
    if (ap->state == ST_SKILLS) ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;     /* its rows are gone */
    skills_free(&ap->skills);
    skills_init(&ap->skills);
    Config *c = app_rules_of(ap, ap->root);         /* skillOverrides, of the project too */
    size_t n = skills_for(&ap->skills, ap->root, c);
    free(c);
    for (size_t i = 0; i < n; i++) {
        const Skill *sk = &ap->skills.v[i];
        if (!skills_menu_visible(sk)) continue;
        char name[SKILL_MAX_NAME + 2];
        snprintf(name, sizeof name, "/%s", sk->name);
        char *menu = skills_menu_desc(sk);
        ux_command_add_dynamic(name, sk->arg_hint ? sk->arg_hint : "", menu ? menu : sk->desc);
        free(menu);
    }
}

/* ---- background sweep: request + apply (UI thread, never waits) ---- */

static void sweep_apply(App *ap) {
    SweepEntry *v = NULL;
    size_t n = sweeper_take(ap->sweeper, &v);
    for (size_t i = 0; i < n; i++) {
        TuiSession *t = app_session_by_id(ap, v[i].id);
        if (!t) {
            app_sync_sessions(ap);
            t = app_session_by_id(ap, v[i].id);
            if (!t) continue;                 /* a later sweep retries */
            ap->dirty = 1;
        }
        if (tui_apply_probe(t, &v[i])) ap->dirty = 1;
        note_session_toast(ap, t);
        /* details pane: agent.list of the selected session */
        if (v[i].has_agents && ap->hub_details && hub_selected(ap) == t) {
            j_free(ap->hub_agents);
            ap->hub_agents = v[i].agents;
            v[i].agents = NULL;
            snprintf(ap->hub_agents_id, sizeof ap->hub_agents_id, "%s", t->id);
            ap->dirty = 1;
        }
        if (v[i].has_history && ap->state == ST_SUBAGENT && ap->cur &&
            !strcmp(v[i].id, ap->cur->id) &&
            !strcmp(v[i].history_agent, ap->subagent_name)) {
            apply_subagent_history(ap, v[i].history);
            v[i].history = NULL;
        }
    }
    sweeper_entries_free(v, n);
}

static void sweep_tick(App *ap) {
    int gone = 0;
    for (size_t i = 0; i < ap->nsess; i++) {
        TuiSession *t = ap->sess[i];
        if (t->attached || (!t->responds && !t->hung)) continue;
        char sock[700];
        session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
        if (fs_exists(sock)) continue;
        t->responds = 0;
        t->hung = 0;
        gone = 1;
    }
    if (gone) app_sync_sessions(ap);          /* registry index */
    maybe_respawn(ap);
    if (pthread_mutex_trylock(&ap->smgr_mx) == 0) {
        smgr_reap(&ap->smgr);
        pthread_mutex_unlock(&ap->smgr_mx);
    }
TuiSession *sel = NULL;
    const char *focus_agent = NULL;
    if (ap->hub_details && ap->state == ST_AGENTS_HUB)
        sel = hub_selected(ap);
    else if (ap->state == ST_SUBAGENT && ap->cur) {
        sel = ap->cur;
        if (!ap->subagent_search_active && !ap->subagent_save_active &&
            !ap->subagent_summary)
            focus_agent = ap->subagent_name;   /* live transcript */
    }
    if (ap->hub_stop.armed) {
        TuiSession *st = hub_selected(ap);
        if (!st || !stop_confirm_active(&ap->hub_stop, st->id, now_ms())) {
            stop_confirm_clear(&ap->hub_stop);
            if (strstr(ap->hub_note, "ctrl+x to confirm")) ap->hub_note[0] = 0;
            ap->dirty = 1;
        }
    }
    sweeper_request(ap->sweeper, sel ? sel->id : NULL, focus_agent);
}

/* askUserQuestionTimeout: a question that nobody touches goes on by itself, with
 * the last 20 seconds counted down. Not while the window is known to be in front. */
static void question_clock(App *ap) {
    static const struct { const char *name; int seconds; } WAITS[] = { { "60s", 60 }, { "5m", 300 }, { "10m", 600 } };
    TuiSession *t = ap->state == ST_APPROVAL ? app_pending_approval_session(ap) : NULL;
    int wait = 0, left = 0;
    for (size_t i = 0; i < sizeof WAITS / sizeof *WAITS; i++)
        if (!strcmp(ap->cfg.question_wait, WAITS[i].name)) wait = WAITS[i].seconds;
    if (!wait || !t || strcmp(t->appr_kind, "question")) {
        ap->ask_of = NULL;
    } else {
        int64_t now = now_ms();
        if (ap->ask_of != t || term_focus() == 1) ap->ask_since = now;
        if (ap->last_input > ap->ask_since) ap->ask_since = ap->last_input;
        ap->ask_of = t;
        left = wait - (int)((now - ap->ask_since) / 1000);
        if (left <= 0) {
            tui_reject_ex(t, UX_AWAY_NOTE);
            sb_clear(&ap->appr_comment);
            ap->appr_comment_open = 0;
            ap->ask_of = NULL;
            ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
            sys_msg(ap, "No answer: the agent goes on without one.");
            left = 0;
        } else if (left > 20) left = 0;
    }
    if (left != ap->ask_left) { ap->ask_left = left; ap->dirty = 1; }
}

int app_run(App *ap) {
    tasks_view(ap, -1);
    app_screen_settings(ap);
    app_cleanup(ap);
    skills_load(ap);
    agent_notes_load(ap);
    ap->sweeper = sweeper_new(&ap->smgr.rt);
    ap->dirty = 1;
    if (ap->state == ST_AGENTS_HUB) start_from_command_line(ap);
    while (ap->state != ST_EXIT) {
        /* drain internal events (background creation, shell completion) */
        Ev e;
        shell_jobs_poll(ap);
        app_follow_tree(ap);
        app_follow_mode(ap);
        panel_follow(ap);
        continue_from_command_line(ap);
        model_popup_refreshed(ap);
        while (ev_poll(&e)) {
            if (e.type == EV_SESS_CREATED) finish_session_create(ap);
            if (e.type == EV_SESS_CREATED) finish_session_respawn(ap);
            if (e.type == EV_SESS_CREATED) finish_hub_stop(ap);
            if (plugin_panel_poll(ap->plugins)) ap->dirty = 1;
            if (e.type == EV_SHELL_DONE) finish_shell(ap);
            if (e.type == EV_FILES_INDEXED) popup_files_refreshed(ap);
            if (e.type == EV_APPROVAL && app_pending_approval_session(ap)) {
                if (ap->state == ST_CONVERSATION || ap->state == ST_AGENTS_HUB ||
                    ap->state == ST_CHANGE_REVIEW || ap->state == ST_NEW_AGENT ||
                    ap->state == ST_HELP || ap->state == ST_TRANSCRIPT) {
                    ap->state = ST_APPROVAL;
                    ap->appr_sel = 0;
                    ap->appr_plan_off = 0;
                    ap->appr_comment_open =
        (app_pending_approval_session(ap) &&
         !strcmp(app_pending_approval_session(ap)->appr_kind, "question")) ? 1 : 0;
                    sb_clear(&ap->appr_comment);
                }
            }
            ap->dirty = 1;
        }

        /* permission-mode auto responses (CC parity; destructive operations
         * always prompt in every mode except an explicit dontAsk decline --
         * fdx security boundary) */
        TuiSession *pending = app_pending_approval_session(ap);
        if (pending && !ap->shell_busy && strcmp(pending->appr_kind, "plan") != 0) {
            /* the tool itself, not its title: an MCP server names its tools */
            const char *tool = pending->appr_tool && pending->appr_tool[0]
                                   ? pending->appr_tool
                                   : approval_tool_name(pending->appr_title);
            tui_use_dirs(pending);
            PermDecision pd = perm_evaluate_in(&ap->cfg, pending->project, tool,
                                               pending->appr_target);
            /* the settings of the session's project can turn bypass mode off */
            UxMode mode = ap->mode;
            if ((mode == UX_MODE_BYPASS && pending->appr_no_bypass) ||
                (mode == UX_MODE_AUTO && pending->appr_no_auto)) mode = UX_MODE_MANUAL;
            int decision = agent_mode_answers(mode, pd, pending->project, tool, pending->appr_target,
                                              pending->appr_kind, pending->appr_destructive,
                                              pending->appr_by_rule);
            int unasked = decision == UX_DECIDE_ASK && ap->cfg.perm_deny_prompts;
            if (unasked) decision = UX_DECIDE_DECLINE;
            if (decision == UX_DECIDE_APPROVE) {
                tui_approve(pending, 0);
                if (ap->cur == pending)
                    if (ap->mode != UX_MODE_BYPASS) sys_msg(ap, xstrdupf("Auto-approved by %s mode.", ux_mode_label(ap->mode)));
            } else if (decision == UX_DECIDE_DECLINE) {
                tui_reject_ex(pending, unasked
                                        ? "it needs an approval, and the settings deny instead of "
                                          "asking (permissions.denyInsteadOfPrompting)"
                                        : ap->mode == UX_MODE_DONT_ASK
                                        ? "declined by don't ask mode"
                                        : "declined by a deny rule");
                if (ap->cur == pending)
                    sys_msg(ap, unasked ? xstrdup("Declined without asking (permissions.denyInsteadOfPrompting).")
                                        : xstrdupf("Auto-declined by %s mode.", ux_mode_label(ap->mode)));
            }
            /* answered: do not leave an empty card whose "Yes" would go to
             * the next request */
            if (decision != UX_DECIDE_ASK && ap->state == ST_APPROVAL &&
                !app_pending_approval_session(ap)) {
                ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
                ap->dirty = 1;
            }
        }

        /* pump IPC events for all attached sessions */
        for (size_t i = 0; i < ap->nsess; i++) {
            if (tui_pump(ap->sess[i], 0)) ap->dirty = 1;
            if (ap->sess[i]->take_due) take_queued(ap, ap->sess[i]);
            note_session_toast(ap, ap->sess[i]);
            if (ap->sess[i]->turn_took) note_turn_time(ap, ap->sess[i]);
            notify_away(ap, ap->sess[i]);
        }

        /* The process of the open session went away: say so, once, and leave a
         * question that nobody can answer any more. */
        if (ap->cur && ap->cur->lost && !ap->cur->lost_told) {
            ap->cur->lost_told = 1;
            sys_msg(ap, ap->cur->exited_cleanly || session_stop_marked(&ap->smgr.rt, ap->cur->id)
                ? "This session was stopped; the conversation is saved. "
                  "Your next message starts it again."
                : "The session process ended unexpectedly; the conversation is saved. "
                  "Your next message starts it again.");
            ap->dirty = 1;
        }
        if (ap->state == ST_APPROVAL && !app_pending_approval_session(ap)) {
            ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
            ap->appr_comment_open = 0;
            sb_clear(&ap->appr_comment);
            ap->dirty = 1;
        }

        /* A session may push a theme change (or another client may). Apply it
         * only to the view that is showing, keeping other sessions' state. */
        for (size_t i = 0; i < ap->nsess; i++) {
            char *seq = ap->sess[i]->terminal_sequence;
            if (!seq) continue;
            ap->sess[i]->terminal_sequence = NULL;
            if (hooks_terminal_sequence_ok(seq)) term_pass(seq);
            free(seq);
        }
        if (ap->cur && ap->cur->theme_dirty) {
            if (ux_theme_apply_name(ap->cur->theme) >= 0) ap->dirty = 1;
            ap->cur->theme_dirty = 0;
        }

        /* approval arrivals switch the screen */
        if (app_pending_approval_session(ap) &&
            (ap->state == ST_CONVERSATION || ap->state == ST_AGENTS_HUB)) {
            ap->state = ST_APPROVAL;
            ap->appr_sel = 0;
            ap->appr_plan_off = 0;
            ap->appr_plan_edited = 0;
            ap->appr_comment_open =
        (app_pending_approval_session(ap) &&
         !strcmp(app_pending_approval_session(ap)->appr_kind, "question")) ? 1 : 0;
            sb_clear(&ap->appr_comment);
            ap->dirty = 1;
        }

        question_clock(ap);
        if (keymap_expired(now_ms())) {
            toast(ap, UX_TOAST_TURN_DONE, "Key sequence cancelled after 3 seconds.");
            ap->dirty = 1;
        }

        /* periodic discovery refresh (PRD 13.3: footer shows real count) */
        int64_t now = now_ms();
        ux_toast_pause(&ap->toasts,
                       ap->state == ST_APPROVAL || ap->state == ST_HELP ||
                       ap->state == ST_TRANSCRIPT, now);
        if (ux_toast_expire(&ap->toasts, now)) ap->dirty = 1;
        if (now - ap->last_discover > 2500) {
            ap->last_discover = now;
            sweep_tick(ap);
            ap->dirty = 1;
        }
        sweep_apply(ap);

        /* the task manager shows live output while it is open */
        if (ap->state == ST_TASKS && now - ap->last_tasks_refresh > 700) {
            tasks_refresh(ap);
            ap->dirty = 1;
        }

        /* spinner tick — state-driven: advances only while a session or a
         * local shell command is actually running (never when idle) */
        int working = ap->shell_busy;
        for (size_t i = 0; i < ap->nsess; i++)
            if (ap->sess[i]->status == AG_WORKING || ap->sess[i]->status == AG_WAITING) working++;
        if (ap->popup.kind == POPUP_HUB && ap->state != ST_NEW_AGENT) app_popup_close(ap);
        app_progress(ap, working > 0);
        if (working > 0 && ap->cfg.animation) {
            if (now - ap->last_spin >= 240) {
                ap->last_spin = now;
                ap->spin++;
                ap->dirty = 1;
            }
        }

        if (now - ap->last_agents_draw >= 1000) {
            UxAgentRow r[FOOT_AGENTS_MAX];
            int done;
            int any = app_agent_rows(ap, r, &done) > 0 || done;
            if (any || ap->last_agents_draw) ap->dirty = 1;     /* once more when they are gone */
            ap->last_agents_draw = any ? now : 0;
        }

        if (term_check_resize()) { term_clear_screen(); ap->dirty = 1; }
        statusbar_tick(ap);

        approval_follow(ap);
        if (ap->appr_fresh) approval_drop_early_keys(ap);      /* before the drawing: a quick answer counts */
        if (ap->dirty) {
            if (ap->state == ST_CONVERSATION && ap->cur && ap->cur->attached && !ap->cur->effort_known) {
                TuiEffort asked;
                tui_effort(ap->cur, NULL, &asked);      /* for the row above the input */
            }
            ui_render(ap);
            ap->dirty = 0;
        }

        Key k;
        int has = term_read_key(&k, 50);
        app_follow_ground(ap);
        if (term_eof()) break;
        if (has) {
            if (k.code != K_MOUSEMOVE) ap->last_input = now_ms();
            dispatch(ap, &k);
            ap->dirty = 1;
        }
    }

    app_progress(ap, 0);
    statusbar_end(ap);
    sweeper_free(ap->sweeper);     /* cancels a probe in flight */
    ap->sweeper = NULL;
    /* detach: sessions keep running (Rule 2); nothing else to clean up */
    const TuiSession *told = ap->sched_note ? ap->cur : NULL;      /* it was ended just now */
    for (size_t i = 0; i < ap->nsess; i++) {
        if (ap->sess[i] != told) note_scheduled(ap, ap->sess[i]);
        tui_detach(ap->sess[i]);
    }
    j_free(ap->team);
    ap->team = NULL;
    j_free(ap->tasks);
    ap->tasks = NULL;
    free(ap->tasks_order);
    ap->tasks_order = NULL;
    j_free(ap->hub_agents);
    ap->hub_agents = NULL;
    ux_command_clear_dynamic();
    keymap_free();
    skills_free(&ap->skills);
    free(ap->skill_dirs);
    free(ap->skills_state);
    panel_free(&ap->panel);
    ap->skill_dirs = NULL;
    ap->skills_state = NULL;
    app_popup_close(ap);
    fileindex_free(ap->files);        /* cancels a running index build */
    ap->files = NULL;
    return 0;
}
