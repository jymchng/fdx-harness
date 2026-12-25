/* fdx - tool_schema.h: tool declarations sent to external models.
 *
 * One table describes every tool provider_http.c can execute. It is emitted
 * for both dialects in table order, so the serialized declarations are
 * byte-stable and stay in the provider's prompt cache. */
#ifndef FDX_TOOL_SCHEMA_H
#define FDX_TOOL_SCHEMA_H

#include "../config.h"
#include <stddef.h>
#include "../ipc/json.h"

/* Owned array: [{name, description, input_schema}] (Anthropic) or
 * [{type:"function", function:{name, description, parameters}}] (OpenAI). */
JVal *tool_schema_build(int anthropic);
/* the same with nothing but these (NULL-terminated) */
JVal *tool_schema_build_only(int anthropic, AsksWhom asks, const char *const *names);

/* The same for a session of `fdx -p`: without the tools that need a person to
 * answer (AskUserQuestion, ExitPlanMode). Both leave out what --tools, --bare
 * and --disable-slash-commands take away (runopts.h). */
JVal *tool_schema_build_for(int anthropic, AsksWhom asks);

/* 1 when fdx has a tool of this name */
int tool_schema_known(const char *name);

/* The tool that takes the answer of a run with --json-schema: its input is the
 * schema. Nothing is added without one. */
#define STRUCTURED_OUTPUT "StructuredOutput"
void tool_schema_add_output(JVal *arr, const JVal *schema, int anthropic);

/* Check a model-supplied argument object against the declaration: required
 * arguments must be present and typed values must have the declared type.
 * Returns 0 when valid, -1 with a message for the model otherwise. */
int tool_schema_check(const char *name, const JVal *input, char *err, size_t errn);

/* Append the session's MCP tools to declarations made by tool_schema_build().
 * mcp is the array of mcp_tools_json(): [{name, description, input_schema}].
 * One tool the API would refuse makes it refuse the whole request, so a name
 * that is a duplicate or too long for the dialect is left out, and a schema
 * that is not an object is replaced by an empty one. Returns the number of
 * tools added. */
/* `left` (or NULL) gets the names that this dialect cannot take. */
int tool_schema_add_mcp(JVal *arr, const JVal *mcp, int anthropic, JVal *left);
/* How many tools one request may declare. */
size_t tool_schema_room(int anthropic);

/* Tell the Agent tool which kinds there are: [{"name", "description"}]. */
void tool_schema_set_agents(JVal *arr, const JVal *kinds, int anthropic);
/* Take away what offered() does not let through. */
void tool_schema_keep(JVal *arr, int anthropic, int (*offered)(void *ud, const char *name), void *ud);

#endif
