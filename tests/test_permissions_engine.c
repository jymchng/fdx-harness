/* fdx - tests/test_permissions_engine.c
 * Integration: permission rules gate real tool invocations through the
 * execution engine. A denied command never executes; an allowed command
 * runs without an approval prompt even when the class is not auto-approved. */
#include "../src/engine/engine.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

int main(void) {
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-perm-engine");
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf %s && mkdir -p %s", proj, proj);
    system(cmd);

    /* plan-mode read-only classifier: inspection yes, mutation no */
    CHECK(perm_command_read_only("ls -la"));
    CHECK(perm_command_read_only("git status"));
    CHECK(perm_command_read_only("grep -rn foo src"));
    CHECK(!perm_command_read_only("touch x"));
    CHECK(!perm_command_read_only("ls; rm -rf x"));
    CHECK(!perm_command_read_only("cat a > b"));
    CHECK(!perm_command_read_only("git branch -D main"));
    CHECK(!perm_command_read_only("sed -i s/a/b/ f"));

    Config cfg;
    config_defaults(&cfg);
    cfg.auto_approve_commands = 0;       /* shell commands normally need approval */
    config_perm_add(&cfg.perm_deny,  "Bash(touch *)", PERM_SRC_RUNTIME);
    config_perm_add(&cfg.perm_allow, "Bash(echo *)",  PERM_SRC_RUNTIME);
    config_perm_add(&cfg.perm_ask,   "Bash(whoami)",  PERM_SRC_RUNTIME);
    config_perm_add(&cfg.perm_deny,  "WebFetch",      PERM_SRC_RUNTIME);
    config_perm_add(&cfg.perm_deny,  "WebSearch",     PERM_SRC_RUNTIME);
    /* project scope: what "don't ask again (this project)" writes */
    char dirrule[400];
    snprintf(dirrule, sizeof dirrule, "Bash(mkdir -p %s/scoped-dir)", proj);
    config_perm_add(&cfg.perm_allow, dirrule, PERM_SRC_RUNTIME);

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = mgr_create_idle(&mgr, "permission test");
    snprintf(lead->name, sizeof lead->name, "lead");
    mgr_set_role(lead, ROLE_LEAD, CAP_DEFAULT);

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "testperm", proj, eerr, sizeof eerr) == 0);

    char *out = NULL;
    char err[256];
    char marker[300];
    snprintf(marker, sizeof marker, "%s/denied.txt", proj);

    /* deny: the command must never run */
    unlink(marker);
    out = NULL;
    int rc = engine_tool_execute(&e, "lead", "run", "touch denied.txt", NULL, NULL,
                                 &out, err, sizeof err);
    CHECK(access(marker, F_OK) != 0);    /* no side effect */
    CHECK(rc == -1);
    CHECK(strstr(err, "denied"));
    free(out);

    /* ask: forced prompt (no prompt channel here -> refused) */
    out = NULL;
    rc = engine_tool_execute(&e, "lead", "run", "whoami", NULL, NULL,
                             &out, err, sizeof err);
    CHECK(rc == -1);
    CHECK(strstr(err, "approval"));
    free(out);

    /* allow: runs without an approval prompt despite auto_approve_commands=0 */
    char allowed[300];
    snprintf(allowed, sizeof allowed, "%s/allowed.txt", proj);
    unlink(allowed);
    out = NULL;
    rc = engine_tool_execute(&e, "lead", "run", "echo hello > allowed.txt", NULL, NULL,
                             &out, err, sizeof err);
    CHECK(rc == 0);
    CHECK(access(allowed, F_OK) == 0);
    free(out);

    /* the rule for echo covers neither a command joined to it nor a file
     * outside the project: the marker is never written */
    static const char *const JOINED[] = {
        "echo a; touch joined.txt", "echo a && touch joined.txt", "echo a | tee joined.txt",
        "echo a\ntouch joined.txt", "echo $(touch joined.txt)", "echo `touch joined.txt`",
    };
    char joined[300];
    snprintf(joined, sizeof joined, "%s/joined.txt", proj);
    config_perm_add(&cfg.perm_allow, "Bash(printf *)", PERM_SRC_RUNTIME);
    for (size_t i = 0; i < sizeof JOINED / sizeof JOINED[0]; i++) {
        char *in = strdup(JOINED[i]);
        /* not `touch` itself: the deny rule above would stop that one */
        for (char *t; (t = strstr(in, "touch")) != NULL; ) memcpy(t, "mkdir", 5);
        out = NULL;
        rc = engine_tool_execute(&e, "lead", "run", in, NULL, NULL, &out, err, sizeof err);
        CHECK(rc == -1);
        CHECK(access(joined, F_OK) != 0);
        rmdir(joined); unlink(joined);
        free(out); free(in);
    }
    out = NULL;
    rc = engine_tool_execute(&e, "lead", "run", "printf x > ../fdx-test-perm-outside", NULL, NULL,
                             &out, err, sizeof err);
    CHECK(rc == -1);
    CHECK(access("/tmp/fdx-test-perm-outside", F_OK) != 0);
    unlink("/tmp/fdx-test-perm-outside");
    free(out);

    /* the saved command runs without a prompt; another one that names the
     * same directory does not */
    char scoped[400], scopeddir[300];
    snprintf(scoped, sizeof scoped, "mkdir -p %s/scoped-dir", proj);
    snprintf(scopeddir, sizeof scopeddir, "%s/scoped-dir", proj);
    unlink(scopeddir);
    out = NULL;
    rc = engine_tool_execute(&e, "lead", "run", scoped, NULL, NULL, &out, err, sizeof err);
    CHECK(rc == 0);
    CHECK(access(scopeddir, F_OK) == 0);
    free(out);
    snprintf(scoped, sizeof scoped, "mkdir -p %s/other-dir", proj);
    CHECK(perm_evaluate(&cfg, "run", scoped) != PERM_ALLOW);

    /* a command that only looks runs in a trusted project; rules come first */
    static const struct { const char *cmd; int level, rc; } LOOKS[] = {
        { "ls | head -1", PROJECT_TRUSTED, 0 }, { "ls | head -1", PROJECT_PRINT, -1 },
        { "ls | head -1", PROJECT_UNTRUSTED, -1 }, { "pwd > looked.txt", PROJECT_TRUSTED, -1 },
        { "ls | whoami", PROJECT_TRUSTED, -1 }, { "stat .", PROJECT_TRUSTED, -1 },
        { "ls; touch looked.txt", PROJECT_TRUSTED, -1 }, { "ls ..", PROJECT_TRUSTED, -1 },
    };
    config_perm_add(&cfg.perm_deny, "Bash(stat *)", PERM_SRC_RUNTIME);
    for (size_t i = 0; i < sizeof LOOKS / sizeof LOOKS[0]; i++) {
        cfg.project_level = LOOKS[i].level;
        out = NULL;
        rc = engine_tool_execute(&e, "lead", "run", LOOKS[i].cmd, NULL, NULL, &out, err, sizeof err);
        if (rc != LOOKS[i].rc) { fprintf(stderr, "FAIL %s: %d\n", LOOKS[i].cmd, rc); fails++; }
        free(out);
    }
    cfg.project_level = PROJECT_UNTRUSTED;

    /* what other programs run is not covered by an allow rule for files */
    config_perm_add(&cfg.perm_allow, "Write", PERM_SRC_RUNTIME);
    cfg.auto_approve_writes = 1;
    snprintf(cmd, sizeof cmd, "mkdir -p %s/.git/hooks %s/sub; ln -s ../.git/hooks %s/sub/h", proj, proj, proj);
    system(cmd);
    static const char *const GUARDED[] = {
        ".git/hooks/pre-commit", "./.git/hooks/pre-commit", "sub/../.git/hooks/pre-commit",
        "sub/h/pre-commit", ".bashrc", ".fdx/settings.json", ".mcp.json",
    };
    for (size_t i = 0; i < sizeof GUARDED / sizeof GUARDED[0]; i++) {
        char at[400];
        snprintf(at, sizeof at, "%s/%s", proj, GUARDED[i]);
        out = NULL;
        rc = engine_tool_execute(&e, "lead", "write", GUARDED[i], "x", NULL, &out, err, sizeof err);
        CHECK(rc == -1);
        CHECK(access(at, F_OK) != 0);
        unlink(at);
        free(out);
    }
    out = NULL;
    rc = engine_tool_execute(&e, "lead", "write", "sub/plain.txt", "x", NULL, &out, err, sizeof err);
    CHECK(rc == 0);
    free(out);

    /* a denied file stays unread however it is spelled, and out of searches */
    snprintf(cmd, sizeof cmd, "echo MARK-secret > %s/.env; echo MARK-plain > %s/open.txt; "
                              "ln -s ../.env %s/sub/link", proj, proj, proj);
    system(cmd);
    config_perm_add(&cfg.perm_deny, "Read(./.env)", PERM_SRC_RUNTIME);
    static const char *const SPELLED[] = { "./.env", ".env", "sub/../.env", ".//.env", "sub/link" };
    for (size_t i = 0; i < sizeof SPELLED / sizeof SPELLED[0]; i++) {
        out = NULL;
        rc = engine_tool_execute(&e, "lead", "read", SPELLED[i], NULL, NULL, &out, err, sizeof err);
        CHECK(rc == -1 && !(out && strstr(out, "MARK")));
        free(out);
    }
    out = NULL;
    rc = engine_tool_execute(&e, "lead", "search", "MARK", NULL, NULL, &out, err, sizeof err);
    CHECK(rc == 0 && out && strstr(out, "MARK-plain") && !strstr(out, "MARK-secret"));
    free(out);
    CHECK(perm_evaluate_in(&cfg, proj, "run", "cat .env") == PERM_DENY);
    CHECK(perm_evaluate_in(&cfg, proj, "run", "echo a; head -1 < sub/../.env") == PERM_DENY);
    CHECK(perm_evaluate_in(&cfg, proj, "run", "cat open.txt") != PERM_DENY);

    /* the read-only network tool goes through the same deny rules (no
     * request is made: the rule stops it before execution) */
    out = NULL;
    rc = engine_tool_execute(&e, "lead", "web.fetch", "https://example.com", NULL, NULL,
                             &out, err, sizeof err);
    CHECK(rc == -1);
    CHECK((out && strstr(out, "permission rule")) || strstr(err, "permission rule"));
    free(out);
    out = NULL;
    rc = engine_tool_execute(&e, "lead", "web.search", "fdx parity", NULL, NULL,
                             &out, err, sizeof err);
    CHECK(rc == -1);
    CHECK((out && strstr(out, "permission rule")) || strstr(err, "permission rule"));
    free(out);

    engine_free(&e);
    mgr_free(&mgr);
    char cmd2[300];
    snprintf(cmd2, sizeof cmd2, "rm -rf %s", proj);
    system(cmd2);
    if (fails == 0) { printf("test_permissions_engine: ALL PASSED\n"); return 0; }
    printf("test_permissions_engine: %d FAILURES\n", fails);
    return 1;
}
