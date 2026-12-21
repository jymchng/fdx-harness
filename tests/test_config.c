/* fdx - tests/test_config.c */
#include "../src/config.h"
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
        "max_iterations = 25\n"
        "max_concurrent_agents = 2\n"
        "\n"
        "[ui]\n"
        "animation = false\n"
        "\n"
        "[permissions]\n"
        "auto_approve_reads = false\n"
        "auto_approve_writes = true\n");
    fclose(f);
    CHECK(config_load(&c, "/tmp/fdx_test_config.toml") == 0);
    CHECK(strcmp(c.theme, "mono") == 0);
    CHECK(c.show_timestamps == 1);
    CHECK(c.auto_scroll == 0);
    CHECK(strcmp(c.default_model, "gpt-test") == 0);
    CHECK(c.max_iterations == 25);
    CHECK(c.max_concurrent_agents == 2);
    CHECK(c.animation == 0);
    CHECK(c.auto_approve_reads == 0);
    CHECK(c.auto_approve_writes == 1);

    /* ---- Claude-Code-style JSON settings + precedence ---- */
    unsetenv("FDX_MODEL"); unsetenv("FDX_PROVIDER"); unsetenv("FDX_BASE_URL");
    unsetenv("FDX_SETTINGS");
    setenv("HOME", "/tmp/fdx_test_home", 1);
    system("rm -rf /tmp/fdx_test_home /tmp/fdx_test_proj /tmp/fdx_test_settings.json");
    system("mkdir -p /tmp/fdx_test_home/.config/fdx /tmp/fdx_test_proj/.fdx");
    {
        FILE *sf = fopen("/tmp/fdx_test_home/.config/fdx/settings.json", "w");
        fprintf(sf, "{\"model\":\"user-model\",\"provider\":\"user-prov\","
                    "\"env\":{\"FDX_PROVIDER\":\"anthropic\"}}");
        fclose(sf);
        sf = fopen("/tmp/fdx_test_proj/.fdx/settings.json", "w");
        fprintf(sf, "{\"model\":\"project-model\"}");
        fclose(sf);
        sf = fopen("/tmp/fdx_test_proj/.fdx/settings.local.json", "w");
        fprintf(sf, "{\"model\":\"local-model\",\"baseUrl\":\"http://local\"}");
        fclose(sf);
        sf = fopen("/tmp/fdx_test_settings.json", "w");
        fprintf(sf, "{\"model\":\"flag-model\",\"baseUrl\":\"http://flag\"}");
        fclose(sf);
    }
    setenv("FDX_SETTINGS", "/tmp/fdx_test_settings.json", 1);
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj");
    CHECK(strcmp(c.default_model, "flag-model") == 0);      /* highest file */
    CHECK(strcmp(c.provider, "anthropic") == 0);            /* env block */
    CHECK(strcmp(c.provider_base_url, "http://flag") == 0);

    unsetenv("FDX_SETTINGS"); unsetenv("FDX_PROVIDER");
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj");
    CHECK(strcmp(c.default_model, "local-model") == 0);     /* local wins */
    CHECK(strcmp(c.provider_base_url, "http://local") == 0);
    CHECK(strcmp(c.provider, "anthropic") == 0);            /* env block re-applied */
    unsetenv("FDX_PROVIDER");

    setenv("FDX_MODEL", "shell-model", 1);                   /* env wins */
    config_defaults(&c);
    config_load_settings(&c, "/tmp/fdx_test_proj");
    CHECK(strcmp(c.default_model, "shell-model") == 0);
    unsetenv("FDX_MODEL");
    system("rm -rf /tmp/fdx_test_home /tmp/fdx_test_proj /tmp/fdx_test_settings.json");

    /* missing file keeps defaults */
    config_defaults(&c);
    CHECK(config_load(&c, "/tmp/definitely_missing_fdx.toml") == 0);
    CHECK(c.max_iterations == 50);

    if (fails == 0) { printf("test_config: OK\n"); return 0; }
    return 1;
}
