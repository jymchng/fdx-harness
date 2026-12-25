/* fdx - pluginset.c: see pluginset.h. */
#include "managed.h"
#include "pluginset.h"
#include "sha256.h"
#include "config.h"
#include "engine/hooks.h"
#include "runopts.h"
#include "trust.h"

#include <ctype.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MANIFEST ".claude-plugin/plugin.json"

static int has(const char *dir, const char *rel) {
    char *path = path_join(dir, rel);
    int found = fs_exists(path);
    free(path);
    return found;
}

char *plugins_root(void) {
    char *home = fs_home_dir(), *path = path_join(home, ".config/fdx/plugins");
    free(home);
    return path;
}

/* data/<id>, with '-' for what is not a plain letter */
char *plugin_data_folder(const char *id) {
    char *root = plugins_root(), *plain = xstrdup(id);
    for (char *c = plain; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-') *c = '-';
    char *path = xstrdupf("%s/data/%s", root, plain);
    free(root);
    free(plain);
    return path;
}

static JVal *read_file(const char *path) {
    char why[200], *text = run_read_file(path, 16u << 20, why, sizeof why);
    JVal *v = text ? j_parse(text, strlen(text)) : NULL;
    free(text);
    if (v && v->t == J_OBJ) return v;
    j_free(v);
    return NULL;
}

/* ---- plugins of Claude Code: the yes of the person ---- */

/* Every file with its path, its rights and its content, or for a quick look its
 * times and size in place of that. */
static int list_files(const char *root, const char *rel, Sb *b, int *left, int depth, int quick) {
    char *dir = path_join(root, rel);
    size_t n = 0;
    char **e = depth < 40 ? fs_list_dir(dir, &n) : NULL;
    int ok = e != NULL;
    for (size_t i = 0; i < n && ok; i++) {
        size_t len = strlen(e[i]);
        if (e[i][len - 1] == '/') e[i][len - 1] = 0;
        if (!strcmp(e[i], ".git")) continue;
        char *at = *rel ? path_join(rel, e[i]) : xstrdup(e[i]), *full = path_join(root, at), hex[65] = "", to[PATH_MAX];
        struct stat st;
        ssize_t k;
        if (--*left < 0 || lstat(full, &st) != 0) {
            ok = 0;
        } else if (S_ISDIR(st.st_mode)) {
            ok = list_files(root, at, b, left, depth + 1, quick);
        } else if (S_ISLNK(st.st_mode)) {        /* where it leads; its files count where they are */
            k = readlink(full, to, sizeof to - 1);
            ok = k > 0;
            if (ok) { to[k] = 0; sb_addf(b, "%s -> %s\n", at, to); }
        } else if (S_ISREG(st.st_mode) && quick) {
#ifdef __APPLE__
            const struct timespec *m = &st.st_mtimespec, *c = &st.st_ctimespec;
#else
            const struct timespec *m = &st.st_mtim, *c = &st.st_ctim;
#endif
            sb_addf(b, "%s %o %lld %llu %lld.%ld %lld.%ld\n", at, (unsigned)(st.st_mode & 0777), (long long)st.st_size,
                    (unsigned long long)st.st_ino, (long long)m->tv_sec, m->tv_nsec, (long long)c->tv_sec, c->tv_nsec);
        } else if (S_ISREG(st.st_mode)) {
            ok = sha256_file(full, hex) == 0;
            sb_addf(b, "%s %o %s\n", at, (unsigned)(st.st_mode & 0777), hex);
        }
        free(at);
        free(full);
    }
    if (e) fs_free_list(e, n);
    free(dir);
    return ok;
}

static int mark_of(const char *root, int quick, char hex[65]) {
    Sb b;
    sb_init(&b);
    int left = 20000, ok = list_files(root, "", &b, &left, 0, quick);
    if (ok) sha256_hex(b.s ? b.s : "", b.len, hex);
    sb_free(&b);
    return ok;
}

/* One word for the files as they are, malloc'd; NULL: they cannot be read. The
 * plugins are looked for at each turn, so files with the same times are not
 * read twice by one process. */
static char *files_mark(const char *root) {
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    static struct { char *root, quick[65], mark[65]; } seen[32];
    static size_t next;
    char quick[65], mark[65] = "";
    if (!mark_of(root, 1, quick)) return NULL;
    pthread_mutex_lock(&mx);
    for (size_t i = 0; i < 32; i++)
        if (seen[i].root && !strcmp(seen[i].root, root) && !strcmp(seen[i].quick, quick)) memcpy(mark, seen[i].mark, sizeof mark);
    pthread_mutex_unlock(&mx);
    if (*mark) return xstrdup(mark);
    if (!mark_of(root, 0, mark)) return NULL;
    pthread_mutex_lock(&mx);
    size_t at = next++ % 32;
    free(seen[at].root);
    seen[at].root = xstrdup(root);
    memcpy(seen[at].quick, quick, sizeof quick);
    memcpy(seen[at].mark, mark, sizeof mark);
    pthread_mutex_unlock(&mx);
    return xstrdup(mark);
}

static char *answers_file(void) {
    char *root = plugins_root(), *path = path_join(root, "claude_plugins.json");
    free(root);
    return path;
}

/* 1 yes, 0 no, -1 not asked about these files */
static int claude_answer(const JVal *answers, const char *id, const char *root) {
    const JVal *a = j_obj_get(answers, id);
    if (!a) return -1;
    char *mark = files_mark(root);
    int same = mark && !strcmp(mark, j_as_str(j_obj_get(a, "files"), ""));
    free(mark);
    return same ? j_as_bool(j_obj_get(a, "use"), 0) : -1;
}

int plugin_claude_answer(const PluginEntry *e, int yes) {
    char *path = answers_file(), *root = plugins_root(), *mark = files_mark(e->p.root);
    JVal *all = read_file(path), *a = j_obj();
    if (!all) all = j_obj();
    j_obj_set(a, "use", j_bool(yes));
    j_obj_set(a, "files", j_str(mark ? mark : ""));
    j_obj_set(all, e->id, a);
    char *text = j_dump(all), *tmp = xstrdupf("%s.%ld", path, (long)getpid());
    int ok = mark && fs_mkdir_p(root) == 0 && fs_write_file(tmp, text, strlen(text)) == 0 && chmod(tmp, 0600) == 0 &&
             rename(tmp, path) == 0;
    if (!ok) unlink(tmp);
    free(tmp);
    free(text);
    free(mark);
    free(root);
    free(path);
    j_free(all);
    return ok ? 0 : -1;
}

char *plugin_runs(const PluginEntry *e) {
    int hooks = 0;
    for (size_t i = 0; i < e->p.hooks->n; i++)
        for (size_t k = 0; k < e->p.hooks->items[i]->n; k++) {
            const JVal *groups = e->p.hooks->items[i]->items[k];
            for (size_t g = 0; g < j_arr_len(groups); g++) hooks += (int)j_arr_len(j_obj_get(j_arr_get(groups, g), "hooks"));
        }
    size_t bins = 0;
    char **bin = e->p.bin ? fs_list_dir(e->p.bin, &bins) : NULL;
    if (bin) fs_free_list(bin, bins);
    int servers = (int)e->p.servers->n;
    Sb b;
    sb_init(&b);
    if (hooks) sb_addf(&b, "%d hook%s", hooks, hooks == 1 ? "" : "s");
    if (servers) sb_addf(&b, "%s%d MCP server%s", b.len ? ", " : "", servers, servers == 1 ? "" : "s");
    if (bins) sb_addf(&b, "%s%d program%s in bin/", b.len ? ", " : "", (int)bins, bins == 1 ? "" : "s");
    if (!b.len) sb_add(&b, "nothing that runs by itself");
    return b.s;
}

/* id: of an installed one, else NULL. entry: what its marketplace says. */
static PluginEntry *add(PluginSet *s, const char *dir, PluginFrom from, const JVal *enabled, const char *id, const JVal *entry) {
    PluginEntry e = { .from = from };
    char *given = id ? xstrndup(id, strcspn(id, "@")) : NULL;
    int ok = plugin_read(&e.p, dir, given, entry) == 0;
    free(given);
    for (size_t i = 0; e.p.root && i < s->n; i++)      /* the same folder a second time */
        if (s->v[i].p.root && !strcmp(s->v[i].p.root, e.p.root)) {
            plugin_free(&e.p);
            return NULL;
        }
    const char *name = e.p.name ? e.p.name : path_base(dir);
    char *shown = utf8_visible(name);
    e.id = id ? xstrdup(id) : xstrdupf("%s@%s", shown, from == PLUGIN_SESSION ? "inline" : "skills-dir");
    free(shown);
    e.data = plugin_data_folder(e.id);
    const JVal *said = j_obj_get(enabled, e.id);
    const ManagedSettings *org = managed_settings(0);
    if (managed_plugin(org, e.id) == 0) {
        e.why = xstrdup("turned off by the managed settings of this machine");
    } else if (!managed_skills_plugins(org) && (from == PLUGIN_USER || from == PLUGIN_PROJECT)) {
        e.why = xstrdup("the managed settings of this machine load no plugins from a folder of skills");
    } else if (!ok) {
        e.why = xstrdupf("%.*s", (int)strcspn(e.p.errors.s, "\n"), e.p.errors.s);
    } else if (!j_as_bool(said, !id && e.p.default_enabled)) {      /* an install writes its yes down */
        e.why = xstrdup("disabled");
    } else {
        for (size_t i = 0; i < s->n && !e.why; i++)
            if (s->v[i].on && !strcmp(s->v[i].p.name, name))
                e.why = xstrdupf("the name \"%s\" is taken by %s", name, s->v[i].id);
        e.on = !e.why;
    }
    s->v = xrealloc(s->v, (s->n + 1) * sizeof *s->v);
    s->v[s->n++] = e;
    return &s->v[s->n - 1];
}

/* the folders in `dir` that have a manifest */
static int each(PluginSet *s, const char *dir, PluginFrom from, const JVal *enabled) {
    size_t n = 0;
    int found = 0;
    char **e = fs_is_dir(dir) ? fs_list_dir(dir, &n) : NULL;
    for (size_t i = 0; i < n; i++) {
        size_t len = strlen(e[i]);
        if (e[i][0] == '.' || e[i][len - 1] != '/') continue;
        char *at = path_join(dir, e[i]);
        at[strlen(at) - 1] = 0;
        if (has(at, MANIFEST)) {
            found++;
            if (s) add(s, at, from, enabled, NULL, NULL);
        }
        free(at);
    }
    if (e) fs_free_list(e, n);
    return found;
}

/* A plugin, or a folder of plugins. */
static void session_dir(PluginSet *s, const char *dir, const JVal *enabled) {
    static const char *const PARTS[] = { "skills", "commands", "agents", "hooks", "bin", "SKILL.md", ".mcp.json",
                                         ".lsp.json", "output-styles", "workflows", "themes", "monitors", NULL };
    int single = has(dir, MANIFEST), many = has(dir, ".claude-plugin/marketplace.json");
    for (int i = 0; !single && !many && PARTS[i]; i++) single = has(dir, PARTS[i]);
    if (single || !fs_is_dir(dir) || !each(s, dir, PLUGIN_SESSION, enabled))
        add(s, dir, PLUGIN_SESSION, enabled, NULL, NULL);
}

static char *project_skills(const char *project) {
    char real[PATH_MAX], home[PATH_MAX];
    if (!project || !*project || !realpath(project, real)) return NULL;
    char *h = fs_home_dir();
    int own = realpath(h, home) && !strcmp(home, real);      /* there they are the person's */
    free(h);
    return own ? NULL : path_join(real, ".claude/skills");
}

int plugins_of_project(const char *project) {
    char *dir = project_skills(project);
    int n = dir ? each(NULL, dir, PLUGIN_PROJECT, NULL) : 0;
    free(dir);
    return n;
}

/* Does the organization keep an installed one from loading? The reason, or NULL. */
static char *org_refuses(const JVal *markets, const char *id) {
    const ManagedSettings *org = managed_settings(0);
    const char *market = strrchr(id, '@') + 1;
    const JVal *record = j_obj_get(markets, market);
    char *why = managed_market_refused(org, market, j_obj_get(record, "source"));
    if (why || !managed_no_command_plugins(org)) return why;
    char *path = path_join(j_as_str(j_obj_get(record, "installLocation"), ""), ".claude-plugin/marketplace.json");
    JVal *catalog = read_file(path);
    const JVal *list = j_obj_get(catalog, "plugins");
    for (size_t i = 0; i < j_arr_len(list) && !why; i++) {
        const JVal *e = j_arr_get(list, i);
        const char *name = j_as_str(j_obj_get(e, "name"), "");
        size_t n = strlen(name);
        if (!strncmp(id, name, n) && id + n + 1 == market &&
            !strcmp(j_as_str(j_obj_get(j_obj_get(e, "source"), "source"), ""), "command"))
            why = xstrdup("the managed settings of this machine load no plugin that a command makes");
    }
    j_free(catalog);
    free(path);
    return why;
}

/* installed_plugins.json of fdx or of Claude Code: the format is the same */
static void installed(PluginSet *s, const char *root, const char *project, int trusted, const JVal *enabled, int claude) {
    char *path = path_join(root, "installed_plugins.json"), *mine = claude ? answers_file() : NULL, real[PATH_MAX] = "";
    char *known = path_join(root, "known_marketplaces.json");
    JVal *file = read_file(path), *answers = mine ? read_file(mine) : NULL, *markets = read_file(known);
    free(known);
    const JVal *all = j_obj_get(file, "plugins");
    if (project && !realpath(project, real)) snprintf(real, sizeof real, "%s", project);
    for (size_t i = 0; all && all->t == J_OBJ && i < all->n; i++) {
        const char *id = all->keys[i];
        const JVal *best = NULL;
        for (size_t k = 0; k < j_arr_len(all->items[i]); k++) {
            const JVal *r = j_arr_get(all->items[i], k);
            const char *scope = j_as_str(j_obj_get(r, "scope"), "user"), *of = j_as_str(j_obj_get(r, "projectPath"), "");
            int here = !strcmp(scope, "user") || (trusted && *real && !strcmp(of, real));
            if (here && (!best || strcmp(scope, "user"))) best = r;       /* the nearer one */
        }
        const char *dir = j_as_str(j_obj_get(best, "installPath"), "");
        if (!best || dir[0] != '/' || !strchr(id, '@')) continue;
        PluginEntry *e = add(s, dir, claude ? PLUGIN_CLAUDE : PLUGIN_INSTALLED, enabled, id, j_obj_get(best, "entry"));
        if (!e) continue;
        e->scope = xstrdup(j_as_str(j_obj_get(best, "scope"), "user"));
        char *no = e->on ? org_refuses(markets, id) : NULL;
        if (no) {
            e->on = 0;
            free(e->why);
            e->why = no;
        }
        if (!claude || !e->on) continue;
        int said = claude_answer(answers, id, e->p.root);
        if (said == 1) continue;
        e->on = 0;
        e->ask = said < 0;
        e->why = xstrdup(said < 0 ? "installed in Claude Code, not used: nobody has said yes to it in fdx"
                                  : "installed in Claude Code, not used: you said no");
    }
    j_free(markets);
    j_free(answers);
    j_free(file);
    free(mine);
    free(path);
}

static void discover(PluginSet *s, const char *project) {
    const RunOptions *run = run_options();
    memset(s, 0, sizeof *s);
    /* what .claude/ brings has an answer of its own */
    int trusted = project && *project && trust_is_trusted(project) && trust_claude(project) == TRUST_HOOKS_ON;
    JVal *enabled = config_enabled_plugins(project, trusted);
    char *home = fs_home_dir();
    for (size_t i = 0; i < j_arr_len(run->plugin_dirs); i++)
        session_dir(s, j_as_str(j_arr_get(run->plugin_dirs, i), ""), enabled);
    for (const char *p = getenv("CLAUDE_CODE_PLUGIN_DIRS"); p && *p; p += *p == ':') {
        size_t n = strcspn(p, ":");
        char *dir = p[0] == '~' && (n == 1 || p[1] == '/') ? xstrdupf("%s%.*s", home, (int)n - 1, p + 1) : xstrndup(p, n);
        if (dir[0] == '/') session_dir(s, dir, enabled);     /* others are passed over, as documented */
        free(dir);
        p += n;
    }
    if (!run->bare) {
        const char *moved = getenv("CLAUDE_CONFIG_DIR");
        char *root = plugins_root(), *theirs = moved && *moved ? path_join(moved, "plugins") : path_join(home, ".claude/plugins");
        installed(s, root, project, trusted, enabled, 0);
        installed(s, theirs, project, trusted, enabled, 1);
        free(root);
        free(theirs);
    }
    if (!run->bare && run->sources & SETTINGS_USER) {
        const char *moved = getenv("CLAUDE_CONFIG_DIR");
        char *dir = moved && *moved ? path_join(moved, "skills") : path_join(home, ".claude/skills");
        each(s, dir, PLUGIN_USER, enabled);
        free(dir);
    }
    if (!run->bare && run->sources & SETTINGS_PROJECT) {
        char *dir = project_skills(project);
        size_t first = s->n;
        if (dir) each(s, dir, PLUGIN_PROJECT, enabled);
        free(dir);
        for (size_t i = first; i < s->n && !trusted; i++) {
            if (s->v[i].on) s->v[i].why = xstrdup("the project is not trusted (fdx trust grant)");
            s->v[i].on = 0;
        }
    }
    for (size_t i = 0; i < s->n; i++) {      /* the skill at its top is /name already, without a prefix */
        PluginEntry *e = &s->v[i];
        if ((e->from != PLUGIN_USER && e->from != PLUGIN_PROJECT) || !e->p.skills.n || strcmp(e->p.skills.v[0], e->p.root)) continue;
        free(e->p.skills.v[0]);
        memmove(e->p.skills.v, e->p.skills.v + 1, --e->p.skills.n * sizeof *e->p.skills.v);
    }
    free(home);
    j_free(enabled);
}

void plugins_discover(PluginSet *s, const char *project) {
    if (run_options()->safe) memset(s, 0, sizeof *s);
    else discover(s, project);
}

void plugins_free(PluginSet *s) {
    for (size_t i = 0; i < s->n; i++) {
        plugin_free(&s->v[i].p);
        free(s->v[i].id);
        free(s->v[i].data);
        free(s->v[i].why);
        free(s->v[i].scope);
    }
    free(s->v);
    memset(s, 0, sizeof *s);
}

char *plugin_expand(const PluginEntry *e, const char *text) {
    const struct { const char *name, *value; } V[] = {
        { "${CLAUDE_PLUGIN_ROOT}", e->p.root }, { "${CLAUDE_PLUGIN_DATA}", e->data },
    };
    Sb out;
    sb_init(&out);
    for (const char *p = text; *p;) {
        size_t i = 0;
        while (i < 2 && strncmp(p, V[i].name, strlen(V[i].name))) i++;
        if (i == 2) { sb_addch(&out, *p++); continue; }
        if (i == 1) fs_mkdir_p(e->data);
        sb_add(&out, V[i].value);
        p += strlen(V[i].name);
    }
    sb_add(&out, "");
    return out.s;
}

void plugins_hooks(HookSet *hs, const char *project) {
    if (run_options()->bare) return;
    const ManagedSettings *org = managed_settings(0);
    int safe = run_options()->safe;         /* then, as documented, only of those that the organization turns on */
    PluginSet s;
    discover(&s, project);
    for (size_t i = 0; i < s.n; i++)
        for (size_t k = 0; s.v[i].on && managed_plugin_hooks(org, s.v[i].id) && (!safe || managed_plugin(org, s.v[i].id) == 1) && k < s.v[i].p.hooks->n; k++)
            hooks_parse_plugin(hs, s.v[i].p.hooks->items[k], s.v[i].p.name, s.v[i].p.root, s.v[i].data);
    plugins_free(&s);
}

/* every text in a value */
static void expand_all(const PluginEntry *e, JVal *v) {
    if (v->t == J_STR) {
        char *text = plugin_expand(e, v->str);
        free(v->str);
        v->str = text;
    }
    for (size_t i = 0; i < v->n; i++) expand_all(e, v->items[i]);
}

JVal *plugins_servers(const char *project, int of_project, int session_only) {
    JVal *out = j_obj();
    PluginSet s;
    plugins_discover(&s, project);
    for (size_t i = 0; i < s.n; i++) {
        PluginEntry *e = &s.v[i];
        if (!e->on || (e->from == PLUGIN_PROJECT) != of_project || (session_only && e->from != PLUGIN_SESSION)) continue;
        for (size_t k = 0; k < e->p.servers->n; k++) {
            JVal *v = e->p.servers->items[k];
            expand_all(e, v);
            if (j_obj_get(v, "command")) {
                JVal *env = j_obj_take(v, "env");
                if (!env || env->t != J_OBJ) { j_free(env); env = j_obj(); }
                j_obj_set(env, "CLAUDE_PLUGIN_ROOT", j_str(e->p.root));
                j_obj_set(env, "CLAUDE_PLUGIN_DATA", j_str(e->data));
                j_obj_set(v, "env", env);
                fs_mkdir_p(e->data);
            }
            char *name = xstrdupf("plugin:%s:%s", e->p.name, e->p.servers->keys[k]);
            j_obj_set(out, name, v);
            e->p.servers->items[k] = j_null();
            free(name);
        }
    }
    plugins_free(&s);
    return out;
}

char *plugins_path(const char *project) {
    PluginSet s;
    Sb out;
    sb_init(&out);
    plugins_discover(&s, project);
    for (size_t i = 0; i < s.n; i++)
        if (s.v[i].on && s.v[i].p.bin && !strchr(s.v[i].p.bin, ':'))
            sb_addf(&out, "%s%s", out.len ? ":" : "", s.v[i].p.bin);
    plugins_free(&s);
    return out.s;
}
