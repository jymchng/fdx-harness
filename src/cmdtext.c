/* fdx - cmdtext.c: see cmdtext.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "cmdtext.h"
#include "agent/effort.h"
#include "agent/provider_registry.h"
#include "auth.h"
#include "contextview.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- /model ---- */

/* Fill a Config copy with the provider/model choice. While the provider stays
 * the same its base URL, dialect and key variable are kept: it may be a
 * gateway, and its key must not be sent to the provider's public endpoint.
 * Another provider brings its own, from its "providers" definition or the
 * catalog. */
void cmdtext_model_config(Config *c, const char *prov, const char *model) {
    char p[sizeof c->provider], m[sizeof c->default_model];
    snprintf(p, sizeof p, "%s", prov);
    snprintf(m, sizeof m, "%s", model);
    if (strcmp(c->provider, p) != 0 || !c->provider_base_url[0]) {
        const CustomProvider *cp = config_provider_find(c, p);
        const ProviderModel *pm = provider_catalog_match(p, m);
        if (pm && strcmp(pm->provider, p) != 0) pm = NULL;
        const char *own = provider_env_base(p);
        const char *base = cp && cp->base_url[0] ? cp->base_url : own ? own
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
}

void cmdtext_model_split(const Config *c, const char *spec, char *prov, size_t pn, const char **model) {
    const ProviderModel *pm = provider_catalog_find(spec);
    const char *slash = strchr(spec, '/');
    *model = spec;
    if (!strcmp(spec, "default") && (!pm || strcmp(pm->provider, c->provider))) {   /* the first one of this provider */
        const char *own = strcmp(c->provider, "anthropic") ? NULL : getenv("ANTHROPIC_DEFAULT_MODEL");
        const char *first = own && *own ? provider_claude_model(c->provider, own) : NULL;
        pm = provider_catalog_match(c->provider, spec);
        *model = first ? first : pm ? pm->model : c->default_model;
        snprintf(prov, pn, "%s", c->provider);
        return;
    }
    snprintf(prov, pn, "%s", c->provider);
    const char *meant = !pm && provider_model_alias(spec) ? provider_claude_model(c->provider, spec) : NULL;
    if (meant) {
        *model = meant;
    } else if (pm) {
        snprintf(prov, pn, "%s", pm->provider);
        *model = pm->model;
    } else if (slash && slash != spec) {
        /* "vendor/model" is a model id unless the vendor is a provider */
        char vendor[FDX_PROVIDER_ID_MAX];
        snprintf(vendor, sizeof vendor, "%.*s", (int)(slash - spec), spec);
        if (!strcmp(vendor, c->provider) || auth_provider_valid(vendor) ||
            config_provider_find(c, vendor)) {
            snprintf(prov, pn, "%s", vendor);
            *model = slash + 1;
        }
    }
}

/* ---- /cost, /context, /mcp ---- */

/* All requests since the session started; what is not known is said, not 0. */
static void cost_total(Sb *b, const JVal *total) {
    const JVal *models = j_obj_get(total, "models"), *usd = j_obj_get(total, "total_cost_usd");
    for (size_t i = 0; models && models->t == J_OBJ && i < models->n; i++) {
        const JVal *m = models->items[i], *in = j_obj_get(m, "inputTokens"), *cost = j_obj_get(m, "costUSD");
        sb_addf(b, "  %s  ", models->keys[i]);
        if (in && in->t == J_NUM)
            sb_addf(b, "%ld input · %ld output · %ld cache read · %ld cache write", j_as_long(in, 0),
                    j_as_long(j_obj_get(m, "outputTokens"), 0), j_as_long(j_obj_get(m, "cacheReadInputTokens"), 0),
                    j_as_long(j_obj_get(m, "cacheCreationInputTokens"), 0));
        else sb_add(b, "tokens not known");
        if (cost && cost->t == J_NUM) sb_addf(b, " · $%.4f\n", cost->num);
        else sb_add(b, " · no price known\n");
    }
    if (usd && usd->t == J_NUM) sb_addf(b, "  total cost    $%.4f (estimated)\n", usd->num);
    else if (total) sb_add(b, "  total cost    not known (modelPricing in your settings sets prices)\n");
}

/* /cost: tokens as the provider reported them, and the cost where the price
 * is known (usage.c). */
char *cmdtext_cost(TuiSession *t, int *bad) {
    JVal *st = tui_context_stats(t);
    if (!st) { *bad = 1; return xstrdup("No usage reported for this session yet."); }
    long real = j_as_long(j_obj_get(st, "input_tokens"), 0);
    long total = j_as_long(j_obj_get(st, "total_tokens"), 0);
    long used = real > 0 ? real : total;
    long window = j_as_long(j_obj_get(st, "context_window"), 0);
    long cp = j_as_long(j_obj_get(st, "cache_prompt_tokens"), 0);
    long cr = j_as_long(j_obj_get(st, "cache_read_tokens"), 0);
    long cw = j_as_long(j_obj_get(st, "cache_write_tokens"), 0);
    Sb b; sb_init(&b);
    sb_add(&b, "Usage\n");
    sb_addf(&b, "  last request  %ld input tokens%s\n", used,
            real > 0 ? " (provider-reported)" : " (estimated)");
    if (cp || cr || cw)
        sb_addf(&b, "  prompt cache  %ld prompt · %ld read · %ld written\n", cp, cr, cw);
    if (window > 0)
        sb_addf(&b, "  context       %ld of %ld tokens (%ld%%)\n", used, window,
                used * 100 / window);
    cost_total(&b, j_obj_get(st, "total_usage"));
    j_free(st);
    return b.s;
}

char *cmdtext_context(TuiSession *t, const char *arg, int width, int *bad) {
    if (arg[0] && strcmp(arg, "all")) { *bad = 1; return xstrdup("Usage: /context [all]"); }
    JVal *st = tui_context_detail(t);
    char *text = st && j_obj_get(st, "total_tokens") ? context_view(st, width, arg[0] != 0) : NULL;
    j_free(st);
    if (text) return text;
    *bad = 1;
    return xstrdup("The model of this session does not say what is in its context.");
}

char *cmdtext_mcp(TuiSession *t, int *bad) {
    int ok = 0;
    JVal *st = NULL, *tl = NULL, *rs = NULL, *pm = NULL;
    if (ipc_client_request(t->cl, "mcp.status", j_obj(), 1500, &ok, &st) != 0 || !ok) {
        j_free(st);
        *bad = 1;
        return xstrdup("MCP: could not read server status.");
    }
    ok = 0;
    if (ipc_client_request(t->cl, "tool.list", j_obj(), 1500, &ok, &tl) != 0 || !ok) {
        j_free(tl); tl = NULL;
    }
    ok = 0;
    if (ipc_client_request(t->cl, "mcp.resources", j_obj(), 1500, &ok, &rs) != 0 || !ok) {
        j_free(rs); rs = NULL;
    }
    ok = 0;
    if (ipc_client_request(t->cl, "mcp.prompts", j_obj(), 1500, &ok, &pm) != 0 || !ok) {
        j_free(pm); pm = NULL;
    }
    JVal *tools = tl ? j_obj_get(tl, "mcp_tools") : NULL;
    size_t ns = j_arr_len(st), nt = j_arr_len(tools), nr = j_arr_len(rs), np = j_arr_len(pm);
    Sb b; sb_init(&b);
    if (ns == 0) {
        sb_add(&b, "MCP: no servers configured.");
    } else {
        sb_addf(&b, "MCP servers: %zu · %zu tools · %zu resources · %zu prompts\n",
                ns, nt, nr, np);
        for (size_t i = 0; i < ns; i++) {
            JVal *s = j_arr_get(st, i);
            const char *name = j_as_str(j_obj_get(s, "name"), "?");
            const char *scope = j_as_str(j_obj_get(s, "scope"), "user");
            int disabled = j_as_bool(j_obj_get(s, "disabled"), 0);
            int alive = j_as_bool(j_obj_get(s, "alive"), 0);
            int init = j_as_bool(j_obj_get(s, "initialized"), 0);
            const char *problem = j_as_str(j_obj_get(s, "problem"), "");
            const char *state = j_as_bool(j_obj_get(s, "pending"), 0) ? "pending approval"
                              : j_as_bool(j_obj_get(s, "rejected"), 0) ? "rejected"
                              : disabled ? "disabled"
                              : j_as_bool(j_obj_get(s, "connecting"), 0) ? "connecting"
                              : j_as_bool(j_obj_get(s, "needs_auth"), 0) ? "needs authentication"
                              : alive ? (init ? "connected" : "starting")
                              : "disconnected";
            sb_addf(&b, "\n%s [%s] %s · %ld tools · %ld resources · %ld prompts\n", name, scope,
                    state, j_as_long(j_obj_get(s, "tools"), 0),
                    j_as_long(j_obj_get(s, "resources"), 0),
                    j_as_long(j_obj_get(s, "prompts"), 0));
            const char *cmd = j_as_str(j_obj_get(s, "command"), "");
            const char *origin = j_as_str(j_obj_get(s, "origin"), "");
            if (cmd[0]) sb_addf(&b, "  %s: %s\n", origin[0] ? "address" : "command", cmd);
            if (problem[0]) sb_addf(&b, "  problem: %s\n", problem);
            for (size_t k = 0; k < nt; k++) {
                JVal *tool = j_arr_get(tools, k);
                if (strcmp(j_as_str(j_obj_get(tool, "server"), ""), name) != 0) continue;
                sb_addf(&b, "  tool %s - %.160s\n",
                        j_as_str(j_obj_get(tool, "name"), "?"),
                        j_as_str(j_obj_get(tool, "description"), ""));
            }
            for (size_t k = 0; k < nr; k++) {
                JVal *r = j_arr_get(rs, k);
                if (strcmp(j_as_str(j_obj_get(r, "server"), ""), name) != 0) continue;
                sb_addf(&b, "  topic %s - %s\n", j_as_str(j_obj_get(r, "uri"), "?"),
                        j_as_str(j_obj_get(r, "name"), ""));
            }
            for (size_t k = 0; k < np; k++) {
                JVal *pr = j_arr_get(pm, k);
                if (strcmp(j_as_str(j_obj_get(pr, "server"), ""), name) != 0) continue;
                sb_addf(&b, "  prompt %s - %.160s\n", j_as_str(j_obj_get(pr, "name"), "?"),
                        j_as_str(j_obj_get(pr, "description"), ""));
            }
        }
        sb_add(&b, "\n/mcp reconnect|disable|enable <server> · disable/enable persist to .fdx/settings.local.json (FDX_MCP_PERSIST=0 = this session only).");
    }
    j_free(st);
    j_free(tl);
    j_free(rs);
    j_free(pm);
    return b.s;
}

/* ---- /effort ---- */

char *cmdtext_effort(TuiSession *t, int level, const char *path, int *bad) {
    TuiEffort e;
    const char *name = level ? effort_name(level) : "auto";
    if (!t || tui_effort(t, name, &e) != 0) {
        *bad = 1;
        return xstrdup("The effort level was not set: no session is attached, or it is an older one.");
    }
    if (!e.levels) return xstrdupf("%s has no effort levels.", e.model[0] ? e.model : "This model");
    Sb b; sb_init(&b);
    if (!level) sb_addf(&b, "Effort level: auto (currently %s)", e.level ? effort_name(e.level) : "the API's default");
    else sb_addf(&b, "Effort level: %s", name);
    if (e.from == FROM_ENV) sb_add(&b, " · CLAUDE_CODE_EFFORT_LEVEL is set and goes first");
    if (level && !e.level) sb_addf(&b, " · %s refused the field, so none is sent", e.model);
    else if (level && e.level != level) sb_addf(&b, " · the next message gets %s", effort_name(e.level));
    if (level == EFFORT_MAX || (level && !path)) {
        sb_add(&b, " · this session only");
    } else if (path) {
        char model[128];
        model_plain_name(e.model, model, sizeof model);
        if (config_effort_save(path, model, level ? name : NULL) != 0)
            sb_addf(&b, " · it could not be saved in %s", path);
        else if (level) sb_addf(&b, " · saved for %s", model);
    }
    return b.s;
}

char *cmdtext_effort_status(TuiSession *t, int *bad) {
    TuiEffort e;
    if (!t || tui_effort(t, NULL, &e) != 0) { *bad = 1; return xstrdup("No session attached."); }
    if (!e.levels) return xstrdupf("%s has no effort levels.", e.model[0] ? e.model : "This model");
    if (e.from == FROM_NOWHERE && !e.level) return xstrdup("Effort level: auto");
    if (e.from == FROM_DEFAULT || e.from == FROM_NOWHERE)
        return xstrdupf("Effort level: auto (currently %s)", e.level ? effort_name(e.level) : "none is sent");
    return xstrdupf("Effort level: %s", e.level ? effort_name(e.level) : "auto");
}

char *cmdtext_effort_usage(const char *arg) {
    return xstrdup(!strncmp(arg, "ultracode", 9)
                       ? "fdx has no ultracode. /effort xhigh gives the same effort without its workflows."
                       : "Usage: /effort [low|medium|high|xhigh|max|auto|status]");
}

/* ---- /output-style ---- */

/* A style in a list: what it does, and where it comes from unless built in. */
char *cmdtext_style_about(const Style *s) {
    char *desc = utf8_visible(s->desc);
    char *text = s->source == STYLE_SRC_BUILTIN ? xstrdup(desc)
               : xstrdupf("%s%s(%s)", desc, *desc ? " " : "", styles_source_label(s->source));
    free(desc);
    return text;
}

char *cmdtext_styles(const StyleSet *s, const char *now) {
    const Style *cur = styles_find(s, now);
    Sb b;
    sb_init(&b);
    sb_add(&b, "Output styles (/output-style <style> switches):");
    for (size_t i = 0; i < s->n; i++) {
        char *name = utf8_visible(s->v[i].name), *about = cmdtext_style_about(&s->v[i]);
        sb_addf(&b, "\n%s %s%s%s", &s->v[i] == cur ? "✓" : "·", name, *about ? " · " : "", about);
        free(name);
        free(about);
    }
    for (size_t i = 0; i < s->nheld; i++) {
        char *name = utf8_visible(s->held[i].name);
        sb_addf(&b, "\n✗ %s · waits for your trust in its folder (fdx trust grant)", name);
        free(name);
    }
    return b.s;
}

char *cmdtext_style(TuiSession *t, const char *project, const StyleSet *s, const char *name,
                    char *used, size_t n, int *bad) {
    const Style *want = styles_find(s, name);
    if (!want) {
        char *why = styles_missing(s, name);
        char *text = styles_held(s, name) ? xstrdupf("The style was not changed: %s", why)
                                           : xstrdupf("There is no output style '%s'. /output-style lists them.", name);
        free(why);
        *bad = 1;
        return text;
    }
    char path[1100], now[FDX_STYLE_NAME_MAX];
    snprintf(path, sizeof path, "%s/.fdx/settings.local.json", project);
    int saved = config_style_save(path, want->name) == 0;
    int told = tui_style(t, want->name, now, sizeof now) == 0;
    snprintf(used, n, "%s", want->name);
    char *shown = utf8_visible(want->name);
    char *text = xstrdupf("Output style: %s · %s%s", shown,
                          told ? "from your next message on" : "this session keeps its own until it is restarted",
                          saved ? " · saved in .fdx/settings.local.json" : " · it could not be saved in .fdx/settings.local.json");
    free(shown);
    *bad = !saved && !told;
    return text;
}

/* ---- /rename ---- */

char *cmdtext_name(const char *arg) {
    char *clean = utf8_sanitize(arg, strlen(arg));
    Sb b; sb_init(&b);
    int space = 0, count = 0;
    for (const char *p = clean; *p && count < 200;) {
        unsigned char c = (unsigned char)*p;
        size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        unsigned cp = len == 1 ? c : c & (0x7Fu >> len);
        for (size_t k = 1; k < len; k++) cp = cp << 6 | ((unsigned char)p[k] & 0x3F);
        if (cp == ' ' || cp == 0xA0 || utf8_invisible(cp)) space = b.len > 0;
        else {
            if (space && ++count < 200) sb_add(&b, " ");
            if (count < 200) { sb_addn(&b, p, len); count++; }
            space = 0;
        }
        p += len;
    }
    free(clean);
    if (b.len) return b.s;
    sb_free(&b);
    return NULL;
}
