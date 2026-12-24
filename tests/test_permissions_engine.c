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
    /* project/dir scope: what "always allow access to <dir>" writes */
    char dirrule[400];
    snprintf(dirrule, sizeof dirrule, "Bash(*%s*)", proj);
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

    /* project/dir allow: a command mentioning the project dir runs without
     * a prompt, while an unrelated path is still not covered by that rule */
    char scoped[400], scopeddir[300];
    snprintf(scoped, sizeof scoped, "mkdir -p %s/scoped-dir", proj);
    snprintf(scopeddir, sizeof scopeddir, "%s/scoped-dir", proj);
    unlink(scopeddir);
    out = NULL;
    rc = engine_tool_execute(&e, "lead", "run", scoped, NULL, NULL, &out, err, sizeof err);
    CHECK(rc == 0);
    CHECK(access(scopeddir, F_OK) == 0);
    free(out);
    CHECK(perm_evaluate(&cfg, "run", "mkdir -p /elsewhere/dir") != PERM_ALLOW);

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
