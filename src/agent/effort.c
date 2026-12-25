/* fdx - effort.c: how much a model thinks (see effort.h). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "effort.h"
#include "../providers.h"
#include "../runopts.h"
#include "../util.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UNKNOWN_OUT   8192        /* output limit for a model nothing is known of */
#define REASONING_OUT 32000       /* the same, when it thinks within that limit */
#define CLAUDE_OUT    64000
#define ANSWER_ROOM   8192        /* what a thinking budget leaves for the answer */
#define BUDGET_MIN    1024
#define ANY_OUT_MAX   128000

/* ---- models ---- */

typedef enum { NOT_CLAUDE, FABLE, OPUS, SONNET, HAIKU } Family;

/* "claude-opus-4-8", with whatever a provider puts before and behind it, is
 * OPUS and 408. The names before Claude 4 have the number first: no version. */
static Family claude_version(const char *model, int *version) {
    static const struct { const char *name; Family f; } NAMES[] = {
        { "fable", FABLE }, { "mythos", FABLE }, { "opus", OPUS }, { "sonnet", SONNET }, { "haiku", HAIKU },
    };
    *version = 0;
    const char *p = model ? strcasestr(model, "claude-") : NULL;
    if (!p) return NOT_CLAUDE;
    p += 7;
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++) {
        size_t n = strlen(NAMES[i].name);
        if (strncasecmp(p, NAMES[i].name, n)) continue;
        p += n;
        if (*p != '-' || !isdigit((unsigned char)p[1])) return NOT_CLAUDE;
        char *end;
        long major = strtol(p + 1, &end, 10), minor = 0;
        if (major > 99) return NOT_CLAUDE;
        if ((*end == '-' || *end == '.') && isdigit((unsigned char)end[1])) {
            minor = strtol(end + 1, NULL, 10);
            if (minor > 99) minor = 0;          /* the date of a snapshot */
        }
        *version = (int)(major * 100 + minor);
        return NAMES[i].f;
    }
    return NOT_CLAUDE;
}

int model_same(const char *a, const char *b) {
    int va, vb;
    Family fa = claude_version(a, &va), fb = claude_version(b, &vb);
    if (fa != NOT_CLAUDE && fb != NOT_CLAUDE)
        return fa == fb && va == vb && !strcasestr(a, "mythos") == !strcasestr(b, "mythos");
    return !strcmp(a ? a : "", b ? b : "");
}

void model_plain_name(const char *model, char *out, size_t n) {
    static const char *const FAMILY[] = { "", "fable", "opus", "sonnet", "haiku" };
    int v;
    Family f = claude_version(model, &v);
    if (f == NOT_CLAUDE) snprintf(out, n, "%s", model ? model : "");
    else if (v % 100) snprintf(out, n, "claude-%s-%d-%d", strcasestr(model, "mythos") ? "mythos" : FAMILY[f], v / 100, v % 100);
    else snprintf(out, n, "claude-%s-%d", strcasestr(model, "mythos") ? "mythos" : FAMILY[f], v / 100);
}

#define SMALL_WINDOW 200000
#define BIG_WINDOW   1000000
#define AUTO_WINDOW  400000
#define KEPT_FREE    33000       /* below both windows that have a documented point */

int env_on(const char *name) {
    const char *v = getenv(name);
    return v && *v && strcmp(v, "0") && strcasecmp(v, "false") && strcasecmp(v, "no") && strcasecmp(v, "off");
}

/* https://code.claude.com/docs/en/model-config, "Extended context" */
long model_window(const char *model) {
    int v;
    Family f = claude_version(model, &v);
    if (f == NOT_CLAUDE) return 0;
    int big = f == FABLE || (f == SONNET && v >= 500) || (f == HAIKU && v >= 505) || (f == OPUS && v >= 407);
    return big && !env_on("CLAUDE_CODE_DISABLE_1M_CONTEXT") ? BIG_WINDOW : SMALL_WINDOW;
}

int anthropic_address(const char *base) {
    static const char OWN[] = "https://api.anthropic.com";
    return base && !strncasecmp(base, OWN, sizeof OWN - 1) && (!base[sizeof OWN - 1] || base[sizeof OWN - 1] == '/');
}

long model_window_at(const char *base, const char *model, long limit) {
    long w = model_window(model);
    if (!w) return limit;
    return anthropic_address(base) ? w : SMALL_WINDOW;
}

long compact_window_auto(const char *model, long window) {
    return window >= BIG_WINDOW && model_window(model) >= BIG_WINDOW ? AUTO_WINDOW : window;
}

long compact_point(long window, int pct) {
    if (window >= AUTO_WINDOW && pct == FDX_AUTOCOMPACT_PCT) return window - KEPT_FREE;
    return (long)((long long)window * pct / 100);
}

int model_of_family(const char *model, const char *alias) {
    char named[64];
    int v;
    Family f = claude_version(model, &v);
    int n = (int)strcspn(alias, "[");
    if (n == 4 && !strncasecmp(alias, "best", 4)) alias = "opus";
    snprintf(named, sizeof named, "claude-%.*s-5", n, alias);
    return f != NOT_CLAUDE && f == claude_version(named, &v);
}

#define BIT(l) (1u << (l))

/* OpenAI and others: these think, and take reasoning_effort */
static int reasons(const char *model) {
    const char *slash = strrchr(model, '/'), *m = slash ? slash + 1 : model;
    if (strstr(m, "chat")) return 0;
    static const char *const STARTS[] = { "gpt-5", "gpt-6", "gpt-oss", "o1", "o3", "o4", "codex",
                                          "gemini-2.5", "gemini-3", "grok-3-mini", "grok-4", NULL };
    for (int i = 0; STARTS[i]; i++) if (!strncasecmp(m, STARTS[i], strlen(STARTS[i]))) return 1;
    return 0;
}

static int takes_xhigh(const char *model) {
    const char *p = strstr(model, "gpt-5.");
    return (p && atoi(p + 6) >= 2) || strstr(model, "gpt-6") || strstr(model, "codex-max");
}

void model_thinking(const char *model, int openai, ModelThinking *t) {
    unsigned three = BIT(EFFORT_LOW) | BIT(EFFORT_MEDIUM) | BIT(EFFORT_HIGH);
    memset(t, 0, sizeof *t);
    if (!model) model = "";
    if (openai) {
        /* The API has a default of its own: a level is sent only when somebody
         * chose one, also to a model with a name fdx does not know. */
        t->levels = three | (takes_xhigh(model) ? BIT(EFFORT_XHIGH) : 0);
        t->ask_out = reasons(model) ? REASONING_OUT : UNKNOWN_OUT;
        t->max_out = ANY_OUT_MAX;
        return;
    }
    int v;
    Family f = claude_version(model, &v);
    t->ask_out = UNKNOWN_OUT;
    t->max_out = ANY_OUT_MAX;
    if (f == NOT_CLAUDE || v < 400) return;
    if (v < 406) {
        t->think = THINK_BUDGET;
        t->can_stop = 1;
        t->stop_max = EFFORT_MAX;
        t->max_out = f == OPUS && v < 405 ? 32000 : 64000;
        t->ask_out = 32000;
        return;
    }
    t->think = THINK_ADAPTIVE;
    t->max_out = ANY_OUT_MAX;
    t->ask_out = CLAUDE_OUT;
    t->levels = three | BIT(EFFORT_MAX) | (v >= 407 ? BIT(EFFORT_XHIGH) : 0);
    t->def = f == OPUS && v == 407 ? EFFORT_XHIGH
           : v >= (f == FABLE ? 502 : 505) ? EFFORT_MEDIUM : EFFORT_HIGH;
    t->can_stop = (f == OPUS || f == SONNET) && v < 505;
    t->stop_max = f == OPUS && v == 500 ? EFFORT_HIGH : EFFORT_MAX;
    t->deep = v >= (f == FABLE ? 501 : 505);
}

/* ---- what the session chose, what an endpoint refused ---- */

static pthread_mutex_t G_mx = PTHREAD_MUTEX_INITIALIZER;
static int g_level, g_think = -1;
static struct { char *url, *model; int what; } g_no[32];
static size_t g_nno;

void effort_pick(int level) {
    pthread_mutex_lock(&G_mx);
    g_level = level;
    pthread_mutex_unlock(&G_mx);
}

void thinking_pick(int on) {
    pthread_mutex_lock(&G_mx);
    g_think = on;
    pthread_mutex_unlock(&G_mx);
}

void session_picks(int *level, int *think) {
    pthread_mutex_lock(&G_mx);
    *level = g_level;
    *think = g_think;
    pthread_mutex_unlock(&G_mx);
}

/* caller holds G_mx */
static int refused_at(const char *url, const char *model) {
    for (size_t i = 0; i < g_nno; i++)
        if (!strcmp(g_no[i].url, url) && !strcmp(g_no[i].model, model)) return (int)i;
    return -1;
}

void effort_refused(const char *url, const char *model, int what) {
    pthread_mutex_lock(&G_mx);
    int i = refused_at(url, model);
    if (i < 0) {
        if (g_nno < sizeof g_no / sizeof *g_no) i = (int)g_nno++;
        else i = 0;                             /* it asks once more then */
        free(g_no[i].url);
        free(g_no[i].model);
        g_no[i].url = xstrdup(url);
        g_no[i].model = xstrdup(model);
        g_no[i].what = 0;
    }
    g_no[i].what |= what;
    pthread_mutex_unlock(&G_mx);
}

static int refusals(const char *url, const char *model) {
    pthread_mutex_lock(&G_mx);
    int i = refused_at(url, model), what = i < 0 ? 0 : g_no[i].what;
    pthread_mutex_unlock(&G_mx);
    return what;
}

/* ---- the terms of a request ---- */

/* a whole number of a variable, or -1 */
static long env_count(const char *name) {
    const char *v = getenv(name);
    char *end;
    if (!v || !isdigit((unsigned char)*v)) return -1;
    long n = strtol(v, &end, 10);
    return *end ? -1 : n;
}

/* The last file that says something for this model decides, in one file the
 * entry of the model before the one for all. */
static int settings_level(const Config *c, const char *model, const ModelThinking *m, int cleared) {
    for (int i = c->nefforts; i > 0; i--) {
        const EffortSetting *s = &c->efforts[i - 1];
        if (!s->level || (cleared && s->model[0] && s->source == PERM_SRC_USER)) continue;
        if (s->model[0] ? !model_same(s->model, model)
                        : s->source == PERM_SRC_USER && m->def == EFFORT_MEDIUM) continue;
        return s->level;
    }
    return EFFORT_NOT;
}

long compact_window_of(const Config *c, const char *model) {
    if (c->autocompact_fixed) return c->autocompact_fixed;
    if (c->autocompact_model[0] && model_same(c->autocompact_model, model)) return c->autocompact_live;
    return compact_window_saved(c, model);
}

long compact_window_saved(const Config *c, const char *model) {
    for (int i = c->nefforts; i > 0; i--) {
        const EffortSetting *s = &c->efforts[i - 1];
        if (s->window && (!s->model[0] || model_same(s->model, model))) return s->window;
    }
    return 0;
}

/* The lowest cap of all files; in one file the entry of the model counts
 * instead of the one for all. */
static int settings_cap(const Config *c, const char *model) {
    int cap = EFFORT_MAX;
    for (int i = 0; i < c->nefforts;) {
        int file = c->efforts[i].file, all = 0, own = 0;
        for (; i < c->nefforts && c->efforts[i].file == file; i++) {
            const EffortSetting *s = &c->efforts[i];
            if (!s->cap) continue;
            if (!s->model[0]) all = s->cap;
            else if (model_same(s->model, model)) own = s->cap;
        }
        int here = own ? own : all;
        if (here && here < cap) cap = here;
    }
    return cap;
}

static int thinking_on(const Config *c, int pick) {
    if (pick >= 0) return pick;
    long n = env_count("MAX_THINKING_TOKENS");
    return n >= 0 ? n > 0 : !c->thinking_off;
}

static int at_most(unsigned levels, int level) {
    while (level > EFFORT_NOT && !(levels & BIT(level))) level--;
    return level;
}

void effort_terms(const EffortAsk *q, EffortTerms *t) {
    ModelThinking m;
    model_thinking(q->model, q->openai, &m);
    memset(t, 0, sizeof *t);
    t->levels = m.levels;
    snprintf(t->model, sizeof t->model, "%s", q->model ? q->model : "");
    int pick, think, no = refusals(q->url, q->model);
    session_picks(&pick, &think);

    const char *env = getenv("CLAUDE_CODE_EFFORT_LEVEL");
    int none = env && (!strcmp(env, "auto") || !strcmp(env, "unset"));
    int from_env = effort_parse(env);
    int sub = q->subagent ? effort_parse(getenv("CLAUDE_CODE_SUBAGENT_EFFORT")) : EFFORT_NOT;
    int flag = q->other_model ? EFFORT_NOT : run_options()->effort;
    int saved = settings_level(q->cfg, q->model, &m, pick == EFFORT_AUTO && !q->other_model);
    const struct { int level; EffortFrom from; } ORDER[] = {
        { from_env, FROM_ENV }, { none ? 0 : q->asked, FROM_FIELD }, { none ? 0 : sub, FROM_FIELD },
        { none || q->other_model || pick < 0 ? 0 : pick, FROM_SESSION }, { none ? 0 : flag, FROM_FLAG },
        { none ? 0 : saved, FROM_SETTINGS }, { none ? 0 : m.def, FROM_DEFAULT },
    };
    for (size_t i = 0; i < sizeof ORDER / sizeof *ORDER && !t->level; i++) {
        t->level = ORDER[i].level;
        t->from = t->level ? ORDER[i].from : FROM_NOWHERE;
    }
    if (q->ultra && m.deep && !from_env && !none && t->level < EFFORT_XHIGH) t->level = EFFORT_XHIGH;
    t->wanted = t->level;
    int cap = settings_cap(q->cfg, q->model);
    /* nothing is sent, so the API's own default counts, and may be too much */
    if (!t->level && cap < (m.def == EFFORT_MEDIUM || q->openai ? EFFORT_MEDIUM : EFFORT_HIGH)) t->level = cap;
    if (t->level > cap) t->level = cap;
    t->level = at_most(m.levels, t->level);

    t->think = m.think;
    t->can_stop = m.think && m.can_stop;
    if (m.think == THINK_ADAPTIVE && (m.levels & BIT(EFFORT_XHIGH)) == 0 &&
        env_on("CLAUDE_CODE_DISABLE_ADAPTIVE_THINKING")) t->think = THINK_BUDGET;
    if (m.think && m.can_stop && !thinking_on(q->cfg, think)) {
        t->stop = 1;
        if (t->level > m.stop_max) t->level = m.stop_max;
    }
    if (env_on("CLAUDE_CODE_DISABLE_THINKING")) { t->think = THINK_NOT; t->stop = 0; }
    if (no & REFUSED_THINKING) { t->think = THINK_NOT; t->stop = 0; }
    if (no & REFUSED_EFFORT) t->level = EFFORT_NOT;
    /* what the settings say that this provider takes: none at all, or these
     * beside the three that everybody knows */
    const ProviderDef *d = provider_def(q->cfg, q->cfg->provider);
    const JVal *takes = d ? j_obj_get(d->reasoning, "efforts") : NULL;
    if (takes && !takes->n) t->level = EFFORT_NOT;
    else if (takes && q->openai) {
        unsigned may = BIT(EFFORT_LOW) | BIT(EFFORT_MEDIUM) | BIT(EFFORT_HIGH);
        for (size_t i = 0; i < takes->n; i++) may |= BIT(effort_parse(j_as_str(takes->items[i], "")));
        t->level = at_most(may, t->level);
    }
    t->summaries = q->cfg->thinking_summaries;

    long out = env_count("CLAUDE_CODE_MAX_OUTPUT_TOKENS");
    t->max_out = out > 0 ? (out > m.max_out ? m.max_out : out) : m.ask_out;
    if (out <= 0 && q->openai && t->level && t->max_out < REASONING_OUT) t->max_out = REASONING_OUT;
    if (t->think == THINK_BUDGET && !t->stop) {
        long n = env_count("MAX_THINKING_TOKENS");
        t->budget = n > 0 ? n : t->max_out - ANSWER_ROOM;
        if (t->budget < BUDGET_MIN) t->budget = BUDGET_MIN;
        if (t->budget >= t->max_out) t->budget = t->max_out - 1;
        if (t->budget < BUDGET_MIN) t->think = THINK_NOT;     /* no room for both */
    }
}

void effort_apply(JVal *req, const EffortTerms *t, int openai) {
    if (openai) {
        if (t->level) j_obj_set(req, "reasoning_effort", j_str(effort_name(t->level)));
        return;
    }
    if (t->level) {
        JVal *o = j_obj();
        j_obj_set(o, "effort", j_str(effort_name(t->level)));
        j_obj_set(req, "output_config", o);
    }
    if (t->think == THINK_NOT) return;
    JVal *o = j_obj();
    if (t->stop) {
        j_obj_set(o, "type", j_str("disabled"));
    } else {
        j_obj_set(o, "type", j_str(t->think == THINK_BUDGET ? "enabled" : "adaptive"));
        if (t->think == THINK_BUDGET) j_obj_set(o, "budget_tokens", j_num((double)t->budget));
        j_obj_set(o, "display", j_str(t->summaries ? "summarized" : "omitted"));
    }
    j_obj_set(req, "thinking", o);
}

/* ---- ultrathink ---- */

#define WORD "ultrathink"

static int part_of_word(char c) { return isalnum((unsigned char)c) || strchr("_/\\.-@$~", c); }

int ultrathink_in(const char *s) {
    if (!s || env_on("CLAUDE_CODE_DISABLE_ULTRATHINK")) return 0;
    if (!strcasestr(s, WORD)) return 0;
    if (*s == '/' || *s == '!') return 1;
    const size_t n = sizeof WORD - 1;
    int depth = 0;
    char quote = 0;
    for (const char *p = s; *p; p++) {
        char before = p == s ? ' ' : p[-1];
        if (quote) {
            if (*p == quote) quote = 0;
        } else if (*p == '"' || *p == '`' || (*p == '\'' && !isalnum((unsigned char)before))) {
            if (strchr(p + 1, *p)) quote = *p;      /* one alone is no quotation */
        } else if (strchr("([{<", *p)) {
            depth++;
        } else if (strchr(")]}>", *p)) {
            if (depth) depth--;
        } else if (!depth && !strncasecmp(p, WORD, n) && !part_of_word(before)) {
            const char *end = p + n;
            if (*end == '.' || *end == '-') end++;  /* the end of a sentence, a dash */
            if (!*end || !part_of_word(*end)) return 2;
        }
    }
    return 1;
}

/* ---- thinking blocks ---- */

int thinking_strip(JVal *msgs) {
    int gone = 0;
    for (size_t i = 0; msgs && i < msgs->n; i++) {
        JVal *c = j_obj_get(msgs->items[i], "content");
        if (!c || c->t != J_ARR) continue;
        size_t left = 0;
        for (size_t k = 0; k < c->n; k++) {
            const char *type = j_as_str(j_obj_get(c->items[k], "type"), "");
            if (!strcmp(type, "thinking") || !strcmp(type, "redacted_thinking")) {
                j_free(c->items[k]);
                gone++;
            } else {
                c->items[left++] = c->items[k];
            }
        }
        c->n = left;
        if (!left) {                    /* a message may not be empty */
            JVal *b = j_obj();
            j_obj_set(b, "type", j_str("text"));
            j_obj_set(b, "text", j_str("(no text)"));
            j_arr_add(c, b);
        }
    }
    return gone;
}
