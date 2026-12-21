/* fdx - storage_flat.c: dependency-free persistence backend.
 * A single length-prefixed session file per project, rewritten atomically on
 * flush. Used when SQLite is unavailable at build time (see Makefile). */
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

static char PATH_[1200] = "";
static char G_NS[80] = "";
static int DIRTY = 0;
static pthread_mutex_t MX = PTHREAD_MUTEX_INITIALIZER;

static AgentMgr *G_MGR = NULL; /* set by load; used to rewrite the file */

void storage_set_namespace(const char *ns) {
    snprintf(G_NS, sizeof G_NS, "%s", ns ? ns : "");
    PATH_[0] = 0;   /* recompute on next use */
}

int storage_open(const char *project_root) {
    (void)project_root;
    return 0;
}
void storage_close(void) { storage_flush(); }

static const char *session_path(void) {
    if (!PATH_[0]) {
        char *home = fs_home_dir();
        char dir[1024];
        snprintf(dir, sizeof dir, "%s/.local/share/fdx/sessions", home);
        fs_mkdir_p(dir);
        if (G_NS[0])
            snprintf(PATH_, sizeof PATH_, "%s/%016llx-%s.fdx", dir,
                     (unsigned long long)hash_str(G_MGR ? G_MGR->root : "unknown"), G_NS);
        else
            snprintf(PATH_, sizeof PATH_, "%s/%016llx.fdx", dir,
                     (unsigned long long)hash_str(G_MGR ? G_MGR->root : "unknown"));
        free(home);
    }
    return PATH_;
}

static void write_agent(FILE *f, Agent *a) {
    const char *name = a->name;
    const char *task = a->task ? a->task : "";
    fprintf(f, "A %d %d %ld %ld %zu %zu\n", a->id, (int)a->status,
            (long)a->created, (long)a->updated, strlen(name), strlen(task));
    fwrite(name, 1, strlen(name), f);
    fputc('\n', f);
    fwrite(task, 1, strlen(task), f);
    fputc('\n', f);

    for (size_t i = 0; i < a->conv.n; i++) {
        Msg *m = a->conv.msgs[i];
        const char *content = m->type == MSG_ACTIVITY ? m->act.summary : m->text;
        if (!content) content = "";
        fprintf(f, "M %d %d %ld %zu\n", m->id, (int)m->type, (long)m->ts, strlen(content));
        fwrite(content, 1, strlen(content), f);
        fputc('\n', f);
        if (m->type == MSG_ACTIVITY && m->act.detail) {
            fprintf(f, "D %zu\n", strlen(m->act.detail));
            fwrite(m->act.detail, 1, strlen(m->act.detail), f);
            fputc('\n', f);
        }
        for (size_t k = 0; k < m->natt; k++) {
            Attachment *at = m->atts[k];
            fprintf(f, "X %s %zu %zu\n", at->id, at->lines, strlen(at->content));
            fwrite(at->content, 1, strlen(at->content), f);
            fputc('\n', f);
        }
    }
}

static void rewrite_locked(void) {
    if (!G_MGR) return;
    const char *path = session_path();
    char tmp[1300];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fprintf(f, "FDXSESSION1\n");
    for (size_t i = 0; i < G_MGR->n; i++)
        write_agent(f, G_MGR->a[i]);
    fprintf(f, "END\n");
    fclose(f);
    rename(tmp, path);
    DIRTY = 0;
}

void storage_flush(void) {
    pthread_mutex_lock(&MX);
    if (DIRTY) rewrite_locked();
    pthread_mutex_unlock(&MX);
}

void storage_save_agent(Agent *a) {
    pthread_mutex_lock(&MX);
    if (!G_MGR && a && a->mgr) G_MGR = a->mgr;
    DIRTY = 1;
    pthread_mutex_unlock(&MX);
}

void storage_save_message(Agent *a, Msg *m) {
    (void)m;
    pthread_mutex_lock(&MX);
    if (!G_MGR && a && a->mgr) G_MGR = a->mgr;
    DIRTY = 1;
    pthread_mutex_unlock(&MX);
}
void storage_note_activity(Agent *a, Msg *m) {
    (void)m;
    if (a && a->mgr) G_MGR = a->mgr;
    pthread_mutex_lock(&MX);
    DIRTY = 1;
    pthread_mutex_unlock(&MX);
}
void storage_save_attachment(Agent *a, Msg *m, Attachment *at) {
    (void)a; (void)m; (void)at;
    pthread_mutex_lock(&MX);
    DIRTY = 1;
    pthread_mutex_unlock(&MX);
}
void storage_clear_agent(Agent *a) {
    if (a && a->mgr) G_MGR = a->mgr;
    pthread_mutex_lock(&MX);
    DIRTY = 1;
    pthread_mutex_unlock(&MX);
}

/* --- loading --- */
static char *read_payload(FILE *f, size_t len) {
    char *buf = xmalloc(len + 1);
    size_t rd = fread(buf, 1, len, f);
    buf[rd] = 0;
    return buf;
}

int storage_load(AgentMgr *m) {
    pthread_mutex_lock(&MX);
    G_MGR = m;
    FILE *f = fopen(session_path(), "rb");
    if (!f) { pthread_mutex_unlock(&MX); return 0; }
    char hdr[64];
    if (!fgets(hdr, sizeof hdr, f) || strncmp(hdr, "FDXSESSION1", 11) != 0) {
        fclose(f);
        pthread_mutex_unlock(&MX);
        return 0;
    }
    char line[512];
    Agent *cur = NULL;
    Msg *cur_msg = NULL;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "END", 3) == 0) break;
        if (line[0] == 'A') {
            int id, status; long created, updated;
            size_t nl, tl;
            if (sscanf(line, "A %d %d %ld %ld %zu %zu", &id, &status, &created, &updated, &nl, &tl) != 6) continue;
            char *name = read_payload(f, nl);
            fgetc(f); /* newline between name and task payloads */
            char *task = read_payload(f, tl);
            fgetc(f); /* newline */
            cur = mgr_create_idle(m, task);
            cur->id = id;
            snprintf(cur->name, sizeof cur->name, "%s", name);
            AgentStatus st = (AgentStatus)status;
            if (st == AG_WORKING || st == AG_WAITING) st = AG_STOPPED;
            cur->status = st;
            cur->created = (time_t)created;
            cur->updated = (time_t)updated;
            if (id >= m->next_id) m->next_id = id + 1;
            free(name); free(task);
            cur_msg = NULL;
        } else if (line[0] == 'M' && cur) {
            int id, type; long ts; size_t len;
            if (sscanf(line, "M %d %d %ld %zu", &id, &type, &ts, &len) != 4) continue;
            char *content = read_payload(f, len);
            fgetc(f);
            Msg *msg = NULL;
            switch (type) {
                case MSG_USER: msg = conv_add_user(&cur->conv, content, NULL, 0); break;
                case MSG_AGENT: msg = conv_add_agent(&cur->conv); msg_append(msg, content, strlen(content)); break;
                case MSG_ACTIVITY: msg = conv_add_activity(&cur->conv, content, "", ACT_DONE); break;
                case MSG_ERROR: msg = conv_add_error(&cur->conv, content); break;
                default: msg = conv_add_system(&cur->conv, content); break;
            }
            msg->id = id;
            msg->ts = (time_t)ts;
            if (id >= cur->conv.next_msg_id) cur->conv.next_msg_id = id + 1;
            cur_msg = (type == MSG_ACTIVITY) ? NULL : msg;
            free(content);
        } else if (line[0] == 'D' && cur) {
            size_t len;
            if (sscanf(line, "D %zu", &len) != 1) continue;
            char *detail = read_payload(f, len);
            fgetc(f);
            /* attach to last activity message */
            for (size_t i = cur->conv.n; i > 0; i--) {
                Msg *mm = cur->conv.msgs[i - 1];
                if (mm->type == MSG_ACTIVITY) { free(mm->act.detail); mm->act.detail = xstrdup(detail); break; }
            }
            free(detail);
        } else if (line[0] == 'X' && cur && cur_msg) {
            char idbuf[64]; size_t lines, len;
            if (sscanf(line, "X %63s %zu %zu", idbuf, &lines, &len) != 3) continue;
            char *content = read_payload(f, len);
            fgetc(f);
            Attachment *at = att_new(idbuf, content);
            at->lines = lines;
            cur_msg->atts = xrealloc(cur_msg->atts, (cur_msg->natt + 1) * sizeof *cur_msg->atts);
            cur_msg->atts[cur_msg->natt++] = at;
            free(content);
        }
    }
    fclose(f);
    int n = (int)m->n;
    pthread_mutex_unlock(&MX);
    return n;
}
