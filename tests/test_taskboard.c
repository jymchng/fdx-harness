/* fdx - tests/test_taskboard.c
 * Execution Engine PRD 7.2: task states, dependency tracking with cycle
 * prevention, assignment, priority ordering. */
#include "../src/engine/engine.h"
#include "../src/util.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    TaskBoard b;
    tb_init(&b);

    /* creation + ids */
    EngineTask *t1 = tb_add(&b, "Implement auth", "add auth module", "src/auth.c", 0);
    EngineTask *t2 = tb_add(&b, "Implement logging", "add logging", "src/log.c", 1);
    EngineTask *t3 = tb_add(&b, "Run build", "build and test", "", 2);
    CHECK(t1 && t2 && t3);
    CHECK(strcmp(t1->id, "task-001") == 0);
    CHECK(strcmp(t2->id, "task-002") == 0);
    CHECK(t1->state == TK_READY);
    CHECK(t1->assignee == -1);

    /* dependency wiring */
    CHECK(tb_dep_add(&b, t3->id, t1->id) == 0);
    CHECK(tb_dep_add(&b, t3->id, t2->id) == 0);
    CHECK(tb_deps_satisfied(&b, t3->id) == 0);       /* deps not completed */
    CHECK(tb_dep_add(&b, t1->id, t3->id) == -2);     /* circular dependency blocked */
    CHECK(tb_dep_add(&b, t1->id, "task-999") == -1); /* unknown dep */

    /* scheduling order: only t1/t2 are ready (t3 blocked by deps) */
    EngineTask *n = tb_next_ready(&b);
    CHECK(n && strcmp(n->id, "task-001") == 0);      /* priority 0 first */

    /* assignment + state machine */
    CHECK(tb_assign(&b, t1->id, 42) == 0);
    CHECK(t1->state == TK_ASSIGNED && t1->assignee == 42);
    CHECK(tb_set_state(&b, t1->id, TK_IN_PROGRESS, NULL) == 0);
    CHECK(tb_set_state(&b, t1->id, TK_COMPLETED, "done by coder-1") == 0);
    CHECK(t1->result && strcmp(t1->result, "done by coder-1") == 0);
    CHECK(tb_deps_satisfied(&b, t3->id) == 0);       /* t2 still open */

    CHECK(tb_set_state(&b, t2->id, TK_COMPLETED, NULL) == 0);
    CHECK(tb_deps_satisfied(&b, t3->id) == 1);
    n = tb_next_ready(&b);
    CHECK(n && strcmp(n->id, "task-003") == 0);      /* now schedulable */

    /* duplicate dep is a no-op */
    CHECK(tb_dep_add(&b, t3->id, t1->id) == 0);
    CHECK(t3->ndeps == 2);

    /* cancel */
    CHECK(tb_cancel(&b, t3->id) == 0);
    CHECK(t3->state == TK_CANCELLED);
    CHECK(tb_next_ready(&b) == NULL);

    /* JSON serialization */
    JVal *arr = tb_list_json(&b);
    CHECK(j_arr_len(arr) == 3);
    JVal *first = j_arr_get(arr, 0);
    CHECK(strcmp(j_as_str(j_obj_get(first, "task_id"), ""), "task-001") == 0);
    CHECK(strcmp(j_as_str(j_obj_get(first, "status"), ""), "COMPLETED") == 0);
    j_free(arr);

    tb_free(&b);
    if (fails == 0) printf("test_taskboard: ALL PASSED\n");
    else printf("test_taskboard: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}
