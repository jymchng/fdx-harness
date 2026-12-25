/* fdx - prompt_cache.c: prompt-cache request shaping and usage parsing.
 *
 * Anthropic caches the prefix tools -> system -> messages up to each
 * cache_control breakpoint (max 4). The breakpoints are placed on a copy of
 * the conversation: the stored history stays marker-free and byte-stable,
 * which is also what OpenAI-compatible automatic prefix caches need. */
#include "prompt_cache.h"

#include <stdlib.h>
#include <string.h>

/* ---- usage ---- */

void prompt_cache_usage_clear(PromptCacheUsage *u) {
    if (u) memset(u, 0, sizeof *u);
}

/* A provider can send any number; sums of these must not overflow. */
static long token_count(const JVal *v) {
    long n = j_as_long(v, 0);
    return n < 0 ? 0 : n > 1000000000L ? 1000000000L : n;
}

static long larger(long a, long b) { return a > b ? a : b; }

void prompt_cache_usage_merge(PromptCacheUsage *u, const PromptCacheUsage *more) {
    long in = larger(u->prompt_tokens - u->cached_tokens - u->cache_write_tokens,
                     more->prompt_tokens - more->cached_tokens - more->cache_write_tokens);
    u->cached_tokens = larger(u->cached_tokens, more->cached_tokens);
    u->cache_write_tokens = larger(u->cache_write_tokens, more->cache_write_tokens);
    u->prompt_tokens = in + u->cached_tokens + u->cache_write_tokens;
    u->output_tokens = larger(u->output_tokens, more->output_tokens);
    u->web_searches = larger(u->web_searches, more->web_searches);
    u->reported |= more->reported;
}

int prompt_cache_usage_anthropic(PromptCacheUsage *u, const JVal *usage) {
    if (!u || !usage || usage->t != J_OBJ) return 0;
    long in = token_count(j_obj_get(usage, "input_tokens"));
    long wr = token_count(j_obj_get(usage, "cache_creation_input_tokens"));
    long rd = token_count(j_obj_get(usage, "cache_read_input_tokens"));
    u->prompt_tokens = in + wr + rd;  /* docs: total = read + creation + input */
    u->cached_tokens = rd;
    u->cache_write_tokens = wr;
    u->output_tokens = token_count(j_obj_get(usage, "output_tokens"));
    u->web_searches = token_count(j_obj_get(j_obj_get(usage, "server_tool_use"), "web_search_requests"));
    u->reported = u->prompt_tokens > 0;
    return (rd || wr) ? 1 : 0;
}

int prompt_cache_usage_openai(PromptCacheUsage *u, const JVal *usage) {
    if (!u || !usage || usage->t != J_OBJ) return 0;
    const JVal *det = j_obj_get(usage, "prompt_tokens_details");
    long rd = token_count(j_obj_get(det, "cached_tokens"));
    if (!rd) rd = token_count(j_obj_get(usage, "cached_tokens"));
    if (!rd) rd = token_count(j_obj_get(usage, "prompt_cache_hit_tokens"));
    long wr = token_count(j_obj_get(det, "cache_write_tokens"));
    if (!wr) {
        const JVal *idet = j_obj_get(usage, "input_tokens_details");
        wr = token_count(j_obj_get(idet, "cache_write_tokens"));
    }
    u->prompt_tokens = token_count(j_obj_get(usage, "prompt_tokens"));
    u->output_tokens = token_count(j_obj_get(usage, "completion_tokens"));
    u->reported = u->prompt_tokens > 0;   /* no request has an empty prompt */
    u->cached_tokens = rd;
    u->cache_write_tokens = wr;
    return (rd || wr) ? 1 : 0;
}

/* ---- cloning ---- */

JVal *prompt_cache_clone(const JVal *v) {
    if (!v) return NULL;
    char *s = j_dump(v);
    if (!s) return NULL;
    JVal *c = j_parse(s, strlen(s));
    free(s);
    return c;
}

/* ---- Anthropic breakpoints ---- */

typedef struct {
    int used;
    JVal *last;  /* block that received the previous breakpoint (dedupe) */
} Marks;

static JVal *cache_control_obj(void) {
    JVal *cc = j_obj();
    j_obj_set(cc, "type", j_str("ephemeral"));
    return cc;
}

/* Recursively drop stale markers anywhere in the request tree. */
static void strip_cached(JVal *v) {
    if (!v) return;
    if (v->t == J_OBJ) {
        j_free(j_obj_take(v, "cache_control"));
        for (size_t i = 0; i < v->n; i++) strip_cached(v->items[i]);
    } else if (v->t == J_ARR) {
        for (size_t i = 0; i < v->n; i++) strip_cached(v->items[i]);
    }
}

static int mark_block(Marks *m, JVal *block) {
    if (!block || block->t != J_OBJ) return 0;
    if (m->used >= PROMPT_CACHE_MAX_BREAKPOINTS) return 0;
    if (block == m->last) return 0;  /* same block selected twice */
    j_obj_set(block, "cache_control", cache_control_obj());
    m->last = block;
    m->used++;
    return 1;
}

/* Last cacheable block of a message. String content is normalised to a text
 * block (Anthropic accepts both forms); empty text is not cacheable. */
static JVal *message_last_block(JVal *msg) {
    if (!msg || msg->t != J_OBJ) return NULL;
    JVal *content = j_obj_get(msg, "content");
    if (!content) return NULL;
    if (content->t == J_STR) {
        if (!content->str || !content->str[0]) return NULL;
        JVal *arr = j_arr();
        JVal *b = j_obj();
        j_obj_set(b, "type", j_str("text"));
        j_obj_set(b, "text", j_str(content->str));
        j_arr_add(arr, b);
        j_obj_set(msg, "content", arr);
        return b;
    }
    if (content->t == J_ARR) {
        for (size_t i = content->n; i > 0; i--) {       /* a thinking block may not be marked */
            const char *type = j_as_str(j_obj_get(content->items[i - 1], "type"), "");
            if (strcmp(type, "thinking") && strcmp(type, "redacted_thinking")) return content->items[i - 1];
        }
        return NULL;
    }
    if (content->t == J_OBJ) return content;
    return NULL;
}

static void mark_tools(JVal *tools, Marks *m) {
    if (!tools || tools->t != J_ARR || tools->n == 0) return;
    mark_block(m, tools->items[tools->n - 1]);
}

static void mark_system(JVal *req, Marks *m) {
    JVal *system = j_obj_get(req, "system");
    if (!system) return;
    if (system->t == J_STR) {
        if (!system->str || !system->str[0]) return;
        JVal *arr = j_arr();
        JVal *b = j_obj();
        j_obj_set(b, "type", j_str("text"));
        j_obj_set(b, "text", j_str(system->str));
        j_arr_add(arr, b);
        j_obj_set(req, "system", arr);  /* replaces the string on the copy */
        system = arr;
    }
    if (system->t == J_ARR && system->n)
        mark_block(m, system->items[system->n - 1]);
    else if (system->t == J_OBJ)
        mark_block(m, system);
}

static void mark_messages(JVal *msgs, Marks *m) {
    if (!msgs || msgs->t != J_ARR) return;
    size_t n = msgs->n;
    if (n >= 2) mark_block(m, message_last_block(msgs->items[n - 2]));  /* last stable */
    if (n >= 1) mark_block(m, message_last_block(msgs->items[n - 1]));  /* current */
}

void prompt_cache_anthropic_apply(JVal *request) {
    if (!request || request->t != J_OBJ) return;
    strip_cached(request);
    Marks m = { 0, NULL };
    mark_tools(j_obj_get(request, "tools"), &m);
    mark_system(request, &m);
    mark_messages(j_obj_get(request, "messages"), &m);
}

void prompt_cache_chat_apply(JVal *request) {
    JVal *msgs = j_obj_get(request, "messages");
    if (!msgs || msgs->t != J_ARR || !msgs->n) return;
    Marks m = { 0, NULL };
    mark_block(&m, message_last_block(msgs->items[0]));
    if (msgs->n > 1) mark_messages(msgs, &m);
}

/* ---- prefix hashing ---- */

static void fnv_byte(unsigned long long *h, unsigned char b) {
    *h ^= b;
    *h *= 1099511628211ULL;
}

unsigned long long prompt_cache_hash_range(const JVal *messages, size_t count) {
    unsigned long long h = 1469598103934665603ULL;  /* FNV-1a offset basis */
    if (!messages || messages->t != J_ARR) return h;
    if (count > messages->n) count = messages->n;
    for (size_t i = 0; i < count; i++) {
        char *s = j_dump(messages->items[i]);
        if (!s) continue;
        for (const unsigned char *p = (const unsigned char *)s; *p; p++)
            fnv_byte(&h, *p);
        fnv_byte(&h, 0);  /* message separator */
        free(s);
    }
    return h;
}
