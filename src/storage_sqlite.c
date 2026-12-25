/* fdx - storage_sqlite.c: SQLite persistence backend (PRD section 21).
 * Tables: agents, messages, attachments — per the PRD's suggested schema,
 * scoped to the current project path. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "storage.h"
#include "util.h"
#include "events.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <sqlite3.h>

static sqlite3 *DB = NULL;
static pthread_mutex_t MX = PTHREAD_MUTEX_INITIALIZER;
static char PROJ[1024] = "";
static char G_NS[80] = "";

static const char *SCHEMA =
    "CREATE TABLE IF NOT EXISTS agents ("
    "  id INTEGER, project_path TEXT, name TEXT, task TEXT, status INTEGER,"
    "  created_at INTEGER, updated_at INTEGER,"
    "  PRIMARY KEY (id, project_path));"
    "CREATE TABLE IF NOT EXISTS messages ("
    "  id INTEGER, agent_id INTEGER, project_path TEXT, type INTEGER,"
    "  content TEXT, detail TEXT, status INTEGER, created_at INTEGER,"
    "  PRIMARY KEY (agent_id, id, project_path));"
    "CREATE TABLE IF NOT EXISTS attachments ("
    "  id TEXT, agent_id INTEGER, message_id INTEGER, project_path TEXT,"
    "  content TEXT, line_count INTEGER);"
    "CREATE TABLE IF NOT EXISTS summaries ("
    "  agent_id INTEGER, project_path TEXT, from_id INTEGER, content TEXT,"
    "  PRIMARY KEY (agent_id, project_path));";

static char *esc(const char *s) {
    if (!s) return xstrdup("");
    size_t n = strlen(s);
    char *r = xmalloc(n * 2 + 1);
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\'') r[j++] = '\'';
        r[j++] = s[i];
    }
    r[j] = 0;
    return r;
}

void storage_set_namespace(const char *ns) {
    snprintf(G_NS, sizeof G_NS, "%s", ns ? ns : "");
}

int storage_open(const char *project_root) {
    pthread_mutex_lock(&MX);
    if (G_NS[0]) snprintf(PROJ, sizeof PROJ, "%s::%s", project_root, G_NS);
    else snprintf(PROJ, sizeof PROJ, "%s", project_root);
    char *home = fs_home_dir();
    char dir[1024];
    snprintf(dir, sizeof dir, "%s/.local/share/fdx", home);
    fs_mkdir_p(dir);
    char path[1100];
    snprintf(path, sizeof path, "%s/fdx.db", dir);
    free(home);
    int rc = sqlite3_open(path, &DB);
    if (rc == SQLITE_OK) rc = sqlite3_exec(DB, SCHEMA, NULL, NULL, NULL);
    pthread_mutex_unlock(&MX);
    return rc == SQLITE_OK ? 0 : -1;
}

void storage_close(void) {
    pthread_mutex_lock(&MX);
    if (DB) sqlite3_close(DB);
    DB = NULL;
    pthread_mutex_unlock(&MX);
}

void storage_stop(void) { storage_close(); }     /* without a database every save does nothing */

void storage_flush(void) { /* SQLite writes immediately; nothing to flush */ }

static AgentStatus normalize_status(int st) {
    if (st == AG_WORKING || st == AG_WAITING) return AG_STOPPED; /* executions don't survive restarts */
    return (AgentStatus)st;
}

void storage_save_agent(Agent *a) {
    if (!DB) return;
    pthread_mutex_lock(&MX);
    char *task = esc(a->task);
    char *name = esc(a->name);
    char *sql = xstrdupf(        /* the task may be a whole prompt */
             "INSERT OR REPLACE INTO agents (id,project_path,name,task,status,created_at,updated_at)"
             " VALUES (%d,'%s','%s','%s',%d,%ld,%ld);",
             a->id, PROJ, name, task, (int)a->status,
             (long)a->created, (long)a->updated);
    sqlite3_exec(DB, sql, NULL, NULL, NULL);
    free(sql);
    free(task); free(name);
    pthread_mutex_unlock(&MX);
}

static void upsert_message(Agent *a, Msg *m) {
    if (!DB || !a || !m) return;
    char *content = esc(m->type == MSG_ACTIVITY ? m->act.summary : m->text);
    char *detail = esc(m->act.detail);
    int status = m->type == MSG_ACTIVITY ? (int)m->act.status : -1;
    char *big = xmalloc(strlen(content) * 2 + strlen(detail) * 2 + 512);
    snprintf(big, strlen(content) * 2 + strlen(detail) * 2 + 1024,
             "INSERT OR REPLACE INTO messages (id,agent_id,project_path,type,content,detail,status,created_at)"
             " VALUES (%d,%d,'%s',%d,'%s','%s',%d,%ld);",
             m->id, a->id, PROJ, (int)m->type, content, detail, status, (long)m->ts);
    sqlite3_exec(DB, big, NULL, NULL, NULL);
    free(big);
    free(content); free(detail);
}

void storage_save_message(Agent *a, Msg *m) {
    if (!DB || !a || !m || a->id < 0) return;      /* < 0: of a hook, kept nowhere */
    pthread_mutex_lock(&MX);
    upsert_message(a, m);
    /* persist its attachments idempotently: replace all rows of this message
     * first so repeated saves never duplicate rows (load appends per row) */
    {
        char *pre = xmalloc(strlen(PROJ) * 2 + 256);
        snprintf(pre, strlen(PROJ) * 2 + 256,
                 "DELETE FROM attachments WHERE agent_id=%d AND message_id=%d AND project_path='%s';",
                 a->id, m->id, PROJ);
        sqlite3_exec(DB, pre, NULL, NULL, NULL);
        free(pre);
    }
    for (size_t i = 0; i < m->natt; i++) {
        Attachment *at = m->atts[i];
        char *content = esc(at->content);
        char *id = esc(at->id);
        char *big = xmalloc(strlen(content) * 2 + 512);
        snprintf(big, strlen(content) * 2 + 1024,
                 "INSERT OR REPLACE INTO attachments (id,agent_id,message_id,project_path,content,line_count)"
                 " VALUES ('%s',%d,%d,'%s','%s',%zu);",
                 id, a->id, m->id, PROJ, content, at->lines);
        sqlite3_exec(DB, big, NULL, NULL, NULL);
        free(big); free(content); free(id);
    }
    pthread_mutex_unlock(&MX);
}

void storage_note_activity(Agent *a, Msg *m) {
    if (!DB || !a || !m || a->id < 0) return;
    pthread_mutex_lock(&MX);
    upsert_message(a, m);
    pthread_mutex_unlock(&MX);
}

void storage_save_attachment(Agent *a, Msg *m, Attachment *at) {
    if (!a || !m || !at) return;
    storage_save_message(a, m); /* attachments ride along with their message */
}

void storage_save_summary(Agent *a) {
    if (!DB || !a) return;
    pthread_mutex_lock(&MX);
    char *text = esc(a->summary);
    char *sql = a->summary
        ? xstrdupf("INSERT OR REPLACE INTO summaries (agent_id,project_path,from_id,content)"
                   " VALUES (%d,'%s',%d,'%s');", a->id, PROJ, a->summary_from, text)
        : xstrdupf("DELETE FROM summaries WHERE agent_id=%d AND project_path='%s';", a->id, PROJ);
    sqlite3_exec(DB, sql, NULL, NULL, NULL);
    free(sql);
    free(text);
    pthread_mutex_unlock(&MX);
}

void storage_clear_agent(Agent *a) {
    if (!DB) return;
    pthread_mutex_lock(&MX);
    size_t need = strlen(PROJ) * 4 + 512;
    char *sql = xmalloc(need);
    snprintf(sql, need,
             "DELETE FROM messages WHERE agent_id=%d AND project_path='%s';"
             "DELETE FROM attachments WHERE agent_id=%d AND project_path='%s';"
             "DELETE FROM summaries WHERE agent_id=%d AND project_path='%s';"
             "DELETE FROM agents WHERE id=%d AND project_path='%s';",
             a->id, PROJ, a->id, PROJ, a->id, PROJ, a->id, PROJ);
    sqlite3_exec(DB, sql, NULL, NULL, NULL);
    free(sql);
    pthread_mutex_unlock(&MX);
}

static int load_cb_agents(void *ud, int argc, char **argv, char **col) {
    AgentMgr *m = ud;
    (void)argc; (void)col;
    if (argc < 7) return 0;
    int id = atoi(argv[0]);
    const char *name = argv[1], *task = argv[2];
    int status = atoi(argv[3]);
    long created = atol(argv[4]), updated = atol(argv[5]);
    Agent *a = mgr_create_idle(m, task);
    a->id = id;
    snprintf(a->name, sizeof a->name, "%s", name ? name : "agent");
    a->status = normalize_status(status);
    a->created = (time_t)created;
    a->updated = (time_t)updated;
    if (id >= m->next_id) m->next_id = id + 1;
    return 0;
}

typedef struct { AgentMgr *m; Agent *cur; } LoadCtx;

static int load_cb_msgs(void *ud, int argc, char **argv, char **col) {
    LoadCtx *lc = ud;
    (void)argc; (void)col;
    if (argc < 7) return 0;
    int agent_id = atoi(argv[1]);
    Agent *a = mgr_by_id(lc->m, agent_id);
    if (!a) return 0;
    int id = atoi(argv[0]);
    int type = atoi(argv[2]);
    const char *content = argv[3] ? argv[3] : "";
    const char *detail = argv[4] ? argv[4] : "";
    int status = atoi(argv[5]);
    long ts = atol(argv[6]);
    Msg *m = NULL;
    switch (type) {
        case MSG_USER: m = conv_add_user(&a->conv, content, NULL, 0); break;
        case MSG_AGENT: m = conv_add_agent(&a->conv); msg_append(m, content, strlen(content)); break;
        case MSG_ACTIVITY:
            m = conv_add_activity(&a->conv, content, detail,
                                  status >= 0 ? (ActStatus)status : ACT_DONE);
            if (m->act.status == ACT_RUNNING) m->act.status = ACT_FAIL;
            break;
        case MSG_ERROR: m = conv_add_error(&a->conv, content); break;
        case MSG_THINKING: m = conv_add_thinking(&a->conv, content); break;
        default: m = conv_add_system(&a->conv, content); msg_set_detail(m, detail); break;
    }
    if (m) { m->id = id; m->ts = (time_t)ts; }
    if (a->conv.next_msg_id <= id) a->conv.next_msg_id = id + 1;
    lc->cur = a;
    return 0;
}

static int load_cb_summary(void *ud, int argc, char **argv, char **col) {
    (void)col;
    Agent *a = argc >= 3 && argv[0] && argv[1] && argv[2] ? mgr_by_id(ud, atoi(argv[0])) : NULL;
    if (!a) return 0;
    free(a->summary);
    a->summary = xstrdup(argv[2]);
    a->summary_from = atoi(argv[1]);
    return 0;
}

static int load_cb_atts(void *ud, int argc, char **argv, char **col) {
    LoadCtx *lc = ud;
    (void)argc; (void)col;
    if (argc < 5) return 0;
    int agent_id = atoi(argv[1]);
    int msg_id = atoi(argv[2]);
    Agent *a = mgr_by_id(lc->m, agent_id);
    if (!a) return 0;
    for (size_t i = a->conv.n; i > 0; i--) {
        Msg *m = a->conv.msgs[i - 1];
        if (m->id == msg_id) {
            Attachment *at = att_new(argv[0], argv[3]);
            at->lines = (size_t)atoi(argv[4]);
            m->atts = xrealloc(m->atts, (m->natt + 1) * sizeof *m->atts);
            m->atts[m->natt++] = at;
            m->dirty = 1;
            break;
        }
    }
    return 0;
}

int storage_load(AgentMgr *m) {
    if (!DB) return 0;
    pthread_mutex_lock(&MX);
    char sql[1200];
    snprintf(sql, sizeof sql,
             "SELECT id,name,task,status,created_at,updated_at,project_path"
             " FROM agents WHERE project_path='%s' ORDER BY id;", PROJ);
    sqlite3_exec(DB, sql, load_cb_agents, m, NULL);

    LoadCtx lc = { m, NULL };
    snprintf(sql, sizeof sql,
             "SELECT id,agent_id,type,content,detail,status,created_at"
             " FROM messages WHERE project_path='%s' ORDER BY agent_id,id;", PROJ);
    sqlite3_exec(DB, sql, load_cb_msgs, &lc, NULL);
    snprintf(sql, sizeof sql,
             "SELECT id,agent_id,message_id,content,line_count"
             " FROM attachments WHERE project_path='%s' ORDER BY agent_id,message_id;", PROJ);
    sqlite3_exec(DB, sql, load_cb_atts, &lc, NULL);

    snprintf(sql, sizeof sql,
             "SELECT agent_id,from_id,content FROM summaries WHERE project_path='%s';", PROJ);
    sqlite3_exec(DB, sql, load_cb_summary, m, NULL);

    int n = (int)m->n;
    pthread_mutex_unlock(&MX);
    return n;
}

/* --- listing persisted conversations (resume picker, --continue) ---
 * Uses a private connection: the listing must never disturb the open
 * store's namespace (PROJ) or its global handle. */
typedef struct {
    char path[1200];
    char title[512];
    long last_active;
    long msg_count;
    char preview[200];
} Agg;

typedef struct { Agg *v; size_t n, cap; } AggVec;

static Agg *agg_find(AggVec *g, const char *path) {
    for (size_t i = 0; i < g->n; i++)
        if (strcmp(g->v[i].path, path) == 0) return &g->v[i];
    return NULL;
}

static Agg *agg_get(AggVec *g, const char *path) {
    Agg *a = agg_find(g, path);
    if (a) return a;
    if (g->n == g->cap) {
        g->cap = g->cap ? g->cap * 2 : 8;
        g->v = xrealloc(g->v, g->cap * sizeof *g->v);
    }
    a = &g->v[g->n++];
    memset(a, 0, sizeof *a);
    snprintf(a->path, sizeof a->path, "%s", path);
    return a;
}

static int list_agents_cb(void *ud, int argc, char **argv, char **col) {
    (void)col;
    if (argc < 3 || !argv[0]) return 0;
    AggVec *g = ud;
    Agg *a = agg_get(g, argv[0]);
    if (!a->title[0] && argv[1]) snprintf(a->title, sizeof a->title, "%s", argv[1]);
    long upd = argv[2] ? atol(argv[2]) : 0;
    if (upd > a->last_active) a->last_active = upd;
    return 0;
}

static int list_msgs_cb(void *ud, int argc, char **argv, char **col) {
    (void)col;
    if (argc < 3 || !argv[0]) return 0;
    AggVec *g = ud;
    Agg *a = agg_get(g, argv[0]);
    a->msg_count += argv[1] ? atol(argv[1]) : 0;
    long ts = argv[2] ? atol(argv[2]) : 0;
    if (ts > a->last_active) a->last_active = ts;
    return 0;
}

static int list_preview_cb(void *ud, int argc, char **argv, char **col) {
    (void)col;
    if (argc < 2 || !argv[0] || !argv[1] || !argv[1][0]) return 0;
    Agg *a = agg_get(ud, argv[0]);
    size_t w = 0;
    for (size_t k = 0; argv[1][k] && w < sizeof a->preview - 1; k++) {
        char ch = argv[1][k];
        a->preview[w++] = (ch == '\n' || ch == '\r' || ch == '\t') ? ' ' : ch;
    }
    a->preview[w] = 0;
    return 0;
}

static int cmp_stored_sqlite(const void *a, const void *b) {
    const StoredSession *x = a, *y = b;
    if (x->last_active != y->last_active) return x->last_active < y->last_active ? 1 : -1;
    return strcmp(x->id, y->id);
}

int storage_list_sessions(const char *project_root, StoredSession **out, size_t *n) {
    if (out) *out = NULL;
    if (n) *n = 0;
    if (!out || !n) return -1;

    char *home = fs_home_dir();
    char path[1100];
    snprintf(path, sizeof path, "%s/.local/share/fdx/fdx.db", home);
    free(home);
    if (!fs_exists(path)) return 0;

    sqlite3 *db = NULL;
    if (sqlite3_open(path, &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return -1;
    }

    AggVec g;
    memset(&g, 0, sizeof g);
    sqlite3_exec(db,
        "SELECT project_path, task, updated_at FROM agents ORDER BY id;",
        list_agents_cb, &g, NULL);
    sqlite3_exec(db,
        "SELECT project_path, COUNT(*), MAX(created_at) FROM messages"
        " GROUP BY project_path;",
        list_msgs_cb, &g, NULL);
    sqlite3_exec(db,
        /* the last thing said; a notice (MSG_SYSTEM) and a thought (MSG_THINKING) are none */
        "SELECT project_path, content FROM messages WHERE type NOT IN (5, 6) ORDER BY project_path, id;",
        list_preview_cb, &g, NULL);
    sqlite3_close(db);

    char prefix[1300];
    int pl = project_root ? snprintf(prefix, sizeof prefix, "%s::", project_root) : 1;
    StoredSession *v = NULL;
    size_t nv = 0, cap = 0;
    if (pl > 0 && (size_t)pl < sizeof prefix) {
        for (size_t i = 0; i < g.n; i++) {
            Agg *a = &g.v[i];
            const char *id = a->path + pl;
            if (project_root) {
                if (strncmp(a->path, prefix, (size_t)pl) != 0) continue;
            } else {                            /* the id has no ':' */
                const char *colon = strrchr(a->path, ':');
                if (!colon || colon == a->path || colon[-1] != ':') continue;
                id = colon + 1;
            }
            if (!id[0]) continue;
            if (nv == cap) {
                cap = cap ? cap * 2 : 8;
                v = xrealloc(v, cap * sizeof *v);
            }
            memset(&v[nv], 0, sizeof v[nv]);
            snprintf(v[nv].id, sizeof v[nv].id, "%s", id);
            snprintf(v[nv].title, sizeof v[nv].title, "%s", a->title);
            snprintf(v[nv].preview, sizeof v[nv].preview, "%s", a->preview);
            snprintf(v[nv].project, sizeof v[nv].project, "%.*s", (int)(id - a->path - 2), a->path);
            v[nv].last_active = a->last_active;
            v[nv].msg_count = a->msg_count;
            nv++;
        }
    }
    free(g.v);
    if (nv > 1) qsort(v, nv, sizeof *v, cmp_stored_sqlite);
    *out = v;
    *n = nv;
    return (int)nv;
}

char *storage_read_text(const char *project_root, const char *id, size_t max) {
    char *home = fs_home_dir(), *path = path_join(home, ".local/share/fdx/fdx.db");
    char *key = xstrdupf("%s::%s", project_root, id);
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    Sb b;
    sb_init(&b);
    if (fs_exists(path) && sqlite3_open(path, &db) == SQLITE_OK &&
        sqlite3_prepare_v2(db, "SELECT type, content FROM messages WHERE project_path = ?1 ORDER BY agent_id, id;",
                           -1, &st, NULL) == SQLITE_OK &&
        sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC) == SQLITE_OK)
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *content = (const char *)sqlite3_column_text(st, 1);
            conv_text_add(&b, sqlite3_column_int(st, 0), content ? content : "");
        }
    sqlite3_finalize(st);
    if (db) sqlite3_close(db);
    free(key);
    free(path);
    free(home);
    return conv_text_end(&b, max);
}

size_t storage_find_projects(const char *id, char ***out) {
    *out = NULL;
    size_t n = 0;
    char *home = fs_home_dir();
    char *path = path_join(home, ".local/share/fdx/fdx.db");
    free(home);
    char *tail = xstrdupf("::%s", id);
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    if (fs_exists(path) && sqlite3_open(path, &db) == SQLITE_OK &&
        sqlite3_prepare_v2(db, "SELECT DISTINCT project_path FROM messages"
                               " WHERE substr(project_path, -length(?1)) = ?1;", -1, &st, NULL) == SQLITE_OK &&
        sqlite3_bind_text(st, 1, tail, -1, SQLITE_STATIC) == SQLITE_OK)
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *key = (const char *)sqlite3_column_text(st, 0);
            if (!key) continue;
            *out = xrealloc(*out, (n + 1) * sizeof **out);
            (*out)[n++] = xstrndup(key, strlen(key) - strlen(tail));
        }
    sqlite3_finalize(st);
    if (db) sqlite3_close(db);
    free(tail);
    free(path);
    return n;
}

int storage_copy_session(const char *project_root, const char *from,
                         const char *to_root, const char *to) {
    static const char *const COPY[] = {
        "INSERT INTO agents (id, project_path, name, task, status, created_at, updated_at)"
        " SELECT id, ?2, name, task, status, created_at, updated_at"
        " FROM agents WHERE project_path = ?1;",
        "INSERT INTO messages (id, agent_id, project_path, type, content, detail, status, created_at)"
        " SELECT id, agent_id, ?2, type, content, detail, status, created_at"
        " FROM messages WHERE project_path = ?1;",
        "INSERT INTO attachments (id, agent_id, message_id, project_path, content, line_count)"
        " SELECT id, agent_id, message_id, ?2, content, line_count"
        " FROM attachments WHERE project_path = ?1;",
        /* an earlier fdx had no such table */
        "CREATE TABLE IF NOT EXISTS summaries (agent_id INTEGER, project_path TEXT, from_id INTEGER,"
        " content TEXT, PRIMARY KEY (agent_id, project_path));",
        "INSERT INTO summaries (agent_id, project_path, from_id, content)"
        " SELECT agent_id, ?2, from_id, content FROM summaries WHERE project_path = ?1;",
    };
    char *home = fs_home_dir();
    char *path = path_join(home, ".local/share/fdx/fdx.db");
    free(home);
    sqlite3 *db = NULL;
    int ok = fs_exists(path) && sqlite3_open(path, &db) == SQLITE_OK;
    free(path);
    char *a = xstrdupf("%s::%s", project_root, from);
    char *b = xstrdupf("%s::%s", to_root, to);
    if (ok) {
        sqlite3_busy_timeout(db, 3000);        /* the original may be running */
        ok = sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) == SQLITE_OK;
        for (size_t i = 0; ok && i < sizeof COPY / sizeof *COPY; i++) {
            sqlite3_stmt *st = NULL;
            ok = sqlite3_prepare_v2(db, COPY[i], -1, &st, NULL) == SQLITE_OK &&
                 (!sqlite3_bind_parameter_count(st) ||
                  (sqlite3_bind_text(st, 1, a, -1, SQLITE_STATIC) == SQLITE_OK &&
                   sqlite3_bind_text(st, 2, b, -1, SQLITE_STATIC) == SQLITE_OK)) &&
                 sqlite3_step(st) == SQLITE_DONE;
            sqlite3_finalize(st);
        }
        if (sqlite3_exec(db, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL) != SQLITE_OK) ok = 0;
    }
    if (db) sqlite3_close(db);
    free(a);
    free(b);
    return ok ? 0 : -1;
}

int storage_delete_session(const char *project_root, const char *id) {
    static const char *const TABLES[] = { "messages", "attachments", "summaries", "agents" };
    char *home = fs_home_dir(), *path = path_join(home, ".local/share/fdx/fdx.db");
    free(home);
    sqlite3 *db = NULL;
    int ok = fs_exists(path) && sqlite3_open(path, &db) == SQLITE_OK;
    free(path);
    char *key = xstrdupf("%s::%s", project_root, id);
    if (ok) {
        sqlite3_busy_timeout(db, 3000);
        ok = sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) == SQLITE_OK;
        for (size_t i = 0; ok && i < sizeof TABLES / sizeof *TABLES; i++) {
            char sql[100];
            sqlite3_stmt *st = NULL;
            snprintf(sql, sizeof sql, "DELETE FROM %s WHERE project_path = ?1;", TABLES[i]);
            if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) continue;    /* an older fdx had fewer */
            ok = sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC) == SQLITE_OK && sqlite3_step(st) == SQLITE_DONE;
            sqlite3_finalize(st);
        }
        if (sqlite3_exec(db, ok ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL) != SQLITE_OK) ok = 0;
    }
    if (db) sqlite3_close(db);
    free(key);
    return ok ? 0 : -1;
}
