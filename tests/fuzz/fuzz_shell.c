/* fdx - fuzz_shell.c: a command line of the model: how it is split, and
 * whether it runs without a question. Nothing is executed. */
#include "fuzz.h"
#include "../../src/config.h"
#include "../../src/permissions.h"
#include "../../src/shellwords.h"
#include "../../src/util.h"

const char *const fuzz_tokens[] = {
    "ls ", "cat ", "head -n 5 ", "grep -rn ", "find . -name ", "sed -n 5p ", "git log ", "git diff ", "sort ", "echo ",
    "rm -rf ", "touch ", "sh -c ", "curl ", "xargs ", "env ", "timeout 5 ", "nice ", "cd src", "cd ..", "../", "/etc/",
    "~/", "a.c", "src/", ".env", ".git/", "*", "?", "[a-z]", "{a,b}", "$HOME", "$(", "`", ")", "(", "'", "\"", "\\",
    "|", "||", "&&", "&", ";", "\n", ">", ">>", "2>&1", "<", "<<EOF\n", "/dev/null", "#", "--", "-o ", " -exec ", NULL
};

static char root[] = "/tmp/fdx-fuzz-shell-XXXXXX";

static void drop_root(void) {
    static const char *const NAMES[] = { "/src/a.c", "/src", "/a.c", "/.env" };
    char path[96];
    for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++) {
        snprintf(path, sizeof path, "%s%s", root, NAMES[i]);
        (void)remove(path);
    }
    rmdir(root);
}

static void fuzz_one(const char *data, size_t n) {
    static Config c;
    static int ready;
    if (!ready) {
        char path[96];
        ready = 1;
        REQUIRE(mkdtemp(root) != NULL);
        atexit(drop_root);
        snprintf(path, sizeof path, "%s/src", root);
        REQUIRE(fs_mkdir_p(path) == 0);
        snprintf(path, sizeof path, "%s/src/a.c", root);
        REQUIRE(fs_write_file(path, "x\n", 2) == 0);
        snprintf(path, sizeof path, "%s/a.c", root);
        REQUIRE(fs_write_file(path, "x\n", 2) == 0);
        snprintf(path, sizeof path, "%s/.env", root);
        REQUIRE(fs_write_file(path, "x\n", 2) == 0);
        config_defaults(&c);
        c.project_level = PROJECT_TRUSTED;
        c.auto_approve_reads = 1;
        REQUIRE(perm_reads_unasked(&c, root, "ls src"));     /* the harness reaches the check */
    }
    char *cmd = xstrndup(data, n);
    ShellLine l;
    shell_split(cmd, &l);
    int unasked = perm_reads_unasked(&c, root, cmd);
    REQUIRE(!unasked || !l.opaque);
    for (size_t i = 0; i < l.n; i++) {
        REQUIRE(shell_skip_wrappers(&l.c[i], 0) <= l.c[i].nw);
        REQUIRE(shell_skip_wrappers(&l.c[i], 1) <= l.c[i].nw);
        for (size_t k = 0; k < l.c[i].nw; k++) REQUIRE(l.c[i].w[k].s && l.c[i].w[k].off <= strlen(l.c[i].text));
        static const char *const NEVER[] = { "rm", "touch", "sh", "curl", "xargs", "env" };
        for (size_t k = 0; l.c[i].nw && k < sizeof NEVER / sizeof NEVER[0]; k++)
            REQUIRE(!unasked || strcmp(l.c[i].w[0].s, NEVER[k]));
    }
    for (size_t i = 0; i < l.nr; i++)
        REQUIRE(!unasked || !l.r[i].write || !strncmp(l.r[i].s, "/dev/", 5));
    size_t before = l.n;
    shell_expand(&l);
    REQUIRE(l.n >= before);
    shell_line_free(&l);
    (void)perm_evaluate_in(&c, root, "run", cmd);
    (void)perm_risk_level("run", cmd, 0);
    free(cmd);
}
