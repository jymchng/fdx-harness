/* fdx - tests/test_contextview.c: the text of /context (src/contextview.h). */
#include "../src/contextview.h"
#include "../src/util.h"
#include "../src/ux.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char *view(const char *json, int width, int all) {
    JVal *st = j_parse(json, strlen(json));
    CHECK(st != NULL);
    char *text = context_view(st, width, all);
    j_free(st);
    return text;
}

static int count(const char *text, const char *glyph) {
    int n = 0;
    for (const char *p = text; (p = strstr(p, glyph)); p += strlen(glyph)) n++;
    return n;
}

#define FULL "{\"model\":\"m1\",\"context_window\":200000,\"autocompact_pct\":85,\"autocompact_threshold\":170000," \
    "\"system_tokens\":15000,\"memory_tokens\":12000,\"tools_tokens\":30000,\"mcp_tokens\":21000," \
    "\"message_tokens\":60500,\"skills_tokens\":400,\"input_tokens\":101000," \
    "\"tools\":[{\"name\":\"Bash\",\"tokens\":900},{\"name\":\"mcp__x__y\",\"tokens\":21000}]," \
    "\"files\":[{\"name\":\"CLAUDE.md\",\"tokens\":12000}],\"results\":[{\"name\":\"Bash\",\"tokens\":41000}]}"

int main(void) {
    char *t = view(FULL, 100, 0);
    int cells = 0;
    for (int i = 0; i < P_N; i++) {
        int n = count(t, UX_CONTEXT_PARTS[i].glyph);
        CHECK(n >= 2);                      /* a cell at least, and the legend */
        cells += n - 1;
        CHECK(ux_context_slot(UX_CONTEXT_PARTS[i].glyph) == UX_CONTEXT_PARTS[i].slot);
    }
    CHECK(cells == 100 && ux_context_slot("x") == -1);
    CHECK(strstr(t, "105k of 200k tokens (52%)") && strstr(t, "Messages: 60.1k (30.0%)"));
    CHECK(strstr(t, "Kept free for compacting: 30k (15.0%)"));
    CHECK(strstr(t, "What Bash returned takes 41k tokens (20%)") && strstr(t, "Instruction files take 12k"));
    CHECK(strstr(t, "Tools of MCP servers take 21k") && !strstr(t, "mcp__x__y"));
    free(t);

    t = view(FULL, 50, 1);                  /* narrow: the legend is below the grid */
    for (const char *p = t, *nl; (nl = strchr(p, '\n')); p = nl + 1)
        CHECK(!(strstr(p, "Messages:") && strstr(p, "Messages:") < nl) || p == strstr(p, "\xe2\x97\x8f Messages:"));
    const char *mcp = strstr(t, "mcp__x__y"), *bash = strstr(t, "900  Bash");
    CHECK(mcp && bash && mcp < bash && strstr(t, "CLAUDE.md") && strstr(t, "101000 input tokens"));
    free(t);

    t = view("{\"model\":\"m\",\"message_tokens\":300000,\"context_window\":200000}", 90, 0);
    CHECK(strstr(t, "100k tokens over the window. /compact") && strstr(t, "(150%)"));
    free(t);
    t = view("{\"model\":\"m\",\"message_tokens\":300}", 90, 0);
    CHECK(strstr(t, "not known") && !strstr(t, "\xe2\x96\xa1"));
    free(t);

    if (fails == 0) { printf("test_contextview: OK\n"); return 0; }
    printf("test_contextview: %d FAILURES\n", fails);
    return 1;
}
