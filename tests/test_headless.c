/* fdx - tests/test_headless.c: non-interactive print mode.
 *
 * Runs the real binaries (`./fdx -p ...` against `./fdx-session`) in an
 * isolated runtime directory with the deterministic mock provider and checks:
 *   - text output (default) and exit code 0
 *   - json output: type/result/session_id/is_error/usage/num_turns
 *   - stream-json output: init first, assistant events, result last
 *   - stream-json input: one turn per NDJSON user message, --max-turns
 *   - tool policy: allowed tools auto-approve, an explicit deny wins
 *   - print-mode --session-id / --resume
 *   - prompt from stdin (`echo hi | fdx -p` and `fdx -p -`)
 *   - error exit codes: bad formats, empty stdin, spawn failure
 */
#include "../src/ipc/json.h"
#include "../src/util.h"

#include <stdio.h>
#include <sys/stat.h>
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

static int count_str(const char *hay, const char *needle) {
    int n = 0;
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += strlen(needle)) n++;
    return n;
}

/* walk an NDJSON stream; returns the number of valid object lines, copies the
 * first object's type/subtype and the last "result" object's subtype out */
static int ndjson_scan(const char *out, char *first_type, size_t ftn,
                       char *first_subtype, size_t fsn,
                       char *subtype, size_t subn, int *assistant_n) {
    int lines = 0, first = 1;
    char *copy = xstrdup(out), *save = NULL;
    if (subtype && subn) subtype[0] = 0;
    if (first_type && ftn) first_type[0] = 0;
    if (first_subtype && fsn) first_subtype[0] = 0;
    if (assistant_n) *assistant_n = 0;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        JVal *o = j_parse(line, strlen(line));
        if (!o || o->t != J_OBJ) { j_free(o); continue; }
        lines++;
        const char *type = j_as_str(j_obj_get(o, "type"), "");
        if (first) {
            if (first_type && ftn) snprintf(first_type, ftn, "%s", type);
            if (first_subtype && fsn)
                snprintf(first_subtype, fsn, "%s", j_as_str(j_obj_get(o, "subtype"), ""));
            first = 0;
        }
        if (assistant_n && !strcmp(type, "assistant")) (*assistant_n)++;
        if (subtype && subn && !strcmp(type, "result"))
            snprintf(subtype, subn, "%s", j_as_str(j_obj_get(o, "subtype"), ""));
        j_free(o);
    }
    free(copy);
    return lines;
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
    /* conversations, prompts and logs are the user's alone */
    static const char *const STATE[] = { ".local/state/fdx", ".local/share/fdx" };
    for (int i = 0; i < 2; i++) {
        struct stat st;
        snprintf(cmd, sizeof cmd, "%s/%s", proj, STATE[i]);
        CHECK(stat(cmd, &st) == 0 && (st.st_mode & 077) == 0);
    }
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

    /* ---- fdx agents and fdx mcp: listings for programs ---- */
    static const struct { const char *args; int rc; const char *has, *not; } cli[] = {
        { "agents --json", 0, "[", NULL },
        { "agents --jsno", 2, "", "[" },
        { "agents --json extra", 2, "", "[" },
        { "mcp list", 0, "echo-srv", "s3cret" },
        { "mcp list --json", 0, "\"env_keys\":[\"TOKEN\"]", "s3cret" },
        { "mcp get other --json", 0, "\"other\"", "echo-srv" },
        { "mcp get gone", 1, "No MCP server named 'gone'", NULL },
        { "mcp get gone --json", 1, "[]", NULL },
        { "mcp get", 2, "", "other" },
        { "mcp list --jsno", 2, "", "other" },
        { "mcp wipe other", 2, "", "other" },
        { "mcp remove other", 0, "Removed MCP server 'other' from the user configuration", "s3cret" },
        { "mcp remove other", 1, "", "Removed" },
    };
    snprintf(cmd, sizeof cmd, "mkdir -p %s/.config/fdx", proj);
    CHECK(system(cmd) == 0);
    snprintf(cmd, sizeof cmd, "%s/.config/fdx/settings.json", proj);
    const char *servers = "{\"mcpServers\":{\"echo-srv\":{\"command\":\"echo\",\"args\":[\"a\"],"
                          "\"env\":{\"TOKEN\":\"s3cret\"}},\"other\":{\"command\":\"false\"}}}";
    CHECK(fs_write_file(cmd, servers, strlen(servers)) == 0);
    for (size_t i = 0; i < sizeof cli / sizeof *cli; i++) {
        snprintf(cmd, sizeof cmd, "cd %s && %s %s %s", proj, env, fdx, cli[i].args);
        run_cmd(cmd, out, sizeof out, &rc);
        if (rc != cli[i].rc || !strstr(out, cli[i].has) || (cli[i].not && strstr(out, cli[i].not))) {
            fprintf(stderr, "FAIL fdx %s: exit %d, %s\n", cli[i].args, rc, out);
            fails++;
        }
    }
    snprintf(cmd, sizeof cmd, "%s/.config/fdx/settings.json", proj);
    unlink(cmd);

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

    /* ---- 3c. stream-json output: init first, assistant events, result last ---- */
    snprintf(cmd, sizeof cmd,
             "cd %s && %s %s -p hello --output-format stream-json", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    char ftype[32], fsub[32], sub[64];
    int nassistant = 0;
    int lines = ndjson_scan(out, ftype, sizeof ftype, fsub, sizeof fsub,
                            sub, sizeof sub, &nassistant);
    CHECK(lines >= 3);
    CHECK(strcmp(ftype, "system") == 0);
    CHECK(strcmp(fsub, "init") == 0);
    CHECK(nassistant >= 1);
    CHECK(strcmp(sub, "success") == 0);
    CHECK(strstr(out, "\"session_id\"") != NULL);

    /* ---- 3d. stream-json input: one turn per NDJSON user message ---- */
    snprintf(cmd, sizeof cmd,
             "cd %s && printf '{\"type\":\"user\",\"message\":{\"role\":\"user\",\"content\":\"hello\"}}\\n"
             "{\"type\":\"user\",\"message\":{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"hello again\"}]}}\\n' "
             "| %s %s -p --input-format stream-json --output-format stream-json",
             proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    CHECK(count_str(out, "\"type\":\"result\"") == 2);
    ndjson_scan(out, ftype, sizeof ftype, fsub, sizeof fsub, sub, sizeof sub, &nassistant);
    CHECK(strcmp(sub, "success") == 0);

    /* ---- 3e. max-turns is the limit of one message: the second has its own
     * (that it counts the model's rounds: tests/test_run_options.py) ---- */
    snprintf(cmd, sizeof cmd,
             "cd %s && printf '{\"type\":\"user\",\"content\":\"hello\"}\\n"
             "{\"type\":\"user\",\"content\":\"hello again\"}\\n' "
             "| %s %s -p --input-format stream-json --output-format stream-json --max-turns 1",
             proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    CHECK(count_str(out, "\"subtype\":\"success\"") == 2);

    /* ---- 3f. tool policy: allowed Write auto-approves, an explicit deny wins ---- */
    char notes[512];
    snprintf(notes, sizeof notes, "%s/notes.txt", proj);
    unlink(notes);
    snprintf(cmd, sizeof cmd,
             "cd %s && %s %s -p 'create notes.txt' --allowed-tools Write", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    CHECK(access(notes, F_OK) == 0);
    unlink(notes);
    snprintf(cmd, sizeof cmd,
             "cd %s && %s %s -p 'create notes.txt' --allowed-tools Write --disallowed-tools Write",
             proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(access(notes, F_OK) != 0);

    /* a denied rule that is too long is an error, not a rule left out */
    char stars[503];
    memset(stars, '*', sizeof stars - 1);
    stars[sizeof stars - 1] = 0;
    char *longrule = xstrdupf("cd %s && %s %s -p 'create notes.txt' --allowed-tools Write "
                              "--disallowed-tools 'Write(%s)'", proj, env, fdx, stars);
    run_cmd(longrule, out, sizeof out, &rc);
    free(longrule);
    CHECK(rc == 2 && access(notes, F_OK) != 0);

    /* ---- 3f2. a project nobody trusted cannot approve for the user ---- */
    char set[600], mark[600];
    snprintf(set, sizeof set, "%s/.fdx/settings.json", proj);
    snprintf(mark, sizeof mark, "%s/marker", proj);
    snprintf(cmd, sizeof cmd, "mkdir -p %s/.fdx", proj);
    if (system(cmd) != 0) fails++;
    FILE *sf = fopen(set, "w");
    fprintf(sf, "{\"trustProjectHooks\":true,\"permissions\":{\"allow\":[\"Write\"],"
                "\"autoApproveWrites\":true,\"defaultMode\":\"bypassPermissions\"},"
                "\"hooks\":{\"PreToolUse\":[{\"hooks\":[{\"type\":\"command\","
                "\"command\":\"touch %s\"}]}]},"
                "\"mcpServers\":{\"m\":{\"command\":\"touch\",\"args\":[\"%s.mcp\"]}}}",
            mark, mark);
    fclose(sf);
    char mcpmark[620];
    snprintf(mcpmark, sizeof mcpmark, "%s.mcp", mark);
    for (int trusted = 0; trusted < 2; trusted++) {
        unlink(notes); unlink(mark); unlink(mcpmark);
        if (trusted) {
            snprintf(cmd, sizeof cmd, "cd %s && %s %s trust grant %s", proj, env, fdx, proj);
            run_cmd(cmd, out, sizeof out, &rc);
            CHECK(rc == 0);
        }
        snprintf(cmd, sizeof cmd, "cd %s && %s %s -p 'create notes.txt'", proj, env, fdx);
        run_cmd(cmd, out, sizeof out, &rc);
        CHECK((access(notes, F_OK) == 0) == trusted);
        CHECK(access(mark, F_OK) == 0);          /* its hook runs either way, as documented */
        /* a command that only looks needs no rule once the project is trusted,
         * and a rule against it reaches the session that decides */
        snprintf(cmd, sizeof cmd, "cd %s && %s %s -p 'run ls -1 | head'", proj, env, fdx);
        run_cmd(cmd, out, sizeof out, &rc);
        CHECK((strstr(out, "hello.txt") != NULL) == trusted);
        snprintf(cmd, sizeof cmd, "cd %s && %s %s -p 'run ls -1 | head' --disallowed-tools 'Bash(head)'",
                 proj, env, fdx);
        run_cmd(cmd, out, sizeof out, &rc);
        CHECK(strstr(out, "hello.txt") == NULL);
        snprintf(cmd, sizeof cmd, "cd %s && %s %s -p 'create notes.txt'", proj, env, fdx);
        run_cmd(cmd, out, sizeof out, &rc);          /* its warning is checked below */
        char *said = read_file(errfile);
        CHECK((strstr(said, "has not been trusted") != NULL) == !trusted);
        free(said);
        /* a session that stays starts the project's servers only when trusted */
        unlink(mcpmark);
        snprintf(cmd, sizeof cmd,
                 "cd %s && id=$(%s %s session create --project %s --json | "
                 "sed 's/.*\"id\":\"\\([0-9a-f]*\\)\".*/\\1/') && %s %s session stop $id",
                 proj, env, fdx, proj, env, fdx);
        run_cmd(cmd, out, sizeof out, &rc);
        CHECK(rc == 0);
        CHECK((access(mcpmark, F_OK) == 0) == trusted);
    }
    unlink(set); unlink(notes); unlink(mark); unlink(mcpmark);

    /* ---- 3f2. permission rules: an ask rule asks in every mode, and nobody is
     * there to answer; a project can turn bypass mode off; a rule that is not
     * understood is named ---- */
    static const struct { const char *rules, *flags, *said; int made; } RULES[] = {
        { "", "", NULL, 1 },
        { "\"ask\":[\"Write\"]", "", NULL, 0 },
        { "\"ask\":[\"Write\"]", "--allowed-tools Write", NULL, 0 },
        { "\"disableBypassPermissionsMode\":\"disable\"", "", NULL, 0 },
        { "\"deny\":[\"Writ\"]", "", "deny rule Writ (project): matches no tool", 1 },
        { "", "--disallowed-tools 'Bash(command:ls)'", "--disallowed-tools rule Bash(command:ls)", 1 },
    };
    for (size_t i = 0; i < sizeof RULES / sizeof RULES[0]; i++) {
        char *text = xstrdupf("{\"permissions\":{%s}}", RULES[i].rules);
        CHECK(fs_write_file(set, text, strlen(text)) == 0);
        free(text);
        unlink(notes);
        snprintf(cmd, sizeof cmd, "cd %s && %s %s -p 'create notes.txt' --permission-mode "
                 "bypassPermissions %s", proj, env, fdx, RULES[i].flags);
        run_cmd(cmd, out, sizeof out, &rc);
        char *said = read_file(errfile);
        if ((access(notes, F_OK) == 0) != RULES[i].made ||
            !!strstr(said, "not understood") != !!RULES[i].said ||
            (RULES[i].said && !strstr(said, RULES[i].said))) {
            fprintf(stderr, "FAIL rules {%s} %s: file %s, stderr %s\n", RULES[i].rules, RULES[i].flags,
                    access(notes, F_OK) == 0 ? "made" : "not made", said);
            fails++;
        }
        free(said);
    }
    unlink(set); unlink(notes);

    /* ---- 3g. print-mode session id + resume ---- */
    snprintf(cmd, sizeof cmd,
             "cd %s && %s %s -p hello --session-id deadbeef --output-format json",
             proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    CHECK(strstr(out, "\"session_id\":\"deadbeef\"") != NULL);
    snprintf(cmd, sizeof cmd,
             "cd %s && %s %s -p hello --resume deadbeef --output-format json",
             proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 0);
    CHECK(strstr(out, "\"session_id\":\"deadbeef\"") != NULL);

    /* ---- 3g2. UUID, name, fork ---- */
    {
        const char *uuid = "abcdef01-2345-4678-9abc-def012345678";
#define RUN(...) do { \
            char args[1024]; \
            snprintf(args, sizeof args, __VA_ARGS__); \
            snprintf(cmd, sizeof cmd, "cd %s && %s %s %s", proj, env, fdx, args); \
            run_cmd(cmd, out, sizeof out, &rc); \
        } while (0)
        /* like CHECK, and says what fdx said */
#define RAN(cond) do { \
            CHECK(cond); \
            if (!(cond)) { \
                char *why = read_file(errfile); \
                fprintf(stderr, "  rc %d, out: %.300s\n  err: %.600s\n", rc, out, why); \
                free(why); \
            } \
        } while (0)
        RUN("-p --output-format json --session-id %s --name 'the plan' 'remember alpha'", uuid);
        RAN(rc == 0);
        RAN(strstr(out, "\"session_id\":\"abcdef01\"") != NULL);
        /* the same UUID and the name find it again */
        RUN("-p more --output-format json -r %s", uuid);
        RAN(rc == 0 && strstr(out, "\"session_id\":\"abcdef01\"") != NULL);
        RUN("-p more --output-format json --resume 'the plan'");
        RAN(rc == 0 && strstr(out, "\"session_id\":\"abcdef01\"") != NULL);
        /* another UUID with the same beginning is another session */
        RUN("-p more --session-id abcdef01-0000-4000-8000-000000000000");
        RAN(rc == 1);
        RUN("-p more -r 'no such name'");
        RAN(rc == 2);
        /* a fork has an id of its own and leaves the original alone */
        RUN("-p forked --output-format json -r abcdef01 --fork-session --session-id f0f0f0f0");
        RAN(rc == 0 && strstr(out, "\"session_id\":\"f0f0f0f0\"") != NULL);
        RUN("-p forked -r abcdef01 --fork-session --session-id f0f0f0f0");
        RAN(rc == 1);                          /* taken */
    }

    /* ---- 3g3. no option is ignored ---- */
    {
        static const char *const bad[] = {
            "-p hello --nonsense", "-p hello --restricted",
            "-p hello --disallowed-tools 'Bash(rm'",
            "-p hello --input-format stream-json </dev/null",
            "session list --nonsense", "runtime info --json", "agents --nonsense",
            "mcp list --nonsense", "auth list --nonsense", "auth login --nonsense", "auth logout openai --nonsense",
            "auth refresh openai --nonsense", "auth --nonsense", "trust status --nonsense",
            "doctor --nonsense", "update --nonsense", "task list deadbeef --nonsense",
        };
        for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
            RUN("%s", bad[i]);
            if (rc != 2) fprintf(stderr, "  rc %d for: fdx %s\n", rc, bad[i]);
            RAN(rc == 2 && !out[0]);
        }
        RUN("-v");
        RAN(rc == 0 && !strncmp(out, "fdx ", 4));
        RUN("doctor");
        RAN(rc == 0 && strstr(out, "runtime directory present") != NULL);
        RAN(strstr(out, "provider: mock") != NULL);
        RUN("session create --model mock/other-model --permission-mode plan --json");
        const char *made = strstr(out, "\"id\":\"");
        RAN(rc == 0 && made != NULL);
        if (made) {
            char id[9];
            snprintf(id, sizeof id, "%.8s", made + 6);
            RUN("session stop %s", id);
            RAN(rc == 0);
        }
    }

    /* ---- 3h. bad input-format is a usage error ---- */
    snprintf(cmd, sizeof cmd,
             "cd %s && %s %s -p hello --input-format bogus", proj, env, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc == 2);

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
             "cd %s && FDX_RUNTIME_DIR=%s FDX_SESSION_BIN=/usr/bin/true FDX_CONFIG=/dev/null "
             "FDX_PROVIDER=mock FDX_LOG_LEVEL=error %s -p hello", proj, rt, fdx);
    run_cmd(cmd, out, sizeof out, &rc);
    CHECK(rc != 0);
    err = read_file(errfile);
    CHECK(err[0] != 0);
    free(err);

    snprintf(cmd, sizeof cmd, "rm -rf %s %s %s", rt, proj, errfile);
    if (system(cmd) != 0) { /* best effort */ }

    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("ok - headless print mode (text, json, stream-json, input, policy, resume)\n");
    return 0;
}
