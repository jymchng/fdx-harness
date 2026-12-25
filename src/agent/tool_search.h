/* fdx - tool_search.h: MCP tools that the model loads when it needs them.
 *
 * As ENABLE_TOOL_SEARCH documents: the model gets the names of the MCP tools
 * and what their servers say of themselves; ToolSearch loads the definitions.
 * fdx does the search itself, so it works with every provider. The provider
 * (provider_http.c) keeps what is loaded; here is what needs no provider. */
#ifndef FDX_TOOL_SEARCH_H
#define FDX_TOOL_SEARCH_H

#include "../ipc/json.h"

#define TOOL_SEARCH "ToolSearch"
#define TOOL_MCP_WAIT "WaitForMcpServers"
/* the end of the row about tools that a request cannot have; fdx -p says it on stderr */
#define TOOLS_LEFT_OUT " left out: too many or with too long a name for this provider"

/* ENABLE_TOOL_SEARCH: 1 = the tools are to be deferred. `tokens` is what their
 * definitions take of the `window`; `was`: it was on in this conversation. */
int tool_search_wanted(long tokens, long window, int was);

/* The characters a description may have: loaded = through ToolSearch. */
long tool_search_limit(int loaded);
/* `text` cut to so many characters (malloc'd). */
char *tool_search_cut(const char *text, long max);

/* The declaration of ToolSearch, as mcp_tools_json() lists a tool. */
JVal *tool_search_decl(void);
/* .. and of the tool that waits for a server while tool search is off. */
JVal *tool_wait_decl(void);

/* The names (owned array) of those `tools` that a query asks for, the best
 * first: "select:A,B", or words, where +word has to be in the name. `missing`
 * gets the selected names that are none of them. */
JVal *tool_search_find(const JVal *tools, const char *query, int max, JVal *missing);

/* What the model is told of the servers and their tools (malloc'd, "" for
 * nothing). servers: [{name, instructions, connecting, problem}]; `waiter`:
 * the tool that waits for one. */
char *tool_search_note(const JVal *deferred, const JVal *servers, const char *waiter);

#endif
