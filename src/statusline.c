/* fdx - statusline.c: see statusline.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "statusline.h"
#include "engine/hooks.h"
#include "term.h"
#include "text.h"
#include "util.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ---- the output ---- */

typedef struct { uint32_t fg, bg; uint8_t attr; } Style;

/* 38 or 48 and what follows it, in v[*i ...]; leaves *i on the last one used */
static uint32_t long_color(const int *v, const char *colon, int n, int *i) {
    int kind = *i + 1 < n ? v[*i + 1] : -1, at = *i + 2;
    if (kind == 5) {
        *i = at;
        return at < n && v[at] < 256 ? TERM_COLOR_256 | (uint32_t)v[at] : 0;
    }
    if (kind != 2) { *i = n; return 0; }
    int parts = 0;                      /* 38:2:<colour space>:r:g:b has one more */
    while (at + parts < n && colon[at + parts]) parts++;
    if (parts >= 4) at++;
    *i = at + 2;
    if (at + 2 >= n) return 0;
    uint32_t rgb = 0;
    for (int k = 0; k < 3; k++) rgb = rgb << 8 | (uint32_t)(v[at + k] > 255 ? 255 : v[at + k]);
    return TERM_COLOR_RGB | rgb;
}

static void sgr(Style *s, const char *p, size_t len) {
    int v[32] = { 0 }, n = 0;
    char colon[32] = { 0 };             /* v[i] was behind a ':' */
    for (size_t i = 0; i < len; i++) {
        if (p[i] >= '0' && p[i] <= '9') {
            if (v[n] < 10000) v[n] = v[n] * 10 + (p[i] - '0');
        } else if (p[i] == ';' || p[i] == ':') {
            if (n == 31) break;
            colon[++n] = p[i] == ':';
        } else return;                  /* a private sequence */
    }
    n++;
    for (int i = 0; i < n; i++) {
        int c = v[i], off = 0;
        switch (c) {
            case 0: memset(s, 0, sizeof *s); break;
            case 1: s->attr |= AT_BOLD; break;
            case 2: s->attr |= AT_DIM; break;
            case 3: s->attr |= AT_ITALIC; break;
            case 4:
                if (i + 1 < n && colon[i + 1] && !v[i + 1]) off = AT_UNDERLINE;
                else s->attr |= AT_UNDERLINE;
                break;
            case 7: s->attr |= AT_REV; break;
            case 9: s->attr |= AT_STRIKE; break;
            case 22: off = AT_BOLD | AT_DIM; break;
            case 23: off = AT_ITALIC; break;
            case 24: off = AT_UNDERLINE; break;
            case 27: off = AT_REV; break;
            case 29: off = AT_STRIKE; break;
            case 38: s->fg = long_color(v, colon, n, &i); break;
            case 39: s->fg = 0; break;
            case 48: s->bg = long_color(v, colon, n, &i); break;
            case 49: s->bg = 0; break;
            case 58: (void)long_color(v, colon, n, &i); break;      /* of the underline */
            default:
                if (c >= 30 && c <= 37) s->fg = TERM_COLOR_16 | (uint32_t)(c - 30);
                else if (c >= 90 && c <= 97) s->fg = TERM_COLOR_16 | (uint32_t)(c - 82);
                else if (c >= 40 && c <= 47) s->bg = TERM_COLOR_16 | (uint32_t)(c - 40);
                else if (c >= 100 && c <= 107) s->bg = TERM_COLOR_16 | (uint32_t)(c - 92);
        }
        s->attr = (uint8_t)(s->attr & ~off);
        while (i + 1 < n && colon[i + 1]) i++;      /* what belongs to this one */
    }
}

/* "8;params;URL": the link of what follows, 0 for none */
static uint16_t osc_link(StatusText *t, const char *p, size_t len) {
    const char *url = len > 2 && p[0] == '8' && p[1] == ';' ? memchr(p + 2, ';', len - 2) : NULL;
    if (!url) return 0;
    url++;
    size_t n = len - (size_t)(url - p);
    if (!n || n > 2048) return 0;
    for (size_t i = 0; i < n; i++) if ((unsigned char)url[i] <= 32 || (unsigned char)url[i] >= 127) return 0;
    for (int i = 0; i < t->nlinks; i++)
        if (strlen(t->links[i]) == n && !memcmp(t->links[i], url, n)) return (uint16_t)(i + 1);
    if (t->nlinks == STATUS_LINKS_MAX) return 0;
    t->links[t->nlinks++] = xstrndup(url, n);
    return (uint16_t)t->nlinks;
}

static void put(StatusRow *r, const Style *s, uint16_t link, uint32_t cp, int width) {
    if (r->n >= STATUS_COLS_MAX) return;
    if (r->n == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 64;
        r->v = xrealloc(r->v, r->cap * sizeof *r->v);
    }
    r->v[r->n++] = (StatusCell){ cp, s->fg, s->bg, link, s->attr, (uint8_t)width };
}

void statusline_parse(StatusText *t, const char *out, size_t len) {
    memset(t, 0, sizeof *t);
    while (len && (out[len - 1] == '\n' || out[len - 1] == '\r')) len--;
    if (!len) return;
    Style s = { 0 };
    uint16_t link = 0;
    t->n = 1;
    for (size_t i = 0; i < len; ) {
        unsigned char c = (unsigned char)out[i];
        char next = i + 1 < len ? out[i + 1] : 0;
        StatusRow *r = &t->rows[t->n - 1];
        if (c == '\n') {
            if (t->n == STATUS_ROWS_MAX) break;
            t->n++;
            i++;
        } else if (c == '\t') {
            do put(r, &s, link, ' ', 1); while (r->n % 8 && r->n < STATUS_COLS_MAX);
            i++;
        } else if (c == 27 && next == '[') {
            size_t from = i + 2, to = from;
            while (to < len && out[to] >= 0x20 && out[to] < 0x40) to++;
            if (to < len && out[to] == 'm') sgr(&s, out + from, to - from);
            i = to < len && out[to] >= 0x40 && out[to] < 0x7f ? to + 1 : to;
        } else if (c == 27 && next && strchr("]PX^_", next)) {
            /* a string: up to BEL or ESC \, at most to the end of the line */
            size_t from = i + 2, to = from;
            while (to < len && out[to] != 7 && out[to] != 27 && out[to] != '\n') to++;
            if (next == ']' && to - from > 2 && !strncmp(out + from, "8;", 2)) link = osc_link(t, out + from, to - from);
            i = to;
            if (to < len && out[to] == 7) i++;
            else if (to + 1 < len && out[to] == 27 && out[to + 1] == '\\') i += 2;
        } else if (c == 27) {
            i++;                        /* intermediates and one final byte */
            while (i < len && out[i] >= 0x20 && out[i] < 0x30) i++;
            if (i < len && out[i] >= 0x30 && out[i] < 0x7f) i++;
        } else {
            int w = 0;
            uint32_t cp = utf8_next(out, len, &i, &w);
            /* no C1 control goes to the terminal; what has no width has no cell */
            if (w > 0 && cp >= 32 && !(cp >= 0x7f && cp < 0xa0)) put(r, &s, link, cp, w);
        }
    }
    int any = 0;
    for (int i = 0; i < t->n; i++) any |= t->rows[i].n > 0;
    if (!any) statusline_text_free(t);
}

void statusline_text_free(StatusText *t) {
    for (int i = 0; i < STATUS_ROWS_MAX; i++) free(t->rows[i].v);
    for (int i = 0; i < t->nlinks; i++) free(t->links[i]);
    memset(t, 0, sizeof *t);
}

/* ---- the input ---- */

static void put_num(JVal *o, const char *key, long n) { j_obj_set(o, key, j_num((double)n)); }
static long num_of(const JVal *o, const char *key) { return j_as_long(j_obj_get(o, key), 0); }

static void copy_num(JVal *to, const char *key, const JVal *from, const char *name) {
    const JVal *v = j_obj_get(from, name);
    if (v) j_obj_set(to, key, v->t == J_NUM ? j_num(v->num) : j_null());
}

static void copy_str(JVal *to, const char *key, const JVal *from, const char *name) {
    const char *s = j_as_str(j_obj_get(from, name), "");
    if (s[0]) j_obj_set(to, key, j_str(s));
}

static JVal *context_window(const JVal *stats) {
    JVal *o = j_obj();
    long in = num_of(stats, "input_tokens"), out = in ? num_of(stats, "output_tokens") : 0;
    long window = num_of(stats, "context_window"), full = num_of(stats, "autocompact_threshold");
    if (full <= 0 || full > window) full = window;
    put_num(o, "total_input_tokens", in);
    put_num(o, "total_output_tokens", out);
    if (window > 0) {
        long used = in >= full ? 100 : (long)((double)in * 100 / (double)full);
        put_num(o, "context_window_size", window);
        j_obj_set(o, "used_percentage", in ? j_num((double)used) : j_null());
        j_obj_set(o, "remaining_percentage", in ? j_num((double)(100 - used)) : j_null());
    }
    JVal *now = in ? j_obj() : j_null();
    if (in) {
        long read = num_of(stats, "cache_read_tokens"), wrote = num_of(stats, "cache_write_tokens");
        put_num(now, "input_tokens", in > read + wrote ? in - read - wrote : 0);
        put_num(now, "output_tokens", out);
        put_num(now, "cache_creation_input_tokens", wrote);
        put_num(now, "cache_read_input_tokens", read);
    }
    j_obj_set(o, "current_usage", now);
    return o;
}

JVal *statusline_input(const StatusFacts *f) {
    JVal *o = j_obj(), *work = j_obj(), *dirs = j_arr(), *cost = j_obj();
    const JVal *stats = f->stats, *total = j_obj_get(stats, "total_usage");
    if (f->cwd) {
        j_obj_set(o, "cwd", j_str(f->cwd));
        j_obj_set(work, "current_dir", j_str(f->cwd));
    }
    if (f->project) j_obj_set(work, "project_dir", j_str(f->project));
    for (const char *d = f->dirs ? f->dirs : ""; *d; d += strcspn(d, "\n"), d += *d == '\n') {
        char *one = xstrndup(d, strcspn(d, "\n"));
        if (*one) j_arr_add(dirs, j_str(one));
        free(one);
    }
    j_obj_set(work, "added_dirs", dirs);
    j_obj_set(o, "workspace", work);
    if (f->session_id && f->session_id[0]) j_obj_set(o, "session_id", j_str(f->session_id));
    copy_str(o, "session_name", stats, "session_name");
    copy_str(o, "prompt_id", stats, "prompt_id");
    const char *model = j_as_str(j_obj_get(stats, "model"), "");
    if (!model[0] && f->model) model = f->model;
    if (model[0]) {
        JVal *m = j_obj();
        j_obj_set(m, "id", j_str(model));
        j_obj_set(m, "display_name", j_str(model));
        j_obj_set(o, "model", m);
    }
    if (f->version) j_obj_set(o, "version", j_str(f->version));
    copy_num(cost, "total_cost_usd", total, "total_cost_usd");
    copy_num(cost, "total_duration_ms", stats, "running_ms");
    copy_num(cost, "total_api_duration_ms", total, "api_ms");
    copy_num(cost, "total_lines_added", stats, "lines_added");
    copy_num(cost, "total_lines_removed", stats, "lines_removed");
    if (cost->n) j_obj_set(o, "cost", cost);
    else j_free(cost);
    if (j_obj_get(stats, "context_window")) {
        long all = num_of(stats, "input_tokens");
        if (all) all += num_of(stats, "output_tokens");
        j_obj_set(o, "context_window", context_window(stats));
        j_obj_set(o, "exceeds_200k_tokens", j_bool(all > 200000));
    }
    if (j_as_str(j_obj_get(stats, "effort"), "")[0]) {
        JVal *e = j_obj();
        copy_str(e, "level", stats, "effort");
        j_obj_set(o, "effort", e);
    }
    if (j_as_str(j_obj_get(stats, "output_style"), "")[0]) {
        JVal *s = j_obj();
        copy_str(s, "name", stats, "output_style");
        j_obj_set(o, "output_style", s);
    }
    if (f->vim_mode) {
        JVal *v = j_obj();
        j_obj_set(v, "mode", j_str(f->vim_mode));
        j_obj_set(o, "vim", v);
    }
    return o;
}

/* ---- git ---- */

static char *small_file(const char *dir, const char *name) {
    char *path = path_join(dir, name), *text = NULL;
    struct stat st;
    size_t len;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 256 * 1024 ||
        fs_read_file(path, &text, &len) != 0) text = NULL;
    free(path);
    return text;
}

/* the url of [remote "origin"] in the text of a git config, malloc'd */
static char *origin_of(const char *text) {
    static const char HEAD[] = "[remote \"origin\"]";
    int here = 0;
    for (const char *l = text; *l; l += strcspn(l, "\n"), l += *l == '\n') {
        l += strspn(l, " \t");
        const char *end = l + strcspn(l, "\r\n"), *v = l + 3;
        if (*l == '[') here = !strncmp(l, HEAD, sizeof HEAD - 1);
        if (!here || strncmp(l, "url", 3)) continue;
        v += strspn(v, " \t");
        if (*v != '=') continue;
        v++;
        v += strspn(v, " \t");
        while (end > v && (end[-1] == ' ' || end[-1] == '\t')) end--;
        return end > v ? xstrndup(v, (size_t)(end - v)) : NULL;
    }
    return NULL;
}

/* https://[user@]host[:port]/owner/name[.git] or [user@]host:owner/name[.git] */
static JVal *repo_of(char *url) {
    char *host = strstr(url, "://"), *path;
    if (host) path = strchr(host += 3, '/');
    else {
        host = url;
        path = strchr(url, ':');
        if (path && memchr(url, '/', (size_t)(path - url))) path = NULL;       /* a folder */
    }
    if (!path) return NULL;
    *path++ = 0;
    char *at = strrchr(host, '@');
    if (at) host = at + 1;
    host[strcspn(host, ":")] = 0;
    path += strspn(path, "/");
    size_t n = strlen(path);
    while (n && path[n - 1] == '/') path[--n] = 0;
    if (n > 4 && !strcmp(path + n - 4, ".git")) path[n - 4] = 0;
    char *name = strrchr(path, '/');
    if (!*host || !name || name == path || !name[1]) return NULL;
    *name++ = 0;
    JVal *o = j_obj();
    j_obj_set(o, "host", j_str(host));
    j_obj_set(o, "owner", j_str(path));
    j_obj_set(o, "name", j_str(name));
    return o;
}

static char *under(const char *dir, char *line) {
    line[strcspn(line, "\r\n")] = 0;
    return line[0] == '/' ? xstrdup(line) : path_join(dir, line);
}

void statusline_add_git(JVal *input, const char *cwd) {
    JVal *work = j_obj_get(input, "workspace");
    if (!work || !cwd || cwd[0] != '/') return;
    char *dir = xstrdup(cwd), *git = path_join(dir, ".git");
    struct stat st;
    while (stat(git, &st) != 0) {
        free(git);
        git = NULL;
        if (!dir[1]) break;
        char *up = strrchr(dir, '/');
        up[up == dir] = 0;
        git = path_join(dir, ".git");
    }
    if (git && S_ISREG(st.st_mode)) {               /* a linked worktree or a submodule */
        char *text = small_file(dir, ".git");
        free(git);
        git = text && !strncmp(text, "gitdir: ", 8) ? under(dir, text + 8) : NULL;
        free(text);
        char *common = git ? small_file(git, "commondir") : NULL;
        if (common) {
            j_obj_set(work, "git_worktree", j_str(path_base(git)));
            char *to = under(git, common);
            free(git);
            git = to;
        }
        free(common);
    }
    char *text = git ? small_file(git, "config") : NULL, *url = text ? origin_of(text) : NULL;
    JVal *repo = url ? repo_of(url) : NULL;
    if (repo) j_obj_set(work, "repo", repo);
    free(url);
    free(text);
    free(git);
    free(dir);
}

/* ---- the run ---- */

struct StatusRun {
    char *command, *cwd, *project;
    JVal *input;
    int columns, lines;
    volatile int cancel;
    int ended, dropped;         /* under g_mx: the thread and the TUI are done with it */
    char *out;
};

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static int g_running;

static void run_free(StatusRun *r) {
    free(r->command); free(r->cwd); free(r->project); free(r->out);
    j_free(r->input);
    free(r);
}

static void *run_main(void *arg) {
    StatusRun *r = arg;
    statusline_add_git(r->input, r->cwd);
    char *json = j_dump(r->input), *out = NULL, columns[32], lines[32];
    snprintf(columns, sizeof columns, "COLUMNS=%d", r->columns);
    snprintf(lines, sizeof lines, "LINES=%d", r->lines);
    char *env[] = { columns, lines, NULL };
    int rc = r->cancel ? -1 : hooks_run_command(r->command, r->cwd, r->project, json, env, &r->cancel, &out);
    free(json);
    if (rc != 0) { free(out); out = NULL; }
    pthread_mutex_lock(&g_mx);
    r->out = out;
    r->ended = 1;
    int mine = r->dropped;
    g_running--;
    pthread_mutex_unlock(&g_mx);
    if (mine) run_free(r);
    return NULL;
}

StatusRun *statusline_start(const char *command, const char *cwd, const char *project,
                            JVal *input, int columns, int lines) {
    StatusRun *r = xcalloc(1, sizeof *r);
    r->command = xstrdup(command);
    r->cwd = xstrdup(cwd);
    r->project = xstrdup(project);
    r->input = input;
    r->columns = columns;
    r->lines = lines;
    pthread_attr_t at;
    pthread_t th;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_mutex_lock(&g_mx);
    int rc = pthread_create(&th, &at, run_main, r);
    if (rc == 0) g_running++;
    pthread_mutex_unlock(&g_mx);
    pthread_attr_destroy(&at);
    if (rc == 0) return r;
    run_free(r);
    return NULL;
}

int statusline_done(StatusRun *r, char **out) {
    pthread_mutex_lock(&g_mx);
    int ended = r->ended;
    pthread_mutex_unlock(&g_mx);
    *out = NULL;
    if (!ended) return 0;
    *out = r->out;
    r->out = NULL;
    run_free(r);
    return 1;
}

void statusline_cancel(StatusRun *r) {
    if (!r) return;
    r->cancel = 1;
    pthread_mutex_lock(&g_mx);
    int ended = r->ended;
    r->dropped = 1;
    pthread_mutex_unlock(&g_mx);
    if (ended) run_free(r);
}

void statusline_settle(int ms) {
    for (int64_t end = now_ms() + ms; now_ms() < end; msleep(5)) {
        pthread_mutex_lock(&g_mx);
        int n = g_running;
        pthread_mutex_unlock(&g_mx);
        if (!n) return;
    }
}
