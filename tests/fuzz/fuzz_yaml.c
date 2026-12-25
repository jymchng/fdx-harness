/* fdx - fuzz_yaml.c: the YAML reader for hooks in skills and agents. */
#include "fuzz.h"
#include "../../src/yaml.h"

const char *const fuzz_tokens[] = {
    ":", ": ", "- ", "-", "\n", "\n  ", "\n    - ", "|", ">-", "|+2", "[", "]", "{", "}", ",", "#", " # ", "\"", "'",
    "''", "\\u00e9", "\\x", "&a", "*a", "\t", "\r\n", "hooks:", "matcher: ", "[[[[[[[[[[[[[[[[", "- - - - ", NULL
};

static void fuzz_one(const char *data, size_t n) {
    char err[200];
    JVal *v = yaml_read(data, n, err, sizeof err);
    REQUIRE(v || err[0]);
    if (!v) return;
    /* what came out is JSON */
    char *one = j_dump(v);
    JVal *again = j_parse(one, strlen(one));
    REQUIRE(again != NULL);
    j_free(again);
    free(one);
    j_free(v);
}
