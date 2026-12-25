/* Scheduled prompts: cron expressions, when a task runs, /loop's intervals. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/engine/engine.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static time_t at(const char *text) {
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    if (!strptime(text, "%Y-%m-%d %H:%M:%S", &tm)) { fprintf(stderr, "bad time %s\n", text); exit(1); }
    tm.tm_isdst = -1;
    return mktime(&tm);
}

static void test_cron(void) {
    /* 2026-12-24 is a Thursday */
    static const struct { const char *cron, *next; } T[] = {
        { "* * * * *", "2026-12-24 10:08:00" },
        { "*/5 * * * *", "2026-12-24 10:10:00" },
        { "7 * * * *", "2026-12-24 11:07:00" },
        { "0 9 * * *", "2026-12-25 09:00:00" },
        { "0 9 * * 1-5", "2026-12-25 09:00:00" },
        { "0 9 * * 6", "2026-12-26 09:00:00" },
        { "0 9 * * 0", "2026-12-27 09:00:00" },
        { "0 9 * * 7", "2026-12-27 09:00:00" },
        { "0 9 * * 5-7", "2026-12-25 09:00:00" },
        { "30 14 15 3 *", "2027-03-15 14:30:00" },
        { "1,15,30 10-12/2 * * *", "2026-12-24 10:15:00" },
        { "0 0 1 * 1", "2026-12-28 00:00:00" },          /* either day */
        { "0 0 29 2 *", "2028-02-29 00:00:00" },
        { "0 0 31 2 *", NULL }, { "* * * *", NULL }, { "* * * * * *", NULL }, { "60 * * * *", NULL },
        { "*/0 * * * *", NULL }, { "5/2 * * * *", NULL }, { "9-5 * * * *", NULL }, { "0 9 * * MON", NULL },
        { "0 9 L * *", NULL }, { "0 0 0 * *", NULL }, { "1, * * * *", NULL }, { "", NULL }, { "-1 * * * *", NULL },
        { "99999999999 * * * *", NULL },
    };
    time_t now = at("2026-12-24 10:07:30");
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        time_t got = sched_cron_next(T[i].cron, now), want = T[i].next ? at(T[i].next) : 0;
        if (got != want) {
            char when[40];
            sched_when(got, now, when, sizeof when);
            fprintf(stderr, "FAIL '%s': %s\n", T[i].cron, got ? when : "never");
            fails++;
        }
    }
}

/* Over the days on which the clocks change, a daily task comes once a day. */
static void test_clock_change(void) {
    setenv("TZ", "Europe/Berlin", 1);
    tzset();
    static const char *const FROM[] = { "2026-03-27 12:00:00", "2026-10-23 12:00:00" };
    for (int k = 0; k < 2; k++) {
        time_t t = at(FROM[k]);
        for (int i = 0; i < 4; i++) {
            time_t n = sched_cron_next("0 9 * * *", t);
            CHECK(n > t && n - t <= 26 * 3600);
            struct tm tm;
            localtime_r(&n, &tm);
            CHECK(tm.tm_hour == 9 && tm.tm_min == 0);
            t = n;
        }
    }
    setenv("TZ", "UTC", 1);
    tzset();
}

static long next_of(Sched *s, const char *id) {
    JVal *l = sched_list(s);
    long n = -1;
    for (size_t i = 0; i < j_arr_len(l); i++)
        if (!strcmp(j_as_str(j_obj_get(j_arr_get(l, i), "id"), ""), id)) n = j_as_long(j_obj_get(j_arr_get(l, i), "next"), 0);
    j_free(l);
    return n;
}

static void test_runs(void) {
    int paced;
    time_t now = at("2026-12-24 10:07:30");
    char id[9], got[9], err[256];
    Sched *s = sched_new();
    for (int i = 0; i < 40; i++) {                      /* the delay goes by the id */
        CHECK(sched_add(s, "0 * * * *", "hourly", 1, 0, now, id, err, sizeof err) == 0);
        time_t due = next_of(s, id);
        CHECK(due >= at("2026-12-24 11:00:00") && due <= at("2026-12-24 11:30:00"));
        CHECK(sched_take_due(s, due - 1, got, &paced) == NULL);
        char *p = sched_take_due(s, due, got, &paced);
        CHECK(p && !strcmp(p, "hourly") && !strcmp(got, id));
        free(p);
        CHECK(next_of(s, id) == due + 3600);            /* as late as before */
        CHECK(sched_delete(s, id) == 0 && sched_delete(s, id) != 0);
        CHECK(sched_add(s, "30 12 * * *", "once", 0, 0, now, id, err, sizeof err) == 0);
        due = next_of(s, id);
        CHECK(due <= at("2026-12-24 12:30:00") && due >= at("2026-12-24 12:28:30"));
        CHECK(sched_delete(s, id) == 0);
    }
    /* once, on the minute, and gone */
    CHECK(sched_add(s, "3 15 * * *", "tea", 0, 0, now, id, err, sizeof err) == 0);
    CHECK(next_of(s, id) == at("2026-12-24 15:03:00"));
    char *p = sched_take_due(s, at("2026-12-24 15:03:00"), got, &paced);
    CHECK(p && !strcmp(p, "tea") && sched_count(s) == 0);
    free(p);
    /* every five minutes: before the prompt cache is gone. What was missed in
     * a long turn comes once */
    CHECK(sched_add(s, "*/5 * * * *", "poll", 1, 1, now, id, err, sizeof err) == 0);
    CHECK(next_of(s, id) == at("2026-12-24 10:10:00"));
    now = at("2026-12-24 12:00:07");
    free(sched_take_due(s, now, got, &paced));
    CHECK(next_of(s, id) == now + 285 && sched_take_due(s, now, got, &paced) == NULL);
    /* after 30 days once more, then never */
    now += 31L * 86400;
    p = sched_take_due(s, now, got, &paced);
    CHECK(p != NULL && sched_count(s) == 0);
    free(p);
    /* no room */
    for (int i = 0; i < SCHED_MAX; i++) CHECK(sched_add(s, "0 9 * * *", "x", 1, i % 2, now, id, err, sizeof err) == 0);
    CHECK(sched_add(s, "0 9 * * *", "x", 1, 0, now, id, err, sizeof err) != 0 && strstr(err, "at most 50"));
    CHECK(sched_stop_loops(s) == SCHED_MAX / 2 && sched_count(s) == SCHED_MAX / 2);
    CHECK(sched_add(s, "x", "x", 1, 0, now, id, err, sizeof err) != 0 && strstr(err, "five fields"));
    CHECK(sched_add(s, "0 9 * * *", " \n", 1, 0, now, id, err, sizeof err) != 0);
    CHECK(sched_add(s, "0 0 31 2 *", "x", 0, 0, now, id, err, sizeof err) != 0 && strstr(err, "never"));
    sched_free(s);
}

static void test_restore(void) {
    time_t now = at("2026-12-24 10:07:30");
    char id[9], once[9], late[9], err[256];
    Sched *s = sched_new(), *t = sched_new();
    CHECK(sched_add(s, "*/10 * * * *", "watch", 1, 1, now, id, err, sizeof err) == 0);
    CHECK(sched_add(s, "3 15 * * *", "tea", 0, 0, now, once, err, sizeof err) == 0);
    CHECK(sched_add(s, "3 11 * * *", "gone", 0, 0, now, late, err, sizeof err) == 0);
    JVal *l = sched_list(s);
    time_t then = at("2026-12-24 12:01:00");
    sched_restore(t, l, then);
    sched_restore(t, l, then);                          /* not twice */
    CHECK(sched_count(t) == 2 && next_of(t, once) == at("2026-12-24 15:03:00") && next_of(t, late) == -1);
    CHECK(next_of(t, id) >= then && next_of(t, id) <= then + 1200);
    sched_free(t);
    t = sched_new();
    sched_restore(t, l, now + 40L * 86400);
    CHECK(sched_count(t) == 0);
    j_free(l);
    l = j_parse("[1,{\"id\":\"../../ab\",\"prompt\":\"x\"},{\"id\":\"0000000a\",\"schedule\":\"no\",\"prompt\":\"x\","
                "\"recurring\":true,\"created\":4000000000}]", 118);
    sched_restore(t, l, now);
    CHECK(sched_count(t) == 0);
    j_free(l);
    sched_free(t);
    sched_free(s);
}

static void test_self_paced(void) {
    time_t now = at("2026-12-24 10:07:30"), when;
    char id[9], old[9], got[9], err[256];
    int paced;
    Sched *s = sched_new();
    CHECK(sched_wakeup(s, 60, 0, now, &when, err, sizeof err) != 0 && strstr(err, "no self-paced loop"));
    CHECK(sched_iteration_over(s, now, 1) == 0 && !sched_cancel_wakeup(s));
    /* a second one takes the place of the first */
    CHECK(sched_pace(s, "first", now, old, err, sizeof err) == 0 && sched_pace(s, "watch", now, id, err, sizeof err) == 0);
    CHECK(sched_count(s) == 1 && next_of(s, old) == -1);
    char *p = sched_take_due(s, now, got, &paced);
    CHECK(p && !strcmp(p, "watch") && paced && !strcmp(got, id));
    free(p);
    /* while the iteration runs nothing is due, and nothing waits */
    CHECK(sched_take_due(s, now + 9999, got, &paced) == NULL && !sched_cancel_wakeup(s) && next_of(s, id) == -1);
    /* one minute to one hour */
    CHECK(sched_wakeup(s, 5, 0, now, &when, err, sizeof err) == 0 && when == now + 60);
    CHECK(sched_wakeup(s, 86400, 0, now, &when, err, sizeof err) == 0 && when == now + 3600);
    CHECK(sched_iteration_over(s, now, 0) == 0);
    JVal *l = sched_list(s);
    CHECK(!strcmp(j_as_str(j_obj_get(j_arr_get(l, 0), "schedule"), ""), "7 11 24 12 *"));
    /* a session that was away when it was due does not make up for it */
    Sched *t = sched_new();
    sched_restore(t, l, now + 3601);
    CHECK(sched_count(t) == 0);
    sched_restore(t, l, now + 60);
    CHECK(sched_count(t) == 1 && next_of(t, id) == now + 3600 && sched_cancel_wakeup(t) && sched_count(t) == 0);
    sched_free(t);
    j_free(l);
    /* nothing scheduled: the end, or one more chance from the second on */
    now += 3600;
    free(sched_take_due(s, now, got, &paced));
    CHECK(sched_iteration_over(s, now, 1) == 2 && next_of(s, id) == now + 1200);
    now += 1200;
    free(sched_take_due(s, now, got, &paced));
    CHECK(sched_iteration_over(s, now, 1) == 1 && sched_count(s) == 0);
    CHECK(sched_pace(s, "", now, id, err, sizeof err) == 0);
    free(sched_take_due(s, now, got, &paced));
    CHECK(sched_iteration_over(s, now, 1) == 1 && sched_count(s) == 0);
    /* stop, and the end after 30 days */
    CHECK(sched_pace(s, "x", now, id, err, sizeof err) == 0);
    CHECK(sched_wakeup(s, 0, 1, now, &when, err, sizeof err) == 0 && !when && sched_count(s) == 0);
    CHECK(sched_pace(s, "x", now, id, err, sizeof err) == 0);
    CHECK(sched_wakeup(s, 60, 0, now + 30L * 86400, &when, err, sizeof err) != 0 && strstr(err, "30 days") && sched_count(s) == 0);
    sched_free(s);
}

static void write_loop_md(const char *base, const char *text, size_t n) {
    char *dir = path_join(base, ".claude"), *f = path_join(dir, "loop.md");
    CHECK(fs_mkdir_p(dir) == 0 && fs_write_file(f, text, n) == 0);
    free(dir);
    free(f);
}

static void test_default_prompt(void) {
    char base[] = "/tmp/fdx_sched_XXXXXX";
    CHECK(mkdtemp(base) != NULL);
    char *home = path_join(base, "home"), *proj = path_join(base, "proj");
    const char *from = "";
    char *p = sched_default_prompt(proj, home, &from);
    CHECK(!from && strstr(p, "pull request"));
    free(p);
    write_loop_md(home, "of the home", 11);
    write_loop_md(proj, " \n", 2);                     /* empty: as if it were not there */
    p = sched_default_prompt(proj, home, &from);
    CHECK(from && !strcmp(from, "~/.claude/loop.md") && !strcmp(p, "of the home"));
    free(p);
    char *big = xmalloc(30001);
    memset(big, 'a', 30000);
    memcpy(big + 24999, "\xc3\xa9", 2);                /* across the limit */
    write_loop_md(proj, big, 30000);
    p = sched_default_prompt(proj, home, &from);
    CHECK(from && !strcmp(from, ".claude/loop.md") && strlen(p) == 24999);
    free(p);
    p = sched_default_prompt(NULL, home, &from);        /* the project is not trusted */
    CHECK(!strcmp(p, "of the home"));
    free(p);
    free(big);
    static const char *const MADE[] = { "home/.claude/loop.md", "proj/.claude/loop.md" };
    static const char *const DIRS[] = { "home/.claude", "home", "proj/.claude", "proj" };
    for (size_t i = 0; i < 2; i++) { char *f = path_join(base, MADE[i]); unlink(f); free(f); }
    for (size_t i = 0; i < 4; i++) { char *d = path_join(base, DIRS[i]); rmdir(d); free(d); }
    rmdir(base);
    free(home);
    free(proj);
}

static void test_loop_args(void) {
    static const struct { const char *arg; long s; const char *prompt; } T[] = {
        { "5m check the deploy", 300, "check the deploy" }, { "30m", 1800, "" }, { "", 0, "" },
        { "check the deploy", 0, "check the deploy" }, { "check it every 2 hours", 7200, "check it" },
        { "check it every hour", 3600, "check it" }, { "look at every file", 0, "look at every file" },
        { "90s ping", 90, "ping" }, { "2d x", 172800, "x" }, { "5 apples", 0, "5 apples" },
        { "20m /review-pr 1234", 1200, "/review-pr 1234" }, { "0m x", 0, "0m x" }, { "every 10 minutes", 600, "" },
    };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        char *p = NULL;
        long s = sched_loop_args(T[i].arg, &p);
        if (s != T[i].s || strcmp(p, T[i].prompt)) {
            fprintf(stderr, "FAIL /loop %s: %ld '%s'\n", T[i].arg, s, p);
            fails++;
        }
        free(p);
    }
    static const struct { long s; const char *cron; long picked; } C[] = {
        { 1, "* * * * *", 60 }, { 300, "*/5 * * * *", 300 }, { 420, "*/6 * * * *", 360 }, { 5400, "7 * * * *", 3600 },
        { 7200, "7 */2 * * *", 7200 }, { 86400, "7 10 * * *", 86400 }, { 172800, "7 10 */2 * *", 172800 },
    };
    time_t now = at("2026-12-24 10:07:30");
    for (size_t i = 0; i < sizeof C / sizeof *C; i++) {
        char cron[64];
        long got = sched_interval_cron(C[i].s, now, cron, sizeof cron);
        if (got != C[i].picked || strcmp(cron, C[i].cron) || !sched_cron_next(cron, now)) {
            fprintf(stderr, "FAIL interval %ld: %s, %ld\n", C[i].s, cron, got);
            fails++;
        }
    }
}

int main(void) {
    setenv("TZ", "UTC", 1);
    tzset();
    test_cron();
    test_clock_change();
    test_runs();
    test_restore();
    test_self_paced();
    test_default_prompt();
    test_loop_args();
    if (fails) { fprintf(stderr, "test_schedule: %d failure(s)\n", fails); return 1; }
    printf("test_schedule: OK\n");
    return 0;
}
