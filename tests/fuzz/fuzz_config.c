/* fdx - fuzz_config.c: the files a repository or a person can bring:
 * config.toml, and settings.json when the first byte is '{'. */
#include "fuzz.h"
#include "../../src/config.h"
#include "../../src/permissions.h"
#include "../../src/util.h"
#include <fcntl.h>

const char *const fuzz_tokens[] = {
    "[permissions]\n", "[agent]\n", "[ui]\n", "[web]\n", "theme = \"", "base_url = \"", "allow = \"Bash(git *)\"\n",
    "#", "=", "\"", "\n", "true", "\"permissions\":{", "\"allow\":[", "\"deny\":[", "\"Bash(", ")\"",
    "\"providers\":{", "\"baseUrl\":", "\"models\":[", "\"themes\":{", "\"text\":", "\"keybindings\":{",
    "\"ctrl+x\"", "\"hooks\":{", "\"PreToolUse\":[", "\"matcher\":", "\"env\":{", "\"FDX_MODEL\":", "\"statusLine\":",
    "\"workspaceThemes\":{", "\"themeFavorites\":[", "null", "{}", "[]", NULL
};

static char file[] = "/tmp/fdx-fuzz-config-XXXXXX";
static void drop_file(void) { unlink(file); }

static void fuzz_one(const char *data, size_t n) {
    static int fd = -1, null_fd, err_fd;
    if (fd < 0) {
        fd = mkstemp(file);
        REQUIRE(fd >= 0);
        atexit(drop_file);
        setenv("HOME", "/nonexistent", 1);
        setenv("FDX_SETTINGS", file, 1);
        /* a message for each bad setting: shown on request only */
        err_fd = dup(2);
        null_fd = getenv("FUZZ_STDERR") ? dup(2) : open("/dev/null", O_WRONLY);
    }
    REQUIRE(ftruncate(fd, 0) == 0 && pwrite(fd, data, n, 0) == (ssize_t)n);
    dup2(null_fd, 2);
    static Config c;
    config_defaults(&c);
    if (n && data[0] == '{') config_load_settings(&c, NULL, PROJECT_TRUSTED);
    else config_load(&c, file);
    dup2(err_fd, 2);
    REQUIRE(strlen(c.default_model) < sizeof c.default_model);
    REQUIRE(strlen(c.provider_base_url) < sizeof c.provider_base_url);
    REQUIRE(c.ncustom_themes >= 0 && c.ncustom_themes <= FDX_MAX_CUSTOM_THEMES);
    (void)perm_evaluate(&c, "run", "git push origin main && rm x");
    (void)perm_evaluate(&c, "edit", "src/a.c");
}
