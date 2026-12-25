/* fdx - statusbar.c: the status line command in the TUI: when it runs, and its
 * output between the input and the footer. statusline.h does the rest. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "app.h"
#include "term.h"
#include "trust.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define DEBOUNCE_MS   300
#define FILES_MS      1000      /* the settings are looked at this often */
#define STATS_WAIT_MS 200       /* the session gets this long to answer */
#define STATS_REST_MS 10000     /* one that did not is left alone for this long */
#define SIDE          2         /* columns on each side, besides "padding" */

static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211UL; }

static uint64_t files_now(const App *ap) {
    SettingsFile f[FDX_SETTINGS_FILES];
    int n = config_settings_files(ap->root, f);
    uint64_t h = 1469598103934665603UL;
    for (int i = 0; i < n; i++) {
        struct stat st;
        if (stat(f[i].path, &st) != 0) memset(&st, 0, sizeof st);
        h = mix(mix(mix(h, (uint64_t)st.st_mtime), (uint64_t)st.st_size), (uint64_t)st.st_ino);
    }
    int trusted = ap->root && trust_is_trusted(ap->root);
    return mix(mix(h, (uint64_t)trusted), trusted ? (uint64_t)(trust_hooks(ap->root) * 8 + trust_claude(ap->root)) : 0);
}

/* what a run shows; another value starts the next one */
static uint64_t state_now(const App *ap) {
    const TuiSession *t = ap->cur;
    uint64_t h = mix(mix(1469598103934665603UL, (uint64_t)term_w()), (uint64_t)term_h());
    h = mix(mix(h, (uint64_t)ap->mode), hash_str(ap->cfg.default_model));
    if (!t) return h;
    h = mix(mix(h, hash_str(t->id)), hash_str(t->task));
    h = mix(mix(h, hash_str(t->model)), hash_str(t->dirs ? t->dirs : ""));
    h = mix(h, hash_str(t->tree ? t->tree : ""));
    h = mix(mix(mix(h, (uint64_t)t->status), (uint64_t)t->conv.n), (uint64_t)t->mirror_msg_id);
    return mix(mix(mix(h, (uint64_t)t->text_open), (uint64_t)t->ed.vim), (uint64_t)t->ed.vim_mode);
}

static const char *vim_mode(const Editor *e) {
    if (!e->vim) return NULL;
    return e->vim_mode == 0 ? "INSERT" : e->vim_mode == 2 ? "VISUAL" : e->vim_mode == 3 ? "VISUAL LINE" : "NORMAL";
}

static void start(App *ap, int64_t now) {
    StatusBar *b = &ap->status;
    TuiSession *t = ap->cur;
    if (t && now >= b->stats_ms) {
        JVal *stats = tui_context_stats_within(t, STATS_WAIT_MS);
        if (stats) { j_free(b->stats); b->stats = stats; }
        else if (now_ms() - now >= STATS_WAIT_MS) b->stats_ms = now + STATS_REST_MS;
    }
    const char *project = t && t->project[0] ? t->project : ap->root ? ap->root : "/";
    const char *cwd = t && t->tree && fs_is_dir(t->tree) ? t->tree : project;      /* a worktree it entered */
    StatusFacts f = { .session_id = t ? t->id : NULL, .cwd = cwd, .project = project,
                      .dirs = t ? t->dirs : NULL, .model = t && t->model[0] ? t->model : ap->cfg.default_model,
                      .version = FDX_VERSION, .vim_mode = t ? vim_mode(&t->ed) : NULL, .stats = b->stats };
    statusline_cancel(b->run);
    b->run = statusline_start(ap->cfg.status.command, cwd, project, statusline_input(&f), term_w(), term_h());
    b->started_ms = now;
    b->due_ms = 0;
}

static void show(App *ap, const char *out) {
    StatusBar *b = &ap->status;
    if (!out && !b->text.n) return;
    statusline_text_free(&b->text);
    if (out) statusline_parse(&b->text, out, strlen(out));
    ap->dirty = 1;
}

void statusbar_tick(App *ap) {
    StatusBar *b = &ap->status;
    const StatusCommand *c = &ap->cfg.status;
    int64_t now = now_ms();
    if (now >= b->files_ms) {
        uint64_t files = files_now(ap);
        b->files_ms = now + FILES_MS;
        if (files != b->files && config_status_load(&ap->cfg.status, ap->root)) { b->due_ms = now; ap->dirty = 1; }
        b->files = files;
    }
    if (!c->command[0]) {
        statusline_cancel(b->run);
        b->run = NULL;
        b->seen = 0;
        show(ap, NULL);
        return;
    }
    const char *id = ap->cur ? ap->cur->id : "";
    if (strcmp(id, b->session)) {           /* nothing of another session stays */
        snprintf(b->session, sizeof b->session, "%s", id);
        j_free(b->stats);
        b->stats = NULL;
        b->seen = 0;
        b->stats_ms = 0;
        show(ap, NULL);
    }
    uint64_t state = state_now(ap);
    if (state != b->seen) {
        b->due_ms = b->seen ? now + DEBOUNCE_MS : now;
        b->seen = state;
    } else if (c->refresh_seconds && !b->run && !b->due_ms && now - b->started_ms >= c->refresh_seconds * 1000L)
        b->due_ms = now;
    if (b->due_ms && now >= b->due_ms && ap->state == ST_CONVERSATION) start(ap, now);
    char *out;
    if (b->run && statusline_done(b->run, &out)) {
        b->run = NULL;
        show(ap, out);
        free(out);
    }
}

void statusbar_end(App *ap) {
    StatusBar *b = &ap->status;
    statusline_cancel(b->run);
    b->run = NULL;
    statusline_settle(500);
    statusline_text_free(&b->text);
    j_free(b->stats);
    b->stats = NULL;
}

int statusbar_rows(const App *ap) {
    if (ap->state != ST_CONVERSATION) return 0;
    int room = term_h() - 8;                /* the input, its rules, the footer, some conversation */
    return ap->status.text.n < room ? ap->status.text.n : room > 0 ? room : 0;
}

void statusbar_draw(const App *ap, int y0, int rows) {
    const StatusText *t = &ap->status.text;
    int left = SIDE + ap->cfg.status.padding, room = term_w() - 2 * left;
    for (int i = 0; i < rows && room > 0; i++) {
        const StatusRow *r = &t->rows[i];
        int width = 0, x = 0;
        for (size_t k = 0; k < r->n; k++) width += r->v[k].width;
        for (size_t k = 0; k < r->n; k++) {
            const StatusCell *c = &r->v[k];
            if (width > room && x + c->width > room - 1) {
                put_cell(left + x, y0 + i, 0x2026, FG_GRAY, AT_DIM);
                break;
            }
            int plain = !c->fg && !c->bg && !c->attr;
            put_colored(left + x, y0 + i, c->cp, plain ? FG_GRAY : FG_DEFAULT, c->fg, c->bg, c->attr,
                        c->link ? t->links[c->link - 1] : NULL);
            x += c->width;
        }
    }
}
