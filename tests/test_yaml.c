/* fdx - tests/test_yaml.c: the YAML of `hooks:` in skills and agents. */
#include "../src/yaml.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

static void is(int line, const char *yaml, const char *json) {
    char err[200];
    JVal *v = yaml_read(yaml, strlen(yaml), err, sizeof err);
    char *got = v ? j_dump(v) : xstrdupf("error: %s", err);
    if (strcmp(got, json) != 0) {
        fprintf(stderr, "FAIL %s:%d:\n  %s\n  instead of\n  %s\n", __FILE__, line, got, json);
        fails++;
    }
    free(got);
    j_free(v);
}
#define IS(y, j) is(__LINE__, y, j)

int main(void) {
    /* as the hooks page has it */
    IS("  PreToolUse:\n    - matcher: \"Bash\"\n      hooks:\n        - type: command\n"
       "          command: '\"${CLAUDE_PROJECT_DIR}\"/scripts/check.sh'\n",
       "{\"PreToolUse\":[{\"matcher\":\"Bash\",\"hooks\":[{\"type\":\"command\","
       "\"command\":\"\\\"${CLAUDE_PROJECT_DIR}\\\"/scripts/check.sh\"}]}]}");
    /* a list may begin below its name; comments, blank lines, \r */
    IS("Stop:\r\n# why\r\n- hooks:   # these\r\n  - {type: command, command: \"a, b\", once: true}\r\n\r\n"
       "  - type: command\r\n    timeout: 5\r\n    command: echo a#b # said\r\n",
       "{\"Stop\":[{\"hooks\":[{\"type\":\"command\",\"command\":\"a, b\",\"once\":true},"
       "{\"type\":\"command\",\"timeout\":5,\"command\":\"echo a#b\"}]}]}");
    IS("a: |\n  if x; then\n    y\n  fi\nb: >-\n  one\n  two\n\n  three\nc: |+\n  z\n\n",
       "{\"a\":\"if x; then\\n  y\\nfi\\n\",\"b\":\"one two\\nthree\",\"c\":\"z\\n\\n\"}");
    IS("a: [x, 'it''s', [1, -2.5], {k: v, \"q\":null}]\n", "{\"a\":[\"x\",\"it's\",[1,-2.5],{\"k\":\"v\",\"q\":null}]}");
    IS("a: [one,\n    two,   # last\n   ]\nb: no words\n   go on\nc: \"x\n  y\"\n",
       "{\"a\":[\"one\",\"two\"],\"b\":\"no words go on\",\"c\":\"x y\"}");
    IS("a: {x: 1, # one, two\n    y: z z # ]\n   }\n", "{\"a\":{\"x\":1,\"y\":\"z z\"}}");
    IS("a: \"\\t\\u00e9\\x41\\\\\"\nb:\nc: ~\nd: 'x: y'\n\"e f\": 1.2.3\n",
       "{\"a\":\"\\t\xc3\xa9" "A\\\\\",\"b\":null,\"c\":null,\"d\":\"x: y\",\"e f\":\"1.2.3\"}");
    IS("- - a\n  - b\n-\n  c: 1\n", "[[\"a\",\"b\"],{\"c\":1}]");
    IS("{\"Stop\": [{\"hooks\": [{\"type\": \"command\", \"command\": \"x\"}]}]}",
       "{\"Stop\":[{\"hooks\":[{\"type\":\"command\",\"command\":\"x\"}]}]}");
    IS("", "null");
    IS("a: http://x/y:1\n", "{\"a\":\"http://x/y:1\"}");
    /* what it does not know is an error, never something else */
    IS("a: &x 1\n", "error: line 1: \"&x 1\" is not supported; quote the text");
    IS("a: 1\nb: *x\n", "error: line 2: \"*x\" is not supported; quote the text");
    IS("a: 1\n\tb: 2\n", "error: line 2: a tab cannot indent");
    IS("a:\n    b: 1\n  c: 2\n", "error: line 3: the indentation fits nothing above it");
    IS("a: 1\n  b: 2\n", "error: line 2: a name inside of a text");
    IS("a: 1\na: 2\n", "error: line 2: \"a\" is there twice");
    IS("a: [1, 2\n", "error: line 1: a \",\" or \"]\" is missing");
    IS("a: \"x\n", "error: line 1: a quoted text without an end");
    IS("a: \"x\" y\n", "error: line 1: text behind the end of a value");
    IS("a: 1\nword\n", "error: line 2: \"name: value\" expected");
    char deep[400];
    memset(deep, '[', sizeof deep);
    deep[sizeof deep - 1] = 0;
    IS(deep, "error: line 1: nested too deeply");
    if (fails) { fprintf(stderr, "test_yaml: %d FAILED\n", fails); return 1; }
    printf("test_yaml: all passed\n");
    return 0;
}
