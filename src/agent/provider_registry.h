/* fdx - provider_registry.h: the model/provider catalog behind /model.
 *
 * The catalog is descriptive: it lists the providers fdx knows how to talk
 * to and a suggested model for each. Availability is decided at runtime
 * from the provider's API-key environment variable. Actual HTTP execution
 * lives in the provider implementation, never in the TUI. */
#ifndef FDX_PROVIDER_REGISTRY_H
#define FDX_PROVIDER_REGISTRY_H

#include <strings.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    PROV_DIALECT_MOCK = 0,
    PROV_DIALECT_ANTHROPIC,   /* Messages API */
    PROV_DIALECT_OPENAI,    /* OpenAI-compatible chat completions */
    PROV_DIALECT_CODEX      /* the Responses API of a ChatGPT subscription; the
                             * conversation is kept as for PROV_DIALECT_OPENAI */
} ProviderDialect;

typedef struct {
    const char *provider;   /* stable id: anthropic, xai, opencode, ... */
    const char *label;      /* display name */
    const char *model;      /* suggested model id */
    const char *desc;       /* one-line description */
    const char *key_env;    /* API-key env var, NULL for the mock */
    const char *base_url;   /* default endpoint */
    ProviderDialect dialect;
    long context_limit;     /* context window in tokens, 0 = unknown */
} ProviderModel;

const ProviderModel *provider_catalog(size_t *n);
/* find an entry by "provider/model" (or by model alone); NULL if absent */
const ProviderModel *provider_catalog_find(const char *spec);
/* Catalog entry that describes how to reach `provider` when it serves
 * `model`: the exact pair, else the provider's first entry (any model id is
 * allowed). A provider outside the catalog matches on the model id alone.
 * NULL when nothing matches. */
const ProviderModel *provider_catalog_match(const char *provider, const char *model);
/* Is it one of Claude Code's short names (opus, sonnet, haiku, fable, best; also with [1m])? */
int provider_model_alias(const char *spec);
/* The model of `provider` that such a name means, or NULL. */
const char *provider_alias_model(const char *provider, const char *alias);
/* The model that a settings file of Claude Code asks for: used when `provider`
 * serves Claude models under these names. NULL keeps the one there is. */
const char *provider_claude_model(const char *provider, const char *spec);
/* ANTHROPIC_BASE_URL, for that provider only, or NULL: it stands in for the
 * address of the catalog, an address given to fdx itself goes first. */
static inline const char *provider_env_base(const char *provider) {
    const char *url = strcmp(provider, "anthropic") ? NULL : getenv("ANTHROPIC_BASE_URL");
    return url && *url ? url : NULL;
}
static inline const char *provider_dialect_name(ProviderDialect d) {
    return d == PROV_DIALECT_ANTHROPIC ? "anthropic" : d == PROV_DIALECT_CODEX ? "codex" : "openai";
}

/* Wire dialect precedence: explicit dialect > catalog entry for the
 * provider/model > default openai. `explicit_dialect` may be NULL or "". */
ProviderDialect provider_dialect_resolve(const char *provider, const char *model,
                                         const char *explicit_dialect);

#endif
