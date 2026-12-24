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

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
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
    int ssh;              /* 1 when pid is the ssh child and socket is forwarded */
    int preset;           /* 1 for the preset: connection only, no child */
    char remote[700];     /* remote session socket (ssh only) */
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
        char *child = path_join(path, e->d_name);
        if (rm_tree(child) != 0) rc = -1;
        free(child);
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

static int ssh_ready_timeout_ms(void) {
    const char *raw = getenv("FDX_SSH_READY_TIMEOUT_MS");
    int value = raw ? atoi(raw) : 0;
    if (value < 100) value = 15000;
    if (value > 60000) value = 60000;
    return value;
}

static void read_small_file(const char *path, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    size_t got = fread(out, 1, n - 1, f);
    out[got] = 0;
    fclose(f);
    for (size_t i = 0; i < got; i++) if (out[i] == '\n' || out[i] == '\r') out[i] = ' ';
}

void fdxs_ssh_error_tail(const char *stderr_text, char *out, size_t n) {
    if (!out || n == 0) return;
    out[0] = 0;
    if (!stderr_text) return;
    char clean[1024];
    size_t w = 0;
    for (size_t i = 0; stderr_text[i] && w + 1 < sizeof clean; i++) {
        unsigned char ch = (unsigned char)stderr_text[i];
        if (ch == 0x1b) {                     /* drop ANSI CSI/OSC sequences */
            if (stderr_text[i + 1] == '[') {
                i += 2;
                while (stderr_text[i] && !(stderr_text[i] >= '@' && stderr_text[i] <= '~')) i++;
            } else if (stderr_text[i + 1] == ']') {
                i += 2;
                while (stderr_text[i] && stderr_text[i] != '\a' &&
                       !(stderr_text[i] == 0x1b && stderr_text[i + 1] == '\\')) i++;
                if (stderr_text[i] == 0x1b) i++;
            }
            if (!stderr_text[i]) break;       /* the text ends inside the sequence */
            continue;
        }
        if (ch == '\n' || ch == '\r') { clean[w++] = '\n'; continue; }
        if (ch < 0x20 || ch == 0x7f) continue;   /* other control bytes */
        clean[w++] = (char)ch;
    }
    clean[w] = 0;
    const char *best = NULL;
    char *save = NULL;
    for (char *ln = strtok_r(clean, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
        while (*ln == ' ') ln++;
        if (!*ln || !strncmp(ln, "debug", 5)) continue;   /* skip ssh -v noise */
        best = ln;
    }
    if (!best) return;
    char *home = fs_home_dir();
    size_t hl = home ? strlen(home) : 0;
    char red[1024];
    size_t o = 0;
    for (size_t i = 0; best[i] && o + 1 < sizeof red; ) {
        if (hl && !strncmp(best + i, home, hl)) { red[o++] = '~'; i += hl; }
        else red[o++] = best[i++];
    }
    red[o] = 0;
    free(home);
    size_t len = strlen(red);
    if (len + 1 > n) {
        /* keep the end: the interesting part of an ssh channel error is last */
        size_t keep = n > 4 ? n - 4 : 0;
        snprintf(out, n, "...%s", red + len - keep);
    } else {
        snprintf(out, n, "%s", red);
    }
}

/* Wait for the forwarded socket, but fail fast with ssh's own reason when
 * the child exits first (host key, auth, connection timeout). */
static int wait_ssh_socket(const char *path, pid_t pid, const char *errfile,
                           int timeout_ms, char *err, size_t errn) {
    int64_t deadline = now_ms() + timeout_ms;
    for (;;) {
        struct stat st;
        if (lstat(path, &st) == 0) return fdxs_check_socket(path, err, errn);
        int status = 0;
        if (waitpid(pid, &status, WNOHANG) == pid) {
            char text[512];
            read_small_file(errfile, text, sizeof text);
            if (strstr(text, "Host key verification failed"))
                snprintf(err, errn, "ssh host key verification failed");
            else if (strstr(text, "Permission denied"))
                snprintf(err, errn, "ssh authentication failed");
            else if (strstr(text, "timed out") || strstr(text, "Connection timed out"))
                snprintf(err, errn, "ssh connection timed out");
            else
                snprintf(err, errn, "ssh exited before the forwarded socket was ready: %s",
                         text[0] ? text : "no error output");
            return -1;
        }
        if (now_ms() >= deadline) {
            snprintf(err, errn, "timed out waiting for the forwarded session socket");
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
        if ((G[i].pid || G[i].preset) && !strcmp(G[i].handle, handle)) { found = i; break; }
    pthread_mutex_unlock(&G_MX);
    return found;
}

/* ---- spawn ---- */

/* Single-quote one shell word (remote commands are executed by a shell).
 * -1 when it does not fit. */
static int shell_quote(const char *in, char *out, size_t n) {
    size_t k = 0;
    if (k + 1 < n) out[k++] = '\'';
    const char *p = in;
    for (; *p && k + 5 < n; p++) {
        if (*p == '\'') {
            memcpy(out + k, "'\\''", 4);
            k += 4;
        } else {
            out[k++] = *p;
        }
    }
    if (k + 1 < n) out[k++] = '\'';
    out[k] = 0;
    return *p ? -1 : 0;
}

static int valid_ssh_host(const char *host) {
    if (!host || !*host || host[0] == '-') return 0;
    for (const char *p = host; *p; p++)
        if (!(isalnum((unsigned char)*p) || strchr("._:@-", *p))) return 0;
    return 1;
}

/* Only options that cannot redirect the tunnel or run a local command. */
static int ssh_options_allowed(JVal *options, char *err, size_t errn) {
    if (!options) return 1;
    if (options->t != J_ARR) { snprintf(err, errn, "ssh_options must be an array"); return 0; }
    int value_next = 0;
    for (size_t i = 0; i < j_arr_len(options); i++) {
        JVal *v = j_arr_get(options, i);
        if (v->t != J_STR) { snprintf(err, errn, "ssh_options entries must be strings"); return 0; }
        const char *arg = j_as_str(v, "");
        if (value_next) {
            if (arg[0] == '-') { snprintf(err, errn, "missing value for the previous ssh option"); return 0; }
            value_next = 0;
            continue;
        }
        if (!strcmp(arg, "-4") || !strcmp(arg, "-6") || !strcmp(arg, "-v") ||
            !strcmp(arg, "-q")) continue;
        if (!strcmp(arg, "-p") || !strcmp(arg, "-i") || !strcmp(arg, "-l") ||
            !strcmp(arg, "-J")) { value_next = 1; continue; }
        snprintf(err, errn, "ssh option %s is not allowed", arg);
        return 0;
    }
    if (value_next) { snprintf(err, errn, "missing value for the last ssh option"); return 0; }
    return 1;
}

static void caps_json(JVal *o, int caps) {
    JVal *arr = j_arr();
    if (caps & FDX_SESS_ATTACH) j_arr_add(arr, j_str("attach"));
    if (caps & FDX_SESS_SEND) j_arr_add(arr, j_str("send"));
    if (caps & FDX_SESS_RECV) j_arr_add(arr, j_str("receive"));
    if (caps & FDX_SESS_ACK) j_arr_add(arr, j_str("ack"));
    if (caps & FDX_SESS_STOP) j_arr_add(arr, j_str("stop"));
    if (caps & FDX_SESS_EPHEMERAL) j_arr_add(arr, j_str("ephemeral"));
    if (caps & FDX_SESS_NO_REGISTRY) j_arr_add(arr, j_str("no_registry"));
    if (caps & FDX_SESS_NO_RECONNECT) j_arr_add(arr, j_str("no_reconnect"));
    j_obj_set(o, "capabilities", arr);
}

int fdxs_caps(int h) {
    if (h < 0 || h >= FDXS_MAX) return 0;
    pthread_mutex_lock(&G_MX);
    int caps = (G[h].pid || G[h].preset)
               ? (G[h].ssh ? FDX_SESS_SSH_CAPS : FDX_SESS_FULL_IPC) : 0;
    pthread_mutex_unlock(&G_MX);
    return caps;
}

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
        if (!G[i].pid && !G[i].preset) { slot = i; break; }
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

int fdxs_ssh_spawn(const Config *cfg, const char *host, const char *project,
                    const char *task, JVal *ssh_options,
                    char *out_handle, size_t n, char *err, size_t errn) {
    (void)cfg;
    fdxs_init();
    if (err && errn) err[0] = 0;
    if (!valid_ssh_host(host)) {
        snprintf(err, errn, "ssh target must be a host name (not a leading -)");
        return -1;
    }
    if (!ssh_options_allowed(ssh_options, err, errn)) return -1;
    if (!project || !*project) { snprintf(err, errn, "project is required"); return -1; }
    /* a cut path or task would start another project or task over there */
    char qproj[2100], qtask[2100];
    if (shell_quote(project, qproj, sizeof qproj) != 0 ||
        shell_quote(task ? task : "", qtask, sizeof qtask) != 0) {
        snprintf(err, errn, "remote command is too long");
        return -1;
    }
    if (j_arr_len(ssh_options) > 48) { snprintf(err, errn, "too many ssh_options"); return -1; }

    FdxRuntimeDir main_rt;
    if (runtime_dir_init(&main_rt) != 0) { snprintf(err, errn, "runtime directory unavailable"); return -1; }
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
    char local[700], remote[700], rdir[256];
    snprintf(local, sizeof local, "%s/s.sock", hdir);
    snprintf(rdir, sizeof rdir, "/tmp/fdx-ssh-%s", id);
    snprintf(remote, sizeof remote, "%s/sockets/%s.sock", rdir, id);

    char remote_cmd[4096];
    int cl = snprintf(remote_cmd, sizeof remote_cmd,
        "umask 077; d=%s; mkdir -m 700 -p \"$d\"; p=; "
        "trap 'kill $p 2>/dev/null; rm -rf \"$d\"' EXIT HUP INT TERM; "
        "fdx-session --id %s --project %s --task %s --runtime-dir \"$d\" & p=$!; wait $p",
        rdir, id, qproj, qtask);
    if (cl < 0 || (size_t)cl >= sizeof remote_cmd) {
        snprintf(err, errn, "remote command is too long"); rm_tree(hdir); return -1;
    }

    const char *ssh_bin = getenv("FDX_SSH_BIN");
    if (!ssh_bin || !*ssh_bin) ssh_bin = "ssh";
    char *argv[64]; int ac = 0;
    argv[ac++] = (char *)ssh_bin;
    argv[ac++] = "-o"; argv[ac++] = "BatchMode=yes";
    argv[ac++] = "-o"; argv[ac++] = "StreamLocalBindUnlink=no";
    argv[ac++] = "-o"; argv[ac++] = "ExitOnForwardFailure=yes";
    argv[ac++] = "-L";
    char forward[1500];
    snprintf(forward, sizeof forward, "%s:%s", local, remote);
    argv[ac++] = forward;
    for (size_t i = 0; ssh_options && i < j_arr_len(ssh_options) && ac < 58; i++)
        argv[ac++] = (char *)j_as_str(j_arr_get(ssh_options, i), "");
    argv[ac++] = "--";             /* end of options: a host can never be a flag */
    argv[ac++] = (char *)host;
    argv[ac++] = remote_cmd;
    argv[ac] = NULL;

    char errfile[700];
    snprintf(errfile, sizeof errfile, "%s/ssh.err", hdir);
    pid_t pid = fork();
    if (pid < 0) { snprintf(err, errn, "fork ssh: %s", strerror(errno)); rm_tree(hdir); return -1; }
    if (pid == 0) {
        int efd = open(errfile, O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (efd >= 0) { dup2(efd, STDERR_FILENO); close(efd); }
        execvp(ssh_bin, argv);
        _exit(127);
    }
    if (wait_ssh_socket(local, pid, errfile, ssh_ready_timeout_ms(), err, errn) != 0) {
        kill(pid, SIGTERM); waitpid(pid, NULL, 0); rm_tree(hdir); return -1;
    }
    /* ssh binds the forwarded socket as soon as the forward is up, but the
     * remote fdx-session may not be listening yet: retry connect + hello for
     * a bounded window instead of failing the first attempt. */
    FdxIpcClient *clp = NULL;
    JVal *hello = NULL;
    int64_t deadline = now_ms() + 3000;
    for (;;) {
        clp = ipc_client_new(local, FDX_DEFAULT_MAX_MSG);
        if (clp && ipc_client_connect(clp, 500) == 0) {
            if (!peer_uid_ok(clp)) {
                snprintf(err, errn, "forwarded socket peer is not this user");
                ipc_client_free(clp); kill(pid, SIGTERM); waitpid(pid, NULL, 0); rm_tree(hdir); return -1;
            }
            if (ipc_client_hello_timeout(clp, "fdx-agent", "controller", 1000, &hello, err, errn) == 0)
                break;                       /* connected and greeted */
        }
        j_free(hello); hello = NULL;
        if (clp) { ipc_client_free(clp); clp = NULL; }
        if (now_ms() >= deadline) {
            /* surface the ssh child's own reason (e.g. an sshd that does not
             * support Unix-socket forwarding), bounded and redacted */
            char raw[2048] = "", tail[192];
            FILE *rf = fopen(errfile, "r");
            size_t got = 0;
            long start = 0;
            if (rf) {
                /* keep the END of the file: the newest ssh error is last and a
                 * head read could stop in the middle of a line */
                if (fseek(rf, 0, SEEK_END) == 0) {
                    long size = ftell(rf);
                    start = size > (long)sizeof raw - 1 ? size - (long)(sizeof raw - 1) : 0;
                    fseek(rf, start, SEEK_SET);
                }
                got = fread(raw, 1, sizeof raw - 1, rf);
                fclose(rf);
            }
            raw[got] = 0;
            if (got && raw[got - 1] != '\n') {   /* a line caught mid-write */
                char *nl = strrchr(raw, '\n');
                if (nl) nl[1] = 0;
                else raw[0] = 0;
            }
            const char *text = raw;
            if (start > 0) {                     /* drop the partial first line */
                const char *nl = strchr(raw, '\n');
                if (nl) text = nl + 1;
            }
            fdxs_ssh_error_tail(text, tail, sizeof tail);
            snprintf(err, errn, "could not connect to the forwarded session socket%s%s",
                     tail[0] ? ": " : "", tail);
            kill(pid, SIGTERM); waitpid(pid, NULL, 0); rm_tree(hdir); return -1;
        }
        msleep(50);
    }
    j_free(hello);
    int ok = 0; JVal *resp = NULL;
    if (ipc_client_request(clp, "session.subscribe", j_obj(), 2000, &ok, &resp) != 0 || !ok) {
        j_free(resp); snprintf(err, errn, "could not subscribe to the ssh session");
        ipc_client_free(clp); kill(pid, SIGTERM); waitpid(pid, NULL, 0); rm_tree(hdir); return -1;
    }
    j_free(resp);

    Handle h; memset(&h, 0, sizeof h);
    snprintf(h.handle, sizeof h.handle, "%s", id);
    snprintf(h.id, sizeof h.id, "%s", id);
    snprintf(h.project, sizeof h.project, "%s", project);
    snprintf(h.root, sizeof h.root, "%s", hdir);
    snprintf(h.socket, sizeof h.socket, "%s", local);
    snprintf(h.remote, sizeof h.remote, "%s", remote);
    h.pid = pid; h.ssh = 1; h.cl = clp;

    pthread_mutex_lock(&G_MX);
    int slot = -1;
    for (int i = 0; i < FDXS_MAX; i++) if (!G[i].pid) { slot = i; break; }
    if (slot >= 0) G[slot] = h;
    pthread_mutex_unlock(&G_MX);
    if (slot < 0) {
        snprintf(err, errn, "too many fdx sessions");
        ipc_client_free(clp); kill(pid, SIGTERM); waitpid(pid, NULL, 0); rm_tree(hdir);
        return -1;
    }
    if (out_handle && n) snprintf(out_handle, n, "%s", h.handle);
    return slot;
}

/* ---- operations ---- */

/* Absolute path, no ".." component. */
static int path_safe(const char *p) {
    if (!p || p[0] != '/') return 0;
    const char *q = p;
    while (*q) {
        while (*q == '/') q++;
        const char *e = q;
        while (*e && *e != '/') e++;
        if (e - q == 2 && q[0] == '.' && q[1] == '.') return 0;
        q = e;
    }
    return 1;
}

int fdxs_remote_connect(const char *socket_path, char *out_handle, size_t n,
                        char *err, size_t errn) {
    fdxs_init();
    if (err && errn) err[0] = 0;
    if (!path_safe(socket_path)) {
        snprintf(err, errn, "socket path must be absolute without .. components");
        return -1;
    }
    if (strlen(socket_path) >= 700) {
        snprintf(err, errn, "socket path is too long");
        return -1;
    }
    if (fdxs_check_socket(socket_path, err, errn) != 0) return -1;
    FdxIpcClient *cl = ipc_client_new(socket_path, FDX_DEFAULT_MAX_MSG);
    if (!cl || ipc_client_connect(cl, 2000) != 0) {
        if (cl) ipc_client_free(cl);
        snprintf(err, errn, "could not connect to %s", socket_path);
        return -1;
    }
    if (!peer_uid_ok(cl)) {
        ipc_client_free(cl);
        snprintf(err, errn, "socket peer is not this user");
        return -1;
    }
    JVal *hello = NULL;
    if (ipc_client_hello_timeout(cl, "fdx-agent", "controller", 2000, &hello, err, errn) != 0) {
        j_free(hello);
        ipc_client_free(cl);
        return -1;
    }
    char id[FDX_SESSION_ID_LEN + 1] = "";
    snprintf(id, sizeof id, "%s", j_as_str(j_obj_get(hello, "session_id"), ""));
    j_free(hello);
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(cl, "session.subscribe", j_obj(), 2000, &ok, &resp) != 0 || !ok) {
        j_free(resp);
        ipc_client_free(cl);
        snprintf(err, errn, "could not subscribe to the session");
        return -1;
    }
    j_free(resp);

    Handle h;
    memset(&h, 0, sizeof h);
    snprintf(h.handle, sizeof h.handle, "r%.*s", FDXS_HANDLE_LEN - 1, id[0] ? id : "remote");
    snprintf(h.id, sizeof h.id, "%s", id);
    snprintf(h.socket, sizeof h.socket, "%s", socket_path);
    h.preset = 1;
    h.cl = cl;
    pthread_mutex_lock(&G_MX);
    int slot = -1;
    for (int i = 0; i < FDXS_MAX; i++)
        if (!G[i].pid && !G[i].preset) { slot = i; break; }
    if (slot >= 0) G[slot] = h;
    pthread_mutex_unlock(&G_MX);
    if (slot < 0) {
        ipc_client_free(cl);
        snprintf(err, errn, "too many fdx sessions");
        return -1;
    }
    if (out_handle && n) snprintf(out_handle, n, "%s", h.handle);
    return slot;
}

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

int fdxs_disconnect(int h, char *err, size_t errn) {
    if (h < 0 || h >= FDXS_MAX) { snprintf(err, errn, "bad handle"); return -1; }
    pthread_mutex_lock(&G_MX);
    Handle *s = &G[h];
    if (!s->pid && !s->preset) {
        pthread_mutex_unlock(&G_MX);
        snprintf(err, errn, "unknown handle");
        return -1;
    }
    if (s->cl) { ipc_client_free(s->cl); s->cl = NULL; }
    if (s->preset) memset(s, 0, sizeof *s);
    pthread_mutex_unlock(&G_MX);
    return 0;
}

int fdxs_stop(int h, char *err, size_t errn) {
    if (h < 0 || h >= FDXS_MAX) { snprintf(err, errn, "bad handle"); return -1; }
    pthread_mutex_lock(&G_MX);
    Handle *s = &G[h];
    if (!s->pid && !s->preset) { pthread_mutex_unlock(&G_MX); snprintf(err, errn, "unknown handle"); return -1; }
    if (s->cl) {
        int ok = 0;
        JVal *resp = NULL;
        (void)ipc_client_request(s->cl, "agent.interrupt", j_obj(), 1500, &ok, &resp);
        j_free(resp);
        ipc_client_free(s->cl);
        s->cl = NULL;
    }
    if (s->preset) {                     /* preset: the peer keeps running */
        char handle[sizeof s->handle];
        snprintf(handle, sizeof handle, "%s", s->handle);
        memset(s, 0, sizeof *s);
        pthread_mutex_unlock(&G_MX);
        log_msg(LOG_INFO, "fdxs: disconnected from %s", handle);
        return 0;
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
    if (!s->pid && !s->preset) { pthread_mutex_unlock(&G_MX); return NULL; }
    JVal *o = j_obj();
    j_obj_set(o, "handle", j_str(s->handle));
    j_obj_set(o, "session_id", j_str(s->id));
    j_obj_set(o, "socket", j_str(s->socket));
    j_obj_set(o, "project", j_str(s->project));
    j_obj_set(o, "pid", j_num((double)s->pid));
    j_obj_set(o, "transport", j_str(s->ssh ? "ssh" : "local"));
    caps_json(o, s->ssh ? FDX_SESS_SSH_CAPS : FDX_SESS_FULL_IPC);
    if (s->ssh) {
        j_obj_set(o, "ssh_pid", j_num((double)s->pid));
        j_obj_set(o, "remote_socket", j_str(s->remote));
        j_obj_set(o, "warning", j_str("session ends when the connection closes"));
    }
    char *out = j_dump(o);
    j_free(o);
    pthread_mutex_unlock(&G_MX);
    return out;
}

char *fdxs_list(void) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&G_MX);
    for (int i = 0; i < FDXS_MAX; i++) {
        if (!G[i].pid && !G[i].preset) continue;
        JVal *o = j_obj();
        j_obj_set(o, "handle", j_str(G[i].handle));
        j_obj_set(o, "project", j_str(G[i].project));
        j_obj_set(o, "pid", j_num((double)G[i].pid));
        j_obj_set(o, "socket", j_str(G[i].socket));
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
    if (!strcmp(action, "connect")) {
        char id[FDXS_HANDLE_LEN + 1] = "";
        int slot = fdxs_remote_connect(j_as_str(j_obj_get(args, "socket"), ""),
                                       id, sizeof id, err, errn);
        if (slot < 0) rc = -1;
        else result = fdxs_attach(slot);
    } else if (!strcmp(action, "spawn")) {
        char id[FDXS_HANDLE_LEN + 1] = "";
        int slot = fdxs_local_spawn(cfg, j_as_str(j_obj_get(args, "project"), ""),
                                    j_as_str(j_obj_get(args, "task"), ""),
                                    id, sizeof id, err, errn);
        if (slot < 0) rc = -1;
        else result = fdxs_attach(slot);
    } else if (!strcmp(action, "spawn_ssh")) {
        char id[FDXS_HANDLE_LEN + 1] = "";
        int slot = fdxs_ssh_spawn(cfg, j_as_str(j_obj_get(args, "host"), ""),
                                  j_as_str(j_obj_get(args, "project"), ""),
                                  j_as_str(j_obj_get(args, "task"), ""),
                                  j_obj_get(args, "ssh_options"),
                                  id, sizeof id, err, errn);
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
        snprintf(err, errn, "unknown action (spawn, spawn_ssh, send, receive, ack, stop, attach, list)");
        rc = -1;
    }
    j_free(args);
    if (rc != 0) { free(result); return -1; }
    if (out) *out = result ? result : xstrdup("{}");
    else free(result);
    return 0;
}
