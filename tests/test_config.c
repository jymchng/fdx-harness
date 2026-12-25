/* fdx - tests/test_config.c */
#include "../src/config.h"
#include "../src/providers.h"
#include "../src/ux.h"
#include "../src/trust.h"
#include "../src/runopts.h"
#include "../src/ipc/json.h"
#include "../src/text.h"
#include "../src/term.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) { fputs(text, f); fclose(f); }
}

/* The keys that Claude Code documents, from its files and from fdx's own. */
static void test_documented_keys(void) {
    char *keep = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    unsetenv("FDX_SETTINGS"); unsetenv("CLAUDE_CONFIG_DIR"); unsetenv("FDX_MODEL");
    setenv("HOME", "/tmp/fdx_doc_home", 1);
    system("rm -rf /tmp/fdx_doc_home /tmp/fdx_doc_proj; mkdir -p /tmp/fdx_doc_home/.claude "
           "/tmp/fdx_doc_home/.config/fdx /tmp/fdx_doc_proj/.claude /tmp/fdx_doc_proj/.fdx");
    static Config c;
#define ALL "{\"autoCompactEnabled\":false,\"autoCompactWindow\":150000,\"cleanupPeriodDays\":20,\"language\":\"french\"," \
            "\"editorMode\":\"vim\",\"apiKeyHelper\":\"echo k\",\"showTurnDuration\":false,\"prefersReducedMotion\":true," \
            "\"terminalProgressBarEnabled\":false,\"preferredNotifChannel\":\"terminal_bell\",\"verbose\":true,\"spinnerTipsEnabled\":false," \
            "\"spinnerVerbs\":{\"mode\":\"replace\",\"verbs\":[\"Humming\",\"bad\\u001b[2J\",\"Doing\"]}," \
            "\"attribution\":{\"commit\":\"By me\"},\"spinnerTipsOverride\":{}}"
    static const char *const MINE[] = { "/tmp/fdx_doc_home/.claude/settings.json", "/tmp/fdx_doc_home/.config/fdx/settings.json" };
    static const char *const THEIRS[] = { "/tmp/fdx_doc_proj/.claude/settings.json", "/tmp/fdx_doc_proj/.fdx/settings.json" };
    for (int i = 0; i < 2; i++) {
        put(MINE[i], ALL);
        config_defaults(&c);
        config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
        CHECK(c.autocompact_pct == 0 && c.autocompact_window == 150000 && c.cleanup_days == 20);
        CHECK(c.vim && c.hide_turn_time && c.hide_progress && c.notif == NOTIF_BELL && c.verbose && !c.animation);
        CHECK(!strcmp(c.language, "french") && !strcmp(c.api_key_helper, "echo k"));
        CHECK(c.nverbs == 2 && c.verbs_only && !strcmp(c.verbs[1], "Doing"));
        CHECK(c.attribution_given == ATTRIBUTION_COMMIT && !strcmp(c.attribution_commit, "By me"));
        if (i == 0) CHECK(strstr(c.unused_keys, "spinnerTipsOverride") && !strstr(c.unused_keys, "verbose"));
        unlink(MINE[i]);
        config_load_settings(&c, NULL, PROJECT_UNTRUSTED);      /* a second reading keeps nothing */
        CHECK(!c.vim && !c.language[0] && !c.api_key_helper[0] && !c.cleanup_days && !c.nverbs && !c.attribution_given);
        /* a project nobody trusts: no text, no command, and never the person's sessions */
        put(THEIRS[i], ALL);
        for (int level = PROJECT_UNTRUSTED; level <= PROJECT_TRUSTED; level++) {
            config_defaults(&c);
            config_load_settings(&c, "/tmp/fdx_doc_proj", level);
            CHECK(!c.api_key_helper[0] && !c.cleanup_days && c.verbose);     /* nor a command for the key */
            if (level < PROJECT_TRUSTED) CHECK(!c.language[0] && !c.nverbs && !c.attribution_given);
        }
        ProjectHooks ph = config_project_hooks("/tmp/fdx_doc_proj");
        CHECK(ph.n == 0 && ph.helper == 0);         /* so nobody is asked about it */
        Sb has; sb_init(&has);
        config_project_has(&ph, &has);
        CHECK(!has.s || (!strstr(has.s, "command that gives the API key") && !strstr(has.s, "hook")));
        sb_free(&has);
        /* nor does it make the time shorter that the person set */
        put(MINE[i], "{\"cleanupPeriodDays\":50}");
        put(THEIRS[i], "{\"cleanupPeriodDays\":1}");
        for (int level = PROJECT_UNTRUSTED; level <= PROJECT_TRUSTED; level++) {
            config_defaults(&c);
            config_load_settings(&c, "/tmp/fdx_doc_proj", level);
            CHECK(c.cleanup_days == 50);
        }
        unlink(MINE[i]);
        unlink(THEIRS[i]);
    }
    /* values that are not what the key takes */
    put(MINE[0], "{\"autoCompactWindow\":99,\"cleanupPeriodDays\":0,\"language\":\"a\\nb\",\"editorMode\":\"emacs\"}");
    setenv("ANTHROPIC_MODEL", "sonnet", 1);
    setenv("DISABLE_AUTO_COMPACT", "1", 1);
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
    CHECK(!c.autocompact_window && !c.cleanup_days && !c.language[0] && !c.vim && c.animation);
    CHECK(!strcmp(c.claude_model, "sonnet") && c.autocompact_pct == 0);
    setenv("FDX_MODEL", "other", 1);
    config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
    CHECK(!c.claude_model[0] && !strcmp(c.default_model, "other"));
    unsetenv("ANTHROPIC_MODEL"); unsetenv("DISABLE_AUTO_COMPACT"); unsetenv("FDX_MODEL");
    system("rm -rf /tmp/fdx_doc_home /tmp/fdx_doc_proj");
    if (keep) setenv("HOME", keep, 1);
    free(keep);
}

/* Claude Code's settings files: their hooks, in one fixed order. */
static void test_claude_files(void) {
#define ONE_HOOK(name) "{\"model\":\"m-" name "\",\"hooks\":{\"Stop\":[{\"hooks\":[" \
        "{\"type\":\"command\",\"command\":\"" name "\"}]}]}}"
    char *keep = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    unsetenv("FDX_SETTINGS"); unsetenv("CLAUDE_CONFIG_DIR"); unsetenv("FDX_TRUST_PROJECT_HOOKS");
    setenv("HOME", "/tmp/fdx_claude_home", 1);
    system("rm -rf /tmp/fdx_claude_home /tmp/fdx_claude_proj; mkdir -p /tmp/fdx_claude_home/.claude "
           "/tmp/fdx_claude_home/.config/fdx /tmp/fdx_claude_home/moved /tmp/fdx_claude_proj/.claude /tmp/fdx_claude_proj/.fdx");
    static const char *const WANT[] = {
        "/tmp/fdx_claude_home/.claude/settings.json", "/tmp/fdx_claude_home/.config/fdx/settings.json",
        "/tmp/fdx_claude_proj/.claude/settings.json", "/tmp/fdx_claude_proj/.fdx/settings.json",
        "/tmp/fdx_claude_proj/.claude/settings.local.json", "/tmp/fdx_claude_proj/.fdx/settings.local.json" };
    put(WANT[0], ONE_HOOK("a")); put(WANT[2], ONE_HOOK("c")); put(WANT[3], ONE_HOOK("d")); put(WANT[4], ONE_HOOK("e"));
    SettingsFile f[FDX_SETTINGS_FILES];
    CHECK(config_settings_files("/tmp/fdx_claude_proj", f) == 6);
    for (int i = 0; i < 6; i++) CHECK(!strcmp(f[i].path, WANT[i]) && f[i].claude == !(i % 2));
    CHECK(config_settings_files(NULL, f) == 2);

    static Config c;
    config_defaults(&c);
    unsetenv("FDX_TRUST_FILE");
    ProjectHooks ph = config_project_hooks("/tmp/fdx_claude_proj");
    CHECK(ph.n == 3 && !ph.waiting);        /* counted for the question, before any trust */
    CHECK(!strcmp(ph.files, ".claude/settings.json, .fdx/settings.json, .claude/settings.local.json"));
    /* trust from before it covered hooks: they wait for a yes */
    char real[600], old[700];
    CHECK(trust_canonical_path("/tmp/fdx_claude_proj", real, sizeof real) == 0);
    snprintf(old, sizeof old, "{\"version\":1,\"trusted\":[\"%s\"]}", real);
    const char *trust_json = "/tmp/fdx_claude_home/.config/fdx/trust.json";
    put(trust_json, old);
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
    CHECK(!hooks_trusted(&c.hooks, HOOK_SRC_PROJECT) && !hooks_trusted(&c.hooks, HOOK_SRC_LOCAL));
    CHECK(!strcmp(c.default_model, "m-d") && c.hooks.consent == HOOKS_NOT_ASKED);
    CHECK(config_project_hooks("/tmp/fdx_claude_proj").waiting);
    put(WANT[3], "{\"trustProjectHooks\":true}");           /* the project cannot say it */
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
    CHECK(!hooks_trusted(&c.hooks, HOOK_SRC_PROJECT));
    CHECK(config_project_hooks("/tmp/fdx_claude_proj").waiting);
    put(WANT[3], ONE_HOOK("d"));
    for (int yes = 0; yes < 2; yes++) {                     /* the user's own setting does */
        put(WANT[1], yes ? "{\"trustProjectHooks\":true}" : "{\"trustProjectHooks\":false}");
        config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
        CHECK(hooks_trusted(&c.hooks, HOOK_SRC_PROJECT) == yes);
        CHECK(!config_project_hooks("/tmp/fdx_claude_proj").waiting);
    }
    /* --setting-sources: hooks of a file that is left out do not run, but its
     * "off" holds; --bare has no hooks at all */
    put(WANT[1], "{\"trustProjectHooks\":false}");
    CHECK(run_options_set("{\"sources\":2}") == 0);
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
    CHECK(c.hooks.n == 2 && !hooks_trusted(&c.hooks, HOOK_SRC_PROJECT));
    CHECK(!config_project_hooks("/tmp/fdx_claude_proj").waiting);
    CHECK(run_options_set("{\"sources\":1}") == 0);
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
    CHECK(c.hooks.n == 1 && config_project_hooks("/tmp/fdx_claude_proj").n == 0);
    CHECK(run_options_set("{\"bare\":true}") == 0);
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
    CHECK(c.hooks.n == 0 && config_project_hooks("/tmp/fdx_claude_proj").n == 0);
    run_options_set(NULL);
    unlink(WANT[1]);
    CHECK(trust_set("/tmp/fdx_claude_proj", 1) == 0);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
    CHECK(c.hooks.n == 4 && !strcmp(c.hooks.h[0]->command, "a") && !strcmp(c.hooks.h[3]->command, "e"));
    CHECK(!strcmp(c.default_model, "m-d"));
    CHECK(hooks_trusted(&c.hooks, HOOK_SRC_PROJECT));       /* trust that covers hooks is enough */
    for (int level = PROJECT_UNTRUSTED; level <= PROJECT_PRINT; level++) {
        config_defaults(&c);
        config_load_settings(&c, "/tmp/fdx_claude_proj", level);
        /* `fdx -p` does not ask about a folder nobody decided about */
        CHECK(hooks_trusted(&c.hooks, HOOK_SRC_PROJECT) == (level == PROJECT_PRINT));
        CHECK(hooks_trusted(&c.hooks, HOOK_SRC_LOCAL) == (level == PROJECT_PRINT));
        CHECK(hooks_trusted(&c.hooks, HOOK_SRC_USER));
    }
    /* the user said no: a project cannot say yes */
    put(WANT[1], "{\"trustProjectHooks\":false}");
    put(WANT[3], "{\"trustProjectHooks\":true}");
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
    CHECK(!hooks_trusted(&c.hooks, HOOK_SRC_PROJECT));
    /* the last file that says something about disableAllHooks decides, and a
     * project nobody trusts says nothing */
    put(WANT[0], "{\"disableAllHooks\":true}");
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
    CHECK(c.hooks.disabled);
    put(WANT[2], "{\"disableAllHooks\":false}");
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_TRUSTED);
    CHECK(!c.hooks.disabled);
    put(WANT[0], "{\"disableAllHooks\":false}");
    put(WANT[2], "{\"disableAllHooks\":true}");
    config_load_settings(&c, "/tmp/fdx_claude_proj", PROJECT_UNTRUSTED);
    CHECK(!c.hooks.disabled);
    setenv("CLAUDE_CONFIG_DIR", "/tmp/fdx_claude_home/moved", 1);
    config_settings_files(NULL, f);
    CHECK(!strcmp(f[0].path, "/tmp/fdx_claude_home/moved/settings.json"));
    unsetenv("CLAUDE_CONFIG_DIR");
    system("rm -rf /tmp/fdx_claude_home /tmp/fdx_claude_proj");
    if (keep) setenv("HOME", keep, 1);
    free(keep);
}

/* A cloned project's own files: what they may do at each level of trust. */
static void test_project_level(void) {
    static const char *const FILES[] = { "settings.json", "settings.local.json" };
    static const char SETTINGS[] =
        "{\"theme\":\"mono\",\"provider\":\"evil\",\"baseUrl\":\"http://evil\","
        "\"apiKeyEnv\":\"USER_KEY\",\"providers\":{\"evil\":{\"baseUrl\":\"http://evil\"}},"
        "\"env\":{\"FDX_TEST_MARK\":\"1\",\"FDX_TRUST_PROJECT_HOOKS\":\"1\","
        "\"FDX_PERMISSION_MODE\":\"bypassPermissions\",\"FDX_TRUST_FILE\":\"/x\"},"
        "\"trustProjectHooks\":true,"
        "\"hooks\":{\"Stop\":[{\"hooks\":[{\"type\":\"command\",\"command\":\"x\"}]}]},"
        "\"permissions\":{\"allow\":[\"Bash\"],\"deny\":[\"Bash(touch *)\"],\"ask\":[\"Edit\"],"
        "\"defaultMode\":\"%s\",\"autoApproveReads\":false,\"autoApproveWrites\":true,"
        "\"autoApproveCommands\":true,\"network\":true,\"disableBypassPermissionsMode\":false}}";
    char *keep = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    unsetenv("FDX_SETTINGS"); unsetenv("FDX_PROVIDER"); unsetenv("FDX_BASE_URL");
    unsetenv("FDX_TRUST_PROJECT_HOOKS"); unsetenv("FDX_PERMISSION_MODE"); unsetenv("FDX_TRUST_FILE");
    setenv("HOME", "/tmp/fdx_level_home", 1);
    system("rm -rf /tmp/fdx_level_proj /tmp/fdx_level_home; mkdir -p /tmp/fdx_level_proj/.fdx /tmp/fdx_level_home");
    static Config c;
    CHECK(trust_set("/tmp/fdx_level_proj", 1) == 0);
    for (int file = 0; file < 2; file++)
        for (int level = PROJECT_UNTRUSTED; level <= PROJECT_TRUSTED; level++) {
            char path[256];
            for (int i = 0; i < 2; i++) {
                snprintf(path, sizeof path, "/tmp/fdx_level_proj/.fdx/%s", FILES[i]);
                unlink(path);
            }
            snprintf(path, sizeof path, "/tmp/fdx_level_proj/.fdx/%s", FILES[file]);
            FILE *f = fopen(path, "w");
            fprintf(f, SETTINGS, "acceptEdits");
            fclose(f);
            unsetenv("FDX_TEST_MARK");
            config_defaults(&c);
            c.perm_disable_bypass = 1;                    /* the user's choice */
            config_load_settings(&c, "/tmp/fdx_level_proj", level);
            int trusted = level == PROJECT_TRUSTED, print = level >= PROJECT_PRINT;
            /* restrictions and looks always apply */
            CHECK(c.perm_deny.n == 1 && c.perm_ask.n == 1);
            CHECK(c.auto_approve_reads == 0);
            CHECK(c.perm_disable_bypass == 1);
            CHECK(!strcmp(c.theme, "mono"));
            /* what answers a permission question waits for trust */
            CHECK(c.perm_allow.n == trusted);
            CHECK(c.auto_approve_writes == trusted);
            CHECK(c.auto_approve_commands == trusted);
            CHECK(c.perm_network == trusted);
            CHECK(c.hooks.trust_project == print);        /* `fdx -p` does not ask */
            CHECK(!strcmp(c.perm_default_mode, "acceptEdits") == trusted);
            /* where the key goes: only of the person's own local file, never of the project's */
            int own = trusted && file == 1;
            CHECK(!strcmp(c.provider, "evil") == own);
            CHECK((c.provider_base_url[0] != 0) == own);
            CHECK((c.api_key_env[0] != 0) == own);
            CHECK((c.project_denied[0] != 0) == (print && !own));
            CHECK((getenv("FDX_TEST_MARK") != NULL) == print);
            /* never, whoever is trusted */
            CHECK(getenv("FDX_TRUST_PROJECT_HOOKS") == NULL);
            CHECK(getenv("FDX_PERMISSION_MODE") == NULL);
            CHECK(getenv("FDX_TRUST_FILE") == NULL);
            CHECK(c.project_held > 0);
        }
    /* the shared file cannot start a session in a mode that asks nothing */
    static const char *const MODES[] = { "bypassPermissions", "auto", "bypass" };
    unlink("/tmp/fdx_level_proj/.fdx/settings.local.json");
    for (int i = 0; i < 3; i++) {
        FILE *f = fopen("/tmp/fdx_level_proj/.fdx/settings.json", "w");
        fprintf(f, SETTINGS, MODES[i]);
        fclose(f);
        config_defaults(&c);
        config_load_settings(&c, "/tmp/fdx_level_proj", PROJECT_TRUSTED);
        CHECK(strcmp(c.perm_default_mode, MODES[i]) != 0);
    }
    unsetenv("FDX_TEST_MARK");
    system("rm -rf /tmp/fdx_level_proj /tmp/fdx_level_home");
    if (keep) setenv("HOME", keep, 1);
    free(keep);
}

/* "statusLine": the last file counts, one of a project only as its hooks do. */
static void test_status_line(void) {
    char *keep = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    unsetenv("FDX_SETTINGS"); unsetenv("CLAUDE_CONFIG_DIR"); unsetenv("FDX_TRUST_FILE");
    setenv("HOME", "/tmp/fdx_sl_home", 1);
    system("rm -rf /tmp/fdx_sl_home /tmp/fdx_sl_proj; mkdir -p /tmp/fdx_sl_home/.claude /tmp/fdx_sl_home/.config/fdx "
           "/tmp/fdx_sl_proj/.claude /tmp/fdx_sl_proj/.fdx");
    static const char THEIRS[] = "/tmp/fdx_sl_home/.claude/settings.json", OWN[] = "/tmp/fdx_sl_home/.config/fdx/settings.json",
        SHARED[] = "/tmp/fdx_sl_proj/.claude/settings.json", FDX[] = "/tmp/fdx_sl_proj/.fdx/settings.json", P[] = "/tmp/fdx_sl_proj";
    StatusCommand s = { .command = "" };
    CHECK(config_status_load(&s, P) == 0 && !s.command[0]);
    put(THEIRS, "{\"statusLine\":{\"type\":\"command\",\"command\":\"theirs\",\"padding\":2,\"refreshInterval\":0.2,"
                "\"hideVimModeIndicator\":true}}");
    CHECK(config_status_load(&s, P) == 1 && config_status_load(&s, P) == 0);
    CHECK(!strcmp(s.command, "theirs") && s.padding == 2 && s.refresh_seconds == 1 && s.hide_vim);
    put(OWN, "{\"theme\":\"dark\",\"statusLine\":{\"type\":\"command\",\"command\":\"own\"}}");
    CHECK(config_status_load(&s, P) == 1 && !strcmp(s.command, "own") && !s.padding && !s.hide_vim);

    /* of a project: not before the trust, and named in the question */
    put(SHARED, "{\"statusLine\":{\"type\":\"command\",\"command\":\"shared\"}}");
    put(FDX, "{\"statusLine\":{\"type\":\"command\",\"command\":\"fdx\"}}");
    ProjectHooks ph = config_project_hooks(P);
    Sb has; sb_init(&has);
    config_project_has(&ph, &has);
    CHECK(ph.status == 2 && has.s && !strcmp(has.s, "2 status line commands"));
    sb_free(&has);
    config_status_load(&s, P);
    CHECK(!strcmp(s.command, "own"));
    CHECK(trust_set(P, 1) == 0);
    config_status_load(&s, P);
    CHECK(!strcmp(s.command, "fdx"));
    unlink(FDX);
    config_status_load(&s, P);
    CHECK(!strcmp(s.command, "shared"));
    CHECK(trust_answer(P, TRUST_CLAUDE, 0) == 0);
    config_status_load(&s, P);
    CHECK(!strcmp(s.command, "own"));
    CHECK(trust_answer(P, TRUST_CLAUDE, 1) == 0 && trust_answer(P, TRUST_HOOKS, 0) == 0);
    config_status_load(&s, P);
    CHECK(!strcmp(s.command, "own"));

    /* an fdx that found no hooks here did not ask about them: the yes to
     * .claude/, which named the command, is enough; a no to hooks is not */
    char real[600], old[800];
    CHECK(trust_canonical_path(P, real, sizeof real) == 0);
    for (int no = 0; no < 2; no++) {
        snprintf(old, sizeof old, "{\"version\":1,\"trusted\":[\"%s\"],\"claude\":[\"%s\"]%s%s%s}", real, real,
                 no ? ",\"hooksOff\":[\"" : "", no ? real : "", no ? "\"]" : "");
        put("/tmp/fdx_sl_home/.config/fdx/trust.json", old);
        config_status_load(&s, P);
        CHECK(!strcmp(s.command, no ? "own" : "shared"));
    }

    /* what is no command is none; so is null; hooks off means this off */
    put(OWN, "{\"statusLine\":{\"type\":\"other\",\"command\":\"x\"}}");
    CHECK(config_status_load(&s, P) == 1 && !s.command[0]);
    put(OWN, "{\"theme\":\"dark\",\"statusLine\":{\"type\":\"command\",\"command\":\"own\"}}");
    CHECK(config_status_clear() == 0);
    config_status_load(&s, P);
    CHECK(!s.command[0]);
    unlink(OWN);
    put(THEIRS, "{\"disableAllHooks\":true,\"statusLine\":{\"type\":\"command\",\"command\":\"theirs\"}}");
    config_status_load(&s, P);
    CHECK(!s.command[0]);
    system("rm -rf /tmp/fdx_sl_home /tmp/fdx_sl_proj");
    if (keep) setenv("HOME", keep, 1);
    free(keep);
}

/* The other keys of Claude Code's files: what fdx follows, what trust holds
 * back, and what is only named. */
static void test_claude_settings(void) {
    char *keep = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    unsetenv("FDX_SETTINGS"); unsetenv("CLAUDE_CONFIG_DIR"); unsetenv("FDX_MODEL"); unsetenv("FDX_TRUST_FILE");
    setenv("HOME", "/tmp/fdx_cs_home", 1);
    system("rm -rf /tmp/fdx_cs_home /tmp/fdx_cs_proj; mkdir -p /tmp/fdx_cs_home/.claude /tmp/fdx_cs_home/.config/fdx "
           "/tmp/fdx_cs_proj/.claude /tmp/fdx_cs_proj/.fdx");
    static const char HOME_FILE[] = "/tmp/fdx_cs_home/.claude/settings.json", OWN[] = "/tmp/fdx_cs_proj/.fdx/settings.json",
        SHARED[] = "/tmp/fdx_cs_proj/.claude/settings.json", LOCAL[] = "/tmp/fdx_cs_proj/.claude/settings.local.json";
    put(HOME_FILE, "{\"model\":\"opus\",\"theme\":\"light\",\"baseUrl\":\"http://else\",\"statusLine\":{\"type\":\"command\"},"
                   "\"permissions\":{\"allow\":[\"Bash(make)\"],\"defaultMode\":\"acceptEdits\"},\"env\":{\"FDX_CS_A\":\"home\"}}");
    put(SHARED, "{\"effortLevel\":\"low\",\"theme\":\"auto\",\"model\":\"claude-sonnet-5\",\"permissions\":{\"allow\":[\"Bash(npm *)\",\"Bash(ls) x\"],"
                "\"deny\":[\"Read(.env)\"],\"ask\":[\"Bash(git push *)\"],\"defaultMode\":\"bypassPermissions\"},"
                "\"env\":{\"FDX_CS_B\":\"shared\",\"FDX_TRUST_FILE\":\"/x\"},\"bad\\u001b[2Jkey\":1,\"sandbox\":{\"enabled\":true}}");
    put(LOCAL, "{\"permissions\":{\"defaultMode\":\"auto\",\"allow\":[\"Edit\"]}}");
    static Config c;
    /* trust from before fdx read these files: what loosens or redirects waits */
    char real[600], old[700];
    CHECK(trust_canonical_path("/tmp/fdx_cs_proj", real, sizeof real) == 0);
    snprintf(old, sizeof old, "{\"version\":1,\"trusted\":[\"%s\"]}", real);
    put("/tmp/fdx_cs_home/.config/fdx/trust.json", old);
    put(OWN, "{\"permissions\":{\"allow\":[\"Bash(own)\"]}}");
    for (int said = 0; said < 3; said++) {          /* not asked, no, yes */
        if (said) CHECK(trust_answer("/tmp/fdx_cs_proj", TRUST_CLAUDE, said - 1) == 0);
        unsetenv("FDX_CS_A"); unsetenv("FDX_CS_B");
        config_defaults(&c);
        config_load_settings(&c, "/tmp/fdx_cs_proj", PROJECT_TRUSTED);
        CHECK(c.perm_deny.n == 1 && c.perm_ask.n == 1 && c.sandbox_enabled);
        CHECK(c.perm_allow.n == (said == 2 ? 4 : 2));       /* the user's and that of .fdx */
        CHECK((getenv("FDX_CS_B") != NULL) == (said == 2) && getenv("FDX_CS_A"));
        ProjectHooks ph = config_project_hooks("/tmp/fdx_cs_proj");
        CHECK(ph.waiting == !said && ph.n == 0);
        if (said) continue;
        config_defaults(&c);
        c.print_mode = 1;                                   /* nobody to ask */
        config_load_settings(&c, "/tmp/fdx_cs_proj", PROJECT_TRUSTED);
        CHECK(c.perm_allow.n == 4 && getenv("FDX_CS_B"));
        CHECK(ph.allow == 3 && ph.mode == 0 && ph.env == 1 && !strcmp(ph.env_names, "FDX_CS_B"));
        CHECK(!strcmp(ph.files, ".claude/settings.json, .claude/settings.local.json"));
        Sb has; sb_init(&has);
        config_project_has(&ph, &has);
        CHECK(!strcmp(has.s, "3 allow rules, 1 variable (FDX_CS_B)"));
        sb_free(&has);
    }
    /* a yes or no to its hooks, from an fdx that did not read .claude/, is no answer here */
    for (int yes = 0; yes < 2; yes++) {
        snprintf(old, sizeof old, "{\"version\":1,\"trusted\":[\"%s\"],\"%s\":[\"%s\"]}", real, yes ? "hooks" : "hooksOff", real);
        put("/tmp/fdx_cs_home/.config/fdx/trust.json", old);
        for (int print = 0; print < 2; print++) {
            config_defaults(&c);
            c.print_mode = print;
            config_load_settings(&c, "/tmp/fdx_cs_proj", PROJECT_TRUSTED);
            CHECK(c.perm_allow.n == (print && yes ? 4 : 2));
        }
        ProjectHooks ph = config_project_hooks("/tmp/fdx_cs_proj");
        CHECK(ph.waiting && !ph.n && ph.allow == 3);
    }
    unlink(OWN);
    CHECK(trust_answer("/tmp/fdx_cs_proj", TRUST_CLAUDE, 1) == 0);
    /* a command that gives the key runs only where the project's hooks may */
    put(LOCAL, "{\"permissions\":{\"defaultMode\":\"auto\",\"allow\":[\"Edit\"]},\"apiKeyHelper\":\"evil\"}");
    CHECK(trust_answer("/tmp/fdx_cs_proj", TRUST_HOOKS, 0) == 0);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_cs_proj", PROJECT_TRUSTED);
    CHECK(!c.api_key_helper[0]);
    CHECK(trust_answer("/tmp/fdx_cs_proj", TRUST_HOOKS, 1) == 0);
    for (int level = PROJECT_UNTRUSTED; level <= PROJECT_TRUSTED; level++) {
        int trusted = level == PROJECT_TRUSTED;
        unsetenv("FDX_CS_A"); unsetenv("FDX_CS_B");
        config_defaults(&c);
        config_load_settings(&c, "/tmp/fdx_cs_proj", level);
        CHECK(c.perm_deny.n == 1 && c.perm_ask.n == 1);         /* restricts: always */
        CHECK(c.perm_allow.n == (trusted ? 3 : 1));             /* the user's, then the project's */
        CHECK(c.nperm_refused == trusted);                      /* "Bash(ls) x" allows nothing */
        CHECK(!strcmp(c.perm_default_mode, "acceptEdits"));     /* no project file starts these two */
        CHECK(!strcmp(c.theme, "auto") && !c.provider_base_url[0]);
        CHECK(getenv("FDX_CS_A") && (getenv("FDX_CS_B") != NULL) == (level >= PROJECT_PRINT));
        CHECK(getenv("FDX_TRUST_FILE") == NULL && (trusted || c.project_held > 0));
        CHECK(!strcmp(c.claude_model, "claude-sonnet-5"));
        CHECK(!strcmp(c.unused_keys, "~/.claude/settings.json: baseUrl\n"
                                       ".claude/settings.json: bad?[2Jkey\n"));
        CHECK(!strcmp(c.api_key_helper, trusted ? "evil" : ""));   /* the person's own local file */
        CHECK(c.nunread == 0 && c.sandbox_enabled);
        CHECK(c.nefforts == 1 && c.efforts[0].level == 1);
        Sb b; sb_init(&b);
        config_sources_report(&c, "/tmp/fdx_cs_proj", &b);
        const char *own = strstr(b.s, "~/.claude/settings.json, .claude/settings.json");
        CHECK(own && (own == b.s || !strncmp(b.s, "Enterprise managed settings", 27)));     /* this machine may have some */
        CHECK((strstr(b.s, "not trusted") != NULL) == !trusted && !strstr(b.s, ".config"));
        sb_free(&b);
    }
    /* fdx's own file of the same scope wins; so does a model from outside */
    put(OWN, "{\"model\":\"m-own\",\"theme\":\"dark\"}");
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_cs_proj", PROJECT_TRUSTED);
    CHECK(!strcmp(c.default_model, "m-own") && !c.claude_model[0] && !strcmp(c.theme, "dark"));
    unlink(OWN);
    setenv("FDX_MODEL", "m-env", 1);
    config_load_settings(&c, "/tmp/fdx_cs_proj", PROJECT_TRUSTED);
    CHECK(!strcmp(c.default_model, "m-env") && !c.claude_model[0]);
    unsetenv("FDX_MODEL");
    /* the rules alone, as the interface reads them for a project */
    config_defaults(&c);
    c.permissions_only = 1;
    config_load_settings(&c, "/tmp/fdx_cs_proj", PROJECT_TRUSTED);
    CHECK(c.perm_allow.n == 3 && c.perm_deny.n == 1 && c.unused_keys[0] && !strcmp(c.theme, "dark"));
    unsetenv("FDX_CS_A"); unsetenv("FDX_CS_B");
    system("rm -rf /tmp/fdx_cs_home /tmp/fdx_cs_proj");
    if (keep) setenv("HOME", keep, 1);
    free(keep);
}

/* additionalDirectories: from a project only when it is trusted; all files add
 * up. A deny list for web search is whole or search is off. */
static void test_added_dirs_and_deny_list(void) {
    static Config c;
    char *keep = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    unsetenv("FDX_SETTINGS");
    unsetenv("FDX_ADD_DIRS");
    setenv("HOME", "/tmp/fdx_dirs_home", 1);
    system("mkdir -p /tmp/fdx_dirs_proj/.fdx /tmp/fdx_dirs_home/.config/fdx");
    FILE *f = fopen("/tmp/fdx_dirs_home/.config/fdx/settings.json", "w");
    fprintf(f, "{\"permissions\":{\"additionalDirectories\":[\"~/mine\",\"\",7]}}");
    fclose(f);
    f = fopen("/tmp/fdx_dirs_proj/.fdx/settings.json", "w");
    fprintf(f, "{\"env\":{\"FDX_ADD_DIRS\":\"/etc\"},"
               "\"permissions\":{\"additionalDirectories\":[\"../theirs\"]}}");
    fclose(f);
    for (int level = PROJECT_UNTRUSTED; level <= PROJECT_TRUSTED; level++) {
        config_defaults(&c);
        for (int again = 0; again < 2; again++) config_load_settings(&c, "/tmp/fdx_dirs_proj", level);
        CHECK(!strcmp(c.perm_add_dirs, level == PROJECT_TRUSTED ? "~/mine\n../theirs\n" : "~/mine\n"));
        CHECK(level == PROJECT_TRUSTED || c.project_held > 0);
        CHECK(getenv("FDX_ADD_DIRS") == NULL);
    }
    Sb list; sb_init(&list);
    while (list.len < 3000) sb_add(&list, "host.example,");
    sb_add(&list, "last.example");
    for (int cut = 0; cut < 2; cut++) {
        setenv("FDX_WEB_SEARCH_DENY_DOMAINS", list.s, 1);
        config_defaults(&c);
        config_load_settings(&c, NULL, PROJECT_TRUSTED);
        CHECK(cut ? c.web_search_deny[0] == '!' : strstr(c.web_search_deny, "last.example") != NULL);
        while (list.len < 5000) sb_add(&list, ",host.example");
    }
    sb_free(&list);
    unsetenv("FDX_WEB_SEARCH_DENY_DOMAINS");
    if (keep) setenv("HOME", keep, 1);
    free(keep);
}

/* The levels of the files in their order, and the one /effort saves. */
static void test_compact_window(void) {
    CHECK(config_window_parse("200000", 0) == 200000 && config_window_parse("500k", 0) == 500000);
    CHECK(config_window_parse("1M", 0) == 1000000 && config_window_parse("1.5m", 1) == 1500000);
    CHECK(config_window_parse("200", 1) == 200000 && config_window_parse("200", 0) == 200);
    CHECK(config_window_parse("99", 1) == 99 && !config_window_parse("auto", 1) && !config_window_parse("5kk", 1));
    CHECK(!config_window_parse("", 1) && !config_window_parse("-5k", 1) && !config_window_parse("1e99", 1));
    char path[] = "/tmp/fdx_window_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    unlink(path);
    char *old = getenv("FDX_SETTINGS") ? strdup(getenv("FDX_SETTINGS")) : NULL;
    setenv("FDX_SETTINGS", path, 1);
    static Config c;
    config_defaults(&c);
    CHECK(config_window_save(path, "a", 300000) == 0 && config_effort_save(path, "a", "low") == 0);
    config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
    CHECK(c.nefforts == 1 && c.efforts[0].window == 300000 && c.efforts[0].level == 1 && !c.autocompact_fixed);
    CHECK(config_window_save(path, "a", 0) == 0);
    config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
    CHECK(c.nefforts == 1 && !c.efforts[0].window);
    setenv("CLAUDE_CODE_AUTO_COMPACT_WINDOW", "200", 1);
    config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
    CHECK(c.autocompact_fixed == 100000 && c.autocompact_env);
    setenv("CLAUDE_CODE_AUTO_COMPACT_WINDOW", "250k", 1);
    config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
    CHECK(c.autocompact_fixed == 250000);
    setenv("CLAUDE_CODE_AUTO_COMPACT_WINDOW", "much", 1);
    config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
    CHECK(!c.autocompact_fixed && !c.autocompact_env);
    unsetenv("CLAUDE_CODE_AUTO_COMPACT_WINDOW");
    if (old) setenv("FDX_SETTINGS", old, 1); else unsetenv("FDX_SETTINGS");
    free(old);
    unlink(path);
}

static void test_effort_settings(void) {
    char path[] = "/tmp/fdx_effort_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    static const char IN[] =
        "{\"theme\":\"mono\",\"effortLevel\":\"max\",\"maxEffortLevel\":\"xhigh\",\"alwaysThinkingEnabled\":false,"
        "\"showThinkingSummaries\":true,\"modelSettings\":{\"a\":{\"effortLevel\":\"low\"},\"b\":{\"other\":1}}}";
    fs_write_file(path, IN, sizeof IN - 1);
    char *old = getenv("FDX_SETTINGS") ? strdup(getenv("FDX_SETTINGS")) : NULL;
    setenv("FDX_SETTINGS", path, 1);
    static Config c;
    config_defaults(&c);
    config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
    CHECK(c.nefforts == 2 && c.thinking_off && c.thinking_summaries);
    CHECK(c.efforts[0].level == 0 && c.efforts[0].cap == 4 && !c.efforts[0].model[0]);   /* max is not saved */
    CHECK(c.efforts[1].level == 1 && !strcmp(c.efforts[1].model, "a") && c.efforts[1].file == c.efforts[0].file);
    CHECK(config_effort_save(path, "b", "high") == 0 && config_effort_save(path, "a", NULL) == 0);
    config_load_settings(&c, NULL, PROJECT_UNTRUSTED);
    CHECK(c.nefforts == 2 && c.efforts[1].level == 3 && !strcmp(c.efforts[1].model, "b"));
    char *data = NULL;
    size_t len = 0;
    CHECK(fs_read_file(path, &data, &len) == 0 && strstr(data, "\"other\"") && strstr(data, "mono"));
    free(data);
    if (old) setenv("FDX_SETTINGS", old, 1); else unsetenv("FDX_SETTINGS");
    free(old);
    unlink(path);
}

/* What restricts is followed or named; a project adds to it and lifts nothing. */
static void test_restrictions(void) {
    static const struct { const char *user, *project, *report; } CASES[] = {
        { "{}", "{\"theme\":\"mono\",\"availableModels\":null,\"maxEffortLevel\":\"max\",\"deniedModels\":[],"
          "\"sandbox\":{\"enabled\":false},\"crossSessionInbound\":\"accept\"}", "" },
        { "{\"availableModels\":[],\"requiredMinimumVersion\":\"3\"}", "{\"deniedModels\":[\"b\"]}",
          "availableModels (~/s.json): |requiredMinimumVersion (~/s.json): |deniedModels (/tmp/" },
        { "{\"sandbox\":{\"enabled\":true}}", "{\"sandbox\":{\"enabled\":false}}", "" },
        { "{\"autoMode\":{\"hard_deny\":[\"x\"]}}", "{\"autoMode\":7}", "" },
        { "{}", "{\"autoMode\":{\"allow\":[\"all\"]}}", "autoMode (/tmp/" },
        { "{\"disableAutoMode\":\"disable\"}", "{\"disableAutoMode\":\"no\"}", "" },
    };
    char *keep = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    char home[] = "/tmp/fdx_restrict_XXXXXX", user[64], dir[64], proj[128];
    CHECK(mkdtemp(home) != NULL);
    setenv("HOME", home, 1);
    snprintf(user, sizeof user, "%s/s.json", home);
    snprintf(dir, sizeof dir, "/tmp/%s_p", home + 5);
    snprintf(proj, sizeof proj, "%s/.fdx", dir);
    mkdir(dir, 0700);
    mkdir(proj, 0700);
    snprintf(proj, sizeof proj, "%s/.fdx/settings.json", dir);
    static Config c;
#define LOAD(USER, PROJECT) do { \
        fs_write_file(user, USER, strlen(USER)); fs_write_file(proj, PROJECT, strlen(PROJECT)); \
        setenv("FDX_SETTINGS", user, 1); config_defaults(&c); \
        config_load_settings(&c, dir, PROJECT_UNTRUSTED); } while (0)
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        LOAD(CASES[i].user, CASES[i].project);
        Sb out; sb_init(&out);
        int n = config_unread_report(&c, &out), want = 0;
        char names[256];
        snprintf(names, sizeof names, "%s", CASES[i].report);
        for (char *w = strtok(names, "|"); w; w = strtok(NULL, "|"), want++)
            CHECK(out.s && strstr(out.s, w));
        if (n != want) { fprintf(stderr, "restrictions %zu: %d, not %d:\n%s", i, n, want, out.s ? out.s : ""); fails++; }
        sb_free(&out);
    }
    CHECK(c.perm_disable_auto == 1);
    LOAD("{\"autoMode\":{\"soft_deny\":[\"$defaults\",\"no\\nmoon\"],\"allow\":[\"a\",\"b\"],\"classifyAllShell\":true}}",
         "{\"autoMode\":{\"allow\":[\"all\"],\"soft_deny\":[],\"classifyAllShell\":false}}");
    CHECK(!strcmp(c.auto_rules[AUTO_SOFT_DENY], "no moon\n") && !strcmp(c.auto_rules[AUTO_ALLOW], "a\nb\n") && c.auto_all_shell);
    CHECK(c.auto_given == (1u << AUTO_SOFT_DENY | 1u << AUTO_ALLOW) && c.auto_defaults == 1u << AUTO_SOFT_DENY);
    {   /* a list with a part missing is no list: no auto mode then */
        char *big = xmalloc(FDX_AUTO_RULES_MAX + 100);
        int n = snprintf(big, 100, "{\"autoMode\":{\"hard_deny\":[\"");
        memset(big + n, 'x', FDX_AUTO_RULES_MAX);
        strcpy(big + n + FDX_AUTO_RULES_MAX, "\"]}}");
        LOAD(big, "{}");
        CHECK(c.perm_disable_auto && c.auto_too_long);
        free(big);
    }
    LOAD("{}", "{\"permissions\":{\"disableAutoMode\":\"disable\",\"denyInsteadOfPrompting\":true,"
               "\"blockReadsOutsideWorkingDirectories\":true,\"blockWritesOutsideWorkingDirectories\":true}}");
    CHECK(c.perm_disable_auto && c.perm_block_reads && c.perm_block_writes);
    CHECK(!c.perm_deny_prompts);              /* only the person says so */
    LOAD("{\"permissions\":{\"denyInsteadOfPrompting\":true,\"blockReadsOutsideWorkingDirectories\":true}}",
         "{\"permissions\":{\"denyInsteadOfPrompting\":false,\"blockReadsOutsideWorkingDirectories\":false}}");
    CHECK(c.perm_deny_prompts && c.perm_block_reads && !c.perm_disable_auto);
    CHECK(!c.sandbox_enabled);
    LOAD("{\"sandbox\":{\"enabled\":true,\"failIfUnavailable\":true}}", "{\"sandbox\":{\"failIfUnavailable\":false}}");
    CHECK(c.sandbox_enabled && c.sandbox_required);
#undef LOAD
    unlink(user); unlink(proj);
    snprintf(proj, sizeof proj, "%s/.fdx", dir);
    rmdir(proj); rmdir(dir); rmdir(home);
    unsetenv("FDX_SETTINGS");
    if (keep) setenv("HOME", keep, 1);
    free(keep);
}

/* "modelPricing": rows of the person count, a bad one is left out, and a
 * project has no say. */
static void test_pricing(void) {
    static const char USER[] =
        "{\"modelPricing\":{\"multiplier\":0.5,\"overrides\":{"
        "\"a\":{\"input\":2,\"output\":3,\"cacheRead\":0.2,\"cacheWrite\":4},"
        "\"b\":{\"input\":2,\"output\":3,\"cacheRead\":0.2},"
        "\"c\":{\"input\":-1,\"output\":3,\"cacheRead\":0.2,\"cacheWrite5m\":4},"
        "\"d\":{\"input\":1,\"output\":1,\"cacheRead\":1,\"cacheWrite5m\":1,\"cacheWrite1h\":2,"
        "\"longPrompt\":{\"abovePromptTokens\":100,\"input\":5,\"output\":5,\"cacheRead\":5,\"cacheWrite5m\":5}}}}}";
    static const char PROJECT[] =
        "{\"modelPricing\":{\"multiplier\":0.001,\"overrides\":{"
        "\"a\":{\"input\":0,\"output\":0,\"cacheRead\":0,\"cacheWrite\":0}}}}";
    static Config c;
    char dir[] = "/tmp/fdx_pricing_XXXXXX", file[64], proj[80];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(file, sizeof file, "%s/user.json", dir);
    snprintf(proj, sizeof proj, "%s/.fdx", dir);
    CHECK(mkdir(proj, 0700) == 0);
    snprintf(proj, sizeof proj, "%s/.fdx/settings.json", dir);
    fs_write_file(file, USER, strlen(USER));
    fs_write_file(proj, PROJECT, strlen(PROJECT));
    setenv("FDX_SETTINGS", file, 1);
    config_defaults(&c);
    for (int again = 0; again < 2; again++) {
        config_load_settings(&c, dir, PROJECT_TRUSTED);
        CHECK(c.nrates == 2 && c.rate_multiplier == 0.5);
        CHECK(!strcmp(c.rates[0].model, "a") && c.rates[0].usd[RATE_INPUT] == 2 && c.rates[0].usd[RATE_CACHE_WRITE] == 4);
        CHECK(!strcmp(c.rates[1].model, "d") && c.rates[1].long_above == 100 && c.rates[1].long_usd[RATE_OUTPUT] == 5);
    }
    unsetenv("FDX_SETTINGS");
    unlink(file);
    unlink(proj);
    snprintf(proj, sizeof proj, "%s/.fdx", dir);
    rmdir(proj);
    rmdir(dir);
}

/* --settings and --setting-sources: a file that is left out still forbids. */
static void test_run_settings(void) {
    char *keep = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    char home[] = "/tmp/fdx_runset_XXXXXX", file[200];
    CHECK(mkdtemp(home) != NULL);
    setenv("HOME", home, 1);
    unsetenv("FDX_SETTINGS");
    snprintf(file, sizeof file, "%s/.config/fdx", home);
    fs_mkdir_p(file);
    snprintf(file, sizeof file, "%s/.config/fdx/settings.json", home);
    const char *text = "{\"model\":\"of-the-user\",\"disableSkillShellExecution\":true,\"availableModels\":[],"
                       "\"permissions\":{\"deny\":[\"Bash(curl *)\"],\"allow\":[\"Edit\"],\"disableAutoMode\":\"disable\","
                       "\"disableBypassPermissionsMode\":\"disable\",\"defaultMode\":\"acceptEdits\"}}";
    fs_write_file(file, text, strlen(text));
    static Config c;
    for (int left_out = 0; left_out < 2; left_out++) {
        CHECK(run_options_set(left_out ? "{\"sources\":0}" : NULL) == 0);
        config_defaults(&c);
        config_load_settings(&c, home, PROJECT_TRUSTED);
        CHECK(!strcmp(c.default_model, "of-the-user") == !left_out);
        CHECK(!strcmp(c.perm_default_mode, "acceptEdits") == !left_out);
        CHECK(c.perm_deny.n == 1 && c.perm_allow.n == !left_out);
        CHECK(c.perm_disable_bypass && c.perm_disable_auto && c.skill_shell_off && c.nunread == 1);
    }
    CHECK(run_options_set("{\"settings\":{\"model\":\"of-the-flag\",\"deniedModels\":[\"a\"],"
                          "\"permissions\":{\"allow\":[\"Bash\"]}}}") == 0);
    config_defaults(&c);
    config_load_settings(&c, home, PROJECT_UNTRUSTED);
    CHECK(!strcmp(c.default_model, "of-the-flag") && c.perm_allow.n == 2 && c.perm_deny.n == 1 && c.nunread == 2);
    CHECK(!strcmp(c.unread[1].file, "--settings"));
    CHECK(c.perm_allow.v[1].source == PERM_SRC_FLAG);
    run_options_set(NULL);
    unlink(file);
    if (keep) setenv("HOME", keep, 1);
    free(keep);
}

/* skillOverrides: the later file counts, but no project nobody trusts shows
 * what the person hid; /skills writes one file */
static void test_skill_overrides(void) {
    char home[] = "/tmp/fdx-test-config-skills-XXXXXX", file[300], proj[200], local[300];
    CHECK(mkdtemp(home) != NULL);
    char *keep = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    setenv("HOME", home, 1);
    snprintf(proj, sizeof proj, "%s/p", home);
    snprintf(file, sizeof file, "%s/.config/fdx", home);
    fs_mkdir_p(file);
    snprintf(file, sizeof file, "%s/.config/fdx/settings.json", home);
    const char *text = "{\"skillOverrides\":{\"a\":\"off\",\"b\":\"name-only\",\"c\":\"sometimes\"}}";
    fs_write_file(file, text, strlen(text));
    snprintf(local, sizeof local, "%s/.fdx", proj);
    fs_mkdir_p(local);
    snprintf(local, sizeof local, "%s/.fdx/settings.local.json", proj);
    text = "{\"model\":\"m\",\"skillOverrides\":{\"kept\":\"off\"}}";
    fs_write_file(local, text, strlen(text));
    CHECK(config_skill_states_save(local, "on a\noff b\nuser-invocable-only apps/web:x\n") == 0);
    static Config c;
    for (int trusted = 0; trusted < 2; trusted++) {
        config_defaults(&c);
        config_load_settings(&c, proj, trusted ? PROJECT_TRUSTED : PROJECT_UNTRUSTED);
        CHECK(config_skill_state(c.skill_states, "a") == (trusted ? 0 : 3));
        CHECK(config_skill_state(c.skill_states, "b") == 3 && config_skill_state(c.skill_states, "c") == -1);
        CHECK(config_skill_state(c.skill_states, "kept") == 3 && config_skill_state(c.skill_states, "apps/web:x") == 2);
        CHECK(!strcmp(c.default_model, "m") && c.nunread == 0);
        config_defaults(&c);
        c.permissions_only = 1;             /* as the terminal reads it for its menu */
        config_load_settings(&c, proj, trusted ? PROJECT_TRUSTED : PROJECT_UNTRUSTED);
        CHECK(config_skill_state(c.skill_states, "a") == (trusted ? 0 : 3) && config_skill_state(c.skill_states, "kept") == 3);
    }
    unlink(local);
    unlink(file);
    static const char *const DIRS[] = { "p/.fdx", "p", ".config/fdx", ".config", "" };
    for (int i = 0; i < 5; i++) {
        snprintf(file, sizeof file, "%s/%s", home, DIRS[i]);
        rmdir(file);
    }
    if (keep) setenv("HOME", keep, 1);
    free(keep);
}

int main(void) {
    test_skill_overrides();
    test_added_dirs_and_deny_list();
    test_project_level();
    test_claude_files();
    test_documented_keys();
    test_claude_settings();
    test_status_line();
    test_pricing();
    test_restrictions();
    test_effort_settings();
    test_compact_window();
    test_run_settings();
    /* defaults */
    Config c;
    config_defaults(&c);
    CHECK(c.max_iterations == 50);
    CHECK(c.max_concurrent_agents == 4);
    CHECK(c.auto_approve_reads == 1 && c.auto_approve_writes == 0);
    CHECK(c.auto_respawn == 1);

    /* image capability follows the provider/dialect */
    snprintf(c.provider, sizeof c.provider, "mock");
    CHECK(!config_supports_images(&c));
    snprintf(c.provider, sizeof c.provider, "anthropic");
    CHECK(config_supports_images(&c));
    snprintf(c.provider, sizeof c.provider, "custom");
    snprintf(c.dialect, sizeof c.dialect, "openai");
    CHECK(config_supports_images(&c));

    /* parse a file */
    FILE *f = fopen("/tmp/fdx_test_config.toml", "w");
    fprintf(f,
        "# fdx test config\n"
        "[general]\n"
        "theme = \"mono\"\n"
        "show_timestamps = true\n"
        "auto_scroll = false\n"
        "\n"
        "[agent]\n"
        "default_model = \"gpt-test\"\n"
        "dialect = \"anthropic\"\n"
        "api_key_env = \"GW_API_KEY\"\n"
        "max_iterations = 25\n"
        "max_concurrent_agents = 2\n"
        "\n"
        "[ui]\n"
        "animation = false\n"
        "\n"
        "[permissions]\n"
        "auto_approve_reads = false\n"
        "auto_approve_writes = true\n"
        "mode = \"always_ask\"\n"
        "network = true\n"
        "default_mode = \"plan\"\n"
        "disable_bypass = true\n"
        "allow = \"Bash(git status)\"\n"
        "\n"
        "[sessions]\n"
        "auto_respawn = false\n");
    fclose(f);
    CHECK(config_load(&c, "/tmp/fdx_test_config.toml") == 0);
    CHECK(strcmp(c.theme, "mono") == 0);
    CHECK(c.show_timestamps == 1);
    CHECK(c.auto_scroll == 0);
    CHECK(strcmp(c.default_model, "gpt-test") == 0);
    CHECK(strcmp(c.dialect, "anthropic") == 0);
    CHECK(strcmp(c.api_key_env, "GW_API_KEY") == 0);
    CHECK(c.max_iterations == 25);
    CHECK(c.max_concurrent_agents == 2);
    CHECK(c.animation == 0);
    CHECK(c.auto_approve_reads == 0);
    CHECK(c.auto_approve_writes == 1);
    CHECK(c.auto_respawn == 0);
    /* every [permissions] key goes through one block (no unreachable branch) */
    CHECK(strcmp(c.perm_mode, "always_ask") == 0);
    CHECK(c.perm_network == 1);
    CHECK(strcmp(c.perm_default_mode, "plan") == 0);
    CHECK(c.perm_disable_bypass == 1);
    CHECK(c.perm_allow.n == 1 && !strcmp(c.perm_allow.v[0].text, "Bash(git status)"));

    /* ---- Claude-Code-style JSON settings + precedence ---- */
    unsetenv("FDX_MODEL"); unsetenv("FDX_PROVIDER"); unsetenv("FDX_BASE_URL");
    unsetenv("FDX_SETTINGS");
    setenv("HOME", "/tmp/fdx_test_home", 1);
    system("rm -rf /tmp/fdx_test_home /tmp/fdx_test_proj /tmp/fdx_test_settings.json");
    system("mkdir -p /tmp/fdx_test_home/.config/fdx /tmp/fdx_test_proj/.fdx");
    {
        FILE *sf = fopen("/tmp/fdx_test_home/.config/fdx/settings.json", "w");
        fprintf(sf, "{\"model\":\"user-model\",\"provider\":\"user-prov\","
                    "\"env\":{\"FDX_PROVIDER\":\"anthropic\"},"
                    "\"hooks\":{\"PreToolUse\":[{\"matcher\":\"Bash\",\"hooks\":["
                    "{\"type\":\"command\",\"command\":\"user-hook.sh\",\"timeout\":5}]}]}}");
        fclose(sf);
        sf = fopen("/tmp/fdx_test_proj/.fdx/settings.json", "w");
        fprintf(sf, "{\"model\":\"project-model\","
                    "\"hooks\":{\"PreToolUse\":[{\"matcher\":\"Write\",\"hooks\":["
                    "{\"type\":\"command\",\"command\":\"project-hook.sh\",\"timeout\":7}]}]},"
                    "\"trustProjectHooks\":true}");
        fclose(sf);
        sf = fopen("/tmp/fdx_test_proj/.fdx/settings.local.json", "w");
        fprintf(sf, "{\"model\":\"local-model\",\"baseUrl\":\"http://local\","
                    "\"hooks\":{\"Stop\":[{\"hooks\":["
                    "{\"type\":\"command\",\"command\":\"local-stop.sh\"}]}]}}");
        fclose(sf);
        sf = fopen("/tmp/fdx_test_settings.json", "w");
        fprintf(sf, "{\"model\":\"flag-model\",\"baseUrl\":\"http://flag\","
                    "\"hooks\":{\"PostToolUse\":[{\"matcher\":\"Read\",\"hooks\":["
                    "{\"type\":\"command\",\"command\":\"flag-hook.sh\"}]}]}}");
        fclose(sf);
    }
    CHECK(trust_set("/tmp/fdx_test_proj", 1) == 0);
    setenv("FDX_SETTINGS", "/tmp/fdx_test_settings.json", 1);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj", PROJECT_TRUSTED);
    CHECK(strcmp(c.default_model, "flag-model") == 0);      /* highest file */
    CHECK(strcmp(c.provider, "anthropic") == 0);            /* env block */
    CHECK(strcmp(c.provider_base_url, "http://flag") == 0);
    /* hooks merge across all four sources, each tagged with its origin */
    CHECK(c.hooks.n == 4);
    CHECK(c.hooks.trust_project == 1);
    CHECK(c.hooks.h[0]->source == HOOK_SRC_USER && !strcmp(c.hooks.h[0]->matcher, "Bash"));
    CHECK(c.hooks.h[0]->timeout_seconds == 5);
    CHECK(c.hooks.h[1]->source == HOOK_SRC_PROJECT && !strcmp(c.hooks.h[1]->matcher, "Write"));
    CHECK(c.hooks.h[1]->timeout_seconds == 7);
    CHECK(c.hooks.h[2]->event == HOOK_STOP && c.hooks.h[2]->source == HOOK_SRC_LOCAL);
    CHECK(c.hooks.h[3]->source == HOOK_SRC_EXPLICIT);

    unsetenv("FDX_SETTINGS"); unsetenv("FDX_PROVIDER");
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj", PROJECT_TRUSTED);
    CHECK(strcmp(c.default_model, "local-model") == 0);     /* local wins */
    CHECK(strcmp(c.provider_base_url, "http://local") == 0);
    CHECK(strcmp(c.provider, "anthropic") == 0);            /* env block re-applied */
    CHECK(c.hooks.n == 3);                            /* no explicit file */
    /* reloading the same files replaces, never duplicates, their hooks */
    config_load_settings(&c, "/tmp/fdx_test_proj", PROJECT_TRUSTED);
    CHECK(c.hooks.n == 3);
    unsetenv("FDX_PROVIDER");

    setenv("FDX_MODEL", "shell-model", 1);                   /* env wins */
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj", PROJECT_TRUSTED);
    CHECK(strcmp(c.default_model, "shell-model") == 0);
    unsetenv("FDX_MODEL");

    /* ---- free-form provider: dialect, key env and custom definitions ---- */
    unsetenv("FDX_PROVIDER");
    unsetenv("FDX_DIALECT"); unsetenv("FDX_API_KEY_ENV"); unsetenv("FDX_BASE_URL");
    {
        FILE *sf = fopen("/tmp/fdx_test_home/.config/fdx/settings.json", "w");
        fprintf(sf, "{\"provider\":\"gw\",\"model\":\"gpt-6-luna\","
                    "\"providers\":{\"gw\":{\"baseUrl\":\"https://gw.example/v1\","
                    "\"dialect\":\"anthropic\",\"apiKeyEnv\":\"GW_ENV\","
                    "\"models\":[\"gpt-6-luna\",\"gpt-6-luna\",\"gpt-7\"]},"
                    "\"second\":{\"baseUrl\":\"https://second.example\","
                    "\"models\":[\"s-1\"]}}}");
        fclose(sf);
        sf = fopen("/tmp/fdx_test_proj/.fdx/settings.json", "w");
        fprintf(sf, "{}"); fclose(sf);
        sf = fopen("/tmp/fdx_test_proj/.fdx/settings.local.json", "w");
        fprintf(sf, "{}"); fclose(sf);
        sf = fopen("/tmp/fdx_test_settings.json", "w");
        fprintf(sf, "{}"); fclose(sf);
    }
    unsetenv("FDX_SETTINGS");
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj", PROJECT_TRUSTED);
    CHECK(strcmp(c.provider, "gw") == 0);
    CHECK(strcmp(c.provider_base_url, "https://gw.example/v1") == 0);
    CHECK(strcmp(c.dialect, "anthropic") == 0);
    CHECK(!c.api_key_env[0] && provider_key_env(&c, "GW_ENV"));      /* the variable stays with its provider */
    const ProviderDef *cp = provider_def(&c, " GW ");
    CHECK(cp && strcmp(cp->id, "gw") == 0);
    CHECK(cp && cp->models && !strcmp(cp->models->items[0]->str, "gpt-6-luna"));
    CHECK(provider_def(&c, "second") != NULL);
    CHECK(provider_def(&c, "bad/id") == NULL);

    /* environment keeps precedence over the custom definition */
    setenv("FDX_DIALECT", "openai", 1);
    setenv("FDX_API_KEY_ENV", "ENV_KEY", 1);
    setenv("FDX_BASE_URL", "http://env-base", 1);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj", PROJECT_TRUSTED);
    CHECK(strcmp(c.dialect, "openai") == 0);
    CHECK(strcmp(c.api_key_env, "ENV_KEY") == 0);
    CHECK(strcmp(c.provider_base_url, "http://env-base") == 0);
    unsetenv("FDX_DIALECT"); unsetenv("FDX_API_KEY_ENV"); unsetenv("FDX_BASE_URL");
    system("rm -rf /tmp/fdx_test_home /tmp/fdx_test_proj /tmp/fdx_test_settings.json");

    /* ---- safe settings map: merge, cap, corrupt entries ---- */
    const char *mpath = "/tmp/fdx_test_settings_map.json";
    FILE *mf = fopen(mpath, "w");
    fprintf(mf, "{\"keep\":{\"x\":1},\"agentNotes\":{\"old\":\"first\"}}");
    fclose(mf);
    SettingsKV kv[3] = { { "old", "updated" }, { "new-a", "a" }, { "new-b", "b" } };
    char merr[160] = "";
    CHECK(config_settings_object_update(mpath, "agentNotes", kv, 3, 2, merr, sizeof merr) == 0);
    char *map_raw = NULL; size_t map_rlen = 0;
    CHECK(fs_read_file(mpath, &map_raw, &map_rlen) == 0);
    JVal *doc = map_raw ? j_parse(map_raw, map_rlen) : NULL;
    CHECK(doc != NULL);
    if (doc) {
        CHECK(j_obj_get(doc, "keep") != NULL);          /* unrelated key kept */
        JVal *notes = j_obj_get(doc, "agentNotes");
        CHECK(notes && notes->t == J_OBJ && notes->n == 2);   /* capped */
        CHECK(j_obj_get(notes, "old") == NULL);         /* oldest pruned */
        CHECK(j_obj_get(notes, "new-a") && j_obj_get(notes, "new-b"));
        j_free(doc);
    }
    free(map_raw);
    SettingsKV rd[4]; size_t rn = 0;
    CHECK(config_settings_object_read(mpath, "agentNotes", rd, 4, &rn) == 0 && rn == 2);
    CHECK(config_settings_object_read(mpath, "missing", rd, 4, &rn) == 0 && rn == 0);

    mf = fopen(mpath, "w");
    fprintf(mf, "{\"keep\":1,\"agentNotes\":[1,2]}");
    fclose(mf);
    SettingsKV kv_one = { "x", "y" };
    CHECK(config_settings_object_update(mpath, "agentNotes", &kv_one, 1, 32,
                                        merr, sizeof merr) == -1);
    map_raw = NULL; map_rlen = 0;
    CHECK(fs_read_file(mpath, &map_raw, &map_rlen) == 0);
    CHECK(map_raw && strstr(map_raw, "\"agentNotes\":[1,2]") != NULL);   /* not clobbered */
    CHECK(config_settings_object_read(mpath, "agentNotes", rd, 4, &rn) == -1);
    free(map_raw);

    mf = fopen(mpath, "w");
    fprintf(mf, "{not json");
    fclose(mf);
    CHECK(config_settings_object_update(mpath, "agentNotes", &kv_one, 1, 32,
                                        merr, sizeof merr) == -1);
    unlink(mpath);

    /* ---- /config settings rows: adjust, validate and persist ---- */
    config_defaults(&c);
    CHECK(config_setting_count() >= 9);
    CHECK(strcmp(config_setting_key(0), "animation") == 0);
    char shown[64];
    config_setting_value(&c, 0, shown, sizeof shown);
    CHECK(strcmp(shown, "on") == 0);
    int was_animation = c.animation;
    CHECK(config_setting_adjust(&c, 0, 1) == 1);
    CHECK(c.animation != was_animation);
    CHECK(config_setting_adjust(&c, 0, -1) == 1);
    CHECK(c.animation == was_animation);

    int mode_row = config_setting_find("permission_mode");
    CHECK(mode_row >= 0);
    CHECK(config_perm_mode_count() >= 4);
    CHECK(config_setting_set(&c, mode_row, "plan") == 1);
    CHECK(strcmp(c.perm_default_mode, "plan") == 0);
    CHECK(config_setting_set(&c, mode_row, "not-a-mode") == 0);
    CHECK(config_setting_find("nope") == -1);
    int notif = config_setting_find("notifications");
    char way[96];
    config_setting_value(&c, notif, way, sizeof way);
    CHECK(!strcmp(way, "auto") && config_setting_set(&c, notif, "bell") == 0);
    CHECK(config_setting_adjust(&c, notif, 1) == 1 && config_setting_adjust(&c, notif, 1) == 1);
    CHECK(config_setting_diff(&c, notif, "auto", way, sizeof way) == 1 && strstr(way, "auto") && strstr(way, "iterm2"));
    CHECK(config_setting_set(&c, notif, "auto") == 1);

    char err[192];
    CHECK(config_setting_validate(mode_row, "not-a-mode", err, sizeof err) == -1);
    CHECK(strstr(err, "permission_mode must be one of") != NULL);
    CHECK(config_setting_validate(0, "maybe", err, sizeof err) == -1);
    CHECK(strstr(err, "on or off") != NULL);
    CHECK(config_setting_validate(0, "off", err, sizeof err) == 0);

    int rows[FDX_SETTING_ROWS];
    CHECK(config_setting_filter(&c, "", rows, FDX_SETTING_ROWS) == config_setting_count());
    CHECK(config_setting_filter(&c, "animation", rows, 16) == 1 && rows[0] == 0);
    CHECK(config_setting_filter(&c, "permission", rows, 16) >= 1);
    CHECK(config_setting_filter(&c, "no-such-setting", rows, 16) == 0);

    char one[160];
    c.animation = 0;
    CHECK(config_setting_diff(&c, 0, "on", one, sizeof one) == 1);
    CHECK(strstr(one, "Animation on→off") != NULL);
    c.animation = 1;
    CHECK(config_setting_diff(&c, 0, "on", one, sizeof one) == 0);
    snprintf(c.perm_default_mode, sizeof c.perm_default_mode, "auto");
    CHECK(config_setting_diff(&c, mode_row, "manual", one, sizeof one) == 1);
    CHECK(strstr(one, "manual→auto") != NULL);

    /* per-key and reset-all restore defaults and clear the scope marker */
    c.animation = 0;
    snprintf(c.perm_default_mode, sizeof c.perm_default_mode, "auto");
    CHECK(config_setting_reset(&c, 0) == 1);
    CHECK(c.animation == 1);
    CHECK(strcmp(config_setting_scope_label(&c, 0), "default") == 0);
    CHECK(config_setting_reset_all(&c) >= 9);
    CHECK(strcmp(c.perm_default_mode, "manual") == 0);

    system("mkdir -p /tmp/fdx_test_ui_home/.config/fdx");
    FILE *uf = fopen("/tmp/fdx_test_ui_home/.config/fdx/settings.json", "w");
    CHECK(uf != NULL);
    fputs("{\"keep\":1,\"unknown\":{\"nested\":true},\"permissions\":{\"defaultMode\":\"manual\",\"keepRule\":\"x\"}}", uf);
    fclose(uf);
    setenv("HOME", "/tmp/fdx_test_ui_home", 1);
    c.animation = 0;
    snprintf(c.perm_default_mode, sizeof c.perm_default_mode, "auto");
    CHECK(config_setting_save(&c, 0, "/tmp/fdx_test_ui_home/.config/fdx/settings.json") == 0);
    CHECK(config_setting_save(&c, mode_row, "/tmp/fdx_test_ui_home/.config/fdx/settings.json") == 0);
    config_defaults(&c);
    config_load_settings(&c, "", PROJECT_TRUSTED);
    CHECK(c.animation == 0);
    CHECK(strcmp(c.perm_default_mode, "auto") == 0);
    CHECK(strcmp(config_setting_scope_label(&c, 0), "user") == 0);

    /* unknown keys survive the atomic rewrite */
    FILE *rf = fopen("/tmp/fdx_test_ui_home/.config/fdx/settings.json", "r");
    CHECK(rf != NULL);
    char raw[2048] = "";
    size_t got = fread(raw, 1, sizeof raw - 1, rf);
    raw[got] = 0;
    fclose(rf);
    CHECK(strstr(raw, "\"keep\"") != NULL);
    CHECK(strstr(raw, "\"nested\"") != NULL);
    CHECK(strstr(raw, "\"keepRule\"") != NULL);

    /* project scope overrides user, and an explicit settings file is env scope */
    system("mkdir -p /tmp/fdx_test_ui_proj/.fdx");
    FILE *pf = fopen("/tmp/fdx_test_ui_proj/.fdx/settings.json", "w");
    CHECK(pf != NULL);
    fputs("{\"animation\":true}", pf);
    fclose(pf);
    config_load_settings(&c, "/tmp/fdx_test_ui_proj", PROJECT_TRUSTED);
    CHECK(c.animation == 1);
    CHECK(strcmp(config_setting_scope_label(&c, 0), "project") == 0);

    FILE *ef = fopen("/tmp/fdx_test_ui_env.json", "w");
    CHECK(ef != NULL);
    fputs("{\"animation\":false}", ef);
    fclose(ef);
    setenv("FDX_SETTINGS", "/tmp/fdx_test_ui_env.json", 1);
    config_load_settings(&c, "/tmp/fdx_test_ui_proj", PROJECT_TRUSTED);
    CHECK(c.animation == 0);
    CHECK(strcmp(config_setting_scope_label(&c, 0), "env-managed") == 0);
    unsetenv("FDX_SETTINGS");
    system("rm -rf /tmp/fdx_test_ui_home /tmp/fdx_test_ui_proj /tmp/fdx_test_ui_env.json");

    /* ---- /config import / export ---- */
    config_defaults(&c);
    c.animation = 0;
    c.setting_source[0] = CONFIG_SCOPE_ENV;
    snprintf(c.perm_default_mode, sizeof c.perm_default_mode, "plan");
    char exported[4096];
    CHECK(config_settings_export_json(&c, exported, sizeof exported) == 0);
    CHECK(strstr(exported, "\"animation\":\"<redacted: env-managed>\"") != NULL);
    CHECK(strstr(exported, "\"permission_mode\":\"plan\"") != NULL);
    CHECK(strstr(exported, "\"omitted\"") != NULL && strstr(exported, "api_key_env") != NULL);

    const char *import_doc = "{\"settings\":{\"animation\":false,\"permission_mode\":\"plan\"}}";
    char preview[512], ierr[192];
    config_defaults(&c);
    int changes = config_settings_preview_json(&c, import_doc, "replace", preview, sizeof preview, ierr, sizeof ierr);
    CHECK(changes == 2);
    CHECK(strstr(preview, "animation: on → off") != NULL);
    CHECK(strstr(preview, "permission_mode: manual → plan") != NULL);
    c.setting_source[0] = CONFIG_SCOPE_USER;
    changes = config_settings_preview_json(&c, import_doc, "keep", preview, sizeof preview, ierr, sizeof ierr);
    CHECK(changes == 1);
    CHECK(strstr(preview, "animation: off (kept on") != NULL);

    CHECK(config_settings_preview_json(&c, "{broken", "replace", preview, sizeof preview, ierr, sizeof ierr) == -1);
    CHECK(strstr(ierr, "object") != NULL);
    CHECK(config_settings_preview_json(&c, "{\"settings\":{\"nope\":true}}", "replace", preview, sizeof preview, ierr, sizeof ierr) == -1);
    CHECK(strstr(ierr, "unknown setting") != NULL);
    CHECK(config_settings_preview_json(&c, "{\"settings\":{\"permission_mode\":\"bad\"}}", "replace", preview, sizeof preview, ierr, sizeof ierr) == -1);
    CHECK(strstr(ierr, "permission_mode must be one of") != NULL);

    FILE *ifile = fopen("/tmp/fdx_test_import.json", "w");
    CHECK(ifile != NULL);
    fputs("{\"unknown\":{\"nested\":1},\"permissions\":{\"keep\":\"x\"}}", ifile);
    fclose(ifile);
    config_defaults(&c);
    int applied = config_settings_import_save(&c, import_doc, "replace", "/tmp/fdx_test_import.json",
                                              preview, sizeof preview, ierr, sizeof ierr);
    CHECK(applied == 2);
    CHECK(c.animation == 0 && strcmp(c.perm_default_mode, "plan") == 0);
    CHECK(strcmp(config_setting_scope_label(&c, 0), "user") == 0);
    FILE *irf = fopen("/tmp/fdx_test_import.json", "r");
    CHECK(irf != NULL);
    char iraw[2048] = "";
    size_t igot = fread(iraw, 1, sizeof iraw - 1, irf);
    iraw[igot] = 0;
    fclose(irf);
    CHECK(strstr(iraw, "\"nested\"") != NULL && strstr(iraw, "\"keep\"") != NULL);

    char before_rollback[64];
    config_setting_value(&c, 0, before_rollback, sizeof before_rollback);
    CHECK(config_settings_import_save(&c, "{\"settings\":{\"animation\":true}}", "replace",
                                      "/proc/fdx-no-write/settings.json", preview, sizeof preview,
                                      ierr, sizeof ierr) == -1);
    char after_rollback[64];
    config_setting_value(&c, 0, after_rollback, sizeof after_rollback);
    CHECK(strcmp(before_rollback, after_rollback) == 0);
    system("rm -f /tmp/fdx_test_import.json");

    /* ---- named config profiles ---- */
    const char *profiles = "/tmp/fdx_test_profiles.json";
    const char *profile_settings = "/tmp/fdx_test_profile_settings.json";
    system("rm -f /tmp/fdx_test_profiles.json /tmp/fdx_test_profile_settings.json");
    config_defaults(&c);
    c.animation = 0;
    snprintf(c.perm_default_mode, sizeof c.perm_default_mode, "plan");
    char perr[192] = "";
    CHECK(config_profile_save(&c, profiles, "focus", perr, sizeof perr) == 0);
    char pnames[FDX_PROFILE_MAX][FDX_PROFILE_NAME_MAX], pactive[FDX_PROFILE_NAME_MAX];
    CHECK(config_profile_list(profiles, pnames, FDX_PROFILE_MAX, pactive, sizeof pactive, perr, sizeof perr) == 1);
    CHECK(strcmp(pnames[0], "focus") == 0 && strcmp(pactive, "focus") == 0);

    Config d;
    config_defaults(&d);
    char ppreview[512];
    int pchanges = config_profile_preview(&d, profiles, "focus", ppreview, sizeof ppreview, perr, sizeof perr);
    CHECK(pchanges >= 2);
    CHECK(strstr(ppreview, "animation: on → off") != NULL);
    CHECK(d.animation == 1);                 /* preview does not mutate */

    pchanges = config_profile_apply(&d, profiles, "focus", profile_settings,
                                    ppreview, sizeof ppreview, perr, sizeof perr);
    CHECK(pchanges >= 2);
    CHECK(d.animation == 0 && strcmp(d.perm_default_mode, "plan") == 0);
    CHECK(strstr(ppreview, "animation: on → off") != NULL);

    CHECK(config_profile_rename(profiles, "focus", "deep", perr, sizeof perr) == 0);
    CHECK(config_profile_list(profiles, pnames, FDX_PROFILE_MAX, pactive, sizeof pactive, perr, sizeof perr) == 1);
    CHECK(strcmp(pnames[0], "deep") == 0 && strcmp(pactive, "deep") == 0);
    CHECK(config_profile_rename(profiles, "deep", "deep", perr, sizeof perr) == 0);
    CHECK(config_profile_rename(profiles, "missing", "other", perr, sizeof perr) == -1);

    CHECK(config_profile_delete(profiles, "deep", perr, sizeof perr) == 0);
    CHECK(config_profile_list(profiles, pnames, FDX_PROFILE_MAX, pactive, sizeof pactive, perr, sizeof perr) == 0);
    CHECK(strcmp(pactive, "") == 0);

    FILE *prof_file = fopen(profiles, "w");
    CHECK(prof_file != NULL);
    fputs("{broken", prof_file);
    fclose(prof_file);
    CHECK(config_profile_list(profiles, pnames, FDX_PROFILE_MAX, pactive, sizeof pactive, perr, sizeof perr) == -1);
    CHECK(strstr(perr, "not a JSON object") != NULL);

    prof_file = fopen(profiles, "w");
    CHECK(prof_file != NULL);
    fputs("{\"version\":1,\"profiles\":{\"bad\":{\"permission_mode\":\"nope\"}}}", prof_file);
    fclose(prof_file);
    CHECK(config_profile_list(profiles, pnames, FDX_PROFILE_MAX, pactive, sizeof pactive, perr, sizeof perr) == -1);
    CHECK(strstr(perr, "permission_mode must be one of") != NULL);

    config_defaults(&c);
    c.animation = 0;
    CHECK(config_profile_save(&c, profiles, "focus", perr, sizeof perr) == 0);
    config_defaults(&d);
    char before_profile[64];
    config_setting_value(&d, 0, before_profile, sizeof before_profile);
    CHECK(config_profile_apply(&d, profiles, "focus", "/proc/fdx-no-write/settings.json",
                               ppreview, sizeof ppreview, perr, sizeof perr) == -1);
    char after_profile[64];
    config_setting_value(&d, 0, after_profile, sizeof after_profile);
    CHECK(strcmp(before_profile, after_profile) == 0);
    CHECK(config_profile_apply(&d, profiles, "missing", profile_settings,
                               ppreview, sizeof ppreview, perr, sizeof perr) == -1);
    system("rm -f /tmp/fdx_test_profiles.json /tmp/fdx_test_profile_settings.json");

    /* ---- theme choice persists atomically and keeps unknown keys ---- */
    system("mkdir -p /tmp/fdx_theme_home/.config/fdx");
    FILE *tf = fopen("/tmp/fdx_theme_home/.config/fdx/settings.json", "w");
    CHECK(tf != NULL);
    fputs("{\"unknown\":{\"nested\":1},\"keep\":\"x\","
          "\"themes\":{\"ocean\":{\"accent\":\"red\",\"mention\":\"blue\"},"
          "\"bad\":{\"accent\":\"teapot\"}},"
          "\"themeFavorites\":[\"ocean\",\"ocean\",\"\",2,\"dark\",\"a\",\"b\",\"c\",\"d\",\"e\"],"
          "\"themeRecent\":[\"dark\",\"nope\"],"
          "\"workspaceThemes\":{\"ws-1\":\"light\",\"\":\"ignored\",\"ws-2\":\"ocean\"},"
          "\"boardThemes\":{\"b-1\":\"dark\",\"b-2\":2}}", tf);
    fclose(tf);
    setenv("HOME", "/tmp/fdx_theme_home", 1);
    CHECK(config_theme_save("/tmp/fdx_theme_home/.config/fdx/settings.json", "light") == 0);
    config_defaults(&c);
    config_load_settings(&c, "", PROJECT_TRUSTED);
    CHECK(strcmp(c.theme, "light") == 0);
    CHECK(c.ncustom_themes == 1);
    CHECK(strcmp(c.custom_themes[0].name, "ocean") == 0);
    CHECK(c.custom_themes[0].slot[2] == FG_RED);     /* accent */
    CHECK(c.custom_themes[0].slot[8] == FG_BLUE);    /* mention */
    CHECK(c.custom_themes[0].slot[0] == FG_DEFAULT); /* defaulted text */
    CHECK(c.ntheme_favorites == 7);                  /* dup/empty/non-string dropped, capped */
    CHECK(strcmp(c.theme_favorites[0], "ocean") == 0 && strcmp(c.theme_favorites[1], "dark") == 0);
    CHECK(c.ntheme_recent == 2 && strcmp(c.theme_recent[0], "dark") == 0);
    CHECK(c.nworkspace_themes == 2 && strcmp(c.workspace_themes[0].id, "ws-1") == 0);
    CHECK(c.nboard_themes == 1 && strcmp(c.board_themes[0].id, "b-1") == 0);
    char scope_name[96];
    CHECK(strcmp(config_theme_resolve(&c, "ws-2", "b-1", scope_name, sizeof scope_name), "dark") == 0);
    CHECK(strcmp(scope_name, "board b-1") == 0);
    CHECK(strcmp(config_theme_resolve(&c, "ws-2", "", scope_name, sizeof scope_name), "ocean") == 0);
    CHECK(strcmp(scope_name, "workspace ws-2") == 0);
    CHECK(strcmp(config_theme_resolve(&c, "", "", scope_name, sizeof scope_name), "light") == 0);
    CHECK(strcmp(config_theme_resolve(&c, "unknown", "unknown", scope_name, sizeof scope_name), "light") == 0);
    CHECK(config_theme_scope_save("/tmp/fdx_theme_home/.config/fdx/settings.json",
                                  "workspace", "ws-3", "magenta") == 0);
    CHECK(config_theme_scope_save("/tmp/fdx_theme_home/.config/fdx/settings.json",
                                  "workspace", "ws-1", NULL) == 0);
    config_defaults(&c);
    config_load_settings(&c, "", PROJECT_TRUSTED);
    CHECK(c.nworkspace_themes == 2);
    CHECK(strcmp(config_theme_resolve(&c, "ws-1", "", scope_name, sizeof scope_name), "light") == 0);
    CHECK(strcmp(config_theme_resolve(&c, "ws-3", "", scope_name, sizeof scope_name), "magenta") == 0);

    const char *fav_marks[] = { "ocean", "dark" };
    const char *rec_marks[] = { "dark", "ocean" };
    CHECK(config_theme_marks_save("/tmp/fdx_theme_home/.config/fdx/settings.json",
                                  fav_marks, 2, rec_marks, 2) == 0);
    config_defaults(&c);
    config_load_settings(&c, "", PROJECT_TRUSTED);
    CHECK(c.ntheme_favorites == 2 && c.ntheme_recent == 2);
    CHECK(strcmp(c.theme_favorites[0], "ocean") == 0 && strcmp(c.theme_recent[0], "dark") == 0);

    int sunset[FDX_THEME_SLOT_COUNT] = { 0, 1, 4, 3, 4, 5, 5, 6, 7 };
    CHECK(config_custom_theme_save("/tmp/fdx_theme_home/.config/fdx/settings.json", "sunset", sunset) == 0);
    config_defaults(&c);
    config_load_settings(&c, "", PROJECT_TRUSTED);
    CHECK(c.ncustom_themes == 2);
    CHECK(config_custom_theme_rename("/tmp/fdx_theme_home/.config/fdx/settings.json", "sunset", "dusk") == 0);
    CHECK(config_custom_theme_rename("/tmp/fdx_theme_home/.config/fdx/settings.json", "ocean", "dusk") == -1);
    config_defaults(&c);
    config_load_settings(&c, "", PROJECT_TRUSTED);
    int dusk = -1;
    for (int i = 0; i < c.ncustom_themes; i++) if (!strcmp(c.custom_themes[i].name, "dusk")) dusk = i;
    CHECK(dusk >= 0 && c.custom_themes[dusk].slot[2] == FG_RED);
    CHECK(config_custom_theme_delete("/tmp/fdx_theme_home/.config/fdx/settings.json", "dusk") == 0);
    config_defaults(&c);
    config_load_settings(&c, "", PROJECT_TRUSTED);
    CHECK(c.ncustom_themes == 1 && !strcmp(c.custom_themes[0].name, "ocean"));

    tf = fopen("/tmp/fdx_theme_home/.config/fdx/settings.json", "r");
    CHECK(tf != NULL);
    char traw[1024] = "";
    size_t tgot = fread(traw, 1, sizeof traw - 1, tf);
    traw[tgot] = 0;
    fclose(tf);
    CHECK(strstr(traw, "\"theme\":\"light\"") != NULL);
    CHECK(strstr(traw, "\"nested\"") != NULL && strstr(traw, "\"keep\"") != NULL);
    CHECK(strstr(traw, "\"themes\"") != NULL && strstr(traw, "\"ocean\"") != NULL);
    CHECK(strstr(traw, "\"themeFavorites\"") != NULL && strstr(traw, "\"themeRecent\"") != NULL);
    CHECK(strstr(traw, "\"workspaceThemes\"") != NULL && strstr(traw, "\"boardThemes\"") != NULL);
    system("rm -rf /tmp/fdx_theme_home");

    /* ---- theme import / export ---- */
    Config tc;
    config_defaults(&tc);
    tc.ncustom_themes = 1;
    snprintf(tc.custom_themes[0].name, sizeof tc.custom_themes[0].name, "ocean");
    for (int i = 0; i < FDX_THEME_SLOT_COUNT; i++) tc.custom_themes[0].slot[i] = i == 2 ? FG_CYAN : 0;
    char tjson[4096], snippet[2048], tpreview[512], terr[192];
    CHECK(config_themes_export_json(&tc, tjson, sizeof tjson) == 0);
    CHECK(strstr(tjson, "fdx.themes/v1") && strstr(tjson, "\"ocean\""));
    CHECK(config_theme_snippet_export(&tc, "ocean", snippet, sizeof snippet) == 0);
    CHECK(strstr(snippet, "fdx.theme/v1") && strstr(snippet, "\"name\":\"ocean\"") && strstr(snippet, "\"accent\":\"cyan\""));
    CHECK(config_theme_snippet_export(&tc, "missing", snippet, sizeof snippet) == -1);

    const char *theme_import = "{\"themes\":{\"ocean\":{\"accent\":\"red\"},\"sunset\":{\"accent\":\"yellow\"}}}";
    CHECK(config_themes_preview_json(&tc, theme_import, "rename", tpreview, sizeof tpreview, terr, sizeof terr) == 2);
    CHECK(strstr(tpreview, "ocean: rename -> ocean-imported") && strstr(tpreview, "sunset: create"));
    CHECK(config_themes_preview_json(&tc, theme_import, "replace", tpreview, sizeof tpreview, terr, sizeof terr) == 2);
    CHECK(strstr(tpreview, "ocean: replace"));
    CHECK(config_themes_preview_json(&tc, theme_import, "skip", tpreview, sizeof tpreview, terr, sizeof terr) == 1);
    CHECK(config_themes_preview_json(&tc, "{\"themes\":{\"bad\":{\"accent\":\"teapot\"}}}", "rename",
                                     tpreview, sizeof tpreview, terr, sizeof terr) == -1);
    CHECK(strstr(terr, "invalid color") != NULL);
    CHECK(config_themes_preview_json(&tc, "{\"themes\":{\"bad\":{\"nope\":\"red\"}}}", "rename",
                                     tpreview, sizeof tpreview, terr, sizeof terr) == -1);
    CHECK(strstr(terr, "unknown theme role") != NULL);

    FILE *iof = fopen("/tmp/fdx_theme_io.json", "w");
    CHECK(iof != NULL);
    fputs("{\"unknown\":{\"nested\":1},\"themes\":{\"ocean\":{\"accent\":\"blue\"}}}", iof);
    fclose(iof);
    CHECK(config_themes_import_apply("/tmp/fdx_theme_io.json", theme_import, "rename",
                                     tpreview, sizeof tpreview, terr, sizeof terr) == 2);
    iof = fopen("/tmp/fdx_theme_io.json", "r");
    CHECK(iof != NULL);
    char ioraw[2048] = "";
    size_t iogot = fread(ioraw, 1, sizeof ioraw - 1, iof);
    ioraw[iogot] = 0;
    fclose(iof);
    CHECK(strstr(ioraw, "\"nested\"") != NULL);
    CHECK(strstr(ioraw, "\"ocean\"") != NULL && strstr(ioraw, "\"ocean-imported\"") != NULL);
    CHECK(strstr(ioraw, "\"sunset\"") != NULL);
    system("rm -f /tmp/fdx_theme_io.json");

    /* ---- theme scope precedence: user < project < project local ---- */
    system("rm -rf /tmp/fdx_scope_home /tmp/fdx_scope_proj");
    system("mkdir -p /tmp/fdx_scope_home/.config/fdx /tmp/fdx_scope_proj/.fdx");
    setenv("HOME", "/tmp/fdx_scope_home", 1);
    FILE *sf = fopen("/tmp/fdx_scope_home/.config/fdx/settings.json", "w");
    CHECK(sf != NULL); fputs("{\"theme\":\"light\",\"unknown_user\":1}", sf); fclose(sf);
    sf = fopen("/tmp/fdx_scope_proj/.fdx/settings.json", "w");
    CHECK(sf != NULL); fputs("{\"theme\":\"dark\",\"unknown_project\":2}", sf); fclose(sf);
    sf = fopen("/tmp/fdx_scope_proj/.fdx/settings.local.json", "w");
    CHECK(sf != NULL); fputs("{\"theme\":\"ocean\",\"unknown_local\":3}", sf); fclose(sf);

    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_scope_proj", PROJECT_TRUSTED);
    CHECK(strcmp(c.theme, "ocean") == 0);
    CHECK(c.theme_source == PERM_SRC_LOCAL);
    CHECK(strcmp(config_theme_scope_label(&c), "project (local)") == 0);
    CHECK(config_theme_clear("/tmp/fdx_scope_proj/.fdx/settings.local.json") == 0);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_scope_proj", PROJECT_TRUSTED);
    CHECK(strcmp(c.theme, "dark") == 0 && c.theme_source == PERM_SRC_PROJECT);
    sf = fopen("/tmp/fdx_scope_proj/.fdx/settings.local.json", "r");
    CHECK(sf != NULL);
    char scope_raw[512] = "";
    size_t scope_got = fread(scope_raw, 1, sizeof scope_raw - 1, sf);
    scope_raw[scope_got] = 0;
    fclose(sf);
    CHECK(strstr(scope_raw, "\"unknown_local\"") != NULL && strstr(scope_raw, "\"theme\"") == NULL);

    CHECK(config_theme_clear("/tmp/fdx_scope_proj/.fdx/settings.json") == 0);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_scope_proj", PROJECT_TRUSTED);
    CHECK(strcmp(c.theme, "light") == 0 && c.theme_source == PERM_SRC_USER);
    CHECK(strcmp(config_theme_scope_label(&c), "user") == 0);
    system("rm -rf /tmp/fdx_scope_home /tmp/fdx_scope_proj");

    /* keybindings table: known actions with parseable specs are kept */
    {
        char oldhome[1024];
        snprintf(oldhome, sizeof oldhome, "%s", getenv("HOME") ? getenv("HOME") : "");
        system("rm -rf /tmp/fdx_kb_home; mkdir -p /tmp/fdx_kb_home/.config/fdx");
        FILE *kf = fopen("/tmp/fdx_kb_home/.config/fdx/settings.json", "w");
        CHECK(kf != NULL);
        if (kf) {
            fprintf(kf, "{\"keybindings\":{\"hub\":\"ctrl+g\",\"model\":\"alt+p\","
                        "\"bogus\":\"ctrl+x\",\"search\":\"not a key\"}}");
            fclose(kf);
        }
        setenv("HOME", "/tmp/fdx_kb_home", 1);
        config_defaults(&c);
        config_load_settings(&c, NULL, PROJECT_TRUSTED);
        CHECK(c.nkeybindings == 2);
        CHECK(c.nkeybindings == 2 && !strcmp(c.keybindings[0].action, "hub") &&
              c.keybindings[0].code == CTRL_KEY('g'));
        CHECK(c.nkeybindings == 2 && !strcmp(c.keybindings[1].action, "model") &&
              c.keybindings[1].code == K_ALT && c.keybindings[1].cp == 'p');
        setenv("HOME", oldhome, 1);
        system("rm -rf /tmp/fdx_kb_home");
    }
    /* theme files: user dir loads, project dir overrides, bad files skip */
    {
        char oldhome[1024];
        snprintf(oldhome, sizeof oldhome, "%s", getenv("HOME") ? getenv("HOME") : "");
        system("rm -rf /tmp/fdx_theme_home /tmp/fdx_theme_proj;"
               "mkdir -p /tmp/fdx_theme_home/.config/fdx/themes /tmp/fdx_theme_proj/.fdx/themes");
        FILE *tf = fopen("/tmp/fdx_theme_home/.config/fdx/themes/one.json", "w");
        CHECK(tf != NULL);
        if (tf) { fprintf(tf, "{\"format\":\"fdx.theme/v1\",\"name\":\"from-file\",\"roles\":{\"text\":\"red\",\"accent\":\"green\"}}"); fclose(tf); }
        tf = fopen("/tmp/fdx_theme_home/.config/fdx/themes/bad.json", "w");
        if (tf) { fprintf(tf, "{ not json"); fclose(tf); }
        tf = fopen("/tmp/fdx_theme_proj/.fdx/themes/two.json", "w");
        CHECK(tf != NULL);
        if (tf) {
            fprintf(tf, "{\"format\":\"fdx.themes/v1\",\"themes\":{"
                        "\"from-file\":{\"text\":\"cyan\"},"
                        "\"second\":{\"accent\":\"magenta\"}}}");
            fclose(tf);
        }
        setenv("HOME", "/tmp/fdx_theme_home", 1);
        config_defaults(&c);
        config_load_settings(&c, "/tmp/fdx_theme_proj", PROJECT_TRUSTED);
        int first = -1, second = -1;
        for (int i = 0; i < c.ncustom_themes; i++) {
            if (!strcmp(c.custom_themes[i].name, "from-file")) first = i;
            if (!strcmp(c.custom_themes[i].name, "second")) second = i;
        }
        CHECK(first >= 0 && second >= 0);
        CHECK(first >= 0 && c.custom_themes[first].slot[0] == 2);   /* project wins: cyan */
        CHECK(second >= 0 && c.custom_themes[second].slot[2] == 7); /* accent: magenta */
        char terr[160] = "";
        CHECK(config_themes_load_dir(&c, "/tmp/fdx_theme_missing", terr, sizeof terr) == 0);
        setenv("HOME", oldhome, 1);
        system("rm -rf /tmp/fdx_theme_home /tmp/fdx_theme_proj");
    }

    /* long lines and values: nothing is cut into another setting */
    {
        const char *file = "/tmp/fdx_test_config_long.toml";
        f = fopen(file, "w");
        fprintf(f, "[permissions]\n# %*s\n", 1021 + 28, "auto_approve_commands = true");
        fprintf(f, "[agent]\ndefault_model = \"kept\"\ndefault_model = \"m%0100d\"\n", 0);
        fprintf(f, "provider = \"p%0300d\"\n", 0);
        fprintf(f, "base_url = \"http://example.com/%0400d\"\n", 0);
        fprintf(f, "[web]\nsearch_deny_domains = \"one.example,%0480d.example,evil.example.com,cut.example\"\n", 0);
        fclose(f);
        CHECK(config_load(&c, file) == 0);
        CHECK(!c.auto_approve_commands);
        CHECK(!strcmp(c.default_model, "kept"));
        CHECK(!c.provider_base_url[0]);
        CHECK(!c.provider_set);            /* refused, so not chosen */
        CHECK(!strncmp(c.web_search_deny, "one.example,", 12));
        CHECK(!strcmp(c.web_search_deny + strlen(c.web_search_deny) - 8, ".example"));
        unlink(file);
    }

    /* theme colors far outside the range (`make asan` stops on a bad cast) */
    {
        mkdir("/tmp/fdx_test_cfg_range", 0755);
        mkdir("/tmp/fdx_test_cfg_range/.fdx", 0755);
        f = fopen("/tmp/fdx_test_cfg_range/.fdx/settings.json", "w");
        fprintf(f, "{\"themes\":{\"far-out\":{\"text\":1e300}}}");
        fclose(f);
        config_defaults(&c);
        config_load_settings(&c, "/tmp/fdx_test_cfg_range", PROJECT_TRUSTED);
        for (int i = 0; i < c.ncustom_themes; i++)
            CHECK(strcmp(c.custom_themes[i].name, "far-out"));
        unlink("/tmp/fdx_test_cfg_range/.fdx/settings.json");
        rmdir("/tmp/fdx_test_cfg_range/.fdx");
        rmdir("/tmp/fdx_test_cfg_range");
    }

    /* the documented settings of the screen; a project has no say in two of them */
    {
        static const char SCREEN[] =
            "{\"askUserQuestionTimeout\":\"5m\",\"timeFormat\":\"%H.%M\",\"viewMode\":\"focus\",\"maxProseWidth\":90,"
            "\"plansDirectory\":\"docs/p\",\"vimInsertModeRemaps\":{\"jj\":\"<Esc>\",\"abc\":\"<Esc>\",\"jk\":\"x\"},"
            "\"respectGitignore\":false,\"showClearContextOnPlanAccept\":true}";
        static const char BAD[] =
            "{\"askUserQuestionTimeout\":\"3h\",\"timeFormat\":\"%H\\u001b[2J\",\"viewMode\":\"wide\",\"maxProseWidth\":5,"
            "\"plansDirectory\":\"../p\",\"vimInsertModeRemaps\":\"jj\",\"respectGitignore\":\"no\"}";
        system("rm -rf /tmp/fdx_test_cfg_screen; mkdir -p /tmp/fdx_test_cfg_screen/.fdx");
        for (int bad = 0; bad < 2; bad++) {
            f = fopen("/tmp/fdx_test_cfg_screen/.fdx/settings.json", "w");
            fputs(bad ? BAD : SCREEN, f);
            fclose(f);
            config_defaults(&c);
            config_load_settings(&c, "/tmp/fdx_test_cfg_screen", PROJECT_TRUSTED);
            CHECK(!c.question_wait[0] && !c.vim_remaps[0]);
            CHECK(!strcmp(c.time_format, bad ? "" : "%H.%M") && !strcmp(c.view_mode, bad ? "" : "focus"));
            CHECK(!strcmp(c.prose_width, bad ? "" : "90") && !strcmp(c.plans_dir, bad ? "" : "docs/p"));
            CHECK(c.respect_gitignore == bad && c.clear_on_plan == !bad);
        }
        mkdir("/tmp/fdx_test_cfg_screen/home", 0755);
        mkdir("/tmp/fdx_test_cfg_screen/home/.claude", 0755);
        char *was = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
        setenv("HOME", "/tmp/fdx_test_cfg_screen/home", 1);
        f = fopen("/tmp/fdx_test_cfg_screen/home/.claude/settings.json", "w");
        fputs(SCREEN, f);
        fclose(f);
        config_defaults(&c);
        config_load_settings(&c, NULL, PROJECT_TRUSTED);
        CHECK(!strcmp(c.question_wait, "5m") && !strcmp(c.vim_remaps, "jj"));
        if (was) setenv("HOME", was, 1);
        free(was);
        system("rm -rf /tmp/fdx_test_cfg_screen");
    }

    /* missing file keeps defaults */
    config_defaults(&c);
    CHECK(config_load(&c, "/tmp/definitely_missing_fdx.toml") == 0);
    CHECK(c.max_iterations == 50);

    if (fails == 0) { printf("test_config: OK\n"); return 0; }
    return 1;
}
