/* fdx - plugin_store.c: see plugin_store.h. */
#include "plugin_store.h"
#include "agent/tools.h"
#include "agents.h"
#include "config.h"
#include "managed.h"
#include "pluginset.h"
#include "skills.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CATALOG ".claude-plugin/marketplace.json"
#define MAX_JSON (16u << 20)
#define MAX_FILES 50000
#define MAX_BYTES (1024LL * 1024 * 1024)

/* ---- names and files ---- */

/* letters, digits, '.', '_' and '-', beginning with one of the first two */
static int plain_name(const char *s) {
    if (!s || !isalnum((unsigned char)s[0]) || strlen(s) > 100 || strstr(s, "..")) return 0;
    for (; *s; s++) if (!isalnum((unsigned char)*s) && !strchr("._-", *s)) return 0;
    return 1;
}

static int one_of(const char *s, const char *const *list) {
    for (; *list; list++) if (!strcasecmp(s, *list)) return 1;
    return 0;
}

static char *store_path(const char *rel) {
    char *root = plugins_root(), *path = path_join(root, rel);
    free(root);
    return path;
}

static void shown(Sb *out, const char *text) {
    char *seen = utf8_visible(text);
    sb_add(out, seen);
    free(seen);
}

/* NULL: not there. *bad: it is there and is no JSON object. */
static JVal *read_json(const char *path, int *bad) {
    char *data = NULL;
    size_t len = 0;
    struct stat st;
    if (bad) *bad = 0;
    if (stat(path, &st) != 0) return NULL;
    JVal *v = S_ISREG(st.st_mode) && st.st_size <= MAX_JSON && fs_read_file(path, &data, &len) == 0 ? j_parse(data, len) : NULL;
    free(data);
    if (v && v->t == J_OBJ) return v;
    j_free(v);
    if (bad) *bad = 1;
    return NULL;
}

/* takes v over */
static int write_json(const char *path, JVal *v) {
    char *text = j_dump(v), *dir = xstrndup(path, (size_t)(strrchr(path, '/') - path));
    char *tmp = xstrdupf("%s.XXXXXX", path);
    j_free(v);
    int fd = text && fs_mkdir_p(dir) == 0 ? mkstemp(tmp) : -1, ok = 0;
    if (fd >= 0) {
        FILE *f = fdopen(fd, "w");
        ok = f && fprintf(f, "%s\n", text) > 0 && fflush(f) == 0 && fsync(fd) == 0;
        if (f) ok = fclose(f) == 0 && ok;
        else close(fd);
        ok = ok && rename(tmp, path) == 0;
        if (!ok) unlink(tmp);
    }
    free(tmp);
    free(dir);
    free(text);
    return ok ? 0 : -1;
}

/* One command at a time changes the records. */
static int lock_store(void) {
    char *root = plugins_root(), *path = path_join(root, ".lock");
    fs_mkdir_p(root);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX) != 0) { close(fd); fd = -1; }
    free(path);
    free(root);
    return fd;
}

/* Only below the plugins folder of fdx, and never through a link, neither at
 * the end of the path nor on the way. */
static void remove_tree(const char *path) {
    char *root = plugins_root(), *at = path_normalize(path), real_root[PATH_MAX], real_dir[PATH_MAX];
    char *dir = xstrndup(at, strrchr(at, '/') ? (size_t)(strrchr(at, '/') - at) : 0);
    struct stat st;
    int ours = path_is_within(root, at) && strcmp(root, at) && realpath(root, real_root) && realpath(dir, real_dir) &&
               path_is_within(real_root, real_dir) && !strcmp(real_dir + strlen(real_root), dir + strlen(root));
    free(dir);
    if (ours && lstat(at, &st) == 0) {
        if (!S_ISDIR(st.st_mode)) {
            unlink(at);
        } else {
            size_t n = 0;
            char **e = fs_list_dir(at, &n);
            for (size_t i = 0; i < n; i++) {
                size_t len = strlen(e[i]);
                if (e[i][len - 1] == '/') e[i][len - 1] = 0;     /* a link to a folder ends in '/', too */
                char *in = path_join(at, e[i]);
                remove_tree(in);
                free(in);
            }
            if (e) fs_free_list(e, n);
            rmdir(at);
        }
    }
    free(root);
    free(at);
}

typedef struct { int files; long long bytes; const char *inside; } Copy;

static int copy_file(const char *from, const char *to, mode_t mode, Copy *c) {
    int in = open(from, O_RDONLY | O_CLOEXEC), out = in < 0 ? -1 : open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, (mode & 0777) | 0600);
    char buf[65536];
    ssize_t n = -1;
    while (out >= 0 && (n = read(in, buf, sizeof buf)) > 0) {
        c->bytes += n;
        if (c->bytes > MAX_BYTES || write(out, buf, (size_t)n) != n) { n = -1; break; }
    }
    if (in >= 0) close(in);
    if (out >= 0 && close(out) != 0) n = -1;
    return out >= 0 && n == 0 ? 0 : -1;
}

/* A copy without .git. A link is followed when it stays inside the
 * marketplace; one that leads out of it is left out, as documented. */
static int copy_tree(const char *from, const char *to, Copy *c, int depth) {
    size_t n = 0;
    if (depth > 40 || fs_mkdir_p(to) != 0) return -1;
    char **e = fs_list_dir(from, &n);
    int rc = e ? 0 : -1;
    for (size_t i = 0; i < n && rc == 0; i++) {
        size_t len = strlen(e[i]);
        if (e[i][len - 1] == '/') e[i][len - 1] = 0;
        if (!strcmp(e[i], ".git")) continue;
        char *src = path_join(from, e[i]), *dst = path_join(to, e[i]), real[PATH_MAX];
        struct stat st;
        if (lstat(src, &st) == 0 && (!S_ISLNK(st.st_mode) || (realpath(src, real) && path_is_within(c->inside, real) &&
                                                             stat(src, &st) == 0))) {
            if (++c->files > MAX_FILES) rc = -1;
            else if (S_ISDIR(st.st_mode)) rc = copy_tree(src, dst, c, depth + 1);
            else if (S_ISREG(st.st_mode)) rc = copy_file(src, dst, st.st_mode, c);
        }
        free(src);
        free(dst);
    }
    if (e) fs_free_list(e, n);
    return rc;
}

static char *now_iso(void) {
    char buf[40];
    time_t t = time(NULL);
    struct tm tm;
    strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S.000Z", gmtime_r(&t, &tm));
    return xstrdup(buf);
}

/* ---- git ---- */

/* Runs git with these arguments, NULL-terminated. 0 = ok; *text: its output. */
static int git(const char *cwd, char **text, const char *const *args) {
    /* nothing asks at the terminal, no hook runs, no address starts a program */
    const char *argv[40] = { "/usr/bin/env", "GIT_TERMINAL_PROMPT=0", "GCM_INTERACTIVE=never",
                             getenv("GIT_SSH_COMMAND") ? "GIT_OPTIONAL_LOCKS=0" : "GIT_SSH_COMMAND=ssh -o BatchMode=yes",
                             "git", "-c", "core.hooksPath=/dev/null", "-c", "protocol.ext.allow=never" };
    size_t n = 9;
    while (*args && n < 39) argv[n++] = *args++;
    argv[n] = NULL;
    long ms = env_number("CLAUDE_CODE_PLUGIN_GIT_TIMEOUT_MS", 120000);
    ExecSpec x = { .argv = argv, .cwd = cwd ? cwd : "/", .timeout_ms = ms > 0 ? ms : 120000, .keep = 20000 };
    ToolResult r = tool_exec(&x);
    int ok = r.ok;
    if (text) *text = xstrdup(r.out ? r.out : r.err ? r.err : "");
    tr_free(&r);
    return ok ? 0 : -1;
}
#define GIT(cwd, text, ...) git(cwd, text, (const char *const[]){ __VA_ARGS__, NULL })

static int url_ok(const char *url) {
    static const char *const SCHEMES[] = { "https://", "http://", "ssh://", "file://", NULL };
    for (const char *c = url; *c; c++) if ((unsigned char)*c <= ' ' || *c == 0x7f) return 0;
    for (int i = 0; SCHEMES[i]; i++) if (!strncmp(url, SCHEMES[i], strlen(SCHEMES[i]))) return url[strlen(SCHEMES[i])] != '-';
    const char *at = strchr(url, '@'), *colon = strchr(url, ':');       /* git@host:path */
    return at && colon && at < colon && at > url && url[0] != '-' && at[1] != '-' && colon[1] != ':' && !strchr("-", url[0]);
}

static int ref_ok(const char *ref) {
    if (!*ref || *ref == '-' || strlen(ref) > 250) return 0;
    for (const char *c = ref; *c; c++) if (!isalnum((unsigned char)*c) && !strchr("._-/+@", *c)) return 0;
    return !strstr(ref, "..");
}

static int sha_ok(const char *sha) { return strlen(sha) == 40 && strspn(sha, "0123456789abcdef") == 40; }

/* Get a repository to the folder `to`, which is new. */
static int fetch(const char *url, const char *ref, const char *sha, const char *to, Sb *out) {
    char *said = NULL;
    int rc;
    if (!url_ok(url) || (ref && !ref_ok(ref)) || (sha && !sha_ok(sha))) {
        sb_add(out, "Not an address, branch or commit that fdx fetches: ");
        shown(out, !url_ok(url) ? url : ref && !ref_ok(ref) ? ref : sha);
        sb_add(out, "\n");
        return -1;
    }
    if (sha) {
        rc = fs_mkdir_p(to) || GIT(to, &said, "init", "-q");
        if (!rc) {
            free(said);
            rc = GIT(to, &said, "fetch", "-q", "--depth", "1", url, sha);
            if (rc) {                               /* a server that gives no single commits */
                free(said);
                rc = GIT(to, &said, "fetch", "-q", url, ref ? ref : "HEAD");
            }
        }
        if (!rc) { free(said); rc = GIT(to, &said, "checkout", "-q", "--detach", sha); }
    } else if (ref) {
        rc = GIT(NULL, &said, "clone", "-q", "--depth", "1", "--branch", ref, "--", url, to);
    } else {
        rc = GIT(NULL, &said, "clone", "-q", "--depth", "1", "--", url, to);
    }
    if (rc) {
        sb_add(out, "git could not fetch ");
        shown(out, url);
        sb_add(out, ":\n");
        shown(out, said ? said : "");
        if (out->len && out->s[out->len - 1] != '\n') sb_add(out, "\n");
    }
    free(said);
    return rc ? -1 : 0;
}

/* the commit of a folder that is itself a clone, 12 letters, or NULL */
static char *commit_of(const char *dir) {
    char *git_dir = path_join(dir, ".git"), *said = NULL;
    int rc = fs_exists(git_dir) ? GIT(dir, &said, "rev-parse", "HEAD") : -1;
    free(git_dir);
    char *sha = !rc && said && strlen(said) >= 40 ? xstrndup(said, 12) : NULL;
    free(said);
    return sha;
}

/* ---- settings ---- */

static char *settings_path(const char *scope, const char *project) {
    if (!strcmp(scope, "user")) {
        char *home = fs_home_dir(), *path = path_join(home, ".config/fdx/settings.json");
        free(home);
        return path;
    }
    return path_join(project, !strcmp(scope, "local") ? ".fdx/settings.local.json" : ".fdx/settings.json");
}

static const char *const SCOPES[] = { "local", "project", "user" };    /* the nearest first */

/* list[key] = v, or without v: away. A file that cannot be read stays as it is. */
static int settings_set(const char *scope, const char *project, const char *list, const char *key, JVal *v, Sb *out) {
    char *path = settings_path(scope, project);
    int bad, rc = 0;
    JVal *root = read_json(path, &bad);
    if (bad) {
        sb_addf(out, "%s is not valid JSON; it was not changed\n", path);
        j_free(v);
        free(path);
        return -1;
    }
    if (!root) root = j_obj();
    JVal *all = j_obj_get(root, list);
    if (v) {
        if (!all || all->t != J_OBJ) j_obj_set(root, list, all = j_obj());
        j_obj_set(all, key, v);
    } else {
        j_free(j_obj_take(all, key));
    }
    if (write_json(path, root) != 0) {
        sb_addf(out, "%s could not be written: %s\n", path, strerror(errno));
        rc = -1;
    }
    free(path);
    return rc;
}

/* what one scope says, a copy or NULL */
static JVal *settings_get(const char *scope, const char *project, const char *list, const char *key) {
    char *path = settings_path(scope, project);
    JVal *root = read_json(path, NULL), *v = j_obj_take(j_obj_get(root, list), key);
    j_free(root);
    free(path);
    return v;
}

static int scope_ok(const char *scope, Sb *out) {
    for (int i = 0; i < 3; i++) if (!strcmp(scope, SCOPES[i])) return 1;
    sb_addf(out, "Invalid scope: %s. Use user, project or local\n", scope);
    return 0;
}

/* ---- marketplaces ---- */

JVal *store_markets(void) {
    char *path = store_path("known_marketplaces.json");
    JVal *v = read_json(path, NULL);
    free(path);
    return v ? v : j_obj();
}

static int markets_store(JVal *v) {
    char *path = store_path("known_marketplaces.json");
    int rc = write_json(path, v);
    free(path);
    return rc;
}

static const char *text(const JVal *o, const char *key) { return j_as_str(j_obj_get(o, key), ""); }

/* The object of a source as one types it, or NULL with a reason. */
static JVal *parse_source(const char *typed, Sb *out) {
    JVal *s = j_obj();
    if (strchr("./~", typed[0]) && typed[0]) {
        char *home = fs_home_dir(), *path = typed[0] == '~' && (typed[1] == '/' || !typed[1]) ? xstrdupf("%s%s", home, typed + 1)
                                                                                              : xstrdup(typed);
        char real[PATH_MAX];
        free(home);
        int there = realpath(path, real) != NULL;
        free(path);
        if (!there) {
            sb_addf(out, "Path does not exist: %s\n", typed);
            j_free(s);
            return NULL;
        }
        int dir = fs_is_dir(real);
        if (!dir && !str_ends_with(real, ".json")) goto invalid;
        j_obj_set(s, "source", j_str(dir ? "directory" : "file"));
        j_obj_set(s, "path", j_str(real));
        return s;
    }
    const char *hash = strrchr(typed, '#');
    size_t n = hash ? (size_t)(hash - typed) : strlen(typed);
    int web = !strncmp(typed, "https://", 8) || !strncmp(typed, "http://", 7);
    const char *at = strchr(typed, '@');
    if (web || (at && strchr(at, ':'))) {
        char *url = xstrndup(typed, n);
        const char *host = web ? strstr(url, "://") + 3 : NULL;
        int forge = host && (!strncmp(host, "github.com/", 11) || !strncmp(host, "gitlab.com/", 11));
        while (web && *url && url[strlen(url) - 1] == '/') url[strlen(url) - 1] = 0;
        int is_git = !web || str_ends_with(url, ".git") || strstr(url, "/_git/");
        if (web && !is_git && !forge) {
            sb_addf(out, "fdx adds marketplaces from git and from folders, not from a single web address. For a "
                         "repository append .git: %s.git\n", url);
            free(url);
            j_free(s);
            return NULL;
        }
        char *full = is_git ? xstrdup(url) : xstrdupf("%s.git", url);
        j_obj_set(s, "source", j_str("git"));
        j_obj_set(s, "url", j_str(full));
        free(full);
        free(url);
        if (hash) j_obj_set(s, "ref", j_str(hash + 1));
        return s;
    }
    if (!hash && at) { hash = at; n = (size_t)(at - typed); }
    char *repo = xstrndup(typed, n), *slash = strchr(repo, '/');
    int ok = slash && slash > repo && slash[1] && !strchr(slash + 1, '/') && repo[0] != '-' && repo[0] != '.' &&
             strspn(repo, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-/") == strlen(repo) &&
             !memchr(repo, '.', (size_t)(slash - repo));       /* gitlab.example.com/x is a host */
    if (ok) {
        j_obj_set(s, "source", j_str("github"));
        j_obj_set(s, "repo", j_str(repo));
        if (hash) j_obj_set(s, "ref", j_str(hash + 1));
    }
    free(repo);
    if (ok) return s;
invalid:
    sb_add(out, "Invalid marketplace source format. Try: owner/repo, https://..., or ./path\n");
    j_free(s);
    return NULL;
}

/* 1 after a word about it when the organization lets nothing come from there. */
static int org_refuses(const char *market, const JVal *source, Sb *out) {
    char *why = managed_market_refused(managed_settings(0), market, source);
    if (why) sb_addf(out, "%s\n", why);
    free(why);
    return why != NULL;
}

/* The address git gets, malloc'd, or NULL: nothing to fetch. */
static char *source_url(const JVal *s) {
    const char *kind = text(s, "source");
    if (!strcmp(kind, "github")) return xstrdupf("https://github.com/%s.git", text(s, "repo"));
    return !strcmp(kind, "git") ? xstrdup(text(s, "url")) : NULL;
}

/* Does the name belong to somebody else? */
static const char *name_refused(const char *name, const JVal *source) {
    static const char *const THEIRS[] = {
        "claude-code-marketplace", "claude-code-plugins", "claude-plugins-official", "anthropic-marketplace",
        "anthropic-plugins", "agent-skills", "anthropic-agent-skills", "life-sciences", "knowledge-work-plugins",
        "claude-for-legal", "claude-for-financial-services", "financial-services-plugins", "first-party-plugins",
        "claude-tag-plugins", "claude-community", "claude-plugins-community", "healthcare",
        "anthropic-plugin-directory", "claude-plugin-directory", NULL };
    static const char *const RESERVED[] = { "inline", "builtin", "skills-dir", "synced", "claude-plugin-test", NULL };
    if (!plain_name(name)) return "is not a name for a marketplace";
    if (one_of(name, RESERVED) || !strncasecmp(name, "claudeai-", 9)) return "is a reserved name";
    char *plain = xstrdup(name), *url = source_url(source);
    for (char *c = plain; *c; c++) if (*c == '.') *c = '-';
    int from_them = url && (!strncmp(url, "https://github.com/anthropics/", 30) || !strncmp(url, "git@github.com:anthropics/", 26));
    int brand = str_contains_ci(plain, "claude") || str_contains_ci(plain, "anthropic");
    const char *why = NULL;
    if (one_of(plain, THEIRS)) why = from_them && !strcmp(plain, name) ? NULL : "is reserved for the marketplaces of Anthropic";
    else if (brand && !from_them && (str_contains_ci(plain, "official") || str_starts_ci(plain, "claude-plugins") ||
                                     str_starts_ci(plain, "anthropic-plugins"))) why = "looks like a marketplace of Anthropic";
    free(plain);
    free(url);
    return why;
}

/* the folder that relative sources begin at, malloc'd */
static char *market_root(const JVal *record) {
    const char *at = text(record, "installLocation"), *kind = text(j_obj_get(record, "source"), "source");
    if (strcmp(kind, "file")) return xstrdup(at);
    /* <root>/.claude-plugin/marketplace.json */
    char *dir = xstrndup(at, (size_t)(strrchr(at, '/') ? strrchr(at, '/') - at : 0));
    if (str_ends_with(dir, "/.claude-plugin")) *strrchr(dir, '/') = 0;
    return dir;
}

static JVal *catalog_at(const char *at, Sb *why) {
    char *file = fs_is_dir(at) ? path_join(at, CATALOG) : xstrdup(at);
    int bad;
    JVal *v = read_json(file, &bad);
    if (!v) {
        sb_addf(why, bad ? "Not a valid marketplace file: %s\n" : "Marketplace file not found at %s\n", file);
    } else if (!plain_name(text(v, "name")) || !j_obj_get(v, "plugins") || j_obj_get(v, "plugins")->t != J_ARR) {
        sb_addf(why, "Not a valid marketplace file (it needs \"name\" and \"plugins\"): %s\n", file);
        j_free(v);
        v = NULL;
    }
    free(file);
    return v;
}

JVal *store_catalog(const char *name, Sb *why) {
    JVal *all = store_markets(), *record = j_obj_get(all, name), *v = NULL;
    if (record) v = catalog_at(text(record, "installLocation"), why);
    else sb_addf(why, "Marketplace \"%s\" not found. Add it: fdx plugin marketplace add <source>\n", name);
    if (v && strcmp(text(v, "name"), name)) {
        sb_addf(why, "The marketplace file of \"%s\" now has the name \"%s\"; remove it and add it again\n", name, text(v, "name"));
        j_free(v);
        v = NULL;
    }
    j_free(all);
    return v;
}

/* Fetch a source to a new folder below the store; NULL with a reason. */
static char *fetch_market(const JVal *source, Sb *out) {
    char *url = source_url(source), *made = store_path("marketplaces/.new-XXXXXX"), *dir = store_path("marketplaces");
    const char *ref = text(source, "ref");
    int ok = fs_mkdir_p(dir) == 0 && mkdtemp(made) != NULL;
    free(dir);
    if (ok) {
        char *in = path_join(made, "clone");
        ok = fetch(url, *ref ? ref : NULL, NULL, in, out) == 0;
        free(in);
        if (!ok) remove_tree(made);
    } else {
        sb_addf(out, "%s could not be made: %s\n", made, strerror(errno));
    }
    free(url);
    if (ok) return made;
    free(made);
    return NULL;
}

/* The new clone takes the place of the old one. */
static int put_market(const char *made, const char *name, char **at) {
    char *rel = xstrdupf("marketplaces/%s", name), *in = path_join(made, "clone");
    *at = store_path(rel);
    remove_tree(*at);
    int rc = rename(in, *at);
    remove_tree(made);
    free(in);
    free(rel);
    return rc;
}

static JVal *market_record(const JVal *source, const char *at) {
    char *when = now_iso(), *dump = j_dump(source);
    JVal *r = j_obj();
    j_obj_set(r, "source", j_parse(dump, strlen(dump)));
    j_obj_set(r, "installLocation", j_str(at));
    j_obj_set(r, "lastUpdated", j_str(when));
    free(dump);
    free(when);
    return r;
}

static int same_json(const JVal *a, const JVal *b) {
    char *x = a ? j_dump(a) : NULL, *y = b ? j_dump(b) : NULL;
    int same = x && y && !strcmp(x, y);
    free(x);
    free(y);
    return same;
}

int store_market_add(const char *typed, const char *scope, const char *project, Sb *out) {
    if (!scope) scope = "user";
    if (!scope_ok(scope, out)) return 1;
    JVal *source = parse_source(typed, out);
    if (!source) return 1;
    if (org_refuses(typed, source, out)) {           /* before anything is fetched or read */
        j_free(source);
        return 1;
    }
    int lock = lock_store(), rc = 1;
    char *url = source_url(source), *made = url ? fetch_market(source, out) : NULL, *at = NULL;
    if (url && !made) goto out;
    at = made ? path_join(made, "clone") : xstrdup(text(source, "path"));
    JVal *catalog = catalog_at(at, out);
    if (!catalog) goto out;
    char *name = xstrdup(text(catalog, "name"));
    j_free(catalog);
    JVal *all = store_markets(), *old = j_obj_get(all, name);
    const char *why = name_refused(name, source);
    if (why) {
        sb_addf(out, "Cannot add marketplace \"%s\": the name %s\n", name, why);
    } else if (old && !same_json(j_obj_get(old, "source"), source)) {
        sb_addf(out, "Marketplace \"%s\" is there already, from another source. Remove it first: "
                     "fdx plugin marketplace remove %s\n", name, name);
    } else {
        if (made) {
            free(at);
            rc = put_market(made, name, &at) != 0;
            if (rc) sb_addf(out, "%s could not be written: %s\n", at, strerror(errno));
        } else {
            rc = 0;
        }
        if (!rc) {
            JVal *declared = j_obj();
            char *dump = j_dump(source);
            j_obj_set(declared, "source", j_parse(dump, strlen(dump)));
            free(dump);
            j_obj_set(all, name, market_record(source, at));
            JVal *now = all;
            all = NULL;
            rc = markets_store(now) || settings_set(scope, project, "extraKnownMarketplaces", name, declared, out);
        }
        if (!rc && old) sb_addf(out, "Marketplace '%s' already on disk — declared in %s settings\n", name, scope);
        else if (!rc) sb_addf(out, "Successfully added marketplace: %s (declared in %s settings)\n", name, scope);
    }
    j_free(all);
    free(name);
out:
    if (made) remove_tree(made);
    free(made);
    free(url);
    free(at);
    j_free(source);
    if (lock >= 0) close(lock);
    return rc ? 1 : 0;
}

static int update_one(JVal *all, const char *name, Sb *out) {
    JVal *record = j_obj_get(all, name), *source = j_obj_get(record, "source");
    char *url = source_url(source), *made = NULL, *at = NULL;
    int rc = 0;
    if (org_refuses(name, source, out)) {
        rc = -1;
    } else if (url) {
        made = fetch_market(source, out);
        at = made ? path_join(made, "clone") : NULL;
        JVal *catalog = at ? catalog_at(at, out) : NULL;
        if (catalog && strcmp(text(catalog, "name"), name)) {
            sb_addf(out, "The marketplace now calls itself \"%s\"; \"%s\" stays as it was\n", text(catalog, "name"), name);
            j_free(catalog);
            catalog = NULL;
        }
        rc = catalog ? 0 : -1;
        j_free(catalog);
        free(at);
        at = NULL;
        if (!rc) rc = put_market(made, name, &at);
        else if (made) remove_tree(made);
        if (!rc) j_obj_set(all, name, market_record(source, at));
    }
    free(url);
    free(made);
    free(at);
    return rc;
}

int store_market_update(const char *name, Sb *out) {
    int lock = lock_store(), n = 0, bad = 0;
    JVal *all = store_markets();
    if (name && !j_obj_get(all, name)) {
        sb_addf(out, "Marketplace \"%s\" not found\n", name);
        bad = 1;
    }
    for (size_t i = 0; i < all->n; i++) {
        if (name && strcmp(all->keys[i], name)) continue;
        char *one = xstrdup(all->keys[i]);
        if (update_one(all, one, out) != 0) {
            sb_addf(out, "Failed to update marketplace: %s\n", one);
            bad = 1;
        } else {
            n++;
        }
        free(one);
    }
    if (markets_store(all) != 0) bad = 1;
    if (name && !bad) sb_addf(out, "Successfully updated marketplace: %s\n", name);
    else if (!name) sb_addf(out, "Successfully updated %d marketplace%s\n", n, n == 1 ? "" : "s");
    if (lock >= 0) close(lock);
    return bad;
}

/* ---- installed plugins ---- */

static JVal *installed_load(Sb *out) {
    char *path = store_path("installed_plugins.json");
    int bad;
    JVal *root = read_json(path, &bad);
    if (bad) {
        sb_addf(out, "%s cannot be read; mend or remove it\n", path);
        free(path);
        return NULL;
    }
    free(path);
    if (!root) {
        root = j_obj();
        j_obj_set(root, "version", j_num(2));
    }
    JVal *all = j_obj_get(root, "plugins");
    if (!all || all->t != J_OBJ) j_obj_set(root, "plugins", j_obj());
    return root;
}

static int installed_store(JVal *root) {
    char *path = store_path("installed_plugins.json");
    int rc = write_json(path, root);
    free(path);
    return rc;
}

/* the record of one scope; *at its place in the list */
static JVal *record_of(const JVal *root, const char *id, const char *scope, const char *project, size_t *at) {
    const JVal *list = j_obj_get(j_obj_get(root, "plugins"), id);
    for (size_t i = 0; i < j_arr_len(list); i++) {
        JVal *r = j_arr_get(list, i);
        if (strcmp(text(r, "scope"), scope) || (strcmp(scope, "user") && strcmp(text(r, "projectPath"), project))) continue;
        if (at) *at = i;
        return r;
    }
    return NULL;
}

static void record_drop(JVal *root, const char *id, size_t at) {
    JVal *all = j_obj_get(root, "plugins"), *list = j_obj_get(all, id);
    j_free(list->items[at]);
    memmove(list->items + at, list->items + at + 1, (--list->n - at) * sizeof *list->items);
    if (!list->n) j_free(j_obj_take(all, id));
}

/* Does any record use this folder? */
static int folder_used(const JVal *root, const char *folder) {
    const JVal *all = j_obj_get(root, "plugins");
    for (size_t i = 0; i < all->n; i++)
        for (size_t k = 0; k < j_arr_len(all->items[i]); k++)
            if (!strcmp(text(j_arr_get(all->items[i], k), "installPath"), folder)) return 1;
    return 0;
}

static const JVal *entry_of(const JVal *catalog, const char *name) {
    const JVal *all = j_obj_get(catalog, "plugins");
    for (size_t i = 0; i < j_arr_len(all); i++) {
        const JVal *e = j_arr_get(all, i);
        if (e->t == J_OBJ && !strcmp(text(e, "name"), name)) return e;
    }
    return NULL;
}

static char *entry_folder(const JVal *record, const JVal *catalog, const JVal *entry) {
    const JVal *source = j_obj_get(entry, "source");
    if (!source || source->t != J_STR) return NULL;
    const char *rel = source->str, *base = text(j_obj_get(catalog, "metadata"), "pluginRoot");
    char *root = market_root(record), *joined = NULL, *out = NULL, real[PATH_MAX], real_root[PATH_MAX];
    if (!strcmp(rel, ".") || !strncmp(rel, "./", 2)) joined = path_join(root, rel);
    else if (*base && !strchr(rel, '/')) joined = xstrdupf("%s/%s/%s", root, base, rel);
    if (joined && !strchr(rel, '\\') && !strstr(rel, "..") && !strstr(base, "..") && realpath(joined, real) &&
        realpath(root, real_root) && path_is_within(real_root, real) && fs_is_dir(real)) out = xstrdup(real);
    free(joined);
    free(root);
    return out;
}

/* What was found for "NAME[@MARKETPLACE]". */
typedef struct { char *name, *market, *id; JVal *markets, *catalog; const JVal *entry; } Found;

static void found_free(Found *f) {
    free(f->name);
    free(f->market);
    free(f->id);
    j_free(f->markets);
    j_free(f->catalog);
    memset(f, 0, sizeof *f);
}

static int find_entry(Found *f, const char *spec, Sb *out) {
    const char *at = strrchr(spec, '@');
    memset(f, 0, sizeof *f);
    f->name = at ? xstrndup(spec, (size_t)(at - spec)) : xstrdup(spec);
    f->markets = store_markets();
    if (!plain_name(f->name) || (at && !plain_name(at + 1))) {
        sb_add(out, "Not the name of a plugin: ");
        shown(out, spec);
        sb_add(out, "\n");
        return -1;
    }
    for (size_t i = 0; i < f->markets->n; i++) {
        const char *market = f->markets->keys[i];
        if (at && strcmp(market, at + 1)) continue;
        Sb why;
        sb_init(&why);
        JVal *catalog = store_catalog(market, &why);
        const JVal *e = catalog ? entry_of(catalog, f->name) : NULL;
        if (at && !catalog) sb_add(out, why.s ? why.s : "");
        sb_free(&why);
        if (at && !catalog) return -1;
        if (e && f->entry) {
            sb_addf(out, "\"%s\" is in more than one marketplace; name it: %s@%s or %s@%s\n", f->name, f->name, f->market,
                    f->name, market);
            j_free(catalog);
            return -1;
        }
        if (!e) { j_free(catalog); continue; }
        f->catalog = catalog;
        f->entry = e;
        f->market = xstrdup(market);
    }
    if (f->entry) {
        if (org_refuses(f->market, j_obj_get(j_obj_get(f->markets, f->market), "source"), out)) return -1;
        f->id = xstrdupf("%s@%s", f->name, f->market);
        if (managed_plugin(managed_settings(0), f->id) == 0) {
            sb_addf(out, "Plugin \"%s\" is turned off by the managed settings of this machine\n", f->id);
            return -1;
        }
        return 0;
    }
    if (at && !j_obj_get(f->markets, at + 1))
        sb_addf(out, "Marketplace \"%s\" not found. Add it: fdx plugin marketplace add <source>\n", at + 1);
    else if (at) sb_addf(out, "Plugin \"%s\" not found in marketplace \"%s\"\n", f->name, at + 1);
    else sb_addf(out, "Plugin \"%s\" not found in any marketplace\n", f->name);
    return -1;
}

/* The files of an entry in a folder: *dir, below *made when they were fetched. */
static int entry_files(const Found *f, char **made, char **dir, char **commit, Sb *out) {
    const JVal *source = j_obj_get(f->entry, "source"), *record = j_obj_get(f->markets, f->market);
    const char *kind = text(source, "source");
    *made = *dir = *commit = NULL;
    if (source && source->t == J_STR) {
        *dir = entry_folder(record, f->catalog, f->entry);
        if (!*dir) {
            sb_add(out, "The marketplace names a folder that is not in it: ");
            shown(out, source->str);
            sb_add(out, "\n");
            return -1;
        }
        *commit = commit_of(text(record, "installLocation"));
        return 0;
    }
    int hub = !strcmp(kind, "github"), sub = !strcmp(kind, "git-subdir");
    if (!hub && !sub && strcmp(kind, "url")) {
        sb_add(out, "fdx installs plugins from git repositories and folders. This one has the source: ");
        shown(out, *kind ? kind : "?");
        sb_add(out, "\n");
        return -1;
    }
    const char *where = text(source, hub ? "repo" : "url"), *ref = text(source, "ref"), *sha = text(source, "sha");
    int brief = hub || (sub && !strstr(where, "://") && !strchr(where, ':'));     /* owner/repo */
    char *url = brief ? xstrdupf("https://github.com/%s.git", where) : xstrdup(where);
    char *cache = store_path("cache");
    *made = store_path("cache/.new-XXXXXX");
    int ok = fs_mkdir_p(cache) == 0 && mkdtemp(*made) != NULL;
    free(cache);
    if (ok) {
        *dir = path_join(*made, "clone");
        ok = fetch(url, *ref ? ref : NULL, *sha ? sha : NULL, *dir, out) == 0;
    }
    free(url);
    if (!ok) return -1;
    *commit = commit_of(*dir);
    if (sub) {
        const char *path = text(source, "path");
        char *in = path_join(*dir, path), real[PATH_MAX], top[PATH_MAX];
        ok = *path && *path != '/' && realpath(in, real) && realpath(*dir, top) && path_is_within(top, real) && fs_is_dir(real);
        free(in);
        if (!ok) {
            sb_add(out, "The repository has no folder ");
            shown(out, path);
            sb_add(out, "\n");
            return -1;
        }
        free(*dir);
        *dir = xstrdup(real);
    }
    return 0;
}

/* a version as the name of a folder */
static char *version_folder(const char *version) {
    char *v = xstrndup(version, strnlen(version, 80));
    for (char *c = v; *c; c++) if (!isalnum((unsigned char)*c) && !strchr("._-+", *c)) *c = '-';
    if (!plain_name(v)) for (char *c = v; *c == '.' || *c == '-' || *c == '+'; c++) *c = '_';
    if (!*v || strstr(v, "..")) { free(v); v = xstrdup("unknown"); }
    return v;
}

static void brings(const Plugin *p, Sb *out) {
    size_t start = out->len;
    sb_add(out, "These run with your rights:\n");
    size_t before = out->len;
    for (size_t i = 0; i < p->hooks->n; i++)
        for (size_t k = 0; k < p->hooks->items[i]->n; k++) {
            const JVal *groups = p->hooks->items[i]->items[k];
            for (size_t g = 0; g < j_arr_len(groups); g++) {
                const JVal *list = j_obj_get(j_arr_get(groups, g), "hooks");
                for (size_t h = 0; h < j_arr_len(list); h++) {
                    const JVal *one = j_arr_get(list, h);
                    const char *what = *text(one, "command") ? text(one, "command") : *text(one, "url") ? text(one, "url") : text(one, "type");
                    sb_add(out, "  hook ");
                    shown(out, p->hooks->items[i]->keys[k]);
                    sb_add(out, ": ");
                    shown(out, what);
                    sb_add(out, "\n");
                }
            }
        }
    for (size_t i = 0; i < p->servers->n; i++) {
        const JVal *v = p->servers->items[i], *args = j_obj_get(v, "args");
        sb_add(out, "  MCP server ");
        shown(out, p->servers->keys[i]);
        sb_add(out, ": ");
        shown(out, *text(v, "command") ? text(v, "command") : text(v, "url"));
        for (size_t k = 0; k < j_arr_len(args); k++) {
            sb_add(out, " ");
            shown(out, j_as_str(j_arr_get(args, k), ""));
        }
        sb_add(out, "\n");
    }
    size_t n = 0;
    char **bin = p->bin ? fs_list_dir(p->bin, &n) : NULL;
    for (size_t i = 0; i < n; i++) {
        sb_add(out, i ? ", " : "  programs in bin/: ");
        shown(out, bin[i]);
    }
    if (n) sb_add(out, "\n");
    if (bin) fs_free_list(bin, n);
    if (out->len == before) {
        out->s[out->len = start] = 0;
        sb_add(out, "It brings no hooks, MCP servers or programs.\n");
    }
    if (p->unsupported.len) sb_addf(out, "Without effect in fdx: %s\n", p->unsupported.s);
}

char *store_describe(const char *market, const JVal *entry) {
    Sb out;
    sb_init(&out);
    JVal *all = store_markets(), *catalog = store_catalog(market, &out);
    char *dir = catalog ? entry_folder(j_obj_get(all, market), catalog, entry) : NULL;
    if (dir) {
        PluginEntry e;
        memset(&e, 0, sizeof e);
        if (plugin_read(&e.p, dir, text(entry, "name"), entry) != 0) {
            sb_addf(&out, "It cannot be loaded:\n%s", e.p.errors.s ? e.p.errors.s : "");
        } else {
            SkillSet skills;
            AgentSet agents;
            skills_init(&skills);
            skills_of_plugin(&skills, &e);
            agents_of_plugin(&agents, &e);
            for (size_t i = 0; i < skills.n; i++) sb_addf(&out, "%s/%s", i ? ", " : "Skills: ", skills.v[i].name);
            if (skills.n) sb_add(&out, "\n");
            for (size_t i = 0; i < agents.n; i++) sb_addf(&out, "%s%s", i ? ", " : "Agents: ", agents.v[i].name);
            if (agents.n) sb_add(&out, "\n");
            skills_free(&skills);
            agents_free(&agents);
            brings(&e.p, &out);
        }
        plugin_free(&e.p);
    } else if (catalog) {
        const JVal *source = j_obj_get(entry, "source");
        const char *where = text(source, "repo");
        if (!*where) where = text(source, "url");
        sb_add(&out, "Its files come from ");
        shown(&out, *where ? where : "elsewhere");
        sb_add(&out, " at the install; what it runs is listed then.");
    }
    while (out.len && out.s[out.len - 1] == '\n') out.s[--out.len] = 0;
    free(dir);
    j_free(catalog);
    j_free(all);
    return out.s ? out.s : xstrdup("");
}

/* Puts the current files of an entry in place. *path and *version: malloc'd. */
static int place(const Found *f, char **path, char **version, Sb *what, Sb *out) {
    const JVal *record = j_obj_get(f->markets, f->market);
    const char *kind = text(j_obj_get(record, "source"), "source");
    char *made, *dir, *commit;
    int rc = entry_files(f, &made, &dir, &commit, out);
    *path = *version = NULL;
    Plugin p;
    memset(&p, 0, sizeof p);
    if (rc == 0) {
        rc = plugin_read(&p, dir, f->name, f->entry);
        if (rc) {
            sb_addf(out, "Plugin %s cannot be loaded:\n%s", f->id, p.errors.s);
        }
    }
    if (rc == 0) {
        const char *said = p.version ? p.version : text(f->entry, "version");
        *version = xstrdup(*said ? said : commit ? commit : "unknown");
        if (!made && (!strcmp(kind, "directory") || !strcmp(kind, "file"))) {
            *path = xstrdup(dir);                /* used where it is, as documented */
        } else {
            char *v = version_folder(*version), *rel = xstrdupf("cache/%s/%s/%s", f->market, f->name, v);
            *path = store_path(rel);
            char *next = xstrdupf("%s.new-%ld", *path, (long)getpid());
            char *root = made ? path_join(made, "clone") : market_root(record), real[PATH_MAX];
            Copy c = { .inside = realpath(root, real) ? real : root };
            remove_tree(next);
            rc = copy_tree(dir, next, &c, 0);
            if (rc == 0) {
                remove_tree(*path);
                rc = rename(next, *path);
            }
            if (rc) {
                sb_addf(out, "The files could not be copied to %s\n", *path);
                remove_tree(next);
            }
            free(root);
            free(next);
            free(rel);
            free(v);
        }
        if (what) brings(&p, what);
    }
    plugin_free(&p);
    if (made) remove_tree(made);
    free(made);
    free(dir);
    free(commit);
    return rc;
}

static JVal *new_record(const char *scope, const char *project, const char *path, const char *version, const JVal *entry,
                        const char *since) {
    char *when = now_iso(), *dump = j_dump(entry);
    JVal *r = j_obj();
    j_obj_set(r, "scope", j_str(scope));
    if (strcmp(scope, "user")) j_obj_set(r, "projectPath", j_str(project));
    j_obj_set(r, "installPath", j_str(path));
    j_obj_set(r, "version", j_str(version));
    j_obj_set(r, "installedAt", j_str(since ? since : when));
    j_obj_set(r, "lastUpdated", j_str(when));
    j_obj_set(r, "entry", j_parse(dump, strlen(dump)));     /* what the marketplace adds to it */
    free(dump);
    free(when);
    return r;
}

int store_install(const char *spec, const char *scope, const char *project, Sb *out) {
    if (!scope) scope = "user";
    if (!scope_ok(scope, out)) return 1;
    const char *at = strrchr(spec, '@');
    if (at && plain_name(at + 1)) {              /* with its marketplace: that is refreshed first */
        Sb said;
        sb_init(&said);
        JVal *all = store_markets();
        int known = j_obj_get(all, at + 1) != NULL;
        j_free(all);
        if (known && store_market_update(at + 1, &said) != 0) sb_addf(out, "%smarketplace not refreshed\n", said.s ? said.s : "");
        sb_free(&said);
    }
    int lock = lock_store(), rc = 1;
    Found f;
    char *path = NULL, *version = NULL;
    Sb what;
    sb_init(&what);
    JVal *root = installed_load(out);
    if (!root || find_entry(&f, spec, out) != 0) {
        if (root) found_free(&f);
        goto out;
    }
    if (record_of(root, f.id, scope, project, NULL)) {
        JVal *now = settings_get(scope, project, "enabledPlugins", f.id);
        rc = j_as_bool(now, 0) ? 0 : settings_set(scope, project, "enabledPlugins", f.id, j_bool(1), out);
        j_free(now);
        sb_addf(out, "Plugin \"%s\" is already installed (scope: %s)\n", f.id, scope);
    } else if (place(&f, &path, &version, &what, out) == 0) {
        JVal *all = j_obj_get(root, "plugins"), *list = j_obj_get(all, f.id);
        if (!list || list->t != J_ARR) j_obj_set(all, f.id, list = j_arr());
        j_arr_add(list, new_record(scope, project, path, version, f.entry, NULL));
        Plugin p;
        int on = plugin_read(&p, path, f.name, f.entry) == 0 && p.default_enabled;
        plugin_free(&p);
        JVal *before = settings_get(scope, project, "enabledPlugins", f.id);
        rc = installed_store(root);
        root = NULL;
        if (!rc && !before) rc = settings_set(scope, project, "enabledPlugins", f.id, j_bool(on), out);
        on = before ? j_as_bool(before, 0) : on;
        j_free(before);
        if (rc) sb_add(out, "The installation could not be recorded\n");
        else sb_addf(out, "Successfully installed plugin: %s (scope: %s)%s\n%s", f.id, scope,
                     on ? "" : "\nIt is off until you turn it on: fdx plugin enable", what.s ? what.s : "");
    }
    found_free(&f);
out:
    j_free(root);
    free(path);
    free(version);
    sb_free(&what);
    if (lock >= 0) close(lock);
    return rc ? 1 : 0;
}

/* The id of an installed plugin for "NAME" or "NAME@MARKETPLACE", malloc'd. */
static char *installed_id(const JVal *root, const char *spec, Sb *out) {
    const JVal *all = j_obj_get(root, "plugins");
    char *id = NULL;
    for (size_t i = 0; i < all->n; i++) {
        const char *k = all->keys[i], *at = strrchr(k, '@');
        size_t n = at ? (size_t)(at - k) : strlen(k);
        if (strcmp(k, spec) && (strlen(spec) != n || strncmp(k, spec, n))) continue;
        if (id) {
            sb_addf(out, "\"%s\" is installed from more than one marketplace; name it: %s or %s\n", spec, id, k);
            free(id);
            return NULL;
        }
        id = xstrdup(k);
    }
    if (!id) sb_addf(out, "Plugin \"%s\" is not installed\n", spec);
    return id;
}

static void drop_data(const char *id) {
    char *data = plugin_data_folder(id);
    remove_tree(data);
    free(data);
}

int store_uninstall(const char *spec, const char *scope, const char *project, int keep_data, Sb *out) {
    if (!scope) scope = "user";
    if (!scope_ok(scope, out)) return 1;
    int lock = lock_store(), rc = 1;
    JVal *root = installed_load(out);
    char *id = root ? installed_id(root, spec, out) : NULL;
    size_t at = 0;
    if (id) {
        JVal *r = record_of(root, id, scope, project, &at);
        if (!r) {
            sb_addf(out, "Failed to uninstall plugin \"%s\": it is not installed at scope %s\n", id, scope);
        } else if (settings_set(scope, project, "enabledPlugins", id, NULL, out) == 0) {
            char *folder = xstrdup(text(r, "installPath"));
            record_drop(root, id, at);
            int last = !j_obj_get(j_obj_get(root, "plugins"), id);
            if (!folder_used(root, folder)) remove_tree(folder);     /* only what is below fdx's own folder */
            free(folder);
            rc = installed_store(root);
            root = NULL;
            if (!rc && last && !keep_data) drop_data(id);
            if (!rc) sb_addf(out, "Successfully uninstalled plugin: %.*s (scope: %s)\n", (int)(strrchr(id, '@') - id), id, scope);
        }
    }
    free(id);
    j_free(root);
    if (lock >= 0) close(lock);
    return rc ? 1 : 0;
}

int store_update(const char *spec, const char *scope, const char *project, Sb *out) {
    if (scope && !scope_ok(scope, out)) return 1;
    JVal *root = installed_load(out);
    char *id = root ? installed_id(root, spec, out) : NULL;
    j_free(root);
    if (!id) return 1;
    sb_addf(out, "Checking for updates for plugin \"%s\"…\n", id);
    Sb said;
    sb_init(&said);
    if (store_market_update(strrchr(id, '@') + 1, &said) != 0) sb_addf(out, "%smarketplace not refreshed\n", said.s ? said.s : "");
    sb_free(&said);
    int lock = lock_store(), rc = 1;
    root = installed_load(out);
    size_t at = 0;
    JVal *r = NULL;
    for (int i = 0; root && !r && i < 3; i++)
        if (!scope || !strcmp(scope, SCOPES[i])) r = record_of(root, id, SCOPES[i], project, &at);
    Found f;
    char *path = NULL, *version = NULL;
    memset(&f, 0, sizeof f);
    if (root && !r) sb_addf(out, "Plugin \"%s\" is not installed at scope %s\n", id, scope ? scope : "user");
    if (r && find_entry(&f, id, out) == 0 && place(&f, &path, &version, NULL, out) == 0) {
        const char *was = text(r, "version"), *folder = text(r, "installPath");
        if (!strcmp(was, version) && !strcmp(folder, path)) {
            sb_addf(out, "%s is already at the latest version (%s).\n", f.name, version);
            rc = 0;
        } else {
            char *old = xstrdup(folder), *before = xstrdup(was), *since = xstrdup(text(r, "installedAt")), *where = xstrdup(text(r, "scope"));
            JVal *list = j_obj_get(j_obj_get(root, "plugins"), id);
            j_free(list->items[at]);
            list->items[at] = new_record(where, project, path, version, f.entry, since);
            int free_now = !folder_used(root, old);
            rc = installed_store(root);
            root = NULL;
            if (!rc && free_now) remove_tree(old);
            if (!rc) sb_addf(out, "Plugin \"%s\" updated from %s to %s (scope: %s). New sessions use it.\n", f.name, before, version, where);
            free(old);
            free(before);
            free(since);
            free(where);
        }
    }
    found_free(&f);
    free(path);
    free(version);
    free(id);
    j_free(root);
    if (lock >= 0) close(lock);
    return rc ? 1 : 0;
}

/* A plugin that Claude Code installed: fdx only notes whether it uses it. -1:
 * there is none of that name. */
static int answer_claude(const char *spec, const char *project, int on, Sb *out) {
    PluginSet s;
    int rc = -1;
    plugins_discover(&s, project);
    for (size_t i = 0; i < s.n && rc < 0; i++) {
        const PluginEntry *e = &s.v[i];
        size_t n = strcspn(e->id, "@");
        if (e->from != PLUGIN_CLAUDE || (strcmp(e->id, spec) && (strlen(spec) != n || strncmp(e->id, spec, n)))) continue;
        if (!e->on && !strcmp(e->why, "disabled")) {
            sb_addf(out, "Plugin \"%s\" is disabled in Claude Code; enable it there first\n", e->id);
            rc = 1;
        } else if (e->on == on) {
            sb_addf(out, "Plugin \"%s\" is already %s\n", e->id, on ? "enabled" : "disabled");
            rc = 1;
        } else {
            char *runs = plugin_runs(e);
            rc = plugin_claude_answer(e, on) != 0;
            if (rc) sb_add(out, "Your answer could not be stored\n");
            else if (on) sb_addf(out, "fdx uses the plugin of Claude Code: %s (%s). It is asked about again when its files change.\n", e->id, runs);
            else sb_addf(out, "fdx does not use the plugin of Claude Code: %s\n", e->id);
            free(runs);
        }
    }
    plugins_free(&s);
    return rc;
}

int store_enable(const char *spec, const char *scope, const char *project, int on, Sb *out) {
    if (scope && !scope_ok(scope, out)) return 1;
    int lock = lock_store(), rc = 1, declared = -1;
    const char *word = on ? "enabled" : "disabled", *at = strrchr(spec, '@');
    char *id = NULL;
    if (at && (!strcmp(at, "@inline") || !strcmp(at, "@skills-dir"))) {
        id = xstrdup(spec);                      /* not installed, only named */
    } else {
        JVal *root = installed_load(out);
        size_t before = out->len;
        id = root ? installed_id(root, spec, out) : NULL;
        j_free(root);
        if (!id && root && !scope) {
            Sb said;
            sb_init(&said);
            int theirs = answer_claude(spec, project, on, &said);
            if (theirs >= 0) {
                out->len = before;
                if (out->s) out->s[before] = 0;
                sb_add(out, said.s ? said.s : "");
                rc = theirs;
            }
            sb_free(&said);
        }
    }
    int org = id ? managed_plugin(managed_settings(0), id) : -1;
    if (org >= 0) {
        sb_addf(out, "Plugin \"%s\" is turned %s by the managed settings of this machine\n", id, org ? "on" : "off");
        rc = org != on;
    } else if (id) {
        for (int i = 0; i < 3 && declared < 0; i++) {
            JVal *v = settings_get(SCOPES[i], project, "enabledPlugins", id);
            if (v) declared = i;
            j_free(v);
        }
        int to = declared < 0 ? 2 : declared;
        for (int i = 0; scope && i < 3; i++) if (!strcmp(scope, SCOPES[i])) to = i;
        JVal *now = settings_get(SCOPES[to], project, "enabledPlugins", id);
        if (declared >= 0 && to > declared) {
            sb_addf(out, "Plugin \"%s\" is installed at %s scope, not %s. Use --scope %s or omit --scope to auto-detect.\n", id,
                    SCOPES[declared], SCOPES[to], SCOPES[declared]);
        } else if (now && now->t == J_BOOL && now->boolean == on) {
            sb_addf(out, "Plugin \"%s\" is already %s\n", id, word);
        } else {
            rc = settings_set(SCOPES[to], project, "enabledPlugins", id, j_bool(on), out);
            if (!rc) sb_addf(out, "Successfully %s plugin: %.*s (scope: %s)\n", word, (int)(strrchr(id, '@') - id), id, SCOPES[to]);
        }
        j_free(now);
    }
    free(id);
    if (lock >= 0) close(lock);
    return rc ? 1 : 0;
}

int store_market_remove(const char *name, const char *scope, const char *project, Sb *out) {
    if (scope && !scope_ok(scope, out)) return 1;
    int lock = lock_store(), rc = 1, found = 0, left = 0;
    JVal *all = store_markets();
    for (int i = 0; i < 3; i++) {
        JVal *v = settings_get(SCOPES[i], project, "extraKnownMarketplaces", name);
        int this_one = !scope || !strcmp(scope, SCOPES[i]);
        if (v && this_one) found |= settings_set(SCOPES[i], project, "extraKnownMarketplaces", name, NULL, out) == 0;
        else if (v) left = 1;
        j_free(v);
    }
    if (scope && !found) {
        sb_addf(out, "Marketplace '%s' is not declared in %s settings. Omit --scope to remove it from all scopes.\n", name, scope);
        goto out;
    }
    if (!found && !j_obj_get(all, name)) {
        sb_addf(out, "Marketplace \"%s\" not found\n", name);
        goto out;
    }
    rc = 0;
    if (left) {
        sb_addf(out, "Marketplace '%s' is no longer declared in %s settings\n", name, scope);
        goto out;
    }
    JVal *root = installed_load(out);
    Sb gone;
    sb_init(&gone);
    int n = 0;
    for (size_t i = 0; root && i < j_obj_get(root, "plugins")->n;) {
        JVal *plugins = j_obj_get(root, "plugins"), *list = plugins->items[i];
        char *id = xstrdup(plugins->keys[i]);
        const char *at = strrchr(id, '@');
        if (!at || strcmp(at + 1, name)) { i++; free(id); continue; }
        for (size_t k = 0; k < j_arr_len(list); k++) {
            const JVal *r = j_arr_get(list, k);
            remove_tree(text(r, "installPath"));
            const char *where = text(r, "scope"), *in = *text(r, "projectPath") ? text(r, "projectPath") : project;
            if (!strcmp(where, "user") || fs_is_dir(in)) settings_set(where, in, "enabledPlugins", id, NULL, out);
        }
        drop_data(id);
        sb_addf(&gone, "  %s\n", id);
        n++;
        j_free(j_obj_take(plugins, id));
        free(id);
    }
    if (root) rc = installed_store(root);
    j_free(j_obj_take(all, name));
    JVal *now = all;
    all = NULL;
    rc |= markets_store(now);
    if (plain_name(name)) {
        char *rel = xstrdupf("marketplaces/%s", name), *at = store_path(rel), *rel2 = xstrdupf("cache/%s", name), *at2 = store_path(rel2);
        remove_tree(at);
        remove_tree(at2);
        free(rel);
        free(at);
        free(rel2);
        free(at2);
    }
    if (!rc) sb_addf(out, "Successfully removed marketplace: %s\n", name);
    if (n) sb_addf(out, "Also uninstalled %d plugin%s from this marketplace:\n%s", n, n == 1 ? "" : "s", gone.s);
    sb_free(&gone);
out:
    j_free(all);
    if (lock >= 0) close(lock);
    return rc ? 1 : 0;
}
