/* fdx - provider_registry.h: the model/provider catalog behind /model.
 *
 * The catalog is descriptive: it lists the providers fdx knows how to talk
 * to and a suggested model for each. Availability is decided at runtime
 * from the provider's API-key environment variable. Actual HTTP execution
 * lives in the provider implementation, never in the TUI. */
#ifndef FDX_PROVIDER_REGISTRY_H
#define FDX_PROVIDER_REGISTRY_H

#include <stddef.h>

typedef enum {
    PROV_DIALECT_MOCK = 0,
    PROV_DIALECT_ANTHROPIC,   /* Messages API */
    PROV_DIALECT_OPENAI     /* OpenAI-compatible chat completions */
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
/* Wire dialect precedence: explicit dialect > catalog entry for the
 * provider/model > default openai. `explicit_dialect` may be NULL or "". */
ProviderDialect provider_dialect_resolve(const char *provider, const char *model,
                                         const char *explicit_dialect);

#endif
