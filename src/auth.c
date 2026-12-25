/* fdx - auth.c: provider credential store and `fdx auth` CLI.
 *
 * Security rules baked in here:
 *   - the store is ~/.fdx/auth.json, 0600, written atomically (mkstemp + fsync
 *     + rename) so a crash never leaves a half-written file; a file that cannot
 *     be read is never written over;
 *   - a secret is never printed: the prompt shows nothing, and every
 *     confirmation/listing/error path goes through auth_mask();
 *   - environment variables keep precedence over the store at runtime.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "auth.h"
#include "providers.h"
#include "agent/provider_registry.h"
#include "ipc/json.h"
#include "sha256.h"
#include "util.h"

#define ENDS_SOON 120           /* seconds: a token is renewed before that */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/file.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ---- paths and time ---- */

int auth_store_path(char *out, size_t n) {
    if (!out || !n) return -1;
    const char *env = getenv("FDX_AUTH_FILE");
    if (env && *env) { snprintf(out, n, "%s", env); return 0; }
    char *home = fs_home_dir();
    if (!home) return -1;
    snprintf(out, n, "%s/.fdx/auth.json", home);
    free(home);
    return 0;
}

static void iso_now(char *out, size_t n) {
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    if (!strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tm)) out[0] = 0;
}

static int iso_parse(const char *s, time_t *out) {
    if (!s || !*s) return -1;
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    const char *end = strptime(s, "%Y-%m-%dT%H:%M:%S", &tm);
    if (!end) end = strptime(s, "%Y-%m-%d", &tm);
    if (!end) return -1;
    time_t t = timegm(&tm);
    if (*end == '.') end += 1 + strspn(end + 1, "0123456789");
    int h = 0, m = 0;
    if ((*end == '+' || *end == '-') && sscanf(end + 1, "%2d:%2d", &h, &m) == 2) t -= (*end == '-' ? -60 : 60) * (h * 60 + m);
    *out = t;
    return 0;
}

static int ends_within(const AuthCredential *c, int seconds) {
    time_t t;
    return c && c->expires_at[0] && iso_parse(c->expires_at, &t) == 0 && t <= time(NULL) + seconds;
}

int auth_credential_expired(const AuthCredential *c) { return ends_within(c, 0); }

/* ---- masking ---- */

/* The first letters (to the last - or _ of the first twelve) and the last four,
 * as OnlyBash shows it; of a short one, where that would be most of it, only
 * dots. */
void auth_mask(const char *secret, char *out, size_t n) {
    if (!out || !n) return;
    size_t len = secret ? strlen(secret) : 0, pre = 4;
    out[0] = 0;
    for (size_t i = len < 12 ? len : 12; i-- > 1; )
        if (secret[i] == '-' || secret[i] == '_') { pre = i + 1; break; }
    if (len >= pre + 12) { snprintf(out, n, "%.*s…%s", (int)pre, secret, secret + len - 4); return; }
    for (size_t i = 0; i < len && i < 8 && strlen(out) + sizeof "•" <= n; i++) strcat(out, "•");
}

/* ---- the store ----
 *
 * ~/.fdx/auth.json has the form of OnlyBash's: {"credentials": {NAME: {"type",
 * "key" or "access_token" …}}}. Before that, fdx kept
 * {"version": 1, "providers": {NAME: {"kind", "api_key" …}}} in
 * ~/.fdx/auth/credentials.json. That file is taken over once and then left
 * alone, so that an older fdx still finds it. FDX_AUTH_FILE may name a file of
 * either form, which keeps its form. */

#define TAKEN "taken_over"              /* in auth.json: when the old file was read */

typedef struct {
    JVal *root;                 /* in the new form, whatever the file has */
    int old_form;               /* write it back as the file was */
    int takes_over;             /* the old file is in root, but not yet on the disk */
    char problem[1200];         /* a file cannot be read: nothing may be written */
    char old_problem[1200];     /* the same of the old file: auth.json can be written */
} Store;

static int old_store_path(char *out, size_t n) {
    const char *env = getenv("FDX_AUTH_FILE");
    char *home = env && *env ? NULL : fs_home_dir();
    if (!home) return -1;
    snprintf(out, n, "%s/.fdx/auth/credentials.json", home);
    free(home);
    return 0;
}

/* 1: an object; 0: no such file, or an empty one; -1: it cannot be read. */
static int read_object(const char *path, JVal **out, char *problem, size_t n) {
    char *data = NULL;
    size_t len = 0, at = 0;
    *out = NULL;
    errno = 0;
    if (fs_read_file(path, &data, &len) != 0) {
        struct stat st;
        int why = errno;
        if (stat(path, &st) != 0 && (errno == ENOENT || errno == ENOTDIR)) return 0;
        snprintf(problem, n, "%s cannot be read%s%s. Nothing was changed.", path, why ? ": " : "", why ? strerror(why) : "");
        return -1;
    }
    JVal *root = len ? j_parse_at(data, len, &at) : NULL;
    if (data) memset(data, 0, len);
    free(data);
    if (!len) return 0;
    if (root && root->t == J_OBJ) { *out = root; return 1; }
    if (root) snprintf(problem, n, "%s is damaged: it holds no JSON object. Repair it or move it away; nothing was changed.", path);
    else snprintf(problem, n, "%s is damaged (byte %zu). Repair it or move it away; nothing was changed.", path, at + 1);
    j_free(root);
    return -1;
}

static void rename_key(JVal *o, const char *from, const char *to) {
    JVal *v = j_obj_take(o, from);
    if (v) j_obj_set(o, to, v);
}

static int is_old_form(const JVal *root) {
    return !j_obj_get(root, "credentials") && (j_obj_get(root, "providers") || j_obj_get(root, "version"));
}

/* 0, or -1: it is of a version that fdx does not know. */
static int to_new_form(JVal *root) {
    JVal *ver = j_obj_get(root, "version"), *all = j_obj_get(root, "providers");
    if ((ver && j_as_long(ver, 0) != 1) || (all && all->t != J_OBJ)) return -1;
    j_free(j_obj_take(root, "version"));
    if (!all) j_obj_set(root, "credentials", j_obj());
    else rename_key(root, "providers", "credentials");
    all = j_obj_get(root, "credentials");
    for (size_t i = 0; i < all->n; i++) {
        JVal *o = all->items[i];
        if (o->t != J_OBJ) continue;
        rename_key(o, "kind", "type");
        rename_key(o, "api_key", "key");
        if (!j_obj_get(o, "type")) j_obj_set(o, "type", j_str(j_obj_get(o, "key") ? "api_key" : "oauth"));
    }
    return 0;
}

static void to_old_form(JVal *root) {
    JVal *all = j_obj_get(root, "credentials");
    for (size_t i = 0; all && i < all->n; i++) {
        if (all->items[i]->t != J_OBJ) continue;
        rename_key(all->items[i], "type", "kind");
        rename_key(all->items[i], "key", "api_key");
    }
    rename_key(root, "credentials", "providers");
    j_obj_set(root, "version", j_num(1));
}

/* The name an entry has in the store. fdx called two providers otherwise; a
 * key that somebody stored for codex is none of a ChatGPT sign-in and keeps its
 * name. */
static const char *stored_name(const char *provider, int oauth) {
    int codex = !strcmp(provider, "codex");
    if (!strcmp(provider, "chatgpt-oauth") || (codex && oauth)) return "chatgpt";
    return !strcmp(provider, "google") ? "gemini" : provider;
}

static int is_oauth(const JVal *o) { return !strcmp(j_as_str(j_obj_get(o, "type"), ""), "oauth"); }

/* The later one of two entries; -1, 0, 1 as strcmp. No time is the earliest. */
static int cmp_time(const JVal *a, const JVal *b) {
    time_t x = 0, y = 0;
    if (iso_parse(j_as_str(j_obj_get(a, "updated_at"), ""), &x) != 0) x = 0;
    if (iso_parse(j_as_str(j_obj_get(b, "updated_at"), ""), &y) != 0) y = 0;
    return x < y ? -1 : x > y;
}

/* Everything of the old file that root does not have, or has older. */
static void take_over(JVal *root, JVal *old) {
    JVal *to = j_obj_get(root, "credentials"), *from = j_obj_get(old, "credentials");
    int chatgpt = j_obj_get(from, "chatgpt") != NULL, gemini = j_obj_get(from, "gemini") != NULL;
    while (from->n) {
        const JVal *o = from->items[0];
        char *was = xstrdup(from->keys[0]);
        const char *name = o->t == J_OBJ ? stored_name(was, is_oauth(o)) : was;
        /* the old file may have both names: each keeps its own */
        if (strcmp(name, was) && (strcmp(name, "gemini") ? chatgpt : gemini)) name = was;
        const JVal *here = j_obj_get(to, name);
        JVal *entry = j_obj_take(from, was);
        if (!here || cmp_time(here, entry) < 0) j_obj_set(to, name, entry);
        else j_free(entry);
        free(was);
    }
    for (size_t i = 0; i < old->n; i++) {       /* what is kept beside the providers */
        JVal *part = old->items[i], *here = j_obj_get(root, old->keys[i]);
        if (part == from || part->t != J_OBJ) continue;
        if (!here) j_obj_set(root, old->keys[i], here = j_obj());
        if (here->t != J_OBJ) continue;
        for (size_t k = 0; k < part->n; k++) {
            if (j_obj_get(here, part->keys[k])) continue;
            char *text = j_dump(part->items[k]);
            j_obj_set(here, part->keys[k], j_parse(text, strlen(text)));
            free(text);
        }
    }
    char now[AUTH_TIME_MAX];
    iso_now(now, sizeof now);
    j_obj_set(root, TAKEN, j_str(now));
}

static void store_free(Store *s) { j_free(s->root); s->root = NULL; }

/* What the files hold now; s->root is NULL only when s->problem is set. */
static void store_read(Store *s) {
    memset(s, 0, sizeof *s);
    char path[1024], old[1024];
    if (auth_store_path(path, sizeof path) != 0) {
        snprintf(s->problem, sizeof s->problem, "there is no home folder for auth.json");
        return;
    }
    if (read_object(path, &s->root, s->problem, sizeof s->problem) < 0) return;
    if (!s->root) s->root = j_obj();
    else if (is_old_form(s->root)) {
        const char *env = getenv("FDX_AUTH_FILE");
        s->old_form = env && *env;
        if (to_new_form(s->root) != 0) {
            snprintf(s->problem, sizeof s->problem, "%s is of another version of fdx. Nothing was changed.", path);
            store_free(s);
            return;
        }
    }
    JVal *all = j_obj_get(s->root, "credentials");
    if (all && all->t != J_OBJ && all->t != J_NULL) {
        snprintf(s->problem, sizeof s->problem, "%s is damaged: \"credentials\" is no object. Repair it or move it away; "
                 "nothing was changed.", path);
        store_free(s);
        return;
    }
    if (!all || all->t != J_OBJ) j_obj_set(s->root, "credentials", j_obj());
    JVal *before = NULL;
    if (j_obj_get(s->root, TAKEN) || old_store_path(old, sizeof old) != 0) return;
    int there = read_object(old, &before, s->old_problem, sizeof s->old_problem);
    if (there > 0 && to_new_form(before) != 0) {
        snprintf(s->old_problem, sizeof s->old_problem, "%s is of another version of fdx. Nothing was changed.", old);
        there = -1;
    }
    if (there > 0) {
        take_over(s->root, before);
        s->takes_over = 1;
    }
    j_free(before);
}

static int ensure_parent_dir(const char *path) {
    char dir[1024];
    const char *slash = strrchr(path, '/');
    if (!slash) snprintf(dir, sizeof dir, ".");
    else {
        size_t l = (size_t)(slash - path);
        if (l == 0) l = 1;
        if (l >= sizeof dir) return -1;
        memcpy(dir, path, l);
        dir[l] = 0;
    }
    int was_there = fs_is_dir(dir), own = 0;
    if (!was_there && fs_mkdir_p(dir) != 0) return -1;
    if (was_there) {                    /* only ~/.fdx is ours to close, not where FDX_AUTH_FILE points */
        char *home = fs_home_dir(), *want = home ? path_join(home, ".fdx") : NULL;
        struct stat st;
        own = want && !strcmp(dir, want) && stat(dir, &st) == 0 && (st.st_mode & 077);
        free(want);
        free(home);
    }
    return (!was_there || own) && chmod(dir, 0700) != 0 ? -1 : 0;
}

/* Two spaces a level, as OnlyBash writes it: j_dump() with room. */
static char *dump_wide(const JVal *root) {
    char *flat = j_dump(root);
    if (!flat) return NULL;
    Sb b;
    sb_init(&b);
    int depth = 0, text = 0;
    for (const char *p = flat; *p; p++) {
        if (text) {
            sb_addch(&b, *p);
            if (*p == '\\' && p[1]) sb_addch(&b, *++p);
            else if (*p == '"') text = 0;
            continue;
        }
        int opens = *p == '{' || *p == '[', shuts = *p == '}' || *p == ']';
        if (opens && (p[1] == '}' || p[1] == ']')) { sb_addch(&b, *p++); sb_addch(&b, *p); continue; }
        depth += opens - shuts;
        if (shuts) sb_addf(&b, "\n%*s", depth * 2, "");
        sb_addch(&b, *p);
        text = *p == '"';
        if (opens || *p == ',') sb_addf(&b, "\n%*s", depth * 2, "");
        else if (*p == ':') sb_addch(&b, ' ');
    }
    sb_addch(&b, '\n');
    memset(flat, 0, strlen(flat));
    free(flat);
    return b.s;
}

static int atomic_write(const char *path, const char *data, size_t len) {
    if (ensure_parent_dir(path) != 0) return -1;
    char tmp[2048];
    snprintf(tmp, sizeof tmp, "%s.tmpXXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;
    if (fchmod(fd, 0600) != 0) { close(fd); unlink(tmp); return -1; }
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd); unlink(tmp); return -1;
        }
        off += (size_t)w;
    }
    int bad = fsync(fd) != 0;
    if (close(fd) != 0 || bad) { unlink(tmp); return -1; }
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

/* The caller holds the lock. s->root is used up. */
static int store_save(Store *s) {
    char path[1024];
    if (s->problem[0] || auth_store_path(path, sizeof path) != 0) return -1;
    if (s->old_form) to_old_form(s->root);
    char *json = dump_wide(s->root);
    if (!json) return -1;
    size_t len = strlen(json);
    int rc = atomic_write(path, json, len);
    memset(json, 0, len);
    free(json);
    return rc;
}

/* A lock file beside the store. -1: not in time, or not possible. */
static int lock_file(const char *ending, int timeout_ms) {
    char path[1024], file[1100];
    if (auth_store_path(path, sizeof path) != 0 || ensure_parent_dir(path) != 0) return -1;
    snprintf(file, sizeof file, "%s.%s", path, ending);
    int fd = open(file, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    int64_t end = now_ms() + timeout_ms;
    while (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0) {
        if ((errno != EWOULDBLOCK && errno != EINTR) || now_ms() >= end) { close(fd); return -1; }
        msleep(20);
    }
    return fd;
}

static void unlock(int fd) { if (fd >= 0) close(fd); }

int auth_section_lock(const char *key, int timeout_ms) {
    unsigned h = 5381;
    for (const char *p = key; *p; p++) h = h * 33 + (unsigned char)*p;
    char ending[32];
    snprintf(ending, sizeof ending, "lock%u", h % 16);     /* few files, whatever the names */
    return lock_file(ending, timeout_ms);
}

/* For reading. The first reader writes down what it took over; where that is
 * not possible (a home that cannot be written) the entries count all the same. */
static JVal *store_root(void) {
    Store s;
    store_read(&s);
    if (!s.root || !s.takes_over) return s.root;
    int fd = lock_file("lock", 1000);
    if (fd >= 0) {
        store_free(&s);
        store_read(&s);                 /* another fdx may have done it by now */
        if (s.root && s.takes_over) store_save(&s);
        unlock(fd);
    }
    return s.root;
}

int auth_problem(char *out, size_t n) {
    Store s;
    store_read(&s);
    const char *what = s.problem[0] ? s.problem : s.old_problem;
    if (out && n) snprintf(out, n, "%s", what);
    int bad = what[0] != 0;
    store_free(&s);
    return bad;
}

static JVal *copy_of(const JVal *v) {
    char *text = j_dump(v);
    JVal *c = text ? j_parse(text, strlen(text)) : NULL;
    if (text) memset(text, 0, strlen(text));
    free(text);
    return c;
}

JVal *auth_section_get(const char *section, const char *key) {
    JVal *root = store_root(), *all = j_obj_get(root, section);
    JVal *v = all && all->t == J_OBJ ? j_obj_take(all, key) : NULL;
    j_free(root);
    return v;
}

/* was_token NULL: whatever is there. See auth_section_change(). */
static int change(const char *section, const char *key, const char *was_token, const JVal *value) {
    int fd = lock_file("lock", 5000);
    if (fd < 0) return -1;
    Store s;
    store_read(&s);
    int rc = s.root ? 0 : -1;
    if (!rc) {
        JVal *all = j_obj_get(s.root, section);
        if (!all || all->t != J_OBJ) j_obj_set(s.root, section, all = j_obj());
        JVal *old = j_obj_take(all, key);
        if (was_token && strcmp(j_as_str(j_obj_get(old, "access_token"), ""), was_token)) rc = 1;
        else {
            if (value) j_obj_set(all, key, copy_of(value));
            if (old || value) rc = store_save(&s);
        }
        j_free(old);
    }
    store_free(&s);
    unlock(fd);
    return rc;
}

int auth_section_set(const char *section, const char *key, const JVal *value) { return change(section, key, NULL, value); }

int auth_section_change(const char *section, const char *key, const char *was_token, const JVal *value) {
    return change(section, key, was_token ? was_token : "", value);
}

static void copy_field(char *dst, size_t n, const char *src) {
    snprintf(dst, n, "%s", src ? src : "");
}

/* An entry of a provider: others are kept in the same place, but are none. */
static int is_provider(const char *name, const JVal *o) {
    const char *type = j_as_str(j_obj_get(o, "type"), "");
    return o && o->t == J_OBJ && !strchr(name, ':') && (!strcmp(type, "api_key") || !strcmp(type, "oauth"));
}

/* The entry of a provider under its name in the store, or under the one before. */
static const JVal *entry_of(const JVal *root, const char *provider, const char **name) {
    static const char *const BOTH[][2] = { { "gemini", "google" } };
    const JVal *all = j_obj_get(root, "credentials");
    const char *at[3] = { stored_name(provider, 1), provider, NULL };
    for (size_t i = 0; i < sizeof BOTH / sizeof *BOTH; i++) if (!strcmp(at[0], BOTH[i][0])) at[2] = BOTH[i][1];
    for (int i = 0; i < 3; i++) {
        const JVal *o = at[i] ? j_obj_get(all, at[i]) : NULL;
        if (o && is_provider(at[i], o)) { if (name) *name = at[i]; return o; }
    }
    return NULL;
}

/* 0, or -1: longer than fdx can send. A part of a secret is worth nothing. */
static int whole_field(const JVal *o, const char *key, char *dst, size_t n) {
    const char *v = j_as_str(j_obj_get(o, key), "");
    if (strlen(v) >= n) return -1;
    memcpy(dst, v, strlen(v) + 1);
    return 0;
}

static void time_field(const JVal *o, const char *key, char *dst) {
    const char *v = j_as_str(j_obj_get(o, key), "");
    /* year 1 is Go's way to say none */
    copy_field(dst, AUTH_TIME_MAX, strlen(v) < AUTH_TIME_MAX && strncmp(v, "0001-", 5) ? v : "");
}

int auth_load(const char *provider, AuthCredential *out) {
    if (!provider || !*provider || !out) return -1;
    JVal *root = store_root();
    const JVal *o = entry_of(root, provider, NULL);
    int rc = -1;
    if (o) {
        memset(out, 0, sizeof *out);
        copy_field(out->provider, sizeof out->provider, provider);
        copy_field(out->kind, sizeof out->kind, j_as_str(j_obj_get(o, "type"), ""));
        rc = whole_field(o, "key", out->api_key, sizeof out->api_key) |
             whole_field(o, "access_token", out->access_token, sizeof out->access_token) |
             whole_field(o, "refresh_token", out->refresh_token, sizeof out->refresh_token) |
             whole_field(o, "id_token", out->id_token, sizeof out->id_token);
        time_field(o, "expires_at", out->expires_at);
        time_field(o, "updated_at", out->updated_at);
        copy_field(out->account_id, sizeof out->account_id, j_as_str(j_obj_get(o, "account_id"), ""));
        copy_field(out->email, sizeof out->email, j_as_str(j_obj_get(o, "email"), ""));
        copy_field(out->plan, sizeof out->plan, j_as_str(j_obj_get(o, "plan"), ""));
        if (rc) memset(out, 0, sizeof *out);
    }
    j_free(root);
    return rc;
}

/* was_token: only while that is the stored one; 1 = it is not. */
static int store_if(const AuthCredential *cred, const char *was_token) {
    if (!cred || !cred->provider[0] || strchr(cred->provider, ':')) return -1;
    int lock = lock_file("lock", 5000);
    if (lock < 0) return -1;
    Store s;
    store_read(&s);
    if (!s.root) { unlock(lock); return -1; }
    int oauth = cred->kind[0] ? !strcmp(cred->kind, "oauth") : !cred->api_key[0];
    JVal *o = j_obj();
    j_obj_set(o, "type", j_str(oauth ? "oauth" : "api_key"));
    const char *const FIELDS[][2] = {
        { "key", cred->api_key }, { "access_token", cred->access_token }, { "refresh_token", cred->refresh_token },
        { "id_token", cred->id_token }, { "expires_at", cred->expires_at }, { "account_id", cred->account_id },
        { "email", cred->email }, { "plan", cred->plan } };
    for (size_t i = 0; i < sizeof FIELDS / sizeof *FIELDS; i++)
        if (FIELDS[i][1][0]) j_obj_set(o, FIELDS[i][0], j_str(FIELDS[i][1]));
    char now[AUTH_TIME_MAX];
    if (cred->updated_at[0]) copy_field(now, sizeof now, cred->updated_at);
    else iso_now(now, sizeof now);
    if (now[0]) j_obj_set(o, "updated_at", j_str(now));
    JVal *all = j_obj_get(s.root, "credentials");
    const char *name = stored_name(cred->provider, oauth);
    if (was_token && strcmp(j_as_str(j_obj_get(j_obj_get(all, name), "access_token"), ""), was_token)) {
        j_free(o);
        store_free(&s);
        unlock(lock);
        return 1;
    }
    /* under the name before, it would be found again after a logout */
    const JVal *before = strcmp(name, cred->provider) ? j_obj_get(all, cred->provider) : NULL;
    if (before && is_provider(cred->provider, before) && is_oauth(before) == oauth) j_free(j_obj_take(all, cred->provider));
    j_obj_set(all, name, o);
    int rc = store_save(&s);
    store_free(&s);
    unlock(lock);
    return rc;
}

int auth_store(const AuthCredential *cred) { return store_if(cred, NULL); }

int auth_remove(const char *provider) {
    if (!provider || !*provider) return -1;
    int lock = lock_file("lock", 5000), rc = -1;
    if (lock < 0) return -2;
    Store s;
    store_read(&s);
    if (!s.root) rc = -2;
    else {
        const char *name = NULL;
        int gone = 0;
        while (entry_of(s.root, provider, &name)) {
            j_free(j_obj_take(j_obj_get(s.root, "credentials"), name));
            gone = 1;
        }
        if (gone) rc = store_save(&s) == 0 ? 0 : -2;
    }
    store_free(&s);
    unlock(lock);
    return rc;
}

void auth_free_list(char **providers, size_t n) {
    if (!providers) return;
    for (size_t i = 0; i < n; i++) free(providers[i]);
    free(providers);
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

int auth_list(char ***providers, size_t *n) {
    if (!providers || !n) return -1;
    *providers = NULL;
    *n = 0;
    JVal *root = store_root();
    const JVal *all = j_obj_get(root, "credentials");
    size_t count = all ? all->n : 0;
    char **v = count ? xcalloc(count, sizeof *v) : NULL;
    for (size_t i = 0; i < count; i++)
        if (is_provider(all->keys[i], all->items[i])) v[(*n)++] = xstrdup(all->keys[i]);
    j_free(root);
    if (*n > 1) qsort(v, *n, sizeof *v, cmp_str);
    *providers = v;
    return 0;
}

/* ---- provider catalog ---- */

int auth_provider_valid(const char *provider) {
    const ProviderDef *d = provider_def(NULL, provider);
    return d && !d->hidden;
}

int auth_provider_normalize(const char *in, char *out, size_t n) {
    if (!in || !out || !n) return -1;
    while (*in && isspace((unsigned char)*in)) in++;
    size_t len = strlen(in);
    while (len && isspace((unsigned char)in[len - 1])) len--;
    if (len == 0 || len >= n) return -1;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        char lc = (char)tolower(c);
        if (i == 0 ? !((lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9'))
                   : !((lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9') ||
                       lc == '.' || lc == '_' || lc == '-'))
            return -1;
        out[i] = lc;
    }
    out[len] = 0;
    return 0;
}

/* ---- runtime resolution ---- */

static char *env_nonempty(const char *name) {
    if (!name || !*name) return NULL;
    const char *v = getenv(name);
    return v && *v ? xstrdup(v) : NULL;
}

void auth_key_env(const char *provider, char *out, size_t n) {
    size_t k = 0;
    for (const char *p = provider; *p && k + sizeof "_API_KEY" < n; p++) {
        unsigned char c = (unsigned char)*p;
        out[k++] = isalnum(c) ? (char)toupper(c) : '_';
    }
    snprintf(out + k, n - k, "_API_KEY");
}

/* A renewal that fails leaves the stored token: the provider's own refusal is
 * still seen, and `fdx auth refresh` can say why. */
char *auth_stored_key(const char *provider) {
    AuthCredential c;
    if (!provider || auth_load(provider, &c) != 0) return NULL;
    char *key = NULL, url[512], msg[1200];
    if (strcmp(c.kind, "oauth") && c.api_key[0]) key = xstrdup(c.api_key);
    else if (c.refresh_token[0] && ends_within(&c, ENDS_SOON)) {
        auth_oauth_endpoints(provider, NULL, 0, url, sizeof url);
        if (url[0]) {
            int fd = auth_section_lock(provider, 40000);        /* another process may renew it just now */
            if (fd >= 0 && auth_load(provider, &c) == 0 && (!ends_within(&c, ENDS_SOON) ||
                auth_refresh(provider, auth_refresh_curl, &c, msg, sizeof msg) == 0)) key = xstrdup(c.access_token);
            unlock(fd);
        } else if (!strcmp(stored_name(provider, 1), "chatgpt")) {
            char *account = NULL;
            if (auth_chatgpt_token(&key, &account, 0, msg, sizeof msg) != 0) key = NULL;
            free(account);
        }
        if (!key && auth_load(provider, &c) != 0) return NULL;
    }
    if (!key && (c.access_token[0] || c.api_key[0])) key = xstrdup(c.access_token[0] ? c.access_token : c.api_key);
    memset(&c, 0, sizeof c);
    return key;
}

/* ---- the headers of a request ---- */

#define HELPER_SECONDS 60
#define HELPER_TTL_MS (5 * 60 * 1000)

/* What the command prints, without the white space around it, or NULL. */
static char *run_helper(const char *command, char *problem, size_t n) {
    int fd[2];
    /* close-on-exec: a program that another thread starts now must not keep the
     * pipe open */
#ifdef __linux__
    int failed = pipe2(fd, O_CLOEXEC);
#else
    int failed = pipe(fd);
    if (!failed) { fcntl(fd[0], F_SETFD, FD_CLOEXEC); fcntl(fd[1], F_SETFD, FD_CLOEXEC); }
#endif
    if (failed) { snprintf(problem, n, "apiKeyHelper: %s", strerror(errno)); return NULL; }
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) { dup2(null, 0); dup2(null, 2); }
        dup2(fd[1], 1);
        close(fd[0]);
        close(fd[1]);
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    close(fd[1]);
    if (pid < 0) { close(fd[0]); snprintf(problem, n, "apiKeyHelper: %s", strerror(errno)); return NULL; }
    setpgid(pid, pid);
    char buf[AUTH_SECRET_MAX * 2];
    size_t len = 0;
    long limit = env_number("FDX_KEY_HELPER_TIMEOUT_MS", HELPER_SECONDS * 1000);     /* shorter in tests */
    int64_t end = now_ms() + limit;
    int late = 0;
    for (;;) {
        int64_t left = end - now_ms();
        struct pollfd p = { fd[0], POLLIN, 0 };
        int got = left > 0 ? poll(&p, 1, (int)left) : 0;
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) { late = 1; break; }
        ssize_t r = read(fd[0], buf + len, sizeof buf - 1 - len);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        len += (size_t)r;
    }
    close(fd[0]);
    /* It may close its output and go on: the same limit holds for its end. The
     * group is killed while the helper is not yet reaped: its number is its own. */
    int st = 0, over = 0;
    if (len == sizeof buf - 1) kill(-pid, SIGKILL);
    while (!late && !over) {
        pid_t got = waitpid(pid, &st, WNOHANG);
        if (got == pid || (got < 0 && errno != EINTR)) over = 1;
        else if (now_ms() >= end) late = 1;
        else poll(NULL, 0, 10);
    }
    if (!over) {
        kill(-pid, SIGKILL);
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    }
    buf[len] = 0;
    while (len && isspace((unsigned char)buf[len - 1])) buf[--len] = 0;
    char *key = buf + strspn(buf, " \t\r\n");
    if (late) snprintf(problem, n, "apiKeyHelper took longer than %ld seconds", (limit + 999) / 1000);
    else if (!WIFEXITED(st) || WEXITSTATUS(st))
        snprintf(problem, n, "apiKeyHelper failed (exit code %d)", WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
    else if (!*key) snprintf(problem, n, "apiKeyHelper printed nothing");
    else if (strpbrk(key, "\r\n")) snprintf(problem, n, "apiKeyHelper printed more than one line");
    else if (len >= AUTH_SECRET_MAX) snprintf(problem, n, "apiKeyHelper printed more than %d characters", AUTH_SECRET_MAX);
    char *out = *problem ? NULL : xstrdup(key);
    memset(buf, 0, sizeof buf);
    return out;
}

/* All agents of a process share one answer. */
static char *helper_key(const char *command, int renew, char *problem, size_t n) {
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    static char *of, *key;
    static int64_t at;
    pthread_mutex_lock(&mx);
    int fresh = key && !strcmp(of, command) && now_ms() - at < env_number("CLAUDE_CODE_API_KEY_HELPER_TTL_MS", HELPER_TTL_MS);
    if (!fresh || renew) {
        free(of);
        free(key);
        of = xstrdup(command);
        key = run_helper(command, problem, n);
        at = now_ms();
    }
    char *out = key ? xstrdup(key) : NULL;
    pthread_mutex_unlock(&mx);
    return out;
}

/* ANTHROPIC_CUSTOM_HEADERS: "Name: value", one a line. */
static void add_custom_headers(AuthHeaders *h, Sb *out) {
    const char *p = getenv("ANTHROPIC_CUSTOM_HEADERS");
    for (int i = 1; p && *p && !h->bad; ) {
        size_t len = strcspn(p, "\n"), name = strcspn(p, ":\n");
        const char *next = p + len + (p[len] == '\n');
        while (len && isspace((unsigned char)p[len - 1])) len--;
        while (len && isspace((unsigned char)*p)) { p++; len--; name--; }
        if (len) {
            int ok = name && name < len && len < 8000;
            for (size_t k = 0; ok && k < len; k++) {
                unsigned char c = (unsigned char)p[k];
                ok = k < name ? isalnum(c) || strchr("!#$%&'*+-.^_`|~", c) != NULL : c == '\t' || (c >= 32 && c < 127);
            }
            if (ok && out->len + len < 32000) sb_addf(out, "%.*s\n", (int)len, p);
            else {
                h->bad = 1;
                snprintf(h->problem, sizeof h->problem, "ANTHROPIC_CUSTOM_HEADERS: number %d is not a header "
                         "(Name: value, in plain characters)", i);
            }
            i++;
        }
        p = next;
    }
}

/* ---- which key ---- */

/* What is stored for it. renew: a sign-in that is over is renewed first; a mere
 * look sends nothing. Somebody may have stored a key for codex, FDX's old name. */
static char *stored_key(const char *name, int renew) {
    const char *in = !strcmp(name, "chatgpt") ? "codex" : name;
    AuthCredential c;
    if (renew) return auth_stored_key(in);
    char *key = auth_load(in, &c) ? NULL : xstrdup(c.access_token[0] ? c.access_token : c.api_key);
    memset(&c, 0, sizeof c);
    if (key && !*key) { free(key); key = NULL; }
    return key;
}

/* its variables: the one the settings name for all, those of the provider, and
 * <PROVIDER>_API_KEY */
static char *key_of_env(const Config *c, const char *name, const ProviderDef *d, int active, char *from, size_t n) {
    char own[128];
    auth_key_env(name, own, sizeof own);
    const JVal *list = d ? d->api_key_env : NULL;
    for (size_t i = 0, more = list ? list->n : 0; i < more + 3; i++) {
        const char *var = !i ? active ? c->api_key_env : NULL : i <= more ? list->items[i - 1]->str
                        : i == more + 1 ? own : !strcmp(name, "chatgpt") ? "CODEX_API_KEY" : NULL;
        char *key = env_nonempty(var);
        if (key) { snprintf(from, n, "$%.140s", var); return key; }
    }
    return NULL;
}

/* The provider that the settings chose, not one a session changed to: what is
 * said without a provider's name is for it alone. */
static int is_active(const Config *c, const char *name) {
    char now[FDX_PROVIDER_ID_MAX];
    provider_canonical(c, c->active_provider[0] ? c->active_provider : c->provider, now, sizeof now);
    return !strcmp(now, name);
}

static const char *helper_of(const Config *c, const char *name, const ProviderDef *d) {
    if (d && *d->api_key_helper) return d->api_key_helper;
    return is_active(c, name) && (!c->helper_of_claude || !strcmp(name, "anthropic")) ? c->api_key_helper : "";
}

enum { HELPER_NOT, HELPER_RUN, HELPER_AGAIN };

/* OnlyBash's order. With HELPER_NOT a helper gives "" and is not started. */
static char *find_key(const Config *c, const char *provider, int run, ProviderKey *out) {
    memset(out, 0, sizeof *out);
    char name[FDX_PROVIDER_ID_MAX];
    provider_canonical(c, provider, name, sizeof name);
    const ProviderDef *d = provider_def(c, name);
    char *key;
    int active = is_active(c, name);
    if (active && (key = env_nonempty("FDX_API_KEY"))) {
        snprintf(out->source, sizeof out->source, "FDX_API_KEY");
        return key;
    }
    if (d && d->auth == PROV_AUTH_NONE) return NULL;
    if (!strcmp(name, "anthropic") && (key = env_nonempty("ANTHROPIC_AUTH_TOKEN"))) {
        snprintf(out->source, sizeof out->source, "$ANTHROPIC_AUTH_TOKEN");
        out->token = 1;
        return key;
    }
    if (d && *d->api_key) {
        snprintf(out->source, sizeof out->source, "settings providers.%s.apiKey", name);
        return xstrdup(d->api_key);
    }
    const char *helper = helper_of(c, name, d);
    if (*helper) {
        key = run == HELPER_NOT ? xstrdup("") : helper_key(helper, run == HELPER_AGAIN, out->problem, sizeof out->problem);
        if (key) {
            snprintf(out->source, sizeof out->source, "apiKeyHelper");
            out->from_helper = 1;
            return key;
        }
    }
    if ((key = key_of_env(c, name, d, !strcmp(name, c->provider) && c->api_key_env[0], out->source, sizeof out->source))) return key;
    if ((key = stored_key(name, run != HELPER_NOT)))
        snprintf(out->source, sizeof out->source, "auth.json (fdx auth login)");
    return key;
}

int provider_key(const Config *c, const char *name, ProviderKey *out) {
    out->key = NULL;
    char *key = find_key(c, name, HELPER_RUN, out);
    out->key = key;
    return key && *key;
}

void provider_key_free(ProviderKey *k) {
    if (k->key) memset(k->key, 0, strlen(k->key));
    free(k->key);
    k->key = NULL;
}

int provider_has_key(const Config *c, const char *name, char *source, size_t n) {
    ProviderKey k;
    char *key = find_key(c, name, HELPER_NOT, &k);
    if (source && n) snprintf(source, n, "%s", key ? k.source : "");
    int has = key != NULL;
    free(key);
    return has;
}

int provider_configured(const Config *c, const char *name) {
    const ProviderDef *d = provider_def(c, name);
    if (!d) return 0;
    if (d->auth != PROV_AUTH_CHATGPT && strcmp(d->api, "mock") && !*provider_base(c, d)) return 0;
    if (d->auth != PROV_AUTH_CHATGPT && !provider_key_required(d)) return 1;
    return provider_has_key(c, d->id, NULL, 0);
}

char *provider_problem(const Config *c, const char *name) {
    const ProviderDef *d = provider_def(c, name);
    if (!d) return xstrdupf("There is no provider \"%.60s\". To see them: fdx config providers", name);
    if (c->login == LOGIN_NONE && is_active(c, d->id) && c->with_key[0])
        return xstrdupf("Several providers have a key (%s). Choose one: fdx config set provider %.*s", c->with_key,
                        (int)strcspn(c->with_key, ","), c->with_key);
    if (c->login == LOGIN_NONE && is_active(c, d->id))
        return xstrdup("No model provider is set up. Sign in with ChatGPT: fdx auth login codex · or store an API key: "
                       "fdx auth login anthropic · or see all providers: fdx config providers");
    if (provider_configured(c, d->id)) return NULL;
    if (d->auth == PROV_AUTH_CHATGPT) return xstrdup("ChatGPT is not signed in. Sign in: fdx auth login codex");
    if (!*provider_base(c, d))
        return xstrdupf("%s has no address. Set it: fdx config set providers.%s.baseUrl URL", d->id, d->id);
    const char *var = d->api_key_env && d->api_key_env->n ? d->api_key_env->items[0]->str : NULL;
    return xstrdupf("%s has no API key. Store one: fdx auth login %s%s%s", d->id, d->id,
                    var ? " · or set the variable " : "", var ? var : "");
}

/* What fdx took before it had OnlyBash's order: the variables first, then the
 * helper, then what is stored. */
static char *key_of_before(const Config *c, const char *name, char *from, size_t n) {
    const ProviderDef *d = provider_def(c, name);
    char *key = key_of_env(c, name, d, 1, from, n);
    if (!strcmp(name, "anthropic") && !(key && !strcmp(from + 1, c->api_key_env) && strcmp(from, "$ANTHROPIC_API_KEY"))) {
        char *token = env_nonempty("ANTHROPIC_AUTH_TOKEN");
        if (token) { free(key); snprintf(from, n, "$ANTHROPIC_AUTH_TOKEN"); return token; }
    }
    if (key) return key;
    if (!strcmp(name, "anthropic") && c->api_key_helper[0]) { snprintf(from, n, "apiKeyHelper"); return xstrdup(""); }
    if ((key = stored_key(name, 0))) snprintf(from, n, "auth.json (fdx auth login)");
    return key;
}

char *provider_order_notice(const Config *c) {
    char before[160] = "", name[FDX_PROVIDER_ID_MAX];
    ProviderKey now;
    provider_canonical(c, c->provider, name, sizeof name);
    char *key = find_key(c, name, HELPER_NOT, &now), *old = key ? key_of_before(c, name, before, sizeof before) : NULL;
    int other = key && old && strcmp(now.source, before) && (!*key || strcmp(key, old));
    if (key) memset(key, 0, strlen(key));
    if (old) memset(old, 0, strlen(old));
    free(key);
    free(old);
    if (!other) return NULL;
    char *home = fs_home_dir(), *path = path_join(home, ".fdx/key-order"), *said = NULL, line[400];
    free(home);
    size_t n = 0;
    snprintf(line, sizeof line, "%s: %s, not %s\n", name, now.source, before);
    int known = fs_exists(path) && fs_read_file(path, &said, &n) == 0 && strstr(said, line);
    free(said);
    int fd = known || ensure_parent_dir(path) != 0 ? -1 : open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0) {
        if (write(fd, line, strlen(line)) < 0) { }
        close(fd);
    }
    free(path);
    return known ? NULL : xstrdupf("The key for %s now comes from %s; before, fdx took %s. The order is that of OnlyBash: "
                                   "FDX_API_KEY, apiKey, apiKeyHelper, apiKeyEnv, fdx auth login.", name, now.source, before);
}

static void add_header(Sb *b, const char *name, const char *before, const char *value) {
    sb_addf(b, "%s: %s%.*s\n", name, before, (int)strcspn(value, "\r\n"), value);
}

void auth_headers(AuthHeaders *out, const Config *c, int anthropic, int renew) {
    memset(out, 0, sizeof *out);
    char name[FDX_PROVIDER_ID_MAX];
    provider_canonical(c, c->provider, name, sizeof name);
    const ProviderDef *d = provider_def(c, name);
    ProviderKey k;
    char *key = find_key(c, name, renew ? HELPER_AGAIN : HELPER_RUN, &k);
    snprintf(out->problem, sizeof out->problem, "%s", k.problem);
    snprintf(out->source, sizeof out->source, "%s", k.source);
    out->from_helper = k.from_helper;
    out->has_key = key && *key;
    out->needs_key = !d || provider_key_required(d) || d->auth == PROV_AUTH_CHATGPT;
    Sb b;
    sb_init(&b);
    const char *send = key ? key : "";
    if (!*send) { }                         /* no empty header, as OnlyBash */
    else if (d && *d->auth_header && !k.token) add_header(&b, d->auth_header, "", send);
    else {
        int both = k.from_helper && anthropic && !strcmp(name, "anthropic");       /* as Claude Code does */
        if (anthropic && !k.token) add_header(&b, "x-api-key", "", send);
        if (!anthropic || k.token || both) add_header(&b, "authorization", "Bearer ", send);
    }
    if (d && d->auth == PROV_AUTH_CHATGPT) {        /* what the service asks of a program, measured for OnlyBash */
        AuthCredential is;
        if (key && auth_load("chatgpt", &is) == 0 && !strcmp(is.kind, "oauth") && !strcmp(is.access_token, key)) {
            out->token = xstrdup(key);
            if (*is.account_id) add_header(&b, "chatgpt-account-id", "", is.account_id);
        }
        memset(&is, 0, sizeof is);
        add_header(&b, "openai-beta", "", "responses=experimental");
        add_header(&b, "originator", "", "fdx");
        add_header(&b, "user-agent", "", "fdx/" FDX_VERSION);
        if (!key && !auth_problem(out->problem, sizeof out->problem))
            snprintf(out->problem, sizeof out->problem, "ChatGPT is not signed in. Sign in: fdx auth login codex");
    }
    for (size_t i = 0; d && d->headers && i < d->headers->n; i++)
        add_header(&b, d->headers->keys[i], "", d->headers->items[i]->str);
    if (!strcmp(name, "anthropic")) {
        const char *betas = getenv("ANTHROPIC_BETAS");
        if (betas && *betas) add_header(&b, "anthropic-beta", "", betas);
        add_custom_headers(out, &b);
    }
    if (!b.s) sb_add(&b, "");
    out->lines = b.s ? b.s : xstrdup("");
    if (key) memset(key, 0, strlen(key));
    free(key);
}

static int env_set(const char *name) {
    char *v = env_nonempty(name);
    free(v);
    return v != NULL;
}


void auth_headers_free(AuthHeaders *h) {
    if (h->lines) memset(h->lines, 0, strlen(h->lines));
    free(h->lines);
    h->lines = NULL;
    if (h->token) memset(h->token, 0, strlen(h->token));
    free(h->token);
    h->token = NULL;
}

/* ---- secret input ---- */

/* 0, or -1: nothing is left. */
static int trim_secret(char *text) {
    size_t from = strspn(text, " \t\r\n"), len = strlen(text);
    while (len > from && isspace((unsigned char)text[len - 1])) len--;
    memmove(text, text + from, len - from);
    text[len - from] = 0;
    return len == from ? -1 : 0;
}

static int read_line(FILE *in, char *out, size_t n) {
    clearerr(in);   /* a previous EOF must not poison a new input source */
    char *line = NULL;
    size_t cap = 0;
    ssize_t r = getline(&line, &cap, in);
    int rc = r < 0 ? -1 : trim_secret(line);
    if (!rc && strlen(line) >= n) rc = -3;
    if (!rc) memcpy(out, line, strlen(line) + 1);
    if (line) memset(line, 0, cap);
    free(line);
    return rc;
}

int auth_prompt_secret(const char *prompt, char *out, size_t n) {
    if (!out || n == 0) return -1;
    out[0] = 0;
    struct termios old, raw;
    if (!isatty(STDIN_FILENO)) return read_line(stdin, out, n);
    if (tcgetattr(STDIN_FILENO, &old) != 0) return -1;
    raw = old;
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ISIG | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)(ICRNL | INLCR | IXON);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    /* before the question: a key pasted at once is not shown either */
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) != 0) return -1;        /* rather than show the key */
    printf("%s", prompt ? prompt : "secret: ");
    fflush(stdout);
    size_t len = 0;
    int rc = 0, too_long = 0;
    for (;;) {
        unsigned char c;
        ssize_t r = read(STDIN_FILENO, &c, 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0 || c == '\r' || c == '\n' || c == 4) break;
        if (c == 3) { rc = -2; break; }
        if (c == 8 || c == 127) {
            while (len && (out[len - 1] & 0xC0) == 0x80) len--;
            if (len) len--;
        } else if (c == 21) len = 0, too_long = 0;
        else if (c >= ' ' && len + 1 < n) out[len++] = (char)c;
        else if (c >= ' ') too_long = 1;
    }
    tcsetattr(STDIN_FILENO, TCSADRAIN, &old);
    printf("\n");
    fflush(stdout);
    out[len] = 0;
    if (!rc && too_long) rc = -3;
    if (!rc) rc = trim_secret(out);
    if (rc) memset(out, 0, n);
    return rc;
}

/* ---- OAuth-style login ---- */

static void env_name(const char *provider, const char *suffix, char *out, size_t n) {
    if (!strcmp(stored_name(provider, 1), "chatgpt")) provider = "codex";
    Sb b;
    sb_init(&b);
    sb_add(&b, "FDX_AUTH_");
    for (const char *p = provider; p && *p; p++) {
        unsigned char c = (unsigned char)*p;
        sb_addch(&b, (isalnum(c) ? (char)toupper(c) : '_'));
    }
    sb_addch(&b, '_');
    sb_add(&b, suffix);
    snprintf(out, n, "%s", b.s ? b.s : "");
    sb_free(&b);
}

int auth_oauth_endpoints(const char *provider, char *auth_url, size_t an,
                         char *token_url, size_t tn) {
    if (auth_url && an) auth_url[0] = 0;
    if (token_url && tn) token_url[0] = 0;
    if (!provider || !*provider) return -1;
    if (!strcmp(stored_name(provider, 1), "chatgpt")) provider = "codex";        /* the name of its variables */
    char name[128];
    if (auth_url && an) {
        env_name(provider, "AUTH_URL", name, sizeof name);
        const char *v = getenv(name);
        if (v && *v) snprintf(auth_url, an, "%s", v);
    }
    if (token_url && tn) {
        env_name(provider, "TOKEN_URL", name, sizeof name);
        const char *v = getenv(name);
        if (v && *v) snprintf(token_url, tn, "%s", v);
    }
    int have = (auth_url && auth_url[0]) || (token_url && token_url[0]);
    return have ? 0 : -1;
}

int auth_login(const char *provider, const char *code, AuthExchanger exchange,
               AuthCredential *out, char *msg, size_t msgn) {
    char id[AUTH_PROVIDER_MAX];
    if (auth_provider_normalize(provider, id, sizeof id) != 0) {
        snprintf(msg, msgn, "invalid provider id '%s'", provider ? provider : "");
        return -1;
    }
    provider = id;
    if (!code || !*code) {
        snprintf(msg, msgn, "empty code or token");
        return -1;
    }
    AuthCredential c;
    memset(&c, 0, sizeof c);
    copy_field(c.provider, sizeof c.provider, provider);

    char auth_url[512] = "", token_url[512] = "";
    auth_oauth_endpoints(provider, auth_url, sizeof auth_url, token_url, sizeof token_url);

    int pasted = 1;
    if (token_url[0] && exchange) {
        char access[AUTH_SECRET_MAX] = "", refresh[AUTH_SECRET_MAX] = "";
        char expires[AUTH_TIME_MAX] = "", err[256] = "";
        if (exchange(token_url, code, access, sizeof access, refresh, sizeof refresh,
                     expires, sizeof expires, err, sizeof err) != 0) {
            snprintf(msg, msgn, "%s", err[0] ? err : "token exchange failed");
            memset(access, 0, sizeof access);
            memset(refresh, 0, sizeof refresh);
            return -1;
        }
        copy_field(c.kind, sizeof c.kind, "oauth");
        copy_field(c.access_token, sizeof c.access_token, access);
        copy_field(c.refresh_token, sizeof c.refresh_token, refresh);
        copy_field(c.expires_at, sizeof c.expires_at, expires);
        memset(access, 0, sizeof access);
        memset(refresh, 0, sizeof refresh);
        pasted = 0;
    } else {
        copy_field(c.kind, sizeof c.kind, "oauth");
        copy_field(c.access_token, sizeof c.access_token, code);
    }
    iso_now(c.updated_at, sizeof c.updated_at);
    if (auth_store(&c) != 0) {
        snprintf(msg, msgn, "could not write the credential store");
        return -1;
    }
    if (out) *out = c;
    char masked[64];
    auth_mask(c.access_token, masked, sizeof masked);
    snprintf(msg, msgn, pasted ? "stored pasted token for %s (%s)"
                               : "stored OAuth token for %s (%s)", provider, masked);
    return pasted ? 1 : 0;
}

static void urlencode(Sb *b, const char *s) {
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            sb_addch(b, (char)c);
        else
            sb_addf(b, "%%%02X", c);
    }
}

int auth_exchange_curl(const char *token_url, const char *code,
                       char *access, size_t access_n,
                       char *refresh, size_t refresh_n,
                       char *expires_at, size_t expires_n,
                       char *err, size_t err_n) {
    if (access && access_n) access[0] = 0;
    if (refresh && refresh_n) refresh[0] = 0;
    if (expires_at && expires_n) expires_at[0] = 0;
    if (err && err_n) err[0] = 0;
    if (!token_url || !*token_url) {
        snprintf(err, err_n, "no token endpoint configured");
        return -1;
    }

    Sb body;
    sb_init(&body);
    /* A "refresh:" prefix lets the same POST/parse path serve token refresh. */
    if (!strncmp(code, "refresh:", 8)) {
        sb_add(&body, "grant_type=refresh_token&refresh_token=");
        urlencode(&body, code + 8);
    } else if (!strncmp(code, "pkce:", 5)) {
        /* pkce:<client>|<verifier>|<redirect>|<code> */
        char *tmp = xstrdup(code + 5);
        char *p1 = strchr(tmp, '|');
        char *p2 = p1 ? strchr(p1 + 1, '|') : NULL;
        char *p3 = p2 ? strchr(p2 + 1, '|') : NULL;
        if (p1 && p2 && p3) {
            *p1 = *p2 = *p3 = 0;
            sb_add(&body, "grant_type=authorization_code&code=");
            urlencode(&body, p3 + 1);
            sb_add(&body, "&client_id=");
            urlencode(&body, tmp);
            sb_add(&body, "&code_verifier=");
            urlencode(&body, p1 + 1);
            sb_add(&body, "&redirect_uri=");
            urlencode(&body, p2 + 1);
        }
        free(tmp);
    } else {
        sb_add(&body, "grant_type=authorization_code&code=");
        urlencode(&body, code);
    }

    int inp[2] = { -1, -1 }, outp[2] = { -1, -1 };
    if (pipe(inp) != 0 || pipe(outp) != 0) {
        if (inp[0] >= 0) { close(inp[0]); close(inp[1]); }
        if (outp[0] >= 0) { close(outp[0]); close(outp[1]); }
        sb_free(&body);
        snprintf(err, err_n, "could not start the token exchange");
        return -1;
    }
    int net = net_curl_open(token_url, 0);
    pid_t pid = fork();
    if (pid < 0) {
        close(inp[0]); close(inp[1]); close(outp[0]); close(outp[1]);
        if (net >= 0) close(net);
        sb_free(&body);
        snprintf(err, err_n, "could not start the token exchange");
        return -1;
    }
    if (pid == 0) {
        dup2(inp[0], STDIN_FILENO);
        dup2(outp[1], STDOUT_FILENO);
        close(inp[0]); close(inp[1]); close(outp[0]); close(outp[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        char way[40];
        net_config_arg(net, way, sizeof way);
        execlp("curl", "curl", "-sS", "-K", way, "--max-time", "30", "-X", "POST", token_url,
               "-H", "content-type: application/x-www-form-urlencoded",
               "-H", "accept: application/json",
               "--data-binary", "@-", (char *)NULL);
        _exit(127);
    }
    if (net >= 0) close(net);
    close(inp[0]);
    close(outp[1]);
    size_t off = 0;
    while (off < body.len) {
        ssize_t w = write(inp[1], body.s + off, body.len - off);
        if (w < 0) { if (errno == EINTR) continue; break; }
        off += (size_t)w;
    }
    close(inp[1]);
    sb_free(&body);

    Sb resp;
    sb_init(&resp);
    char buf[4096];
    ssize_t r;
    while ((r = read(outp[0], buf, sizeof buf)) > 0) {
        if (resp.len < 65536) sb_addn(&resp, buf, (size_t)r);
    }
    close(outp[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    int code_exit = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (code_exit != 0) {
        snprintf(err, err_n, "token exchange failed (curl exit %d)", code_exit);
        sb_free(&resp);
        return -1;
    }
    JVal *v = j_parse(resp.s ? resp.s : "", resp.len);
    sb_free(&resp);
    if (!v || v->t != J_OBJ) {
        j_free(v);
        snprintf(err, err_n, "token endpoint returned an invalid response");
        return -1;
    }
    const char *at = j_as_str(j_obj_get(v, "access_token"), "");
    const char *rt = j_as_str(j_obj_get(v, "refresh_token"), "");
    const char *ea = j_as_str(j_obj_get(v, "expires_at"), "");
    JVal *ei = j_obj_get(v, "expires_in");
    long expires_in = ei && ei->t == J_STR ? atol(ei->str) : j_as_long(ei, 0);
    if (!at[0]) {
        JVal *e = j_obj_get(v, "error");
        const char *desc = j_as_str(e, j_as_str(j_obj_get(e, "message"), ""));
        snprintf(err, err_n, "token endpoint returned no access_token%s%s",
                 desc[0] ? ": " : "", desc);
        j_free(v);
        return -1;
    }
    if (access && access_n) snprintf(access, access_n, "%s", at);
    if (refresh && refresh_n) snprintf(refresh, refresh_n, "%s", rt);
    if (expires_at && expires_n) {
        if (ea[0]) {
            snprintf(expires_at, expires_n, "%s", ea);
        } else if (expires_in > 0) {
            time_t t = time(NULL) + expires_in;
            struct tm tm;
            gmtime_r(&t, &tm);
            if (!strftime(expires_at, expires_n, "%Y-%m-%dT%H:%M:%SZ", &tm))
                expires_at[0] = 0;
        }
    }
    j_free(v);
    return 0;
}

int auth_refresh_curl(const char *token_url, const char *refresh_token,
                      char *access, size_t access_n, char *refresh, size_t refresh_n,
                      char *expires_at, size_t expires_n, char *err, size_t err_n) {
    char code[AUTH_SECRET_MAX + 16];
    snprintf(code, sizeof code, "refresh:%s", refresh_token ? refresh_token : "");
    int rc = auth_exchange_curl(token_url, code, access, access_n,
                                refresh, refresh_n, expires_at, expires_n, err, err_n);
    memset(code, 0, sizeof code);
    return rc;
}

int auth_refresh(const char *provider, AuthRefresher refresh,
                 AuthCredential *out, char *msg, size_t msgn) {
    char id[AUTH_PROVIDER_MAX];
    if (auth_provider_normalize(provider, id, sizeof id) != 0) {
        snprintf(msg, msgn, "invalid provider id");
        return -1;
    }
    AuthCredential c;
    if (auth_load(id, &c) != 0) {
        snprintf(msg, msgn, "no stored credential for %s", id);
        return -1;
    }
    if (!c.refresh_token[0]) {
        memset(&c, 0, sizeof c);
        snprintf(msg, msgn, "no refresh token stored for %s", id);
        return -1;
    }
    char token_url[512] = "";
    auth_oauth_endpoints(id, NULL, 0, token_url, sizeof token_url);
    if (!token_url[0] || !refresh) {
        memset(&c, 0, sizeof c);
        snprintf(msg, msgn, "no token endpoint configured for %s", id);
        return -1;
    }
    char access[AUTH_SECRET_MAX] = "", rt[AUTH_SECRET_MAX] = "";
    char expires[AUTH_TIME_MAX] = "", err[256] = "";
    int rc = refresh(token_url, c.refresh_token, access, sizeof access,
                     rt, sizeof rt, expires, sizeof expires, err, sizeof err);
    if (rc != 0) {
        memset(&c, 0, sizeof c);
        snprintf(msg, msgn, "%s", err[0] ? err : "token refresh failed");
        return -1;
    }
    char *was = xstrdup(c.access_token);
    copy_field(c.access_token, sizeof c.access_token, access);
    if (rt[0]) copy_field(c.refresh_token, sizeof c.refresh_token, rt);
    copy_field(c.expires_at, sizeof c.expires_at, expires);
    iso_now(c.updated_at, sizeof c.updated_at);
    memset(access, 0, sizeof access);
    memset(rt, 0, sizeof rt);
    int saved = store_if(&c, was);      /* not over a logout in the meantime */
    memset(was, 0, strlen(was));
    free(was);
    if (saved != 0) {
        memset(&c, 0, sizeof c);
        snprintf(msg, msgn, saved == 1 ? "the credential was changed meanwhile" : "could not write the credential store");
        return -1;
    }
    if (out) *out = c;
    snprintf(msg, msgn, "refreshed credential for %s", id);
    return 0;
}

/* ---- device-code login ---- */

/* One form POST through curl (argv, no shell); the response body is returned
 * in resp. */
static int post_form_curl(const char *url, const char *body, Sb *resp,
                          char *err, size_t errn) {
    if (!url || !*url) { snprintf(err, errn, "no endpoint configured"); return -1; }
    int inp[2] = { -1, -1 }, outp[2] = { -1, -1 };
    if (pipe(inp) != 0 || pipe(outp) != 0) {
        if (inp[0] >= 0) { close(inp[0]); close(inp[1]); }
        if (outp[0] >= 0) { close(outp[0]); close(outp[1]); }
        snprintf(err, errn, "could not start the request");
        return -1;
    }
    int net = net_curl_open(url, 0);
    pid_t pid = fork();
    if (pid < 0) {
        close(inp[0]); close(inp[1]); close(outp[0]); close(outp[1]);
        if (net >= 0) close(net);
        snprintf(err, errn, "could not start the request");
        return -1;
    }
    if (pid == 0) {
        dup2(inp[0], STDIN_FILENO);
        dup2(outp[1], STDOUT_FILENO);
        close(inp[0]); close(inp[1]); close(outp[0]); close(outp[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        char way[40];
        net_config_arg(net, way, sizeof way);
        execlp("curl", "curl", "-sS", "-K", way, "--max-time", "30", "-X", "POST", url,
               "-H", "content-type: application/x-www-form-urlencoded",
               "-H", "accept: application/json",
               "--data-binary", "@-", (char *)NULL);
        _exit(127);
    }
    if (net >= 0) close(net);
    close(inp[0]); close(outp[1]);
    size_t off = 0, len = strlen(body);
    while (off < len) {
        ssize_t w = write(inp[1], body + off, len - off);
        if (w < 0) { if (errno == EINTR) continue; break; }
        off += (size_t)w;
    }
    close(inp[1]);
    char buf[4096];
    ssize_t r;
    while ((r = read(outp[0], buf, sizeof buf)) > 0)
        if (resp->len < 65536) sb_addn(resp, buf, (size_t)r);
    close(outp[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (code != 0) { snprintf(err, errn, "request failed (curl exit %d)", code); return -1; }
    return 0;
}

static int auth_device_start_curl(const char *auth_url, const char *client_id,
                                  char *device_code, size_t dcn,
                                  char *user_code, size_t ucn,
                                  char *verify_uri, size_t vun,
                                  int *interval, char *err, size_t errn) {
    Sb body; sb_init(&body);
    sb_add(&body, "client_id=");
    urlencode(&body, client_id);
    sb_add(&body, "&scope=");
    urlencode(&body, "openid profile offline_access");
    Sb resp; sb_init(&resp);
    int rc = post_form_curl(auth_url, body.s, &resp, err, errn);
    sb_free(&body);
    if (rc != 0) { sb_free(&resp); return -1; }
    JVal *v = j_parse(resp.s ? resp.s : "", resp.len);
    sb_free(&resp);
    const char *dc = j_as_str(j_obj_get(v, "device_code"), "");
    const char *uc = j_as_str(j_obj_get(v, "user_code"), "");
    const char *vu = j_as_str(j_obj_get(v, "verification_uri"),
                    j_as_str(j_obj_get(v, "verification_url"), ""));
    if (!dc[0] || !uc[0] || !vu[0]) {
        const char *e = j_as_str(j_obj_get(v, "error"), "");
        snprintf(err, errn, "device authorization failed%s%s", e[0] ? ": " : "", e);
        j_free(v);
        return -1;
    }
    snprintf(device_code, dcn, "%s", dc);
    snprintf(user_code, ucn, "%s", uc);
    snprintf(verify_uri, vun, "%s", vu);
    if (interval) *interval = (int)j_as_long(j_obj_get(v, "interval"), 5);
    j_free(v);
    return 0;
}

static int auth_device_poll_curl(const char *token_url, const char *client_id,
                                 const char *device_code,
                                 char *access, size_t an, char *refresh, size_t rn,
                                 char *expires, size_t en, char *err, size_t errn) {
    Sb body; sb_init(&body);
    sb_add(&body, "grant_type=urn:ietf:params:oauth:grant-type:device_code&device_code=");
    urlencode(&body, device_code);
    sb_add(&body, "&client_id=");
    urlencode(&body, client_id);
    Sb resp; sb_init(&resp);
    int rc = post_form_curl(token_url, body.s, &resp, err, errn);
    sb_free(&body);
    if (rc != 0) { sb_free(&resp); return -1; }
    JVal *v = j_parse(resp.s ? resp.s : "", resp.len);
    sb_free(&resp);
    const char *at = j_as_str(j_obj_get(v, "access_token"), "");
    const char *e = j_as_str(j_obj_get(v, "error"), "");
    if (!at[0]) {
        snprintf(err, errn, "%s", e[0] ? e : "no access_token in the device response");
        j_free(v);
        return -1;
    }
    snprintf(access, an, "%s", at);
    snprintf(refresh, rn, "%s", j_as_str(j_obj_get(v, "refresh_token"), ""));
    const char *ea = j_as_str(j_obj_get(v, "expires_at"), "");
    long expires_in = j_as_long(j_obj_get(v, "expires_in"), 0);
    if (ea[0]) snprintf(expires, en, "%s", ea);
    else if (expires_in > 0) {
        time_t t = time(NULL) + expires_in;
        struct tm tm; gmtime_r(&t, &tm);
        strftime(expires, en, "%Y-%m-%dT%H:%M:%SZ", &tm);
    }
    j_free(v);
    return 0;
}

int auth_device_login(const char *provider, AuthDeviceStart start,
                      AuthDevicePoll poll, FILE *notice,
                      AuthCredential *out, char *msg, size_t msgn) {
    char id[AUTH_PROVIDER_MAX];
    if (auth_provider_normalize(provider, id, sizeof id) != 0) {
        snprintf(msg, msgn, "invalid provider id");
        return -1;
    }
    char client_id[256] = "", auth_url[512] = "", token_url[512] = "";
    char name[128];
    env_name(id, "CLIENT_ID", name, sizeof name);
    const char *cid = getenv(name);
    if (cid) snprintf(client_id, sizeof client_id, "%s", cid);
    auth_oauth_endpoints(id, auth_url, sizeof auth_url, token_url, sizeof token_url);
    if (!client_id[0] || !auth_url[0] || !token_url[0] || !start || !poll) {
        snprintf(msg, msgn, "device login needs %s, an auth URL and a token URL", name);
        return -1;
    }
    char device[AUTH_SECRET_MAX] = "", user[64] = "", verify[512] = "", err[256] = "";
    int interval = 5;
    if (start(auth_url, client_id, device, sizeof device, user, sizeof user,
              verify, sizeof verify, &interval, err, sizeof err) != 0) {
        snprintf(msg, msgn, "%s", err[0] ? err : "device authorization failed");
        return -1;
    }
    if (interval < 1) interval = 1;
    if (notice) {
        fprintf(notice, "open %s and enter %s\\n", verify, user);
        fflush(notice);
    }
    char access[AUTH_SECRET_MAX] = "", refresh[AUTH_SECRET_MAX] = "";
    char expires[AUTH_TIME_MAX] = "";
    time_t deadline = time(NULL) + 600;
    for (;;) {
        if (poll(token_url, client_id, device, access, sizeof access,
                 refresh, sizeof refresh, expires, sizeof expires, err, sizeof err) == 0)
            break;
        if (strstr(err, "authorization_pending")) {
            /* keep waiting */
        } else if (strstr(err, "slow_down")) {
            interval += 5;
        } else {
            snprintf(msg, msgn, "%s", err[0] ? err : "device login failed");
            memset(device, 0, sizeof device);
            return -1;
        }
        if (time(NULL) >= deadline) {
            snprintf(msg, msgn, "device login expired");
            memset(device, 0, sizeof device);
            return -1;
        }
        msleep(interval * 1000);
    }
    memset(device, 0, sizeof device);
    AuthCredential c;
    memset(&c, 0, sizeof c);
    copy_field(c.provider, sizeof c.provider, id);
    copy_field(c.kind, sizeof c.kind, "oauth");
    copy_field(c.access_token, sizeof c.access_token, access);
    copy_field(c.refresh_token, sizeof c.refresh_token, refresh);
    copy_field(c.expires_at, sizeof c.expires_at, expires);
    iso_now(c.updated_at, sizeof c.updated_at);
    memset(access, 0, sizeof access);
    memset(refresh, 0, sizeof refresh);
    if (auth_store(&c) != 0) {
        memset(&c, 0, sizeof c);
        snprintf(msg, msgn, "could not write the credential store");
        return -1;
    }
    if (out) *out = c;
    snprintf(msg, msgn, "stored OAuth credential for %s via device login", id);
    return 0;
}

static void pkce_verifier(char *out, size_t n) {
    static const char cs[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
    unsigned char rnd[64];
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t got = fd >= 0 ? read(fd, rnd, sizeof rnd) : -1;
    if (fd >= 0) close(fd);
    size_t len = n > 1 ? n - 1 : 0;
    if (len > sizeof rnd) len = sizeof rnd;
    for (size_t i = 0; i < len; i++)
        out[i] = cs[(got > 0 ? rnd[i] : (unsigned char)(i * 31 + 7)) % (sizeof cs - 1)];
    out[len] = 0;
}

int auth_pkce_login(const char *provider, FILE *notice,
                    AuthCredential *out, char *msg, size_t msgn) {
    char id[AUTH_PROVIDER_MAX];
    if (auth_provider_normalize(provider, id, sizeof id) != 0) {
        snprintf(msg, msgn, "invalid provider id");
        return -1;
    }
    char client[256] = "", auth_url[512] = "", token_url[512] = "";
    char name[128];
    env_name(id, "CLIENT_ID", name, sizeof name);
    const char *cid = getenv(name);
    if (cid) snprintf(client, sizeof client, "%s", cid);
    auth_oauth_endpoints(id, auth_url, sizeof auth_url, token_url, sizeof token_url);
    if (!client[0] || !auth_url[0] || !token_url[0]) {
        snprintf(msg, msgn, "PKCE login needs %s, an auth URL and a token URL", name);
        return -1;
    }

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) { snprintf(msg, msgn, "could not open the loopback listener"); return -1; }
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    socklen_t alen = sizeof addr;
    if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
        listen(lfd, 1) != 0 || getsockname(lfd, (struct sockaddr *)&addr, &alen) != 0) {
        close(lfd);
        snprintf(msg, msgn, "could not bind the loopback listener");
        return -1;
    }
    int port = ntohs(addr.sin_port);
    char redirect[128];
    snprintf(redirect, sizeof redirect, "http://127.0.0.1:%d/callback", port);
    char verifier[80];
    pkce_verifier(verifier, sizeof verifier);

    if (notice) {
        fprintf(notice,
                "open this URL to authorize %s:\n"
                "  %s?response_type=code&client_id=%s&redirect_uri=%s"
                "&code_challenge=%s&code_challenge_method=plain&state=fdx\n",
                id, auth_url, client, redirect, verifier);
        fflush(notice);
    }

    struct timeval tv = { 300, 0 };
    setsockopt(lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    int cfd = accept(lfd, NULL, NULL);
    char code[AUTH_SECRET_MAX] = "";
    if (cfd >= 0) {
        char req[4096];
        ssize_t rn = read(cfd, req, sizeof req - 1);
        if (rn > 0) {
            req[rn] = 0;
            const char *cp = strstr(req, "code=");
            if (cp) {
                cp += 5;
                size_t k = 0;
                while (cp[k] && cp[k] != '&' && cp[k] != ' ' && k + 1 < sizeof code)
                    { code[k] = cp[k]; k++; }
                code[k] = 0;
            }
        }
        const char *page = "HTTP/1.1 200 OK\r\ncontent-type: text/html\r\n"
                           "connection: close\r\n\r\n"
                           "<p>fdx received the code. You can close this window.</p>";
        (void)write(cfd, page, strlen(page));
        close(cfd);
    }
    close(lfd);
    if (!code[0]) { snprintf(msg, msgn, "no authorization code received"); return -1; }

    char exchange[AUTH_SECRET_MAX + 1024];
    snprintf(exchange, sizeof exchange, "pkce:%s|%s|%s|%s", client, verifier, redirect, code);
    char access[AUTH_SECRET_MAX] = "", refresh[AUTH_SECRET_MAX] = "";
    char expires[AUTH_TIME_MAX] = "", err[256] = "";
    int rc = auth_exchange_curl(token_url, exchange, access, sizeof access,
                                refresh, sizeof refresh, expires, sizeof expires,
                                err, sizeof err);
    memset(exchange, 0, sizeof exchange);
    memset(code, 0, sizeof code);
    if (rc != 0) {
        snprintf(msg, msgn, "%s", err[0] ? err : "PKCE token exchange failed");
        return -1;
    }
    AuthCredential c;
    memset(&c, 0, sizeof c);
    copy_field(c.provider, sizeof c.provider, id);
    copy_field(c.kind, sizeof c.kind, "oauth");
    copy_field(c.access_token, sizeof c.access_token, access);
    copy_field(c.refresh_token, sizeof c.refresh_token, refresh);
    copy_field(c.expires_at, sizeof c.expires_at, expires);
    iso_now(c.updated_at, sizeof c.updated_at);
    memset(access, 0, sizeof access);
    memset(refresh, 0, sizeof refresh);
    if (auth_store(&c) != 0) {
        memset(&c, 0, sizeof c);
        snprintf(msg, msgn, "could not write the credential store");
        return -1;
    }
    if (out) *out = c;
    snprintf(msg, msgn, "stored OAuth credential for %s via PKCE loopback", id);
    return 0;
}

/* ---- the ChatGPT sign-in ----
 *
 * As the Codex CLI does it: the device code is not that of RFC 8628, and the
 * redirect of the browser is registered for one port. */

#define CHATGPT_ORIGIN  "https://auth.openai.com"
#define CHATGPT_CLIENT  "app_EMoamEEZ73f0CkXaXp7hrann"
#define CHATGPT_SCOPE   "openid profile email offline_access"
#define CHATGPT_PORT    1455
#define CHATGPT_MINUTES 15

/* FDX_AUTH_CHATGPT_ORIGIN: a stand-in on this machine, for tests. Tokens go
 * there, so it can be no other address. */
static const char *chatgpt_origin(void) {
    const char *own = getenv("FDX_AUTH_CHATGPT_ORIGIN");
    size_t n = own && !strncmp(own, "http://127.0.0.1:", 17) ? strspn(own + 17, "0123456789") : 0;
    return n && !own[17 + n] ? own : CHATGPT_ORIGIN;
}

static volatile sig_atomic_t cancelled;
static void on_cancel(int sig) { (void)sig; cancelled = 1; }

/* A POST through curl. The body goes through a pipe: no secret is an argument.
 * Returns the answer (NULL: not JSON) and the status, 0 = no answer. */
static JVal *post(const char *url, const char *type, const char *body, int *status, char *err, size_t n) {
    *status = 0;
    int in[2] = { -1, -1 }, out[2] = { -1, -1 };
    if (pipe(in) != 0 || pipe(out) != 0) {
        if (in[0] >= 0) { close(in[0]); close(in[1]); }
        snprintf(err, n, "could not start the request");
        return NULL;
    }
    char header[80];
    snprintf(header, sizeof header, "content-type: %s", type);
    int net = net_curl_open(url, 0);
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        close(in[0]); close(in[1]); close(out[0]); close(out[1]);
        int null = open("/dev/null", O_WRONLY);
        if (null >= 0) dup2(null, 2);
        char way[40];
        net_config_arg(net, way, sizeof way);
        execlp("curl", "curl", "-sS", "-K", way, "--max-time", "30", "-X", "POST", url, "-H", header,
               "-H", "accept: application/json", "-w", "\n%{http_code}", "--data-binary", "@-", (char *)NULL);
        _exit(127);
    }
    if (net >= 0) close(net);
    close(in[0]);
    close(out[1]);
    for (size_t off = 0, len = pid > 0 ? strlen(body) : 0; off < len; ) {
        ssize_t w = write(in[1], body + off, len - off);
        if (w < 0 && errno != EINTR) break;
        if (w > 0) off += (size_t)w;
    }
    close(in[1]);
    Sb b;
    sb_init(&b);
    char buf[4096];
    ssize_t r;
    while (pid > 0 && ((r = read(out[0], buf, sizeof buf)) > 0 || (r < 0 && errno == EINTR)))
        if (r > 0 && b.len < 1 << 20) sb_addn(&b, buf, (size_t)r);
    close(out[0]);
    int st = -1;
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    char *tail = b.s ? strrchr(b.s, '\n') : NULL;
    JVal *v = NULL;
    if (pid < 0 || !WIFEXITED(st) || WEXITSTATUS(st) || !tail)
        snprintf(err, n, "no answer from %.80s (curl exit %d)", url, pid > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    else {
        *status = atoi(tail + 1);
        v = j_parse(b.s, (size_t)(tail - b.s));
    }
    memset(buf, 0, sizeof buf);
    if (b.s) memset(b.s, 0, b.len);
    sb_free(&b);
    return v;
}

static JVal *post_json(const char *path, const char *const pairs[][2], int count, int *status, char *err, size_t n) {
    JVal *o = j_obj();
    for (int i = 0; i < count; i++) j_obj_set(o, pairs[i][0], j_str(pairs[i][1]));
    char *body = j_dump(o), *url = xstrdupf("%s%s", chatgpt_origin(), path);
    JVal *v = post(url, "application/json", body, status, err, n);
    free(url);
    free(body);
    j_free(o);
    return v;
}

/* The payload of a JWT, not verified: for the account and for display only. */
static JVal *jwt_claims(const char *token) {
    const char *a = strchr(token, '.'), *b = a ? strchr(a + 1, '.') : NULL;
    if (!a) return NULL;
    Sb s;
    sb_init(&s);
    for (const char *p = a + 1; *p && p != b && *p != '='; p++) sb_addch(&s, *p == '-' ? '+' : *p == '_' ? '/' : *p);
    while (s.len % 4) sb_addch(&s, '=');
    size_t len = 0;
    unsigned char *raw = s.s ? base64_decode(s.s, &len) : NULL;
    JVal *v = raw ? j_parse((char *)raw, len) : NULL;
    free(raw);
    sb_free(&s);
    return v;
}

/* 0, 1 = the session is over and only a new sign-in helps, -1. */
/* {"error": "code"}, {"error": {"code"}} or {"code"}: all three are met */
static const char *error_code(const JVal *v) {
    const JVal *e = j_obj_get(v, "error");
    const char *code = j_as_str(j_obj_get(v, "error_code"), "");
    if (!*code) code = j_as_str(j_obj_get(v, "code"), "");
    if (!*code && e && e->t == J_OBJ) code = j_as_str(j_obj_get(e, "code"), "");
    if (!*code && e && e->t == J_OBJ) code = j_as_str(j_obj_get(e, "type"), "");
    return *code ? code : j_as_str(e, "");
}

static int chatgpt_tokens(const char *form, const char *old_refresh, AuthCredential *c, char *msg, size_t n) {
    int status = 0;
    char *url = xstrdupf("%s/oauth/token", chatgpt_origin());
    JVal *v = post(url, "application/x-www-form-urlencoded", form, &status, msg, n);
    free(url);
    if (!status) { j_free(v); return -1; }
    const char *access = j_as_str(j_obj_get(v, "access_token"), ""), *refresh = j_as_str(j_obj_get(v, "refresh_token"), "");
    const char *id = j_as_str(j_obj_get(v, "id_token"), ""), *code = error_code(v);
    if (!*refresh) refresh = old_refresh;
    int rc = -1;
    if (status != 200 || !*access) {
        if (*old_refresh && *code && (status == 400 || status == 401)) {
            snprintf(msg, n, "the ChatGPT session expired; run `fdx auth login codex`");
            rc = 1;
        } else snprintf(msg, n, "token endpoint: HTTP %d %.80s", status, code);     /* never the body: it may hold a token */
    } else if (strlen(access) >= AUTH_SECRET_MAX || strlen(refresh) >= AUTH_SECRET_MAX || strlen(id) >= AUTH_SECRET_MAX)
        snprintf(msg, n, "token endpoint: a token has more than %d characters", AUTH_SECRET_MAX - 1);
    else {
        memset(c, 0, sizeof *c);
        copy_field(c->provider, sizeof c->provider, "chatgpt");
        copy_field(c->kind, sizeof c->kind, "oauth");
        copy_field(c->access_token, sizeof c->access_token, access);
        copy_field(c->refresh_token, sizeof c->refresh_token, refresh);
        copy_field(c->id_token, sizeof c->id_token, id);
        long secs = j_as_long(j_obj_get(v, "expires_in"), 0);
        time_t t = time(NULL) + (secs > 0 ? secs : 600);
        struct tm tm;
        gmtime_r(&t, &tm);
        strftime(c->expires_at, sizeof c->expires_at, "%Y-%m-%dT%H:%M:%SZ", &tm);
        JVal *claims = jwt_claims(id);
        const JVal *of = j_obj_get(claims, "https://api.openai.com/auth");
        copy_field(c->account_id, sizeof c->account_id, j_as_str(j_obj_get(of, "chatgpt_account_id"), ""));
        copy_field(c->plan, sizeof c->plan, j_as_str(j_obj_get(of, "chatgpt_plan_type"), ""));
        copy_field(c->email, sizeof c->email, j_as_str(j_obj_get(claims, "email"), ""));
        j_free(claims);
        rc = 0;
    }
    j_free(v);
    return rc;
}

static int chatgpt_exchange(const char *code, const char *verifier, const char *redirect, AuthCredential *c, char *msg, size_t n) {
    Sb b;
    sb_init(&b);
    sb_add(&b, "grant_type=authorization_code&client_id=" CHATGPT_CLIENT "&code=");
    urlencode(&b, code);
    sb_add(&b, "&redirect_uri=");
    urlencode(&b, redirect);
    sb_add(&b, "&code_verifier=");
    urlencode(&b, verifier);
    int rc = chatgpt_tokens(b.s, "", c, msg, n);
    sb_free(&b);
    if (!rc && !c->account_id[0]) {
        snprintf(msg, n, "the ChatGPT id token carried no chatgpt_account_id; this account may not have ChatGPT access");
        rc = -1;
    }
    return rc;
}

/* The caller holds the lock of the sign-in. */
static int chatgpt_renew(AuthCredential *c, char *msg, size_t n) {
    AuthCredential fresh;
    Sb b;
    sb_init(&b);
    sb_add(&b, "grant_type=refresh_token&client_id=" CHATGPT_CLIENT "&scope=");
    urlencode(&b, CHATGPT_SCOPE);
    sb_add(&b, "&refresh_token=");
    urlencode(&b, c->refresh_token);
    int rc = chatgpt_tokens(b.s, c->refresh_token, &fresh, msg, n);
    memset(b.s, 0, b.len);
    sb_free(&b);
    if (rc) return rc;
    /* an answer without an id token says nothing new about the person */
    if (!fresh.id_token[0]) copy_field(fresh.id_token, sizeof fresh.id_token, c->id_token);
    if (!fresh.account_id[0]) copy_field(fresh.account_id, sizeof fresh.account_id, c->account_id);
    if (!fresh.email[0]) copy_field(fresh.email, sizeof fresh.email, c->email);
    if (!fresh.plan[0]) copy_field(fresh.plan, sizeof fresh.plan, c->plan);
    /* signed out, or in again, while the server was asked: that counts */
    int saved = store_if(&fresh, c->access_token);
    if (saved == 1) snprintf(msg, n, "the ChatGPT sign-in was changed meanwhile; try again");
    else if (saved) snprintf(msg, n, "the renewed ChatGPT session could not be saved");
    else *c = fresh;
    memset(&fresh, 0, sizeof fresh);
    return saved ? -1 : 0;
}

int auth_chatgpt_token(char **token, char **account_id, int renew, char *msg, size_t n) {
    AuthCredential c;
    const char *refused = renew ? *token : NULL;
    *token = *account_id = NULL;
    msg[0] = 0;
    int rc = 0, locked = -1;
    for (int tries = 0; ; tries++) {
        if (auth_load("chatgpt", &c) != 0 || strcmp(c.kind, "oauth")) {
            if (!auth_problem(msg, n)) snprintf(msg, n, "not signed in to ChatGPT; run `fdx auth login codex`");
            rc = -1;
        } else if (ends_within(&c, ENDS_SOON) || (refused && !strcmp(refused, c.access_token))) {
            /* the second look, under the lock: another process may have renewed it */
            if (!tries && (locked = auth_section_lock("oauth chatgpt", 40000)) >= 0) continue;
            if (locked < 0) { snprintf(msg, n, "the ChatGPT session is being renewed by another fdx; try again"); rc = -1; }
            else rc = chatgpt_renew(&c, msg, n);
        }
        break;
    }
    unlock(locked);
    if (!rc) { *token = xstrdup(c.access_token); *account_id = xstrdup(c.account_id); }
    memset(&c, 0, sizeof c);
    return rc ? -1 : 0;
}

/* Letters nobody can guess, of those that a URL takes as they are; 0, or -1. */
static int random_text(char *out, size_t len) {
    unsigned char raw[64];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    ssize_t got = fd >= 0 ? read(fd, raw, sizeof raw) : -1;
    if (fd >= 0) close(fd);
    static const char AZ[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    if (got != (ssize_t)sizeof raw || len > sizeof raw) return -1;
    for (size_t i = 0; i < len; i++) out[i] = AZ[raw[i] & 63];
    out[len] = 0;
    return 0;
}

static int on_path(const char *program) {
    const char *p = getenv("PATH");
    char full[1024];
    for (; p && *p; p += strcspn(p, ":"), p += *p == ':') {
        snprintf(full, sizeof full, "%.*s/%s", (int)strcspn(p, ":"), p, program);
        if (access(full, X_OK) == 0) return 1;
    }
    return 0;
}

#ifdef __APPLE__
#define OPENER "open"
#else
#define OPENER "xdg-open"
#endif

/* Is this a desktop, and not a remote or bare one? */
static int can_open_browser(void) {
    const char *a = getenv("SSH_CONNECTION"), *b = getenv("SSH_TTY");
    if ((a && *a) || (b && *b)) return 0;
#ifndef __APPLE__
    a = getenv("DISPLAY");
    b = getenv("WAYLAND_DISPLAY");
    if (!(a && *a) && !(b && *b)) return 0;
#endif
    return on_path(OPENER);
}

static int open_browser(const char *url) {
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {                      /* nobody waits for it */
            setsid();
            int null = open("/dev/null", O_RDWR);
            if (null >= 0) { dup2(null, 0); dup2(null, 1); dup2(null, 2); }
            execlp(OPENER, OPENER, url, (char *)NULL);
        }
        _exit(0);
    }
    while (pid > 0 && waitpid(pid, NULL, 0) < 0 && errno == EINTR) { }
    return pid > 0 ? 0 : -1;
}

/* A value of the query of a request, decoded. */
static void query_value(const char *query, const char *key, char *out, size_t n) {
    size_t len = strlen(key), k = 0;
    out[0] = 0;
    for (const char *p = query; p && *p; p += strcspn(p, "&"), p += *p == '&') {
        if (strncmp(p, key, len) || p[len] != '=') continue;
        for (p += len + 1; *p && *p != '&' && k + 1 < n; p++) {
            unsigned x;
            if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2]) && sscanf(p + 1, "%2x", &x) == 1) {
                out[k++] = (char)x;
                p += 2;
            } else out[k++] = *p == '+' ? ' ' : *p;
        }
        out[k] = 0;
        return;
    }
}

static void reply(int fd, const char *status, const char *text) {
    char page[600];
    int n = snprintf(page, sizeof page, "HTTP/1.1 %s\r\ncontent-type: text/plain; charset=utf-8\r\ncontent-length: %zu\r\n"
                     "connection: close\r\n\r\n%s", status, strlen(text), text);
    if (n > 0 && write(fd, page, (size_t)n) < 0) { /* the browser is gone */ }
}

typedef struct { int fd; size_t n; char in[AUTH_SECRET_MAX + 2048]; } Caller;
#define CALLERS 8

/* What a browser asked for. 1: something else; 0: the code; -1: msg says why not. */
static int take_answer(Caller *c, const char *state, char *code, size_t cn, char *msg, size_t n) {
    c->in[strcspn(c->in, "\r\n")] = 0;
    char *path = !strncmp(c->in, "GET ", 4) ? c->in + 4 : c->in + strlen(c->in), *query;
    path[strcspn(path, " ")] = 0;
    query = path + strcspn(path, "?");
    if (*query) *query++ = 0;
    if (strcmp(path, "/auth/callback")) { reply(c->fd, "404 Not Found", "404 page not found"); return 1; }
    char got[80], error[120];
    query_value(query, "state", got, sizeof got);
    query_value(query, "error", error, sizeof error);
    query_value(query, "code", code, cn);
    msg[0] = 0;
    if (strcmp(got, state)) snprintf(msg, n, "state mismatch; start the login again");
    else if (*error) snprintf(msg, n, "sign-in refused: %s", error);
    else if (!*code) snprintf(msg, n, "callback without a code");
    reply(c->fd, *msg ? "400 Bad Request" : "200 OK", *msg ? msg : "Signed in to FDX. You can close this tab.");
    return *msg ? -1 : 0;
}

/* Waits for the browser to come back with a code. 0, or -1 and msg. Browsers
 * open connections that they do not use, so nobody waits for one of them. */
static int wait_for_code(int lfd, const char *state, int64_t end, char *code, size_t cn, char *msg, size_t n) {
    Caller *v = xcalloc(CALLERS, sizeof *v);
    int rc = 1, next = 0;
    for (int i = 0; i < CALLERS; i++) v[i].fd = -1;
    while (rc == 1 && !cancelled && now_ms() < end) {
        struct pollfd p[CALLERS + 1];
        for (int i = 0; i < CALLERS; i++) p[i] = (struct pollfd){ v[i].fd, POLLIN, 0 };
        p[CALLERS] = (struct pollfd){ lfd, POLLIN, 0 };
        if (poll(p, CALLERS + 1, 200) <= 0) continue;
        for (int i = 0; i < CALLERS && rc == 1; i++) {
            Caller *c = &v[i];
            if (c->fd < 0 || !p[i].revents) continue;
            ssize_t r = recv(c->fd, c->in + c->n, sizeof c->in - 1 - c->n, MSG_DONTWAIT);
            if (r < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (r > 0) c->n += (size_t)r;
            c->in[c->n] = 0;
            if (r > 0 && !strstr(c->in, "\r\n\r\n") && c->n < sizeof c->in - 1) continue;
            if (strchr(c->in, '\n')) rc = take_answer(c, state, code, cn, msg, n);
            close(c->fd);
            memset(c, 0, sizeof *c);
            c->fd = -1;
        }
        if (rc != 1 || !p[CALLERS].revents) continue;
        int fd = accept(lfd, NULL, NULL), at = 0;
        if (fd < 0) continue;
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        while (at < CALLERS && v[at].fd >= 0) at++;
        if (at == CALLERS) { at = next; next = (next + 1) % CALLERS; close(v[at].fd); }     /* the oldest goes */
        memset(&v[at], 0, sizeof v[at]);
        v[at].fd = fd;
    }
    if (rc == 1 && cancelled) snprintf(msg, n, "cancelled, nothing was stored");
    else if (rc == 1) snprintf(msg, n, "nobody signed in within %d minutes", CHATGPT_MINUTES);
    for (int i = 0; i < CALLERS; i++) if (v[i].fd >= 0) close(v[i].fd);
    memset(v, 0, CALLERS * sizeof *v);          /* it held the code */
    free(v);
    return rc == 0 ? 0 : -1;
}

static int chatgpt_browser(int64_t end, AuthCredential *c, char *msg, size_t n) {
    char verifier[65], state[25], redirect[80], code[AUTH_SECRET_MAX];
    if (random_text(verifier, 64) != 0 || random_text(state, 24) != 0) {
        snprintf(msg, n, "/dev/urandom cannot be read");
        return -1;
    }
    /* the port is registered with the client; a stand-in takes any */
    int port = strcmp(chatgpt_origin(), CHATGPT_ORIGIN) ? 0 : CHATGPT_PORT, one = 1, fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in at;
    socklen_t len = sizeof at;
    memset(&at, 0, sizeof at);
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    at.sin_port = htons((unsigned short)port);
    if (fd >= 0) { fcntl(fd, F_SETFD, FD_CLOEXEC); setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); }
    if (fd < 0 || bind(fd, (struct sockaddr *)&at, sizeof at) != 0 || listen(fd, 8) != 0 ||
        getsockname(fd, (struct sockaddr *)&at, &len) != 0) {
        snprintf(msg, n, "callback port %d is busy (%s); use the device-code login instead", port, strerror(errno));
        if (fd >= 0) close(fd);
        return -1;
    }
    snprintf(redirect, sizeof redirect, "http://localhost:%d/auth/callback", ntohs(at.sin_port));
    unsigned char sum[32];
    Sha256 sha;
    sha256_init(&sha);
    sha256_update(&sha, verifier, 64);
    sha256_final(&sha, sum);
    char *challenge = base64_encode(sum, sizeof sum);
    for (char *p = challenge; *p; p++) {
        if (*p == '=') { *p = 0; break; }
        *p = *p == '+' ? '-' : *p == '/' ? '_' : *p;
    }
    Sb url;
    sb_init(&url);
    sb_addf(&url, "%s/oauth/authorize?client_id=" CHATGPT_CLIENT "&code_challenge=%s&code_challenge_method=S256"
            "&codex_cli_simplified_flow=true&id_token_add_organizations=true&redirect_uri=", chatgpt_origin(), challenge);
    urlencode(&url, redirect);
    sb_add(&url, "&response_type=code&scope=");
    urlencode(&url, CHATGPT_SCOPE);
    sb_addf(&url, "&state=%s", state);
    free(challenge);
    if (open_browser(url.s) != 0) printf("Could not open a browser. Visit this URL on this machine:\n\n  %s\n\n", url.s);
    else printf("If it did not open, visit:\n\n  %s\n\n", url.s);
    fflush(stdout);
    sb_free(&url);
    int rc = wait_for_code(fd, state, end, code, sizeof code, msg, n);
    close(fd);
    if (!rc) rc = chatgpt_exchange(code, verifier, redirect, c, msg, n);
    memset(code, 0, sizeof code);
    memset(verifier, 0, sizeof verifier);
    return rc;
}

static int chatgpt_device(int64_t end, AuthCredential *c, char *msg, size_t n) {
    int status = 0, wait = 5;
    const char *const ASK[][2] = { { "client_id", CHATGPT_CLIENT } };
    msg[0] = 0;
    JVal *v = post_json("/api/accounts/deviceauth/usercode", ASK, 1, &status, msg, n);
    char *id = xstrdup(j_as_str(j_obj_get(v, "device_auth_id"), "")), *user = xstrdup(j_as_str(j_obj_get(v, "user_code"), ""));
    const JVal *every = j_obj_get(v, "interval");
    long secs = every && every->t == J_STR ? atol(every->str) : j_as_long(every, 0);
    if (secs > 0) wait = secs > 60 ? 60 : (int)secs;
    time_t until = time(NULL) + CHATGPT_MINUTES * 60, given;
    if (iso_parse(j_as_str(j_obj_get(v, "expires_at"), ""), &given) == 0) until = given;
    j_free(v);
    int rc = -1;
    if (status != 200 || !*id || !*user) {
        if (status) snprintf(msg, n, "device code: HTTP %d", status);
    } else {
        printf("To sign in, open this page on any device:\n\n  " CHATGPT_ORIGIN "/codex/device\n\nand enter the code:\n\n  %s\n\n"
               "Waiting for approval… (ctrl+c to cancel)\n", user);
        fflush(stdout);
        for (;;) {
            const char *const POLL[][2] = { { "device_auth_id", id }, { "user_code", user } };
            if (cancelled) { snprintf(msg, n, "cancelled, nothing was stored"); break; }
            if (time(NULL) > until || now_ms() > end) { snprintf(msg, n, "the device code expired; run the login again"); break; }
            v = post_json("/api/accounts/deviceauth/token", POLL, 2, &status, msg, n);
            const char *code = j_as_str(j_obj_get(v, "authorization_code"), ""), *why = error_code(v);
            int over = 1;
            if (cancelled || status == 403 || !strcmp(why, "deviceauth_authorization_pending")) over = 0;
            else if (status == 200 && *code)
                rc = chatgpt_exchange(code, j_as_str(j_obj_get(v, "code_verifier"), ""), CHATGPT_ORIGIN "/deviceauth/callback", c, msg, n);
            else if (status) snprintf(msg, n, "device login: HTTP %d %.80s", status, why);
            j_free(v);
            if (over) break;
            for (int64_t next = now_ms() + wait * 1000; !cancelled && now_ms() < next; ) msleep(100);
        }
    }
    free(id);
    free(user);
    return rc;
}

/* A browser where one can open, else a code for any device. */
static int chatgpt_login(int device, AuthCredential *c, char *msg, size_t n) {
    int64_t end = now_ms() + CHATGPT_MINUTES * 60000;
    struct sigaction sa, before, pipe_before;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_cancel;
    cancelled = 0;
    sigaction(SIGINT, &sa, &before);
    sa.sa_handler = SIG_IGN;                    /* a browser or curl that is gone */
    sigaction(SIGPIPE, &sa, &pipe_before);
    int rc = -1, asked = 0;
    if (!device && can_open_browser()) {
        printf("Opening your browser to sign in to ChatGPT…\n");
        fflush(stdout);
        rc = chatgpt_browser(end, c, msg, n);
        asked = rc == 0 || cancelled || now_ms() >= end;
        if (!asked) printf("Browser sign-in failed (%s); falling back to a device code.\n\n", msg);
    }
    if (!asked) rc = chatgpt_device(end, c, msg, n);
    if (rc && cancelled) snprintf(msg, n, "cancelled, nothing was stored");
    sigaction(SIGINT, &before, NULL);
    sigaction(SIGPIPE, &pipe_before, NULL);
    return rc;
}

/* ---- CLI ---- */

static const char USAGE[] =
    "Usage:\n"
    "  fdx auth                               Show credentials for every provider\n"
    "  fdx auth login codex                   Sign in with your ChatGPT account (OAuth): opens a\n"
    "                                         browser, or prints a device code on a headless machine\n"
    "      --device-auth                      always use the device code\n"
    "      chatgpt                            accepted as a compatibility alias\n"
    "  fdx auth login PROVIDER                Store an API key: asks for it, or reads it from stdin\n"
    "      --key KEY                          the key itself; other users and your shell's history\n"
    "                                         can see it, so prefer the question or stdin\n"
    "  fdx auth logout PROVIDER               Remove a stored credential\n"
    "\n"
    "Credentials are kept in ~/.fdx/auth.json (mode 0600). An API key in the\n"
    "environment (e.g. OPENAI_API_KEY) or in settings.json takes precedence.";

static Config *(*g_load)(void);
void auth_cli_config(Config *(*load)(void)) { g_load = load; }
/* As the settings and the store are now, for the caller to free; NULL without them. */
static Config *config_now(void) { return g_load ? g_load() : NULL; }

/* The name in the store: the sign-in to ChatGPT has its own, any other is the
 * provider's, also for an alias of it. */
static void name_in_store(const Config *c, const char *id, int sign_in, char *out, size_t n) {
    const char *name = stored_name(id, sign_in);
    if (!strcmp(name, "chatgpt") || !strcmp(name, "codex")) snprintf(out, n, "%s", name);
    else provider_canonical(c, name, out, n);
}

static int fail(const char *what) { fprintf(stderr, "fdx: %s\n", what); return 1; }

/* What stands in the way of the store, or why it was not written. */
static int fail_store(void) {
    char why[1200], path[1024] = "";
    if (auth_problem(why, sizeof why)) return fail(why);
    auth_store_path(path, sizeof path);
    snprintf(why, sizeof why, "not saved, nothing was changed: %s cannot be written", path);
    return fail(why);
}

/* A key where a name belongs: it must not be printed, stored as a name or
 * looked up. */
static int is_key(const char *s) {
    static const char *const BEGIN[] = { "sk-", "sk_", "xai-", "gsk_", "aiza", "pplx-", "key-", "hf_", "ghp_", "eyj" };
    while (isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    if (strlen(s) >= 8)
        for (size_t i = 0; i < sizeof BEGIN / sizeof *BEGIN; i++) if (!strncasecmp(s, BEGIN[i], strlen(BEGIN[i]))) return 1;
    return len >= 32 && strcspn(s, "0123456789") < len;
}

static int key_as_name(void) {
    fprintf(stderr, "fdx: that looks like a key, not like the name of a provider. Nothing was stored.\n"
            "Give the name, and paste the key when you are asked: fdx auth login PROVIDER\n");
    return 2;
}

static int bad_name(const char *raw) {
    fprintf(stderr, "fdx: invalid provider id '%.80s' (expected a slug like 'gw' or 'my-gateway')\n", raw);
    return 1;
}

/* auth.json itself cannot be read: why is said. A damaged file of an earlier
 * fdx is only mentioned. */
static int store_stops(void) {
    Store s;
    store_read(&s);
    int stops = s.problem[0] != 0;
    if (stops || s.old_problem[0]) fail(stops ? s.problem : s.old_problem);
    store_free(&s);
    return stops;
}

static int has_endpoints(const char *id) {
    char url[512], token[512];
    return auth_oauth_endpoints(id, url, sizeof url, token, sizeof token) == 0;
}

/* How to use the provider just signed in to: with nothing chosen in the settings
 * it is used already. */
static void login_next(const char *name) {
    Config *c = config_now();
    char from[160], now[FDX_PROVIDER_ID_MAX] = "";
    if (c) provider_canonical(c, c->provider, now, sizeof now);
    if (c && (strcmp(now, name) || !provider_configured(c, name))) {
        char *p = !strcmp(now, name) || c->login == LOGIN_NONE ? provider_problem(c, now) : NULL;
        if (p) printf("%s\n", p);
        else printf("FDX uses %s now. To use %s: fdx config set provider %s\n", now, name, name);
        free(p);
    } else {
        const ProviderDef *d = provider_def(c, name);
        if (c && d && provider_key_required(d) && provider_has_key(c, name, from, sizeof from) && strncmp(from, "auth.json", 9))
            printf("! The key from %s comes first. Remove it there to use the stored one.\n", from);
        printf("Start with: fdx\n");
    }
    free(c);
}

/* With the endpoints the person set in FDX_AUTH_<PROVIDER>_*. */
static int login_by_endpoints(const char *provider) {
    char auth_url[512] = "", token_url[512] = "", name[128], msg[512];
    auth_oauth_endpoints(provider, auth_url, sizeof auth_url, token_url, sizeof token_url);
    env_name(provider, "CLIENT_ID", name, sizeof name);
    const char *client = getenv(name);
    AuthCredential c;
    int rc;
    if (client && *client && auth_url[0] && token_url[0]) {
        env_name(provider, "FLOW", name, sizeof name);
        const char *flow = getenv(name);
        rc = flow && !strcmp(flow, "pkce")
            ? auth_pkce_login(provider, stdout, &c, msg, sizeof msg)
            : auth_device_login(provider, auth_device_start_curl, auth_device_poll_curl, stdout, &c, msg, sizeof msg);
    } else {
        if (auth_url[0]) printf("open this URL to authorize %s:\n  %s\n", provider, auth_url);
        if (!token_url[0]) printf("no token endpoint is configured; paste the resulting token.\n");
        else if (!auth_url[0]) printf("paste the authorization code for %s.\n", provider);
        char code[AUTH_SECRET_MAX];
        int got = auth_prompt_secret("code/token: ", code, sizeof code);
        if (got != 0) return fail(got == -2 ? "cancelled, nothing was stored" : "no code or token given");
        rc = auth_login(provider, code, auth_exchange_curl, &c, msg, sizeof msg);
        memset(code, 0, sizeof code);
    }
    memset(&c, 0, sizeof c);
    if (rc < 0) return fail(msg);
    printf("%s\n", msg);
    return 0;
}

static int login_chatgpt(int device) {
    AuthCredential c;
    char msg[512];
    if (chatgpt_login(device, &c, msg, sizeof msg) != 0) return fail(msg);
    int rc = auth_store(&c) != 0 ? fail_store() : 0;
    if (!rc) {
        printf("✓ Signed in as %s", c.email[0] ? c.email : "your ChatGPT account");
        if (c.plan[0]) printf(" (%s plan)", c.plan);
        printf(".\n");
        login_next("chatgpt");
    }
    memset(&c, 0, sizeof c);
    return rc;
}

/* How many letters to add, drop or change until a is b. */
static int mistakes(const char *a, const char *b) {
    int row[16], n = (int)strlen(b);
    if (strlen(a) > 12 || n > 14) return 99;
    for (int k = 0; k <= n; k++) row[k] = k;
    for (int i = 1; *a; a++, i++) {
        int corner = row[0];
        row[0] = i;
        for (int k = 1; k <= n; k++) {
            int up = row[k], best = corner + (*a != b[k - 1]);
            if (up + 1 < best) best = up + 1;
            if (row[k - 1] + 1 < best) best = row[k - 1] + 1;
            row[k] = best;
            corner = up;
        }
    }
    return row[n];
}

/* set: `auth set`, which never asked for more than a key. */
static int cmd_login(int argc, char **argv, int set) {
    const char *raw = NULL, *key = NULL;
    int device = 0;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-') { if (!raw) raw = a; continue; }
        a += a[1] == '-' ? 2 : 1;
        if (!strcmp(a, "device-auth")) device = 1;
        else if (!strncmp(a, "key=", 4)) key = a + 4;
        else if (!strcmp(a, "key") && i + 1 < argc) key = argv[++i];
        else if (!strcmp(a, "h") || !strcmp(a, "help")) { puts(USAGE); return 0; }
        else if (!strcmp(a, "key")) { fprintf(stderr, "fdx: auth login: --key needs a value\n"); return 2; }
        else if (is_key(a)) return key_as_name();
        else { fprintf(stderr, "fdx: auth login: unknown option --%.*s\n", (int)strcspn(a, "="), a); return 2; }
    }
    if (!raw) { fprintf(stderr, "fdx: auth login PROVIDER  (e.g. codex, anthropic, openai, openrouter)\n"); return 2; }
    char id[AUTH_PROVIDER_MAX];
    if (is_key(raw)) return key_as_name();
    if (auth_provider_normalize(raw, id, sizeof id) != 0) return bad_name(raw);
    if (store_stops()) return 1;                /* before anybody signs in for nothing */
    if (!set && has_endpoints(id)) return login_by_endpoints(id);
    Config *cfg = config_now();
    char name[AUTH_PROVIDER_MAX];
    name_in_store(cfg, id, !set, name, sizeof name);
    /* one that FDX_PROVIDER and FDX_BASE_URL make is in no table */
    int known = provider_def(cfg, name) || (cfg && *cfg->provider_base_url && !strcmp(cfg->provider, name));
    if (!known && !set && cfg) {
        char *why = provider_problem(cfg, name);
        const char *near = NULL;
        const ProviderDef *d;
        for (size_t i = 0; !near && (d = provider_visible(cfg, i)); i++) if (mistakes(name, d->id) <= 2) near = d->id;
        fprintf(stderr, "fdx: %s%s%s\n", why ? why : name, near ? " · Did you mean: fdx auth login " : "", near ? near : "");
        free(why);
        free(cfg);
        return 1;
    }
    free(cfg);
    if (!strcmp(name, "chatgpt")) return login_chatgpt(device);
    if (!known) fprintf(stderr, "fdx: warning: there is no provider '%s' in the settings; storing the credential anyway\n", name);
    AuthCredential c;
    memset(&c, 0, sizeof c);
    copy_field(c.provider, sizeof c.provider, name);
    copy_field(c.kind, sizeof c.kind, "api_key");
    int got = -1;
    if (key && key[strspn(key, " \t\r\n")]) {
        char *own = xstrdup(key);
        trim_secret(own);
        got = strlen(own) < sizeof c.api_key ? 0 : -3;
        if (!got) memcpy(c.api_key, own, strlen(own) + 1);
        memset(own, 0, strlen(own));
        free(own);
    } else {
        char ask[AUTH_PROVIDER_MAX + 32];
        snprintf(ask, sizeof ask, "API key for %s: ", name);
        got = auth_prompt_secret(ask, c.api_key, sizeof c.api_key);
    }
    if (got == -2) return fail("cancelled, nothing was stored");
    if (got == -3) {
        fprintf(stderr, "fdx: the key has more than %d characters; nothing was stored\n", AUTH_SECRET_MAX - 1);
        return 1;
    }
    if (got) {
        fprintf(stderr, "fdx: no key given. Run it again and paste the key: fdx auth login %s\n", name);
        return 2;
    }
    char masked[80], path[1024] = "";
    auth_mask(c.api_key, masked, sizeof masked);
    int rc = auth_store(&c) != 0 ? fail_store() : 0;
    memset(&c, 0, sizeof c);
    if (rc) return rc;
    auth_store_path(path, sizeof path);
    printf("✓ Stored key %s for %s in %s\n", masked, name, path);
    login_next(name);
    return 0;
}

static int cmd_logout(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "fdx: auth logout PROVIDER\n"); return 2; }
    char id[AUTH_PROVIDER_MAX], name[AUTH_PROVIDER_MAX], old[1024], why[1200];
    if (is_key(argv[2])) return key_as_name();
    if (auth_provider_normalize(argv[2], id, sizeof id) != 0) return bad_name(argv[2]);
    Config *c = config_now();
    name_in_store(c, id, 1, name, sizeof name);
    free(c);
    if (strcmp(name, "chatgpt")) snprintf(id, sizeof id, "%s", name);
    int rc = auth_remove(id);
    if (rc == -2) return fail_store();
    printf(rc ? "no stored credential for %s\n" : "logged out of %s\n", name);
    /* the file of an earlier fdx stays as it is, but the person should know */
    JVal *before = NULL;
    if (old_store_path(old, sizeof old) == 0 && read_object(old, &before, why, sizeof why) > 0 &&
        to_new_form(before) == 0 && entry_of(before, id, NULL)) {
        fflush(stdout);
        fprintf(stderr, "An earlier version of fdx kept it in %s, where it still is. This version does not use it from "
                "there; delete that file when no older fdx needs it.\n", old);
    }
    j_free(before);
    return 0;
}

static int cmd_refresh(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "fdx: auth refresh PROVIDER\n"); return 2; }
    char id[AUTH_PROVIDER_MAX], msg[1200];
    if (is_key(argv[2])) return key_as_name();
    if (auth_provider_normalize(argv[2], id, sizeof id) != 0) return bad_name(argv[2]);
    AuthCredential c;
    if (!strcmp(stored_name(id, 1), "chatgpt") && !has_endpoints(id)) {
        char *was = auth_load(id, &c) == 0 ? xstrdup(c.access_token) : NULL, *token = was, *account = NULL;
        memset(&c, 0, sizeof c);
        int rc = auth_chatgpt_token(&token, &account, was != NULL, msg, sizeof msg);
        free(was);
        free(token);
        free(account);
        if (rc) return fail(msg);
        printf("refreshed credential for chatgpt\n");
        return 0;
    }
    int rc = auth_refresh(id, auth_refresh_curl, &c, msg, sizeof msg);
    memset(&c, 0, sizeof c);
    if (rc) return fail(msg);
    printf("%s\n", msg);
    return 0;
}

/* ---- the table ---- */

typedef struct { char mark, *name, *what, *from; } Row;

/* How wide it is: the marks used here take one cell each. */
static int letters(const char *s) {
    int n = 0;
    for (; *s; s++) n += (*s & 0xC0) != 0x80;
    return n;
}

static int by_name(const void *a, const void *b) { return strcmp(((const Row *)a)->name, ((const Row *)b)->name); }

static char *stored_what(const char *name) {
    /* not auth_load(): it gives the sign-in for a key kept as codex */
    JVal *o = auth_section_get("credentials", name);
    char masked[80], *what;
    if (!is_oauth(o)) {
        auth_mask(j_as_str(j_obj_get(o, "key"), ""), masked, sizeof masked);
        what = xstrdupf("key %s", masked);
    } else {
        time_t t;
        const char *email = j_as_str(j_obj_get(o, "email"), ""), *plan = j_as_str(j_obj_get(o, "plan"), "");
        const char *ends = j_as_str(j_obj_get(o, "expires_at"), "");
        int over = *ends && strncmp(ends, "0001-", 5) && iso_parse(ends, &t) == 0 && t < time(NULL);
        what = xstrdupf("%s session%s%s%s%s%s", !strcmp(name, "chatgpt") ? "ChatGPT" : "OAuth", *email ? " · " : "", email,
                        *plan ? " · " : "", plan, over ? " · token expired (refreshes on use)" : "");
    }
    j_free(o);
    return what;
}

static int cmd_status(void) {
    if (store_stops()) return 1;
    char path[1024] = "", masked[80];
    auth_store_path(path, sizeof path);
    char **names = NULL;
    size_t n = 0, rows = 0, many = 0;
    auth_list(&names, &n);
    Config *c = config_now();
    const ProviderDef *d;
    while (provider_visible(c, many)) many++;
    Row *v = xcalloc(n + many + 1, sizeof *v);
    for (size_t i = 0; i < n; i++) v[rows++] = (Row){ ' ', xstrdup(names[i]), stored_what(names[i]), xstrdup(path) };
    size_t stored = rows;
    for (size_t i = 0; i < many; i++) {
        d = provider_visible(c, i);
        int seen = 0;
        for (size_t k = 0; k < rows; k++) seen |= !strcmp(v[k].name, d->id);
        char *key = NULL, *from = NULL;
        for (size_t k = 0; !seen && !key && d->api_key_env && k < d->api_key_env->n; k++)
            if ((key = env_nonempty(d->api_key_env->items[k]->str))) from = xstrdupf("$%s", d->api_key_env->items[k]->str);
        if (!seen && !key && *d->api_key) { key = xstrdup(d->api_key); from = xstrdup("settings.json"); }
        if (key) {
            auth_mask(key, masked, sizeof masked);
            v[rows++] = (Row){ ' ', xstrdup(d->id), xstrdupf("key %s", masked), from };
            memset(key, 0, strlen(key));
            free(key);
        } else if (!seen && *d->api_key_helper)
            v[rows++] = (Row){ ' ', xstrdup(d->id), xstrdup("apiKeyHelper"), xstrdup("settings.json") };
    }
    qsort(v + stored, rows - stored, sizeof *v, by_name);
    int wide = 8, what = 10;
    char now[FDX_PROVIDER_ID_MAX] = "";
    if (c && c->login != LOGIN_NONE) provider_canonical(c, c->provider, now, sizeof now);
    for (size_t i = 0; i < rows; i++) {
        if (*now && !strcmp(v[i].name, now)) v[i].mark = '*';
        if (letters(v[i].name) > wide) wide = letters(v[i].name);
        if (letters(v[i].what) > what) what = letters(v[i].what);
    }
    printf("%*s%-*s  %-*s  SOURCE\n", rows ? 3 : 2, "", wide, "PROVIDER", what, "CREDENTIAL");
    for (size_t i = 0; i < rows; i++) {
        printf("%c  %s%*s  %s%*s  %s\n", v[i].mark, v[i].name, wide - letters(v[i].name), "", v[i].what,
               what - letters(v[i].what), "", v[i].from);
        free(v[i].name);
        free(v[i].what);
        free(v[i].from);
    }
    if (!rows) printf("\nNo credentials yet. Try: fdx auth login codex   or   fdx auth login anthropic\n");
    free(v);
    free(c);
    auth_free_list(names, n);
    return 0;
}

/* No option is ignored: 2 after saying which, 0 after the help, else -1. */
static int refuse_options(int argc, char **argv) {
    for (int i = 2; i < argc; i++) {
        if (argv[i][0] != '-') continue;
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { puts(USAGE); return 0; }
        if (is_key(argv[i] + strspn(argv[i], "-"))) return key_as_name();
        fprintf(stderr, "fdx: auth %s: unknown option %.80s\n", argv[1], argv[i]);
        return 2;
    }
    return -1;
}

int auth_cli(int argc, char **argv) {
    static const char *const KNOWN[] = { "help", "list", "login", "logout", "status" };
    const char *action = argc > 1 ? argv[1] : "status";
    if (!strcmp(action, "help") || !strcmp(action, "--help") || !strcmp(action, "-h")) { puts(USAGE); return 0; }
    if (!strcmp(action, "status") || !strcmp(action, "list")) {
        int rc = refuse_options(argc, argv);
        return rc >= 0 ? rc : cmd_status();
    }
    if (!strcmp(action, "login") || !strcmp(action, "set")) return cmd_login(argc, argv, action[0] == 's');
    if (!strcmp(action, "logout") || !strcmp(action, "remove") || !strcmp(action, "rm")) {
        int rc = refuse_options(argc, argv);
        return rc >= 0 ? rc : cmd_logout(argc, argv);
    }
    if (!strcmp(action, "refresh")) {
        int rc = refuse_options(argc, argv);
        return rc >= 0 ? rc : cmd_refresh(argc, argv);
    }
    if (is_key(action)) return key_as_name();
    const char *near = NULL;
    for (size_t i = 0; i < sizeof KNOWN / sizeof *KNOWN; i++) if (mistakes(action, KNOWN[i]) <= 2) near = KNOWN[i];
    fprintf(stderr, "fdx: auth: unknown subcommand \"%.80s\"", action);
    if (near) fprintf(stderr, " — did you mean \"%s\"?", near);
    fprintf(stderr, "\n\n%s\n", USAGE);
    return 2;
}
