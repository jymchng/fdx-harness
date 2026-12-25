/* fdx - plugin_cli.c: plugins looked at from the shell. Nothing of a plugin
 * runs here. */
#include "plugin_cli.h"
#include "agents.h"
#include "engine/hooks.h"
#include "pluginset.h"
#include "skills.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *scope(const PluginEntry *e) {
    return e->from == PLUGIN_SESSION ? "session" : e->from == PLUGIN_USER ? "user" : "project";
}

/* one text per line into an array */
static JVal *lines(const Sb *b) {
    JVal *out = j_arr();
    for (const char *p = b->len ? b->s : ""; *p;) {
        size_t n = strcspn(p, "\n");
        char *line = xstrndup(p, n);
        j_arr_add(out, j_str(line));
        free(line);
        p += n + (p[n] != 0);
    }
    return out;
}

static void show_lines(const char *what, const Sb *b) {
    for (const char *p = b->len ? b->s : ""; *p;) {
        size_t n = strcspn(p, "\n");
        printf("    %s: %.*s\n", what, (int)n, p);
        p += n + (p[n] != 0);
    }
}

static int list(const PluginSet *s, int json) {
    static const struct { const char *title; int session; } GROUPS[] = {
        { "Session-only plugins (--plugin-dir):", 1 }, { "Skills-directory plugins (.claude/skills/*):", 0 },
    };
    if (json) {
        JVal *all = j_arr();
        for (size_t i = 0; i < s->n; i++) {
            const PluginEntry *e = &s->v[i];
            JVal *o = j_obj();
            j_obj_set(o, "id", j_str(e->id));
            j_obj_set(o, "version", j_str(e->p.version ? e->p.version : "unknown"));
            j_obj_set(o, "scope", j_str(scope(e)));
            j_obj_set(o, "enabled", j_bool(e->on));
            j_obj_set(o, "installPath", j_str(e->p.root ? e->p.root : ""));
            if (e->why && strcmp(e->why, "disabled")) j_obj_set(o, "reason", j_str(e->why));
            if (e->p.errors.len) j_obj_set(o, "errors", lines(&e->p.errors));
            if (e->p.warnings.len) j_obj_set(o, "notes", lines(&e->p.warnings));
            if (e->p.unsupported.len) j_obj_set(o, "unsupported", j_str(e->p.unsupported.s));
            j_arr_add(all, o);
        }
        char *text = j_dump(all);
        printf("%s\n", text);
        free(text);
        j_free(all);
        return 0;
    }
    int shown = 0;
    for (size_t g = 0; g < 2; g++) {
        int first = 1;
        for (size_t i = 0; i < s->n; i++) {
            const PluginEntry *e = &s->v[i];
            if ((e->from == PLUGIN_SESSION) != GROUPS[g].session) continue;
            if (first) printf("%s%s\n", shown ? "\n" : "", GROUPS[g].title);
            first = 0;
            shown++;
            char *at = path_tilde(e->p.root ? e->p.root : "");
            printf("\n  %s\n    Version: %s\n    Scope: %s\n    Folder: %s\n    Status: %s%s\n", e->id,
                   e->p.version ? e->p.version : "unknown", scope(e), at, e->on ? "enabled" :
                   !strcmp(e->why, "disabled") ? "disabled" : "not loaded: ", e->on || !strcmp(e->why, "disabled") ? "" : e->why);
            free(at);
            show_lines("Error", &e->p.errors);
            show_lines("Note", &e->p.warnings);
            if (e->p.unsupported.len) printf("    Without effect in fdx: %s\n", e->p.unsupported.s);
        }
    }
    if (!shown) printf("No plugins. `fdx --plugin-dir <folder>` loads one for a session; see docs/ux/plugins.md.\n");
    return 0;
}

static void inventory(const char *title, const Sb *names, int n) {
    printf("  %s (%d)%s%s\n", title, n, n ? "  " : "", n ? names->s : "");
}

static int details(const PluginSet *s, const char *name) {
    const PluginEntry *e = NULL;
    for (size_t i = 0; i < s->n; i++) {
        const PluginEntry *k = &s->v[i];
        int same = !strcmp(k->id, name) || (k->p.name && !strcmp(k->p.name, name));
        if (same && (!e || (!e->on && k->on))) e = k;
    }
    if (!e) {
        fprintf(stderr, "Plugin \"%s\" not found. Run `fdx plugin list` to see the plugins, or pass --plugin-dir <path> "
                        "to load one from disk.\n", name);
        return 1;
    }
    char *at = path_tilde(e->p.root ? e->p.root : "");
    printf("%s %s\n", e->p.display ? e->p.display : e->p.name ? e->p.name : name, e->p.version ? e->p.version : "");
    if (e->p.desc) printf("  %s\n", e->p.desc);
    printf("  Source: %s\n  Folder: %s\n", e->id, at);
    free(at);
    if (!e->on) printf("  Not loaded: %s\n", e->why);
    printf("\nComponent inventory\n");
    Sb b;
    sb_init(&b);
    SkillSet skills;
    skills_init(&skills);
    skills_of_plugin(&skills, e);
    for (size_t i = 0; i < skills.n; i++) sb_addf(&b, "%s%s", i ? ", " : "", skills.v[i].name);
    inventory("Skills and commands", &b, (int)skills.n);
    skills_free(&skills);
    sb_clear(&b);
    AgentSet agents;
    agents_of_plugin(&agents, e);
    for (size_t i = 0; i < agents.n; i++) sb_addf(&b, "%s%s", i ? ", " : "", agents.v[i].name);
    inventory("Agents", &b, (int)agents.n);
    agents_free(&agents);
    sb_clear(&b);
    HookSet *hooks = xcalloc(1, sizeof *hooks);
    hooks_init(hooks);
    for (size_t i = 0; i < e->p.hooks->n; i++)
        hooks_parse_plugin(hooks, e->p.hooks->items[i], e->p.name, e->p.root, e->data);
    inventory("Hooks", &b, 0 + (int)hooks->n);
    for (size_t i = 0; i < hooks->n; i++) {
        char *what = hooks_text(hooks->h[i]), *seen = utf8_visible(what);
        printf("    %s: %s\n", hook_event_name(hooks->h[i]->event), seen);
        free(what);
        free(seen);
    }
    free(hooks);
    inventory("MCP servers", &b, (int)e->p.servers->n);
    for (size_t i = 0; i < e->p.servers->n; i++) {
        const JVal *v = e->p.servers->items[i];
        sb_clear(&b);
        sb_addf(&b, "%s: %s", e->p.servers->keys[i], j_as_str(j_obj_get(v, "command"), j_as_str(j_obj_get(v, "url"), "")));
        const JVal *args = j_obj_get(v, "args");
        for (size_t k = 0; args && k < j_arr_len(args); k++) sb_addf(&b, " %s", j_as_str(j_arr_get(args, k), ""));
        char *seen = utf8_visible(b.s);
        printf("    %s\n", seen);
        free(seen);
    }
    size_t n = 0;
    char **bin = e->p.bin ? fs_list_dir(e->p.bin, &n) : NULL;
    sb_clear(&b);
    for (size_t i = 0; i < n; i++) {
        char *seen = utf8_visible(bin[i]);
        sb_addf(&b, "%s%s", i ? ", " : "", seen);
        free(seen);
    }
    inventory("Programs in bin/", &b, (int)n);
    if (bin) fs_free_list(bin, n);
    sb_free(&b);
    if (e->p.unsupported.len) printf("  Without effect in fdx: %s\n", e->p.unsupported.s);
    show_lines("Error", &e->p.errors);
    show_lines("Note", &e->p.warnings);
    return 0;
}

static int validate(const char *path, int strict) {
    Plugin p;
    size_t len = strlen(path);
    static const char END[] = ".claude-plugin/plugin.json";
    char *dir = len > sizeof END - 1 && str_ends_with(path, END) ? xstrndup(path, len - (sizeof END - 1)) : xstrdup(path);
    int rc = plugin_read(&p, *dir ? dir : ".", NULL);
    free(dir);
    int kebab = 1;
    for (const char *c = p.name ? p.name : ""; *c; c++) kebab &= islower((unsigned char)*c) || isdigit((unsigned char)*c) || *c == '-';
    if (p.root && !kebab) sb_addf(&p.warnings, "the name is not kebab-case: %s\n", p.name);
    if (p.root && !p.version) sb_add(&p.warnings, "no \"version\"\n");
    if (p.root && !p.desc) sb_add(&p.warnings, "no \"description\"\n");
    if (p.unsupported.len) sb_addf(&p.warnings, "without effect in fdx: %s\n", p.unsupported.s);
    show_lines("Error", &p.errors);
    show_lines("Warning", &p.warnings);
    int bad = rc != 0 || p.errors.len || (strict && p.warnings.len);
    printf("%s\n", bad ? "Validation failed" : p.warnings.len ? "Validation passed with warnings" : "Validation passed");
    plugin_free(&p);
    return bad;
}

int plugin_cli(int argc, char **argv) {
    const char *what = argc ? argv[0] : "", *name = NULL;
    int json = 0, strict = 0, bad = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--json")) json = 1;
        else if (!strcmp(argv[i], "--strict")) strict = 1;
        else if (!name && argv[i][0] != '-') name = argv[i];
        else bad = 1;
    }
    if (!bad && !strcmp(what, "validate") && name && !json) return validate(name, strict);
    int all = !strcmp(what, "list") && !name && !strict, one = !strcmp(what, "details") && name && !json && !strict;
    if (bad || (!all && !one)) {
        fprintf(stderr, "usage: fdx plugin list [--json]\n       fdx plugin details <name>\n"
                        "       fdx plugin validate <folder> [--strict]\n");
        return 2;
    }
    char cwd[PATH_MAX];
    PluginSet s;
    plugins_discover(&s, getcwd(cwd, sizeof cwd) ? cwd : NULL);
    int rc = all ? list(&s, json) : details(&s, name);
    plugins_free(&s);
    return rc;
}
