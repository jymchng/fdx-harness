/* fdx - tests/test_cli.c: the option table. Every option of the command line
 * is used, or refused with exit code 2; none is ignored. */
#include "../src/cli.h"
#include "../src/runopts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char said[2048];          /* what the last call wrote to stderr */
static CliArgs A;

static FILE *tmp;
static int saved_err;
static void catch_begin(void) {
    fflush(stderr);
    saved_err = dup(2);
    tmp = tmpfile();
    dup2(fileno(tmp), 2);
}
static void catch_end(void) {
    fflush(stderr);
    dup2(saved_err, 2);
    close(saved_err);
    rewind(tmp);
    size_t n = fread(said, 1, sizeof said - 1, tmp);
    said[n] = 0;
    fclose(tmp);
}

/* parse("-p", "hi") = the arguments after the program name */
#define parse(...) parse_v((char *[]){ "fdx", __VA_ARGS__, NULL })
static int parse_v(char **argv) {
    int argc = 0;
    while (argv[argc]) argc++;
    cli_args_free(&A);
    catch_begin();
    int rc = cli_parse(argc, argv, &A);
    catch_end();
    return rc;
}

static int run_options_of_a(void) {
    catch_begin();
    int rc = cli_run_options(&A);
    catch_end();
    return rc;
}

static int out_n;
static char **out_v;
#define command(...) command_v((char *[]){ __VA_ARGS__, NULL })
static int command_v(char **argv) {
    int help;
    out_n = 0;
    while (argv[out_n]) out_n++;
    out_v = argv;
    catch_begin();
    int rc = cli_command_args(&out_n, &out_v, &help);
    catch_end();
    return help ? -1 : rc;
}

static int same(const char *a, const char *b) { return a && b && !strcmp(a, b); }

static void test_prompt_and_folder(void) {
    CHECK(parse("fix the bug") == 0 && same(A.prompt, "fix the bug") && !A.dir);
    CHECK(parse("/tmp") == 0 && same(A.dir, "/tmp") && !A.prompt);
    CHECK(parse("/tmp", "do this") == 0 && same(A.dir, "/tmp") && same(A.prompt, "do this"));
    CHECK(parse("--", "/tmp") == 0 && !A.dir && same(A.prompt, "/tmp"));
    CHECK(parse("--", "--model") == 0 && same(A.prompt, "--model") && !A.model);
    CHECK(parse("fix", "the", "bug") == 2 && strstr(said, "quotes"));
    CHECK(parse("/tmp/fdx-no-such/dir") == 1 && strstr(said, "is not a directory"));
    CHECK(parse("~/no such file, why?") == 0 && A.prompt);
    CHECK(parse("/help") == 0 && same(A.prompt, "/help"));
    CHECK(parse("-c", "go on") == 0 && A.want_continue && same(A.prompt, "go on"));
    CHECK(parse("-r", "deadbeef", "go on") == 0 && same(A.resume_ref, "deadbeef") &&
          same(A.prompt, "go on"));
    CHECK(parse("-r") == 0 && A.resume && !A.resume_ref);
    CHECK(parse("--resume=my name") == 0 && same(A.resume_ref, "my name"));
    CHECK(parse("-r", "-n", "x") == 0 && !A.resume_ref && same(A.name, "x"));
}

static void test_print(void) {
    CHECK(parse("-p", "hello") == 0 && A.print && same(A.prompt, "hello"));
    CHECK(parse("-p", "/tmp") == 0 && !A.dir && same(A.prompt, "/tmp"));
    CHECK(parse("-p", "--output-format", "json", "hello") == 0 &&
          same(A.output_format, "json") && same(A.prompt, "hello"));
    CHECK(parse("/tmp", "-p") == 0 && !A.dir && same(A.prompt, "/tmp"));
    CHECK(parse("--print=hello") == 0 && A.print && same(A.prompt, "hello"));
    CHECK(parse("-p", "-") == 0 && same(A.prompt, "-"));
    CHECK(parse("-p", "x", "--allowed-tools", "Read", "Bash(ls *)", "--allowedTools=Edit",
                "--disallowedTools", "Write") == 0);
    CHECK(same(A.allowed.s, "Read,Bash(ls *),Edit") && same(A.disallowed.s, "Write"));
    CHECK(parse("-p", "x", "--max-turns", "3") == 0 && A.max_turns == 3);
    CHECK(parse("-p", "x", "--max-turns", "-3") == 2);
    CHECK(parse("-p", "x", "--max-turns", "three") == 2);
    CHECK(parse("-p", "x", "--max-turns=") == 2);
    /* the TUI would not do anything with these */
    CHECK(parse("--max-turns", "3") == 2 && strstr(said, "only together with -p"));
    CHECK(parse("--disallowed-tools", "Bash") == 2 && strstr(said, "--disallowed-tools"));
    CHECK(parse("--output-format=json") == 2);
}

static void test_refused(void) {
    static char *const unknown[] = { "--nonsense", "-x", "--resum", "--modelx", "--nonsense=1" };
    for (size_t i = 0; i < sizeof unknown / sizeof *unknown; i++) {
        CHECK(parse(unknown[i]) == 2 && strstr(said, "unknown option"));
        CHECK(parse("-p", "hi", unknown[i]) == 2);
        CHECK(parse("-c", unknown[i], "hi") == 2);
    }
    /* never a run with fewer limits than the person asked for */
    static char *const limits[] = {
        "--restricted", "--safe-mode", "--no-chrome"
    };
    for (size_t i = 0; i < sizeof limits / sizeof *limits; i++) {
        char with_value[80];
        snprintf(with_value, sizeof with_value, "%s=1", limits[i]);
        CHECK(parse("-p", "hi", limits[i]) == 2);
        CHECK(strstr(said, limits[i]) && strstr(said, "does not start without it"));
        CHECK(parse(limits[i], "1", "hi") == 2 && strstr(said, "does not start without it"));
        CHECK(parse(with_value, "hi") == 2 && strstr(said, "does not start without it"));
    }
    CHECK(parse("--add-dir", "/usr", "/usr/../tmp", "--add-dir=/", "--", "hi") == 0);
    char *real = realpath("/tmp", NULL), want[4200];
    snprintf(want, sizeof want, "/usr\n%s\n/\n", real);
    CHECK(same(A.add_dirs.s, want) && same(A.prompt, "hi") && !A.dir);
    free(real);
    CHECK(parse("-p", "x", "--add-dir", "/usr", "-c") == 0 && A.want_continue);
    CHECK(parse("--add-dir") == 2 && strstr(said, "folder"));
    CHECK(parse("--add-dir", "/no/such", "/usr") == 2 && strstr(said, "'/no/such' is not a directory"));
    CHECK(parse("-p", "x", "--permission-prompts", "host") == 0 && !A.no_prompts && !A.prompt_tool);
    CHECK(parse("-p", "x", "--permission-prompts=none", "--permission-prompt-tool", "mcp__a__b") == 0 &&
          A.no_prompts && same(A.prompt_tool, "mcp__a__b"));
    CHECK(parse("-p", "x", "--permission-prompts", "all") == 2 && strstr(said, "expected host or none"));
    CHECK(parse("--permission-prompts", "none") == 2 && strstr(said, "only together with -p"));
    static char *const no_tool[] = { "ask", "mcp__a", "mcp____b", "mcp__a__" };
    for (size_t i = 0; i < sizeof no_tool / sizeof *no_tool; i++)
        CHECK(parse("-p", "x", "--permission-prompt-tool", no_tool[i]) == 2 && strstr(said, "full name of an MCP tool"));
    CHECK(parse("--append-subagent-system-prompt", "x") == 2 && strstr(said, "not supported yet"));
    CHECK(parse("--model") == 2 && strstr(said, "needs a value"));
    CHECK(parse("--model", "--name", "x") == 2);
    CHECK(parse("--model=") == 2);
    CHECK(parse("-c=1") == 2);
    CHECK(parse("--continue=1") == 2);
    CHECK(parse("--permission-mode", "strict") == 2 && strstr(said, "strict"));
}

static void test_run_options(void) {
    CHECK(parse("--system-prompt", "be brief", "--append-system-prompt", "in French", "hi") == 0);
    CHECK(same(A.system, "be brief") && same(A.append, "in French") && same(A.prompt, "hi"));
    CHECK(parse("--system-prompt") == 2 && parse("--system-prompt=") == 2);
    CHECK(parse("--system-prompt-snapshot", "off", "hi") == 0 && A.snapshot < 0);
    CHECK(parse("--system-prompt-snapshot", "maybe") == 2 && strstr(said, "maybe"));
    CHECK(parse("--tools", "", "hi") == 0 && same(A.tools, "") && same(A.prompt, "hi"));
    CHECK(parse("--tools") == 2);
    CHECK(parse("--setting-sources=", "hi") == 0 && same(A.setting_sources, ""));
    CHECK(parse("--mcp-config", "a.json", "b.json", "--strict-mcp-config", "hi") == 0);
    CHECK(A.nmcp_config == 2 && A.strict_mcp && same(A.prompt, "hi"));
    CHECK(parse("--mcp-config") == 2);
    CHECK(parse("--agent", "helper", "hi") == 0 && same(A.agent, "helper") && same(A.prompt, "hi"));
    CHECK(parse("--agent") == 2);
    CHECK(parse("--agents", "{\"a\":{\"prompt\":\"p\"}}") == 0 && cli_run_options(&A) == 1);
    CHECK(parse("--agents", "/no/such") == 0 && cli_run_options(&A) == 1);
    CHECK(parse("--agents", "{\"a\":{\"description\":\"d\",\"prompt\":\"p\"}}", "--agent", "a") == 0);
    CHECK(cli_run_options(&A) == 0 && j_obj_get(run_options()->agents, "a") && same(run_options()->agent, "a"));

    /* the parts are checked before anything starts */
    CHECK(parse("--settings", "{\"model\":\"m\"}", "--tools", "Bash, Read", "--setting-sources", "user,local",
                "--system-prompt", "S", "--bare") == 0);
    CHECK(cli_run_options(&A) == 0);
    const RunOptions *r = run_options();
    CHECK(same(j_as_str(j_obj_get(r->settings, "model"), ""), "m") && same(r->system, "S"));
    CHECK(r->sources == (SETTINGS_USER | SETTINGS_LOCAL) && r->bare && r->strict_mcp);
    CHECK(run_tool_offered("bash") && run_tool_offered("Read") && !run_tool_offered("Edit"));
    CHECK(!run_tool_offered("run") && run_tool_offered("mcp__a__b"));
    char *copy = xstrdup(r->text);          /* a session process gets the same */
    CHECK(run_options_set(copy) == 0 && j_arr_len(run_options()->tools) == 2);
    free(copy);
    CHECK(run_options_set("[]") == -1 && run_options()->bare);
    run_options_set(NULL);
    CHECK(run_tool_offered("Edit") && !run_options()->text);

    static char *const bad[][2] = {
        { "--settings", "{oops" }, { "--settings", "/no/such/file" }, { "--settings", "/tmp" },
        { "--settings", "/dev/zero" }, { "--settings", "[1]" }, { "--mcp-config", "{}" },
        { "--mcp-config", "/no/such/file" }, { "--system-prompt-file", "/no/such/file" },
        { "--append-system-prompt-file", "/tmp" }, { "--setting-sources", "user,managed" } };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        CHECK(parse(bad[i][0], bad[i][1]) == 0);
        CHECK(run_options_of_a() != 0 && strstr(said, bad[i][0]) && !run_options()->text);
    }
}

static void test_sessions(void) {
    CHECK(parse("--session-id", "deadbeef") == 0 && same(A.session_id, "deadbeef"));
    CHECK(parse("--session-id", "550e8400-e29b-41d4-a716-446655440000") == 0);
    CHECK(parse("--session-id", "550E8400-e29b-41d4-a716-44665544000Z") == 2);
    CHECK(parse("--session-id", "nope") == 2 && strstr(said, "UUID"));
    CHECK(parse("--session-id", "deadbeef", "-c") == 2 && strstr(said, "--fork-session"));
    CHECK(parse("--session-id", "deadbeef", "-c", "--fork-session") == 0 && A.fork);
    CHECK(parse("--fork-session") == 2);
    CHECK(parse("-c", "-r", "deadbeef") == 2);
    CHECK(parse("-n", "auth", "--model=m", "--permission-mode", "plan", "go") == 0 &&
          same(A.name, "auth") && same(A.model, "m") && same(A.permission_mode, "plan") &&
          same(A.prompt, "go"));
    CHECK(parse("-v") == 0 && A.version);
    CHECK(parse("--help", "--nonsense") == 0 && A.help);
}

static void test_commands(void) {
    CHECK(cli_is_command("session") == 1 && cli_is_command("doctor") == 1);
    CHECK(cli_is_command("fix it") == 0);
    catch_begin();
    int rc = cli_is_command("import");
    catch_end();
    CHECK(rc == -1 && strstr(said, "import"));
    CHECK(cli_is_command("plugin") == 1);

    CHECK(command("session", "list", "--jsno") == 2 && strstr(said, "--jsno"));
    CHECK(command("session", "stop", "deadbeef", "--force") == 2);
    CHECK(command("execution", "status", "deadbeef", "--json") == 2);
    CHECK(command("doctor", "--fix") == 2);
    CHECK(command("trust", "grant", "--all") == 2);
    CHECK(command("auth", "set", "gw", "--kee=x") == 2 && !strstr(said, "=x"));
    CHECK(command("session", "create", "--task") == 2 && strstr(said, "value is missing"));
    CHECK(command("session", "create", "--json=1") == 2);
    CHECK(command("session", "create", "--task=a b", "--json") == 0 && out_n == 5 &&
          same(out_v[2], "--task") && same(out_v[3], "a b") && same(out_v[4], "--json"));
    /* a value and free text may look like an option */
    CHECK(command("session", "create", "--task", "--nonsense") == 0 && out_n == 4);
    CHECK(command("tool", "exec", "deadbeef", "bash", "--version") == 0 && out_n == 5);
    CHECK(command("tool", "exec", "--x", "bash") == 2);
    CHECK(command("agent", "message", "deadbeef", "main", "--go") == 0);
    /* what is behind -- belongs to the server, and a header stays unsaid */
    CHECK(command("mcp", "add", "x", "-e", "A=1", "--", "npx", "-y", "--help") == 0 && out_n == 9 &&
          same(out_v[8], "--help"));
    CHECK(command("mcp", "add", "x", "npx", "-y") == 2 && strstr(said, "-y"));
    CHECK(command("mcp", "add-json", "x", "-") == 0 && command("mcp", "remove", "x", "--force") == 2);
    CHECK(command("mcp", "add", "x", "--headr=Key: abc") == 2 && !strstr(said, "abc"));
    CHECK(command("session", "--help") == -1);
}

int main(void) {
    test_prompt_and_folder();
    test_print();
    test_refused();
    test_run_options();
    test_sessions();
    test_commands();
    if (fails) { printf("test_cli: %d failure(s)\n", fails); return 1; }
    printf("test_cli: ok\n");
    return 0;
}
