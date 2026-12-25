/* fdx - auth.h: provider credential store and `fdx auth` CLI.
 *
 * Credentials live in ~/.fdx/auth.json (0600, written atomically), in the form
 * of OnlyBash's. What an earlier fdx kept in ~/.fdx/auth/credentials.json is
 * taken over once; that file stays as it is. A file that cannot be read is
 * never written over. The store is keyed by a free-form provider id
 * (a slug); the model catalog is advisory and never restricts what can be
 * stored. Secrets are never printed: every display goes through auth_mask(),
 * and the interactive prompt echoes a fixed `****` placeholder.
 *
 * Which key a request gets: provider_key(). */
#ifndef FDX_AUTH_H
#define FDX_AUTH_H

#include <stddef.h>
#include <stdio.h>
#include "config.h"
#include "ipc/json.h"

#define AUTH_PROVIDER_MAX 64
#define AUTH_SECRET_MAX   8192      /* the token of a ChatGPT sign-in has more than 2000 */
#define AUTH_TIME_MAX     40

typedef struct {
    char provider[AUTH_PROVIDER_MAX];
    char kind[16];                    /* "api_key" or "oauth" */
    char api_key[AUTH_SECRET_MAX];
    char access_token[AUTH_SECRET_MAX];
    char refresh_token[AUTH_SECRET_MAX];
    char expires_at[AUTH_TIME_MAX];    /* ISO-8601 UTC, empty when unknown */
    char updated_at[AUTH_TIME_MAX];
    char id_token[AUTH_SECRET_MAX];    /* these four: of a ChatGPT sign-in */
    char account_id[128];
    char email[256];
    char plan[64];
} AuthCredential;                      /* about 34 KB */

/* ---- store ---- */

/* Resolve the store path: $FDX_AUTH_FILE, else ~/.fdx/auth.json.
 * Returns 0 on success. */
int auth_store_path(char *out, size_t n);
/* 1: a file of credentials is there and cannot be read; out says which and why,
 * never what is in it. It must not look like "no key". */
int auth_problem(char *out, size_t n);

/* Names in the store: a ChatGPT sign-in is "chatgpt" (also asked for as
 * "codex"), google is "gemini". An API key stored for codex keeps that name and
 * is found only without a sign-in. */

/* Load one provider's credential. 0 = found, -1 = absent/unreadable. */
int auth_load(const char *provider, AuthCredential *out);
/* Upsert a credential with an atomic temp-file + rename write. 0 = ok. */
int auth_store(const AuthCredential *cred);
/* Delete one provider. 0 = removed, -1 = absent, -2 = could not be saved. */
int auth_remove(const char *provider);
/* Provider ids present in the store, sorted. Caller frees with auth_free_list. */
int auth_list(char ***providers, size_t *n);
void auth_free_list(char **providers, size_t n);

/* What a request sends: the stored key, or the access token, renewed first when
 * less than two minutes are left. Malloc'd, or NULL. */
char *auth_stored_key(const char *provider);
/* The token of the ChatGPT sign-in and its account, both malloc'd, renewed when
 * it ends soon. renew: the server refused *token (yours to free), get another.
 * 0 = there; else msg says what to do. One renewal at a time over all processes. */
int auth_chatgpt_token(char **token, char **account_id, int renew, char *msg, size_t n);

/* An object of its own in the same file, beside the providers: what mcp_oauth.c
 * keeps for a server. "credentials" is the providers' own. Every writer of the file holds a lock, so that sessions
 * do not lose each other's entries. */
JVal *auth_section_get(const char *section, const char *key);           /* owned, or NULL */
/* value NULL removes it; value is not taken. 0 = ok, also when there was none. */
int auth_section_set(const char *section, const char *key, const JVal *value);
/* The same, only while its access_token is still was_token: 1 = it is not. */
int auth_section_change(const char *section, const char *key, const char *was_token, const JVal *value);
/* Holds other processes off from one key while it is renewed: a descriptor for
 * close(), -1 when another one kept it for longer than timeout_ms. */
int auth_section_lock(const char *key, int timeout_ms);

/* ---- helpers ---- */

/* Mask a secret for display, as OnlyBash does: its first letters and the last
 * four characters (`sk-ant-…abcd`), dots for a short one. */
void auth_mask(const char *secret, char *out, size_t n);

/* 1 when expires_at is set, parseable and in the past. */
int auth_credential_expired(const AuthCredential *c);

/* 1 when it is one of the built-in providers. This is advisory only: any valid
 * provider slug may be configured. */
int auth_provider_valid(const char *provider);

/* Trim, lowercase and validate a provider id as [a-z0-9][a-z0-9._-]*.
 * Writes the normalized id to out and returns 0, or -1 when it is empty or
 * not a slug. */
int auth_provider_normalize(const char *in, char *out, size_t n);

/* ---- which key a request gets ----
 * The first of: FDX_API_KEY (for the provider the settings chose, no other),
 * ANTHROPIC_AUTH_TOKEN (anthropic), "apiKey", "apiKeyHelper", the variables of
 * "apiKeyEnv" and <PROVIDER>_API_KEY, what `fdx auth login` stored. */
typedef struct {
    char *key;                   /* provider_key_free() */
    char source[160];            /* for the person, never with the key in it */
    char problem[200];           /* why the helper gave none */
    int from_helper, token;      /* token: goes as "authorization: Bearer" */
} ProviderKey;
int  provider_key(const Config *c, const char *name, ProviderKey *out);      /* 1 = there is one */
void provider_key_free(ProviderKey *k);
/* Is there one? No helper is started; that there is a helper counts. */
int  provider_has_key(const Config *c, const char *name, char *source, size_t n);
/* It can be used now: an address, and a key where it needs one. */
int  provider_configured(const Config *c, const char *name);
/* What it lacks and the command that adds it, malloc'd; NULL = nothing. */
char *provider_problem(const Config *c, const char *name);
/* Said once, when the order above takes another key than fdx did before it had
 * this order; NULL otherwise. */
char *provider_order_notice(const Config *c);

/* What a request to c->provider says of the person: header lines
 * ("name: value\n"): the key, the provider's "headers" and, for anthropic,
 * ANTHROPIC_CUSTOM_HEADERS. */
typedef struct {
    char *lines;                 /* auth_headers_free() */
    int has_key, from_helper;
    int needs_key;               /* the provider wants one */
    int bad;                     /* ANTHROPIC_CUSTOM_HEADERS cannot be sent: problem says why */
    char problem[200];           /* of the helper as well */
    char source[160];
    char *token;                 /* the one of a ChatGPT session, which can be renewed; else NULL */
} AuthHeaders;
/* renew: run the helper again, its last answer was refused. */
void auth_headers(AuthHeaders *out, const Config *c, int anthropic, int renew);
void auth_headers_free(AuthHeaders *h);

/* <PROVIDER>_API_KEY, uppercased with non-alphanumerics replaced by '_'. */
void auth_key_env(const char *provider, char *out, size_t n);

/* Read a secret from a terminal, showing nothing of it, or a line of piped
 * stdin. 0 = ok, -1 = empty, -2 = Ctrl+C, -3 = it does not fit (never cut). */
int auth_prompt_secret(const char *prompt, char *out, size_t n);

/* ---- OAuth-style login ---- */

/* Endpoints are configuration, never invented: they come from
 * FDX_AUTH_<PROVIDER>_AUTH_URL and FDX_AUTH_<PROVIDER>_TOKEN_URL.
 * Returns 0 when at least one is set. */
int auth_oauth_endpoints(const char *provider, char *auth_url, size_t an,
                         char *token_url, size_t tn);

/* Token exchange hook: tests pass a stub, the CLI passes the curl one. */
typedef int (*AuthExchanger)(const char *token_url, const char *code,
                             char *access, size_t access_n,
                             char *refresh, size_t refresh_n,
                             char *expires_at, size_t expires_n,
                             char *err, size_t err_n);

/* Exchange a pasted code against a configured token endpoint and store the
 * result. Without a token endpoint the pasted value is stored as the access
 * token (token-paste path). Returns 0 = exchanged, 1 = stored pasted token,
 * -1 = error (msg explains, never containing the secret). */
int auth_login(const char *provider, const char *code, AuthExchanger exchange,
               AuthCredential *out, char *msg, size_t msgn);

/* Real exchanger: POST grant_type=authorization_code to token_url with curl
 * (argv, no shell) and parse the JSON token response. */
int auth_exchange_curl(const char *token_url, const char *code,
                       char *access, size_t access_n,
                       char *refresh, size_t refresh_n,
                       char *expires_at, size_t expires_n,
                       char *err, size_t err_n);

/* Refresh hook: exchange a refresh token for a new access token. */
typedef int (*AuthRefresher)(const char *token_url, const char *refresh_token,
                             char *access, size_t access_n,
                             char *refresh, size_t refresh_n,
                             char *expires_at, size_t expires_n,
                             char *err, size_t err_n);

/* Refresh a stored OAuth credential against FDX_AUTH_<PROVIDER>_TOKEN_URL
 * and store the rotated tokens. 0 = refreshed. */
int auth_refresh(const char *provider, AuthRefresher refresh,
                 AuthCredential *out, char *msg, size_t msgn);
int auth_refresh_curl(const char *token_url, const char *refresh_token,
                      char *access, size_t access_n, char *refresh, size_t refresh_n,
                      char *expires_at, size_t expires_n, char *err, size_t err_n);

/* ---- device-code login ---- */
typedef int (*AuthDeviceStart)(const char *auth_url, const char *client_id,
                               char *device_code, size_t dcn,
                               char *user_code, size_t ucn,
                               char *verify_uri, size_t vun,
                               int *interval, char *err, size_t errn);
typedef int (*AuthDevicePoll)(const char *token_url, const char *client_id,
                              const char *device_code,
                              char *access, size_t an, char *refresh, size_t rn,
                              char *expires, size_t en, char *err, size_t errn);

/* Device-code flow when FDX_AUTH_<PROVIDER>_CLIENT_ID and auth/token URLs are
 * configured. Prints the verification prompt to notice (may be NULL), polls
 * until the token arrives or expires, and stores the credential. 0 = stored. */
int auth_device_login(const char *provider, AuthDeviceStart start,
                      AuthDevicePoll poll, FILE *notice,
                      AuthCredential *out, char *msg, size_t msgn);

/* PKCE loopback flow (code_challenge_method=plain): prints the authorize URL,
 * receives the code on 127.0.0.1, exchanges it and stores the credential.
 * 0 = stored. */
int auth_pkce_login(const char *provider, FILE *notice,
                    AuthCredential *out, char *msg, size_t msgn);

/* `fdx auth ...` entry point (argv[0] == "auth"). 0 = ok. */
int auth_cli(int argc, char **argv);
/* Reads the configuration as it is now, for the caller to free; before auth_cli(). */
void auth_cli_config(Config *(*load)(void));

#endif
