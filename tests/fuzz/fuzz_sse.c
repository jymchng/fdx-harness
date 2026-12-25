/* fdx - fuzz_sse.c: a model's answer. The stream reader of provider_http.c in
 * both dialects, what it leaves in the history, and the translation of the
 * tool calls. The tools themselves are stand-ins: nothing is executed. */
#include "../../src/agent/provider_http.c"
#include "fuzz.h"

const char *const fuzz_tokens[] = {
    "data: ", "\n", "\n\n", "data: [DONE]\n", "event: x\n", "{\"type\":\"error\",\"error\":",
    "\"type\":\"content_block_start\"", "\"type\":\"content_block_delta\"", "\"type\":\"message_delta\"",
    "\"index\":", "\"tool_use\"", "\"input_json_delta\"", "\"partial_json\":\"", "\"choices\":[",
    "\"tool_calls\":[", "\"function\":", "\"arguments\":\"", "\"usage\":", "\"id\":\"", "\"name\":\"Bash\"",
    "\"name\":\"Read\"", "\"name\":\"Edit\"", "\"name\":\"Grep\"", "\"name\":\"TaskOutput\"", "\\\"command\\\":",
    "\\\"file_path\\\":\\\"/proj/a\\\"", "\\\"timeout\\\":1e999", "\\u0000", "null", NULL
};

static void on_text(void *ud, const char *s, size_t n) { (void)ud; REQUIRE(memchr(s, 0, n) == NULL); }
static int on_tool(void *ud, const char *name, const char *p, const char *q, const char *r,
                   char **out, size_t *outlen, int *fail) {
    (void)ud;
    size_t sum = strlen(name) + (p ? strlen(p) : 0) + (q ? strlen(q) : 0) + (r ? strlen(r) : 0);
    *out = xstrdup(p ? p : "");
    *outlen = strlen(*out);
    *fail = (int)(sum & 1);
    return 0;
}
static int on_tool_json(void *ud, const char *name, const char *args, char **out,
                        size_t *outlen, int *fail) {
    return on_tool(ud, name, args, NULL, NULL, out, outlen, fail);
}

static void fuzz_one(const char *data, size_t n) {
    static HttpCtx h;
    static int ready;
    if (!ready) { pthread_mutex_init(&h.hx, NULL); ready = 1; }
    AgentOps ops = { .text = on_text, .tool = on_tool, .tool_json = on_tool_json, .root = "/proj" };
    for (int d = 0; d < 2; d++) {
        h.dialect = d ? PROV_DIALECT_ANTHROPIC : PROV_DIALECT_OPENAI;
        h.msgs = j_arr();
        h.next_call = 0;
        Stream s;
        memset(&s, 0, sizeof s);
        s.ops = &ops;
        s.h = &h;
        char *copy = xmalloc(n + 1);
        memcpy(copy, data, n + 1);
        for (char *p = copy; p < copy + n; ) {          /* as getline() cuts it */
            char *nl = memchr(p, '\n', (size_t)(copy + n - p));
            char *next = nl ? nl + 1 : copy + n;
            if (nl) *nl = 0;
            sse_line(&s, p);
            p = next;
        }
        free(copy);
        stream_finish_body(&s);

        JVal **in = xcalloc(s.ntool + 1, sizeof *in);
        for (size_t i = 0; i < s.ntool; i++) {
            const char *a = s.tools[i].args.s ? s.tools[i].args.s : "";
            in[i] = j_parse(a, strlen(a));
            if (in[i] && in[i]->t != J_OBJ) { j_free(in[i]); in[i] = NULL; }
        }
        JVal *m = assistant_message(&h, &s, in);
        if (m) j_arr_add(h.msgs, m);
        JVal *blocks = j_arr();
        for (size_t i = 0; i < s.ntool; i++) {
            char *out = NULL;
            int fail = 0;
            REQUIRE(run_tool(&ops, s.tools[i].name, in[i], &out, &fail) == 0);
            REQUIRE(out != NULL);
            /* every second result comes with a picture */
            static const char PICTURE[] = "[{\"type\":\"image\",\"source\":{\"type\":\"base64\","
                                          "\"media_type\":\"image/png\",\"data\":\"iVBORw==\"}}]";
            add_result(&h, blocks, s.tools[i].id, out, fail,
                       i % 2 ? j_parse(PICTURE, sizeof PICTURE - 1) : NULL);
            free(out);
            j_free(in[i]);
        }
        free(in);
        char *js = j_dump(h.msgs);
        JVal *back = j_parse(js, strlen(js));
        REQUIRE(back != NULL);
        j_free(back);
        free(js);
        j_free(blocks);
        j_free(h.msgs);
        h.msgs = NULL;
        stream_free(&s);
    }
}
