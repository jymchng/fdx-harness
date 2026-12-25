/* fdx - checkpoint.c: see checkpoint.h */
#include "checkpoint.h"
#include "../util.h"
#include "../diffutil.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#define CHANGED_AT(st) ((st).st_mtimespec)
#else
#define CHANGED_AT(st) ((st).st_mtim)
#endif

const char *restore_state_str(RestoreState s) {
    static const char *const NAMES[] = { "restore", "outside", "link", "failed" };
    return NAMES[s];
}

static char *copy_bytes(const char *p, size_t n) {
    if (!p) return NULL;
    char *c = xmalloc(n + 1);
    memcpy(c, p, n);
    c[n] = 0;
    return c;
}

static int same(const char *a, size_t an, const char *b, size_t bn) {
    if (!a || !b) return !a && !b;
    return an == bn && memcmp(a, b, an) == 0;
}

static void step_free(FileStep *f) {
    free(f->path);
    free(f->before);
    free(f->after);
}

void steps_free(FileSteps *s) {
    for (size_t i = 0; i < s->n; i++) step_free(&s->v[i]);
    free(s->v);
    memset(s, 0, sizeof *s);
}

/* Drop the steps from msg on (of one file, or of all), or those up to it. */
static void drop_steps(FileSteps *s, const char *path, int msg, int older) {
    size_t n = 0;
    for (size_t i = 0; i < s->n; i++) {
        int hit = older ? s->v[i].msg <= msg : s->v[i].msg >= msg;
        if (hit && (!path || !strcmp(s->v[i].path, path))) step_free(&s->v[i]);
        else s->v[n++] = s->v[i];
    }
    s->n = n;
}

void steps_turn(FileSteps *s, int msg) {
    if (msg <= 0 || (s->nturns && s->turns[s->nturns - 1] >= msg)) return;    /* no message of its own */
    if (s->nturns == CHECKPOINTS_MAX) {
        drop_steps(s, NULL, s->turns[0], 1);
        memmove(s->turns, s->turns + 1, (CHECKPOINTS_MAX - 1) * sizeof *s->turns);
        s->nturns--;
    }
    s->turns[s->nturns++] = msg;
}

int steps_is_turn(const FileSteps *s, int msg) {
    for (size_t i = 0; i < s->nturns; i++) if (s->turns[i] == msg) return 1;
    return 0;
}

void steps_forget_turns(FileSteps *s, int msg) {
    while (s->nturns && s->turns[s->nturns - 1] >= msg) s->nturns--;
}

static FileStep *last_step(FileSteps *s, const char *path) {
    for (size_t i = s->n; i > 0; i--)
        if (!strcmp(s->v[i - 1].path, path)) return &s->v[i - 1];
    return NULL;
}

static int is_last(FileSteps *s, size_t i) { return last_step(s, s->v[i].path) == &s->v[i]; }

/* The file now is what f->after says. */
static void note_file(FileStep *f) {
    struct stat st;
    int there = stat(f->path, &st) == 0;
    f->size = there ? st.st_size : 0;
    f->ino = there ? st.st_ino : 0;
    memset(&f->at, 0, sizeof f->at);
    if (there) f->at = CHANGED_AT(st);
}

static int untouched(const FileStep *f) {
    struct stat st;
    if (stat(f->path, &st) != 0) return errno == ENOENT && !f->after;
    return f->after && st.st_size == f->size && st.st_ino == f->ino &&
           CHANGED_AT(st).tv_sec == f->at.tv_sec && CHANGED_AT(st).tv_nsec == f->at.tv_nsec;
}

static FileStep *new_step(FileSteps *s, const char *path) {
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        s->v = xrealloc(s->v, s->cap * sizeof *s->v);
    }
    FileStep *f = &s->v[s->n++];
    memset(f, 0, sizeof *f);
    f->path = xstrdup(path);
    f->msg = s->turns[s->nturns - 1];
    return f;
}

void steps_add(FileSteps *s, const char *path, const char *before, size_t before_len,
               const char *after, size_t after_len) {
    if (!s->nturns) return;                 /* a subagent, or nothing to go back to */
    FileStep *f = last_step(s, path);
    if (!f || f->msg != s->turns[s->nturns - 1]) {
        f = new_step(s, path);
        f->before = copy_bytes(before, before_len);
        f->before_len = before_len;
    }
    free(f->after);
    f->after = copy_bytes(after, after_len);
    f->after_len = after_len;
    note_file(f);
}

void steps_sync(FileSteps *s, int outside) {
    if (!s->nturns) return;
    size_t n = s->n;
    for (size_t i = 0; i < n; i++) {
        if (!is_last(s, i) || untouched(&s->v[i])) continue;
        char *now = NULL;
        size_t len = 0;
        if (fs_read_file(s->v[i].path, &now, &len) != 0 && fs_exists(s->v[i].path)) {
            s->v[i].outside = 1;            /* whatever it is now, it is not ours */
            continue;
        }
        if (same(now, len, s->v[i].after, s->v[i].after_len)) {
            note_file(&s->v[i]);
            free(now);
            continue;
        }
        FileStep *f = &s->v[i];
        if (outside) f->outside = 1;
        else if (f->msg != s->turns[s->nturns - 1]) {
            f = new_step(s, s->v[i].path);  /* moves s->v */
            f->before = copy_bytes(s->v[i].after, s->v[i].after_len);
            f->before_len = s->v[i].after_len;
        }
        free(f->after);
        f->after = now;
        f->after_len = len;
        note_file(f);
    }
}

int steps_changed(const FileSteps *s, int msg) {
    int n = 0;
    for (size_t i = 0; i < s->n; i++)
        n += s->v[i].msg == msg &&
             !same(s->v[i].before, s->v[i].before_len, s->v[i].after, s->v[i].after_len);
    return n;
}

static int is_plain_file(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT;
    return S_ISREG(st.st_mode) && st.st_nlink == 1;
}

RestoreFile *steps_plan(FileSteps *s, int msg, size_t *n) {
    RestoreFile *out = NULL;
    *n = 0;
    steps_sync(s, 1);
    for (size_t i = 0; i < s->n; i++) {
        const FileStep *first = &s->v[i], *last = first;
        int seen = first->msg < msg, outside = 0;
        for (size_t k = 0; k < s->n && !seen; k++) {
            if (strcmp(s->v[k].path, first->path) || s->v[k].msg < msg) continue;
            if (k < i) seen = 1;
            outside |= s->v[k].outside;
            last = &s->v[k];
        }
        if (seen || same(first->before, first->before_len, last->after, last->after_len)) continue;
        out = xrealloc(out, (*n + 1) * sizeof *out);
        RestoreFile *f = &out[(*n)++];
        memset(f, 0, sizeof *f);
        f->path = xstrdup(first->path);
        f->to = copy_bytes(first->before, first->before_len);
        f->to_len = first->before_len;
        f->state = !is_plain_file(f->path) ? RESTORE_LINK : outside ? RESTORE_OUTSIDE : RESTORE_YES;
        diff_stats(last->after, f->to, &f->add, &f->del);
    }
    return out;
}

/* Never through a link that appeared since the plan. */
static int put_file(const RestoreFile *f) {
    if (!f->to) return unlink(f->path) == 0 || errno == ENOENT ? 0 : -1;
    char *dir = xstrdup(f->path), *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = 0;
        fs_mkdir_p(dir);
    }
    free(dir);
    int fd = open(f->path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t done = 0;
    while (done < f->to_len) {
        ssize_t w = write(fd, f->to + done, f->to_len - done);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        done += (size_t)w;
    }
    return close(fd) == 0 && done == f->to_len ? 0 : -1;
}

void steps_restore(FileSteps *s, int msg, RestoreFile *f, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (f[i].state != RESTORE_YES) continue;
        if (put_file(&f[i]) != 0) {
            f[i].state = RESTORE_FAILED;
            continue;
        }
        drop_steps(s, f[i].path, msg, 0);
        FileStep *last = last_step(s, f[i].path);
        if (last) note_file(last);
    }
}

void restore_files_free(RestoreFile *f, size_t n) {
    for (size_t i = 0; i < n; i++) {
        free(f[i].path);
        free(f[i].to);
    }
    free(f);
}
