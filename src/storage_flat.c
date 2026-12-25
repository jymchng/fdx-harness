/* fdx - storage_flat.c: dependency-free persistence backend.
 * A single length-prefixed session file per project, rewritten atomically on
 * flush. Used when SQLite is unavailable at build time (see Makefile). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "storage.h"
#include "util.h"
#include "events.h"

#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <pthread.h>

static char PATH_[1200] = "";
static char G_NS[80] = "";
static int DIRTY = 0, STOPPED = 0;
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
void storage_stop(void) { STOPPED = 1; }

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
        fprintf(f, "M %d %d %ld %zu %d\n", m->id, (int)m->type, (long)m->ts, strlen(content),
                m->type == MSG_ACTIVITY ? (int)m->act.status : -1);
        fwrite(content, 1, strlen(content), f);
        fputc('\n', f);
        if (m->act.detail) {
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
    if (a->summary) {
        fprintf(f, "S %d %zu\n", a->summary_from, strlen(a->summary));
        fwrite(a->summary, 1, strlen(a->summary), f);
        fputc('\n', f);
    }
}

static void rewrite_locked(void) {
    if (!G_MGR) return;
    const char *path = session_path();
    char tmp[1300];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fprintf(f, "FDXSESSION1\nP %zu\n%s\n", strlen(G_MGR->root), G_MGR->root);
    for (size_t i = 0; i < G_MGR->n; i++)
        write_agent(f, G_MGR->a[i]);
    fprintf(f, "END\n");
    fclose(f);
    rename(tmp, path);
    DIRTY = 0;
}

void storage_flush(void) {
    pthread_mutex_lock(&MX);
    if (DIRTY && !STOPPED) rewrite_locked();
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
void storage_save_summary(Agent *a) { storage_save_agent(a); }   /* the file is written in one go */
void storage_delete_message(Agent *a, int id) { (void)id; storage_save_agent(a); }
void storage_clear_agent(Agent *a) {
    if (a && a->mgr) G_MGR = a->mgr;
    pthread_mutex_lock(&MX);
    DIRTY = 1;
    pthread_mutex_unlock(&MX);
}

/* --- loading --- */
static char *read_payload(FILE *f, size_t len) {
    /* a damaged length must not ask for more than the file holds */
    struct stat st;
    long at = ftell(f);
    size_t left = at >= 0 && fstat(fileno(f), &st) == 0 && st.st_size > at
                  ? (size_t)(st.st_size - at) : 0;
    if (len > left) len = left;
    char *buf = xmalloc(len + 1);
    size_t rd = fread(buf, 1, len, f);
    buf[rd] = 0;
    return buf;
}

/* The folder that the file belongs to, after its line "P <length>" */
static char *read_project(FILE *f, const char *line) {
    size_t len = 0;
    if (sscanf(line, "P %zu", &len) != 1) return xstrdup("");
    char *root = read_payload(f, len);
    fgetc(f);
    return root;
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
        if (line[0] == 'P') {
            free(read_project(f, line));
        } else if (line[0] == 'A') {
            int id, status; long created, updated;
            size_t nl, tl;
            if (sscanf(line, "A %d %d %ld %ld %zu %zu", &id, &status, &created, &updated, &nl, &tl) != 6 ||
                id < 0 || id == INT_MAX) continue;
            char *name = read_payload(f, nl);
            fgetc(f); /* newline between name and task payloads */
            char *task = read_payload(f, tl);
            fgetc(f); /* newline */
            cur = mgr_create_idle(m, task);
            cur->id = id;
            snprintf(cur->name, sizeof cur->name, "%s", name);
            AgentStatus st = (AgentStatus)status;
            if (st == AG_WORKING || st == AG_WAITING || status < AG_IDLE || status > AG_STOPPED)
                st = AG_STOPPED;
            cur->status = st;
            cur->created = (time_t)created;
            cur->updated = (time_t)updated;
            if (id >= m->next_id) m->next_id = id + 1;
            free(name); free(task);
            cur_msg = NULL;
        } else if (line[0] == 'M' && cur) {
            int id, type, status = -1; long ts; size_t len;
            /* a file of an earlier fdx has no status */
            if (sscanf(line, "M %d %d %ld %zu %d", &id, &type, &ts, &len, &status) < 4 ||
                id < 0 || id == INT_MAX) continue;
            char *content = read_payload(f, len);
            fgetc(f);
            Msg *msg = NULL;
            switch (type) {
                case MSG_USER: msg = conv_add_user(&cur->conv, content, NULL, 0); break;
                case MSG_AGENT: msg = conv_add_agent(&cur->conv); msg_append(msg, content, strlen(content)); break;
                case MSG_ACTIVITY: 
                    if (status == ACT_RUNNING) status = ACT_FAIL;     /* it ended with its session */
                    if (status < ACT_PENDING || status > ACT_FAIL) status = ACT_DONE;
                    msg = conv_add_activity(&cur->conv, content, "", (ActStatus)status);
                    break;
                case MSG_ERROR: msg = conv_add_error(&cur->conv, content); break;
                case MSG_THINKING: msg = conv_add_thinking(&cur->conv, content); break;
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
            /* it belongs to the message before it */
            if (cur->conv.n) msg_set_detail(cur->conv.msgs[cur->conv.n - 1], detail);
            free(detail);
        } else if (line[0] == 'S' && cur) {
            int from; size_t len;
            if (sscanf(line, "S %d %zu", &from, &len) != 2) continue;
            free(cur->summary);
            cur->summary = read_payload(f, len);
            cur->summary_from = from;
            fgetc(f);
        } else if (line[0] == 'X' && cur && cur_msg) {
            char idbuf[64]; size_t lines, len;
            if (sscanf(line, "X %63s %zu %zu", idbuf, &lines, &len) != 3) continue;
            char *content = read_payload(f, len);
            fgetc(f);
            Attachment *at = att_new(idbuf, content);
            at->lines = lines;
            cur_msg->atts = xrealloc(cur_msg->atts, (cur_msg->natt + 1) * sizeof *cur_msg->atts);
            cur_msg->atts[cur_msg->natt++] = at;
            cur_msg->own_atts = 1;
            free(content);
        }
    }
    fclose(f);
    int n = (int)m->n;
    pthread_mutex_unlock(&MX);
    return n;
}

/* --- listing persisted conversations (resume picker, --continue) --- */
static int cmp_stored(const void *a, const void *b) {
    const StoredSession *x = a, *y = b;
    if (x->last_active != y->last_active) return x->last_active < y->last_active ? 1 : -1;
    return strcmp(x->id, y->id);
}

/* parse one session file into a summary; 0 = ok. *project (may be NULL)
 * receives the folder it names, if it names one. */
static int read_session_summary(const char *path, const char *id, StoredSession *out,
                                char **project) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char hdr[64];
    if (!fgets(hdr, sizeof hdr, f) || strncmp(hdr, "FDXSESSION1", 11) != 0) {
        fclose(f);
        return -1;
    }
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", id);
    char line[512];
    int first_agent = 1;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "END", 3) == 0) break;
        if (line[0] == 'P') {
            char *root = read_project(f, line);
            if (project && !*project) *project = root;
            else free(root);
        } else if (line[0] == 'A') {
            int aid, status; long created, updated;
            size_t nl, tl;
            if (sscanf(line, "A %d %d %ld %ld %zu %zu", &aid, &status,
                       &created, &updated, &nl, &tl) != 6) continue;
            char *name = read_payload(f, nl);
            fgetc(f);
            char *task = read_payload(f, tl);
            fgetc(f);
            if (first_agent) {
                snprintf(out->title, sizeof out->title, "%s",
                         task[0] ? task : name);
                first_agent = 0;
            }
            if (updated > out->last_active) out->last_active = updated;
            free(name); free(task);
        } else if (line[0] == 'M') {
            int mid, type; long ts; size_t len;
            if (sscanf(line, "M %d %d %ld %zu", &mid, &type, &ts, &len) != 4) continue;
            char *content = read_payload(f, len);
            fgetc(f);
            if (content[0] && type != MSG_SYSTEM && type != MSG_THINKING) {
                /* one-line preview of the last message for the picker */
                size_t w = 0;
                for (size_t k = 0; content[k] && w < sizeof out->preview - 1; k++) {
                    char ch = content[k];
                    out->preview[w++] = (ch == '\n' || ch == '\r' || ch == '\t') ? ' ' : ch;
                }
                out->preview[w] = 0;
            }
            free(content);
            out->msg_count++;
            if (ts > out->last_active) out->last_active = ts;
        } else if (line[0] == 'S') {
            int from; size_t len;
            if (sscanf(line, "S %d %zu", &from, &len) != 2) continue;
            char *summary = read_payload(f, len);
            fgetc(f);
            free(summary);
        } else if (line[0] == 'D') {
            size_t len;
            if (sscanf(line, "D %zu", &len) != 1) continue;
            char *d = read_payload(f, len);
            fgetc(f);
            free(d);
        } else if (line[0] == 'X') {
            char idbuf[64]; size_t lines, len;
            if (sscanf(line, "X %63s %zu %zu", idbuf, &lines, &len) != 3) continue;
            char *c = read_payload(f, len);
            fgetc(f);
            free(c);
        }
    }
    fclose(f);
    return 0;
}

int storage_list_sessions(const char *project_root, StoredSession **out, size_t *n) {
    if (out) *out = NULL;
    if (n) *n = 0;
    if (!out || !n) return -1;

    char *home = fs_home_dir(), *dir = path_join(home, ".local/share/fdx/sessions"), want[17] = "";
    free(home);
    if (project_root) snprintf(want, sizeof want, "%016llx", (unsigned long long)hash_str(project_root));

    size_t cnt = 0;
    char **names = fs_list_dir(dir, &cnt);
    StoredSession *v = NULL;
    size_t nv = 0, cap = 0;
    for (size_t i = 0; names && i < cnt; i++) {
        /* <16 hex characters of the project>-<id>.fdx */
        const char *nm = names[i];
        size_t l = strlen(nm);
        if (l <= 17 + 4 || nm[16] != '-' || strcmp(nm + l - 4, ".fdx") != 0) continue;
        if (project_root && strncmp(nm, want, 16) != 0) continue;
        char id[64], hash[17], *root = NULL;
        if (l - 17 - 4 >= sizeof id) continue;
        snprintf(id, sizeof id, "%.*s", (int)(l - 17 - 4), nm + 17);

        char *path = path_join(dir, nm);
        StoredSession s;
        int ok = read_session_summary(path, id, &s, &root) == 0;
        free(path);
        if (ok && !project_root) {
            snprintf(hash, sizeof hash, "%016llx", (unsigned long long)hash_str(root ? root : ""));
            ok = root && !strncmp(hash, nm, 16);
        }
        if (ok) snprintf(s.project, sizeof s.project, "%s", project_root ? project_root : root);
        free(root);
        if (!ok) continue;
        if (nv == cap) {
            cap = cap ? cap * 2 : 8;
            v = xrealloc(v, cap * sizeof *v);
        }
        v[nv++] = s;
    }
    if (names) fs_free_list(names, cnt);
    free(dir);
    if (nv > 1) qsort(v, nv, sizeof *v, cmp_stored);
    *out = v;
    *n = nv;
    return (int)nv;
}

char *storage_read_text(const char *project_root, const char *id, size_t max) {
    char *home = fs_home_dir();
    char *path = xstrdupf("%s/.local/share/fdx/sessions/%016llx-%s.fdx", home,
                          (unsigned long long)hash_str(project_root), id);
    FILE *f = fopen(path, "rb");
    free(path);
    free(home);
    char line[512];
    if (!f) return NULL;
    if (!fgets(line, sizeof line, f) || strncmp(line, "FDXSESSION1", 11) != 0) { fclose(f); return NULL; }
    Sb b;
    sb_init(&b);
    /* every record says how many bytes follow it: 0, 1 or 2 texts */
    while (fgets(line, sizeof line, f) && strncmp(line, "END", 3) != 0) {
        int x, type; long t;
        size_t len = 0, more = 0;
        char word[64];
        if (line[0] == 'P') { free(read_project(f, line)); continue; }
        if (sscanf(line, "M %d %d %ld %zu", &x, &type, &t, &len) == 4) {
            char *content = read_payload(f, len);
            fgetc(f);
            conv_text_add(&b, type, content);
            free(content);
            continue;
        }
        if (sscanf(line, "A %d %d %ld %ld %zu %zu", &x, &type, &t, &t, &len, &more) == 6) {
            free(read_payload(f, len));
            fgetc(f);
            len = more;
        } else if (sscanf(line, "S %d %zu", &x, &len) != 2 && sscanf(line, "D %zu", &len) != 1 &&
                   sscanf(line, "X %63s %zu %zu", word, &more, &len) != 3) continue;
        free(read_payload(f, len));
        fgetc(f);
    }
    fclose(f);
    return conv_text_end(&b, max);
}

size_t storage_find_projects(const char *id, char ***out) {
    *out = NULL;
    char *home = fs_home_dir();
    char *dir = path_join(home, ".local/share/fdx/sessions");
    free(home);
    size_t cnt = 0, n = 0;
    char **names = fs_list_dir(dir, &cnt);
    for (size_t i = 0; names && i < cnt; i++) {
        /* <16 hex characters of the project>-<id>.fdx */
        size_t idl = strlen(id);
        if (strlen(names[i]) != 17 + idl + 4 || names[i][16] != '-' ||
            strncmp(names[i] + 17, id, idl) != 0 || strcmp(names[i] + 17 + idl, ".fdx") != 0) continue;
        char *path = path_join(dir, names[i]), *root = NULL, hash[17];
        StoredSession s;
        int ok = read_session_summary(path, id, &s, &root) == 0 && s.msg_count > 0 && root;
        if (ok) {
            snprintf(hash, sizeof hash, "%016llx", (unsigned long long)hash_str(root));
            ok = !strncmp(hash, names[i], 16);
        }
        free(path);
        if (!ok) { free(root); continue; }
        *out = xrealloc(*out, (n + 1) * sizeof **out);
        (*out)[n++] = root;
    }
    if (names) fs_free_list(names, cnt);
    free(dir);
    return n;
}

int storage_copy_session(const char *project_root, const char *from,
                         const char *to_root, const char *to) {
    char *home = fs_home_dir();
    char *src = xstrdupf("%s/.local/share/fdx/sessions/%016llx-%s.fdx", home,
                         (unsigned long long)hash_str(project_root), from);
    char *dst = xstrdupf("%s/.local/share/fdx/sessions/%016llx-%s.fdx", home,
                         (unsigned long long)hash_str(to_root), to);
    char *tmp = xstrdupf("%s.tmp", dst);
    free(home);
    char *data = NULL;
    size_t len = 0;
    int rc = -1;
    if (fs_read_file(src, &data, &len) == 0) {
        /* the first line stays; the folder behind it is another one */
        const char *body = memchr(data, '\n', len), *stop = data + len;
        body = body ? body + 1 : stop;
        Sb b; sb_init(&b);
        sb_addn(&b, data, (size_t)(body - data));
        sb_addf(&b, "P %zu\n%s\n", strlen(to_root), to_root);
        size_t skip = 0;
        const char *nl = memchr(body, '\n', (size_t)(stop - body));
        if (nl && sscanf(body, "P %zu", &skip) == 1 && skip < (size_t)(stop - nl) - 1)
            body = nl + 1 + skip + 1;
        sb_addn(&b, body, (size_t)(stop - body));
        rc = fs_write_file(tmp, b.s, b.len) == 0 && rename(tmp, dst) == 0 ? 0 : -1;
        if (rc != 0) remove(tmp);
        sb_free(&b);
        free(data);
    }
    free(src);
    free(dst);
    free(tmp);
    return rc;
}

int storage_delete_session(const char *project_root, const char *id) {
    char *home = fs_home_dir();
    char *path = xstrdupf("%s/.local/share/fdx/sessions/%016llx-%s.fdx", home,
                          (unsigned long long)hash_str(project_root), id);
    int rc = remove(path);
    free(path);
    free(home);
    return rc;
}
