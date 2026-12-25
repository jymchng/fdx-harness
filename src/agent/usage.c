/* fdx - usage.c: tokens and cost of the model requests (see usage.h). */
#include "usage.h"
#include "../providers.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

/* Anthropic's list prices in USD per million tokens, from
 * https://platform.claude.com/docs/en/about-claude/pricing (2026-12-24).
 * cache_write is the five-minute cache, the only one fdx asks for. */
#define LIST(m, in, out, rd, wr) { m, { in, out, rd, wr }, 0, { 0, 0, 0, 0 } }
static const ModelRate LIST_PRICES[] = {
    LIST("claude-fable-5-2",  8, 40, 0.20, 10),
    LIST("claude-mythos-5-2", 8, 40, 0.20, 10),
    LIST("claude-fable-5-1",  10, 50, 0.25, 12.5),
    LIST("claude-mythos-5-1", 10, 50, 0.25, 12.5),
    LIST("claude-fable-5",    10, 50, 1, 12.5),
    LIST("claude-mythos-5",   10, 50, 1, 12.5),
    LIST("claude-opus-5-6",   4, 20, 0.20, 5),
    LIST("claude-opus-5-5",   4, 20, 0.20, 5),
    LIST("claude-opus-5",     5, 25, 0.50, 6.25),
    LIST("claude-opus-4-8",   5, 25, 0.50, 6.25),
    LIST("claude-opus-4-7",   5, 25, 0.50, 6.25),
    LIST("claude-opus-4-6",   5, 25, 0.50, 6.25),
    LIST("claude-opus-4-5",   5, 25, 0.50, 6.25),
    LIST("claude-sonnet-5-6", 2, 10, 0.10, 2.5),
    LIST("claude-sonnet-5-5", 2, 10, 0.10, 2.5),
    LIST("claude-sonnet-5",   2, 10, 0.20, 2.5),
    LIST("claude-sonnet-4-6", 3, 15, 0.30, 3.75),
    { "claude-haiku-5-5", { 0.10, 0.50, 0.01, 0.125 }, 100000, { 0.50, 2.50, 0.05, 0.625 } },
    LIST("claude-haiku-4-5",  1, 5, 0.10, 1.25),
};

/* The same model: the name itself, or with the date of its snapshot. */
static int same_model(const char *row, const char *model) {
    size_t n = strlen(row);
    if (strncmp(row, model, n)) return 0;
    if (!model[n]) return 1;
    if (model[n] != '-' || strlen(model + n) != 9) return 0;
    for (const char *p = model + n + 1; *p; p++) if (!isdigit((unsigned char)*p)) return 0;
    return 1;
}

/* providers.NAME.modelPricing.MODEL: input and output, dollars for a million
 * tokens; cacheRead costs what input does and cacheWrite 1.25 times that, unless
 * they are given. 0 = read. */
static int rate_of(const JVal *row, ModelRate *r) {
    memset(r, 0, sizeof *r);
    double in = j_as_num(j_obj_get(row, "input"), -1), out = j_as_num(j_obj_get(row, "output"), -1);
    if (in < 0 || in > 10000 || out < 0 || out > 10000) return -1;
    double back = j_as_num(j_obj_get(row, "cacheRead"), in), kept = j_as_num(j_obj_get(row, "cacheWrite"), in * 1.25);
    r->usd[RATE_INPUT] = in;
    r->usd[RATE_OUTPUT] = out;
    r->usd[RATE_CACHE_READ] = back >= 0 ? back : in;
    r->usd[RATE_CACHE_WRITE] = kept >= 0 ? kept : in * 1.25;
    return 0;
}

static const ModelRate *rate_find(const Config *c, const char *url, const char *model,
                                  const char **basis) {
    *basis = "managed";
    const ProviderDef *d = provider_def(c, c->provider);
    static _Thread_local ModelRate own;
    if (d && d->pricing && rate_of(j_obj_get(d->pricing, model), &own) == 0) return &own;
    for (int i = 0; i < c->nrates; i++)
        if (!strcmp(c->rates[i].model, model)) return &c->rates[i];
    const ModelRate *list = NULL;
    for (size_t i = 0; i < sizeof LIST_PRICES / sizeof *LIST_PRICES && !list; i++)
        if (same_model(LIST_PRICES[i].model, model)) list = &LIST_PRICES[i];
    for (int i = 0; list && i < c->nrates; i++)   /* a row for the model covers its snapshots */
        if (!strcmp(c->rates[i].model, list->model)) return &c->rates[i];
    *basis = "list";
    static const char HOME[] = "https://api.anthropic.com/";
    if (list && url && !strncmp(url, HOME, sizeof HOME - 1)) return list;
    *basis = "unknown";
    return NULL;
}

static long uncached(const PromptCacheUsage *u) {
    long n = u->prompt_tokens - u->cached_tokens - u->cache_write_tokens;
    return n > 0 ? n : 0;
}

const char *usage_price(const Config *c, const char *url, const char *model,
                        const PromptCacheUsage *u, double *usd) {
    const char *basis;
    const ModelRate *r = rate_find(c, url, model, &basis);
    *usd = 0;
    if (!r) return basis;
    const double *p = r->long_above > 0 && u->prompt_tokens > r->long_above ? r->long_usd : r->usd;
    *usd = ((double)uncached(u) * p[RATE_INPUT] + (double)u->output_tokens * p[RATE_OUTPUT] +
            (double)u->cached_tokens * p[RATE_CACHE_READ] +
            (double)u->cache_write_tokens * p[RATE_CACHE_WRITE]) / 1e6 *
           (c->rate_multiplier > 0 ? c->rate_multiplier : 1) +
           (double)u->web_searches * 0.01;                  /* the list price: 10 USD for 1,000 */
    return basis;
}

/* ---- the sums ---- */

typedef struct {
    char model[128];
    UsageSum sum;
    double usd;
    const char *basis;
} ModelUse;

/* More models than this in one session: the rest shares the last row. */
#define MAX_MODELS 32
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static ModelUse g_use[MAX_MODELS];
static int g_n;
static long long g_ms;

static ModelUse *use_of(const char *model) {
    for (int i = 0; i < g_n; i++)
        if (!strcmp(g_use[i].model, model)) return &g_use[i];
    if (g_n == MAX_MODELS) return &g_use[MAX_MODELS - 1];
    ModelUse *m = &g_use[g_n++];
    snprintf(m->model, sizeof m->model, "%s", model);
    return m;
}

/* A model stays without a price once one of its requests had none. */
static void set_basis(ModelUse *m, const char *basis) {
    if (!m->basis || strcmp(m->basis, "unknown")) m->basis = basis;
}

void usage_begin(UsageSum *own, const Config *c, const char *url, const char *model) {
    PromptCacheUsage none = { 0 };
    double usd;
    pthread_mutex_lock(&g_mx);
    ModelUse *m = use_of(model);
    set_basis(m, usage_price(c, url, model, &none, &usd));
    m->sum.running++;
    own->running++;
    pthread_mutex_unlock(&g_mx);
}

static void sum_add(UsageSum *s, const PromptCacheUsage *u, int missing) {
    s->running--;
    s->unreported += missing;
    s->input += uncached(u);
    s->output += u->output_tokens;
    s->cache_read += u->cached_tokens;
    s->cache_write += u->cache_write_tokens;
}

static void (*g_told)(const char *, const PromptCacheUsage *, double);
void usage_on_request(void (*told)(const char *, const PromptCacheUsage *, double)) { g_told = told; }

void usage_end(UsageSum *own, const Config *c, const char *url, const char *model,
               const PromptCacheUsage *u, int answered, long ms) {
    double usd;
    const char *basis = usage_price(c, url, model, u, &usd);
    pthread_mutex_lock(&g_mx);
    ModelUse *m = use_of(model);
    set_basis(m, basis);
    m->usd += usd;
    sum_add(&m->sum, u, answered && !u->reported);
    sum_add(own, u, answered && !u->reported);
    g_ms += ms;
    pthread_mutex_unlock(&g_mx);
    if (g_told && (answered || u->reported)) g_told(model, u, u->reported && strcmp(basis, "unknown") ? usd : -1);
}

int usage_spent(double cap) {
    double usd = 0;
    int unknown = 0;
    pthread_mutex_lock(&g_mx);
    for (int i = 0; i < g_n; i++) {
        usd += g_use[i].usd;
        unknown |= g_use[i].sum.unreported > 0 || !strcmp(g_use[i].basis, "unknown");
    }
    pthread_mutex_unlock(&g_mx);
    return unknown || usd >= cap;
}

static int sum_unknown(const UsageSum *s) { return s->unreported > 0 || s->running > 0; }

static void put(JVal *o, const char *key, long long n) { j_obj_set(o, key, j_num((double)n)); }

JVal *usage_sum_json(const UsageSum *s) {
    pthread_mutex_lock(&g_mx);
    UsageSum v = *s;
    pthread_mutex_unlock(&g_mx);
    JVal *o = j_obj();
    put(o, "input_tokens", v.input);
    put(o, "output_tokens", v.output);
    put(o, "cache_creation_input_tokens", v.cache_write);
    put(o, "cache_read_input_tokens", v.cache_read);
    put(o, "unknown", v.unreported + v.running);
    return o;
}

JVal *usage_total_json(void) {
    JVal *models = j_obj();
    double usd = 0;
    int known = 1;
    pthread_mutex_lock(&g_mx);
    for (int i = 0; i < g_n; i++) {
        const ModelUse *m = &g_use[i];
        int counted = !sum_unknown(&m->sum), priced = counted && strcmp(m->basis, "unknown");
        JVal *o = j_obj();
        if (counted) {
            put(o, "inputTokens", m->sum.input);
            put(o, "outputTokens", m->sum.output);
            put(o, "cacheReadInputTokens", m->sum.cache_read);
            put(o, "cacheCreationInputTokens", m->sum.cache_write);
        } else {
            j_obj_set(o, "inputTokens", j_null());
            j_obj_set(o, "outputTokens", j_null());
            j_obj_set(o, "cacheReadInputTokens", j_null());
            j_obj_set(o, "cacheCreationInputTokens", j_null());
        }
        j_obj_set(o, "costUSD", priced ? j_num(m->usd) : j_null());
        j_obj_set(o, "costBasis", j_str(m->basis));
        j_obj_set(models, m->model, o);
        usd += m->usd;
        known &= priced;
    }
    long long ms = g_ms;
    pthread_mutex_unlock(&g_mx);
    JVal *t = j_obj();
    j_obj_set(t, "total_cost_usd", known ? j_num(usd) : j_null());
    put(t, "api_ms", ms);
    j_obj_set(t, "models", models);
    return t;
}
