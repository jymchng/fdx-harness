/* fdx - tests/test_config.c */
#include "../src/config.h"
#include "../src/text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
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

    system("mkdir -p /tmp/fdx_test_ui_home/.config/fdx");
    FILE *uf = fopen("/tmp/fdx_test_ui_home/.config/fdx/settings.json", "w");
    CHECK(uf != NULL);
    fputs("{\"keep\":1,\"permissions\":{\"defaultMode\":\"manual\"}}", uf);
    fclose(uf);
    setenv("HOME", "/tmp/fdx_test_ui_home", 1);
    c.animation = 0;
    snprintf(c.perm_default_mode, sizeof c.perm_default_mode, "auto");
    CHECK(config_setting_save(&c, 0, "/tmp/fdx_test_ui_home/.config/fdx/settings.json") == 0);
    CHECK(config_setting_save(&c, mode_row, "/tmp/fdx_test_ui_home/.config/fdx/settings.json") == 0);
    config_defaults(&c);
    config_load_settings(&c, "");
    CHECK(c.animation == 0);
    CHECK(strcmp(c.perm_default_mode, "auto") == 0);
    system("rm -rf /tmp/fdx_test_ui_home");

    /* ---- theme choice persists atomically and keeps unknown keys ---- */
    system("mkdir -p /tmp/fdx_theme_home/.config/fdx");
    FILE *tf = fopen("/tmp/fdx_theme_home/.config/fdx/settings.json", "w");
    CHECK(tf != NULL);
    fputs("{\"unknown\":{\"nested\":1},\"keep\":\"x\","
          "\"themes\":{\"ocean\":{\"accent\":\"red\",\"mention\":\"blue\"},"
          "\"bad\":{\"accent\":\"pink\"}},"
          "\"themeFavorites\":[\"ocean\",\"ocean\",\"\",2,\"dark\",\"a\",\"b\",\"c\",\"d\",\"e\"],"
          "\"themeRecent\":[\"dark\",\"nope\"],"
          "\"workspaceThemes\":{\"ws-1\":\"light\",\"\":\"ignored\",\"ws-2\":\"ocean\"},"
          "\"boardThemes\":{\"b-1\":\"dark\",\"b-2\":2}}", tf);
    fclose(tf);
    setenv("HOME", "/tmp/fdx_theme_home", 1);
    CHECK(config_theme_save("/tmp/fdx_theme_home/.config/fdx/settings.json", "light") == 0);
    config_defaults(&c);
    config_load_settings(&c, "");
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
    config_load_settings(&c, "");
    CHECK(c.nworkspace_themes == 2);
    CHECK(strcmp(config_theme_resolve(&c, "ws-1", "", scope_name, sizeof scope_name), "light") == 0);
    CHECK(strcmp(config_theme_resolve(&c, "ws-3", "", scope_name, sizeof scope_name), "magenta") == 0);

    const char *fav_marks[] = { "ocean", "dark" };
    const char *rec_marks[] = { "dark", "ocean" };
    CHECK(config_theme_marks_save("/tmp/fdx_theme_home/.config/fdx/settings.json",
                                  fav_marks, 2, rec_marks, 2) == 0);
    config_defaults(&c);
    config_load_settings(&c, "");
    CHECK(c.ntheme_favorites == 2 && c.ntheme_recent == 2);
    CHECK(strcmp(c.theme_favorites[0], "ocean") == 0 && strcmp(c.theme_recent[0], "dark") == 0);

    int sunset[FDX_THEME_SLOT_COUNT] = { 0, 1, 4, 3, 4, 5, 5, 6, 7 };
    CHECK(config_custom_theme_save("/tmp/fdx_theme_home/.config/fdx/settings.json", "sunset", sunset) == 0);
    config_defaults(&c);
    config_load_settings(&c, "");
    CHECK(c.ncustom_themes == 2);
    CHECK(config_custom_theme_rename("/tmp/fdx_theme_home/.config/fdx/settings.json", "sunset", "dusk") == 0);
    CHECK(config_custom_theme_rename("/tmp/fdx_theme_home/.config/fdx/settings.json", "ocean", "dusk") == -1);
    config_defaults(&c);
    config_load_settings(&c, "");
    int dusk = -1;
    for (int i = 0; i < c.ncustom_themes; i++) if (!strcmp(c.custom_themes[i].name, "dusk")) dusk = i;
    CHECK(dusk >= 0 && c.custom_themes[dusk].slot[2] == FG_RED);
    CHECK(config_custom_theme_delete("/tmp/fdx_theme_home/.config/fdx/settings.json", "dusk") == 0);
    config_defaults(&c);
    config_load_settings(&c, "");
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
    CHECK(config_themes_preview_json(&tc, "{\"themes\":{\"bad\":{\"accent\":\"pink\"}}}", "rename",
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
    config_load_settings(&c, "/tmp/fdx_scope_proj");
    CHECK(strcmp(c.theme, "ocean") == 0);
    CHECK(c.theme_source == PERM_SRC_LOCAL);
    CHECK(strcmp(config_theme_scope_label(&c), "project (local)") == 0);
    CHECK(config_theme_clear("/tmp/fdx_scope_proj/.fdx/settings.local.json") == 0);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_scope_proj");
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
    config_load_settings(&c, "/tmp/fdx_scope_proj");
    CHECK(strcmp(c.theme, "light") == 0 && c.theme_source == PERM_SRC_USER);
    CHECK(strcmp(config_theme_scope_label(&c), "user") == 0);
    system("rm -rf /tmp/fdx_scope_home /tmp/fdx_scope_proj");

    /* missing file keeps defaults */
    config_defaults(&c);
    CHECK(config_load(&c, "/tmp/definitely_missing_fdx.toml") == 0);
    CHECK(c.max_iterations == 50);

    if (fails == 0) { printf("test_config: OK\n"); return 0; }
    return 1;
}
