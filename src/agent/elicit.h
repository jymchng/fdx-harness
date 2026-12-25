/* fdx - elicit.h: a question of an MCP server to the person (elicitation/create). */
#ifndef FDX_ELICIT_H
#define FDX_ELICIT_H

#include "agent.h"
#include "../ipc/json.h"

/* Wait until no other question of `a` is open, then make `ap` the open one.
 * 0 = *cancel came first. */
int  agent_ask_open(Agent *a, Approval *ap, volatile int *cancel);

/* The answer of the hooks, or of the person, as the server gets it (owned).
 * may_ask 0: there is no person, so what no hook answers is cancelled. */
JVal *agent_elicit(Agent *a, int may_ask, const char *server, const JVal *params, volatile int *cancel);

#endif
