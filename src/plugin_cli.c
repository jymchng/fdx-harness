/* fdx - plugin_cli.c: plugins and marketplaces from the shell. Nothing of a
 * plugin runs here. */
#include "plugin_cli.h"
#include "agents.h"
#include "engine/hooks.h"
#include "plugin_store.h"
#include "pluginset.h"
#include "skills.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *scope(const PluginEntry *e) {
    return e->scope ? e->scope : e->from == PLUGIN_SESSION ? "session" : e->from == PLUGIN_USER ? "user" : "project";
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
    static const struct { const char *title; PluginFrom from, or; } GROUPS[] = {
        { "Installed plugins:", PLUGIN_INSTALLED, PLUGIN_INSTALLED },
        { "Session-only plugins (--plugin-dir):", PLUGIN_SESSION, PLUGIN_SESSION },
        { "Skills-directory plugins (.claude/skills/*):", PLUGIN_USER, PLUGIN_PROJECT },
        { "Plugins of Claude Code (~/.claude/plugins), read only:", PLUGIN_CLAUDE, PLUGIN_CLAUDE },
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
            if (e->from == PLUGIN_CLAUDE) j_obj_set(o, "installedBy", j_str("claude"));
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
    for (size_t g = 0; g < sizeof GROUPS / sizeof *GROUPS; g++) {
        int first = 1;
        for (size_t i = 0; i < s->n; i++) {
            const PluginEntry *e = &s->v[i];
            if (e->from != GROUPS[g].from && e->from != GROUPS[g].or) continue;
            if (first) printf("%s%s\n", shown ? "\n" : "", GROUPS[g].title);
            first = 0;
            shown++;
            char *at = path_tilde(e->p.root ? e->p.root : "");
            printf("\n  %s\n    Version: %s\n    Scope: %s\n    Folder: %s\n    Status: %s%s\n", e->id,
                   e->p.version ? e->p.version : "unknown", scope(e), at, e->on ? "enabled" :
                   !strcmp(e->why, "disabled") ? "disabled" : "not loaded: ", e->on || !strcmp(e->why, "disabled") ? "" : e->why);
            free(at);
            if (e->from == PLUGIN_CLAUDE) {
                char *runs = plugin_runs(e);
                printf("    Brings: %s\n", runs);
                free(runs);
            }
            show_lines("Error", &e->p.errors);
            show_lines("Note", &e->p.warnings);
            if (e->p.unsupported.len) printf("    Without effect in fdx: %s\n", e->p.unsupported.s);
        }
    }
    if (!shown) printf("No plugins. `fdx plugin install <plugin>@<marketplace>` installs one, `fdx --plugin-dir <folder>` loads one for a "
                       "session; see docs/ux/plugins.md.\n");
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
    int rc = plugin_read(&p, *dir ? dir : ".", NULL, NULL);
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

/* ---- marketplaces and installing ---- */

static int markets(int json) {
    JVal *all = store_markets(), *out = j_arr();
    if (!json && !all->n) printf("No marketplaces configured\n");
    else if (!json) printf("Configured marketplaces:\n");
    for (size_t i = 0; i < all->n; i++) {
        const JVal *src = j_obj_get(all->items[i], "source");
        const char *kind = j_as_str(j_obj_get(src, "source"), "?"), *where = NULL;
        static const char *const KEYS[] = { "repo", "url", "path", NULL };
        for (int k = 0; !where && KEYS[k]; k++) where = j_as_str(j_obj_get(src, KEYS[k]), NULL);
        char *seen = utf8_visible(where ? where : "");
        if (json) {
            JVal *o = j_obj();
            j_obj_set(o, "name", j_str(all->keys[i]));
            j_obj_set(o, "source", j_str(kind));
            for (int k = 0; KEYS[k]; k++)
                if (j_obj_get(src, KEYS[k])) j_obj_set(o, KEYS[k], j_str(j_as_str(j_obj_get(src, KEYS[k]), "")));
            if (j_obj_get(src, "ref")) j_obj_set(o, "ref", j_str(j_as_str(j_obj_get(src, "ref"), "")));
            j_obj_set(o, "installLocation", j_str(j_as_str(j_obj_get(all->items[i], "installLocation"), "")));
            j_arr_add(out, o);
        } else {
            printf("\n  %s\n    Source: %s (%s)\n", all->keys[i], kind, seen);
        }
        free(seen);
    }
    if (json) {
        char *text = j_dump(out);
        printf("%s\n", text);
        free(text);
    }
    j_free(out);
    j_free(all);
    return 0;
}

static const char USAGE[] =
    "usage: fdx plugin list [--json]\n"
    "       fdx plugin details <name>\n"
    "       fdx plugin validate <folder> [--strict]\n"
    "       fdx plugin install <plugin>[@<marketplace>] ... [--scope user|project|local]\n"
    "       fdx plugin uninstall <plugin> [--scope SCOPE] [--keep-data]\n"
    "       fdx plugin enable|disable|update <plugin> [--scope SCOPE]\n"
    "       fdx plugin marketplace add <owner/repo | git address | folder> [--scope SCOPE]\n"
    "       fdx plugin marketplace list [--json]\n"
    "       fdx plugin marketplace update [<name>]\n"
    "       fdx plugin marketplace remove <name> [--scope SCOPE]\n";

static int is(const char *word, const char *a, const char *b, const char *c) {
    return !strcmp(word, a) || (b && !strcmp(word, b)) || (c && !strcmp(word, c));
}

int plugin_cli(int argc, char **argv) {
    enum { JSON = 1, STRICT = 2, SCOPE = 4, KEEP = 8 };
    const char *what = argc ? argv[0] : "", *scope_name = NULL, *names[64];
    int first = 1, n = 0, flags = 0, bad = 0;
    int market = is(what, "marketplace", "market", NULL);
    if (market) { what = argc > 1 ? argv[1] : ""; first = 2; }
    for (int i = first; i < argc; i++) {
        if (!strcmp(argv[i], "--json")) flags |= JSON;
        else if (!strcmp(argv[i], "--strict")) flags |= STRICT;
        else if (!strcmp(argv[i], "--keep-data")) flags |= KEEP;
        else if (!strcmp(argv[i], "-y") || !strcmp(argv[i], "--yes")) continue;      /* nothing is asked */
        else if (is(argv[i], "--scope", "-s", NULL) && i + 1 < argc) { scope_name = argv[++i]; flags |= SCOPE; }
        else if (!strncmp(argv[i], "--scope=", 8)) { scope_name = argv[i] + 8; flags |= SCOPE; }
        else if (argv[i][0] != '-' && n < 64) names[n++] = argv[i];
        else bad = 1;
    }
    char cwd[PATH_MAX];
    const char *project = getcwd(cwd, sizeof cwd) ? cwd : "/";
    const char *name = n ? names[0] : NULL;
    Sb out;
    sb_init(&out);
    int rc = 2;                                  /* 2: not a command as it is written */
    if (bad) {
        ;
    } else if (market) {
        if (is(what, "add", NULL, NULL) && n == 1 && !(flags & ~SCOPE)) rc = store_market_add(name, scope_name, project, &out);
        else if (is(what, "list", "ls", NULL) && !n && !(flags & ~JSON)) rc = markets(flags & JSON);
        else if (is(what, "update", NULL, NULL) && n <= 1 && !flags) rc = store_market_update(name, &out);
        else if (is(what, "remove", "rm", NULL) && n == 1 && !(flags & ~SCOPE)) rc = store_market_remove(name, scope_name, project, &out);
    } else if (is(what, "validate", NULL, NULL) && n == 1 && !(flags & ~STRICT)) {
        rc = validate(name, flags & STRICT);
    } else if (is(what, "install", "i", NULL) && n && !(flags & ~SCOPE)) {
        rc = 0;
        for (int i = 0; i < n; i++) rc |= store_install(names[i], scope_name, project, &out);
    } else if (is(what, "uninstall", "remove", "rm") && n == 1 && !(flags & ~(SCOPE | KEEP))) {
        rc = store_uninstall(name, scope_name, project, (flags & KEEP) != 0, &out);
    } else if (is(what, "enable", "disable", NULL) && n == 1 && !(flags & ~SCOPE)) {
        rc = store_enable(name, scope_name, project, !strcmp(what, "enable"), &out);
    } else if (is(what, "update", NULL, NULL) && n == 1 && !(flags & ~SCOPE)) {
        rc = store_update(name, scope_name, project, &out);
    } else if ((is(what, "list", "ls", NULL) && !n && !(flags & ~JSON)) || (is(what, "details", NULL, NULL) && n == 1 && !flags)) {
        PluginSet s;
        plugins_discover(&s, project);
        rc = n ? details(&s, name) : list(&s, flags & JSON);
        plugins_free(&s);
    }
    if (out.len) fputs(out.s, rc ? stderr : stdout);
    if (rc == 2) fputs(USAGE, stderr);
    sb_free(&out);
    return rc;
}
