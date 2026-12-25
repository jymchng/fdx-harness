/* fdx - mcp_oauth.c: see mcp_oauth.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mcp_oauth.h"
#include "mcp_modern.h"
#include "mcp_http.h"
#include "weburl.h"
#include "../auth.h"
#include "../log.h"
#include "../sha256.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define SECTION         "mcp"
#define REQUEST_MS      30000
#define EARLY_S         60          /* a token that ends this soon is renewed */

static const char *text_of(const JVal *o, const char *key) { return j_as_str(j_obj_get(o, key), ""); }

static void wipe(char *s) {
    if (!s) return;
    volatile char *p = s;
    while (*p) *p++ = 0;
    free(s);
}

static int in_list(const JVal *list, const char *word) {
    for (size_t i = 0; i < j_arr_len(list); i++)
        if (!strcmp(j_as_str(j_arr_get(list, i), ""), word)) return 1;
    return 0;
}

/* Text of a server for a terminal: short, and nothing that acts there. */
static void said(char *err, size_t n, const char *what, const char *text) {
    char *cut = xstrndup(text, strnlen(text, 160)), *safe = utf8_visible(cut);
    snprintf(err, n, "%s%s%s", what, *safe ? ": " : "", safe);
    free(cut);
    free(safe);
}

/* ---- the store ---- */

static char *key_of(const McpServerCfg *c) {
    const JVal *o = j_obj_get(c->written, "oauth");
    char *text = xstrdupf("%s\n%s\n%s", c->url ? c->url : "", text_of(o, "clientId"), text_of(o, "authServerMetadataUrl"));
    unsigned char d[32];
    char hex[33];
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, text, strlen(text));
    sha256_final(&s, d);
    for (int i = 0; i < 16; i++) snprintf(hex + i * 2, 3, "%02x", d[i]);
    free(text);
    return xstrdupf("%s|%s", c->name, hex);
}

static JVal *load(const McpServerCfg *c) {
    char *key = key_of(c);
    JVal *v = c->url ? auth_section_get(SECTION, key) : NULL;
    free(key);
    if (v && v->t != J_OBJ) { j_free(v); v = NULL; }
    return v;
}

static int save(const McpServerCfg *c, const JVal *v) {
    char *key = key_of(c);
    int rc = auth_section_set(SECTION, key, v && v->n ? v : NULL);
    free(key);
    return rc;
}

static int hold(const McpServerCfg *c) {
    char *key = key_of(c);
    int fd = auth_section_lock(key, REQUEST_MS + 5000);
    free(key);
    return fd;
}

static void let_go(int fd) { if (fd >= 0) close(fd); }

static void put(JVal *o, const char *key, const char *value) {
    j_free(j_obj_take(o, key));
    if (value && *value) j_obj_set(o, key, j_str(value));
}

/* Everything of a sign-in; the secret of the person and what they were told
 * about the server stay. */
static void clear_sign_in(JVal *o) {
    static const char *const KEYS[] = { "accessToken", "refreshToken", "expiresAt", "scope", "issuer", "tokenUrl",
                                        "revokeUrl", "resource", "client", "clientSecret", "method", "server", NULL };
    for (int i = 0; KEYS[i]; i++) j_free(j_obj_take(o, KEYS[i]));
}

/* ---- requests ---- */

int mcp_oauth_may_send(const char *url) {
    WebUrl u;
    if (!url || web_url_parse(url, &u) != 0) return 0;
    size_t n = strlen(u.host);
    int ok = u.https || !strcmp(u.host, "localhost") || (n > 10 && !strcmp(u.host + n - 10, ".localhost")) ||
             !strcmp(u.host, "127.0.0.1") || !strcmp(u.host, "::1");
    free(u.url);
    return ok;
}

/* With the headers of the entry only where they belong: at the server itself.
 * Its Authorization is no part of a sign-in. */
static int ask(const McpServerCfg *c, const char *method, const char *url, const char *extra, const char *ctype,
               const char *body, volatile int *stop, McpReply *r, char *err, size_t errn) {
    char *hs[FDX_MCP_MAX_ARGS + 1], *here = mcp_http_origin(url), *own = mcp_http_origin(c->url);
    int n = 0;
    for (int i = 0; here && own && !strcmp(here, own) && i < c->nheaders; i++)
        if (strncasecmp(c->headers[i], "authorization:", 14)) hs[n++] = c->headers[i];
    if (extra) hs[n++] = (char *)extra;
    int rc = mcp_http_fetch(method, url, hs, n, ctype, body, c->project && !c->private_ok, REQUEST_MS, stop, r, err, errn);
    if (rc != 0 && here && strncmp(err, "Stopped", 7)) {
        char *why = xstrdupf("%.120s: %s", here, err);
        snprintf(err, errn, "%s", why);
        free(why);
    }
    free(here);
    free(own);
    return rc;
}

/* A document of metadata. 0, 1 when it is not there, -1. */
static int get_json(const McpServerCfg *c, const char *url, volatile int *stop, JVal **out, char *err, size_t errn) {
    McpReply r;
    *out = NULL;
    if (ask(c, "GET", url, NULL, NULL, NULL, stop, &r, err, errn) != 0) return -1;
    if (r.status == 200) *out = j_parse(r.body, strlen(r.body));
    if (*out && (*out)->t != J_OBJ) { j_free(*out); *out = NULL; }
    mcp_reply_free(&r);
    return *out ? 0 : 1;
}

/* "https://host/a/b" -> "https://host" + well_known + "/a/b" */
static char *well_known(const char *url, const char *what, int with_path) {
    char *o = mcp_http_origin(url);
    const char *path = strstr(url, "://");
    path = path ? path + 3 + strcspn(path + 3, "/?#") : "";
    size_t n = with_path ? strcspn(path, "?#") : 0;
    while (n && path[n - 1] == '/') n--;
    char *full = o ? xstrdupf("%s/.well-known/%s%.*s", o, what, (int)n, path) : NULL;
    free(o);
    return full;
}

static int same_issuer(const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    while (n && a[n - 1] == '/') n--;
    while (m && b[m - 1] == '/') m--;
    return n == m && !strncmp(a, b, n);
}

/* Is the server that the metadata speaks of the one of the entry? */
static int covers(const char *resource, const char *url) {
    char *a = mcp_http_origin(resource), *b = mcp_http_origin(url);
    int ok = a && b && !strcmp(a, b);
    if (ok) {
        const char *p = strstr(resource, "://") + 3, *q = strstr(url, "://") + 3;
        p += strcspn(p, "/?#");
        q += strcspn(q, "/?#");
        size_t n = strcspn(p, "?#"), m = strcspn(q, "?#");
        while (n && p[n - 1] == '/') n--;
        ok = n <= m && !strncmp(p, q, n) && (n == m || q[n] == '/');
    }
    free(a);
    free(b);
    return ok;
}

char *mcp_oauth_challenge(const char *header, const char *name) {
    size_t n = strlen(name);
    for (const char *p = header; p && *p; ) {
        p += strspn(p, " ,\t");
        size_t k = strcspn(p, "= ,\t");
        const char *v = p + k;
        if (*v != '=') { p = v; continue; }         /* the name of the scheme */
        v++;
        int hit = k == n && !strncasecmp(p, name, n);
        Sb b; sb_init(&b);
        sb_add(&b, "");
        if (*v == '"') {
            for (v++; *v && *v != '"'; v++) {
                if (*v == '\\' && v[1]) v++;
                sb_addch(&b, *v);
            }
            if (*v) v++;
        } else while (*v && *v != ',' && *v != ' ') sb_addch(&b, *v++);
        if (hit) return b.s;
        sb_free(&b);
        p = v;
    }
    return NULL;
}

/* ---- a sign-in ---- */

void oauth_base64url(const unsigned char *in, size_t n, char *out) {
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)in[i] << 16 | (i + 1 < n ? in[i + 1] : 0u) << 8 | (i + 2 < n ? in[i + 2] : 0u);
        for (size_t k = 0; k < 4 && k < n - i + 1; k++) *out++ = A[v >> (18 - 6 * k) & 63];
    }
    *out = 0;
}

char *oauth_random_text(void) {
    unsigned char raw[32];
    char text[48];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, raw, sizeof raw) : -1;
    if (fd >= 0) close(fd);
    if (n != (ssize_t)sizeof raw) return NULL;       /* nothing weaker instead */
    oauth_base64url(raw, sizeof raw, text);
    return xstrdup(text);
}

static void add_param(Sb *b, const char *key, const char *value) {
    if (!value || !*value) return;
    if (b->len && !strchr("?&", b->s[b->len - 1])) sb_addch(b, '&');
    sb_addf(b, "%s=", key);
    for (const char *p = value; *p; p++)
        if (isalnum((unsigned char)*p) || strchr("-._~", *p)) sb_addch(b, *p);
        else sb_addf(b, "%%%02X", (unsigned char)*p);
}

/* The scopes to ask for, as documented: those of the entry; those of the
 * metadata that the entry names; those that a refusal asked for; those that the
 * server itself lists. Never all that an authorization server has. */
static char *choose_scope(const JVal *oauth, const JVal *meta, const char *asked, const char *challenged,
                          const JVal *resource) {
    const char *pinned = text_of(oauth, "scopes");
    const JVal *list = *text_of(oauth, "authServerMetadataUrl") ? j_obj_get(meta, "scopes_supported") : NULL;
    if (*pinned) {
        int more = in_list(j_obj_get(meta, "scopes_supported"), "offline_access") && !strstr(pinned, "offline_access");
        return xstrdupf("%s%s", pinned, more ? " offline_access" : "");
    }
    if (!list && asked && *asked) return xstrdup(asked);
    if (!list && challenged && *challenged) return xstrdup(challenged);
    if (!list) list = j_obj_get(resource, "scopes_supported");
    Sb b; sb_init(&b);
    sb_add(&b, "");
    for (size_t i = 0; i < j_arr_len(list); i++) {
        const char *s = j_as_str(j_arr_get(list, i), "");
        if (*s) sb_addf(&b, "%s%s", b.len ? " " : "", s);
    }
    return b.s;
}

/* What the authorization server says about itself. 0 with *meta, also NULL when
 * it says nothing; -1. */
static int find_metadata(const McpServerCfg *c, const char *issuer, int named, volatile int *stop,
                         JVal **meta, char *err, size_t errn) {
    char *at[4] = { well_known(issuer, "oauth-authorization-server", 1), well_known(issuer, "openid-configuration", 1), NULL, NULL };
    size_t n = strcspn(issuer, "?#");
    while (n && issuer[n - 1] == '/') n--;
    at[2] = xstrdupf("%.*s/.well-known/openid-configuration", (int)n, issuer);
    if (!named) at[3] = well_known(issuer, "oauth-authorization-server", 0);
    int rc = 1;
    *meta = NULL;
    for (int i = 0; i < 4 && rc == 1; i++)
        if (at[i] && !(i && at[i - 1] && !strcmp(at[i], at[i - 1]))) rc = get_json(c, at[i], stop, meta, err, errn);
    for (int i = 0; i < 4; i++) free(at[i]);
    if (rc == 0 && named && !same_issuer(text_of(*meta, "issuer"), issuer)) {
        char *got = utf8_visible(text_of(*meta, "issuer")), *want = utf8_visible(issuer);
        snprintf(err, errn, "Issuer mismatch in the metadata of the authorization server: expected \"%.120s\", received \"%.120s\"",
                 want, got);
        free(got);
        free(want);
        return -1;
    }
    return rc < 0 ? -1 : 0;
}

/* fdx has no client id here: ask for one. */
static int register_client(McpSignIn *in, const JVal *meta, const char *url, volatile int *stop, char *err, size_t errn) {
    static const char *const METHODS[] = { "none", "client_secret_post", "client_secret_basic", NULL };
    const JVal *takes = j_obj_get(meta, "token_endpoint_auth_methods_supported");
    const char *method = "none";
    for (int i = 0; takes && METHODS[i]; i++) if (in_list(takes, METHODS[i])) { method = METHODS[i]; break; }
    JVal *o = j_obj(), *uris = j_arr(), *grants = j_arr(), *types = j_arr();
    j_arr_add(uris, j_str(in->redirect));
    j_arr_add(grants, j_str("authorization_code"));
    j_arr_add(grants, j_str("refresh_token"));
    j_arr_add(types, j_str("code"));
    j_obj_set(o, "client_name", j_str("fdx"));
    j_obj_set(o, "redirect_uris", uris);
    j_obj_set(o, "grant_types", grants);
    j_obj_set(o, "response_types", types);
    j_obj_set(o, "token_endpoint_auth_method", j_str(method));
    if (*in->scope) j_obj_set(o, "scope", j_str(in->scope));
    char *body = j_dump(o);
    j_free(o);
    McpReply r;
    int rc = ask(in->c, "POST", url, NULL, "application/json", body, stop, &r, err, errn);
    free(body);
    if (rc != 0) return -1;
    JVal *got = j_parse(r.body, strlen(r.body));
    const char *id = text_of(got, "client_id"), *why = text_of(got, "error_description");
    if (r.status / 100 == 2 && *id) {
        in->client = xstrdup(id);
        in->secret = *text_of(got, "client_secret") ? xstrdup(text_of(got, "client_secret")) : NULL;
        const char *chosen = text_of(got, "token_endpoint_auth_method");
        in->method = xstrdup(*chosen ? chosen : in->secret && !strcmp(method, "none") ? "client_secret_basic" : method);
    } else {
        char what[100];
        snprintf(what, sizeof what, "The authorization server did not register fdx (HTTP %d)", r.status);
        said(err, errn, what, *why ? why : text_of(got, "error"));
        rc = -1;
    }
    j_free(got);
    mcp_reply_free(&r);
    return rc;
}

/* An address of the metadata that is shown on the terminal and given to the
 * browser: no byte that acts there, and as safe as one that gets credentials. */
int mcp_oauth_may_open(const char *url) {
    for (const char *p = url; p && *p; p++)
        if ((unsigned char)*p <= 0x20 || (unsigned char)*p >= 0x7f || *p == '#') return 0;
    return mcp_oauth_may_send(url);
}

int mcp_oauth_begin(McpSignIn *in, const McpServerCfg *c, int port, volatile int *stop, char *err, size_t errn) {
    memset(in, 0, sizeof *in);
    err[0] = 0;
    in->c = c;
    const JVal *oauth = j_obj_get(c->written, "oauth");
    const char *fixed = text_of(oauth, "authServerMetadataUrl");
    in->redirect = xstrdupf("http://localhost:%d/callback", port);
    in->state = oauth_random_text();
    in->verifier = oauth_random_text();
    if (!in->state || !in->verifier) { snprintf(err, errn, "there is no source of random numbers"); return -1; }
    if (*fixed && strncmp(fixed, "https://", 8)) {
        snprintf(err, errn, "'authServerMetadataUrl' must begin with https://");
        return -1;
    }

    /* what the server says when it is asked without a token */
    McpReply r;
    static const char HELLO[] = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":"
                                "\"" MCP_NEWEST_OLDER "\",\"capabilities\":{},\"clientInfo\":{\"name\":\"fdx\",\"version\":\"2.0\"}}}";
    if (ask(c, "POST", c->url, NULL, NULL, HELLO, stop, &r, err, errn) != 0) return -1;
    char *where = mcp_oauth_challenge(r.challenge, "resource_metadata"), *scope = mcp_oauth_challenge(r.challenge, "scope");
    mcp_reply_free(&r);

    JVal *resource = NULL, *meta = NULL, *stored = load(c);
    int rc = 1;
    for (int i = where ? 0 : 1; i < 3 && rc == 1; i++) {
        char *at = i ? well_known(c->url, "oauth-protected-resource", i == 1) : xstrdup(where);
        rc = get_json(c, at, stop, &resource, err, errn);
        free(at);
    }
    free(where);
    const char *names = text_of(resource, "resource");
    if (rc == 0 && *names && !covers(names, c->url)) {
        said(err, errn, "The server's metadata is about another address", names);
        rc = -1;
    }
    char *issuer = NULL;
    if (rc >= 0) {
        const char *first = j_as_str(j_arr_get(j_obj_get(resource, "authorization_servers"), 0), "");
        issuer = *first ? xstrdup(first) : mcp_http_origin(c->url);
        char *plain = mcp_http_origin(issuer);
        if (!plain) said(err, errn, "The authorization server has no http(s) address", issuer);
        rc = !plain ? -1 : *fixed ? get_json(c, fixed, stop, &meta, err, errn)
                         : find_metadata(c, issuer, *first != 0, stop, &meta, err, errn);
        free(plain);
        if (*fixed && rc == 1) { snprintf(err, errn, "'authServerMetadataUrl' does not lead to metadata"); rc = -1; }
    }
    char *authorize = NULL, *enroll = NULL;
    if (rc >= 0) {
        rc = 0;
        if (meta) {
            in->issuer = xstrdup(text_of(meta, "issuer"));
            in->iss_promised = j_as_bool(j_obj_get(meta, "authorization_response_iss_parameter_supported"), 0);
            authorize = xstrdup(text_of(meta, "authorization_endpoint"));
            in->token_url = xstrdup(text_of(meta, "token_endpoint"));
            in->revoke_url = xstrdup(text_of(meta, "revocation_endpoint"));
            enroll = xstrdup(text_of(meta, "registration_endpoint"));
        } else {                                    /* the addresses of before there was metadata */
            char *o = mcp_http_origin(issuer);
            authorize = xstrdupf("%s/authorize", o);
            in->token_url = xstrdupf("%s/token", o);
            enroll = xstrdupf("%s/register", o);
            free(o);
        }
        const JVal *pkce = j_obj_get(meta, "code_challenge_methods_supported");
        char *t = mcp_http_origin(in->token_url);
        if (!*authorize || !t) {
            snprintf(err, errn, "The metadata of the authorization server has no usable addresses");
            rc = -1;
        } else if (!mcp_oauth_may_open(authorize)) {
            said(err, errn, "Refusing to open the address of the authorization server: it must use https (or this machine) "
                 "and have only plain characters", authorize);
            rc = -1;
        } else if (pkce && !in_list(pkce, "S256")) {
            snprintf(err, errn, "Incompatible auth server: does not support PKCE with S256");
            rc = -1;
        }
        free(t);
    }
    if (rc == 0) {
        if (resource) in->resource = xstrdup(*names ? names : c->url);
        in->scope = choose_scope(oauth, meta, text_of(stored, "wants"), scope, resource);
        const char *id = text_of(oauth, "clientId"), *secret = text_of(stored, "ownSecret");
        if (*id) {
            const JVal *takes = j_obj_get(meta, "token_endpoint_auth_methods_supported");
            in->client = xstrdup(id);
            in->secret = *secret ? xstrdup(secret) : NULL;
            in->method = xstrdup(!*secret ? "none" : !takes || in_list(takes, "client_secret_basic") ? "client_secret_basic"
                                 : "client_secret_post");
        } else if (!*enroll) {
            snprintf(err, errn, "Incompatible auth server: does not support dynamic client registration; "
                     "register fdx there by hand and add the server with --client-id");
            rc = -1;
        } else rc = register_client(in, meta, enroll, stop, err, errn);
    }
    if (rc == 0) {
        unsigned char d[32];
        char challenge[48];
        Sha256 s;
        sha256_init(&s);
        sha256_update(&s, in->verifier, strlen(in->verifier));
        sha256_final(&s, d);
        oauth_base64url(d, sizeof d, challenge);
        Sb b; sb_init(&b);
        sb_addf(&b, "%s%c", authorize, strchr(authorize, '?') ? '&' : '?');
        add_param(&b, "response_type", "code");
        add_param(&b, "client_id", in->client);
        add_param(&b, "code_challenge", challenge);
        add_param(&b, "code_challenge_method", "S256");
        add_param(&b, "redirect_uri", in->redirect);
        add_param(&b, "state", in->state);
        add_param(&b, "scope", in->scope);
        if (strstr(in->scope, "offline_access")) add_param(&b, "prompt", "consent");
        add_param(&b, "resource", in->resource);
        in->url = b.s;
    }
    free(authorize);
    free(enroll);
    free(issuer);
    free(scope);
    j_free(resource);
    j_free(meta);
    j_free(stored);
    return rc;
}

void mcp_oauth_end(McpSignIn *in) {
    free(in->url); free(in->redirect); free(in->issuer); free(in->token_url); free(in->revoke_url);
    free(in->resource); free(in->scope); free(in->client); free(in->method);
    wipe(in->state);
    wipe(in->verifier);
    wipe(in->secret);
    memset(in, 0, sizeof *in);
}

/* A field of "a=b&c=d", decoded and malloc'd, or NULL. */
char *oauth_field(const char *q, const char *name) {
    size_t n = strlen(name);
    for (; q && *q; q += strcspn(q, "&"), q += *q == '&') {
        if (strncmp(q, name, n) || q[n] != '=') continue;
        Sb b; sb_init(&b);
        sb_add(&b, "");
        for (const char *p = q + n + 1; *p && *p != '&'; p++) {
            char hex[3] = { p[0] == '%' ? p[1] : 0, p[0] == '%' && p[1] ? p[2] : 0, 0 };
            int c = *p == '+' ? ' ' : *p;
            if (isxdigit((unsigned char)hex[0]) && isxdigit((unsigned char)hex[1])) { c = (int)strtol(hex, NULL, 16); p += 2; }
            if (c) sb_addch(&b, (char)c);
        }
        return b.s;
    }
    return NULL;
}

int mcp_oauth_answer(const McpSignIn *in, const char *answer, char **code, char *err, size_t errn) {
    const char *q = strchr(answer, '?');
    char *text = xstrndup(q ? q + 1 : answer, strcspn(q ? q + 1 : answer, "# \t\r\n"));
    char *state = oauth_field(text, "state"), *iss = oauth_field(text, "iss"), *error = oauth_field(text, "error");
    char *more = oauth_field(text, "error_description");
    int rc = 0;
    *code = NULL;
    if (!state || strcmp(state, in->state)) {
        snprintf(err, errn, state ? "This answer is not of this sign-in (its state is another)"
                                  : "This is not the address that the browser was sent to: it has no state");
        rc = 1;
    } else if (in->issuer && *in->issuer && (iss ? strcmp(iss, in->issuer) != 0 : in->iss_promised)) {
        char *got = utf8_visible(iss ? iss : "none"), *want = utf8_visible(in->issuer);
        snprintf(err, errn, "Issuer mismatch in authorization response (RFC 9207): expected \"%.120s\", received %s%.120s%s",
                 want, iss ? "\"" : "", got, iss ? "\"" : "");
        free(got);
        free(want);
        rc = -1;
    } else if (error) {
        said(err, errn, "The authorization server refused", more && *more ? more : error);
        rc = -1;
    } else if (!(*code = oauth_field(text, "code")) || !**code) {
        snprintf(err, errn, "The answer has no code");
        free(*code);
        *code = NULL;
        rc = -1;
    }
    wipe(text);
    free(state); free(iss); free(error); free(more);
    return rc;
}

/* One request with the client's credentials. 0 with the answer in *out (NULL when
 * it is no JSON) and *status; -1. */
static int post_form(const McpServerCfg *c, const char *url, Sb *form, const char *client, const char *secret,
                     const char *method, volatile int *stop, JVal **out, int *status, char *err, size_t errn) {
    *out = NULL;
    *status = 0;
    if (!mcp_oauth_may_send(url)) {
        char *shown = utf8_visible(url);
        snprintf(err, errn, "Refusing to send credentials to non-https token endpoint '%.160s'. OAuth token requests MUST "
                 "use TLS (localhost / *.localhost / 127.0.0.1 / ::1 are exempt).", shown);
        free(shown);
        return -1;
    }
    char *basic = NULL;
    if (secret && *secret && !strcmp(method, "client_secret_basic")) {
        Sb pair; sb_init(&pair);                    /* each half is encoded as in a form */
        add_param(&pair, "", client);
        sb_addch(&pair, ':');
        char *id = xstrndup(pair.s + 1, pair.len - 1);
        sb_clear(&pair);
        add_param(&pair, "", secret);
        char *both = xstrdupf("%s%s", id, pair.s + 1), *b64 = xmalloc(strlen(both) * 4 / 3 + 8);
        oauth_base64url((const unsigned char *)both, strlen(both), b64);
        size_t n = strlen(b64);
        for (char *p = b64; *p; p++) if (*p == '-') *p = '+'; else if (*p == '_') *p = '/';
        basic = xstrdupf("Authorization: Basic %s%s", b64, n % 4 == 2 ? "==" : n % 4 == 3 ? "=" : "");
        free(id);
        wipe(both);
        wipe(b64);
        sb_free(&pair);
    } else {
        add_param(form, "client_id", client);
        if (secret && *secret && strcmp(method, "none")) add_param(form, "client_secret", secret);
    }
    McpReply r;
    int rc = ask(c, "POST", url, basic, "application/x-www-form-urlencoded", form->s, stop, &r, err, errn);
    wipe(basic);
    if (rc == 0) {
        *status = r.status;
        *out = j_parse(r.body, strlen(r.body));
        for (char *p = r.body; *p; p++) *p = 0;
        mcp_reply_free(&r);
    }
    return rc;
}

/* A value that goes into a header */
static int usable_token(const char *s) {
    if (!*s || strlen(s) > 8000) return 0;
    for (; *s; s++) if ((unsigned char)*s <= 0x20 || (unsigned char)*s >= 0x7f) return 0;
    return 1;
}

/* Puts the tokens of an answer into o. -1: it has none. */
static int take_tokens(JVal *o, const JVal *got, int status, char *err, size_t errn) {
    const char *token = text_of(got, "access_token"), *type = text_of(got, "token_type");
    if (status / 100 != 2 || !usable_token(token) || (*type && strcasecmp(type, "bearer"))) {
        char what[80];
        snprintf(what, sizeof what, status / 100 == 2 ? "The authorization server sent no usable token"
                 : "The authorization server gave no token (HTTP %d)", status);
        const char *why = text_of(got, "error_description");
        said(err, errn, what, *why ? why : text_of(got, "error"));
        return -1;
    }
    put(o, "accessToken", token);
    if (*text_of(got, "refresh_token")) put(o, "refreshToken", text_of(got, "refresh_token"));
    if (*text_of(got, "scope")) put(o, "scope", text_of(got, "scope"));
    double left = j_as_num(j_obj_get(got, "expires_in"), 0);
    j_free(j_obj_take(o, "expiresAt"));
    if (left > 0 && left < 1e10) j_obj_set(o, "expiresAt", j_num((double)time(NULL) + left));
    return 0;
}

int mcp_oauth_finish(McpSignIn *in, const char *code, volatile int *stop, char *err, size_t errn) {
    Sb form; sb_init(&form);
    add_param(&form, "grant_type", "authorization_code");
    add_param(&form, "code", code);
    add_param(&form, "code_verifier", in->verifier);
    add_param(&form, "redirect_uri", in->redirect);
    add_param(&form, "resource", in->resource);
    JVal *got = NULL;
    int status = 0;
    int rc = post_form(in->c, in->token_url, &form, in->client, in->secret, in->method, stop, &got, &status, err, errn);
    wipe(form.s);
    if (rc != 0) return -1;
    int lock = hold(in->c);
    JVal *o = load(in->c);
    if (!o) o = j_obj();
    clear_sign_in(o);
    j_free(j_obj_take(o, "wants"));
    j_free(j_obj_take(o, "told"));
    rc = take_tokens(o, got, status, err, errn);
    if (rc == 0) {
        put(o, "issuer", in->issuer);
        put(o, "tokenUrl", in->token_url);
        put(o, "revokeUrl", in->revoke_url);
        put(o, "resource", in->resource);
        put(o, "client", in->client);
        put(o, "clientSecret", in->secret);
        put(o, "method", in->method);
        char *server = mcp_http_origin(in->c->url);
        put(o, "server", server);
        free(server);
        rc = save(in->c, o);
        if (rc != 0) snprintf(err, errn, "the credentials could not be stored");
    }
    let_go(lock);
    j_free(o);
    j_free(got);
    return rc;
}

/* ---- afterwards ---- */

/* Changes o. 0 = there is a new token; 1 = the server says that the login has
 * ended; -1 = it could not be asked. */
static int renew(const McpServerCfg *c, JVal *o, volatile int *stop) {
    char err[400] = "";
    Sb form; sb_init(&form);
    add_param(&form, "grant_type", "refresh_token");
    add_param(&form, "refresh_token", text_of(o, "refreshToken"));
    add_param(&form, "resource", text_of(o, "resource"));
    JVal *got = NULL;
    int status = 0;
    int rc = post_form(c, text_of(o, "tokenUrl"), &form, text_of(o, "client"), text_of(o, "clientSecret"),
                       text_of(o, "method"), stop, &got, &status, err, sizeof err);
    wipe(form.s);
    if (rc == 0 && take_tokens(o, got, status, err, sizeof err) != 0)
        rc = status == 400 || status == 401 ? 1 : -1;
    j_free(got);
    log_msg(rc ? LOG_WARN : LOG_INFO, "mcp: '%s': the token was %srenewed%s%s", c->name, rc ? "not " : "", rc ? ": " : "", err);
    return rc;
}

char *mcp_oauth_token(const McpServerCfg *c, const char *rejected, volatile int *stop) {
    int lock = -1;
    char *token = NULL;
    for (int round = 0; round < 2; round++) {
        JVal *o = load(c);
        const char *have = text_of(o, "accessToken"), *more = text_of(o, "refreshToken");
        double ends = j_as_num(j_obj_get(o, "expiresAt"), 0);
        int refused = rejected && !strcmp(have, rejected);
        int old = refused || (ends > 0 && (double)time(NULL) > ends - EARLY_S);
        int renews = *have && old && *more;
        if (!*have || !renews) {
            token = *have && !refused ? xstrdup(have) : NULL;
            round = 2;
        } else if (round == 0) {
            lock = hold(c);                         /* another process may be at it: look again */
        } else {
            int rc = renew(c, o, stop);
            if (rc == 1) clear_sign_in(o);
            if (rc >= 0) save(c, o);
            if (rc == 0 || (rc < 0 && !refused)) token = xstrdup(text_of(o, "accessToken"));
        }
        j_free(o);
    }
    let_go(lock);
    return token;
}

void mcp_oauth_drop_token(const McpServerCfg *c, const char *token) {
    int lock = hold(c);
    JVal *o = load(c);
    if (o && !strcmp(text_of(o, "accessToken"), token)) {
        clear_sign_in(o);
        save(c, o);
    }
    j_free(o);
    let_go(lock);
}

int mcp_oauth_state(const McpServerCfg *c) {
    JVal *o = load(c);
    int s = (*text_of(o, "ownSecret") ? MCP_OAUTH_SECRET : 0) | (*text_of(o, "accessToken") ? MCP_OAUTH_SIGNED_IN : 0);
    j_free(o);
    return s;
}

int mcp_oauth_set_secret(const McpServerCfg *c, const char *secret) {
    JVal *o = load(c);
    if (!o) o = j_obj();
    put(o, "ownSecret", secret);
    int rc = save(c, o);
    j_free(o);
    return rc;
}

int mcp_oauth_logout(const McpServerCfg *c, int everything, char *note, size_t n) {
    note[0] = 0;
    int lock = hold(c);
    JVal *o = load(c);
    int had = *text_of(o, "accessToken") || (everything && o);
    if (!had) { j_free(o); let_go(lock); return 1; }
    char *keep = j_dump(o);
    JVal *was = j_parse(keep, strlen(keep));
    wipe(keep);
    clear_sign_in(o);
    int rc = save(c, everything ? NULL : o);
    const char *at = text_of(was, "revokeUrl");
    if (rc == 0 && !everything && *at) {
        static const char *const KINDS[] = { "refresh", "access" };
        for (int i = 0; i < 2; i++) {               /* the refresh token first: it ends the login */
            const char *token = text_of(was, i ? "accessToken" : "refreshToken");
            if (!*token) continue;
            char err[400] = "", hint[24];
            snprintf(hint, sizeof hint, "%s_token", KINDS[i]);
            Sb form; sb_init(&form);
            add_param(&form, "token", token);
            add_param(&form, "token_type_hint", hint);
            JVal *got = NULL;
            int status = 0;
            int sent = post_form(c, at, &form, text_of(was, "client"), text_of(was, "clientSecret"), text_of(was, "method"),
                                 NULL, &got, &status, err, sizeof err);
            wipe(form.s);
            j_free(got);
            if (sent != 0) snprintf(note, n, "%s", err);
            else if (status / 100 != 2) snprintf(note, n, "it answered HTTP %d", status);
        }
    }
    j_free(was);
    j_free(o);
    let_go(lock);
    return rc;
}

void mcp_oauth_wants(const McpServerCfg *c, const char *scope) {
    JVal *o = load(c);
    if (!o) o = j_obj();
    if (strcmp(text_of(o, "wants"), scope)) {
        put(o, "wants", scope);
        save(c, o);
    }
    j_free(o);
}

int mcp_oauth_told(const McpServerCfg *c, int set) {
    JVal *o = load(c);
    int was = j_as_bool(j_obj_get(o, "told"), 0);
    if (set >= 0 && set != was) {
        if (!o) o = j_obj();
        j_free(j_obj_take(o, "told"));
        if (set) j_obj_set(o, "told", j_bool(1));
        save(c, o);
    }
    j_free(o);
    return was;
}
