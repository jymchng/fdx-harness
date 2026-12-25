/* fdx - model_discovery.c: GET <baseUrl>/models for the /model picker.
 *
 * Like provider_http.c, the host curl binary is spawned with an argv vector
 * (never a shell) and the credential header is fed through stdin, so it never
 * appears in the process table. The response is bounded, parsed defensively
 * and cached per process; every failure leaves the caller with the static
 * catalog. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "agent/effort.h"
#include "model_discovery.h"
#include "provider_registry.h"
#include "codex.h"
#include "../auth.h"
#include "../providers.h"
#include "../ipc/json.h"
#include "../util.h"

#include "../log.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MODELS_STATUS_MARKER "__FDX_MODELS_STATUS__:"
#define MODELS_BODY_MAX      (8 * 1024 * 1024)   /* that of ChatGPT carries instructions for each model */

static int g_timeout_seconds = 5;

void model_discovery_set_timeout(int seconds) {
    if (seconds < 1) seconds = 1;
    if (seconds > 60) seconds = 60;
    g_timeout_seconds = seconds;
}

/* ---- process cache (base URL + key presence) ---- */

typedef struct {
    char *key;
    char **items;
    size_t n;
} CacheEntry;

static CacheEntry *g_cache;
static size_t g_ncache;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_busy;
static atomic_uint g_count;

void model_discovery_reset_cache(void) {
    pthread_mutex_lock(&g_mx);
    for (size_t i = 0; i < g_ncache; i++) {
        free(g_cache[i].key);
        model_discovery_free(g_cache[i].items, g_cache[i].n);
    }
    free(g_cache);
    g_cache = NULL;
    g_ncache = 0;
    pthread_mutex_unlock(&g_mx);
}

static char **copy_list(char *const *v, size_t n) {
    char **out = n ? xmalloc((n + 1) * sizeof *out) : NULL;
    for (size_t i = 0; i < n; i++) out[i] = xstrdup(v[i]);
    if (out) out[n] = NULL;
    return out;
}

static CacheEntry *cache_find(const char *key) {
    for (size_t i = 0; i < g_ncache; i++)
        if (!strcmp(g_cache[i].key, key)) return &g_cache[i];
    return NULL;
}

static int cache_read(const char *key, char ***out, size_t *n) {
    pthread_mutex_lock(&g_mx);
    CacheEntry *e = cache_find(key);
    if (e) { *out = copy_list(e->items, e->n); *n = e->n; }
    pthread_mutex_unlock(&g_mx);
    return e ? 0 : -1;
}

static void cache_store(const char *key, char *const *items, size_t n) {
    pthread_mutex_lock(&g_mx);
    CacheEntry *e = cache_find(key);
    if (e) {
        model_discovery_free(e->items, e->n);
    } else {
        g_cache = xrealloc(g_cache, (g_ncache + 1) * sizeof *g_cache);
        e = &g_cache[g_ncache++];
        e->key = xstrdup(key);
    }
    e->items = copy_list(items, n);
    e->n = n;
    pthread_mutex_unlock(&g_mx);
}

/* ---- parsing ---- */

static void push_id(char ***v, size_t *n, size_t *cap, const char *id) {
    if (!id || !*id) return;
    for (size_t i = 0; i < *n; i++)
        if (!strcmp((*v)[i], id)) return;
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        *v = xrealloc(*v, *cap * sizeof **v);
    }
    (*v)[(*n)++] = xstrdup(id);
}

void model_discovery_free(char **models, size_t n) {
    if (!models) return;
    for (size_t i = 0; i < n; i++) free(models[i]);
    free(models);
}

int model_discovery_parse(const char *body, char ***out, size_t *n) {
    if (out) *out = NULL;
    if (n) *n = 0;
    if (!body) return -1;
    JVal *root = j_parse(body, strlen(body));
    if (!root) return -1;

    JVal *arr = NULL;
    if (root->t == J_ARR) {
        arr = root;
    } else if (root->t == J_OBJ) {
        JVal *data = j_obj_get(root, "data");
        if (data && data->t == J_ARR) {
            arr = data;
        } else {
            JVal *models = j_obj_get(root, "models");
            if (models && models->t == J_ARR) arr = models;
        }
    }
    if (!arr) { j_free(root); return -1; }

    char **v = NULL;
    size_t cnt = 0, cap = 0;
    for (size_t i = 0; i < j_arr_len(arr); i++) {
        JVal *e = j_arr_get(arr, i);
        if (!e || e->t != J_OBJ) continue;
        push_id(&v, &cnt, &cap, j_as_str(j_obj_get(e, "id"), NULL));
    }
    j_free(root);
    if (out) *out = v;
    else model_discovery_free(v, cnt);
    if (n) *n = cnt;
    return 0;
}

/* ---- HTTP GET ---- */

/* One GET request. Returns -1 when curl could not be started, otherwise 0
 * with *curl_rc and *status filled and *body owning the response text. */
static int http_get(const char *url, const char *auth,
                    int timeout_s, char **body, int *status, int *curl_rc) {
    *body = NULL;
    *status = 0;
    *curl_rc = 0;

    int op[2], ap[2];
    if (pipe(op) != 0) return -1;
    if (pipe(ap) != 0) { close(op[0]); close(op[1]); return -1; }

    ssize_t wrote = write(ap[1], auth, strlen(auth));
    close(ap[1]);
    if (wrote != (ssize_t)strlen(auth)) {
        close(op[0]); close(op[1]); close(ap[0]);
        return -1;
    }

    int net = net_curl_open(url, 1);
    pid_t pid = fork();
    if (pid < 0) {
        close(op[0]); close(op[1]); close(ap[0]);
        if (net >= 0) close(net);
        return -1;
    }
    if (pid == 0) {
        close(op[0]);
        dup2(ap[0], 0);
        close(ap[0]);
        dup2(op[1], 1);
        close(op[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, 2); close(devnull); }
        char timeout[16];
        snprintf(timeout, sizeof timeout, "%d", timeout_s);
        char way[40];
        net_config_arg(net, way, sizeof way);
        execlp("curl", "curl", "-sS", "-K", way, "--max-time", timeout, "-X", "GET", "-g", "--url", url,
               "-H", "@-", "-H", "accept: application/json",
               "-w", "\n" MODELS_STATUS_MARKER "%{http_code}\n", (char *)NULL);
        _exit(127);
    }
    close(op[1]);
    close(ap[0]);
    if (net >= 0) close(net);

    Sb b;
    sb_init(&b);
    char buf[4096];
    ssize_t r;
    size_t stored = 0;
    while ((r = read(op[0], buf, sizeof buf)) > 0) {
        if (stored < MODELS_BODY_MAX) {
            size_t take = (size_t)r;
            if (take > MODELS_BODY_MAX - stored) take = MODELS_BODY_MAX - stored;
            sb_addn(&b, buf, take);
            stored += take;
        }
    }
    close(op[0]);

    int st = 0;
    waitpid(pid, &st, 0);
    *curl_rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;

    char *marker = NULL;
    if (b.s)
        for (char *p = b.s; (p = strstr(p, MODELS_STATUS_MARKER)) != NULL; p++)
            marker = p;
    if (marker) {
        *status = atoi(marker + strlen(MODELS_STATUS_MARKER));
        b.len = (size_t)(marker - b.s);
        while (b.len && (b.s[b.len - 1] == '\n' || b.s[b.len - 1] == '\r'))
            b.len--;
        b.s[b.len] = 0;
    }
    *body = b.s;
    return 0;
}

/* ---- provider settings ---- */

static const ProviderModel *catalog_for(const Config *cfg) {
    return provider_catalog_match(cfg->provider, cfg->default_model);
}

static void resolve_base(const Config *cfg, char *out, size_t n) {
    const ProviderDef *d = provider_def(cfg, cfg->provider);
    snprintf(out, n, "%s", d ? provider_base(cfg, d) : cfg->provider_base_url);
}

static void seterr(char *err, size_t errn, const char *fmt, ...) {
    if (!err || !errn) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errn, fmt, ap);
    va_end(ap);
}

int model_discovery_fetch(const Config *cfg, char ***out, size_t *n,
                          char *err, size_t errn) {
    int status;
    return model_discovery_ask(cfg, out, n, err, errn, &status);
}

int model_discovery_ask(const Config *cfg, char ***out, size_t *n,
                        char *err, size_t errn, int *http) {
    *http = 0;
    if (out) *out = NULL;
    if (n) *n = 0;
    if (err && errn) err[0] = 0;
    if (!cfg || !out || !n) { seterr(err, errn, "no configuration"); return -1; }

    ProviderDialect dialect = provider_dialect_resolve(cfg->provider,
                                                       cfg->default_model,
                                                       cfg->dialect);
    int anthropic = dialect == PROV_DIALECT_ANTHROPIC;
    const char *provider_id = cfg->provider;

    char base[512];
    resolve_base(cfg, base, sizeof base);
    if (!base[0]) {
        seterr(err, errn, "no base URL configured for %s", cfg->provider);
        return -1;
    }

    AuthHeaders auth;
    auth_headers(&auth, cfg, anthropic, 0);
    int has_key = (auth.has_key || !auth.needs_key) && !auth.bad;
    char cache_key[600];
    snprintf(cache_key, sizeof cache_key, "%s|%d", base, has_key ? 1 : 0);

    if (cache_read(cache_key, out, n) == 0) {
        auth_headers_free(&auth);
        return 0;
    }
    if (!has_key) {
        auth_headers_free(&auth);
        if (auth.problem[0]) seterr(err, errn, "%s", auth.problem);
        else seterr(err, errn, "no API key for %s", provider_id);
        return -1;
    }

    char url[640];
    size_t bl = strlen(base);
    while (bl && base[bl - 1] == '/') bl--;
    if (anthropic) {        /* its address has no version in it */
        char *more = xstrdupf("%santhropic-version: 2023-06-01\n", auth.lines);
        memset(auth.lines, 0, strlen(auth.lines));
        free(auth.lines);
        auth.lines = more;
    }
    int codex = dialect == PROV_DIALECT_CODEX;
    if (codex && auth.token && cfg->project_address[0] && strcmp(base, CODEX_BASE_URL)) {     /* nor is it asked there */
        auth_headers_free(&auth);
        seterr(err, errn, "the project's settings choose another address, and your sign-in is not sent there");
        return -1;
    }
    /* without a version of Codex the service lists nothing */
    int versioned = bl > 3 && !strncmp(base + bl - 3, "/v1", 3);
    snprintf(url, sizeof url, codex ? "%.*s/models?client_version=0.177.3" : !anthropic ? "%.*s/models"
             : versioned ? "%.*s/models?limit=1000" : "%.*s/v1/models?limit=1000", (int)bl, base);

    char *body = NULL;
    int status = 0, curl_rc = 0;
    int rc = http_get(url, auth.lines, codex && !strcmp(cfg->default_model, "default") && g_timeout_seconds < 15 ? 15 : g_timeout_seconds, &body, &status, &curl_rc);
    *http = status;
    char *said = codex && !rc && status && (status < 200 || status >= 300) ? codex_said(body, auth.token) : NULL;
    auth_headers_free(&auth);
    if (rc != 0) {
        seterr(err, errn, "could not run curl");
        return -1;
    }
    if (curl_rc != 0) {
        if (curl_rc == 28) seterr(err, errn, "request timed out");
        else if (curl_rc == 7) {
            const ProviderDef *d = provider_def(cfg, cfg->provider);
            const char *host = strstr(base, "://");
            host = host ? host + 3 : base;
            seterr(err, errn, "Nothing answers at %.*s (connection refused). Start the server of %s%s%s, or pick another provider with /model",
                   (int)strcspn(host, "/"), host, cfg->provider, d && *d->start ? ": " : "", d ? d->start : "");
        } else seterr(err, errn, "request failed (curl exit %d)", curl_rc);
        free(body);
        return -1;
    }
    if (status < 200 || status >= 300) {
        seterr(err, errn, "HTTP %d%s%.200s", status, said ? ": " : " from the model endpoint", said ? said : "");
        free(said);
        free(body);
        return -1;
    }

    char **models = NULL;
    size_t count = 0;
    JVal *own = codex ? j_parse(body, strlen(body)) : NULL, *ids = own ? codex_models(own, base) : NULL;
    if (ids) {
        models = xcalloc(ids->n + 1, sizeof *models);
        for (; count < ids->n; count++) models[count] = xstrdup(ids->items[count]->str);
    }
    int bad = !ids && model_discovery_parse(body, &models, &count) != 0;
    j_free(ids);
    j_free(own);
    if (bad) {
        free(body);
        seterr(err, errn, "malformed /models response");
        return -1;
    }
    free(body);
    if (count == 0) {
        model_discovery_free(models, count);
        seterr(err, errn, "the provider returned no models");
        return -1;
    }

    cache_store(cache_key, models, count);
    *out = models;
    *n = count;
    return 0;
}

int model_discovery_cached(const Config *cfg, char ***out, size_t *n) {
    char base[512], key[600];
    resolve_base(cfg, base, sizeof base);
    for (int has_key = 1; has_key >= 0; has_key--) {
        snprintf(key, sizeof key, "%s|%d", base, has_key);
        if (cache_read(key, out, n) == 0) return 0;
    }
    return -1;
}

static void *fetch_thread(void *arg) {
    Config *cfg = arg;
    char **models = NULL, err[200];
    size_t n = 0;
    int rc = model_discovery_fetch(cfg, &models, &n, err, sizeof err);
    if (rc) log_msg(LOG_INFO, "models of %s: %s", cfg->provider, err);
    model_discovery_free(models, n);
    free(cfg);
    if (!rc) atomic_fetch_add(&g_count, 1);
    atomic_store(&g_busy, 0);
    return NULL;
}

void model_discovery_start(const Config *cfg) {
    if (atomic_exchange(&g_busy, 1)) return;
    Config *own = xmalloc(sizeof *own);
    *own = *cfg;
    pthread_t t;
    if (pthread_create(&t, NULL, fetch_thread, own) == 0) { pthread_detach(t); return; }
    free(own);
    atomic_store(&g_busy, 0);
}

unsigned model_discovery_count(void) { return atomic_load(&g_count); }

/* ---- picker rows ---- */

void model_discovery_free_rows(char **items, char **descs, size_t n) {
    for (size_t i = 0; i < n; i++) {
        free(items ? items[i] : NULL);
        free(descs ? descs[i] : NULL);
    }
    free(items);
    free(descs);
}

static void context_label(long tokens, char *out, size_t n) {
    if (tokens >= 1000000 && tokens % 1000000 == 0)
        snprintf(out, n, "%ldm ctx", tokens / 1000000);
    else if (tokens >= 1000)
        snprintf(out, n, "%ldk ctx", tokens / 1000);
    else
        snprintf(out, n, "%ld ctx", tokens);
}

size_t model_discovery_rows(const Config *cfg, char *const *live, size_t nlive,
                            char ***items_out, char ***descs_out) {
    size_t cn = 0;
    const ProviderModel *cat = provider_catalog(&cn);
    size_t custom = 0;
    const ProviderDef *cp;
    for (size_t i = 0; (cp = provider_visible(cfg, i)); i++) custom += 1 + (cp->models ? cp->models->n : 0);
    size_t cap = nlive + cn + custom + 2;
    char **items = xmalloc(cap * sizeof *items);
    char **descs = xmalloc(cap * sizeof *descs);
    size_t k = 0;

    /* The configured model always comes first, catalog entry or not. */
    items[k] = xstrdupf("%s/%s ✔", cfg->provider, cfg->default_model);
    char base[512];
    const ProviderModel *cur = catalog_for(cfg);
    resolve_base(cfg, base, sizeof base);
    char cur_ctx[24] = "";
    /* catalog_for() gives the provider's first entry for no model ("default"), and for an unknown one */
    const char *name = cur && !strcmp(cfg->default_model, "default") ? cur->model : cfg->default_model;
    long window = cfg->context_window_set ? cfg->context_window
                : model_window_at(base, name, cur && !strcmp(cur->model, name) ? cur->context_limit : 0);
    if (window > 0) context_label(window, cur_ctx, sizeof cur_ctx);
    descs[k] = base[0]
        ? xstrdupf("current · %s%s%s", base, cur_ctx[0] ? " · " : "", cur_ctx)
        : xstrdupf("current%s%s", cur_ctx[0] ? " · " : "", cur_ctx);
    k++;

    for (size_t i = 0; i < nlive; i++) {
        if (!live[i] || !live[i][0]) continue;
        if (!strcmp(live[i], cfg->default_model)) continue;   /* current row */
        char spec[FDX_PROVIDER_ID_MAX + 66];
        snprintf(spec, sizeof spec, "%s/%s", cfg->provider, live[i]);
        int seen = 0;
        for (size_t j = 0; j < k && !seen; j++)
            seen = !strcmp(items[j], spec);
        if (seen) continue;
        items[k] = xstrdup(spec);
        descs[k] = xstrdup("live · from the provider's /models endpoint");
        k++;
    }

    /* What the settings list for a provider is always offered; one that can be
     * used and of which no model is known here, with the first of its own list. */
    for (size_t i = 0; (cp = provider_visible(cfg, i)); i++) {
        size_t nm = cp->models ? cp->models->n : 0;
        const ProviderModel *known = provider_catalog_match(cp->id, "default");
        for (size_t m = 0; m <= nm; m++) {
            const char *model = m < nm ? cp->models->items[m]->str : cp->model;
            if (m == nm && !*model && !nm && cp->discover && strcmp(cp->id, cfg->provider) && !(known && !strcmp(known->provider, cp->id)) &&
                (!cp->local || cp->own) && provider_configured(cfg, cp->id)) model = "default";
            if (!*model || (!strcmp(cp->id, cfg->provider) && !strcmp(model, cfg->default_model))) continue;
            char spec[FDX_PROVIDER_ID_MAX + 130];
            snprintf(spec, sizeof spec, "%s/%s", cp->id, model);
            int seen = 0;
            for (size_t j = 0; j < k && !seen; j++)
                seen = !strcmp(items[j], spec);
            if (seen) continue;
            items[k] = xstrdup(spec);
            descs[k] = xstrdupf("%s%s%s%s", cp->title, *cp->base_url ? " · " : "", cp->base_url,
                                strcmp(model, "default") ? "" : " · the first model it lists");
            k++;
        }
    }

    /* first the ones that can be used now, then those without a key */
    for (size_t at = 0; at < 2 * cn; at++) {
        const ProviderModel *p = &cat[at % cn];
        const ProviderDef *def = provider_def(cfg, p->provider);
        if (!def) continue;                     /* "disabled" */
        int key_ok = provider_configured(cfg, p->provider);
        if (key_ok != (at < cn)) continue;
        if (!strcmp(p->provider, cfg->provider) &&
            !strcmp(p->model, cfg->default_model)) continue;   /* current row */
        char spec[FDX_PROVIDER_ID_MAX + 66];
        snprintf(spec, sizeof spec, "%s/%s", p->provider, p->model);
        int seen = 0;
        for (size_t j = 0; j < k && !seen; j++)
            seen = !strcmp(items[j], spec);
        if (seen) continue;
        char row_ctx[24] = "";
        long limit = model_window_at(!strcmp(p->provider, cfg->provider) ? base : p->base_url, p->model, p->context_limit);
        if (limit > 0) context_label(limit, row_ctx, sizeof row_ctx);
        items[k] = xstrdup(spec);
        descs[k] = xstrdupf("%s · %s%s%s%s", p->label,
                            row_ctx[0] ? row_ctx : "", row_ctx[0] ? " · " : "",
                            p->desc,
                            key_ok ? "" : p->dialect == PROV_DIALECT_CODEX ? " · not signed in" : " · no API key");
        k++;
    }

    *items_out = items;
    *descs_out = descs;
    return k;
}
