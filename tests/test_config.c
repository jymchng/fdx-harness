/* fdx - tests/test_config.c */
#include "../src/config.h"
#include "../src/ipc/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    /* defaults */
    Config c;
    config_defaults(&c);
    CHECK(c.max_iterations == 50);
    CHECK(c.max_concurrent_agents == 4);
    CHECK(c.auto_approve_reads == 1 && c.auto_approve_writes == 0);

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
        "allow = \"Bash(git status)\"\n");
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
    setenv("FDX_SETTINGS", "/tmp/fdx_test_settings.json", 1);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj");
    CHECK(strcmp(c.default_model, "flag-model") == 0);      /* highest file */
    CHECK(strcmp(c.provider, "anthropic") == 0);            /* env block */
    CHECK(strcmp(c.provider_base_url, "http://flag") == 0);
    /* hooks merge across all four sources, each tagged with its origin */
    CHECK(c.hooks.ngroups == 4);
    CHECK(c.hooks.trust_project == 1);                      /* project approved */
    CHECK(hooks_configured(&c.hooks, HOOK_PRE_TOOL_USE));
    CHECK(hooks_configured(&c.hooks, HOOK_POST_TOOL_USE));
    CHECK(hooks_configured(&c.hooks, HOOK_STOP));
    CHECK(!strcmp(c.hooks.groups[0].matcher, "Bash"));
    CHECK(c.hooks.groups[0].source == HOOK_SRC_USER);
    CHECK(c.hooks.groups[0].cmds[0].timeout_seconds == 5);
    CHECK(c.hooks.groups[1].source == HOOK_SRC_PROJECT);
    CHECK(!strcmp(c.hooks.groups[1].matcher, "Write"));
    CHECK(c.hooks.groups[1].cmds[0].timeout_seconds == 7);
    CHECK(c.hooks.groups[2].event == HOOK_STOP);
    CHECK(c.hooks.groups[2].source == HOOK_SRC_LOCAL);
    CHECK(c.hooks.groups[3].source == HOOK_SRC_EXPLICIT);

    unsetenv("FDX_SETTINGS"); unsetenv("FDX_PROVIDER");
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj");
    CHECK(strcmp(c.default_model, "local-model") == 0);     /* local wins */
    CHECK(strcmp(c.provider_base_url, "http://local") == 0);
    CHECK(strcmp(c.provider, "anthropic") == 0);            /* env block re-applied */
    CHECK(c.hooks.ngroups == 3);                            /* no explicit file */
    /* reloading the same files replaces, never duplicates, their hooks */
    config_load_settings(&c, "/tmp/fdx_test_proj");
    CHECK(c.hooks.ngroups == 3);
    unsetenv("FDX_PROVIDER");

    setenv("FDX_MODEL", "shell-model", 1);                   /* env wins */
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj");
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
    config_load_settings(&c, "/tmp/fdx_test_proj");
    CHECK(strcmp(c.provider, "gw") == 0);
    CHECK(strcmp(c.provider_base_url, "https://gw.example/v1") == 0);
    CHECK(strcmp(c.dialect, "anthropic") == 0);
    CHECK(strcmp(c.api_key_env, "GW_ENV") == 0);
    CHECK(c.nproviders == 2);
    const CustomProvider *cp = config_provider_find(&c, " GW ");
    CHECK(cp && strcmp(cp->id, "gw") == 0);
    CHECK(cp && cp->nmodels == 2);                 /* duplicate model dropped */
    CHECK(cp && !strcmp(cp->models[0], "gpt-6-luna"));
    CHECK(cp && !strcmp(cp->models[1], "gpt-7"));
    CHECK(config_provider_find(&c, "second") != NULL);
    CHECK(config_provider_find(&c, "bad/id") == NULL);

    /* environment keeps precedence over the custom definition */
    setenv("FDX_DIALECT", "openai", 1);
    setenv("FDX_API_KEY_ENV", "ENV_KEY", 1);
    setenv("FDX_BASE_URL", "http://env-base", 1);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj");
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
    char *raw = NULL; size_t rlen = 0;
    CHECK(fs_read_file(mpath, &raw, &rlen) == 0);
    JVal *doc = raw ? j_parse(raw, rlen) : NULL;
    CHECK(doc != NULL);
    if (doc) {
        CHECK(j_obj_get(doc, "keep") != NULL);          /* unrelated key kept */
        JVal *notes = j_obj_get(doc, "agentNotes");
        CHECK(notes && notes->t == J_OBJ && notes->n == 2);   /* capped */
        CHECK(j_obj_get(notes, "old") == NULL);         /* oldest pruned */
        CHECK(j_obj_get(notes, "new-a") && j_obj_get(notes, "new-b"));
        j_free(doc);
    }
    free(raw);
    SettingsKV rd[4]; size_t rn = 0;
    CHECK(config_settings_object_read(mpath, "agentNotes", rd, 4, &rn) == 0 && rn == 2);
    CHECK(config_settings_object_read(mpath, "missing", rd, 4, &rn) == 0 && rn == 0);

    mf = fopen(mpath, "w");
    fprintf(mf, "{\"keep\":1,\"agentNotes\":[1,2]}");
    fclose(mf);
    SettingsKV one = { "x", "y" };
    CHECK(config_settings_object_update(mpath, "agentNotes", &one, 1, 32,
                                        merr, sizeof merr) == -1);
    raw = NULL; rlen = 0;
    CHECK(fs_read_file(mpath, &raw, &rlen) == 0);
    CHECK(raw && strstr(raw, "\"agentNotes\":[1,2]") != NULL);   /* not clobbered */
    CHECK(config_settings_object_read(mpath, "agentNotes", rd, 4, &rn) == -1);
    free(raw);

    mf = fopen(mpath, "w");
    fprintf(mf, "{not json");
    fclose(mf);
    CHECK(config_settings_object_update(mpath, "agentNotes", &one, 1, 32,
                                        merr, sizeof merr) == -1);
    unlink(mpath);

    /* missing file keeps defaults */
    config_defaults(&c);
    CHECK(config_load(&c, "/tmp/definitely_missing_fdx.toml") == 0);
    CHECK(c.max_iterations == 50);

    if (fails == 0) { printf("test_config: OK\n"); return 0; }
    return 1;
}
