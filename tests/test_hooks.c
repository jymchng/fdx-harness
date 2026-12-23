/* fdx - tests/test_hooks.c
 * User-configurable lifecycle hooks (Claude Code parity):
 *   - matcher parsing (regex on tool names, empty matcher = all)
 *   - JSON payload shape on stdin
 *   - exit-code semantics (0 proceed, 2 block, other non-zero warning)
 *   - timeout kill (a hanging hook never hangs the caller)
 *   - project/local trust gate and the sanitized environment contract */
#include "../src/engine/hooks.h"
#include "../src/ipc/json.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

#define DIR "/tmp/fdx-test-hooks"

static void rmrf(const char *p) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", p);
    system(cmd);
}

static void write_script(const char *name, const char *body) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", DIR, name);
    FILE *f = fopen(path, "w");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); exit(2); }
    fprintf(f, "#!/bin/sh\n%s\n", body);
    fclose(f);
    char cmd[700];
    snprintf(cmd, sizeof cmd, "chmod +x '%s'", path);
    system(cmd);
}

static void script_path(char *buf, size_t n, const char *name) {
    snprintf(buf, n, "%s/%s", DIR, name);
}

/* append one matcher group to the set */
static int add_hook(HookSet *hs, const char *event, const char *matcher,
                    const char *cmd, int timeout, HookSource src) {
    JVal *groups = j_arr();
    JVal *h = j_obj();
    j_obj_set(h, "type", j_str("command"));
    j_obj_set(h, "command", j_str(cmd));
    if (timeout > 0) j_obj_set(h, "timeout", j_num(timeout));
    JVal *cmds = j_arr();
    j_arr_add(cmds, h);
    JVal *g = j_obj();
    j_obj_set(g, "matcher", j_str(matcher));
    j_obj_set(g, "hooks", cmds);
    j_arr_add(groups, g);
    int n = hooks_parse_event(hs, event, groups, src);
    j_free(groups);
    return n;
}

static char *read_text(const char *path) {
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(path, &data, &len) != 0) return NULL;
    return data;
}

static void test_matcher(void) {
    CHECK(hooks_match("", "Bash") == 1);
    CHECK(hooks_match(NULL, "Bash") == 1);
    CHECK(hooks_match("*", "Bash") == 1);
    CHECK(hooks_match("Bash", "Bash") == 1);
    CHECK(hooks_match("Bash|Write", "Write") == 1);
    CHECK(hooks_match("Bash|Write", "Read") == 0);
    CHECK(hooks_match("^mcp__.*__search$", "mcp__docs__search") == 1);
    CHECK(hooks_match("^mcp__.*__search$", "mcp__docs__fetch") == 0);
    CHECK(hooks_match("fs\\..*", "fs.write") == 1);
    /* invalid regex falls back to a literal comparison */
    CHECK(hooks_match("[", "[") == 1);
    CHECK(hooks_match("[", "Bash") == 0);

    /* fdx tool names map to the Claude Code names users write matchers for */
    CHECK(!strcmp(hooks_tool_name("run"), "Bash"));
    CHECK(!strcmp(hooks_tool_name("git.status"), "Bash"));
    CHECK(!strcmp(hooks_tool_name("read"), "Read"));
    CHECK(!strcmp(hooks_tool_name("fs.read"), "Read"));
    CHECK(!strcmp(hooks_tool_name("create"), "Write"));
    CHECK(!strcmp(hooks_tool_name("fs.write"), "Write"));
    CHECK(!strcmp(hooks_tool_name("edit"), "Edit"));
    CHECK(!strcmp(hooks_tool_name("list"), "Glob"));
    CHECK(!strcmp(hooks_tool_name("search"), "Grep"));
    CHECK(!strcmp(hooks_tool_name("spawn_agent"), "spawn_agent"));
    CHECK(!strcmp(hooks_tool_name("mcp__docs__search"), "mcp__docs__search"));
}

static void test_payload(void) {
    char *pl = hooks_payload("PreToolUse", "sess-1", "/tmp/t.jsonl", "/tmp/proj",
                             "Write", "{\"file_path\":\"a.txt\"}", NULL, 0);
    CHECK(pl != NULL);
    JVal *v = j_parse(pl, strlen(pl));
    CHECK(v != NULL);
    CHECK(!strcmp(j_as_str(j_obj_get(v, "hook_event_name"), ""), "PreToolUse"));
    CHECK(!strcmp(j_as_str(j_obj_get(v, "session_id"), ""), "sess-1"));
    CHECK(!strcmp(j_as_str(j_obj_get(v, "transcript_path"), ""), "/tmp/t.jsonl"));
    CHECK(!strcmp(j_as_str(j_obj_get(v, "cwd"), ""), "/tmp/proj"));
    CHECK(!strcmp(j_as_str(j_obj_get(v, "tool_name"), ""), "Write"));
    CHECK(j_as_bool(j_obj_get(v, "stop_hook_active"), 1) == 0);
    CHECK(j_obj_get(v, "tool_response") == NULL);
    JVal *in = j_obj_get(v, "tool_input");
    CHECK(in && in->t == J_OBJ);
    CHECK(!strcmp(j_as_str(j_obj_get(in, "file_path"), ""), "a.txt"));
    j_free(v);
    free(pl);

    /* PostToolUse carries tool_response; invalid tool_input becomes {} */
    pl = hooks_payload("PostToolUse", "s", "", "/p", "Bash", "not json",
                       "command output", 1);
    v = j_parse(pl, strlen(pl));
    CHECK(v != NULL);
    CHECK(!strcmp(j_as_str(j_obj_get(v, "tool_response"), ""), "command output"));
    CHECK(j_as_bool(j_obj_get(v, "stop_hook_active"), 0) == 1);
    in = j_obj_get(v, "tool_input");
    CHECK(in && in->t == J_OBJ && in->n == 0);
    j_free(v);
    free(pl);
}

static void test_settings_shape(void) {
    /* the documented settings.json shape parses end to end */
    const char *json =
        "{\"PreToolUse\":[{\"matcher\":\"Bash|Write\",\"hooks\":["
        "{\"type\":\"command\",\"command\":\"my-script.sh\",\"timeout\":30}]}],"
        "\"Stop\":[{\"hooks\":[{\"type\":\"command\",\"command\":\"stop.sh\"}]}]}";
    JVal *root = j_parse(json, strlen(json));
    CHECK(root != NULL);
    HookSet hs;
    hooks_init(&hs);
    for (size_t i = 0; i < root->n; i++)
        hooks_parse_event(&hs, root->keys[i], root->items[i], HOOK_SRC_USER);
    CHECK(hs.ngroups == 2);
    CHECK(hs.groups[0].event == HOOK_PRE_TOOL_USE);
    CHECK(!strcmp(hs.groups[0].matcher, "Bash|Write"));
    CHECK(hs.groups[0].ncmds == 1);
    CHECK(!strcmp(hs.groups[0].cmds[0].command, "my-script.sh"));
    CHECK(hs.groups[0].cmds[0].timeout_seconds == 30);
    CHECK(hs.groups[1].event == HOOK_STOP);
    CHECK(hs.groups[1].matcher[0] == 0);          /* absent matcher = all */
    CHECK(hs.groups[1].cmds[0].timeout_seconds == 0);
    j_free(root);
    /* a reload of the same source replaces, never duplicates */
    hooks_clear_source(&hs, HOOK_SRC_USER);
    CHECK(hs.ngroups == 0);
}

static void test_exit_codes(void) {
    HookSet hs;
    hooks_init(&hs);
    char ok[512], block[512], warn[512];
    script_path(ok, sizeof ok, "ok.sh");
    script_path(block, sizeof block, "block.sh");
    script_path(warn, sizeof warn, "warn.sh");
    CHECK(add_hook(&hs, "PreToolUse", "Write", ok, 10, HOOK_SRC_USER) == 1);
    CHECK(add_hook(&hs, "PreToolUse", "Write", block, 10, HOOK_SRC_USER) == 1);
    CHECK(add_hook(&hs, "PreToolUse", "Write", warn, 10, HOOK_SRC_USER) == 1);

    HookOutcome o;
    int rc = hooks_run(&hs, HOOK_PRE_TOOL_USE, "Write",
                       "{\"file_path\":\"a.txt\"}", NULL, 0, DIR, "sess", "", &o);
    CHECK(rc == 1);                 /* blocked */
    CHECK(o.blocked == 1);
    CHECK(o.ran == 2);             /* ok, then block; warn never runs */
    CHECK(o.exit_code == 2);
    CHECK(strstr(o.stderr_text, "blocked by test hook") != NULL);
    CHECK(strstr(o.stdout_text, "hook stdout") != NULL);
    hooks_outcome_free(&o);

    /* stdin payload reached the script */
    char *seen = read_text(DIR "/stdin.json");
    CHECK(seen != NULL);
    if (seen) {
        CHECK(strstr(seen, "\"hook_event_name\":\"PreToolUse\"") != NULL);
        CHECK(strstr(seen, "\"tool_name\":\"Write\"") != NULL);
        CHECK(strstr(seen, "\"tool_input\":{\"file_path\":\"a.txt\"}") != NULL);
        CHECK(strstr(seen, "\"stop_hook_active\":false") != NULL);
        free(seen);
    }
    unlink(DIR "/stdin.json");

    /* a non-zero, non-2 exit is a warning and does not block */
    HookSet hs2;
    hooks_init(&hs2);
    CHECK(add_hook(&hs2, "PreToolUse", "", warn, 10, HOOK_SRC_USER) == 1);
    rc = hooks_run(&hs2, HOOK_PRE_TOOL_USE, "Bash", "{}", NULL, 0, DIR, "s", "", &o);
    CHECK(rc == 0);
    CHECK(o.blocked == 0);
    CHECK(o.warned == 1);
    CHECK(o.ran == 1);
    hooks_outcome_free(&o);

    /* PostToolUse can never block, even on exit 2 */
    HookSet hs3;
    hooks_init(&hs3);
    CHECK(add_hook(&hs3, "PostToolUse", "", block, 10, HOOK_SRC_USER) == 1);
    rc = hooks_run(&hs3, HOOK_POST_TOOL_USE, "Write", "{}", "written", 0, DIR,
                   "s", "", &o);
    CHECK(rc == 0);
    CHECK(o.blocked == 0);
    CHECK(o.warned == 1);
    CHECK(o.exit_code == 2);
    CHECK(o.ran == 1);
    hooks_outcome_free(&o);
}

static void test_timeout(void) {
    HookSet hs;
    hooks_init(&hs);
    char slow[512];
    script_path(slow, sizeof slow, "slow.sh");
    CHECK(add_hook(&hs, "PreToolUse", "", slow, 1, HOOK_SRC_USER) == 1);
    HookOutcome o;
    int64_t t0 = now_ms();
    int rc = hooks_run(&hs, HOOK_PRE_TOOL_USE, "Bash", "{}", NULL, 0, DIR,
                       "s", "", &o);
    int64_t elapsed = now_ms() - t0;
    CHECK(rc == 0);
    CHECK(o.timed_out == 1);
    CHECK(o.warned == 1);
    CHECK(o.exit_code == 124);
    CHECK(elapsed < 4000);          /* killed at ~1s, not the 5s sleep */
    hooks_outcome_free(&o);
}

static void test_trust_and_env(void) {
    unsetenv("FDX_TRUST_PROJECT_HOOKS");
    HookSet hs;
    hooks_init(&hs);
    char env_script[512];
    script_path(env_script, sizeof env_script, "env.sh");
    CHECK(add_hook(&hs, "PreToolUse", "", env_script, 10, HOOK_SRC_PROJECT) == 1);
    HookOutcome o;
    hooks_run(&hs, HOOK_PRE_TOOL_USE, "Bash", "{}", NULL, 0, DIR, "s", "", &o);
    CHECK(o.ran == 0);             /* untrusted: never executed */
    CHECK(o.untrusted == 1);
    hooks_outcome_free(&o);
    CHECK(access(DIR "/env.txt", F_OK) != 0);

    hs.trust_project = 1;
    setenv("OUT_DIR", DIR, 1);
    setenv("FDX_TEST_API_KEY", "super-secret", 1);
    hooks_run(&hs, HOOK_PRE_TOOL_USE, "Bash", "{}", NULL, 0, DIR, "s", "", &o);
    CHECK(o.ran == 1);
    hooks_outcome_free(&o);
    char *env = read_text(DIR "/env.txt");
    CHECK(env != NULL);
    if (env) {
        char want[600];
        snprintf(want, sizeof want, "project=%s", DIR);
        CHECK(strstr(env, want) != NULL);         /* CLAUDE_PROJECT_DIR */
        CHECK(strstr(env, "secret=unset") != NULL); /* secret stripped */
        free(env);
    }
    unlink(DIR "/env.txt");
    unsetenv("FDX_TEST_API_KEY");
    hs.trust_project = 0;
    setenv("FDX_TRUST_PROJECT_HOOKS", "1", 1);
    hooks_run(&hs, HOOK_PRE_TOOL_USE, "Bash", "{}", NULL, 0, DIR, "s", "", &o);
    CHECK(o.ran == 1);             /* env opt-in trusts project hooks */
    hooks_outcome_free(&o);
    unsetenv("FDX_TRUST_PROJECT_HOOKS");
}

static void test_session_start(void) {
    write_script("ctx.sh", "cat > '" DIR "/start.json'\necho plain context");
    write_script("json.sh", "echo '{\"hookSpecificOutput\":{\"hookEventName\":"
                 "\"SessionStart\",\"additionalContext\":\"json context\"}}'");
    write_script("quiet.sh", "echo '{\"continue\":true}'");
    write_script("fail.sh", "echo not this; exit 2");
    write_script("long.sh", "head -c 20000 /dev/zero | tr '\\0' x");
    char ctx_sh[512], json_sh[512], quiet_sh[512], fail_sh[512], long_sh[512];
    script_path(ctx_sh, sizeof ctx_sh, "ctx.sh");
    script_path(json_sh, sizeof json_sh, "json.sh");
    script_path(quiet_sh, sizeof quiet_sh, "quiet.sh");
    script_path(fail_sh, sizeof fail_sh, "fail.sh");
    script_path(long_sh, sizeof long_sh, "long.sh");

    HookSet hs;
    hooks_init(&hs);
    HookOutcome o;
    CHECK(hooks_session_start(&hs, "startup", DIR, "s", &o) == NULL && o.ran == 0);
    add_hook(&hs, "SessionStart", "", ctx_sh, 10, HOOK_SRC_USER);
    add_hook(&hs, "SessionStart", "startup|clear", json_sh, 10, HOOK_SRC_USER);
    add_hook(&hs, "SessionStart", "", quiet_sh, 10, HOOK_SRC_USER);
    add_hook(&hs, "SessionStart", "", fail_sh, 10, HOOK_SRC_USER);
    add_hook(&hs, "SessionStart", "", json_sh, 10, HOOK_SRC_PROJECT);

    char *c = hooks_session_start(&hs, "startup", DIR, "sess0001", &o);
    CHECK(c && !strcmp(c, "plain context\n\njson context"));
    CHECK(o.ran == 4 && o.untrusted == 1 && !o.blocked && o.warned);
    free(c);
    hooks_outcome_free(&o);
    char *seen = read_text(DIR "/start.json");
    CHECK(seen && strstr(seen, "\"source\":\"startup\"") && strstr(seen, "sess0001"));
    CHECK(seen && !strstr(seen, "tool_name"));
    free(seen);

    c = hooks_session_start(&hs, "resume", DIR, "s", &o);
    CHECK(c && !strstr(c, "json context") && o.ran == 3);
    free(c);
    hooks_outcome_free(&o);

    hooks_init(&hs);
    add_hook(&hs, "SessionStart", "", long_sh, 10, HOOK_SRC_USER);
    c = hooks_session_start(&hs, "startup", DIR, "s", &o);
    CHECK(c && strlen(c) < FDX_HOOK_CONTEXT_MAX + 20 && strstr(c, "(truncated)"));
    free(c);
    hooks_outcome_free(&o);

    CHECK(hook_event_dispatched(HOOK_SESSION_START));
}

static void test_describe(void) {
    HookSet hs;
    hooks_init(&hs);
    Sb b;
    sb_init(&b);
    hooks_describe(&hs, &b);
    CHECK(strstr(b.s, "No hooks configured") != NULL);
    sb_free(&b);

    char block[512];
    script_path(block, sizeof block, "block.sh");
    add_hook(&hs, "PreToolUse", "Bash|Write", block, 30, HOOK_SRC_PROJECT);
    sb_init(&b);
    hooks_describe(&hs, &b);
    CHECK(strstr(b.s, "PreToolUse") != NULL);
    CHECK(strstr(b.s, "Bash|Write") != NULL);
    CHECK(strstr(b.s, "project") != NULL);
    CHECK(strstr(b.s, "untrusted") != NULL);
    sb_free(&b);
}

int main(void) {
    rmrf(DIR);
    char cmd[300];
    snprintf(cmd, sizeof cmd, "mkdir -p '%s'", DIR);
    system(cmd);
    write_script("ok.sh",
        "cat > \"$OUT_DIR/stdin.json\"\n"
        "echo \"hook stdout\"\n"
        "exit 0");
    write_script("block.sh",
        "cat >/dev/null\n"
        "echo \"blocked by test hook\" >&2\n"
        "exit 2");
    write_script("warn.sh", "cat >/dev/null\nexit 1");
    write_script("slow.sh", "sleep 5\nexit 0");
    write_script("env.sh",
        "{\n"
        "  echo \"project=$CLAUDE_PROJECT_DIR\"\n"
        "  echo \"secret=${FDX_TEST_API_KEY:-unset}\"\n"
        "} > \"$OUT_DIR/env.txt\"\n"
        "cat >/dev/null\n"
        "exit 0");

    setenv("OUT_DIR", DIR, 1);
    test_matcher();
    test_payload();
    test_settings_shape();
    test_exit_codes();
    test_timeout();
    test_trust_and_env();
    test_session_start();
    test_describe();

    rmrf(DIR);
    if (fails == 0) { printf("test_hooks: OK\n"); return 0; }
    return 1;
}
