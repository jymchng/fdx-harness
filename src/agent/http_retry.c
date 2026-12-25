/* fdx - agent/http_retry.c: see http_retry.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "http_retry.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RETRIES          10
#define RETRIES_MOST     15
#define RETRIES_WATCHDOG 300       /* all but 429 and 529, which have no end then */
#define RETRIES_SPARE    2         /* before the next model of the chain */
#define RETRIES_THOUGHT  2
#define RETRIES_ONCE     1
#define BASE_MS          500
#define CEILING_MS       32000
#define SOON_MS          250
#define API_TIMEOUT      600000L
#define FIVE_MINUTES     300000L
#define HALF_HOUR        1800000L

/* Plain digits, or -1. */
static long number(const char *name) {
    const char *v = getenv(name);
    if (!v || !*v || strlen(v) > 12 || strspn(v, "0123456789") != strlen(v)) return -1;
    return atol(v);
}

static long within(long v, long least, long most) {
    return v < least ? least : v > most ? most : v;
}

/* a value outside the range counts as none */
static long inside(const char *name, long least, long most, long otherwise) {
    long v = number(name);
    return v >= least && v <= most ? v : otherwise;
}

static long spread(long delay) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    unsigned x = (unsigned)ts.tv_nsec ^ ((unsigned)ts.tv_sec << 7) ^ ((unsigned)getpid() << 16);
    x ^= x >> 15; x *= 0x2c1b3c6du; x ^= x >> 12;
    return delay + (long)(x % (unsigned)(delay / 4 + 1));
}

int retry_again(Attempts *a, FailKind why, int status, long retry_after, int spare, Again *out) {
    const char *w = getenv("CLAUDE_CODE_RETRY_WATCHDOG");
    int watchdog = w && !strcmp(w, "1"), endless = watchdog && why == FAIL_BUSY && !spare;
    if (why == FAIL_FINAL) return 0;
    long most = number("CLAUDE_CODE_MAX_RETRIES");
    if (most < 0) most = watchdog ? RETRIES_WATCHDOG : RETRIES;
    most = within(most, 0, watchdog ? 1000000 : RETRIES_MOST);
    if (spare && (why == FAIL_BUSY || why == FAIL_SERVER) && status >= 500 && most > RETRIES_SPARE) most = RETRIES_SPARE;
    if (!endless && a->n >= most) return 0;
    if (why == FAIL_THOUGHT && a->thought++ >= RETRIES_THOUGHT) return 0;
    if (why == FAIL_STALLED && a->stalled++ >= RETRIES_ONCE) return 0;
    if (why == FAIL_SILENT && a->silent++ >= RETRIES_ONCE && !watchdog) return 0;

    long base = BASE_MS, ceiling = CEILING_MS, delay;
    if (status == 529 && !watchdog) {
        base = inside("CLAUDE_CODE_OVERLOADED_RETRY_BASE_DELAY_MS", BASE_MS, CEILING_MS, BASE_MS);
        ceiling = inside("CLAUDE_CODE_OVERLOADED_RETRY_MAX_DELAY_MS", CEILING_MS, FIVE_MINUTES, CEILING_MS);
    }
    if (retry_after >= 0) delay = endless || retry_after < ceiling ? retry_after : ceiling;
    else if (why == FAIL_THOUGHT || why == FAIL_STALLED || why == FAIL_SILENT) delay = SOON_MS;
    else {
        delay = base;
        for (int i = 0; i < a->n && delay < ceiling; i++) delay *= 2;
        delay = spread(delay);
        if (delay > ceiling) delay = ceiling;
    }
    if (endless) {
        long all = number("CLAUDE_CODE_RETRY_WATCHDOG_MAX_WAIT_MS");
        if (all > 0) {
            if (a->waited >= all) return 0;
            if (delay > all - a->waited) delay = all - a->waited;
        }
    }
    if (why == FAIL_BUSY) a->waited += delay;
    a->n++;
    out->max = endless && a->n > most ? a->n : (int)most;
    out->delay = delay;
    return 1;
}

void http_limits(HttpLimits *l, int direct, size_t size, int again) {
    long both = number("CLAUDE_STREAM_IDLE_TIMEOUT_MS"), bytes = number("CLAUDE_BYTE_STREAM_IDLE_TIMEOUT_MS");
    long api = number("API_TIMEOUT_MS"), first = number("CLAUDE_STREAM_FIRST_BYTE_TIMEOUT_MS");
    l->idle = bytes >= 0 ? within(bytes, 10000, HALF_HOUR)
            : both >= 0 ? within(both, FIVE_MINUTES, HALF_HOUR) : direct ? 180000 : FIVE_MINUTES;
    if (api < 0) api = API_TIMEOUT;
    l->note = direct ? 20000 : 45000;
    l->silent = direct && (api == 0 || api >= 11000);
    if (!l->silent) {               /* the time without a byte counts from the start */
        l->first = api && api < l->idle ? api : l->idle;
        return;
    }
    long more = (long)(size / 32768) * 1000;
    l->first = (first > 0 ? within(first, 10000, HALF_HOUR) : l->idle) + more;
    if (again) l->first = api ? api : l->first > API_TIMEOUT + more ? l->first : API_TIMEOUT + more;
    if (api && l->first > api - 1000) l->first = api - 1000;
}
