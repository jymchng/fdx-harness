/* fdx - pluginset.c: see pluginset.h. */
#include "pluginset.h"
#include "config.h"
#include "engine/hooks.h"
#include "runopts.h"
#include "trust.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MANIFEST ".claude-plugin/plugin.json"

static int has(const char *dir, const char *rel) {
    char *path = path_join(dir, rel);
    int found = fs_exists(path);
    free(path);
    return found;
}

/* ~/.config/fdx/plugins/data/<id>, with '-' for what is not a plain letter */
static char *data_folder(const char *id) {
    char *home = fs_home_dir(), *plain = xstrdup(id);
    for (char *c = plain; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-') *c = '-';
    char *path = xstrdupf("%s/.config/fdx/plugins/data/%s", home, plain);
    free(home);
    free(plain);
    return path;
}

static void add(PluginSet *s, const char *dir, PluginFrom from, const JVal *enabled) {
    PluginEntry e = { .from = from };
    int ok = plugin_read(&e.p, dir, NULL) == 0;
    for (size_t i = 0; e.p.root && i < s->n; i++)      /* the same folder a second time */
        if (s->v[i].p.root && !strcmp(s->v[i].p.root, e.p.root)) {
            plugin_free(&e.p);
            return;
        }
    const char *name = e.p.name ? e.p.name : path_base(dir);
    char *shown = utf8_visible(name);
    e.id = xstrdupf("%s@%s", shown, from == PLUGIN_SESSION ? "inline" : "skills-dir");
    free(shown);
    e.data = data_folder(e.id);
    const JVal *said = j_obj_get(enabled, e.id);
    if (!ok) {
        e.why = xstrdupf("%.*s", (int)strcspn(e.p.errors.s, "\n"), e.p.errors.s);
    } else if (!j_as_bool(said, e.p.default_enabled)) {
        e.why = xstrdup("disabled");
    } else {
        for (size_t i = 0; i < s->n && !e.why; i++)
            if (s->v[i].on && !strcmp(s->v[i].p.name, name))
                e.why = xstrdupf("the name \"%s\" is taken by %s", name, s->v[i].id);
        e.on = !e.why;
    }
    s->v = xrealloc(s->v, (s->n + 1) * sizeof *s->v);
    s->v[s->n++] = e;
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
            if (s) add(s, at, from, enabled);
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
        add(s, dir, PLUGIN_SESSION, enabled);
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

void plugins_discover(PluginSet *s, const char *project) {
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
        if (e->from == PLUGIN_SESSION || !e->p.skills.n || strcmp(e->p.skills.v[0], e->p.root)) continue;
        free(e->p.skills.v[0]);
        memmove(e->p.skills.v, e->p.skills.v + 1, --e->p.skills.n * sizeof *e->p.skills.v);
    }
    free(home);
    j_free(enabled);
}

void plugins_free(PluginSet *s) {
    for (size_t i = 0; i < s->n; i++) {
        plugin_free(&s->v[i].p);
        free(s->v[i].id);
        free(s->v[i].data);
        free(s->v[i].why);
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
    PluginSet s;
    plugins_discover(&s, project);
    for (size_t i = 0; i < s.n; i++)
        for (size_t k = 0; s.v[i].on && k < s.v[i].p.hooks->n; k++)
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
