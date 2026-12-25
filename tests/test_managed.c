/* fdx - tests/test_managed.c: what an organization sets, and that nobody
 * below it gets around it. The reader is built into this suite, with a folder
 * of the test in place of /etc/claude-code. */
#define FDX_MANAGED_TEST
#include "../src/agent/automem.h"
#include "../src/managed.c"

#include "../src/agent/boxnet.h"
#include "../src/agent/mcp.h"
#include "../src/agent/memory.h"
#include "../src/agents.h"
#include "../src/config.h"
#include "../src/plugin_store.h"
#include "../src/pluginset.h"
#include "../src/permissions.h"
#include "../src/runopts.h"
#include "../src/skills.h"
#include "../src/trust.h"

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char TOP[64], ORG[96], HOME_DIR[96], PROJ[96];
static Config c;

static void put(const char *dir, const char *name, const char *text) {
    char *path = path_join(dir, name), *cut;
    *(cut = strrchr(path, '/')) = 0;
    fs_mkdir_p(path);
    *cut = '/';
    CHECK(fs_write_file(path, text, strlen(text)) == 0);
    chmod(path, 0644);
    free(path);
}

static void gone(const char *dir, const char *name) {
    char *path = path_join(dir, name);
    unlink(path);
    free(path);
}

/* no files, no options, no rules */
static void clean_slate(void) {
    static const char *const ORG_FILES[] = { "managed-settings.json", "managed-mcp.json", "CLAUDE.md", "managed-settings.d/10-a.json",
                                             "managed-settings.d/20-b.json", "managed-settings.d/.hidden.json",
                                             "managed-settings.d/note.txt" };
    static const char *const HOME_FILES[] = { ".claude/settings.json", ".config/fdx/settings.json", ".config/fdx/config.toml",
                                              ".claude/CLAUDE.md" };
    static const char *const PROJ_FILES[] = { ".claude/settings.json", ".fdx/settings.json", ".fdx/settings.local.json", ".mcp.json",
                                              "CLAUDE.md" };
    for (size_t i = 0; i < sizeof ORG_FILES / sizeof *ORG_FILES; i++) gone(ORG, ORG_FILES[i]);
    for (size_t i = 0; i < sizeof HOME_FILES / sizeof *HOME_FILES; i++) gone(HOME_DIR, HOME_FILES[i]);
    for (size_t i = 0; i < sizeof PROJ_FILES / sizeof *PROJ_FILES; i++) gone(PROJ, PROJ_FILES[i]);
    run_options_set(NULL);
    unsetenv("FDX_PERMISSION_MODE");
}

static void org(const char *json) { put(ORG, "managed-settings.json", json); }
static void person(const char *json) { put(HOME_DIR, ".config/fdx/settings.json", json); }
static void project(const char *json) { put(PROJ, ".fdx/settings.json", json); }

static void load_all(void) {
    config_load(&c, NULL);
    config_load_settings(&c, PROJ, PROJECT_TRUSTED);
}

/* Everybody below the organization says the same: person, project, its local
 * file and --settings. */
static void all_say(const char *json) {
    person(json);
    project(json);
    put(PROJ, ".fdx/settings.local.json", json);
    char *run = xstrdupf("{\"settings\":%s}", json);
    CHECK(run_options_set(run) == 0);
    free(run);
}

static PermDecision may(const char *command) { return perm_evaluate_call(&c, PROJ, "run", command, NULL); }

static int noted(const char *text) {
    const char *n = managed_settings(0)->notes;
    return n && strstr(n, text);
}

/* ---- the files ---- */

static void test_none(void) {
    clean_slate();
    const ManagedSettings *m = managed_settings(1);
    CHECK(!m->root && !m->mcp && !m->memory && !m->notes && !m->fatal && !managed_source_name(m));
    CHECK(managed_start() == 0 && !managed_flag(m, "allowManagedHooksOnly") && !managed_locks(m, "mcp"));
}

static void test_merge(void) {
    clean_slate();
    org("{\"language\":\"one\",\"permissions\":{\"deny\":[\"Bash(a)\",\"Bash(b)\"],\"defaultMode\":\"plan\"},\"env\":{\"A\":\"1\"},"
        "\"cleanupPeriodDays\":5}");
    put(ORG, "managed-settings.d/20-b.json", "{\"language\":\"three\",\"cleanupPeriodDays\":null}");
    put(ORG, "managed-settings.d/10-a.json", "{\"language\":\"two\",\"permissions\":{\"deny\":[\"Bash(b)\",\"Bash(c)\"]},\"env\":{\"B\":\"2\"}}");
    put(ORG, "managed-settings.d/.hidden.json", "{\"language\":\"hidden\"}");
    put(ORG, "managed-settings.d/note.txt", "no JSON at all");
    const ManagedSettings *m = managed_settings(1);
    char *all = j_dump(m->root);
    CHECK(!m->fatal && !m->notes && m->file == 1 && m->dropins == 2);
    CHECK(!strcmp(j_as_str(j_obj_get(m->root, "language"), ""), "three"));
    CHECK(j_arr_len(j_obj_get(j_obj_get(m->root, "permissions"), "deny")) == 3);
    CHECK(strstr(all, "\"A\":\"1\"") && strstr(all, "\"B\":\"2\"") && strstr(all, "plan") && !strstr(all, "cleanup"));
    CHECK(!strcmp(managed_source_name(m), "Enterprise managed settings (file + drop-ins)"));
    free(all);
    gone(ORG, "managed-settings.json");
    CHECK(!strcmp(managed_source_name(managed_settings(1)), "Enterprise managed settings (drop-ins)"));
}

static void test_broken(void) {
    static const char *const BAD[] = { "{\"a\":1", "[1]", "\"text\"" };
    for (size_t i = 0; i < 3; i++) {
        clean_slate();
        CHECK(!managed_settings(1)->fatal);
        put(ORG, "managed-settings.d/10-a.json", BAD[i]);
        /* at the start: no fdx (a program that runs keeps what it had, see below) */
        ManagedSettings *m = load();
        CHECK(m->fatal && strstr(m->fatal, "10-a.json"));
        drop(m);
    }
    clean_slate();
    org("");                                    /* empty: nothing set, but managed */
    CHECK(!managed_settings(1)->fatal && managed_source_name(managed_settings(0)));
    put(ORG, "managed-mcp.json", "{\"mcpServers\":[]}");
    ManagedSettings *m = load();
    CHECK(m->fatal && strstr(m->fatal, "managed-mcp.json"));
    drop(m);
    clean_slate();
    char *link = path_join(ORG, "managed-settings.json");
    CHECK(symlink("/nonexistent/fdx-policy.json", link) == 0);
    m = load();                                 /* a link to nowhere is said, not taken for "none" */
    CHECK(m->fatal != NULL);
    drop(m);
    unlink(link);
    free(link);
    /* broken while fdx runs: the old ones stay in force */
    org("{\"disableAllHooks\":false,\"permissions\":{\"deny\":[\"Bash(a)\"]}}");
    managed_settings(1);
    org("{");
    CHECK(!managed_settings(1)->fatal && managed_settings(0)->root && noted("stay in force") && noted("not valid JSON"));
    load_all();
    CHECK(may("a") == PERM_DENY);
}

static void mode_of(const char *name, mode_t mode) {
    char *path = name ? path_join(ORG, name) : xstrdup(ORG);
    CHECK(chmod(path, mode) == 0);
    free(path);
}

/* Somebody else can write to it: it is not the organization's. */
static void test_owner(void) {
    clean_slate();
    org("{\"permissions\":{\"allow\":[\"Bash(a)\"]}}");
    put(ORG, "CLAUDE.md", "words");
    static const mode_t OPEN[] = { 0664, 0646 };
    for (int i = 0; i < 2; i++) {
        mode_of("managed-settings.json", OPEN[i]);
        const ManagedSettings *m = managed_settings(1);
        CHECK(!m->root && !m->fatal && noted("not used as managed settings") && noted("managed-settings.json"));
        CHECK(m->memory);
        load_all();
        CHECK(may("a") == PERM_NONE);
    }
    mode_of("managed-settings.json", 0644);
    mode_of(NULL, 0777);                        /* the folder: the file can be another tomorrow */
    CHECK(!managed_settings(1)->root && !managed_settings(0)->memory && noted("can change"));
    mode_of(NULL, 0755);
    CHECK(managed_settings(1)->root && !managed_settings(0)->notes);
    /* through a link the place of the file counts, and what is on the way */
    char *file = path_join(ORG, "managed-settings.json");
    unlink(file);
    put(ORG, "policy/real.json", "{\"permissions\":{\"allow\":[\"Bash(a)\"]}}");
    CHECK(symlink("policy/real.json", file) == 0);
    CHECK(managed_settings(1)->root != NULL);
    mode_of("policy", 0777);
    CHECK(!managed_settings(1)->root && noted("policy"));
    mode_of("policy", 0755);
    unlink(file);
    free(file);
    if (getuid() == 0) return;                  /* root reads everything */
    org("{\"permissions\":{\"allow\":[\"Bash(a)\"]}}");
    mode_of("managed-settings.json", 0);
    CHECK(!managed_settings(1)->root && !managed_settings(0)->fatal && noted("may not read it"));
    mode_of("managed-settings.json", 0644);
}

/* A value that cannot be read closes the lock. */
static void test_invalid(void) {
    clean_slate();
    org("{\"allowManagedHooksOnly\":\"yes\",\"allowManagedPermissionRulesOnly\":\"false\",\"disableAllHooks\":\"true\","
        "\"permissions\":{\"disableBypassPermissionsMode\":7,\"deny\":\"Bash(x)\",\"allow\":[\"Bash(a)\"],\"additionalDirectories\":[\"/tmp\"]},"
        "\"allowedMcpServers\":\"github\",\"deniedMcpServers\":[{\"serverName\":\"bad\"},4],\"strictPluginOnlyCustomization\":\"skills\","
        "\"sandbox\":{\"enabled\":1,\"failIfUnavailable\":\"maybe\",\"allowUnsandboxedCommands\":\"no\","
        "\"network\":{\"deniedDomains\":[3],\"allowedDomains\":[\"a.example\"]},\"filesystem\":7}}");
    const ManagedSettings *m = managed_settings(1);
    load_all();
    CHECK(managed_flag(m, "allowManagedHooksOnly") && !managed_flag(m, "allowManagedPermissionRulesOnly"));
    CHECK(noted("allowManagedPermissionRulesOnly was present but invalid") == 0 && noted("allowManagedPermissionRulesOnly: was present but invalid"));
    CHECK(!j_obj_get(m->root, "disableAllHooks") && c.perm_disable_bypass);
    CHECK(may("a") == PERM_NONE && !c.perm_add_dirs[0] && noted("allow is not used until deny can be read"));
    CHECK(j_arr_len(j_obj_get(m->root, "allowedMcpServers")) == 0 && j_obj_get(m->root, "allowedMcpServers"));
    CHECK(j_arr_len(j_obj_get(m->root, "deniedMcpServers")) == 1);
    CHECK(managed_locks(m, "mcp") && managed_locks(m, "hooks"));
    CHECK(c.sandbox_enabled && !c.sandbox_required && c.box.strict && c.box.managed_reads && !c.box.open_files);
    CHECK(c.box.nhosts == 0);
    org("{\"permissions\":true}");
    managed_settings(1);
    load_all();
    CHECK(c.perm_disable_bypass && c.perm_disable_auto && c.perm_block_reads);
}

/* ---- what they mean ---- */

static void test_precedence(void) {
    clean_slate();
    org("{\"language\":\"french\",\"permissions\":{\"defaultMode\":\"plan\",\"deny\":[\"Bash(no)\"],\"allow\":[\"Bash(yes)\"],"
        "\"disableBypassPermissionsMode\":\"disable\"},\"disableAutoMode\":\"disable\",\"env\":{\"FDX_TEST_ORG\":\"org\"}}");
    all_say("{\"language\":\"german\",\"permissions\":{\"defaultMode\":\"acceptEdits\",\"allow\":[\"Bash(no)\",\"Bash(own)\"],"
            "\"disableBypassPermissionsMode\":false},\"disableAutoMode\":false,\"env\":{\"FDX_TEST_ORG\":\"me\"}}");
    setenv("FDX_TEST_ORG", "shell", 1);
    load_all();
    CHECK(!strcmp(c.language, "french") && !strcmp(c.perm_default_mode, "plan"));
    CHECK(!strcmp(getenv("FDX_TEST_ORG"), "org"));
    CHECK(c.perm_disable_bypass && c.perm_disable_auto);
    CHECK(may("no") == PERM_DENY && may("yes") == PERM_ALLOW && may("own") == PERM_ALLOW);
    CHECK(!strcmp(config_setting_scope_label(&c, config_setting_find("permission_mode")), "managed settings"));
    /* none of the files, and no --setting-sources, leaves them out */
    CHECK(run_options_set("{\"sources\":0}") == 0);
    load_all();
    CHECK(may("no") == PERM_DENY && c.perm_disable_bypass);
    Sb b; sb_init(&b);
    config_sources_report(&c, PROJ, &b);
    CHECK(!strncmp(b.s, "Enterprise managed settings (file)", 34));
    sb_free(&b);
}

/* A person who fills the lists leaves no room: the organization's come first. */
static void test_full_lists(void) {
    clean_slate();
    Sb b, t; sb_init(&b); sb_init(&t);
    sb_add(&b, "{\"permissions\":{\"deny\":[");
    sb_add(&t, "[permissions]\ndeny = \"x1\"\n");
    for (int i = 0; i < FDX_PERM_MAX_RULES + 5; i++) sb_addf(&b, "%s\"Bash(f%d)\"", i ? "," : "", i);
    sb_add(&b, "]}}");
    person(b.s);
    config_load(&c, NULL);                      /* also those that are there before */
    for (int i = 0; i < FDX_PERM_MAX_RULES; i++) {
        char rule[40];
        snprintf(rule, sizeof rule, "Bash(g%d)", i);
        config_perm_add(&c.perm_deny, rule, PERM_SRC_CONFIG);
    }
    org("{\"permissions\":{\"deny\":[\"Bash(no)\"]}}");
    config_load_settings(&c, PROJ, PROJECT_TRUSTED);
    CHECK(may("no") == PERM_DENY && c.perm_deny.n == FDX_PERM_MAX_RULES);
    sb_free(&b); sb_free(&t);
}

static void test_rules_only(void) {
    static const char *const ALL = "{\"permissions\":{\"allow\":[\"Bash(own)\",\"Bash(both)\"],\"ask\":[\"Bash(both)\"],\"deny\":[\"Bash(mine)\"],"
                                   "\"autoApproveCommands\":true,\"autoApproveWrites\":true,\"network\":true},\"allowManagedPermissionRulesOnly\":false}";
    clean_slate();
    org("{\"permissions\":{\"allow\":[\"Bash(yes)\"],\"deny\":[\"Bash(no)\"]}}");
    all_say(ALL);
    load_all();
    CHECK(may("own") == PERM_ALLOW && may("mine") == PERM_DENY && perm_allows(&c, PC_EXEC));    /* without the lock */
    org("{\"allowManagedPermissionRulesOnly\":true,\"permissions\":{\"allow\":[\"Bash(yes)\"],\"deny\":[\"Bash(no)\"]}}");
    load_all();
    CHECK(may("yes") == PERM_ALLOW && may("no") == PERM_DENY);
    CHECK(may("own") == PERM_NONE && may("both") == PERM_NONE && may("mine") == PERM_NONE);
    CHECK(!perm_allows(&c, PC_EXEC) && !perm_allows(&c, PC_WRITE) && !c.perm_network);
    config_setting_set(&c, config_setting_find("auto_approve_commands"), "on");                /* /config */
    CHECK(!perm_allows(&c, PC_EXEC));
    /* an answer or --allowed-tools allows nothing, --disallowed-tools still forbids */
    config_perm_add(&c.perm_allow, "Bash(later)", PERM_SRC_RUNTIME);
    config_perm_add(&c.perm_deny, "Bash(never)", PERM_SRC_RUNTIME);
    CHECK(may("later") == PERM_NONE && may("never") == PERM_DENY);
    /* of the person's own files the key says nothing, and that is told */
    clean_slate();
    person("{\"allowManagedPermissionRulesOnly\":true,\"permissions\":{\"allow\":[\"Bash(own)\"]}}");
    load_all();
    Sb b; sb_init(&b);
    CHECK(may("own") == PERM_ALLOW && config_unread_report(&c, &b) == 1 && strstr(b.s, "only in the managed settings"));
    sb_free(&b);
}

static int runs(HookEvent ev) { return hooks_wanted(&c.hooks, ev); }

static void test_hooks(void) {
#define HOOK(ev, cmd) "\"" ev "\":[{\"hooks\":[{\"type\":\"command\",\"command\":\"" cmd "\"}]}]"
    clean_slate();
    org("{\"hooks\":{" HOOK("PreToolUse", "org") "}}");
    all_say("{\"hooks\":{" HOOK("Stop", "own") "},\"disableAllHooks\":true}");
    load_all();
    CHECK(runs(HOOK_PRE_TOOL_USE) && !runs(HOOK_STOP));                 /* a person switches off only the others */
    CHECK(run_options_set("{\"bare\":true}") == 0);
    load_all();
    CHECK(runs(HOOK_PRE_TOOL_USE) && !runs(HOOK_STOP));                 /* --bare too */
    run_options_set(NULL);
    all_say("{\"hooks\":{" HOOK("Stop", "own") "},\"allowManagedHooksOnly\":false,\"allowedHttpHookUrls\":[]}");
    load_all();
    CHECK(runs(HOOK_PRE_TOOL_USE) && runs(HOOK_STOP) && c.hooks.http_urls_limited == 1);
    static const char *const LOCK[] = { "\"allowManagedHooksOnly\":true", "\"strictPluginOnlyCustomization\":[\"hooks\"]",
                                        "\"strictPluginOnlyCustomization\":true" };
    for (int i = 0; i < 3; i++) {
        char *json = xstrdupf("{%s,\"hooks\":{" HOOK("PreToolUse", "org") "}}", LOCK[i]);
        org(json);
        free(json);
        load_all();
        CHECK(runs(HOOK_PRE_TOOL_USE) && !runs(HOOK_STOP));
    }
    org("{\"disableAllHooks\":true,\"hooks\":{" HOOK("PreToolUse", "org") "}}");
    load_all();
    CHECK(!runs(HOOK_PRE_TOOL_USE) && !runs(HOOK_STOP));
    /* the status line runs a command too */
    clean_slate();
    StatusCommand s = { .command = "" };
    all_say("{\"statusLine\":{\"type\":\"command\",\"command\":\"own\"}}");
    managed_settings(1);
    config_status_load(&s, PROJ);
    CHECK(!strcmp(s.command, "own"));
    org("{\"allowManagedHooksOnly\":true}");
    managed_settings(1);
    config_status_load(&s, PROJ);
    CHECK(!s.command[0]);
    org("{\"allowManagedHooksOnly\":true,\"statusLine\":{\"type\":\"command\",\"command\":\"org\"}}");
    managed_settings(1);
    config_status_load(&s, PROJ);
    CHECK(!strcmp(s.command, "org"));
}

static NetSays reach(const char *host) {
    char why[200];
    return boxnet_says(&c, &c.box, host, 443, why, sizeof why);
}

static int box_has(int what, const char *path) {
    for (int i = 0; i < c.box.npaths; i++) if (c.box.paths[i].what == what && !strcmp(c.box.paths[i].path, path)) return 1;
    return 0;
}

static void test_sandbox(void) {
    static const char *const LOOSE =
        "{\"permissions\":{\"allow\":[\"WebFetch(domain:rule.example)\"],\"additionalDirectories\":[\"/srv/added\"]},"
        "\"sandbox\":{\"enabled\":false,\"failIfUnavailable\":false,\"allowUnsandboxedCommands\":true,\"excludedCommands\":[\"make\"],"
        "\"network\":{\"allowManagedDomainsOnly\":false,\"strictAllowlist\":false,\"allowedDomains\":[\"own.example\"],"
        "\"deniedDomains\":[\"never.example\"],\"httpProxyPort\":3128},"
        "\"filesystem\":{\"allowManagedReadPathsOnly\":false,\"allowRead\":[\"/srv/secret\"],\"allowWrite\":[\"/srv/out\"],\"denyRead\":[\"/srv/mine\"]}}}";
    clean_slate();
    org("{\"sandbox\":{\"enabled\":true,\"failIfUnavailable\":true,\"allowUnsandboxedCommands\":false,"
        "\"network\":{\"allowManagedDomainsOnly\":true,\"allowedDomains\":[\"org.example\",\"never.example\"]},"
        "\"filesystem\":{\"allowManagedReadPathsOnly\":true,\"denyRead\":[\"/srv/secret\"],\"allowRead\":[\"/srv/secret/open\"]}}}");
    all_say(LOOSE);
    load_all();
    CHECK(c.sandbox_enabled && c.sandbox_required && c.box.strict);
    CHECK(reach("org.example") == NET_YES && reach("own.example") == NET_NO && reach("rule.example") == NET_NO &&
          reach("other.example") == NET_NO && reach("never.example") == NET_NO);
    CHECK(!c.box.http_port);
    CHECK(box_has(BOX_DENY_READ, "/srv/secret") && box_has(BOX_DENY_READ, "/srv/mine") &&
          box_has(BOX_ALLOW_READ, "/srv/secret/open") && !box_has(BOX_ALLOW_READ, "/srv/secret"));
    /* what a project alone opens */
    clean_slate();
    org("{\"sandbox\":{\"enabled\":true,\"allowUnsandboxedCommands\":false}}");
    project(LOOSE);
    load_all();
    CHECK(c.sandbox_enabled && c.box.strict && !c.box.ncommands && !box_has(BOX_ALLOW_WRITE, "/srv/out") && !c.perm_add_dirs[0]);
    CHECK(reach("own.example") == NET_ASK && reach("rule.example") == NET_ASK && reach("never.example") == NET_NO && !c.box.http_port);
    /* the person may add, as documented, where no lock says otherwise */
    clean_slate();
    org("{\"sandbox\":{\"enabled\":true,\"allowUnsandboxedCommands\":false}}");
    person(LOOSE);
    load_all();
    CHECK(c.box.ncommands == 1 && reach("own.example") == NET_YES && c.sandbox_enabled && c.box.strict);
    /* in the person's own file the managed locks mean nothing */
    clean_slate();
    person("{\"sandbox\":{\"network\":{\"allowManagedDomainsOnly\":true}}}");
    load_all();
    CHECK(!c.box.only_listed && c.nunread == 1);
}

static McpSet *servers(void) {
    managed_settings(1);
    McpSet *m = mcp_set_new();
    mcp_config_load(m, PROJ);
    return m;
}

static const McpServerCfg *server(const McpSet *m, const char *name) {
    for (int i = 0; i < m->n; i++) if (!strcmp(m->srv[i].cfg.name, name)) return &m->srv[i].cfg;
    return NULL;
}

static void test_mcp(void) {
#define OWN "\"mcpServers\":{\"own\":{\"command\":\"own-server\"},\"shared\":{\"command\":\"mine\"}}"
    clean_slate();
    org("{\"allowManagedMcpServersOnly\":true,\"allowedMcpServers\":[{\"serverName\":\"good\"}],\"deniedMcpServers\":[{\"serverName\":\"bad\"}]}");
    person("{\"allowManagedMcpServersOnly\":false,\"allowedMcpServers\":[{\"serverName\":\"own\"},{\"serverName\":\"bad\"}],"
           "\"mcpServers\":{\"own\":{\"command\":\"x\"},\"good\":{\"command\":\"x\"},\"bad\":{\"command\":\"x\"}}}");
    McpSet *m = servers();
    CHECK(server(m, "own")->blocked && server(m, "bad")->blocked && !server(m, "good")->blocked);
    mcp_set_free(m);
    org("{\"allowedMcpServers\":[{\"serverName\":\"good\"}],\"deniedMcpServers\":[{\"serverName\":\"bad\"}]}");
    m = servers();                              /* without the lock a person adds to the list */
    CHECK(!server(m, "own")->blocked && server(m, "bad")->blocked);
    mcp_set_free(m);

    /* servers for everybody; the person keeps their own */
    clean_slate();
    org("{\"managedMcpServers\":{\"shared\":{\"type\":\"http\",\"url\":\"https://org.example/mcp\"},"
        "\"plain\":{\"type\":\"http\",\"url\":\"http://org.example/mcp\"},\"cmd\":{\"type\":\"http\",\"url\":\"https://a.example\",\"command\":\"x\"},"
        "\"var\":{\"type\":\"http\",\"url\":\"https://a.example/${HOME}\"}},\"allowedMcpServers\":[]}");
    person("{" OWN "}");
    project("{\"disabledMcpServers\":[\"shared\"],\"deniedMcpServers\":[{\"serverName\":\"shared\"}]}");
    m = servers();
    CHECK(m->n == 2 && server(m, "own")->blocked);
    CHECK(server(m, "shared")->url && !server(m, "shared")->blocked && !server(m, "shared")->disabled);
    CHECK(noted("managedMcpServers.plain") && noted("managedMcpServers.cmd") && noted("managedMcpServers.var"));
    mcp_set_free(m);

    /* managed-mcp.json: only those servers */
    clean_slate();
    put(ORG, "managed-mcp.json", "{\"mcpServers\":{\"shared\":{\"command\":\"org-server\"}}}");
    person("{" OWN "}");
    project("{" OWN "}");
    CHECK(run_options_set("{\"mcp\":{\"extra\":{\"command\":\"x\"}},\"strictMcp\":true}") == 0);
    m = servers();
    CHECK(m->n == 1 && !strcmp(server(m, "shared")->command, "org-server") && !strcmp(server(m, "shared")->scope, "managed"));
    mcp_set_free(m);
    CHECK(managed_options(0, 1, 0, 0) != 0 && managed_options(0, 0, 1, 0) != 0 && managed_options(1, 0, 0, 0) == 0);
    put(ORG, "managed-mcp.json", "{\"mcpServers\":{}}");
    m = servers();
    CHECK(m->n == 0);
    mcp_set_free(m);

    /* that surface locked */
    clean_slate();
    org("{\"strictPluginOnlyCustomization\":[\"mcp\"]}");
    person("{" OWN ",\"strictPluginOnlyCustomization\":[]}");
    m = servers();
    CHECK(m->n == 0);
    mcp_set_free(m);
}

static void test_options(void) {
    clean_slate();
    person("{\"disableSideloadFlags\":true}");
    managed_settings(1);
    CHECK(managed_options(1, 1, 1, 1) == 0);
    org("{\"disableSideloadFlags\":true}");
    managed_settings(1);
    CHECK(managed_options(1, 0, 0, 0) != 0 && managed_options(0, 1, 0, 0) != 0 && managed_options(0, 0, 0, 1) != 0 && managed_options(0, 0, 0, 0) == 0);
    setenv("CLAUDE_CODE_PLUGIN_DIRS", "/a", 1);
    CHECK(managed_options(0, 0, 0, 0) != 0);
    unsetenv("CLAUDE_CODE_PLUGIN_DIRS");
}

static int knows_agent(const char *name) {
    AgentSet s;
    agents_discover(&s, PROJ, PROJECT_TRUSTED, 0, NULL);
    int yes = agents_find(&s, name) != NULL;
    agents_free(&s);
    return yes;
}

static size_t skill_count(void) {
    SkillSet s;
    skills_init(&s);
    size_t n = skills_discover(&s, PROJ);
    skills_free(&s);
    return n;
}

static void test_surfaces(void) {
    clean_slate();
    put(HOME_DIR, ".claude/skills/one/SKILL.md", "---\nname: one\ndescription: d\n---\nbody\n");
    put(PROJ, ".claude/skills/two/SKILL.md", "---\nname: two\ndescription: d\n---\nbody\n");
    put(HOME_DIR, ".claude/agents/helper.md", "---\nname: helper\ndescription: d\n---\nbody\n");
    managed_settings(1);
    CHECK(skill_count() == 2 && knows_agent("helper"));
    org("{\"strictPluginOnlyCustomization\":[\"skills\",\"later\"]}");
    managed_settings(1);
    CHECK(skill_count() == 0 && knows_agent("helper"));
    org("{\"strictPluginOnlyCustomization\":[\"agents\"]}");
    managed_settings(1);
    CHECK(skill_count() == 2 && !knows_agent("helper") && knows_agent("Explore"));
}

/* ---- plugins ---- */

static int allowed(const char *source) {
    JVal *s = j_parse(source, strlen(source));
    CHECK(s != NULL);
    char *no = managed_market_refused(managed_settings(0), "m", s);
    j_free(s);
    free(no);
    return no == NULL;
}

#define GITHUB(repo) "{\"source\":\"github\",\"repo\":\"" repo "\"}"
#define GIT_AT(url) "{\"source\":\"git\",\"url\":\"" url "\"}"

static void test_markets(void) {
    clean_slate();
    managed_settings(1);
    CHECK(allowed(GITHUB("a/b")) && managed_skills_plugins(managed_settings(0)));
    char *no = managed_market_refused(managed_settings(0), "m", NULL);
    CHECK(!no);
    free(no);
    org("{\"strictKnownMarketplaces\":[" GITHUB("acme/one") ",{\"source\":\"github\",\"repo\":\"acme/two\",\"ref\":\"v2\"},"
        GITHUB("Tools/*") "," GIT_AT("https://git.acme.example/p.git") ",{\"source\":\"directory\",\"path\":\"/opt/market\"},"
        "{\"source\":\"hostPattern\",\"hostPattern\":\"^inside\\\\.example$\"},{\"source\":\"pathPattern\",\"pathPattern\":\"^/srv/ok/\"}]}");
    managed_settings(1);
    static const char *const YES[] = {
        GITHUB("acme/one"), "{\"source\":\"github\",\"repo\":\"acme/two\",\"ref\":\"v2\"}", GITHUB("Tools/any"),
        "{\"source\":\"github\",\"repo\":\"Tools/any\",\"path\":\"x/marketplace.json\"}",
        GIT_AT("https://git.acme.example/p.git"), "{\"source\":\"directory\",\"path\":\"/opt/market\"}",
        GIT_AT("https://inside.example/x.git"), GIT_AT("https://user@INSIDE.example:8443/x.git"), GIT_AT("git@inside.example:x/y.git"),
        "{\"source\":\"url\",\"url\":\"https://inside.example/marketplace.json\"}", "{\"source\":\"file\",\"path\":\"/srv/ok/m.json\"}" };
    static const char *const NO[] = {
        GITHUB("acme/other"), GITHUB("acme/one2"), GITHUB("Acme/one"), "{\"source\":\"github\",\"repo\":\"acme/one\",\"ref\":\"main\"}",
        GITHUB("acme/two"), GITHUB("tools/any"), "{\"source\":\"github\",\"repo\":\"Tools/any\",\"ref\":\"v1\"}", GITHUB("ToolsX/any"),
        GIT_AT("https://github.com/acme/one.git"), GIT_AT("https://git.acme.example/p"), GIT_AT("ssh://git.acme.example/p.git"),
        "{\"source\":\"directory\",\"path\":\"/opt/market/sub\"}", "{\"source\":\"file\",\"path\":\"/x/srv/ok/m.json\"}",
        GIT_AT("https://inside.example@evil.example/x.git"), GIT_AT("https://evil.example/inside.example"),
        GIT_AT("https://evil.example\\\\@inside.example/x.git"), GIT_AT("https://evil.example?@inside.example/x.git"),
        GIT_AT("https://inside.example.evil.example/x.git"), GIT_AT("inside.example:x/y.git"), GIT_AT("file:///srv/ok/x"),
        "{\"source\":\"npm\",\"package\":\"p\"}", "{}", "\"acme/one\"" };
    for (size_t i = 0; i < sizeof YES / sizeof *YES; i++) if (!allowed(YES[i])) { fails++; fprintf(stderr, "refused: %s\n", YES[i]); }
    for (size_t i = 0; i < sizeof NO / sizeof *NO; i++) if (allowed(NO[i])) { fails++; fprintf(stderr, "allowed: %s\n", NO[i]); }
    CHECK(!managed_skills_plugins(managed_settings(0)));
    /* nobody knows where it is from */
    no = managed_market_refused(managed_settings(0), "m", NULL);
    CHECK(no && strstr(no, "\"m\" is not in the allowed"));
    free(no);

    org("{\"blockedMarketplaces\":[" GITHUB("bad/*") "," GIT_AT("https://git.acme.example/p.git") ",{\"source\":\"github\",\"repo\":\"x/y\",\"ref\":\"v1\"},"
        GITHUB("one/two") ",{\"source\":\"hostPattern\",\"hostPattern\":\"evil\"}],\"strictKnownMarketplaces\":[" GITHUB("one/two") ","
        GITHUB("BAD/z") "," GITHUB("x/y") ",{\"source\":\"github\",\"repo\":\"x/y\",\"ref\":\"v1\"},{\"source\":\"hostPattern\",\"hostPattern\":\".\"},"
        "{\"source\":\"skills-dir\"}]}");
    managed_settings(1);
    static const char *const BLOCKED[] = {
        GITHUB("BAD/z"), GIT_AT("https://github.com/bad/z"), GIT_AT("git@github.com:Bad/z.git"), GIT_AT("ssh://git@github.com/bad/z.git/"),
        GIT_AT("ssh://git@ssh.github.com:443/bad/z.git"), GIT_AT("git@git.acme.example:p"), GIT_AT("https://GIT.acme.example//p/"),
        "{\"source\":\"git\",\"url\":\"https://git.acme.example/p.git\",\"ref\":\"v3\"}", "{\"source\":\"github\",\"repo\":\"x/y\",\"ref\":\"v1\"}",
        GITHUB("one/two"), GIT_AT("evil.example:x") };
    for (size_t i = 0; i < sizeof BLOCKED / sizeof *BLOCKED; i++) if (allowed(BLOCKED[i])) { fails++; fprintf(stderr, "not blocked: %s\n", BLOCKED[i]); }
    CHECK(allowed(GITHUB("x/y")) && allowed(GIT_AT("https://git.acme.example/P.git")) && managed_skills_plugins(managed_settings(0)));

    /* values that cannot be read */
    static const char *const NONE[] = { "{\"strictKnownMarketplaces\":\"a/b\"}", "{\"strictKnownMarketplaces\":[]}", "{\"allowedMarketplaces\":[]}",
        "{\"strictKnownMarketplaces\":[{\"source\":\"github\",\"repo\":\"*/b\"},{\"source\":\"hostPattern\",\"hostPattern\":\"(\"},{\"source\":\"later\"},7]}",
        "{\"strictKnownMarketplaces\":[],\"allowedMarketplaces\":[" GITHUB("a/b") "]}" };
    for (size_t i = 0; i < sizeof NONE / sizeof *NONE; i++) {
        org(NONE[i]);
        managed_settings(1);
        CHECK(!allowed(GITHUB("a/b")) && !allowed(GIT_AT("https://github.com/a/b.git")));
        CHECK(noted("strictKnownMarketplaces") == (i == 0 || i == 3));
    }
    org("{\"blockedMarketplaces\":\"a/b\"}");
    managed_settings(1);
    CHECK(allowed(GITHUB("a/b")) && noted("blockedMarketplaces"));
    org("{\"blockedMarketplaces\":[{\"source\":\"skills-dir\"}]}");
    managed_settings(1);
    no = managed_market_refused(managed_settings(0), "m", NULL);
    CHECK(!no && !managed_skills_plugins(managed_settings(0)));
    free(no);
}

static const PluginEntry *plugin(const PluginSet *s, const char *id) {
    for (size_t i = 0; i < s->n; i++) if (!strcmp(s->v[i].id, id)) return &s->v[i];
    return NULL;
}

static int loads(const char *id) {
    PluginSet s;
    managed_settings(1);
    plugins_discover(&s, PROJ);
    const PluginEntry *e = plugin(&s, id);
    int on = e && e->on;
    plugins_free(&s);
    return on;
}

static int plugin_hook(void) {
    managed_settings(1);
    load_all();
    plugins_hooks(&c.hooks, PROJ);
    return runs(HOOK_STOP);
}

static void test_plugins(void) {
#define STORE ".config/fdx/plugins/"
    clean_slate();
    char *at = path_join(HOME_DIR, STORE "cache/shop/tool/1"), *json;
    put(at, ".claude-plugin/plugin.json", "{\"name\":\"tool\"}");
    put(at, "hooks/hooks.json", "{\"hooks\":{" HOOK("Stop", "of-plugin") "}}");
    put(at, ".mcp.json", "{\"mcpServers\":{\"db\":{\"command\":\"plugin-server\"}}}");
    json = xstrdupf("{\"version\":2,\"plugins\":{\"tool@shop\":[{\"scope\":\"user\",\"installPath\":\"%s\"}]}}", at);
    put(HOME_DIR, STORE "installed_plugins.json", json);
    free(json);
    free(at);
    put(HOME_DIR, STORE "known_marketplaces.json", "{\"shop\":{\"source\":" GITHUB("acme/shop") "}}");
    put(HOME_DIR, ".claude/skills/local/.claude-plugin/plugin.json", "{\"name\":\"local\"}");
    all_say("{\"enabledPlugins\":{\"tool@shop\":true}}");
    CHECK(loads("tool@shop") && loads("local@skills-dir") && plugin_hook());
    McpSet *m = servers();
    CHECK(server(m, "plugin:tool:db"));
    mcp_set_free(m);

    static const char *const OFF[] = { "{\"enabledPlugins\":{\"tool@shop\":false}}", "{\"strictKnownMarketplaces\":[]}",
        "{\"strictKnownMarketplaces\":[" GITHUB("acme/else") "]}", "{\"blockedMarketplaces\":[" GITHUB("acme/*") "]}" };
    for (size_t i = 0; i < sizeof OFF / sizeof *OFF; i++) {
        org(OFF[i]);
        CHECK(!loads("tool@shop") && !plugin_hook());
    }
    org("{\"strictKnownMarketplaces\":[" GITHUB("acme/*") "]}");
    CHECK(loads("tool@shop") && !loads("local@skills-dir"));
    put(HOME_DIR, STORE "known_marketplaces.json", "{}");              /* where it was from is not known any more */
    CHECK(!loads("tool@shop"));
    put(HOME_DIR, STORE "known_marketplaces.json", "{\"shop\":{\"source\":" GITHUB("acme/shop") "}}");

    org("{\"allowManagedHooksOnly\":true}");
    CHECK(loads("tool@shop") && !plugin_hook());
    org("{\"allowManagedHooksOnly\":true,\"enabledPlugins\":{\"tool@other\":true}}");
    CHECK(!plugin_hook());
    all_say("{\"enabledPlugins\":{\"tool@shop\":false}}");
    org("{\"allowManagedHooksOnly\":true,\"enabledPlugins\":{\"tool@shop\":true}}");
    CHECK(loads("tool@shop") && plugin_hook());                         /* nobody turns it off */
    org("{\"strictPluginOnlyCustomization\":true,\"enabledPlugins\":{\"tool@shop\":true}}");
    CHECK(loads("tool@shop") && !loads("local@skills-dir") && plugin_hook());
    m = servers();
    CHECK(server(m, "plugin:tool:db"));
    mcp_set_free(m);
    put(ORG, "managed-mcp.json", "{\"mcpServers\":{}}");
    m = servers();
    CHECK(m->n == 0);
    mcp_set_free(m);
    gone(ORG, "managed-mcp.json");

    /* nothing is read from a marketplace that is not allowed, nor installed */
    char *shop = path_join(PROJ, "market");
    put(shop, ".claude-plugin/marketplace.json", "{\"name\":\"mine\",\"owner\":{\"name\":\"o\"},\"plugins\":[{\"name\":\"p\",\"source\":\"./p\"}]}");
    put(shop, "p/.claude-plugin/plugin.json", "{\"name\":\"p\"}");
    Sb out;
    sb_init(&out);
    org("{\"strictKnownMarketplaces\":[]}");
    managed_settings(1);
    CHECK(store_market_add(shop, NULL, PROJ, &out) != 0 && strstr(out.s, "allowed marketplace list"));
    org("{}");
    managed_settings(1);
    CHECK(store_market_add(shop, NULL, PROJ, &out) == 0);
    org("{\"blockedMarketplaces\":[{\"source\":\"pathPattern\",\"pathPattern\":\"market$\"}]}");
    managed_settings(1);
    CHECK(store_install("p@mine", NULL, PROJ, &out) != 0 && store_install("p", NULL, PROJ, &out) != 0 && store_market_update("mine", &out) != 0);
    org("{\"enabledPlugins\":{\"p@mine\":false}}");
    managed_settings(1);
    CHECK(store_install("p@mine", NULL, PROJ, &out) != 0);
    org("{\"enabledPlugins\":{\"p@mine\":true}}");
    managed_settings(1);
    CHECK(store_install("p@mine", NULL, PROJ, &out) == 0 && store_enable("p@mine", NULL, PROJ, 0, &out) != 0 && loads("p@mine"));
    sb_free(&out);
    free(shop);
}

/* What Claude Code has installed from a "command" source does not load. */
static void test_command_source(void) {
    clean_slate();
    char *dir = path_join(HOME_DIR, ".claude/plugins"), *at = path_join(dir, "cache/shop/made/1");
    put(at, ".claude-plugin/plugin.json", "{\"name\":\"made\"}");
    char *json = xstrdupf("{\"version\":2,\"plugins\":{\"made@shop\":[{\"scope\":\"user\",\"installPath\":\"%s\"}]}}", at);
    put(dir, "installed_plugins.json", json);
    free(json);
    json = xstrdupf("{\"shop\":{\"source\":" GITHUB("a/b") ",\"installLocation\":\"%s/shop\"}}", dir);
    put(dir, "known_marketplaces.json", json);
    free(json);
    put(dir, "shop/.claude-plugin/marketplace.json", "{\"name\":\"shop\",\"plugins\":[{\"name\":\"made\",\"source\":{\"source\":\"command\"}}]}");
    person("{\"enabledPlugins\":{\"made@shop\":true}}");
    static const struct { const char *json; int no; } ON[] = {
        { "{}", 0 }, { "{\"disableCommandPluginSources\":true}", 1 }, { "{\"allowManagedHooksOnly\":true}", 1 },
        { "{\"allowManagedHooksOnly\":true,\"disableCommandPluginSources\":false}", 0 } };
    for (size_t i = 0; i < sizeof ON / sizeof *ON; i++) {
        PluginSet s;
        org(ON[i].json);
        managed_settings(1);
        plugins_discover(&s, PROJ);
        const PluginEntry *e = plugin(&s, "made@shop");
        CHECK(e && !e->on && e->ask == !ON[i].no && (strstr(e->why, "command") != NULL) == ON[i].no);
        plugins_free(&s);
    }
    free(at);
    free(dir);
}

static void test_memory(void) {
    clean_slate();
    put(ORG, "CLAUDE.md", "words of the organization\n");
    org("{\"claudeMd\":\"words of the key\"}");
    put(HOME_DIR, ".claude/CLAUDE.md", "words of the person\n");
    person("{\"claudeMdExcludes\":[\"**/CLAUDE.md\"],\"claudeMd\":\"not managed\",\"permissions\":{\"deny\":[\"Read(//**)\"]}}");
    load_all();
    Sb t; sb_init(&t);
    Memory *m = memory_open(&c, PROJ, &t);
    const char *a = t.s ? strstr(t.s, "words of the organization") : NULL, *b = t.s ? strstr(t.s, "words of the key") : NULL;
    CHECK(a && b && a < b && !strstr(t.s, "words of the person") && !strstr(t.s, "not managed"));
    memory_free(m);
    sb_clear(&t);
    gone(HOME_DIR, ".config/fdx/settings.json");
    load_all();
    m = memory_open(&c, PROJ, &t);
    a = strstr(t.s, "words of the organization"), b = strstr(t.s, "words of the person");
    CHECK(a && b && a < b);
    memory_free(m);
    sb_free(&t);
}

/* Nobody turns the auto memory on again, neither a file nor a variable nor
 * /memory; and nobody shows a skill that the organization hides. */
static void test_memory_and_skills(void) {
    clean_slate();
    org("{\"autoMemoryEnabled\":false,\"skillOverrides\":{\"hidden\":\"off\"}}");
    all_say("{\"autoMemoryEnabled\":true,\"skillOverrides\":{\"hidden\":\"on\",\"own\":\"name-only\"}}");
    setenv("CLAUDE_CODE_DISABLE_AUTO_MEMORY", "0", 1);
    load_all();
    AutoMem m;
    char why[200];
    CHECK(!automem_place(&c, PROJ, &m, why, sizeof why) && strstr(why, "managed"));
    automem_turn(1);
    CHECK(!automem_place(&c, PROJ, &m, why, sizeof why));
    CHECK(config_skill_state(c.skill_states, "hidden") == 3 && config_skill_state(c.skill_states, "own") == 1);
    CHECK(config_skill_states_add(&c, "on hidden\non own\n") == 0);
    CHECK(config_skill_state(c.skill_states, "hidden") == 3 && config_skill_state(c.skill_states, "own") == 0);
    org("{\"autoMemoryEnabled\":true}");
    load_all();
    CHECK(automem_place(&c, PROJ, &m, why, sizeof why));
    unsetenv("CLAUDE_CODE_DISABLE_AUTO_MEMORY");
    clean_slate();
}

int main(void) {
    snprintf(TOP, sizeof TOP, "/tmp/fdx_managed_XXXXXX");
    CHECK(mkdtemp(TOP) != NULL);
    char real[PATH_MAX];
    CHECK(realpath(TOP, real) != NULL && strlen(real) < sizeof TOP);
    snprintf(TOP, sizeof TOP, "%.63s", real);
    snprintf(ORG, sizeof ORG, "%s/org", TOP);
    snprintf(HOME_DIR, sizeof HOME_DIR, "%s/home", TOP);
    snprintf(PROJ, sizeof PROJ, "%s/proj", TOP);
    umask(022);
    char *dropins = path_join(ORG, "managed-settings.d");
    fs_mkdir_p(dropins);
    free(dropins);
    fs_mkdir_p(HOME_DIR);
    fs_mkdir_p(PROJ);
    mode_of(NULL, 0755);
    mode_of("managed-settings.d", 0755);
    setenv("FDX_TEST_MANAGED_DIR", ORG, 1);
    setenv("HOME", HOME_DIR, 1);
    static const char *const NOT[] = { "FDX_SETTINGS", "CLAUDE_CONFIG_DIR", "FDX_CONFIG", "FDX_TRUST_FILE", "FDX_TRUST_PROJECT_HOOKS",
                                       "FDX_MODEL", "ANTHROPIC_MODEL", "XDG_CONFIG_HOME" };
    for (size_t i = 0; i < sizeof NOT / sizeof *NOT; i++) unsetenv(NOT[i]);
    trust_set(PROJ, 1);

    test_none();
    test_merge();
    test_broken();
    test_owner();
    test_invalid();
    test_precedence();
    test_full_lists();
    test_memory_and_skills();
    test_rules_only();
    test_hooks();
    test_sandbox();
    test_mcp();
    test_options();
    test_surfaces();
    test_markets();
    test_plugins();
    test_command_source();
    test_memory();

    clean_slate();
    char *rm = xstrdupf("rm -rf '%s'", TOP);
    if (!strncmp(TOP, "/tmp/fdx_managed_", 17) && system(rm) != 0) fails++;
    free(rm);
    if (fails) { fprintf(stderr, "%d check(s) FAILED\n", fails); return 1; }
    printf("test_managed: all passed\n");
    return 0;
}
