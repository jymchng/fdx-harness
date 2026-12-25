/* fdx - webtools.h: WebFetch with its question, WebSearch at Anthropic.
 *
 * WebFetch: the small fast model reads the page and answers the question; the
 * agent gets the answer. What a page says is a stranger's text, for both.
 *
 * WebSearch: at the search address of the settings when there is one; else,
 * with the provider anthropic at Anthropic's own address, with the search tool
 * of the API; else the tool is not offered. */
#ifndef FDX_WEBTOOLS_H
#define FDX_WEBTOOLS_H

#include "../ipc/json.h"
#include "tools.h"

struct Config;
struct AgentMgr;

/* Is "WebFetch" or "WebSearch" there with these settings? 1 for other tools. */
int webtools_offered(const struct Config *cfg, const char *tool);

/* in: the arguments as the model gave them, or NULL. model: that of the agent
 * that calls. */
ToolResult webtools_fetch(struct AgentMgr *m, const char *url, const JVal *in, volatile int *cancel);
ToolResult webtools_search(struct AgentMgr *m, const char *query, const JVal *in, const char *model, volatile int *cancel);

/* With -p the limit of searches is one for each prompt. */
void webtools_new_prompt(void);
/* May one more search run now? They come back with time (now: now_ms()). */
int webtools_take_search(int print_mode, int64_t now);

#endif
