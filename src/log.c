/* fdx - log.c: leveled logging implementation. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <fcntl.h>
#include <strings.h>
#include <unistd.h>

extern char **environ;

static LogLevel G_LEVEL = LOG_INFO;
static FILE *G_OUT = NULL;
static pthread_mutex_t G_MX = PTHREAD_MUTEX_INITIALIZER;
static volatile int D_FD = -1;
static LogLevel D_LEVEL = LOG_DEBUG;
static char D_FILTER[256];

static const char *lv_name(LogLevel lv) {
    switch (lv) {
        case LOG_ERROR: return "ERROR";
        case LOG_WARN:  return "WARN";
        case LOG_INFO:  return "INFO";
        case LOG_DEBUG: return "DEBUG";
        case LOG_TRACE: return "TRACE";
    }
    return "?";
}

LogLevel log_set_level(LogLevel lv) {
    LogLevel was = G_LEVEL;
    G_LEVEL = lv;
    return was;
}

LogLevel log_level_from_str(const char *s) {
    if (!s || !*s) return LOG_INFO;
    if (!strcasecmp(s, "error")) return LOG_ERROR;
    if (!strcasecmp(s, "warn") || !strcasecmp(s, "warning")) return LOG_WARN;
    if (!strcasecmp(s, "info")) return LOG_INFO;
    if (!strcasecmp(s, "debug")) return LOG_DEBUG;
    if (!strcasecmp(s, "trace")) return LOG_TRACE;
    return LOG_INFO;
}

void log_level_from_env(void) {
    const char *e = getenv("FDX_LOG_LEVEL");
    G_LEVEL = log_level_from_str(e);
}

static char G_PATH[1200];

char *log_file(void) {
    pthread_mutex_lock(&G_MX);
    char *path = G_OUT && G_OUT != stderr && *G_PATH ? strdup(G_PATH) : NULL;
    pthread_mutex_unlock(&G_MX);
    return path;
}

LogLevel log_level(void) { return G_LEVEL; }

int log_set_file(const char *path) {
    pthread_mutex_lock(&G_MX);
    FILE *prev = G_OUT;
    if (!path || !*path) {
        G_OUT = NULL;
    } else {
        FILE *f = fopen(path, "a");
        if (!f) { pthread_mutex_unlock(&G_MX); return -1; }
        G_OUT = f;
        snprintf(G_PATH, sizeof G_PATH, "%s", path);
    }
    if (prev && prev != stderr) fclose(prev);
    pthread_mutex_unlock(&G_MX);
    return 0;
}

void log_close(void) {
    pthread_mutex_lock(&G_MX);
    if (G_OUT && G_OUT != stderr) fclose(G_OUT);
    G_OUT = NULL;
    pthread_mutex_unlock(&G_MX);
}

/* ---- the debug log ---- */

int log_debug_on(void) { return D_FD >= 0; }

int log_debug_start(const char *path, const char *filter) {
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    const char *lv = getenv("CLAUDE_CODE_DEBUG_LOG_LEVEL");
    pthread_mutex_lock(&G_MX);
    if (D_FD >= 0) close(D_FD);
    D_LEVEL = !lv || !*lv ? LOG_DEBUG : !strcasecmp(lv, "verbose") ? LOG_TRACE : log_level_from_str(lv);
    snprintf(D_FILTER, sizeof D_FILTER, "%s", filter ? filter : "");
    D_FD = fd;
    pthread_mutex_unlock(&G_MX);
    return 0;
}

static int name_secret(const char *name, size_t n) {
    static const char *const PART[] = { "TOKEN", "SECRET", "PASS", "KEY", "CREDENTIAL", "COOKIE", "AUTH" };
    char up[80];
    if (n >= sizeof up) n = sizeof up - 1;
    for (size_t i = 0; i < n; i++) up[i] = (char)(name[i] >= 'a' && name[i] <= 'z' ? name[i] - 32 : name[i]);
    up[n] = 0;
    for (size_t i = 0; i < sizeof PART / sizeof *PART; i++) if (strstr(up, PART[i])) return 1;
    return 0;
}

static int token_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c && strchr("-_.~+/=", c));
}

static void blank(char *from, size_t n) {
    size_t k = n < 6 ? n : 6;
    memset(from, '*', k);
    memmove(from + k, from + n, strlen(from + n) + 1);
}

char *log_scrub(const char *text) {
    static const char *const BEFORE[] = { "Bearer ", "bearer ", "Basic ", "x-api-key: ", "sk-", "ghp_", "github_pat_", "xox" };
    char *s = strdup(text ? text : "");
    if (!s) abort();
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        size_t n = eq ? strlen(eq + 1) : 0;
        if (n < 8 || eq[1] == '/' || !name_secret(*e, (size_t)(eq - *e))) continue;     /* a path is none */
        for (char *at = s; (at = strstr(at, eq + 1)); at++) blank(at, n);
    }
    for (size_t i = 0; i < sizeof BEFORE / sizeof *BEFORE; i++) {
        size_t n = strlen(BEFORE[i]);
        for (char *at = s; (at = strstr(at, BEFORE[i])); ) {
            char *from = at + n;
            size_t k = 0;
            while (token_char(from[k])) k++;
            int part = at > s && token_char(at[-1]) && BEFORE[i][n - 1] != ' ';     /* "task-", "risk-" */
            if (k >= 8 && !part) blank(from, k);
            at = from;
        }
    }
    return s;
}

/* Does the filter let a line through? "provider x: ..." is of "api", too. */
static int debug_wants(const char *body) {
    char word[32], of[32] = "";
    snprintf(word, sizeof word, "%.*s", (int)strcspn(body, " :"), body);
    if (!strcmp(word, "provider") || !strcmp(word, "context")) snprintf(of, sizeof of, "api");
    if (!strcmp(word, "fdx-session") || !strcmp(word, "ipc") || !strcmp(word, "runtime") || !strcmp(word, "session"))
        snprintf(of, sizeof of, "startup");
    int listed = 0, found = 0;
    for (const char *p = D_FILTER; *p; ) {
        size_t n = strcspn(p, ", ");
        int not = *p == '!';
        const char *w = p + not;
        size_t k = n - (size_t)not;
        if (k) {
            int same = (strlen(word) == k && !strncasecmp(w, word, k)) || (strlen(of) == k && !strncasecmp(w, of, k));
            if (not && same) return 0;
            if (!not) { listed = 1; found |= same; }
        }
        p += n;
        p += strspn(p, ", ");
    }
    return !listed || found;
}

/* under the lock */
static void debug_line(LogLevel lv, const struct timespec *t, const char *body) {
    struct tm tm;
    char when[40];
    gmtime_r(&t->tv_sec, &tm);
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", &tm);
    char *clean = log_scrub(body);
    size_t n = strlen(clean) + 80;
    char *line = malloc(n);
    if (line) {
        int len = snprintf(line, n, "%s.%03ldZ [%s] %s\n", when, t->tv_nsec / 1000000L, lv_name(lv), clean);
        ssize_t w = write(D_FD, line, (size_t)len);     /* one write: the lines of two processes stay whole */
        (void)w;
    }
    free(line);
    free(clean);
}

void log_msg(LogLevel lv, const char *fmt, ...) {
    int debug = D_FD >= 0 && lv <= D_LEVEL;
    if (lv > G_LEVEL && !debug) return;
    char ts[32];
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    struct tm tm;
    localtime_r(&t.tv_sec, &tm);
    snprintf(ts, sizeof ts, "%02d:%02d:%02d.%03ld",
             tm.tm_hour, tm.tm_min, tm.tm_sec, t.tv_nsec / 1000000L);

    char body[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);

    pthread_mutex_lock(&G_MX);
    if (lv <= G_LEVEL) {
        fprintf(G_OUT ? G_OUT : stderr, "%s %s %s\n", ts, lv_name(lv), body);
        if (G_OUT) fflush(G_OUT);
    }
    if (debug && debug_wants(body)) debug_line(lv, &t, body);
    pthread_mutex_unlock(&G_MX);
}
