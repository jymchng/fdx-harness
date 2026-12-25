/* fdx - tests/test_hooks.c
 * The hook runner by itself (what each event does with an answer is tested
 * with the real program in tests/hooks_events.py):
 *   - matchers, tool names, reading a settings file with things unknown
 *   - exit codes, JSON answers, plain text, texts over the cap
 *   - a hook that hangs, never reads its input, leaves something running or
 *     cannot be started never blocks the caller and is never lost
 *   - trust, the environment, hooks in the background */
#include "../src/engine/hooks.h"
#include "../src/ipc/json.h"
#include "../src/util.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)
#define HAS(s, part) ((s) && strstr((s), (part)) != NULL)

static char dir[256];
static HookSet hs;
static HookOutcome o;

/* settings text -> hs; '@' stands for '"' so that the cases stay readable */
static void load(const char *json, HookSource src) {
    char *t = xstrdup(json);
    for (char *p = t; *p; p++) if (*p == '@') *p = '"';
    JVal *v = j_parse(t, strlen(t));
    CHECK(v != NULL);
    hooks_parse(&hs, v, src);
    j_free(v);
    free(t);
}

/* one command hook; more: further fields, starting with a comma */
static void add(const char *event, const char *matcher, const char *cmd, const char *more) {
    JVal *h = j_obj();
    j_obj_set(h, "type", j_str("command"));
    j_obj_set(h, "command", j_str(cmd));
    char *hd = j_dump(h);
    hd[strlen(hd) - 1] = 0;
    char *t = xstrdupf("{\"%s\":[{\"matcher\":\"%s\",\"hooks\":[%s%s}]}]}", event, matcher, hd, more);
    j_free(h);
    free(hd);
    load(t, HOOK_SRC_USER);
    free(t);
}

static int fire_full(HookEvent ev, const char *match, volatile int *cancel, const char *big) {
    HookCommon cm = { .session_id = "sess0001", .cwd = dir, .permission_mode = "default" };
    HookCall c = { .event = ev, .match = match, .cwd = dir, .cancel = cancel, .spill_dir = dir };
    c.input = hooks_input(ev, &cm);
    if (match) j_obj_set(c.input, "tool_name", j_str(match));
    if (big) j_obj_set(c.input, "big", j_str(big));
    int rc = hooks_fire(&hs, &c, &o);
    j_free(c.input);
    return rc;
}

static int fire(HookEvent ev, const char *match) { return fire_full(ev, match, NULL, NULL); }

/* one hook, one event, from nothing; free the outcome with done() */
static int once(HookEvent ev, const char *match, const char *cmd) {
    hooks_init(&hs);
    add(hook_event_name(ev), "", cmd, "");
    return fire(ev, match);
}
static void done(void) { hooks_outcome_free(&o); }

static char *in_dir(const char *name) {
    static char p[4][600];
    static int i;
    i = (i + 1) % 4;
    snprintf(p[i], sizeof p[i], "%s/%s", dir, name);
    return p[i];
}

static void test_matcher(void) {
    HookEvent t = HOOK_PRE_TOOL_USE;
    CHECK(hooks_match(t, "", "Bash") && hooks_match(t, NULL, "Bash") && hooks_match(t, "*", "Bash"));
    /* a list of names matches whole names */
    CHECK(hooks_match(t, "Bash|Write", "Write") && !hooks_match(t, "Bash|Write", "Read"));
    CHECK(!hooks_match(t, "Edit", "NotebookEdit") && !hooks_match(t, "Write", "TodoWrite"));
    CHECK(hooks_match(t, "Edit, Write", "Write") && hooks_match(t, "Edit | Write", "Edit"));
    CHECK(!hooks_match(t, "mcp__memory", "mcp__memory__add"));
    CHECK(hooks_match(HOOK_SUBAGENT_START, "code-reviewer", "code-reviewer"));
    /* anything else is a JavaScript regular expression, not anchored */
    CHECK(hooks_match(t, "mcp__memory__.*", "mcp__memory__add"));
    CHECK(hooks_match(t, "Edit.*", "NotebookEdit") && !hooks_match(t, "^Edit$", "NotebookEdit"));
    CHECK(hooks_match(t, "^mcp__(?:a|b)__\\w+$", "mcp__b__x_1") && !hooks_match(t, "^mcp__(?:a|b)__\\w+$", "mcp__c__x"));
    CHECK(hooks_match(t, "^v\\d+\\.[\\d]+?$", "v12.5") && !hooks_match(t, "^v\\d+\\.[\\d]+$", "v1x5"));
    CHECK(hooks_match(t, "^[\\w-]+$", "a-b_c") && !hooks_match(t, "^[^\\s]+$", "a b"));
    CHECK(hooks_match(t, "[", "[") && !hooks_match(t, "[", "Bash"));
    /* what fdx cannot evaluate runs too often rather than never */
    CHECK(hooks_match(t, "^(?!Read).*", "Bash"));
    /* these two have a narrower set for the list form */
    CHECK(hooks_match(HOOK_FILE_CHANGED, ".envrc|.env", ".env"));
    CHECK(hooks_match(HOOK_STOP_FAILURE, "rate_limit|unknown", "unknown"));
    /* no matcher support: ignored */
    CHECK(hooks_match(HOOK_STOP, "Bash", ""));

    static const char *const NAMES[][2] = {
        { "run", "Bash" }, { "git.status", "Bash" }, { "read", "Read" }, { "create", "Write" },
        { "edit_once", "Edit" }, { "list", "Glob" }, { "search", "Grep" }, { "spawn_agent", "Agent" },
        { "todo.write", "TodoWrite" }, { "web.fetch", "WebFetch" },
        { "mcp__docs__search", "mcp__docs__search" }, { NULL, NULL } };
    for (int i = 0; NAMES[i][0]; i++) CHECK(!strcmp(hooks_tool_name(NAMES[i][0]), NAMES[i][1]));
}

static void test_settings(void) {
    hooks_init(&hs);
    load("{@PreToolUse@:[{@matcher@:@Bash|Write@,@hooks@:[{@type@:@command@,@command@:@a.sh@,"
         "@timeout@:30,@statusMessage@:@Checking@}]}],"
         "@Stop@:[{@hooks@:[{@type@:@command@,@command@:@stop.sh@}]}]}", HOOK_SRC_USER);
    CHECK(hs.n == 2 && hs.nwarnings == 0);
    CHECK(hs.h[0]->event == HOOK_PRE_TOOL_USE && !strcmp(hs.h[0]->matcher, "Bash|Write"));
    CHECK(hs.h[0]->timeout_seconds == 30 && !strcmp(hs.h[0]->status_message, "Checking"));
    CHECK(hs.h[1]->event == HOOK_STOP && !hs.h[1]->matcher[0] && !hs.h[1]->timeout_seconds);
    CHECK(hooks_wanted(&hs, HOOK_STOP) && !hooks_wanted(&hs, HOOK_NOTIFICATION));
    hs.disabled = 1;
    CHECK(!hooks_wanted(&hs, HOOK_STOP));

    /* the same text gives the same kept handler: reading again costs nothing */
    const HookHandler *first = hs.h[1];
    hooks_clear(&hs);
    load("{@Stop@:[{@hooks@:[{@type@:@command@,@command@:@stop.sh@}]}]}", HOOK_SRC_USER);
    CHECK(hs.n == 1 && hs.h[0] == first);

    /* something unknown is a warning; the rest still counts */
    hooks_clear(&hs);
    load("{@NoSuchEvent@:[{@hooks@:[]}],"
         "@Stop@:[{@colour@:1,@hooks@:[{@type@:@telepathy@},{@type@:@command@},7,"
         "{@type@:@command@,@command@:@ok.sh@,@shade@:2}]},{}],"
         "@TeammateIdle@:[{@hooks@:[{@type@:@command@,@command@:@s.sh@}]}]}", HOOK_SRC_LOCAL);
    CHECK(hs.n == 2 && !strcmp(hs.h[0]->command, "ok.sh"));
    Sb b; sb_init(&b);
    hooks_describe(&hs, &b);
    static const char *const SAID[] = { "NoSuchEvent", "telepathy", "without \"command\"", "colour",
                                        "shade", "not an object", "TeammateIdle hooks never run", "local settings", NULL };
    for (int i = 0; SAID[i]; i++)
        if (!HAS(b.s, SAID[i])) { fprintf(stderr, "FAIL no warning about %s\n", SAID[i]); fails++; }
    sb_free(&b);

    /* every documented event is known, and says so when it cannot happen */
    int never = 0;
    for (int e = 0; e < HOOK_EVENT_COUNT; e++) {
        CHECK(hook_event_from_name(hook_event_name((HookEvent)e)) == e);
        never += hook_event_never((HookEvent)e) != NULL;
    }
    CHECK(never == 3);

    hooks_clear(&hs);
    CHECK(hs.n == 0 && hs.nwarnings == 0);
    sb_init(&b);
    hooks_describe(&hs, &b);
    CHECK(HAS(b.s, "No hooks configured"));
    sb_free(&b);
}

static void test_exit_codes(void) {
    CHECK(once(HOOK_PRE_TOOL_USE, "Bash", "cat > in.json; echo ignored") == 0);
    CHECK(o.ran == 1 && !o.failed && !o.context && HAS(o.output, "ignored"));
    done();
    char *seen = NULL; size_t n = 0;
    CHECK(fs_read_file(in_dir("in.json"), &seen, &n) == 0);
    CHECK(HAS(seen, "\"hook_event_name\":\"PreToolUse\"") && HAS(seen, "\"session_id\":\"sess0001\"") &&
          HAS(seen, "\"permission_mode\":\"default\"") && HAS(seen, "\"tool_name\":\"Bash\""));
    free(seen);

    CHECK(once(HOOK_PRE_TOOL_USE, "Bash", "echo no way >&2; exit 2") == 1);
    CHECK(o.blocked && o.decision == HOOK_DENY && HAS(o.reason, "PreToolUse:Bash hook error: [echo no way"));
    CHECK(HAS(o.reason, "]: no way"));
    done();
    /* "allow" does not undo the exit code */
    CHECK(once(HOOK_PRE_TOOL_USE, "Bash", "echo '{\"hookSpecificOutput\":{\"hookEventName\":\"PreToolUse\","
               "\"permissionDecision\":\"allow\"}}'; exit 2") == 1);
    done();
    /* another code: the hook failed, the call goes on */
    CHECK(once(HOOK_PRE_TOOL_USE, "Bash", "echo broke >&2; exit 1") == 0);
    CHECK(o.failed == 1 && !o.blocked && HAS(o.errors, "broke"));
    done();
    /* but valid JSON decides, whatever the code */
    CHECK(once(HOOK_PRE_TOOL_USE, "Bash", "echo '{\"decision\":\"block\",\"reason\":\"json says no\"}'; exit 1") == 1);
    CHECK(!o.failed && HAS(o.reason, "json says no"));
    done();
    /* what already happened cannot be blocked: the model reads it */
    CHECK(once(HOOK_POST_TOOL_USE, "Write", "echo lint failed >&2; exit 2") == 0);
    CHECK(!o.blocked && HAS(o.feedback, "lint failed"));
    done();
    CHECK(once(HOOK_SESSION_START, "startup", "echo for the user >&2; exit 2") == 0);
    CHECK(!o.blocked && !o.feedback && HAS(o.errors, "for the user"));
    done();
    /* a missing script does not hold the session */
    CHECK(once(HOOK_STOP, NULL, "echo sh: 0: cannot open x: No such file >&2; exit 2") == 0);
    CHECK(o.failed == 1);
    done();
    CHECK(once(HOOK_STOP, NULL, "echo tests fail >&2; exit 2") == 1);
    done();
}

#define SPECIFIC(ev, rest) "echo '{\"hookSpecificOutput\":{\"hookEventName\":\"" ev "\"," rest "}}'"

static void test_answers(void) {
    once(HOOK_PRE_TOOL_USE, "Bash", SPECIFIC("PreToolUse", "\"permissionDecision\":\"ask\","
         "\"permissionDecisionReason\":\"look\",\"updatedInput\":{\"command\":\"ls\"},\"additionalContext\":\"ctx\""));
    CHECK(o.decision == HOOK_ASK && HAS(o.decision_reason, "look") && HAS(o.context, "ctx"));
    CHECK(o.updated_input && !strcmp(j_as_str(j_obj_get(o.updated_input, "command"), ""), "ls"));
    done();
    /* deny > defer > ask > allow, and every text arrives */
    hooks_init(&hs);
    static const char *const PD[] = { "allow", "deny", "ask", "defer" };
    for (int i = 0; i < 4; i++) {
        char *c = xstrdupf(SPECIFIC("PreToolUse", "\"permissionDecision\":\"%s\",\"additionalContext\":\"c%d\""), PD[i], i);
        char *esc = c;
        add("PreToolUse", "Bash", esc, "");
        free(c);
    }
    CHECK(fire(HOOK_PRE_TOOL_USE, "Bash") == 1 && o.ran == 4 && o.decision == HOOK_DENY);
    CHECK(HAS(o.context, "c0\nc1\nc2\nc3"));
    done();

    once(HOOK_PRE_TOOL_USE, "Bash", "echo '{\"decision\":\"approve\"}'");
    CHECK(o.decision == HOOK_ALLOW);
    done();
    once(HOOK_STOP, NULL, "echo '{\"continue\":false,\"stopReason\":\"enough\",\"systemMessage\":\"hello\"}'");
    CHECK(o.stop && HAS(o.stop_reason, "enough") && HAS(o.system_message, "hello") && !o.blocked);
    done();
    once(HOOK_POST_TOOL_USE, "Bash", SPECIFIC("PostToolUse", "\"updatedToolOutput\":{\"stdout\":\"x\"}"));
    CHECK(o.updated_output && o.updated_output->t == J_OBJ);
    done();
    once(HOOK_PERMISSION_REQUEST, "Bash", SPECIFIC("PermissionRequest",
         "\"decision\":{\"behavior\":\"deny\",\"message\":\"not now\",\"interrupt\":true}"));
    CHECK(o.decision == HOOK_DENY && o.stop && HAS(o.decision_reason, "not now"));
    done();
    once(HOOK_PERMISSION_REQUEST, "Bash", "exit 2");
    CHECK(o.decision == HOOK_NO_DECISION);
    done();

    /* not an answer */
    static const char *const BAD[] = {
        "echo '{\"continue\": no}'", "echo '{\"continue\":\"no\"}'", "echo '{\"decision\":\"maybe\"}'",
        SPECIFIC("PostToolUse", "\"additionalContext\":\"wrong event\""),
        "echo '{\"hookSpecificOutput\":{\"additionalContext\":\"no name\"}}'",
        "echo '{\"a\":1}'; echo '{\"systemMessage\":\"two objects\"}'", NULL };
    for (int i = 0; BAD[i]; i++) {
        once(HOOK_USER_PROMPT_SUBMIT, NULL, BAD[i]);
        if (o.failed != 1 || !HAS(o.errors, "hook JSON output") || o.context || o.system_message) {
            fprintf(stderr, "FAIL accepted: %s\n", BAD[i]); fails++;
        }
        done();
    }
    /* plain text is context for the events that take it */
    static const char *const PLAIN[] = { "echo branch main", "echo '[1]'; echo branch main",
                                         "echo '{\"a\":1}'; echo '{\"branch main\":2}'", NULL };
    for (int i = 0; PLAIN[i]; i++) {
        once(HOOK_USER_PROMPT_SUBMIT, NULL, PLAIN[i]);
        CHECK(!o.failed && HAS(o.context, "branch main"));
        done();
    }
    /* events that nobody can answer */
    once(HOOK_NOTIFICATION, "idle_prompt", "echo '{\"continue\":false,\"systemMessage\":\"x\",\"terminalSequence\":\"\\u0007\"}'; exit 2");
    CHECK(!o.stop && !o.system_message && !o.blocked && o.terminal_sequence && !strcmp(o.terminal_sequence, "\a"));
    done();

    CHECK(hooks_terminal_sequence_ok("\033]777;notify;a;b\007") && hooks_terminal_sequence_ok("\033]0;t\033\\\a"));
    CHECK(!hooks_terminal_sequence_ok("\033[2J") && !hooks_terminal_sequence_ok("\033]52;c;AAAA\a") &&
          !hooks_terminal_sequence_ok("\033]8;;http://x\a") && !hooks_terminal_sequence_ok("\033]0;t") &&
          !hooks_terminal_sequence_ok("text") && !hooks_terminal_sequence_ok(""));
    char *r = hooks_reminder("x: ", "a</system-reminder>b<SYSTEM-reminder>");
    CHECK(HAS(r, "a&lt;/system-reminder>b&lt;SYSTEM-reminder>\n</system-reminder>"));
    free(r);

    /* a text over the cap is kept in a file */
    once(HOOK_SESSION_START, "startup", "head -c 20000 /dev/zero | tr '\\0' x; printf end");
    CHECK(o.context && strlen(o.context) < 3000 && HAS(o.context, "saved to "));
    char *at = o.context ? strstr(o.context, "/hook-output-") : NULL;
    if (at) {
        char *path = strstr(o.context, "saved to ") + 9, *end = strchr(path, ';');
        char *p = xstrndup(path, (size_t)(end - path));
        CHECK(fs_size(p) == 20003);
        free(p);
    } else CHECK(!"no file");
    done();
}

/* the services of a session, as the handlers that are no commands see them */
static char asked[4096];
static const char *answer;
static int fake_mcp(void *ud, const char *server, const char *tool, const char *args,
                    volatile int *stop, char **out, char *err, size_t errn) {
    (void)ud; (void)stop;
    snprintf(asked, sizeof asked, "%s/%s %s", server, tool, args);
    if (answer) { *out = xstrdup(answer); return 0; }
    snprintf(err, errn, "tool error");
    return -1;
}
static int fake_judge(void *ud, int agent, const char *model, const char *prompt, const char *cwd,
                      volatile int *stop, char **out, char *err, size_t errn) {
    (void)ud; (void)cwd; (void)err; (void)errn;
    snprintf(asked, sizeof asked, "%d %s %s", agent, model ? model : "-", prompt);
    while (!answer && !*stop) msleep(5);
    if (!answer) return -1;
    *out = xstrdup(answer);
    return 0;
}

static int serve(HookEvent ev, const char *handler, const char *says) {
    static const HookServices sv = { fake_mcp, fake_judge, NULL };
    char json[2048];
    snprintf(json, sizeof json, "{@%s@:[{@hooks@:[%s]}]}", hook_event_name(ev), handler);
    hooks_init(&hs);
    load(json, HOOK_SRC_USER);
    answer = says;
    asked[0] = 0;
    HookCall c = { .event = ev, .match = "Write", .cwd = dir, .services = &sv, .input = j_obj() };
    JVal *in = j_obj();
    j_obj_set(in, "file_path", j_str("/a \"b\""));
    j_obj_set(c.input, "tool_input", in);
    int rc = hooks_fire(&hs, &c, &o);
    j_free(c.input);
    return rc;
}

#define NO "{\"ok\": false, \"reason\": \"not yet\"}"
static void test_other_types(void) {
    HookEvent pre = HOOK_PRE_TOOL_USE;
    const char *mcp = "{@type@:@mcp_tool@,@server@:@s@,@tool@:@t@,@input@:{@f@:[@x ${tool_input.file_path}@,3]}}";
    CHECK(serve(pre, mcp, "{\"decision\":\"block\",\"reason\":\"found it\"}") == 1 && HAS(o.reason, "found it"));
    CHECK(!strcmp(asked, "s/t {\"f\":[\"x /a \\\"b\\\"\",3]}"));
    done();
    CHECK(serve(pre, mcp, NULL) == 0 && o.failed == 1 && HAS(o.errors, "tool error"));
    done();

    CHECK(serve(pre, "{@type@:@prompt@,@prompt@:@Costs \\\\$1? $ARGUMENTS!@,@model@:@m@}", NO) == 1);
    CHECK(!strncmp(asked, "0 m Costs $1? {\"tool_input\":", 28) && HAS(o.reason, "not yet") && o.stop);
    done();
    CHECK(serve(pre, "{@type@:@agent@,@prompt@:@Look@}", NO) == 1 && !o.stop && !strncmp(asked, "1 - Look\n\n{", 11));
    done();
    /* a yes is no permission */
    CHECK(serve(pre, "{@type@:@prompt@,@prompt@:@p@}", "{\"ok\":true}") == 0 && o.decision == HOOK_NO_DECISION);
    done();
    CHECK(serve(HOOK_STOP, "{@type@:@prompt@,@prompt@:@p@}", NO) == 1 && !o.stop);
    done();
    CHECK(serve(HOOK_STOP, "{@type@:@prompt@,@prompt@:@p@}", "{\"ok\":false,\"reason\":\"r\",\"impossible\":true}") == 0);
    done();
    CHECK(serve(HOOK_POST_TOOL_USE_FAILURE, "{@type@:@prompt@,@prompt@:@p@}", NO) == 0 && HAS(o.feedback, "not yet"));
    done();
    CHECK(serve(HOOK_PERMISSION_REQUEST, "{@type@:@prompt@,@prompt@:@p@}", NO) == 0 && o.decision == HOOK_NO_DECISION);
    done();
    CHECK(serve(pre, "{@type@:@prompt@,@prompt@:@p@}", "no idea") == 0 && o.failed == 1 && HAS(o.errors, "no idea"));
    done();
    int64_t t0 = now_ms();
    CHECK(serve(pre, "{@type@:@prompt@,@prompt@:@p@,@timeout@:1}", NULL) == 0 && HAS(o.errors, "timed out"));
    CHECK(now_ms() - t0 < 4000);
    done();

    CHECK(serve(HOOK_PRE_SKILL_SHELL_COMMAND, "{@type@:@prompt@,@prompt@:@p@}", "{\"ok\":true}") == 1 && hs.nwarnings == 1);
    CHECK(HAS(o.reason, "no \"prompt\" hook can decide") && !asked[0]);
    done();

    /* where a type has no place it is told, and does not run */
    static const char *const BAD[] = {
        "{@SessionStart@:[{@hooks@:[{@type@:@http@,@url@:@http://127.0.0.1:1/@}]}]}",
        "{@Notification@:[{@hooks@:[{@type@:@prompt@,@prompt@:@p@}]}]}",
        "{@PermissionRequest@:[{@hooks@:[{@type@:@agent@,@prompt@:@p@}]}]}",
        "{@Stop@:[{@hooks@:[{@type@:@http@,@url@:@file:///etc/passwd@}]}]}",
        "{@Stop@:[{@hooks@:[{@type@:@http@,@url@:@http://127.0.0.1:1/@,@headers@:{@a b@:@c@}}]}]}", NULL };
    for (int i = 0; BAD[i]; i++) {
        hooks_init(&hs);
        load(BAD[i], HOOK_SRC_USER);
        CHECK(hs.n == 1 && hs.h[0]->not_run && hs.nwarnings == 1);
    }
    hooks_init(&hs);
    load("{@Stop@:[{@hooks@:[{@type@:@prompt@,@prompt@:@Done?@}]}]}", HOOK_SRC_USER);
    Sb b; sb_init(&b);
    hooks_describe(&hs, &b);
    CHECK(HAS(b.s, " prompt: Done?") && !HAS(b.s, "prompt: prompt"));
    sb_free(&b);
    /* nobody there: a failure, not a block */
    CHECK(serve(pre, "{@type@:@http@,@url@:@http://127.0.0.1:1/@}", NULL) == 0 && o.failed == 1 && HAS(o.errors, "127.0.0.1"));
    done();
    CHECK(serve(pre, "{@type@:@http@,@url@:@http://127.0.0.1:1/@,@onFailure@:@block@}", NULL) == 1);
    done();
}

static void test_misbehaving(void) {
    /* 1: more input than a pipe holds, and a hook that never reads it */
    char *big = xmalloc(300001);
    memset(big, 'b', 300000);
    big[300000] = 0;
    hooks_init(&hs);
    add("PreToolUse", "", "sleep 20", ",\"timeout\":1");
    int64_t t0 = now_ms();
    fire_full(HOOK_PRE_TOOL_USE, "Bash", NULL, big);
    CHECK(now_ms() - t0 < 5000 && o.failed == 1 && HAS(o.errors, "timed out") && !o.blocked);
    done();
    /* and one that prints a lot before it reads */
    hooks_init(&hs);
    add("PreToolUse", "", "head -c 300000 /dev/zero | tr '\\0' x; cat | wc -c >&2; exit 2", ",\"timeout\":15");
    t0 = now_ms();
    CHECK(fire_full(HOOK_PRE_TOOL_USE, "Bash", NULL, big) == 1 && now_ms() - t0 < 10000);
    CHECK(HAS(o.reason, "300"));
    done();
    free(big);

    /* 2: the turn is cancelled */
    hooks_init(&hs);
    add("PreToolUse", "", "sleep 20", "");
    volatile int cancel = 1;
    t0 = now_ms();
    fire_full(HOOK_PRE_TOOL_USE, "Bash", &cancel, NULL);
    CHECK(now_ms() - t0 < 3000 && !o.failed && !o.blocked);
    done();

    /* 3: what the hook leaves running does not change its verdict */
    t0 = now_ms();
    CHECK(once(HOOK_PRE_TOOL_USE, "Bash", "echo denied >&2; sleep 15 & exit 2") == 1);
    CHECK(now_ms() - t0 < 5000 && HAS(o.reason, "denied"));
    done();
    t0 = now_ms();
    CHECK(once(HOOK_PRE_TOOL_USE, "Bash", "sleep 15 >/dev/null 2>&1 & exit 0") == 0 && now_ms() - t0 < 5000);
    done();
    /* only stderr is still held: the answer is complete */
    t0 = now_ms();
    CHECK(once(HOOK_PRE_TOOL_USE, "Bash", "exec 1<&-; sleep 15 & exit 0") == 0 && now_ms() - t0 < 5000);
    done();
    /* an "allow" from a hook whose output is still open is not believed */
    CHECK(once(HOOK_PRE_TOOL_USE, "Bash", "sleep 13 & " SPECIFIC("PreToolUse", "\"permissionDecision\":\"allow\"")) == 1);
    CHECK(HAS(o.reason, "refusing to honor the suspect capture"));
    done();

    /* 4: a hook that cannot start is a failure, and may block */
    hooks_init(&hs);
    add("PreToolUse", "", "/no/such/program", ",\"args\":[]");
    CHECK(fire(HOOK_PRE_TOOL_USE, "Bash") == 0 && o.failed == 1 && HAS(o.errors, "cannot start /no/such/program"));
    done();
    hooks_init(&hs);
    add("PreToolUse", "", "/no/such/program", ",\"args\":[],\"onFailure\":\"block\"");
    CHECK(fire(HOOK_PRE_TOOL_USE, "Bash") == 1 && HAS(o.reason, "failed; blocking because onFailure is \"block\""));
    done();
    hooks_init(&hs);
    add("PreToolUse", "", "sleep 9", ",\"timeout\":1,\"onFailure\":\"block\"");
    CHECK(fire(HOOK_PRE_TOOL_USE, "Bash") == 1 && HAS(o.reason, "timed out; blocking"));
    done();
    hooks_init(&hs);
    add("Stop", "", "exit 1", ",\"onFailure\":\"block\"");
    CHECK(fire(HOOK_STOP, NULL) == 0);
    done();

    /* 5: no pipe of a hook stays open in another one, no terminal either */
    hooks_init(&hs);
    for (int i = 0; i < 6; i++) {
        char *c = xstrdupf(": %d; sleep 0.3; for f in /dev/fd/*; do n=${f##*/}; [ $n -gt 9 ] && "
                           "[ -p $f ] && echo leaked >&2 && exit 2; done; (: < /dev/tty) 2>/dev/null && "
                           "echo tty >&2 && exit 2; exit 0", i);
        add("PreToolUse", "", c, "");
        free(c);
    }
    /* a pipe that nobody marked: what macOS shows for a moment, and some callers for good */
    int keep[12], open_pipe[2];
    for (int i = 0; i < 12; i++) keep[i] = open("/dev/null", O_RDONLY | O_CLOEXEC);
    CHECK(pipe(open_pipe) == 0);
    CHECK(fire(HOOK_PRE_TOOL_USE, "Bash") == 0 && o.ran == 6 && !o.failed);
    close(open_pipe[0]); close(open_pipe[1]);
    if (o.reason) fprintf(stderr, "%s\n", o.reason);
    for (int i = 0; i < 12; i++) close(keep[i]);
    done();
}

static void test_side_by_side(void) {
    hooks_init(&hs);
    for (int i = 0; i < 5; i++) {
        char *c = xstrdupf("sleep 1; echo r%d", i);
        add("UserPromptSubmit", "", c, "");
        free(c);
    }
    int64_t t0 = now_ms();
    fire(HOOK_USER_PROMPT_SUBMIT, NULL);
    CHECK(now_ms() - t0 < 3500 && o.ran == 5 && HAS(o.context, "r0\nr1\nr2\nr3\nr4"));
    done();
    /* a blocking one does not keep the others from running */
    hooks_init(&hs);
    add("PreToolUse", "", "exit 2", "");
    add("PreToolUse", "", "touch other", "");
    CHECK(fire(HOOK_PRE_TOOL_USE, "Bash") == 1 && o.ran == 2 && fs_exists(in_dir("other")));
    done();
    /* the same handler in two files runs once */
    hooks_init(&hs);
    static const char ONE[] = "{@Stop@:[{@hooks@:[{@type@:@command@,@command@:@echo x >> count@}]}]}";
    load(ONE, HOOK_SRC_USER);
    load(ONE, HOOK_SRC_EXPLICIT);
    fire(HOOK_STOP, NULL);
    CHECK(hs.n == 2 && o.ran == 1 && fs_size(in_dir("count")) == 2);
    done();
}

static int only_git(void *ud, const char *rule) { (void)ud; return !strcmp(rule, "Bash(git *)"); }

static void test_fields(void) {
    /* exec form: no shell, one argument each */
    hooks_init(&hs);
    add("SessionStart", "", "printf", ",\"args\":[\"%s|\",\"$HOME x\",\"${CLAUDE_PROJECT_DIR}/a\"]");
    fire(HOOK_SESSION_START, "startup");
    char *want = xstrdupf("$HOME x|%s/a|", dir);
    CHECK(o.context && !strcmp(o.context, want));
    free(want);
    done();
    /* "if" */
    hooks_init(&hs);
    add("PreToolUse", "", "exit 2", ",\"if\":\"Bash(git *)\"");
    HookCall c = { .event = HOOK_PRE_TOOL_USE, .match = "Bash", .cwd = dir, .input = j_obj(), .condition = only_git };
    CHECK(hooks_fire(&hs, &c, &o) == 1);
    done();
    hooks_init(&hs);
    add("PreToolUse", "", "exit 2", ",\"if\":\"Bash(rm *)\"");
    CHECK(hooks_fire(&hs, &c, &o) == 0 && o.ran == 0);
    done();
    c.match = "Agent";
    c.condition = NULL;
    hooks_init(&hs);
    add("PreToolUse", "Task", "exit 2", ",\"statusMessage\":\"Looking\"");
    CHECK(hooks_status_message(&hs, &c) && !strcmp(hooks_status_message(&hs, &c), "Looking"));
    CHECK(hooks_fire(&hs, &c, &o) == 1);        /* the name it had before */
    done();
    j_free(c.input);
    hooks_init(&hs);
    add("Stop", "", "exit 2", ",\"if\":\"Bash(git *)\"");
    CHECK(fire(HOOK_STOP, NULL) == 0 && o.ran == 0 && hs.nwarnings == 1);
    done();
}

static void test_trust_and_env(void) {
    unsetenv("FDX_TRUST_PROJECT_HOOKS");
    static const char ENV[] = "{@SessionStart@:[{@hooks@:[{@type@:@command@,@command@:"
        "@echo $CLAUDE_PROJECT_DIR ${FDX_TEST_API_KEY:-unset}@}]}]}";
    hooks_init(&hs);
    load(ENV, HOOK_SRC_PROJECT);
    load(ENV, HOOK_SRC_LOCAL);
    setenv("FDX_TEST_API_KEY", "super-secret", 1);
    fire(HOOK_SESSION_START, "startup");
    CHECK(o.ran == 0 && o.untrusted == 2 && !o.context);
    done();
    Sb b; sb_init(&b);
    hooks_describe(&hs, &b);
    CHECK(HAS(b.s, "[project] - untrusted, not run"));
    sb_free(&b);
    hs.trust_project = 1;
    fire(HOOK_SESSION_START, "startup");
    char *want = xstrdupf("%s unset", dir);
    CHECK(o.ran == 1 && o.context && !strcmp(o.context, want));
    free(want);
    done();
    unsetenv("FDX_TEST_API_KEY");
    hs.trust_project = 0;
    setenv("FDX_TRUST_PROJECT_HOOKS", "1", 1);
    fire(HOOK_SESSION_START, "startup");
    CHECK(o.ran == 1);
    done();
    unsetenv("FDX_TRUST_PROJECT_HOOKS");
}

static char *wait_async(void) {
    char *t = NULL;
    for (int i = 0; i < 100 && !(t = hooks_take_async()); i++) msleep(50);
    return t;
}

static void note_detached(void *ud, HookOutcome *oc) {
    __atomic_store_n((int *)ud, oc->ran, __ATOMIC_SEQ_CST);
}

static void test_background(void) {
    hooks_init(&hs);
    add("PostToolUse", "", "sleep 0.5; echo noise; " SPECIFIC("PostToolUse", "\"additionalContext\":\"tests pass\"")
        "; exit 2", ",\"async\":true");
    int64_t t0 = now_ms();
    CHECK(fire(HOOK_POST_TOOL_USE, "Write") == 0 && now_ms() - t0 < 400 && !o.context && !o.feedback);
    done();
    char *t = wait_async();
    CHECK(t && !strcmp(t, "tests pass") && !hooks_async_wake());
    free(t);
    hooks_init(&hs);
    add("PostToolUse", "", "echo deploy broke >&2; exit 2", ",\"asyncRewake\":true");
    fire(HOOK_POST_TOOL_USE, "Write");
    done();
    for (int i = 0; i < 100 && !hooks_async_wake(); i++) msleep(50);
    CHECK(hooks_async_wake());
    t = hooks_take_async();
    CHECK(HAS(t, "deploy broke") && !hooks_async_wake());
    free(t);

    int ran = 0;
    hooks_init(&hs);
    add("StopFailure", "rate_limit", "touch detached", "");
    HookCall c = { .event = HOOK_STOP_FAILURE, .match = "rate_limit", .cwd = dir, .input = j_obj() };
    hooks_fire_detached(&hs, &c, note_detached, &ran);
    for (int i = 0; i < 100 && !__atomic_load_n(&ran, __ATOMIC_SEQ_CST); i++) msleep(50);
    CHECK(ran == 1 && fs_exists(in_dir("detached")));

    /* the end of the session does not wait, and leaves nothing behind */
    hooks_init(&hs);
    add("SessionEnd", "", "sleep 20; touch late", "");
    t0 = now_ms();
    fire(HOOK_SESSION_END, "other");
    CHECK(now_ms() - t0 < 4000 && o.failed == 1);
    done();
    add("PostToolUse", "", "touch started; sleep 2; touch survived", ",\"async\":true");
    fire(HOOK_POST_TOOL_USE, "Write");
    done();
    for (int i = 0; i < 100 && !fs_exists(in_dir("started")); i++) msleep(20);
    hooks_kill_all();
    msleep(2500);
    CHECK(!fs_exists(in_dir("survived")));
}

static HookScope *scope(const char *json, HookScopeKind kind, HookSource src) {
    JVal *v = j_parse(json, strlen(json));
    HookScope *sc = hooks_scope(v, kind, "check", src, NULL);
    j_free(v);
    return sc;
}

/* how often the file has got a line, after one event with these scopes */
static size_t fire_in(HookScope *agent, HookScope *skills, HookEvent ev, const char *match) {
    HookCall c = { .event = ev, .match = match, .cwd = dir, .input = j_obj(), .scopes = { agent, skills } };
    HookOutcome out;
    hooks_fire(&hs, &c, &out);
    hooks_outcome_free(&out);
    j_free(c.input);
    size_t n = 0, len = 0;
    char *text = NULL;
    if (fs_read_file(in_dir("ran"), &text, &len) == 0) for (size_t i = 0; i < len; i++) n += text[i] == '\n';
    free(text);
    unlink(in_dir("ran"));
    return n;
}

#define ONE(ev, cmd, more) "{\"" ev "\":[{\"hooks\":[{\"type\":\"command\",\"command\":\"" cmd "\"" more "}]}]}"

/* hooks of skills and agents, beside those of the settings */
static void test_scopes(void) {
    hooks_init(&hs);
    HookScope *none[2] = { NULL, NULL };
    CHECK(!hooks_wanted_with(&hs, none, HOOK_PRE_TOOL_USE));
    HookScope *a = scope(ONE("PreToolUse", "echo a >> ran", ""), HOOKS_OF_SKILL, HOOK_SRC_USER);
    HookScope *b = scope(ONE("PreToolUse", "echo b >> ran", ",\"once\":true"), HOOKS_OF_SKILL, HOOK_SRC_USER);
    HookScope *with[2] = { NULL, b };
    CHECK(hooks_wanted_with(&hs, with, HOOK_PRE_TOOL_USE) && !hooks_wanted_with(&hs, with, HOOK_STOP));
    a->next = b;
    CHECK(fire_in(NULL, a, HOOK_PRE_TOOL_USE, "Bash") == 2);
    CHECK(fire_in(NULL, a, HOOK_PRE_TOOL_USE, "Bash") == 1);        /* the second one was for once */
    CHECK(!hooks_wanted_with(&hs, with, HOOK_PRE_TOOL_USE));
    CHECK(fire_in(NULL, NULL, HOOK_PRE_TOOL_USE, "Bash") == 0);
    a->gone = 1;
    CHECK(fire_in(NULL, a, HOOK_PRE_TOOL_USE, "Bash") == 0);
    /* one that fails or blocks stays; an agent's knows no "once" */
    b = scope(ONE("PreToolUse", "echo b >> ran; exit 1", ",\"once\":true"), HOOKS_OF_SKILL, HOOK_SRC_USER);
    CHECK(fire_in(NULL, b, HOOK_PRE_TOOL_USE, "Bash") + fire_in(NULL, b, HOOK_PRE_TOOL_USE, "Bash") == 2);
    b = scope(ONE("PreToolUse", "echo b >> ran; exit 2", ",\"once\":true"), HOOKS_OF_SKILL, HOOK_SRC_USER);
    CHECK(fire_in(NULL, b, HOOK_PRE_TOOL_USE, "Bash") + fire_in(NULL, b, HOOK_PRE_TOOL_USE, "Bash") == 2);
    b = scope(ONE("PreToolUse", "echo b >> ran", ",\"once\":true"), HOOKS_OF_AGENT, HOOK_SRC_USER);
    CHECK(fire_in(b, NULL, HOOK_PRE_TOOL_USE, "Bash") + fire_in(b, NULL, HOOK_PRE_TOOL_USE, "Bash") == 2);
    /* what a subagent does at its end */
    b = scope(ONE("Stop", "echo b >> ran", ""), HOOKS_OF_AGENT, HOOK_SRC_USER);
    CHECK(fire_in(b, NULL, HOOK_SUBAGENT_STOP, "check") == 1 && fire_in(b, NULL, HOOK_STOP, NULL) == 0);
    b = scope(ONE("Stop", "echo b >> ran", ""), HOOKS_OF_MAIN_AGENT, HOOK_SRC_USER);
    CHECK(fire_in(b, NULL, HOOK_STOP, NULL) == 1);
    /* the settings have a say: a project's need trust, and all can be off */
    b = scope(ONE("Stop", "echo b >> ran", ""), HOOKS_OF_SKILL, HOOK_SRC_PROJECT);
    CHECK(fire_in(NULL, b, HOOK_STOP, NULL) == 0);
    hs.trust_project = 1;
    CHECK(fire_in(NULL, b, HOOK_STOP, NULL) == 1);
    add("Stop", "", "echo b >> ran", "");                           /* the same one: it runs once */
    CHECK(fire_in(NULL, b, HOOK_STOP, NULL) == 1);
    hs.disabled = 1;
    CHECK(fire_in(NULL, b, HOOK_STOP, NULL) == 0);
    hooks_init(&hs);
    Sb text; sb_init(&text);
    hooks_describe_scopes(&hs, scope(ONE("Stop", "echo b", ",\"once\":true"), HOOKS_OF_SKILL, HOOK_SRC_USER), &text);
    CHECK(HAS(text.s, "Hooks of the skill check") && HAS(text.s, "command: echo b (once)"));
    sb_free(&text);
}

int main(void) {
    snprintf(dir, sizeof dir, "/tmp/fdx-test-hooks-XXXXXX");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    test_matcher();
    test_settings();
    test_exit_codes();
    test_answers();
    test_other_types();
    test_misbehaving();
    test_side_by_side();
    test_fields();
    test_trust_and_env();
    test_background();
    test_scopes();

    size_t n = 0;
    char **left = fs_list_dir(dir, &n);
    for (size_t i = 0; i < n; i++) unlink(in_dir(left[i]));
    fs_free_list(left, n);
    CHECK(rmdir(dir) == 0);
    if (fails == 0) { printf("test_hooks: OK\n"); return 0; }
    return 1;
}
