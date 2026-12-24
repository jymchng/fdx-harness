/* fdx - tests/test_prompt_cache.c
 * Prompt-cache request shaping (Anthropic breakpoints), history immutability,
 * usage parsing per dialect and stable-prefix hashing. */
#include "../src/agent/prompt_cache.h"
#include "../src/agent/usage.h"
#include "../src/agent/json_schema.h"
#include "../src/ipc/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fails++; \
    } \
} while (0)

static JVal *P(const char *s) {
    JVal *v = j_parse(s, strlen(s));
    if (!v) { fprintf(stderr, "FAIL parse: %s\n", s); fails++; }
    return v;
}

/* Count cache_control markers anywhere below v (not inside a marker). */
static int count_cc(const JVal *v) {
    if (!v) return 0;
    int n = 0;
    if (v->t == J_OBJ) {
        for (size_t i = 0; i < v->n; i++) {
            if (!strcmp(v->keys[i], "cache_control")) n++;
            else n += count_cc(v->items[i]);
        }
    } else if (v->t == J_ARR) {
        for (size_t i = 0; i < v->n; i++) n += count_cc(v->items[i]);
    }
    return n;
}

static int has_cc(const JVal *o) {
    return o && o->t == J_OBJ && j_obj_get(o, "cache_control") != NULL;
}

static int msg_last_has_cc(const JVal *msg) {
    const JVal *c = j_obj_get(msg, "content");
    if (!c) return 0;
    if (c->t == J_OBJ) return has_cc(c);
    if (c->t == J_ARR && c->n) return has_cc(c->items[c->n - 1]);
    return 0;
}

static JVal *at(const JVal *arr, size_t i) { return j_arr_get(arr, i); }

/* ---- breakpoint count and placement ---- */

static void test_breakpoints_tools_system_messages(void) {
    JVal *req = P("{"
        "\"model\":\"m\","
        "\"tools\":[{\"name\":\"read\"},{\"name\":\"write\"}],"
        "\"system\":[{\"type\":\"text\",\"text\":\"s1\"},"
                    "{\"type\":\"text\",\"text\":\"s2\"}],"
        "\"messages\":["
            "{\"role\":\"user\",\"content\":\"u1\"},"
            "{\"role\":\"assistant\",\"content\":\"a1\"},"
            "{\"role\":\"user\",\"content\":\"u2\"}]"
        "}");
    CHECK(req != NULL);
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(req) == 4);                              /* max 4, no more */
    CHECK(has_cc(at(j_obj_get(req, "tools"), 1)));          /* last tool */
    CHECK(!has_cc(at(j_obj_get(req, "tools"), 0)));
    CHECK(has_cc(at(j_obj_get(req, "system"), 1)));         /* last system block */
    CHECK(!has_cc(at(j_obj_get(req, "system"), 0)));
    CHECK(msg_last_has_cc(at(j_obj_get(req, "messages"), 1)));  /* last stable */
    CHECK(msg_last_has_cc(at(j_obj_get(req, "messages"), 2)));  /* current */
    CHECK(!msg_last_has_cc(at(j_obj_get(req, "messages"), 0)));
    j_free(req);
}

static void test_breakpoints_single_and_short(void) {
    /* one message: one breakpoint, no duplicate / no underflow */
    JVal *req = P("{\"messages\":[{\"role\":\"user\",\"content\":\"only\"}]}");
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(req) == 1);
    CHECK(msg_last_has_cc(at(j_obj_get(req, "messages"), 0)));
    j_free(req);

    /* two messages: stable + current */
    req = P("{\"messages\":[{\"role\":\"user\",\"content\":\"a\"},"
            "{\"role\":\"assistant\",\"content\":\"b\"}]}");
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(req) == 2);
    j_free(req);

    /* empty text is not cacheable */
    req = P("{\"messages\":[{\"role\":\"user\",\"content\":\"a\"},"
            "{\"role\":\"assistant\",\"content\":\"\"}]}");
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(req) == 1);
    j_free(req);

    /* no messages: nothing to mark */
    req = P("{\"model\":\"m\"}");
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(req) == 0);
    j_free(req);
}

static void test_system_string_normalised(void) {
    JVal *req = P("{\"system\":\"rules\",\"messages\":[{\"role\":\"user\",\"content\":\"q\"}]}");
    prompt_cache_anthropic_apply(req);
    JVal *sys = j_obj_get(req, "system");
    CHECK(sys && sys->t == J_ARR && sys->n == 1);
    CHECK(has_cc(at(sys, 0)));
    CHECK(count_cc(req) == 2);
    j_free(req);
}

static void test_reapply_strips_and_dedupes(void) {
    JVal *req = P("{\"tools\":[{\"name\":\"t\"}],"
                  "\"system\":[{\"type\":\"text\",\"text\":\"s\"}],"
                  "\"messages\":[{\"role\":\"user\",\"content\":\"u\"}]}");
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(req) == 3);
    prompt_cache_anthropic_apply(req);      /* strip stale, re-mark */
    CHECK(count_cc(req) == 3);
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(req) == 3);
    j_free(req);

    /* a stale marker in a position that is not re-marked is removed */
    req = P("{\"messages\":["
        "{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"old\","
        "\"cache_control\":{\"type\":\"ephemeral\"}}]},"
        "{\"role\":\"assistant\",\"content\":\"a\"},"
        "{\"role\":\"user\",\"content\":\"b\"}]}");
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(req) == 2);
    CHECK(!msg_last_has_cc(at(j_obj_get(req, "messages"), 0)));
    j_free(req);
}

/* ---- history is never mutated ---- */

static void test_history_untouched(void) {
    JVal *hist = P("[{\"role\":\"user\",\"content\":\"u1\"},"
                   "{\"role\":\"assistant\",\"content\":\"a1\"},"
                   "{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\","
                   "\"tool_use_id\":\"x\",\"content\":\"r\"}]}]");
    char *before = j_dump(hist);

    JVal *req = j_obj();
    j_obj_set(req, "messages", prompt_cache_clone(hist));
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(j_obj_get(req, "messages")) == 2);
    j_free(req);

    char *after = j_dump(hist);
    CHECK(strcmp(before, after) == 0);
    CHECK(count_cc(hist) == 0);
    free(before);
    free(after);
    j_free(hist);
}

/* ---- usage parsing ---- */

static void test_usage_anthropic(void) {
    PromptCacheUsage u;
    prompt_cache_usage_clear(&u);
    JVal *a = P("{\"input_tokens\":10,\"cache_creation_input_tokens\":100,"
                "\"cache_read_input_tokens\":1000}");
    CHECK(prompt_cache_usage_anthropic(&u, a) == 1);
    CHECK(u.prompt_tokens == 1110);
    CHECK(u.cached_tokens == 1000);
    CHECK(u.cache_write_tokens == 100);
    j_free(a);

    /* no cache fields: parsed as a miss, nothing left over */
    JVal *b = P("{\"input_tokens\":42}");
    CHECK(prompt_cache_usage_anthropic(&u, b) == 0);
    CHECK(u.cached_tokens == 0);
    CHECK(u.cache_write_tokens == 0);
    CHECK(u.prompt_tokens == 42);
    j_free(b);

    CHECK(prompt_cache_usage_anthropic(&u, NULL) == 0);

    /* numbers that no provider means: no overflow, nothing below zero */
    JVal *c = P("{\"input_tokens\":1e999,\"cache_creation_input_tokens\":-3,"
                "\"cache_read_input_tokens\":5}");
    CHECK(prompt_cache_usage_anthropic(&u, c) == 1);
    CHECK(u.prompt_tokens == 1000000005L);
    CHECK(u.cached_tokens == 5);
    CHECK(u.cache_write_tokens == 0);
    j_free(c);
}

static void test_usage_openai(void) {
    PromptCacheUsage u;

    /* OpenAI / xAI / OpenCode chat-completions shape */
    prompt_cache_usage_clear(&u);
    JVal *a = P("{\"prompt_tokens\":500,\"completion_tokens\":20,"
                "\"prompt_tokens_details\":{\"cached_tokens\":400}}");
    CHECK(prompt_cache_usage_openai(&u, a) == 1);
    CHECK(u.prompt_tokens == 500);
    CHECK(u.cached_tokens == 400);
    CHECK(u.cache_write_tokens == 0);
    j_free(a);

    /* xAI documented example: cached_tokens beside text_tokens */
    JVal *b = P("{\"prompt_tokens\":125,\"prompt_tokens_details\":"
                "{\"text_tokens\":125,\"audio_tokens\":0,\"image_tokens\":0,"
                "\"cached_tokens\":98}}");
    CHECK(prompt_cache_usage_openai(&u, b) == 1);
    CHECK(u.cached_tokens == 98);
    j_free(b);

    /* gateway fallback: top-level cached_tokens */
    JVal *c = P("{\"prompt_tokens\":50,\"cached_tokens\":25}");
    CHECK(prompt_cache_usage_openai(&u, c) == 1);
    CHECK(u.cached_tokens == 25);
    j_free(c);

    /* DeepSeek-style fallback */
    JVal *d = P("{\"prompt_tokens\":80,\"prompt_cache_hit_tokens\":60}");
    CHECK(prompt_cache_usage_openai(&u, d) == 1);
    CHECK(u.cached_tokens == 60);
    j_free(d);

    /* write tokens (GPT-5.6+ style detail) */
    JVal *e = P("{\"prompt_tokens\":900,\"prompt_tokens_details\":"
                "{\"cached_tokens\":100,\"cache_write_tokens\":700}}");
    CHECK(prompt_cache_usage_openai(&u, e) == 1);
    CHECK(u.cached_tokens == 100);
    CHECK(u.cache_write_tokens == 700);
    j_free(e);

    /* miss */
    JVal *f = P("{\"prompt_tokens\":20,\"prompt_tokens_details\":{\"cached_tokens\":0}}");
    CHECK(prompt_cache_usage_openai(&u, f) == 0);
    CHECK(u.prompt_tokens == 20);
    CHECK(u.cached_tokens == 0);
    j_free(f);

    CHECK(prompt_cache_usage_openai(&u, NULL) == 0);
}

/* ---- stable-prefix hashing ---- */

static void test_prefix_hash(void) {
    JVal *msgs = P("[{\"role\":\"user\",\"content\":\"hello\"},"
                   "{\"role\":\"assistant\",\"content\":\"hi\"}]");
    unsigned long long h2 = prompt_cache_hash_range(msgs, 2);

    /* append a turn: the earlier prefix must hash the same */
    j_arr_add(msgs, P("{\"role\":\"user\",\"content\":\"next\"}"));
    CHECK(prompt_cache_hash_range(msgs, 2) == h2);
    CHECK(prompt_cache_hash_range(msgs, 3) != h2);

    /* Anthropic marker placement happens on a copy, not on msgs */
    unsigned long long h3 = prompt_cache_hash_range(msgs, 3);
    JVal *req = j_obj();
    j_obj_set(req, "messages", prompt_cache_clone(msgs));
    prompt_cache_anthropic_apply(req);
    CHECK(count_cc(j_obj_get(req, "messages")) == 2);
    CHECK(prompt_cache_hash_range(msgs, 3) == h3);
    CHECK(count_cc(msgs) == 0);
    j_free(req);

    /* editing an earlier message changes the prefix hash */
    JVal *edited = prompt_cache_clone(msgs);
    JVal *first = at(edited, 0);
    j_obj_set(first, "content", j_str("hello!"));
    CHECK(prompt_cache_hash_range(edited, 3) != prompt_cache_hash_range(msgs, 3));
    j_free(edited);
    j_free(msgs);
}

/* ---- tokens and prices ---- */

static void test_usage_merge(void) {
    PromptCacheUsage u = { 0 }, end = { 0 };
    JVal *a = P("{\"input_tokens\":100,\"cache_read_input_tokens\":40,\"output_tokens\":1}");
    JVal *b = P("{\"input_tokens\":100,\"cache_read_input_tokens\":40,\"output_tokens\":9}");
    prompt_cache_usage_anthropic(&u, a);
    prompt_cache_usage_anthropic(&end, b);
    prompt_cache_usage_merge(&u, &end);
    CHECK(u.prompt_tokens == 140 && u.cached_tokens == 40 && u.output_tokens == 9 && u.reported);
    PromptCacheUsage start = { 0 }, only_out = { .output_tokens = 9 };
    prompt_cache_usage_merge(&start, &end);          /* a gateway: 0 first, then the counts */
    CHECK(start.prompt_tokens == 140 && start.output_tokens == 9 && start.reported);
    prompt_cache_usage_merge(&u, &only_out);
    CHECK(u.prompt_tokens == 140 && u.cached_tokens == 40 && u.reported);
    prompt_cache_usage_clear(&u);
    JVal *zero = P("{\"input_tokens\":0,\"output_tokens\":0}");
    prompt_cache_usage_anthropic(&u, zero);
    CHECK(!u.reported);
    JVal *o = P("{\"prompt_tokens\":50,\"completion_tokens\":6,\"prompt_tokens_details\":{\"cached_tokens\":20}}");
    prompt_cache_usage_openai(&u, o);
    CHECK(u.prompt_tokens == 50 && u.cached_tokens == 20 && u.output_tokens == 6 && u.reported);
    j_free(a); j_free(b); j_free(zero); j_free(o);
}

static int costs(const Config *c, const char *url, const char *model, PromptCacheUsage u,
                 const char *basis, double want) {
    double usd = -1;
    const char *got = usage_price(c, url, model, &u, &usd);
    return !strcmp(got, basis) && usd > want - 1e-9 && usd < want + 1e-9;
}

static void test_prices(void) {
    static Config c;
    const char *home = "https://api.anthropic.com/v1/messages";
    PromptCacheUsage m = { 1000000, 0, 0, 1000000, 1 }, mixed = { 1000000, 500000, 250000, 0, 1 };
    PromptCacheUsage small = { 100000, 0, 0, 0, 1 }, big = { 100001, 0, 0, 0, 1 };
    CHECK(costs(&c, home, "claude-opus-5-6", m, "list", 24));
    CHECK(costs(&c, home, "claude-sonnet-4-6", mixed, "list", 0.75 + 0.15 + 0.9375));
    CHECK(costs(&c, home, "claude-haiku-4-5-20251001", m, "list", 6));
    CHECK(costs(&c, home, "claude-haiku-5-5", small, "list", 0.01));
    CHECK(costs(&c, home, "claude-haiku-5-5", big, "list", 0.0500005));
    /* another model, another place, a name that only begins the same */
    CHECK(costs(&c, home, "claude-opus-9", m, "unknown", 0));
    CHECK(costs(&c, home, "claude-opus-5-fast", m, "unknown", 0));
    CHECK(costs(&c, "https://api.anthropic.com.example/v1/messages", "claude-opus-5-6", m, "unknown", 0));
    CHECK(costs(&c, "http://127.0.0.1:1/v1/messages", "claude-opus-5-6", m, "unknown", 0));
    /* the person's own prices hold everywhere, and for the snapshots of a model */
    c.nrates = 2;
    c.rates[0] = (ModelRate){ "claude-haiku-4-5", { 1, 1, 1, 1 }, 0, { 0 } };
    c.rates[1] = (ModelRate){ "gpt", { 2, 3, 0, 0 }, 0, { 0 } };
    c.rate_multiplier = 0.5;
    CHECK(costs(&c, "http://127.0.0.1:1/", "claude-haiku-4-5-20251001", m, "managed", 1));
    CHECK(costs(&c, "http://127.0.0.1:1/", "gpt", m, "managed", 2.5));
    CHECK(costs(&c, "http://127.0.0.1:1/", "gpt-20250101", m, "unknown", 0));
    CHECK(costs(&c, home, "claude-opus-5-6", m, "list", 12));
}

static void test_sums(void) {
    static Config c;
    UsageSum own = { 0 };
    PromptCacheUsage u = { 10, 4, 0, 3, 1 }, none = { 0 };
    c.nrates = 1;
    c.rates[0] = (ModelRate){ "a", { 1000000, 0, 0, 0 }, 0, { 0 } };
    usage_begin(&own, &c, "", "a");
    JVal *t = usage_total_json();
    CHECK(j_obj_get(t, "total_cost_usd")->t == J_NULL);        /* it still runs */
    j_free(t);
    usage_end(&own, &c, "", "a", &u, 1, 5);
    usage_begin(&own, &c, "", "a");
    usage_end(&own, &c, "", "a", &none, 0, 5);                 /* refused: nothing used */
    t = usage_total_json();
    CHECK(j_as_num(j_obj_get(t, "total_cost_usd"), 0) == 6 && j_as_num(j_obj_get(t, "api_ms"), 0) == 10);
    j_free(t);
    CHECK(own.input == 6 && own.output == 3 && own.cache_read == 4 && !own.unreported && !own.running);
    usage_begin(&own, &c, "", "b");
    usage_end(&own, &c, "", "b", &u, 1, 0);                    /* no price */
    t = usage_total_json();
    CHECK(j_obj_get(t, "total_cost_usd")->t == J_NULL);
    CHECK(j_as_num(j_obj_get(j_obj_get(j_obj_get(t, "models"), "a"), "costUSD"), 0) == 6);
    CHECK(j_as_num(j_obj_get(j_obj_get(j_obj_get(t, "models"), "b"), "inputTokens"), 0) == 6);
    j_free(t);
}

/* ---- --json-schema ---- */

static int schema_ok(const char *schema) {
    char why[600];
    JVal *s = j_parse(schema, strlen(schema));
    int rc = json_schema_valid(s, why, sizeof why);
    j_free(s);
    return rc == 0;
}

static int value_ok(const char *schema, const char *value) {
    char why[600];
    JVal *s = P(schema), *v = P(value);
    CHECK(schema_ok(schema));
    int rc = json_schema_check(s, v, why, sizeof why);
    j_free(s);
    j_free(v);
    return rc == 0;
}

static void test_json_schema(void) {
    static const struct { const char *schema, *good, *bad; } T[] = {
        { "{\"type\":\"integer\"}", "3", "3.5" },
        { "{\"type\":[\"string\",\"null\"]}", "null", "1" },
        { "{\"enum\":[\"a\",{\"b\":[1]}]}", "{\"b\":[1]}", "{\"b\":[2]}" },
        { "{\"const\":\"a\"}", "\"a\"", "\"b\"" },
        { "{\"required\":[\"a\"]}", "{\"a\":null}", "{}" },
        { "{\"properties\":{\"a\":{\"type\":\"string\"}},\"additionalProperties\":false}", "{\"a\":\"\"}", "{\"b\":1}" },
        { "{\"additionalProperties\":{\"type\":\"number\"}}", "{\"a\":1}", "{\"a\":\"1\"}" },
        { "{\"items\":{\"type\":\"string\"},\"minItems\":1,\"maxItems\":2}", "[\"a\"]", "[\"a\",1]" },
        { "{\"minItems\":1}", "[1]", "[]" },
        { "{\"uniqueItems\":true}", "[1,2]", "[{\"a\":1},{\"a\":1}]" },
        { "{\"minLength\":2,\"maxLength\":3}", "\"\xc3\xa9\xc3\xa9\xc3\xa9\"", "\"\xc3\xa9\"" },
        { "{\"exclusiveMinimum\":0,\"maximum\":5}", "5", "0" },
        { "{\"multipleOf\":0.1}", "0.3", "0.35" },
        { "{\"anyOf\":[{\"type\":\"string\"},{\"type\":\"null\"}]}", "null", "1" },
        { "{\"oneOf\":[{\"minimum\":1},{\"minimum\":5}]}", "2", "6" },
        { "{\"allOf\":[{\"minimum\":1},{\"maximum\":5}]}", "2", "6" },
        { "{\"not\":{\"type\":\"string\"}}", "1", "\"a\"" },
        { "{\"$defs\":{\"n\":{\"properties\":{\"next\":{\"$ref\":\"#/$defs/n\"}},\"required\":[\"v\"]}},\"$ref\":\"#/$defs/n\"}",
          "{\"v\":1,\"next\":{\"v\":2}}", "{\"v\":1,\"next\":{}}" },
        /* an annotation; and a schema that never ends fits nothing, also under "not" */
        { "{\"format\":\"email\",\"type\":\"string\"}", "\"x\"", "1" },
        { "{\"properties\":{\"a\":{\"not\":{\"$ref\":\"#/properties/a\"}}}}", "{}", "{\"a\":1}" },
    };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        if (!value_ok(T[i].schema, T[i].good)) { fails++; fprintf(stderr, "FAIL %s refuses %s\n", T[i].schema, T[i].good); }
        if (value_ok(T[i].schema, T[i].bad)) { fails++; fprintf(stderr, "FAIL %s takes %s\n", T[i].schema, T[i].bad); }
    }
    static const char *const WRONG[] = {
        "3", "{\"type\":\"text\"}", "{\"type\":[]}", "{\"enum\":[]}", "{\"required\":[1]}", "{\"properties\":[]}",
        "{\"minItems\":-1}", "{\"minimum\":\"1\"}", "{\"multipleOf\":0}", "{\"anyOf\":[]}", "{\"items\":{\"type\":1}}",
        "{\"$ref\":\"#/nowhere\"}", "{\"$ref\":\"http://example.com/a\"}", "{\"pattern\":\"a\"}",
    };
    for (size_t i = 0; i < sizeof WRONG / sizeof *WRONG; i++)
        if (schema_ok(WRONG[i])) { fails++; fprintf(stderr, "FAIL %s is a schema\n", WRONG[i]); }
}

int main(void) {
    test_usage_merge();
    test_prices();
    test_sums();
    test_json_schema();
    test_breakpoints_tools_system_messages();
    test_breakpoints_single_and_short();
    test_system_string_normalised();
    test_reapply_strips_and_dedupes();
    test_history_untouched();
    test_usage_anthropic();
    test_usage_openai();
    test_prefix_hash();

    if (fails == 0) printf("test_prompt_cache: ALL PASSED\n");
    else printf("test_prompt_cache: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}
