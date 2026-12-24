/* fdx - fuzz_mcp.c: what an MCP server writes. The input is the server's whole
 * output; the client goes through the handshake, the lists and two calls. */
#include "../../src/agent/mcp.c"
#include "fuzz.h"

const char *const fuzz_tokens[] = {
    "\n", "\r\n", "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":", "\"id\":1,", "\"id\":2,", "\"id\":3,", "\"id\":4,",
    "\"id\":5,", "\"id\":6,", "\"method\":\"roots/list\"", "\"result\":{", "\"error\":{", "\"tools\":[",
    "\"name\":\"", "\"inputSchema\":", "\"nextCursor\":\"2\"", "\"resources\":[", "\"uri\":\"", "\"prompts\":[",
    "\"content\":[", "\"type\":\"text\"", "\"type\":\"image\"", "\"data\":\"====\"", "\"structuredContent\":",
    "\"isError\":true", "\"messages\":[", "null", "{}", "[]", NULL
};

static void fuzz_one(const char *data, size_t n) {
    static McpSet *m;
    static FILE *f;
    if (!m) {
        log_set_level(LOG_ERROR);
        m = mcp_set_new();
        f = tmpfile();
        REQUIRE(m && f);
    }
    rewind(f);
    REQUIRE(ftruncate(fileno(f), 0) == 0);
    REQUIRE(pwrite(fileno(f), data, n, 0) == (ssize_t)n);
    REQUIRE(lseek(fileno(f), 0, SEEK_SET) == 0);

    McpServer *s = &m->srv[0];
    m->n = 1;
    snprintf(s->cfg.name, sizeof s->cfg.name, "s");
    s->in_fd = open("/dev/null", O_WRONLY);
    s->out_fd = dup(fileno(f));
    s->pid = -1;
    s->alive = 1;
    s->next_id = 0;
    sb_clear(&s->rbuf);
    if (mcp_initialize(s, 1000) == 0) {
        mcp_fetch_tools(m, s, 1000);
        mcp_fetch_resources(m, s, 1000);
        mcp_fetch_prompts(m, s, 1000);
        char *out = NULL, err[160];
        if (s->ntools) {
            char full[sizeof s->tools[0].full];
            snprintf(full, sizeof full, "%s", s->tools[0].full);
            mcp_call_tool(m, full, "{}", &out, err, sizeof err);
            free(out);
        }
        out = NULL;
        if (s->nprompts) {
            char name[sizeof s->prompts[0].name];
            snprintf(name, sizeof name, "%s", s->prompts[0].name);
            mcp_get_prompt(m, "s", name, "{\"topic\":1}", &out, err, sizeof err);
            free(out);
        }
        j_free(mcp_tools_json(m));
        j_free(mcp_resources_json(m));
        j_free(mcp_prompts_json(m));
        j_free(mcp_status_json(m));
    }
    mcp_server_stop(s);
    mcp_server_clear_catalog(s);
    for (int k = 0; k < s->nprompts; k++) {
        free(s->prompts[k].description);
        free(s->prompts[k].arguments_json);
    }
    s->nprompts = m->nprompt = 0;
    mcp_recount(m);
}
