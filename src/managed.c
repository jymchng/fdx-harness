/* fdx - managed.c */
#include "managed.h"
#include "engine/hooks.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MANAGED_MAX (4 * 1024 * 1024)       /* bytes of one file */

/* Where the files are and whose they must be. No option and no variable
 * changes that. Only programs built for the tests (make managed-test) look
 * elsewhere: the others do not have that code. */
#ifdef FDX_MANAGED_TEST
static const char *managed_folder(void) {
    const char *dir = getenv("FDX_TEST_MANAGED_DIR");
    return dir && *dir ? dir : "/nonexistent/fdx-managed";
}
static uid_t managed_owner(void) { return getuid(); }
#else
static const char *managed_folder(void) {
#ifdef __APPLE__
    return "/Library/Application Support/ClaudeCode";
#else
    return "/etc/claude-code";
#endif
}
static uid_t managed_owner(void) { return 0; }
#endif

const char *managed_dir(void) { return managed_folder(); }

/* ---- who can change a file ---- */

static int others_write(const struct stat *st) {
    if (S_ISLNK(st->st_mode)) return st->st_uid != managed_owner();     /* its mode says nothing */
    return st->st_uid != managed_owner() || (st->st_mode & 022) != 0;
}

/* Follow `path` one name at a time, links too. 0 and the place without links
 * when only root could make it another file, 1 and the name that others can
 * change, or -1 with errno. */
static int walk(const char *path, char out[PATH_MAX]) {
    char left[PATH_MAX * 2], at[PATH_MAX] = "";
    struct stat st;
    int links = 0;
    if ((size_t)snprintf(left, sizeof left, "%s", path) >= PATH_MAX) { errno = ENAMETOOLONG; return -1; }
#ifndef FDX_MANAGED_TEST
    if (lstat("/", &st) != 0) return -1;
    if (others_write(&st)) { snprintf(out, PATH_MAX, "/"); return 1; }
#endif
    while (*left) {
        size_t skip = strspn(left, "/"), n = strcspn(left + skip, "/");
        char name[NAME_MAX + 1], next[PATH_MAX * 2];
        if (!n) break;
        if (n > NAME_MAX) { errno = ENAMETOOLONG; return -1; }
        snprintf(name, sizeof name, "%.*s", (int)n, left + skip);
        memmove(left, left + skip + n, strlen(left + skip + n) + 1);
        if (!strcmp(name, ".")) continue;
        if (!strcmp(name, "..")) {
            char *cut = strrchr(at, '/');
            if (cut) *cut = 0;
            continue;
        }
        if ((size_t)snprintf(next, sizeof next, "%s/%s", at, name) >= PATH_MAX) { errno = ENAMETOOLONG; return -1; }
        if (lstat(next, &st) != 0) return -1;
        int check = 1;
#ifdef FDX_MANAGED_TEST                     /* what is above the folder is not the test's */
        size_t fn = strlen(managed_folder());
        check = !strncmp(next, managed_folder(), fn) && (next[fn] == '/' || !next[fn]);
#endif
        if (check && others_write(&st)) { snprintf(out, PATH_MAX, "%.*s", PATH_MAX - 1, next); return 1; }
        if (S_ISLNK(st.st_mode)) {
            char to[PATH_MAX];
            ssize_t len = readlink(next, to, sizeof to - 1);
            if (len < 0) return -1;
            if (++links > 40) { errno = ELOOP; return -1; }
            to[len] = 0;
            size_t more = strlen(left) + 1;
            if ((size_t)len + more > sizeof left) { errno = ENAMETOOLONG; return -1; }
            memmove(left + len, left, more);
            memcpy(left, to, (size_t)len);
            if (*to == '/') at[0] = 0;
            continue;
        }
        memcpy(at, next, strlen(next) + 1);         /* shorter than PATH_MAX, see above */
    }
    snprintf(out, PATH_MAX, "%s", *at ? at : "/");
    return 0;
}

/* ---- reading ---- */

typedef struct {
    ManagedSettings *m;
    Sb notes, fatal, read;
} Load;

/* a name out of a file, for a terminal */
static void clean(char *s) { for (; *s; s++) if ((unsigned char)*s < 32 || *s == 127) *s = '?'; }

static void say(Sb *b, const char *what, const char *why) {
    char *line = xstrdupf("%s: %s", what, why);
    clean(line);
    sb_addf(b, "%s\n", line);
    free(line);
}

/* The text of one file, or NULL: it is absent, or a note or `fatal` says why. */
static char *read_one(Load *l, const char *path) {
    char real[PATH_MAX], why[PATH_MAX + 160];
    int rc = walk(path, real);
    if (rc > 0) {
        snprintf(why, sizeof why, "not used as managed settings: others than root can change %s", real);
        say(&l->notes, path, why);
        return NULL;
    }
    int fd = rc ? -1 : open(real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        int e = errno;
        struct stat st;
        /* a link to nowhere is a file that is missing, not one that was never there */
        if ((e == ENOENT || e == ENOTDIR) && lstat(path, &st) != 0) return NULL;
        if (e == EACCES || e == EPERM) {
            snprintf(why, sizeof why, "is not in force: you may not read it (%s)", strerror(e));
            say(&l->notes, path, why);
        } else {
            snprintf(why, sizeof why, "cannot be read: %s", strerror(e));
            say(&l->fatal, path, why);
        }
        return NULL;
    }
    struct stat st;
    char *text = NULL;
    if (fstat(fd, &st) != 0) snprintf(why, sizeof why, "cannot be read: %s", strerror(errno));
    else if (!S_ISREG(st.st_mode)) snprintf(why, sizeof why, "is no file");
    else if (others_write(&st)) {
        close(fd);
        say(&l->notes, path, "not used as managed settings: others than root can change it");
        return NULL;
    } else if (st.st_size > MANAGED_MAX) snprintf(why, sizeof why, "is larger than 4 MB");
    else {
        size_t have = 0, size = (size_t)st.st_size;
        text = xcalloc(1, size + 1);
        while (have < size) {
            ssize_t n = read(fd, text + have, size - have);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) {
                snprintf(why, sizeof why, "cannot be read: %s", strerror(errno));
                free(text);
                text = NULL;
            }
            if (n <= 0) break;
            have += (size_t)n;
        }
        if (text && strlen(text) != have) {
            snprintf(why, sizeof why, "is no text");
            free(text);
            text = NULL;
        }
    }
    close(fd);
    if (!text) say(&l->fatal, path, why);
    else sb_addf(&l->read, "%s\n%s\n", path, text);
    return text;
}

static JVal *read_object(Load *l, const char *path) {
    char *text = read_one(l, path);
    if (!text) return NULL;
    const char *from = text;
    if (!strncmp(from, "\xef\xbb\xbf", 3)) from += 3;
    int empty = !from[strspn(from, " \t\r\n")];
    JVal *v = empty ? j_obj() : j_parse(from, strlen(from));
    if (!v || v->t != J_OBJ) {
        say(&l->fatal, path, v ? "is valid JSON, but no object" : "is not valid JSON");
        j_free(v);
        v = NULL;
    }
    free(text);
    return v;
}

/* ---- several files together ---- */

static JVal *copy(const JVal *v) {
    char *text = j_dump(v);
    JVal *c = j_parse(text, strlen(text));
    free(text);
    return c ? c : j_null();
}

static int same(const JVal *a, const JVal *b) {
    char *x = j_dump(a), *y = j_dump(b);
    int r = !strcmp(x, y);
    free(x); free(y);
    return r;
}

/* these are taken whole, as documented */
static int whole(const char *parent, const char *key) {
    return !strcmp(key, "fallbackModel") || !strcmp(key, "modelPicker") ||
           !strcmp(parent, "extraKnownMarketplaces") || !strcmp(parent, "managedMcpServers");
}

static void merge(JVal *to, const JVal *from, const char *parent) {
    for (size_t i = 0; i < from->n; i++) {
        const char *key = from->keys[i];
        const JVal *v = from->items[i];
        JVal *old = j_obj_get(to, key);
        if (old && !whole(parent, key) && old->t == J_OBJ && v->t == J_OBJ) { merge(old, v, key); continue; }
        if (old && !whole(parent, key) && old->t == J_ARR && v->t == J_ARR) {
            for (size_t k = 0; k < v->n; k++) {
                int there = 0;
                for (size_t j = 0; j < old->n && !there; j++) there = same(old->items[j], v->items[k]);
                if (!there) j_arr_add(old, copy(v->items[k]));
            }
            continue;
        }
        j_obj_set(to, key, copy(v));
    }
}

static void drop_nulls(JVal *o) {
    for (size_t i = 0; i < o->n;) {
        if (o->items[i]->t == J_NULL) { j_free(j_obj_take(o, o->keys[i])); continue; }
        if (o->items[i]->t == J_OBJ) drop_nulls(o->items[i]);
        i++;
    }
}

/* ---- values that cannot be read ----
 *
 * A lock that is there but not understood is closed: the administrator meant
 * to lock something. */

enum { LEFT_OUT = -1 };
static const struct { const char *block, *key; int strict; } SWITCH[] = {
    { "", "allowManagedPermissionRulesOnly", 1 }, { "", "allowManagedHooksOnly", 1 },
    { "", "allowManagedMcpServersOnly", 1 }, { "", "disableSideloadFlags", 1 },
    { "", "disableSkillShellExecution", 1 }, { "", "enforceAvailableModels", 1 },
    { "", "enforceAnthropicSignIn", 1 }, { "", "isolatePeerMachines", 1 }, { "", "disableAgentView", 1 },
    { "", "disableCommandPluginSources", 1 },
    { "", "disableAllHooks", LEFT_OUT },    /* true would end the managed hooks, too */
    { "permissions", "blockReadsOutsideWorkingDirectories", 1 },
    { "permissions", "blockWritesOutsideWorkingDirectories", 1 },
    { "permissions", "denyInsteadOfPrompting", 1 },
    { "sandbox", "enabled", 1 }, { "sandbox", "failIfUnavailable", LEFT_OUT },
    { "sandbox", "allowUnsandboxedCommands", 0 }, { "sandbox", "autoAllowBashIfSandboxed", 0 },
    { "sandbox", "enableWeakerNestedSandbox", 0 }, { "sandbox", "allowNestedUserNamespaces", 0 },
    { "sandbox.network", "allowManagedDomainsOnly", 1 }, { "sandbox.network", "strictAllowlist", 1 },
    { "sandbox.network", "allowLocalBinding", 0 }, { "sandbox.network", "allowAllUnixSockets", 0 },
    { "sandbox.filesystem", "allowManagedReadPathsOnly", 1 }, { "sandbox.filesystem", "disabled", 0 },
};

/* "disable" is the one value that these have */
static const struct { const char *block, *key; } DISABLE[] = {
    { "", "disableAutoMode" }, { "permissions", "disableAutoMode" },
    { "permissions", "disableBypassPermissionsMode" },
};

/* lists, and what a list that is none leaves over */
enum { EMPTY = 1, DROPPED };
static const struct { const char *key; int none, objects; } LIST[] = {
    { "allowedMcpServers", EMPTY, 1 }, { "deniedMcpServers", DROPPED, 1 },
    { "allowedHttpHookUrls", EMPTY, 0 }, { "httpHookAllowedEnvVars", EMPTY, 0 },
    { "availableModels", EMPTY, 0 }, { "deniedModels", DROPPED, 0 }, { "allowedProviders", EMPTY, 0 },
};

static JVal *block_of(JVal *root, const char *name) {
    if (!*name) return root;
    const char *dot = strchr(name, '.');
    char first[32];
    snprintf(first, sizeof first, "%.*s", (int)strcspn(name, "."), name);
    JVal *v = j_obj_get(root, first);
    return dot && v ? j_obj_get(v, dot + 1) : v;
}

static void invalid(Load *l, const char *block, const char *key, const char *then) {
    char *name = xstrdupf("%s%s%s", block, *block ? "." : "", key);
    char *why = xstrdupf("was present but invalid: %s", then);
    say(&l->notes, name, why);
    free(name); free(why);
}

/* 1 when v is a list and every entry of it is a text */
static int texts(const JVal *v) {
    if (v->t != J_ARR) return 0;
    for (size_t i = 0; i < v->n; i++) if (v->items[i]->t != J_STR || !v->items[i]->str[0]) return 0;
    return 1;
}

/* While a list that forbids cannot be read, what was written beside it to
 * allow something does not count either. */
static void withhold(Load *l, JVal *block, const char *name, const char *const deny[], const char *const grant[]) {
    for (int i = 0; deny[i]; i++) {
        const JVal *v = j_obj_get(block, deny[i]);
        if (!v || texts(v)) continue;
        invalid(l, name, deny[i], "the entries that can be read count");
        for (int k = 0; grant[k]; k++) {
            JVal *g = j_obj_take(block, grant[k]);
            if (!g) continue;
            char *text = xstrdupf("%s is not used until %s can be read", grant[k], deny[i]);
            say(&l->notes, name, text);
            free(text);
            j_free(g);
        }
    }
}

/* a server for everybody: remote, over https, with nothing to fill in or run */
static const char *server_wrong(const char *name, const JVal *v) {
    const char *type = j_as_str(j_obj_get(v, "type"), ""), *url = j_as_str(j_obj_get(v, "url"), "");
    if (!*name || name[strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")])
        return "a name has letters, numbers, - and _";
    if (v->t != J_OBJ) return "it is no object";
    if (strcmp(type, "http") && strcmp(type, "sse") && strcmp(type, "streamable-http")) return "type is http or sse";
    if (strncmp(url, "https://", 8)) return "url begins with https://";
    static const char *const NOT[] = { "command", "args", "env", "headersHelper" };
    for (size_t i = 0; i < sizeof NOT / sizeof *NOT; i++) if (j_obj_get(v, NOT[i])) return "it cannot run a command";
    char *text = j_dump(v);
    int filled = strstr(text, "${") != NULL;
    free(text);
    return filled ? "variables are not filled in here" : NULL;
}

static void repair_servers(Load *l, JVal *root) {
    JVal *all = j_obj_get(root, "managedMcpServers");
    if (all && all->t != J_OBJ) {
        invalid(l, "", "managedMcpServers", "it is left out");
        j_free(j_obj_take(root, "managedMcpServers"));
        return;
    }
    for (size_t i = 0; all && i < all->n;) {
        const char *wrong = server_wrong(all->keys[i], all->items[i]);
        if (!wrong) { i++; continue; }
        char *why = xstrdupf("it is left out: %s", wrong);
        invalid(l, "managedMcpServers", all->keys[i], why);
        free(why);
        j_free(j_obj_take(all, all->keys[i]));
    }
}

static void repair_markets(Load *l, JVal *root);

static void repair(Load *l, JVal *root) {
    repair_servers(l, root);
    repair_markets(l, root);
    static const char *const BLOCK[] = { "permissions", "sandbox", "sandbox.network", "sandbox.filesystem" };
    for (size_t i = 0; i < sizeof BLOCK / sizeof *BLOCK; i++) {
        JVal *b = block_of(root, BLOCK[i]);
        if (!b || b->t == J_OBJ) continue;
        /* nobody can say which locks were meant: all of the block */
        const char *dot = strchr(BLOCK[i], '.');
        size_t n = strlen(BLOCK[i]);
        JVal *o = j_obj();
        for (size_t k = 0; k < sizeof SWITCH / sizeof *SWITCH; k++) {
            const char *in = SWITCH[k].block;
            if (SWITCH[k].strict == LEFT_OUT || strncmp(in, BLOCK[i], n) || (in[n] && in[n] != '.')) continue;
            JVal *to = o;
            if (in[n]) {
                if (!j_obj_get(o, in + n + 1)) j_obj_set(o, in + n + 1, j_obj());
                to = j_obj_get(o, in + n + 1);
            }
            j_obj_set(to, SWITCH[k].key, j_bool(SWITCH[k].strict));
        }
        for (size_t k = 0; k < sizeof DISABLE / sizeof *DISABLE; k++)
            if (!strcmp(DISABLE[k].block, BLOCK[i])) j_obj_set(o, DISABLE[k].key, j_str("disable"));
        invalid(l, "", BLOCK[i], "everything in it has its strictest value");
        j_obj_set(dot ? j_obj_get(root, "sandbox") : root, dot ? dot + 1 : BLOCK[i], o);
    }
    for (size_t i = 0; i < sizeof SWITCH / sizeof *SWITCH; i++) {
        const char *in = SWITCH[i].block, *key = SWITCH[i].key;
        JVal *b = block_of(root, in), *v = j_obj_get(b, key);
        if (!v || v->t == J_BOOL) continue;
        int is_true = v->t == J_STR && !strcmp(v->str, "true"), is_false = v->t == J_STR && !strcmp(v->str, "false");
        if ((is_true || is_false) && strcmp(key, "disableAllHooks")) {
            invalid(l, in, key, is_true ? "it counts as true; write it without quotes"
                                        : "it counts as false; write it without quotes");
            j_obj_set(b, key, j_bool(is_true));
        } else if (SWITCH[i].strict == LEFT_OUT) {
            invalid(l, in, key, "it is left out");
            j_free(j_obj_take(b, key));
        } else {
            invalid(l, in, key, SWITCH[i].strict ? "it counts as true" : "it counts as false");
            j_obj_set(b, key, j_bool(SWITCH[i].strict));
        }
    }
    for (size_t i = 0; i < sizeof DISABLE / sizeof *DISABLE; i++) {
        JVal *b = block_of(root, DISABLE[i].block), *v = j_obj_get(b, DISABLE[i].key);
        if (!v || v->t == J_BOOL || (v->t == J_STR && !strcmp(v->str, "disable"))) continue;
        invalid(l, DISABLE[i].block, DISABLE[i].key, "it counts as \"disable\"");
        j_obj_set(b, DISABLE[i].key, j_str("disable"));
    }
    for (size_t i = 0; i < sizeof LIST / sizeof *LIST; i++) {
        JVal *v = j_obj_get(root, LIST[i].key);
        if (!v) continue;
        if (v->t != J_ARR) {
            invalid(l, "", LIST[i].key, LIST[i].none == EMPTY ? "it counts as an empty list" : "it is left out");
            if (LIST[i].none == EMPTY) j_obj_set(root, LIST[i].key, j_arr());
            else j_free(j_obj_take(root, LIST[i].key));
            continue;
        }
        JVal *good = j_arr();
        for (size_t k = 0; k < v->n; k++)
            if (v->items[k]->t == (LIST[i].objects ? J_OBJ : J_STR)) j_arr_add(good, copy(v->items[k]));
        if (good->n != v->n) {
            invalid(l, "", LIST[i].key, "an entry that cannot be read is left out");
            j_obj_set(root, LIST[i].key, good);
        } else j_free(good);
    }
    JVal *strict = j_obj_get(root, "strictPluginOnlyCustomization");
    if (strict && strict->t != J_BOOL && strict->t != J_ARR) {
        invalid(l, "", "strictPluginOnlyCustomization", "it counts as true");
        j_obj_set(root, "strictPluginOnlyCustomization", j_bool(1));
    }
    static const char *const RULES[] = { "deny", "ask", NULL }, *const RULES_GIVE[] = { "allow", "additionalDirectories", NULL };
    static const char *const HOSTS[] = { "deniedDomains", NULL }, *const HOSTS_GIVE[] = { "allowedDomains", NULL };
    static const char *const PATHS[] = { "denyRead", "denyWrite", NULL }, *const PATHS_GIVE[] = { "allowRead", "allowWrite", NULL };
    withhold(l, block_of(root, "permissions"), "permissions", RULES, RULES_GIVE);
    withhold(l, block_of(root, "sandbox.network"), "sandbox.network", HOSTS, HOSTS_GIVE);
    withhold(l, block_of(root, "sandbox.filesystem"), "sandbox.filesystem", PATHS, PATHS_GIVE);
}

/* ---- the folder ---- */

static int json_name(const struct dirent *e) {
    size_t n = strlen(e->d_name);
    return e->d_name[0] != '.' && n > 5 && !strcmp(e->d_name + n - 5, ".json");
}

static int by_bytes(const struct dirent **a, const struct dirent **b) {
    return strcmp((*a)->d_name, (*b)->d_name);
}

static ManagedSettings *load(void) {
    ManagedSettings *m = xcalloc(1, sizeof *m);
    Load l = { .m = m };
    sb_init(&l.notes); sb_init(&l.fatal); sb_init(&l.read);
    JVal *root = j_obj();
    char *path = path_join(managed_folder(), "managed-settings.json");
    JVal *one = read_object(&l, path);
    if (one) { merge(root, one, ""); m->file = 1; }
    j_free(one);
    free(path);

    char *dir = path_join(managed_folder(), "managed-settings.d");
    struct dirent **list = NULL;
    int n = scandir(dir, &list, json_name, by_bytes);
    if (n < 0 && errno != ENOENT && errno != ENOTDIR) {
        int e = errno, denied = e == EACCES || e == EPERM;
        char *why = xstrdupf("%s: %s", denied ? "is not in force: you may not read it" : "cannot be read", strerror(e));
        say(denied ? &l.notes : &l.fatal, dir, why);
        free(why);
    }
    for (int i = 0; i < n; i++) {
        path = path_join(dir, list[i]->d_name);
        one = read_object(&l, path);
        if (one) { merge(root, one, ""); m->dropins++; }
        j_free(one);
        free(path);
        free(list[i]);
    }
    free(list);
    free(dir);

    path = path_join(managed_folder(), "managed-mcp.json");
    m->mcp = read_object(&l, path);
    const JVal *servers = j_obj_get(m->mcp, "mcpServers");
    if (servers && servers->t != J_OBJ) say(&l.fatal, path, "\"mcpServers\" is no object");
    free(path);

    m->memory_path = path_join(managed_folder(), "CLAUDE.md");
    m->memory = read_one(&l, m->memory_path);

    if (m->file || m->dropins) {
        drop_nulls(root);
        repair(&l, root);
        m->root = root;
    } else j_free(root);
    if (l.notes.len) m->notes = xstrdup(l.notes.s);
    if (l.fatal.len) m->fatal = xstrdup(l.fatal.s);
    m->read = xstrdupf("%s\n%s\n%s", l.read.len ? l.read.s : "", m->notes ? m->notes : "", m->fatal ? m->fatal : "");
    sb_free(&l.notes); sb_free(&l.fatal); sb_free(&l.read);
    return m;
}

static void drop(ManagedSettings *m) {
    j_free(m->root); j_free(m->mcp);
    free(m->memory); free(m->memory_path); free(m->notes); free(m->fatal); free(m->read);
    free(m);
}

/* Somebody may still use an older one: they are few and stay. */
static ManagedSettings *G_now;
static pthread_mutex_t G_mx = PTHREAD_MUTEX_INITIALIZER;

const ManagedSettings *managed_settings(int again) {
    pthread_mutex_lock(&G_mx);
    if (!G_now || again) {
        ManagedSettings *m = load();
        if (G_now && !strcmp(G_now->read, m->read)) drop(m);
        else if (G_now && !G_now->fatal && m->fatal) {
            /* broken while fdx runs: what was in force stays so */
            if (!G_now->notes || !strstr(G_now->notes, m->fatal)) {
                ManagedSettings *kept = xcalloc(1, sizeof *kept);
                *kept = *G_now;             /* its values belong to the older one, which stays */
                kept->notes = xstrdupf("%s%sThe managed settings from before stay in force.\n",
                                       G_now->notes ? G_now->notes : "", m->fatal);
                kept->older = G_now;
                G_now = kept;
            }
            drop(m);
        } else { m->older = G_now; G_now = m; }
    }
    const ManagedSettings *now = G_now;
    pthread_mutex_unlock(&G_mx);
    return now;
}

const char *managed_source_name(const ManagedSettings *m) {
    if (!m->root) return NULL;
    return m->file && m->dropins ? "Enterprise managed settings (file + drop-ins)"
         : m->file ? "Enterprise managed settings (file)" : "Enterprise managed settings (drop-ins)";
}

int managed_flag(const ManagedSettings *m, const char *key) { return j_as_bool(j_obj_get(m->root, key), 0); }

int managed_locks(const ManagedSettings *m, const char *surface) {
    const JVal *v = j_obj_get(m->root, "strictPluginOnlyCustomization");
    for (size_t i = 0; i < j_arr_len(v); i++)
        if (!strcmp(j_as_str(j_arr_get(v, i), ""), surface)) return 1;
    return v && v->t == J_BOOL && v->boolean;
}

int managed_start(void) {
    const ManagedSettings *m = managed_settings(0);
    if (!m->fatal) return 0;
    fprintf(stderr, "fdx: the managed settings of this machine cannot be used, so fdx does not start.\n%s"
                    "Ask whoever administers this machine.\n", m->fatal);
    return -1;
}

/* ---- marketplaces ---- */

static const char *str(const JVal *o, const char *key) { return j_as_str(j_obj_get(o, key), ""); }

static int is(const JVal *o, const char *kind) { return !strcmp(str(o, "source"), kind); }

/* An entry of one of the two lists: NULL, or what is wrong with it. */
static const char *market_wrong(const JVal *e) {
    static const struct { const char *kind, *need; } KIND[] = {
        { "github", "repo" }, { "git", "url" }, { "url", "url" }, { "npm", "package" }, { "file", "path" },
        { "directory", "path" }, { "hostPattern", "hostPattern" }, { "pathPattern", "pathPattern" }, { "skills-dir", NULL },
    };
    for (size_t i = 0; i < sizeof KIND / sizeof *KIND; i++) {
        if (!is(e, KIND[i].kind)) continue;
        if (KIND[i].need && !*str(e, KIND[i].need)) return "a field is missing";
        const char *repo = is(e, "github") ? str(e, "repo") : "", *star = strchr(repo, '*'), *slash = strchr(repo, '/');
        if (star && (!slash || slash == repo || strcmp(slash, "/*"))) return "the only pattern is owner/*";
        return NULL;
    }
    return "no such source";
}

static const char *pattern_of(const JVal *e) {
    return is(e, "hostPattern") ? str(e, "hostPattern") : is(e, "pathPattern") ? str(e, "pathPattern") : NULL;
}

static void repair_markets(Load *l, JVal *root) {
    static const char *const NAME[] = { "strictKnownMarketplaces", "blockedMarketplaces" };
    JVal *alias = j_obj_take(root, "allowedMarketplaces");
    if (alias && !j_obj_get(root, NAME[0])) j_obj_set(root, NAME[0], alias);
    else j_free(alias);
    for (int allows = 1, i = 0; i < 2; i++, allows = 0) {
        JVal *v = j_obj_get(root, NAME[i]);
        if (!v) continue;
        if (v->t != J_ARR) {
            invalid(l, "", NAME[i], allows ? "it counts as an empty list" : "it is left out");
            if (allows) j_obj_set(root, NAME[i], j_arr());
            else j_free(j_obj_take(root, NAME[i]));
            continue;
        }
        JVal *good = j_arr();
        for (size_t k = 0; k < v->n; k++) {
            const char *wrong = market_wrong(v->items[k]), *pattern = pattern_of(v->items[k]);
            int broken = !wrong && pattern && hooks_js_regex(pattern, "") < 0;
            char *why = !wrong && !broken ? NULL
                      : xstrdupf("entry %zu %s: %s", k + 1, broken && !allows ? "blocks nothing" : "is left out",
                                 wrong ? wrong : "fdx cannot evaluate its pattern");
            if (why) invalid(l, "", NAME[i], why);
            free(why);
            if (!wrong && (!broken || !allows)) j_arr_add(good, copy(v->items[k]));
        }
        j_obj_set(root, NAME[i], good);
    }
    JVal *on = j_obj_get(root, "enabledPlugins");
    for (size_t i = 0; on && on->t == J_OBJ && i < on->n;) {
        if (on->items[i]->t == J_BOOL) { i++; continue; }
        invalid(l, "enabledPlugins", on->keys[i], "it is left out");
        j_free(j_obj_take(on, on->keys[i]));
    }
    if (on && on->t != J_OBJ) {
        invalid(l, "", "enabledPlugins", "it is left out");
        j_free(j_obj_take(root, "enabledPlugins"));
    }
}

/* The host of an address that git or fdx fetches from, in small letters. With
 * `wide` also of host:path, which git may read in another way. */
static void host_of(const char *url, int wide, char out[256], const char **rest) {
    const char *scheme = strstr(url, "://"), *from = scheme ? scheme + 3 : url;
    size_t n = strcspn(from, scheme ? "/?#\\" : ":");
    *out = 0;
    if (rest) *rest = url;
    if (!scheme && (!from[n] || memchr(from, '/', n))) return;
    const char *at = NULL;
    for (size_t i = 0; i < n; i++) if (from[i] == '@') at = from + i;
    if (!scheme && !at && !wide) return;
    if (rest) *rest = from + n + !scheme;
    if (at) { n -= (size_t)(at + 1 - from); from = at + 1; }
    const char *port = scheme && *from != '[' ? memchr(from, ':', n) : NULL;
    if (port) n = (size_t)(port - from);
    if (n >= 256) return;
    for (size_t i = 0; i < n; i++) out[i] = (char)tolower((unsigned char)from[i]);
    out[n] = 0;
}

/* One spelling for all addresses of a repository (malloc'd): host/path. */
static char *plain_repo(const JVal *s) {
    if (is(s, "github")) {
        char *r = xstrdupf("github.com/%s", str(s, "repo"));
        for (char *c = r; *c; c++) *c = (char)tolower((unsigned char)*c);
        return r;
    }
    char host[256];
    const char *rest, *url = str(s, "url");
    host_of(url, 1, host, &rest);
    rest += strspn(rest, "/");
    if (!strcmp(host, "www.github.com") || !strcmp(host, "ssh.github.com")) snprintf(host, sizeof host, "github.com");
    Sb b;
    sb_init(&b);
    sb_addf(&b, "%s/", host);
    int hub = !strcmp(host, "github.com");
    for (const char *c = rest; *c && *c != '#' && *c != '?'; c++) {
        if (*c == '/' && b.s[b.len - 1] == '/') continue;
        sb_addch(&b, hub ? (char)tolower((unsigned char)*c) : *c);
    }
    while (b.len > 1 && b.s[b.len - 1] == '/') b.s[--b.len] = 0;
    if (b.len > 4 && !strcmp(b.s + b.len - 4, ".git")) b.s[b.len -= 4] = 0;
    return b.s;
}

static int same_text(const JVal *a, const JVal *b, const char *key) {
    const JVal *x = j_obj_get(a, key), *y = j_obj_get(b, key);
    return !x || !y ? x == y : x->t == J_STR && y->t == J_STR && !strcmp(x->str, y->str);
}

static int fetched(const JVal *s) { return is(s, "github") || is(s, "git") || is(s, "url"); }

static int by_pattern(const JVal *e, const JVal *s, int wide) {
    char host[256] = "";
    if (is(e, "pathPattern")) return (is(s, "file") || is(s, "directory")) && hooks_js_regex(str(e, "pathPattern"), str(s, "path")) > 0;
    if (!fetched(s)) return 0;
    if (is(s, "github")) snprintf(host, sizeof host, "github.com");
    else host_of(str(s, "url"), wide, host, NULL);
    return *host && hooks_js_regex(str(e, "hostPattern"), host) > 0;
}

/* exactly this source, as one wrote it */
static int allows(const JVal *e, const JVal *s) {
    if (pattern_of(e)) return by_pattern(e, s, 0);
    if (strcmp(str(e, "source"), str(s, "source"))) return 0;
    if (is(e, "file") || is(e, "directory")) return same_text(e, s, "path");
    if (is(e, "url")) return same_text(e, s, "url");
    if (is(e, "npm")) return same_text(e, s, "package");
    if (is(e, "git")) return same_text(e, s, "url") && same_text(e, s, "ref") && same_text(e, s, "path");
    if (!is(e, "github") || !same_text(e, s, "ref")) return 0;
    const char *repo = str(e, "repo"), *star = strchr(repo, '*');
    if (!star) return same_text(e, s, "repo") && same_text(e, s, "path");
    return !strncmp(repo, str(s, "repo"), (size_t)(star - repo)) && (!j_obj_get(e, "path") || same_text(e, s, "path"));
}

/* the same repository, however it is written */
static int blocks(const JVal *e, const JVal *s) {
    if (pattern_of(e)) return by_pattern(e, s, 1);
    if (!fetched(e)) return !is(e, "skills-dir") && allows(e, s);
    if (!fetched(s)) return 0;
    if ((j_obj_get(e, "ref") && !same_text(e, s, "ref")) || (j_obj_get(e, "path") && !same_text(e, s, "path"))) return 0;
    char *mine = plain_repo(e), *theirs = plain_repo(s);
    size_t n = strlen(mine);
    int hit = str_ends_with(mine, "/*") ? !strncmp(mine, theirs, n - 1) : !strcmp(mine, theirs);
    free(mine);
    free(theirs);
    return hit;
}

static int names_skills_dir(const JVal *list) {
    for (size_t i = 0; i < j_arr_len(list); i++) if (is(j_arr_get(list, i), "skills-dir")) return 1;
    return 0;
}

char *managed_market_refused(const ManagedSettings *m, const char *market, const JVal *source) {
    const JVal *strict = j_obj_get(m->root, "strictKnownMarketplaces"), *no = j_obj_get(m->root, "blockedMarketplaces");
    int blocked = 0, others = 0, allowed = !strict;
    for (size_t i = 0; i < j_arr_len(no); i++) {
        others |= !is(j_arr_get(no, i), "skills-dir");
        blocked |= source && blocks(j_arr_get(no, i), source);
    }
    blocked |= others && !source && !strict;
    for (size_t i = 0; !blocked && !allowed && source && i < j_arr_len(strict); i++) allowed = allows(j_arr_get(strict, i), source);
    if (blocked) return xstrdupf("Marketplace \"%s\" is blocked by enterprise policy", market);
    return allowed ? NULL : xstrdupf("Marketplace \"%s\" is not in the allowed marketplace list", market);
}

int managed_plugin(const ManagedSettings *m, const char *id) {
    const JVal *v = j_obj_get(j_obj_get(m->root, "enabledPlugins"), id);
    return v ? j_as_bool(v, 0) : -1;
}

int managed_skills_plugins(const ManagedSettings *m) {
    static const char *const SURFACE[] = { "skills", "agents", "hooks", "mcp" };
    const JVal *strict = j_obj_get(m->root, "strictKnownMarketplaces");
    for (int i = 0; i < 4; i++) if (managed_locks(m, SURFACE[i])) return 0;
    return !names_skills_dir(j_obj_get(m->root, "blockedMarketplaces")) && (!strict || names_skills_dir(strict));
}

int managed_plugin_hooks(const ManagedSettings *m, const char *id) {
    return !managed_flag(m, "allowManagedHooksOnly") || managed_plugin(m, id) == 1;
}

int managed_no_command_plugins(const ManagedSettings *m) {
    return j_as_bool(j_obj_get(m->root, "disableCommandPluginSources"), managed_flag(m, "allowManagedHooksOnly"));
}

int managed_options(int agents, int mcp, int strict_mcp, int plugins) {
    const ManagedSettings *m = managed_settings(0);
    const char *env = getenv("CLAUDE_CODE_PLUGIN_DIRS");
    int folders = env && env[strspn(env, ":")];
    if (managed_flag(m, "disableSideloadFlags") && (agents || mcp || plugins || folders)) {
        const struct { int given; const char *name; } BY[] = {
            { agents, "--agents" }, { mcp, "--mcp-config" }, { plugins, "--plugin-dir" }, { folders, "CLAUDE_CODE_PLUGIN_DIRS" },
        };
        Sb names;
        sb_init(&names);
        for (size_t i = 0; i < sizeof BY / sizeof *BY; i++)
            if (BY[i].given) sb_addf(&names, "%s%s", names.len ? ", " : "", BY[i].name);
        fprintf(stderr, "fdx: %s cannot be used on this machine: the managed settings turn it off "
                        "(disableSideloadFlags)%s\n",
                names.s, folders ? ". Unset the variable CLAUDE_CODE_PLUGIN_DIRS" : "");
        sb_free(&names);
        return -1;
    }
    if (m->mcp && (mcp || strict_mcp)) {
        fprintf(stderr, "fdx: You cannot dynamically configure MCP servers when an enterprise MCP config is present "
                        "(%s, managed-mcp.json)\n", mcp ? "--mcp-config" : "--strict-mcp-config");
        return -1;
    }
    return 0;
}
