/* fdx - plugin_panel.c: see plugin_panel.h. What takes time (git) runs in a
 * thread; the lists are read again when it is over. */
#include "plugin_panel.h"
#include "events.h"
#include "input.h"
#include "plugin_store.h"
#include "pluginset.h"
#include "text.h"
#include "ux.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const TAB_NAMES[PANEL_TABS] = { "Discover", "Installed", "Marketplaces", "Errors" };

typedef enum {
    DO_BACK, DO_INSTALL, DO_ENABLE, DO_DISABLE, DO_UPDATE, DO_UNINSTALL, DO_ASK_UNINSTALL, DO_KEEP_DATA, DO_USE, DO_LEAVE,
    DO_MARKET_ADD, DO_MARKET_UPDATE, DO_MARKET_REMOVE, DO_ASK_REMOVE
} Action;

typedef struct { const char *label; Action what; const char *scope; } Option;

/* One line of a list. market and entry: Discover; at: a plugin of the set. */
typedef struct { char *title, *desc, *id; const JVal *entry; int at; } Row;

struct PluginPanel {
    char *project;
    int tab, sel, changed;
    PluginSet set;
    JVal *markets, *catalogs;        /* name -> record, name -> catalog */
    Row *rows;
    size_t n;
    Sb filter;
    /* the details of one row */
    int open, opt;
    char *open_id, *body;            /* body: text that is wrapped */
    char title[200];
    Option options[6];
    int nopt;
    int adding;                      /* the input for a marketplace */
    Editor input;
    /* the command that runs */
    struct { pthread_t th; int on; volatile int done; Action what; char *name, *scope; Sb out; int rc; } job;
    char *note;
    int note_bad;
};

/* ---- the lists ---- */

static void row_add(PluginPanel *pp, const char *id, const char *title, const char *desc, const JVal *entry, int at) {
    if (pp->filter.len && !str_contains_ci(title, pp->filter.s) && !str_contains_ci(desc, pp->filter.s)) return;
    pp->rows = xrealloc(pp->rows, (pp->n + 1) * sizeof *pp->rows);
    pp->rows[pp->n++] = (Row){ .title = utf8_visible(title), .desc = utf8_visible(desc), .id = xstrdup(id), .entry = entry, .at = at };
}

static void rows_clear(PluginPanel *pp) {
    for (size_t i = 0; i < pp->n; i++) {
        free(pp->rows[i].title);
        free(pp->rows[i].desc);
        free(pp->rows[i].id);
    }
    free(pp->rows);
    pp->rows = NULL;
    pp->n = 0;
}

static int installed(const PluginPanel *pp, const char *id) {
    for (size_t i = 0; i < pp->set.n; i++)
        if (pp->set.v[i].from == PLUGIN_INSTALLED && !strcmp(pp->set.v[i].id, id)) return 1;
    return 0;
}

static const char *state_of(const PluginEntry *e) {
    if (e->on) return "enabled";
    if (e->from == PLUGIN_CLAUDE && strcmp(e->why, "disabled")) return "installed in Claude Code, not used";
    return !strcmp(e->why, "disabled") ? "disabled" : "not loaded";
}

static void rows_build(PluginPanel *pp) {
    rows_clear(pp);
    if (pp->tab == PANEL_DISCOVER) {
        for (size_t m = 0; m < pp->catalogs->n; m++) {
            const JVal *all = j_obj_get(pp->catalogs->items[m], "plugins");
            for (size_t i = 0; i < j_arr_len(all); i++) {
                const JVal *e = j_arr_get(all, i);
                const char *name = j_as_str(j_obj_get(e, "name"), "");
                if (!*name) continue;
                char *id = xstrdupf("%s@%s", name, pp->catalogs->keys[m]);
                if (!installed(pp, id)) row_add(pp, id, id, j_as_str(j_obj_get(e, "description"), ""), e, -1);
                free(id);
            }
        }
    } else if (pp->tab == PANEL_MARKETS) {
        row_add(pp, "", "+ Add marketplace", "", NULL, -1);
        for (size_t i = 0; i < pp->markets->n; i++) {
            const char *name = pp->markets->keys[i];
            const JVal *src = j_obj_get(pp->markets->items[i], "source"), *c = j_obj_get(pp->catalogs, name);
            size_t n = j_arr_len(j_obj_get(c, "plugins"));
            const char *where = j_as_str(j_obj_get(src, "repo"), j_as_str(j_obj_get(src, "url"), j_as_str(j_obj_get(src, "path"), "")));
            char *desc = c ? xstrdupf("%s · %zu plugin%s", where, n, n == 1 ? "" : "s") : xstrdupf("%s · cannot be read", where);
            row_add(pp, name, name, desc, NULL, -1);
            free(desc);
        }
    } else {
        for (int off = 0; off < 2; off++)            /* those that are off come last */
            for (size_t i = 0; i < pp->set.n; i++) {
                const PluginEntry *e = &pp->set.v[i];
                int bad = e->p.errors.len || (!e->on && e->why && strcmp(e->why, "disabled") && e->from != PLUGIN_CLAUDE);
                if (e->on == off || (pp->tab == PANEL_ERRORS && !bad)) continue;
                char *desc = pp->tab == PANEL_ERRORS ? xstrdupf("%s", e->p.errors.len ? e->p.errors.s : e->why)
                             : xstrdupf("%s%s%s%s%s", state_of(e), e->scope ? " · " : "", e->scope ? e->scope : "",
                                        e->p.desc ? " · " : "", e->p.desc ? e->p.desc : "");
                row_add(pp, e->id, e->id, desc, NULL, (int)i);
                free(desc);
            }
    }
    if (pp->sel >= (int)pp->n) pp->sel = pp->n ? (int)pp->n - 1 : 0;
}

static void load(PluginPanel *pp) {
    rows_clear(pp);
    plugins_free(&pp->set);
    j_free(pp->markets);
    j_free(pp->catalogs);
    plugins_discover(&pp->set, pp->project);
    pp->markets = store_markets();
    pp->catalogs = j_obj();
    for (size_t i = 0; i < pp->markets->n; i++) {
        Sb why;
        sb_init(&why);
        JVal *c = store_catalog(pp->markets->keys[i], &why);
        if (c) j_obj_set(pp->catalogs, pp->markets->keys[i], c);
        sb_free(&why);
    }
    rows_build(pp);
}

/* ---- details ---- */

static void close_details(PluginPanel *pp) {
    pp->open = pp->nopt = pp->opt = 0;
    free(pp->open_id);
    free(pp->body);
    pp->open_id = pp->body = NULL;
}

static void option(PluginPanel *pp, const char *label, Action what, const char *scope) {
    pp->options[pp->nopt++] = (Option){ label, what, scope };
}

static void open_row(PluginPanel *pp, int at) {
    const Row *r = &pp->rows[at];
    Sb b;
    sb_init(&b);
    close_details(pp);
    pp->open = 1;
    pp->open_id = xstrdup(r->id);
    snprintf(pp->title, sizeof pp->title, "%s", r->title);
    if (pp->tab == PANEL_DISCOVER) {
        const char *market = strrchr(r->id, '@') + 1;
        char *runs = store_describe(market, r->entry), *seen = utf8_visible(j_as_str(j_obj_get(r->entry, "version"), ""));
        if (*r->desc) sb_addf(&b, "%s\n", r->desc);
        if (*seen) sb_addf(&b, "Version: %s\n", seen);
        sb_addf(&b, "\n%s\n\nMake sure you trust a plugin before you install it. Its programs run with your rights, and nobody "
                    "has checked them for you.\n", runs);
        free(seen);
        free(runs);
        option(pp, "Back to the list", DO_BACK, NULL);
        option(pp, "Install for you (user scope)", DO_INSTALL, "user");
        option(pp, "Install for all collaborators on this repository (project scope)", DO_INSTALL, "project");
        option(pp, "Install for you, in this repo only (local scope)", DO_INSTALL, "local");
    } else if (pp->tab == PANEL_MARKETS) {
        sb_addf(&b, "%s\n", r->desc);
        option(pp, "Back to the list", DO_BACK, NULL);
        option(pp, "Update marketplace", DO_MARKET_UPDATE, NULL);
        option(pp, "Remove marketplace", DO_ASK_REMOVE, NULL);
    } else {
        const PluginEntry *e = &pp->set.v[r->at];
        char *runs = plugin_runs(e), *folder = path_tilde(e->p.root ? e->p.root : ""), *desc = utf8_visible(e->p.desc ? e->p.desc : "");
        if (*desc) sb_addf(&b, "%s\n", desc);
        sb_addf(&b, "Version: %s\nStatus: %s%s%s\nFolder: %s\nBrings: %s\n", e->p.version ? e->p.version : "unknown", state_of(e),
                e->on || !strcmp(e->why, "disabled") || e->from == PLUGIN_CLAUDE ? "" : ": ",
                e->on || !strcmp(e->why, "disabled") || e->from == PLUGIN_CLAUDE ? "" : e->why, folder, runs);
        if (e->p.unsupported.len) sb_addf(&b, "Without effect in fdx: %s\n", e->p.unsupported.s);
        if (e->p.errors.len) sb_addf(&b, "\n%s", e->p.errors.s);
        if (e->from == PLUGIN_CLAUDE)
            sb_add(&b, "\nClaude Code installed this plugin. fdx reads it where it is and changes nothing there. A yes holds until "
                       "its files change.\n");
        free(desc);
        free(folder);
        free(runs);
        option(pp, "Back to the list", DO_BACK, NULL);
        int disabled = !e->on && !strcmp(e->why, "disabled");
        if (e->from == PLUGIN_CLAUDE && !disabled) option(pp, e->on ? "Do not use it in fdx" : "Use it in fdx", e->on ? DO_LEAVE : DO_USE, NULL);
        else if (e->on || disabled) option(pp, e->on ? "Disable plugin" : "Enable plugin", e->on ? DO_DISABLE : DO_ENABLE, NULL);
        if (e->from == PLUGIN_INSTALLED) {
            option(pp, "Update now", DO_UPDATE, e->scope);
            option(pp, "Uninstall", DO_ASK_UNINSTALL, e->scope);
        }
    }
    pp->body = b.s;
}

/* ---- commands ---- */

static void *job_main(void *arg) {
    PluginPanel *pp = arg;
    const char *name = pp->job.name, *scope = pp->job.scope, *project = pp->project;
    Sb *out = &pp->job.out;
    int rc = 0;
    switch (pp->job.what) {
        case DO_INSTALL: rc = store_install(name, scope, project, out); break;
        case DO_UPDATE: rc = store_update(name, scope, project, out); break;
        case DO_UNINSTALL: rc = store_uninstall(name, scope, project, 0, out); break;
        case DO_KEEP_DATA: rc = store_uninstall(name, scope, project, 1, out); break;
        case DO_ENABLE: case DO_USE: rc = store_enable(name, scope, project, 1, out); break;
        case DO_DISABLE: case DO_LEAVE: rc = store_enable(name, scope, project, 0, out); break;
        case DO_MARKET_ADD: rc = store_market_add(name, scope, project, out); break;
        case DO_MARKET_UPDATE: rc = store_market_update(name, out); break;
        case DO_MARKET_REMOVE: rc = store_market_remove(name, scope, project, out); break;
        default: break;
    }
    pp->job.rc = rc;
    __atomic_store_n(&pp->job.done, 1, __ATOMIC_SEQ_CST);
    ev_post(EV_SESS_CREATED, 0);             /* the interface looks who is ready */
    return NULL;
}

static void note(PluginPanel *pp, char *text, int bad) {
    free(pp->note);
    pp->note = text;
    pp->note_bad = bad;
}

static void start(PluginPanel *pp, Action what, const char *name, const char *scope) {
    if (pp->job.on) {
        note(pp, xstrdup("Wait for the command that runs."), 1);
        return;
    }
    static const char *const SAYS[] = {
        [DO_INSTALL] = "Installing", [DO_UPDATE] = "Updating", [DO_UNINSTALL] = "Uninstalling", [DO_KEEP_DATA] = "Uninstalling",
        [DO_ENABLE] = "Enabling", [DO_USE] = "Enabling", [DO_DISABLE] = "Disabling", [DO_LEAVE] = "Disabling",
        [DO_MARKET_ADD] = "Adding", [DO_MARKET_UPDATE] = "Updating", [DO_MARKET_REMOVE] = "Removing",
    };
    char *seen = utf8_visible(name);
    note(pp, xstrdupf("%s %s…", SAYS[what], seen), 0);
    free(seen);
    pp->job.what = what;
    pp->job.name = xstrdup(name);
    pp->job.scope = scope ? xstrdup(scope) : NULL;
    pp->job.done = pp->job.rc = 0;
    sb_init(&pp->job.out);
    pp->job.on = 1;
    if (pthread_create(&pp->job.th, NULL, job_main, pp) != 0) {
        job_main(pp);
        pp->job.on = 2;                      /* no thread to wait for */
    }
}

static void job_end(PluginPanel *pp) {
    if (pp->job.on == 1) pthread_join(pp->job.th, NULL);
    pp->job.on = pp->job.done = 0;
    free(pp->job.name);
    free(pp->job.scope);
    pp->job.name = pp->job.scope = NULL;
}

int plugin_panel_poll(PluginPanel *pp) {
    if (!pp || !pp->job.on || !__atomic_load_n(&pp->job.done, __ATOMIC_SEQ_CST)) return 0;
    Action what = pp->job.what;
    int bad = pp->job.rc != 0;
    job_end(pp);
    while (pp->job.out.len && pp->job.out.s[pp->job.out.len - 1] == '\n') pp->job.out.s[--pp->job.out.len] = 0;
    note(pp, pp->job.out.s ? pp->job.out.s : xstrdup(bad ? "It failed." : "Done."), bad);
    memset(&pp->job.out, 0, sizeof pp->job.out);
    if (!bad && what != DO_MARKET_ADD && what != DO_MARKET_UPDATE) pp->changed = 1;
    if (!bad || what != DO_MARKET_ADD) close_details(pp);
    load(pp);
    return 1;
}

static void choose(PluginPanel *pp) {
    Option o = pp->options[pp->opt];
    if (o.what == DO_BACK) {
        close_details(pp);
    } else if (o.what == DO_ASK_UNINSTALL || o.what == DO_ASK_REMOVE) {
        int plugin = o.what == DO_ASK_UNINSTALL;
        pp->nopt = pp->opt = 0;
        free(pp->body);
        pp->body = xstrdup(plugin ? "Uninstall this plugin? Its data folder goes with it unless you keep it."
                                  : "Remove this marketplace? The plugins you installed from it are uninstalled as well.");
        option(pp, "No, keep it", DO_BACK, NULL);
        if (plugin) {
            option(pp, "Yes, uninstall", DO_UNINSTALL, o.scope);
            option(pp, "Yes, uninstall and keep its data", DO_KEEP_DATA, o.scope);
        } else {
            option(pp, "Yes, remove", DO_MARKET_REMOVE, NULL);
        }
    } else {
        start(pp, o.what, pp->open_id, o.scope);
    }
}

/* ---- from outside ---- */

PluginPanel *plugin_panel_new(const char *project) {
    PluginPanel *pp = xcalloc(1, sizeof *pp);
    pp->project = xstrdup(project ? project : "/");
    sb_init(&pp->filter);
    ed_init(&pp->input);
    load(pp);
    return pp;
}

void plugin_panel_free(PluginPanel *pp) {
    if (!pp) return;
    if (pp->job.on) {
        job_end(pp);
        sb_free(&pp->job.out);
    }
    close_details(pp);
    rows_clear(pp);
    plugins_free(&pp->set);
    j_free(pp->markets);
    j_free(pp->catalogs);
    sb_free(&pp->filter);
    ed_free(&pp->input);
    free(pp->note);
    free(pp->project);
    free(pp);
}

static void go(PluginPanel *pp, int tab) {
    close_details(pp);
    pp->adding = 0;
    pp->tab = tab;
    pp->sel = 0;
    sb_clear(&pp->filter);
    rows_build(pp);
}

void plugin_panel_show(PluginPanel *pp, int tab, const char *name) {
    go(pp, tab);
    if (!name || !*name) return;
    for (size_t i = 0; i < pp->n; i++) {
        const char *id = pp->rows[i].id, *at = strrchr(id, '@');
        size_t n = at ? (size_t)(at - id) : strlen(id);
        if (strcmp(id, name) && (strlen(name) != n || strncmp(id, name, n))) continue;
        pp->sel = (int)i;
        open_row(pp, (int)i);
        return;
    }
    char *seen = utf8_visible(name);
    note(pp, xstrdupf(tab == PANEL_DISCOVER ? "Plugin \"%s\" not found in any marketplace, or installed already"
                      : tab == PANEL_MARKETS ? "Marketplace \"%s\" not found" : "Plugin \"%s\" is not installed in this project", seen), 1);
    free(seen);
}

void plugin_panel_do(PluginPanel *pp, const char *what, const char *name) {
    static const struct { const char *word; Action what; int tab; const char *scope; } ALL[] = {
        { "install", DO_INSTALL, PANEL_DISCOVER, "user" }, { "enable", DO_ENABLE, PANEL_INSTALLED, NULL },
        { "disable", DO_DISABLE, PANEL_INSTALLED, NULL }, { "add", DO_MARKET_ADD, PANEL_MARKETS, NULL },
        { "update", DO_MARKET_UPDATE, PANEL_MARKETS, NULL }, { "remove", DO_MARKET_REMOVE, PANEL_MARKETS, NULL },
    };
    if (!strcmp(what, "uninstall")) {
        plugin_panel_show(pp, PANEL_INSTALLED, name);
        for (int i = 0; pp->open && i < pp->nopt; i++)
            if (pp->options[i].what == DO_ASK_UNINSTALL) {
                pp->opt = i;
                choose(pp);
                return;
            }
        return;
    }
    for (size_t i = 0; i < sizeof ALL / sizeof *ALL; i++) {
        if (strcmp(ALL[i].word, what)) continue;
        go(pp, ALL[i].tab);
        if (name && *name) start(pp, ALL[i].what, name, ALL[i].scope);
        else if (ALL[i].what == DO_MARKET_ADD) pp->adding = 1;
    }
}

int plugin_panel_changed(const PluginPanel *pp) { return pp && pp->changed; }

int plugin_panel_key(PluginPanel *pp, const Key *k) {
    int typed = k->code == K_CHAR && k->cp >= ' ';
    if (pp->adding) {
        if (k->code == K_ESC) {
            pp->adding = 0;
            ed_clear(&pp->input);
        } else if (k->code == K_ENTER) {
            char *text = xstrdup(pp->input.buf.s ? pp->input.buf.s : ""), *from = text + strspn(text, " \t\n");
            from[strcspn(from, " \t\n")] = 0;
            if (*from) start(pp, DO_MARKET_ADD, from, NULL);
            free(text);
            pp->adding = 0;
            ed_clear(&pp->input);
        } else if (k->code == K_PASTE) {
            size_t n = 0;
            const char *text = term_paste(&n);
            if (text) ed_insert(&pp->input, text, strcspn(text, "\r\n") < n ? strcspn(text, "\r\n") : n);
        } else {
            ed_key(&pp->input, k->code, k->cp);
        }
        return 0;
    }
    int n = pp->open ? pp->nopt : (int)pp->n, *sel = pp->open ? &pp->opt : &pp->sel;
    if (k->code == K_UP || k->code == K_DOWN) {
        if (n) *sel = (*sel + (k->code == K_DOWN ? 1 : n - 1)) % n;
    } else if (k->code == K_ENTER) {
        if (pp->open) choose(pp);
        else if (pp->n && pp->tab == PANEL_MARKETS && !*pp->rows[pp->sel].id) pp->adding = 1;
        else if (pp->n) open_row(pp, pp->sel);
    } else if (k->code == K_ESC) {
        if (pp->open) close_details(pp);
        else if (pp->filter.len) { sb_clear(&pp->filter); rows_build(pp); }
        else return !pp->job.on;             /* what runs is not left alone */
    } else if (pp->open) {
        ;
    } else if (k->code == K_TAB || k->code == K_RIGHT) {
        go(pp, (pp->tab + 1) % PANEL_TABS);
    } else if (k->code == K_LEFT) {
        go(pp, (pp->tab + PANEL_TABS - 1) % PANEL_TABS);
    } else if (typed && k->cp == ' ' && pp->tab == PANEL_INSTALLED && !pp->filter.len) {
        if (pp->n) {
            const PluginEntry *e = &pp->set.v[pp->rows[pp->sel].at];
            start(pp, e->on ? DO_DISABLE : DO_ENABLE, e->id, NULL);
        }
    } else if (typed && k->cp < 0x7f) {
        sb_addch(&pp->filter, (char)k->cp);
        pp->sel = 0;
        rows_build(pp);
    } else if (k->code == K_BSP && pp->filter.len) {
        pp->filter.s[--pp->filter.len] = 0;
        rows_build(pp);
    }
    return 0;
}

/* ---- drawing ---- */

/* `text` from row y on, at most to row `end`; its lines are wrapped at blanks,
 * long words where the room ends. Says when there is more. */
static int wrap(int x, int y, int end, const char *text, int fg, int attr, int maxw) {
    size_t n = strlen(text), at = 0;
    if (maxw < 8) return y;
    while (at < n) {
        size_t from = at, cut = 0;
        int w = 0, cw = 0;
        while (at < n && text[at] != '\n') {
            size_t next = at;
            utf8_next(text, n, &next, &cw);
            if (w + cw > maxw) break;
            if (text[at] == ' ') cut = at;
            w += cw;
            at = next;
        }
        if (at < n && text[at] != '\n' && cut > from) at = cut;
        if (y == end - 1 && at < n && strspn(text + at, " \n") < n - at) {
            put_text(x, y++, "… more: fdx plugin details, or its files", ux_color(UXC_WARNING), 0, maxw);
            break;
        }
        if (y >= end) break;
        char *line = xstrndup(text + from, at - from);
        put_text(x, y++, line, fg, attr, maxw);
        free(line);
        if (at < n && (text[at] == '\n' || text[at] == ' ')) at++;
    }
    return y;
}

void plugin_panel_draw(const PluginPanel *pp, int y0, int rows) {
    int maxw = term_w() - 4, y = y0, end = y0 + rows, x = 2;
    if (!pp || maxw < 10) return;
    put_text(x, y, "Plugins", ux_color(UXC_PERMISSION), AT_BOLD, maxw);
    x += 9;
    for (int i = 0; i < PANEL_TABS && x < maxw; i++) {
        put_text(x, y, TAB_NAMES[i], i == pp->tab ? ux_color(UXC_ACCENT) : FG_GRAY, i == pp->tab ? AT_BOLD : 0, maxw - x + 2);
        x += (int)strlen(TAB_NAMES[i]) + 2;
    }
    y += 2;
    if (pp->note) {
        int most = end - y > 14 ? end - y - 8 : (end - y) / 2;
        y = wrap(2, y, y + (most > 1 ? most : 1), pp->note, pp->note_bad ? ux_color(UXC_WARNING) : ux_color(UXC_SUCCESS), 0, maxw);
        y++;
    }
    if (pp->adding) {
        put_text(2, y++, "Add marketplace", FG_DEFAULT, AT_BOLD, maxw);
        y = wrap(2, y, end - 3, "Enter owner/repo on GitHub, a git address, or a folder (./path). Its plugins are listed, none is installed.",
                 FG_GRAY, 0, maxw);
        y++;
        char *line = xstrdupf("› %s▏", pp->input.buf.s ? pp->input.buf.s : "");
        put_text(2, y, line, FG_DEFAULT, 0, maxw);
        free(line);
        return;
    }
    if (pp->open) {
        put_text(2, y++, pp->title, FG_DEFAULT, AT_BOLD, maxw);
        y = wrap(2, y, end - pp->nopt - 1, pp->body ? pp->body : "", FG_DEFAULT, 0, maxw) + 1;
        if (y > end - pp->nopt) y = end - pp->nopt;
        for (int i = 0; i < pp->nopt; i++, y++) {
            put_text(2, y, i == pp->opt ? "❯ " : "  ", ux_color(UXC_MENTION), 0, maxw);
            put_text(4, y, pp->options[i].label, i == pp->opt ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, maxw - 2);
        }
        return;
    }
    if (pp->filter.len) {
        char *line = xstrdupf("Filter: %s", pp->filter.s);
        put_text(2, y, line, ux_color(UXC_ACCENT), 0, maxw);
        free(line);
        y += 2;
    }
    if (!pp->n) {
        static const char *const NONE[PANEL_TABS] = {
            "No plugins to install. Add a marketplace on the Marketplaces tab (Tab), or: fdx plugin marketplace add <source>",
            "No plugins are installed.", "", "No errors." };
        wrap(2, y, end, pp->filter.len ? "Nothing matches." : NONE[pp->tab], FG_GRAY, 0, maxw);
        return;
    }
    int room = (end - y) / 2, first = 0;         /* two rows for each */
    if (room < 1) room = 1;
    if (pp->sel >= room) first = pp->sel - room + 1;
    for (int i = first; i < (int)pp->n && i < first + room; i++) {
        put_text(2, y, i == pp->sel ? "❯ " : "  ", ux_color(UXC_MENTION), 0, maxw);
        put_text(4, y++, pp->rows[i].title, i == pp->sel ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, maxw - 2);
        char *desc = xstrndup(pp->rows[i].desc, strcspn(pp->rows[i].desc, "\n"));
        put_text(4, y++, desc, FG_GRAY, 0, maxw - 2);
        free(desc);
    }
}

const char *plugin_panel_hints(const PluginPanel *pp) {
    if (!pp) return "";
    if (pp->job.on) return "working…";
    if (pp->adding) return "enter add · esc cancel";
    if (pp->open) return "↑↓ select · enter confirm · esc back";
    if (pp->tab == PANEL_INSTALLED) return "↑↓ select · space on/off · enter details · tab next · esc close";
    return "↑↓ select · enter details · type to filter · tab next · esc close";
}
