/* fdx - tests/test_json.c: parser/serializer edge cases (PRD 8, 23.2). */
#include "../src/ipc/json.h"
#include "../src/util.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    /* round trip: nested structures */
    const char *src =
        "{\"version\":1,\"type\":\"request\",\"request_id\":\"r1\","
        "\"payload\":{\"text\":\"hello \\\"world\\\"\n\\u00e9\\ud83d\\ude00\","
        "\"n\":-42,\"f\":3.5,\"b\":true,\"nil\":null,"
        "\"arr\":[1,\"two\",false],\"obj\":{\"deep\":{\"x\":1}}}}";
    JVal *v = j_parse(src, strlen(src));
    CHECK(v != NULL);
    CHECK(strcmp(j_as_str(j_obj_get(v, "type"), ""), "request") == 0);
    JVal *pl = j_obj_get(v, "payload");
    CHECK(strcmp(j_as_str(j_obj_get(pl, "text"), ""), "hello \"world\"\n\xC3\xA9\xF0\x9F\x98\x80") == 0);
    CHECK(j_as_long(pl ? j_obj_get(pl, "n") : NULL, 0) == -42);
    CHECK(fabs(j_as_num(pl ? j_obj_get(pl, "f") : NULL, 0) - 3.5) < 1e-9);
    CHECK(j_as_bool(pl ? j_obj_get(pl, "b") : NULL, 0) == 1);
    JVal *arr = pl ? j_obj_get(pl, "arr") : NULL;
    CHECK(j_arr_len(arr) == 3);
    CHECK(j_arr_len(j_obj_get(pl, "nil")) == 0);   /* not an array */
    char *dump = j_dump(v);
    JVal *v2 = j_parse(dump, strlen(dump));
    CHECK(v2 != NULL);
    char *dump2 = j_dump(v2);
    CHECK(strcmp(dump, dump2) == 0);               /* stable serialization */
    free(dump); free(dump2);
    j_free(v2);
    j_free(v);

    /* malformed inputs are rejected (PRD 8.1 "handle malformed safely") */
    const char *bad[] = {
        "", "{", "}", "[1,", "{\"a\":}", "{\"a\" 1}", "nul", "tru",
        "{\"a\":\"\\u12\"}", "[1] trailing", "\"unterminated",
        "{\"a\":\"bad\\x\"}", "[", "{\"\":}", "-", "1.2.3",
        NULL
    };
    for (int i = 0; bad[i]; i++)
        CHECK(j_parse(bad[i], strlen(bad[i])) == NULL);

    /* deep nesting is depth-capped */
    char deep[4096];
    strcpy(deep, "");
    for (int i = 0; i < 200; i++) strcat(deep, "[");
    strcat(deep, "1");
    for (int i = 0; i < 200; i++) strcat(deep, "]");
    CHECK(j_parse(deep, strlen(deep)) == NULL);

    /* control characters are escaped on dump */
    JVal *s = j_str("a\x01\x1F\"\\b\n");
    char *esc = j_dump(s);
    CHECK(strstr(esc, "\\u0001") != NULL);
    CHECK(strstr(esc, "\\u001f") != NULL);
    CHECK(strstr(esc, "\\b") != NULL && strstr(esc, "\\n") != NULL);
    free(esc);
    j_free(s);

    /* object replace semantics */
    JVal *o = j_obj();
    j_obj_set(o, "k", j_num(1));
    j_obj_set(o, "k", j_num(2));
    CHECK(j_arr_len(o) == 0);
    CHECK(j_as_long(j_obj_get(o, "k"), 0) == 2);
    JVal *taken = j_obj_take(o, "k");
    CHECK(j_as_long(taken, 0) == 2);
    j_free(taken);
    CHECK(j_obj_get(o, "k") == NULL);
    j_free(o);

    /* a NUL cannot be kept in a C string; it must not hide the rest either */
    {
        const char raw[] = "{\"cmd\":\"a\\u0000b\",\"r\":\"c\0d\",\"k\\u0000x\":1}";
        JVal *z = j_parse(raw, sizeof raw - 1);
        CHECK(z != NULL);
        CHECK(!strcmp(j_as_str(j_obj_get(z, "cmd"), ""), "a\xEF\xBF\xBD" "b"));
        CHECK(!strcmp(j_as_str(j_obj_get(z, "r"), ""), "c\xEF\xBF\xBD" "d"));
        CHECK(j_obj_get(z, "k") == NULL);
        j_free(z);
    }

    /* numbers outside the range of long (`make asan` stops on a bad cast) */
    {
        const char *big = "[1e30,-1e30,1e999,-1e999,9223372036854775807]";
        JVal *z = j_parse(big, strlen(big));
        CHECK(j_as_long(j_arr_get(z, 0), 0) == LONG_MAX);
        CHECK(j_as_long(j_arr_get(z, 1), 0) == LONG_MIN);
        CHECK(j_as_long(j_arr_get(z, 2), 0) == LONG_MAX);
        CHECK(j_as_long(j_arr_get(z, 3), 0) == LONG_MIN);
        CHECK(j_as_long(j_arr_get(z, 4), 0) == LONG_MAX);
        char *d = j_dump(z);
        CHECK(!strncmp(d, "[1e+30,-1e+30,null,null,", 24));
        free(d);
        j_free(z);
    }

    /* repeated keys: the last value, in the place of the first */
    {
        const char *rep = "{\"b\":1,\"a\":2,\"b\":[3],\"c\":4,\"a\":5,\"b\":6}";
        JVal *z = j_parse(rep, strlen(rep));
        char *d = j_dump(z);
        CHECK(!strcmp(d, "{\"b\":6,\"a\":5,\"c\":4}"));
        free(d);
        j_free(z);
    }

    /* an object of very many keys is read in a moment, not in hours */
    {
        Sb many; sb_init(&many);
        sb_addch(&many, '{');
        for (int i = 0; i < 300000; i++) sb_addf(&many, "%s\"key%d\":%d", i ? "," : "", i, i);
        sb_addch(&many, '}');
        int64_t t0 = now_ms();
        JVal *z = j_parse(many.s, many.len);
        CHECK(z && z->n == 300000 && now_ms() - t0 < 10000);
        CHECK(j_as_long(j_obj_get(z, "key299999"), 0) == 299999);
        j_free(z);
        sb_free(&many);
    }

    if (fails == 0) printf("test_json: ALL PASSED\n");
    else printf("test_json: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}
