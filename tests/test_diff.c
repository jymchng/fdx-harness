/* fdx - tests/test_diff.c */
#include "../src/diffutil.h"
#include "../src/util.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/resource.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static long peak_mb(void) {
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
    return (long)(u.ru_maxrss / (1024 * 1024));
#else
    return (long)(u.ru_maxrss / 1024);
#endif
}

/* `n` lines "<tag><i>", with `changed` in place of line n/2 (NULL = none) */
static char *lines(int n, const char *tag, const char *changed) {
    Sb s; sb_init(&s);
    for (int i = 0; i < n; i++) {
        if (changed && i == n / 2) sb_addf(&s, "%s\n", changed);
        else sb_addf(&s, "%s%d\n", tag, i);
    }
    return s.s;
}

static void test_large(void) {
    int add = 0, del = 0;
    /* nothing in common: the search ends before it takes much memory */
    char *a = lines(3000, "a", NULL), *b = lines(2990, "b", NULL);
    diff_stats(a, b, &add, &del);
    CHECK(add == 2990 && del == 3000);
    if (peak_mb() >= 200) fprintf(stderr, "peak %ld MB\n", peak_mb());
    CHECK(peak_mb() < 200);
    free(a); free(b);

    /* a long file with one change is still shown as one change */
    a = lines(20000, "l", NULL); b = lines(20000, "l", "CHANGED");
    char *d = diff_unified(a, b, "f", "f");
    CHECK(strstr(d, "@@ -9998,7 +9998,7 @@\n") && strstr(d, "-l10000\n+CHANGED\n") && strlen(d) < 200);
    free(d);
    diff_stats(a, b, &add, &del);
    CHECK(add == 1 && del == 1);
    free(a); free(b);

    a = lines(20000, "a", NULL); b = lines(20000, "b", NULL);
    d = diff_unified(a, b, "f", "f");
    CHECK(!strcmp(d, "(diff too large to display)\n"));
    free(d); free(a); free(b);

    a = lines(210000, "l", NULL); b = lines(210000, "l", "CHANGED");
    d = diff_unified(a, b, "f", "f");
    CHECK(!strcmp(d, "(diff too large to display)\n"));
    free(d);
    diff_stats(a, b, &add, &del);
    CHECK(add == 1 && del == 1);
    diff_stats("x\n", b, &add, &del);
    CHECK(add == 210000 && del == 1);
    free(a); free(b);
}

int main(void) {
    test_large();
    /* stats: simple change */
    int add = 0, del = 0;
    diff_stats("a\nb\nc\n", "a\nx\nc\n", &add, &del);
    CHECK(add == 1 && del == 1);

    diff_stats("", "new\nlines\n", &add, &del);
    CHECK(add == 2 && del == 0);

    diff_stats("old\n", "", &add, &del);
    CHECK(add == 0 && del == 1);

    diff_stats("same\n", "same\n", &add, &del);
    CHECK(add == 0 && del == 0);

    /* unified output */
    char *d = diff_unified("const user = validateUser(data);\nconst x = 1;\n",
                           "const user = await validateUser(data);\nconst x = 1;\n",
                           "a/auth.js", "b/auth.js");
    CHECK(strstr(d, "--- a/auth.js") != NULL);
    CHECK(strstr(d, "+++ b/auth.js") != NULL);
    CHECK(strstr(d, "@@") != NULL);
    CHECK(strstr(d, "-const user = validateUser(data);") != NULL);
    CHECK(strstr(d, "+const user = await validateUser(data);") != NULL);
    CHECK(strstr(d, " const x = 1;") != NULL);
    free(d);

    /* multi-hunk: two changes more than 2*CTX apart */
    const char *big_before = "l1\nl2\nl3\nl4\nl5\nl6\nl7\nl8\nl9\nl10\n";
    const char *big_after  = "L1\nl2\nl3\nl4\nl5\nl6\nl7\nl8\nl9\nL10\n";
    d = diff_unified(big_before, big_after, "f", "f");
    int hunks = 0;
    for (const char *p = d; (p = strstr(p, "@@ -")) != NULL; p++) hunks++;
    CHECK(hunks == 2);
    CHECK(strstr(d, "-l1") != NULL && strstr(d, "+L1") != NULL);
    CHECK(strstr(d, "-l10") != NULL && strstr(d, "+L10") != NULL);
    free(d);

    /* creation: NULL before */
    d = diff_unified(NULL, "hello\n", NULL, "new.txt");
    CHECK(strstr(d, "+hello") != NULL);
    free(d);

    /* no differences -> explicit note (no hunks) */
    d = diff_unified("x\n", "x\n", "f", "f");
    CHECK(strstr(d, "@@") == NULL);
    free(d);

    /* larger stress: 200 lines, one change */
    {
        Sb a, b2;
        sb_init(&a); sb_init(&b2);
        for (int i = 0; i < 200; i++) {
            sb_addf(&a, "line %d\n", i);
            if (i == 50) sb_addf(&b2, "CHANGED %d\n", i);
            else sb_addf(&b2, "line %d\n", i);
        }
        d = diff_unified(a.s, b2.s, "a", "b");
        CHECK(strstr(d, "+CHANGED 50") != NULL);
        free(d);
        sb_free(&a); sb_free(&b2);
    }

    if (fails == 0) { printf("test_diff: OK\n"); return 0; }
    return 1;
}
