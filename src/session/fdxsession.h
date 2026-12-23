/* fdx - fdxsession.h: model-owned fdx sessions over Unix domain sockets.
 *
 * The natural home is the session-owned tool layer (like the MCP bridge):
 * the engine only forwards an opaque argument object, and this library owns
 * the process, the private runtime directory and the IPC connection.
 *
 * Security: the project path is normalized, the private runtime tree is
 * 0700 and the controller socket 0600 (both verified), no secret is put in
 * argv, and every wait is bounded. A handle owns its process, socket and
 * directory and removes all three on stop.
 */
#ifndef FDX_SESSION_FDXSESSION_H
#define FDX_SESSION_FDXSESSION_H

#include "../config.h"
#include "../ipc/ipc.h"

#define FDXS_HANDLE_LEN 12
#define FDXS_MAX        8
#define FDXS_ARGS_MAX   65536
#define FDXS_DEPTH_MAX  16
#define FDXS_ARRAY_MAX  64

/* What a handle exposes. FULL_IPC is the complete local session protocol. */
typedef enum {
    FDX_SESS_ATTACH   = 1 << 0,
    FDX_SESS_SEND     = 1 << 1,
    FDX_SESS_RECV     = 1 << 2,
    FDX_SESS_ACK      = 1 << 3,
    FDX_SESS_STOP     = 1 << 4,
    FDX_SESS_FULL_IPC = FDX_SESS_ATTACH | FDX_SESS_SEND | FDX_SESS_RECV |
                        FDX_SESS_ACK | FDX_SESS_STOP,
    /* SSH sessions have no local registry and do not outlive the tunnel. */
    FDX_SESS_EPHEMERAL      = 1 << 5,
    FDX_SESS_NO_REGISTRY    = 1 << 6,
    FDX_SESS_NO_RECONNECT   = 1 << 7,
    FDX_SESS_SSH_CAPS      = FDX_SESS_FULL_IPC | FDX_SESS_EPHEMERAL |
                              FDX_SESS_NO_REGISTRY | FDX_SESS_NO_RECONNECT,
} FdxSessionCaps;

void fdxs_init(void);

/* Spawn a private local session for project (normalized) and connect to it.
 * Returns a handle index >= 0 and writes its id, or -1 with err filled. */
int  fdxs_local_spawn(const Config *cfg, const char *project, const char *task,
                      char *out_handle, size_t n, char *err, size_t errn);
/* Spawn a remote fdx on host over SSH and forward its UDS locally. */
int  fdxs_ssh_spawn(const Config *cfg, const char *host, const char *project,
                    const char *task, JVal *ssh_options,
                    char *out_handle, size_t n, char *err, size_t errn);
/* Remote preset: connect to an already-running session through a local
 * (forwarded) Unix socket. The handle owns only the connection - stop
 * disconnects and never kills the process or removes the socket - and it
 * supports reconnect like a local one. */
int  fdxs_remote_connect(const char *socket_path, char *out_handle, size_t n,
                         char *err, size_t errn);
/* Capability bits for a handle (0 for an unknown handle). */
int  fdxs_caps(int h);
int  fdxs_find(const char *handle);
int  fdxs_send(int h, const char *text, char *err, size_t errn);
/* Wait for the next event. Returns owned JSON {"event","seq","payload"} or
 * NULL on timeout/error. */
char *fdxs_receive(int h, int timeout_ms, char *err, size_t errn);
/* Acknowledge the last received event; an approval is answered with allow. */
int  fdxs_ack(int h, int allow, char *err, size_t errn);
int  fdxs_stop(int h, char *err, size_t errn);
/* Drop the controller connection but keep the session process alive. */
int  fdxs_disconnect(int h, char *err, size_t errn);
/* Owned JSON describing how to attach the TUI to the session. */
char *fdxs_attach(int h);
/* Owned JSON array of live handles. */
char *fdxs_list(void);

/* Last meaningful line of ssh's stderr: control/ANSI sequences stripped, the
 * home directory replaced by ~, truncated to n-1 bytes. Exposed for tests. */
void fdxs_ssh_error_tail(const char *stderr_text, char *out, size_t n);

/* Verify a session socket before trusting it: a Unix socket, owned by the
 * caller, mode 0600. 0 = ok, -1 with err filled. Exposed for tests. */
int  fdxs_check_socket(const char *path, char *err, size_t errn);
/* Bound the model's argument object before parsing it (size, nesting and
 * array count). 1 = allowed. Exposed for fuzz-style tests. */
int  fdxs_args_allowed(const char *json, char *err, size_t errn);

/* Tool entry point for the engine: parses the model's argument object. */
int  fdxsession_tool(const Config *cfg, const char *args_json, char **out,
                     char *err, size_t errn);

#endif
