/* fdx - provider_registry.c: /model catalog (see provider_registry.h). */
#include "provider_registry.h"

#include <string.h>

/* Model ids are catalog suggestions, not a hard-coded allowlist: the
 * provider accepts whatever id the endpoint serves. Availability is shown
 * from the API-key env var at runtime. */
static const ProviderModel CATALOG[] = {
    { "anthropic", "Anthropic", "claude-opus-5-5",
      "Messages API · flagship coding model",
      "ANTHROPIC_API_KEY", "https://api.anthropic.com", PROV_DIALECT_ANTHROPIC,
      200000 },
    { "anthropic", "Anthropic", "claude-sonnet-5",
      "Messages API · fast coding model",
      "ANTHROPIC_API_KEY", "https://api.anthropic.com", PROV_DIALECT_ANTHROPIC,
      200000 },
    { "xai", "xAI", "grok-4",
      "OpenAI-compatible · flagship",
      "XAI_API_KEY", "https://api.x.ai/v1", PROV_DIALECT_OPENAI,
      131072 },
    { "opencode", "OpenCode", "default",
      "OpenAI-compatible · configured default",
      "OPENCODE_API_KEY", "", PROV_DIALECT_OPENAI,
      0 },
    { "openai", "OpenAI", "gpt-5",
      "OpenAI-compatible · flagship",
      "OPENAI_API_KEY", "https://api.openai.com/v1", PROV_DIALECT_OPENAI,
      128000 },
    { "google", "Google", "gemini-2.5-pro",
      "OpenAI-compatible endpoint · flagship",
      "GOOGLE_API_KEY",
      "https://generativelanguage.googleapis.com/v1beta/openai",
      PROV_DIALECT_OPENAI, 1000000 },
    { "mock", "Built-in", "default",
      "simulated backend · no key needed",
      NULL, "", PROV_DIALECT_MOCK, 0 },
};

const ProviderModel *provider_catalog(size_t *n) {
    if (n) *n = sizeof CATALOG / sizeof CATALOG[0];
    return CATALOG;
}

const ProviderModel *provider_catalog_find(const char *spec) {
    if (!spec || !*spec) return NULL;
    size_t n = 0;
    const ProviderModel *c = provider_catalog(&n);
    for (size_t i = 0; i < n; i++)
        if (strcmp(c[i].model, spec) == 0) return &c[i];
    const char *slash = strchr(spec, '/');
    if (slash) {
        size_t pl = (size_t)(slash - spec);
        for (size_t i = 0; i < n; i++)
            if (strlen(c[i].provider) == pl &&
                strncmp(c[i].provider, spec, pl) == 0 &&
                strcmp(c[i].model, slash + 1) == 0) return &c[i];
    }
    return NULL;
}
