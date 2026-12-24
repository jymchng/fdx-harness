/* fdx - fuzz_json.c: the JSON reader and writer. */
#include "fuzz.h"
#include "../../src/ipc/json.h"

const char *const fuzz_tokens[] = {
    "{", "}", "[", "]", ",", ":", "\"", "\"a\":", "{\"a\":[", "]}", "null", "true", "false",
    "\\u0000", "\\ud83d\\ude00", "\\ud83d", "\\u00", "\\\"", "\\n", "-", "1e999", "[[[[[[[[[[[[[[[[", NULL
};

static void walk(const JVal *v) {
    (void)j_as_long(v, 0);
    (void)j_as_num(v, 0);
    if (v->t == J_STR) (void)strlen(j_as_str(v, ""));
    for (size_t i = 0; i < v->n; i++) {
        if (v->t == J_OBJ) REQUIRE(j_obj_get(v, v->keys[i]) == v->items[i]);  /* keys once */
        walk(v->items[i]);
    }
}

static void fuzz_one(const char *data, size_t n) {
    JVal *v = j_parse(data, n);
    if (!v) return;
    if (v->n < 2000) walk(v);
    /* what was written reads back as the same */
    char *one = j_dump(v);
    JVal *w = j_parse(one, strlen(one));
    REQUIRE(w != NULL);
    char *two = j_dump(w);
    REQUIRE(!strcmp(one, two));
    free(one);
    free(two);
    j_free(v);
    j_free(w);
}
