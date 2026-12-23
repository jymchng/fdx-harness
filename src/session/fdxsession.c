/* fdx - fdxsession.c: model-owned fdx sessions over Unix domain sockets. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "fdxsession.h"
#include "manager.h"
#include "../runtime/runtime.h"
#include "../ipc/json.h"
#include "../util.h"
#include "../log.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    char handle[FDXS_HANDLE_LEN + 1];
    char id[FDX_SESSION_ID_LEN + 1];
    char project[1024];
    char root[512];       /* private runtime base (0700) */
    char socket[700];     /* controller socket (0600) */
    pid_t pid;
    pid_t ssh_pid;        /* remote transport child (0 for local) */
    int remote;
    FdxIpcClient *cl;
    char last_event[64];
    long last_seq;
    int last_approval;
} Handle;

static Handle G[FDXS_MAX];
static pthread_mutex_t G_MX = PTHREAD_MUTEX_INITIALIZER;
static int G_INIT;

void fdxs_init(void) {
    pthread_mutex_lock(&G_MX);
    if (!G_INIT) { memset(G, 0, sizeof G); G_INIT = 1; }
    pthread_mutex_unlock(&G_MX);
}

/* ---- secure paths ---- */

static int ensure_dir(const char *path, char *err, size_t errn) {
    struct stat st;
    if (lstat(path, &st) == 0) {
        if (!S_ISDIR(st.st_mode) || st.st_uid != getuid() ||
            (st.st_mode & 0777) != 0700) {
            snprintf(err, errn, "unsafe directory %s (want 0700, owned)", path);
            return -1;
        }
        return 0;
    }
    if (mkdir(path, 0700) != 0) {
        snprintf(err, errn, "mkdir %s: %s", path, strerror(errno));
        return -1;
    }
    return 0;
}

/* Remove a private tree without ever following a symlink. */
static int rm_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) return unlink(path);
    DIR *d = opendir(path);
    if (!d) return -1;
    struct dirent *e;
    int rc = 0;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char child[1024];
        snprintf(child, sizeof child, "%s/%s", path, e->d_name);
        if (rm_tree(child) != 0) rc = -1;
    }
    closedir(d);
    if (rmdir(path) != 0) rc = -1;
    return rc;
}

int fdxs_check_socket(const char *path, char *err, size_t errn) {
    struct stat st;
    if (!path || lstat(path, &st) != 0) {
        snprintf(err, errn, "session socket is missing");
        return -1;
    }
    if (!S_ISSOCK(st.st_mode)) {
        snprintf(err, errn, "session path is not a socket");
        return -1;
    }
    if (st.st_uid != getuid()) {
        snprintf(err, errn, "session socket is owned by uid %u, not %u",
                 (unsigned)st.st_uid, (unsigned)getuid());
        return -1;
    }
    if ((st.st_mode & 0777) != 0600) {
        snprintf(err, errn, "session socket mode is %03o, not 0600",
                 (unsigned)(st.st_mode & 0777));
        return -1;
    }
    return 0;
}

static int wait_socket(const char *path, int timeout_ms, char *err, size_t errn) {
    int64_t deadline = now_ms() + timeout_ms;
    for (;;) {
        struct stat st;
        if (lstat(path, &st) == 0) return fdxs_check_socket(path, err, errn);
        if (now_ms() >= deadline) {
            snprintf(err, errn, "timed out waiting for the session socket");
            return -1;
        }
        msleep(20);
    }
}

/* The path check is not enough: ask the kernel who is on the other end. */
static int peer_uid_ok(FdxIpcClient *cl) {
    int fd = ipc_client_raw_fd(cl);
    if (fd < 0) return 0;
    struct ucred uc;
    socklen_t len = sizeof uc;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &uc, &len) != 0) return 0;
    return uc.uid == getuid();
}

/* Bounded before parsing: length, nesting depth and array count. */
int fdxs_args_allowed(const char *json, char *err, size_t errn) {
    if (!json) return 1;
    if (strlen(json) > FDXS_ARGS_MAX) {
        snprintf(err, errn, "arguments are larger than %d bytes", FDXS_ARGS_MAX);
        return 0;
    }
    int depth = 0, instr = 0, esc = 0;
    size_t arrays = 0;
    for (const char *p = json; *p; p++) {
        if (instr) {
            if (esc) esc = 0;
            else if (*p == '\\') esc = 1;
            else if (*p == '"') instr = 0;
            continue;
        }
        if (*p == '"') instr = 1;
        else if (*p == '{' || *p == '[') {
            if (++depth > FDXS_DEPTH_MAX) {
                snprintf(err, errn, "arguments nest deeper than %d", FDXS_DEPTH_MAX);
                return 0;
            }
            if (*p == '[' && ++arrays > FDXS_ARRAY_MAX) {
                snprintf(err, errn, "arguments hold more than %d arrays", FDXS_ARRAY_MAX);
                return 0;
            }
        } else if (*p == '}' || *p == ']') depth--;
    }
    return 1;
}

static void fill_rt(FdxRuntimeDir *rt, const char *base) {
    memset(rt, 0, sizeof *rt);
    snprintf(rt->base, sizeof rt->base, "%s", base);
    snprintf(rt->sockets, sizeof rt->sockets, "%s/sockets", base);
    snprintf(rt->sessions, sizeof rt->sessions, "%s/sessions", base);
    snprintf(rt->locks, sizeof rt->locks, "%s/locks", base);
    snprintf(rt->logs, sizeof rt->logs, "%s/logs", base);
}

/* ---- handle table ---- */

int fdxs_find(const char *handle) {
    if (!handle) return -1;
    pthread_mutex_lock(&G_MX);
    int found = -1;
    for (int i = 0; i < FDXS_MAX; i++)
        if (G[i].pid && !strcmp(G[i].handle, handle)) { found = i; break; }
    pthread_mutex_unlock(&G_MX);
    return found;
}

/* ---- spawn ---- */

int fdxs_local_spawn(const Config *cfg, const char *project, const char *task,
                     char *out_handle, size_t n, char *err, size_t errn) {
    fdxs_init();
    if (err && errn) err[0] = 0;
    if (!project || !*project) {
        snprintf(err, errn, "project is required");
        return -1;
    }
    char *real = realpath(project, NULL);
    struct stat pst;
    if (!real || stat(real, &pst) != 0 || !S_ISDIR(pst.st_mode)) {
        free(real);
        snprintf(err, errn, "project is not a directory");
        return -1;
    }
    char proj[1024];
    if (strlen(real) >= sizeof proj) {
        free(real);
        snprintf(err, errn, "project path is too long");
        return -1;
    }
    snprintf(proj, sizeof proj, "%s", real);
    free(real);

    FdxRuntimeDir main_rt;
    if (runtime_dir_init(&main_rt) != 0) {
        snprintf(err, errn, "runtime directory unavailable");
        return -1;
    }
    char id[FDX_SESSION_ID_LEN + 1];
    session_id_new(id);
    char root[512], hdir[512];
    int rl = snprintf(root, sizeof root, "%s/fdxsessions", main_rt.base);
    int hl = snprintf(hdir, sizeof hdir, "%s/%s", root, id);
    if (rl < 0 || (size_t)rl >= sizeof root || hl < 0 || (size_t)hl >= sizeof hdir) {
        snprintf(err, errn, "runtime path is too long for a private session");
        return -1;
    }
    if (ensure_dir(root, err, errn) != 0 || ensure_dir(hdir, err, errn) != 0) {
        rm_tree(hdir);
        return -1;
    }
    FdxRuntimeDir rt;
    fill_rt(&rt, hdir);
    if (ensure_dir(rt.sockets, err, errn) != 0 || ensure_dir(rt.sessions, err, errn) != 0 ||
        ensure_dir(rt.locks, err, errn) != 0 || ensure_dir(rt.logs, err, errn) != 0) {
        rm_tree(hdir);
        return -1;
    }

    SessionManager mgr;
    memset(&mgr, 0, sizeof mgr);
    mgr.cfg = cfg;
    mgr.rt = rt;
    char idout[FDX_SESSION_ID_LEN + 1] = "";
    int rc = smgr_start_id(&mgr, proj, task ? task : "", id, idout);
    if (rc != SMGR_OK) {
        snprintf(err, errn, "%s", smgr_strerror(rc));
        smgr_free(&mgr);
        rm_tree(hdir);
        return -1;
    }
    char sock[700];
    if (smgr_socket_path(&mgr, idout, sock, sizeof sock) != SMGR_OK) {
        snprintf(err, errn, "session socket validation failed");
        smgr_free(&mgr);
        rm_tree(hdir);
        return -1;
    }
    pid_t pid = 0;
    for (size_t i = 0; i < mgr.n; i++)
        if (!strcmp(mgr.v[i].id, idout)) pid = mgr.v[i].pid;
    smgr_free(&mgr);

    if (wait_socket(sock, 10000, err, errn) != 0) {
        if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); }
        rm_tree(hdir);
        return -1;
    }
    FdxIpcClient *cl = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    if (!cl || ipc_client_connect(cl, 2000) != 0) {
        snprintf(err, errn, "could not connect to the session socket");
        if (cl) ipc_client_free(cl);
        if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); }
        rm_tree(hdir);
        return -1;
    }
    if (!peer_uid_ok(cl)) {
        snprintf(err, errn, "session socket peer is not this user");
        ipc_client_free(cl);
        if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); }
        rm_tree(hdir);
        return -1;
    }
    JVal *hello = NULL;
    if (ipc_client_hello_timeout(cl, "fdx-agent", "controller", 2000, &hello, err, errn) != 0) {
        j_free(hello);
        ipc_client_free(cl);
        if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); }
        rm_tree(hdir);
        return -1;
    }
    j_free(hello);
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(cl, "session.subscribe", j_obj(), 2000, &ok, &resp) != 0 || !ok) {
        j_free(resp);
        snprintf(err, errn, "could not subscribe to the session");
        ipc_client_free(cl);
        if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); }
        rm_tree(hdir);
        return -1;
    }
    j_free(resp);

    Handle h;
    memset(&h, 0, sizeof h);
    snprintf(h.handle, sizeof h.handle, "%s", idout);
    snprintf(h.id, sizeof h.id, "%s", idout);
    snprintf(h.project, sizeof h.project, "%s", proj);
    snprintf(h.root, sizeof h.root, "%s", hdir);
    snprintf(h.socket, sizeof h.socket, "%s", sock);
    h.pid = pid;
    h.cl = cl;

    pthread_mutex_lock(&G_MX);
    int slot = -1;
    for (int i = 0; i < FDXS_MAX; i++)
        if (!G[i].pid) { slot = i; break; }
    if (slot >= 0) G[slot] = h;
    pthread_mutex_unlock(&G_MX);
    if (slot < 0) {
        snprintf(err, errn, "too many fdx sessions");
        ipc_client_free(cl);
        if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); }
        rm_tree(hdir);
        return -1;
    }
    if (out_handle && n) snprintf(out_handle, n, "%s", h.handle);
    return slot;
}

/* ---- remote preset: ssh local forward ---- */

void fdxs_argv_free(char **argv, size_t n) {
    if (!argv) return;
    for (size_t i = 0; i < n; i++) free(argv[i]);
    free(argv);
}

static int token_ok(const char *s, int allow_space) {
    if (!s || !*s) return 0;
    if (s[0] == '-') return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return 0;
        if (!allow_space && (*p == ' ' || *p == '\t')) return 0;
    }
    return 1;
}

static int host_ok(const char *h) {
    if (!token_ok(h, 0) || strlen(h) > 255) return 0;
    for (const char *p = h; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' ||
              *p == ':' || *p == '[' || *p == ']' || *p == '_')) return 0;
    return 1;
}

static int user_ok(const char *u) {
    if (!token_ok(u, 0) || strlen(u) > 64) return 0;
    for (const char *p = u; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == '_')) return 0;
    return 1;
}

static int remote_path_ok(const char *p) {
    if (!token_ok(p, 0) || p[0] != '/' || strlen(p) > 600) return 0;
    return 1;
}

/* Options are argv-style pairs: -p PORT, -i KEY, -J JUMP, -o KEY=VALUE.
 * Anything that can run a local command or redirect the transport is refused. */
static int ssh_options_ok(const char *const *o, size_t n, char *err, size_t errn) {
    static const char *const allowed_o[] = {
        "Port", "IdentityFile", "ConnectTimeout", "ServerAliveInterval",
        "ServerAliveCountMax", "ProxyJump", "User", NULL
    };
    for (size_t i = 0; i < n; i++) {
        const char *a = o[i];
        if (!a) continue;
        if (!strcmp(a, "-p") || !strcmp(a, "-i") || !strcmp(a, "-J")) {
            if (++i >= n || !token_ok(o[i], 0)) {
                snprintf(err, errn, "ssh option %s needs a safe value", a);
                return 0;
            }
            continue;
        }
        if (!strcmp(a, "-o")) {
            if (++i >= n || !strchr(o[i], '=')) {
                snprintf(err, errn, "ssh -o needs KEY=VALUE");
                return 0;
            }
            char key[64];
            size_t k = 0;
            while (o[i][k] && o[i][k] != '=' && k + 1 < sizeof key) { key[k] = o[i][k]; k++; }
            key[k] = 0;
            int ok = 0;
            for (int j = 0; allowed_o[j]; j++)
                if (!strcasecmp(key, allowed_o[j])) ok = 1;
            if (!ok || !strcasecmp(key, "StrictHostKeyChecking") ||
                !strcasecmp(key, "UserKnownHostsFile")) {
                snprintf(err, errn, "ssh option -o %s is not allowed", key);
                return 0;
            }
            continue;
        }
        snprintf(err, errn, "ssh option %s is not allowed", a);
        return 0;
    }
    return 1;
}

int fdxs_ssh_argv(const char *sshbin, const char *host, const char *user,
                  const char *remote_socket, const char *local_socket,
                  const char *const *options, size_t noptions,
                  char ***out, size_t *outn, char *err, size_t errn) {
    if (!host_ok(host)) { snprintf(err, errn, "invalid ssh host"); return -1; }
    if (user && *user && !user_ok(user)) { snprintf(err, errn, "invalid ssh user"); return -1; }
    if (!remote_path_ok(remote_socket)) { snprintf(err, errn, "remote socket must be an absolute path"); return -1; }
    if (!token_ok(local_socket, 0)) { snprintf(err, errn, "invalid local socket path"); return -1; }
    if (!ssh_options_ok(options, noptions, err, errn)) return -1;

    size_t cap = noptions + 24;
    char **argv = xcalloc(cap, sizeof *argv);
    size_t n = 0;
    argv[n++] = xstrdup(sshbin && *sshbin ? sshbin : "ssh");
    argv[n++] = xstrdup("-N");
    argv[n++] = xstrdup("-o"); argv[n++] = xstrdup("BatchMode=yes");
    argv[n++] = xstrdup("-o"); argv[n++] = xstrdup("StrictHostKeyChecking=yes");
    argv[n++] = xstrdup("-o"); argv[n++] = xstrdup("ExitOnForwardFailure=yes");
    argv[n++] = xstrdup("-o"); argv[n++] = xstrdup("StreamLocalBindUnlink=no");
    argv[n++] = xstrdup("-L");
    argv[n++] = xstrdupf("%s:%s", local_socket, remote_socket);
    for (size_t i = 0; i < noptions; i++)
        if (options[i]) argv[n++] = xstrdup(options[i]);
    if (user && *user) { argv[n++] = xstrdup("-l"); argv[n++] = xstrdup(user); }
    argv[n++] = xstrdup("--");
    argv[n++] = xstrdup(host);
    *out = argv; *outn = n;
    return 0;
}

int fdxs_remote_connect(const char *host, const char *user,
                        const char *remote_socket,
                        const char *const *options, size_t noptions,
                        char *out_handle, size_t n, char *err, size_t errn) {
    fdxs_init();
    if (err && errn) err[0] = 0;
    FdxRuntimeDir main_rt;
    if (runtime_dir_init(&main_rt) != 0) { snprintf(err, errn, "runtime directory unavailable"); return -1; }
    char base[1024];
    snprintf(base, sizeof base, "%s/fdxsessions", main_rt.base);
    if (ensure_dir(base, err, errn) != 0) return -1;
    char tmpl[1100];
    snprintf(tmpl, sizeof tmpl, "%s/remote-XXXXXX", base);
    char *dir = mkdtemp(tmpl);
    if (!dir) { snprintf(err, errn, "mkdtemp: %s", strerror(errno)); return -1; }
    if (chmod(dir, 0700) != 0) { snprintf(err, errn, "chmod: %s", strerror(errno)); rm_tree(dir); return -1; }
    char local[700];
    snprintf(local, sizeof local, "%s/session.sock", dir);

    char **argv = NULL; size_t argc = 0;
    const char *sshbin = getenv("FDX_SSH_BIN");
    if (fdxs_ssh_argv(sshbin, host, user, remote_socket, local, options, noptions,
                      &argv, &argc, err, errn) != 0) {
        rm_tree(dir);
        return -1;
    }
    pid_t ssh_pid = fork();
    if (ssh_pid < 0) {
        snprintf(err, errn, "fork: %s", strerror(errno));
        fdxs_argv_free(argv, argc); rm_tree(dir); return -1;
    }
    if (ssh_pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    fdxs_argv_free(argv, argc);

    int64_t deadline = now_ms() + 15000;
    int status = 0;
    for (;;) {
        struct stat st;
        if (lstat(local, &st) == 0) break;
        pid_t w = waitpid(ssh_pid, &status, WNOHANG);
        if (w == ssh_pid) {
            snprintf(err, errn, "ssh exited before the forward was ready (status %d)",
                     WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            ssh_pid = 0; rm_tree(dir); return -1;
        }
        if (now_ms() >= deadline) {
            snprintf(err, errn, "timed out waiting for the ssh forward");
            kill(ssh_pid, SIGTERM); waitpid(ssh_pid, &status, 0); rm_tree(dir); return -1;
        }
        msleep(20);
    }
    if (fdxs_check_socket(local, err, errn) != 0) {
        kill(ssh_pid, SIGTERM); waitpid(ssh_pid, &status, 0); rm_tree(dir); return -1;
    }
    FdxIpcClient *cl = ipc_client_new(local, FDX_DEFAULT_MAX_MSG);
    if (!cl || ipc_client_connect(cl, 2000) != 0 || !peer_uid_ok(cl)) {
        snprintf(err, errn, "could not connect to the forwarded session socket");
        if (cl) ipc_client_free(cl);
        kill(ssh_pid, SIGTERM); waitpid(ssh_pid, &status, 0); rm_tree(dir); return -1;
    }
    JVal *hello = NULL;
    if (ipc_client_hello_timeout(cl, "fdx-agent", "controller", 2000, &hello, err, errn) != 0) {
        j_free(hello); ipc_client_free(cl);
        kill(ssh_pid, SIGTERM); waitpid(ssh_pid, &status, 0); rm_tree(dir); return -1;
    }
    j_free(hello);
    int ok = 0; JVal *resp = NULL;
    if (ipc_client_request(cl, "session.subscribe", j_obj(), 2000, &ok, &resp) != 0 || !ok) {
        j_free(resp); snprintf(err, errn, "could not subscribe to the remote session");
        ipc_client_free(cl);
        kill(ssh_pid, SIGTERM); waitpid(ssh_pid, &status, 0); rm_tree(dir); return -1;
    }
    j_free(resp);

    pthread_mutex_lock(&G_MX);
    int slot = -1;
    for (int i = 0; i < FDXS_MAX; i++) if (!G[i].pid) { slot = i; break; }
    if (slot >= 0) {
        Handle *h = &G[slot];
        memset(h, 0, sizeof *h);
        snprintf(h->handle, sizeof h->handle, "r%05d", slot);
        snprintf(h->id, sizeof h->id, "remote");
        snprintf(h->project, sizeof h->project, "%s", remote_socket);
        snprintf(h->root, sizeof h->root, "%s", dir);
        snprintf(h->socket, sizeof h->socket, "%s", local);
        h->pid = ssh_pid; h->ssh_pid = ssh_pid; h->remote = 1; h->cl = cl;
    }
    pthread_mutex_unlock(&G_MX);
    if (slot < 0) {
        snprintf(err, errn, "too many fdx sessions");
        ipc_client_free(cl); kill(ssh_pid, SIGTERM); waitpid(ssh_pid, &status, 0); rm_tree(dir);
        return -1;
    }
    if (out_handle && n) snprintf(out_handle, n, "r%05d", slot);
    return slot;
}

/* ---- operations ---- */

int fdxs_send(int h, const char *text, char *err, size_t errn) {
    if (h < 0 || h >= FDXS_MAX || !text) { snprintf(err, errn, "bad handle"); return -1; }
    pthread_mutex_lock(&G_MX);
    Handle *s = &G[h];
    int ok = 0;
    JVal *resp = NULL;
    JVal *pl = j_obj();
    j_obj_set(pl, "text", j_str(text));
    int rc = s->cl ? ipc_client_request(s->cl, "agent.send_message", pl, 5000, &ok, &resp) : -1;
    j_free(resp);
    pthread_mutex_unlock(&G_MX);
    if (rc != 0 || !ok) { snprintf(err, errn, "send failed"); return -1; }
    return 0;
}

char *fdxs_receive(int h, int timeout_ms, char *err, size_t errn) {
    if (h < 0 || h >= FDXS_MAX) { snprintf(err, errn, "bad handle"); return NULL; }
    pthread_mutex_lock(&G_MX);
    Handle *s = &G[h];
    char *event = NULL;
    JVal *payload = NULL;
    long seq = 0;
    int rc = s->cl ? ipc_client_poll_event(s->cl, timeout_ms, &event, &payload, &seq) : -1;
    char *out = NULL;
    if (rc == 1) {
        snprintf(s->last_event, sizeof s->last_event, "%s", event ? event : "");
        s->last_seq = seq;
        s->last_approval = event && !strcmp(event, "agent.approval_required");
        JVal *o = j_obj();
        j_obj_set(o, "event", j_str(event ? event : ""));
        j_obj_set(o, "seq", j_num((double)seq));
        if (payload) j_obj_set(o, "payload", payload);
        out = j_dump(o);
        j_free(o);
    } else if (rc < 0) {
        snprintf(err, errn, "connection closed");
    }
    free(event);
    pthread_mutex_unlock(&G_MX);
    return out;
}

int fdxs_ack(int h, int allow, char *err, size_t errn) {
    if (h < 0 || h >= FDXS_MAX) { snprintf(err, errn, "bad handle"); return -1; }
    pthread_mutex_lock(&G_MX);
    Handle *s = &G[h];
    int rc = 0;
    if (s->last_approval && s->cl) {
        int ok = 0;
        JVal *resp = NULL;
        JVal *pl = j_obj();
        j_obj_set(pl, "always", j_bool(0));
        rc = ipc_client_request(s->cl, allow ? "agent.approve" : "agent.reject",
                                pl, 5000, &ok, &resp);
        j_free(resp);
        if (rc != 0 || !ok) rc = -1;
        s->last_approval = 0;
    }
    pthread_mutex_unlock(&G_MX);
    if (rc != 0) snprintf(err, errn, "ack failed");
    return rc;
}

int fdxs_stop(int h, char *err, size_t errn) {
    if (h < 0 || h >= FDXS_MAX) { snprintf(err, errn, "bad handle"); return -1; }
    pthread_mutex_lock(&G_MX);
    Handle *s = &G[h];
    if (!s->pid) { pthread_mutex_unlock(&G_MX); snprintf(err, errn, "unknown handle"); return -1; }
    if (s->remote) {
        /* Only the local ssh forward belongs to us; never interrupt the
         * already-running remote session. */
        if (s->cl) { ipc_client_free(s->cl); s->cl = NULL; }
        pid_t sp = s->ssh_pid;
        int status = 0;
        if (sp > 0) {
            kill(sp, SIGTERM);
            for (int i = 0; i < 100; i++) {
                if (waitpid(sp, &status, WNOHANG) == sp) break;
                msleep(20);
            }
            kill(sp, SIGKILL);
            waitpid(sp, &status, 0);
        }
        unlink(s->socket);
        rm_tree(s->root);
        memset(s, 0, sizeof *s);
        pthread_mutex_unlock(&G_MX);
        return 0;
    }
    if (s->cl) {
        int ok = 0;
        JVal *resp = NULL;
        (void)ipc_client_request(s->cl, "agent.interrupt", j_obj(), 1500, &ok, &resp);
        j_free(resp);
        ipc_client_free(s->cl);
        s->cl = NULL;
    }
    pid_t pid = s->pid;
    int status = 0, gone = 0;
    for (int i = 0; i < 100; i++) {
        if (waitpid(pid, &status, WNOHANG) == pid) { gone = 1; break; }
        msleep(50);
    }
    if (!gone) {
        kill(pid, SIGTERM);
        for (int i = 0; i < 100 && !gone; i++) {
            if (waitpid(pid, &status, WNOHANG) == pid) gone = 1;
            else msleep(50);
        }
    }
    if (!gone) { kill(pid, SIGKILL); waitpid(pid, &status, 0); }
    unlink(s->socket);
    rm_tree(s->root);
    char handle[sizeof s->handle];
    snprintf(handle, sizeof handle, "%s", s->handle);
    memset(s, 0, sizeof *s);
    pthread_mutex_unlock(&G_MX);
    log_msg(LOG_INFO, "fdxs: stopped session %s", handle);
    return 0;
}

char *fdxs_attach(int h) {
    if (h < 0 || h >= FDXS_MAX) return NULL;
    pthread_mutex_lock(&G_MX);
    Handle *s = &G[h];
    if (!s->pid) { pthread_mutex_unlock(&G_MX); return NULL; }
    JVal *o = j_obj();
    j_obj_set(o, "handle", j_str(s->handle));
    j_obj_set(o, "session_id", j_str(s->id));
    j_obj_set(o, "socket", j_str(s->socket));
    j_obj_set(o, "project", j_str(s->project));
    j_obj_set(o, "pid", j_num((double)s->pid));
    j_obj_set(o, "transport", j_str(s->remote ? "remote" : "local"));
    if (s->remote) j_obj_set(o, "remote", j_str(s->project));
    char *out = j_dump(o);
    j_free(o);
    pthread_mutex_unlock(&G_MX);
    return out;
}

char *fdxs_list(void) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&G_MX);
    for (int i = 0; i < FDXS_MAX; i++) {
        if (!G[i].pid) continue;
        JVal *o = j_obj();
        j_obj_set(o, "handle", j_str(G[i].handle));
        j_obj_set(o, "project", j_str(G[i].project));
        j_obj_set(o, "pid", j_num((double)G[i].pid));
        j_obj_set(o, "socket", j_str(G[i].socket));
        j_obj_set(o, "transport", j_str(G[i].remote ? "remote" : "local"));
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&G_MX);
    char *out = j_dump(arr);
    j_free(arr);
    return out;
}

/* ---- model tool ---- */

int fdxsession_tool(const Config *cfg, const char *args_json, char **out,
                    char *err, size_t errn) {
    if (out) *out = NULL;
    if (!fdxs_args_allowed(args_json, err, errn)) return -1;
    JVal *args = args_json ? j_parse(args_json, strlen(args_json)) : NULL;
    if (!args || args->t != J_OBJ) {
        j_free(args);
        snprintf(err, errn, "LocalFDXSession needs an argument object");
        return -1;
    }
    const char *action = j_as_str(j_obj_get(args, "action"), "");
    const char *handle = j_as_str(j_obj_get(args, "handle"), "");
    int h = handle[0] ? fdxs_find(handle) : -1;
    int rc = 0;
    char *result = NULL;
    if (!strcmp(action, "spawn")) {
        char id[FDXS_HANDLE_LEN + 1] = "";
        const char *preset = j_as_str(j_obj_get(args, "preset"), "");
        int slot = -1;
        if (!strcmp(preset, "remote")) {
            JVal *opts = j_obj_get(args, "ssh_options");
            size_t nopts = opts && opts->t == J_ARR ? j_arr_len(opts) : 0;
            const char **argvopts = nopts ? xcalloc(nopts, sizeof *argvopts) : NULL;
            for (size_t i = 0; i < nopts; i++)
                argvopts[i] = j_as_str(j_arr_get(opts, i), "");
            slot = fdxs_remote_connect(j_as_str(j_obj_get(args, "host"), ""),
                                       j_as_str(j_obj_get(args, "user"), ""),
                                       j_as_str(j_obj_get(args, "remote_socket"), ""),
                                       argvopts, nopts, id, sizeof id, err, errn);
            free(argvopts);
        } else {
            slot = fdxs_local_spawn(cfg, j_as_str(j_obj_get(args, "project"), ""),
                                    j_as_str(j_obj_get(args, "task"), ""),
                                    id, sizeof id, err, errn);
        }
        if (slot < 0) rc = -1;
        else result = fdxs_attach(slot);
    } else if (!strcmp(action, "send")) {
        rc = fdxs_send(h, j_as_str(j_obj_get(args, "text"), ""), err, errn);
        if (rc == 0) result = xstrdup("{\"sent\":true}");
    } else if (!strcmp(action, "receive")) {
        int tmo = (int)j_as_long(j_obj_get(args, "timeout_ms"), 1000);
        result = fdxs_receive(h, tmo, err, errn);
        if (!result) rc = -1;
    } else if (!strcmp(action, "ack")) {
        rc = fdxs_ack(h, j_as_bool(j_obj_get(args, "allow"), 0), err, errn);
        if (rc == 0) result = xstrdup("{\"acked\":true}");
    } else if (!strcmp(action, "stop")) {
        rc = fdxs_stop(h, err, errn);
        if (rc == 0) result = xstrdup("{\"stopped\":true}");
    } else if (!strcmp(action, "attach")) {
        result = fdxs_attach(h);
        if (!result) { snprintf(err, errn, "unknown handle"); rc = -1; }
    } else if (!strcmp(action, "list")) {
        result = fdxs_list();
    } else {
        snprintf(err, errn, "unknown action (spawn, send, receive, ack, stop, attach, list)");
        rc = -1;
    }
    j_free(args);
    if (rc != 0) { free(result); return -1; }
    if (out) *out = result ? result : xstrdup("{}");
    else free(result);
    return 0;
}
