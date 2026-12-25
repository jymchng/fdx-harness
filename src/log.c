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

static LogLevel G_LEVEL = LOG_INFO;
static FILE *G_OUT = NULL;
static pthread_mutex_t G_MX = PTHREAD_MUTEX_INITIALIZER;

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

void log_msg(LogLevel lv, const char *fmt, ...) {
    if (lv > G_LEVEL) return;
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
    fprintf(G_OUT ? G_OUT : stderr, "%s %s %s\n", ts, lv_name(lv), body);
    if (G_OUT) fflush(G_OUT);
    pthread_mutex_unlock(&G_MX);
}
