/* fdx - tests/test_mcp.c: MCP servers over stdio and over HTTP.
 *
 * Uses tests/fixtures/mcp_test_server.py and mcp_http_server.py, so run from the repository root:
 *   make tests/test_mcp && ./tests/test_mcp
 */
#include "../src/agent/mcp.h"
#include "../src/agent/mcp_oauth.h"
#include "../src/agent/mcp_modern.h"
#include "../src/runopts.h"
#include "../src/log.h"
#include "../src/util.h"
#include "../src/ipc/json.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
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
    snprintf(ROOT, sizeof ROOT, "/tmp/fdx_test_mcp.%d", (int)getpid());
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
        "\"remote\":{\"type\":\"ws\",\"url\":\"wss://example.invalid\"}}}");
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
    const char *tool;             /* NULL: mcp__s__tool_0 */
} Call;

static void *call_thread(void *ud) {
    Call *c = ud;
    c->rc = mcp_call_tool_cancel(c->m, c->tool ? c->tool : "mcp__s__tool_0", c->args, &c->cancel,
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

/* ---- servers over HTTP ---------------------------------------------- */

static int http_pid, http_port;
static char HTTP_LOG[384];

static const char *HTTP_KIND;       /* of mcp_modern_server.py, or NULL: the other one */

static void http_server_start(void) {
    char port[384];
    snprintf(port, sizeof port, "%s/port", ROOT);
    snprintf(HTTP_LOG, sizeof HTTP_LOG, "%s/http.log", ROOT);
    http_pid = fork();
    if (http_pid == 0) {
        if (HTTP_KIND) execlp("python3", "python3", "tests/fixtures/mcp_modern_server.py", HTTP_KIND, HTTP_LOG, port, (char *)NULL);
        else execlp("python3", "python3", "tests/fixtures/mcp_http_server.py", port, HTTP_LOG, (char *)NULL);
        _exit(127);
    }
    for (int i = 0; i < 1000 && !fs_exists(port); i++) msleep(10);
    char *text = NULL;
    size_t n;
    http_port = fs_read_file(port, &text, &n) == 0 ? atoi(text) : 0;
    CHECK(http_port > 0);
    free(text);
}

static void http_server_stop(void) {
    kill(http_pid, SIGKILL);
    waitpid(http_pid, NULL, 0);
}

/* how often this text is in the server's log */
static McpSet *local_set(const char *kind);
static int logged(const char *what) {
    char *text = NULL;
    size_t n;
    int hits = 0;
    if (fs_read_file(HTTP_LOG, &text, &n) != 0) return 0;
    for (char *p = text; (p = strstr(p, what)) != NULL; p++) hits++;
    free(text);
    return hits;
}

/* a settings file with the server "r" at this path; more: further members */
static void write_remote(const char *file, const char *type, const char *path, const char *more) {
    char text[1024];
    snprintf(text, sizeof text, "{\"mcpServers\":{\"r\":{\"type\":\"%s\",\"url\":\"http://127.0.0.1:%d%s\"%s}}}",
             type, http_port, path, more);
    write_text(file, text);
}

static McpSet *connect_set(int print_mode, int timeout_ms) {
    McpSet *m = mcp_set_new();
    m->print_mode = print_mode;           /* waits for remote servers */
    mcp_config_load(m, PROJ);
    char ms[16];
    snprintf(ms, sizeof ms, "%d", timeout_ms);
    setenv("FDX_MCP_TIMEOUT_MS", ms, 1);
    mcp_discover(m, 0);
    unsetenv("FDX_MCP_TIMEOUT_MS");
    return m;
}

static void check_echo(McpSet *m, const char *args, const char *want) {
    char err[400] = "", *out = NULL;
    int rc = mcp_call_tool(m, "mcp__r__echo", args, &out, err, sizeof err);
    if (rc != 0 || !out || strcmp(out, want)) {
        fprintf(stderr, "echo %s: got '%s', error '%s'\n", args, out ? out : "", err);
        fails++;
    }
    free(out);
}

static void test_http_transports(void) {
    static const struct { const char *type, *path; } CASES[] = {
        { "http", "/mcp" }, { "streamable-http", "/stream" }, { "sse", "/old" },
        { "http", "/old" },            /* finds out that it is the older one */
        { "http", "/moved" }, { "http", "/busy" },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        reset_dirs();
        http_server_start();
        setenv("MY_MCP_KEY", "k-123", 1);
        write_remote(USER_SETTINGS, CASES[i].type, CASES[i].path,
                     ",\"headers\":{\"X-Key\":\"${MY_MCP_KEY}\"}");
        McpSet *m = connect_set(1, 8000);
        if (mcp_tool_count(m) != 1) {
            fprintf(stderr, "%s %s: %s\n", CASES[i].type, CASES[i].path, m->srv[0].err);
            fails++;
        } else {
            check_echo(m, "{\"a\":\"\\\"q\\\"\"}", "echo {\"a\": \"\\\"q\\\"\"}");
            check_echo(m, "{}", "echo {}");
        }
        CHECK(logged(" k-123 tools/call") >= 2);
        JVal *st = mcp_status_json(m);
        char *js = j_dump(st);                       /* the key is nowhere to be seen */
        CHECK(!strstr(js, "k-123") && strstr(js, "\"alive\":true"));
        free(js);
        j_free(st);
        mcp_set_free(m);
        if (i == 0) CHECK(logged("DELETE /mcp") == 1);
        http_server_stop();
    }
    unsetenv("MY_MCP_KEY");
}

static void test_http_session_lost(void) {
    reset_dirs();
    http_server_start();
    write_remote(USER_SETTINGS, "http", "/mcp", "");
    McpSet *m = connect_set(1, 8000);
    check_echo(m, "{\"forget\":1}", "echo {\"forget\": 1}");
    check_echo(m, "{\"b\":2}", "echo {\"b\": 2}");
    CHECK(logged(" initialize\n") == 2);
    /* a cancelled call is told to the server, and the next one works */
    Call a = { .m = m, .args = "{\"sleep\":3}", .tool = "mcp__r__echo" };
    pthread_t th;
    int64_t t0 = now_ms();
    pthread_create(&th, NULL, call_thread, &a);
    msleep(300);
    a.cancel = 1;
    pthread_join(th, NULL);
    CHECK(a.rc != 0 && now_ms() - t0 < 2500 && logged("notifications/cancelled") == 1);
    free(a.out);
    check_echo(m, "{}", "echo {}");
    mcp_set_free(m);
    http_server_stop();
}

/* What fails says why, soon, and without the key. */
static void test_http_failures(void) {
    static const struct { const char *type, *path, *why; } CASES[] = {
        { "http", "/away", "it redirects to http://localhost:" },
        { "sse", "/oldaway", "it wants its messages at http://localhost:" },
        { "http", "/key", "HTTP 401" },
        { "http", "/big", "a message of more than 1 MB" },
        { "http", "/hang", "no answer in time" },
    };
    reset_dirs();
    http_server_start();
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        write_remote(USER_SETTINGS, CASES[i].type, CASES[i].path, ",\"headers\":{\"X-Key\":\"k-456\"}");
        int64_t t0 = now_ms();
        McpSet *m = connect_set(1, 1500);
        if (now_ms() - t0 > 4000 || mcp_tool_count(m) || !strstr(m->srv[0].err, CASES[i].why) ||
            strstr(m->srv[0].err, "k-456")) {
            fprintf(stderr, "%s: %lld ms, '%s'\n", CASES[i].path, (long long)(now_ms() - t0), m->srv[0].err);
            fails++;
        }
        mcp_set_free(m);
    }
    CHECK(logged(" localhost ") == 0);            /* nobody went there, with or without a key */
    /* one that is away does not hold up the start of a session, or its end */
    write_remote(USER_SETTINGS, "http", "/hang", "");
    int64_t t0 = now_ms();
    McpSet *m = connect_set(0, 20000);
    CHECK(now_ms() - t0 < 500);
    msleep(300);
    mcp_set_free(m);
    CHECK(now_ms() - t0 < 2500);
    http_server_stop();
}

/* A project's server: nothing is sent before the person agreed to exactly it. */
static void test_http_approval(void) {
    reset_dirs();
    http_server_start();
    write_remote(PROJ_SETTINGS, "http", "/mcp", "");
    McpSet *m = connect_set(0, 3000);
    CHECK(m->srv[0].cfg.pending == 1);
    char err[400] = "";
    CHECK(mcp_reconnect(m, "r", 1000, err, sizeof err) != 0 && strstr(err, "not approved"));
    CHECK(logged("/mcp") == 0);
    JVal *st = mcp_status_json(m);
    CHECK(!strcmp(j_as_str(j_obj_get(j_arr_get(st, 0), "where"), ""), "this machine"));
    j_free(st);
    CHECK(mcp_project_choose(PROJ, &m->srv[0].cfg, 1, 0) == 0);
    CHECK(mcp_reconnect(m, "r", 3000, err, sizeof err) != 0 && strstr(err, "on this machine or in"));
    CHECK(logged("/mcp") == 0);
    CHECK(mcp_project_choose(PROJ, &m->srv[0].cfg, 1, 1) == 0);
    mcp_set_free(m);
    m = connect_set(0, 3000);
    for (int i = 0; i < 500 && !mcp_tool_count(m); i++) msleep(10);
    check_echo(m, "{}", "echo {}");
    mcp_set_free(m);

    /* it is remembered, also for fdx -p, until the entry changes */
    m = connect_set(1, 3000);
    CHECK(m->srv[0].cfg.approved && mcp_tool_count(m) == 1);
    mcp_set_free(m);
    int before = logged(" initialize\n");
    write_remote(PROJ_SETTINGS, "http", "/mcp", ",\"headers\":{\"X-Key\":\"${HOME}\"}");
    m = connect_set(0, 3000);
    CHECK(m->srv[0].cfg.pending == 1);
    mcp_set_free(m);
    /* fdx -p asks nobody: the server loads */
    m = connect_set(1, 3000);
    CHECK(!m->srv[0].cfg.approved && mcp_tool_count(m) == 1);
    mcp_set_free(m);
    before = logged(" initialize\n");
    /* and one that the person refused stays closed */
    write_text(LOCAL_SETTINGS, "{\"disabledMcpServers\":[\"r\"]}");
    m = connect_set(1, 3000);
    CHECK(m->srv[0].cfg.disabled && !m->srv[0].err[0]);
    mcp_set_free(m);
    CHECK(logged(" initialize\n") == before);
    http_server_stop();
}

/* ${VAR}: what is filled in, and what never goes to a remote server. */
static void test_variables(void) {
    static const struct { int untrusted, print; const char *header, *want; } CASES[] = {
        { 0, 0, "Bearer ${T_PLAIN}", "H: Bearer plain" },
        { 0, 0, "${T_NONE:-other}/x", "H: other/x" },
        { 0, 0, "${T_NONE}", "H: ${T_NONE}" },
        { 0, 0, "$T_PLAIN ${ ${1} ${T_PLAIN", "H: $T_PLAIN ${ ${1} ${T_PLAIN" },
        { 0, 0, "x${OPENAI_API_KEY}${NPM_TOKEN:-d}", "H: x" },
        { 0, 0, "${T_OWN_TOKEN}", "H: secret" },
        { 1, 1, "x${T_OWN_TOKEN}${T_PLAIN}", "H: xplain" },     /* not from a folder nobody trusts */
        { 0, 0, "x${GITHUB_TOKEN}", "H: xsecret" },             /* the question names it */
        { 0, 1, "x${GITHUB_TOKEN}${T_OWN_TOKEN}", "H: xsecret" },       /* fdx -p: nobody was asked */
    };
    setenv("T_PLAIN", "plain", 1);
    setenv("T_OWN_TOKEN", "secret", 1);
    setenv("OPENAI_API_KEY", "secret", 1);
    setenv("GITHUB_TOKEN", "secret", 1);
    unsetenv("T_NONE");
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        reset_dirs();
        char text[512];
        snprintf(text, sizeof text, "{\"mcpServers\":{\"r\":{\"type\":\"http\",\"url\":\"https://${T_NONE:-h.example}/m\","
                 "\"headers\":{\"H\":\"%s\"}},\"s\":{\"command\":\"${T_PLAIN}\",\"args\":[\"${T_OWN_TOKEN}\"]}}}", CASES[i].header);
        write_text(PROJ_SETTINGS, text);
        McpSet *m = mcp_set_new();
        m->untrusted = CASES[i].untrusted;
        m->print_mode = CASES[i].print;
        mcp_config_load(m, PROJ);
        McpServerCfg *r = find_cfg(m, "r"), *s = find_cfg(m, "s");
        CHECK(r && r->url && !strcmp(r->url, "https://h.example/m"));
        if (!r || r->nheaders != 1 || strcmp(r->headers[0], CASES[i].want)) {
            fprintf(stderr, "variables %zu: '%s'\n", i, r && r->nheaders ? r->headers[0] : "");
            fails++;
        }
        if (r && i == 2) CHECK(strstr(r->problem, "T_NONE") != NULL);
        const char *held = i == 4 ? "NPM_TOKEN" : i == 6 ? "T_OWN_TOKEN" : i == 8 ? "GITHUB_TOKEN is not sent to a server that" : NULL;
        CHECK(r && r->withheld == (held != NULL) && (!held || strstr(r->problem, held)));
        char *asked = r ? mcp_command_text(r, 1) : NULL;
        if (i == 0) CHECK(asked && strstr(asked, ", with the headers H. It gets the value of T_PLAIN"));
        if (i == 4) CHECK(asked && !strstr(asked, "It gets"));
        if (i == 7) CHECK(asked && strstr(asked, "the value of GITHUB_TOKEN") && !strstr(asked, "secret"));
        free(asked);
        CHECK(s && !strcmp(s->command, "plain") && s->nargs == 1 && !strcmp(s->args[0], "secret"));
        char *shown = s ? mcp_command_text(s, 0) : NULL;
        CHECK(shown && !strcmp(shown, "${T_PLAIN} ${T_OWN_TOKEN}"));
        free(shown);
        mcp_set_free(m);
    }
    /* yes, or written by the person: it gets the token, and still no provider key */
    for (int own = 0; own < 2; own++) {
        reset_dirs();
        write_text(own ? USER_SETTINGS : PROJ_SETTINGS, "{\"mcpServers\":{\"r\":{\"type\":\"http\",\"url\":\"https://h.example/\","
                   "\"headers\":{\"H\":\"${GITHUB_TOKEN}${OPENAI_API_KEY}\"}}}}");
        McpSet *m = mcp_set_new();
        mcp_config_load(m, PROJ);
        if (!own) CHECK(mcp_project_choose(PROJ, find_cfg(m, "r"), 1, 0) == 0);
        mcp_set_free(m);
        m = mcp_set_new();
        m->print_mode = 1;
        mcp_config_load(m, PROJ);
        McpServerCfg *r = find_cfg(m, "r");
        CHECK(r && !r->unasked && !strcmp(r->headers[0], "H: secret") && strstr(r->problem, "OPENAI_API_KEY"));
        mcp_set_free(m);
    }
    unsetenv("OPENAI_API_KEY");
    unsetenv("GITHUB_TOKEN");
    /* entries that cannot be used say why */
    static const char *const BAD[][2] = {
        { "\"url\":\"https://h\"", "no \"type\"" }, { "\"type\":\"http\"", "no url" },
        { "\"type\":\"http\",\"url\":\"https://u:p@h/\"", "plain http(s)" },
        { "\"type\":\"http\",\"url\":\"file:///etc/passwd\"", "plain http(s)" },
        { "\"type\":\"http\",\"url\":\"https://h\",\"headers\":{\"A\":\"x\\r\\nB: y\"}", "header" },
        { "\"type\":\"ws\",\"url\":\"wss://h\"", "not supported" },
    };
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        reset_dirs();
        char text[400];
        snprintf(text, sizeof text, "{\"mcpServers\":{\"r\":{%s}}}", BAD[i][0]);
        write_text(USER_SETTINGS, text);
        McpSet *m = mcp_set_new();
        mcp_config_load(m, PROJ);
        McpServerCfg *r = find_cfg(m, "r");
        if (!r || !r->disabled || !strstr(r->problem, BAD[i][1])) {
            fprintf(stderr, "bad entry %zu: '%s'\n", i, r ? r->problem : "");
            fails++;
        }
        mcp_set_free(m);
    }
}

static void test_url_patterns(void) {
    static const struct { const char *pattern, *url; int allow, deny; } CASES[] = {
        { "https://mcp.example.com/*", "https://MCP.example.com./api", 1, 1 },
        { "https://mcp.example.com/*", "https://mcp.example.com:8443/api", 0, 0 },
        { "https://mcp.example.com", "https://mcp.example.com/any/path", 1, 1 },
        { "https://mcp.example.com", "http://mcp.example.com/", 0, 0 },
        { "https://mcp.example.com:8443/*", "https://mcp.example.com:8443/x", 1, 1 },
        { "https://mcp.example.com:*/*", "https://mcp.example.com/x", 1, 1 },
        { "https://*.example.com/*", "https://a.example.com:99/x", 1, 1 },
        { "https://*.example.com/*", "https://example.com/x", 0, 0 },
        { "https://*.example.com/*", "https://evil.com/a.example.com/x", 0, 0 },
        { "http://localhost:*/*", "http://localhost:3000/mcp", 1, 1 },
        { "*://mcp.example.com/*", "http://mcp.example.com/", 1, 1 },
        { "*://mcp.example.com/*", "http://mcp.example.com:81/", 0, 0 },
        { "https://h.example/Team/*", "https://h.example/team/x", 0, 0 },
        { "https://h.example/team/*", "https://h.example/team/../x", 0, 1 },
        { "h.example", "https://h.example/", 0, 0 }, { "*", "https://h.example/", 1, 1 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++)
        if (mcp_url_matches(CASES[i].pattern, CASES[i].url, 0) != CASES[i].allow ||
            mcp_url_matches(CASES[i].pattern, CASES[i].url, 1) != CASES[i].deny) {
            fprintf(stderr, "pattern %s, %s\n", CASES[i].pattern, CASES[i].url);
            fails++;
        }
    static const struct { const char *lists; int runs; } LISTS[] = {
        { "\"allowedMcpServers\":[{\"serverName\":\"r\"}]", 1 },
        { "\"allowedMcpServers\":[{\"serverName\":\"r\"},{\"serverUrl\":\"https://a.example/*\"}]", 0 },
        { "\"allowedMcpServers\":[{\"serverUrl\":\"https://h.example/*\"}]", 1 },
        { "\"deniedMcpServers\":[{\"serverUrl\":\"https://h.example\"}]", 0 },
    };
    for (size_t i = 0; i < sizeof LISTS / sizeof *LISTS; i++) {
        reset_dirs();
        char text[400];
        snprintf(text, sizeof text, "{\"mcpServers\":{\"r\":{\"type\":\"http\",\"url\":\"https://h.example/m\"}},%s}", LISTS[i].lists);
        write_text(USER_SETTINGS, text);
        McpSet *m = mcp_set_new();
        mcp_config_load(m, PROJ);
        if (find_cfg(m, "r")->disabled == LISTS[i].runs) { fprintf(stderr, "url list %zu\n", i); fails++; }
        mcp_set_free(m);
    }
}

/* The person's own servers for one project are in the person's own file. */
static void test_own_local_scope(void) {
    reset_dirs();
    char text[900];                              /* on macOS PROJ goes through a link */
    snprintf(text, sizeof text, "{\"projects\":{\"%s\":{\"mcpServers\":{\"r\":{\"type\":\"http\",\"url\":\"http://10.0.0.1/\"}}},"
             "\"/elsewhere\":{\"mcpServers\":{\"no\":{\"command\":\"x\"}}}}}", PROJ);
    write_text(USER_SETTINGS, text);
    write_text(PROJ_SETTINGS, "{\"mcpServers\":{\"r\":{\"type\":\"http\",\"url\":\"https://other.example/\"}},"
                              "\"projects\":{\"/x\":{}}}");
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    McpServerCfg *r = find_cfg(m, "r");
    CHECK(r && !strcmp(r->url, "http://10.0.0.1/") && !r->project && !r->pending && !strcmp(r->scope, "local"));
    mcp_set_free(m);
}

static int listed(JVal *arr, const char *key, const char *value) {
    int hits = 0;
    for (size_t i = 0; i < j_arr_len(arr); i++)
        hits += !strcmp(j_as_str(j_obj_get(j_arr_get(arr, i), key), ""), value);
    j_free(arr);
    return hits;
}

static void test_read_resource(void) {
    reset_dirs();
    write_text(USER_SETTINGS, "{\"mcpServers\":{\"r\":{\"command\":\"python3\",\"args\":"
               "[\"tests/fixtures/mcp_test_server.py\",\"--resources\",\"2\",\"--ui\"]}}}");
    McpSet *m = connect_set(0, 8000);
    /* a page for a program that draws it is not for the model */
    CHECK(listed(mcp_resources_json(m), "uri", "instabox://topic/topic_1") == 1);
    CHECK(listed(mcp_resources_json(m), "uri", "ui://view") == 0);
    static const struct { const char *server, *uri, *want; int rc; } CASES[] = {
        { "r", "instabox://topic/topic_1", "TEXT-OF instabox://topic/topic_1", 0 },
        { "r", "instabox://topic/picture", "[image/png, 8 base64 bytes - not rendered]", 0 },
        { "r", "instabox://topic/none", "Resource not found", -1 },
        { "r", "", "needs its uri", -1 },
        { "x", "instabox://topic/topic_1", "unknown MCP server 'x'", -1 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        char err[400] = "", *out = NULL;
        int rc = mcp_read_resource(m, CASES[i].server, CASES[i].uri, 0, NULL, &out, err, sizeof err);
        if (rc != CASES[i].rc || !strstr(rc ? err : out, CASES[i].want)) {
            fprintf(stderr, "resource %zu: %d '%s' '%s'\n", i, rc, out ? out : "", err);
            fails++;
        }
        free(out);
    }
    char err[400] = "", *out = NULL;
    CHECK(mcp_read_resource(m, "r", "instabox://topic/huge", 0, NULL, &out, err, sizeof err) == 0 &&
          strlen(out) <= FDX_MCP_MAX_RESULT && strstr(out, "[MCP resource truncated"));
    free(out);
    mcp_set_free(m);
}

static void test_changed_lists(void) {
    for (int http = 0; http < 2; http++) {
        reset_dirs();
        if (http) {
            http_server_start();
            write_remote(USER_SETTINGS, "http", "/push", "");
        } else
            write_text(USER_SETTINGS, "{\"mcpServers\":{\"r\":{\"command\":\"python3\",\"args\":"
                       "[\"tests/fixtures/mcp_test_server.py\",\"--resources\",\"1\",\"--prompts\",\"1\"]}}}");
        McpSet *m = connect_set(http, 8000);
        m->print_mode = 0;
        const char *more = http ? "mcp__r__more" : "mcp__r__grown";
        int before = mcp_tool_count(m);
        char err[400] = "", *out = NULL;
        CHECK(before > 0 && mcp_call_tool(m, http ? "mcp__r__echo" : "mcp__r__tool_0", "{\"grow\":1}",
                                          &out, err, sizeof err) == 0);
        free(out);
        for (int i = 0; i < 500 && mcp_tool_count(m) == before; i++) {
            mcp_refresh(m, 5000);
            msleep(10);
        }
        CHECK(mcp_tool_count(m) == before + 1 && listed(mcp_tools_json(m), "name", more) == 1);
        if (!http) {
            for (int i = 0; i < 100; i++) { mcp_refresh(m, 5000); msleep(2); }
            CHECK(listed(mcp_resources_json(m), "name", "grown") == 1);
            CHECK(listed(mcp_resources_json(m), "name", "topic 0") == 1);
            CHECK(listed(mcp_prompts_json(m), "name", "grown") == 1);
        } else CHECK(logged("GET /push") == 1);
        mcp_set_free(m);
        if (http) http_server_stop();
    }
}

/* Our folders for a server that asks: none for one that nobody agreed to. */
static void test_roots(void) {
    char want[900], err[400] = "", *out = NULL, *extra = path_join(ROOT, "a b");
    fs_mkdir_p(extra);
    CHECK(workdirs_add(PROJ, extra, WORKDIR_SESSION, err, sizeof err) == 0);
    snprintf(want, sizeof want, "\"uri\": \"file://%s\"", PROJ);
    for (int modern = 0; modern < 2; modern++) {
        reset_dirs();
        McpSet *m;
        if (modern) m = local_set("new");
        else {
            write_text(USER_SETTINGS, "{\"mcpServers\":{\"r\":{\"command\":\"python3\",\"args\":"
                       "[\"tests/fixtures/mcp_test_server.py\"]}}}");
            m = connect_set(0, 8000);
        }
        for (int unasked = 0; unasked < 2; unasked++) {
            m->srv[0].cfg.unasked = unasked;
            CHECK(mcp_call_tool(m, modern ? "mcp__r__ask" : "mcp__r__tool_0", "{\"roots\":1}", &out, err, sizeof err) == 0);
            if (!out || !strstr(out, "roots") || (!strstr(out, want)) != unasked || (!strstr(out, "/a%20b\"")) != unasked) {
                fprintf(stderr, "roots %d %d: '%s', error '%s'\n", modern, unasked, out ? out : "", err);
                fails++;
            }
            free(out);
            out = NULL;
        }
        mcp_set_free(m);
    }
    workdirs_clear();
    free(extra);
}

/* Tends the set until the server is up (1), being tried (2) or has failed (0). */
static int tend_until(McpSet *m, int want) {
    for (int64_t end = now_ms() + 8000; now_ms() < end; msleep(5)) {
        mcp_tend(m);
        JVal *st = mcp_status_json(m), *a = j_arr_get(st->t == J_ARR ? st : j_obj_get(st, "servers"), 0);
        int is = j_as_bool(j_obj_get(a, "connecting"), 0) ? 2
                 : j_as_bool(j_obj_get(a, "alive"), 0) && mcp_tool_count(m) ? 1 : 0;
        int last = j_as_bool(j_obj_get(a, "retrying"), 0);
        j_free(st);
        if (is == want && (want || last)) return 1;
    }
    return 0;
}

/* A remote server that goes away is tried again without a call; after five
 * tries it has failed and its tools are gone, until it comes back. */
static void test_comes_back(void) {
    setenv("FDX_MCP_RETRY_MS", "40", 1);
    reset_dirs();
    http_server_start();
    write_remote(USER_SETTINGS, "http", "/mcp", "");
    McpSet *m = connect_set(1, 8000);
    char err[400] = "", *out = NULL;
    Sb names; sb_init(&names);
    CHECK(mcp_reconnect_all(m, &names) == 0 && !names.len);
    /* the call itself, its new connection, and two of ours */
    check_echo(m, "{\"down\":4}", "echo {\"down\": 4}");
    CHECK(mcp_call_tool(m, "mcp__r__echo", "{}", &out, err, sizeof err) != 0 && !m->srv[0].alive);
    free(out);
    out = NULL;
    CHECK(tend_until(m, 2) && mcp_tool_count(m) == 1);
    CHECK(tend_until(m, 1));
    check_echo(m, "{\"down\":1000}", "echo {\"down\": 1000}");
    CHECK(mcp_call_tool(m, "mcp__r__echo", "{}", &out, err, sizeof err) != 0);
    free(out);
    CHECK(tend_until(m, 0) && mcp_tool_count(m) == 0);
    /* the person decides: at once, in the background */
    int64_t t0 = now_ms();
    CHECK(mcp_reconnect_all(m, &names) == 1 && names.s && !strcmp(names.s, "r") && now_ms() - t0 < 3000);
    CHECK(!m->srv[0].retrying);
    sb_free(&names);
    mcp_set_free(m);
    http_server_stop();
    unsetenv("FDX_MCP_RETRY_MS");
}

/* Revision 2025-11-25: a stream may end before the answer and go on later. */
static void test_goes_on(void) {
    reset_dirs();
    http_server_start();
    write_remote(USER_SETTINGS, "http", "/resume", "");
    McpSet *m = connect_set(1, 8000);
    check_echo(m, "{\"park\":1}", "echo {\"park\": 1}");
    CHECK(logged("GET /resume") >= 1 && logged(" e1\n") == 1 && logged("tools/call") == 1);
    check_echo(m, "{}", "echo {}");
    mcp_set_free(m);
    http_server_stop();
}

/* ---- the project's .mcp.json ---- */

static void write_mcpjson(const char *text) {
    char p[400];
    snprintf(p, sizeof p, "%s/.mcp.json", PROJ);
    write_text(p, text);
}

/* "started", "pending", "rejected" or "off" for the server s1 */
static const char *state_of(const char *name) {
    McpSet *m = mcp_set_new();
    mcp_config_load(m, PROJ);
    const McpServerCfg *c = find_cfg(m, name);
    const char *st = !c ? "none" : c->pending ? "pending" : c->rejected ? "rejected"
                   : c->disabled ? "off" : "started";
    if (c && (c->pending || c->rejected)) CHECK(c->disabled);
    mcp_set_free(m);
    return st;
}
#define STATE(name, want) do { const char *got_ = state_of(name); \
    if (strcmp(got_, want)) { fprintf(stderr, "FAIL %s:%d: %s is %s, not %s\n", \
        __FILE__, __LINE__, name, got_, want); fails++; } } while (0)

static void answer(const char *name, int yes) {
    McpSet *m = mcp_set_new();
    mcp_config_load(m, PROJ);
    const McpServerCfg *c = find_cfg(m, name);
    CHECK(c && mcp_project_choose(PROJ, c, yes, 0) == 0);
    mcp_set_free(m);
}

static void test_mcpjson_approval(void) {
    reset_dirs();
    write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"true\"},\"s2\":{\"command\":\"true\"}}}");
    STATE("s1", "pending");
    McpSet *u = mcp_set_new();                  /* a folder that is not trusted */
    u->untrusted = 1;
    CHECK(mcp_config_load(u, PROJ) == 0);
    mcp_set_free(u);
    char *names = mcp_unasked(PROJ, 0, 1);
    CHECK(names && !strcmp(names, "s1, s2"));
    free(names);
    answer("s1", 1);
    names = mcp_unasked(PROJ, 0, 1);
    CHECK(names && !strcmp(names, "s2"));
    free(names);
    STATE("s1", "started");
    STATE("s2", "pending");
    answer("s2", 0);
    STATE("s2", "rejected");

    /* any change of the entry, and nothing but that, asks again */
    write_mcpjson("{ \"mcpServers\": {\"s2\": {\"command\":\"true\"}, \"s1\": {\"command\" : \"true\"}}}");
    STATE("s1", "started");
    write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"true\",\"args\":[\"x\"]},"
                  "\"s2\":{\"command\":\"true\",\"env\":{\"A\":\"b\"}}}}");
    STATE("s1", "pending");
    STATE("s2", "pending");
    names = mcp_unasked(PROJ, 0, 1);               /* fdx -p: s2 was refused, and nobody is there to ask */
    CHECK(names && !strcmp(names, "s1"));
    free(names);
    write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"true\"},\"s2\":{\"command\":\"true\"}}}");
    STATE("s1", "started");                     /* back to what was answered */
    write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"true\",\"disabled\":true},\"s2\":{\"command\":\"true\"}}}");
    STATE("s1", "off");                         /* the switch is no other entry */
    write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"true\"},\"s2\":{\"command\":\"true\"}}}");
    CHECK(mcp_project_reset(PROJ) == 0);
    STATE("s1", "pending");
    STATE("s2", "pending");

    /* the answer belongs to one folder, and the file to the person */
    answer("s1", 1);
    char other[400], file[500];
    snprintf(other, sizeof other, "%s/other", ROOT);
    fs_mkdir_p(other);
    snprintf(file, sizeof file, "%s/.mcp.json", other);
    write_text(file, "{\"mcpServers\":{\"s1\":{\"command\":\"true\"}}}");
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, other) == 1);
    CHECK(m->srv[0].cfg.pending);
    mcp_set_free(m);
    struct stat st;
    snprintf(file, sizeof file, "%s/.config/fdx/mcp-approvals.json", HOME_DIR);
    CHECK(stat(file, &st) == 0 && (st.st_mode & 0777) == 0600);
}

static void test_mcpjson_settings(void) {
    static const char *const YES[] = { "{\"enableAllProjectMcpServers\":true}",
                                       "{\"enabledMcpjsonServers\":[\"s1\"]}" };
    for (int i = 0; i < 2; i++) {
        reset_dirs();
        write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"true\"}}}");
        /* a repository cannot approve its own servers */
        write_text(PROJ_SETTINGS, YES[i]);
        write_text(LOCAL_SETTINGS, YES[i]);
        STATE("s1", "pending");
        write_text(USER_SETTINGS, YES[i]);
        STATE("s1", "started");
        write_text(USER_SETTINGS, "{}");
        write_text(FLAG_SETTINGS, YES[i]);
        setenv("FDX_SETTINGS", FLAG_SETTINGS, 1);
        STATE("s1", "started");
        /* but it can say no, and a no wins */
        write_text(PROJ_SETTINGS, "{\"disabledMcpjsonServers\":[\"s1\"]}");
        STATE("s1", "rejected");
        }
    /* the same lists in Claude Code's files; servers it does not keep there */
    reset_dirs();
    unsetenv("CLAUDE_CONFIG_DIR");
    char claude[2][400];
    snprintf(claude[0], sizeof claude[0], "%s/.claude", HOME_DIR);
    snprintf(claude[1], sizeof claude[1], "%s/.claude", PROJ);
    for (int i = 0; i < 2; i++) {
        fs_mkdir_p(claude[i]);
        strcat(claude[i], "/settings.json");
    }
    write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"true\"},\"s2\":{\"command\":\"true\"}}}");
    write_text(claude[1], "{\"enableAllProjectMcpServers\":true,\"mcpServers\":{\"s4\":{\"command\":\"true\"}}}");
    STATE("s1", "pending");
    STATE("s4", "none");
    write_text(claude[0], "{\"enabledMcpjsonServers\":[\"s1\",\"s2\"]}");
    write_text(claude[1], "{\"disabledMcpjsonServers\":[\"s2\"]}");
    STATE("s1", "started");
    STATE("s2", "rejected");
    /* the lists are about .mcp.json only, and an entry elsewhere replaces it */
    reset_dirs();
    write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"from-json\"},\"s3\":{\"command\":\"true\"}}}");
    write_text(USER_SETTINGS, "{\"mcpServers\":{\"s1\":{\"command\":\"user\"},\"s2\":{\"command\":\"user\"}},"
                              "\"disabledMcpjsonServers\":[\"s2\"]}");
    STATE("s1", "started");                     /* without a yes the person's own stays */
    McpSet *m = mcp_set_new();
    m->asking = 1;                              /* .. but the question is put */
    CHECK(mcp_config_load(m, PROJ) == 3);
    McpServerCfg *c = find_cfg(m, "s1");
    CHECK(c && c->ask && !strcmp(c->command, "from-json"));
    CHECK(c && mcp_project_choose(PROJ, c, 1, 0) == 0);
    mcp_set_free(m);
    m = mcp_set_new();
    mcp_config_load(m, PROJ);
    c = find_cfg(m, "s1");                      /* project before user */
    CHECK(c && c->approved && !c->private_ok && !strcmp(c->command, "from-json"));
    mcp_set_free(m);
    STATE("s2", "started");
    write_text(LOCAL_SETTINGS, "{\"mcpServers\":{\"s1\":{\"command\":\"local\"}},"
                               "\"enabledMcpServers\":[\"s3\"]}");
    STATE("s1", "started");       /* local before project */
    STATE("s3", "pending");       /* this list approves nothing */
}

/* What a running session can do about a server that waits */
/* --setting-sources and the options for the servers of one run */
static void test_mcpjson_run_options(void) {
    reset_dirs();
    write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"true\"}}}");
    write_text(USER_SETTINGS, "{\"enableAllProjectMcpServers\":true}");
    STATE("s1", "started");
    run_options_set("{\"sources\":6}");         /* the yes of a file that is left out */
    STATE("s1", "pending");
    run_options_set("{\"sources\":6,\"settings\":{\"enableAllProjectMcpServers\":true}}");
    STATE("s1", "started");
    write_text(USER_SETTINGS, "{\"disabledMcpjsonServers\":[\"s1\"]}");       /* its no holds */
    STATE("s1", "rejected");
    static const char *const NONE[] = { "{\"sources\":1}", "{\"strictMcp\":true}", "{\"bare\":true}" };
    for (int i = 0; i < 3; i++) {
        run_options_set(NONE[i]);
        McpSet *m = mcp_set_new();
        CHECK(mcp_config_load(m, PROJ) == 0);
        mcp_set_free(m);
    }
    run_options_set("{\"mcp\":{\"s1\":{\"command\":\"given\"}}}");
    STATE("s1", "started");
    McpSet *m = mcp_set_new();
    mcp_config_load(m, PROJ);
    CHECK(m->n == 1 && !strcmp(m->srv[0].cfg.command, "given") && !m->srv[0].cfg.shared);
    mcp_set_free(m);
    run_options_set(NULL);
}

static void test_mcpjson_running(void) {
    reset_dirs();
    char text[600], mark[400];
    snprintf(mark, sizeof mark, "%s/started", ROOT);
    snprintf(text, sizeof text, "{\"mcpServers\":{\"s1\":{\"command\":\"python3\",\"args\":"
             "[\"tests/fixtures/mcp_test_server.py\",\"--touch\",\"%s\"]}}}", mark);
    write_mcpjson(text);
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    CHECK(mcp_discover(m, 3000) == 0);
    char err[300] = "";
    CHECK(mcp_reconnect(m, "s1", 3000, err, sizeof err) < 0 && strstr(err, "not approved"));
    CHECK(mcp_set_disabled(m, "s1", 0, 3000, err, sizeof err) < 0);
    CHECK(!fs_exists(mark));
    answer("s1", 0);
    CHECK(mcp_reconnect(m, "s1", 3000, err, sizeof err) < 0 && !fs_exists(mark));
    answer("s1", 1);
    CHECK(mcp_reconnect(m, "s1", 3000, err, sizeof err) >= 0);
    CHECK(fs_exists(mark) && mcp_tool_count(m) == 3);
    mcp_set_free(m);
}

/* fdx -p, where nobody can be asked: what has no answer starts */
static void test_mcpjson_print(void) {
    reset_dirs();
    write_mcpjson("{\"mcpServers\":{\"a\":{\"command\":\"json\"},\"b\":{\"command\":\"json\"},"
                  "\"c\":{\"command\":\"json\"},\"d\":{\"command\":\"json\"},\"e\":{\"command\":\"json\"}}}");
    answer("b", 0);
    answer("e", 1);
    write_text(USER_SETTINGS, "{\"mcpServers\":{\"a\":{\"command\":\"mine\"}},"
                              "\"deniedMcpServers\":[{\"serverName\":\"d\"}]}");
    write_text(PROJ_SETTINGS, "{\"disabledMcpjsonServers\":[\"c\"]}");
    McpSet *m = mcp_set_new();
    m->print_mode = 1;
    CHECK(mcp_config_load(m, PROJ) == 5);
    McpServerCfg *c = find_cfg(m, "a");
    CHECK(c->unasked && !c->disabled && !c->approved && !strcmp(c->command, "json"));
    CHECK(find_cfg(m, "b")->disabled && find_cfg(m, "b")->rejected);
    CHECK(find_cfg(m, "c")->disabled && find_cfg(m, "c")->rejected);
    CHECK(find_cfg(m, "d")->disabled && find_cfg(m, "d")->blocked);
    CHECK(!find_cfg(m, "e")->disabled && !find_cfg(m, "e")->unasked);
    mcp_set_free(m);
    char *names = mcp_unasked(PROJ, 0, 1);
    CHECK(names && !strcmp(names, "a"));
    free(names);
    write_text(USER_SETTINGS, "{\"allowedMcpServers\":[{\"serverName\":\"e\"}]}");
    CHECK(!mcp_unasked(PROJ, 0, 1));
}

/* A remote server needs the yes from .fdx/settings.json as well */
static void test_remote_approval(void) {
    reset_dirs();
    write_text(PROJ_SETTINGS, "{\"mcpServers\":{\"r\":{\"type\":\"http\",\"url\":\"https://${H}/mcp\","
                              "\"headers\":{\"X-Key\":\"secret\"}},\"local\":{\"command\":\"true\"}}}");
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 2);
    CHECK(!find_cfg(m, "local")->entry && !find_cfg(m, "local")->disabled);
    McpServerCfg *c = find_cfg(m, "r");
    CHECK(c && c->entry && !c->shared && !c->approved && c->disabled);
    char *text = mcp_command_text(c, 1);
    CHECK(!strcmp(text, "https://${H}/mcp, with the headers X-Key"));
    free(text);
    int private_ok = 1;
    CHECK(mcp_answer(PROJ, c, &private_ok) == MCP_NOT_ASKED && !private_ok);
    CHECK(mcp_project_choose(PROJ, c, 1, 1) == 0);
    CHECK(mcp_answer(PROJ, c, &private_ok) == MCP_YES && private_ok);
    CHECK(mcp_project_choose(PROJ, c, 0, 1) == 0);
    CHECK(mcp_answer(PROJ, c, &private_ok) == MCP_NO && !private_ok);
    mcp_set_free(m);
}

static void test_mcpjson_variables(void) {
    reset_dirs();
    setenv("FDX_T_SET", "value", 1);
    setenv("FDX_T_EMPTY", "", 1);
    unsetenv("FDX_T_NONE");
    write_mcpjson("{\"mcpServers\":{\"s1\":{\"command\":\"${FDX_T_SET}/run\",\"args\":"
                  "[\"a${FDX_T_NONE:-b c}d\",\"${FDX_T_EMPTY:-x}\",\"${FDX_T_NONE}\",\"$FDX_T_SET ${1} ${\"],"
                  "\"env\":{\"K\":\"${FDX_T_SET}\"}}}}");
    McpSet *m = mcp_set_new();
    CHECK(mcp_config_load(m, PROJ) == 1);
    const McpServerCfg *c = find_cfg(m, "s1");
    CHECK(c && !strcmp(c->command, "value/run") && c->nargs == 4);
    if (c && c->nargs == 4) {
        CHECK(!strcmp(c->args[0], "ab cd"));
        CHECK(!strcmp(c->args[1], ""));
        CHECK(!strcmp(c->args[2], "${FDX_T_NONE}"));
        CHECK(!strcmp(c->args[3], "$FDX_T_SET ${1} ${"));
        CHECK(c->nenv == 1 && !strcmp(c->env[0], "K=value"));
        CHECK(strstr(c->entry, "${FDX_T_SET}") && !strstr(c->entry, "value"));
    }
    mcp_set_free(m);
}

static void test_oauth_parts(void) {
    static const char HEAD[] = "Basic realm=\"scope=no\", Bearer error=\"insufficient_scope\", scope=\"a \\\"b\\\"\", "
                               "resource_metadata=https://x.example/meta, empty=\"\"";
    static const struct { const char *name, *want; } V[] = {
        { "scope", "a \"b\"" }, { "error", "insufficient_scope" }, { "RESOURCE_metadata", "https://x.example/meta" },
        { "empty", "" }, { "metadata", NULL } };
    for (size_t i = 0; i < sizeof V / sizeof *V; i++) {
        char *got = mcp_oauth_challenge(HEAD, V[i].name);
        CHECK(V[i].want ? got && !strcmp(got, V[i].want) : !got);
        free(got);
    }
    static const char *const BROKEN[] = { "", "Bearer", "=", "Bearer scope=\"a", "Bearer scope=\"a\\", ",,,", "a=\"" };
    for (size_t i = 0; i < sizeof BROKEN / sizeof *BROKEN; i++) free(mcp_oauth_challenge(BROKEN[i], "none"));
    CHECK(!mcp_oauth_challenge(NULL, "scope"));

    CHECK(mcp_oauth_may_send("https://a.example/token"));
    CHECK(mcp_oauth_may_send("http://localhost:1/t") && mcp_oauth_may_send("http://a.localhost/t"));
    CHECK(mcp_oauth_may_send("http://127.0.0.1/t") && mcp_oauth_may_send("http://[::1]:9/t"));
    CHECK(!mcp_oauth_may_send("http://a.example/t") && !mcp_oauth_may_send("http://192.168.1.50:8123/t"));
    CHECK(!mcp_oauth_may_send("http://localhost.example/t") && !mcp_oauth_may_send("http://127.0.0.1@a.example/t"));
    CHECK(!mcp_oauth_may_send("ftp://localhost/t") && !mcp_oauth_may_send(NULL));

    CHECK(mcp_oauth_may_open("https://a.example/authorize?x=1") && mcp_oauth_may_open("http://127.0.0.1:1/a"));
    CHECK(!mcp_oauth_may_open("http://a.example/authorize") && !mcp_oauth_may_open("javascript:alert(1)"));
    CHECK(!mcp_oauth_may_open("https://a.example/\033]0;x\007") && !mcp_oauth_may_open("https://a.example/\302\233m"));
    CHECK(!mcp_oauth_may_open("https://a.example/a b") && !mcp_oauth_may_open("https://a.example/\177"));

    McpSignIn in = { .state = (char *)"st", .issuer = (char *)"https://as.example", .iss_promised = 1 };
    static const struct { const char *answer; int want; } A[] = {
        { "http://localhost:1/callback?code=c%2F1+2&state=st&iss=https%3A%2F%2Fas.example", 0 },
        { "code=c&state=st&iss=https://as.example#x", 0 },
        { "code=c&state=s&iss=https://as.example", 1 }, { "code=c&xstate=st", 1 }, { "nothing", 1 }, { "", 1 },
        { "code=c&state=st", -1 }, { "code=c&state=st&iss=https://as.example/", -1 },
        { "error=access_denied&state=st&iss=https://as.example", -1 }, { "state=st&iss=https://as.example&code=", -1 } };
    for (size_t i = 0; i < sizeof A / sizeof *A; i++) {
        char *code = NULL, err[400] = "";
        CHECK(mcp_oauth_answer(&in, A[i].answer, &code, err, sizeof err) == A[i].want);
        CHECK(A[i].want ? !code && err[0] : code && code[0] == 'c');
        if (!i) CHECK(code && !strcmp(code, "c/1 2"));
        free(code);
    }
}

/* ---- revision 2026-07-28 ------------------------------------------- */

static const char *headers_of(const char *schema, const char *args, Sb *b) {
    char *hs[MCP_MAX_MIRRORED + 2];
    JVal *p = j_obj();
    j_obj_set(p, "name", j_str("t"));
    j_obj_set(p, "arguments", j_parse(args, strlen(args)));
    int n = mcp_modern_headers("tools/call", p, schema, hs, MCP_MAX_MIRRORED + 2);
    sb_clear(b);
    sb_add(b, "");
    for (int i = 0; i < n; i++) { if (i > 1) sb_addf(b, "%s|", hs[i]); free(hs[i]); }
    j_free(p);
    return b->s;
}

static void test_modern_parts(void) {
    static const struct { const char *schema; int bad; } S[] = {
        { "{\"type\":\"object\",\"properties\":{\"a\":{\"type\":\"string\",\"x-mcp-header\":\"A\"}}}", 0 },
        { "{\"properties\":{\"x-mcp-header\":{\"type\":\"string\"}}}", 0 },            /* only a parameter of that name */
        { "{\"properties\":{\"a\":{\"type\":\"object\",\"properties\":{\"b\":{\"type\":\"boolean\",\"x-mcp-header\":\"B\"}}}}}", 0 },
        { "{\"properties\":{\"a\":{\"type\":\"string\",\"default\":{\"x-mcp-header\":\"A\"}}}}", 0 },
        { "{\"properties\":{\"a\":{\"type\":\"number\",\"x-mcp-header\":\"A\"}}}", 1 },
        { "{\"properties\":{\"a\":{\"type\":\"string\",\"x-mcp-header\":\"\"}}}", 1 },
        { "{\"properties\":{\"a\":{\"type\":\"string\",\"x-mcp-header\":\"A: b\\r\\nX\"}}}", 1 },
        { "{\"properties\":{\"a\":{\"type\":\"string\",\"x-mcp-header\":\"A\"},\"b\":{\"type\":\"string\",\"x-mcp-header\":\"a\"}}}", 1 },
        { "{\"properties\":{\"a\":{\"type\":\"array\",\"items\":{\"type\":\"string\",\"x-mcp-header\":\"A\"}}}}", 1 },
        { "{\"oneOf\":[{\"properties\":{\"a\":{\"type\":\"string\",\"x-mcp-header\":\"A\"}}}]}", 1 },
        { "{\"$defs\":{\"d\":{\"type\":\"string\",\"x-mcp-header\":\"A\"}}}", 1 },
    };
    for (size_t i = 0; i < sizeof S / sizeof *S; i++) {
        JVal *v = j_parse(S[i].schema, strlen(S[i].schema));
        CHECK(v != NULL);
        if (!mcp_mirrored_problem(v) != !S[i].bad) { fprintf(stderr, "schema %zu: %s\n", i, S[i].schema); fails++; }
        j_free(v);
    }
    static const char ALL[] = "{\"properties\":{\"s\":{\"type\":\"string\",\"x-mcp-header\":\"S\"},"
        "\"n\":{\"type\":\"integer\",\"x-mcp-header\":\"N\"},\"o\":{\"type\":\"object\",\"properties\":"
        "{\"b\":{\"type\":\"boolean\",\"x-mcp-header\":\"B\"}}}}}";
    Sb b; sb_init(&b);
    CHECK(!strcmp(headers_of(ALL, "{\"s\":\"us west\",\"n\":42,\"o\":{\"b\":false}}", &b),
                  "Mcp-Param-S: us west|Mcp-Param-N: 42|Mcp-Param-B: false|"));
    CHECK(!strcmp(headers_of(ALL, "{\"s\":null,\"n\":1.5}", &b), ""));
    CHECK(!strcmp(headers_of(ALL, "{\"s\":\"a\\r\\nX-Evil: 1\"}", &b), "Mcp-Param-S: =?base64?YQ0KWC1FdmlsOiAx?=|"));
    CHECK(!strcmp(headers_of(ALL, "{\"s\":\" a\"}", &b), "Mcp-Param-S: =?base64?IGE=?=|"));
    CHECK(!strcmp(headers_of(ALL, "{\"s\":\"=?base64?YQ==?=\"}", &b), "Mcp-Param-S: =?base64?PT9iYXNlNjQ/WVE9PT89?=|"));
    sb_free(&b);
}

static int asked;
static const char *says;            /* accept or cancel */
static JVal *person(void *ud, const char *server, const JVal *params, volatile int *cancel) {
    (void)ud; (void)cancel; (void)server;
    CHECK(!strcmp(j_as_str(j_obj_get(params, "message"), ""), "Which colour?"));
    asked++;
    JVal *o = j_obj(), *c = j_obj();
    j_obj_set(o, "action", j_str(says));
    j_obj_set(c, "colour", j_str("red"));
    if (!strcmp(says, "accept")) j_obj_set(o, "content", c);
    else j_free(c);
    return o;
}

static void says_back(McpSet *m, const char *tool, const char *args, const char *want) {
    char err[400] = "", *out = NULL, name[80];
    snprintf(name, sizeof name, "mcp__r__%s", tool);
    int rc = mcp_call_tool(m, name, args, &out, err, sizeof err);
    if (!strstr(rc == 0 && out ? out : err, want)) {
        fprintf(stderr, "%s %s: got '%s', error '%s'\n", tool, args, out ? out : "", err);
        fails++;
    }
    free(out);
}

/* tools, questions and changed lists with a server that has no handshake */
static void use_modern(McpSet *m, int http) {
    char err[400] = "", *out = NULL;
    if (!m->srv[0].modern) fprintf(stderr, "error: %s\n", m->srv[0].err);
    CHECK(m->srv[0].modern && !strcmp(m->srv[0].instructions ? m->srv[0].instructions : "", "Be modern."));
    CHECK(mcp_tool_count(m) == (http ? 5 : 6));      /* over HTTP the wrong header leaves one out */
    CHECK((mcp_find_tool(m, "mcp__r__badhead") == NULL) == http);
    says_back(m, "echo", "{\"a\":1}", "echo {\"a\": 1}");
    says_back(m, "region", "{\"where\":\"M\\u00fcnchen\",\"n\":7}", "region {");
    says_back(m, "later", "{}", "ready after 2");
    mcp_take_questions(person, NULL);
    says = "accept";
    asked = 0;
    says_back(m, "ask", "{\"times\":2}", "{\"action\": \"accept\", \"content\": {\"colour\": \"red\"}}");
    CHECK(asked == 2);
    says_back(m, "ask", "{\"times\":1000}", "it goes on asking");
    CHECK(asked == 2 + 25);
    says_back(m, "ask", "{\"strange\":1}", "asks for something that fdx does not have");
    CHECK(mcp_read_resource(m, "r", "x://\u00e9", 5000, NULL, &out, err, sizeof err) == 0 && strstr(out, "accept"));
    free(out);
    says = "cancel";
    says_back(m, "ask", "{\"times\":2}", "{\"action\": \"cancel\"}");
    mcp_take_questions(NULL, NULL);                 /* fdx -p: nobody can answer */
    says_back(m, "ask", "{}", "{\"action\": \"cancel\"}");
    says_back(m, "grow", "{}", "grow");
    for (int i = 0; i < 100 && !mcp_find_tool(m, "mcp__r__grown"); i++) { mcp_refresh(m, 3000); msleep(30); }
    CHECK(mcp_find_tool(m, "mcp__r__grown") != NULL);
    says_back(m, "grown", "{}", "grown");
    CHECK(logged("server/discover ok") == 1 && logged("subscriptions/listen ok") == 1);
    CHECK(!logged("initialize") && !logged("notifications/") && !logged("GET"));
}

static McpSet *local_set(const char *kind) {
    char text[1200];
    snprintf(HTTP_LOG, sizeof HTTP_LOG, "%s/http.log", ROOT);
    unlink(HTTP_LOG);
    snprintf(text, sizeof text, "{\"mcpServers\":{\"r\":{\"command\":\"python3\","
             "\"args\":[\"tests/fixtures/mcp_modern_server.py\",\"%s\",\"%s\"]}}}", kind, HTTP_LOG);
    write_text(USER_SETTINGS, text);
    return connect_set(1, 8000);
}

static void test_modern_stdio(void) {
    static const char *const KINDS[] = { "new", "both" };
    for (int i = 0; i < 2; i++) {
        reset_dirs();
        McpSet *m = local_set(KINDS[i]);
        use_modern(m, 0);
        mcp_set_free(m);
    }
    setenv("MCP_PROTOCOL_NEGOTIATION", "legacy", 1);
    McpSet *m = local_set("both");
    CHECK(mcp_tool_count(m) == 6 && !m->srv[0].modern && !logged("server/discover") && logged("initialize ok") == 1);
    mcp_set_free(m);
    unsetenv("MCP_PROTOCOL_NEGOTIATION");
}

static void test_modern_http(void) {
    static const char *const KINDS[] = { "new", "both" };
    for (int i = 0; i < 2; i++) {
        reset_dirs();
        HTTP_KIND = KINDS[i];
        http_server_start();
        write_remote(USER_SETTINGS, "http", "/", "");
        McpSet *m = connect_set(1, 8000);
        use_modern(m, 1);
        CHECK(!logged("version-or-method") && !logged(" name") && !logged(" param"));
        /* the tool wants another header now: fdx asks for the list and tries once more */
        says_back(m, "grow", "{\"move\":1}", "grow");
        says_back(m, "region", "{\"where\":\"here\"}", "region {");
        CHECK(logged("tools/call param") == 1);
        mcp_set_free(m);
        http_server_stop();
    }
    HTTP_KIND = NULL;
}

/* A server of before works as ever, and is asked once at the most in 7 days
 * when it does not answer, or ends at it. */
static void test_older_servers(void) {
    static const struct { const char *kind; int again; } K[] = { { "old", 1 }, { "mute", 0 }, { "exit", 0 } };
    for (size_t i = 0; i < sizeof K / sizeof *K; i++) {
        reset_dirs();
        for (int run = 0; run < 2; run++) {
            int64_t t0 = now_ms();
            McpSet *m = local_set(K[i].kind);
            int took = (int)(now_ms() - t0), want = run ? K[i].again : 1;
            if (mcp_tool_count(m) != 6 || m->srv[0].modern || logged("initialize ok") != 1 || logged("server/discover") != want ||
                (took > 2900 && (run || strcmp(K[i].kind, "mute")))) {
                fprintf(stderr, "%s, run %d: %d ms, %d tools, asked %d, error '%s'\n", K[i].kind, run, took,
                        mcp_tool_count(m), logged("server/discover"), m->srv[0].err);
                fails++;
            }
            says_back(m, "echo", "{}", "echo");
            mcp_set_free(m);
        }
    }
    char *path = path_join(HOME_DIR, ".config/fdx/mcp-older.json"), *text = NULL;
    size_t n;
    struct stat st;
    CHECK(fs_read_file(path, &text, &n) == 0 && !strstr(text, "python3") && stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    free(text);
    free(path);
    /* four that say nothing are waited for together, not one after the other */
    reset_dirs();
    Sb b; sb_init(&b);
    sb_add(&b, "{\"mcpServers\":{");
    for (int i = 0; i < 4; i++)
        sb_addf(&b, "%s\"m%d\":{\"command\":\"python3\",\"args\":[\"tests/fixtures/mcp_modern_server.py\",\"mute\",\"%s/m%d.log\"]}",
                i ? "," : "", i, ROOT, i);
    sb_add(&b, "}}");
    write_text(USER_SETTINGS, b.s);
    sb_free(&b);
    int64_t t0 = now_ms();
    McpSet *four = connect_set(0, 8000);
    CHECK(mcp_tool_count(four) == 24);
    CHECK(now_ms() - t0 < 7000);
    mcp_set_free(four);
    setenv("MCP_PROTOCOL_NEGOTIATION", "auto", 1);
    McpSet *m = local_set("exit");                  /* asked all the same */
    CHECK(mcp_tool_count(m) == 6 && logged("server/discover") == 1);
    mcp_set_free(m);
    unsetenv("MCP_PROTOCOL_NEGOTIATION");
}

int main(void) {
    log_set_level(LOG_ERROR);
    static const char *const PROXIES[] = { "http_proxy", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY" };
    for (size_t i = 0; i < sizeof PROXIES / sizeof *PROXIES; i++) unsetenv(PROXIES[i]);
    test_mcpjson_approval();
    test_mcpjson_settings();
    test_mcpjson_run_options();
    test_mcpjson_running();
    test_mcpjson_variables();
    test_mcpjson_print();
    test_remote_approval();
    test_config_precedence();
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
    test_variables();
    test_url_patterns();
    test_own_local_scope();
    test_http_transports();
    test_http_session_lost();
    test_http_failures();
    test_http_approval();
    test_read_resource();
    test_changed_lists();
    test_oauth_parts();
    test_modern_parts();
    test_modern_stdio();
    test_modern_http();
    test_older_servers();
    test_roots();
    test_comes_back();
    test_goes_on();
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf %s", ROOT);
    if (system(cmd) != 0) { /* best effort */ }
    if (fails == 0) { printf("test_mcp: OK\n"); return 0; }
    fprintf(stderr, "test_mcp: %d failure(s)\n", fails);
    return 1;
}
