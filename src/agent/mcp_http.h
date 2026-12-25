/* fdx - mcp_http.h: the messages of an MCP server over HTTP.
 *
 * Streamable HTTP (each message is a POST, the answer is JSON or an event
 * stream) and the older HTTP+SSE (one GET stream brings all answers). mcp.c
 * sees neither: it sends a message and reads messages, as from a pipe.
 *
 * The host's curl does the work, one process for each request. The address
 * and the headers can hold keys: they go through a pipe, never into argv, a
 * log line or an error text. */
#ifndef FDX_MCP_HTTP_H
#define FDX_MCP_HTTP_H

#include <stddef.h>

typedef struct McpHttp McpHttp;

/* `url` and `headers` ("Name: value") are copied. With public_only an internal
 * host is refused, whatever its name leads to. `stop` ends every wait once it
 * is non-zero; it must outlive the connection. */
McpHttp *mcp_http_new(const char *url, char *const *headers, int nheaders,
                      int sse, int public_only, size_t max_msg, volatile int *stop);
/* Tells the server that the session has ended, waiting a moment at most. */
void mcp_http_free(McpHttp *h);

/* Older transport: opens the stream and waits for the address of the server's
 * inbox. The other one has nothing to open. 0 on success. */
int mcp_http_open(McpHttp *h, int timeout_ms);
/* Sends one JSON message. 0 = the server took it. `aside`: no answer follows,
 * and one that is still awaited must not get lost. */
int mcp_http_send(McpHttp *h, const char *json, int aside, int timeout_ms,
                  volatile int *cancel);
/* The next message, malloc'd without line breaks; -1 when none will come. */
int mcp_http_next(McpHttp *h, char **msg, int timeout_ms, volatile int *cancel);

/* Opens the stream on which a server speaks by itself, if it has one, without
 * waiting for it; it is opened again when it ends, twice a minute at most. */
void mcp_http_listen(McpHttp *h);
/* A message that is there already, malloc'd; -1 when there is none. */
int mcp_http_poll(McpHttp *h, char **msg);

/* After initialize: the version that the server chose, sent from then on. */
void mcp_http_set_version(McpHttp *h, const char *version);
/* Revision 2026-07-28 (mcp_modern.h): no session, a refusal comes with a reason
 * that mcp_http_next() gives, and closing its answer cancels a request. on 0:
 * back to what a server of before expects. */
void mcp_http_modern(McpHttp *h, const char *version, int on);
/* The headers of the next message besides those of every one; taken. */
void mcp_http_with(McpHttp *h, char **headers, int n);
/* .. as mcp_http_listen(), but with this message and its headers. */
void mcp_http_subscribe(McpHttp *h, const char *json, char **headers, int n);
/* The answer that is awaited is no longer wanted. */
void mcp_http_drop(McpHttp *h);
/* 1: the last message was the reason of a refusal. */
int mcp_http_refused(const McpHttp *h);
/* A server whose entry sets a time limit may be silent for that long. */
void mcp_http_patient(McpHttp *h, int ms);

/* Why the last call failed; never holds the address or a header. */
const char *mcp_http_error(const McpHttp *h);
/* HTTP status of the last answer, 0 when there was none. */
int mcp_http_status(const McpHttp *h);
/* The connection is of no more use. 1: the server has forgotten the session or
 * closed its stream before it took the message, which can be sent again on a
 * new connection; 2: after that. */
int mcp_http_lost(const McpHttp *h);

/* What the last refusal (401, 403) says in WWW-Authenticate, or NULL. */
const char *mcp_http_challenge(const McpHttp *h);

/* One plain request and all of its answer, whatever the status: for signing in
 * to a server (mcp_oauth.c). With a body or headers it follows a redirect only
 * at the same origin.
 * `body` goes with the type `ctype`. -1: there was no answer, err says why. */
typedef struct { int status; char *body, *challenge; } McpReply;
int mcp_http_fetch(const char *method, const char *url, char *const *headers, int nheaders,
                   const char *ctype, const char *body, int public_only, int timeout_ms,
                   volatile int *stop, McpReply *r, char *err, size_t errn);
void mcp_reply_free(McpReply *r);

/* "https://host:port" of an address, malloc'd; NULL when it is not http(s). */
char *mcp_http_origin(const char *url);

#endif
