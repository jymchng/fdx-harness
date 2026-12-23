/* fdx - tests/test_notebook.c: JSON-level .ipynb cell editing. */
#include "../src/notebook.h"
#include "../src/ipc/json.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static JVal *read_nb(const char *path) {
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(path, &data, &len) != 0 || !data) return NULL;
    JVal *root = j_parse(data, len);
    free(data);
    return root;
}

int main(void) {
    char path[256];
    snprintf(path, sizeof path, "/tmp/fdx-test-notebook-%ld.ipynb", (long)getpid());
    const char *initial =
        "{\"cells\":["
        "{\"cell_type\":\"code\",\"id\":\"c1\",\"metadata\":{},\"execution_count\":1,\"outputs\":[],\"source\":[\"a\\n\"]},"
        "{\"cell_type\":\"markdown\",\"id\":\"m1\",\"metadata\":{},\"source\":[\"# T\"]}],"
        "\"metadata\":{},\"nbformat\":4,\"nbformat_minor\":5}";
    CHECK(fs_write_file(path, initial, strlen(initial)) == 0);
    char err[192] = "";

    CHECK(notebook_edit(path, "c1", -1, "line1\nline2\n", NULL, NOTEBOOK_REPLACE, err, sizeof err) == 0);
    JVal *root = read_nb(path);
    JVal *cells = root ? j_obj_get(root, "cells") : NULL;
    CHECK(cells && j_arr_len(cells) == 2);
    JVal *c1 = cells ? j_arr_get(cells, 0) : NULL;
    JVal *src = c1 ? j_obj_get(c1, "source") : NULL;
    CHECK(src && j_arr_len(src) == 2);
    CHECK(src && !strcmp(j_as_str(j_arr_get(src, 0), ""), "line1\n"));
    CHECK(src && !strcmp(j_as_str(j_arr_get(src, 1), ""), "line2\n"));
    j_free(root);

    CHECK(notebook_edit(path, "c1", -1, "note", "markdown", NOTEBOOK_INSERT, err, sizeof err) == 0);
    root = read_nb(path);
    cells = root ? j_obj_get(root, "cells") : NULL;
    CHECK(cells && j_arr_len(cells) == 3);
    CHECK(cells && !strcmp(j_as_str(j_obj_get(j_arr_get(cells, 1), "cell_type"), ""), "markdown"));
    CHECK(cells && j_obj_get(j_arr_get(cells, 1), "outputs") == NULL);
    j_free(root);

    CHECK(notebook_edit(path, "m1", -1, NULL, NULL, NOTEBOOK_DELETE, err, sizeof err) == 0);
    root = read_nb(path);
    cells = root ? j_obj_get(root, "cells") : NULL;
    CHECK(cells && j_arr_len(cells) == 2);
    j_free(root);

    CHECK(notebook_edit(path, "missing", -1, "x", NULL, NOTEBOOK_REPLACE, err, sizeof err) != 0);
    CHECK(strstr(err, "no matching cell") != NULL);
    CHECK(notebook_edit("/tmp/no-such-notebook.ipynb", "c1", -1, "x", NULL, NOTEBOOK_REPLACE, err, sizeof err) != 0);
    CHECK(notebook_edit(path, "", 99, "x", NULL, NOTEBOOK_REPLACE, err, sizeof err) != 0);

    unlink(path);
    if (fails) { fprintf(stderr, "test_notebook: %d FAILED\n", fails); return 1; }
    printf("test_notebook: all passed\n");
    return 0;
}
