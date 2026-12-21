/* fdx - tests/test_conversation.c: message model + line building. */
#include "../src/conversation.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static int line_has(SegLine **lines, size_t n, size_t idx, const char *needle) {
    if (idx >= n) return 0;
    Sb all; sb_init(&all);
    for (size_t s = 0; s < lines[idx]->n; s++) sb_add(&all, lines[idx]->segs[s].text);
    int hit = strstr(all.s, needle) != NULL;
    sb_free(&all);
    return hit;
}

int main(void) {
    Conv c;
    conv_init(&c);

    conv_add_system(&c, "welcome");
    conv_add_user(&c, "Add authentication to the app", NULL, 0);
    Msg *agent = conv_add_agent(&c);
    msg_append(agent, "I'll inspect the project and implement JWT authentication.", strlen("I'll inspect the project and implement JWT authentication."));
    Msg *act = conv_add_activity(&c, "Read 2 files · main.c, server.c", NULL, ACT_DONE);
    (void)act;

    SegLine **lines = NULL;
    size_t total = conv_build_lines(&c, 60, NULL, 0, &lines);
    CHECK(total >= 4);
    CHECK(line_has(lines, total, 0, "welcome"));
    CHECK(line_has(lines, total, 1, "Add authentication"));
    int found_agent = 0, found_act = 0;
    for (size_t i = 0; i < total; i++) {
        if (line_has(lines, total, i, "JWT") && line_has(lines, total, i, "\u25cf ")) found_agent = 1;
        if (line_has(lines, total, i, "Read 2 files") && line_has(lines, total, i, "\u2713")) found_act = 1;
    }
    CHECK(found_agent);
    CHECK(found_act);
    free(lines);

    /* activity status update flows into cache */
    conv_set_activity(act, "Read 2 files · main.c, server.c", NULL, ACT_FAIL);
    lines = NULL;
    total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int found_fail = 0;
    for (size_t i = 0; i < total; i++)
        if (line_has(lines, total, i, "Read 2 files") && line_has(lines, total, i, "\u2717")) found_fail = 1;
    CHECK(found_fail);
    free(lines);

    /* attachments render as compact refs and expand on toggle */
    Attachment *at = att_new("1", "Error: cannot connect\nat db.js:24\n");
    Msg *um = conv_add_user(&c, "fix this", NULL, 0);
    um->atts = xrealloc(um->atts, sizeof *um->atts);
    um->atts[0] = at;
    um->natt = 1;
    total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int found_ref = 0;
    for (size_t i = 0; i < total; i++)
        if (line_has(lines, total, i, "3 lines]")) found_ref = 1;
    CHECK(found_ref);
    free(lines);

    at->expanded = 1;
    um->dirty = 1;
    total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int found_box = 0;
    for (size_t i = 0; i < total; i++)
        if (line_has(lines, total, i, "Error: cannot connect")) found_box = 1;
    CHECK(found_box);
    free(lines);

    /* streaming append marks dirty and shows new content */
    msg_append(agent, " Additional details.", strlen(" Additional details."));
    total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int found_more = 0;
    for (size_t i = 0; i < total; i++)
        if (line_has(lines, total, i, "Additional details")) found_more = 1;
    CHECK(found_more);
    free(lines);

    /* compaction keeps last N */
    conv_compact(&c, 3);
    CHECK(c.n <= 3);

    conv_free(&c);
    att_free(at);
    if (fails == 0) { printf("test_conversation: OK\n"); return 0; }
    return 1;
}
