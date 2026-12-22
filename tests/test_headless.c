/* fdx - tests/test_headless.c: non-interactive print mode.
 *
 * Runs the real binaries (`./fdx -p ...` against `./fdx-session`) in an
 * isolated runtime directory with the deterministic mock provider and checks:
 *   - text output (default) and exit code 0
 *   - json output: type/result/session_id/is_error/usage/num_turns
 *   - prompt from stdin (`echo hi | fdx -p` and `fdx -p -`)
 *   - error exit codes: bad --output-format, empty stdin, spawn failure
 */
#include "../src/ipc/json.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <sys/wait.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fails++; \
    } \
} while (0)

#define OUTMAX 65536

static char rt[256], proj[256], errfile[256];

/* run a shell command; capture stdout, exit status (stderr goes to errfile) */
static int run_cmd(const char *cmd, char *out, size_t outn, int *exit_code) {
    char full[32768];
    snprintf(full, sizeof full, "%s 2>%s", cmd, errfile);
    FILE *pp = popen(full, "r");
    if (!pp) return -1;
    size_t used = 0;
    if (outn) out[0] = 0;
    while (used + 1 < outn && fgets(out + used, (int)(outn - used), pp))
        used = strlen(out);
    int st = pclose(pp);
    *exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return 0;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return xstrdup("");
    Sb sb; sb_init(&sb);
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&sb, buf, n);
    fclose(f);
    if (!sb.s) sb_add(&sb, "");
    return sb.s;
}

static int is_hex_id(const char *s) {
    if (!s || strlen(s) != 8) return 0;
    for (const char *p = s; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
    return 1;
}

int main(void) {
    char fdx[PATH_MAX], sess[PATH_MAX];
    if (!realpath("./fdx", fdx) || !realpath("./fdx-session", sess)) {
        fprintf(stderr, "FAIL: ./fdx or ./fdx-session not built\n");
        return 1;
    }

    snprintf(rt, sizeof rt, "/tmp/fdx-test-headless-rt-%ld", (long)getpid());
    snprintf(proj, sizeof proj, "/tmp/fdx-test-headless-proj-%ld", (long)getpid());
    snprintf(errfile, sizeof errfile, "/tmp/fdx-test-headless-err-%ld", (long)getpid());
    char cmd[16384];
    snprintf(cmd, sizeof cmd, "rm -rf %s %s && mkdir -p %s && printf 'hello world\\n' > %s/hello.txt",
             rt, proj, proj, proj);
    if (system(cmd) != 0) { fprintf(stderr, "FAIL: setup\n"); return 1; }

    char env[8192];
    snprintf(env, sizeof env,
             "HOME=%s FDX_RUNTIME_DIR=%s FDX_SESSION_BIN=%s FDX_CONFIG=/dev/null "
             "FDX_PROVIDER=mock FDX_LOG_LEVEL=error",
             proj, rt, sess);          /* not the developer's own settings */

    char out[OUTMAX];
    int rc;

    /* ---- 1. text (default): one turn, answer on stdout, exit 0 ---- */
    snprintf(cmd, sizeof cmd, "cd %s && %s %s -p hello", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    CHECK(strstr(out, "Hi") != NULL);
    CHECK(out[0] != '{');                       /* text, not json */
    char *warn = read_file(errfile);            /* the simulator says so */
    CHECK(strstr(warn, "simulator") != NULL);
    free(warn);
    /* a configured provider that cannot work fails; no simulated answer */
    snprintf(cmd, sizeof cmd, "cd %s && %s FDX_PROVIDER=gw %s -p hello", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc != 0);
    CHECK(strstr(out, "No base URL is configured") != NULL);
    CHECK(strchr(out, '\n') != NULL);

    /* ---- 2. json: one result object with the documented fields ---- */
    snprintf(cmd, sizeof cmd, "cd %s && %s %s -p hello --output-format json", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    JVal *o = j_parse(out, strlen(out));
    CHECK(o && o->t == J_OBJ);
    if (o && o->t == J_OBJ) {
        CHECK(strcmp(j_as_str(j_obj_get(o, "type"), ""), "result") == 0);
        const char *result = j_as_str(j_obj_get(o, "result"), "");
        CHECK(strstr(result, "Hi") != NULL);
        CHECK(is_hex_id(j_as_str(j_obj_get(o, "session_id"), "")));
        CHECK(j_as_bool(j_obj_get(o, "is_error"), 1) == 0);
        JVal *u = j_obj_get(o, "usage");
        CHECK(u && u->t == J_OBJ);
        CHECK(j_obj_get(u, "input_tokens") != NULL);
        CHECK(j_obj_get(u, "output_tokens") != NULL);
        CHECK(j_as_long(j_obj_get(o, "num_turns"), 0) >= 1);
    }
    j_free(o);

    /* ---- 3. prompt from stdin: value omitted and explicit '-' ---- */
    snprintf(cmd, sizeof cmd, "cd %s && printf 'hello\\n' | %s %s -p", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    CHECK(strstr(out, "Hi") != NULL);

    snprintf(cmd, sizeof cmd, "cd %s && printf 'hello\\n' | %s %s -p -", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    CHECK(strstr(out, "Hi") != NULL);

    /* ---- 3b. bounded timeout: a 1ms budget cannot finish the turn ---- */
    snprintf(cmd, sizeof cmd,
             "cd %s && FDX_PRINT_TIMEOUT_MS=1 FDX_RUNTIME_DIR=%s FDX_SESSION_BIN=%s "
             "FDX_CONFIG=/dev/null FDX_PROVIDER=mock FDX_LOG_LEVEL=error %s -p hello",
             proj, rt, sess, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc != 0);
    char *terr = read_file(errfile);
    CHECK(strstr(terr, "timed out") != NULL);
    free(terr);

    /* ---- 4. errors: bad format, empty prompt, unstartable session ---- */
    snprintf(cmd, sizeof cmd, "cd %s && %s %s -p hello --output-format bogus", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 2);
    char *err = read_file(errfile);
    CHECK(strstr(err, "output-format") != NULL);
    free(err);

    snprintf(cmd, sizeof cmd, "cd %s && %s %s -p < /dev/null", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc != 0);
    err = read_file(errfile);
    CHECK(strstr(err, "prompt") != NULL);
    free(err);

    snprintf(cmd, sizeof cmd,
             "cd %s && FDX_RUNTIME_DIR=%s FDX_SESSION_BIN=/bin/true FDX_CONFIG=/dev/null "
             "FDX_PROVIDER=mock FDX_LOG_LEVEL=error %s -p hello", proj, rt, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc != 0);
    err = read_file(errfile);
    CHECK(err[0] != 0);
    free(err);

    snprintf(cmd, sizeof cmd, "rm -rf %s %s %s", rt, proj, errfile);
    if (system(cmd) != 0) { /* best effort */ }

    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("ok - headless print mode (text, json, stdin, errors)\n");
    return 0;
}
