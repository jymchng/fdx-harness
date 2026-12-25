/* fdx - mcp_modern.h: revision 2026-07-28 of the Model Context Protocol.
 *
 * It has no handshake and no session: each request says in _meta which
 * revision it is and what the client can do, and over HTTP repeats some of it
 * in headers. A server that knows only the revisions before it is asked once
 * (server/discover) and then gets the handshake. Here is what a request needs;
 * mcp.c sends it. */
#ifndef FDX_MCP_MODERN_H
#define FDX_MCP_MODERN_H

#include "../ipc/json.h"

#define MCP_MODERN "2026-07-28"
#define MCP_NEWEST_OLDER "2025-11-25"     /* what the handshake asks for */
#define MCP_MAX_MIRRORED 32         /* arguments of one tool that go into headers */

/* What a list of revisions means for us. */
enum { MCP_SPEAKS_NONE = 0, MCP_SPEAKS_MODERN = 1, MCP_SPEAKS_OLDER = 2 };
int mcp_speaks(const JVal *versions);

/* MCP_PROTOCOL_NEGOTIATION: 1 "auto", ask every server; -1 "legacy", none;
 * 0 ask those that are not known to be bad at being asked. */
int mcp_negotiation(void);

/* What fdx can do for a server, as in initialize; owned. */
JVal *mcp_client_can(void);
JVal *mcp_client_info(void);
/* The three fields that every request carries, into params._meta. */
void mcp_modern_meta(JVal *params);
/* An error of this revision, which no older server gives. */
int mcp_modern_error(long code);

/* The headers of one request ("Name: value", malloc'd): Mcp-Method, Mcp-Name,
 * and those that the tool's inputSchema asks for with "x-mcp-header". */
int mcp_modern_headers(const char *method, const JVal *params, const char *schema_json, char **hs, int max);
/* What is wrong with an "x-mcp-header" of this inputSchema, or NULL. A tool
 * with such a mistake must not be offered over HTTP. */
const char *mcp_mirrored_problem(const JVal *schema);

/* Servers that do not answer the question, or end at it, are not asked for 7
 * days (~/.config/fdx/mcp-older.json). `what`: the command, kept as a number. */
int mcp_older_known(const char *what);
void mcp_older_note(const char *what);

#endif
