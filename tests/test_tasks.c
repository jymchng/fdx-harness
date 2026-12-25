/* fdx - tests/test_tasks.c: the task list behind TaskCreate, TaskGet, TaskList
 * and TaskUpdate (src/agent/tasks.c), and what the screen makes of it. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/agent/tasks.h"
#include "../src/ux.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static JVal *list;

/* One call: does the answer hold `want`, and did it fail as expected? */
static TaskResult call(const char *tool, const char *args, int failed, const char *want) {
    JVal *in = j_parse(args, strlen(args));
    TaskResult r = tasks_call(list, tool, in);
    if (r.failed != failed || !strstr(r.said, want)) {
        fprintf(stderr, "FAIL %s %s: failed %d, said \"%s\", not \"%s\"\n", tool, args, r.failed, r.said, want);
        fails++;
    }
    CHECK(!failed || !r.changed);
    free(r.said);
    r.said = NULL;
    j_free(in);
    return r;
}

static void fresh(const char *json) {
    j_free(list);
    list = j_parse(json, strlen(json));
}

static void test_life(void) {
    fresh("[]");
    call("TaskList", "{}", 0, "No tasks");
    TaskResult r = call("TaskCreate", "{\"subject\":\"Read\",\"description\":\"all of it\",\"metadata\":{\"a\":1,\"b\":2}}", 0,
                        "Task #1 created: Read");
    CHECK(r.changed && r.created && !r.completed);
    call("TaskCreate", "{\"subject\":\"Write\",\"description\":\"\"}", 0, "#2");
    call("TaskCreate", "{\"description\":\"no subject\"}", 1, "subject is missing");
    call("TaskGet", "{\"taskId\":\"1\"}", 0, "Description: all of it");
    call("TaskGet", "{\"taskId\":2}", 0, "Task #2: Write");           /* models write numbers, too */
    call("TaskGet", "{\"taskId\":\"#2\"}", 0, "Status: pending");
    call("TaskGet", "{\"taskId\":\"9\"}", 1, "Task #9 not found");
    call("TaskGet", "{}", 1, "not found");
    r = call("TaskUpdate", "{\"taskId\":\"1\",\"status\":\"in_progress\",\"owner\":\"ada\"}", 0, "now in_progress, owner");
    CHECK(r.changed && !r.completed);
    call("TaskList", "{}", 0, "#1 [in_progress] Read (ada)\n#2 [pending] Write");
    r = call("TaskUpdate", "{\"taskId\":\"1\",\"status\":\"completed\"}", 0, "now completed");
    CHECK(r.completed != NULL);
    r = call("TaskUpdate", "{\"taskId\":\"1\",\"status\":\"completed\"}", 0, "nothing is different");
    CHECK(!r.completed);                                               /* no hook a second time */
    call("TaskUpdate", "{\"taskId\":\"1\",\"status\":\"done\"}", 1, "not done");
    call("TaskUpdate", "{\"taskId\":\"1\",\"metadata\":{\"a\":null,\"c\":3}}", 0, "metadata");
    call("TaskGet", "{\"taskId\":\"1\"}", 0, "Metadata: {\"b\":2,\"c\":3}");
}

static void test_dependencies(void) {
    fresh("[]");
    for (int i = 0; i < 4; i++) call("TaskCreate", "{\"subject\":\"t\",\"description\":\"d\"}", 0, "created");
    call("TaskUpdate", "{\"taskId\":\"2\",\"addBlockedBy\":[\"1\"],\"addBlocks\":[\"3\"]}", 0, "waits for #1, blocks #3");
    call("TaskGet", "{\"taskId\":\"2\"}", 0, "Blocked by: #1\nBlocks: #3");
    call("TaskUpdate", "{\"taskId\":\"1\",\"addBlockedBy\":[\"3\"]}", 1, "wait for each other");
    call("TaskUpdate", "{\"taskId\":\"3\",\"addBlocks\":[\"1\"]}", 1, "wait for each other");
    call("TaskUpdate", "{\"taskId\":\"4\",\"addBlocks\":[\"4\"]}", 1, "wait for each other");
    call("TaskUpdate", "{\"taskId\":\"4\",\"subject\":\"new\",\"addBlockedBy\":[\"1\",\"77\"]}", 1, "#77 not found");
    call("TaskGet", "{\"taskId\":\"4\"}", 0, "Task #4: t\nStatus: pending");   /* nothing was half done */
    call("TaskList", "{}", 0, "#3 [pending] t [blocked by #2]");
    call("TaskUpdate", "{\"taskId\":\"2\",\"status\":\"completed\"}", 0, "completed");
    call("TaskList", "{}", 0, "#3 [pending] t\n");
    call("TaskUpdate", "{\"taskId\":\"4\",\"status\":\"deleted\"}", 0, "deleted");
    call("TaskGet", "{\"taskId\":\"4\"}", 1, "not found");
    call("TaskCreate", "{\"subject\":\"t\",\"description\":\"d\"}", 0, "#5");      /* no number twice */
    call("TaskUpdate", "{\"taskId\":\"1\",\"status\":\"deleted\"}", 0, "deleted");
    call("TaskUpdate", "{\"taskId\":\"5\",\"status\":\"deleted\"}", 0, "deleted");
    call("TaskCreate", "{\"subject\":\"t\",\"description\":\"d\"}", 0, "#6");
    char *all = j_dump(list);
    CHECK(!strstr(all, "\"blockedBy\":[\"1\"]"));
    free(all);
}

/* What TodoWrite wrote is the same list. */
static void test_of_todowrite(void) {
    fresh("[{\"content\":\"one\",\"status\":\"completed\"},{\"content\":\"two\",\"status\":\"pending\"}]");
    call("TaskList", "{}", 0, "#1 [completed] one\n#2 [pending] two");
    call("TaskUpdate", "{\"taskId\":\"2\",\"status\":\"completed\"}", 0, "completed");
}

static void test_one_set(void) {
    unsetenv("CLAUDE_CODE_ENABLE_TASKS");
    CHECK(tasks_offered("TaskCreate") && !tasks_offered("TodoWrite") && tasks_offered("Read"));
    setenv("CLAUDE_CODE_ENABLE_TASKS", "0", 1);
    CHECK(!tasks_offered("TaskUpdate") && tasks_offered("TodoWrite") && tasks_offered("Read"));
    setenv("CLAUDE_CODE_ENABLE_TASKS", "1", 1);
    CHECK(tasks_offered("TaskList") && !tasks_offered("TodoWrite"));
    unsetenv("CLAUDE_CODE_ENABLE_TASKS");
}

static void test_shown(void) {
    fresh("[]");
    for (int i = 0; i < 8; i++) call("TaskCreate", "{\"subject\":\"step\",\"description\":\"d\",\"activeForm\":\"stepping\"}", 0, "created");
    size_t v[5];
    CHECK(ux_todo_pick(list, 5, v) == 5 && v[0] == 0 && v[4] == 4);
    for (int i = 1; i < 7; i++) {
        char a[80];
        snprintf(a, sizeof a, "{\"taskId\":\"%d\",\"status\":\"completed\"}", i);
        call("TaskUpdate", a, 0, "completed");
    }
    call("TaskUpdate", "{\"taskId\":\"8\",\"status\":\"in_progress\",\"addBlockedBy\":[\"1\",\"7\"]}", 0, "in_progress");
    /* the open ones and those finished last */
    CHECK(ux_todo_pick(list, 5, v) == 5 && v[0] == 3 && v[1] == 4 && v[2] == 5 && v[3] == 6 && v[4] == 7);
    char *t = ux_todo_line(list, 7);
    CHECK(!strcmp(t, "◐ #8 stepping · waits for #7"));
    free(t);
    fresh("[]");
    CHECK(ux_todo_pick(list, 5, v) == 0);
}

int main(void) {
    test_life();
    test_dependencies();
    test_of_todowrite();
    test_one_set();
    test_shown();
    j_free(list);
    if (fails) { fprintf(stderr, "%d FAILED\n", fails); return 1; }
    puts("ALL TASK TESTS PASSED");
    return 0;
}
