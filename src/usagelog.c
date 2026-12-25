/* fdx - usagelog.c: see usagelog.h. */
#include "usagelog.h"

#include "ipc/json.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_FILE (32L * 1024 * 1024)

static char *log_dir(void) {
    char *home = fs_home_dir(), *dir = path_join(home, ".local/share/fdx/usage");
    free(home);
    return dir;
}

static void day_of(time_t t, char *out, size_t n) {
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, n, "%Y-%m-%d", &tm);
}

/* 2026-12-25.jsonl, and nothing else that lies there */
static int day_name(const char *f) {
    static const char FORM[] = "dddd-dd-dd.jsonl";
    if (strlen(f) != sizeof FORM - 1) return 0;
    for (size_t i = 0; FORM[i]; i++)
        if (i < 10 && FORM[i] == 'd' ? f[i] < '0' || f[i] > '9' : f[i] != FORM[i]) return 0;
    return 1;
}

/* At the first request of a day: the files that are too old go. */
static void drop_old(const char *dir, time_t now) {
    char last[16];
    day_of(now - (time_t)USAGELOG_DAYS * 24 * 60 * 60, last, sizeof last);
    size_t n = 0;
    char **files = fs_list_dir(dir, &n);
    for (size_t i = 0; i < n; i++) {
        if (!day_name(files[i]) || strncmp(files[i], last, 10) >= 0) continue;
        char *path = path_join(dir, files[i]);
        unlink(path);
        free(path);
    }
    fs_free_list(files, n);
}

void usagelog_note(const char *model, const PromptCacheUsage *u, double usd) {
    time_t now = time(NULL);
    char day[16];
    day_of(now, day, sizeof day);
    char *dir = log_dir(), *file = xstrdupf("%s.jsonl", day), *path = path_join(dir, file);
    if (fs_mkdir_p(dir) == 0) {
        (void)!chmod(dir, 0700);
        if (access(path, F_OK) != 0) drop_old(dir, now);
        JVal *o = j_obj();
        j_obj_set(o, "model", j_str(model ? model : ""));
        if (u->reported) {
            long fresh = u->prompt_tokens - u->cached_tokens - u->cache_write_tokens;
            j_obj_set(o, "input", j_num((double)(fresh > 0 ? fresh : 0)));
            j_obj_set(o, "output", j_num((double)u->output_tokens));
            j_obj_set(o, "cache_read", j_num((double)u->cached_tokens));
            j_obj_set(o, "cache_write", j_num((double)u->cache_write_tokens));
        }
        j_obj_set(o, "usd", usd < 0 ? j_null() : j_num(usd));
        char *json = j_dump(o), *line = xstrdupf("%s\n", json);
        int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd >= 0) {
            (void)!write(fd, line, strlen(line));      /* one write: lines of two sessions do not mix */
            close(fd);
        }
        free(line);
        free(json);
        j_free(o);
    }
    free(path);
    free(file);
    free(dir);
}

typedef struct { double in, out, read, write, usd; long unpriced, uncounted, requests; } Day;

static void add_file(const char *path, Day *d) {
    char *text = NULL;
    size_t n = 0;
    if (fs_size(path) > MAX_FILE || fs_read_file(path, &text, &n) != 0) return;
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        JVal *o = j_parse(line, strlen(line));
        if (o && o->t == J_OBJ) {
            const JVal *usd = j_obj_get(o, "usd");
            d->requests++;
            d->uncounted += !j_obj_get(o, "input");
            d->in += j_as_num(j_obj_get(o, "input"), 0);
            d->out += j_as_num(j_obj_get(o, "output"), 0);
            d->read += j_as_num(j_obj_get(o, "cache_read"), 0);
            d->write += j_as_num(j_obj_get(o, "cache_write"), 0);
            if (usd && usd->t == J_NUM) d->usd += usd->num;
            else d->unpriced++;
        }
        j_free(o);
    }
    free(text);
}

static void short_num(char *out, size_t n, double v) {
    if (v < 1000) snprintf(out, n, "%.0f", v);
    else if (v < 999950) snprintf(out, n, "%.1fk", v / 1000);
    else snprintf(out, n, "%.1fM", v / 1e6);
}

static void add_row(Sb *out, const char *name, const Day *d) {
    char in[32], ou[32], cache[32];
    short_num(in, sizeof in, d->in);
    short_num(ou, sizeof ou, d->out);
    short_num(cache, sizeof cache, d->read + d->write);
    sb_addf(out, "  %s: %s input · %s output · %s cache · ", name, in, ou, cache);
    if (d->unpriced == d->requests) sb_add(out, "cost not known");
    else sb_addf(out, "$%.2f%s", d->usd, d->unpriced ? " and what has no known price" : "");
    if (d->uncounted) sb_addf(out, " · %ld answer%s without a count", d->uncounted, d->uncounted == 1 ? "" : "s");
    sb_add(out, "\n");
}

void usagelog_report(time_t now, Sb *out) {
    char *dir = log_dir(), today[16], first[16];
    day_of(now, today, sizeof today);
    day_of(now - (time_t)(USAGELOG_DAYS - 1) * 24 * 60 * 60, first, sizeof first);
    size_t n = 0;
    char **files = fs_list_dir(dir, &n);
    Day all = { 0 };
    int days = 0;
    for (size_t i = n; i-- > 0; ) {             /* sorted by name, which is the day */
        if (!day_name(files[i]) || strncmp(files[i], first, 10) < 0 || strncmp(files[i], today, 10) > 0) continue;
        Day d = { 0 };
        char *path = path_join(dir, files[i]), name[16];
        add_file(path, &d);
        free(path);
        if (!d.requests) continue;
        snprintf(name, sizeof name, "%.10s", files[i]);
        if (!days++) sb_add(out, "By day (all sessions on this computer)\n");
        add_row(out, strcmp(name, today) ? name : "today", &d);
        all.in += d.in; all.out += d.out; all.read += d.read; all.write += d.write; all.usd += d.usd;
        all.unpriced += d.unpriced; all.uncounted += d.uncounted; all.requests += d.requests;
    }
    if (days > 1) add_row(out, "last 30 days", &all);
    fs_free_list(files, n);
    free(dir);
}
