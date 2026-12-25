/* fdx - provider_registry.c: /model catalog (see provider_registry.h). */
#include "provider_registry.h"
#include "codex.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Model ids are catalog suggestions, not a hard-coded allowlist: the
 * provider accepts whatever id the endpoint serves. Availability is shown
 * from the API-key env var at runtime. */
static const ProviderModel CATALOG[] = {
    /* https://code.claude.com/docs/en/model-config (2026-12-25): what the short
     * names mean at Anthropic's own address, and the window there. Behind
     * another address model_window_at() has the say. */
    { "anthropic", "Anthropic", "claude-opus-5-6",
      "flagship coding model",
      "ANTHROPIC_API_KEY", "https://api.anthropic.com", PROV_DIALECT_ANTHROPIC,
      1000000 },
    { "anthropic", "Anthropic", "claude-sonnet-5-6",
      "lighter coding tasks",
      "ANTHROPIC_API_KEY", "https://api.anthropic.com", PROV_DIALECT_ANTHROPIC,
      1000000 },
    { "anthropic", "Anthropic", "claude-haiku-5-5",
      "fast, for simple tasks",
      "ANTHROPIC_API_KEY", "https://api.anthropic.com", PROV_DIALECT_ANTHROPIC,
      1000000 },
    { "anthropic", "Anthropic", "claude-fable-5-2",
      "hardest and longest tasks",
      "ANTHROPIC_API_KEY", "https://api.anthropic.com", PROV_DIALECT_ANTHROPIC,
      1000000 },
    /* the ones before: a gateway without a "dialect" is asked in that of its model here */
    { "anthropic", "Anthropic", "claude-opus-5-5",
      "an earlier Opus",
      "ANTHROPIC_API_KEY", "https://api.anthropic.com", PROV_DIALECT_ANTHROPIC,
      1000000 },
    { "anthropic", "Anthropic", "claude-sonnet-5",
      "an earlier Sonnet",
      "ANTHROPIC_API_KEY", "https://api.anthropic.com", PROV_DIALECT_ANTHROPIC,
      1000000 },
    { "xai", "xAI", "grok-4",
      "flagship",
      "XAI_API_KEY", "https://api.x.ai/v1", PROV_DIALECT_OPENAI,
      131072 },
    { "opencode", "OpenCode", "default",
      "configured default",
      "OPENCODE_API_KEY", "https://opencode.ai/zen/v1", PROV_DIALECT_OPENAI,
      0 },
    { "openai", "OpenAI", "gpt-5",
      "flagship",
      "OPENAI_API_KEY", "https://api.openai.com/v1", PROV_DIALECT_OPENAI,
      128000 },
    { "gemini", "Google", "gemini-2.5-pro",
      "flagship",
      "GEMINI_API_KEY",
      "https://generativelanguage.googleapis.com/v1beta/openai",
      PROV_DIALECT_OPENAI, 1000000 },
    { "mock", "Built-in", "default",
      "simulated backend · no key needed",
      NULL, "", PROV_DIALECT_MOCK, 0 },
    /* behind the mock one: "default" alone means that. Which models there are
     * depends on the plan, so none is named here. */
    { "chatgpt", "ChatGPT", "default",
      "the first model of your plan",
      "CODEX_API_KEY", CODEX_BASE_URL, PROV_DIALECT_CODEX, 0 },
};

const ProviderModel *provider_catalog(size_t *n) {
    if (n) *n = sizeof CATALOG / sizeof CATALOG[0];
    return CATALOG;
}

/* fdx's names of old for two of them */
static const char *of_now(const char *provider) {
    return !provider ? NULL : !strcmp(provider, "google") ? "gemini" : !strcmp(provider, "codex") ? "chatgpt" : provider;
}

const ProviderModel *provider_catalog_find(const char *spec) {
    if (!spec || !*spec) return NULL;
    size_t n = 0;
    const ProviderModel *c = provider_catalog(&n);
    for (size_t i = 0; i < n; i++)
        if (strcmp(c[i].model, spec) == 0) return &c[i];
    const char *slash = strchr(spec, '/');
    if (slash) {
        char vendor[64];
        snprintf(vendor, sizeof vendor, "%.*s", (int)(slash - spec), spec);
        for (size_t i = 0; i < n; i++)
            if (!strcmp(c[i].provider, of_now(vendor)) && !strcmp(c[i].model, slash + 1)) return &c[i];
    }
    return NULL;
}

/* "opus" and "opus[1m]" mean the same: these models have that window anyway */
static size_t name_length(const char *spec) {
    size_t n = strlen(spec);
    return n > 4 && !strcasecmp(spec + n - 4, "[1m]") ? n - 4 : n;
}

int provider_model_alias(const char *spec) {
    size_t n = name_length(spec);
    static const char *const ALIASES[] = { "opus", "sonnet", "haiku", "fable", "best", NULL };
    for (int i = 0; ALIASES[i]; i++) if (strlen(ALIASES[i]) == n && !strncasecmp(spec, ALIASES[i], n)) return 1;
    return 0;
}

const char *provider_alias_model(const char *provider, const char *alias) {
    char plain[32];
    snprintf(plain, sizeof plain, "%.*s", (int)name_length(alias), alias);
    alias = strcasecmp(plain, "best") ? plain : "opus";
    if (!strcmp(provider, "anthropic")) {           /* ANTHROPIC_DEFAULT_OPUS_MODEL and so on */
        char name[64] = "ANTHROPIC_DEFAULT_";
        size_t n0 = strlen(name);
        for (const char *p = alias; *p && n0 < 40; p++) name[n0++] = (char)toupper((unsigned char)*p);
        snprintf(name + n0, sizeof name - n0, "_MODEL");
        const char *own = getenv(name);
        if (own && *own && !strchr(own, '[')) return own;
    }
    size_t n = 0;
    const ProviderModel *c = provider_catalog(&n);
    for (size_t i = 0; i < n; i++)
        if (!strcmp(c[i].provider, provider) && strcasestr(c[i].model, alias)) return c[i].model;
    return NULL;
}

const char *provider_claude_model(const char *provider, const char *spec) {
    if (strcmp(provider, "anthropic")) return NULL;
    if (provider_model_alias(spec)) return provider_alias_model(provider, spec);
    if (strchr(spec, '[')) {        /* the name alone, of a model that has this window anyway */
        size_t n = 0, len = name_length(spec);
        const ProviderModel *c = provider_catalog(&n);
        for (size_t i = 0; i < n; i++)
            if (!strcmp(c[i].provider, provider) && strlen(c[i].model) == len && !strncmp(c[i].model, spec, len)) return c[i].model;
        return NULL;
    }
    if (!strncmp(spec, "claude-", 7)) return spec;
    /* a gateway has names of its own */
    return *spec && provider_env_base(provider) && strcmp(spec, "opusplan") &&
           strcmp(spec, "default") ? spec : NULL;
}

const ProviderModel *provider_catalog_match(const char *provider, const char *model) {
    size_t n = 0;
    const ProviderModel *c = provider_catalog(&n), *first = NULL;
    provider = of_now(provider);
    for (size_t i = 0; provider && i < n; i++) {
        if (strcmp(c[i].provider, provider) != 0) continue;
        if (model && !strcmp(c[i].model, model)) return &c[i];
        if (!first) first = &c[i];
    }
    if (first) return first;
    /* "default" is the unset model, not a request for a catalog entry */
    if (!model || !strcmp(model, "default")) return NULL;
    const ProviderModel *pm = provider_catalog_find(model);
    return pm && pm->dialect != PROV_DIALECT_MOCK ? pm : NULL;
}

ProviderDialect provider_dialect_resolve(const char *provider, const char *model,
                                         const char *explicit_dialect) {
    if (explicit_dialect && *explicit_dialect) {
        if (!strcmp(explicit_dialect, "anthropic")) return PROV_DIALECT_ANTHROPIC;
        if (!strcmp(explicit_dialect, "openai")) return PROV_DIALECT_OPENAI;
        if (!strcmp(explicit_dialect, "codex")) return PROV_DIALECT_CODEX;
        if (!strcmp(explicit_dialect, "mock")) return PROV_DIALECT_MOCK;
    }
    if (provider && !strcmp(provider, "mock")) return PROV_DIALECT_MOCK;
    if (provider && (!strcmp(provider, "chatgpt") || !strcmp(provider, "codex"))) return PROV_DIALECT_CODEX;
    const ProviderModel *pm = provider_catalog_match(provider, model);
    if (pm) return pm->dialect;
    return PROV_DIALECT_OPENAI;
}
