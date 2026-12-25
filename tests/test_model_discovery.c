/* fdx - tests/test_model_discovery.c
 * Live /models discovery: config parsing (settings key, alias, env), response
 * shapes, the order of the provider, malformed/empty/error fallback, timeout, auth header
 * selection, no-key behaviour, the process cache and the /model picker rows.
 * The HTTP cases run against tools/mock_anthropic_server.py, scripted through
 * MOCK_MODELS_FILE, so they exercise the real curl path. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/agent/model_discovery.h"
#include "../src/agent/provider_registry.h"
#include "../src/config.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fails++; \
    } \
} while (0)

/* ---- mock server lifecycle (same pattern as test_provider_retry) ---- */

typedef struct {
    pid_t pid;
    int port;
    char tmpdir[512];
    char request_log[600];
} MockServer;

static MockServer SRV;
static char MODELS_FILE[700];
static char HOME_DIR[600];

static int free_port(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    int port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) == 0) {
        socklen_t len = sizeof addr;
        if (getsockname(fd, (struct sockaddr *)&addr, &len) == 0)
            port = ntohs(addr.sin_port);
    }
    close(fd);
    return port;
}

static void server_script(const char *argv0, char *out, size_t outn) {
    const char *slash = strrchr(argv0, '/');
    if (slash)
        snprintf(out, outn, "%.*s/../tools/mock_anthropic_server.py",
                 (int)(slash - argv0), argv0);
    else
        snprintf(out, outn, "tools/mock_anthropic_server.py");
}

static int server_start(const char *argv0) {
    memset(&SRV, 0, sizeof SRV);
    const char *base = getenv("TMPDIR");
    if (!base || !*base) base = "/tmp";
    snprintf(SRV.tmpdir, sizeof SRV.tmpdir, "%s/fdxmodelsXXXXXX", base);
    if (!mkdtemp(SRV.tmpdir)) return -1;
    snprintf(SRV.request_log, sizeof SRV.request_log, "%s/requests.log",
             SRV.tmpdir);
    snprintf(MODELS_FILE, sizeof MODELS_FILE, "%s/models.json", SRV.tmpdir);
    setenv("MOCK_MODELS_FILE", MODELS_FILE, 1);
    SRV.port = free_port();
    if (!SRV.port) return -1;

    char script[320];
    server_script(argv0, script, sizeof script);
    char portbuf[16];
    snprintf(portbuf, sizeof portbuf, "%d", SRV.port);

    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    SRV.pid = fork();
    if (SRV.pid < 0) return -1;
    if (SRV.pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 1);
        close(pfd[1]);
        execlp("python3", "python3", script, "--port", portbuf,
               "--log", SRV.request_log, "--delay", "0", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    FILE *fp = fdopen(pfd[0], "r");
    char line[256] = {0};
    int ready = fp && fgets(line, sizeof line, fp) != NULL;
    if (fp) fclose(fp);
    return ready && strstr(line, "listening") ? 0 : -1;
}

static void server_stop(void) {
    if (SRV.pid > 0) {
        kill(SRV.pid, SIGTERM);
        waitpid(SRV.pid, NULL, 0);
        SRV.pid = 0;
    }
}

static void script_models(const char *json) {
    FILE *f = fopen(MODELS_FILE, "w");
    if (!f) { perror("models control file"); exit(2); }
    fputs(json, f);
    fclose(f);
}

static int log_count(const char *needle) {
    FILE *fp = fopen(SRV.request_log, "r");
    if (!fp) return 0;
    char *line = NULL;
    size_t cap = 0;
    int n = 0;
    while (getline(&line, &cap, fp) > 0)
        if (strstr(line, needle)) n++;
    free(line);
    fclose(fp);
    return n;
}

/* ---- helpers ---- */

static void write_settings(const char *json) {
    char dir[700], path[800];
    snprintf(dir, sizeof dir, "%s/.config/fdx", HOME_DIR);
    char cmd[900];
    snprintf(cmd, sizeof cmd, "mkdir -p '%s'", dir);
    if (system(cmd) != 0) { fprintf(stderr, "mkdir failed\n"); exit(2); }
    snprintf(path, sizeof path, "%s/settings.json", dir);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(2); }
    fputs(json, f);
    fclose(f);
}

static void unset_settings_env(void) {
    unsetenv("FDX_DISCOVER_MODELS");
    unsetenv("FDX_MODEL");
    unsetenv("FDX_PROVIDER");
    unsetenv("FDX_BASE_URL");
    unsetenv("FDX_SETTINGS");
    unsetenv("ANTHROPIC_API_KEY");
    unsetenv("OPENAI_API_KEY");
    unsetenv("XAI_API_KEY");
    unsetenv("GW_API_KEY");
    unsetenv("FDX_DIALECT");
    unsetenv("FDX_API_KEY_ENV");
}

static void http_config(Config *c, const char *provider) {
    config_defaults(c);
    snprintf(c->provider, sizeof c->provider, "%s", provider);
    snprintf(c->default_model, sizeof c->default_model, "mock-model");
    snprintf(c->provider_base_url, sizeof c->provider_base_url,
             "http://127.0.0.1:%d/v1", SRV.port);
}

/* ---- config parsing ---- */

static void test_config_parsing(void) {
    fprintf(stderr, "-- config parsing\n");
    unset_settings_env();
    setenv("HOME", HOME_DIR, 1);
    Config c;

    config_defaults(&c);
    CHECK(c.discover_models == -1);          /* as each provider says */

    write_settings("{\"discoverModels\":true}");
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_TRUSTED);
    CHECK(c.discover_models == 1);

    write_settings("{\"discover_models\":true}");
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_TRUSTED);
    CHECK(c.discover_models == 1);

    write_settings("{\"discoverModels\":false}");
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_TRUSTED);
    CHECK(c.discover_models == 0);

    write_settings("{\"discoverModels\":true}");
    setenv("FDX_DISCOVER_MODELS", "false", 1);
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_TRUSTED);
    CHECK(c.discover_models == 0);          /* env wins */

    setenv("FDX_DISCOVER_MODELS", "1", 1);
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_TRUSTED);
    CHECK(c.discover_models == 1);

    unsetenv("FDX_DISCOVER_MODELS");

    /* dialect and key env from settings and env */
    write_settings("{\"dialect\":\"anthropic\",\"apiKeyEnv\":\"GW_ENV\"}");
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_TRUSTED);
    CHECK(!strcmp(c.dialect, "anthropic"));
    CHECK(!strcmp(c.api_key_env, "GW_ENV"));
    setenv("FDX_DIALECT", "openai", 1);
    setenv("FDX_API_KEY_ENV", "ENV_KEY", 1);
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_TRUSTED);
    CHECK(!strcmp(c.dialect, "openai"));       /* env wins */
    CHECK(!strcmp(c.api_key_env, "ENV_KEY"));
    unsetenv("FDX_DIALECT");
    unsetenv("FDX_API_KEY_ENV");

    /* dialect precedence: explicit > catalog (model/provider) > openai */
    CHECK(provider_dialect_resolve("gw", "gpt-6-luna", NULL) == PROV_DIALECT_OPENAI);
    CHECK(provider_dialect_resolve("gw", "gpt-6-luna", "anthropic") ==
          PROV_DIALECT_ANTHROPIC);
    static const char *const CLAUDE[] = { "claude-opus-5-6", "claude-sonnet-5-6", "claude-haiku-5-5", "claude-fable-5-2",
                                          "claude-opus-5-5", "claude-sonnet-5" };
    for (size_t i = 0; i < sizeof CLAUDE / sizeof *CLAUDE; i++)
        CHECK(provider_dialect_resolve("gw", CLAUDE[i], NULL) == PROV_DIALECT_ANTHROPIC);
    static const struct { const char *spec, *model; } SHORT[] = {
        { "opus", "claude-opus-5-6" }, { "best", "claude-opus-5-6" }, { "Sonnet", "claude-sonnet-5-6" },
        { "haiku", "claude-haiku-5-5" }, { "fable", "claude-fable-5-2" }, { "opus[1m]", "claude-opus-5-6" },
        { "claude-sonnet-5[1m]", "claude-sonnet-5" }, { "claude-opus-4-6[1m]", NULL }, { "opusplan", NULL },
        { "default", NULL }, { "claude-opus-4-8", "claude-opus-4-8" },
    };
    for (size_t i = 0; i < sizeof SHORT / sizeof *SHORT; i++) {
        const char *m = provider_claude_model("anthropic", SHORT[i].spec);
        if (SHORT[i].model ? !m || strcmp(m, SHORT[i].model) : m != NULL) fprintf(stderr, "'%s' is %s\n", SHORT[i].spec, m ? m : "-");
        CHECK(SHORT[i].model ? m && !strcmp(m, SHORT[i].model) : !m);
    }
    CHECK(provider_dialect_resolve("anthropic", "unknown-model", NULL) ==
          PROV_DIALECT_ANTHROPIC);
    CHECK(provider_dialect_resolve("mock", "whatever", NULL) == PROV_DIALECT_MOCK);
    CHECK(provider_dialect_resolve("gw", "gpt-6-luna", "openai") ==
          PROV_DIALECT_OPENAI);
    CHECK(provider_dialect_resolve("gw", "gpt-6-luna", "bogus") ==
          PROV_DIALECT_OPENAI);

    write_settings("{}");
}

/* ---- response parsing ---- */

static void expect_parse(const char *body, const char *const *want, size_t n) {
    char **got = NULL;
    size_t gn = 0;
    int rc = model_discovery_parse(body, &got, &gn);
    CHECK(rc == 0);
    CHECK(gn == n);
    for (size_t i = 0; i < gn && i < n; i++) CHECK(!strcmp(got[i], want[i]));
    model_discovery_free(got, gn);
}

static void test_parse_shapes(void) {
    fprintf(stderr, "-- parse shapes\n");
    static const char *const ba[] = { "b", "a" };
    static const char *const zxy[] = { "z", "x", "y" };
    expect_parse("{\"data\":[{\"id\":\"b\"},{\"id\":\"a\"},{\"id\":\"a\"},"
                 "{\"name\":\"no-id\"},{\"id\":\"\"}]}", ba, 2);
    expect_parse("{\"models\":[{\"id\":\"z\"},{\"id\":\"x\"},{\"id\":\"y\"}]}",
                 zxy, 3);
    expect_parse("[{\"id\":\"b\"},{\"id\":\"a\"},42,\"x\",{\"id\":\"b\"}]",
                 ba, 2);
    expect_parse("{\"data\":[]}", NULL, 0);

    char **v = NULL;
    size_t n = 0;
    CHECK(model_discovery_parse("{not json", &v, &n) == -1);
    CHECK(v == NULL && n == 0);
    CHECK(model_discovery_parse("{\"foo\":1}", &v, &n) == -1);
    CHECK(model_discovery_parse(NULL, &v, &n) == -1);
}

/* ---- live fetch ---- */

static void expect_fetch(const Config *c, const char *const *want, size_t n) {
    char **got = NULL;
    size_t gn = 0;
    char err[160];
    int rc = model_discovery_fetch(c, &got, &gn, err, sizeof err);
    CHECK(rc == 0);
    if (rc != 0) fprintf(stderr, "   fetch error: %s\n", err);
    CHECK(gn == n);
    for (size_t i = 0; i < gn && i < n; i++) CHECK(!strcmp(got[i], want[i]));
    model_discovery_free(got, gn);
}

static void expect_fetch_error(const Config *c, const char *needle) {
    char **got = NULL;
    size_t gn = 0;
    char err[160];
    int rc = model_discovery_fetch(c, &got, &gn, err, sizeof err);
    CHECK(rc == -1);
    CHECK(gn == 0 && got == NULL);
    if (!strstr(err, needle)) {
        fprintf(stderr, "FAIL error '%s' does not contain '%s'\n", err, needle);
        fails++;
    }
    model_discovery_free(got, gn);
}

static void test_fetch_cases(void) {
    fprintf(stderr, "-- live fetch\n");
    unset_settings_env();
    Config c;
    http_config(&c, "anthropic");
    setenv("ANTHROPIC_API_KEY", "test-key", 1);

    model_discovery_reset_cache();
    static const char *const ba[] = { "b", "a" };
    script_models("{\"status\":200,\"body\":{\"data\":[{\"id\":\"b\"},"
                  "{\"id\":\"a\"},{\"id\":\"a\"}]}}");
    expect_fetch(&c, ba, 2);

    model_discovery_reset_cache();
    static const char *const yzx[] = { "y", "z", "x" };
    script_models("{\"status\":200,\"body\":{\"models\":[{\"id\":\"y\"},"
                  "{\"id\":\"z\"},{\"id\":\"x\"}]}}");
    expect_fetch(&c, yzx, 3);

    model_discovery_reset_cache();
    script_models("{\"status\":200,\"body\":[{\"id\":\"q\"},{\"id\":\"p\"}]}");
    static const char *const qp[] = { "q", "p" };
    expect_fetch(&c, qp, 2);

    model_discovery_reset_cache();
    script_models("{\"status\":200,\"body\":\"{not json\"}");
    expect_fetch_error(&c, "malformed");

    model_discovery_reset_cache();
    script_models("{\"status\":200,\"body\":{\"data\":[]}}");
    expect_fetch_error(&c, "no models");

    model_discovery_reset_cache();
    script_models("{\"status\":500,\"body\":{\"error\":{\"message\":\"boom\"}}}");
    expect_fetch_error(&c, "HTTP 500");

    model_discovery_reset_cache();
    model_discovery_set_timeout(1);
    script_models("{\"status\":200,\"delay\":3,\"body\":{\"data\":[{\"id\":\"t\"}]}}");
    expect_fetch_error(&c, "timed out");
    model_discovery_set_timeout(5);

    /* the credential header matches the dialect */
    model_discovery_reset_cache();
    script_models("{\"status\":200,\"requireHeader\":\"x-api-key\","
                  "\"body\":{\"data\":[{\"id\":\"a\"}]}}");
    static const char *const a1[] = { "a" };
    expect_fetch(&c, a1, 1);

    model_discovery_reset_cache();
    Config o;
    http_config(&o, "openai");
    setenv("OPENAI_API_KEY", "test-key", 1);
    script_models("{\"status\":200,\"requireHeader\":\"authorization\","
                  "\"body\":{\"data\":[{\"id\":\"gpt-mock\"}]}}");
    static const char *const g[] = { "gpt-mock" };
    expect_fetch(&o, g, 1);

    /* free-form provider: the dialect decides the auth header, the key comes
     * from <PROVIDER>_API_KEY */
    model_discovery_reset_cache();
    Config gwc;
    http_config(&gwc, "gw");
    snprintf(gwc.default_model, sizeof gwc.default_model, "gpt-6-luna");
    snprintf(gwc.dialect, sizeof gwc.dialect, "anthropic");
    setenv("GW_API_KEY", "test-key", 1);
    script_models("{\"status\":200,\"requireHeader\":\"x-api-key\","
                  "\"body\":{\"data\":[{\"id\":\"gpt-6-luna\"}]}}");
    static const char *const gl[] = { "gpt-6-luna" };
    expect_fetch(&gwc, gl, 1);
    model_discovery_reset_cache();
    gwc.dialect[0] = 0;                     /* default openai */
    script_models("{\"status\":200,\"requireHeader\":\"authorization\","
                  "\"body\":{\"data\":[{\"id\":\"gpt-6-luna\"}]}}");
    expect_fetch(&gwc, gl, 1);
    unsetenv("GW_API_KEY");

    /* no key: no request, clear error */
    model_discovery_reset_cache();
    unsetenv("ANTHROPIC_API_KEY");
    unsetenv("OPENAI_API_KEY");
    setenv("FDX_AUTH_FILE", "/nonexistent/fdx-credentials.json", 1);
    int before = log_count("GET /v1/models");
    expect_fetch_error(&c, "no API key");
    CHECK(log_count("GET /v1/models") == before);

    /* cache is keyed by base URL + key presence */
    model_discovery_reset_cache();
    setenv("ANTHROPIC_API_KEY", "test-key", 1);
    script_models("{\"status\":200,\"body\":{\"data\":[{\"id\":\"first\"}]}}");
    static const char *const first[] = { "first" };
    expect_fetch(&c, first, 1);
    script_models("{\"status\":200,\"body\":{\"data\":[{\"id\":\"second\"}]}}");
    expect_fetch(&c, first, 1);            /* cached */
    model_discovery_reset_cache();
    static const char *const second[] = { "second" };
    expect_fetch(&c, second, 1);           /* cache dropped */
    model_discovery_reset_cache();
    unsetenv("FDX_AUTH_FILE");
}

/* ---- picker rows ---- */

static size_t count_item(char **items, size_t n, const char *s) {
    size_t k = 0;
    for (size_t i = 0; i < n; i++) if (!strcmp(items[i], s)) k++;
    return k;
}

/* Count rows for `spec`, with or without the current marker. */
static size_t count_model(char **items, size_t n, const char *spec) {
    size_t k = 0, l = strlen(spec);
    for (size_t i = 0; i < n; i++)
        if (!strncmp(items[i], spec, l) &&
            (items[i][l] == 0 || !strcmp(items[i] + l, " ✔"))) k++;
    return k;
}

static void test_popup_rows(void) {
    fprintf(stderr, "-- picker rows\n");
    unset_settings_env();
    setenv("HOME", HOME_DIR, 1);
    setenv("FDX_AUTH_FILE", "/nonexistent/fdx-credentials.json", 1);

    /* A settings-loaded model outside the catalog is still first and current. */
    write_settings("{\"model\":\"gpt-6-luna\",\"provider\":\"anthropic\","
                   "\"baseUrl\":\"https://openai-agt.wasmer.app\"}");
    Config c;
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_TRUSTED);
    CHECK(!strcmp(c.default_model, "gpt-6-luna"));
    CHECK(!strcmp(c.provider, "anthropic"));

    char **items = NULL, **descs = NULL;
    size_t n = model_discovery_rows(&c, NULL, 0, &items, &descs);
    CHECK(n > 0);
    CHECK(!strcmp(items[0], "anthropic/gpt-6-luna ✔"));
    CHECK(strstr(descs[0], "https://openai-agt.wasmer.app") != NULL);
    CHECK(!strstr(descs[0], "ctx"));                     /* of this model nothing is known */
    CHECK(count_item(items, n, "anthropic/gpt-6-luna ✔") == 1);
    /* the catalog follows the current row */
    int has_catalog = 0;
    for (size_t i = 1; i < n; i++)
        if (!strcmp(items[i], "anthropic/claude-opus-5-6")) {
            has_catalog = 1;
            CHECK(strstr(descs[i], "200k ctx") != NULL);     /* this address is not Anthropic's */
        }
    CHECK(has_catalog);
    /* those without a key stand behind the ones that can be used */
    int keyless = 0, mixed = 0;
    for (size_t i = 1; i < n; i++) {
        if (strstr(descs[i], "no API key") || strstr(descs[i], "not signed in")) keyless = 1;
        else if (keyless) mixed = 1;
        CHECK(!strstr(descs[i], "Messages API") && !strstr(descs[i], "OpenAI-compatible"));
    }
    CHECK(keyless && !mixed);
    model_discovery_free_rows(items, descs, n);

    /* Custom provider definitions: their models are listed, deduped, and the
     * current one is the marked first row. */
    write_settings("{\"provider\":\"gw\",\"model\":\"gpt-6-luna\","
                   "\"providers\":{\"gw\":{\"baseUrl\":\"https://openai-agt.wasmer.app\","
                   "\"dialect\":\"anthropic\",\"apiKeyEnv\":\"GW_API_KEY\","
                   "\"models\":[\"gpt-6-luna\",\"gpt-6-luna\",\"gpt-7\"]}}}");
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_TRUSTED);
    CHECK(!strcmp(c.provider, "gw"));
    CHECK(!strcmp(c.provider_base_url, "https://openai-agt.wasmer.app"));
    CHECK(!strcmp(c.dialect, "anthropic"));
    n = model_discovery_rows(&c, NULL, 0, &items, &descs);
    CHECK(!strcmp(items[0], "gw/gpt-6-luna ✔"));
    CHECK(count_model(items, n, "gw/gpt-6-luna") == 1);
    CHECK(count_model(items, n, "gw/gpt-7") == 1);
    CHECK(strstr(descs[0], "https://openai-agt.wasmer.app") != NULL);
    int custom_desc = 0;
    for (size_t i = 0; i < n; i++)
        if (!strcmp(items[i], "gw/gpt-7") && strstr(descs[i], "https://openai-agt.wasmer.app")) custom_desc = 1;
    CHECK(custom_desc);
    model_discovery_free_rows(items, descs, n);

    /* A configured catalog model is not duplicated. */
    config_defaults(&c);
    snprintf(c.provider, sizeof c.provider, "xai");
    snprintf(c.default_model, sizeof c.default_model, "grok-4");
    c.provider_base_url[0] = 0;
    n = model_discovery_rows(&c, NULL, 0, &items, &descs);
    CHECK(!strcmp(items[0], "xai/grok-4 ✔"));
    CHECK(count_model(items, n, "xai/grok-4") == 1);
    model_discovery_free_rows(items, descs, n);

    /* A live id equal to the configured model is not duplicated either. */
    char *live[] = { "grok-4" };
    n = model_discovery_rows(&c, live, 1, &items, &descs);
    CHECK(!strcmp(items[0], "xai/grok-4 ✔"));
    CHECK(count_model(items, n, "xai/grok-4") == 1);
    model_discovery_free_rows(items, descs, n);

    /* no model chosen: the window of the one that is used then */
    config_defaults(&c);
    snprintf(c.provider, sizeof c.provider, "anthropic");
    n = model_discovery_rows(&c, NULL, 0, &items, &descs);
    CHECK(!strcmp(items[0], "anthropic/default ✔") && strstr(descs[0], "1m ctx"));
    model_discovery_free_rows(items, descs, n);

    unsetenv("FDX_AUTH_FILE");
    write_settings("{}");
}

/* the model of Claude Code's settings, only where it is one */
static void test_claude_model(void) {
    CHECK(!strcmp(provider_claude_model("anthropic", "claude-x-9"), "claude-x-9"));
    CHECK(provider_claude_model("anthropic", "opus") && strstr(provider_claude_model("anthropic", "Opus"), "opus"));
    CHECK(!strcmp(provider_claude_model("anthropic", "haiku"), "claude-haiku-5-5"));
    CHECK(!provider_claude_model("anthropic", "") && !provider_claude_model("anthropic", "[1m]"));
    CHECK(!provider_claude_model("openai", "opus") && !provider_claude_model("openai", "claude-x-9"));
}

int main(int argc, char **argv) {
    test_claude_model();
    const char *argv0 = argc > 0 ? argv[0] : "tests/test_model_discovery";
    const char *base = getenv("TMPDIR");
    if (!base || !*base) base = "/tmp";
    snprintf(HOME_DIR, sizeof HOME_DIR, "%s/fdxmodelshomeXXXXXX", base);
    if (!mkdtemp(HOME_DIR)) { perror("mkdtemp"); return 2; }
    setenv("HOME", HOME_DIR, 1);

    if (server_start(argv0) != 0) {
        fprintf(stderr, "FAIL: mock server did not start\n");
        return 2;
    }

    test_config_parsing();
    test_parse_shapes();
    test_fetch_cases();
    test_popup_rows();

    server_stop();
    if (fails) {
        fprintf(stderr, "%d check(s) failed\n", fails);
        return 1;
    }
    printf("test_model_discovery: all checks passed\n");
    return 0;
}
