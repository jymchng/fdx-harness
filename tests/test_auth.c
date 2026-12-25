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
    snprintf(want, sizeof want, "%s/.fdx/auth.json", sandbox);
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
    CHECK(!strcmp(m, "sk-ant-…abcd"));
    auth_mask("AIzaSyA1234567890", m, sizeof m);
    CHECK(!strcmp(m, "AIza…7890"));
    /* of a short one nothing: OnlyBash's rule would show 8 of these 9 */
    auth_mask("abcdefghi", m, sizeof m);
    CHECK(!strcmp(m, "••••••••"));
    auth_mask("abc", m, sizeof m);
    CHECK(!strcmp(m, "•••"));
    auth_mask("", m, sizeof m);
    CHECK(!strcmp(m, ""));
    auth_mask(NULL, m, sizeof m);
    CHECK(!strcmp(m, ""));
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
    free(k);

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

    /* a file that cannot be read is said and never written over */
    static const char *const BAD[] = { "{ this is not json", "{\"credentials\":{\"openai\":{\"type\":\"api_key\",\"key\":\"half", "[1]",
        "{\"credentials\":[]}", "{\"version\":2,\"providers\":{\"anthropic\":{\"api_key\":\"x\"}}}" };
    AuthCredential c;
    fill(&c, "anthropic", "api_key", "sk-ant-recovered-1234");
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        char why[1200], *now = NULL;
        size_t len = 0;
        JVal *o = j_obj();
        write_raw(store, BAD[i]);
        CHECK(auth_problem(why, sizeof why) == 1 && strstr(why, store) && !strstr(why, "half"));
        CHECK(auth_store(&c) == -1 && auth_remove("openai") == -2);
        CHECK(auth_section_set("mcp", "s", o) == -1 && auth_section_change("credentials", "a:b", "", o) == -1);
        j_free(o);
        CHECK(fs_read_file(store, &now, &len) == 0 && !strcmp(now, BAD[i]));
        free(now);
    }
    if (geteuid() != 0) {
        char why[1200];
        write_raw(store, "{}");
        chmod(store, 0);
        CHECK(auth_problem(why, sizeof why) == 1 && auth_store(&c) == -1);
        chmod(store, 0600);
    }
    unlink(store);
    CHECK(auth_problem(NULL, 0) == 0);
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
    CHECK(strstr(msg, "…") != NULL);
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

static int cli(char *out, size_t n, const char *in, const char *a, const char *b, const char *c, const char *d) {
    char *av[] = { "auth", (char *)a, (char *)b, (char *)c, (char *)d, NULL };
    int argc = 1;
    while (av[argc]) argc++;
    CliRun r = { argc, av, in };
    return capture_cli(&r, out, n);
}

/* the settings of these commands */
static char chosen[40];
static Config *settings_now(void) {
    Config *c = xcalloc(1, sizeof *c);
    config_defaults(c);
    snprintf(c->provider, sizeof c->provider, "%s", chosen);
    snprintf(c->active_provider, sizeof c->active_provider, "%s", chosen);
    return c;
}

static void test_cli(void) {
    remove_store();
    clear_env();
    const char *secret = "sk-ant-cli-secret-1234567890abcd";
    char out[8192], want[1500];
    AuthCredential l;

    CHECK(cli(out, sizeof out, NULL, NULL, NULL, NULL, NULL) == 0);
    CHECK(!strcmp(out, "  PROVIDER  CREDENTIAL  SOURCE\n\nNo credentials yet. Try: fdx auth login codex   or   fdx auth login anthropic\n"));

    CHECK(cli(out, sizeof out, "  sk-ant-cli-secret-1234567890abcd \n", "login", "anthropic", NULL, NULL) == 0);
    snprintf(want, sizeof want, "✓ Stored key sk-ant-cli-…abcd for anthropic in %s\nStart with: fdx\n", store);
    CHECK(!strcmp(out, want));
    CHECK(auth_load("anthropic", &l) == 0 && !strcmp(l.api_key, secret) && !strcmp(l.kind, "api_key"));

    setenv("OPENAI_API_KEY", "sk-from-the-environment-9876", 1);
    auth_cli_config(settings_now);
    snprintf(chosen, sizeof chosen, "anthropic");
    CHECK(cli(out, sizeof out, NULL, "status", NULL, NULL, NULL) == 0);
    CHECK(strstr(out, "*  anthropic  key sk-ant-cli-…abcd   ") && strstr(out, "   openai     key sk-from-the-…9876  $OPENAI_API_KEY\n"));
    CHECK(!strstr(out, secret) && !strstr(out, "environment-9876"));

    /* with --key, before or after the name; the value is never taken for the name */
    CHECK(cli(out, sizeof out, NULL, "login", "openai", "--key", secret) == 0);
    CHECK(!strstr(out, secret) && strstr(out, "FDX uses anthropic now. To use openai: fdx config set provider openai\n"));
    snprintf(chosen, sizeof chosen, "openai");
    CHECK(cli(out, sizeof out, NULL, "login", "--key", secret, "openai") == 0);
    CHECK(strstr(out, "! The key from $OPENAI_API_KEY comes first."));
    /* a name that no provider has; one of a variable's is in the settings */
    CHECK(cli(out, sizeof out, secret, "login", "opnai", NULL, NULL) == 1);
    CHECK(!strcmp(out, "fdx: There is no provider \"opnai\". To see them: fdx config providers · Did you mean: fdx auth login openai\n"));
    CHECK(auth_load("opnai", &l) == -1);
    auth_cli_config(NULL);
    unsetenv("OPENAI_API_KEY");
    CHECK(auth_load("openai", &l) == 0 && !strcmp(l.api_key, secret));

    /* a key in the place of a name: never printed, nothing stored */
    static const char *const AS_NAME[][3] = { { "sk-ant-cli-secret-1234567890abcd" }, { "login", "sk-ant-cli-secret-1234567890abcd" }, { "logout", "sk-ant-cli-secret-1234567890abcd" }, { "refresh", "sk-ant-cli-secret-1234567890abcd" },
        { "set", "sk-ant-cli-secret-1234567890abcd" }, { "login", "--sk-ant-cli-secret-1234567890abcd" }, { "login", "0123456789abcdef0123456789abcdef" },
        { "status", "--sk-ant-cli-secret-1234567890abcd" } };
    for (size_t i = 0; i < sizeof AS_NAME / sizeof *AS_NAME; i++) {
        CHECK(cli(out, sizeof out, "k", AS_NAME[i][0], AS_NAME[i][1], NULL, NULL) == 2);
        CHECK(strstr(out, "looks like a key") && !strstr(out, "secret") && !strstr(out, "abcdef"));
    }

    static const char *const EACH[] = { "status", "list", "login", "set", "logout", "remove", "rm", "refresh" };
    for (size_t i = 0; i < sizeof EACH / sizeof *EACH; i++) {
        CHECK(cli(out, sizeof out, "k", EACH[i], "--nonsense", NULL, NULL) == 2 && strstr(out, "unknown option --nonsense"));
        CHECK(cli(out, sizeof out, "k", EACH[i], "openai", "--nonsense", NULL) == 2 && strstr(out, "unknown option --nonsense"));
    }
    CHECK(cli(out, sizeof out, "k", "status", "--help", NULL, NULL) == 0 && strstr(out, "Usage"));

    /* nothing given, or too much */
    CHECK(cli(out, sizeof out, "", "login", "anthropic", NULL, NULL) == 2 && strstr(out, "no key given"));
    CHECK(cli(out, sizeof out, "", "login", NULL, NULL, NULL) == 2 && cli(out, sizeof out, "", "logout", NULL, NULL, NULL) == 2);
    CHECK(cli(out, sizeof out, NULL, "login", "openai", "--key", NULL) == 2 && cli(out, sizeof out, "k", "login", "openai", "--nope", NULL) == 2);
    CHECK(cli(out, sizeof out, NULL, "lgoin", NULL, NULL, NULL) == 2 && strstr(out, "unknown subcommand \"lgoin\""));
    char *huge = xmalloc(AUTH_SECRET_MAX + 2);
    memset(huge, 'x', AUTH_SECRET_MAX + 1);
    huge[AUTH_SECRET_MAX + 1] = 0;
    CHECK(cli(out, sizeof out, huge, "login", "openai", NULL, NULL) == 1 && strstr(out, "nothing was stored"));
    CHECK(cli(out, sizeof out, NULL, "login", "openai", "--key", huge) == 1);
    CHECK(auth_load("openai", &l) == 0 && !strcmp(l.api_key, secret));
    huge[AUTH_SECRET_MAX - 1] = 0;              /* the longest one is kept whole */
    CHECK(cli(out, sizeof out, huge, "login", "openai", NULL, NULL) == 0);
    CHECK(auth_load("openai", &l) == 0 && !strcmp(l.api_key, huge));
    free(huge);

    /* set, remove, list: as before */
    CHECK(cli(out, sizeof out, secret, "set", "  GW  ", NULL, NULL) == 0);
    CHECK(strstr(out, "there is no provider 'gw'") && !strstr(out, secret));
    CHECK(auth_load("gw", &l) == 0 && !strcmp(l.api_key, secret));
    CHECK(cli(out, sizeof out, secret, "set", "gw/key", NULL, NULL) == 1);
    CHECK(strstr(out, "invalid provider id") && !strstr(out, secret));
    CHECK(cli(out, sizeof out, NULL, "remove", "GW", NULL, NULL) == 0 && !strcmp(out, "logged out of gw\n"));
    CHECK(auth_load("gw", &l) == -1);
    CHECK(cli(out, sizeof out, NULL, "logout", "GW", NULL, NULL) == 0 && !strcmp(out, "no stored credential for gw\n"));

    /* a key for codex is no ChatGPT sign-in and does not hide one */
    CHECK(cli(out, sizeof out, "codex-key-of-an-older-script", "set", "codex", NULL, NULL) == 0);
    fill(&l, "codex", "oauth", "the-sign-in");
    CHECK(auth_load("codex", &l) == 0 && !strcmp(l.api_key, "codex-key-of-an-older-script") && auth_load("chatgpt", &l) == -1);
    fill(&l, "codex", "oauth", "the-sign-in");
    CHECK(auth_store(&l) == 0);
    CHECK(auth_load("codex", &l) == 0 && !strcmp(l.access_token, "the-sign-in"));
    CHECK(cli(out, sizeof out, NULL, "list", NULL, NULL, NULL) == 0);
    CHECK(strstr(out, "chatgpt    ChatGPT session") && strstr(out, "codex      key codex-key-…ript"));

    /* an account beside the providers is none of them */
    JVal *o = j_obj();
    j_obj_set(o, "type", j_str("account"));
    j_obj_set(o, "access_token", j_str("token-of-the-account"));
    j_obj_set(o, "seen", j_num(3));
    CHECK(auth_section_set("credentials", "account:onlybash", o) == 0);
    CHECK(auth_load("account:onlybash", &l) == -1 && !auth_stored_key("account:onlybash"));
    CHECK(cli(out, sizeof out, NULL, "list", NULL, NULL, NULL) == 0 && !strstr(out, "account"));
    CHECK(cli(out, sizeof out, secret, "login", "xai", NULL, NULL) == 0);
    JVal *kept = auth_section_get("credentials", "account:onlybash");
    CHECK(j_as_long(j_obj_get(kept, "seen"), 0) == 3);
    j_free(kept);
    CHECK(auth_section_change("credentials", "account:onlybash", "another", o) == 1);
    CHECK(auth_section_change("credentials", "account:onlybash", "token-of-the-account", NULL) == 0);
    CHECK(auth_section_change("credentials", "account:onlybash", "token-of-the-account", o) == 1);
    CHECK(!auth_section_get("credentials", "account:onlybash"));
    j_free(o);
}

/* ---- the file of an earlier fdx ---- */

static const char OLD[] =
    "{\"version\":1,\"providers\":{"
    "\"anthropic\":{\"kind\":\"api_key\",\"api_key\":\"old-anthropic\",\"updated_at\":\"2026-03-01T00:00:00Z\"},"
    "\"openai\":{\"api_key\":\"old-openai\",\"updated_at\":\"2026-03-01T00:00:00Z\"},"
    "\"google\":{\"kind\":\"api_key\",\"api_key\":\"old-google\",\"note\":\"kept\"},"
    "\"codex\":{\"kind\":\"oauth\",\"access_token\":\"old-access\",\"refresh_token\":\"old-refresh\",\"expires_at\":\"2999-01-01T00:00:00Z\"},"
    "\"my-gw\":{\"kind\":\"api_key\",\"api_key\":\"old-gw\"}},"
    "\"mcp\":{\"srv|1\":{\"access_token\":\"old-mcp\"},\"srv|2\":{\"access_token\":\"old-mcp-2\"}}}";

typedef struct { char dir[700], old[800], new[800]; } Home;

static Home new_home(int number, const char *old, const char *new) {
    Home h;
    snprintf(h.dir, sizeof h.dir, "%s/home%d", sandbox, number);
    snprintf(h.old, sizeof h.old, "%s/.fdx/auth", h.dir);
    fs_mkdir_p(h.old);
    snprintf(h.old, sizeof h.old, "%s/.fdx/auth/credentials.json", h.dir);
    snprintf(h.new, sizeof h.new, "%s/.fdx/auth.json", h.dir);
    if (old) write_raw(h.old, old);
    if (new) write_raw(h.new, new);
    unsetenv("FDX_AUTH_FILE");
    setenv("HOME", h.dir, 1);
    return h;
}

static int same_file(const char *path, const char *text) {
    char *now = NULL;
    size_t len = 0;
    int same = fs_read_file(path, &now, &len) == 0 && !strcmp(now, text);
    free(now);
    return same;
}

static int key_is(const char *provider, const char *want) {
    char *k = auth_stored_key(provider);
    int same = k && want ? !strcmp(k, want) : !k && !want;
    free(k);
    return same;
}

static int mcp_is(const char *key, const char *want) {
    JVal *v = auth_section_get("mcp", key);
    int same = !strcmp(j_as_str(j_obj_get(v, "access_token"), ""), want);
    j_free(v);
    return same;
}

static void test_take_over(void) {
    char *was = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    char out[8192], why[1200];
    struct stat st;

    /* everything comes over, once; the old file stays as it is */
    Home h = new_home(1, OLD, NULL);
    CHECK(key_is("anthropic", "old-anthropic") && key_is("openai", "old-openai") && key_is("my-gw", "old-gw"));
    CHECK(key_is("google", "old-google") && key_is("gemini", "old-google"));
    CHECK(key_is("codex", "old-access") && key_is("chatgpt", "old-access"));
    CHECK(mcp_is("srv|1", "old-mcp") && mcp_is("srv|2", "old-mcp-2"));
    CHECK(same_file(h.old, OLD) && stat(h.new, &st) == 0 && (st.st_mode & 0777) == 0600);
    char folder[800];
    snprintf(folder, sizeof folder, "%s/.fdx", h.dir);
    CHECK(stat(folder, &st) == 0 && (st.st_mode & 0777) == 0700);
    char *text = NULL;
    size_t len = 0;
    CHECK(fs_read_file(h.new, &text, &len) == 0);
    JVal *root = j_parse(text ? text : "", len), *all = j_obj_get(root, "credentials");
    CHECK(all && all->n == 5 && !j_obj_get(root, "providers") && !j_obj_get(root, "version"));
    CHECK(!strcmp(j_as_str(j_obj_get(j_obj_get(all, "openai"), "type"), ""), "api_key"));
    CHECK(!strcmp(j_as_str(j_obj_get(j_obj_get(all, "openai"), "key"), ""), "old-openai"));
    CHECK(!strcmp(j_as_str(j_obj_get(j_obj_get(all, "gemini"), "note"), ""), "kept"));
    CHECK(!strcmp(j_as_str(j_obj_get(j_obj_get(all, "chatgpt"), "refresh_token"), ""), "old-refresh"));
    CHECK(text && strstr(text, "{\n  \"credentials\": {\n    \""));
    j_free(root);
    free(text);
    /* what is signed out does not come back, and the person hears of the old file */
    CHECK(cli(out, sizeof out, NULL, "logout", "openai", NULL, NULL) == 0);
    CHECK(strstr(out, "logged out of openai\n") && strstr(out, "credentials.json") && !strstr(out, "old-openai"));
    CHECK(key_is("openai", NULL) && auth_section_set("mcp", "srv|1", NULL) == 0 && mcp_is("srv|1", ""));
    /* an older fdx goes on with its own file; that no longer matters here */
    write_raw(h.old, "{\"version\":1,\"providers\":{\"openai\":{\"api_key\":\"later\",\"updated_at\":\"2999-01-01T00:00:00Z\"}}}");
    CHECK(key_is("openai", NULL) && key_is("anthropic", "old-anthropic"));

    /* a new file is there already, OnlyBash's own form: the later entry counts */
    h = new_home(2, OLD, "{\"credentials\":{"
        "\"anthropic\":{\"type\":\"api_key\",\"key\":\"new-anthropic\",\"expires_at\":\"0001-01-01T00:00:00Z\",\"updated_at\":\"2026-03-01T00:00:00.5Z\"},"
        "\"openai\":{\"type\":\"api_key\",\"key\":\"older-openai\",\"updated_at\":\"2026-03-01T01:00:00+02:00\"},"
        "\"groq\":{\"type\":\"api_key\",\"key\":\"new-groq\",\"updated_at\":\"2026-01-01T00:00:00Z\"}},"
        "\"mcp\":{\"srv|1\":{\"access_token\":\"new-mcp\"}}}");
    CHECK(key_is("anthropic", "new-anthropic") && key_is("openai", "old-openai") && key_is("groq", "new-groq"));
    CHECK(mcp_is("srv|1", "new-mcp") && mcp_is("srv|2", "old-mcp-2") && key_is("my-gw", "old-gw"));

    /* a damaged old file: said, left alone, and taken over when it is repaired */
    h = new_home(3, "{\"version\":1,\"providers\":{\"openai\":{\"api_key\":\"half-a-k", NULL);
    CHECK(auth_problem(why, sizeof why) == 1 && strstr(why, "credentials.json") && !strstr(why, "half"));
    CHECK(cli(out, sizeof out, "a-new-key-for-anthropic", "login", "anthropic", NULL, NULL) == 0 && strstr(out, "is damaged"));
    CHECK(key_is("anthropic", "a-new-key-for-anthropic"));
    write_raw(h.old, OLD);
    CHECK(key_is("openai", "old-openai") && key_is("anthropic", "a-new-key-for-anthropic") && !auth_problem(NULL, 0));

    /* a damaged new file: nothing is written, not even what could be taken over */
    h = new_home(4, OLD, "{\"credentials\":{\"anthro");
    CHECK(key_is("openai", NULL) && auth_problem(why, sizeof why) && strstr(why, "auth.json"));
    CHECK(cli(out, sizeof out, "k", "login", "openai", NULL, NULL) == 1 && cli(out, sizeof out, NULL, NULL, NULL, NULL, NULL) == 1);
    CHECK(same_file(h.new, "{\"credentials\":{\"anthro") && same_file(h.old, OLD));

    /* nothing can be written: the old entries count all the same */
    if (geteuid() != 0) {
        h = new_home(5, OLD, NULL);
        char dir[800];
        snprintf(dir, sizeof dir, "%s/.fdx", h.dir);
        chmod(dir, 0500);
        CHECK(key_is("openai", "old-openai") && access(h.new, F_OK) != 0);
        chmod(dir, 0700);
    }

    /* both names in the old file: none is dropped */
    h = new_home(6, "{\"version\":1,\"providers\":{\"chatgpt\":{\"kind\":\"oauth\",\"access_token\":\"one\"},"
                    "\"codex\":{\"kind\":\"oauth\",\"access_token\":\"two\"}}}", NULL);
    char **names = NULL;
    size_t n = 0;
    CHECK(auth_list(&names, &n) == 0 && n == 2);
    auth_free_list(names, n);

    /* many at once, readers and writers */
    h = new_home(7, OLD, NULL);
    for (int i = 0; i < 12; i++)
        if (fork() == 0) {
            char name[16], key[32];
            snprintf(name, sizeof name, "p%d", i);
            snprintf(key, sizeof key, "key-%d", i);
            int bad = !key_is("anthropic", "old-anthropic");
            AuthCredential c;
            fill(&c, name, "api_key", key);
            if (i % 2) bad |= auth_store(&c) != 0;
            _exit(bad || !key_is("openai", "old-openai"));
        }
    int stat_, ok = 0;
    while (wait(&stat_) > 0) ok += stat_ == 0;
    CHECK(ok == 12 && same_file(h.old, OLD) && key_is("my-gw", "old-gw"));
    for (int i = 1; i < 12; i += 2) {
        char name[16], key[32];
        snprintf(name, sizeof name, "p%d", i);
        snprintf(key, sizeof key, "key-%d", i);
        CHECK(key_is(name, key));
    }

    /* FDX_AUTH_FILE with a file of the old form keeps it: an older fdx may read it */
    h = new_home(8, OLD, NULL);
    setenv("FDX_AUTH_FILE", h.old, 1);
    CHECK(cli(out, sizeof out, "a-key-for-xai-1234567", "login", "xai", NULL, NULL) == 0 && access(h.new, F_OK) != 0);
    CHECK(fs_read_file(h.old, &text, &len) == 0);
    root = j_parse(text ? text : "", len);
    all = j_obj_get(root, "providers");
    CHECK(j_as_long(j_obj_get(root, "version"), 0) == 1 && all && all->n == 6 && !j_obj_get(root, "credentials"));
    CHECK(!strcmp(j_as_str(j_obj_get(j_obj_get(all, "xai"), "api_key"), ""), "a-key-for-xai-1234567"));
    CHECK(!strcmp(j_as_str(j_obj_get(j_obj_get(all, "xai"), "kind"), ""), "api_key"));
    CHECK(j_obj_get(j_obj_get(root, "mcp"), "srv|1") && key_is("codex", "old-access") && key_is("google", "old-google"));
    j_free(root);
    free(text);

    for (int i = 1; i < 9; i++) {
        snprintf(out, sizeof out, "%s/home%d/.fdx/auth", sandbox, i);
        for (int k = 0; k < 2; k++) {
            DIR *d = opendir(out);
            struct dirent *e;
            char p[9000];
            while (d && (e = readdir(d))) { snprintf(p, sizeof p, "%s/%s", out, e->d_name); unlink(p); }
            if (d) closedir(d);
            rmdir(out);
            *strrchr(out, '/') = 0;
        }
        rmdir(out);
    }
    if (was) setenv("HOME", was, 1);
    else unsetenv("HOME");
    free(was);
    setenv("FDX_AUTH_FILE", store, 1);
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
    test_cli();
    test_take_over();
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
