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
#include "app.h"
#include "render.h"
#include "term.h"
#include "events.h"
#include "util.h"
#include "conversation.h"
#include "agent/provider_registry.h"
#include "auth.h"
#include "agent/model_discovery.h"
#include "agent/sysprompt.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>

/* ---- helpers ---- */
static void sys_msg(App *ap, const char *text) {
    if (!ap->cur) return;
    conv_add_system(&ap->cur->conv, text);
    ap->dirty = 1;
}

static void sys_msg_error(App *ap, const char *text) {
    if (!ap->cur) return;
    conv_add_error(&ap->cur->conv, text);
    ap->dirty = 1;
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

TuiSession *app_pending_approval_session(App *ap) {
    if (ap->cur && ap->cur->appr_pending) return ap->cur;
    for (size_t i = 0; i < ap->nsess; i++)
        if (ap->sess[i]->appr_pending) return ap->sess[i];
    return NULL;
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
        if (ap->hist_path) ed_history_load(&t->ed, ap->hist_path);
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

static void resume_filter(App *ap) {
    free(ap->resume_idx);
    ap->resume_idx = NULL;
    ap->resume_m = 0;
    const char *q = ap->resume_ed.buf.s;
    size_t cap = 0;
    for (size_t i = 0; i < ap->resume_n; i++) {
        StoredSession *s = &ap->resume_v[i];
        int match = 1;
        if (q[0]) {
            char hay[640];
            snprintf(hay, sizeof hay, "%s %s", s->id, s->title);
            match = fuzzy_match(q, hay) || strcasestr(hay, q) != NULL;
        }
        if (!match) continue;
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
    free(ap->resume_v);
    ap->resume_v = NULL;
    ap->resume_n = 0;
    smgr_list_persisted_ex(&ap->smgr, ap->root, ap->resume_show_archived,
                           &ap->resume_v, &ap->resume_n);
    resume_filter(ap);
}

void app_open_resume_picker(App *ap) {
    ed_clear(&ap->resume_ed);
    ap->resume_sel = 0;
    ap->resume_note[0] = 0;
    ap->resume_rename_active = 0;
    ap->resume_show_archived = 0;
    resume_reload(ap);
    ap->state = ST_RESUME;
    ap->dirty = 1;
}

/* ---- rewind menu (/rewind, fast double Esc on empty input) ---- */

void app_open_rewind(App *ap) {
    free(ap->rewind_v);
    ap->rewind_v = NULL;
    ap->rewind_n = 0;
    ap->rewind_sel = 0;
    ap->rewind_code = 1;
    ap->rewind_note[0] = 0;
    TuiSession *t = ap->cur;
    if (!t) { sys_msg(ap, "No session attached."); return; }
    /* newest checkpoint first: rewinding usually targets the last turn */
    for (size_t i = t->conv.n; i > 0; i--) {
        Msg *m = t->conv.msgs[i - 1];
        if (m->type != MSG_USER) continue;
        ap->rewind_v = xrealloc(ap->rewind_v, (ap->rewind_n + 1) * sizeof *ap->rewind_v);
        RewindItem *it = &ap->rewind_v[ap->rewind_n++];
        it->msg_id = m->id;
        const char *txt = m->text ? m->text : "";
        size_t w = 0;
        while (txt[w] && txt[w] != '\n' && w < sizeof it->label - 1) {
            it->label[w] = txt[w]; w++;
        }
        it->label[w] = 0;
        if (!it->label[0]) snprintf(it->label, sizeof it->label, "(empty message)");
    }
    if (ap->rewind_n == 0) {
        sys_msg(ap, "Nothing to rewind to yet.");
        return;
    }
    ap->state = ST_REWIND;
    ap->dirty = 1;
}

static void rewind_apply(App *ap) {
    if (!ap->cur || ap->rewind_n == 0) return;
    RewindItem *it = &ap->rewind_v[ap->rewind_sel];
    /* keep the full prompt: the mirror drops it when the rewind lands */
    char *draft = NULL;
    for (size_t i = 0; i < ap->cur->conv.n; i++) {
        Msg *m = ap->cur->conv.msgs[i];
        if (m->type == MSG_USER && m->id == it->msg_id) {
            draft = xstrdup(m->text ? m->text : "");
            break;
        }
    }
    int nrev = 0;
    if (tui_rewind(ap->cur, it->msg_id, ap->rewind_code, &nrev) != 0) {
        free(draft);
        snprintf(ap->rewind_note, sizeof ap->rewind_note,
                 "Rewind failed (the agent may be working).");
        ap->dirty = 1;
        return;
    }
    /* put the rewound prompt back in the editor, like Claude Code */
    ed_set_text(&ap->cur->ed, draft ? draft : it->label);
    free(draft);
    if (nrev > 0)
        sys_msg(ap, xstrdupf("Rewound to checkpoint; restored conversation and %d file change%s.",
                             nrev, nrev == 1 ? "" : "s"));
    else
        sys_msg(ap, ap->rewind_code
                    ? "Rewound to checkpoint; restored conversation (no file changes to undo)."
                    : "Rewound to checkpoint; restored conversation only.");
    ap->state = ST_CONVERSATION;
    ap->dirty = 1;
}

/* ---- Agents Hub details pane ---- */

static TuiSession *hub_selected(App *ap) {
    if (ap->nsess == 0) return NULL;
    if (ap->hub_sel < 0) ap->hub_sel = 0;
    if (ap->hub_sel >= (int)ap->nsess) ap->hub_sel = (int)ap->nsess - 1;
    return ap->sess[ap->hub_sel];
}

/* refresh the agent.list mirror for the selected session (details pane) */
static void hub_fetch_agents(App *ap) {
    j_free(ap->hub_agents);
    ap->hub_agents = NULL;
    ap->hub_agents_id[0] = 0;
    if (!ap->hub_details) return;
    TuiSession *t = hub_selected(ap);
    if (!t || t->hung) return;
    char sock[700];
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
    pthread_mutex_unlock(&ap->smgr_mx);
    ap->hub_agents = tui_hub_agents(t, sock);
    snprintf(ap->hub_agents_id, sizeof ap->hub_agents_id, "%s", t->id);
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
    if (tui_hub_spawn(t, sock, "coder", ap->hub_spawn_ed.buf.s,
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

/* attach helper: connect a session and open its conversation */
static int attach_and_open(App *ap, TuiSession *t) {
    char sock[700], err[256];
    pthread_mutex_lock(&ap->smgr_mx);
    session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
    pthread_mutex_unlock(&ap->smgr_mx);
    if (tui_attach(t, sock, err, sizeof err) != 0) {
        if (ap->cur) sys_msg_error(ap, err);
        t->responds = 0;
        return -1;
    }
    ap->cur = t;
    ap->state = ST_CONVERSATION;
    int um = ux_mode_from_name(t->mode);
    if (um >= 0) ap->mode = (UxMode)um;   /* reattach shows the true mode */
    app_popup_close(ap);
    ap->search_active = 0;
    ap->esc_arm = 0;
    term_clear_screen();          /* never leave cells from the previous session */
    ap->dirty = 1;
    return 0;
}

int app_send_user_message(App *ap, TuiSession *t, const char *text, Attachment **atts, size_t natt) {
    if (!t) return -1;
    /* expand pasted-text attachments into the prompt (PRD 14.1) */
    Sb prompt; sb_init(&prompt);
    sb_add(&prompt, text);
    JVal *payload = j_arr();
    for (size_t i = 0; i < natt; i++) {
        Attachment *at = atts[i];
        sb_addf(&prompt, "\n\n--- Pasted text #%s (+%zu lines) ---\n%s\n--- end pasted text ---",
                at->id, at->lines, at->content);
        JVal *o = j_obj();
        j_obj_set(o, "name", j_str(at->id));
        j_obj_set(o, "content", j_str(at->content));
        j_arr_add(payload, o);
    }
    int queued = 0;
    if (tui_send(t, prompt.s, payload, &queued) != 0) {
        j_free(payload);   /* freed by tui_send on success (consumed) */
        sb_free(&prompt);
        sys_msg_error(ap, "Failed to send: session not attached or not controller.");
        return -1;
    }
    sb_free(&prompt);
    if (queued)
        conv_add_system(&t->conv, "Message queued — it will run when the current task finishes.");
    ap->dirty = 1;
    return 0;
}

Attachment *app_add_attachment(App *ap, const char *content) {
    char idbuf[16];
    snprintf(idbuf, sizeof idbuf, "%d", ap->next_att_id++);
    Attachment *at = att_new(idbuf, content);
    if (ap->natt == ap->attcap) { ap->attcap = ap->attcap ? ap->attcap * 2 : 4; ap->atts = xrealloc(ap->atts, ap->attcap * sizeof *ap->atts); }
    ap->atts[ap->natt++] = at;
    return at;
}

/* ---- popups ---- */
#define POPUP_VIEW_MAX 200

void app_popup_close(App *ap) {
    Popup *p = &ap->popup;
    fs_free_list(p->all_items, p->nall);
    fs_free_list(p->all_descs, p->nall);
    if (p->files) fileindex_release(ap->files, p->files);
    free(p->items);
    free(p->descs);
    memset(p, 0, sizeof *p);
    p->kind = POPUP_NONE;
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

void app_build_command_popup(App *ap) {
    size_t n = ux_command_count();
    char **items = xmalloc((n + 1) * sizeof *items);
    char **descs = xmalloc((n + 1) * sizeof *descs);
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        const UxCmd *c = ux_command_at(i);
        if (!c || c->hidden) continue;
        if (c->args && c->args[0])
            items[k] = xstrdupf("%s %s", c->name, c->args);
        else
            items[k] = xstrdup(c->name);
        descs[k] = xstrdup(c->desc);
        k++;
    }
    popup_set_owned(ap, POPUP_COMMANDS, items, descs, k);
    app_popup_filter(ap);
}

static void files_indexed(void *ud) {     /* index worker thread */
    (void)ud;
    ev_post(EV_FILES_INDEXED, 0);
}

/* Shows the cached list at once and refreshes it in the background. The
 * caller sets token_start and filters. */
void app_build_files_popup(App *ap) {
    app_popup_close(ap);          /* wipes popup state */
    if (!ap->files)
        ap->files = fileindex_new(ap->root, FILEINDEX_MAX_FILES, files_indexed, NULL);
    ap->popup.kind = POPUP_FILES;
    ap->popup.files = fileindex_acquire(ap->files);
    fileindex_refresh(ap->files);
}

/* a new file list arrived: swap it in, keeping the highlighted path */
static void popup_files_refreshed(App *ap) {
    Popup *p = &ap->popup;
    if (p->kind != POPUP_FILES) return;
    char *was = p->n ? xstrdup(p->items[p->sel]) : NULL;
    FileList *old = p->files;
    p->files = fileindex_acquire(ap->files);
    app_popup_filter(ap);
    for (size_t i = 0; was && i < p->n; i++)
        if (!strcmp(p->items[i], was)) { p->sel = (int)i; break; }
    free(was);
    fileindex_release(ap->files, old);
}

void app_build_model_popup(App *ap) {
    /* Live discovery is opt-in. The TUI has no async popup loading, so the
     * short-timeout request runs before the picker is rendered; anything that
     * goes wrong is reported and the static catalog is shown instead. */
    char **live = NULL;
    size_t nlive = 0;
    if (ap->cfg.discover_models) {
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
    popup_set_owned(ap, POPUP_MODEL, items, descs, n);
}

void app_build_theme_popup(App *ap) {
    size_t n = ux_theme_count();
    char **items = xmalloc((n + 1) * sizeof *items);
    char **descs = xmalloc((n + 1) * sizeof *descs);
    for (size_t i = 0; i < n; i++) {
        items[i] = xstrdup(ux_theme_name(i));
        descs[i] = xstrdup(ux_theme_get() == i ? "active" : "");
    }
    popup_set_owned(ap, POPUP_THEME, items, descs, n);
}

/* defined with the permission scope helpers below */
static void perm_scope_path(App *ap, const char *scope, char *buf, size_t n);
static void profiles_path(char *buf, size_t n);

static int app_settings_changed_count(App *ap) {
    Popup *p = &ap->popup;
    int changed = 0;
    for (int i = 0; i < config_setting_count(); i++) {
        char one[160];
        if (config_setting_diff(&ap->cfg, i, p->settings_before[i],
                                i == 8 ? p->settings_mode_before : NULL, one, sizeof one))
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
        if (!config_setting_diff(&ap->cfg, i, p->settings_before[i],
                                 i == 8 ? p->settings_mode_before : NULL, one, sizeof one))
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
    int before[16];
    memcpy(before, p->settings_before, sizeof before);
    char mode_before[24];
    snprintf(mode_before, sizeof mode_before, "%s", p->settings_mode_before);
    int searching = p->searching;
    int confirm_leave = p->confirm_leave;

    int matches[16];
    int n = config_setting_filter(&ap->cfg, query, matches, 16);
    char **items = xmalloc((size_t)(n + 1) * sizeof *items);
    char **descs = xmalloc((size_t)(n + 1) * sizeof *descs);
    for (int i = 0; i < n; i++) {
        int row = matches[i];
        char value[64], desc[128];
        config_setting_value(&ap->cfg, row, value, sizeof value);
        snprintf(desc, sizeof desc, "%s · %s", value, config_setting_scope_label(&ap->cfg, row));
        items[i] = xstrdup(config_setting_label(row));
        descs[i] = xstrdup(desc);
    }
    popup_set_owned(ap, POPUP_SETTINGS, items, descs, (size_t)n);

    p = &ap->popup;
    snprintf(p->query, sizeof p->query, "%s", query);
    memcpy(p->settings_before, before, sizeof before);
    snprintf(p->settings_mode_before, sizeof p->settings_mode_before, "%s", mode_before);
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
    for (int i = 0; i < config_setting_count(); i++) {
        char value[64];
        config_setting_value(&ap->cfg, i, value, sizeof value);
        if (i == 8) {
            strncpy(p->settings_mode_before, value, sizeof p->settings_mode_before - 1);
            p->settings_mode_before[sizeof p->settings_mode_before - 1] = 0;
        } else {
            p->settings_before[i] = !strcmp(value, "on");
        }
    }
    app_build_settings_popup(ap);
}

static void app_settings_adjust(App *ap, int delta) {
    Popup *p = &ap->popup;
    if (p->sel < 0 || p->sel >= p->settings_count) return;
    int row = p->settings_rows[p->sel];
    if (!config_setting_adjust(&ap->cfg, row, delta)) return;
    char path[1024], ppath[1024];
    perm_scope_path(ap, "user", path, sizeof path);
    (void)config_setting_save(&ap->cfg, row, path);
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
        if (row < 0) return;
        config_setting_reset(&ap->cfg, row);
        (void)config_setting_save(&ap->cfg, row, path);
    }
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

/* rebuild the visible view from the full list; safe after any edit */
void app_popup_filter(App *ap) {
    Popup *p = &ap->popup;
    if (p->kind == POPUP_NONE) return;
    char *token = popup_token(ap);
    p->n = p->total = 0;
    if (p->kind == POPUP_FILES) {
        p->sel = 0;                       /* the best match */
        if (p->files) {
            uint32_t hit[POPUP_VIEW_MAX];
            p->n = filelist_search(p->files, token, hit, POPUP_VIEW_MAX, &p->total);
            p->items = xrealloc(p->items, (p->n + 1) * sizeof *p->items);
            for (size_t i = 0; i < p->n; i++)
                p->items[i] = (char *)filelist_path(p->files, hit[i]);
        }
    } else if (p->kind == POPUP_COMMANDS) {
        /* Command-name matches rank before description-only matches: typing
         * /model must offer /model before /compact, whose description also
         * contains the word "model". An empty token matches every name. */
        for (int pass = 0; pass < 2; pass++) {
            for (size_t i = 0; i < p->nall; i++) {
                int name_hit = !token[0] || strcasestr(p->all_items[i], token);
                int desc_hit = p->all_descs[i] && strcasestr(p->all_descs[i], token);
                if (pass == 0 ? !name_hit : (name_hit || !desc_hit)) continue;
                p->items[p->n] = p->all_items[i];
                p->descs[p->n++] = p->all_descs[i];
            }
        }
        p->total = p->n;
        if (p->sel >= (int)p->n) p->sel = p->n > 0 ? (int)p->n - 1 : 0;
    } else {
        for (size_t i = 0; i < p->nall; i++) {
            if (token[0] && !strcasestr(p->all_items[i], token))
                continue;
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

/* Switch provider/model for this process, for sessions it starts and, when it
 * is idle, for the attached one. While the provider stays the same its base
 * URL, dialect and key variable are kept: it may be a gateway, and its key
 * must not be sent to the provider's public endpoint. Another provider brings
 * its own, from its "providers" definition or the catalog. */
static void app_set_model(App *ap, const char *prov, const char *model) {
    Config *c = &ap->cfg;
    if (!prov[0] || !model[0]) return;
    char p[sizeof c->provider], m[sizeof c->default_model];
    snprintf(p, sizeof p, "%s", prov);
    snprintf(m, sizeof m, "%s", model);
    if (strcmp(c->provider, p) != 0 || !c->provider_base_url[0]) {
        const CustomProvider *cp = config_provider_find(c, p);
        const ProviderModel *pm = provider_catalog_match(p, m);
        if (pm && strcmp(pm->provider, p) != 0) pm = NULL;
        const char *base = cp && cp->base_url[0] ? cp->base_url
                         : pm ? pm->base_url : "";
        if (base[0])
            snprintf(c->provider_base_url, sizeof c->provider_base_url, "%s", base);
        snprintf(c->dialect, sizeof c->dialect, "%s",
                 cp && cp->dialect[0] ? cp->dialect
                 : provider_dialect_resolve(p, m, NULL) == PROV_DIALECT_ANTHROPIC
                 ? "anthropic" : "openai");
        if (cp && cp->api_key_env[0])
            snprintf(c->api_key_env, sizeof c->api_key_env, "%s", cp->api_key_env);
        else if (pm && pm->key_env)
            snprintf(c->api_key_env, sizeof c->api_key_env, "%s", pm->key_env);
        else
            auth_key_env(p, c->api_key_env, sizeof c->api_key_env);
    }
    snprintf(c->provider, sizeof c->provider, "%s", p);
    snprintf(c->default_model, sizeof c->default_model, "%s", m);
    setenv("FDX_PROVIDER", p, 1);
    setenv("FDX_MODEL", m, 1);
    if (c->provider_base_url[0]) setenv("FDX_BASE_URL", c->provider_base_url, 1);
    if (c->dialect[0]) setenv("FDX_DIALECT", c->dialect, 1);
    if (c->api_key_env[0]) setenv("FDX_API_KEY_ENV", c->api_key_env, 1);
    int live = ap->cur ? tui_set_model(ap->cur, c) : -1;
    sys_msg(ap, xstrdupf("Model set to %s/%s · %s", p, m,
                         live == 0 ? "session updated"
                                   : "applies to new sessions (session busy or detached)"));
}

void app_popup_accept(App *ap) {
    if (ap->popup.kind == POPUP_NONE || ap->popup.n == 0) return;
    if (ap->popup.kind == POPUP_SETTINGS) {
        app_settings_adjust(ap, 1);
        return;
    }
    if (ap->popup.kind == POPUP_MODEL) {
        char spec[FDX_PROVIDER_ID_MAX + 72];
        snprintf(spec, sizeof spec, "%s", ap->popup.items[ap->popup.sel]);
        char *mark = strstr(spec, " ✔");
        if (mark) *mark = 0;
        /* Live entries keep the configured base URL; catalog entries carry
         * their own default endpoint. */
        int is_live = !strncmp(ap->popup.descs[ap->popup.sel], "live", 4);
        const ProviderModel *pm = is_live ? NULL : provider_catalog_find(spec);
        const char *slash = strchr(spec, '/');
        if (pm) {
            app_set_model(ap, pm->provider, pm->model);
        } else if (slash) {
            char prov[FDX_PROVIDER_ID_MAX];
            snprintf(prov, sizeof prov, "%.*s", (int)(slash - spec), spec);
            app_set_model(ap, prov, slash + 1);
        } else {
            app_set_model(ap, ap->cfg.provider, spec);
        }
        app_popup_close(ap);
        ap->dirty = 1;
        return;
    }
    if (ap->popup.kind == POPUP_THEME) {
        for (size_t i = 0; i < ux_theme_count(); i++)
            if (strcmp(ux_theme_name(i), ap->popup.items[ap->popup.sel]) == 0) {
                ux_theme_set(i);
                snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%.15s", ux_theme_name(i));
                sys_msg(ap, xstrdupf("Theme set to '%s'.", ux_theme_name(i)));
                break;
            }
        app_popup_close(ap);
        ap->dirty = 1;
        return;
    }
    Editor *e = ap->cur ? &ap->cur->ed : &ap->new_ed;
    const char *pick = ap->popup.items[ap->popup.sel];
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
    ed_insert(e, " ", 1);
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

void app_start_shell(App *ap, TuiSession *t, const char *cmd) {
    if (ap->shell_busy) { sys_msg_error(ap, "A shell command is already running."); return; }
    if (!t) { sys_msg_error(ap, "No session attached — open one first (Ctrl+G)."); return; }
    if (strlen(cmd) >= sizeof ap->shell_cmd) {   /* never run a cut-off command */
        sys_msg_error(ap, "Shell command too long.");
        return;
    }
    snprintf(ap->shell_cmd, sizeof ap->shell_cmd, "%s", cmd);
    snprintf(ap->shell_id, sizeof ap->shell_id, "%s", t->id);
    sb_clear(&ap->shell_out);
    ap->shell_busy = 1;
    /* local mirror: the command itself shows immediately */
    char label[560];
    snprintf(label, sizeof label, "Bash(%.*s)", (int)sizeof label - 16, cmd);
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
                              ap->shell_out.len ? ap->shell_out.s : "(no output)", st);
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

/* Open the draft in $VISUAL/$EDITOR (fallback vi). The terminal is handed over
 * while the editor runs and always restored afterwards; on failure or an empty
 * result the draft is kept and the temp file is removed in every path. */
static void open_external_editor(App *ap, Editor *e) {
    const char *ed = getenv("VISUAL");
    if (!ed || !*ed) ed = getenv("EDITOR");
    if (!ed || !*ed) ed = "vi";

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

    char qpath[1200];
    sh_quote(qpath, sizeof qpath, tmpl);
    char cmd[1600];
    snprintf(cmd, sizeof cmd, "%s %s", ed, qpath);

    term_suspend();
    int rc = system(cmd);
    term_resume();
    ap->dirty = 1;

    int loaded = -1;
    if (rc == 0) loaded = ed_draft_load(e, tmpl);
    unlink(tmpl);

    if (rc != 0) sys_msg_error(ap, "Editor exited with an error; draft kept.");
    else if (loaded < 0) sys_msg_error(ap, "Editor: could not read the result; draft kept.");
    else if (loaded == 0) sys_msg(ap, "Editor returned an empty draft; draft kept.");
    else sys_msg(ap, "Draft updated in the editor (Ctrl+_ undoes).");
}

/* ---- help overlay ---- */
void app_show_help(App *ap) {
    if (ap->state != ST_HELP) ap->help_return = ap->state;
    ap->state = ST_HELP;
    ap->dirty = 1;
}

/* ---- slash commands ---- */
static void cmd_help(App *ap) {
    Sb b; sb_init(&b);
    sb_add(&b, "Commands:\n");
    size_t total = ux_command_count();
    for (size_t i = 0; i < total; i++) {
        const UxCmd *c = ux_command_at(i);
        if (!c || c->hidden) continue;
        char abuf[96] = "";
        int na = ux_command_aliases(c->name, abuf, sizeof abuf);
        char desc[512];
        if (na > 0) snprintf(desc, sizeof desc, "%s (also %s)", c->desc, abuf);
        else        snprintf(desc, sizeof desc, "%s", c->desc);
        if (c->args[0]) {
            char label[128];
            snprintf(label, sizeof label, "%s %s", c->name, c->args);
            sb_addf(&b, "  %-22s %s\n", label, desc);
        } else {
            sb_addf(&b, "  %-22s %s\n", c->name, desc);
        }
    }
    sb_add(&b, "\nInput:  ! shell mode   @ file mention   # note   [paste chip]\n");
    sb_add(&b, "Keys:   Ctrl+C interrupt/clear/exit · Esc interrupt · Esc Esc clear draft\n");
    sb_add(&b, "        Ctrl+R history search · Ctrl+O transcript · ? shortcuts\n");
    sb_add(&b, "        Shift+Tab mode · Ctrl+G hub · PgUp/PgDn scroll\n");
    sb_add(&b, "Sessions are independent processes: they keep running when you exit.");
    sys_msg(ap, b.s);
    sb_free(&b);
}

static void cmd_doctor(App *ap) {
    Sb b; sb_init(&b);
    pthread_mutex_lock(&ap->smgr_mx);
    const char *rt = ap->smgr.rt.base[0] ? ap->smgr.rt.base : "(unset)";
    sb_addf(&b, "✓ fdx runtime: %s", rt);
    sb_add(&b, fs_is_dir(rt) ? "\n✓ runtime directory present"
                             : "\n✗ runtime directory missing");
    sb_addf(&b, "\n· sessions discovered: %d", app_session_count(ap));
    pthread_mutex_unlock(&ap->smgr_mx);
    sb_addf(&b, "\n· model: %s (provider: %s)", ap->cfg.default_model, ap->cfg.provider);
    sb_addf(&b, "\n· theme: %s · animation: %s", ux_theme_name(ux_theme_get()),
            ap->cfg.animation ? "on" : "off");
    char cfgp[512];
    snprintf(cfgp, sizeof cfgp, "%s/.config/fdx/config.toml", fs_home_dir());
    sb_addf(&b, "\n· config: %s %s", fs_exists(cfgp) ? cfgp : "(defaults)",
            fs_exists(cfgp) ? "" : "(none loaded)");
    sys_msg(ap, b.s);
    sb_free(&b);
}

static void cmd_context(App *ap) {
    TuiSession *t = ap->cur;
    if (!t) { sys_msg(ap, "No session attached."); return; }
    Sb b; sb_init(&b);
    JVal *st = tui_context_stats(t);
    if (st) {
        /* the session's provider accounts for the request it actually sends:
         * system prompt, memory files, tool declarations and full history */
        long window = j_as_long(j_obj_get(st, "context_window"), 0);
        long sys = j_as_long(j_obj_get(st, "system_tokens"), 0);
        long mem = j_as_long(j_obj_get(st, "memory_tokens"), 0);
        long tools = j_as_long(j_obj_get(st, "tools_tokens"), 0);
        long msgs = j_as_long(j_obj_get(st, "message_tokens"), 0);
        long hist = j_as_long(j_obj_get(st, "history_messages"), 0);
        long total = j_as_long(j_obj_get(st, "total_tokens"), sys + tools + msgs);
        long pct = j_as_long(j_obj_get(st, "autocompact_pct"), 0);
        long threshold = j_as_long(j_obj_get(st, "autocompact_threshold"), 0);
        sb_addf(&b, "Context  %s · %s\n",
                j_as_str(j_obj_get(st, "provider"), "?"),
                j_as_str(j_obj_get(st, "model"), "?"));
        long real = j_as_long(j_obj_get(st, "input_tokens"), 0);
        long used = real > 0 ? real : total;
        sb_addf(&b, "  system prompt   %8ld tok (est.)\n", sys);
        sb_addf(&b, "    memory files  %8ld tok (est.)\n", mem);
        sb_addf(&b, "  tools           %8ld tok (est.)\n", tools);
        sb_addf(&b, "  messages        %8ld tok (est.)  (%ld in history)\n", msgs, hist);
        sb_add(&b, "  -----------------------------\n");
        if (real > 0)
            sb_addf(&b, "  last request    %8ld input tok (provider-reported)\n", real);
        if (window > 0) {
            sb_addf(&b, "  used            %8ld tok of %ld (%ld%%)%s\n",
                    used, window, used * 100 / window,
                    real > 0 ? " · measured" : " · estimated");
            sb_addf(&b, "  free            %8ld tok\n",
                    window > used ? window - used : 0);
            if (pct > 0)
                sb_addf(&b, "  autocompact at  %8ld tok (%ld%%)\n", threshold, pct);
            else
                sb_add(&b, "  autocompact     off\n");
        } else {
            sb_addf(&b, "  used            %8ld tok (no window limit configured)\n",
                    total);
        }
        long cp = j_as_long(j_obj_get(st, "cache_prompt_tokens"), 0);
        long cr = j_as_long(j_obj_get(st, "cache_read_tokens"), 0);
        long cw = j_as_long(j_obj_get(st, "cache_write_tokens"), 0);
        if (cp || cr || cw)
            sb_addf(&b, "  prompt cache    last request: %ld prompt, %ld read, "
                    "%ld written\n", cp, cr, cw);
        long comp = j_as_long(j_obj_get(st, "compactions"), 0);
        if (comp)
            sb_addf(&b, "  compactions     %ld (last: %ld messages, %ld tool "
                    "results)\n", comp,
                    j_as_long(j_obj_get(st, "last_dropped"), 0),
                    j_as_long(j_obj_get(st, "last_shortened"), 0));
        j_free(st);
    } else {
        /* fallback: the TUI mirror only (mock provider or detached session) */
        size_t user = 0, agent = 0, tool = 0, sys = 0;
        for (size_t i = 0; i < t->conv.n; i++) {
            Msg *m = t->conv.msgs[i];
            size_t l = m->text ? strlen(m->text) : 0;
            if (m->type == MSG_ACTIVITY) l += m->act.summary ? strlen(m->act.summary) : 0;
            switch (m->type) {
                case MSG_USER: case MSG_PASTED: user += l; break;
                case MSG_AGENT: agent += l; break;
                case MSG_ACTIVITY: tool += l; break;
                default: sys += l; break;
            }
        }
        size_t total = user + agent + tool + sys;
        sb_addf(&b, "Context (TUI mirror estimate, ~4 chars/token):\n");
        sb_addf(&b, "  user     %6zu tok\n", user / 4);
        sb_addf(&b, "  assistant%6zu tok\n", agent / 4);
        sb_addf(&b, "  tool use %6zu tok\n", tool / 4);
        sb_addf(&b, "  system   %6zu tok\n", sys / 4);
        sb_addf(&b, "  total    %6zu tok across %zu messages\n", total / 4, t->conv.n);
    }
    sb_add(&b, "  /compact frees space; /clear starts fresh.");
    sys_msg(ap, b.s);
    sb_free(&b);
}

static void cmd_export(App *ap, const char *arg) {
    TuiSession *t = ap->cur;
    if (!t) { sys_msg(ap, "No session attached."); return; }
    char def[600];
    if (arg && *arg) snprintf(def, sizeof def, "%s", arg);
    else snprintf(def, sizeof def, "%s/fdx-session-%s.txt", ap->root, t->id);
    FILE *fp = fopen(def, "w");
    if (!fp) { sys_msg_error(ap, "Could not open the export file."); return; }
    for (size_t i = 0; i < t->conv.n; i++) {
        Msg *m = t->conv.msgs[i];
        const char *who = m->type == MSG_USER ? "You" :
                          m->type == MSG_AGENT ? "fdx" :
                          m->type == MSG_ACTIVITY ? "tool" :
                          m->type == MSG_ERROR ? "error" : "system";
        fprintf(fp, "[%s]\n%s%s\n\n", who,
                m->act.summary && m->type == MSG_ACTIVITY ? m->act.summary : "",
                m->type == MSG_ACTIVITY && m->act.detail ? m->act.detail :
                (m->text ? m->text : ""));
    }
    fclose(fp);
    sys_msg(ap, xstrdupf("Conversation exported to %s", path_tilde(def)));
}

/* settings file for a /permissions scope: user | project | local */
static void perm_scope_path(App *ap, const char *scope, char *buf, size_t n) {
    if (!strcmp(scope, "user") || !(ap->root && ap->root[0])) {
        char *home = fs_home_dir();
        snprintf(buf, n, "%s/.config/fdx/settings.json", home);
        free(home);
    } else if (!strcmp(scope, "project")) {
        snprintf(buf, n, "%s/.fdx/settings.json", ap->root);
    } else {
        snprintf(buf, n, "%s/.fdx/settings.local.json", ap->root);
    }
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

/* "don't ask again" for a shell approval persists a Bash(target) allow rule
 * (file edits stay session-scoped, like Claude Code). */
static void persist_approval_rule(App *ap, TuiSession *t) {
    if (!t || t->appr_destructive) return;
    const char *title = t->appr_title ? t->appr_title : "";
    if (strcasestr(title, "file") || strcasestr(title, "edit") ||
        strcasestr(title, "write") || strcasestr(title, "delete"))
        return;
    const char *tool = approval_tool_name(title);
    if (strcmp(tool, "run") && strcmp(tool, "test.run")) return;
    char rule[FDX_PERM_RULE_MAX];
    snprintf(rule, sizeof rule, "Bash(%s)", t->appr_target ? t->appr_target : "");
    if (!config_perm_valid(rule)) return;
    config_perm_add(&ap->cfg.perm_allow, rule, PERM_SRC_RUNTIME);
    char path[1024];
    perm_scope_path(ap, ap->root && ap->root[0] ? "local" : "user", path, sizeof path);
    if (config_perm_settings_add(path, "allow", rule) == 0)
        sys_msg(ap, xstrdupf("Saved permission rule %s to %s", rule, path_tilde(path)));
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
            if ((UxMode)m == UX_MODE_BYPASS && ap->cfg.perm_disable_bypass) {
                sys_msg_error(ap, "Bypass permissions is disabled by settings (permissions.disableBypassPermissionsMode).");
                return;
            }
            ap->mode = (UxMode)m;
            ap->dirty = 1;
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
        if (!config_perm_valid(rest)) {
            sys_msg_error(ap, xstrdupf("Malformed rule '%s' (use Tool or Tool(specifier)).", rest));
            return;
        }
        PermRuleSet *set = !strcmp(list, "deny") ? &ap->cfg.perm_deny :
                           !strcmp(list, "ask") ? &ap->cfg.perm_ask : &ap->cfg.perm_allow;
        config_perm_add(set, rest, PERM_SRC_RUNTIME);
        if (!scope[0])
            snprintf(scope, sizeof scope, "%s",
                     ap->root && ap->root[0] ? "local" : "user");
        char path[1024];
        perm_scope_path(ap, scope, path, sizeof path);
        if (config_perm_settings_add(path, list, rest) == 0)
            sys_msg(ap, xstrdupf("Added %s rule %s to %s settings (%s).",
                                 list, rest, scope, path_tilde(path)));
        else
            sys_msg_error(ap, xstrdupf("Added %s rule %s for this session, but could not write %s.",
                                       list, rest, path_tilde(path)));
        return;
    }

    Sb b; sb_init(&b);
    sb_addf(&b, "Permission mode: %s  (Shift+Tab cycles)\n", ux_mode_label(ap->mode));
    sb_add(&b, "Engine: deny → ask → allow, first match wins\n");
    sb_addf(&b, "  auto-approve reads:     %s\n", ap->cfg.auto_approve_reads ? "on" : "off");
    sb_addf(&b, "  auto-approve writes:    %s\n", ap->cfg.auto_approve_writes ? "on" : "off");
    sb_addf(&b, "  auto-approve commands:  %s\n", ap->cfg.auto_approve_commands ? "on" : "off");
    const struct { const char *name; const PermRuleSet *set; } lists[] = {
        { "deny",  &ap->cfg.perm_deny },
        { "ask",   &ap->cfg.perm_ask },
        { "allow", &ap->cfg.perm_allow },
    };
    int total = 0;
    for (size_t i = 0; i < sizeof lists / sizeof lists[0]; i++) {
        sb_addf(&b, "%s (%d)\n", lists[i].name, lists[i].set->n);
        total += lists[i].set->n;
        for (int j = 0; j < lists[i].set->n; j++)
            sb_addf(&b, "  %-44s %s\n", lists[i].set->v[j].text,
                    config_perm_source_name(lists[i].set->v[j].source));
    }
    if (!total) sb_add(&b, "  (no allow/deny/ask rules loaded)\n");
    sb_add(&b, "Add: /permissions allow|deny|ask [user|project|local] <rule>\n");
    sb_add(&b, "Prompts offer: 1 Yes · 2 don't ask again · 3 No (esc).");
    sys_msg(ap, b.s);
    sb_free(&b);
}

static void cmd_hooks(App *ap) {
    Sb b; sb_init(&b);
    hooks_describe(&ap->cfg.hooks, &b);
    sys_msg(ap, b.s);
    sb_free(&b);
}

static void cmd_memory(App *ap) {
    TuiSession *t = ap->cur;
    if (!t) { sys_msg(ap, "No session attached."); return; }
    Sb b; sb_init(&b);
    /* project/user memory files, same walk the model's system prompt uses */
    char *files = sysprompt_memory_list(ap->root);
    if (files && *files) {
        sb_add(&b, "Memory files (loaded in order):\n");
        char *save = NULL;
        for (char *ln = strtok_r(files, "\n", &save); ln;
             ln = strtok_r(NULL, "\n", &save))
            sb_addf(&b, "  %s\n", ln);
    } else {
        sb_add(&b, "No memory files (AGENTS.md / CLAUDE.md in the project, "
               "or ~/.config/fdx/AGENTS.md).\n");
    }
    free(files);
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
}

static void app_run_skill(App *ap, const Skill *sk, const char *arg) {
    TuiSession *t = ap->cur;
    if (!t) {
        sys_msg_error(ap, "No session attached - open one to use a skill.");
        return;
    }
    if (!t->cl || !t->attached || !t->is_controller) {
        sys_msg_error(ap, xstrdupf("Skill '%s': session is not attached as controller.",
                                   sk->name));
        return;
    }
    /* The injected instruction is a normal message on the wire (the provider
     * protocol here has user/assistant turns only); it is prefixed with the
     * skill name so the model can tell it apart from the user's own text. */
    char *injected = skills_render(sk, arg);
    int rc = app_send_user_message(ap, t, injected, NULL, 0);
    free(injected);
    if (rc != 0) return;
    char *where = path_tilde(sk->path);
    sys_msg(ap, xstrdupf("Skill '%s' loaded%s from %s.",
                         sk->name, sk->truncated ? " (body truncated)" : "",
                         where));
    free(where);
}

void app_do_command(App *ap, const char *line) {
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
    if (canon) snprintf(cmd, sizeof cmd, "%s", canon);

    if (!strcmp(cmd, "/help")) cmd_help(ap);
    else if (!strcmp(cmd, "/clear")) {
        if (ap->cur) { tui_clear_history(ap->cur); sys_msg(ap, "Conversation cleared."); }
    } else if (!strcmp(cmd, "/compact")) {
        if (ap->cur) {
            char err[256] = "";
            JVal *st = tui_compact(ap->cur, arg, err, sizeof err);
            const char *perr = st ? j_as_str(j_obj_get(st, "error"), "") : "";
            if (st && j_as_bool(j_obj_get(st, "compacted"), 0)) {
                /* history is now the model summary plus recent turns; the
                 * full summary stays in the transcript (Ctrl+O) */
                sys_msg(ap, "Compacted (ctrl+o to see full summary).");
                conv_compact(&ap->cur->conv, 4);
                Sb s; sb_init(&s);
                sb_add(&s, "[compaction summary]\n");
                sb_add(&s, j_as_str(j_obj_get(st, "summary"), ""));
                conv_add_system(&ap->cur->conv, s.s);
                sb_free(&s);
                ap->dirty = 1;
            } else {
                sys_msg_error(ap, perr[0] ? perr
                                         : (err[0] ? err : "Compaction failed."));
            }
            j_free(st);
        }
    } else if (!strcmp(cmd, "/context")) cmd_context(ap);
    else if (!strcmp(cmd, "/model")) {
        if (arg[0]) {
            const ProviderModel *pm = provider_catalog_find(arg);
            char prov[FDX_PROVIDER_ID_MAX] = "";
            const char *slash = strchr(arg, '/');
            if (slash) snprintf(prov, sizeof prov, "%.*s", (int)(slash - arg), arg);
            if (pm) app_set_model(ap, pm->provider, pm->model);
            /* "vendor/model" is a model id unless the vendor is a provider */
            else if (prov[0] && (!strcmp(prov, ap->cfg.provider) ||
                                 auth_provider_valid(prov) ||
                                 config_provider_find(&ap->cfg, prov)))
                app_set_model(ap, prov, slash + 1);
            else app_set_model(ap, ap->cfg.provider, arg);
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
                        snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%.15s", val);
                        sys_msg(ap, xstrdupf("theme = %s", ux_theme_name(i)));
                        ap->dirty = 1;
                        return;
                    }
                sys_msg_error(ap, "Unknown theme — try /theme for the list.");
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
                    sys_msg_error(ap, "Usage: /config [key=value] — animation, timestamps, auto_scroll, activity, auto_approve_reads, auto_approve_writes, auto_approve_commands, network, permission_mode, theme, model");
                }
            }
        } else {
            app_open_settings_popup(ap);
        }
    } else if (!strcmp(cmd, "/theme")) {
        if (arg[0]) {
            for (size_t i = 0; i < ux_theme_count(); i++)
                if (!strcasecmp(ux_theme_name(i), arg)) {
                    ux_theme_set(i);
                    snprintf(ap->cfg.theme, sizeof ap->cfg.theme, "%.15s", ux_theme_name(i));
                    sys_msg(ap, xstrdupf("Theme set to '%s'.", ux_theme_name(i)));
                    ap->dirty = 1;
                    return;
                }
            sys_msg_error(ap, "Unknown theme — try /theme for the list.");
        } else app_build_theme_popup(ap);
    } else if (!strcmp(cmd, "/status")) {
        TuiSession *t = ap->cur;
        if (!t) { sys_msg(ap, "No session attached."); return; }
        char msg[1024];
        snprintf(msg, sizeof msg,
                 "session-%.8s · %s %s\nTask: %.300s\nCurrent: %.200s\nSession state: %.23s\nProject: %.300s\nMode: %s",
                 t->id, agent_status_sym(t->status), agent_status_str(t->status),
                 t->task[0] ? t->task : "(none)",
                 t->op[0] ? t->op : "-",
                 t->state, t->project, ux_mode_label(ap->mode));
        sys_msg(ap, msg);
    } else if (!strcmp(cmd, "/permissions")) cmd_permissions(ap, arg);
    else if (!strcmp(cmd, "/hooks")) cmd_hooks(ap);
    else if (!strcmp(cmd, "/agents")) {
        app_sync_sessions(ap);
        ap->state = ST_AGENTS_HUB;
        ap->hub_sel = 0;
    } else if (!strcmp(cmd, "/tasks")) {
        if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
        j_free(ap->team);
        ap->team = tui_team_fetch(ap->cur);
        ap->team_sel = 0;
        ap->state = ST_TEAM;
    } else if (!strcmp(cmd, "/new")) {
        ap->state = ST_NEW_AGENT;
        ed_clear(&ap->new_ed);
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
        else { ap->state = ST_CHANGE_REVIEW; ap->diff_sel = 0; ap->diff_open = 0; ap->diff_off = 0; }
    } else if (!strcmp(cmd, "/undo")) {
        TuiSession *t = ap->cur;
        if (!t) { sys_msg(ap, "No session attached."); return; }
        if (tui_refresh_changes(t, -1) != 0) { sys_msg_error(ap, "Could not fetch changes."); return; }
        int target = -1;
        for (size_t i = t->nch; i > 0; i--)
            if (!t->changes[i - 1].reverted) { target = (int)(i - 1); break; }
        if (target >= 0 && tui_revert_change(t, target) == 0)
            sys_msg(ap, "Reverted last file change.");
        else
            sys_msg(ap, "Nothing to undo.");
    } else if (!strcmp(cmd, "/memory")) cmd_memory(ap);
    else if (!strcmp(cmd, "/rename")) {
        if (!ap->cur) { sys_msg(ap, "No session attached."); return; }
        if (!arg[0]) { sys_msg_error(ap, "Usage: /rename <name>"); return; }
        char sock[700];
        pthread_mutex_lock(&ap->smgr_mx);
        session_socket_path(&ap->smgr.rt, ap->cur->id, sock, sizeof sock);
        pthread_mutex_unlock(&ap->smgr_mx);
        if (tui_rename(ap->cur, sock, arg) == 0) {
            snprintf(ap->cur->task, sizeof ap->cur->task, "%.511s", arg);
            sys_msg(ap, xstrdupf("Session renamed to: %.100s", arg));
        } else {
            sys_msg_error(ap, "Could not rename the session.");
        }
    } else if (!strcmp(cmd, "/resume")) {
        app_open_resume_picker(ap);   /* Tab in the picker opens the live hub */
    } else if (!strcmp(cmd, "/rewind")) {
        app_open_rewind(ap);
    } else if (!strcmp(cmd, "/export")) cmd_export(ap, arg);
    else if (!strcmp(cmd, "/doctor")) cmd_doctor(ap);
    else if (!strcmp(cmd, "/heapdump")) {
        sys_msg(ap, "Heap dumps are not supported in fdx (no V8 runtime).");
    } else if (!strcmp(cmd, "/exit")) {
        ap->state = ST_EXIT;
    } else {
        const Skill *sk = cmd[0] == '/' ? skills_find(&ap->skills, cmd + 1) : NULL;
        if (sk) {
            app_run_skill(ap, sk, arg);
        } else {
            char msg[128];
            snprintf(msg, sizeof msg, "Unknown command '%s' — try /help.", cmd);
            sys_msg_error(ap, msg);
        }
    }
}

/* ---- submit ---- */
static void submit_input(App *ap) {
    if (!ap->cur) return;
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
        app_do_command(ap, text);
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

/* ---- multi-row aware Up/Down (CC semantics: cursor rows first, then history) */
static void key_up(Editor *e) {
    if (!ed_line_up(e)) ed_history_prev(e);
}

static void key_down(Editor *e) {
    if (!ed_line_down(e)) ed_history_next(e);
}

/* ---- Ctrl+R inline reverse history search ---- */
static void search_start(App *ap) {
    Editor *e = ap->cur ? &ap->cur->ed : NULL;
    if (!e || e->nh == 0) return;
    ap->search_active = 1;
    sb_clear(&ap->search_query);
    sb_clear(&ap->search_orig);
    sb_addn(&ap->search_orig, e->buf.s, e->buf.len);   /* save pre-search draft */
    ap->search_pos = (int)e->nh;   /* newest entry index + 1 */
    ed_clear(e);
}

static void search_stop(App *ap, int accept, int run) {
    Editor *e = ap->cur ? &ap->cur->ed : NULL;
    ap->search_active = 0;
    if (!accept && e) ed_set_text(e, ap->search_orig.s);  /* restore original */
    if (accept && run && e) {
        char *text = ed_submit(e);
        if (text && text[0] == '/') app_do_command(ap, text);
        else if (text) { app_send_user_message(ap, ap->cur, text, NULL, 0); }
        free(text);
    }
}

/* find the next older history entry matching the query; puts it in editor */
static void search_step(App *ap) {
    Editor *e = ap->cur ? &ap->cur->ed : NULL;
    if (!e) return;
    for (int i = ap->search_pos - 1; i >= 0; i--) {
        if (ux_hist_match(e->hist[i], ap->search_query.s)) {
            ap->search_pos = i;
            ed_set_text(e, e->hist[i]);
            e->cur = e->buf.len;
            return;
        }
    }
}

/* ---- key dispatch ---- */
static void dispatch_conversation(App *ap, Key *k) {
    if (!ap->cur) { ap->state = ST_AGENTS_HUB; return; }
    Editor *e = &ap->cur->ed;
    int W = term_w();
    int rows = ui_input_rows(ap);
    TuiSession *t = ap->cur;

    /* the double-Esc arm only lives until the next key (the hint in the
     * footer is shown while it is armed) */
    if (k->code != K_ESC) ap->esc_arm = 0;

    /* empty prompt: arrow keys navigate instead of editing (Claude: ← for
     * agents; fdx also accepts →) */
    if (!ap->search_active && ap->popup.kind == POPUP_NONE && e->buf.len == 0 &&
        (k->code == K_LEFT || k->code == K_RIGHT)) {
        ap->state = ST_AGENTS_HUB;
        ap->dirty = 1;
        return;
    }

    /* Ctrl+R search mode swallows keys until accept/cancel */
    if (ap->search_active) {
        switch (k->code) {
            case K_CHAR: {
                char tmp[8]; int tl = 0;
                uint32_t cp = k->cp;
                if (cp < 0x80) tmp[tl++] = (char)cp;
                else if (cp < 0x800) { tmp[tl++] = (char)(0xC0 | (cp >> 6)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                else if (cp < 0x10000) { tmp[tl++] = (char)(0xE0 | (cp >> 12)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                else { tmp[tl++] = (char)(0xF0 | (cp >> 18)); tmp[tl++] = (char)(0x80 | ((cp >> 12) & 0x3F)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
                sb_addn(&ap->search_query, tmp, tl ? tl : 1);
                search_step(ap);
                return;
            }
            case K_BSP:
                if (ap->search_query.len) {
                    ap->search_query.len--;
                    ap->search_query.s[ap->search_query.len] = 0;
                    search_step(ap);
                } else search_stop(ap, 0, 0);
                return;
            case CTRL_KEY('r'): search_step(ap); return;
            case K_UP: search_step(ap); return;
            case K_TAB: search_stop(ap, 1, 0); return;
            case K_ESC: search_stop(ap, 0, 0); return;
            case CTRL_KEY('c'): search_stop(ap, 0, 0); return;
            case K_ENTER: search_stop(ap, 1, 1); return;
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
                if (ap->popup.sel > 0) ap->popup.sel--;
                if (ap->popup.kind == POPUP_PROFILES) app_profiles_update_notice(ap);
                return;
            case K_DOWN:
                if (ap->popup.sel < (int)ap->popup.n - 1) ap->popup.sel++;
                if (ap->popup.kind == POPUP_PROFILES) app_profiles_update_notice(ap);
                return;
            case K_LEFT:
                if (ap->popup.kind == POPUP_SETTINGS) { app_settings_adjust(ap, -1); return; }
                break;
            case K_RIGHT:
                if (ap->popup.kind == POPUP_SETTINGS) { app_settings_adjust(ap, 1); return; }
                break;
            case K_ENTER:
                if (ap->popup.kind == POPUP_PROFILES) { app_profiles_enter(ap); return; }
                if (ap->popup.kind == POPUP_SETTINGS && ap->popup.confirm_leave) {
                    app_popup_close(ap);
                    return;
                }
                if (ap->popup.kind == POPUP_COMMANDS && ap->popup.n == 0) {
                    app_popup_close(ap);
                    break;                      /* submit the text as typed */
                }
                if (ap->popup.kind == POPUP_FILES && popup_mention_done(ap)) {
                    app_popup_close(ap);
                    break;                      /* submit below */
                }
                /* fall through */
            case K_TAB: app_popup_accept(ap); return;
            case K_ESC:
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
                app_popup_close(ap);
                return;
            case K_CHAR: {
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

    /* Ctrl+X is a prefix: Ctrl+X Ctrl+E opens the draft in the external
     * editor; any other key just consumes the prefix. */
    if (ap->ctrl_x_armed) {
        ap->ctrl_x_armed = 0;
        if (k->code == CTRL_KEY('e')) open_external_editor(ap, e);
        return;
    }

    switch (k->code) {
        case K_PGUP: ap->cur->conv.scroll_off += rows + 20; return;
        case K_PGDN: ap->cur->conv.scroll_off -= rows + 20; if (ap->cur->conv.scroll_off < 0) ap->cur->conv.scroll_off = 0; return;
        case K_HOME: ap->cur->conv.scroll_off = 1000000; return;
        case K_END: ap->cur->conv.scroll_off = 0; return;
        case CTRL_KEY('g'):
            app_sync_sessions(ap);
            ap->state = ST_AGENTS_HUB;
            ap->hub_sel = 0;
            if (ap->hub_details) hub_fetch_agents(ap);
            return;
        case CTRL_KEY('o'):
            ap->state = ST_TRANSCRIPT;
            ap->transcript_off = 0;
            ap->transcript_help = 0;
            ap->dirty = 1;
            return;
        case CTRL_KEY('r'): search_start(ap); return;
        case CTRL_KEY('t'): {
            j_free(ap->team);
            ap->team = tui_team_fetch(ap->cur);
            ap->team_sel = 0;
            ap->state = ST_TEAM;
            return;
        }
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
                sys_msg(ap, "Press Ctrl+C again to exit.");
            } else if (ap->ctrlc_stage == 1 && now_ms() - ap->last_ctrlc_ms < 2000) {
                ap->state = ST_EXIT;
            } else {
                ap->last_ctrlc_ms = now_ms();
                ap->ctrlc_stage = 1;
                sys_msg(ap, "Press Ctrl+C again to exit.");
            }
            return;
        case CTRL_KEY('d'):
            if (e->buf.len) { ed_delete(e); return; }        /* fwd delete with text */
            if (ap->last_ctrld_ms && now_ms() - ap->last_ctrld_ms < 800)
                ap->state = ST_EXIT;
            else
                sys_msg(ap, "Press Ctrl+D again to exit.");
            ap->last_ctrld_ms = now_ms();
            return;
        case CTRL_KEY('u'): ed_kill_home(e); return;
        case CTRL_KEY('k'): ed_kill_end(e); return;
        case CTRL_KEY('w'): ed_kill_word(e); return;
        case CTRL_KEY('y'): ed_yank(e); return;
        case CTRL_KEY('_'): ed_undo(e); return;
        case CTRL_KEY('x'): ap->ctrl_x_armed = 1; return;
        case CTRL_KEY('b'):
            /* background: return to the hub; the session keeps running */
            app_sync_sessions(ap);
            ap->state = ST_AGENTS_HUB;
            ap->hub_sel = 0;
            return;
        case K_ALT:
            if (k->cp == 'b') ed_word_left(e);
            else if (k->cp == 'f') ed_word_right(e);
            else if (k->cp == 'd') ed_kill_word_end(e);
            else if (k->cp == 'y') ed_yank_pop(e);
            else if (k->cp == 'p') app_build_model_popup(ap);
            return;
        case CTRL_KEY('a'): ed_home(e); return;
        case CTRL_KEY('e'): ed_end(e); return;
        case K_CTRLJ: ed_insert(e, "\n", 1); return;
        case K_ALTENTER: ed_insert(e, "\n", 1); return;
        case K_ESC:
            /* in shell mode Esc leaves the mode and restores agent input */
            if (ed_shell_mode(e)) { ed_shell_leave(e); ap->esc_arm = 0; return; }
            /* Esc: interrupt work; Esc Esc: clear draft (saved to history) */
            if (t->status == AG_WORKING || t->status == AG_WAITING) {
                tui_interrupt(t);
                sys_msg(ap, "Interrupted — completed work is kept.");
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
            } else {
                ap->esc_arm = 1;             /* second Esc opens Rewind */
                ap->esc_arm_ms = now_ms();
            }
            return;
        case K_ENTER: if (ed_backslash_newline(e)) return; submit_input(ap); return;
        case K_UP: key_up(e); return;
        case K_DOWN: key_down(e); return;
        case CTRL_KEY('p'): key_up(e); return;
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
                size_t lines = 1;
                for (size_t i = 0; i < len; i++) if (paste[i] == '\n') lines++;
                if (ux_paste_should_collapse(len, lines)) {
                    Attachment *at = app_add_attachment(ap, paste);
                    char ref[128];
                    snprintf(ref, sizeof ref, "[Pasted text #%s +%zu lines]", at->id, at->lines);
                    ed_insert(e, ref, strlen(ref));
                } else {
                    ed_insert(e, paste, len);
                }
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
                app_show_help(ap);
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
        rc = smgr_resume(&ap->smgr, ap->root, ap->create_resume_id, id);
    else
        rc = smgr_create(&ap->smgr, ap->root,
                         ap->create_task[0] ? ap->create_task : NULL, id);
    pthread_mutex_unlock(&ap->smgr_mx);
    snprintf(ap->create_id, sizeof ap->create_id, "%s", id);
    if (rc != 0) {
        if (rc == SMGR_ERR_LIMIT)
            snprintf(ap->create_err, sizeof ap->create_err,
                     "Session limit reached — stop one first (hub: D).");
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
    snprintf(ap->create_task, sizeof ap->create_task, "%s", task ? task : "");
    if (pthread_create(&ap->create_thread, NULL, create_thread_main, ap) != 0) {
        create_thread_main(ap);   /* fallback: run inline */
        ap->pending_create = 0;
    }
}

/* reopen a persisted conversation (or attach when it is already live) */
static void start_session_resume(App *ap, const char *id) {
    if (ap->pending_create) return;
    ap->pending_create = 1;
    ap->create_done = 0;
    ap->create_id[0] = 0;
    ap->create_err[0] = 0;
    ap->create_task[0] = 0;
    snprintf(ap->create_resume_id, sizeof ap->create_resume_id, "%s", id);
    if (pthread_create(&ap->create_thread, NULL, create_thread_main, ap) != 0) {
        create_thread_main(ap);
        ap->pending_create = 0;
    }
}

static void finish_session_create(App *ap) {
    if (!ap->create_done) return;
    pthread_join(ap->create_thread, NULL);
    ap->create_done = 0;
    ap->pending_create = 0;
    int was_resume = ap->create_resume_id[0] != 0;
    if (ap->create_id[0]) {
        app_sync_sessions(ap);
        TuiSession *t = app_session_by_id(ap, ap->create_id);
        if (t) {
            attach_and_open(ap, t);
            if (!was_resume)
                snprintf(t->task, sizeof t->task, "%.511s", ap->create_task);
            /* the session process auto-started --task at boot (PRD 20.2);
             * the attach snapshot already carries the user message — do not
             * send it again (that would queue a duplicate run) */
        }
        ap->create_id[0] = 0;
    } else {
        const char *err = ap->create_err[0] ? ap->create_err : "Session creation failed.";
        if (ap->cur) sys_msg_error(ap, err);
        if (was_resume) {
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
    ap->dirty = 1;
}

/* Enter in the picker: attach when live, otherwise reopen the persisted id */
static void resume_restore(App *ap) {
    if (ap->resume_m == 0) return;
    StoredSession *s = &ap->resume_v[ap->resume_idx[ap->resume_sel]];
    TuiSession *t = app_session_by_id(ap, s->id);
    if (t && t->responds) {
        attach_and_open(ap, t);
        return;
    }
    ap->resume_note[0] = 0;
    start_session_resume(ap, s->id);
    ap->dirty = 1;
}

static void dispatch(App *ap, Key *k) {
    /* Shift+Tab cycles the permission mode everywhere except in the
     * approval dialog (Tab amends) and the hub rename prompt (text input) */
    if (k->code == K_BTAB && ap->state != ST_APPROVAL &&
        !ap->rename_active && !ap->hub_spawn_active) {
        UxMode next = ux_mode_next(ap->mode);
        if (ap->cur && ap->cur->attached) {
            /* the session owns the mode: show it only when it accepted */
            if (tui_set_mode(ap->cur, ux_mode_ipc_name(next)) != 0) {
                sys_msg_error(ap, "Could not change the session permission mode.");
                return;
            }
        }
        ap->mode = next;
        ap->dirty = 1;
        return;
    }
    /* wheel/touch scroll: same direction as Up/PgUp (older content) */
    if (k->code == K_WHEELUP || k->code == K_WHEELDOWN) {
        int dir = k->code == K_WHEELUP ? 1 : -1;
        if (ap->state == ST_TRANSCRIPT) {
            ap->transcript_off += 3 * dir;
            if (ap->transcript_off < 0) ap->transcript_off = 0;
        } else if (ap->state == ST_AGENTS_HUB && !ap->rename_active &&
                   !ap->hub_spawn_active) {
            ap->hub_sel -= dir;
            if (ap->hub_sel < 0) ap->hub_sel = 0;
            if (ap->hub_sel >= (int)ap->nsess) ap->hub_sel = ap->nsess ? (int)ap->nsess - 1 : 0;
            if (ap->hub_details) hub_fetch_agents(ap);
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
    switch (ap->state) {
        case ST_CONVERSATION: dispatch_conversation(ap, k); break;
        case ST_AGENTS_HUB: {
            size_t n = ap->nsess;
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
                        if (t && ap->rename_ed.buf.len) {
                            char sock[700];
                            pthread_mutex_lock(&ap->smgr_mx);
                            session_socket_path(&ap->smgr.rt, t->id, sock, sizeof sock);
                            pthread_mutex_unlock(&ap->smgr_mx);
                            if (tui_rename(t, sock, ap->rename_ed.buf.s) == 0)
                                snprintf(t->task, sizeof t->task, "%s", ap->rename_ed.buf.s);
                        }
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
                case K_TAB: {                /* details pane on/off */
                    ap->hub_details = !ap->hub_details;
                    ap->hub_note[0] = 0;
                    ap->hub_note_err = 0;
                    if (ap->hub_details) hub_fetch_agents(ap);
                    else {
                        j_free(ap->hub_agents);
                        ap->hub_agents = NULL;
                        ap->hub_agents_id[0] = 0;
                    }
                    ap->dirty = 1;
                    break;
                }
                case K_ENTER:
                case K_RIGHT: {          /* → is equivalent to Attach */
                    if (n > 0) {
                        TuiSession *t = ap->sess[ap->hub_sel];
                        if (t->responds) attach_and_open(ap, t);
                    }
                    break;
                }
                case CTRL_KEY('r'): {
                    if (n > 0) {
                        TuiSession *t = ap->sess[ap->hub_sel];
                        ap->rename_active = 1;
                        snprintf(ap->rename_id, sizeof ap->rename_id, "%s", t->id);
                        ed_set_text(&ap->rename_ed, t->task);
                        ap->dirty = 1;
                    }
                    break;
                }
                case K_CHAR: {
                    if (k->cp == ' ') {
                        /* reply: open the selected session, input focused */
                        if (n > 0) {
                            TuiSession *t = ap->sess[ap->hub_sel];
                            if (t->responds) attach_and_open(ap, t);
                        }
                    } else if (k->cp == 'n' || k->cp == 'N') {
                        ap->state = ST_NEW_AGENT;
                        ed_clear(&ap->new_ed);
                    } else if ((k->cp == 'a' || k->cp == 'A') && ap->hub_details) {
                        if (n > 0) {     /* spawn a subagent from the details pane */
                            TuiSession *t = ap->sess[ap->hub_sel];
                            ap->hub_spawn_active = 1;
                            snprintf(ap->hub_spawn_id, sizeof ap->hub_spawn_id,
                                     "%s", t->id);
                            ed_clear(&ap->hub_spawn_ed);
                            ap->hub_note[0] = 0;
                            ap->dirty = 1;
                        }
                    } else if (k->cp == 'd' || k->cp == 'D') {
                        if (n > 0) {
                            TuiSession *t = ap->sess[ap->hub_sel];
                            tui_detach(t);   /* session keeps running (Rule 2) */
                        }
                    } else if (k->cp == 'q' || k->cp == 'Q') {
                        ap->state = ST_EXIT;
                    }
                    break;
                }
                case CTRL_KEY('c'): ap->state = ap->cur ? ST_CONVERSATION : ST_EXIT; break;
                case CTRL_KEY('g'): ap->state = ap->cur ? ST_CONVERSATION : ST_EXIT; break;
                case K_ESC:
                    if (ap->hub_details) {   /* close the pane first */
                        ap->hub_details = 0;
                        ap->hub_note[0] = 0;
                        j_free(ap->hub_agents);
                        ap->hub_agents = NULL;
                        ap->hub_agents_id[0] = 0;
                        ap->dirty = 1;
                    } else {
                        ap->state = ap->cur ? ST_CONVERSATION : ST_EXIT;
                    }
                    break;
                default: break;
            }
            break;
        }
        case ST_REWIND: {
            switch (k->code) {
                case K_UP:
                    if (ap->rewind_sel > 0) ap->rewind_sel--;
                    break;
                case K_DOWN:
                    if (ap->rewind_sel < (int)ap->rewind_n - 1) ap->rewind_sel++;
                    break;
                case K_PGUP:
                    ap->rewind_sel -= 10;
                    if (ap->rewind_sel < 0) ap->rewind_sel = 0;
                    break;
                case K_PGDN:
                    ap->rewind_sel += 10;
                    if (ap->rewind_sel >= (int)ap->rewind_n)
                        ap->rewind_sel = ap->rewind_n ? (int)ap->rewind_n - 1 : 0;
                    break;
                case K_TAB:
                    ap->rewind_code = !ap->rewind_code;
                    break;
                case K_ENTER:
                    rewind_apply(ap);
                    break;
                case K_ESC: case CTRL_KEY('c'): case CTRL_KEY('g'):
                    ap->state = ST_CONVERSATION;
                    break;
                default: break;
            }
            ap->dirty = 1;
            break;
        }
        case ST_RESUME: {
            if (ap->resume_rename_active) {      /* Ctrl+R prompt owns the keys */
                Editor *re = &ap->resume_rename_ed;
                switch (k->code) {
                    case K_CHAR: ed_insert_cp(re, k->cp); break;
                    case K_BSP: ed_backspace(re); break;
                    case K_DEL: ed_delete(re); break;
                    case K_LEFT: ed_left(re); break;
                    case K_RIGHT: ed_right(re); break;
                    case K_HOME: ed_home(re); break;
                    case K_END: ed_end(re); break;
                    case CTRL_KEY('a'): ed_home(re); break;
                    case CTRL_KEY('e'): ed_end(re); break;
                    case CTRL_KEY('u'): ed_kill_home(re); break;
                    case CTRL_KEY('k'): ed_kill_end(re); break;
                    case CTRL_KEY('w'): ed_kill_word(re); break;
                    case CTRL_KEY('y'): ed_yank(re); break;
                    case K_ENTER:
                        if (ap->resume_m > 0 && re->buf.len) {
                            StoredSession *s = &ap->resume_v[ap->resume_idx[ap->resume_sel]];
                            smgr_rename_persisted(ap->root, s->id, re->buf.s);
                        }
                        ap->resume_rename_active = 0;
                        resume_reload(ap);
                        break;
                    case K_ESC:
                        ap->resume_rename_active = 0;
                        break;
                    default: break;
                }
                ap->dirty = 1;
                break;
            }
            Editor *e = &ap->resume_ed;
            switch (k->code) {
                case K_CHAR: ed_insert_cp(e, k->cp); resume_filter(ap); break;
                case K_BSP: ed_backspace(e); resume_filter(ap); break;
                case K_DEL: ed_delete(e); resume_filter(ap); break;
                case K_LEFT: ed_left(e); break;
                case K_RIGHT: ed_right(e); break;
                case K_HOME: ed_home(e); break;
                case K_END: ed_end(e); break;
                case CTRL_KEY('a'):
                    ap->resume_show_archived = !ap->resume_show_archived;
                    resume_reload(ap);
                    break;
                case CTRL_KEY('e'): ed_end(e); break;
                case CTRL_KEY('u'): ed_kill_home(e); resume_filter(ap); break;
                case CTRL_KEY('k'): ed_kill_end(e); resume_filter(ap); break;
                case CTRL_KEY('w'): ed_kill_word(e); resume_filter(ap); break;
                case CTRL_KEY('y'): ed_yank(e); resume_filter(ap); break;
                case CTRL_KEY('r'):
                    if (ap->resume_m > 0) {
                        StoredSession *s = &ap->resume_v[ap->resume_idx[ap->resume_sel]];
                        ap->resume_rename_active = 1;
                        ed_set_text(&ap->resume_rename_ed, s->title);
                    }
                    break;
                case CTRL_KEY('d'):
                    if (ap->resume_m > 0) {
                        StoredSession *s = &ap->resume_v[ap->resume_idx[ap->resume_sel]];
                        smgr_archive_persisted(ap->root, s->id, !s->archived);
                        resume_reload(ap);
                    }
                    break;
                case K_UP:
                    if (ap->resume_sel > 0) ap->resume_sel--;
                    break;
                case K_DOWN:
                    if (ap->resume_sel < (int)ap->resume_m - 1) ap->resume_sel++;
                    break;
                case K_PGUP:
                    ap->resume_sel -= 10;
                    if (ap->resume_sel < 0) ap->resume_sel = 0;
                    break;
                case K_PGDN:
                    ap->resume_sel += 10;
                    if (ap->resume_sel >= (int)ap->resume_m)
                        ap->resume_sel = ap->resume_m ? (int)ap->resume_m - 1 : 0;
                    break;
                case K_ENTER:
                    resume_restore(ap);
                    break;
                case K_TAB:                 /* the live Agents Hub stays reachable */
                    app_sync_sessions(ap);
                    ap->state = ST_AGENTS_HUB;
                    ap->hub_sel = 0;
                    break;
                case K_ESC: case CTRL_KEY('c'): case CTRL_KEY('g'):
                    ap->state = ap->cur ? ST_CONVERSATION : ST_AGENTS_HUB;
                    break;
                default: break;
            }
            ap->dirty = 1;
            break;
        }
        case ST_TEAM: {
            size_t n = ap->team ? j_arr_len(ap->team) : 0;
            if (ap->team_sel >= (int)n) ap->team_sel = (int)n - 1;
            if (ap->team_sel < 0) ap->team_sel = 0;
            switch (k->code) {
                case K_UP: if (ap->team_sel > 0) ap->team_sel--; break;
                case K_DOWN: if (ap->team_sel < (int)n - 1) ap->team_sel++; break;
                case K_CHAR: {
                    if (!ap->cur || n == 0) break;
                    JVal *a = j_arr_get(ap->team, (size_t)ap->team_sel);
                    const char *name = j_as_str(j_obj_get(a, "name"), "");
                    if (k->cp == 'p' || k->cp == 'P') {
                        if (tui_team_op(ap->cur, "agent.pause", name) == 0)
                            sys_msg(ap, "agent paused (finishes the current step)");
                    } else if (k->cp == 'r' || k->cp == 'R') {
                        if (tui_team_op(ap->cur, "agent.resume", name) == 0)
                            sys_msg(ap, "agent resumed");
                    } else if (k->cp == 's' || k->cp == 'S') {
                        if (tui_team_op(ap->cur, "agent.stop", name) == 0)
                            sys_msg(ap, "agent stopped; its task returned to the board");
                    } else if (k->cp == 'f' || k->cp == 'F') {
                        j_free(ap->team);
                        ap->team = tui_team_fetch(ap->cur);
                    }
                    j_free(ap->team);
                    ap->team = tui_team_fetch(ap->cur);
                    ap->dirty = 1;
                    break;
                }
                case CTRL_KEY('t'): case CTRL_KEY('g'): case K_ESC: case CTRL_KEY('c'):
                    ap->state = ST_CONVERSATION;
                    break;
                default: break;
            }
            break;
        }
        case ST_HELP: {
            switch (k->code) {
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
            int is_plan = t && !strcmp(t->appr_kind, "plan");
            int nopts = is_plan ? 3 : UX_PERM_OPTION_COUNT;
            /* Tab opens/closes the comment field (Claude Code approval UX) */
            if (ap->appr_comment_open) {
                switch (k->code) {
                    case K_TAB: ap->appr_comment_open = 0; return;
                    case K_ENTER: {
                        if (t) {
                            if (ap->appr_sel == nopts - 1) tui_reject_ex(t, ap->appr_comment.s);
                            else {
                                if (!is_plan && ap->appr_sel == 1) persist_approval_rule(ap, t);
                                tui_approve_ex(t, ap->appr_sel == 0, ap->appr_comment.s);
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
                case K_PGUP: if (is_plan && ap->appr_plan_off > 0) ap->appr_plan_off--; break;
                case K_PGDN: if (is_plan) ap->appr_plan_off++; break;
                case K_TAB:
                    ap->appr_comment_open = 1;
                    sb_clear(&ap->appr_comment);
                    ap->dirty = 1;
                    break;
                case K_CHAR: {
                    if (k->cp >= '1' && k->cp <= (uint32_t)('0' + nopts))
                        ap->appr_sel = (int)(k->cp - '1');
                    break;
                }
                case K_ENTER: {
                    if (t) {
                        if (ap->appr_sel == nopts - 1) tui_reject(t);
                        else {
                            if (!is_plan && ap->appr_sel == 1) persist_approval_rule(ap, t);
                            tui_approve(t, ap->appr_sel == 0);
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
            switch (k->code) {
                case K_UP:
                    if (ap->diff_open) { ap->diff_off -= 10; if (ap->diff_off < 0) ap->diff_off = 0; }
                    else if (ap->diff_sel > 0) ap->diff_sel--;
                    break;
                case K_DOWN:
                    if (ap->diff_open) ap->diff_off += 10;
                    else if (ap->diff_sel < (int)t->nch - 1) ap->diff_sel++;
                    break;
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
                    } else if (k->cp == 'r' || k->cp == 'R') {
                        if (ap->diff_sel < (int)t->nch) {
                            if (tui_revert_change(t, ap->diff_sel) == 0)
                                tui_refresh_changes(t, -1);
                            char msg[512];
                            snprintf(msg, sizeof msg, "Reverted %s", t->changes[ap->diff_sel].path);
                            sys_msg(ap, msg);
                        }
                    }
                    break;
                }
                default: break;
            }
            break;
        }
        case ST_NEW_AGENT: {
            Editor *e = &ap->new_ed;
            switch (k->code) {
                case K_CHAR:
                    if (k->cp == '?' && e->buf.len == 0) app_show_help(ap);
                    else ed_insert_cp(e, k->cp);
                    break;
                case K_BSP: ed_backspace(e); break;
                case CTRL_KEY('u'): ed_clear(e); break;
                case K_ENTER: {
                    if (ed_backslash_newline(e)) break;
                    char *task = ed_submit(e);
                    if (!task) break;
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
    skills_free(&ap->skills);
    skills_init(&ap->skills);
    size_t n = skills_discover(&ap->skills, ap->root);
    for (size_t i = 0; i < n; i++) {
        const Skill *sk = &ap->skills.v[i];
        char name[SKILL_MAX_NAME + 2];
        snprintf(name, sizeof name, "/%s", sk->name);
        ux_command_add_dynamic(name, "", sk->desc);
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
        /* details pane: agent.list of the selected session */
        if (v[i].has_agents && ap->hub_details && hub_selected(ap) == t) {
            j_free(ap->hub_agents);
            ap->hub_agents = v[i].agents;
            v[i].agents = NULL;
            snprintf(ap->hub_agents_id, sizeof ap->hub_agents_id, "%s", t->id);
            ap->dirty = 1;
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
    if (pthread_mutex_trylock(&ap->smgr_mx) == 0) {
        smgr_reap(&ap->smgr);
        pthread_mutex_unlock(&ap->smgr_mx);
    }
    TuiSession *sel = ap->hub_details && ap->state == ST_AGENTS_HUB ? hub_selected(ap) : NULL;
    sweeper_request(ap->sweeper, sel ? sel->id : NULL);
}

int app_run(App *ap) {
    skills_load(ap);
    ap->sweeper = sweeper_new(&ap->smgr.rt);
    ap->dirty = 1;
    while (ap->state != ST_EXIT) {
        /* drain internal events (background creation, shell completion) */
        Ev e;
        while (ev_poll(&e)) {
            if (e.type == EV_SESS_CREATED) finish_session_create(ap);
            if (e.type == EV_SHELL_DONE) finish_shell(ap);
            if (e.type == EV_FILES_INDEXED) popup_files_refreshed(ap);
            if (e.type == EV_APPROVAL && app_pending_approval_session(ap)) {
                if (ap->state == ST_CONVERSATION || ap->state == ST_AGENTS_HUB ||
                    ap->state == ST_CHANGE_REVIEW || ap->state == ST_NEW_AGENT ||
                    ap->state == ST_HELP || ap->state == ST_TRANSCRIPT) {
                    ap->state = ST_APPROVAL;
                    ap->appr_sel = 0;
                    ap->appr_plan_off = 0;
                    ap->appr_comment_open = 0;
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
            const char *tool = approval_tool_name(pending->appr_title);
            int is_edit = !strcmp(tool, "edit") || !strcmp(tool, "create") ||
                          !strcmp(tool, "delete") ||
                          (!strcmp(tool, "run") && perm_is_fs_edit_command(pending->appr_target));
            PermDecision pd = perm_evaluate(&ap->cfg, tool, pending->appr_target);
            int decision;
            if (pd == PERM_DENY) decision = UX_DECIDE_DECLINE;
            else if (pd == PERM_ASK) decision = UX_DECIDE_ASK;   /* ask always prompts */
            else if (pd == PERM_ALLOW) decision = UX_DECIDE_APPROVE;
            else decision = ux_mode_decide(ap->mode, is_edit, pending->appr_destructive);
            if (decision == UX_DECIDE_APPROVE) {
                tui_approve(pending, 0);
                if (ap->cur == pending)
                    sys_msg(ap, xstrdupf("Auto-approved by %s mode.", ux_mode_label(ap->mode)));
            } else if (decision == UX_DECIDE_DECLINE) {
                tui_reject_ex(pending, ap->mode == UX_MODE_DONT_ASK
                                        ? "declined by don't ask mode"
                                        : "declined by a deny rule");
                if (ap->cur == pending)
                    sys_msg(ap, xstrdupf("Auto-declined by %s mode.", ux_mode_label(ap->mode)));
            }
        }

        /* pump IPC events for all attached sessions */
        for (size_t i = 0; i < ap->nsess; i++)
            if (tui_pump(ap->sess[i], 0)) ap->dirty = 1;

        /* approval arrivals switch the screen */
        if (app_pending_approval_session(ap) &&
            (ap->state == ST_CONVERSATION || ap->state == ST_AGENTS_HUB)) {
            ap->state = ST_APPROVAL;
            ap->appr_sel = 0;
            ap->appr_plan_off = 0;
            ap->appr_comment_open = 0;
            sb_clear(&ap->appr_comment);
            ap->dirty = 1;
        }

        /* periodic discovery refresh (PRD 13.3: footer shows real count) */
        int64_t now = now_ms();
        if (now - ap->last_discover > 2500) {
            ap->last_discover = now;
            sweep_tick(ap);
            ap->dirty = 1;
        }
        sweep_apply(ap);

        /* spinner tick — state-driven: advances only while a session or a
         * local shell command is actually running (never when idle) */
        int working = ap->shell_busy;
        for (size_t i = 0; i < ap->nsess; i++)
            if (ap->sess[i]->status == AG_WORKING || ap->sess[i]->status == AG_WAITING) working++;
        if (working > 0 && ap->cfg.animation) {
            if (now - ap->last_spin >= 240) {
                ap->last_spin = now;
                ap->spin++;
                ap->dirty = 1;
            }
        }

        if (term_check_resize()) { term_clear_screen(); ap->dirty = 1; }

        if (ap->dirty) {
            ui_render(ap);
            ap->dirty = 0;
        }

        Key k;
        int has = term_read_key(&k, 50);
        if (term_eof()) break;
        if (has) {
            dispatch(ap, &k);
            ap->dirty = 1;
        }
    }

    sweeper_free(ap->sweeper);     /* cancels a probe in flight */
    ap->sweeper = NULL;
    /* detach: sessions keep running (Rule 2); nothing else to clean up */
    for (size_t i = 0; i < ap->nsess; i++)
        tui_detach(ap->sess[i]);
    j_free(ap->team);
    ap->team = NULL;
    j_free(ap->hub_agents);
    ap->hub_agents = NULL;
    ux_command_clear_dynamic();
    skills_free(&ap->skills);
    app_popup_close(ap);
    fileindex_free(ap->files);        /* cancels a running index build */
    ap->files = NULL;
    return 0;
}
