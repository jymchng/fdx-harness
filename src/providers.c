/* fdx - providers.c: see providers.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "providers.h"
#include "agent/provider_registry.h"
#include "util.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The same as OnlyBash's: names, addresses, variables. baseUrl follows the
 * API: the OpenAI ones have the version in it, Anthropic's does not. */
static const char BUILT_IN[] =
"{\"anthropic\":{\"title\":\"Anthropic\",\"api\":\"anthropic\",\"aliases\":[\"claude\"],"
  "\"baseUrl\":\"https://api.anthropic.com\",\"apiKeyEnv\":[\"ANTHROPIC_API_KEY\"],\"discoverModels\":true},"
"\"openai\":{\"title\":\"OpenAI\",\"api\":\"openai\",\"baseUrl\":\"https://api.openai.com/v1\","
  "\"apiKeyEnv\":[\"OPENAI_API_KEY\"],\"discoverModels\":true},"
"\"chatgpt\":{\"title\":\"ChatGPT subscription\",\"api\":\"codex\",\"auth\":\"chatgpt-oauth\","
  "\"aliases\":[\"chatgpt-oauth\",\"codex\"],\"baseUrl\":\"https://chatgpt.com/backend-api/codex\",\"discoverModels\":true},"
"\"opencode\":{\"title\":\"OpenCode Zen\",\"api\":\"openai\",\"aliases\":[\"opencode-zen\",\"zen\"],"
  "\"baseUrl\":\"https://opencode.ai/zen/v1\",\"apiKeyEnv\":[\"OPENCODE_API_KEY\"],\"discoverModels\":true},"
"\"commandcode\":{\"title\":\"Command Code\",\"api\":\"openai\",\"aliases\":[\"command-code\"],"
  "\"baseUrl\":\"https://api.commandcode.ai/provider/v1\",\"apiKeyEnv\":[\"COMMANDCODE_API_KEY\"],\"discoverModels\":true},"
"\"gemini\":{\"title\":\"Google Gemini\",\"api\":\"openai\",\"aliases\":[\"google\"],"
  "\"baseUrl\":\"https://generativelanguage.googleapis.com/v1beta/openai\","
  "\"apiKeyEnv\":[\"GEMINI_API_KEY\",\"GOOGLE_API_KEY\"],\"discoverModels\":true},"
"\"xai\":{\"title\":\"xAI\",\"api\":\"openai\",\"aliases\":[\"grok\"],\"baseUrl\":\"https://api.x.ai/v1\","
  "\"apiKeyEnv\":[\"XAI_API_KEY\"],\"discoverModels\":true},"
"\"mistral\":{\"title\":\"Mistral\",\"api\":\"openai\",\"baseUrl\":\"https://api.mistral.ai/v1\","
  "\"apiKeyEnv\":[\"MISTRAL_API_KEY\"],\"discoverModels\":true},"
"\"deepseek\":{\"title\":\"DeepSeek\",\"api\":\"openai\",\"baseUrl\":\"https://api.deepseek.com/v1\","
  "\"apiKeyEnv\":[\"DEEPSEEK_API_KEY\"],\"discoverModels\":true,"
  "\"reasoning\":{\"replay\":\"reasoning_content\",\"efforts\":[\"low\",\"high\",\"max\"],"
  "\"off\":{\"thinking\":{\"type\":\"disabled\"}}}},"
"\"groq\":{\"title\":\"Groq\",\"api\":\"openai\",\"baseUrl\":\"https://api.groq.com/openai/v1\","
  "\"apiKeyEnv\":[\"GROQ_API_KEY\"],\"discoverModels\":true},"
"\"openrouter\":{\"title\":\"OpenRouter\",\"api\":\"openai\",\"baseUrl\":\"https://openrouter.ai/api/v1\","
  "\"apiKeyEnv\":[\"OPENROUTER_API_KEY\"],\"discoverModels\":true},"
"\"together\":{\"title\":\"Together AI\",\"api\":\"openai\",\"baseUrl\":\"https://api.together.xyz/v1\","
  "\"apiKeyEnv\":[\"TOGETHER_API_KEY\"],\"discoverModels\":true},"
"\"fireworks\":{\"title\":\"Fireworks AI\",\"api\":\"openai\",\"baseUrl\":\"https://api.fireworks.ai/inference/v1\","
  "\"apiKeyEnv\":[\"FIREWORKS_API_KEY\"],\"discoverModels\":true},"
"\"cerebras\":{\"title\":\"Cerebras\",\"api\":\"openai\",\"baseUrl\":\"https://api.cerebras.ai/v1\","
  "\"apiKeyEnv\":[\"CEREBRAS_API_KEY\"],\"discoverModels\":true},"
"\"moonshot\":{\"title\":\"Moonshot AI\",\"api\":\"openai\",\"aliases\":[\"kimi\"],\"baseUrl\":\"https://api.moonshot.ai/v1\","
  "\"apiKeyEnv\":[\"MOONSHOT_API_KEY\"],\"discoverModels\":true},"
"\"azure\":{\"title\":\"Azure OpenAI\",\"api\":\"openai\",\"aliases\":[\"azure-openai\"],"
  "\"apiKeyEnv\":[\"AZURE_OPENAI_API_KEY\"],\"authHeader\":\"api-key\",\"discoverModels\":false},"
"\"ollama\":{\"title\":\"Ollama\",\"api\":\"openai\",\"auth\":\"none\",\"local\":true,"
  "\"baseUrl\":\"http://localhost:11434/v1\",\"discoverModels\":true,\"start\":\"ollama serve\"},"
"\"lmstudio\":{\"title\":\"LM Studio\",\"api\":\"openai\",\"auth\":\"none\",\"local\":true,\"aliases\":[\"lm-studio\"],"
  "\"baseUrl\":\"http://localhost:1234/v1\",\"discoverModels\":true,\"start\":\"lms server start\"},"
"\"vllm\":{\"title\":\"vLLM\",\"api\":\"openai\",\"auth\":\"optional\",\"local\":true,"
  "\"baseUrl\":\"http://localhost:8000/v1\",\"apiKeyEnv\":[\"VLLM_API_KEY\"],\"discoverModels\":true,"
  "\"start\":\"vllm serve MODEL\"},"
"\"llamacpp\":{\"title\":\"llama.cpp server\",\"api\":\"openai\",\"auth\":\"none\",\"local\":true,"
  "\"aliases\":[\"llama.cpp\",\"llama-cpp\"],\"baseUrl\":\"http://localhost:8080/v1\",\"discoverModels\":true,"
  "\"start\":\"llama-server -m MODEL.gguf\"},"
"\"openai-compatible\":{\"title\":\"Any OpenAI-compatible endpoint (set baseUrl)\",\"api\":\"openai\","
  "\"auth\":\"optional\",\"aliases\":[\"compatible\",\"openai_compatible\",\"custom\"],\"discoverModels\":true},"
"\"mock\":{\"title\":\"Simulated model\",\"api\":\"mock\",\"auth\":\"none\",\"hidden\":true}}";

struct ProviderSet {
    JVal *all;
    size_t n;
    ProviderDef *v;                      /* by name */
    /* how it was made: the same again is the same set, and is not reported again */
    const ProviderSet *under;
    char *text;
    int narrow;
    char *held;
    const ProviderSet *older;
};

typedef enum { F_TEXT, F_BOOL, F_TEXTS, F_LIST, F_OBJECT } FieldKind;
static const struct { const char *name; FieldKind kind; int project; } FIELDS[] = {
    { "title", F_TEXT, 0 }, { "api", F_TEXT, 0 }, { "baseUrl", F_TEXT, 0 }, { "auth", F_TEXT, 0 },
    { "apiKey", F_TEXT, 0 }, { "apiKeyEnv", F_TEXTS, 0 }, { "apiKeyHelper", F_TEXT, 0 }, { "authHeader", F_TEXT, 0 },
    { "headers", F_OBJECT, 0 }, { "promptCache", F_TEXT, 0 }, { "reasoning", F_OBJECT, 0 }, { "model", F_TEXT, 1 },
    { "models", F_LIST, 1 }, { "discoverModels", F_BOOL, 1 }, { "modelPricing", F_OBJECT, 0 }, { "aliases", F_LIST, 0 },
    { "local", F_BOOL, 0 }, { "start", F_TEXT, 0 }, { "hidden", F_BOOL, 1 }, { "disabled", F_BOOL, 1 },
    { "$comment", F_LIST, 1 },
};
#define NFIELDS (int)(sizeof FIELDS / sizeof *FIELDS)

/* fdx's older spellings: base_url, api_key_env ... and "dialect" for "api" */
static int field_of(const char *key) {
    char name[40];
    size_t k = 0;
    for (const char *p = key; *p && k < sizeof name - 1; p++)
        name[k++] = *p == '_' && p[1] ? (char)toupper((unsigned char)*++p) : *p;
    name[k] = 0;
    const char *is = strcmp(name, "dialect") ? name : "api";
    for (int i = 0; i < NFIELDS; i++) if (!strcmp(FIELDS[i].name, is)) return i;
    return -1;
}

static int text_list(const JVal *v) {
    if (v->t != J_ARR) return 0;
    for (size_t i = 0; i < v->n; i++) if (v->items[i]->t != J_STR) return 0;
    return 1;
}

/* a header that a request can carry: no second line hidden in it */
static int header_ok(const char *name, const char *value) {
    if (!*name) return 0;
    for (const char *p = name; *p; p++) if (!isalnum((unsigned char)*p) && !strchr("!#$%&'*+-.^_`|~", *p)) return 0;
    for (const char *p = value; *p; p++) if ((unsigned char)*p < 32 && *p != '\t') return 0;
    return 1;
}

static void one_of(Sb *out, const char *id, const char *field, const char *val, int fold, const char *const *want) {
    if (!*val) return;
    for (int i = 0; want[i]; i++) if (fold ? !strcasecmp(val, want[i]) : !strcmp(val, want[i])) return;
    sb_addf(out, "providers.%s.%s: \"%.60s\" is not valid (want ", id, field, val);
    for (int i = 0; want[i]; i++) sb_addf(out, "%s%s", i ? ", " : "", want[i]);
    sb_add(out, ")\n");
}

/* One field: 1 = it can be used. The rest is said in `out`. */
static const char *kind_of(const JVal *v) {
    return v->t == J_STR ? "text" : v->t == J_NUM ? "number" : v->t == J_BOOL ? "true or false" : v->t == J_ARR ? "list" :
           v->t == J_OBJ ? "object" : "null";
}

static int field_ok(Sb *out, const char *id, int f, const char *key, const JVal *v) {
    static const char *const API[] = { "openai", "anthropic", "codex", NULL };
    static const char *const AUTH[] = { "apiKey", "optional", "none", "chatgpt-oauth", NULL };
    static const char *const CACHE[] = { "auto", "cache_control", "key", "off", NULL };
    static const char *const REPLAY[] = { "none", "reasoning_content", "thinking", NULL };
    static const char *const LEVEL[] = { "low", "medium", "high", "xhigh", "max", NULL };
    size_t before = out->len;
    if (f < 0) { sb_addf(out, "unknown field providers.%s.%.60s\n", id, key); return 0; }
    const char *name = FIELDS[f].name, *want = NULL;
    switch (FIELDS[f].kind) {
        case F_TEXT:   if (v->t != J_STR) want = "a text in quotes"; break;
        case F_BOOL:   if (v->t != J_BOOL) want = "true or false"; break;
        case F_TEXTS:  if (v->t != J_STR && !text_list(v)) want = "a string or an array of strings"; break;
        case F_LIST:   if (!text_list(v) && !(v->t == J_STR && *name == '$')) want = "an array of strings"; break;
        case F_OBJECT: if (v->t != J_OBJ) want = "an object, { ... }"; break;
    }
    const JVal *is = v;
    for (size_t i = 0; !want && !strcmp(name, "headers") && i < v->n; i++)
        if (v->items[i]->t != J_STR) { want = "a text in quotes"; is = v->items[i]; }
    if (want) { sb_addf(out, "providers.%s.%s: want %s, not %s\n", id, name, want, kind_of(is)); return 0; }
    const char *text = j_as_str(v, "");
    if (!strcmp(name, "api")) one_of(out, id, name, text, 1, API);
    else if (!strcmp(name, "auth")) one_of(out, id, name, text, 1, AUTH);
    else if (!strcmp(name, "promptCache")) one_of(out, id, name, text, 1, CACHE);
    else if (!strcmp(name, "baseUrl") && *text && strncmp(text, "http://", 7) && strncmp(text, "https://", 8))
        sb_addf(out, "providers.%s.baseUrl: \"%.80s\" is not valid (want an http:// or https:// URL)\n", id, text);
    else if (!strcmp(name, "authHeader") && *text && !header_ok(text, ""))
        sb_addf(out, "providers.%s.authHeader: this is not the name of a header\n", id);
    else if (!strcmp(name, "apiKey") && strpbrk(text, "\r\n"))
        sb_addf(out, "providers.%s.apiKey: a key has one line\n", id);
    else if (!strcmp(name, "headers")) {
        for (size_t i = 0; i < v->n; i++)
            if (!header_ok(v->keys[i], v->items[i]->str))
                sb_addf(out, "providers.%s.headers: number %zu is not a header\n", id, i + 1);
    } else if (!strcmp(name, "reasoning")) {
        one_of(out, id, "reasoning.replay", j_as_str(j_obj_get(v, "replay"), ""), 0, REPLAY);
        const JVal *e = j_obj_get(v, "efforts"), *off = j_obj_get(v, "off");
        if (e && !text_list(e)) sb_addf(out, "providers.%s.reasoning.efforts: want an array of strings\n", id);
        for (size_t i = 0; e && text_list(e) && i < e->n; i++) one_of(out, id, "reasoning.efforts", e->items[i]->str, 0, LEVEL);
        if (off && off->t != J_OBJ) sb_addf(out, "providers.%s.reasoning.off: want an object, { ... }\n", id);
    }
    return out->len == before;
}

/* [a-z0-9][a-z0-9._-]*, in small letters */
static int slug(const char *in, char *out, size_t n) {
    while (isspace((unsigned char)*in)) in++;
    size_t len = strlen(in);
    while (len && isspace((unsigned char)in[len - 1])) len--;
    if (!len || len >= n) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)tolower((unsigned char)in[i]);
        if (ch > 127 || (!isalnum(ch) && (!i || !strchr("._-", ch)))) return 0;
        out[i] = (char)ch;
    }
    out[len] = 0;
    return 1;
}

char *provider_check(const JVal *providers) {
    Sb out;
    sb_init(&out);
    if (providers && providers->t != J_OBJ) sb_add(&out, "providers: want an object, { ... }\n");
    for (size_t i = 0; providers && providers->t == J_OBJ && i < providers->n; i++) {
        char id[FDX_PROVIDER_ID_MAX];
        const JVal *d = providers->items[i];
        if (!slug(providers->keys[i], id, sizeof id))
            sb_addf(&out, "providers.%.60s: a name has the letters a-z, digits, '.', '_' and '-'\n", providers->keys[i]);
        else if (d->t != J_OBJ) sb_addf(&out, "providers.%s: want an object, { ... }\n", id);
        else for (size_t k = 0; k < d->n; k++) field_ok(&out, id, field_of(d->keys[k]), d->keys[k], d->items[k]);
    }
    if (out.len) return out.s;
    sb_free(&out);
    return NULL;
}

/* ---- layers ---- */

static JVal *copy_of(const JVal *v) {
    char *s = j_dump(v);
    JVal *c = s ? j_parse(s, strlen(s)) : NULL;
    free(s);
    return c;
}

/* The keys of `v` on top of the object `name` of `to`. */
static void lay_over(JVal *to, const char *name, const JVal *v) {
    JVal *have = j_obj_get(to, name);
    if (!have) { j_obj_set(to, name, copy_of(v)); return; }
    for (size_t i = 0; i < v->n; i++) j_obj_set(have, v->keys[i], copy_of(v->items[i]));
}

static void lay_field(JVal *to, int f, const JVal *v) {
    const char *name = FIELDS[f].name;
    switch (FIELDS[f].kind) {
        case F_TEXT:                                    /* "" sets nothing */
            if (!*v->str) return;
            if (!strcmp(name, "api") || !strcmp(name, "promptCache")) {
                char low[24];
                snprintf(low, sizeof low, "%s", v->str);
                for (char *p = low; *p; p++) *p = (char)tolower((unsigned char)*p);
                j_obj_set(to, name, j_str(low));
                return;
            }
            break;
        case F_BOOL:                                    /* hidden and disabled stay so */
            if (strcmp(name, "discoverModels") && !v->boolean) return;
            break;
        case F_TEXTS: case F_LIST:
            if (v->t == J_STR) {
                if (!*v->str) return;
                JVal *one = j_arr();
                j_arr_add(one, j_str(v->str));
                j_obj_set(to, name, one);
                return;
            }
            if (!v->n) return;
            break;
        case F_OBJECT:
            lay_over(to, name, v);
            return;
    }
    j_obj_set(to, name, copy_of(v));
}

static const char *text_at(const JVal *o, const char *key) { return j_as_str(j_obj_get(o, key), ""); }

static int by_id(const void *a, const void *b) {
    return strcmp(((const ProviderDef *)a)->id, ((const ProviderDef *)b)->id);
}

/* The definitions point into s->all. */
static void define(ProviderSet *s) {
    s->n = s->all->n;
    s->v = xcalloc(s->n + 1, sizeof *s->v);
    for (size_t i = 0; i < s->n; i++) {
        const JVal *o = s->all->items[i];
        const char *auth = text_at(o, "auth"), *title = text_at(o, "title");
        s->v[i] = (ProviderDef){
            .id = s->all->keys[i], .title = *title ? title : s->all->keys[i], .api = text_at(o, "api"),
            .base_url = text_at(o, "baseUrl"), .api_key = text_at(o, "apiKey"), .api_key_helper = text_at(o, "apiKeyHelper"),
            .auth_header = text_at(o, "authHeader"), .model = text_at(o, "model"), .start = text_at(o, "start"),
            .prompt_cache = text_at(o, "promptCache"),
            .auth = !strcasecmp(auth, "optional") ? PROV_AUTH_OPTIONAL : !strcasecmp(auth, "none") ? PROV_AUTH_NONE
                  : !strcasecmp(auth, "chatgpt-oauth") ? PROV_AUTH_CHATGPT : PROV_AUTH_KEY,
            .discover = j_as_bool(j_obj_get(o, "discoverModels"), 0), .local = j_as_bool(j_obj_get(o, "local"), 0),
            .hidden = j_as_bool(j_obj_get(o, "hidden"), 0), .disabled = j_as_bool(j_obj_get(o, "disabled"), 0),
            .own_url = j_as_bool(j_obj_get(o, "\1url"), 0), .own = j_as_bool(j_obj_get(o, "\1own"), 0),
            .api_key_env = j_obj_get(o, "apiKeyEnv"), .models = j_obj_get(o, "models"), .aliases = j_obj_get(o, "aliases"),
            .headers = j_obj_get(o, "headers"), .pricing = j_obj_get(o, "modelPricing"), .reasoning = j_obj_get(o, "reasoning"),
        };
    }
    qsort(s->v, s->n, sizeof *s->v, by_id);
}

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static const ProviderSet *g_sets;                       /* all there are; a session has a few */

static const ProviderSet *built_in(void) {
    static ProviderSet s;
    pthread_mutex_lock(&g_mx);
    if (!s.all) {
        s.all = j_parse(BUILT_IN, sizeof BUILT_IN - 1);
        define(&s);
    }
    pthread_mutex_unlock(&g_mx);
    return &s;
}

JVal *provider_built_in(void) {
    JVal *o = j_obj();
    j_obj_set(o, "providers", j_parse(BUILT_IN, sizeof BUILT_IN - 1));
    return o;
}

static const ProviderSet *set_of(const Config *c) { return c && c->provs ? c->provs : built_in(); }

/* fdx called two of them otherwise. One with an address of its own is another provider. */
static const char *name_of_old(const char *id, const JVal *def) {
    if (!strcmp(id, "google")) return "gemini";
    return !strcmp(id, "codex") && !j_obj_get(def, "baseUrl") && !j_obj_get(def, "base_url") ? "chatgpt" : id;
}

const ProviderSet *provider_set_merge(const ProviderSet *under, const JVal *providers, int narrow, const char **held_out) {
    const char *none;
    if (!held_out) held_out = &none;
    *held_out = "";
    if (!under) under = built_in();
    if (!providers) return under;
    char *text = j_dump(providers);
    pthread_mutex_lock(&g_mx);
    for (const ProviderSet *s = g_sets; s; s = s->older)
        if (s->under == under && s->narrow == narrow && !strcmp(s->text, text)) {
            pthread_mutex_unlock(&g_mx);
            free(text);
            *held_out = s->held ? s->held : "";
            return s;
        }
    ProviderSet *s = xcalloc(1, sizeof *s);
    s->under = under;
    s->text = text;
    s->narrow = narrow;
    s->all = copy_of(under->all);
    Sb bad, held;
    sb_init(&bad);
    sb_init(&held);
    if (providers->t != J_OBJ) sb_add(&bad, "providers: want an object, { ... }\n");
    for (size_t i = 0; providers->t == J_OBJ && i < providers->n; i++) {
        char id[FDX_PROVIDER_ID_MAX];
        const JVal *d = providers->items[i];
        if (!slug(providers->keys[i], id, sizeof id) || d->t != J_OBJ) {
            sb_addf(&bad, "providers.%.60s: not a provider: a name of a-z, digits, '.', '_' and '-', and { ... }\n",
                    providers->keys[i]);
            continue;
        }
        const char *now = name_of_old(id, d);
        if (now != id) snprintf(id, sizeof id, "%s", now);
        JVal *to = j_obj_get(s->all, id);
        if (!to && narrow) {
            sb_addf(&held, "%sproviders.%s", held.len ? ", " : "", id);
            continue;
        }
        if (!to) j_obj_set(s->all, id, to = j_obj());
        for (size_t k = 0; k < d->n; k++) {
            int f = field_of(d->keys[k]);
            if (narrow && f >= 0 && !FIELDS[f].project) {
                sb_addf(&held, "%sproviders.%s.%s", held.len ? ", " : "", id, FIELDS[f].name);
                continue;
            }
            if (!field_ok(&bad, id, f, d->keys[k], d->items[k])) continue;
            lay_field(to, f, d->items[k]);
            if (!strcmp(FIELDS[f].name, "baseUrl") && *d->items[k]->str) j_obj_set(to, "\1url", j_bool(1));
        }
        j_obj_set(to, "\1own", j_bool(1));
    }
    if (held.len) s->held = held.s;
    else sb_free(&held);
    define(s);
    s->older = g_sets;
    g_sets = s;
    pthread_mutex_unlock(&g_mx);
    for (char *p = bad.s; p && *p; ) {
        size_t n = strcspn(p, "\n");
        fprintf(stderr, "fdx: %.*s\n", (int)n, p);
        p += n + (p[n] == '\n');
    }
    sb_free(&bad);
    *held_out = s->held ? s->held : "";
    return s;
}

/* ---- asking ---- */

const ProviderDef *provider_def(const Config *c, const char *name) {
    char id[FDX_PROVIDER_ID_MAX];
    if (!name || !slug(name, id, sizeof id)) return NULL;
    const ProviderSet *s = set_of(c);
    for (size_t i = 0; i < s->n; i++)
        if (!strcmp(s->v[i].id, id)) return s->v[i].disabled ? NULL : &s->v[i];
    for (size_t i = 0; i < s->n; i++)
        for (size_t k = 0; s->v[i].aliases && !s->v[i].disabled && k < s->v[i].aliases->n; k++)
            if (!strcasecmp(s->v[i].aliases->items[k]->str, id)) return &s->v[i];
    return NULL;
}

int provider_canonical(const Config *c, const char *name, char *out, size_t n) {
    const ProviderDef *d = provider_def(c, name);
    char id[FDX_PROVIDER_ID_MAX];
    snprintf(out, n, "%s", d ? d->id : slug(name, id, sizeof id) ? id : name);
    return d != NULL;
}

const ProviderDef *provider_visible(const Config *c, size_t i) {
    const ProviderSet *s = set_of(c);
    for (size_t k = 0; k < s->n; k++)
        if (!s->v[k].hidden && !s->v[k].disabled && !i--) return &s->v[k];
    return NULL;
}

const ProviderDef *provider_of_model(const Config *c, const char *spec, const char **model) {
    const char *slash = strchr(spec, '/');
    char name[FDX_PROVIDER_ID_MAX];
    if (!slash || slash == spec || !slash[1] || (size_t)(slash - spec) >= sizeof name) return NULL;
    snprintf(name, sizeof name, "%.*s", (int)(slash - spec), spec);
    const ProviderDef *d = provider_def(c, name);
    if (d) *model = slash + 1;
    return d;
}

int provider_key_required(const ProviderDef *d) { return d->auth == PROV_AUTH_KEY && strcmp(d->api, "mock"); }

int provider_key_env(const Config *c, const char *name) {
    const ProviderSet *s = set_of(c);
    for (size_t i = 0; i < s->n; i++)
        for (size_t k = 0; s->v[i].api_key_env && k < s->v[i].api_key_env->n; k++)
            if (!strcmp(s->v[i].api_key_env->items[k]->str, name)) return 1;
    return 0;
}

const char *provider_base(const Config *c, const ProviderDef *d) {
    if (c->provider_base_url[0]) {
        const ProviderDef *now = provider_def(c, c->provider);
        if (now == d) return c->provider_base_url;
    }
    const char *env = provider_env_base(d->id);         /* ANTHROPIC_BASE_URL */
    return env ? env : d->base_url;
}
