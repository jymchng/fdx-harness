/* fdx - model_discovery.h: live model lists for the /model picker.
 *
 * When settings enable model discovery, `/model` asks the configured
 * provider for its model list (`GET <baseUrl>/models`) instead of showing
 * only the static catalog in provider_registry.c. The request reuses the
 * provider base URL and credential rules from provider_http.c (x-api-key for
 * the Anthropic dialect, authorization: Bearer for the OpenAI-compatible
 * one); the response is parsed defensively and the static catalog remains
 * the fallback for every error, empty or malformed reply.
 *
 * No secret is ever logged or included in an error message. Successful
 * results are cached per process, keyed by base URL and key presence. */
#ifndef FDX_MODEL_DISCOVERY_H
#define FDX_MODEL_DISCOVERY_H

#include <stddef.h>
#include "../config.h"

/* Parse a /models response body into model ids, in its order, each once.
 * Accepted shapes: {"data":[{"id":"..."}]}, {"models":[{"id":"..."}]} or a
 * plain array of objects. Entries without a non-empty string id are ignored.
 * Returns 0 on success (possibly zero ids) and -1 when the body is not JSON
 * or has none of those shapes. *out is a NULL-terminated, malloc'd array the
 * caller releases with model_discovery_free(). */
int model_discovery_parse(const char *body, char ***out, size_t *n);

void model_discovery_free(char **models, size_t n);

/* Fetch <baseUrl>/models for cfg. On success returns 0 and fills *out and *n
 * with the ids in the order of the provider. On failure returns -1 and writes a concise,
 * secret-free reason into err. */
/* The same, with the HTTP status (0: none came). */
int model_discovery_ask(const Config *cfg, char ***out, size_t *n,
                        char *err, size_t errn, int *status);
int model_discovery_fetch(const Config *cfg, char ***out, size_t *n,
                          char *err, size_t errn);

/* What an earlier request brought, without asking for a key or an address:
 * 0 and a list to free, or -1. */
int model_discovery_cached(const Config *cfg, char ***out, size_t *n);
/* The same request beside the caller, one at a time; model_discovery_count()
 * goes up when one has brought a list. */
void model_discovery_start(const Config *cfg);
unsigned model_discovery_count(void);

/* Build the /model picker rows. The configured provider/model is always the
 * first row and marked current (✔), even when it is not in the catalog; its
 * description shows the effective base URL when one is known. Live-discovered
 * ids follow, then the catalog, deduplicated against the rows above. Returns
 * the row count; *items and *descs are malloc'd arrays released with
 * model_discovery_free_rows(). */
size_t model_discovery_rows(const Config *cfg, char *const *live, size_t nlive,
                            char ***items, char ***descs);
void model_discovery_free_rows(char **items, char **descs, size_t n);

/* Test seams: HTTP timeout in seconds (default 5) and process cache reset. */
void model_discovery_set_timeout(int seconds);
void model_discovery_reset_cache(void);

#endif
