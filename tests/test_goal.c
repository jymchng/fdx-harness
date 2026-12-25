/* test_goal.c - the state of /goal: counts, retries, check-ins. */
#include "../src/engine/goal.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define MIN 60000LL

static long num(Goal *g, const char *key, long tokens, int64_t now) {
    JVal *o = goal_json(g, tokens, now);
    long v = j_as_long(j_obj_get(o, key), -1);
    j_free(o);
    return v;
}

static int is(Goal *g, const char *key, const char *want) {
    JVal *o = goal_json(g, 0, 0);
    const char *v = j_as_str(j_obj_get(o, key), NULL);
    int same = v && want ? !strcmp(v, want) : !v && !want;
    j_free(o);
    return same;
}

static void test_life(void) {
    Goal *g = goal_new();
    char err[200], *t;
    CHECK(!goal_text(g) && num(g, "turns", 0, 0) == -1 && !goal_end(g, GOAL_CLEARED, NULL, 0, 0));
    unsigned v = goal_version(g);
    CHECK(goal_set(g, "tests pass", 100, 5000, err, sizeof err) == 0 && goal_version(g) != v);
    CHECK((t = goal_text(g)) && !strcmp(t, "tests pass"));
    free(t);
    CHECK(num(g, "seconds", 150, 65000) == 60 && num(g, "tokens", 150, 65000) == 50 && is(g, "reason", NULL));
    CHECK(goal_not_yet(g, "two fail", 1, 8) == 1 && num(g, "turns", 0, 0) == 1 && is(g, "reason", "two fail"));
    t = goal_end(g, GOAL_LIMIT, "20 turns", 300, 125000);
    CHECK(t && !strcmp(t, "tests pass") && !goal_text(g));
    free(t);
    CHECK(is(g, "ended", "limit") && is(g, "condition", "tests pass"));
    CHECK(num(g, "seconds", 999, 999999) == 120 && num(g, "tokens", 999, 999999) == 200 && num(g, "turns", 0, 0) == 2);
    goal_restore(g, "again", 1000);
    CHECK(num(g, "turns", 0, 1000) == 0 && num(g, "seconds", 0, 3000) == 2 && is(g, "ended", NULL));
    /* characters count, not bytes */
    char *longest = xmalloc(GOAL_TEXT_MAX * 2 + 2);
    for (int i = 0; i < GOAL_TEXT_MAX; i++) memcpy(longest + 2 * i, "\xc3\xa9", 2);
    longest[GOAL_TEXT_MAX * 2] = 0;
    CHECK(goal_set(g, longest, 0, 0, err, sizeof err) == 0);
    strcpy(longest + GOAL_TEXT_MAX * 2, "x");
    CHECK(goal_set(g, longest, 0, 0, err, sizeof err) != 0 && strstr(err, "4001"));
    free(longest);
    goal_free(g);
}

static void test_talk(void) {
    Goal *g = goal_new();
    char err[200];
    goal_set(g, "x", 0, 0, err, sizeof err);
    for (int i = 0; i < 7; i++) CHECK(goal_not_yet(g, "r", 0, 8) == 1);
    CHECK(goal_not_yet(g, "r", 1, 8) == 1);             /* a tool: from the start */
    for (int i = 0; i < 7; i++) CHECK(goal_not_yet(g, "r", 0, 8) == 1);
    CHECK(goal_not_yet(g, "r", 0, 8) == 0);
    goal_person(g);
    CHECK(goal_not_yet(g, "r", 0, 8) == 1);
    for (int i = 0; i < 30; i++) CHECK(goal_not_yet(g, "r", 0, 0) == 1);
    goal_free(g);
}

static void test_retries(void) {
    Goal *g = goal_new();
    char err[200];
    int last;
    CHECK(goal_retry(g, 0) == 0);
    goal_set(g, "x", 0, 0, err, sizeof err);
    CHECK(goal_due(g, 1, &last) == GOAL_NOTHING);
    for (int i = 0; i < 3; i++) {
        int s = goal_retry(g, 1000);
        CHECK(s > 0 && goal_due(g, 1000 + s * 1000 - 1, &last) == GOAL_NOTHING);
        CHECK(goal_due(g, 1000 + s * 1000, &last) == GOAL_RETRY && goal_due(g, 1000 + s * 1000, &last) == GOAL_NOTHING);
    }
    CHECK(goal_retry(g, 0) == 0);
    goal_person(g);
    CHECK(goal_retry(g, 0) > 0);
    goal_person(g);                                     /* he goes on by himself */
    CHECK(goal_due(g, 999 * MIN, &last) == GOAL_NOTHING);
    setenv("CLAUDE_CODE_GOAL_CHECKIN_MINUTES", "0", 1);
    CHECK(goal_retry(g, 0) == 0);
    unsetenv("CLAUDE_CODE_GOAL_CHECKIN_MINUTES");
    goal_free(g);
}

static void test_check_ins(void) {
    Goal *g = goal_new();
    char err[200];
    int last;
    CHECK(!goal_waits(g, 0));
    goal_set(g, "x", 0, 0, err, sizeof err);
    CHECK(!goal_waits(g, MIN) && !goal_waits(g, 30 * MIN) && goal_waits(g, 31 * MIN));
    CHECK(!goal_waits(g, 90 * MIN) && goal_waits(g, 91 * MIN));          /* an hour later */
    CHECK(!goal_waits(g, 210 * MIN) && goal_waits(g, 211 * MIN));        /* then every two */
    CHECK(!goal_waits(g, 330 * MIN) && goal_waits(g, 331 * MIN));
    goal_waits_no_more(g);
    CHECK(goal_due(g, 9999 * MIN, &last) == GOAL_NOTHING);
    /* idle: three, until the person is back */
    CHECK(!goal_waits(g, 1000 * MIN));
    CHECK(goal_due(g, 1029 * MIN, &last) == GOAL_NOTHING);
    CHECK(goal_due(g, 1030 * MIN, &last) == GOAL_CHECK_IN && !last);
    CHECK(goal_due(g, 1090 * MIN, &last) == GOAL_CHECK_IN && !last);
    CHECK(goal_due(g, 1210 * MIN, &last) == GOAL_CHECK_IN && last);
    CHECK(goal_due(g, 5000 * MIN, &last) == GOAL_NOTHING);
    goal_person(g);
    CHECK(goal_due(g, 5000 * MIN, &last) == GOAL_CHECK_IN);
    static const struct { const char *env; long minutes; } E[] = { { "5", 5 }, { "0", 0 }, { "10081", 30 }, { "2.5", 30 }, { "-1", 30 } };
    for (size_t i = 0; i < sizeof E / sizeof *E; i++) {
        setenv("CLAUDE_CODE_GOAL_CHECKIN_MINUTES", E[i].env, 1);
        goal_set(g, "x", 0, 0, err, sizeof err);
        goal_waits(g, MIN);
        if (E[i].minutes) CHECK(!goal_waits(g, E[i].minutes * MIN) && goal_waits(g, (E[i].minutes + 1) * MIN));
        else CHECK(!goal_waits(g, 9999 * MIN) && goal_due(g, 9999 * MIN, &last) == GOAL_NOTHING);
    }
    unsetenv("CLAUDE_CODE_GOAL_CHECKIN_MINUTES");
    goal_free(g);
}

int main(void) {
    test_life();
    test_talk();
    test_retries();
    test_check_ins();
    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("test_goal: all checks passed\n");
    return 0;
}
