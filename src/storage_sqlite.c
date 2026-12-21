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
    "  content TEXT, line_count INTEGER);";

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
    char sql[2048];
    snprintf(sql, sizeof sql,
             "INSERT OR REPLACE INTO agents (id,project_path,name,task,status,created_at,updated_at)"
             " VALUES (%d,'%s','%s','%s',%d,%ld,%ld);",
             a->id, PROJ, name, task, (int)a->status,
             (long)a->created, (long)a->updated);
    sqlite3_exec(DB, sql, NULL, NULL, NULL);
    free(task); free(name);
    pthread_mutex_unlock(&MX);
}

static void upsert_message(Agent *a, Msg *m) {
    if (!DB || !a || !m) return;
    char *content = esc(m->type == MSG_ACTIVITY ? m->act.summary : m->text);
    char *detail = m->type == MSG_ACTIVITY ? esc(m->act.detail) : xstrdup("");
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
    if (!DB || !a || !m) return;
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
    if (!DB || !a || !m) return;
    pthread_mutex_lock(&MX);
    upsert_message(a, m);
    pthread_mutex_unlock(&MX);
}

void storage_save_attachment(Agent *a, Msg *m, Attachment *at) {
    if (!a || !m || !at) return;
    storage_save_message(a, m); /* attachments ride along with their message */
}

void storage_clear_agent(Agent *a) {
    if (!DB) return;
    pthread_mutex_lock(&MX);
    size_t need = strlen(PROJ) * 3 + 512;
    char *sql = xmalloc(need);
    snprintf(sql, need,
             "DELETE FROM messages WHERE agent_id=%d AND project_path='%s';"
             "DELETE FROM attachments WHERE agent_id=%d AND project_path='%s';"
             "DELETE FROM agents WHERE id=%d AND project_path='%s';",
             a->id, PROJ, a->id, PROJ, a->id, PROJ);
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
        default: m = conv_add_system(&a->conv, content); break;
    }
    if (m) { m->id = id; m->ts = (time_t)ts; }
    if (a->conv.next_msg_id <= id) a->conv.next_msg_id = id + 1;
    lc->cur = a;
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

    int n = (int)m->n;
    pthread_mutex_unlock(&MX);
    return n;
}
