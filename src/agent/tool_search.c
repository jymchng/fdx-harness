/* fdx - tool_search.c: see tool_search.h. */
#include "tool_search.h"
#include "../util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define UPFRONT_MAX 4096
#define LOADED_MAX  16384
#define AUTO_PERCENT 10

static const char *str(const JVal *o, const char *key) { return j_as_str(j_obj_get(o, key), ""); }

int tool_search_wanted(long tokens, long window, int was) {
    const char *v = getenv("ENABLE_TOOL_SEARCH");
    if (!v || !*v) return 1;
    if (!strcasecmp(v, "false") || !strcmp(v, "0")) return 0;
    if (strncasecmp(v, "auto", 4)) return 1;
    long percent = AUTO_PERCENT;
    if (v[4] == ':') {
        char *end;
        long n = strtol(v + 5, &end, 10);
        if (end != v + 5 && !*end && n >= 0 && n <= 100) percent = n;
    }
    return was || window <= 0 || (double)tokens * 100 >= (double)window * (double)percent;
}

long tool_search_limit(int loaded) {
    const char *v = getenv("CLAUDE_CODE_MAX_MCP_DESCRIPTION_LENGTH");
    char *end;
    long n = v ? strtol(v, &end, 10) : 0;
    if (n > 0 && !*end) return n;
    return loaded ? LOADED_MAX : UPFRONT_MAX;
}

char *tool_search_cut(const char *text, long max) {
    size_t at = 0;
    for (; text[at]; at++)
        if (((unsigned char)text[at] & 0xC0) != 0x80 && max-- <= 0) break;
    return xstrndup(text, at);
}

JVal *tool_search_decl(void) {
    static const char SCHEMA[] =
        "{\"type\":\"object\",\"properties\":{"
        "\"query\":{\"type\":\"string\",\"description\":\"select:name,name for tools you know by name, or words to "
        "search for; +word has to be in the name\"},"
        "\"max_results\":{\"type\":\"integer\",\"description\":\"The most tools to load by words (default 5)\"}},"
        "\"required\":[\"query\"]}";
    JVal *o = j_obj();
    j_obj_set(o, "name", j_str(TOOL_SEARCH));
    j_obj_set(o, "description", j_str(
        "Loads tools of MCP servers. A <system-reminder> lists their names; such a tool can be called only after "
        "it was loaded here. Load all that a task needs with one call. Tools stay loaded."));
    j_obj_set(o, "input_schema", j_parse(SCHEMA, sizeof SCHEMA - 1));
    return o;
}

JVal *tool_wait_decl(void) {
    static const char SCHEMA[] =
        "{\"type\":\"object\",\"properties\":{\"servers\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},"
        "\"description\":\"Names of the servers to wait for; all that still connect when left out\"}}}";
    JVal *o = j_obj();
    j_obj_set(o, "name", j_str(TOOL_MCP_WAIT));
    j_obj_set(o, "description", j_str("Waits for MCP servers that are still connecting. Call it when the task needs tools "
                                      "of one of them: they can be called after it."));
    j_obj_set(o, "input_schema", j_parse(SCHEMA, sizeof SCHEMA - 1));
    return o;
}

/* ---- the search ---- */

/* How well a word fits: a part of the name, then a piece of it, then the text. */
static int word_score(const char *name, const char *text, const char *word, int *in_name) {
    size_t n = strlen(word);
    int best = 0;
    for (const char *p = name; (p = strcasestr(p, word)); p++) {
        int whole = (p == name || !isalnum((unsigned char)p[-1])) && !isalnum((unsigned char)p[n]);
        if (whole) best = 10;
        else if (!best) best = 5;
    }
    *in_name = best > 0;
    return best + (strcasestr(text, word) ? 2 : 0);
}

typedef struct { size_t at; int score; } Hit;

static int by_score(const void *a, const void *b) {
    const Hit *x = a, *y = b;
    if (x->score != y->score) return y->score - x->score;
    return x->at < y->at ? -1 : x->at > y->at;
}

static const JVal *named(const JVal *tools, const char *name) {
    for (size_t i = 0; i < j_arr_len(tools); i++)
        if (!strcmp(str(j_arr_get(tools, i), "name"), name)) return j_arr_get(tools, i);
    return NULL;
}

static void add_once(JVal *names, const char *name) {
    for (size_t i = 0; i < j_arr_len(names); i++)
        if (!strcmp(j_as_str(j_arr_get(names, i), ""), name)) return;
    j_arr_add(names, j_str(name));
}

JVal *tool_search_find(const JVal *tools, const char *query, int max, JVal *missing) {
    JVal *out = j_arr();
    char *q = xstrdup(query), *save = NULL;
    if (!strncasecmp(q, "select:", 7)) {
        for (char *w = strtok_r(q + 7, ", \t\r\n", &save); w; w = strtok_r(NULL, ", \t\r\n", &save))
            add_once(named(tools, w) ? out : missing, w);
        free(q);
        return out;
    }
    size_t n = j_arr_len(tools), nhit = 0;
    Hit *hit = xcalloc(n + 1, sizeof *hit);
    char **text = xcalloc(n + 1, sizeof *text);
    /* as documented, a search reads only the part within the shorter limit */
    for (size_t i = 0; i < n; i++) text[i] = tool_search_cut(str(j_arr_get(tools, i), "description"), tool_search_limit(0));
    int *score = xcalloc(n + 1, sizeof *score);
    for (char *w = strtok_r(q, " ,\t\r\n", &save); w; w = strtok_r(NULL, " ,\t\r\n", &save)) {
        int must = *w == '+';
        w += must;
        if (!*w) continue;
        for (size_t i = 0; i < n; i++) {
            int in_name, s = word_score(str(j_arr_get(tools, i), "name"), text[i], w, &in_name);
            if (must && !in_name) score[i] = -1;
            if (score[i] >= 0) score[i] += s;
        }
    }
    for (size_t i = 0; i < n; i++) {
        free(text[i]);
        if (score[i] > 0) hit[nhit++] = (Hit){ i, score[i] };
    }
    qsort(hit, nhit, sizeof *hit, by_score);
    for (size_t i = 0; i < nhit && (int)i < max; i++) add_once(out, str(j_arr_get(tools, hit[i].at), "name"));
    free(score);
    free(text);
    free(hit);
    free(q);
    return out;
}

/* ---- what the model is told ---- */

/* one line of plain text, for what a server or an endpoint said */
static void add_line(Sb *b, const char *text, size_t max) {
    char *cut = tool_search_cut(text, (long)max), *clean = utf8_sanitize(cut, strlen(cut));
    for (char *p = clean; *p; p++) if ((unsigned char)*p < 0x20) *p = ' ';
    sb_add(b, clean);
    free(clean);
    free(cut);
}

char *tool_search_note(const JVal *deferred, const JVal *servers, const char *waiter) {
    Sb b;
    sb_init(&b);
    sb_add(&b, "");
    if (j_arr_len(deferred)) {
        sb_add(&b, "Tools of MCP servers. Only their names are here: load a tool with ToolSearch before you call it "
                   "(\"select:name,name\", or words to search for).\n");
        for (size_t i = 0; i < j_arr_len(deferred); i++) {
            sb_add(&b, "- ");
            add_line(&b, str(j_arr_get(deferred, i), "name"), 200);
            sb_add(&b, "\n");
        }
    }
    int head = 0;
    for (size_t i = 0; i < j_arr_len(servers); i++) {
        const JVal *s = j_arr_get(servers, i);
        const char *say = str(s, "instructions");
        if (!*say) continue;
        if (!head++) sb_add(&b, "What the MCP servers say about their use:\n");
        char *cut = tool_search_cut(say, tool_search_limit(0)), *clean = utf8_sanitize(cut, strlen(cut));
        sb_addf(&b, "\n## %s\n%s\n", str(s, "name"), clean);
        free(clean);
        free(cut);
    }
    for (size_t i = 0; i < j_arr_len(servers); i++) {
        const JVal *s = j_arr_get(servers, i);
        const char *why = str(s, "problem");
        if (j_as_bool(j_obj_get(s, "connecting"), 0))
            sb_addf(&b, "The MCP server %s is still connecting; %s waits for it.\n", str(s, "name"), waiter);
        else if (*why) {
            sb_addf(&b, "The MCP server %s is not available: ", str(s, "name"));
            add_line(&b, why, 200);
            sb_add(&b, "\n");
        }
    }
    return b.s;
}
