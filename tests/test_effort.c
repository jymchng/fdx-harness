/* test_effort.c - what a model can do, the word "ultrathink", thinking blocks. */
#include "agent/effort.h"
#include "runopts.h"

#include <stdio.h>
#include <stdlib.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void test_models(void) {
    static const struct { const char *name; int def, xhigh, think, can_stop, deep; } CASES[] = {
        { "claude-fable-5-2", EFFORT_MEDIUM, 1, THINK_ADAPTIVE, 0, 1 },
        { "claude-fable-5", EFFORT_HIGH, 1, THINK_ADAPTIVE, 0, 0 },
        { "claude-opus-5-6[1m]", EFFORT_MEDIUM, 1, THINK_ADAPTIVE, 0, 1 },
        { "us.anthropic.claude-opus-4-8-20260101-v1:0", EFFORT_HIGH, 1, THINK_ADAPTIVE, 1, 0 },
        { "anthropic/claude-sonnet-5.5", EFFORT_MEDIUM, 1, THINK_ADAPTIVE, 0, 1 },
        { "claude-opus-4-7", EFFORT_XHIGH, 1, THINK_ADAPTIVE, 1, 0 },
        { "claude-sonnet-4-6", EFFORT_HIGH, 0, THINK_ADAPTIVE, 1, 0 },
        { "claude-opus-4-20250514", EFFORT_NOT, 0, THINK_BUDGET, 1, 0 },
        { "claude-haiku-4-5", EFFORT_NOT, 0, THINK_BUDGET, 1, 0 },
        { "claude-haiku-5-5", EFFORT_MEDIUM, 1, THINK_ADAPTIVE, 0, 1 },
        { "claude-3-7-sonnet-latest", EFFORT_NOT, 0, THINK_NOT, 0, 0 },
        { "claude-opus-latest", EFFORT_NOT, 0, THINK_NOT, 0, 0 },
        { "", EFFORT_NOT, 0, THINK_NOT, 0, 0 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        ModelThinking m;
        model_thinking(CASES[i].name, 0, &m);
        int ok = m.def == CASES[i].def && !!(m.levels & (1u << EFFORT_XHIGH)) == CASES[i].xhigh &&
                 (int)m.think == CASES[i].think && m.can_stop == CASES[i].can_stop && m.deep == CASES[i].deep;
        if (!ok) fprintf(stderr, "model '%s': default %d, thinking %d\n", CASES[i].name, m.def, m.think);
        CHECK(ok);
    }
    CHECK(model_same("claude-opus-5-5", "us.anthropic.claude-opus-5.5-v1"));
    CHECK(!model_same("claude-opus-5-5", "claude-opus-5-6") && !model_same("claude-opus-5", "gpt-5"));
    CHECK(model_same("llama3", "llama3"));
    char name[64];
    model_plain_name("anthropic/claude-opus-5.5[1m]", name, sizeof name);
    CHECK(!strcmp(name, "claude-opus-5-5"));
    model_plain_name("claude-opus-5-20260101", name, sizeof name);
    CHECK(!strcmp(name, "claude-opus-5"));
    model_plain_name("gpt-5.2", name, sizeof name);
    CHECK(!strcmp(name, "gpt-5.2"));
}

static void test_word(void) {
    static const struct { const char *s; int want; } CASES[] = {
        { "ultrathink about this", 2 }, { "please Ultrathink.", 2 }, { "do it, ultrathink", 2 },
        { "don't guess, ultrathink", 2 }, { "a \" alone, ultrathink", 2 },
        { "what does \"ultrathink\" do", 1 }, { "the `ultrathink` word", 1 }, { "(ultrathink)", 1 },
        { "see src/ultrathink.c", 1 }, { "ultrathink.md is odd", 1 }, { "ultrathinking", 1 },
        { "/review ultrathink", 1 }, { "!echo ultrathink", 1 }, { "think hard", 0 }, { "", 0 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        int got = ultrathink_in(CASES[i].s);
        if (got != CASES[i].want) fprintf(stderr, "\"%s\": %d\n", CASES[i].s, got);
        CHECK(got == CASES[i].want);
    }
    CHECK(ultrathink_in(NULL) == 0);
}

/* the typed word, the pick of the session, and what stands above them */
static void test_terms(void) {
    Config *cfg = calloc(1, sizeof *cfg);
    EffortAsk q = { .cfg = cfg, .url = "u", .model = "claude-opus-5-5", .ultra = 1 };
    EffortTerms t;
    unsetenv("CLAUDE_CODE_EFFORT_LEVEL");
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_XHIGH);
    cfg->nefforts = 1;
    cfg->efforts[0] = (EffortSetting){ .cap = EFFORT_HIGH };
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_HIGH);                      /* a cap */
    setenv("CLAUDE_CODE_EFFORT_LEVEL", "low", 1);
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_LOW && t.from == FROM_ENV);
    unsetenv("CLAUDE_CODE_EFFORT_LEVEL");
    q.ultra = 0;
    cfg->efforts[0] = (EffortSetting){ .model = "claude-opus-5-5", .level = EFFORT_LOW, .source = PERM_SRC_USER };
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_LOW && t.from == FROM_SETTINGS);
    effort_pick(EFFORT_MAX);
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_MAX && t.from == FROM_SESSION);
    q.asked = EFFORT_HIGH;                              /* a skill before the pick */
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_HIGH);
    q.asked = 0;
    q.other_model = 1;                                  /* an agent on another model */
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_LOW);
    q.other_model = 0;
    effort_pick(EFFORT_AUTO);
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_MEDIUM && t.from == FROM_DEFAULT);
    effort_pick(EFFORT_NOT);
    effort_refused("u", "claude-opus-5-5", REFUSED_EFFORT);
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_NOT && t.think == THINK_ADAPTIVE);
    q.url = "another";
    effort_terms(&q, &t);
    CHECK(t.level == EFFORT_LOW);
    free(cfg);
}

static void test_strip(void) {
    static const char IN[] =
        "[{\"role\":\"user\",\"content\":\"a\"},"
        "{\"role\":\"assistant\",\"content\":[{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"s\"},"
        "{\"type\":\"text\",\"text\":\"b\"},{\"type\":\"redacted_thinking\",\"data\":\"d\"}]},"
        "{\"role\":\"assistant\",\"content\":[{\"type\":\"redacted_thinking\",\"data\":\"e\"}]}]";
    JVal *v = j_parse(IN, sizeof IN - 1);
    CHECK(thinking_strip(v) == 3);
    char *s = j_dump(v);
    CHECK(!strcmp(s, "[{\"role\":\"user\",\"content\":\"a\"},"
                     "{\"role\":\"assistant\",\"content\":[{\"type\":\"text\",\"text\":\"b\"}]},"
                     "{\"role\":\"assistant\",\"content\":[{\"type\":\"text\",\"text\":\"(no text)\"}]}]"));
    CHECK(thinking_strip(v) == 0 && thinking_strip(NULL) == 0);
    free(s);
    j_free(v);
}

int main(void) {
    unsetenv("CLAUDE_CODE_DISABLE_ULTRATHINK");
    test_models();
    test_word();
    test_terms();
    test_strip();
    if (fails) return 1;
    printf("EFFORT TESTS PASSED\n");
    return 0;
}
