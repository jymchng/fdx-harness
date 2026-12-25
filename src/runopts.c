/* fdx - runopts.c: what the command line changes for one run (see runopts.h). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runopts.h"
#include "agent/effort.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static RunOptions G = { .sources = SETTINGS_ALL };

const RunOptions *run_options(void) { return &G; }

static const char *text_of(const JVal *doc, const char *key) {
    const char *s = j_as_str(j_obj_get(doc, key), "");
    return *s ? s : NULL;
}

int run_options_set(const char *json) {
    RunOptions n = { .sources = SETTINGS_ALL };
    if (json && *json) {
        n.doc = j_parse(json, strlen(json));
        if (!n.doc || n.doc->t != J_OBJ) { j_free(n.doc); return -1; }
        n.text = xstrdup(json);
        n.settings = j_obj_get(n.doc, "settings");
        n.mcp = j_obj_get(n.doc, "mcp");
        n.tools = j_obj_get(n.doc, "tools");
        n.sources = (unsigned)j_as_long(j_obj_get(n.doc, "sources"), SETTINGS_ALL);
        n.bare = j_as_bool(j_obj_get(n.doc, "bare"), 0);
        n.safe = j_as_bool(j_obj_get(n.doc, "safe"), 0);
        n.plain = n.bare || n.safe;
        n.strict_mcp = n.bare || j_as_bool(j_obj_get(n.doc, "strictMcp"), 0);
        n.no_commands = j_as_bool(j_obj_get(n.doc, "noCommands"), 0);
        /* as documented, a bare run keeps no prompt unless it is told to */
        n.rebuild_prompt = !j_as_bool(j_obj_get(n.doc, "promptSnapshot"), !n.bare);
        n.system = text_of(n.doc, "system");
        n.append = text_of(n.doc, "append");
        n.max_budget = j_as_num(j_obj_get(n.doc, "maxBudgetUsd"), 0);
        n.schema = j_obj_get(n.doc, "jsonSchema");
        n.fallback = j_obj_get(n.doc, "fallbackModel");
        n.agents = j_obj_get(n.doc, "agents");
        n.agent = text_of(n.doc, "agent");
        n.prompt_tool = text_of(n.doc, "promptTool");
        n.unjudged = j_obj_get(n.doc, "unjudged");
        n.hook_events = j_as_bool(j_obj_get(n.doc, "hookEvents"), 0);
        n.subagent_text = j_as_bool(j_obj_get(n.doc, "subagentText"), 0);
        n.no_prompts = j_as_bool(j_obj_get(n.doc, "noPrompts"), 0);
        n.plugin_dirs = j_obj_get(n.doc, "pluginDirs");
        n.effort = effort_parse(j_as_str(j_obj_get(n.doc, "effort"), ""));
        n.compact_window = j_as_long(j_obj_get(n.doc, "compactWindow"), 0);
        n.debug_file = text_of(n.doc, "debugFile");
        const JVal *debug = j_obj_get(n.doc, "debug");
        n.debug = debug || n.debug_file ? j_as_str(debug, "") : NULL;
        n.no_save = j_as_bool(j_obj_get(n.doc, "noSave"), 0);
        if (n.safe) n.mcp = n.agents = n.plugin_dirs = NULL;     /* additions, too */
        n.setup = text_of(n.doc, "setup");
        n.init_only = j_as_bool(j_obj_get(n.doc, "initOnly"), 0);
    }
    free(G.text);
    j_free(G.doc);
    G = n;
    return 0;
}

char *run_debug_path(const char *id) {
    if (G.debug_file) return xstrdup(G.debug_file);
    const char *at = getenv("CLAUDE_CODE_DEBUG_LOGS_DIR");
    size_t n = at ? strlen(at) : 0;
    if (n && at[n - 1] != '/' && !fs_is_dir(at)) return xstrdup(at);
    char *home = fs_home_dir();
    char *path = n ? xstrdupf("%s/%s.txt", at, id) : xstrdupf("%s/.fdx/debug/%s.txt", home, id);
    free(home);
    return path;
}

int run_debug_begin(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
    return fd < 0 ? -1 : 0;
}

int run_tool_offered(const char *name) {
    static const char *const BARE[] = { "Bash", "Read", "Edit", NULL };
    if (!name || !strncmp(name, "mcp__", 5)) return 1;
    if ((G.no_commands || G.plain) && !strcasecmp(name, "Skill")) return 0;
    if (G.tools) {
        for (size_t i = 0; i < j_arr_len(G.tools); i++)
            if (!strcasecmp(j_as_str(j_arr_get(G.tools, i), ""), name)) return 1;
        return 0;
    }
    if (!G.bare) return 1;
    for (int i = 0; BARE[i]; i++) if (!strcasecmp(BARE[i], name)) return 1;
    return 0;
}

char *run_read_file(const char *path, size_t max, char *why, size_t whyn) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        snprintf(why, whyn, "%s", strerror(errno));
        if (fd >= 0) close(fd);
        return NULL;
    }
    if (!S_ISREG(st.st_mode)) {
        snprintf(why, whyn, "not a regular file");
        close(fd);
        return NULL;
    }
    Sb b; sb_init(&b);
    sb_add(&b, "");
    char buf[16384];
    ssize_t n;
    while (b.len <= max && (n = read(fd, buf, sizeof buf)) != 0) {
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            snprintf(why, whyn, "%s", strerror(errno));
            close(fd);
            sb_free(&b);
            return NULL;
        }
        sb_addn(&b, buf, (size_t)n);
    }
    close(fd);
    int binary = b.len && memchr(b.s, 0, b.len) != NULL;
    if (b.len > max || binary) {
        if (binary) snprintf(why, whyn, "not a text file");
        else snprintf(why, whyn, "larger than %zu MB", max >> 20);
        sb_free(&b);
        return NULL;
    }
    return b.s ? b.s : xstrdup("");
}

/* ---- the system prompt of a conversation ---- */

static pthread_mutex_t P_mx = PTHREAD_MUTEX_INITIALIZER;
static struct {
    char path[1300];         /* the record, "" = this process has none */
    char *system, *append;   /* in force */
    int kept;                /* they came from the record, not from this run */
    unsigned version;
} P;

static void beside(const char *project, const char *id, const char *what, char *out, size_t n) {
    char *home = fs_home_dir();
    snprintf(out, n, "%s/.local/share/fdx/sessions/%016llx-%s.%s", home,
             (unsigned long long)hash_str(project), id, what);
    free(home);
}

void run_prompt_path(const char *project, const char *id, char *out, size_t n) { beside(project, id, "prompt", out, n); }

void run_tools_path(const char *project, const char *id, char *out, size_t n) { beside(project, id, "tools", out, n); }

static JVal *record_read(const char *path) {
    char why[200];
    char *s = run_read_file(path, 32u << 20, why, sizeof why);
    JVal *o = s ? j_parse(s, strlen(s)) : NULL;
    free(s);
    return o;
}

/* what this run was given, written down for the next one */
static void record_write(void) {
    if (!P.path[0] || G.rebuild_prompt || G.no_save) return;
    if (!G.system && !G.append) { unlink(P.path); return; }
    JVal *o = j_obj();
    if (G.system) j_obj_set(o, "system", j_str(G.system));
    if (G.append) j_obj_set(o, "append", j_str(G.append));
    char *s = j_dump(o), dir[1300], tmp[1320];
    j_free(o);
    snprintf(dir, sizeof dir, "%s", P.path);
    *strrchr(dir, '/') = 0;
    fs_mkdir_p(dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", P.path);
    if (fs_write_file(tmp, s, strlen(s)) != 0 || chmod(tmp, 0600) != 0 || rename(tmp, P.path) != 0)
        unlink(tmp);
    free(s);
}

static void in_force(const char *system, const char *append, int kept) {
    free(P.system);
    free(P.append);
    P.system = system ? xstrdup(system) : NULL;
    P.append = append ? xstrdup(append) : NULL;
    P.kept = kept;
    P.version++;
}

void run_prompt_open(const char *project, const char *id, int begun) {
    pthread_mutex_lock(&P_mx);
    run_prompt_path(project, id, P.path, sizeof P.path);
    if (begun && !G.rebuild_prompt) {
        JVal *o = record_read(P.path);
        in_force(text_of(o, "system"), text_of(o, "append"), 1);
        j_free(o);
    } else {
        in_force(G.system, G.append, 0);
        if (!begun) record_write();
    }
    pthread_mutex_unlock(&P_mx);
}

void run_prompt_renew(void) {
    pthread_mutex_lock(&P_mx);
    if (P.kept) in_force(G.system, G.append, 0);
    record_write();
    pthread_mutex_unlock(&P_mx);
}

unsigned run_prompt_texts(char **system, char **append) {
    pthread_mutex_lock(&P_mx);
    /* no conversation was opened: the texts of the run themselves */
    const char *s = P.version ? P.system : G.system, *a = P.version ? P.append : G.append;
    *system = s ? xstrdup(s) : NULL;
    *append = a ? xstrdup(a) : NULL;
    unsigned v = P.version;
    pthread_mutex_unlock(&P_mx);
    return v;
}

unsigned run_prompt_version(void) {
    pthread_mutex_lock(&P_mx);
    unsigned v = P.version;
    pthread_mutex_unlock(&P_mx);
    return v;
}

static int same(const char *a, const char *b) { return !strcmp(a ? a : "", b ? b : ""); }

int run_prompt_kept(const char *project, const char *id) {
    if ((!G.system && !G.append) || G.rebuild_prompt) return 0;
    char path[1300];
    run_prompt_path(project, id, path, sizeof path);
    JVal *o = record_read(path);
    int kept = !same(text_of(o, "system"), G.system) || !same(text_of(o, "append"), G.append);
    j_free(o);
    return kept;
}
