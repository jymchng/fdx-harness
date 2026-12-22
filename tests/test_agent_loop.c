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
#include "../src/agent/prompt_cache.h"
#include "../src/agent/sysprompt.h"
#include "../src/agent/tool_schema.h"
#include "../src/config.h"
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

static void test_schema(void) {
    for (int anthropic = 0; anthropic < 2; anthropic++) {
        JVal *a = tool_schema_build(anthropic), *b = tool_schema_build(anthropic);
        char *sa = j_dump(a), *sb = j_dump(b);
        CHECK(!strcmp(sa, sb));
        CHECK(j_arr_len(a) == 9);
        for (size_t i = 0; i < j_arr_len(a); i++) {
            JVal *d = j_arr_get(a, i);
            if (!anthropic) d = j_obj_get(d, "function");
            JVal *schema = j_obj_get(d, anthropic ? "input_schema" : "parameters");
            CHECK(!strcmp(j_as_str(j_obj_get(schema, "type"), ""), "object"));
            CHECK(j_as_str(j_obj_get(d, "description"), "")[0]);
        }
        CHECK(!strstr(sa, "ExitPlanMode") && strstr(sa, "Glob") && strstr(sa, "Grep"));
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

static void test_memory(void) {
    char *home = path_join(tmp, "home"), *cfgdir = path_join(home, ".config/fdx");
    char *link = path_join(proj, "CLAUDE.md"), *secret = path_join(tmp, "secret.txt");
    put(tmp, "secret.txt", "OUTSIDE-SECRET");

    char *s = sysprompt_build(proj);
    CHECK(strstr(s, "You are fdx") && strstr(s, proj) && strstr(s, "Date: 20"));
    CHECK(!strstr(s, "memory files"));
    free(s);

    put(proj, "AGENTS.md", "FROM-AGENTS");
    s = sysprompt_build(proj);
    CHECK(strstr(s, "FROM-AGENTS"));
    free(s);

    put(proj, "CLAUDE.md", "FROM-CLAUDE\n@../secret.txt\n");
    put(cfgdir, "AGENTS.md", "FROM-USER");
    s = sysprompt_build(proj);
    char *user = strstr(s, "FROM-USER"), *claude = strstr(s, "FROM-CLAUDE");
    CHECK(user && claude && user < claude);
    CHECK(!strstr(s, "FROM-AGENTS") && !strstr(s, "OUTSIDE-SECRET"));
    free(s);

    /* links out of the base directory are refused, links inside it work */
    del(proj, "CLAUDE.md");
    CHECK(symlink("../secret.txt", link) == 0);
    s = sysprompt_build(proj);
    CHECK(!strstr(s, "OUTSIDE-SECRET") && strstr(s, "FROM-AGENTS"));
    free(s);
    del(proj, "CLAUDE.md");
    CHECK(symlink("AGENTS.md", link) == 0);
    s = sysprompt_build(proj);
    CHECK(strstr(s, "FROM-AGENTS"));
    free(s);
    del(cfgdir, "AGENTS.md");
    char *ulink = path_join(cfgdir, "AGENTS.md");
    CHECK(symlink(secret, ulink) == 0);
    s = sysprompt_build(proj);
    CHECK(!strstr(s, "OUTSIDE-SECRET"));
    free(s);
    del(cfgdir, "AGENTS.md");
    del(proj, "CLAUDE.md");
    CHECK(mkfifo(link, 0600) == 0);      /* must not block */
    s = sysprompt_build(proj);
    CHECK(strstr(s, "FROM-AGENTS"));
    free(s);
    del(proj, "CLAUDE.md");

    /* oversized: capped at a character boundary, with a visible note */
    Sb big;
    sb_init(&big);
    sb_addch(&big, 'x');
    while (big.len < SYSPROMPT_MEMORY_MAX * 3) sb_add(&big, "\xc3\xa9");
    sb_add(&big, "TAIL");
    put(proj, "CLAUDE.md", big.s);
    s = sysprompt_build(proj);
    CHECK(strlen(s) < SYSPROMPT_MEMORY_MAX + 4096);
    CHECK(strstr(s, "[CLAUDE.md truncated: only the first 32 KB are included]"));
    CHECK(!strstr(s, "TAIL") && !strstr(s, "\xEF\xBF\xBD"));
    free(s);
    sb_free(&big);

    put(proj, "CLAUDE.md", "PROJECT-RULE");
    del(proj, "AGENTS.md");
    free(home); free(cfgdir); free(link); free(secret); free(ulink);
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
     * tool, paths outside the project; one result each, in call order */
    char *lnk = path_join(proj, "out.txt");
    CHECK(symlink("../secret.txt", lnk) == 0);
    run_prompt(&r, "MOCK_STEPS=[[[\"Read\",{\"file_path\":\"notes.txt\",\"offset\":2,\"limit\":1}],"
               "[\"Read\",{\"file_path\":\"missing.txt\"}],[\"Read\",{\"file_path\":\"/etc/passwd\"}],"
               "[\"Read\",{\"file_path\":\"out.txt\"}],[\"Read\",\"{\\\"file_path\\\": \\\"no\"],"
               "[\"Edit\",{\"file_path\":\"notes.txt\"}],[\"Glob\",{\"pattern\":\"*\"}],"
               "[\"Write\",{\"file_path\":\"notes.txt\",\"content\":\"new\\n\"}],"
               "[\"Grep\",{\"pattern\":\"PROJECT-\"}],[\"Grep\",{\"pattern\":\"OUTSIDE\"}],"
               "[\"LS\",{}]]]", 1, NULL);
    CHECK(r.a->status == AG_DONE);
    req = check_requests(&r, 2);
    res = results_of(&r, req);
    const char *want[] = { "_0|0|     2\tdelta\n\n(more lines follow: continue with offset 3)",
        "_1|1|", "_2|1|invalid path", "_3|1|invalid path", "_4|1|the tool arguments",
        "_5|1|Edit: missing required argument 'old_string'", "_6|0|",
        "_7|0|", "_8|0|CLAUDE.md:1:PROJECT-RULE", "_9|0|no matches", "_10|0|CLAUDE.md" };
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
    unlink(lnk);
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
}

int main(int argc, char **argv) {
    (void)argc;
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

    test_schema();
    test_memory();
    server_start();
    if (port > 0) {
        test_dialect(1);
        test_dialect(0);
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
