/* fdx - tests/test_agent_loop.c
 * The agent loop for real models, in both dialects: tool declarations, system
 * prompt, project memory and paired tool history. The real engine runs against
 * tools/mock_anthropic_server.py --strict, which answers HTTP 400 when tools,
 * system prompt or call/result pairing are wrong, and the logged request
 * bodies are checked here. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/agent/agent.h"
#include "../src/agent/compact.h"
#include "../src/agent/mcp.h"
#include "../src/agent/prompt_cache.h"
#include "../src/agent/provider_http.h"
#include "../src/agent/sysprompt.h"
#include "../src/agent/tool_schema.h"
#include "../src/agents.h"
#include "../src/config.h"
#include "../src/engine/engine.h"
#include "../src/ipc/json.h"
#include "../src/util.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static char tmp[256], proj[300], reqlog[300], script[512];
static pid_t server;
static int port;

static void put(const char *dir, const char *name, const char *text) {
    char *p = path_join(dir, name);
    CHECK(fs_write_file(p, text, strlen(text)) == 0);
    free(p);
}
static char *get(const char *name) {
    char *p = path_join(proj, name), *data = NULL;
    size_t n = 0;
    if (fs_read_file(p, &data, &n) != 0) data = xstrdup("<missing>");
    free(p);
    return data;
}
static void del(const char *dir, const char *name) {
    char *p = path_join(dir, name);
    unlink(p);
    free(p);
}
static int count(const char *hay, const char *needle) {
    int n = 0;
    for (const char *p = hay; (p = strstr(p, needle)); p += strlen(needle)) n++;
    return n;
}

/* ---- mock server ---- */

static void server_start(void) {
    int pfd[2];
    CHECK(pipe(pfd) == 0);
    server = fork();
    if (server == 0) {
        dup2(pfd[1], 1);
        close(pfd[0]);
        close(pfd[1]);
        execlp("python3", "python3", script, "--port", "0", "--log", reqlog,
               "--delay", "0", "--strict", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    FILE *fp = fdopen(pfd[0], "r");
    char line[256] = "";
    if (fp && fgets(line, sizeof line, fp)) {
        const char *on = strstr(line, "listening on ");
        if (on) port = atoi(on + 13);
    }
    if (fp) fclose(fp);
    CHECK(port > 0);
}

/* Bodies of all requests logged since the last call. */
static size_t requests(JVal **out, size_t max) {
    static long pos;
    FILE *fp = fopen(reqlog, "r");
    size_t n = 0, cap = 0;
    char *line = NULL;
    if (!fp) return 0;
    fseek(fp, pos, SEEK_SET);
    while (getline(&line, &cap, fp) > 0) {
        char *body = strchr(line, '{');
        JVal *v = body ? j_parse(body, strcspn(body, "\n")) : NULL;
        if (v && n < max) out[n++] = v;
        else j_free(v);
    }
    pos = ftell(fp);
    free(line);
    fclose(fp);
    return n;
}

/* ---- agent runs ---- */

typedef struct { Config cfg; AgentMgr mgr; Agent *a; int anthropic; } Run;

static void run_init(Run *r, int anthropic) {
    memset(r, 0, sizeof *r);
    r->anthropic = anthropic;
    config_defaults(&r->cfg);
    snprintf(r->cfg.provider, sizeof r->cfg.provider, anthropic ? "anthropic" : "openai");
    snprintf(r->cfg.default_model, sizeof r->cfg.default_model, "mock-model");
    snprintf(r->cfg.provider_base_url, sizeof r->cfg.provider_base_url,
             "http://127.0.0.1:%d", port);
    r->cfg.auto_approve_writes = 1;
}
static void run_open(Run *r) {
    mgr_init(&r->mgr, proj, &r->cfg);
    r->a = mgr_create_idle(&r->mgr, NULL);
}

/* Run one prompt to the end. decide: 0 deny / 1 allow approvals. cancel_file:
 * cancel as soon as this project file exists. Returns the approvals asked. */
static int run_prompt(Run *r, const char *prompt, int decide, const char *cancel_file) {
    char *flag = cancel_file ? path_join(proj, cancel_file) : NULL;
    int asked = 0;
    agent_push_queue(r->a, prompt);
    engine_start(&r->mgr, r->a);
    int64_t end = now_ms() + 30000;
    while (r->a->thread_state != 2 && now_ms() < end) {
        pthread_mutex_lock(&r->a->mx);
        int waiting = r->a->req && !r->a->req->resolved;
        pthread_mutex_unlock(&r->a->mx);
        if (waiting) { asked++; agent_resolve_approval(r->a, decide, 0); }
        if (flag && fs_exists(flag)) mgr_cancel(r->a);
        msleep(5);
    }
    CHECK(r->a->thread_state == 2);
    mgr_reap_finished(&r->mgr);
    free(flag);
    return asked;
}

/* Like run_prompt, but every approval is allowed and remembered for the
 * session ("don't ask again"). */
static int run_prompt_allow_always(Run *r, const char *prompt) {
    int asked = 0;
    agent_push_queue(r->a, prompt);
    engine_start(&r->mgr, r->a);
    int64_t end = now_ms() + 30000;
    while (r->a->thread_state != 2 && now_ms() < end) {
        pthread_mutex_lock(&r->a->mx);
        int waiting = r->a->req && !r->a->req->resolved;
        pthread_mutex_unlock(&r->a->mx);
        if (waiting) { asked++; agent_resolve_approval_ex(r->a, 1, 1, NULL, 0); }
        msleep(5);
    }
    CHECK(r->a->thread_state == 2);
    mgr_reap_finished(&r->mgr);
    return asked;
}

/* Like run_prompt, but every approval is denied with a note for the model. */
static int run_prompt_deny_with_comment(Run *r, const char *prompt, const char *comment) {
    int asked = 0;
    agent_push_queue(r->a, prompt);
    engine_start(&r->mgr, r->a);
    int64_t end = now_ms() + 30000;
    while (r->a->thread_state != 2 && now_ms() < end) {
        pthread_mutex_lock(&r->a->mx);
        int waiting = r->a->req && !r->a->req->resolved;
        pthread_mutex_unlock(&r->a->mx);
        if (waiting) { asked++; agent_resolve_approval_ex(r->a, 0, 0, comment, 0); }
        msleep(5);
    }
    CHECK(r->a->thread_state == 2);
    mgr_reap_finished(&r->mgr);
    return asked;
}

/* All results in the last request in history order, as "id|error|text\n". */
static char *results_of(Run *r, JVal *req) {
    Sb out;
    sb_init(&out);
    JVal *msgs = j_obj_get(req, "messages");
    for (size_t i = 0; i < j_arr_len(msgs); i++) {
        JVal *m = j_arr_get(msgs, i), *content = j_obj_get(m, "content");
        if (!r->anthropic) {
            if (!strcmp(j_as_str(j_obj_get(m, "role"), ""), "tool")) {
                const char *t = j_as_str(content, "");
                int err = !strncmp(t, "Error: ", 7);
                sb_addf(&out, "%s|%d|", j_as_str(j_obj_get(m, "tool_call_id"), ""), err);
                sb_add(&out, err ? t + 7 : t);
                sb_addch(&out, '\n');
            }
            continue;
        }
        for (size_t k = 0; content && content->t == J_ARR && k < content->n; k++) {
            JVal *b = content->items[k];
            if (strcmp(j_as_str(j_obj_get(b, "type"), ""), "tool_result") != 0) continue;
            sb_addf(&out, "%s|%d|", j_as_str(j_obj_get(b, "tool_use_id"), ""),
                    j_as_bool(j_obj_get(b, "is_error"), 0));
            sb_add(&out, j_as_str(j_obj_get(b, "content"), ""));
            sb_addch(&out, '\n');
        }
    }
    return out.s;
}

static char *last_text(Run *r) {
    for (size_t i = r->a->conv.n; i > 0; i--)
        if (r->a->conv.msgs[i - 1]->type == MSG_AGENT) return r->a->conv.msgs[i - 1]->text;
    return "";
}

/* tools + system, serialized: the part that must not change between requests */
static char *prefix_of(Run *r, JVal *req) {
    char *tools = j_dump(j_obj_get(req, "tools"));
    JVal *sys = r->anthropic ? j_obj_get(req, "system")
                             : j_arr_get(j_obj_get(req, "messages"), 0);
    char *system = j_dump(sys);
    Sb b;
    sb_init(&b);
    sb_add(&b, tools);
    sb_add(&b, system);
    free(tools);
    free(system);
    return b.s;
}

/* Every request must have been accepted; checks the stable prefix and the
 * number of cache breakpoints. Keeps the last request for the caller. */
static JVal *check_requests(Run *r, size_t expect) {
    JVal *req[32];
    size_t n = requests(req, 32);
    CHECK(n == expect);
    char *first = n ? prefix_of(r, req[0]) : NULL;
    for (size_t i = 0; i < n; i++) {
        char *p = prefix_of(r, req[i]), *all = j_dump(req[i]);
        CHECK(!strcmp(first, p));
        int marks = count(all, "\"cache_control\"");
        CHECK(r->anthropic ? marks >= 3 && marks <= 4 : marks == 0);
        CHECK(!r->anthropic || count(p, "\"cache_control\"") == 2);
        free(p);
        free(all);
        if (i + 1 < n) j_free(req[i]);
    }
    free(first);
    return n ? req[n - 1] : NULL;
}

/* ---- scenarios ---- */

/* The simulator answers only when it is what is configured. */
static void test_provider_choice(void) {
    static const struct { const char *provider, *base, *name; } C[] = {
        { "mock", "", "mock" },      { "", "", "mock" },
        { "mock", "http://x", "mock" },
        { "anthropic", "", "http" }, { "anthropic", "http://x", "http" },
        { "gw", "", "http" },
    };
    for (size_t i = 0; i < sizeof C / sizeof C[0]; i++) {
        Config cfg;
        config_defaults(&cfg);
        snprintf(cfg.provider, sizeof cfg.provider, "%s", C[i].provider);
        snprintf(cfg.provider_base_url, sizeof cfg.provider_base_url, "%s", C[i].base);
        Provider *p = provider_new(&cfg);
        int http = !strcmp(p->name, "http");
        CHECK(http == !strcmp(C[i].name, "http"));
        p->free(p);
    }
}

static void test_schema(void) {
    for (int anthropic = 0; anthropic < 2; anthropic++) {
        JVal *a = tool_schema_build(anthropic), *b = tool_schema_build(anthropic);
        char *sa = j_dump(a), *sb = j_dump(b);
        CHECK(!strcmp(sa, sb));
        CHECK(j_arr_len(a) == 34);
        for (size_t i = 0; i < j_arr_len(a); i++) {
            JVal *d = j_arr_get(a, i);
            if (!anthropic) d = j_obj_get(d, "function");
            JVal *schema = j_obj_get(d, anthropic ? "input_schema" : "parameters");
            CHECK(!strcmp(j_as_str(j_obj_get(schema, "type"), ""), "object"));
            CHECK(j_as_str(j_obj_get(d, "description"), "")[0]);
        }
        CHECK(strstr(sa, "ExitPlanMode") && strstr(sa, "Glob") && strstr(sa, "Grep") &&
              strstr(sa, "AskUserQuestion") && strstr(sa, "NotebookEdit") &&
              strstr(sa, "TaskCreate") && strstr(sa, "EnterPlanMode") && !strstr(sa, "TodoWrite"));
        free(sa); free(sb); j_free(a); j_free(b);
    }
    char err[256];
    JVal *in = j_parse("{\"file_path\":3}", 15);
    CHECK(tool_schema_check("Read", in, err, sizeof err) == -1 && strstr(err, "string"));
    CHECK(tool_schema_check("Bash", in, err, sizeof err) == -1 && strstr(err, "command"));
    CHECK(tool_schema_check("LS", in, err, sizeof err) == 0);
    j_free(in);

    char *u = utf8_sanitize("a\xff\xc3\xa9\xed\xa0\x80z\xe2\x82", 10);
    CHECK(!strcmp(u, "a\xEF\xBF\xBD\xc3\xa9\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBDz"
                     "\xEF\xBF\xBD\xEF\xBF\xBD"));
    free(u);
}

/* Declarations of MCP tools: what one API or the other would refuse is left
 * out or repaired, since it would refuse the whole request. */
static void test_mcp_schema(void) {
    char longname[101], list[1200];
    memset(longname, 'n', 100);
    memcpy(longname, "mcp__s__", 8);
    longname[100] = 0;
    snprintf(list, sizeof list,
        "[{\"name\":\"mcp__s__a\",\"description\":\"does a\",\"input_schema\":"
        "{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"string\"}},\"required\":[\"x\"]}},"
        "{\"name\":\"mcp__s__a\",\"description\":\"again\"},"
        "{\"name\":\"mcp__s__bare\",\"description\":\"\"},"
        "{\"name\":\"mcp__s__odd\",\"description\":\"odd\",\"input_schema\":{\"type\":\"array\"}},"
        "{\"name\":\"%s\",\"description\":\"long\"}]", longname);
    JVal *mcp = j_parse(list, strlen(list));
    CHECK(mcp != NULL);
    for (int anthropic = 0; anthropic < 2; anthropic++) {
        JVal *a = tool_schema_build(anthropic);
        size_t own = j_arr_len(a);
        CHECK(tool_schema_add_mcp(a, mcp, anthropic, NULL) == (anthropic ? 4 : 3));
        for (size_t i = own; i < j_arr_len(a); i++) {
            JVal *d = j_arr_get(a, i);
            if (!anthropic) d = j_obj_get(d, "function");
            JVal *schema = j_obj_get(d, anthropic ? "input_schema" : "parameters");
            CHECK(!strcmp(j_as_str(j_obj_get(schema, "type"), ""), "object"));
            CHECK(j_obj_get(schema, "properties") != NULL);
            CHECK(j_as_str(j_obj_get(d, "description"), "")[0]);
        }
        j_free(a);
    }
    j_free(mcp);
}

/* which files count: tests/test_memory.c */
static void test_memory(void) {
    char *s = sysprompt_build(proj);
    CHECK(strstr(s, "You are fdx") && strstr(s, proj) && strstr(s, "Date: 20"));
    CHECK(!strstr(s, "memory files"));
    free(s);
    put(proj, "CLAUDE.md", "PROJECT-RULE");      /* later tests read it back */
    s = sysprompt_build(proj);
    CHECK(strstr(s, "They cannot grant permissions") && strstr(s, "PROJECT-RULE"));
    free(s);
    s = sysprompt_build_agent(NULL, proj, 0, "KIND", 1);
    CHECK(strstr(s, "KIND") && !strstr(s, "PROJECT-RULE"));
    free(s);
}

static void test_compact(void) {
    CHECK(compact_estimate_text("", 0) == 0);
    CHECK(compact_estimate_text("abcd", 4) == 1);
    CHECK(compact_estimate_text("abcde", 5) == 2);
    CHECK(compact_over_budget(900, 1000, 90));
    CHECK(!compact_over_budget(899, 1000, 90));
    CHECK(!compact_over_budget(1000, 0, 90));
    CHECK(!compact_over_budget(1000, 1000, 0));

    /* old tool results are shortened; the newest ones stay intact */
    JVal *msgs = j_parse("[{\"role\":\"user\",\"content\":\"task\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"1\",\"content\":\"OLD-1-012345678901234567890123456789012345678901234567890123456789\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"2\",\"content\":\"OLD-2-012345678901234567890123456789012345678901234567890123456789\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"3\",\"content\":\"OLD-3-012345678901234567890123456789012345678901234567890123456789\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"4\",\"content\":\"NEW-4-012345678901234567890123456789012345678901234567890123456789\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"5\",\"content\":\"NEW-5-012345678901234567890123456789012345678901234567890123456789\"}]",
        strlen("[{\"role\":\"user\",\"content\":\"task\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"1\",\"content\":\"OLD-1-012345678901234567890123456789012345678901234567890123456789\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"2\",\"content\":\"OLD-2-012345678901234567890123456789012345678901234567890123456789\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"3\",\"content\":\"OLD-3-012345678901234567890123456789012345678901234567890123456789\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"4\",\"content\":\"NEW-4-012345678901234567890123456789012345678901234567890123456789\"},"
        "{\"role\":\"tool\",\"tool_call_id\":\"5\",\"content\":\"NEW-5-012345678901234567890123456789012345678901234567890123456789\"}]"));
    CHECK(msgs != NULL);
    CHECK(compact_tool_results(msgs, 2, 40) == 3);
    char *dump = j_dump(msgs);
    CHECK(!strstr(dump, "OLD-1-012345678901234567890123456789012345678901234567890123456789"));
    CHECK(strstr(dump, "NEW-4-012345678901234567890123456789012345678901234567890123456789"));
    CHECK(strstr(dump, "NEW-5-012345678901234567890123456789012345678901234567890123456789"));
    CHECK(count(dump, "earlier tool output shortened") == 3);
    free(dump);
    j_free(msgs);

    /* Anthropic tool_result blocks get the same treatment */
    msgs = j_parse("[{\"role\":\"user\",\"content\":["
        "{\"type\":\"tool_result\",\"tool_use_id\":\"a\",\"content\":\"RESULT-A-0123456789012345678901234567890123456789\"}]},"
        "{\"role\":\"user\",\"content\":["
        "{\"type\":\"tool_result\",\"tool_use_id\":\"b\",\"content\":\"RESULT-B-0123456789012345678901234567890123456789\"}]}]",
        strlen("[{\"role\":\"user\",\"content\":["
        "{\"type\":\"tool_result\",\"tool_use_id\":\"a\",\"content\":\"RESULT-A-0123456789012345678901234567890123456789\"}]},"
        "{\"role\":\"user\",\"content\":["
        "{\"type\":\"tool_result\",\"tool_use_id\":\"b\",\"content\":\"RESULT-B-0123456789012345678901234567890123456789\"}]}]"));
    CHECK(msgs != NULL);
    CHECK(compact_tool_results(msgs, 1, 20) == 1);
    dump = j_dump(msgs);
    CHECK(strstr(dump, "RESULT-B-0123456789012345678901234567890123456789"));
    CHECK(!strstr(dump, "RESULT-A-0123456789012345678901234567890123456789"));
    free(dump);
    j_free(msgs);

    /* a cut never starts on a tool result: it is moved to the next user turn */
    JVal *hist = j_parse("[{\"role\":\"user\",\"content\":\"first task\"},"
        "{\"role\":\"assistant\",\"content\":[{\"type\":\"tool_use\",\"id\":\"t\",\"name\":\"Read\",\"input\":{\"file_path\":\"a.c\"}}]},"
        "{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"t\",\"content\":\"data\"}]},"
        "{\"role\":\"assistant\",\"content\":\"done\"},"
        "{\"role\":\"user\",\"content\":\"next question\"}]",
        strlen("[{\"role\":\"user\",\"content\":\"first task\"},"
        "{\"role\":\"assistant\",\"content\":[{\"type\":\"tool_use\",\"id\":\"t\",\"name\":\"Read\",\"input\":{\"file_path\":\"a.c\"}}]},"
        "{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"t\",\"content\":\"data\"}]},"
        "{\"role\":\"assistant\",\"content\":\"done\"},"
        "{\"role\":\"user\",\"content\":\"next question\"}]"));
    CHECK(hist != NULL);
    CHECK(compact_cut_index(hist, 1000000) == 0);
    CHECK(compact_cut_index(hist, 1) == 4);
    j_free(hist);

    /* the summary carries the task, files and tools of the dropped prefix */
    JVal *pre = j_parse("[{\"role\":\"user\",\"content\":\"Fix the parser bug\"},"
        "{\"role\":\"assistant\",\"content\":[{\"type\":\"tool_use\",\"id\":\"1\",\"name\":\"Read\",\"input\":{\"file_path\":\"src/parse.c\"}}]},"
        "{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"1\",\"content\":\"code\"}]},"
        "{\"role\":\"assistant\",\"content\":\"Found it\"},"
        "{\"role\":\"user\",\"content\":\"Now add a test\"}]",
        strlen("[{\"role\":\"user\",\"content\":\"Fix the parser bug\"},"
        "{\"role\":\"assistant\",\"content\":[{\"type\":\"tool_use\",\"id\":\"1\",\"name\":\"Read\",\"input\":{\"file_path\":\"src/parse.c\"}}]},"
        "{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"1\",\"content\":\"code\"}]},"
        "{\"role\":\"assistant\",\"content\":\"Found it\"},"
        "{\"role\":\"user\",\"content\":\"Now add a test\"}]"));
    CHECK(pre != NULL);
    char *sum = compact_summarize(pre, 5, 4000);
    CHECK(strstr(sum, "5 earlier messages summarized"));
    CHECK(strstr(sum, "Fix the parser bug"));
    CHECK(strstr(sum, "src/parse.c"));
    CHECK(strstr(sum, "Read x1"));
    free(sum);
    j_free(pre);

    /* whole operation: bounded history, summary first, stats filled */
    JVal *long_hist = j_arr();
    for (int i = 0; i < 30; i++) {
        char *u = xstrdupf("request %d: this is a long user turn that takes "
                           "space in the context window, number %d", i, i);
        JVal *m = j_obj();
        j_obj_set(m, "role", j_str("user"));
        j_obj_set(m, "content", j_str(u));
        j_arr_add(long_hist, m);
        free(u);
        JVal *a = j_obj();
        j_obj_set(a, "role", j_str("assistant"));
        j_obj_set(a, "content", j_str("acknowledged and did some work"));
        j_arr_add(long_hist, a);
    }
    long before = compact_estimate_messages(long_hist);
    JVal *stats = j_obj();
    CHECK(compact_history(long_hist, 200, "keep the parser fix", stats) == 1);
    long after = compact_estimate_messages(long_hist);
    CHECK(after < before);
    CHECK(j_as_long(j_obj_get(stats, "dropped_messages"), 0) > 0);
    const char *first = j_as_str(j_obj_get(j_arr_get(long_hist, 0), "content"), "");
    CHECK(strstr(first, "[Context compacted"));
    CHECK(strstr(first, "Focus for the summary: keep the parser fix"));
    j_free(stats);
    j_free(long_hist);
}

/* Switch the idle agent's model, as session.set_model does. */
static void switch_model(Run *r, int anthropic) {
    r->anthropic = anthropic;
    snprintf(r->cfg.provider, sizeof r->cfg.provider, anthropic ? "anthropic" : "openai");
    snprintf(r->cfg.default_model, sizeof r->cfg.default_model, "other-model");
    Provider *old = r->a->prov, *np = provider_new(&r->cfg);
    provider_adopt_history(np, old);
    r->a->prov = np;
    old->free(old);
}

/* The new model sees the conversation, in its own dialect: the mock rejects
 * unpaired or foreign messages. */
static void test_switch(int from, int to) {
    fprintf(stderr, "-- switch the model, %s to %s\n", from ? "anthropic" : "openai",
            to ? "anthropic" : "openai");
    Run r;
    put(proj, "notes.txt", "SEEN-BEFORE\n");
    run_init(&r, from);
    run_open(&r);
    run_prompt(&r, "MOCK_STEPS=[[[\"Read\",{\"file_path\":\"notes.txt\"}],"
               "[\"Read\",{\"file_path\":\"missing.txt\"}]]]", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    j_free(check_requests(&r, 2));
    switch_model(&r, to);
    run_prompt(&r, "MOCK_STEPS=[[[\"LS\",{}]]]", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    JVal *req = check_requests(&r, 2);
    char *res = results_of(&r, req), *all = j_dump(req);
    CHECK(strstr(res, "SEEN-BEFORE"));
    CHECK(count(res, "\n") >= 3);
    CHECK(strstr(all, "missing.txt"));
    free(res); free(all); j_free(req);
    switch_model(&r, from);             /* and back again */
    run_prompt(&r, "hello", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    req = check_requests(&r, 1);
    all = j_dump(req);
    CHECK(strstr(all, "SEEN-BEFORE"));
    free(all); j_free(req);
    mgr_free(&r.mgr);
}

static void test_dialect(int anthropic) {
    fprintf(stderr, "-- %s dialect\n", anthropic ? "anthropic" : "openai");
    Run r;
    char prompt[1200];

    /* Read, then Edit, then the final answer */
    put(proj, "notes.txt", "alpha\nbeta\ngamma\n");
    run_init(&r, anthropic);
    run_open(&r);
    snprintf(prompt, sizeof prompt, "MOCK_STEPS=[[[\"Read\",{\"file_path\":\"%s/notes.txt\"}]],"
             "[[\"Edit\",{\"file_path\":\"notes.txt\",\"old_string\":\"beta\","
             "\"new_string\":\"delta\"}]]]", proj);
    run_prompt(&r, prompt, 1, NULL);
    CHECK(r.a->status == AG_DONE);
    CHECK(strstr(last_text(&r), "final turn"));
    char *f = get("notes.txt");
    CHECK(!strcmp(f, "alpha\ndelta\ngamma\n"));
    free(f);
    JVal *req = check_requests(&r, 3);
    char *res = results_of(&r, req);
    /* the mock's ids hold the prompt's position: a system message shifts it */
    CHECK(!strcmp(res, anthropic
        ? "toolu_0_0_0|0|     1\talpha\n     2\tbeta\n     3\tgamma\n\ntoolu_0_1_0|0|Done (no output).\n"
        : "toolu_1_0_0|0|     1\talpha\n     2\tbeta\n     3\tgamma\n\ntoolu_1_1_0|0|Done (no output).\n"));
    char *all = j_dump(req);
    CHECK(strstr(all, "PROJECT-RULE"));
    CHECK(!anthropic || strstr(all, "Working on it."));
    const char *dump = getenv("FDX_WIRE_OUT");
    if (dump) {
        char name[64];
        snprintf(name, sizeof name, "wire-%s.json", anthropic ? "anthropic" : "openai");
        put(dump, name, all);
    }
    free(all); free(res); j_free(req);

    /* several calls in one turn: success, failures, bad arguments, unknown
     * tool, paths outside the project (which nobody allows); one result each,
     * in call order */
    char *lnk = path_join(proj, "out.txt");
    put(proj, "../secret.txt", "OUTSIDE-SECRET\n");
    CHECK(symlink("../secret.txt", lnk) == 0);
    run_prompt(&r, "MOCK_STEPS=[[[\"Read\",{\"file_path\":\"notes.txt\",\"offset\":2,\"limit\":1}],"
               "[\"Read\",{\"file_path\":\"missing.txt\"}],[\"Read\",{\"file_path\":\"/etc/passwd\"}],"
               "[\"Read\",{\"file_path\":\"out.txt\"}],[\"Read\",\"{\\\"file_path\\\": \\\"no\"],"
               "[\"Edit\",{\"file_path\":\"notes.txt\"}],[\"Glob\",{\"pattern\":\"*\"}],"
               "[\"Write\",{\"file_path\":\"notes.txt\",\"content\":\"new\\n\"}],"
               "[\"Grep\",{\"pattern\":\"PROJECT-\"}],[\"Grep\",{\"pattern\":\"OUTSIDE\"}],"
               "[\"LS\",{}]]]", 0, NULL);
    CHECK(r.a->status == AG_DONE);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    const char *want[] = { "_0|0|     2\tdelta\n\n(more lines follow: continue with offset 3)",
        "_1|1|", "_2|1|Operation denied", "_3|1|Operation denied", "_4|1|the tool arguments",
        "_5|1|Edit: missing required argument 'old_string'", "_6|0|",
        "_7|0|", "_8|0|CLAUDE.md", "_9|0|no matches", "_10|0|CLAUDE.md" };
    const char *at = res;
    for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
        const char *hit = strstr(at, want[i]);
        CHECK(hit != NULL);
        if (hit) at = hit;
        else fprintf(stderr, "   missing %s in:\n%s\n", want[i], res);
    }
    CHECK(!strstr(res, "_6|1|"));
    CHECK(!strstr(res, "OUTSIDE-SECRET"));
    f = get("notes.txt");
    CHECK(!strcmp(f, "new\n"));      /* Write replaces an existing file */
    free(f); free(res); j_free(req);
    /* with a yes for the session: asked once for a file, by whatever name */
    CHECK(run_prompt_allow_always(&r, "MOCK_STEPS=[[[\"Read\",{\"file_path\":\"out.txt\"}],[\"Read\",{\"file_path\":\"../secret.txt\"}]],"
                                      "[[\"Grep\",{\"pattern\":\"OUTSIDE\",\"path\":\"out.txt\"}]]]") == 1);
    req = check_requests(&r, 3);
    res = results_of(&r, req);
    CHECK(count(res, "     1\tOUTSIDE-SECRET") == 2);
    free(res);
    j_free(req);
    unlink(lnk);
    del(proj, "../secret.txt");
    free(lnk);
    mgr_free(&r.mgr);

    /* approvals: every write and command asks; a denial is a paired error */
    run_init(&r, anthropic);
    r.cfg.auto_approve_writes = 0;
    r.cfg.auto_approve_reads = 0;
    run_open(&r);
    const char *gated = "MOCK_STEPS=[[[\"Write\",{\"file_path\":\"w.txt\",\"content\":\"x\"}],"
        "[\"Bash\",{\"command\":\"echo hi > b.txt\"}],[\"Edit\",{\"file_path\":\"notes.txt\","
        "\"old_string\":\"new\",\"new_string\":\"y\"}],[\"Read\",{\"file_path\":\"notes.txt\"}]]]";
    CHECK(run_prompt(&r, gated, 0, NULL) == 4);
    f = get("w.txt"); CHECK(!strcmp(f, "<missing>")); free(f);
    f = get("b.txt"); CHECK(!strcmp(f, "<missing>")); free(f);
    f = get("notes.txt"); CHECK(!strcmp(f, "new\n")); free(f);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    CHECK(count(res, "|1|Operation denied by the user.") == 4);
    free(res); j_free(req);
    /* the note typed on "No" is handed back to the model, not dropped */
    CHECK(run_prompt_deny_with_comment(&r, "MOCK_STEPS=[[[\"LS\",{\"path\":\".\"}]]]",
                                       "use notes.txt instead") == 1);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    CHECK(strstr(res, "Operation denied by the user. User feedback: use notes.txt instead"));
    free(res); j_free(req);
    /* session scope: "don't ask again" resolves the identical call silently */
    CHECK(run_prompt_allow_always(&r, "MOCK_STEPS=[[[\"Write\",{\"file_path\":\"s.txt\",\"content\":\"x\"}]]]") == 1);
    req = check_requests(&r, 2); j_free(req);
    CHECK(run_prompt(&r, "MOCK_STEPS=[[[\"Write\",{\"file_path\":\"s.txt\",\"content\":\"x\"}]]]", 0, NULL) == 0);
    req = check_requests(&r, 2); j_free(req);
    /* a missing capability denies without asking */
    r.a->caps = CAP_READ;
    CHECK(run_prompt(&r, "MOCK_STEPS=[[[\"Bash\",{\"command\":\"echo hi > b.txt\"}]]]", 1, NULL) == 0);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    CHECK(strstr(res, "|1|denied: agent"));
    free(res); j_free(req);
    mgr_free(&r.mgr);

    /* cancel while the first of two calls runs, then a new prompt */
    run_init(&r, anthropic);
    r.cfg.auto_approve_commands = 1;
    run_open(&r);
    run_prompt(&r, "MOCK_STEPS=[[[\"Bash\",{\"command\":\"touch started; sleep 20\"}],"
               "[\"Write\",{\"file_path\":\"after.txt\",\"content\":\"x\"}]]]", 1, "started");
    CHECK(r.a->status == AG_STOPPED);
    f = get("after.txt"); CHECK(!strcmp(f, "<missing>")); free(f);
    del(proj, "started");
    run_prompt(&r, "MOCK_STEPS=[[[\"Bash\",{\"command\":\"echo partial; exit 3\"}]]]", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    req = check_requests(&r, 3);
    res = results_of(&r, req);
    CHECK(count(res, "|1|Cancelled by the user") == 2);
    CHECK(strstr(res, "|1|partial\n(exit 3)"));
    free(res); j_free(req);
    /* the failure output is kept in the transcript detail, not just sent
     * back to the model */
    int saw_partial = 0;
    for (size_t i = 0; i < r.a->conv.n; i++) {
        Msg *m = r.a->conv.msgs[i];
        if (m->type == MSG_ACTIVITY && m->act.status == ACT_FAIL &&
            m->act.detail && strstr(m->act.detail, "partial"))
            saw_partial = 1;
    }
    CHECK(saw_partial);
    mgr_free(&r.mgr);

    /* step limit: a clear message, and the history can be continued */
    run_init(&r, anthropic);
    r.cfg.max_iterations = 2;
    run_open(&r);
    run_prompt(&r, "MOCK_STEPS=[[[\"LS\",{}]],[[\"LS\",{}]],[[\"LS\",{}]]]", 1, NULL);
    CHECK(r.a->status == AG_FAILED);
    CHECK(strstr(last_text(&r), "Stopped after 2 steps"));
    run_prompt(&r, "MOCK_STEPS=[[[\"LS\",{}]]]", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    req = check_requests(&r, 4);
    j_free(req);
    mgr_free(&r.mgr);

    /* a permanent failure shows the server's message */
    run_init(&r, anthropic);
    run_open(&r);
    run_prompt(&r, anthropic ? "MOCK_FAULT=400x1" : "MOCK_FAULT=400x1:ra=0", 1, NULL);
    CHECK(r.a->status == AG_FAILED);
    CHECK(strstr(last_text(&r), "injected mock fault 400"));
    run_prompt(&r, "hello", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    j_free(check_requests(&r, 2));
    mgr_free(&r.mgr);

    /* auto-compaction: a long history in a small window is summarized
     * before the next request, and the session keeps working */
    run_init(&r, anthropic);
    r.cfg.context_window = 4000;
    r.cfg.autocompact_pct = 50;
    run_open(&r);
    char *big = xmalloc(12001);
    memset(big, 'x', 12000);
    big[12000] = 0;
    run_prompt(&r, big, 1, NULL);
    CHECK(r.a->status == AG_DONE);
    run_prompt(&r, big, 1, NULL);
    CHECK(r.a->status == AG_DONE);
    free(big);
    JVal *ar[8];
    size_t an = requests(ar, 8);
    CHECK(an == 3);                 /* first main, summary, second main */
    for (size_t i = 0; i < an; i++) j_free(ar[i]);
    JVal *cst = j_obj();
    provider_context_stats(r.a->prov, cst);
    CHECK(j_as_long(j_obj_get(cst, "compactions"), 0) > 0);
    /* /context reports the usage the mock endpoint actually sent */
    CHECK(j_as_long(j_obj_get(cst, "input_tokens"), 0) == 61);
    CHECK(j_as_long(j_obj_get(cst, "history_messages"), 0) < 8);
    CHECK(j_as_long(j_obj_get(cst, "context_window"), 0) == 4000);
    j_free(cst);
    mgr_free(&r.mgr);
}

/* ---- provider history operations (/clear, /compact, /context) ---- */

/* Drop every request logged so far. */
static void drain_requests(void) {
    JVal *v[64];
    size_t n = requests(v, 64);
    for (size_t i = 0; i < n; i++) j_free(v[i]);
}

/* Every tool call in `msgs` has exactly one result (the mock server also
 * rejects a request that violates this, so a mismatch would fail the run). */
static void check_tool_pairs(JVal *msgs) {
    int uses = 0, results = 0;
    for (size_t i = 0; i < j_arr_len(msgs); i++) {
        JVal *m = j_arr_get(msgs, i);
        JVal *content = j_obj_get(m, "content");
        if (!strcmp(j_as_str(j_obj_get(m, "role"), ""), "tool")) results++;
        JVal *calls = j_obj_get(m, "tool_calls");
        if (calls && calls->t == J_ARR) uses += (int)calls->n;
        for (size_t k = 0; content && content->t == J_ARR && k < content->n; k++) {
            const char *type = j_as_str(j_obj_get(content->items[k], "type"), "");
            if (!strcmp(type, "tool_use")) uses++;
            else if (!strcmp(type, "tool_result")) results++;
        }
    }
    CHECK(uses == results);
}

/* A message sent while a tool runs is in the next request, behind the tool's
 * result, and does not run a second time afterwards. */
static void test_message_between_steps(int anthropic) {
    fprintf(stderr, "-- message between steps, %s\n", anthropic ? "anthropic" : "openai");
    Run r;
    run_init(&r, anthropic);
    run_open(&r);
    drain_requests();
    del(proj, "started");
    char *flag = path_join(proj, "started");
    agent_push_queue(r.a, "MOCK_STEPS=[[[\"Bash\",{\"command\":\"touch started && sleep 0.4\"}]]]");
    engine_start(&r.mgr, r.a);
    int64_t end = now_ms() + 30000;
    int sent = 0;
    while (r.a->thread_state != 2 && now_ms() < end) {
        pthread_mutex_lock(&r.a->mx);
        int waiting = r.a->req && !r.a->req->resolved;
        if (!sent && fs_exists(flag)) {
            agent_push_queue(r.a, "use the blue one");
            agent_push_queue(r.a, "see \x01" "FDXIMG:image/png:aGVsbG8=\x01");
            sent = 1;
        }
        pthread_mutex_unlock(&r.a->mx);
        if (waiting) agent_resolve_approval(r.a, 1, 0);
        msleep(5);
    }
    CHECK(sent && r.a->thread_state == 2 && r.a->status == AG_DONE);
    CHECK(r.a->nq == 0);
    mgr_reap_finished(&r.mgr);

    JVal *req = check_requests(&r, 2);
    JVal *msgs = j_obj_get(req, "messages");
    size_t n = j_arr_len(msgs);
    char *all = j_dump(req);
    CHECK(count(all, "use the blue one") == 1 && count(all, "aGVsbG8=") == 1);
    free(all);
    if (anthropic) {
        JVal *last = j_obj_get(j_arr_get(msgs, n - 1), "content");
        CHECK(j_arr_len(last) == 5);     /* result, text, text + image + text */
        CHECK(!strcmp(j_as_str(j_obj_get(j_arr_get(last, 0), "type"), ""), "tool_result"));
        CHECK(strstr(j_as_str(j_obj_get(j_arr_get(last, 1), "text"), ""),
                     "while you were working:\n\nuse the blue one\n\nCarry on") != NULL);
        CHECK(!strcmp(j_as_str(j_obj_get(j_arr_get(last, 3), "type"), ""), "image"));
    } else {
        CHECK(!strcmp(j_as_str(j_obj_get(j_arr_get(msgs, n - 3), "role"), ""), "tool"));
        CHECK(strstr(j_as_str(j_obj_get(j_arr_get(msgs, n - 2), "content"), ""),
                     "while you were working:\n\nuse the blue one\n\nCarry on") != NULL);
        CHECK(!strcmp(j_as_str(j_obj_get(j_arr_get(msgs, n - 1), "role"), ""), "user"));
    }
    j_free(req);
    free(flag);
    mgr_free(&r.mgr);
}

/* A message accepted at any moment is answered, also when it comes just as the
 * agent finishes. */
static void test_message_at_the_end(void) {
    fprintf(stderr, "-- message while the agent finishes\n");
    Run r;
    run_init(&r, 1);
    run_open(&r);
    drain_requests();
    enum { N = 60 };
    for (int i = 0; i < N; i++) {
        char text[32];
        snprintf(text, sizeof text, "number %d", i);
        pthread_mutex_lock(&r.a->mx);
        int busy = r.a->status == AG_WORKING;
        agent_push_queue(r.a, text);
        pthread_mutex_unlock(&r.a->mx);
        if (!busy) { mgr_reap_finished(&r.mgr); engine_start(&r.mgr, r.a); }
        msleep(i % 7);
    }
    int64_t end = now_ms() + 20000;
    while ((r.a->thread_state == 1 || r.a->nq) && now_ms() < end) msleep(5);
    CHECK(r.a->nq == 0 && r.a->thread_state == 2);
    mgr_reap_finished(&r.mgr);
    JVal *v[N + 4];
    size_t n = requests(v, N + 4);
    CHECK(n == N);
    for (size_t i = 0; i < n; i++) j_free(v[i]);
    mgr_free(&r.mgr);
}

/* The window of today's models, the size at which "auto" compacts, and the model
 * of a subagent and of small requests. Nothing is sent. */
static void test_models_of_today(void) {
    fprintf(stderr, "-- models, windows, subagent models\n");
    static const struct { const char *base, *model; long window, full; } W[] = {
        { "", "claude-opus-5-6", 1000000, 367000 }, { "", "default", 1000000, 367000 },
        { "https://api.anthropic.com/", "claude-sonnet-5", 1000000, 367000 },
        { "", "claude-sonnet-4-6", 200000, 170000 }, { "", "claude-opus-4-8", 1000000, 367000 },
        { "http://127.0.0.1:1", "claude-opus-5-6", 200000, 170000 },
    };
    Config *c = calloc(1, sizeof *c);
    for (size_t i = 0; i < sizeof W / sizeof *W; i++) {
        config_defaults(c);
        snprintf(c->provider, sizeof c->provider, "anthropic");
        snprintf(c->default_model, sizeof c->default_model, "%s", W[i].model);
        snprintf(c->provider_base_url, sizeof c->provider_base_url, "%s", W[i].base);
        for (int own = 0; own < 2; own++) {
            if (own) { c->context_window = 1000000; c->context_window_set = 1; }   /* the person knows better */
            Provider *p = provider_http_new(c);
            JVal *st = j_obj();
            provider_context_stats(p, st);
            CHECK(j_as_long(j_obj_get(st, "context_window"), 0) == (own ? 1000000 : W[i].window));
            CHECK(j_as_long(j_obj_get(st, "autocompact_threshold"), 0) == (own ? 967000 : W[i].full));
            j_free(st);
            p->free(p);
        }
    }
    config_defaults(c);
    snprintf(c->provider, sizeof c->provider, "anthropic");
    snprintf(c->default_model, sizeof c->default_model, "claude-opus-4-7");
    AgentDef own = { .name = "own", .source = AGENT_SRC_USER }, look = { .name = "Explore", .source = AGENT_SRC_BUILTIN };
    static const struct { const char *field; int inherit; const char *env, *force, *want, *want_look; } M[] = {
        { NULL, 0, NULL, NULL, NULL, NULL }, { "haiku", 0, NULL, NULL, "claude-haiku-5-5", NULL },
        { "opus", 0, NULL, NULL, NULL, NULL },                       /* the Opus that is there */
        { "claude-opus-5-5", 0, NULL, NULL, "claude-opus-5-5", NULL },
        { NULL, 0, "sonnet", NULL, "claude-sonnet-5-6", NULL }, { NULL, 1, "sonnet", NULL, NULL, NULL },
        { "haiku", 0, "sonnet", NULL, "claude-haiku-5-5", NULL }, { NULL, 0, "inherit", NULL, NULL, NULL },
        { "haiku", 1, "fable", "1", "claude-fable-5-2", "claude-fable-5-2" },
        { "haiku", 0, NULL, "1", "claude-opus-4-7", "claude-opus-4-7" },
    };
    for (size_t i = 0; i < sizeof M / sizeof *M; i++) {
        char why[200] = "";
        own.model = (char *)M[i].field;
        own.inherit = M[i].inherit;
        if (M[i].env) setenv("CLAUDE_CODE_SUBAGENT_MODEL", M[i].env, 1);
        if (M[i].force) setenv("CLAUDE_CODE_SUBAGENT_MODEL_FORCE", M[i].force, 1);
        char *a = engine_subagent_model(c, &own, NULL, c->default_model, why, sizeof why);
        char *b = engine_subagent_model(c, &look, NULL, c->default_model, why, sizeof why);
        if (!M[i].want ? a != NULL : !a || strcmp(a, M[i].want)) { fprintf(stderr, "case %zu: %s\n", i, a ? a : "-"); CHECK(!"the model of an own agent"); }
        if (!M[i].want_look ? b != NULL : !b || strcmp(b, M[i].want_look)) { fprintf(stderr, "case %zu: %s\n", i, b ? b : "-"); CHECK(!"the model of Explore"); }
        free(a); free(b);
        unsetenv("CLAUDE_CODE_SUBAGENT_MODEL");
        unsetenv("CLAUDE_CODE_SUBAGENT_MODEL_FORCE");
    }
    char *small = engine_small_model(c);
    CHECK(!strcmp(small, "claude-haiku-5-5"));
    free(small);
    snprintf(c->provider_base_url, sizeof c->provider_base_url, "http://127.0.0.1:1");
    small = engine_small_model(c);                  /* a gateway may not have it */
    CHECK(!strcmp(small, "claude-opus-4-7"));
    free(small);
    setenv("CLAUDE_CODE_DISABLE_1M_CONTEXT", "1", 1);
    small = engine_small_model(c);
    CHECK(!strcmp(small, "claude-opus-4-7"));
    free(small);
    unsetenv("CLAUDE_CODE_DISABLE_1M_CONTEXT");
    setenv("ANTHROPIC_DEFAULT_HAIKU_MODEL", "my-small", 1);
    small = engine_small_model(c);
    CHECK(!strcmp(small, "my-small"));
    free(small);
    unsetenv("ANTHROPIC_DEFAULT_HAIKU_MODEL");
    free(c);
}

static void test_history_ops(int anthropic) {
    Run r;
    JVal *reqs[8];

    /* the model catalog supplies the context limit; an explicit
     * [agent] context_window overrides it */
    run_init(&r, anthropic);
    snprintf(r.cfg.default_model, sizeof r.cfg.default_model, "claude-opus-5-5");
    r.cfg.context_window = 1234;
    r.cfg.context_window_set = 0;
    run_open(&r);
    JVal *lim = j_obj();
    provider_context_stats(r.a->prov, lim);
    CHECK(j_as_long(j_obj_get(lim, "context_window"), 0) == 200000);
    j_free(lim);
    mgr_free(&r.mgr);

    run_init(&r, anthropic);
    snprintf(r.cfg.default_model, sizeof r.cfg.default_model, "claude-opus-5-5");
    r.cfg.context_window = 4321;
    r.cfg.context_window_set = 1;
    run_open(&r);
    lim = j_obj();
    provider_context_stats(r.a->prov, lim);
    CHECK(j_as_long(j_obj_get(lim, "context_window"), 0) == 4321);
    j_free(lim);
    mgr_free(&r.mgr);

    /* /compact: the model writes the summary, recent complete turns stay,
     * and the old turns (with their tool pairs) are gone */
    run_init(&r, anthropic);
    run_open(&r);
    run_prompt(&r, "MOCK_STEPS=[[[\"LS\",{}]]]", 1, NULL);
    run_prompt(&r, "second-beta", 1, NULL);
    drain_requests();
    JVal *st = j_obj();
    CHECK(provider_compact(r.a->prov, NULL, st) == 0);
    CHECK(j_as_bool(j_obj_get(st, "compacted"), 0));
    CHECK(j_as_str(j_obj_get(st, "summary"), "")[0]);
    CHECK(j_as_long(j_obj_get(st, "dropped_messages"), 0) > 0);
    j_free(st);
    run_prompt(&r, "third-gamma", 1, NULL);
    size_t n = requests(reqs, 8);
    CHECK(n == 2);                     /* summary request + main request */
    JVal *q = reqs[n - 1];
    JVal *msgs = j_obj_get(q, "messages");
    size_t start = anthropic ? 0 : 1;
    const char *first = j_as_str(j_obj_get(j_arr_get(msgs, start), "content"), "");
    CHECK(strstr(first, "local mock") != NULL);   /* the summary, not a prompt */
    char *dump = j_dump(q);
    CHECK(!strstr(dump, "MOCK_STEPS"));
    check_tool_pairs(msgs);
    free(dump);
    for (size_t i = 0; i < n; i++) j_free(reqs[i]);
    mgr_free(&r.mgr);

    /* /clear: the next request holds only the new prompt */
    run_init(&r, anthropic);
    run_open(&r);
    run_prompt(&r, "before-clear", 1, NULL);
    drain_requests();
    CHECK(r.a->prov->reset != NULL);
    CHECK(r.a->prov->reset(r.a->prov) == 0);
    run_prompt(&r, "after-clear", 1, NULL);
    n = requests(reqs, 8);
    CHECK(n == 1);
    q = reqs[0];
    msgs = j_obj_get(q, "messages");
    dump = j_dump(q);
    CHECK(strstr(dump, "after-clear") != NULL);
    CHECK(strstr(dump, "before-clear") == NULL);
    CHECK(j_arr_len(msgs) == (anthropic ? 1u : 2u));   /* (+ system for openai) */
    free(dump);
    j_free(q);
    mgr_free(&r.mgr);

    /* a failed or empty summary leaves the history byte-identical */
    run_init(&r, anthropic);
    run_open(&r);
    run_prompt(&r, "keep-me-1", 1, NULL);
    run_prompt(&r, "keep-me-2", 1, NULL);
    drain_requests();
    JVal *c0 = j_obj();
    provider_context_stats(r.a->prov, c0);
    long hm = j_as_long(j_obj_get(c0, "history_messages"), 0);
    j_free(c0);

    st = j_obj();
    CHECK(provider_compact(r.a->prov, anthropic ? "MOCK_FAULT=418x1" : "MOCK_FAULT=418x1:ra=0", st) == 0);
    CHECK(!j_as_bool(j_obj_get(st, "compacted"), 0));
    CHECK(j_as_str(j_obj_get(st, "error"), "")[0]);
    j_free(st);

    st = j_obj();
    CHECK(provider_compact(r.a->prov, "MOCK_EMPTY_SUMMARY", st) == 0);
    CHECK(!j_as_bool(j_obj_get(st, "compacted"), 0));
    CHECK(strstr(j_as_str(j_obj_get(st, "error"), ""), "empty summary"));
    j_free(st);

    JVal *c1 = j_obj();
    provider_context_stats(r.a->prov, c1);
    CHECK(j_as_long(j_obj_get(c1, "history_messages"), 0) == hm);
    j_free(c1);

    run_prompt(&r, "after-fail", 1, NULL);
    n = requests(reqs, 8);
    CHECK(n == 3);                    /* failed summary, empty summary, main */
    q = reqs[n - 1];
    dump = j_dump(q);
    CHECK(strstr(dump, "keep-me-1") && strstr(dump, "keep-me-2"));
    free(dump);
    for (size_t i = 0; i < n; i++) j_free(reqs[i]);
    mgr_free(&r.mgr);
}

/* SessionStart hooks speak to the model once, in front of the first prompt,
 * and again after /clear; the person sees only what they typed. */
static void test_session_start_hook(int anthropic) {
    fprintf(stderr, "-- SessionStart hook, %s\n", anthropic ? "anthropic" : "openai");
    Run r;
    run_init(&r, anthropic);
    static const char block[] =
        "{\"SessionStart\":[{\"matcher\":\"\",\"hooks\":[{\"type\":\"command\",\"command\":\"echo started by $FDX_TEST_WHO\"}]}]}";
    setenv("FDX_TEST_WHO", "the hook", 1);
    JVal *groups = j_parse(block, strlen(block));
    hooks_parse(&r.cfg.hooks, groups, HOOK_SRC_USER);
    CHECK(r.cfg.hooks.n == 1);
    j_free(groups);
    run_open(&r);
    Engine eng;
    char err[256];
    CHECK(engine_init(&eng, &r.mgr, &r.cfg, "starthk1", proj, err, sizeof err) == 0);
    eng.start_source = "startup";
    drain_requests();

    run_prompt(&r, "first words", 1, NULL);
    run_prompt(&r, "second words", 1, NULL);
    JVal *req = check_requests(&r, 2);
    char *all = j_dump(req);
    CHECK(count(all, "started by the hook") == 1);
    CHECK(strstr(all, "</system-reminder>\\n\\nfirst words") != NULL);
    CHECK(strstr(all, "\"second words\"") != NULL);
    free(all);
    j_free(req);
    for (size_t i = 0; i < r.a->conv.n; i++)
        if (r.a->conv.msgs[i]->type == MSG_USER)
            CHECK(!strstr(r.a->conv.msgs[i]->text, "started by"));

    eng.start_source = "clear";
    run_prompt(&r, "third words", 1, NULL);
    req = check_requests(&r, 1);
    all = j_dump(req);
    CHECK(count(all, "started by the hook") == 2);
    free(all);
    j_free(req);

    engine_free(&eng);
    mgr_free(&r.mgr);
    unsetenv("FDX_TEST_WHO");
}

/* Consecutive reads consolidate into one row even when one fails. */
static void test_consolidated_reads(void) {
    fprintf(stderr, "-- consolidated read batch\n");
    Run r;
    put(proj, "notes.txt", "SEEN\n");
    run_init(&r, 1);
    run_open(&r);
    run_prompt(&r, "MOCK_STEPS=[[[\"Read\",{\"file_path\":\"notes.txt\"}],"
               "[\"Read\",{\"file_path\":\"missing.txt\"}]]]", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    int activity_rows = 0, consolidated = 0;
    for (size_t i = 0; i < r.a->conv.n; i++) {
        Msg *m = r.a->conv.msgs[i];
        if (m->type != MSG_ACTIVITY) continue;
        activity_rows++;
        if (m->act.summary && strstr(m->act.summary, "Read 2 files") &&
            strstr(m->act.summary, "1 failed") && m->act.status == ACT_FAIL &&
            m->act.detail && strstr(m->act.detail, "cannot read file"))
            consolidated = 1;
    }
    CHECK(activity_rows == 1);
    CHECK(consolidated);
    mgr_free(&r.mgr);
}

/* An image marker from the session transport becomes a real image content
 * block/part in both dialects, never literal marker text. */
static void test_image_blocks(int anthropic) {
    fprintf(stderr, "-- image blocks, %s\n", anthropic ? "anthropic" : "openai");
    Run r;
    run_init(&r, anthropic);
    run_open(&r);
    drain_requests();
    run_prompt(&r, "see \x01" "FDXIMG:image/png:aGVsbG8=\x01", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    JVal *req = check_requests(&r, 1);
    char *all = j_dump(req);
    CHECK(strstr(all, "FDXIMG") == NULL);
    CHECK(strstr(all, "aGVsbG8=") != NULL);
    if (anthropic) {
        CHECK(strstr(all, "\"type\":\"image\"") != NULL);
        CHECK(strstr(all, "\"media_type\":\"image/png\"") != NULL);
    } else {
        CHECK(strstr(all, "\"type\":\"image_url\"") != NULL);
        CHECK(strstr(all, "data:image/png;base64,aGVsbG8=") != NULL);
    }
    free(all);
    j_free(req);
    mgr_free(&r.mgr);
}

/* ---- MCP tools ---- */

static int bridge_call(void *ud, const char *tool, const char *args,
                       volatile int *cancel, char **out, char *err, size_t errn) {
    return mcp_call_tool_cancel(ud, tool, args, cancel, out, err, errn);
}
static JVal *bridge_tools(void *ud) { return mcp_tools_json(ud); }

static int offers(JVal *req, const char *tool) {
    char *tools = j_dump(j_obj_get(req, "tools")), name[160];
    snprintf(name, sizeof name, "\"name\":\"%s\"", tool);
    int n = count(tools, name);
    free(tools);
    return n;
}

/* A real stdio server: the model sees its tools, a call passes the approval
 * gate and reaches the server, and the answer reaches the model. */
static void test_mcp_tools(int anthropic) {
    fprintf(stderr, "-- mcp tools, %s\n", anthropic ? "anthropic" : "openai");
    char settings[900], err[256] = "";
    char *server_py = xstrdup(script), *slash = strstr(server_py, "tools/mock_");
    CHECK(slash != NULL);
    if (slash) *slash = 0;
    snprintf(settings, sizeof settings,
             "{\"mcpServers\":{\"fix\":{\"command\":\"python3\",\"args\":"
             "[\"%stests/fixtures/mcp_test_server.py\"]}}}", server_py);
    free(server_py);
    char *dir = path_join(proj, ".fdx");
    fs_mkdir_p(dir);
    put(dir, "settings.json", settings);

    McpSet *mcp = mcp_set_new();
    CHECK(mcp_config_load(mcp, proj) == 1);
    CHECK(mcp_discover(mcp, 5000) == 3);

    Run r;
    run_init(&r, anthropic);
    /* a tool that is denied anyway is not offered */
    CHECK(config_perm_add(&r.cfg.perm_deny, "mcp__fix__tool_2", PERM_SRC_RUNTIME) == 0);
    run_open(&r);
    Engine eng;
    char eerr[256];
    CHECK(engine_init(&eng, &r.mgr, &r.cfg, "mcploop1", proj, eerr, sizeof eerr) == 0);
    engine_set_mcp(&eng, bridge_call, bridge_tools, mcp);
    drain_requests();

    int asked = run_prompt(&r, "MOCK_STEPS=[[[\"mcp__fix__tool_0\",{\"x\":\"hello\"}]],"
                               "[[\"mcp__fix__tool_1\",{\"error\":true}]]]", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    CHECK(asked == 2);
    JVal *req = check_requests(&r, 3);
    CHECK(offers(req, "mcp__fix__tool_0") == 1 && offers(req, "mcp__fix__tool_2") == 0);
    char *res = results_of(&r, req);
    CHECK(strstr(res, "|0|called tool_0 {\"x\": \"hello\"}") != NULL);
    CHECK(strstr(res, "|1|") && strstr(res, "tool exploded"));
    free(res);
    j_free(req);

    /* a refused call never reaches the server */
    CHECK(run_prompt(&r, "MOCK_STEPS=[[[\"mcp__fix__tool_0\",{\"x\":\"no\"}]]]", 0, NULL) == 1);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    CHECK(!strstr(res, "called tool_0 {\"x\": \"no\"}"));
    free(res);
    j_free(req);

    /* the next prompt follows a server that was switched off, and on again */
    CHECK(mcp_set_disabled(mcp, "fix", 1, 5000, err, sizeof err) == 0);
    run_prompt(&r, "hello", 1, NULL);
    req = check_requests(&r, 1);
    CHECK(offers(req, "mcp__fix__tool_0") == 0 && offers(req, "Bash") == 1);
    j_free(req);
    CHECK(mcp_set_disabled(mcp, "fix", 0, 5000, err, sizeof err) == 0);
    run_prompt(&r, "hello", 1, NULL);
    req = check_requests(&r, 1);
    CHECK(offers(req, "mcp__fix__tool_0") == 1);
    j_free(req);

    r.mgr.eng = NULL;
    r.a->eng = NULL;
    engine_free(&eng);
    mgr_free(&r.mgr);
    mcp_set_free(mcp);
    del(dir, "settings.json");
    free(dir);
}

/* NotebookEdit is a file edit like the others: the project path (also when the
 * model sends it absolute) is what rules, /undo and /diff see. */
static void test_notebook_tool(int anthropic) {
    static const char NB[] = "{\n \"cells\": [\n  {\n   \"cell_type\": \"raw\",\n   \"id\": \"c1\",\n"
                             "   \"metadata\": {},\n   \"source\": []\n  }\n ],\n \"metadata\": {},\n"
                             " \"nbformat\": 4,\n \"nbformat_minor\": 5\n}\n";
    const char *deny[] = { "Edit(locked/*)", "NotebookEdit(locked/*)" };
    char *dir = path_join(proj, "locked"), steps[2048];
    fs_mkdir_p(dir);
    put(dir, "a.ipynb", NB);
    put(proj, "b.ipynb", NB);
    char *link = path_join(proj, "link.ipynb");
    CHECK(symlink("locked/a.ipynb", link) == 0);
    Run r;
    run_init(&r, anthropic);
    CHECK(config_perm_add(&r.cfg.perm_deny, deny[anthropic], PERM_SRC_RUNTIME) == 0);
    run_open(&r);
    drain_requests();
    snprintf(steps, sizeof steps,
             "MOCK_STEPS=[[[\"NotebookEdit\",{\"notebook_path\":\"locked/a.ipynb\",\"cell_id\":\"c1\",\"new_source\":\"x\"}],"
             "[\"NotebookEdit\",{\"notebook_path\":\"%s/b.ipynb\",\"cell_id\":\"c1\",\"new_source\":\"x\"}],"
             "[\"NotebookEdit\",{\"notebook_path\":\"x/../locked/a.ipynb\",\"cell_id\":\"c1\",\"new_source\":\"x\"}],"
             "[\"NotebookEdit\",{\"notebook_path\":\"link.ipynb\",\"cell_id\":\"c1\",\"new_source\":\"x\"}],"
             "[\"NotebookEdit\",{\"notebook_path\":\"b.ipynb\",\"cell_id\":\"c9\",\"new_source\":\"y\"}]]]", proj);
    CHECK(run_prompt(&r, steps, 1, NULL) == 0);
    JVal *req = check_requests(&r, 2);
    char *res = results_of(&r, req);
    CHECK(count(res, "Operation denied by a permission rule.") == 3);
    CHECK(strstr(res, "Replaced the source of cell 0.") != NULL);
    CHECK(strstr(res, "no cell with id 'c9'") != NULL);
    free(res);
    j_free(req);
    char *f = get("locked/a.ipynb");
    CHECK(!strcmp(f, NB));
    free(f);
    f = get("b.ipynb");
    CHECK(strstr(f, "\"source\": [\n    \"x\"\n   ]") != NULL);
    free(f);
    CHECK(r.a->nch == 1 && !strcmp(r.a->changes[0].path, "b.ipynb") &&
          !strcmp(r.a->changes[0].before, NB));
    mgr_free(&r.mgr);
    del(dir, "a.ipynb");
    del(proj, "b.ipynb");
    unlink(link);
    free(link);
    free(dir);
}

/* A deny rule for Edit covers the names the model's Edit call runs under. */
static void test_edit_rules(int anthropic) {
    char *dir = path_join(proj, "locked");
    fs_mkdir_p(dir);
    put(dir, "a.txt", "old old\n");
    Run r;
    run_init(&r, anthropic);
    CHECK(config_perm_add(&r.cfg.perm_deny, "Edit(locked/*)", PERM_SRC_RUNTIME) == 0);
    run_open(&r);
    drain_requests();
    CHECK(run_prompt(&r, "MOCK_STEPS=[[[\"Edit\",{\"file_path\":\"locked/a.txt\","
                         "\"old_string\":\"old old\",\"new_string\":\"x\"}],"
                         "[\"Edit\",{\"file_path\":\"locked/a.txt\",\"replace_all\":true,"
                         "\"old_string\":\"old\",\"new_string\":\"y\"}]]]", 1, NULL) == 0);
    JVal *req = check_requests(&r, 2);
    char *res = results_of(&r, req);
    CHECK(count(res, "|1|Operation denied by a permission rule.") == 2);
    free(res);
    j_free(req);
    char *f = get("locked/a.txt");
    CHECK(!strcmp(f, "old old\n"));
    free(f);
    mgr_free(&r.mgr);
    del(dir, "a.txt");
    free(dir);
}

/* ---- skills ---- */

static void put_skill(const char *name, const char *text) {
    char *dir = xstrdupf("%s/.fdx/skills/%s", proj, name);
    fs_mkdir_p(dir);
    put(dir, "SKILL.md", text);
    free(dir);
}
static void no_skills(void) {
    char cmd[400];
    snprintf(cmd, sizeof cmd, "rm -r '%s/.fdx/skills'", proj);
    CHECK(system(cmd) == 0);
}
/* the i-th of n requests as text; the others are dropped */
static void texts(JVal **reqs, size_t n, char **out) {
    for (size_t i = 0; i < n; i++) { out[i] = j_dump(reqs[i]); j_free(reqs[i]); }
}
static int shows(Run *r, const char *summary) {
    for (size_t i = 0; i < r->a->conv.n; i++) {
        const Msg *m = r->a->conv.msgs[i];
        if (m->type == MSG_ACTIVITY && m->act.summary && strstr(m->act.summary, summary)) return 1;
    }
    return 0;
}

/* Names and descriptions reach the model, a body when it is used, and a new
 * list leaves what was sent before as it was. */
static void test_skill_list(int anthropic) {
    fprintf(stderr, "-- skills for the model, %s\n", anthropic ? "anthropic" : "openai");
    put_skill("tidy", "---\ndescription: Tidies the shelf\nwhen_to_use: when it is messy\n---\nBODY-OF-TIDY $ARGUMENTS\n");
    put_skill("launch", "---\ndescription: Launches a rocket\ndisable-model-invocation: true\n---\nBODY-OF-LAUNCH\n");
    put_skill("types", "---\ndescription: Knows the types\npaths: \"lib/**/*.ts\"\n---\nBODY-OF-TYPES\n");
    char *lib = path_join(proj, "lib/x");
    fs_mkdir_p(lib);
    put(lib, "a.ts", "let a\n");
    Run r;
    run_init(&r, anthropic);
    run_open(&r);
    drain_requests();
    JVal *reqs[8];
    char *t[8];
    run_prompt(&r, "hello", 1, NULL);
    run_prompt(&r, "hello again", 1, NULL);
    put_skill("tidy", "---\ndescription: Tidies the cupboard\n---\nBODY-OF-TIDY $ARGUMENTS\n");
    run_prompt(&r, "hello once more", 1, NULL);
    size_t n = requests(reqs, 8);
    CHECK(n == 3);
    if (n == 3) {
        /* the cache: every message, the tools and the system prompt stay */
        for (size_t i = 1; i < n; i++) {
            JVal *was = j_obj_get(reqs[i - 1], "messages"), *is = j_obj_get(reqs[i], "messages");
            const char *stable[] = { "tools", "system" };
            for (int k = 0; k < 2; k++) {
                char *x = j_dump(j_obj_get(reqs[i - 1], stable[k])), *y = j_dump(j_obj_get(reqs[i], stable[k]));
                if (anthropic || !k) CHECK(!strcmp(x, y));
                free(x); free(y);
            }
            /* (the breakpoint marks move with the end) */
            for (size_t m = 0; !anthropic && m < j_arr_len(was); m++) {
                char *x = j_dump(j_arr_get(was, m)), *y = j_dump(j_arr_get(is, m));
                CHECK(!strcmp(x, y));
                free(x); free(y);
            }
        }
        texts(reqs, n, t);
        CHECK(strstr(t[0], "- tidy: Tidies the shelf - when it is messy") != NULL);
        CHECK(!strstr(t[0], "launch") && !strstr(t[0], "types:") && !strstr(t[0], "BODY-OF"));
        CHECK(count(t[1], "These skills are available") == 1 && count(t[1], "- tidy:") == 1);
        CHECK(count(t[2], "Tidies the shelf") == 1 && count(t[2], "Tidies the cupboard") == 1);
        CHECK(strstr(t[2], "this list replaces the earlier one") != NULL);
        for (size_t i = 0; i < n; i++) free(t[i]);
    }

    /* the tool: the body comes, a skill of the user's own does not, and a file
     * that a skill has a path for makes it known */
    run_prompt(&r, "MOCK_STEPS=[[[\"Skill\",{\"skill\":\"tidy\",\"args\":\"fast\"}],"
                   "[\"Skill\",{\"skill\":\"launch\"}],[\"Skill\",{\"skill\":\"nope\"}]],"
                   "[[\"Read\",{\"file_path\":\"lib/x/a.ts\"}]]]", 1, NULL);
    n = requests(reqs, 8);
    CHECK(n == 3);
    if (n == 3) {
        char *res = results_of(&r, reqs[1]);
        CHECK(strstr(res, "|0|Skill: tidy\n\nBODY-OF-TIDY fast\n") != NULL);
        CHECK(strstr(res, "|1|Only the user can run the skill 'launch'") != NULL);
        CHECK(strstr(res, "|1|unknown skill 'nope'") != NULL);
        free(res);
        texts(reqs, n, t);
        CHECK(!strstr(t[2], "BODY-OF-LAUNCH"));
        CHECK(!strstr(t[1], "- types: Knows the types"));
        CHECK(strstr(t[2], "- types: Knows the types") != NULL);
        for (size_t i = 0; i < n; i++) free(t[i]);
    }
    CHECK(shows(&r, "Loaded skill tidy"));

    /* a new history has to be told again; a denied skill is left out */
    provider_reset(r.a->prov);
    CHECK(config_perm_add(&r.cfg.perm_deny, "Skill(tidy)", PERM_SRC_RUNTIME) == 0);
    run_prompt(&r, "a new start", 1, NULL);
    n = requests(reqs, 8);
    CHECK(n == 1);
    if (n) {
        texts(reqs, n, t);
        CHECK(strstr(t[0], "- types: Knows") && !strstr(t[0], "- tidy"));
        for (size_t i = 0; i < n; i++) free(t[i]);
    }
    mgr_free(&r.mgr);
    no_skills();
    free(lib);
}

/* One prompt: how often the requests of it, the last one at least, say that
 * plan mode is on and off. */
static void check_plan_told(Run *r, const char *prompt, int on, int off, int line) {
    JVal *reqs[8];
    char *t[8];
    drain_requests();
    run_prompt(r, prompt, 1, NULL);
    size_t n = requests(reqs, 8);
    if (!n) { fprintf(stderr, "line %d: no request\n", line); fails++; return; }
    texts(reqs, n, t);
    int got_on = count(t[n - 1], "Plan mode is on"), got_off = count(t[n - 1], "Plan mode is off");
    if (got_on != on || got_off != off) {
        fprintf(stderr, "line %d: plan mode on %d, off %d in the request, not %d and %d\n",
                line, got_on, got_off, on, off);
        fails++;
    }
    for (size_t i = 0; i < n; i++) free(t[i]);
}

/* The model hears of plan mode before it tries anything, and once each time it
 * changes; what was sent before stays as it was. */
static void test_plan_told(int anthropic) {
    fprintf(stderr, "-- plan mode for the model, %s\n", anthropic ? "anthropic" : "openai");
    Run r;
    run_init(&r, anthropic);
    run_open(&r);
    JVal *reqs[8];
    drain_requests();
    run_prompt(&r, "hello", 1, NULL);
    mgr_set_mode(&r.mgr, AGM_PLAN);
    run_prompt(&r, "hello again", 1, NULL);
    mgr_set_mode(&r.mgr, AGM_MANUAL);
    run_prompt(&r, "hello once more", 1, NULL);
    size_t n = requests(reqs, 8);
    CHECK(n == 3);
    for (size_t i = 1; i < n && n == 3; i++) {
        char *x = prefix_of(&r, reqs[i - 1]), *y = prefix_of(&r, reqs[i]);
        CHECK(!strcmp(x, y));
        free(x); free(y);
        JVal *was = j_obj_get(reqs[i - 1], "messages"), *is = j_obj_get(reqs[i], "messages");
        for (size_t m = 0; !anthropic && m < j_arr_len(was); m++) {     /* (the marks move) */
            x = j_dump(j_arr_get(was, m)); y = j_dump(j_arr_get(is, m));
            CHECK(!strcmp(x, y));
            free(x); free(y);
        }
    }
    for (size_t i = 0; i < n; i++) {
        char *x = j_dump(reqs[i]);
        CHECK(count(x, "Plan mode is on") == (i > 0) && count(x, "Plan mode is off") == (i > 1));
        CHECK((strstr(x, "present it with the ExitPlanMode tool") != NULL) == (i > 0));
        free(x);
        j_free(reqs[i]);
    }
    mgr_set_mode(&r.mgr, AGM_ACCEPT_EDITS);                 /* no other mode is news */
    check_plan_told(&r, "go on", 1, 1, __LINE__);
    /* the answer to a plan says it itself */
    mgr_set_mode(&r.mgr, AGM_PLAN);
    check_plan_told(&r, "MOCK_STEPS=[[[\"ExitPlanMode\",{\"plan\":\"THE PLAN\"}]]]", 2, 1, __LINE__);
    CHECK(mgr_mode(&r.mgr) != AGM_PLAN);
    check_plan_told(&r, "go on", 2, 1, __LINE__);
    /* a new history, and one with a summary in front that may speak of it */
    mgr_set_mode(&r.mgr, AGM_PLAN);
    check_plan_told(&r, "plan", 3, 1, __LINE__);
    provider_reset(r.a->prov);
    check_plan_told(&r, "one", 1, 0, __LINE__);
    check_plan_told(&r, "two", 1, 0, __LINE__);
    JVal *st = j_obj();
    CHECK(provider_compact(r.a->prov, NULL, st) == 0 && j_as_bool(j_obj_get(st, "compacted"), 0));
    j_free(st);
    check_plan_told(&r, "three", 1, 0, __LINE__);
    st = j_obj();
    CHECK(provider_compact(r.a->prov, NULL, st) == 0 && j_as_bool(j_obj_get(st, "compacted"), 0));
    j_free(st);
    mgr_set_mode(&r.mgr, AGM_MANUAL);
    run_prompt(&r, "four", 1, NULL);
    check_plan_told(&r, "five", 1, 1, __LINE__);
    /* a conversation read from the disk, or cut off by a rewind */
    static const struct { const char *said; int plan, on, off; } SAVED[] = {
        { "[Tool use, from the saved session] Denied Write (plan mode)", 0, 0, 1 },
        { "Hello.", 0, 0, 0 }, { "Hello.", 1, 1, 0 },
    };
    for (size_t i = 0; i < sizeof SAVED / sizeof *SAVED; i++) {
        provider_reset(r.a->prov);
        JVal *turns = j_arr();
        for (int k = 0; k < 2; k++) {
            JVal *m = j_obj();
            j_obj_set(m, "role", j_str(k ? "assistant" : "user"));
            j_obj_set(m, "content", j_str(k ? SAVED[i].said : "do it"));
            j_arr_add(turns, m);
        }
        CHECK(provider_restore(r.a->prov, turns) == 0);
        mgr_set_mode(&r.mgr, SAVED[i].plan ? AGM_PLAN : AGM_MANUAL);
        check_plan_told(&r, "six", SAVED[i].on, SAVED[i].off, __LINE__);
        check_plan_told(&r, "seven", SAVED[i].on, SAVED[i].off, __LINE__);
    }
    mgr_free(&r.mgr);

    /* settings that refuse instead of asking: no plan can be approved */
    run_init(&r, anthropic);
    r.cfg.perm_deny_prompts = 1;
    run_open(&r);
    mgr_set_mode(&r.mgr, AGM_PLAN);
    drain_requests();
    run_prompt(&r, "hello", 1, NULL);
    JVal *only = check_requests(&r, 1);
    char *said = j_dump(only);
    CHECK(strstr(said, "give the plan as your answer") && !strstr(said, "ExitPlanMode"));
    free(said);
    j_free(only);
    mgr_free(&r.mgr);

    /* the person changes the mode while the model works */
    run_init(&r, anthropic);
    r.cfg.auto_approve_writes = 0;
    run_open(&r);
    drain_requests();
    agent_push_queue(r.a, "MOCK_STEPS=[[[\"Write\",{\"file_path\":\"told.txt\",\"content\":\"x\"}]]]");
    engine_start(&r.mgr, r.a);
    int64_t end = now_ms() + 30000;
    while (r.a->thread_state != 2 && now_ms() < end) {
        pthread_mutex_lock(&r.a->mx);
        int waiting = r.a->req && !r.a->req->resolved;
        pthread_mutex_unlock(&r.a->mx);
        if (waiting) { mgr_set_mode(&r.mgr, AGM_PLAN); agent_resolve_approval(r.a, 1, 0); }
        msleep(5);
    }
    mgr_reap_finished(&r.mgr);
    n = requests(reqs, 8);
    CHECK(n == 2);
    for (size_t i = 0; i < n; i++) {
        char *x = j_dump(reqs[i]);
        CHECK(count(x, "Plan mode is on") == (i > 0));
        free(x);
        j_free(reqs[i]);
    }
    del(proj, "told.txt");
    mgr_free(&r.mgr);
}

/* What a skill may and may not change about the rules, and its commands. */
static void test_skill_rules(int anthropic) {
    fprintf(stderr, "-- the rules of a skill, %s\n", anthropic ? "anthropic" : "openai");
    put_skill("maker", "---\ndescription: m\nallowed-tools: Bash(touch *) Bash(mkdir *)\n"
                       "disallowed-tools: LS\n---\nmake\n");
    put_skill("looker", "---\ndescription: l\nallowed-tools: Bash(touch *)\n---\n"
                        "Now: !`touch by-skill && echo SEEN-$0`\n");
    put_skill("plain", "---\ndescription: p\n---\nNow: !`mkdir by-plain`\n");
    const char *use = "MOCK_STEPS=[[[\"Skill\",{\"skill\":\"maker\"}]],"
                      "[[\"Bash\",{\"command\":\"touch made\"}],[\"Bash\",{\"command\":\"mkdir kept\"}],"
                      "[\"LS\",{\"path\":\".\"}]]]";
    const char *after = "MOCK_STEPS=[[[\"Bash\",{\"command\":\"touch later\"}],"
                        "[\"LS\",{\"path\":\".\"}]]]";
    const char *look = "MOCK_STEPS=[[[\"Skill\",{\"skill\":\"looker\",\"args\":\"x\"}],"
                       "[\"Skill\",{\"skill\":\"plain\"}]]]";
    Run r;
    JVal *req;
    char *res, *f;

    /* a directory nobody trusts: no rule is loosened, no command starts */
    run_init(&r, anthropic);
    run_open(&r);
    drain_requests();
    CHECK(run_prompt(&r, use, 0, NULL) == 2);
    CHECK(shows(&r, "allowed-tools needs your trust"));
    drain_requests();
    run_prompt(&r, look, 0, NULL);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    CHECK(count(res, "need your trust") == 2);
    free(res);
    j_free(req);
    f = get("by-skill"); CHECK(!strcmp(f, "<missing>")); free(f);
    f = get("made"); CHECK(!strcmp(f, "<missing>")); free(f);
    mgr_free(&r.mgr);

    /* trusted: one question for the skill, none for what it names; a deny rule
     * still wins; what it forbids comes back with the next prompt */
    run_init(&r, anthropic);
    r.cfg.project_level = PROJECT_TRUSTED;
    CHECK(config_perm_add(&r.cfg.perm_deny, "Bash(mkdir *)", PERM_SRC_RUNTIME) == 0);
    run_open(&r);
    drain_requests();
    CHECK(run_prompt(&r, use, 1, NULL) == 1);
    req = check_requests(&r, 3);
    res = results_of(&r, req);
    CHECK(count(res, "|1|Operation denied by a permission rule.") == 2);
    free(res);
    j_free(req);
    f = get("made"); CHECK(!strcmp(f, "")); free(f);
    f = path_join(proj, "kept"); CHECK(!fs_exists(f)); free(f);
    drain_requests();
    CHECK(run_prompt(&r, after, 0, NULL) == 1);      /* touch asks again */
    f = get("later"); CHECK(!strcmp(f, "<missing>")); free(f);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    CHECK(strstr(res, "|0|") && strstr(strrchr(res, '|'), "made"));   /* LS works again */
    free(res);
    j_free(req);
    drain_requests();
    CHECK(run_prompt(&r, use, 0, NULL) == 2);        /* the skill, then touch */

    /* the commands in a skill: those it may run do, others stop it */
    CHECK(config_perm_add(&r.cfg.perm_allow, "Skill(looker *)", PERM_SRC_RUNTIME) == 0);
    CHECK(config_perm_add(&r.cfg.perm_allow, "Bash(echo *)", PERM_SRC_RUNTIME) == 0);
    drain_requests();
    CHECK(run_prompt(&r, look, 0, NULL) == 0);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    CHECK(strstr(res, "|0|Skill: looker\n\nNow: SEEN-x") != NULL);
    CHECK(strstr(res, "|1|Shell command permission check failed for pattern \"mkdir by-plain\"") != NULL);
    free(res);
    j_free(req);
    f = get("by-skill"); CHECK(!strcmp(f, "")); free(f);
    f = path_join(proj, "by-plain"); CHECK(!fs_exists(f)); free(f);
    mgr_free(&r.mgr);

    /* the settings: no commands from skills, and a shorter list */
    char *dir = path_join(proj, ".fdx");
    put_skill("long", "---\ndescription: 0123456789012345678901234567890123456789\n---\nx\n");
    put(dir, "settings.json", "{\"disableSkillShellExecution\":true,\"skillListingMaxDescChars\":20}");
    run_init(&r, anthropic);
    config_load_settings(&r.cfg, proj, PROJECT_TRUSTED);
    run_open(&r);
    drain_requests();
    run_prompt(&r, look, 1, NULL);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    CHECK(count(res, "Now: [shell command execution disabled by policy]") == 2);
    free(res);
    res = j_dump(req);
    CHECK(strstr(res, "- long: 01234") && !strstr(res, "012345678901234567890"));
    free(res);
    j_free(req);
    mgr_free(&r.mgr);
    put(dir, "settings.json", "{\"skillListingBudgetFraction\":0.00001}");
    run_init(&r, anthropic);
    config_load_settings(&r.cfg, proj, PROJECT_TRUSTED);
    run_open(&r);
    drain_requests();
    run_prompt(&r, "hello", 1, NULL);
    req = check_requests(&r, 1);
    res = j_dump(req);
    CHECK(strstr(res, "- long") && !strstr(res, "- long: 0"));   /* the names stay */
    free(res);
    j_free(req);
    mgr_free(&r.mgr);
    del(dir, "settings.json");
    free(dir);
    del(proj, "made"); del(proj, "by-skill");
    no_skills();
}

static int run_item(Run *r, const char *json) {
    JVal *item = j_parse(json, strlen(json));
    agent_push_item(r->a, item);
    j_free(item);
    engine_start(&r->mgr, r->a);
    int64_t end = now_ms() + 30000;
    while (r->a->thread_state != 2 && now_ms() < end) msleep(5);
    CHECK(r->a->thread_state == 2);
    mgr_reap_finished(&r->mgr);
    return r->a->status == AG_DONE;
}

/* The person runs a skill: its model for that prompt, and an agent of its own. */
static void test_skill_by_person(int anthropic) {
    fprintf(stderr, "-- a skill the person runs, %s\n", anthropic ? "anthropic" : "openai");
    put_skill("other", "---\ndescription: o\nmodel: mock-large\neffort: high\n"
                       "disable-model-invocation: true\n---\nBODY-OF-OTHER $0\n");
    put_skill("away", "---\ndescription: a\ncontext: fork\nagent: Explore\nbackground: false\n"
                      "disallowed-tools: Read\nmodel: mock-large\n---\n"
                      "FORK-TASK MOCK_STEPS=[[[\"Read\",{\"file_path\":\"notes\"}]]]\n");
    put_skill("inner", "---\ndescription: i\nuser-invocable: false\n---\nBODY-OF-INNER\n");
    put(proj, "notes", "n\n");
    Run r;
    run_init(&r, anthropic);
    r.cfg.project_level = PROJECT_TRUSTED;
    run_open(&r);
    Engine eng;
    char err[256];
    CHECK(engine_init(&eng, &r.mgr, &r.cfg, "skillrun", proj, err, sizeof err) == 0);
    drain_requests();
    JVal *reqs[8];
    char *t[8];

    CHECK(run_item(&r, "{\"skill\":\"other\",\"args\":\"now\",\"frame\":\"Goal: G\\n\\n\\u0003\"}"));
    CHECK(run_prompt(&r, "\x02{\"skill\":\"other\"}", 1, NULL) == 0);   /* typed: only text */
    size_t n = requests(reqs, 8);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(!strcmp(j_as_str(j_obj_get(reqs[0], "model"), ""), "mock-large"));
        CHECK(!strcmp(j_as_str(j_obj_get(reqs[1], "model"), ""), "mock-model"));
        texts(reqs, n, t);
        CHECK(strstr(t[0], "Goal: G\\n\\nSkill: other\\n\\nBODY-OF-OTHER now") != NULL);
        CHECK(count(t[1], "BODY-OF-OTHER") == 1);
        for (size_t i = 0; i < n; i++) free(t[i]);
    }
    CHECK(shows(&r, "Loaded skill other"));

    /* its own agent: its own history, model and rules; the result comes back */
    CHECK(run_item(&r, "{\"skill\":\"away\"}"));
    n = requests(reqs, 8);
    CHECK(n >= 3);            /* the stand-in may call a tool of its own at the end */
    if (n >= 3) {
        char *res = results_of(&r, reqs[1]);
        CHECK(strstr(res, "|1|Operation denied by a permission rule.") != NULL);
        free(res);
        CHECK(!strcmp(j_as_str(j_obj_get(reqs[0], "model"), ""), "mock-large"));
        CHECK(!strcmp(j_as_str(j_obj_get(reqs[2], "model"), ""), "mock-model"));
        texts(reqs, n, t);
        CHECK(strstr(t[0], "FORK-TASK") && !strstr(t[0], "BODY-OF-OTHER"));
        CHECK(!strstr(t[2], "FORK-TASK") && strstr(t[2], "an agent of its own worked on it"));
        for (size_t i = 0; i < n; i++) free(t[i]);
    }
    CHECK(shows(&r, "for the skill away"));

    /* not for a person, and one that is gone: no request at all */
    run_item(&r, "{\"skill\":\"inner\"}");
    run_item(&r, "{\"skill\":\"gone\"}");
    CHECK(requests(reqs, 8) == 0);
    CHECK(shows(&r, "The skill inner did not run") && shows(&r, "The skill gone did not run"));

    engine_free(&eng);
    mgr_free(&r.mgr);
    del(proj, "notes");
    no_skills();
}

/* A valid value for one property of a tool's schema. */
static JVal *sample(const JVal *spec) {
    const char *type = j_as_str(j_obj_get(spec, "type"), "");
    JVal *en = j_obj_get(spec, "enum"), *props = j_obj_get(spec, "properties");
    if (en) return prompt_cache_clone(j_arr_get(en, 0));
    if (!strcmp(type, "integer") || !strcmp(type, "number")) return j_num(1);
    if (!strcmp(type, "boolean")) return j_bool(0);
    if (!strcmp(type, "string")) return j_str("x");
    if (!strcmp(type, "array")) {
        JVal *l = j_arr();
        j_arr_add(l, sample(j_obj_get(spec, "items")));
        return l;
    }
    JVal *o = j_obj();
    CHECK(!strcmp(type, "object"));
    for (size_t i = 0; props && i < props->n; i++)
        j_obj_set(o, props->keys[i], sample(props->items[i]));
    return o;
}

/* Every tool that is offered can be called: each goes through the provider
 * with arguments made from its own schema, so a new one is tested by itself. */
static void test_every_tool(int anthropic) {
    fprintf(stderr, "-- every offered tool, %s\n", anthropic ? "anthropic" : "openai");
    JVal *decls = tool_schema_build(anthropic), *step = j_arr(), *steps = j_arr();
    size_t n = j_arr_len(decls);
    CHECK(n > 15);
    for (size_t i = 0; i < n; i++) {
        const JVal *d = j_arr_get(decls, i);
        if (!anthropic) d = j_obj_get(d, "function");
        JVal *call = j_arr();
        j_arr_add(call, j_str(j_as_str(j_obj_get(d, "name"), "")));
        j_arr_add(call, sample(j_obj_get(d, anthropic ? "input_schema" : "parameters")));
        j_arr_add(step, call);
    }
    j_arr_add(steps, step);
    char *json = j_dump(steps), *prompt = xstrdupf("MOCK_STEPS=%s", json);
    Run r;
    run_init(&r, anthropic);
    /* nothing leaves this machine */
    snprintf(r.cfg.web_search_url, sizeof r.cfg.web_search_url, "http://127.0.0.1:%d/?q=", port);
    CHECK(config_perm_add(&r.cfg.perm_deny, "WebFetch", PERM_SRC_RUNTIME) == 0);
    CHECK(config_perm_add(&r.cfg.perm_deny, "WebSearch", PERM_SRC_RUNTIME) == 0);
    run_open(&r);
    drain_requests();
    run_prompt(&r, prompt, 1, NULL);
    JVal *req = check_requests(&r, 2);
    char *res = results_of(&r, req);
    CHECK(count(res, "|0|") + count(res, "|1|") >= (int)n);
    static const char *const REFUSED[] = { "unsupported tool", "unknown tool", "must be a", "must be an",
                                           "missing required argument", "unsupported value", NULL };
    for (int i = 0; REFUSED[i]; i++) {
        if (strstr(res, REFUSED[i])) fprintf(stderr, "%s", res);
        CHECK(!strstr(res, REFUSED[i]));
    }
    free(res);
    j_free(req);
    free(prompt);
    free(json);
    j_free(steps);
    j_free(decls);
    mgr_free(&r.mgr);
    del(proj, "x");
}

/* The tools without a file or a command, asked for by a real provider. */
static void test_tools_of_the_talk(int anthropic) {
    fprintf(stderr, "-- skill, todo list, question and plan, %s\n", anthropic ? "anthropic" : "openai");
    char *dir = path_join(proj, ".fdx/skills/greet");
    fs_mkdir_p(dir);
    put(dir, "SKILL.md", "---\ndescription: Greets\n---\nSay hello to $ARGUMENTS.\n");
    static const char calls[] =
        "MOCK_STEPS=[[[\"Skill\",{\"skill\":\"greet\",\"args\":\"Ada\"}],"
        "[\"TodoWrite\",{\"todos\":[{\"content\":\"one\",\"status\":\"pending\",\"activeForm\":\"One\"}]}],"
        "[\"AskUserQuestion\",{\"questions\":[{\"question\":\"Which?\",\"options\":[{\"label\":\"A\"}]}]}],"
        "[\"ExitPlanMode\",{\"plan\":\"THE PLAN\"}],"
        "[\"TodoWrite\",{\"todos\":\"none\"}]]]";
    Run r;
    run_init(&r, anthropic);
    run_open(&r);
    drain_requests();
    CHECK(run_prompt(&r, calls, 1, NULL) == 1);              /* the question */
    JVal *req = check_requests(&r, 2);
    char *res = results_of(&r, req);
    CHECK(strstr(res, "|0|Skill: greet\n\nSay hello to Ada.\n") != NULL);
    CHECK(strstr(res, "|0|Todo list updated (1 item).") != NULL);
    CHECK(strstr(res, "|0|The user did not answer the question.") != NULL);
    CHECK(strstr(res, "|1|ExitPlanMode is only available in plan mode") != NULL);
    CHECK(strstr(res, "|1|TodoWrite: argument 'todos' must be an array") != NULL);
    free(res);
    j_free(req);

    mgr_set_mode(&r.mgr, AGM_PLAN);
    CHECK(run_prompt(&r, "MOCK_STEPS=[[[\"ExitPlanMode\",{\"plan\":\"THE PLAN\"}]]]", 1, NULL) == 1);
    CHECK(mgr_mode(&r.mgr) != AGM_PLAN);
    mgr_free(&r.mgr);

    /* a deny rule holds for each of them */
    run_init(&r, anthropic);
    static const char *const DENY[] = { "Skill(greet)", "TodoWrite", "AskUserQuestion", "ExitPlanMode" };
    for (int i = 0; i < 4; i++) CHECK(config_perm_add(&r.cfg.perm_deny, DENY[i], PERM_SRC_RUNTIME) == 0);
    run_open(&r);
    mgr_set_mode(&r.mgr, AGM_PLAN);
    drain_requests();
    CHECK(run_prompt(&r, calls, 1, NULL) == 0);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    CHECK(count(res, "|1|Operation denied by a permission rule.") == 4);
    CHECK(mgr_mode(&r.mgr) == AGM_PLAN);
    free(res);
    j_free(req);
    mgr_free(&r.mgr);
    del(dir, "SKILL.md");
    rmdir(dir);
    free(dir);
}

/* The scheduled prompts of a session, by the tools of the model. */
static void test_schedule_tools(int anthropic) {
    static const char calls[] =
        "MOCK_STEPS=[[[\"CronCreate\",{\"cron\":\"3 9 * * 1-5\",\"prompt\":\"look\"}],[\"CronList\",{}],"
        "[\"CronCreate\",{\"cron\":\"soon\",\"prompt\":\"look\"}],[\"CronDelete\",{\"id\":\"0\"}],"
        "[\"ScheduleWakeup\",{\"delay_seconds\":90}]]]";
    for (int deny = 0; deny < 2; deny++) {
        Run r;
        Engine eng;
        char err[256] = "";
        run_init(&r, anthropic);
        if (deny) CHECK(config_perm_add(&r.cfg.perm_deny, "CronCreate", PERM_SRC_RUNTIME) == 0);
        run_open(&r);
        CHECK(engine_init(&eng, &r.mgr, &r.cfg, "cron0001", proj, err, sizeof err) == 0);
        drain_requests();
        CHECK(run_prompt(&r, calls, 1, NULL) == 0);
        JVal *req = check_requests(&r, 2);
        char *res = results_of(&r, req);
        CHECK(strstr(res, "|1|CronDelete: no scheduled task '0'") != NULL);
        CHECK(strstr(res, "|1|ScheduleWakeup: no self-paced loop runs") != NULL);
        if (deny) {
            CHECK(count(res, "|1|Operation denied by a permission rule.") == 2 && strstr(res, "No scheduled prompts."));
        } else {
            CHECK(strstr(res, "3 9 * * 1-5, repeated for 30 days, next run ") != NULL);
            CHECK(strstr(res, "3 9 * * 1-5 · repeated · next run ") != NULL);
            CHECK(strstr(res, "|1|CronCreate: 'soon' is not a cron expression") != NULL);
        }
        free(res);
        j_free(req);
        r.mgr.eng = NULL;
        r.a->eng = NULL;
        engine_free(&eng);
        mgr_free(&r.mgr);
    }
}

/* A turn can be over before the one who started it goes on. It must not count
 * as running for ever: no later message would start. */
static void test_turn_over_at_once(void) {
    fprintf(stderr, "-- turns that are over at once\n");
    Run r;
    run_init(&r, 1);
    run_open(&r);
    int hung = 0;
    for (int i = 0; i < 1000 && !hung; i++) {
        JVal *item = j_parse("{\"skill\":\"gone\"}", 16);
        agent_push_item(r.a, item);
        j_free(item);
        engine_start(&r.mgr, r.a);
        int64_t end = now_ms() + 5000;
        while (r.a->thread_state != 2 && !hung) hung = now_ms() > end;
        mgr_reap_finished(&r.mgr);
    }
    CHECK(!hung);
    if (hung) { pthread_join(r.a->th, NULL); r.a->thread_state = 0; }
    mgr_free(&r.mgr);
}

/* The simulator asked to create something without a file name freed the word
 * twice (found by the allocator or the sanitizers). */
static void test_mock_create_without_a_name(void) {
    Run r;
    memset(&r, 0, sizeof r);
    config_defaults(&r.cfg);
    run_open(&r);
    run_prompt(&r, "create something", 0, NULL);
    int asked = 0;
    for (size_t i = 0; i < r.a->conv.n; i++)
        if (r.a->conv.msgs[i]->text && strstr(r.a->conv.msgs[i]->text, "Which file should I create?"))
            asked = 1;
    CHECK(asked);
    mgr_free(&r.mgr);
}

/* ---- permission rules and every tool ---- */

/* A value that fits the schema of one argument. */
static JVal *sample_value(const JVal *prop, const char *name) {
    const char *t = j_as_str(j_obj_get(prop, "type"), "string");
    JVal *choices = j_obj_get(prop, "enum");
    if (j_arr_len(choices)) return j_str(j_as_str(j_arr_get(choices, 0), ""));
    if (!strcmp(t, "integer") || !strcmp(t, "number")) return j_num(1);
    if (!strcmp(t, "boolean")) return j_bool(1);
    if (!strcmp(t, "array")) {
        JVal *a = j_arr();
        j_arr_add(a, sample_value(j_obj_get(prop, "items"), name));
        return a;
    }
    if (strcmp(t, "object")) return j_str(name);
    JVal *o = j_obj(), *props = j_obj_get(prop, "properties"), *need = j_obj_get(prop, "required");
    for (size_t i = 0; i < j_arr_len(need); i++) {
        const char *k = j_as_str(j_arr_get(need, i), "");
        j_obj_set(o, k, sample_value(j_obj_get(props, k), k));
    }
    return o;
}

static const char *rule_kind(int ask) { return ask ? "ask" : "deny"; }

/* One call under one rule: with deny it is refused and nobody is asked, with
 * ask somebody is. */
static void check_rule(Run *r, const char *rule, int ask, const char *steps) {
    config_defaults(&r->cfg);
    config_perm_add(ask ? &r->cfg.perm_ask : &r->cfg.perm_deny, rule, PERM_SRC_RUNTIME);
    /* nothing else asks */
    r->cfg.auto_approve_reads = r->cfg.auto_approve_writes = r->cfg.auto_approve_commands = 1;
    r->cfg.perm_network = 1;
    snprintf(r->cfg.web_search_url, sizeof r->cfg.web_search_url, "http://127.0.0.1:%d/?q=", port);     /* so that WebSearch is offered */
    snprintf(r->cfg.provider, sizeof r->cfg.provider, "anthropic");
    snprintf(r->cfg.default_model, sizeof r->cfg.default_model, "mock-model");
    snprintf(r->cfg.provider_base_url, sizeof r->cfg.provider_base_url, "http://127.0.0.1:%d", port);
    drain_requests();
    int asked = run_prompt(r, steps, 0, NULL);
    JVal *req = check_requests(r, 2);
    char *res = results_of(r, req), *last = res;
    for (char *p = res; (p = strstr(p, "toolu_")); p++) last = p;     /* of this call */
    if (asked != ask || !!strstr(last, "denied by a permission rule") == ask) {
        fprintf(stderr, "FAIL %s rule %s: asked %d, answer %.200s\n", rule_kind(ask), rule, asked, last);
        fails++;
    }
    free(res);
    j_free(req);
}

/* The tools the provider does not hand on yet: straight to the engine. */
static const char *engine_name(const char *name) {
    static const char *const T[][2] = {
        { "TodoWrite", "todo.write" }, { "Skill", "Skill" },
        { "AskUserQuestion", "AskUserQuestion" }, { "ExitPlanMode", "ExitPlanMode" },
        { "CronCreate", "CronCreate" }, { "ScheduleWakeup", "ScheduleWakeup" },
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (!strcmp(T[i][0], name)) return T[i][1];
    return NULL;
}

static void check_engine_rule(const char *rule, int ask, const char *tool, const char *args) {
    Run r;
    memset(&r, 0, sizeof r);
    config_defaults(&r.cfg);            /* the simulator takes "probe <tool> <argument>" */
    CHECK(config_perm_add(ask ? &r.cfg.perm_ask : &r.cfg.perm_deny, rule, PERM_SRC_RUNTIME) == 0);
    run_open(&r);
    if (!strcmp(tool, "ExitPlanMode")) mgr_set_mode(&r.mgr, AGM_PLAN);
    char *prompt = xstrdupf("probe %s %s", tool, args);
    int asked = run_prompt(&r, prompt, 0, NULL), denied = 0;
    for (size_t i = 0; i < r.a->conv.n; i++) {
        const char *line = r.a->conv.msgs[i]->act.summary;
        denied += line && strstr(line, "(permission rule)") != NULL;
    }
    if (asked != ask || denied == ask) {
        fprintf(stderr, "FAIL %s rule %s: asked %d, denied %d\n", rule_kind(ask), rule, asked, denied);
        fails++;
    }
    free(prompt);
    mgr_free(&r.mgr);
}

/* No tool returns before the rules are looked at. A new tool is in here by
 * itself, because the list is the one the model gets. */
static void test_every_tool_heeds_rules(void) {
    JVal *tools = tool_schema_build(1);
    CHECK(j_arr_len(tools) >= 23);
    for (size_t i = 0; i < j_arr_len(tools); i++) {
        JVal *t = j_arr_get(tools, i), *schema = j_obj_get(t, "input_schema");
        const char *name = j_as_str(j_obj_get(t, "name"), "");
        JVal *props = j_obj_get(schema, "properties");
        /* rules can name the tool and each of its parameters */
        if (!perm_tool_known(name, NULL)) { fprintf(stderr, "FAIL no rule name for %s\n", name); fails++; }
        for (size_t k = 0; props && k < props->n; k++) {
            const char *type = j_as_str(j_obj_get(props->items[k], "type"), "string");
            if (!strcmp(type, "array") || !strcmp(type, "object")) continue;
            if (perm_tool_known(name, props->keys[k])) continue;
            fprintf(stderr, "FAIL no parameter rule for %s(%s:...)\n", name, props->keys[k]);
            fails++;
        }
        JVal *in = sample_value(schema, "");
        char *args = j_dump(in), *steps = xstrdupf("MOCK_STEPS=[[[\"%s\",%s]]]", name, args);
        for (int ask = 0; ask < 2; ask++) {
            if (engine_name(name)) { check_engine_rule(name, ask, engine_name(name), args); continue; }
            Run r;
            run_init(&r, 1);
            run_open(&r);
            check_rule(&r, name, ask, steps);
            mgr_free(&r.mgr);
        }
        free(args);
        free(steps);
        j_free(in);
    }
    j_free(tools);
}

/* A model may call a tool that it was not offered, also in a conversation
 * without an agent of its own: it gets an answer. */
static void test_not_offered(void) {
    Run r;
    run_init(&r, 1);
    run_open(&r);
    drain_requests();
    CHECK(run_prompt(&r, "MOCK_STEPS=[[[\"WebSearch\",{\"query\":\"words\"}]]]", 1, NULL) == 0);
    JVal *req = check_requests(&r, 2);
    char *res = results_of(&r, req);
    CHECK(res && strstr(res, "WebSearch is not available in this session."));
    free(res);
    j_free(req);
    mgr_free(&r.mgr);
}

/* The documented forms in a whole session: the rule sees the call's input. */
static void test_rule_forms(void) {
    static const struct { const char *rule, *call; } T[] = {
        { "WebFetch(domain:denied.test)", "[\"WebFetch\",{\"url\":\"https://DENIED.test/x\",\"prompt\":\"p\"}]" },
        { "WebSearch", "[\"WebSearch\",{\"query\":\"words\"}]" },
        { "Agent(Explore)", "[\"Agent\",{\"description\":\"d\",\"prompt\":\"p\",\"subagent_type\":\"researcher\"}]" },
        { "Agent(general-purpose)", "[\"Agent\",{\"description\":\"d\",\"prompt\":\"p\"}]" },
        { "Bash(run_in_background:true)", "[\"Bash\",{\"command\":\"true\",\"run_in_background\":true}]" },
        { "Bash(timeout:9000)", "[\"Bash\",{\"command\":\"true\",\"timeout\":9000}]" },
        { "Glob(./secrets/**)", "[\"Glob\",{\"pattern\":\"*\",\"path\":\"secrets/a\"}]" },
        { "mcp__docs", "[\"mcp__docs__get\",{}]" },
        { "mcp__docs__get(env:prod)", "[\"mcp__docs__get\",{\"env\":\"prod\"}]" },
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
        for (int ask = 0; ask < 2; ask++) {
            Run r;
            run_init(&r, 1);
            run_open(&r);
            char *steps = xstrdupf("MOCK_STEPS=[[%s]]", T[i].call);
            check_rule(&r, T[i].rule, ask, steps);
            free(steps);
            mgr_free(&r.mgr);
        }

    for (int ask = 0; ask < 2; ask++)
        check_engine_rule("Skill(deploy)", ask, "Skill", "{\"skill\":\"deploy\",\"args\":\"prod\"}");

    /* a subagent has the same rules */
    Run r;
    run_init(&r, 1);
    config_perm_add(&r.cfg.perm_deny, "WebFetch(domain:denied.test)", PERM_SRC_RUNTIME);
    r.cfg.perm_network = 1;
    run_open(&r);
    Engine eng;
    char eerr[256];
    CHECK(engine_init(&eng, &r.mgr, &r.cfg, "rules001", proj, eerr, sizeof eerr) == 0);
    drain_requests();
    run_prompt(&r, "MOCK_STEPS=[[[\"Agent\",{\"description\":\"d\",\"prompt\":\"MOCK_STEPS=[[[\\\"WebFetch\\\","
                   "{\\\"url\\\":\\\"https://denied.test/x\\\",\\\"prompt\\\":\\\"p\\\"}]]]\"}]],"
                   "[[\"TaskOutput\",{\"task_id\":\"all\",\"timeout\":20000}]]]", 1, NULL);
    JVal *req[16];
    size_t n = requests(req, 16);
    int denied = 0;
    for (size_t i = 0; i < n; i++) {
        char *res = results_of(&r, req[i]);
        denied += res && strstr(res, "denied by a permission rule") != NULL;
        free(res);
        j_free(req[i]);
    }
    CHECK(denied == 1);
    r.mgr.eng = NULL;
    r.a->eng = NULL;
    engine_free(&eng);
    mgr_free(&r.mgr);
}

/* ---- pictures ---- */

#define PNG_HEAD "\x89PNG\r\n\x1a\n"
static void put_png(const char *name, const char *rest) {
    char *data = xstrdupf(PNG_HEAD "%s", rest);
    put(proj, name, data);
    free(data);
}

/* Read and "@" give the model the picture itself, in the form of the dialect. */
static void test_pictures(int anthropic) {
    fprintf(stderr, "-- pictures, %s\n", anthropic ? "anthropic" : "openai");
    Run r;
    run_init(&r, anthropic);
    config_perm_add(&r.cfg.perm_deny, "Read(secret*)", PERM_SRC_RUNTIME);
    run_open(&r);
    drain_requests();
    put_png("shot.dat", "GOOD");                /* the name does not count */
    put_png("secret.png", "HIDDEN");
    put_png("late.png", "LATE");
    put(proj, "x.bin", "text\n");
    run_prompt(&r, "MOCK_STEPS=[[[\"Read\",{\"file_path\":\"shot.dat\"}],[\"Read\",{\"file_path\":\"x.bin\"}],"
                   "[\"Read\",{\"file_path\":\"secret.png\"}]]]", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    JVal *req = check_requests(&r, 2);
    char *all = j_dump(req), *good = base64_encode((const unsigned char *)PNG_HEAD "GOOD", 12);
    char *hidden = base64_encode((const unsigned char *)PNG_HEAD "HIDDEN", 14);
    CHECK(count(all, good) == 1);
    CHECK(strstr(all, "shot.dat (image/png, 12 bytes)"));
    CHECK(!strstr(all, hidden));
    JVal *msgs = j_obj_get(req, "messages");
    size_t n = j_arr_len(msgs);
    if (anthropic) {
        JVal *res = j_arr_get(j_obj_get(j_arr_get(msgs, n - 1), "content"), 0);
        JVal *in = j_obj_get(res, "content");
        CHECK(!strcmp(j_as_str(j_obj_get(res, "type"), ""), "tool_result"));
        CHECK(j_arr_len(in) == 2 && !strcmp(j_as_str(j_obj_get(j_arr_get(in, 1), "type"), ""), "image"));
    } else {                                    /* behind all three results */
        JVal *m = j_arr_get(msgs, n - 1);
        CHECK(!strcmp(j_as_str(j_obj_get(m, "role"), ""), "user"));
        CHECK(!strcmp(j_as_str(j_obj_get(j_arr_get(j_obj_get(m, "content"), 1), "type"), ""), "image_url"));
        CHECK(!strcmp(j_as_str(j_obj_get(j_arr_get(msgs, n - 2), "role"), ""), "tool"));
    }
    free(all);
    j_free(req);

    run_prompt(&r, "what is in @shot.dat, @x.bin and @secret.png? mail me@shot.dat"
               "\n\n--- pasted ---\n@late.png\n--- end ---", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    req = check_requests(&r, 1);
    all = j_dump(req);
    CHECK(count(all, good) == 2 && count(all, "iVBORw0KGgo") + count(all, "iVBORw0KGgp") == 2);
    CHECK(!strstr(all, hidden) && strstr(all, "secret.png is not attached: a permission rule denies"));
    free(all); free(good); free(hidden);
    j_free(req);
    mgr_free(&r.mgr);
}

/* A model without eyes, or a picture that is refused: the turn goes on. */
static void test_picture_refused(int anthropic, const char *model) {
    fprintf(stderr, "-- picture refused, %s %s\n", anthropic ? "anthropic" : "openai", model);
    int blind = str_ends_with(model, "-blind");
    Run r;
    run_init(&r, anthropic);
    snprintf(r.cfg.default_model, sizeof r.cfg.default_model, "%s", model);
    run_open(&r);
    drain_requests();
    put_png("a.png", "GOOD");
    put_png("b.png", "0BAD");                   /* "0BAD" ends in QkFE */
    run_prompt(&r, "MOCK_STEPS=[[[\"Read\",{\"file_path\":\"a.png\"}]],[[\"Read\",{\"file_path\":\"b.png\"}]]]", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    JVal *req[16];
    size_t n = requests(req, 16);
    CHECK(n == 4);                              /* three steps, one of them twice */
    char *all = n ? j_dump(req[n - 1]) : xstrdup("");
    CHECK(strstr(all, blind ? "cannot take it" : "refused it: messages.2"));
    CHECK(count(all, "iVBORw0KGgpH") == (blind ? 0 : 1));   /* the good one stays */
    CHECK(!blind || strstr(all, "b.png is a picture"));     /* it is not even read */
    free(all);
    for (size_t i = 0; i < n; i++) j_free(req[i]);
    mgr_free(&r.mgr);
}

/* A picture does not count by the length of its base64, and an old one goes. */
static void test_compact_pictures(void) {
    char *data = xmalloc(2000001);
    memset(data, 'A', 2000000);
    data[2000000] = 0;
    char *text = xstrdupf("[{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\",\"content\":["
        "{\"type\":\"text\",\"text\":\"a.png\"},{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"data\":\"%s\"}}]}]},"
        "{\"role\":\"tool\",\"content\":\"b\"},{\"role\":\"user\",\"content\":[{\"type\":\"image_url\","
        "\"image_url\":{\"url\":\"data:image/png;base64,%s\"}}]},"
        "{\"role\":\"tool\",\"content\":\"c\"}]", data, data);
    JVal *msgs = j_parse(text, strlen(text));
    long t = compact_estimate_messages(msgs);
    CHECK(t > 2000 && t < 5000);
    CHECK(compact_tool_results(msgs, 1, 800) == 2);
    char *all = j_dump(msgs);
    CHECK(strlen(all) < 2000 && count(all, "left out to save room") == 2);
    free(all); free(text); free(data);
    j_free(msgs);
}

int main(int argc, char **argv) {
    (void)argc;
    setenv("ENABLE_TOOL_SEARCH", "false", 1);     /* tests/test_tool_search.py has it */
    const char *base = getenv("TMPDIR");
    char made[200];
    snprintf(made, sizeof made, "%s/fdxloopXXXXXX", base && *base ? base : "/tmp");
    char *real = mkdtemp(made) ? realpath(made, NULL) : NULL;
    if (!real) { perror("mkdtemp"); return 1; }
    snprintf(tmp, sizeof tmp, "%s", real);
    free(real);
    snprintf(proj, sizeof proj, "%s/proj", tmp);
    snprintf(reqlog, sizeof reqlog, "%s/requests.log", tmp);
    const char *slash = strrchr(argv[0], '/');
    snprintf(script, sizeof script, "%.*s/../tools/mock_anthropic_server.py",
             slash ? (int)(slash - argv[0]) : 1, slash ? argv[0] : ".");
    char *home = path_join(tmp, "home"), *cfgdir = path_join(home, ".config/fdx");
    fs_mkdir_p(proj);
    fs_mkdir_p(cfgdir);
    setenv("HOME", home, 1);
    setenv("TMPDIR", tmp, 1);
    setenv("MOCK_LOG_MAX", "10000000", 1);
    setenv("ANTHROPIC_API_KEY", "test-key", 1);
    setenv("OPENAI_API_KEY", "test-key", 1);

    test_mock_create_without_a_name();
    test_turn_over_at_once();
    test_provider_choice();
    test_schema();
    test_mcp_schema();
    test_memory();
    test_compact();
    test_compact_pictures();
    server_start();
    if (port > 0) {
        test_dialect(1);
        test_dialect(0);
        test_notebook_tool(1);
        test_notebook_tool(0);
        test_edit_rules(1);
        test_edit_rules(0);
        test_every_tool_heeds_rules();
        test_not_offered();
        test_rule_forms();
        test_message_between_steps(1);
        test_message_between_steps(0);
        test_message_at_the_end();
        test_image_blocks(1);
        test_image_blocks(0);
        test_pictures(1);
        test_pictures(0);
        test_picture_refused(1, "mock-blind");
        test_picture_refused(0, "mock-blind");
        test_picture_refused(1, "mock-picky");
        test_picture_refused(0, "mock-picky");
        test_consolidated_reads();
        test_mcp_tools(1);
        test_mcp_tools(0);
        test_models_of_today();
        test_history_ops(1);
        test_history_ops(0);
        test_switch(1, 1);
        test_switch(1, 0);
        test_switch(0, 1);
        test_session_start_hook(1);
        test_session_start_hook(0);
        test_skill_list(1);
        test_skill_list(0);
        test_plan_told(1);
        test_plan_told(0);
        test_skill_rules(1);
        test_skill_rules(0);
        test_skill_by_person(1);
        test_skill_by_person(0);

        test_every_tool(1);
        test_every_tool(0);
        test_tools_of_the_talk(1);
        test_schedule_tools(1);
        test_tools_of_the_talk(0);
        test_schedule_tools(0);
    }
    if (server > 0) { kill(server, SIGTERM); waitpid(server, NULL, 0); }

    char cmd[400];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmp);
    if (!fails && system(cmd) != 0) fprintf(stderr, "could not remove %s\n", tmp);
    free(home);
    free(cfgdir);
    if (fails) { fprintf(stderr, "%d check(s) failed (files in %s)\n", fails, tmp); return 1; }
    printf("test_agent_loop: all checks passed\n");
    return 0;
}
