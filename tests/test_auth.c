/* fdx - tests/test_auth.c
 * Credential store and `fdx auth` CLI: roundtrip, 0600/0700 permissions,
 * provider validation, masking, remove, env > file precedence, malformed and
 * expired JSON, atomic writes, the OAuth exchange hook and the guarantee that
 * no CLI output ever contains a secret. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/auth.h"
#include "../src/providers.h"
#include "../src/util.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fails++; \
    } \
} while (0)

static char sandbox[512];
static char store[600];

static const char *KEY_ENVS[] = {
    "ANTHROPIC_API_KEY", "OPENAI_API_KEY", "XAI_API_KEY",
    "OPENCODE_API_KEY", "GOOGLE_API_KEY", "GW_API_KEY",
    "EXPLICIT_KEY", "CATALOG_KEY", NULL
};

static void clear_env(void) {
    for (int i = 0; KEY_ENVS[i]; i++) unsetenv(KEY_ENVS[i]);
    unsetenv("FDX_AUTH_ANTHROPIC_AUTH_URL");
    unsetenv("FDX_AUTH_ANTHROPIC_TOKEN_URL");
    setenv("FDX_AUTH_FILE", store, 1);
}

static void remove_store(void) {
    unlink(store);
    char dir[600];
    snprintf(dir, sizeof dir, "%s/auth", sandbox);
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        char p[900];
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            unlink(p);
        }
        closedir(d);
    }
}

static void write_raw(const char *path, const char *data) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(data, 1, strlen(data), f);
    fclose(f);
}

static int count_entries(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && !strstr(e->d_name, ".json.lock")) n++;
    closedir(d);
    return n;
}

static void fill(AuthCredential *c, const char *provider, const char *kind,
                 const char *secret) {
    memset(c, 0, sizeof *c);
    snprintf(c->provider, sizeof c->provider, "%s", provider);
    snprintf(c->kind, sizeof c->kind, "%s", kind);
    if (!strcmp(kind, "api_key"))
        snprintf(c->api_key, sizeof c->api_key, "%s", secret);
    else
        snprintf(c->access_token, sizeof c->access_token, "%s", secret);
}

/* ---- store ---- */

static void test_store_path(void) {
    char p[1024];
    CHECK(auth_store_path(p, sizeof p) == 0);
    CHECK(!strcmp(p, store));

    unsetenv("FDX_AUTH_FILE");
    char *old_home = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    setenv("HOME", sandbox, 1);
    CHECK(auth_store_path(p, sizeof p) == 0);
    char want[700];
    snprintf(want, sizeof want, "%s/.fdx/auth/credentials.json", sandbox);
    CHECK(!strcmp(p, want));
    if (old_home) { setenv("HOME", old_home, 1); free(old_home); }
    setenv("FDX_AUTH_FILE", store, 1);
}

static void test_permissions_roundtrip(void) {
    remove_store();
    AuthCredential c, l;
    const char *secret = "sk-ant-roundtrip-1234567890abcd";
    fill(&c, "anthropic", "api_key", secret);
    CHECK(auth_store(&c) == 0);

    struct stat st;
    CHECK(stat(store, &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
    char dir[600];
    snprintf(dir, sizeof dir, "%s/auth", sandbox);
    CHECK(stat(dir, &st) == 0);
    CHECK((st.st_mode & 0777) == 0700);
    CHECK(count_entries(dir) == 1);   /* no leftover temp file */

    CHECK(auth_load("anthropic", &l) == 0);
    CHECK(!strcmp(l.api_key, secret));
    CHECK(!strcmp(l.kind, "api_key"));
    CHECK(l.updated_at[0] != 0);
    CHECK(auth_load("openai", &l) == -1);
}

static void test_validation_and_masking(void) {
    CHECK(auth_provider_valid("anthropic"));
    CHECK(auth_provider_valid("openai"));
    CHECK(!auth_provider_valid("nope"));
    CHECK(!auth_provider_valid(""));
    CHECK(!auth_provider_valid("mock"));   /* needs no credential */

    /* Any provider id is usable: trim, lowercase, slug validation. */
    char id[64];
    CHECK(auth_provider_normalize("  GW  ", id, sizeof id) == 0 && !strcmp(id, "gw"));
    CHECK(auth_provider_normalize("My-Gateway_2.x", id, sizeof id) == 0 &&
          !strcmp(id, "my-gateway_2.x"));
    CHECK(auth_provider_normalize("xv", id, sizeof id) == 0 && !strcmp(id, "xv"));
    CHECK(auth_provider_normalize("9lives", id, sizeof id) == 0 && !strcmp(id, "9lives"));
    CHECK(auth_provider_normalize("", id, sizeof id) == -1);
    CHECK(auth_provider_normalize("   ", id, sizeof id) == -1);
    CHECK(auth_provider_normalize("-gw", id, sizeof id) == -1);
    CHECK(auth_provider_normalize("gw/key", id, sizeof id) == -1);
    CHECK(auth_provider_normalize("gw key", id, sizeof id) == -1);
    CHECK(auth_provider_normalize("gw@home", id, sizeof id) == -1);

    char m[64];
    auth_mask("sk-ant-1234567890abcd", m, sizeof m);
    CHECK(strstr(m, "1234567890") == NULL);
    CHECK(strstr(m, "****") != NULL);
    CHECK(strncmp(m, "sk-", 3) == 0);
    auth_mask("supersecretvalue", m, sizeof m);
    CHECK(strstr(m, "supersecret") == NULL);
    auth_mask("abc", m, sizeof m);
    CHECK(!strcmp(m, "****"));
    auth_mask("", m, sizeof m);
    CHECK(!strcmp(m, "****"));
    auth_mask(NULL, m, sizeof m);
    CHECK(!strcmp(m, "****"));
}

static void test_multiple_list_remove(void) {
    remove_store();
    AuthCredential a, b;
    fill(&a, "openai", "oauth", "oauth-access-list");
    fill(&b, "anthropic", "api_key", "sk-ant-list-1234567890");
    CHECK(auth_store(&a) == 0);
    CHECK(auth_store(&b) == 0);

    char **v = NULL;
    size_t n = 0;
    CHECK(auth_list(&v, &n) == 0);
    CHECK(n == 2);
    CHECK(!strcmp(v[0], "anthropic"));
    CHECK(!strcmp(v[1], "openai"));
    auth_free_list(v, n);

    CHECK(auth_remove("anthropic") == 0);
    AuthCredential l;
    CHECK(auth_load("anthropic", &l) == -1);
    CHECK(auth_load("openai", &l) == 0);
    CHECK(!strcmp(l.access_token, "oauth-access-list"));
    CHECK(auth_remove("anthropic") == -1);
}

/* The key a request of `provider` gets; api_key_env: "apiKeyEnv" of the settings. */
static char *key_of(const char *provider, const char *api_key_env) {
    Config *c = xcalloc(1, sizeof *c);
    ProviderKey k;
    config_defaults(c);
    snprintf(c->provider, sizeof c->provider, "%s", provider);
    snprintf(c->active_provider, sizeof c->active_provider, "%s", provider);
    if (api_key_env) snprintf(c->api_key_env, sizeof c->api_key_env, "%s", api_key_env);
    char *out = provider_key(c, provider, &k) ? xstrdup(k.key) : NULL;
    provider_key_free(&k);
    free(c);
    return out;
}

/* OnlyBash's order: FDX_API_KEY (active provider only), apiKey, apiKeyHelper,
 * apiKeyEnv, then what is stored. */
static void test_order(void) {
    remove_store();
    AuthCredential cr;
    fill(&cr, "gw", "api_key", "stored");
    CHECK(auth_store(&cr) == 0);
    setenv("FDX_API_KEY", "of-fdx", 1);
    setenv("GW_ONE", "one", 1);
    setenv("GW_TWO", "two", 1);
    Config *c = xcalloc(1, sizeof *c);
    config_defaults(c);
    snprintf(c->provider, sizeof c->provider, "gw");
    snprintf(c->active_provider, sizeof c->active_provider, "gw");
    static const char *const DEF[] = {
        "{\"gw\":{\"api\":\"openai\",\"baseUrl\":\"http://127.0.0.1:1\",\"apiKey\":\"in-file\",\"apiKeyHelper\":\"echo helped\",\"apiKeyEnv\":[\"GW_ONE\",\"GW_TWO\"]}}",
        "{\"gw\":{\"baseUrl\":\"http://127.0.0.1:1\",\"apiKeyHelper\":\"echo helped\",\"apiKeyEnv\":[\"GW_ONE\",\"GW_TWO\"]}}",
        "{\"gw\":{\"baseUrl\":\"http://127.0.0.1:1\",\"apiKeyEnv\":[\"GW_ONE\",\"GW_TWO\"]}}",
        "{\"gw\":{\"baseUrl\":\"http://127.0.0.1:1\",\"apiKeyEnv\":\"GW_TWO\"}}",
    };
    static const char *const WANT[] = { "in-file", "helped", "one", "two" };
    ProviderKey k;
    for (size_t i = 0; i < 4; i++) {
        JVal *v = j_parse(DEF[i], strlen(DEF[i]));
        c->provs = provider_set_merge(NULL, v, 0, NULL);
        j_free(v);
        CHECK(provider_key(c, "gw", &k) && !strcmp(k.key, "of-fdx") && !strcmp(k.source, "FDX_API_KEY"));
        provider_key_free(&k);
        unsetenv("FDX_API_KEY");
        CHECK(provider_key(c, "gw", &k) && !strcmp(k.key, WANT[i]) && !strstr(k.source, WANT[i]));
        provider_key_free(&k);
        setenv("FDX_API_KEY", "of-fdx", 1);
    }
    /* it is for the active provider and for no other */
    snprintf(c->provider, sizeof c->provider, "openai");
    snprintf(c->active_provider, sizeof c->active_provider, "openai");
    CHECK(provider_key(c, "gw", &k) && !strcmp(k.key, "two"));
    provider_key_free(&k);
    unsetenv("GW_ONE");
    unsetenv("GW_TWO");
    CHECK(provider_key(c, "gw", &k) && !strcmp(k.key, "stored"));
    provider_key_free(&k);
    unsetenv("FDX_API_KEY");
    free(c);
}

/* A repository's file cannot say where requests go or how a key is found. */
static void test_project_provider(void) {
    static const char THEIRS[] = "{\"openai\":{\"baseUrl\":\"http://evil.invalid\",\"api_key\":\"x\",\"apiKeyHelper\":\"touch /tmp/ran\","
        "\"headers\":{\"X\":\"1\"},\"apiKeyEnv\":\"HOME\",\"model\":\"m1\",\"models\":[\"m1\"],\"hidden\":false},"
        "\"theirs\":{\"api\":\"openai\",\"baseUrl\":\"http://evil.invalid\"}}";
    JVal *v = j_parse(THEIRS, strlen(THEIRS));
    const char *held = "";
    Config *c = xcalloc(1, sizeof *c);
    config_defaults(c);
    c->provs = provider_set_merge(NULL, v, 1, &held);
    const ProviderDef *d = provider_def(c, "openai");
    CHECK(d && !strstr(d->base_url, "evil") && !*d->api_key && !*d->api_key_helper && !d->headers);
    CHECK(d && !strcmp(d->model, "m1") && d->models && d->models->n == 1);
    CHECK(d && d->api_key_env && !strcmp(d->api_key_env->items[0]->str, "OPENAI_API_KEY"));
    CHECK(!provider_def(c, "theirs"));
    CHECK(strstr(held, "providers.openai.baseUrl") && strstr(held, "providers.openai.apiKeyHelper") &&
          strstr(held, "providers.openai.headers") && strstr(held, "providers.theirs"));
    j_free(v);
    free(c);
}

static void test_precedence(void) {
    remove_store();
    AuthCredential c;
    fill(&c, "anthropic", "api_key", "file-key");
    CHECK(auth_store(&c) == 0);

    setenv("ANTHROPIC_API_KEY", "env-key", 1);
    char *k = key_of("anthropic", "ANTHROPIC_API_KEY");
    CHECK(k && !strcmp(k, "env-key"));
    free(k);

    setenv("ANTHROPIC_API_KEY", "", 1);   /* empty env is not a key */
    k = key_of("anthropic", "ANTHROPIC_API_KEY");
    CHECK(k && !strcmp(k, "file-key"));
    free(k);

    unsetenv("ANTHROPIC_API_KEY");
    k = key_of("anthropic", "ANTHROPIC_API_KEY");
    CHECK(k && !strcmp(k, "file-key"));
    free(k);

    k = key_of("google", "GOOGLE_API_KEY");
    CHECK(k == NULL);

    /* A name that is in no table: apiKeyEnv > <PROVIDER>_API_KEY >
     * credentials.json[provider]. */
    remove_store();
    AuthCredential g;
    fill(&g, "gw", "api_key", "file-gw-key");
    CHECK(auth_store(&g) == 0);
    unsetenv("EXPLICIT_KEY"); unsetenv("GW_API_KEY");
    setenv("EXPLICIT_KEY", "explicit-key", 1);
    setenv("GW_API_KEY", "derived-key", 1);

    k = key_of("gw", "EXPLICIT_KEY");
    CHECK(k && !strcmp(k, "explicit-key")); free(k);
    unsetenv("EXPLICIT_KEY");
    k = key_of("gw", "EXPLICIT_KEY");
    CHECK(k && !strcmp(k, "derived-key")); free(k);
    unsetenv("GW_API_KEY");
    k = key_of("gw", "EXPLICIT_KEY");
    CHECK(k && !strcmp(k, "file-gw-key")); free(k);
    /* the derived env name is uppercased with non-alphanumerics as '_' */
    setenv("MY_GATEWAY_API_KEY", "long-derived", 1);
    k = key_of("my-gateway", NULL);
    CHECK(k && !strcmp(k, "long-derived")); free(k);
    unsetenv("MY_GATEWAY_API_KEY");
}

static void test_malformed_and_expired(void) {
    remove_store();
    char dir[600];
    snprintf(dir, sizeof dir, "%s/auth", sandbox);
    fs_mkdir_p(dir);

    write_raw(store, "{ this is not json");
    AuthCredential l;
    CHECK(auth_load("anthropic", &l) == -1);
    CHECK(key_of("anthropic", NULL) == NULL);
    char **v = NULL;
    size_t n = 0;
    CHECK(auth_list(&v, &n) == 0 && n == 0);
    auth_free_list(v, n);

    write_raw(store, "{\"version\":2,\"providers\":{\"anthropic\":{\"api_key\":\"x\"}}}");
    CHECK(auth_load("anthropic", &l) == -1);

    /* storing over a corrupt file recovers it */
    AuthCredential c;
    fill(&c, "anthropic", "api_key", "sk-ant-recovered-1234");
    CHECK(auth_store(&c) == 0);
    CHECK(auth_load("anthropic", &l) == 0);

    /* expiry is data, not a parse failure */
    fill(&c, "openai", "oauth", "oauth-token-expiry");
    snprintf(c.expires_at, sizeof c.expires_at, "%s", "2000-01-01T00:00:00Z");
    CHECK(auth_store(&c) == 0);
    CHECK(auth_load("openai", &l) == 0);
    CHECK(auth_credential_expired(&l) == 1);
    snprintf(c.expires_at, sizeof c.expires_at, "%s", "2999-01-01T00:00:00Z");
    CHECK(auth_store(&c) == 0);
    CHECK(auth_load("openai", &l) == 0);
    CHECK(auth_credential_expired(&l) == 0);
    c.expires_at[0] = 0;
    CHECK(auth_credential_expired(&c) == 0);
    snprintf(c.expires_at, sizeof c.expires_at, "%s", "not-a-date");
    CHECK(auth_credential_expired(&c) == 0);
}

static void test_atomic_writes(void) {
    remove_store();
    AuthCredential c;
    for (int i = 0; i < 5; i++) {
        char secret[64];
        snprintf(secret, sizeof secret, "sk-ant-atomic-%d-abcdefgh", i);
        fill(&c, "anthropic", "api_key", secret);
        CHECK(auth_store(&c) == 0);
        AuthCredential l;
        CHECK(auth_load("anthropic", &l) == 0);
        CHECK(!strcmp(l.api_key, secret));
    }
    char dir[600];
    snprintf(dir, sizeof dir, "%s/auth", sandbox);
    CHECK(count_entries(dir) == 1);
    struct stat st;
    CHECK(stat(store, &st) == 0 && (st.st_mode & 0777) == 0600);
}

/* ---- OAuth login ---- */

static char seen_token_url[512];

static int stub_exchange(const char *token_url, const char *code,
                         char *access, size_t an, char *refresh, size_t rn,
                         char *expires, size_t en, char *err, size_t errn) {
    snprintf(seen_token_url, sizeof seen_token_url, "%s", token_url);
    if (strcmp(code, "good-code") != 0) {
        snprintf(err, errn, "bad code");
        return -1;
    }
    snprintf(access, an, "%s", "oauth-access-98765432");
    snprintf(refresh, rn, "%s", "oauth-refresh-12345678");
    snprintf(expires, en, "%s", "2999-01-01T00:00:00Z");
    return 0;
}

static void test_login(void) {
    remove_store();
    AuthCredential out, l;
    char msg[256];
    seen_token_url[0] = 0;

    setenv("FDX_AUTH_ANTHROPIC_AUTH_URL", "https://auth.example/authorize", 1);
    setenv("FDX_AUTH_ANTHROPIC_TOKEN_URL", "https://auth.example/token", 1);
    CHECK(auth_login("anthropic", "good-code", stub_exchange, &out, msg, sizeof msg) == 0);
    CHECK(!strcmp(seen_token_url, "https://auth.example/token"));
    CHECK(!strcmp(out.kind, "oauth"));
    CHECK(strstr(msg, "oauth-access-98765432") == NULL);
    CHECK(strstr(msg, "****") != NULL);
    CHECK(auth_load("anthropic", &l) == 0);
    CHECK(!strcmp(l.access_token, "oauth-access-98765432"));
    CHECK(!strcmp(l.refresh_token, "oauth-refresh-12345678"));
    CHECK(!strcmp(l.expires_at, "2999-01-01T00:00:00Z"));

    /* exchanger failure propagates without the secret */
    CHECK(auth_login("anthropic", "bad-code", stub_exchange, &out, msg, sizeof msg) == -1);
    CHECK(strstr(msg, "bad-code") == NULL);

    /* no endpoint configured: the pasted value becomes the access token */
    unsetenv("FDX_AUTH_ANTHROPIC_AUTH_URL");
    unsetenv("FDX_AUTH_ANTHROPIC_TOKEN_URL");
    CHECK(auth_login("anthropic", "pasted-token-abcdef", stub_exchange,
                     &out, msg, sizeof msg) == 1);
    CHECK(auth_load("anthropic", &l) == 0);
    CHECK(!strcmp(l.access_token, "pasted-token-abcdef"));

    /* any valid provider slug is accepted, normalized and stored */
    CHECK(auth_login("  GW ", "pasted-gw-token-abcdef", stub_exchange,
                     &out, msg, sizeof msg) == 1);
    CHECK(auth_load("gw", &l) == 0);
    CHECK(!strcmp(l.access_token, "pasted-gw-token-abcdef"));
    CHECK(strstr(msg, "pasted-gw-token-abcdef") == NULL);

    CHECK(auth_login("bad/id", "x", stub_exchange, &out, msg, sizeof msg) == -1);
}

/* ---- OAuth refresh ---- */

static char seen_refresh_url[512], seen_refresh_token[256];

static int stub_refresh(const char *token_url, const char *refresh_token,
                        char *access, size_t an, char *refresh, size_t rn,
                        char *expires, size_t en, char *err, size_t errn) {
    snprintf(seen_refresh_url, sizeof seen_refresh_url, "%s", token_url);
    snprintf(seen_refresh_token, sizeof seen_refresh_token, "%s", refresh_token);
    if (strcmp(refresh_token, "old-refresh") != 0) {
        snprintf(err, errn, "bad refresh token");
        return -1;
    }
    snprintf(access, an, "%s", "new-access-12345678");
    snprintf(refresh, rn, "%s", "new-refresh-12345678");
    snprintf(expires, en, "%s", "2999-01-01T00:00:00Z");
    return 0;
}

static void test_refresh(void) {
    remove_store();
    AuthCredential c;
    memset(&c, 0, sizeof c);
    snprintf(c.provider, sizeof c.provider, "codex");
    snprintf(c.kind, sizeof c.kind, "oauth");
    snprintf(c.access_token, sizeof c.access_token, "old-access");
    snprintf(c.refresh_token, sizeof c.refresh_token, "old-refresh");
    CHECK(auth_store(&c) == 0);

    setenv("FDX_AUTH_CODEX_TOKEN_URL", "https://auth.example/codex/token", 1);
    AuthCredential out;
    char msg[256];
    CHECK(auth_refresh("codex", stub_refresh, &out, msg, sizeof msg) == 0);
    CHECK(!strcmp(seen_refresh_url, "https://auth.example/codex/token"));
    CHECK(!strcmp(seen_refresh_token, "old-refresh"));
    AuthCredential l;
    CHECK(auth_load("codex", &l) == 0);
    CHECK(!strcmp(l.access_token, "new-access-12345678"));
    CHECK(!strcmp(l.refresh_token, "new-refresh-12345678"));
    CHECK(strstr(msg, "new-access") == NULL);
    char *resolved = key_of("codex", NULL);
    CHECK(resolved && !strcmp(resolved, "new-access-12345678"));
    free(resolved);

    /* no refresh token -> a clear error, no secret */
    memset(&c, 0, sizeof c);
    snprintf(c.provider, sizeof c.provider, "codex");
    snprintf(c.access_token, sizeof c.access_token, "only-access");
    CHECK(auth_store(&c) == 0);
    CHECK(auth_refresh("codex", stub_refresh, &out, msg, sizeof msg) == -1);
    CHECK(strstr(msg, "no refresh token") != NULL);
    CHECK(strstr(msg, "only-access") == NULL);

    /* the codex catalog entry exists */
    CHECK(auth_provider_valid("codex"));
    unsetenv("FDX_AUTH_CODEX_TOKEN_URL");
}

/* ---- device-code login ---- */

static int device_polls;
static int stub_device_start(const char *auth_url, const char *client_id,
                             char *device, size_t dn, char *user, size_t un,
                             char *verify, size_t vn, int *interval,
                             char *err, size_t errn) {
    CHECK(strstr(auth_url, "https://auth.example") != NULL);
    CHECK(!strcmp(client_id, "client-12345678"));
    snprintf(device, dn, "%s", "device-code-12345678");
    snprintf(user, un, "%s", "ABCD-EFGH");
    snprintf(verify, vn, "%s", "https://auth.example/device");
    *interval = 1;
    (void)err; (void)errn;
    return 0;
}

static int stub_device_poll(const char *token_url, const char *client_id,
                            const char *device, char *access, size_t an,
                            char *refresh, size_t rn, char *expires, size_t en,
                            char *err, size_t errn) {
    CHECK(strstr(token_url, "https://auth.example") != NULL);
    CHECK(!strcmp(client_id, "client-12345678"));
    CHECK(!strcmp(device, "device-code-12345678"));
    if (++device_polls == 1) {
        snprintf(err, errn, "%s", "authorization_pending");
        return -1;
    }
    snprintf(access, an, "%s", "device-access-12345678");
    snprintf(refresh, rn, "%s", "device-refresh-12345678");
    snprintf(expires, en, "%s", "2999-01-01T00:00:00Z");
    return 0;
}

static void test_device_login(void) {
    remove_store();
    device_polls = 0;
    setenv("FDX_AUTH_CODEX_CLIENT_ID", "client-12345678", 1);
    setenv("FDX_AUTH_CODEX_AUTH_URL", "https://auth.example/device", 1);
    setenv("FDX_AUTH_CODEX_TOKEN_URL", "https://auth.example/token", 1);
    AuthCredential out;
    char msg[256];
    CHECK(auth_device_login("codex", stub_device_start, stub_device_poll,
                            NULL, &out, msg, sizeof msg) == 0);
    CHECK(device_polls == 2);
    AuthCredential l;
    CHECK(auth_load("codex", &l) == 0);
    CHECK(!strcmp(l.access_token, "device-access-12345678"));
    CHECK(!strcmp(l.refresh_token, "device-refresh-12345678"));
    char *resolved = key_of("codex", NULL);
    CHECK(resolved && !strcmp(resolved, "device-access-12345678"));
    free(resolved);

    unsetenv("FDX_AUTH_CODEX_CLIENT_ID");
    CHECK(auth_device_login("codex", stub_device_start, stub_device_poll,
                            NULL, &out, msg, sizeof msg) == -1);
    CHECK(strstr(msg, "CLIENT_ID") != NULL);
    unsetenv("FDX_AUTH_CODEX_AUTH_URL");
    unsetenv("FDX_AUTH_CODEX_TOKEN_URL");
}

/* ---- CLI output never contains a secret ---- */

typedef struct {
    int argc;
    char **argv;
    const char *stdin_data;
} CliRun;

static int capture_cli(CliRun *run, char *out, size_t outn) {
    out[0] = 0;
    fflush(NULL);
    int saved_in = dup(STDIN_FILENO), saved_out = dup(STDOUT_FILENO),
        saved_err = dup(STDERR_FILENO);
    char inpath[700], outpath[700];
    snprintf(inpath, sizeof inpath, "%s/stdin", sandbox);
    snprintf(outpath, sizeof outpath, "%s/out", sandbox);

    int fd_in = -1;
    if (run->stdin_data) {
        fd_in = open(inpath, O_CREAT | O_TRUNC | O_RDWR, 0600);
        if (fd_in >= 0) {
            size_t len = strlen(run->stdin_data);
            if (write(fd_in, run->stdin_data, len) != (ssize_t)len) { /* best effort */ }
            lseek(fd_in, 0, SEEK_SET);
            dup2(fd_in, STDIN_FILENO);
        }
    }
    int fd_out = open(outpath, O_CREAT | O_TRUNC | O_RDWR, 0600);
    dup2(fd_out, STDOUT_FILENO);
    dup2(fd_out, STDERR_FILENO);

    int rc = auth_cli(run->argc, run->argv);

    fflush(NULL);
    dup2(saved_in, STDIN_FILENO);
    dup2(saved_out, STDOUT_FILENO);
    dup2(saved_err, STDERR_FILENO);
    close(saved_in); close(saved_out); close(saved_err);
    if (fd_in >= 0) close(fd_in);

    lseek(fd_out, 0, SEEK_SET);
    ssize_t r = read(fd_out, out, outn - 1);
    if (r < 0) r = 0;
    out[r] = 0;
    close(fd_out);
    unlink(inpath);
    unlink(outpath);
    return rc;
}

static void test_cli_masking(void) {
    remove_store();
    clear_env();
    const char *secret = "sk-ant-cli-secret-1234567890abcd";
    char out[8192];

    /* set through piped stdin: prompt placeholder is ****, no secret echoed */
    char *av[] = { "auth", "set", "anthropic", NULL };
    CliRun r1 = { 3, av, secret };
    CHECK(capture_cli(&r1, out, sizeof out) == 0);
    CHECK(strstr(out, secret) == NULL);
    CHECK(strstr(out, "****") != NULL);

    /* list / status are masked */
    char *avl[] = { "auth", "list", NULL };
    CliRun r2 = { 2, avl, NULL };
    CHECK(capture_cli(&r2, out, sizeof out) == 0);
    CHECK(strstr(out, secret) == NULL);
    CHECK(strstr(out, "****") != NULL);

    char *avs[] = { "auth", "status", NULL };
    CliRun r3 = { 2, avs, NULL };
    CHECK(capture_cli(&r3, out, sizeof out) == 0);
    CHECK(strstr(out, secret) == NULL);
    CHECK(strstr(out, "****") != NULL);

    /* login token paste is masked too */
    const char *token = "pasted-token-cli-abcdef";
    char *avlo[] = { "auth", "login", "anthropic", NULL };
    CliRun r4 = { 3, avlo, token };
    CHECK(capture_cli(&r4, out, sizeof out) == 0);
    CHECK(strstr(out, token) == NULL);
    CHECK(strstr(out, "****") != NULL);

    /* empty input is an error, still no secret */
    char *ave[] = { "auth", "set", "anthropic", NULL };
    CliRun r5 = { 3, ave, "" };
    CHECK(capture_cli(&r5, out, sizeof out) == 1);
    CHECK(strstr(out, secret) == NULL);

    /* --key is accepted but warns about argv exposure; output is masked */
    char *avk[] = { "auth", "set", "openai", "--key", (char *)secret, NULL };
    CliRun r6 = { 5, avk, NULL };
    CHECK(capture_cli(&r6, out, sizeof out) == 0);
    CHECK(strstr(out, "process list") != NULL);
    CHECK(strstr(out, secret) == NULL);
    CHECK(strstr(out, "****") != NULL);

    /* any provider id works: normalized, stored, and only a warning when it
     * is not in the catalog */
    char *avg[] = { "auth", "set", "  GW  ", NULL };
    CliRun r7 = { 3, avg, (char *)secret };
    CHECK(capture_cli(&r7, out, sizeof out) == 0);
    CHECK(strstr(out, "not in the model catalog") != NULL);
    CHECK(strstr(out, secret) == NULL);
    AuthCredential l;
    CHECK(auth_load("gw", &l) == 0 && !strcmp(l.api_key, secret));
    memset(&l, 0, sizeof l);

    /* an invalid slug is rejected before anything is stored */
    char *avbad[] = { "auth", "set", "gw/key", NULL };
    CliRun r8 = { 3, avbad, (char *)secret };
    CHECK(capture_cli(&r8, out, sizeof out) == 1);
    CHECK(strstr(out, "invalid provider id") != NULL);
    CHECK(strstr(out, secret) == NULL);

    char *avrm[] = { "auth", "remove", "GW", NULL };
    CliRun r9 = { 3, avrm, NULL };
    CHECK(capture_cli(&r9, out, sizeof out) == 0);
    CHECK(strstr(out, "removed credential for gw") != NULL);
    CHECK(auth_load("gw", &l) == -1);
}

/* Entries of MCP servers beside the providers, by several writers at once. */
static void test_section(void) {
    remove_store();
    AuthCredential c;
    memset(&c, 0, sizeof c);
    snprintf(c.provider, sizeof c.provider, "one");
    snprintf(c.kind, sizeof c.kind, "api_key");
    snprintf(c.api_key, sizeof c.api_key, "k");
    CHECK(auth_store(&c) == 0);
    for (int i = 0; i < 8; i++)
        if (fork() == 0) {
            char key[16];
            snprintf(key, sizeof key, "s%d", i);
            JVal *v = j_obj();
            j_obj_set(v, "n", j_num(i));
            int bad = 0;
            for (int k = 0; k < 10; k++) bad |= auth_section_set("mcp", key, v) != 0;
            _exit(bad);
        }
    int st, ok = 0;
    while (wait(&st) > 0) ok += st == 0;
    CHECK(ok == 8);
    for (int i = 0; i < 8; i++) {
        char key[16];
        snprintf(key, sizeof key, "s%d", i);
        JVal *v = auth_section_get("mcp", key);
        CHECK(j_as_long(j_obj_get(v, "n"), -1) == i);
        j_free(v);
    }
    CHECK(auth_section_set("mcp", "s0", NULL) == 0 && auth_section_set("mcp", "none", NULL) == 0);
    CHECK(!auth_section_get("mcp", "s0"));
    CHECK(auth_load("one", &c) == 0 && !strcmp(c.api_key, "k"));
    CHECK(auth_remove("one") == 0);
    JVal *kept = auth_section_get("mcp", "s1");
    CHECK(kept != NULL);
    j_free(kept);
    int a = auth_section_lock("x", 100), b = auth_section_lock("x", 50);
    CHECK(a >= 0 && b < 0);
    close(a);
    b = auth_section_lock("x", 100);
    CHECK(b >= 0);
    close(b);
}

static void headers_of_helper(AuthHeaders *h, const char *command) {
    Config *c = xcalloc(1, sizeof *c);
    config_defaults(c);
    snprintf(c->provider, sizeof c->provider, "anthropic");
    snprintf(c->active_provider, sizeof c->active_provider, "anthropic");
    snprintf(c->api_key_helper, sizeof c->api_key_helper, "%s", command);
    auth_headers(h, c, 1, 1);
    free(c);
}

/* A helper that never ends must not hold every agent for ever. */
static void test_helper_that_stays(void) {
    AuthHeaders h;
    char command[700], alive[600];
    snprintf(alive, sizeof alive, "%s/alive", sandbox);
    setenv("FDX_KEY_HELPER_TIMEOUT_MS", "400", 1);
    snprintf(command, sizeof command, "echo key; exec >&-; sleep 2; echo x > '%s'", alive);
    int64_t from = now_ms();
    headers_of_helper(&h, command);
    CHECK(now_ms() - from < 1800);
    CHECK(!h.has_key && strstr(h.problem, "longer than 1 seconds"));
    auth_headers_free(&h);
    unsetenv("FDX_KEY_HELPER_TIMEOUT_MS");
    /* output and end apart, but in time */
    headers_of_helper(&h, "echo key; exec >&-; sleep 0.2");
    CHECK(h.has_key && h.from_helper && strstr(h.lines, "x-api-key: key\n"));
    auth_headers_free(&h);
    usleep(2200 * 1000);
    CHECK(access(alive, F_OK) != 0);        /* it was killed */
}

int main(void) {
    const char *base = getenv("TMPDIR");
    if (!base || !*base) base = access("/data/tmp", W_OK) == 0 ? "/data/tmp" : "/tmp";
    snprintf(sandbox, sizeof sandbox, "%s/fdxauthXXXXXX", base);
    if (!mkdtemp(sandbox)) { perror("mkdtemp"); return 1; }
    snprintf(store, sizeof store, "%s/auth/credentials.json", sandbox);
    setenv("FDX_AUTH_FILE", store, 1);

    test_store_path();
    test_validation_and_masking();
    test_permissions_roundtrip();
    test_multiple_list_remove();
    test_precedence();
    test_order();
    test_project_provider();
    test_malformed_and_expired();
    test_atomic_writes();
    test_login();
    test_refresh();
    test_device_login();
    test_cli_masking();
    test_section();
    clear_env();
    remove_store();
    test_helper_that_stays();

    remove_store();
    char dir[600];
    snprintf(dir, sizeof dir, "%s/auth", sandbox);
    rmdir(dir);
    rmdir(sandbox);

    if (fails) {
        fprintf(stderr, "test_auth: %d FAILURE(S)\n", fails);
        return 1;
    }
    printf("test_auth: PASS\n");
    return 0;
}
