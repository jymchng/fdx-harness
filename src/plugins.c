/* fdx - plugins.c: see plugins.h. */
#include "plugins.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_FILE (1024 * 1024)       /* a manifest, hooks or server file */
#define MANIFEST ".claude-plugin/plugin.json"

static void paths_add(PluginPaths *l, char *path) {
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = path;
}

static void paths_free(PluginPaths *l) {
    for (size_t i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}

void plugin_free(Plugin *p) {
    free(p->root);
    free(p->name);
    free(p->display);
    free(p->version);
    free(p->desc);
    free(p->bin);
    paths_free(&p->skills);
    paths_free(&p->commands);
    paths_free(&p->agents);
    j_free(p->inline_commands);
    j_free(p->hooks);
    j_free(p->servers);
    sb_free(&p->errors);
    sb_free(&p->warnings);
    sb_free(&p->unsupported);
    memset(p, 0, sizeof *p);
}

int plugin_name_ok(const char *name) {
    if (!name || !*name || !strcmp(name, ".") || !strcmp(name, "..")) return 0;
    for (const unsigned char *c = (const unsigned char *)name; *c; c++) {
        if (*c <= ' ' || *c == 0x7f || strchr("@:/\\", *c)) return 0;
        /* C1 controls, and the marks that turn the direction of writing */
        if (*c == 0xc2 && c[1] < 0xa0) return 0;
        if (*c == 0xd8 && c[1] == 0x9c) return 0;
        if (*c == 0xe2 && c[1] == 0x80 && (c[2] == 0x8e || c[2] == 0x8f || (c[2] >= 0xaa && c[2] <= 0xae)))
            return 0;
        if (*c == 0xe2 && c[1] == 0x81 && c[2] >= 0xa6 && c[2] <= 0xa9) return 0;
    }
    return 1;
}

int plugin_has(const Plugin *p, const char *path) {
    char real[PATH_MAX];
    return realpath(path, real) && path_is_within(p->root, real);
}

/* A line about the plugin. Its own text may be in it: made harmless. */
static void say(Sb *b, const char *what, const char *text, const char *value) {
    char *seen = utf8_visible(value ? value : "");
    sb_addf(b, "%s%s%s%s\n", what, text, value ? ": " : "", seen);
    free(seen);
}

enum { WANT_FILE = 1, WANT_DIR = 2 };

/* The absolute path of a component the manifest names, or NULL with an error. */
static char *component(Plugin *p, const char *key, const char *rel, int want, const char *suffix) {
    int root = !strcmp(key, "skills") && !strcmp(rel, ".");
    const char *why = NULL;
    char *path = NULL;
    if (!root && strncmp(rel, "./", 2)) why = " path must start with ./";
    else if (strchr(rel, '\\')) why = " path escapes plugin directory";
    for (const char *s = rel; s && !why; s = strchr(s, '/'), s = s ? s + 1 : NULL)
        if (!strncmp(s, "..", 2) && (!s[2] || s[2] == '/')) why = " path escapes plugin directory";
    if (!why) {
        path = path_join(p->root, root ? "" : rel + 2);
        struct stat st;
        if (stat(path, &st)) why = " path not found";
        else if (!plugin_has(p, path)) why = " path escapes plugin directory";
        else if (S_ISDIR(st.st_mode) ? !(want & WANT_DIR) : !S_ISREG(st.st_mode) || !(want & WANT_FILE))
            why = want == WANT_DIR ? " must be a folder" : " must be a file";
        else if (S_ISREG(st.st_mode) && suffix && !str_ends_with(rel, suffix)) why = " has the wrong ending";
    }
    if (!why) return path;
    say(&p->errors, key, why, rel);
    free(path);
    return NULL;
}

/* One path or an array of them. 0: the value has another type. */
static int component_list(Plugin *p, PluginPaths *out, const char *key, const JVal *v, int want,
                          const char *suffix) {
    size_t n = v->t == J_ARR ? v->n : 1;
    for (size_t i = 0; i < n; i++)
        if ((v->t == J_ARR ? v->items[i] : v)->t != J_STR) return 0;
    for (size_t i = 0; i < n; i++) {
        char *path = component(p, key, v->t == J_ARR ? v->items[i]->str : v->str, want, suffix);
        if (path) paths_add(out, path);
    }
    return 1;
}

/* a folder or file at its usual place, or NULL */
static char *usual(const Plugin *p, const char *rel, int dir) {
    char *path = path_join(p->root, rel);
    if (fs_exists(path) && fs_is_dir(path) == dir && plugin_has(p, path)) return path;
    free(path);
    return NULL;
}

/* An object from a file of the plugin, or NULL with an error. */
static JVal *read_object(Plugin *p, const char *path, const char *shown) {
    char *data = NULL;
    size_t len = 0;
    struct stat st;
    JVal *v = NULL;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) say(&p->errors, "not a file", "", shown);
    else if (st.st_size > MAX_FILE) say(&p->errors, "larger than 1 MB", "", shown);
    else if (fs_read_file(path, &data, &len)) say(&p->errors, "cannot be read", "", shown);
    else if (!(v = j_parse(data, len)) || v->t != J_OBJ) {
        say(&p->errors, "not a JSON object", "", shown);
        j_free(v);
        v = NULL;
    }
    free(data);
    return v;
}

static void unsupported(Plugin *p, const char *what) {
    sb_addf(&p->unsupported, "%s%s", p->unsupported.len ? ", " : "", what);
}

static void hooks_file(Plugin *p, const char *path, const char *shown) {
    JVal *file = read_object(p, path, shown);
    if (!file) return;
    int mod = j_obj_get(file, "modules") != NULL;
    if (mod) unsupported(p, "mods");
    JVal *events = j_obj_take(file, "hooks");
    if (events && events->t == J_OBJ) {
        j_arr_add(p->hooks, events);
    } else {
        j_free(events);
        if (!mod) say(&p->errors, "no \"hooks\" object in", "", shown);
    }
    j_free(file);
}

/* a later server replaces one of the same name */
static void servers_add(Plugin *p, JVal *map) {
    for (size_t i = 0; i < map->n; i++) {
        if (map->items[i]->t != J_OBJ) {
            say(&p->errors, "MCP server is not an object", "", map->keys[i]);
            continue;
        }
        j_obj_set(p->servers, map->keys[i], map->items[i]);
        map->items[i] = j_null();
    }
    j_free(map);
}

static void servers_file(Plugin *p, const char *path, const char *shown) {
    JVal *file = read_object(p, path, shown);
    if (!file) return;
    JVal *inner = j_obj_take(file, "mcpServers");   /* the wrapper may be absent */
    if (!inner) {
        servers_add(p, file);
        return;
    }
    j_free(file);
    if (inner->t == J_OBJ) {
        servers_add(p, inner);
        return;
    }
    say(&p->errors, "\"mcpServers\" is not an object in", "", shown);
    j_free(inner);
}

static JVal *copy_of(const JVal *v) {
    char *text = j_dump(v);
    JVal *copy = text ? j_parse(text, strlen(text)) : NULL;
    free(text);
    return copy;
}

/* "hooks" and "mcpServers": a file, an object, or an array of both */
static int mixed(Plugin *p, const JVal *v, int hooks) {
    const char *key = hooks ? "hooks" : "mcpServers";
    size_t n = v->t == J_ARR ? v->n : 1;
    for (size_t i = 0; i < n; i++) {
        JType t = (v->t == J_ARR ? v->items[i] : v)->t;
        if (t != J_STR && t != J_OBJ) return 0;
    }
    for (size_t i = 0; i < n; i++) {
        const JVal *one = v->t == J_ARR ? v->items[i] : v;
        if (one->t == J_OBJ) {
            JVal *copy = copy_of(one);
            if (copy && hooks) j_arr_add(p->hooks, copy);
            else if (copy) servers_add(p, copy);
            continue;
        }
        if (!hooks && (str_ends_with(one->str, ".mcpb") || str_ends_with(one->str, ".dxt"))) {
            unsupported(p, "MCP bundles");
            continue;
        }
        char *path = component(p, key, one->str, WANT_FILE, ".json");
        if (path && hooks) hooks_file(p, path, one->str);
        else if (path) servers_file(p, path, one->str);
        free(path);
    }
    return 1;
}

static int command_map(Plugin *p, const JVal *map) {
    for (size_t i = 0; i < map->n; i++) {
        const JVal *c = map->items[i];
        const JVal *source = c->t == J_OBJ ? j_obj_get(c, "source") : NULL;
        const JVal *content = c->t == J_OBJ ? j_obj_get(c, "content") : NULL;
        if (!source == !content || (source ? source : content)->t != J_STR) {
            say(&p->errors, "a command needs either \"source\" or \"content\"", "", map->keys[i]);
            return 0;
        }
    }
    for (size_t i = 0; i < map->n; i++) {
        JVal *copy = copy_of(map->items[i]);
        if (!copy) continue;
        const char *source = j_as_str(j_obj_get(copy, "source"), NULL);
        if (source) {
            char *path = component(p, "commands", source, WANT_FILE, ".md");
            if (!path) {
                j_free(copy);
                continue;
            }
            j_obj_set(copy, "source", j_str(path));
            free(path);
        }
        j_obj_set(p->inline_commands, map->keys[i], copy);
    }
    return 1;
}

static const struct { const char *key; JType type; } FIELDS[] = {
    { "$schema", J_STR }, { "name", J_STR }, { "displayName", J_STR }, { "version", J_STR },
    { "description", J_STR }, { "author", J_OBJ }, { "homepage", J_STR }, { "repository", J_STR },
    { "license", J_STR }, { "keywords", J_ARR }, { "defaultEnabled", J_BOOL }, { "metadata", J_OBJ },
    { "engines", J_OBJ }, { "network", J_OBJ }, { "experimental", J_OBJ }, { "userConfig", J_OBJ },
    { "dependencies", J_ARR }, { "channels", J_ARR },
    /* J_NULL: more than one type, looked at where it is used */
    { "skills", J_NULL }, { "commands", J_NULL }, { "agents", J_NULL }, { "hooks", J_NULL },
    { "mcpServers", J_NULL }, { "lspServers", J_NULL }, { "outputStyles", J_NULL },
    { "workflows", J_NULL }, { "types", J_NULL }, { "icon", J_NULL }, { "documentationUrl", J_NULL },
    { "supportUrl", J_NULL }, { "privacyPolicyUrl", J_NULL }, { "termsOfServiceUrl", J_NULL },
};

/* 0: a field has a type that keeps the plugin from loading */
static int check_fields(Plugin *p, const JVal *m) {
    int ok = 1;
    for (size_t i = 0; i < m->n; i++) {
        size_t f = 0, n = sizeof FIELDS / sizeof FIELDS[0];
        while (f < n && strcmp(FIELDS[f].key, m->keys[i])) f++;
        if (f == n) say(&p->warnings, "unknown field", "", m->keys[i]);
        else if (FIELDS[f].type != J_NULL && FIELDS[f].type != m->items[i]->t) {
            say(&p->errors, "wrong type of field", "", m->keys[i]);
            ok = 0;
        }
    }
    return ok;
}

/* what the plugin brings that fdx has no use for: a key or its usual place */
static void find_unsupported(Plugin *p, const JVal *m) {
    static const struct { const char *key, *place; int experimental; } PARTS[] = {
        { "lspServers", ".lsp.json", 0 }, { "outputStyles", "output-styles", 0 },
        { "workflows", "workflows", 0 }, { "channels", NULL, 0 }, { "userConfig", NULL, 0 },
        { "dependencies", NULL, 0 }, { "themes", "themes", 1 },
        { "monitors", "monitors/monitors.json", 1 },
    };
    const JVal *more = j_obj_get(m, "experimental");
    for (size_t i = 0; i < sizeof PARTS / sizeof PARTS[0]; i++) {
        char *place = PARTS[i].place ? path_join(p->root, PARTS[i].place) : NULL;
        if (j_obj_get(m, PARTS[i].key) || (PARTS[i].experimental && more && j_obj_get(more, PARTS[i].key)) ||
            (place && fs_exists(place)))
            unsupported(p, PARTS[i].key);
        free(place);
    }
}

static char *text_field(const JVal *m, const char *key) {
    const char *s = j_as_str(j_obj_get(m, key), NULL);
    return s && *s ? utf8_visible(s) : NULL;
}

/* 0: a component field has a type that keeps the plugin from loading */
static int read_components(Plugin *p, const JVal *m) {
    const JVal *skills = j_obj_get(m, "skills"), *commands = j_obj_get(m, "commands");
    const JVal *agents = j_obj_get(m, "agents"), *hooks = j_obj_get(m, "hooks");
    const JVal *servers = j_obj_get(m, "mcpServers");
    int ok = 1;
    char *at = usual(p, "skills", 1);
    if (at) {
        paths_add(&p->skills, at);
    } else if (!skills && (at = usual(p, "SKILL.md", 0))) {   /* the whole plugin is one skill */
        free(at);
        paths_add(&p->skills, xstrdup(p->root));
    }
    if (skills && !component_list(p, &p->skills, "skills", skills, WANT_DIR, NULL)) ok = 0;

    if (!commands) {
        if ((at = usual(p, "commands", 1))) paths_add(&p->commands, at);
    } else if (commands->t == J_OBJ) {
        if (!command_map(p, commands)) ok = 0;
    } else if (!component_list(p, &p->commands, "commands", commands, WANT_FILE | WANT_DIR, ".md")) {
        ok = 0;
    }
    if (!agents) {
        if ((at = usual(p, "agents", 1))) paths_add(&p->agents, at);
    } else if (!component_list(p, &p->agents, "agents", agents, WANT_FILE, ".md")) {
        ok = 0;
    }

    if ((at = usual(p, "hooks/hooks.json", 0))) hooks_file(p, at, "hooks/hooks.json");
    free(at);
    if (hooks && !mixed(p, hooks, 1)) ok = 0;
    if ((at = usual(p, ".mcp.json", 0))) servers_file(p, at, ".mcp.json");
    free(at);
    if (servers && !mixed(p, servers, 0)) ok = 0;
    if (!ok) say(&p->errors, "a component field has the wrong type", "", NULL);
    p->bin = usual(p, "bin", 1);
    return ok;
}

/* what a marketplace adds to a plugin that has a manifest of its own */
static int read_entry(Plugin *p, const JVal *entry) {
    static const char *const PARTS[] = { "commands", "agents", "skills", "hooks", "outputStyles", "themes", NULL };
    int any = 0, ok = 1;
    for (int i = 0; PARTS[i]; i++) any |= j_obj_get(entry, PARTS[i]) != NULL;
    if (!any) return 1;
    if (!j_as_bool(j_obj_get(entry, "strict"), 1)) {
        say(&p->errors, "conflicting manifests: both plugin.json and the marketplace name components", "", NULL);
        return 0;
    }
    const JVal *skills = j_obj_get(entry, "skills"), *commands = j_obj_get(entry, "commands");
    const JVal *agents = j_obj_get(entry, "agents"), *hooks = j_obj_get(entry, "hooks");
    if (skills) ok &= component_list(p, &p->skills, "skills", skills, WANT_DIR, NULL);
    if (agents) ok &= component_list(p, &p->agents, "agents", agents, WANT_FILE, ".md");
    if (commands) ok &= commands->t == J_OBJ ? command_map(p, commands)
                      : component_list(p, &p->commands, "commands", commands, WANT_FILE | WANT_DIR, ".md");
    if (hooks && hooks->t == J_OBJ) {               /* they replace those of the same event */
        for (size_t i = 0; i < hooks->n; i++)
            for (size_t k = 0; k < p->hooks->n; k++) j_free(j_obj_take(p->hooks->items[k], hooks->keys[i]));
        JVal *copy = copy_of(hooks);
        if (copy) j_arr_add(p->hooks, copy);
    } else if (hooks) {
        say(&p->errors, "\"hooks\" of a marketplace entry must be an object", "", NULL);
    }
    if (!ok) say(&p->errors, "a component field of the marketplace has the wrong type", "", NULL);
    return ok;
}

/* the entry as the manifest: without what is only about the marketplace */
static JVal *entry_manifest(const JVal *entry) {
    static const char *const OWN[] = { "source", "category", "tags", "strict", "relevance", "headers", "headersHelper", NULL };
    JVal *m = entry ? copy_of(entry) : NULL;
    if (!m) return j_obj();
    for (int i = 0; OWN[i]; i++) j_free(j_obj_take(m, OWN[i]));
    return m;
}

int plugin_read(Plugin *p, const char *dir, const char *name, const JVal *entry) {
    memset(p, 0, sizeof *p);
    sb_init(&p->errors);
    sb_init(&p->warnings);
    sb_init(&p->unsupported);
    p->default_enabled = 1;
    p->inline_commands = j_obj();
    p->hooks = j_arr();
    p->servers = j_obj();
    char real[PATH_MAX];
    if (!realpath(dir, real) || !fs_is_dir(real)) {
        say(&p->errors, "no such folder", "", dir);
        return -1;
    }
    p->root = xstrdup(real);

    JVal *m = NULL;
    char *file = path_join(p->root, MANIFEST);
    int ok = 1, own_manifest = fs_exists(file);
    if (own_manifest) {
        if (!plugin_has(p, file)) say(&p->errors, "manifest path escapes plugin directory", "", MANIFEST);
        else m = read_object(p, file, MANIFEST);
        ok = m && check_fields(p, m);
    }
    free(file);
    if (!own_manifest) {
        m = entry_manifest(entry);
        ok = check_fields(p, m);
    } else if (!m) {
        m = j_obj();
    }
    const char *own = j_as_str(j_obj_get(m, "name"), NULL);
    p->name = xstrdup(own ? own : name ? name : path_base(p->root));
    if (!plugin_name_ok(p->name)) {
        say(&p->errors, "not a name for a plugin", "", p->name);
        ok = 0;
    }
    p->display = text_field(m, "displayName");
    p->version = text_field(m, "version");
    p->desc = text_field(m, "description");
    p->default_enabled = j_as_bool(j_obj_get(entry, "defaultEnabled"), j_as_bool(j_obj_get(m, "defaultEnabled"), 1));
    if (ok) {
        ok = read_components(p, m);
        if (ok && own_manifest && entry) ok = read_entry(p, entry);
        find_unsupported(p, m);
    }
    j_free(m);
    return ok ? 0 : -1;
}
