/* fdx - usage.h: what the model requests of this process used, and what that
 * cost where the price is known.
 *
 * A number that is not known is reported as null, never as 0: a reply without
 * a usage block, a request that still runs, a model without a price. */
#ifndef FDX_USAGE_H
#define FDX_USAGE_H

#include "../config.h"
#include "../ipc/json.h"
#include "prompt_cache.h"

typedef struct {
    long long input, output, cache_read, cache_write;   /* input: without the cache */
    long unreported;         /* answers without a usage block */
    long running;            /* requests that have not ended */
} UsageSum;

/* Price of one request in USD at `url`: a "modelPricing" row of the person's
 * settings, else Anthropic's list price when the request goes to Anthropic.
 * Returns "managed", "list" or, without a price, "unknown" (*usd is 0). */
const char *usage_price(const Config *c, const char *url, const char *model,
                        const PromptCacheUsage *u, double *usd);

/* Around every request. `own` is the sum of one agent; the sum of the whole
 * process, by model, is kept here. `answered`: the model began to answer, so
 * a missing usage block is a number nobody told us. */
void usage_begin(UsageSum *own, const Config *c, const char *url, const char *model);
void usage_end(UsageSum *own, const Config *c, const char *url, const char *model,
               const PromptCacheUsage *u, int answered, long ms);

/* Called after every request that was answered; usd is below 0 when the price or
 * what was used is not known. */
void usage_on_request(void (*told)(const char *model, const PromptCacheUsage *u, double usd));

/* Has this process spent `cap` USD? Also yes when a request was made whose
 * cost is not known: then nobody can say that it has not. */
int usage_spent(double cap);

/* {input_tokens, output_tokens, cache_creation_input_tokens,
 *  cache_read_input_tokens, unknown} */
JVal *usage_sum_json(const UsageSum *s);
/* {total_cost_usd, api_ms, models: {name: {inputTokens, ..., costUSD, costBasis}}} */
JVal *usage_total_json(void);

#endif
