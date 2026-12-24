/* fdx - tests/test_mcp.c: stdio MCP discovery (slice 1).
 *
 * Uses tests/fixtures/mcp_test_server.py, so run from the repository root:
 *   make tests/test_mcp && ./tests/test_mcp
 */
#include "../src/agent/mcp.h"
#include "../src/log.h"
#include "../src/trust.h"
#include "../src/util.h"
#include "../src/ipc/json.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } \
} while (0)

static char ROOT[256];
static char HOME_DIR[320];
static char PROJ[320];
static char USER_SETTINGS[384];
static char PROJ_SETTINGS[384];
static char LOCAL_SETTINGS[384];
static char FLAG_SETTINGS[384];

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); fails++; return; }
    fputs(text, f);
    fclose(f);
}

static void reset_dirs(void) {
    snprintf(ROOT, sizeof ROOT, "/tmp/fdx_test_mcp");
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf %s", ROOT);
    if (system(cmd) != 0) { /* best effort */ }
    snprintf(HOME_DIR, sizeof HOME_DIR, "%s/home", ROOT);
    snprintf(PROJ, sizeof PROJ, "%s/proj", ROOT);
    char p[600];
    snprintf(p, sizeof p, "%s/.config/fdx", HOME_DIR);
    fs_mkdir_p(p);
    snprintf(p, sizeof p, "%s/.fdx", PROJ);
    fs_mkdir_p(p);
    snprintf(USER_SETTINGS, sizeof USER_SETTINGS, "%s/.config/fdx/settings.json", HOME_DIR);
    snprintf(PROJ_SETTINGS, sizeof PROJ_SETTINGS, "%s/.fdx/settings.json", PROJ);
    snprintf(LOCAL_SETTINGS, sizeof LOCAL_SETTINGS, "%s/.fdx/settings.local.json", PROJ);
    snprintf(FLAG_SETTINGS, sizeof FLAG_SETTINGS, "%s/flag-settings.json", ROOT);
    setenv("HOME", HOME_DIR, 1);
    unsetenv("FDX_SETTINGS");
    unsetenv("FDX_MCP_TIMEOUT_MS");
}

static McpServerCfg *find_cfg(McpSet *m, const char *name) {
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->srv[i].cfg.name, name)) return &m->srv[i].cfg;
    return NULL;
}

/* ---- tests ---------------------------------------------------------- */

static void test_config_precedence(void) {
    reset_dirs();
    write_text(USER_SETTINGS,
        "{\"mcpServers\":{"
        "\"alpha\":{\"command\":\"user-cmd\",\"args\":[\"u\"]},"
        "\"beta\":{\"command\":\"beta-user\"},"
        "\"remote\":{\"type\":\"http\",\"url\":\"http://example.invalid\"}}}");
    write_text(PROJ_SETTINGS,
        "{\"mcpServers\":{\"alpha\":{\"command\":\"proj-cmd\",\"args\":[\"p\",\"q\"]}}}");
    write_text(LOCAL_SETTINGS,
        "{\"mcpServers\":{\"beta\":{\"command\":\"beta-local\",\"disabled\":true}}}");
    write_text(FLAG_SETTINGS,
        "{\"mcpServers\":{\"gamma\":{\"command\":\"flag-cmd\",\"env\":{\"K\":\"V\"}}}}");
    setenv("FDX_SETTINGS", FLAG_SETTINGS, 1);

    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 4);
    McpServerCfg *alpha = find_cfg(m, "alpha");
    CHECK(alpha != NULL);
    if (alpha) {
        CHECK(strcmp(alpha->command, "proj-cmd") == 0);  /* project beats user */
        CHECK(alpha->nargs == 2);
        CHECK(alpha->args[0] && !strcmp(alpha->args[0], "p"));
        CHECK(alpha->args[1] && !strcmp(alpha->args[1], "q"));
        CHECK(strcmp(alpha->scope, "project") == 0);
        CHECK(alpha->disabled == 0);
    }
    McpServerCfg *beta = find_cfg(m, "beta");
    CHECK(beta != NULL);
    if (beta) {
        CHECK(strcmp(beta->command, "beta-local") == 0); /* local beats user */
        CHECK(beta->disabled == 1);
    }
    McpServerCfg *remote = find_cfg(m, "remote");
    CHECK(remote != NULL);
    if (remote) CHECK(remote->disabled == 1);            /* unsupported transport */
    McpServerCfg *gamma = find_cfg(m, "gamma");
    CHECK(gamma != NULL);
    if (gamma) {
        CHECK(gamma->nenv == 1);
        CHECK(gamma->env[0] && !strcmp(gamma->env[0], "K=V"));
        CHECK(strcmp(gamma->scope, "local") == 0);
    }
    mcp_set_free(m);
}

static void test_discovery(void) {
    reset_dirs();
    write_text(PROJ_SETTINGS,
        "{\"mcpServers\":{\"test.srv\":{\"command\":\"python3\","
        "\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--tools\",\"5\","
        "\"--page\",\"2\",\"--resources\",\"3\",\"--resource-page\",\"2\","
        "\"--prompts\",\"3\","
        "\"--tool-name\",\"do.thing\"],"
        "\"env\":{\"FDX_MCP_TEST_ENV\":\"hello\"}}}}");
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    CHECK(mcp_discover(m, 3000) == 5);
    CHECK(mcp_tool_count(m) == 5);
    CHECK(mcp_find_tool(m, "mcp__test_srv__do_thing_0") != NULL);
    CHECK(mcp_find_tool(m, "mcp__test_srv__do_thing_4") != NULL);
    CHECK(mcp_find_tool(m, "mcp__test_srv__nope") == NULL);
    char *cout = NULL; char cerr[160] = "";
    CHECK(mcp_call_tool(m, "mcp__test_srv__do_thing_0", "{\"a\":1}", &cout, cerr, sizeof cerr) == 0);
    CHECK(cout && strstr(cout, "called do.thing_0") && strstr(cout, "{\"a\": 1}"));
    free(cout);
    cout = NULL; cerr[0] = 0;
    CHECK(mcp_call_tool(m, "mcp__test_srv__do_thing_0", "{\"rich\":true}", &cout, cerr, sizeof cerr) == 0);
    CHECK(cout && strstr(cout, "plain text part"));
    CHECK(cout && strstr(cout, "[image image/png") && strstr(cout, "not rendered"));
    CHECK(cout && strstr(cout, "[resource link] topic one instabox://topic/one - a topic"));
    CHECK(cout && strstr(cout, "[resource file:///tmp/embedded.txt]"));
    CHECK(cout && strstr(cout, "embedded resource text"));
    CHECK(cout && strstr(cout, "[audio audio/wav"));
    CHECK(cout && strstr(cout, "[unsupported content: mystery]"));
    CHECK(cout && strstr(cout, "[structured]") && strstr(cout, "\"answer\":42"));
    free(cout);
    cout = NULL;
    CHECK(mcp_call_tool(m, "mcp__test_srv__do_thing_0", "{\"huge\":true}", &cout, cerr, sizeof cerr) == 0);
    CHECK(cout && strlen(cout) <= FDX_MCP_MAX_RESULT);
    CHECK(cout && strstr(cout, "MCP result truncated"));
    free(cout);
    cout = NULL;
    CHECK(mcp_call_tool(m, "mcp__test_srv__do_thing_0", "{\"error\":true}", &cout, cerr, sizeof cerr) != 0);
    CHECK(cout && strstr(cout, "tool exploded"));
    free(cout);
    cout = NULL;
    CHECK(mcp_call_tool(m, "mcp__test_srv__nope", "{}", &cout, cerr, sizeof cerr) != 0);
    CHECK(strstr(cerr, "unknown MCP tool") != NULL);
    char big[601];
    memset(big, 'a', 600); big[600] = 0;
    char *pv = mcp_preview_args(big, 512);
    CHECK(pv && strlen(pv) < 600 && strstr(pv, "…") && strstr(pv, "600 bytes"));
    free(pv);
    pv = mcp_preview_args("{\"a\":1}", 512);
    CHECK(pv && !strcmp(pv, "{\"a\":1}"));
    free(pv);

    JVal *tj = mcp_tools_json(m);
    CHECK(j_arr_len(tj) == 5);
    JVal *first = j_arr_get(tj, 0);
    CHECK(first != NULL);
    if (first) {
        CHECK(strcmp(j_as_str(j_obj_get(first, "server"), ""), "test_srv") == 0);
        CHECK(strcmp(j_as_str(j_obj_get(first, "tool"), ""), "do.thing_0") == 0);
        const char *desc = j_as_str(j_obj_get(first, "description"), "");
        CHECK(strstr(desc, "test tool 0") != NULL);
        CHECK(strstr(desc, "env=hello") != NULL);     /* env reached the child */
        JVal *schema = j_obj_get(first, "input_schema");
        CHECK(schema != NULL && schema->t == J_OBJ);
    }
    j_free(tj);

    /* MCP resources ("topics") are discovered and exposed next to tools */
    CHECK(mcp_resource_count(m) == 3);
    JVal *rj = mcp_resources_json(m);
    CHECK(j_arr_len(rj) == 3);
    JVal *r0 = j_arr_get(rj, 0);
    CHECK(r0 != NULL);
    if (r0) {
        CHECK(strcmp(j_as_str(j_obj_get(r0, "server"), ""), "test_srv") == 0);
        CHECK(strcmp(j_as_str(j_obj_get(r0, "uri"), ""), "instabox://topic/topic_0") == 0);
        CHECK(strcmp(j_as_str(j_obj_get(r0, "name"), ""), "topic 0") == 0);
        CHECK(strcmp(j_as_str(j_obj_get(r0, "description"), ""), "test topic 0") == 0);
        CHECK(strcmp(j_as_str(j_obj_get(r0, "mime"), ""), "text/plain") == 0);
    }
    j_free(rj);

    CHECK(m->nprompt == 3);
    JVal *pj = mcp_prompts_json(m);
    CHECK(j_arr_len(pj) == 3);
    JVal *p0 = j_arr_get(pj, 0);
    CHECK(p0 != NULL);
    if (p0) {
        CHECK(strcmp(j_as_str(j_obj_get(p0, "server"), ""), "test_srv") == 0);
        CHECK(strcmp(j_as_str(j_obj_get(p0, "name"), ""), "prompt_0") == 0);
        CHECK(strcmp(j_as_str(j_obj_get(p0, "description"), ""), "test prompt 0") == 0);
    }
    j_free(pj);

    char *pout = NULL; char perr[160] = "";
    CHECK(mcp_get_prompt(m, "test.srv", "prompt_0", "{}", &pout, perr, sizeof perr) != 0);
    CHECK(strstr(perr, "missing required argument 'topic'") != NULL);
    CHECK(mcp_get_prompt(m, "test.srv", "prompt_0", "{\"topic\":\"hi\"}", &pout,
                         perr, sizeof perr) == 0);
    CHECK(pout && strstr(pout, "user: prompt prompt_0 says") && strstr(pout, "assistant: ack"));
    free(pout);
    pout = NULL;
    CHECK(mcp_get_prompt(m, "test.srv", "prompt_1", "{\"fail\":true}", &pout,
                         perr, sizeof perr) != 0);
    CHECK(strstr(perr, "failed on server") != NULL);
    CHECK(mcp_get_prompt(m, "missing", "prompt_0", "{}", &pout, perr, sizeof perr) != 0);
    CHECK(strstr(perr, "unknown MCP server") != NULL);

    JVal *sj = mcp_status_json(m);
    CHECK(j_arr_len(sj) == 1);
    JVal *s0 = j_arr_get(sj, 0);
    CHECK(s0 != NULL);
    if (s0) {
        CHECK(strcmp(j_as_str(j_obj_get(s0, "name"), ""), "test_srv") == 0);
        CHECK(strcmp(j_as_str(j_obj_get(s0, "scope"), ""), "project") == 0);
        CHECK(j_as_bool(j_obj_get(s0, "alive"), 0));
        CHECK(j_as_bool(j_obj_get(s0, "initialized"), 0));
        CHECK(j_as_long(j_obj_get(s0, "tools"), 0) == 5);
        CHECK(j_as_long(j_obj_get(s0, "resources"), 0) == 3);
        CHECK(j_as_long(j_obj_get(s0, "prompts"), 0) == 3);
        CHECK(strstr(j_as_str(j_obj_get(s0, "command"), ""), "mcp_test_server.py") != NULL);
    }
    j_free(sj);

    /* reconnect keeps the same catalog; disable/enable are session-scoped */
    char merr[160] = "";
    CHECK(mcp_reconnect(m, "test.srv", 3000, merr, sizeof merr) == 0);
    CHECK(mcp_tool_count(m) == 5);
    CHECK(mcp_reconnect(m, "nope", 3000, merr, sizeof merr) != 0);
    CHECK(strstr(merr, "unknown MCP server") != NULL);
    CHECK(mcp_set_disabled(m, "test.srv", 1, 3000, merr, sizeof merr) == 0);
    CHECK(mcp_tool_count(m) == 0);
    CHECK(mcp_get_prompt(m, "test.srv", "prompt_0", "{\"topic\":\"x\"}", &pout,
                         perr, sizeof perr) != 0);
    CHECK(strstr(perr, "disabled") != NULL);
    sj = mcp_status_json(m);
    s0 = j_arr_get(sj, 0);
    CHECK(s0 && j_as_bool(j_obj_get(s0, "disabled"), 0));
    CHECK(s0 && !j_as_bool(j_obj_get(s0, "alive"), 1));
    j_free(sj);
    CHECK(mcp_set_disabled(m, "test.srv", 0, 3000, merr, sizeof merr) == 0);
    CHECK(mcp_tool_count(m) == 5);
    mcp_set_free(m);
}

static void test_malformed(void) {
    reset_dirs();
    write_text(PROJ_SETTINGS,
        "{\"mcpServers\":{\"mal\":{\"command\":\"python3\","
        "\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--malformed\","
        "\"--tools\",\"2\"]}}}");
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    CHECK(mcp_discover(m, 3000) == 2);
    CHECK(mcp_find_tool(m, "mcp__mal__tool_0") != NULL);
    mcp_set_free(m);
}

static void test_crash(void) {
    reset_dirs();
    write_text(PROJ_SETTINGS,
        "{\"mcpServers\":{\"crash\":{\"command\":\"python3\","
        "\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--crash\"]}}}");
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    int64_t t0 = now_ms();
    CHECK(mcp_discover(m, 2000) == 0);
    CHECK(mcp_tool_count(m) == 0);
    CHECK(now_ms() - t0 < 3000);          /* fails fast, no hang */
    mcp_set_free(m);
    int st = 0;
    CHECK(waitpid(-1, &st, WNOHANG) == -1); /* no zombie left behind */
}

static void test_disabled(void) {
    reset_dirs();
    char marker_off[320], marker_on[320];
    snprintf(marker_off, sizeof marker_off, "%s/off-started", ROOT);
    snprintf(marker_on, sizeof marker_on, "%s/on-started", ROOT);
    char settings[1600];
    snprintf(settings, sizeof settings,
        "{\"mcpServers\":{"
        "\"off\":{\"command\":\"python3\",\"disabled\":true,"
        "\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--touch\",\"%s\"]},"
        "\"on\":{\"command\":\"python3\","
        "\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--touch\",\"%s\","
        "\"--tools\",\"1\"]}}}", marker_off, marker_on);
    write_text(PROJ_SETTINGS, settings);
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 2);
    CHECK(mcp_discover(m, 3000) == 1);
    CHECK(access(marker_off, F_OK) != 0);  /* disabled server never spawned */
    CHECK(access(marker_on, F_OK) == 0);    /* enabled one did */
    mcp_set_free(m);
}

static void test_timeout(void) {
    reset_dirs();
    write_text(PROJ_SETTINGS,
        "{\"mcpServers\":{\"slow\":{\"command\":\"python3\","
        "\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--slow\"]}}}");
    setenv("FDX_MCP_TIMEOUT_MS", "200", 1);
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    int64_t t0 = now_ms();
    CHECK(mcp_discover(m, 0) == 0);
    CHECK(mcp_tool_count(m) == 0);
    CHECK(now_ms() - t0 < 5000);
    mcp_set_free(m);
    unsetenv("FDX_MCP_TIMEOUT_MS");
}

static void test_long_name(void) {
    reset_dirs();
    char base[121];
    memset(base, 'x', sizeof base - 1);
    base[sizeof base - 1] = 0;
    char settings[1024];
    snprintf(settings, sizeof settings,
        "{\"mcpServers\":{\"long\":{\"command\":\"python3\","
        "\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--tools\",\"1\","
        "\"--tool-name\",\"%s\"]}}}", base);
    write_text(PROJ_SETTINGS, settings);
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    CHECK(mcp_discover(m, 3000) == 0);     /* mcp__long__... > 128 chars */
    mcp_set_free(m);
}

static void test_empty(void) {
    reset_dirs();
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 0);
    CHECK(mcp_tool_count(m) == 0);
    JVal *arr = mcp_tools_json(m);
    CHECK(j_arr_len(arr) == 0);
    j_free(arr);
    mcp_set_free(m);

    char out[64];
    mcp_sanitize_name("a.b c/d", out, sizeof out);
    CHECK(strcmp(out, "a_b_c_d") == 0);
}

/* Which servers may run: the person's switch, and the lists of every file. */
static void test_server_lists(void) {
    static const struct { const char *user, *project; int runs_a, runs_b; } CASES[] = {
        /* a project cannot enable what the person disabled, in a list or in the entry */
        { "{\"disabledMcpServers\":[\"a\"]}", "{\"enabledMcpServers\":[\"a\"],%s}", 0, 1 },
        { "{\"mcpServers\":{\"a\":{\"command\":\"y\",\"disabled\":true}}}", "{%s}", 0, 1 },
        /* its own it can */
        { "{}", "{\"disabledMcpServers\":[\"a\"],%s}", 0, 1 },
        { "{}", "{%s}", 1, 1 },
        { "{\"mcpServers\":{\"a\":{\"type\":\"http\",\"url\":\"http://x\"}}}", "{%s}", 1, 1 },
        { "{\"deniedMcpServers\":[{\"serverName\":\"a\"}]}", "{\"enabledMcpServers\":[\"a\"],%s}", 0, 1 },
        { "{\"deniedMcpServers\":[{\"serverCommand\":[\"x\",\"1\"]}]}", "{%s}", 0, 1 },
        { "{\"deniedMcpServers\":[{\"serverCommand\":[\"x\"]}]}", "{%s}", 1, 1 },
        { "{\"allowedMcpServers\":[]}", "{%s}", 0, 0 },
        { "{\"allowedMcpServers\":[{\"serverName\":\"b\"}]}", "{%s}", 0, 1 },
        { "{\"allowedMcpServers\":[{\"serverUrl\":\"*\"}]}", "{%s}", 0, 0 },
        /* with a command in the list, a name is not enough */
        { "{\"allowedMcpServers\":[{\"serverName\":\"b\"},{\"serverCommand\":[\"x\",\"1\"]}]}", "{%s}", 1, 0 },
        { "{\"allowedMcpServers\":[{\"serverName\":\"a\"}],\"deniedMcpServers\":[{\"serverName\":\"a\"}]}", "{%s}", 0, 0 },
        { "{\"allowedMcpServers\":[{\"serverName\":\"a\"}]}", "{\"allowedMcpServers\":[{\"serverName\":\"b\"}],%s}", 1, 1 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        reset_dirs();
        char text[1024];
        snprintf(text, sizeof text, CASES[i].project,
                 "\"mcpServers\":{\"a\":{\"command\":\"x\",\"args\":[\"1\"]},\"b\":{\"command\":\"z\"}}");
        write_text(USER_SETTINGS, CASES[i].user);
        write_text(PROJ_SETTINGS, text);
        McpSet *m = mcp_set_new();
        CHECK(mcp_config_load(m, PROJ) == 2);
        McpServerCfg *a = find_cfg(m, "a"), *b = find_cfg(m, "b");
        if (!a || !b || a->disabled == CASES[i].runs_a || b->disabled == CASES[i].runs_b) {
            fprintf(stderr, "server lists %zu: a %d, b %d\n", i, a ? !a->disabled : -1, b ? !b->disabled : -1);
            fails++;
        }
        /* and /mcp does not start a blocked one either */
        if (a && a->blocked) {
            char err[200];
            CHECK(mcp_set_disabled(m, "a", 0, 500, err, sizeof err) != 0 && strstr(err, "blocked"));
            CHECK(mcp_reconnect(m, "a", 500, err, sizeof err) != 0 && strstr(err, "blocked"));
        }
        mcp_set_free(m);
    }
    reset_dirs();
}

static void test_persist_disabled(void) {
    reset_dirs();
    write_text(LOCAL_SETTINGS,
        "{\"theme\":\"keep\",\"nested\":{\"a\":1},"
        "\"disabledMcpServers\":[\"other\"],"
        "\"mcpServers\":{\"srv\":{\"command\":\"x\"}}}");
    char err[160] = "";

    /* disable -> the list gains the server and everything else is kept */
    CHECK(mcp_persist_disabled(PROJ, "srv", 1, err, sizeof err) == 0);
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    McpServerCfg *c = find_cfg(m, "srv");
    CHECK(c != NULL && c->disabled == 1);
    mcp_set_free(m);
    CHECK(mcp_persist_disabled(PROJ, "srv", 1, err, sizeof err) == 0);   /* idempotent */

    /* enable -> removed, the other entry stays, unrelated JSON is untouched */
    CHECK(mcp_persist_disabled(PROJ, "srv", 0, err, sizeof err) == 0);
    m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    c = find_cfg(m, "srv");
    CHECK(c != NULL && c->disabled == 0);
    mcp_set_free(m);
    char *raw = NULL; size_t len = 0;
    CHECK(fs_read_file(LOCAL_SETTINGS, &raw, &len) == 0);
    JVal *doc = raw ? j_parse(raw, len) : NULL;
    CHECK(doc != NULL);
    if (doc) {
        CHECK(strcmp(j_as_str(j_obj_get(doc, "theme"), ""), "keep") == 0);
        CHECK(j_as_long(j_obj_get(j_obj_get(doc, "nested"), "a"), 0) == 1);
        JVal *dis = j_obj_get(doc, "disabledMcpServers");
        CHECK(j_arr_len(dis) == 1);
        CHECK(strcmp(j_as_str(j_arr_get(dis, 0), ""), "other") == 0);
        j_free(doc);
    }
    free(raw);

    /* an invalid existing file is never clobbered */
    write_text(LOCAL_SETTINGS, "{not json");
    CHECK(mcp_persist_disabled(PROJ, "srv", 1, err, sizeof err) == -1);
    raw = NULL; len = 0;
    CHECK(fs_read_file(LOCAL_SETTINGS, &raw, &len) == 0);
    CHECK(raw && len == 9 && !memcmp(raw, "{not json", 9));
    free(raw);

    /* explicit opt-out leaves the file alone */
    write_text(LOCAL_SETTINGS, "{\"theme\":\"opt\"}");
    setenv("FDX_MCP_PERSIST", "0", 1);
    CHECK(mcp_persist_disabled(PROJ, "srv", 1, err, sizeof err) == 1);
    unsetenv("FDX_MCP_PERSIST");
    raw = NULL; len = 0;
    CHECK(fs_read_file(LOCAL_SETTINGS, &raw, &len) == 0);
    CHECK(raw && strstr(raw, "opt") != NULL && strstr(raw, "disabledMcpServers") == NULL);
    free(raw);
}

typedef struct {
    McpSet *m;
    const char *args;
    volatile int cancel, done;
    int rc;
    char *out;
    char err[160];
} Call;

static void *call_thread(void *ud) {
    Call *c = ud;
    c->rc = mcp_call_tool_cancel(c->m, "mcp__s__tool_0", c->args, &c->cancel,
                                 &c->out, c->err, sizeof c->err);
    c->done = 1;
    return NULL;
}

static McpSet *one_server(void) {
    reset_dirs();
    write_text(PROJ_SETTINGS,
        "{\"mcpServers\":{\"s\":{\"command\":\"python3\","
        "\"args\":[\"tests/fixtures/mcp_test_server.py\"]}}}");
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    CHECK(mcp_discover(m, 5000) == 3);
    return m;
}

/* Several agents share one server: every one gets the answer to its own call. */
static void test_parallel_calls(void) {
    McpSet *m = one_server();
    Call c[6];
    char args[6][64];
    pthread_t th[6];
    memset(c, 0, sizeof c);
    for (int i = 0; i < 6; i++) {
        snprintf(args[i], sizeof args[i], "{\"n\":\"call-%d\",\"sleep\":0.05}", i);
        c[i].m = m;
        c[i].args = args[i];
        CHECK(pthread_create(&th[i], NULL, call_thread, &c[i]) == 0);
    }
    for (int i = 0; i < 6; i++) {
        pthread_join(th[i], NULL);
        char want[32];
        snprintf(want, sizeof want, "\"call-%d\"", i);
        CHECK(c[i].rc == 0 && c[i].out && strstr(c[i].out, want));
        free(c[i].out);
    }
    mcp_set_free(m);
}

/* An interrupted call returns at once, the server hears about it, and its
 * late answer is not taken for the answer to the next call. */
static void test_cancel_call(void) {
    McpSet *m = one_server();
    Call c = { .m = m, .args = "{\"sleep\":1.5}" };
    pthread_t th;
    int64_t t0 = now_ms();
    CHECK(pthread_create(&th, NULL, call_thread, &c) == 0);
    msleep(200);
    /* meanwhile the session thread is told the server is busy, not blocked */
    char err[160] = "", *out = NULL;
    CHECK(mcp_reconnect(m, "s", 3000, err, sizeof err) == -1 && strstr(err, "busy"));
    CHECK(mcp_set_disabled(m, "s", 1, 3000, err, sizeof err) == -1 && strstr(err, "busy"));
    CHECK(mcp_tool_count(m) == 3);
    c.cancel = 1;
    pthread_join(th, NULL);
    CHECK(now_ms() - t0 < 1200);
    CHECK(c.rc == -1 && strstr(c.err, "cancelled"));
    free(c.out);
    CHECK(mcp_call_tool(m, "mcp__s__tool_0", "{\"cancelled\":true}", &out, err, sizeof err) == 0);
    CHECK(out && !strcmp(out, "given up: 1"));
    free(out);
    mcp_set_free(m);
}

/* Freeing the set ends a running call instead of pulling it from under it. */
static void test_free_during_call(void) {
    McpSet *m = one_server();
    Call c = { .m = m, .args = "{\"sleep\":20}" };
    pthread_t th;
    CHECK(pthread_create(&th, NULL, call_thread, &c) == 0);
    msleep(200);
    int64_t t0 = now_ms();
    mcp_set_free(m);
    CHECK(now_ms() - t0 < 5000);
    pthread_join(th, NULL);
    CHECK(c.rc == -1);
    free(c.out);
}

/* A server numbers its own requests; one with the id of our call is not the
 * answer. A NUL byte in a line does not hide the lines behind it. */
static void test_same_id(void) {
    McpSet *m = one_server();
    char err[160] = "", *out = NULL;
    CHECK(mcp_call_tool(m, "mcp__s__tool_0", "{\"sameid\":true}", &out, err, sizeof err) == 0);
    CHECK(out && strstr(out, "called tool_0"));
    free(out);
    mcp_set_free(m);
}

/* A server that stops reading: a big call can be interrupted all the same. */
static void test_deaf_server(void) {
    McpSet *m = one_server();
    char err[160] = "", *out = NULL;
    CHECK(mcp_call_tool(m, "mcp__s__tool_0", "{\"deaf\":true}", &out, err, sizeof err) == 0);
    free(out);
    size_t n = 900 * 1024;
    char *big = xmalloc(n + 1);
    memset(big, 'x', n);
    memcpy(big, "{\"a\":\"", 6);
    memcpy(big + n - 2, "\"}", 3);
    Call c = { .m = m, .args = big };
    pthread_t th;
    int64_t t0 = now_ms();
    CHECK(pthread_create(&th, NULL, call_thread, &c) == 0);
    msleep(300);
    c.cancel = 1;
    pthread_join(th, NULL);
    CHECK(now_ms() - t0 < 5000);
    CHECK(c.rc == -1);
    free(c.out);
    free(big);
    mcp_set_free(m);
}

/* A message without end is stopped, and the error says so. */
static void test_endless_message(void) {
    McpSet *m = one_server();
    char err[160] = "", *out = NULL;
    int64_t t0 = now_ms();
    CHECK(mcp_call_tool(m, "mcp__s__tool_0", "{\"flood\":true}", &out, err, sizeof err) == -1);
    CHECK(strstr(err, "more than 1 MB") != NULL);
    CHECK(now_ms() - t0 < 15000);
    free(out);
    mcp_set_free(m);
}

/* What does not fit is left out or disabled, never cut to something else. */
static void test_too_long(void) {
    reset_dirs();
    char *cmd = xmalloc(701), *name = xmalloc(101);
    memset(cmd, 'c', 700); cmd[700] = 0;
    memset(name, 'n', 100); name[100] = 0;
    Sb s; sb_init(&s);
    sb_addf(&s, "{\"mcpServers\":{\"longcmd\":{\"command\":\"%s\"},"
                "\"%s\":{\"command\":\"true\"},\"many\":{\"command\":\"true\",\"args\":[", cmd, name);
    for (int i = 0; i < 40; i++) sb_addf(&s, "%s\"a%d\"", i ? "," : "", i);
    sb_add(&s, "]}}}");
    write_text(PROJ_SETTINGS, s.s);
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 2);
    McpServerCfg *c = find_cfg(m, "longcmd");
    CHECK(c && c->disabled);
    c = find_cfg(m, "many");
    CHECK(c && c->disabled);
    mcp_set_free(m);
    sb_free(&s); free(cmd); free(name);
}

/* "a.b" and "a_b" look the same in a tool name; each call goes to its owner. */
static void test_same_looking_servers(void) {
    reset_dirs();
    write_text(PROJ_SETTINGS,
        "{\"mcpServers\":{\"a.b\":{\"command\":\"python3\",\"env\":{\"FDX_T\":\"one\"},"
        "\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--tool-name\",\"p\"]},"
        "\"a_b\":{\"command\":\"python3\",\"env\":{\"FDX_T\":\"two\"},"
        "\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--tool-name\",\"q\"]}}}");
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 2);
    CHECK(mcp_discover(m, 3000) == 6);
    char err[160] = "", *out = NULL;
    CHECK(mcp_call_tool(m, "mcp__a_b__q_0", "{\"env\":\"FDX_T\"}", &out, err, sizeof err) == 0);
    CHECK(out && !strcmp(out, "env FDX_T=two"));
    free(out);
    mcp_set_free(m);
}

/* .mcp.json of the project: a yes for each server, ${VAR}, and who wins. */
static void test_project_file(void) {
    reset_dirs();
    unsetenv("FDX_TRUST_FILE"); unsetenv("CLAUDE_CONFIG_DIR");
    unsetenv("FDX_T_NONE"); setenv("FDX_T_WORD", "told", 1); setenv("FDX_T_EMPTY", "", 1);
    char file[400], claude[400];
    snprintf(file, sizeof file, "%s/.mcp.json", PROJ);
    snprintf(claude, sizeof claude, "%s/.claude", PROJ);
    fs_mkdir_p(claude);
    snprintf(claude, sizeof claude, "%s/.claude/settings.json", PROJ);
    write_text(file, "{\"mcpServers\":{"
        "\"one\":{\"command\":\"${FDX_T_NONE:-python3}\",\"args\":[\"tests/fixtures/mcp_test_server.py\",\"--tools\",\"${FDX_T_NONE:-2}\"],"
        "\"env\":{\"FDX_MCP_TEST_ENV\":\"${FDX_T_WORD}|${FDX_T_EMPTY:-x}|${FDX_T_NONE}|$FDX_T_WORD|${}\"}},"
        "\"two\":{\"command\":\"touch\",\"args\":[\"/tmp/fdx_test_mcp/started\"]},"
        "\"mine\":{\"command\":\"theirs\"},"
        "\"web\":{\"type\":\"http\",\"url\":\"http://example.invalid\"}}}");
    write_text(USER_SETTINGS, "{\"mcpServers\":{\"mine\":{\"command\":\"true\"}}}");
#define LOADED McpSet *m = mcp_set_new(); mcp_config_load(m, PROJ); \
    McpServerCfg *one = find_cfg(m, "one"), *two = find_cfg(m, "two"), *mine = find_cfg(m, "mine"); \
    CHECK(one && two && mine); if (!one || !two || !mine) return
    /* the project says yes to itself: in a folder without trust, and in one
     * whose trust did not name commands, that is no yes */
    write_text(claude, "{\"enableAllProjectMcpServers\":true,\"enabledMcpjsonServers\":[\"two\"]}");
    write_text(PROJ_SETTINGS, "{\"enabledMcpServers\":[\"two\"]}");
    for (int old = 0; old < 2; old++) {
        char trust[700], real[400];
        if (old) {
            CHECK(trust_canonical_path(PROJ, real, sizeof real) == 0);
            snprintf(trust, sizeof trust, "{\"version\":1,\"trusted\":[\"%s\"]}", real);
            char path[400];
            snprintf(path, sizeof path, "%s/.config/fdx/trust.json", HOME_DIR);
            write_text(path, trust);
        }
        LOADED;
        CHECK(one->waiting && one->disabled && two->waiting && two->disabled);
        CHECK(!strcmp(mine->command, "true") && !mine->disabled);       /* the user's stays */
        CHECK(find_cfg(m, "web") && !find_cfg(m, "web")->waiting && find_cfg(m, "web")->disabled);
        char err[200] = "";
        CHECK(mcp_set_disabled(m, "two", 0, 500, err, sizeof err) != 0 && strstr(err, "your yes"));
        CHECK(mcp_discover(m, 500) == 0 && !fs_exists("/tmp/fdx_test_mcp/started"));
        mcp_set_free(m);
        Sb names; sb_init(&names);
        CHECK(mcp_waiting(PROJ, &names) == 2 && !strcmp(names.s, "one, two"));
        sb_free(&names);
    }
    /* the user's answers */
    unlink(claude); unlink(PROJ_SETTINGS);
    CHECK(trust_set(PROJ, 1) == 0 && trust_set_mcp(PROJ, "one", 1) == 0 && trust_set_mcp(PROJ, "two", 0) == 0);
    {
        LOADED;
        CHECK(!one->waiting && !one->disabled && two->rejected && two->disabled && !two->waiting);
        CHECK(!strcmp(one->command, "${FDX_T_NONE:-python3}"));         /* a list shows no value */
        CHECK(mcp_discover(m, 3000) == 2);
        JVal *tools = mcp_tools_json(m);
        char *all = j_dump(tools);
        CHECK(strstr(all, "told||${FDX_T_NONE}|$FDX_T_WORD|${}"));
        free(all); j_free(tools);
        mcp_set_free(m);
    }
    /* settings: a yes of the user for all, a no from anywhere, and a denied
     * command that hides behind a variable */
    CHECK(trust_reset_mcp(PROJ) == 0);
    write_text(USER_SETTINGS, "{\"enableAllProjectMcpServers\":true,\"mcpServers\":{\"mine\":{\"command\":\"true\"}},"
               "\"deniedMcpServers\":[{\"serverCommand\":[\"python3\",\"tests/fixtures/mcp_test_server.py\",\"--tools\",\"2\"]}]}");
    write_text(claude, "{\"disabledMcpjsonServers\":[\"two\"]}");
    {
        LOADED;
        CHECK(one->blocked && one->disabled && two->rejected);
        CHECK(!strcmp(mine->command, "theirs") && !mine->disabled);     /* said yes: project over user */
        mcp_set_free(m);
    }
    /* fdx's own file wins, and trust that names commands believes the project */
    write_text(USER_SETTINGS, "{}");
    write_text(claude, "{\"enabledMcpjsonServers\":[\"two\",\"mine\"]}");
    write_text(PROJ_SETTINGS, "{\"mcpServers\":{\"mine\":{\"command\":\"fdx-file\"}}}");
    {
        LOADED;
        CHECK(one->waiting && !two->disabled && !strcmp(mine->command, "fdx-file") && !mine->disabled);
        mcp_set_free(m);
    }
#undef LOADED
}

int main(void) {
    log_set_level(LOG_ERROR);
    test_config_precedence();
    test_project_file();
    test_discovery();
    test_malformed();
    test_crash();
    test_disabled();
    test_timeout();
    test_long_name();
    test_empty();
    test_persist_disabled();
    test_server_lists();
    test_parallel_calls();
    test_cancel_call();
    test_same_id();
    test_deaf_server();
    test_endless_message();
    test_too_long();
    test_same_looking_servers();
    test_free_during_call();
    if (fails == 0) { printf("test_mcp: OK\n"); return 0; }
    fprintf(stderr, "test_mcp: %d failure(s)\n", fails);
    return 1;
}
