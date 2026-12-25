/* fdx - auth.c: provider credential store and `fdx auth` CLI.
 *
 * Security rules baked in here:
 *   - the store is ~/.fdx/auth/credentials.json, directory 0700, file 0600,
 *     written atomically (mkstemp + fsync + rename) so a crash never leaves a
 *     half-written file;
 *   - a secret is never printed: the prompt echoes a fixed `****`, and every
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
#include "util.h"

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
    snprintf(out, n, "%s/.fdx/auth/credentials.json", home);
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
    *out = timegm(&tm);
    return 0;
}

int auth_credential_expired(const AuthCredential *c) {
    if (!c || !c->expires_at[0]) return 0;
    time_t t;
    if (iso_parse(c->expires_at, &t) != 0) return 0;
    return t <= time(NULL);
}

/* ---- masking ---- */

void auth_mask(const char *secret, char *out, size_t n) {
    if (!out || !n) return;
    if (!secret || !*secret) { snprintf(out, n, "****"); return; }
    size_t len = strlen(secret);
    /* keep a short scheme prefix (sk-, xai-, ...) when it is clearly a prefix */
    size_t pre = 0;
    const char *dash = strchr(secret, '-');
    if (dash && dash != secret && (size_t)(dash - secret) <= 4)
        pre = (size_t)(dash - secret) + 1;
    /* short secrets reveal nothing at all */
    if (len <= pre + 8) { snprintf(out, n, "****"); return; }
    snprintf(out, n, "%.*s****%s", (int)pre, secret, secret + len - 4);
}

/* ---- store ---- */

static JVal *store_load(int *malformed) {
    if (malformed) *malformed = 0;
    char path[1024];
    if (auth_store_path(path, sizeof path) != 0) return NULL;
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(path, &data, &len) != 0) return NULL;   /* absent is fine */
    JVal *root = j_parse(data, len);
    free(data);
    if (!root || root->t != J_OBJ) { j_free(root); if (malformed) *malformed = 1; return NULL; }
    JVal *ver = j_obj_get(root, "version");
    if (ver && j_as_long(ver, 1) != 1) { j_free(root); if (malformed) *malformed = 1; return NULL; }
    JVal *provs = j_obj_get(root, "providers");
    if (provs && provs->t != J_OBJ) { j_free(root); if (malformed) *malformed = 1; return NULL; }
    return root;
}

static JVal *root_providers(JVal *root, int create) {
    JVal *p = j_obj_get(root, "providers");
    if (p && p->t == J_OBJ) return p;
    if (!create) return NULL;
    p = j_obj();
    j_obj_set(root, "providers", p);
    return p;
}

static void copy_field(char *dst, size_t n, const char *src) {
    snprintf(dst, n, "%s", src ? src : "");
}

int auth_load(const char *provider, AuthCredential *out) {
    if (!provider || !*provider || !out) return -1;
    JVal *root = store_load(NULL);
    if (!root) return -1;
    JVal *provs = root_providers(root, 0);
    JVal *o = provs ? j_obj_get(provs, provider) : NULL;
    int rc = -1;
    if (o && o->t == J_OBJ) {
        memset(out, 0, sizeof *out);
        copy_field(out->provider, sizeof out->provider, provider);
        copy_field(out->kind, sizeof out->kind, j_as_str(j_obj_get(o, "kind"), ""));
        copy_field(out->api_key, sizeof out->api_key, j_as_str(j_obj_get(o, "api_key"), ""));
        copy_field(out->access_token, sizeof out->access_token, j_as_str(j_obj_get(o, "access_token"), ""));
        copy_field(out->refresh_token, sizeof out->refresh_token, j_as_str(j_obj_get(o, "refresh_token"), ""));
        copy_field(out->expires_at, sizeof out->expires_at, j_as_str(j_obj_get(o, "expires_at"), ""));
        copy_field(out->updated_at, sizeof out->updated_at, j_as_str(j_obj_get(o, "updated_at"), ""));
        if (!out->kind[0])
            copy_field(out->kind, sizeof out->kind, out->api_key[0] ? "api_key" : "oauth");
        rc = 0;
    }
    j_free(root);
    return rc;
}

static int ensure_parent_dir(const char *path) {
    char dir[1024];
    const char *slash = strrchr(path, '/');
    if (!slash) {
        snprintf(dir, sizeof dir, ".");
    } else {
        size_t l = (size_t)(slash - path);
        if (l == 0) l = 1;
        if (l >= sizeof dir) return -1;
        memcpy(dir, path, l);
        dir[l] = 0;
    }
    int existed = fs_is_dir(dir);
    if (fs_mkdir_p(dir) != 0) return -1;
    if (!existed) {
        if (chmod(dir, 0700) != 0) return -1;
    } else {
        /* repair permissions only on our own default directory, never on an
         * arbitrary parent that $FDX_AUTH_FILE happens to point into */
        char *home = fs_home_dir();
        char want[1024];
        snprintf(want, sizeof want, "%s/.fdx/auth", home ? home : "");
        free(home);
        if (!strcmp(dir, want) && chmod(dir, 0700) != 0) return -1;
    }
    return 0;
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
    if (fsync(fd) != 0 || close(fd) != 0) { unlink(tmp); return -1; }
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

static int store_save(JVal *root) {
    char path[1024];
    if (auth_store_path(path, sizeof path) != 0) return -1;
    char *json = j_dump(root);
    if (!json) return -1;
    int rc = atomic_write(path, json, strlen(json));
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

JVal *auth_section_get(const char *section, const char *key) {
    JVal *root = store_load(NULL), *all = j_obj_get(root, section);
    JVal *v = all && all->t == J_OBJ ? j_obj_take(all, key) : NULL;
    j_free(root);
    return v;
}

int auth_section_set(const char *section, const char *key, const JVal *value) {
    int fd = lock_file("lock", 5000), malformed = 0, rc = 0;
    if (fd < 0) return -1;
    JVal *root = store_load(&malformed);
    if (malformed) { unlock(fd); return -1; }
    if (!root) {
        root = j_obj();
        j_obj_set(root, "version", j_num(1));
    }
    JVal *all = j_obj_get(root, section);
    if (!all || all->t != J_OBJ) {
        all = j_obj();
        j_obj_set(root, section, all);
    }
    JVal *old = j_obj_take(all, key);
    if (value) {
        char *text = j_dump(value);
        j_obj_set(all, key, j_parse(text, strlen(text)));
        free(text);
    }
    if (old || value) rc = store_save(root);
    j_free(old);
    j_free(root);
    unlock(fd);
    return rc;
}

int auth_store(const AuthCredential *cred) {
    if (!cred || !cred->provider[0]) return -1;
    int lock = lock_file("lock", 5000);
    JVal *root = store_load(NULL);
    if (!root) {
        root = j_obj();
        j_obj_set(root, "version", j_num(1));
    }
    if (!j_obj_get(root, "version")) j_obj_set(root, "version", j_num(1));
    JVal *provs = root_providers(root, 1);
    JVal *o = j_obj();
    if (cred->kind[0]) j_obj_set(o, "kind", j_str(cred->kind));
    if (cred->api_key[0]) j_obj_set(o, "api_key", j_str(cred->api_key));
    if (cred->access_token[0]) j_obj_set(o, "access_token", j_str(cred->access_token));
    if (cred->refresh_token[0]) j_obj_set(o, "refresh_token", j_str(cred->refresh_token));
    if (cred->expires_at[0]) j_obj_set(o, "expires_at", j_str(cred->expires_at));
    char now[AUTH_TIME_MAX];
    if (cred->updated_at[0]) copy_field(now, sizeof now, cred->updated_at);
    else iso_now(now, sizeof now);
    if (now[0]) j_obj_set(o, "updated_at", j_str(now));
    j_obj_set(provs, cred->provider, o);
    int rc = store_save(root);
    j_free(root);
    unlock(lock);
    return rc;
}

int auth_remove(const char *provider) {
    if (!provider || !*provider) return -1;
    int lock = lock_file("lock", 5000);
    JVal *root = store_load(NULL);
    if (!root) { unlock(lock); return -1; }
    JVal *provs = root_providers(root, 0);
    JVal *taken = provs ? j_obj_take(provs, provider) : NULL;
    int rc = -1;
    if (taken) {
        j_free(taken);
        rc = store_save(root);
    }
    j_free(root);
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
    JVal *root = store_load(NULL);
    if (!root) return 0;
    JVal *provs = root_providers(root, 0);
    size_t count = provs ? provs->n : 0;
    char **v = count ? xcalloc(count, sizeof *v) : NULL;
    for (size_t i = 0; i < count; i++) v[i] = xstrdup(provs->keys[i]);
    j_free(root);
    if (count > 1) qsort(v, count, sizeof *v, cmp_str);
    *providers = v;
    *n = count;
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

/* What `fdx auth` keeps for it. */
static char *stored_key(const char *provider) {
    char *key = NULL;
    AuthCredential c;
    if (auth_load(provider, &c) != 0) return NULL;
    /* An expired OAuth access token is refreshed before use when a token
     * endpoint and refresh token are available. A failed refresh keeps the
     * stored token so the provider's own 401 is still seen. */
    if (c.access_token[0] && c.refresh_token[0] && auth_credential_expired(&c)) {
        char token_url[512] = "";
        auth_oauth_endpoints(provider, NULL, 0, token_url, sizeof token_url);
        AuthCredential fresh;
        char msg[256];
        if (token_url[0] && auth_refresh(provider, auth_refresh_curl, &fresh, msg, sizeof msg) == 0) {
            key = xstrdup(fresh.access_token[0] ? fresh.access_token : fresh.api_key);
            memset(&fresh, 0, sizeof fresh);
        }
    }
    if (!key && (c.api_key[0] || c.access_token[0])) key = xstrdup(c.api_key[0] ? c.api_key : c.access_token);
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
    if ((key = stored_key(name)))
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
    if ((key = stored_key(name))) snprintf(from, n, "auth.json (fdx auth login)");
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
    if (!out->needs_key && !*send) { }
    else if (d && *d->auth_header && !k.token) add_header(&b, d->auth_header, "", send);
    else {
        int both = k.from_helper && anthropic && !strcmp(name, "anthropic");       /* as Claude Code does */
        if (anthropic && !k.token) add_header(&b, "x-api-key", "", send);
        if (!anthropic || k.token || both) add_header(&b, "authorization", "Bearer ", send);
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

void auth_headers_free(AuthHeaders *h) {
    if (h->lines) memset(h->lines, 0, strlen(h->lines));
    free(h->lines);
    h->lines = NULL;
}

/* ---- secret input ---- */

static int read_line(FILE *in, char *out, size_t n) {
    clearerr(in);   /* a previous EOF must not poison a new input source */
    char *line = NULL;
    size_t cap = 0;
    ssize_t r = getline(&line, &cap, in);
    if (r < 0) { free(line); return -1; }
    while (r > 0 && (line[r - 1] == '\n' || line[r - 1] == '\r')) line[--r] = 0;
    if (r == 0 || (size_t)r >= n) { free(line); return -1; }
    memcpy(out, line, (size_t)r + 1);
    free(line);
    return 0;
}

int auth_prompt_secret(const char *prompt, char *out, size_t n) {
    if (!out || n == 0) return -1;
    out[0] = 0;
    fprintf(stderr, "%s", prompt ? prompt : "secret: ");
    fflush(stderr);
    int tty = isatty(STDIN_FILENO);
    struct termios old, noecho;
    int changed = 0;
    if (tty && tcgetattr(STDIN_FILENO, &old) == 0) {
        noecho = old;
        noecho.c_lflag &= ~(tcflag_t)ECHO;
        if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &noecho) == 0) changed = 1;
    }
    int rc = read_line(stdin, out, n);
    if (changed) tcsetattr(STDIN_FILENO, TCSAFLUSH, &old);
    /* the only thing ever echoed is the placeholder, never the value */
    fprintf(stderr, rc == 0 ? "****\n" : "\n");
    fflush(stderr);
    if (rc != 0) out[0] = 0;
    return rc;
}

/* ---- OAuth-style login ---- */

static void env_name(const char *provider, const char *suffix, char *out, size_t n) {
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
    copy_field(c.access_token, sizeof c.access_token, access);
    if (rt[0]) copy_field(c.refresh_token, sizeof c.refresh_token, rt);
    copy_field(c.expires_at, sizeof c.expires_at, expires);
    iso_now(c.updated_at, sizeof c.updated_at);
    memset(access, 0, sizeof access);
    memset(rt, 0, sizeof rt);
    if (auth_store(&c) != 0) {
        memset(&c, 0, sizeof c);
        snprintf(msg, msgn, "could not write the credential store");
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

/* ---- CLI ---- */

static void auth_usage(FILE *f) {
    fprintf(f,
        "usage: fdx auth <command> [provider]\n"
        "\n"
        "  fdx auth set <provider> [--key KEY]   store an API key\n"
        "                                      (prompted/hidden by default;\n"
        "                                      --key is visible in the process list)\n"
        "  fdx auth login <provider>            OAuth/subscription login or token paste\n"
        "  fdx auth refresh <provider>         refresh a stored OAuth token\n"
        "  fdx auth list | status               show stored credentials (masked)\n"
        "  fdx auth remove <provider>           delete a stored credential\n"
        "\n"
        "The store is ~/.fdx/auth/credentials.json (0600). <provider> is any\n"
        "slug (e.g. anthropic, gw, my-gateway); catalog names are suggestions.\n"
        "Environment variables (e.g. ANTHROPIC_API_KEY, GW_API_KEY) take\n"
        "precedence over stored credentials.\n");
}

static int auth_cmd_set(int argc, char **argv) {
    const char *raw = argc > 2 ? argv[2] : NULL;
    if (!raw) { auth_usage(stderr); return 2; }
    char provider[AUTH_PROVIDER_MAX];
    if (auth_provider_normalize(raw, provider, sizeof provider) != 0) {
        fprintf(stderr, "fdx: invalid provider id '%s' "
                        "(expected a slug like 'gw' or 'my-gateway')\n", raw);
        return 1;
    }
    if (!auth_provider_valid(provider))
        fprintf(stderr, "fdx: warning: provider '%s' is not in the model catalog; "
                        "storing the credential anyway\n", provider);
    const char *key = NULL;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--key") && i + 1 < argc) key = argv[++i];
        else if (!strncmp(argv[i], "--key=", 6)) key = argv[i] + 6;
    }
    char buf[AUTH_SECRET_MAX];
    if (key) {
        fprintf(stderr, "warning: --key is visible in the process list; "
                        "prefer the hidden prompt or piped stdin\n");
    } else {
        if (auth_prompt_secret("API key: ", buf, sizeof buf) != 0) {
            fprintf(stderr, "fdx: no API key given\n");
            return 1;
        }
        key = buf;
    }
    if (!key || !*key) {
        fprintf(stderr, "fdx: no API key given\n");
        memset(buf, 0, sizeof buf);
        return 1;
    }
    AuthCredential c;
    memset(&c, 0, sizeof c);
    copy_field(c.provider, sizeof c.provider, provider);
    copy_field(c.kind, sizeof c.kind, "api_key");
    copy_field(c.api_key, sizeof c.api_key, key);
    memset(buf, 0, sizeof buf);
    if (auth_store(&c) != 0) {
        fprintf(stderr, "fdx: could not write the credential store\n");
        return 1;
    }
    char masked[64];
    auth_mask(c.api_key, masked, sizeof masked);
    printf("stored %s API key %s\n", provider, masked);
    return 0;
}

static int auth_cmd_login(int argc, char **argv) {
    const char *raw = argc > 2 ? argv[2] : NULL;
    if (!raw) { auth_usage(stderr); return 2; }
    char provider[AUTH_PROVIDER_MAX];
    if (auth_provider_normalize(raw, provider, sizeof provider) != 0) {
        fprintf(stderr, "fdx: invalid provider id '%s' "
                        "(expected a slug like 'gw' or 'my-gateway')\n", raw);
        return 1;
    }
    if (!auth_provider_valid(provider))
        fprintf(stderr, "fdx: warning: provider '%s' is not in the model catalog; "
                        "continuing with the free-form id\n", provider);
    char auth_url[512] = "", token_url[512] = "";
    auth_oauth_endpoints(provider, auth_url, sizeof auth_url, token_url, sizeof token_url);
    char cname[128];
    env_name(provider, "CLIENT_ID", cname, sizeof cname);
    const char *client_id = getenv(cname);
    if (client_id && *client_id && auth_url[0] && token_url[0]) {
        AuthCredential c;
        char msg[256];
        char fname[128];
        env_name(provider, "FLOW", fname, sizeof fname);
        const char *flow = getenv(fname);
        int rc = flow && !strcmp(flow, "pkce")
            ? auth_pkce_login(provider, stdout, &c, msg, sizeof msg)
            : auth_device_login(provider, auth_device_start_curl,
                                auth_device_poll_curl, stdout, &c, msg, sizeof msg);
        memset(&c, 0, sizeof c);
        if (rc < 0) { fprintf(stderr, "fdx: %s\n", msg); return 1; }
        printf("%s\n", msg);
        return 0;
    }
    if (auth_url[0]) {
        printf("open this URL to authorize %s:\n  %s\n", provider, auth_url);
        if (!token_url[0])
            printf("no token endpoint is configured; paste the resulting token.\n");
    } else if (token_url[0]) {
        printf("paste the authorization code for %s.\n", provider);
    } else {
        printf("no OAuth endpoint is known for %s; paste an access token instead.\n",
               provider);
    }
    char code[AUTH_SECRET_MAX];
    if (auth_prompt_secret("code/token: ", code, sizeof code) != 0) {
        fprintf(stderr, "fdx: no code or token given\n");
        return 1;
    }
    AuthCredential c;
    char msg[256];
    int rc = auth_login(provider, code, auth_exchange_curl, &c, msg, sizeof msg);
    memset(code, 0, sizeof code);
    if (rc < 0) {
        fprintf(stderr, "fdx: %s\n", msg);
        return 1;
    }
    printf("%s\n", msg);
    return 0;
}

static int auth_cmd_refresh(int argc, char **argv) {
    const char *raw = argc > 2 ? argv[2] : NULL;
    if (!raw) { auth_usage(stderr); return 2; }
    AuthCredential c;
    char msg[256];
    if (auth_refresh(raw, auth_refresh_curl, &c, msg, sizeof msg) != 0) {
        fprintf(stderr, "fdx: %s\n", msg);
        return 1;
    }
    memset(&c, 0, sizeof c);
    printf("%s\n", msg);
    return 0;
}

static int auth_cmd_list(void) {
    char **provs = NULL;
    size_t n = 0;
    auth_list(&provs, &n);
    if (n == 0) {
        printf("no stored credentials\n");
        auth_free_list(provs, n);
        return 0;
    }
    printf("%-14s %-8s %-20s %-22s %s\n",
           "PROVIDER", "KIND", "CREDENTIAL", "EXPIRES", "UPDATED");
    for (size_t i = 0; i < n; i++) {
        AuthCredential c;
        if (auth_load(provs[i], &c) != 0) continue;
        const char *secret = c.api_key[0] ? c.api_key : c.access_token;
        char masked[64];
        auth_mask(secret, masked, sizeof masked);
        char expires[64];
        if (c.expires_at[0])
            snprintf(expires, sizeof expires, "%s%s", c.expires_at,
                     auth_credential_expired(&c) ? " (expired)" : "");
        else
            snprintf(expires, sizeof expires, "-");
        printf("%-14s %-8s %-20s %-22s %s\n", provs[i],
               c.kind[0] ? c.kind : "?", masked, expires, c.updated_at);
        memset(&c, 0, sizeof c);
    }
    auth_free_list(provs, n);
    return 0;
}

static int auth_cmd_remove(int argc, char **argv) {
    const char *raw = argc > 2 ? argv[2] : NULL;
    if (!raw) { auth_usage(stderr); return 2; }
    char provider[AUTH_PROVIDER_MAX];
    if (auth_provider_normalize(raw, provider, sizeof provider) != 0) {
        fprintf(stderr, "fdx: invalid provider id '%s'\n", raw);
        return 1;
    }
    if (auth_remove(provider) == 0)
        printf("removed credential for %s\n", provider);
    else
        printf("no stored credential for %s\n", provider);
    return 0;
}

int auth_cli(int argc, char **argv) {
    const char *action = argc > 1 ? argv[1] : "";
    if (!*action) { auth_usage(stderr); return 2; }
    if (!strcmp(action, "help") || !strcmp(action, "--help") || !strcmp(action, "-h")) {
        auth_usage(stdout);
        return 0;
    }
    if (!strcmp(action, "set")) return auth_cmd_set(argc, argv);
    if (!strcmp(action, "login")) return auth_cmd_login(argc, argv);
    if (!strcmp(action, "refresh")) return auth_cmd_refresh(argc, argv);
    if (!strcmp(action, "list") || !strcmp(action, "status")) return auth_cmd_list();
    if (!strcmp(action, "remove") || !strcmp(action, "rm")) return auth_cmd_remove(argc, argv);
    fprintf(stderr, "fdx: unknown auth command '%s'\n", action);
    auth_usage(stderr);
    return 2;
}
