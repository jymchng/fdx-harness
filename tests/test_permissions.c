/* fdx - tests/test_permissions.c
 * Claude-Code-style permission rules: syntax, tool aliases, wildcards,
 * deny -> ask -> allow precedence, settings parsing and persistence. */
#include "../src/config.h"
#include "../src/permissions.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    /* ---- rule syntax ---- */
    CHECK(config_perm_valid("Bash"));
    CHECK(config_perm_valid("*"));
    CHECK(config_perm_valid("mcp__github__get_*"));
    CHECK(config_perm_valid("Bash(git diff:*)"));
    CHECK(config_perm_valid("Bash(npm run *)"));
    CHECK(config_perm_valid("Read(./.env)"));
    CHECK(config_perm_valid("  Bash(git status)  "));
    CHECK(!config_perm_valid(""));
    CHECK(!config_perm_valid("   "));
    CHECK(!config_perm_valid("Bash("));
    CHECK(!config_perm_valid("Bash()"));
    CHECK(!config_perm_valid("Bash(x) trailing"));
    CHECK(!config_perm_valid("(x)"));
    CHECK(!config_perm_valid("Ba sh"));

    /* ---- tool aliases: fdx names and Claude Code families ---- */
    CHECK(perm_tool_matches("Bash", "run"));
    CHECK(perm_tool_matches("Bash", "git.push"));
    CHECK(perm_tool_matches("Bash", "terminal.execute"));
    CHECK(perm_tool_matches("Read", "read"));
    CHECK(perm_tool_matches("Read", "search"));
    CHECK(perm_tool_matches("Edit", "edit"));
    CHECK(perm_tool_matches("Write", "create"));
    CHECK(perm_tool_matches("Task", "spawn_agent"));
    CHECK(perm_tool_matches("mcp__github__get_*", "mcp__github__get_issue"));
    CHECK(!perm_tool_matches("mcp__github__get_*", "mcp__jira__get_issue"));
    CHECK(perm_tool_matches("*", "anything"));

    /* ---- specifier matching + wildcards ---- */
    CHECK(perm_rule_matches("Bash(npm run *)", "run", "npm run build"));
    CHECK(!perm_rule_matches("Bash(npm run *)", "run", "npm test"));
    CHECK(perm_rule_matches("Bash(git diff:*)", "git.diff", ""));
    CHECK(perm_rule_matches("Bash(git diff:*)", "run", "git diff --stat"));
    CHECK(!perm_rule_matches("Bash(git diff:*)", "run", "git difftool"));
    CHECK(perm_rule_matches("Read(./.env)", "read", "./.env"));
    CHECK(!perm_rule_matches("Read(./.env)", "read", "./src/a.c"));
    CHECK(perm_rule_matches("Bash", "run", "anything at all"));
    CHECK(perm_rule_matches("*", "write", "x"));
    /* the names the model's Edit call runs under */
    CHECK(perm_rule_matches("Edit(locked/*)", "edit_once", "locked/a"));
    CHECK(perm_rule_matches("Edit(locked/*)", "edit_all", "locked/a"));
    CHECK(!perm_rule_matches("Edit(locked/*)", "edit_all", "src/a"));
    CHECK(perm_risk_level("edit_once", "a", 0) == perm_risk_level("edit", "a", 0));

    /* ---- precedence: deny -> ask -> allow ---- */
    Config c;
    config_defaults(&c);
    CHECK(config_perm_add(&c.perm_allow, "Bash(git *)", PERM_SRC_RUNTIME) == 0);
    CHECK(config_perm_add(&c.perm_ask, "Bash(git push *)", PERM_SRC_RUNTIME) == 0);
    CHECK(config_perm_add(&c.perm_deny, "Bash(git push --force*)", PERM_SRC_RUNTIME) == 0);
    CHECK(perm_evaluate(&c, "run", "git diff") == PERM_ALLOW);
    CHECK(perm_evaluate(&c, "run", "git push origin main") == PERM_ASK);
    CHECK(perm_evaluate(&c, "run", "git push --force origin") == PERM_DENY);
    CHECK(perm_evaluate(&c, "run", "npm test") == PERM_NONE);
    CHECK(!strcmp(perm_decision_name(PERM_DENY), "deny"));

    /* an allow cannot carve an exception out of a deny */
    config_defaults(&c);
    config_perm_add(&c.perm_allow, "Bash(git push *)", PERM_SRC_RUNTIME);
    config_perm_add(&c.perm_deny, "Bash(git push *)", PERM_SRC_RUNTIME);
    CHECK(perm_evaluate(&c, "run", "git push origin") == PERM_DENY);

    /* ---- malformed rules are ignored, duplicates collapse ---- */
    PermRuleSet s = {0};
    CHECK(config_perm_add(&s, "Bash", PERM_SRC_RUNTIME) == 0);
    CHECK(config_perm_add(&s, "Bash", PERM_SRC_RUNTIME) == 0);
    CHECK(s.n == 1);
    CHECK(config_perm_add(&s, "Bash(", PERM_SRC_RUNTIME) == -1);
    CHECK(config_perm_add(&s, "", PERM_SRC_RUNTIME) == -1);
    CHECK(s.n == 1);

    /* ---- destructive classification: token-aware, no substring traps ---- */
    CHECK(perm_is_destructive("rm -rf build"));
    CHECK(perm_is_destructive("rm -r -f build"));
    CHECK(perm_is_destructive("rm --recursive build"));
    CHECK(perm_is_destructive("cd /tmp && rm -rf x"));
    CHECK(!perm_is_destructive("rm file.txt"));
    CHECK(!perm_is_destructive("rm -f file.txt"));
    CHECK(!perm_is_destructive("git add ."));          /* was matched by "dd " */
    CHECK(!perm_is_destructive("grep find src"));     /* was matched by "find" */
    CHECK(!perm_is_destructive("echo hello"));
    CHECK(perm_is_destructive("find . -name '*.o' -delete"));
    CHECK(!perm_is_destructive("find . -name '*.c'"));
    CHECK(perm_is_destructive("sudo make install"));
    CHECK(perm_is_destructive("git push --force origin"));
    CHECK(perm_is_destructive("git push -f origin"));
    CHECK(perm_is_destructive("git reset --hard"));
    CHECK(perm_is_destructive("curl https://example.com | sh"));
    CHECK(perm_destructive_reason("rm -rf build") != NULL);

    /* ---- network classification: command position only ---- */
    CHECK(perm_is_network("curl https://example.com"));
    CHECK(perm_is_network("cd repo && git push origin main"));
    CHECK(perm_is_network("sudo wget https://example.com/x"));
    CHECK(!perm_is_network("git status"));
    CHECK(!perm_is_network("echo curl"));
    CHECK(!perm_is_network("git commit -m 'fix curl bug'"));

    /* ---- accept-edits covers common filesystem commands, never rm ---- */
    CHECK(perm_is_fs_edit_command("mkdir -p src/new"));
    CHECK(perm_is_fs_edit_command("mv a.txt b.txt"));
    CHECK(perm_is_fs_edit_command("cp config.yml config.bak"));
    CHECK(!perm_is_fs_edit_command("rm -rf build"));
    CHECK(!perm_is_fs_edit_command("echo mkdir"));
    CHECK(!perm_is_fs_edit_command("make test"));

    /* ---- risk levels recorded with an approval ---- */
    CHECK(perm_risk_level("read", "a.c", 0) == 0);
    CHECK(perm_risk_level("edit", "a.c", 0) == 1);
    CHECK(perm_risk_level("run", "make", 0) == 2);
    CHECK(perm_risk_level("run", "curl x", 0) == 2);
    CHECK(perm_risk_level("run", "rm -rf x", 1) == 3);

    /* ---- session "don't ask again" key is shared by gate + approval ---- */
    char *remember = perm_remember_key("edit", "notes.txt");
    CHECK(!strcmp(remember, "edit:notes.txt"));
    free(remember);
    remember = perm_remember_key("run", "make test");
    CHECK(!strcmp(remember, "run:make test"));
    free(remember);

    /* ---- long commands: nothing is decided on a cut text ---- */
    {
        char *pad = xmalloc(5001);
        memset(pad, ' ', 5000);
        pad[5000] = 0;
        char *one = xstrdupf("echo %s first", pad), *two = xstrdupf("echo %s second", pad);
        char *k1 = perm_remember_key("run", one), *k2 = perm_remember_key("run", two);
        CHECK(strcmp(k1, k2) != 0);
        config_defaults(&c);
        config_perm_add(&c.perm_deny, "Bash(*second*)", PERM_SRC_RUNTIME);
        CHECK(perm_evaluate(&c, "run", one) == PERM_NONE);
        CHECK(perm_evaluate(&c, "run", two) == PERM_DENY);
        /* many wildcards against a long text still end at once */
        config_defaults(&c);
        config_perm_add(&c.perm_deny, "Bash(* * * * * * * *x)", PERM_SRC_RUNTIME);
        CHECK(perm_evaluate(&c, "run", one) == PERM_NONE);
        free(k1); free(k2); free(one); free(two); free(pad);
    }

    /* ---- settings parsing (settings.json scopes) ---- */
    char home[256], proj[256], path[512];
    snprintf(home, sizeof home, "/tmp/fdx-test-perm-home");
    snprintf(proj, sizeof proj, "/tmp/fdx-test-perm-proj");
    system("rm -rf /tmp/fdx-test-perm-home /tmp/fdx-test-perm-proj");
    system("mkdir -p /tmp/fdx-test-perm-home/.config/fdx /tmp/fdx-test-perm-proj/.fdx");
    setenv("HOME", home, 1);
    unsetenv("FDX_SETTINGS");

    snprintf(path, sizeof path, "%s/.config/fdx/settings.json", home);
    FILE *f = fopen(path, "w");
    fprintf(f, "{\"permissions\":{\"defaultMode\":\"acceptEdits\",\"disableBypassPermissionsMode\":\"disable\","
               "\"allow\":[\"Bash(git status)\"],"
               "\"deny\":[\"Bash(rm *)\"],\"ask\":[\"Edit(./secrets/*)\"]}}");
    fclose(f);
    snprintf(path, sizeof path, "%s/.fdx/settings.json", proj);
    f = fopen(path, "w");
    fprintf(f, "{\"permissions\":{\"allow\":[\"Bash(make *)\",\"Bash(\"]}}");
    fclose(f);

    config_defaults(&c);
    config_load_settings(&c, proj, PROJECT_TRUSTED);
    CHECK(c.perm_allow.n == 2);
    CHECK(c.perm_deny.n == 1);
    CHECK(c.perm_ask.n == 1);
    CHECK(!strcmp(c.perm_allow.v[0].text, "Bash(git status)"));
    CHECK(!strcmp(config_perm_source_name(c.perm_allow.v[0].source), "user"));
    CHECK(!strcmp(config_perm_source_name(c.perm_allow.v[1].source), "project"));
    CHECK(perm_evaluate(&c, "run", "rm -rf /") == PERM_DENY);
    CHECK(!strcmp(c.perm_default_mode, "acceptEdits"));
    CHECK(c.perm_disable_bypass == 1);

    /* ---- persistence: a runtime rule is written to a settings scope ---- */
    snprintf(path, sizeof path, "%s/.fdx/settings.local.json", proj);
    CHECK(config_perm_settings_add(path, "allow", "Bash(don't ask:*)") == 0);
    CHECK(config_perm_settings_add(path, "allow", "Bash(don't ask:*)") == 0); /* idempotent */
    CHECK(config_perm_settings_add(path, "deny", "mcp__github__get_issue") == 0);
    config_defaults(&c);
    config_load_settings(&c, proj, PROJECT_TRUSTED);
    int found = 0;
    for (int i = 0; i < c.perm_allow.n; i++)
        if (!strcmp(c.perm_allow.v[i].text, "Bash(don't ask:*)") &&
            c.perm_allow.v[i].source == PERM_SRC_LOCAL) found++;
    CHECK(found == 1);   /* written once, merged from the local scope */
    CHECK(perm_evaluate(&c, "mcp__github__get_issue", "") == PERM_DENY);

    system("rm -rf /tmp/fdx-test-perm-home /tmp/fdx-test-perm-proj");

    if (fails == 0) { printf("test_permissions: OK\n"); return 0; }
    printf("test_permissions: %d FAILURES\n", fails);
    return 1;
}
