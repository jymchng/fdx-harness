/* fdx - tests/test_notebook.c: .ipynb cell editing. */
#include "../src/notebook.h"
#include "../src/ipc/json.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char path[256], msg[256];

/* As Jupyter writes it. The numbers and the NUL would not survive a trip
 * through the JSON model. */
#define HEAD "{\n \"cells\": [\n"
#define C1_HEAD "  {\n   \"cell_type\": \"code\",\n"
#define C1(count, outputs, source) C1_HEAD "   \"execution_count\": " count ",\n   \"id\": \"c1\",\n" \
    "   \"metadata\": {\"source\": 1, \"r\": 0.1},\n   \"outputs\": " outputs ",\n   \"source\": " source "\n  }"
#define M1 "  {\n   \"cell_type\": \"markdown\",\n   \"id\": \"m1\",\n   \"metadata\": {},\n" \
    "   \"source\": [\n    \"# \\\"T\\\" ] }\"\n   ]\n  }"
#define TAIL "\n ],\n \"metadata\": {\"n\": 12345678901234567890, \"s\": \"a\\u0000b\"},\n" \
    " \"nbformat\": 4,\n \"nbformat_minor\": 5\n}\n"
#define OLD_C1 C1("7", "[{\"output_type\": \"stream\", \"text\": [\"]\\n\"]}]", "[\n    \"print(1)\"\n   ]")

static void put(const char *text) { CHECK(fs_write_file(path, text, strlen(text)) == 0); }
static char *get(void) {
    char *data = NULL; size_t len = 0;
    return fs_read_file(path, &data, &len) == 0 && data ? data : xstrdup("");
}
/* the file is exactly this */
static void is(const char *want, int line) {
    char *got = get();
    if (strcmp(got, want)) {
        fprintf(stderr, "FAIL line %d (%s)\n--- got\n%s\n--- want\n%s\n", line, msg, got, want);
        fails++;
    }
    JVal *v = j_parse(got, strlen(got));
    if (!v) { fprintf(stderr, "FAIL line %d: not JSON\n", line); fails++; }
    j_free(v);
    free(got);
}
#define IS(want) is(want, __LINE__)
#define EDIT(id, at, src, type, mode) notebook_edit(path, id, at, src, type, mode, msg, sizeof msg)

static void test_replace(void) {
    const char *nb = HEAD OLD_C1 ",\n" M1 TAIL;
    put(nb);
    CHECK(EDIT("c1", -1, "a = \"x\"\nb", NULL, NULL) == 0);
    IS(HEAD C1("null", "[]", "[\n    \"a = \\\"x\\\"\\n\",\n    \"b\"\n   ]") ",\n" M1 TAIL);
    put(nb);
    CHECK(EDIT(NULL, 1, "", "markdown", "replace") == 0);
    IS(HEAD OLD_C1 ",\n" "  {\n   \"cell_type\": \"markdown\",\n   \"id\": \"m1\",\n   \"metadata\": {},\n"
       "   \"source\": []\n  }" TAIL);
    /* compact files stay compact; a source may be one string */
    put("{\"cells\":[{\"cell_type\":\"raw\",\"source\":\"x\",\"metadata\":{}}],\"nbformat\":4,\"nbformat_minor\":4}");
    CHECK(EDIT("", 0, "l1\nl2\n", "", "") == 0);
    IS("{\"cells\":[{\"cell_type\":\"raw\",\"source\":[\"l1\\n\",\"l2\\n\"],\"metadata\":{}}],\"nbformat\":4,\"nbformat_minor\":4}");
}

static void test_insert(void) {
    const char *nb = HEAD M1 TAIL;
    put(nb);
    CHECK(EDIT("m1", -1, "x", "code", "insert") == 0);
    char *got = get();
    JVal *root = j_parse(got, strlen(got)), *cells = j_obj_get(root, "cells");
    JVal *cell = j_arr_get(cells, 1);
    char id[32], want[2048];
    snprintf(id, sizeof id, "%s", j_as_str(j_obj_get(cell, "id"), ""));
    CHECK(j_arr_len(cells) == 2 && id[0] && strstr(msg, id));
    j_free(root); free(got);
    snprintf(want, sizeof want, HEAD M1 ",\n" C1_HEAD "   \"execution_count\": null,\n   \"id\": \"%s\",\n"
             "   \"metadata\": {},\n   \"outputs\": [],\n   \"source\": [\n    \"x\"\n   ]\n  }" "%s", id, TAIL);
    IS(want);
    /* at an index, and first when no place is given: each its own id */
    CHECK(EDIT(NULL, 0, "one", "markdown", "insert") == 0);
    CHECK(EDIT(NULL, -1, "zero", "markdown", "insert") == 0);
    CHECK(EDIT(NULL, 4, "last", "raw", "insert") == 0);
    got = get();
    root = j_parse(got, strlen(got)); cells = j_obj_get(root, "cells");
    CHECK(j_arr_len(cells) == 5);
    const char *order[] = { "zero", "one", "# \"T\" ] }", "x", "last" };
    for (size_t i = 0; i < 5; i++) {
        cell = j_arr_get(cells, i);
        CHECK(!strcmp(j_as_str(j_arr_get(j_obj_get(cell, "source"), 0), ""), order[i]));
        CHECK(!j_obj_get(cell, "outputs") == (i != 3));
        for (size_t k = 0; k < i; k++)
            CHECK(strcmp(j_as_str(j_obj_get(cell, "id"), ""),
                         j_as_str(j_obj_get(j_arr_get(cells, k), "id"), "")));
    }
    j_free(root); free(got);
    /* no ids before nbformat 4.5; an empty notebook takes a first cell */
    put("{\n \"cells\": [],\n \"nbformat\": 4,\n \"nbformat_minor\": 4\n}\n");
    CHECK(EDIT(NULL, -1, "a", "markdown", "insert") == 0);
    IS("{\n \"cells\": [\n  {\n   \"cell_type\": \"markdown\",\n   \"metadata\": {},\n"
       "   \"source\": [\n    \"a\"\n   ]\n  }\n ],\n \"nbformat\": 4,\n \"nbformat_minor\": 4\n}\n");
}

static void test_delete(void) {
    const char *nb = HEAD OLD_C1 ",\n" M1 TAIL;
    put(nb);
    CHECK(EDIT("c1", -1, NULL, NULL, "delete") == 0);
    IS(HEAD M1 TAIL);
    put(nb);
    CHECK(EDIT(NULL, 1, NULL, NULL, "delete") == 0);
    IS(HEAD OLD_C1 TAIL);
    CHECK(EDIT(NULL, 0, NULL, NULL, "delete") == 0);
    CHECK(EDIT(NULL, 0, NULL, NULL, "delete") != 0);
}

/* A call that is wrong changes nothing and says what is wrong. */
static void test_refusals(void) {
    const char *nb = HEAD OLD_C1 TAIL;
    put(nb);
    const struct { const char *id; long at; const char *src, *type, *mode, *says; } bad[] = {
        { "gone", 0, "x", NULL, "replace", "no cell with id 'gone'" },
        { NULL, 9, "x", NULL, "replace", "no cell with index 9" },
        { NULL, 1, "x", NULL, "replace", "no cell with index 1" },
        { NULL, 2, "x", NULL, "insert", "no cell with index 2" },
        { NULL, -1, "x", NULL, "replace", "cell_id or cell_index" },
        { NULL, -1, NULL, NULL, "delete", "cell_id or cell_index" },
        { "c1", -1, NULL, NULL, "replace", "new_source" },
        { "c1", -1, NULL, NULL, "insert", "new_source" },
        { "c1", -1, "x", NULL, "remove", "edit_mode" },
        { "c1", -1, "x", "sql", "insert", "cell_type" },
        { "c1", -1, "x", "markdown", "replace", "is a code cell" },
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        CHECK(EDIT(bad[i].id, bad[i].at, bad[i].src, bad[i].type, bad[i].mode) != 0);
        if (!strstr(msg, bad[i].says)) { fprintf(stderr, "FAIL %zu: %s\n", i, msg); fails++; }
        IS(nb);
    }
    CHECK(notebook_edit("/tmp/notes.txt", NULL, 0, "x", NULL, NULL, msg, sizeof msg) != 0);
    CHECK(strstr(msg, ".ipynb") != NULL);
    CHECK(notebook_edit("/tmp/fdx-no-such.ipynb", NULL, 0, "x", NULL, NULL, msg, sizeof msg) != 0);
    put("{\"cells\": {}}");
    CHECK(EDIT(NULL, 0, "x", NULL, NULL) != 0);
    put("[1");
    CHECK(EDIT(NULL, 0, "x", NULL, NULL) != 0);
}

static void test_file(const char *dir) {
    char link[256];
    struct stat st;
    snprintf(link, sizeof link, "%s/link.ipynb", dir);
    put(HEAD OLD_C1 TAIL);
    CHECK(chmod(path, 0640) == 0);
    CHECK(symlink(path, link) == 0);
    CHECK(notebook_edit(link, "c1", -1, "via link", NULL, NULL, msg, sizeof msg) == 0);
    CHECK(lstat(link, &st) == 0 && S_ISLNK(st.st_mode));
    CHECK(stat(path, &st) == 0 && (st.st_mode & 07777) == 0640);
    char *got = get();
    CHECK(strstr(got, "via link") != NULL);
    free(got);
    unlink(link);
}

int main(void) {
    const char *base = getenv("TMPDIR");
    char dir[200];
    snprintf(dir, sizeof dir, "%s/fdxnbXXXXXX", base && *base ? base : "/tmp");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    snprintf(path, sizeof path, "%s/a.ipynb", dir);
    test_replace();
    test_insert();
    test_delete();
    test_refusals();
    test_file(dir);
    unlink(path);
    CHECK(rmdir(dir) == 0);      /* no temporary file is left */
    if (fails) { fprintf(stderr, "test_notebook: %d FAILED\n", fails); return 1; }
    printf("test_notebook: all passed\n");
    return 0;
}
