/* fdx - mcp_oauth.h: signing in to a remote MCP server (OAuth 2.1).
 *
 * As Claude Code documents it: the server's 401 leads to its protected
 * resource metadata (RFC 9728) and that to the authorization server's (RFC
 * 8414); fdx registers itself there (RFC 7591) unless the entry has a client
 * id, and the person's yes comes back as a code with state, issuer and PKCE.
 *
 * What it gets is kept in the file of `fdx auth` (0600), under the name and the
 * address of the server and what its entry says about the sign-in: another
 * entry of the same name, which a project may bring, finds none of it. No text
 * from here holds a secret. */
#ifndef FDX_MCP_OAUTH_H
#define FDX_MCP_OAUTH_H

#include "mcp.h"

/* The token for a server, malloc'd, or NULL. One that is about to expire is
 * renewed first, and so is `rejected`, which the server has just refused. */
char *mcp_oauth_token(const McpServerCfg *c, const char *rejected, volatile int *stop);
/* A token that the server refuses, and works without. */
void mcp_oauth_drop_token(const McpServerCfg *c, const char *token);

enum { MCP_OAUTH_NONE = 0, MCP_OAUTH_SECRET = 1, MCP_OAUTH_SIGNED_IN = 2 };
/* The two flags for what is stored. */
int mcp_oauth_state(const McpServerCfg *c);
/* The client secret of `fdx mcp add --client-secret`; 0 on success. */
int mcp_oauth_set_secret(const McpServerCfg *c, const char *secret);
/* Signs out: forgets the tokens, and tells the authorization server unless
 * `everything`, which is for a server that is taken out and forgets its secret,
 * too. 1 = there was nothing, 0 = done, -1 = the store could not be written;
 * `note` says when the authorization server did not take part. */
int mcp_oauth_logout(const McpServerCfg *c, int everything, char *note, size_t n);
/* The scope that a refusal asked for, for the next sign-in. */
void mcp_oauth_wants(const McpServerCfg *c, const char *scope);
/* Has the person been told that this server needs a sign-in? set: 1 yes now,
 * 0 it works again, -1 only ask. Returns what it was. */
int mcp_oauth_told(const McpServerCfg *c, int set);

/* A value of a WWW-Authenticate header, malloc'd, or NULL. */
char *mcp_oauth_challenge(const char *header, const char *name);
/* Credentials go only over TLS or to this machine. */
int mcp_oauth_may_send(const char *url);
/* The same for the page of a sign-in, which must also be harmless to print. */
int mcp_oauth_may_open(const char *url);

/* ---- pieces that another sign-in (account.c) needs too ---- */
void oauth_base64url(const unsigned char *in, size_t n, char *out);
/* 43 characters that nobody can guess, malloc'd; NULL when the system has none. */
char *oauth_random_text(void);
/* A field of "a=b&c=d", decoded and malloc'd, or NULL. */
char *oauth_field(const char *query, const char *name);

/* ---- one sign-in ---- */
typedef struct McpSignIn {
    const McpServerCfg *c;
    char *url;                    /* for the browser */
    char *state, *verifier, *redirect;
    char *issuer;                 /* NULL: the server has no metadata */
    int   iss_promised;
    char *token_url, *revoke_url, *resource, *scope;
    char *client, *secret, *method;
} McpSignIn;

/* Finds out where to sign in and prepares the address. port: where the answer
 * will be awaited. 0, or -1 with err. */
int mcp_oauth_begin(McpSignIn *in, const McpServerCfg *c, int port, volatile int *stop,
                    char *err, size_t errn);
/* The answer, "code=..&state=.." or an address that has it. 0: *code is
 * malloc'd. 1: it is not of this sign-in, which goes on. -1: it has failed. */
int mcp_oauth_answer(const McpSignIn *in, const char *answer, char **code, char *err, size_t errn);
/* Turns the code into tokens and stores them. */
int mcp_oauth_finish(McpSignIn *in, const char *code, volatile int *stop, char *err, size_t errn);
void mcp_oauth_end(McpSignIn *in);

#endif
