/* fdx - tests/test_persist.c: the state of the engine when both the database
 * and the files of the releases without it are there (v4.0.36 and later), and
 * when it comes from a database that nobody has written since. */
#include "../src/engine/engine.h"
#include "../src/engine/goal.h"
#include "../src/session/manager.h"
#include "../src/util.h"
#include "../src/ipc/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char home[] = "/tmp/fdx_test_persist_XXXXXX", dir[200], proj[200];
static Config cfg;

typedef struct { AgentMgr mgr; Engine e; } Run;

static void begin(Run *r, const char *id, AgentMode mode) {
    char err[256];
    mgr_init(&r->mgr, proj, &cfg);
    mgr_create_idle(&r->mgr, NULL);
    mgr_set_mode(&r->mgr, mode);
    CHECK(engine_init(&r->e, &r->mgr, &cfg, id, proj, err, sizeof err) == 0);
    r->e.ep = epersist_open(proj, id);
    CHECK(r->e.ep != NULL);
    epersist_load(&r->e);
}

static void end(Run *r) {
    epersist_close(r->e.ep);
    r->e.ep = NULL;
    engine_free(&r->e);
    mgr_free(&r->mgr);
}

/* what terms and context a start finds */
static int finds(const char *id, const char *todos, const char *context) {
    Run r;
    begin(&r, id, AGM_MANUAL);
    int ok = !strcmp(r.e.todos_json ? r.e.todos_json : "", todos) &&
             !strcmp(r.e.sctx.n ? r.e.sctx.e[0].body : "", context);
    if (!ok) fprintf(stderr, "%s: todos \"%s\", context \"%s\"\n", id, r.e.todos_json ? r.e.todos_json : "",
                     r.e.sctx.n ? r.e.sctx.e[0].body : "");
    end(&r);
    return ok;
}

static void lay(const char *id, const char *what, const char *text, time_t when) {
    char path[400];
    snprintf(path, sizeof path, "%s/%s.%s", dir, id, what);
    CHECK(fs_write_file(path, text, strlen(text)) == 0);
    struct utimbuf t = { when, when };
    CHECK(utime(path, &t) == 0);
}

static int still_there(const char *id, const char *what, const char *text) {
    char path[400], *have = NULL;
    size_t n = 0;
    snprintf(path, sizeof path, "%s/%s.%s", dir, id, what);
    int ok = fs_read_file(path, &have, &n) == 0 && !strcmp(have, text);
    free(have);
    return ok;
}

#define TERMS(x) "{\"todos\":\"" x "\"}"
#define STATE(x) "{\"context\":[{\"key\":\"k\",\"body\":\"" x "\",\"author\":\"a\"}]}"

#ifdef FDX_HAVE_SQLITE
#include <sqlite3.h>

static void sql(const char *text) {
    char path[300], *err = NULL;
    sqlite3 *db = NULL;
    snprintf(path, sizeof path, "%s/engine.db", dir);
    CHECK(sqlite3_open(path, &db) == SQLITE_OK);
    if (sqlite3_exec(db, text, NULL, NULL, &err) != SQLITE_OK) { fprintf(stderr, "FAIL sql: %s\n", err); fails++; }
    sqlite3_close(db);
}

static void row(const char *id, const char *doc, time_t when) {
    char *s = sqlite3_mprintf("INSERT OR REPLACE INTO engine_snapshots(session_id, updated, doc) VALUES(%Q,%lld,%Q);",
                              id, (long long)when, doc);
    sql(s);
    sqlite3_free(s);
}

/* The database as v4.0.35 made it, with one conversation for each case. */
static void test_long_ago(time_t now) {
    const time_t month = now - 30 * 86400;
    sql("CREATE TABLE engine_snapshots(session_id TEXT PRIMARY KEY, updated INTEGER, doc TEXT);"
        "CREATE TABLE engine_events(session_id TEXT, seq INTEGER, event TEXT, json TEXT, ts INTEGER, PRIMARY KEY(session_id, seq));"
        "CREATE TABLE engine_tools(session_id TEXT, inv_id TEXT, ts INTEGER, tool TEXT, agent TEXT, status INTEGER,"
        " args TEXT, out TEXT, PRIMARY KEY(session_id, inv_id)); PRAGMA user_version = 1;");
    char *terms = xstrdupf(
        "{\"permission_mode\":\"acceptEdits\",\"todos\":\"mine\",\"goal\":\"all tests pass\",\"crons\":["
        "{\"id\":\"00000001\",\"prompt\":\"was due last week\",\"recurring\":false,\"created\":%lld,\"next\":%lld,\"schedule\":\"0 9 1 1 *\"},"
        "{\"id\":\"00000002\",\"prompt\":\"look at the build\",\"recurring\":true,\"created\":%lld,\"next\":%lld,\"schedule\":\"0 * * * *\"}]}",
        (long long)month, (long long)(now - 7 * 86400), (long long)(now - 3 * 86400), (long long)(now - 2 * 86400));
    row("0000000a/terms", terms, now - 2 * 86400);
    row("0000000a", "{\"added_dirs\":\"/usr\",\"mission\":{\"goal\":\"rewrite it\",\"state\":\"EXECUTING\"}}", now - 2 * 86400);
    row("0000000b/terms", "{\"permission_mode\":\"plan\"}", month);
    row("0000000c/terms", terms, month);
    row("0000000d/terms", "{\"permission_mode\":\"plan\"}", month);
    lay("0000000c", "terms.json", "{\"permission_mode\":\"manual\",\"todos\":\"newer\"}", now - 86400);
    free(terms);

    Run r;
    begin(&r, "0000000a", AGM_MANUAL);
    CHECK(mgr_mode(&r.mgr) == AGM_MANUAL);                          /* not looser than now */
    CHECK(r.e.todos_json && !strcmp(r.e.todos_json, "mine"));
    CHECK(sched_count(r.e.sched) == 1);                             /* what is past does not run */
    JVal *l = sched_list(r.e.sched);
    CHECK(!strcmp(j_as_str(j_obj_get(j_arr_get(l, 0), "id"), ""), "00000002"));
    CHECK(j_as_long(j_obj_get(j_arr_get(l, 0), "next"), 0) > now);  /* and nothing catches up */
    j_free(l);
    char *goal = goal_text(r.e.goal), *dirs = workdirs_list(WORKDIR_SESSION);
    CHECK(!goal && !*dirs && r.e.pause_new_work && r.e.mission.state == MS_EXECUTING);
    free(goal);
    free(dirs);
    const char *said = r.e.old_note ? r.e.old_note : "";
    CHECK(strstr(said, "\"look at the build\" (next ") && !strstr(said, "last week"));
    CHECK(strstr(said, "all tests pass") && strstr(said, "acceptEdits") && strstr(said, "/usr") && strstr(said, "rewrite it"));
    end(&r);
    begin(&r, "0000000a", AGM_MANUAL);
    CHECK(!r.e.old_note && sched_count(r.e.sched) == 1 && mgr_mode(&r.mgr) == AGM_MANUAL);       /* said once */
    end(&r);

    begin(&r, "0000000b", AGM_ACCEPT_EDITS);
    CHECK(mgr_mode(&r.mgr) == AGM_PLAN && !r.e.old_note);           /* stricter: it counts */
    end(&r);
    begin(&r, "0000000c", AGM_PLAN);                                /* something newer was saved */
    CHECK(mgr_mode(&r.mgr) == AGM_MANUAL && !strcmp(r.e.todos_json, "newer") && !r.e.old_note && !sched_count(r.e.sched));
    end(&r);
    /* a mode saved from now on is the person's own again */
    begin(&r, "0000000d", AGM_MANUAL);
    mgr_set_mode(&r.mgr, AGM_ACCEPT_EDITS);
    engine_terms_save(&r.e);
    end(&r);
    begin(&r, "0000000d", AGM_MANUAL);
    CHECK(mgr_mode(&r.mgr) == AGM_ACCEPT_EDITS);
    end(&r);
}

static void test_which_one(time_t now) {
    lay("00000001", "terms.json", TERMS("file"), now - 100);
    lay("00000001", "state.json", STATE("file"), now - 100);
    CHECK(finds("00000001", "file", "file") && finds("00000001", "file", "file"));
    CHECK(still_there("00000001", "terms.json", TERMS("file")) && still_there("00000001", "state.json", STATE("file")));

    row("00000002/terms", TERMS("base"), now - 100);
    row("00000002", STATE("base"), now - 100);
    CHECK(finds("00000002", "base", "base"));

    row("00000003/terms", TERMS("base"), now - 100);                /* each part for itself */
    row("00000003", STATE("base"), now - 300);
    lay("00000003", "terms.json", TERMS("file"), now - 200);
    lay("00000003", "state.json", STATE("file"), now - 200);
    CHECK(finds("00000003", "base", "file"));

    row("00000004/terms", TERMS("base"), now - 300);                /* only one half is in a file */
    row("00000004", STATE("base"), now - 300);
    lay("00000004", "terms.json", TERMS("file"), now - 200);
    CHECK(finds("00000004", "file", "base"));

    row("00000005/terms", TERMS("base"), now - 300);                /* a damaged file, a damaged row */
    row("00000005", "{\"context\":[{", now - 100);
    lay("00000005", "terms.json", "{\"todos\":\"fi", now - 200);
    lay("00000005", "state.json", STATE("file"), now - 200);
    CHECK(finds("00000005", "base", "file") && still_there("00000005", "terms.json", "{\"todos\":\"fi"));

    /* taken over once: a copy of the home folder has new times, but the same
     * text; an earlier release writes a new one */
    Run r;
    begin(&r, "00000001", AGM_MANUAL);
    free(r.e.todos_json);
    r.e.todos_json = xstrdup("after");
    engine_terms_save(&r.e);
    end(&r);
    lay("00000001", "terms.json", TERMS("file"), now + 100);
    CHECK(finds("00000001", "after", "file"));
    lay("00000001", "terms.json", TERMS("again"), now + 200);
    CHECK(finds("00000001", "again", "file"));

    char *agent;
    lay("00000006", "terms.json", "{\"agent\":\"reviewer\",\"todos\":\"t\"}", now - 100);
    CHECK((agent = epersist_agent(proj, "00000006")) && !strcmp(agent, "reviewer"));
    free(agent);
    lay("00000007", "terms.json", TERMS("copied"), now - 100);
    epersist_copy_terms(proj, "00000007", "00000008");
    CHECK(finds("00000008", "copied", ""));
}

#define EVENT(n, x) "{\"seq\":" #n ",\"json\":{\"event\":\"e\",\"sequence\":" #n ",\"x\":\"" x "\"}}\n"

static void test_events(time_t now) {
    sql("INSERT INTO engine_events VALUES('00000009',1,'e','{\"x\":\"base\"}',1),('00000009',7,'e','{\"x\":\"base\"}',1);");
    lay("00000009", "events.jsonl", EVENT(1, "one") EVENT(2, "two") "{\"seq\":3,\"js", now - 100);
    EPersist *p = epersist_open(proj, "00000009");
    char **v = NULL;
    CHECK(epersist_last_seq(p) == 2);
    size_t n = epersist_load_events(p, 0, &v);
    CHECK(n == 2 && strstr(v[0], "one") && strstr(v[1], "two"));
    while (n) free(v[--n]);
    free(v);
    epersist_log_event(p, 3, "e", "{\"x\":\"three\"}");
    epersist_close(p);
    p = epersist_open(proj, "00000009");
    CHECK(epersist_last_seq(p) == 3);
    epersist_close(p);
    lay("0000000e", "events.jsonl", "broken\n", now);
    sql("INSERT INTO engine_events VALUES('0000000e',4,'e','{}',1);");
    p = epersist_open(proj, "0000000e");
    CHECK(epersist_last_seq(p) == 4);
    epersist_close(p);
}

static long count_of(const char *what) {
    char path[300], text[300];
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    long n = -1;
    snprintf(path, sizeof path, "%s/engine.db", dir);
    snprintf(text, sizeof text, "SELECT count(*) FROM engine_events WHERE session_id %s;", what);
    if (sqlite3_open(path, &db) == SQLITE_OK && sqlite3_prepare_v2(db, text, -1, &st, NULL) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW) n = (long)sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(db);
    return n;
}

/* The limit of the stream: a database from before it worked opens with all of
 * its conversation, and no session grows without end. */
static void test_bounded(time_t now) {
    sql("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<30000)"
        " INSERT INTO engine_events SELECT '00000010', i, 'e', '{\"sequence\":'||i||'}', 1 FROM n;"
        "INSERT INTO engine_events SELECT '00000011', seq, event, json, ts FROM engine_events WHERE session_id='00000010' AND seq<=5000;"
        "INSERT INTO engine_events SELECT '00000010/before', seq, event, json, ts FROM engine_events WHERE session_id='00000010' AND seq<=5000;");
    row("00000010/terms", TERMS("mine"), now);
    row("00000010", STATE("mine"), now);
    CHECK(finds("00000010", "mine", "mine"));
    CHECK(count_of("= '00000010'") == 4096 && count_of("= '00000010/before'") == 4096);
    CHECK(count_of("= '00000011'") == 5000);                /* another one, until it is opened */
    EPersist *p = epersist_open(proj, "00000010");
    CHECK(epersist_last_seq(p) == 30000);
    for (long i = 30001; i <= 30500; i++) {
        char json[60];
        snprintf(json, sizeof json, "{\"sequence\":%ld}", i);
        epersist_log_event(p, i, "e", json);
    }
    long n = count_of("= '00000010'");
    CHECK(n >= 4096 && n < 4096 + 100);
    char **v = NULL;
    size_t nv = epersist_load_events(p, 30498, &v);         /* the newest are those that stay */
    CHECK(nv == 2 && strstr(v[1], "30500"));
    while (nv) free(v[--nv]);
    free(v);
    epersist_close(p);
    CHECK(finds("00000010", "mine", "mine") && count_of("= '00000010'") == 4096);
}
#endif

int main(void) {
    CHECK(mkdtemp(home) != NULL);
    setenv("HOME", home, 1);
    snprintf(dir, sizeof dir, "%s/.local/share/fdx/engine", home);
    snprintf(proj, sizeof proj, "%s/proj", home);
    fs_mkdir_p(dir);
    fs_mkdir_p(proj);
    config_defaults(&cfg);
    time_t now = time(NULL);
#ifdef FDX_HAVE_SQLITE
    test_long_ago(now);
    test_which_one(now);
    test_events(now);
    test_bounded(now);
#endif
    /* a conversation that goes takes its files along, and comes back empty */
    lay("0000000f", "terms.json", TERMS("file"), now);
    lay("0000000f", "state.json", STATE("file"), now);
    CHECK(finds("0000000f", "file", "file"));
    epersist_forget("0000000f");
    CHECK(!still_there("0000000f", "terms.json", TERMS("file")) && finds("0000000f", "", ""));
    if (fails == 0) { printf("test_persist: OK\n"); return 0; }
    fprintf(stderr, "test_persist: %d failed, its files are in %s\n", fails, home);
    return 1;
}
