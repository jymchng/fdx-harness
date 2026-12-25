/* fdx - ipc.h: Unix Domain Socket IPC (PRD sections 7-10).
 *
 * Framing   [4-byte unsigned length, network byte order][JSON payload]
 *           partial reads/writes handled internally; 8 MiB default cap.
 * Server    poll()-driven, multiple clients, per-client bounded output
 *           queues (backpressure: never block the session on a slow client).
 * Client    connect + handshake, request/response with timeout, buffered
 *           event pump.
 * Security  peer credentials (SO_PEERCRED / getpeereid) exposed to the
 *           session for role assignment. */
#ifndef FDX_IPC_H
#define FDX_IPC_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include "ipc/json.h"

#define FDX_FRAME_HEADER 4
#define FDX_PROTO_VERSION    1
#define FDX_DEFAULT_MAX_MSG  (8u * 1024u * 1024u)       /* 8 MiB frame cap */
#define FDX_DEFAULT_QUEUE    (1024u * 1024u)            /* 1 MiB per-client out queue */

/* ---- framing ---- */
typedef struct { Sb buf; } FdxFrameReader;

void fr_init(FdxFrameReader *fr);
void fr_free(FdxFrameReader *fr);
void fr_reset(FdxFrameReader *fr);
/* feed raw bytes; when a full frame is available:
 *   returns 1, *out = malloc'd payload (caller frees), *outlen = length
 * 0 = need more data, -1 = protocol error (oversized/invalid header) */
int  fr_feed(FdxFrameReader *fr, const char *data, size_t n,
             char **out, size_t *outlen, size_t max_msg);
/* encode frame into sb: [4B BE len][payload] */
void fr_encode(Sb *sb, const char *payload, size_t len);
/* send one frame on fd, handling partial writes; 0 ok, -1 err */
int  fr_send_frame(int fd, const char *payload, size_t len, size_t max_msg);

/* ---- sockets ---- */
/* create, bind, listen (mode 0600, nonblocking, CLOEXEC). A leftover socket
 * file is only replaced after a failed connect probe proves it is dead.
 * 0 = ok, -1 = error (err filled). */
int  sock_create_listen(const char *path, size_t max_msg, char *err, size_t errn);
/* connect with timeout_ms; returns fd (CLOEXEC, nonblocking) or -1 */
int  sock_connect(const char *path, int timeout_ms);
int  sock_set_nonblock(int fd, int on);
/* peer credentials (PRD 15.2): 0 ok; uid/gid of the connected peer */
int  sock_peer_uid(int fd, uid_t *uid_out, gid_t *gid_out);
/* 1 only when the kernel says the peer runs as `want`; 0 when it does not
 * say, so a check with this fails closed */
int  sock_peer_is(int fd, uid_t want);
/* safe unlink: only when the path is a socket owned by us */
int  sock_unlink_own(const char *path);

/* ---- server ---- */
typedef struct IpcServer IpcServer;
typedef struct IpcSrvClient IpcSrvClient;   /* opaque handle */

typedef void (*IpcOnMsg)(IpcServer *srv, IpcSrvClient *cl,
                         char *payload, size_t len, void *ud);
typedef void (*IpcOnAccept)(IpcServer *srv, IpcSrvClient *cl, void *ud);
typedef void (*IpcOnClose)(IpcServer *srv, IpcSrvClient *cl, void *ud);

IpcServer *ipc_server_new(const char *socket_path, size_t max_msg,
                          size_t client_queue_limit,
                          IpcOnMsg on_msg, IpcOnAccept on_accept,
                          IpcOnClose on_close, void *ud);
/* create socket + listen; 0 ok, -1 err */
int   ipc_server_start(IpcServer *srv);
/* one poll iteration (timeout_ms); drains inbound, flushes outbound */
void  ipc_server_poll(IpcServer *srv, int timeout_ms);
/* enqueue a response. 0 = queued, 1 = dropped (too large, or far behind),
 * -1 = client gone */
int   ipc_server_send(IpcSrvClient *cl, const char *payload, size_t len);
void  ipc_server_close_client(IpcSrvClient *cl);
void  ipc_server_stop(IpcServer *srv);      /* closes all + unlinks socket file */
void  ipc_server_free(IpcServer *srv);
size_t ipc_server_client_count(IpcServer *srv);
/* send to every client where filter(ud2, cl) != 0 (filter NULL = all);
 * `event` decides whether it may be dropped for a slow one */
typedef int (*IpcClientFilter)(void *ud2, IpcSrvClient *cl);
void  ipc_server_broadcast(IpcServer *srv, const char *event, const char *payload, size_t len,
                           IpcClientFilter filter, void *ud2);

/* client handle accessors */
int    ipc_srvclient_id(IpcSrvClient *cl);      /* server-local id */
uid_t  ipc_srvclient_uid(IpcSrvClient *cl);
size_t ipc_srvclient_backlog(IpcSrvClient *cl);

/* ---- protocol envelope helpers ---- */
char *proto_request(const char *request_id, const char *method, JVal *payload, size_t *len_out);
char *proto_response(const char *request_id, int success, JVal *payload, size_t *len_out);
char *proto_error(const char *request_id, const char *code, const char *message, size_t *len_out);
/* parse inbound envelope; 0 ok, -1 malformed, -2 bad version/type.
 * all out strings + payload are owned (payload never NULL). */
int   proto_parse(const char *data, size_t len, char **type, char **request_id,
                  char **method, char **event, JVal **payload);
void  proto_free_fields(char *type, char *request_id, char *method, char *event, JVal *payload);

/* ---- client ---- */
typedef struct FdxIpcClient FdxIpcClient;

FdxIpcClient *ipc_client_new(const char *socket_path, size_t max_msg);
void  ipc_client_free(FdxIpcClient *c);
/* connect (timeout_ms); 0 ok */
int   ipc_client_connect(FdxIpcClient *c, int timeout_ms);
int   ipc_client_is_connected(FdxIpcClient *c);
/* perform system.hello handshake; 0 ok. role: "controller" or "observer" */
int   ipc_client_hello(FdxIpcClient *c, const char *client_name, const char *role,
                       JVal **hello_payload_out, char *err, size_t errn);
/* same with an explicit timeout. 0 ok, -1 no (usable) answer, -2 refused */
int   ipc_client_hello_timeout(FdxIpcClient *c, const char *client_name,
                               const char *role, int timeout_ms,
                               JVal **hello_payload_out, char *err, size_t errn);
/* requests give up within ~100 ms once *cancel is non-zero (another thread may
 * set it); the flag must outlive the client. NULL = never */
void  ipc_client_set_cancel(FdxIpcClient *c, const atomic_int *cancel);
/* called about every 100 ms while a request waits, so that the screen can show
 * that something goes on; it must not use the client. NULL = nothing */
void  ipc_client_set_tick(FdxIpcClient *c, void (*tick)(void *), void *ud);
/* send request and wait for the matching response (events are buffered).
 * payload is consumed. 0 ok: *success set, *resp_out = response payload
 * (owned; NULL when success==0 carries error payload). */
int   ipc_client_request(FdxIpcClient *c, const char *method, JVal *payload,
                         int timeout_ms, int *success, JVal **resp_out);
/* fire-and-forget raw frame */
int   ipc_client_send_raw(FdxIpcClient *c, const char *payload, size_t len);
/* raw socket fd (for external poll loops / tests) */
int   ipc_client_raw_fd(FdxIpcClient *c);
/* poll inbound: returns 1 = event received (*event, *payload owned, *seq),
 * 0 = nothing within timeout_ms, -1 = connection closed/error */
int   ipc_client_poll_event(FdxIpcClient *c, int timeout_ms,
                            char **event, JVal **payload, long *seq);
/* request with the connection's next event timeout helper used by TUI loop */
void  ipc_client_disconnect(FdxIpcClient *c);

#endif
