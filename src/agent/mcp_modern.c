/* fdx - mcp_modern.c: see mcp_modern.h.
 * https://modelcontextprotocol.io/specification/2026-07-28 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mcp_modern.h"
#include "../util.h"

#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define FIELD "io.modelcontextprotocol/"
#define OLDER_DAYS 7
#define SAFE_INTEGER 9007199254740991.0

int mcp_speaks(const JVal *versions) {
    int older = 0;
    for (size_t i = 0; i < j_arr_len(versions); i++) {
        const char *v = j_as_str(j_arr_get(versions, i), "");
        if (!strcmp(v, MCP_MODERN)) return MCP_SPEAKS_MODERN;
        if (strlen(v) == 10 && isdigit((unsigned char)*v) && strcmp(v, MCP_MODERN) < 0) older = 1;
    }
    return older ? MCP_SPEAKS_OLDER : MCP_SPEAKS_NONE;
}

int mcp_negotiation(void) {
    const char *how = getenv("MCP_PROTOCOL_NEGOTIATION"), *sdk = getenv("MCP_SDK_GENERATION");
    if ((sdk && !strcmp(sdk, "v1")) || (how && !strcmp(how, "legacy"))) return -1;
    return how && !strcmp(how, "auto");
}

JVal *mcp_client_can(void) {
    JVal *can = j_obj(), *modes = j_obj();
    j_obj_set(modes, "form", j_obj());
    j_obj_set(modes, "url", j_obj());
    j_obj_set(can, "elicitation", modes);
    j_obj_set(can, "roots", j_obj());
    return can;
}

JVal *mcp_client_info(void) {
    JVal *o = j_obj();
    j_obj_set(o, "name", j_str("fdx"));
    j_obj_set(o, "version", j_str("2.0"));
    return o;
}

void mcp_modern_meta(JVal *params) {
    JVal *meta = j_obj_take(params, "_meta");
    if (!meta) meta = j_obj();
    j_obj_set(meta, FIELD "protocolVersion", j_str(MCP_MODERN));
    j_obj_set(meta, FIELD "clientInfo", mcp_client_info());
    j_obj_set(meta, FIELD "clientCapabilities", mcp_client_can());
    j_obj_set(params, "_meta", meta);
}

int mcp_modern_error(long code) { return code == -32020 || code == -32021 || code == -32022; }

/* ---- headers --------------------------------------------------------- */

/* A value that a header cannot hold as it is goes as =?base64?...?= */
static char *header_line(const char *name, const char *value) {
    size_t n = strlen(value);
    int plain = !n || (value[0] != ' ' && value[0] != '\t' && value[n - 1] != ' ' && value[n - 1] != '\t');
    for (size_t i = 0; i < n && plain; i++) {
        unsigned char c = (unsigned char)value[i];
        plain = c == '\t' || (c >= 0x20 && c < 0x7f);
    }
    if (n >= 11 && !strncmp(value, "=?base64?", 9) && !strcmp(value + n - 2, "?=")) plain = 0;
    if (plain) return xstrdupf("%s: %s", name, value);
    char *b64 = base64_encode((const unsigned char *)value, n), *line = xstrdupf("%s: =?base64?%s?=", name, b64);
    free(b64);
    return line;
}

typedef struct { char name[128]; const JVal *value; } Mirrored;
typedef struct { Mirrored v[MCP_MAX_MIRRORED]; int n; const char *problem; } Mirror;

static int token(const char *s) {
    if (!*s) return 0;
    for (; *s; s++) if (!isalnum((unsigned char)*s) && !strchr("!#$%&'*+-.^_`|~", *s)) return 0;
    return 1;
}

/* An annotation at a place where no value can be told: a mistake. A property
 * may have that name itself, so the keys of `properties` are no keywords. */
static int elsewhere(const JVal *v, int names, int depth) {
    if (!v || depth > 40) return 0;
    for (size_t i = 0; i < v->n; i++) {
        const char *key = v->t == J_OBJ ? v->keys[i] : "";
        if (v->t == J_OBJ && !names) {
            if (!strcmp(key, "x-mcp-header")) return 1;
            if (!strcmp(key, "default") || !strcmp(key, "const") || !strcmp(key, "enum") || !strcmp(key, "examples")) continue;
        }
        int maps = !names && (!strcmp(key, "properties") || !strcmp(key, "$defs") || !strcmp(key, "definitions") ||
                              !strcmp(key, "patternProperties") || !strcmp(key, "dependentSchemas"));
        if (elsewhere(v->items[i], maps, depth + 1)) return 1;
    }
    return 0;
}

/* Along `properties` only; the arguments are walked beside it. */
static void collect(Mirror *m, const JVal *schema, const JVal *args, int depth) {
    if (!schema || schema->t != J_OBJ || m->problem || depth > 40) return;
    for (size_t i = 0; i < schema->n && !m->problem; i++) {
        const JVal *v = schema->items[i];
        const char *key = schema->keys[i];
        if (!strcmp(key, "x-mcp-header")) {
            const char *name = j_as_str(v, ""), *type = j_as_str(j_obj_get(schema, "type"), "");
            if (!depth) m->problem = "it is not at a parameter";
            else if (!token(name) || strlen(name) >= sizeof m->v[0].name) m->problem = "its name cannot be one of a header";
            else if (strcmp(type, "string") && strcmp(type, "integer") && strcmp(type, "boolean"))
                m->problem = "its parameter is no string, integer or boolean";
            else if (m->n == MCP_MAX_MIRRORED) m->problem = "there are too many";
            for (int k = 0; k < m->n && !m->problem; k++)
                if (!strcasecmp(m->v[k].name, name)) m->problem = "two have the same name";
            if (m->problem) return;
            snprintf(m->v[m->n].name, sizeof m->v[0].name, "%s", name);
            m->v[m->n++].value = args;
        } else if (!strcmp(key, "properties")) {
            for (size_t k = 0; v->t == J_OBJ && k < v->n; k++)
                collect(m, v->items[k], args && args->t == J_OBJ ? j_obj_get(args, v->keys[k]) : NULL, depth + 1);
        } else if (strcmp(key, "default") && strcmp(key, "const") && strcmp(key, "enum") && strcmp(key, "examples") &&
                   elsewhere(v, !strcmp(key, "$defs") || !strcmp(key, "definitions") || !strcmp(key, "patternProperties") ||
                                !strcmp(key, "dependentSchemas"), depth + 1))
            m->problem = "it is at a place where fdx cannot tell its value";
    }
}

const char *mcp_mirrored_problem(const JVal *schema) {
    Mirror m = { .n = 0 };
    collect(&m, schema, NULL, 0);
    return m.problem;
}

int mcp_modern_headers(const char *method, const JVal *params, const char *schema_json, char **hs, int max) {
    int n = 0, call = !strcmp(method, "tools/call");
    if (n < max) hs[n++] = header_line("Mcp-Method", method);
    const char *name = call || !strcmp(method, "prompts/get") ? j_as_str(j_obj_get(params, "name"), NULL)
                     : !strcmp(method, "resources/read") ? j_as_str(j_obj_get(params, "uri"), NULL) : NULL;
    if (name && n < max) hs[n++] = header_line("Mcp-Name", name);
    JVal *schema = call && schema_json ? j_parse(schema_json, strlen(schema_json)) : NULL;
    Mirror m = { .n = 0 };
    collect(&m, schema, j_obj_get(params, "arguments"), 0);
    for (int i = 0; i < m.n && !m.problem && n < max; i++) {
        const JVal *v = m.v[i].value;
        char text[40], head[160];
        const char *say = NULL;
        if (v && v->t == J_STR) say = v->str;
        else if (v && v->t == J_BOOL) say = v->boolean ? "true" : "false";
        else if (v && v->t == J_NUM && v->num >= -SAFE_INTEGER && v->num <= SAFE_INTEGER) {
            snprintf(text, sizeof text, "%.0f", v->num);
            if (strtod(text, NULL) == v->num) say = text;
        }
        if (!say) continue;
        snprintf(head, sizeof head, "Mcp-Param-%s", m.v[i].name);
        hs[n++] = header_line(head, say);
    }
    j_free(schema);
    return n;
}

/* ---- servers that are bad at being asked ----------------------------- */

static pthread_mutex_t older_mx = PTHREAD_MUTEX_INITIALIZER;

static char *older_path(void) {
    char *home = fs_home_dir(), *path = path_join(home, ".config/fdx/mcp-older.json");
    free(home);
    return path;
}

/* FNV-1a: the command can hold a key, so it is not written down */
static void older_key(const char *what, char key[20]) {
    uint64_t h = 14695981039346656037ull;
    for (; *what; what++) h = (h ^ (unsigned char)*what) * 1099511628211ull;
    snprintf(key, 20, "%016llx", (unsigned long long)h);
}

static int fresh(const JVal *when) {
    double age = difftime(time(NULL), (time_t)j_as_num(when, 0));
    return age >= 0 && age < OLDER_DAYS * 86400.0;
}

static JVal *older_read(const char *path) {
    char *text = NULL;
    size_t n = 0;
    JVal *all = fs_read_file(path, &text, &n) == 0 ? j_parse(text, n) : NULL;
    free(text);
    if (all && all->t == J_OBJ) return all;
    j_free(all);
    return j_obj();
}

int mcp_older_known(const char *what) {
    char key[20], *path = older_path();
    older_key(what, key);
    JVal *all = older_read(path);
    const JVal *when = j_obj_get(all, key);
    int known = when && fresh(when);
    j_free(all);
    free(path);
    return known;
}

void mcp_older_note(const char *what) {
    char key[20], *path = older_path(), *tmp = xstrdupf("%s.%d.tmp", path, (int)getpid());
    older_key(what, key);
    pthread_mutex_lock(&older_mx);
    JVal *old = older_read(path), *all = j_obj();
    for (size_t i = 0; i < old->n; i++)
        if (fresh(old->items[i])) j_obj_set(all, old->keys[i], j_num(j_as_num(old->items[i], 0)));
    j_obj_set(all, key, j_num((double)time(NULL)));
    char *text = j_dump(all), *dir = xstrdup(path);
    *strrchr(dir, '/') = 0;
    fs_mkdir_p(dir);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        size_t n = strlen(text);
        int ok = write(fd, text, n) == (ssize_t)n;
        if (close(fd) != 0 || !ok || rename(tmp, path) != 0) unlink(tmp);
    }
    pthread_mutex_unlock(&older_mx);
    free(dir);
    free(text);
    j_free(all);
    j_free(old);
    free(tmp);
    free(path);
}
