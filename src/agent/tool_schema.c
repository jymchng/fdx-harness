/* fdx - tool_schema.c: declared tools and argument validation.
 *
 * Declare only what run_tool() in provider_http.c really executes, with the
 * same argument names. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tool_schema.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

typedef struct {
    const char *name;
    const char *description;
    const char *schema;     /* JSON Schema object */
} ToolDecl;

static const ToolDecl TOOLS[] = {
    { "Read",
      "Read a text file in the project. Returns the file content without line "
      "numbers. By default at most 2000 lines are returned; use offset and "
      "limit to read other parts of a longer file.",
      "{\"type\":\"object\",\"properties\":{"
      "\"file_path\":{\"type\":\"string\",\"description\":\"File path, relative to the project directory\"},"
      "\"offset\":{\"type\":\"integer\",\"description\":\"1-based line number to start from\"},"
      "\"limit\":{\"type\":\"integer\",\"description\":\"Maximum number of lines to return\"}},"
      "\"required\":[\"file_path\"]}" },
    { "Write",
      "Create a file, or replace the whole content of an existing file. Missing "
      "parent directories are created. Prefer Edit for changing part of a file.",
      "{\"type\":\"object\",\"properties\":{"
      "\"file_path\":{\"type\":\"string\",\"description\":\"File path, relative to the project directory\"},"
      "\"content\":{\"type\":\"string\",\"description\":\"The complete new file content\"}},"
      "\"required\":[\"file_path\",\"content\"]}" },
    { "Edit",
      "Replace text in an existing file. Only the first exact occurrence of "
      "old_string is replaced, so include enough surrounding text to identify "
      "the right place. Read the file first.",
      "{\"type\":\"object\",\"properties\":{"
      "\"file_path\":{\"type\":\"string\",\"description\":\"File path, relative to the project directory\"},"
      "\"old_string\":{\"type\":\"string\",\"description\":\"Exact text to replace, including whitespace\"},"
      "\"new_string\":{\"type\":\"string\",\"description\":\"Replacement text\"}},"
      "\"required\":[\"file_path\",\"old_string\",\"new_string\"]}" },
    { "Bash",
      "Run a shell command with /bin/sh in the project directory and return its "
      "combined output. Commands are stopped after 60 seconds. Set "
      "run_in_background to keep a long command running while you do other "
      "work; read it with BashOutput and stop it with KillShell.",
      "{\"type\":\"object\",\"properties\":{"
      "\"command\":{\"type\":\"string\",\"description\":\"The command to run\"},"
      "\"run_in_background\":{\"type\":\"boolean\",\"description\":\"Start the command in the background and return a shell id at once\"},"
      "\"description\":{\"type\":\"string\",\"description\":\"Short label for the background task\"}},"
      "\"required\":[\"command\"]}" },
    { "BashOutput",
      "Read the output collected so far from a background shell started with "
      "Bash run_in_background. Returns the most recent output.",
      "{\"type\":\"object\",\"properties\":{"
      "\"shell_id\":{\"type\":\"string\",\"description\":\"Shell id returned by Bash (proc-N)\"},"
      "\"filter\":{\"type\":\"string\",\"description\":\"Only return lines containing this text\"}},"
      "\"required\":[\"shell_id\"]}" },
    { "KillShell",
      "Stop a background shell started with Bash run_in_background.",
      "{\"type\":\"object\",\"properties\":{"
      "\"shell_id\":{\"type\":\"string\",\"description\":\"Shell id returned by Bash (proc-N)\"}},"
      "\"required\":[\"shell_id\"]}" },
    { "Grep",
      "Search the content of all project files for a literal text, ignoring case. "
      "Regular expressions are not supported. Returns path:line: text matches.",
      "{\"type\":\"object\",\"properties\":{"
      "\"pattern\":{\"type\":\"string\",\"description\":\"Literal text to search for\"}},"
      "\"required\":[\"pattern\"]}" },
    { "LS",
      "List the entries of one directory. Directories end with a slash.",
      "{\"type\":\"object\",\"properties\":{"
      "\"path\":{\"type\":\"string\",\"description\":\"Directory path, relative to the project directory (default: the project directory)\"}}}" },
    { "Agent",
      "Start a subagent that works on a separate task in the background. Returns "
      "the subagent's name at once; collect its result with TaskOutput.",
      "{\"type\":\"object\",\"properties\":{"
      "\"description\":{\"type\":\"string\",\"description\":\"Short label for the task\"},"
      "\"prompt\":{\"type\":\"string\",\"description\":\"Complete instructions for the subagent\"},"
      "\"subagent_type\":{\"type\":\"string\",\"enum\":[\"planner\",\"researcher\",\"architect\","
      "\"coder\",\"tester\",\"debugger\",\"reviewer\"],\"description\":\"Role (default: coder)\"}},"
      "\"required\":[\"description\",\"prompt\"]}" },
    { "TaskOutput",
      "Wait for subagents started with Agent and return their results. Set "
      "block to false to read their current status without waiting.",
      "{\"type\":\"object\",\"properties\":{"
      "\"agent\":{\"type\":\"string\",\"description\":\"Subagent name, or all (default: all)\"},"
      "\"task_id\":{\"type\":\"string\",\"description\":\"Alias for agent (older clients)\"},"
      "\"block\":{\"type\":\"boolean\",\"description\":\"Wait for completion (default true)\"},"
      "\"timeout\":{\"type\":\"integer\",\"description\":\"Maximum wait in milliseconds (default 30000, at most 600000)\"}}}" },
    { "TaskStop",
      "Stop a subagent started with Agent. Its descendants are stopped too.",
      "{\"type\":\"object\",\"properties\":{"
      "\"agent\":{\"type\":\"string\",\"description\":\"Subagent name returned by Agent\"},"
      "\"task_id\":{\"type\":\"string\",\"description\":\"Alias for agent (older clients)\"}}}" },
};
#define NTOOLS (sizeof TOOLS / sizeof TOOLS[0])

JVal *tool_schema_build(int anthropic) {
    JVal *arr = j_arr();
    for (size_t i = 0; i < NTOOLS; i++) {
        const ToolDecl *d = &TOOLS[i];
        JVal *decl = j_obj();
        j_obj_set(decl, "name", j_str(d->name));
        j_obj_set(decl, "description", j_str(d->description));
        j_obj_set(decl, anthropic ? "input_schema" : "parameters",
                  j_parse(d->schema, strlen(d->schema)));
        if (!anthropic) {
            JVal *wrap = j_obj();
            j_obj_set(wrap, "type", j_str("function"));
            j_obj_set(wrap, "function", decl);
            decl = wrap;
        }
        j_arr_add(arr, decl);
    }
    return arr;
}

int tool_schema_check(const char *name, const JVal *input, char *err, size_t errn) {
    const ToolDecl *d = NULL;
    for (size_t i = 0; i < NTOOLS && !d; i++)
        if (!strcasecmp(TOOLS[i].name, name)) d = &TOOLS[i];
    if (!d) return 0;   /* undeclared alias: run_tool() decides */

    JVal *schema = j_parse(d->schema, strlen(d->schema));
    JVal *req = j_obj_get(schema, "required");
    JVal *props = j_obj_get(schema, "properties");
    int rc = 0;
    for (size_t i = 0; i < j_arr_len(req) && rc == 0; i++) {
        const char *k = j_as_str(j_arr_get(req, i), "");
        if (!j_obj_get(input, k)) {
            snprintf(err, errn, "%s: missing required argument '%s'", d->name, k);
            rc = -1;
        }
    }
    for (size_t i = 0; props && i < props->n && rc == 0; i++) {
        const JVal *v = j_obj_get(input, props->keys[i]);
        if (!v) continue;
        const char *type = j_as_str(j_obj_get(props->items[i], "type"), "");
        int is_int = !strcmp(type, "integer");
        int is_bool = !strcmp(type, "boolean");
        int want = is_int ? J_NUM : is_bool ? J_BOOL : J_STR;
        if ((int)v->t != want) {
            snprintf(err, errn, "%s: argument '%s' must be %s", d->name,
                     props->keys[i], is_int ? "an integer"
                     : is_bool ? "a boolean" : "a string");
            rc = -1;
        }
    }
    j_free(schema);
    return rc;
}
