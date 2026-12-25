/* fdx - tests/test_checkpoint.c
 *
 * What /rewind knows of files (src/agent/checkpoint.h): a file edited in two
 * turns goes back to the start of either, commands of a turn are part of it,
 * and what was changed outside of fdx, and links, are left alone. */
#include "../src/agent/checkpoint.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char dir[] = "/tmp/fdx-test-checkpoint-XXXXXX";
static FileSteps st;

static const char *at(const char *name) {
    static char path[4][256];
    static int k;
    k = (k + 1) % 4;
    snprintf(path[k], sizeof path[k], "%s/%s", dir, name);
    return path[k];
}

static void put(const char *name, const char *text) { CHECK(fs_write_file(at(name), text, strlen(text)) == 0); }

static int has(const char *name, const char *text) {
    char *now = NULL;
    size_t n = 0;
    int there = fs_read_file(at(name), &now, &n) == 0;
    int ok = text ? there && !strcmp(now, text) : !there;
    free(now);
    return ok;
}

/* The Write tool; NULL deletes. */
static void tool(const char *name, const char *text) {
    char *before = NULL;
    size_t n = 0;
    fs_read_file(at(name), &before, &n);
    if (text) put(name, text);
    else unlink(at(name));
    steps_add(&st, at(name), before, n, text, text ? strlen(text) : 0);
    free(before);
}

static void begin(int msg) { steps_sync(&st, 1); steps_turn(&st, msg); }
static void end(void) { steps_sync(&st, 0); }

static int state_of(int msg, const char *name) {
    size_t n = 0;
    RestoreFile *f = steps_plan(&st, msg, &n);
    int s = -1;
    for (size_t i = 0; i < n; i++) if (!strcmp(f[i].path, at(name))) s = (int)f[i].state;
    restore_files_free(f, n);
    return s;
}

static void back_to(int msg) {
    size_t n = 0;
    RestoreFile *f = steps_plan(&st, msg, &n);
    steps_restore(&st, msg, f, n);
    restore_files_free(f, n);
}

static void three_turns(void) {
    steps_free(&st);
    put("a", "a0");
    unlink(at("new"));
    begin(1); tool("a", "a1"); end();
    begin(4); tool("a", "a2"); tool("a", "a3"); tool("new", "n"); end();
    begin(7); end();
}

int main(void) {
    CHECK(mkdtemp(dir) != NULL);

    three_turns();
    CHECK(steps_changed(&st, 1) == 1 && steps_changed(&st, 4) == 2 && steps_changed(&st, 7) == 0);
    CHECK(state_of(7, "a") == -1 && state_of(4, "a") == RESTORE_YES);
    CHECK(has("a", "a3"));                     /* a plan changes nothing */
    back_to(4);
    CHECK(has("a", "a1") && has("new", NULL));
    CHECK(state_of(4, "a") == -1);
    back_to(1);
    CHECK(has("a", "a0"));

    three_turns();
    back_to(1);
    CHECK(has("a", "a0") && has("new", NULL));

    /* a command in a later turn, and one after the edit */
    three_turns();
    begin(9); put("a", "by a command"); end();
    CHECK(steps_changed(&st, 9) == 1);
    back_to(9);
    CHECK(has("a", "a3"));
    begin(11); tool("a", "a4"); put("a", "formatted"); end();
    back_to(11);
    CHECK(has("a", "a3"));

    /* changed outside of fdx: now, or between two turns */
    three_turns();
    put("a", "my own words");
    CHECK(state_of(4, "a") == RESTORE_OUTSIDE && state_of(4, "new") == RESTORE_YES);
    back_to(4);
    CHECK(has("a", "my own words") && has("new", NULL));
    begin(9); tool("a", "a5"); end();
    CHECK(state_of(1, "a") == RESTORE_OUTSIDE);
    back_to(9);                                /* that far it is known */
    CHECK(has("a", "my own words"));
    CHECK(state_of(1, "a") == RESTORE_OUTSIDE);
    put("a", "same size !!");
    begin(12); tool("a", "a6"); end();
    unlink(at("a"));
    CHECK(state_of(12, "a") == RESTORE_OUTSIDE);
    back_to(12);
    CHECK(has("a", NULL));

    /* a deleted file, in a folder that is gone as well */
    steps_free(&st);
    CHECK(mkdir(at("sub"), 0755) == 0);
    put("sub/x", "x0");
    begin(1); tool("sub/x", NULL); CHECK(rmdir(at("sub")) == 0); end();
    back_to(1);
    CHECK(has("sub/x", "x0"));

    /* links */
    steps_free(&st);
    put("real", "r0");
    CHECK(symlink(at("real"), at("link")) == 0);
    begin(1); tool("link", "r1"); end();
    CHECK(state_of(1, "link") == RESTORE_LINK);
    back_to(1);
    CHECK(has("real", "r1"));

    /* the oldest checkpoints are forgotten */
    steps_free(&st);
    put("a", "0");
    for (int i = 1; i <= CHECKPOINTS_MAX + 2; i++) {
        char text[16];
        snprintf(text, sizeof text, "%d", i);
        begin(i); tool("a", text); end();
    }
    CHECK(!steps_is_turn(&st, 2) && steps_is_turn(&st, 3));
    back_to(3);
    CHECK(has("a", "2"));
    steps_forget_turns(&st, 3);
    CHECK(st.nturns == 0);
    steps_free(&st);

    static const char *const MADE[] = { "a", "new", "sub/x", "real", "link" };
    for (size_t i = 0; i < sizeof MADE / sizeof MADE[0]; i++) unlink(at(MADE[i]));
    rmdir(at("sub"));
    rmdir(dir);
    if (fails == 0) { printf("test_checkpoint: OK\n"); return 0; }
    printf("test_checkpoint: %d FAILURES\n", fails);
    return 1;
}
