/* fdx - tests/test_form.c: the form of an MCP server's question. */
#include "../src/form.h"
#include "../src/term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void type(Form *f, const char *s) { for (; *s; s++) form_key(f, K_CHAR, (unsigned char)*s); }

static int says(Form *f, const char *want) {
    JVal *v = form_content(f);
    char *d = v ? j_dump(v) : NULL;
    int ok = want ? d && !strcmp(d, want) : !d;
    if (!ok) fprintf(stderr, "got %s, bad \"%s\"\n", d ? d : "nothing", f->bad);
    free(d);
    j_free(v);
    return ok;
}

static int shows(const Form *f, int field, const char *want) {
    char *s = form_shown(f, field);
    int ok = !strcmp(s, want);
    free(s);
    return ok;
}

int main(void) {
    Form *f = form_new("{\"server\":\"small\",\"message\":\"Which\\u001b[31m?\",\"requestedSchema\":{\"required\":[\"name\",\"mail\"],"
        "\"properties\":{\"name\":{\"type\":\"string\",\"title\":\"Name\",\"minLength\":2},"
        "\"mail\":{\"type\":\"string\",\"format\":\"email\"},\"n\":{\"type\":\"integer\",\"maximum\":9,\"default\":3},"
        "\"big\":{\"type\":\"boolean\"},\"color\":{\"type\":\"string\",\"oneOf\":[{\"const\":\"r\",\"title\":\"Red\"},{\"const\":\"g\",\"title\":\"Green\"}]},"
        "\"many\":{\"type\":\"array\",\"items\":{\"enum\":[\"a\",\"b\"]}}}}}");
    CHECK(f->n == 6 && !f->url && !strchr(f->message, 27) && !strcmp(f->f[0].label, "Name") && f->f[0].required);
    CHECK(says(f, NULL) && strstr(f->bad, "Name is needed") && f->sel == 0);
    type(f, "A");
    CHECK(says(f, NULL) && strstr(f->bad, "at least 2"));
    form_paste(f, "nn\n\033x", 5);
    form_key(f, K_BSP, 0);
    CHECK(shows(f, 0, "Ann█"));
    CHECK(form_key(f, K_ENTER, 0) == FORM_STAYS && f->sel == 1);
    type(f, "ann");
    CHECK(says(f, NULL) && strstr(f->bad, "e-mail") && f->sel == 1);
    type(f, "@example.test");
    CHECK(says(f, "{\"name\":\"Ann\",\"mail\":\"ann@example.test\",\"n\":3}"));
    form_key(f, K_DOWN, 0);
    type(f, "0");
    CHECK(says(f, NULL) && strstr(f->bad, "at most 9"));
    form_key(f, K_CTRL + 21, 0);
    type(f, "1.5");
    CHECK(says(f, NULL) && strstr(f->bad, "whole"));
    form_key(f, K_CTRL + 21, 0);
    form_key(f, K_TAB, 0);
    form_key(f, K_CHAR, 'y');
    form_key(f, K_TAB, 0);
    form_key(f, K_LEFT, 0);
    CHECK(shows(f, 3, "yes") && shows(f, 4, "Green"));
    form_key(f, K_TAB, 0);
    form_key(f, K_RIGHT, 0);
    form_key(f, K_CHAR, ' ');
    CHECK(shows(f, 5, "[ ] a  ›[x] b"));
    CHECK(says(f, "{\"name\":\"Ann\",\"mail\":\"ann@example.test\",\"big\":true,\"color\":\"g\",\"many\":[\"b\"]}"));
    form_key(f, K_TAB, 0);
    CHECK(form_key(f, K_ENTER, 0) == FORM_ACCEPT);
    form_key(f, K_TAB, 0);
    CHECK(form_key(f, K_ENTER, 0) == FORM_DECLINE && form_key(f, K_ESC, 0) == FORM_CANCEL);
    form_key(f, K_TAB, 0);
    CHECK(f->sel == 0);
    form_free(f);
    f = form_new("{\"mode\":\"url\",\"url\":\"https://example.test/\",\"message\":\"m\"}");
    CHECK(f->url && !f->n && form_key(f, K_ENTER, 0) == FORM_ACCEPT);
    form_free(f);
    f = form_new("nonsense");
    CHECK(!f->n && !f->url && says(f, "{}"));
    form_free(f);
    if (!fails) printf("test_form: OK\n");
    return fails != 0;
}
