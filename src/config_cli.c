/* fdx - config_cli.c: see config_cli.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "config_cli.h"
#include "agent/model_discovery.h"
#include "auth.h"
#include "config.h"
#include "managed.h"
#include "providers.h"
#include "text.h"
#include "trust.h"
#include "util.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

void config_cli_help(FILE *out) {
    fputs("Usage:\n"
"  fdx config providers               List known providers and whether a key is available\n"
"  fdx config add-provider NAME --api openai|anthropic --base-url URL [--auth none]\n"
"                                     [--key-env VAR | --key-helper CMD] [--model ID] [--local] [--use]\n"
"                                     [--scope user|project|local]\n"
"                                     Define a provider in one step, check it and list its /models\n"
"  fdx config get KEY                 The value in effect and every settings file that sets it\n"
"  fdx config set [--user|--project|--local] KEY VALUE\n"
"                                     Set a value (default --user: ~/.config/fdx/settings.json; --project:\n"
"                                     ./.fdx/settings.json; --local: ./.fdx/settings.local.json).\n"
"                                     Unknown keys and invalid values are refused, nothing is written\n"
"  fdx config unset [--user|--project|--local] KEY\n"
"                                     Remove a value\n"
"  fdx config check                   Check every settings file and the provider they choose\n"
"  fdx config path                    Print the user settings file path\n"
"\n"
"KEY is a name of settings.json; dots lead into it:\n"
"  provider, model, apiKeyHelper, env.NAME ...\n"
"  providers.NAME.FIELD               define or override a provider. FIELD: title, api\n"
"                                     (openai|anthropic|codex), baseUrl, auth (apiKey|optional|\n"
"                                     none|chatgpt-oauth), apiKey, apiKeyEnv, apiKeyHelper,\n"
"                                     authHeader, headers.NAME, model, models, discoverModels,\n"
"                                     modelPricing, promptCache, reasoning, aliases, local, start,\n"
"                                     hidden, disabled\n"
"VALUE is JSON when it parses as a JSON literal (true, 5, [\"a\",\"b\"]), else a string.\n"
"\n"
"Examples:\n"
"  fdx config add-provider gw --api anthropic --base-url http://localhost:4000 --auth none --use\n"
"  fdx config set provider openrouter\n"
"  fdx config set providers.gw.apiKeyEnv '[\"GATEWAY_KEY\"]'\n"
"  fdx config set providers.gw.headers.X-Team blue\n", out);
}

static int usage_error(const char *what) {
    fprintf(stderr, "fdx: %s\n", what);
    return 2;
}

/* ---- files ---- */

static char *here(void) {
    char dir[PATH_MAX];
    return xstrdup(getcwd(dir, sizeof dir) ? dir : ".");
}

static char *scope_path(const char *scope) {
    if (!strcmp(scope, "user")) {
        char *home = fs_home_dir(), *path = path_join(home, ".config/fdx/settings.json");
        free(home);
        return path;
    }
    int local = !strcmp(scope, "local");
    if (!local && strcmp(scope, "project")) return NULL;
    char *dir = here(), main_dir[PATH_MAX];
    char *path = path_join(local ? config_local_root(dir, main_dir, sizeof main_dir) : dir,
                           local ? ".fdx/settings.local.json" : ".fdx/settings.json");
    free(dir);
    return path;
}

/* two blanks a level, as a person writes it */
static void pretty(Sb *out, const JVal *v, int deep) {
    if ((v->t != J_OBJ && v->t != J_ARR) || !v->n) {
        char *s = j_dump(v);
        sb_add(out, s);
        free(s);
        return;
    }
    int obj = v->t == J_OBJ;
    sb_add(out, obj ? "{\n" : "[\n");
    for (size_t i = 0; i < v->n; i++) {
        sb_addf(out, "%*s", 2 * (deep + 1), "");
        if (obj) {
            j_escape_sb(out, v->keys[i], strlen(v->keys[i]));
            sb_add(out, ": ");
        }
        pretty(out, v->items[i], deep + 1);
        sb_add(out, i + 1 < v->n ? ",\n" : "\n");
    }
    sb_addf(out, "%*s%s", 2 * deep, "", obj ? "}" : "]");
}

/* The object of a file; NULL with *why when it is there and is none. */
static JVal *file_object(const char *path, char **why) {
    char *text = NULL;
    size_t n = 0, at = 0;
    *why = NULL;
    if (!fs_exists(path)) return j_obj();
    if (fs_read_file(path, &text, &n) != 0) { *why = xstrdupf("settings %s: it cannot be read", path); return NULL; }
    JVal *root = strspn(text, " \t\r\n") == n ? j_obj() : j_parse_at(text, n, &at);
    if (!root) {
        int line = 1;
        for (size_t i = 0; i < at && i < n; i++) line += text[i] == '\n';
        *why = xstrdupf("settings %s: line %d is no JSON", path, line);
    } else if (root->t != J_OBJ) {
        *why = xstrdupf("settings %s: want an object, { ... }", path);
        j_free(root);
        root = NULL;
    }
    free(text);
    return root;
}

/* ---- keys ---- */

#define PARTS 12
/* Splits at the dots; the name behind env. and headers. is one, dots and all. */
static int split_key(const char *key, char *part[PARTS]) {
    int n = 0;
    for (const char *p = key; n < PARTS; n++) {
        int whole = n && (!strcmp(part[n - 1], "env") || !strcmp(part[n - 1], "headers"));
        size_t len = whole || n == PARTS - 1 ? strlen(p) : strcspn(p, ".");
        part[n] = xstrndup(p, len);
        if (!p[len]) return n + 1;
        p += len + 1;
    }
    return n;
}

static void free_parts(char **part, int n) { while (n-- > 0) free(part[n]); }

static const JVal *look(const JVal *root, char *const *part, int n) {
    for (int i = 0; root && i < n; i++) root = root->t == J_OBJ ? j_obj_get(root, part[i]) : NULL;
    return root;
}

/* val NULL removes it, and the objects that are empty then. */
static void put(JVal *root, char *const *part, int n, JVal *val) {
    if (n == 1) {
        if (val) j_obj_set(root, part[0], val);
        else j_free(j_obj_take(root, part[0]));
        return;
    }
    JVal *child = j_obj_get(root, part[0]);
    if (!child || child->t != J_OBJ) {
        if (!val) return;
        j_obj_set(root, part[0], child = j_obj());
    }
    put(child, part + 1, n - 1, val);
    if (!child->n) j_free(j_obj_take(root, part[0]));
}

static JVal *value_of(const char *text) {
    JVal *v = j_parse(text, strlen(text));
    if (v && (v->t == J_BOOL || v->t == J_NUM || v->t == J_ARR || v->t == J_OBJ)) return v;
    j_free(v);
    return j_str(text);
}

/* One edit, checked before it is written: 0, or -1 with *why. */
static int edit(const char *path, const char *key, const char *value, char **why) {
    char *part[PARTS];
    int n = split_key(key, part), rc = -1;
    *why = NULL;
    if (!*part[0]) *why = xstrdup("empty key");
    else if (!config_key_known(part[0])) *why = xstrdupf("%.200s: unknown field %.60s (see `fdx config help` for keys)", key, part[0]);
    JVal *root = *why ? NULL : file_object(path, why);
    if (root) {
        JVal *val = value && *value ? value_of(value) : NULL;
        /* what is wrong in the file already is for `config check` */
        if (val && !strcmp(part[0], "providers")) {
            JVal *only = j_obj();
            char *copy = j_dump(val);
            put(only, part, n, j_parse(copy, strlen(copy)));
            free(copy);
            char *bad = provider_check(j_obj_get(only, "providers"));
            if (bad) {
                bad[strcspn(bad, "\n")] = 0;
                *why = strstr(bad, " is not valid ") ? xstrdupf("%s (nothing written)", bad)
                     : xstrdupf("%.200s: %s (see `fdx config help` for keys)", key, bad);
            }
            free(bad);
            j_free(only);
        }
        if (*why) j_free(val);
        else {
            put(root, part, n, val);
            Sb out;
            sb_init(&out);
            pretty(&out, root, 0);
            /* a link in the home folder is the person's; one in a project is replaced */
            char real[PATH_MAX], *user = scope_path("user");
            rc = config_write_json(!strcmp(path, user) && realpath(path, real) ? real : path, out.s);
            if (rc) *why = xstrdupf("%s could not be written", path);
            free(user);
            sb_free(&out);
        }
        j_free(root);
    }
    free_parts(part, n);
    return rc;
}

/* ---- the configuration ---- */

Config *config_cli_load(void) {
    Config *c = xcalloc(1, sizeof *c);
    char *dir = here();
    config_load(c, NULL);
    config_load_settings(c, dir, trust_is_trusted(dir) ? PROJECT_TRUSTED : PROJECT_UNTRUSTED);
    free(dir);
    return c;
}

/* Rows with their columns below each other, two blanks between. */
static void table(char *const *cell, size_t rows, size_t cols) {
    for (size_t r = 0; r < rows; r++) {
        for (size_t k = 0; k < cols; k++) {
            const char *s = cell[r * cols + k];
            size_t width = 0, w = (size_t)str_disp_width(s);
            for (size_t i = 0; i < rows; i++) {
                size_t one = (size_t)str_disp_width(cell[i * cols + k]);
                if (one > width) width = one;
            }
            printf("%s%*s", s, k + 1 < cols ? (int)(width - w + 2) : 0, "");
        }
        putchar('\n');
    }
}

static char *readiness(const Config *c, const ProviderDef *d) {
    if (provider_configured(c, d->id)) return xstrdup(d->local ? "local server" : "yes");
    if (d->auth != PROV_AUTH_CHATGPT && !*provider_base(c, d)) return xstrdup("needs baseUrl");
    if (d->auth == PROV_AUTH_CHATGPT || !d->api_key_env || !d->api_key_env->n) return xstrdupf("fdx auth login %s", d->id);
    Sb s;
    sb_init(&s);
    for (size_t i = 0; i < d->api_key_env->n; i++) sb_addf(&s, "%s$%s", i ? "|" : "", d->api_key_env->items[i]->str);
    return s.s;
}

static int providers(void) {
    Config *c = config_cli_load();
    enum { COLS = 6 };
    static const char *const HEAD[COLS] = { "", "PROVIDER", "API", "READY", "DEFAULT MODEL", "TITLE" };
    size_t n = 0, rows = 1;
    const ProviderDef *d;
    while (provider_visible(c, n)) n++;
    char **cell = xcalloc((n + 1) * COLS, sizeof *cell);
    for (int k = 0; k < COLS; k++) cell[k] = xstrdup(HEAD[k]);
    for (size_t i = 0; (d = provider_visible(c, i)); i++, rows++) {
        char **row = cell + rows * COLS;
        row[0] = xstrdup(strcmp(d->id, c->login == LOGIN_NONE ? "anthropic" : c->provider) ? " " : "*");
        row[1] = xstrdup(d->id);
        row[2] = xstrdup(*d->api ? d->api : "-");
        row[3] = readiness(c, d);
        row[4] = xstrdup(*d->model ? d->model : d->discover ? "first of /models" : "-");
        row[5] = xstrdup(d->title);
    }
    table(cell, rows, COLS);
    for (size_t i = 0; i < rows * COLS; i++) free(cell[i]);
    free(cell);
    free(c);
    puts("\nREADY: yes = usable now; otherwise what is missing. Add or override providers under \"providers\" in settings.json\n"
         "(`fdx config help` has examples). /model lists each discovering provider's <baseUrl>/models.");
    return 0;
}

/* A repository's file that sets a thing which it cannot set. */
static void warn_unused(const char *scope, const char *key) {
    if (strcmp(scope, "project")) return;
    char *part[PARTS];
    int n = split_key(key, part);
    static const char *const MAY[] = { "model", "models", "discoverModels", "hidden", "disabled", NULL };
    int unused = !strcmp(part[0], "apiKeyHelper") || !strcmp(part[0], "apiKeyEnv") || !strcmp(part[0], "baseUrl") || !strcmp(part[0], "dialect");
    if (!strcmp(part[0], "providers")) {
        unused = 1;
        for (int i = 0; n > 2 && MAY[i]; i++) if (!strcmp(part[2], MAY[i])) unused = 0;
    }
    if (unused)
        fprintf(stderr, "⚠ %s is not used from there: a repository cannot set it. For yourself: fdx config set %s ...\n", key, key);
    free_parts(part, n);
}

static int add_provider(int argc, char **argv) {
    const char *name = NULL, *api = "", *base = "", *auth = "", *env = "", *helper = "", *model = "", *scope = "user";
    int local = 0, use = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "--local")) local = 1;
        else if (!strcmp(a, "--use")) use = 1;
        else if (a[0] == '-') {
            const struct { const char *is; const char **to; } TAKES[] = {
                { "--api", &api }, { "--base-url", &base }, { "--auth", &auth }, { "--key-env", &env },
                { "--key-helper", &helper }, { "--model", &model }, { "--scope", &scope } };
            for (size_t k = 0; k < sizeof TAKES / sizeof *TAKES; k++) if (!strcmp(a, TAKES[k].is)) *TAKES[k].to = v;
            i++;
        } else if (!name) name = a;
        else return usage_error("config add-provider takes one name");
    }
    if (!name || !*api || !*base)
        return usage_error("config add-provider NAME --api openai|anthropic --base-url URL [--auth none] [--key-env VAR | "
                           "--key-helper CMD] [--model ID] [--local] [--use] [--scope user|project|local]");
    if (strchr(name, '.')) return usage_error("the name of a provider that is added here has no dot in it");
    char *path = scope_path(scope), *why = NULL;
    if (!path) { fprintf(stderr, "fdx: unknown scope \"%s\" (want user, project or local)\n", scope); return 1; }
    JVal *e = j_obj();
    size_t len = strlen(base);
    while (len && base[len - 1] == '/') len--;
    char *addr = xstrndup(base, len);
    j_obj_set(e, "api", j_str(api));
    j_obj_set(e, "baseUrl", j_str(addr));
    free(addr);
    j_obj_set(e, "discoverModels", j_bool(1));
    if (*auth) j_obj_set(e, "auth", j_str(auth));
    if (*env) { JVal *l = j_arr(); j_arr_add(l, j_str(env)); j_obj_set(e, "apiKeyEnv", l); }
    if (*helper) j_obj_set(e, "apiKeyHelper", j_str(helper));
    if (*model) j_obj_set(e, "model", j_str(model));
    if (local) j_obj_set(e, "local", j_bool(1));
    char *text = j_dump(e), *key = xstrdupf("providers.%s", name);
    j_free(e);
    int rc = edit(path, key, text, &why);
    free(text);
    if (!rc) {
        printf("added provider %s to %s\n", name, path);
        warn_unused(scope, key);
        if (use) rc = edit(path, "provider", name, &why);
        if (!rc && use && *model) rc = edit(path, "model", model, &why);
        if (!rc && use) printf("%s is now the active provider\n", name);
    }
    free(key);
    free(path);
    if (rc) {
        fprintf(stderr, "fdx: %s\n", why ? why : "it could not be written");
        free(why);
        return 1;
    }
    /* Ask its /models, so a wrong address or key shows now, not at the first prompt. */
    fflush(stdout);
    Config *c = config_cli_load();
    char **ids = NULL, err[200] = "";
    size_t n = 0;
    if (!provider_def(c, name)) { free(c); return 0; }           /* its file does not count here */
    if (strcmp(c->provider, name)) {
        c->provider_base_url[0] = c->api_key_env[0] = c->dialect[0] = 0;
        provider_canonical(c, name, c->provider, sizeof c->provider);
        snprintf(c->dialect, sizeof c->dialect, "%s", !strcasecmp(api, "anthropic") ? "anthropic" : "openai");
    }
    model_discovery_set_timeout(8);
    if (model_discovery_fetch(c, &ids, &n, err, sizeof err) != 0) printf("! %s\n", err);
    else {
        printf("✓ models: ");
        for (size_t i = 0; i < n && i < 8; i++) printf("%s%s", i ? ", " : "", ids[i]);
        if (n > 8) printf(", … +%zu more", n - 8);
        putchar('\n');
    }
    model_discovery_free(ids, n);
    free(c);
    return 0;
}

/* A copy without the keys that are in it. */
static JVal *redacted(const char *key, const JVal *v) {
    size_t n = strlen(key);
    if (v->t == J_STR && *v->str && ((n >= 6 && !strcasecmp(key + n - 6, "apikey")) || (n >= 7 && !strcasecmp(key + n - 7, "api_key")) ||
                                     (n >= 5 && !strcasecmp(key + n - 5, "token")))) return j_str("*** (set)");
    if (v->t == J_OBJ) {
        JVal *o = j_obj();
        for (size_t i = 0; i < v->n; i++) j_obj_set(o, v->keys[i], redacted(v->keys[i], v->items[i]));
        return o;
    }
    char *s = j_dump(v);
    JVal *c = j_parse(s, strlen(s));
    free(s);
    return c;
}

static char *shown(const char *key, const JVal *v, int lines) {
    JVal *r = redacted(key, v);
    Sb out;
    sb_init(&out);
    if (r->t == J_STR) sb_add(&out, r->str);
    else if (lines) pretty(&out, r, 0);
    else { char *s = j_dump(r); sb_add(&out, s); free(s); }
    j_free(r);
    return out.s ? out.s : xstrdup("");
}

static int get(const char *key) {
    char *part[PARTS], *dir = here();
    int n = split_key(key, part), found = 0;
    SettingsFile files[FDX_SETTINGS_FILES];
    int nf = config_settings_files(dir, files);
    struct { char *path, *value, *line; } hit[FDX_SETTINGS_FILES + 2];
    for (int i = -1; i <= nf; i++) {
        char *why = NULL;
        JVal *own = i < 0 ? provider_built_in() : i < nf ? file_object(files[i].path, &why) : NULL;
        const JVal *root = i == nf ? managed_settings(0)->root : own, *v = look(root, part, n);
        if (why) fprintf(stderr, "fdx: %s\n", why);
        free(why);
        if (v) {
            hit[found].path = xstrdup(i < 0 ? "built-in" : i < nf ? files[i].path : "the managed settings");
            hit[found].value = shown(key, v, 1);
            hit[found++].line = shown(key, v, 0);
        }
        j_free(own);
    }
    if (!found) fprintf(stderr, "%s is not set in any settings file\n", key);
    else printf("%s\n  from %s\n", hit[found - 1].value, hit[found - 1].path);
    for (int i = found - 1; i >= 0; i--) {
        if (i < found - 1) printf("  overrides %s: %s\n", hit[i].path, hit[i].line);
        free(hit[i].path);
        free(hit[i].value);
        free(hit[i].line);
    }
    free_parts(part, n);
    free(dir);
    return found ? 0 : 1;
}

static int check(void) {
    char *dir = here();
    SettingsFile files[FDX_SETTINGS_FILES];
    int nf = config_settings_files(dir, files), read = 0, bad = 0;
    for (int i = 0; i < nf; i++) {
        if (files[i].claude || !fs_exists(files[i].path)) continue;
        read++;
        char *why = NULL;
        JVal *root = file_object(files[i].path, &why);
        char *said = root ? provider_check(j_obj_get(root, "providers")) : NULL;
        Sb unknown;
        sb_init(&unknown);
        for (size_t k = 0; root && k < root->n; k++)
            if (!config_key_known(root->keys[k])) sb_addf(&unknown, "    unknown field %.60s\n", root->keys[k]);
        int wrong = why || said || unknown.len;
        bad += wrong;
        printf("%s %s\n", wrong ? "✗" : "✓", files[i].path);
        if (why) printf("    %s\n", why);
        for (char *p = said; p && *p; ) {
            size_t n = strcspn(p, "\n");
            printf("    %.*s\n", (int)n, p);
            p += n + (p[n] == '\n');
        }
        if (unknown.len) fputs(unknown.s, stdout);
        sb_free(&unknown);
        free(said);
        free(why);
        j_free(root);
    }
    if (!read) puts("No settings files (built-in defaults).");
    if (bad) puts("Correct the file.");
    fflush(stdout);
    Config *c = config_cli_load();
    const ProviderDef *d = provider_def(c, c->provider);
    char *problem = provider_problem(c, c->provider);
    if (problem) printf("! %s\n", problem);
    else printf("✓ provider %s (api %s, %s) ready\n", d->id, *d->api ? d->api : "-", *provider_base(c, d) ? provider_base(c, d) : "-");
    free(problem);
    free(c);
    free(dir);
    return bad ? 1 : 0;
}

int config_user_set(const char *key, const char *value) {
    char *path = scope_path("user"), *why = NULL;
    int rc = edit(path, key, value, &why);
    free(why);
    free(path);
    return rc;
}

int config_cli(int argc, char **argv) {
    const char *verb = argc > 1 ? argv[1] : "help";
    int set = !strcmp(verb, "set"), unset = !strcmp(verb, "unset");
    if (!strcmp(verb, "help")) { config_cli_help(stdout); return 0; }
    if (!strcmp(verb, "path")) { char *p = scope_path("user"); puts(p); free(p); return 0; }
    if (!strcmp(verb, "providers")) return providers();
    if (!strcmp(verb, "add-provider")) return add_provider(argc - 2, argv + 2);
    if (!strcmp(verb, "check")) return check();
    if (!set && !unset && strcmp(verb, "get")) {
        fprintf(stderr, "fdx: config: unknown subcommand \"%s\"\n\n", verb);
        config_cli_help(stderr);
        return 2;
    }
    const char *scope = NULL, *word[3];
    int n = 0;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--user") || !strcmp(a, "--project") || !strcmp(a, "--local")) {
            if (scope && strcmp(scope, a + 2)) return usage_error("give one of --user, --project, --local");
            scope = a + 2;
        } else if (n < 3) word[n++] = a;
    }
    if (!set && !unset) return n == 1 ? get(word[0]) : usage_error("config get KEY");
    if (n != (set ? 2 : 1))
        return usage_error(set ? "config set [--user|--project|--local] KEY VALUE" : "config unset [--user|--project|--local] KEY");
    if (!scope) scope = "user";
    char *path = scope_path(scope), *why = NULL;
    int rc = edit(path, word[0], set ? word[1] : NULL, &why);
    if (rc) fprintf(stderr, "fdx: %s\n", why ? why : "it could not be written");
    else {
        printf("%s %s in %s\n", verb, word[0], path);
        if (set) { fflush(stdout); warn_unused(scope, word[0]); }
    }
    free(why);
    free(path);
    return rc ? 1 : 0;
}
