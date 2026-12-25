/* fdx - schedule.c: prompts that a session sends itself later (CronCreate,
 * /loop, ScheduleWakeup). Behaviour as documented for Claude Code (scheduled-tasks): five-field
 * cron in local time, 50 tasks, a recurring one ends after 30 days, missed runs
 * are not caught up. The session asks once a second, between turns, what is
 * due; nothing here runs by itself. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SCHED_LIFE   (30L * 86400)       /* of a recurring task */
#define SCHED_PROMPT 20000               /* longest prompt */

typedef struct {
    char id[9], cron[128];
    char *prompt;
    int recurring, loop;
    int paced, runs, extra;              /* self-paced: iterations so far, the last chance was given */
    time_t created, due;                 /* due 0: an iteration of a self-paced loop runs */
} Task;

struct Sched {
    pthread_mutex_t mx;
    Task t[SCHED_MAX];
    int n;
};

/* ---- cron expressions ---- */

typedef struct {
    unsigned long long min;
    unsigned hour, dom, mon, dow;
    int any_dom, any_dow;                /* the field begins with '*' */
} Cron;

static int number(const char **p, int *v) {
    if (!isdigit((unsigned char)**p)) return -1;
    *v = 0;
    while (isdigit((unsigned char)**p)) {
        if (*v > 99) return -1;
        *v = *v * 10 + (*(*p)++ - '0');
    }
    return 0;
}

/* One field: a list of *, N or N-M, each * and N-M with an optional /STEP. */
static int field(const char *s, int lo, int hi, unsigned long long *bits) {
    *bits = 0;
    for (;;) {
        int a = lo, b = hi, step = 1, range = 1;
        if (*s == '*') s++;
        else {
            if (number(&s, &a) != 0) return -1;
            b = a;
            range = 0;
            if (*s == '-') {
                s++;
                if (number(&s, &b) != 0) return -1;
                range = 1;
            }
        }
        if (*s == '/') {
            s++;
            if (!range || number(&s, &step) != 0 || step < 1) return -1;
        }
        if (a < lo || b > hi || a > b) return -1;
        for (int i = a; i <= b; i += step) *bits |= 1ULL << i;
        if (!*s) return 0;
        if (*s++ != ',') return -1;
    }
}

static int cron_parse(const char *text, Cron *c) {
    char buf[128], *f[6], *save = NULL;
    int n = 0;
    if (!text || strlen(text) >= sizeof buf) return -1;
    snprintf(buf, sizeof buf, "%s", text);
    for (char *w = strtok_r(buf, " \t", &save); w; w = strtok_r(NULL, " \t", &save)) {
        if (n == 5) return -1;
        f[n++] = w;
    }
    unsigned long long h, d, m, w;
    if (n != 5 || field(f[0], 0, 59, &c->min) || field(f[1], 0, 23, &h) || field(f[2], 1, 31, &d) ||
        field(f[3], 1, 12, &m) || field(f[4], 0, 7, &w)) return -1;
    c->hour = (unsigned)h;
    c->dom = (unsigned)d;
    c->mon = (unsigned)m;
    c->dow = (unsigned)((w | w >> 7) & 0x7f);          /* 7 is Sunday, too */
    c->any_dom = f[2][0] == '*';
    c->any_dow = f[4][0] == '*';
    return 0;
}

static int day_matches(const Cron *c, const struct tm *tm) {
    int dom = c->dom >> tm->tm_mday & 1, dow = c->dow >> tm->tm_wday & 1;
    return c->any_dom || c->any_dow ? dom && dow : dom || dow;
}

/* The first minute after `after` that matches, or 0. */
static time_t next_match(const Cron *c, time_t after) {
    time_t t = after - after % 60 + 60;
    for (int steps = 0; steps < 20000; steps++) {
        struct tm tm;
        if (!localtime_r(&t, &tm)) return 0;
        time_t was = t;
        if (!(c->mon >> (tm.tm_mon + 1) & 1)) {
            tm.tm_mon++;
            tm.tm_mday = 1;
        } else if (!day_matches(c, &tm)) {
            tm.tm_mday++;
        } else if (!(c->hour >> tm.tm_hour & 1)) {
            t += 3600 - tm.tm_min * 60 - tm.tm_sec;
            continue;
        } else if (!(c->min >> tm.tm_min & 1)) {
            t += 60;
            continue;
        } else {
            return t;
        }
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        tm.tm_isdst = -1;
        t = mktime(&tm);
        if (t <= was) t = was + 3600;                  /* a change of the clock */
    }
    return 0;
}

time_t sched_cron_next(const char *cron, time_t after) {
    Cron c;
    return cron_parse(cron, &c) == 0 ? next_match(&c, after) : 0;
}

/* When a task runs: not all sessions in the same second. A recurring one is
 * late by the same part of its gap every time, a single one on the half hour
 * a little early; every five minutes means just before the prompt cache of the
 * last run is gone. `ran`: this is right after a run at `now`. */
static time_t due_after(const Task *t, time_t now, int ran) {
    Cron c;
    if (cron_parse(t->cron, &c) != 0) return 0;
    time_t at = next_match(&c, now);
    if (!at) return 0;
    double part = (double)strtoul(t->id, NULL, 16) / 4294967296.0;
    if (!t->recurring) {
        struct tm tm;
        if (!localtime_r(&at, &tm) || tm.tm_min % 30) return at;
        time_t early = at - (time_t)(part * 90);
        return early > now ? early : now;
    }
    if (!strcmp(t->cron, "*/5 * * * *")) return ran ? now + 285 : at;
    time_t then = next_match(&c, at);
    double late = then ? (double)(then - at) / 2 : 0;
    if (late > 1800) late = 1800;
    return at + (time_t)(part * late);
}

/* ---- intervals ---- */

static long unit_seconds(const char *u, size_t n) {
    static const struct { const char *name; long s; } U[] = {
        { "s", 1 }, { "sec", 1 }, { "secs", 1 }, { "second", 1 }, { "seconds", 1 },
        { "m", 60 }, { "min", 60 }, { "mins", 60 }, { "minute", 60 }, { "minutes", 60 },
        { "h", 3600 }, { "hr", 3600 }, { "hrs", 3600 }, { "hour", 3600 }, { "hours", 3600 },
        { "d", 86400 }, { "day", 86400 }, { "days", 86400 },
    };
    for (size_t i = 0; i < sizeof U / sizeof *U; i++)
        if (strlen(U[i].name) == n && !strncasecmp(U[i].name, u, n)) return U[i].s;
    return 0;
}

/* "5m", "2 hours", "hour"; the whole of `s` up to n. 0 = not an interval. */
static long interval(const char *s, size_t n, int words) {
    size_t i = 0;
    long v = 0;
    while (i < n && isdigit((unsigned char)s[i]) && v < 100000) v = v * 10 + (s[i++] - '0');
    int counted = i > 0;
    if (words) while (i < n && s[i] == ' ') i++;
    long u = unit_seconds(s + i, n - i);
    if (!u || (!counted && !words)) return 0;
    return (counted ? v : 1) * u;
}

long sched_loop_args(const char *arg, char **prompt) {
    while (*arg == ' ') arg++;
    size_t first = strcspn(arg, " \n"), len = strlen(arg);
    long s = interval(arg, first, 0);
    if (s > 0) {
        const char *p = arg + first;
        while (*p == ' ') p++;
        *prompt = xstrdup(p);
        return s;
    }
    while (len && arg[len - 1] == ' ') len--;
    for (size_t i = len; i-- > 0; ) {
        if (strncasecmp(arg + i, "every ", 6) || (i && arg[i - 1] != ' ')) continue;
        s = interval(arg + i + 6, len - i - 6, 1);
        if (s <= 0) break;
        while (i && arg[i - 1] == ' ') i--;
        *prompt = xstrndup(arg, i);
        return s;
    }
    *prompt = xstrndup(arg, len);
    return 0;
}

long sched_interval_cron(long seconds, time_t now, char *cron, size_t n) {
    static const long STEP[] = { 60, 120, 180, 240, 300, 360, 600, 720, 900, 1200, 1800, 3600, 7200, 10800,
                                 14400, 21600, 28800, 43200, 86400, 172800, 259200, 432000, 604800, 864000 };
    long want = (seconds + 59) / 60 * 60, best = STEP[0];
    for (size_t i = 0; i < sizeof STEP / sizeof *STEP; i++)
        if (labs(STEP[i] - want) < labs(best - want)) best = STEP[i];
    struct tm tm;
    if (!localtime_r(&now, &tm)) memset(&tm, 0, sizeof tm);
    if (best == 60) snprintf(cron, n, "* * * * *");
    else if (best < 3600) snprintf(cron, n, "*/%ld * * * *", best / 60);
    else if (best == 3600) snprintf(cron, n, "%d * * * *", tm.tm_min);
    else if (best < 86400) snprintf(cron, n, "%d */%ld * * *", tm.tm_min, best / 3600);
    else if (best == 86400) snprintf(cron, n, "%d %d * * *", tm.tm_min, tm.tm_hour);
    else snprintf(cron, n, "%d %d */%ld * *", tm.tm_min, tm.tm_hour, best / 86400);
    return best;
}

/* ---- the tasks of a session ---- */

Sched *sched_new(void) {
    Sched *s = xcalloc(1, sizeof *s);
    pthread_mutex_init(&s->mx, NULL);
    return s;
}

void sched_free(Sched *s) {
    if (!s) return;
    for (int i = 0; i < s->n; i++) free(s->t[i].prompt);
    pthread_mutex_destroy(&s->mx);
    free(s);
}

static void drop(Sched *s, int i) {
    free(s->t[i].prompt);
    memmove(s->t + i, s->t + i + 1, (size_t)(--s->n - i) * sizeof *s->t);
}

static int find(const Sched *s, const char *id) {
    for (int i = 0; i < s->n; i++) if (!strcmp(s->t[i].id, id)) return i;
    return -1;
}

static int bad_prompt(const char *prompt, int loop, char *err, size_t errn) {
    if (prompt && strlen(prompt) <= SCHED_PROMPT && (loop || prompt[strspn(prompt, " \t\r\n")])) return 0;
    snprintf(err, errn, "the prompt must have 1 to %d characters", SCHED_PROMPT);
    return 1;
}

/* Eight hex digits. No secret: they tell the tasks of a session apart, and
 * those of many sessions when each one starts. */
static void new_id(const Sched *s, char id[9]) {
    static unsigned long long x;
    if (!x) x = (unsigned long long)now_ms() * 1000003 ^ (unsigned long long)getpid() << 40;
    do {
        x += 0x9e3779b97f4a7c15ULL;                    /* splitmix64 */
        unsigned long long z = x;
        z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ z >> 27) * 0x94d049bb133111ebULL;
        snprintf(id, 9, "%08x", (unsigned)(z >> 32));
    } while (find(s, id) >= 0);
}

int sched_add(Sched *s, const char *cron, const char *prompt, int recurring, int loop, time_t now,
              char id[9], char *err, size_t errn) {
    Cron c;
    if (cron_parse(cron, &c) != 0) {
        snprintf(err, errn, "'%.60s' is not a cron expression of five fields: minute hour day-of-month month "
                 "day-of-week, with numbers, *, lists, ranges and steps", cron ? cron : "");
        return -1;
    }
    if (bad_prompt(prompt, loop, err, errn)) return -1;
    Task t = { .recurring = recurring, .loop = loop, .created = now };
    snprintf(t.cron, sizeof t.cron, "%s", cron);
    pthread_mutex_lock(&s->mx);
    int rc = -1;
    new_id(s, t.id);
    t.due = due_after(&t, now, 0);
    if (!t.due) snprintf(err, errn, "'%s' never comes", t.cron);
    else if (s->n == SCHED_MAX) snprintf(err, errn, "a session holds at most %d scheduled tasks", SCHED_MAX);
    else {
        t.prompt = xstrdup(prompt);
        s->t[s->n++] = t;
        memcpy(id, t.id, 9);
        rc = 0;
    }
    pthread_mutex_unlock(&s->mx);
    return rc;
}

/* ---- the self-paced loop ---- */

static int paced(const Sched *s) {
    for (int i = 0; i < s->n; i++) if (s->t[i].paced) return i;
    return -1;
}

/* A single time, as cron says it: hooks and lists show it. */
static void wake_at(Task *t, time_t at) {
    struct tm tm;
    t->due = at;
    if (!localtime_r(&at, &tm)) return;
    snprintf(t->cron, sizeof t->cron, "%d %d %d %d *", tm.tm_min, tm.tm_hour, tm.tm_mday, tm.tm_mon + 1);
}

int sched_pace(Sched *s, const char *prompt, time_t now, char id[9], char *err, size_t errn) {
    if (bad_prompt(prompt, 1, err, errn)) return -1;
    Task t = { .loop = 1, .paced = 1, .created = now };
    wake_at(&t, now);
    pthread_mutex_lock(&s->mx);
    int rc = -1, old = paced(s);
    if (old < 0 && s->n == SCHED_MAX) snprintf(err, errn, "a session holds at most %d scheduled tasks", SCHED_MAX);
    else {
        if (old >= 0) drop(s, old);
        new_id(s, t.id);
        t.prompt = xstrdup(prompt);
        s->t[s->n++] = t;
        memcpy(id, t.id, 9);
        rc = 0;
    }
    pthread_mutex_unlock(&s->mx);
    return rc;
}

int sched_wakeup(Sched *s, long delay, int stop, time_t now, time_t *at, char *err, size_t errn) {
    int rc = -1;
    *at = 0;
    if (delay < 60) delay = 60;
    if (delay > 3600) delay = 3600;
    pthread_mutex_lock(&s->mx);
    int i = paced(s);
    if (i < 0) snprintf(err, errn, "no self-paced loop runs in this session; CronCreate schedules a prompt");
    else if (stop) { drop(s, i); rc = 0; }
    else if (now + delay - s->t[i].created > SCHED_LIFE) {
        drop(s, i);
        snprintf(err, errn, "the loop has run for 30 days, the longest that is allowed, and ends");
    } else {
        s->t[i].extra = 0;
        wake_at(&s->t[i], now + delay);
        *at = now + delay;
        rc = 0;
    }
    pthread_mutex_unlock(&s->mx);
    return rc;
}

int sched_cancel_wakeup(Sched *s) {
    pthread_mutex_lock(&s->mx);
    int i = paced(s), waits = i >= 0 && s->t[i].due;
    if (waits) drop(s, i);
    pthread_mutex_unlock(&s->mx);
    return waits;
}

int sched_iteration_over(Sched *s, time_t now, int keepalive) {
    pthread_mutex_lock(&s->mx);
    int i = paced(s), rc = 0;
    if (i >= 0 && !s->t[i].due) {
        Task *t = &s->t[i];
        rc = keepalive && t->runs > 1 && !t->extra ? 2 : 1;
        if (rc == 1) drop(s, i);
        else {
            t->extra = 1;
            wake_at(t, now + 1200);
        }
    }
    pthread_mutex_unlock(&s->mx);
    return rc;
}

#define LOOP_MD_MAX 25000

static const char MAINTENANCE[] =
    "Look after the work of this session. Take the first of these that applies:\n"
    "1. Go on with work from this conversation that is not finished.\n"
    "2. Tend to the pull request of the current branch, if it has one: answer review comments, "
    "repair failed CI runs, resolve merge conflicts.\n"
    "3. If nothing else is open, make one pass over the recent changes: look for faults, simplify.\n"
    "Start nothing new beyond that. Push or delete only what the user has already agreed to in this conversation. "
    "If there is nothing to do, say so in one line.";

char *sched_default_prompt(const char *project, const char *home, const char **from) {
    static const char *const SHOWN[] = { ".claude/loop.md", "~/.claude/loop.md" };
    const char *base[] = { project, home };
    for (int i = 0; i < 2; i++) {
        char *path = base[i] ? path_join(base[i], ".claude/loop.md") : NULL, *text = NULL;
        size_t n = 0;
        struct stat st;
        int ok = path && stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size < 1 << 24 &&
                 fs_read_file(path, &text, &n) == 0 && text[strspn(text, " \t\r\n")];
        free(path);
        char *cut = ok ? xstrncut(text, LOOP_MD_MAX) : NULL;
        free(text);
        if (cut) { *from = SHOWN[i]; return cut; }
    }
    *from = NULL;
    return xstrdup(MAINTENANCE);
}

int sched_delete(Sched *s, const char *id) {
    pthread_mutex_lock(&s->mx);
    int i = find(s, id);
    if (i >= 0) drop(s, i);
    pthread_mutex_unlock(&s->mx);
    return i >= 0 ? 0 : -1;
}

int sched_stop_loops(Sched *s) {
    int n = 0;
    pthread_mutex_lock(&s->mx);
    for (int i = s->n; i-- > 0; ) if (s->t[i].loop) { drop(s, i); n++; }
    pthread_mutex_unlock(&s->mx);
    return n;
}

int sched_count(Sched *s) {
    pthread_mutex_lock(&s->mx);
    int n = s->n;
    pthread_mutex_unlock(&s->mx);
    return n;
}

char *sched_take_due(Sched *s, time_t now, char id[9], int *is_paced) {
    char *prompt = NULL;
    *is_paced = 0;
    pthread_mutex_lock(&s->mx);
    int k = -1;
    for (int i = 0; i < s->n; i++)
        if (s->t[i].due && s->t[i].due <= now && (k < 0 || s->t[i].due < s->t[k].due)) k = i;
    if (k >= 0) {
        Task *t = &s->t[k];
        prompt = xstrdup(t->prompt);
        memcpy(id, t->id, 9);
        *is_paced = t->paced;
        t->runs++;
        t->due = t->recurring && now - t->created < SCHED_LIFE ? due_after(t, now, 1) : 0;
        if (!t->due && !t->paced) drop(s, k);
    }
    pthread_mutex_unlock(&s->mx);
    return prompt;
}

JVal *sched_list(Sched *s) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&s->mx);
    for (int i = 0; i < s->n; i++) {
        const Task *t = &s->t[i];
        if (!t->due) continue;                         /* it runs now, and may not come again */
        JVal *o = j_obj();
        j_obj_set(o, "id", j_str(t->id));
        j_obj_set(o, "schedule", j_str(t->cron));
        j_obj_set(o, "recurring", j_bool(t->recurring));
        j_obj_set(o, "prompt", j_str(t->prompt));
        j_obj_set(o, "loop", j_bool(t->loop));
        if (t->paced) j_obj_set(o, "self_paced", j_bool(1));
        j_obj_set(o, "created", j_num((double)t->created));
        j_obj_set(o, "next", j_num((double)t->due));
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&s->mx);
    return arr;
}

void sched_restore(Sched *s, const JVal *arr, time_t now) {
    pthread_mutex_lock(&s->mx);
    for (size_t i = 0; i < j_arr_len(arr) && s->n < SCHED_MAX; i++) {
        const JVal *o = j_arr_get(arr, i);
        const char *id = j_as_str(j_obj_get(o, "id"), ""), *prompt = j_as_str(j_obj_get(o, "prompt"), "");
        Task t = { .recurring = j_as_bool(j_obj_get(o, "recurring"), 0), .loop = j_as_bool(j_obj_get(o, "loop"), 0),
                   .paced = j_as_bool(j_obj_get(o, "self_paced"), 0),
                   .created = (time_t)j_as_long(j_obj_get(o, "created"), 0),
                   .due = (time_t)j_as_long(j_obj_get(o, "next"), 0) };
        if (strlen(id) != 8 || strspn(id, "0123456789abcdef") != 8 || find(s, id) >= 0 || (!*prompt && !t.loop)) continue;
        if (t.paced && (t.recurring || paced(s) >= 0 || t.due > now + 3600)) continue;
        if (t.recurring ? now - t.created >= SCHED_LIFE : t.due <= now) continue;
        memcpy(t.id, id, 9);
        snprintf(t.cron, sizeof t.cron, "%s", j_as_str(j_obj_get(o, "schedule"), ""));
        if (t.recurring) t.due = due_after(&t, now, 0);
        if (!t.due) continue;
        t.prompt = xstrdup(prompt);
        s->t[s->n++] = t;
    }
    pthread_mutex_unlock(&s->mx);
}

void sched_when(time_t at, time_t now, char *out, size_t n) {
    struct tm a, b;
    if (!localtime_r(&at, &a) || !localtime_r(&now, &b)) { snprintf(out, n, "?"); return; }
    int today = a.tm_year == b.tm_year && a.tm_yday == b.tm_yday;
    if (!strftime(out, n, today ? "%H:%M" : "%Y-%m-%d %H:%M", &a)) snprintf(out, n, "?");
}
