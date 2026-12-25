/* fdx - tool_schema.c: declared tools and argument validation.
 *
 * Declare only what run_tool() in provider_http.c really executes, with the
 * same argument names. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tool_schema.h"
#include "tasks.h"
#include "tool_search.h"
#include "../engine/engine.h"
#include "../runopts.h"
#include "prompt_cache.h"
#include "../log.h"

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
      "Read a file in the project. A text file comes back with line numbers, by "
      "default at most 2000 lines; use offset and limit for other parts of a longer "
      "one. PNG, JPEG, GIF and WebP pictures and PDF files are shown to you; give "
      "pages for a PDF file of more than 10 pages. A .ipynb notebook comes back as "
      "its cells with their outputs; offset and limit count cells there.",
      "{\"type\":\"object\",\"properties\":{"
      "\"file_path\":{\"type\":\"string\",\"description\":\"File path, relative to the project directory\"},"
      "\"offset\":{\"type\":\"integer\",\"description\":\"1-based line number to start from\"},"
      "\"limit\":{\"type\":\"integer\",\"description\":\"Maximum number of lines to return\"},"
      "\"pages\":{\"type\":\"string\",\"description\":\"PDF files only: a page or a range such as 1-5, at most 20 pages\"}},"
      "\"required\":[\"file_path\"]}" },
    { "Write",
      "Create a file, or replace the whole content of an existing file. Missing "
      "parent directories are created. Prefer Edit for changing part of a file.",
      "{\"type\":\"object\",\"properties\":{"
      "\"file_path\":{\"type\":\"string\",\"description\":\"File path, relative to the project directory\"},"
      "\"content\":{\"type\":\"string\",\"description\":\"The complete new file content\"}},"
      "\"required\":[\"file_path\",\"content\"]}" },
    { "Edit",
      "Replace text in an existing file. old_string must occur exactly once "
      "unless replace_all is true; include enough surrounding text to identify "
      "the right place. Read the file first.",
      "{\"type\":\"object\",\"properties\":{"
      "\"file_path\":{\"type\":\"string\",\"description\":\"File path, relative to the project directory\"},"
      "\"old_string\":{\"type\":\"string\",\"description\":\"Exact text to replace, including whitespace\"},"
      "\"new_string\":{\"type\":\"string\",\"description\":\"Replacement text\"},"
      "\"replace_all\":{\"type\":\"boolean\",\"description\":\"Replace every occurrence (default: false)\"}},"
      "\"required\":[\"file_path\",\"old_string\",\"new_string\"]}" },
    { "Bash",
      "Run a command with the user's shell and return its combined output. A cd "
      "stays for later commands while it ends in the project or a folder added to "
      "it; variables do not stay. A command that reaches its timeout (default "
      "2 minutes) goes on in the background. The whole of a long output goes to a file that is named. "
      "Set run_in_background to keep a long command running while you do other "
      "work; read it with BashOutput and stop it with KillShell.",
      "{\"type\":\"object\",\"properties\":{"
      "\"command\":{\"type\":\"string\",\"description\":\"The command to run\"},"
      "\"description\":{\"type\":\"string\",\"description\":\"Short description of what the command does (or a label for the background task)\"},"
      "\"timeout\":{\"type\":\"integer\",\"description\":\"Timeout in milliseconds (default 120000, at most 600000)\"},"
      "\"run_in_background\":{\"type\":\"boolean\",\"description\":\"Start the command in the background and return a shell id at once\"},"
      "\"dangerouslyDisableSandbox\":{\"type\":\"boolean\",\"description\":\"Run it outside the sandbox, when one is on and has made the command fail. The user is asked\"}},"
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
    { "Glob",
      "Find files by name pattern, newest first. Supports *, ?, [...] and ** "
      "(crossing directories); a pattern without '/' matches the file name at "
      "any depth.",
      "{\"type\":\"object\",\"properties\":{"
      "\"pattern\":{\"type\":\"string\",\"description\":\"Glob pattern, e.g. \\\"**/*.c\\\" or \\\"*.md\\\"\"},"
      "\"path\":{\"type\":\"string\",\"description\":\"Directory to search, relative to the project (default: project root)\"}},"
      "\"required\":[\"pattern\"]}" },
    { "Grep",
      "Search file contents with a regular expression in the syntax of ripgrep. "
      "A brace, bracket or parenthesis meant as a character needs a backslash: "
      "interface\\{\\}. Files that .gitignore names are skipped; to search one, "
      "give its path. Binary files are skipped.",
      "{\"type\":\"object\",\"properties\":{"
      "\"pattern\":{\"type\":\"string\",\"description\":\"Regular expression to search for\"},"
      "\"path\":{\"type\":\"string\",\"description\":\"File or directory to search, relative to the project (default: project root)\"},"
      "\"glob\":{\"type\":\"string\",\"description\":\"Only search files matching this glob, e.g. \\\"*.c\\\" or \\\"src/**/*.{ts,tsx}\\\"\"},"
      "\"type\":{\"type\":\"string\",\"description\":\"Only search files of this language, e.g. py, rust, js\"},"
      "\"output_mode\":{\"type\":\"string\",\"enum\":[\"content\",\"files_with_matches\",\"count\"],\"description\":\"content: the matching lines; files_with_matches: file paths only (default); count: matching lines per file and the total\"},"
      "\"-i\":{\"type\":\"boolean\",\"description\":\"Case-insensitive search\"},"
      "\"-n\":{\"type\":\"boolean\",\"description\":\"Line numbers in content mode (default: true)\"},"
      "\"-o\":{\"type\":\"boolean\",\"description\":\"Only the matched part of each line, in content mode\"},"
      "\"-A\":{\"type\":\"integer\",\"description\":\"Lines to show after each match, in content mode\"},"
      "\"-B\":{\"type\":\"integer\",\"description\":\"Lines to show before each match, in content mode\"},"
      "\"-C\":{\"type\":\"integer\",\"description\":\"Lines to show before and after each match, in content mode\"},"
      "\"context\":{\"type\":\"integer\",\"description\":\"The same as -C\"},"
      "\"multiline\":{\"type\":\"boolean\",\"description\":\"A match may go over several lines, and . matches a line break (default: false)\"},"
      "\"head_limit\":{\"type\":\"integer\",\"description\":\"Maximum result lines or files (default 250)\"},"
      "\"offset\":{\"type\":\"integer\",\"description\":\"Result lines or files to skip first\"}},"
      "\"required\":[\"pattern\"]}" },
    { "LS",
      "List the entries of one directory. Directories end with a slash.",
      "{\"type\":\"object\",\"properties\":{"
      "\"path\":{\"type\":\"string\",\"description\":\"Directory path, relative to the project directory (default: the project directory)\"}}}" },
    { "Agent",
      "Start a subagent that works on a separate task in the background. Returns "
      "the subagent's id at once; its result comes to you by itself when it is "
      "done, so end your turn or go on. Wait with TaskOutput only when you need it first. Each call "
      "starts a new agent that knows only its prompt; SendMessage goes on with "
      "one that is there.",
      "{\"type\":\"object\",\"properties\":{"
      "\"description\":{\"type\":\"string\",\"description\":\"Short label for the task\"},"
      "\"prompt\":{\"type\":\"string\",\"description\":\"Complete instructions for the subagent\"},"
      "\"subagent_type\":{\"type\":\"string\",\"description\":\"Kind of agent (default: general-purpose)\"},"
      "\"model\":{\"type\":\"string\",\"enum\":[\"sonnet\",\"opus\",\"haiku\",\"fable\"],\"description\":\"Model for this agent, before the one of its kind (default: that of its kind, else yours)\"},"
      "\"effort\":{\"type\":\"string\",\"enum\":[\"low\",\"medium\",\"high\",\"xhigh\",\"max\"],\"description\":\"Effort level for this agent; only when the user asks for one\"}},"
      "\"required\":[\"description\",\"prompt\"]}" },
    { "TaskOutput",
      "Wait for subagents started with Agent and return their results. Set "
      "block to false to read their current status without waiting.",
      "{\"type\":\"object\",\"properties\":{"
      "\"agent\":{\"type\":\"string\",\"description\":\"Subagent name, or all (default: all)\"},"
      "\"task_id\":{\"type\":\"string\",\"description\":\"Alias for agent (older clients)\"},"
      "\"block\":{\"type\":\"boolean\",\"description\":\"Wait for completion (default true)\"},"
      "\"timeout\":{\"type\":\"integer\",\"description\":\"Maximum wait in milliseconds (default 30000, at most 600000)\"}}}" },
    { "AskUserQuestion",
      "Ask the user one or more short questions when a decision cannot be "
      "made from the code alone. Each question has a header, an optional "
      "multiSelect flag and 2-4 options with a label and description. The "
      "user's answer comes back as the tool result.",
      "{\"type\":\"object\",\"properties\":{\"questions\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"q"
      "uestion\":{\"type\":\"string\",\"description\":\"The question to ask\"},\"header\":{\"type\":\"string\",\"descriptio"
      "n\":\"Short label (max ~12 chars)\"},\"multiSelect\":{\"type\":\"boolean\",\"description\":\"Allow more than one"
      " answer\"},\"options\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"label\":{\"type\":\"string\","
      "\"description\":\"Option label\"},\"description\":{\"type\":\"string\",\"description\":\"What the option means\"}}"
      ",\"required\":[\"label\"]}}},\"required\":[\"question\",\"options\"]}}},\"required\":[\"questions\"]}" },
    { "NotebookEdit",
      "Edit one cell of a Jupyter .ipynb notebook: replace its source, insert a "
      "new cell, or delete one. Name the cell by cell_id or cell_index. An insert "
      "goes after cell_id, at cell_index, or first when neither is given.",
      "{\"type\":\"object\",\"properties\":{\"notebook_path\":{\"type\":\"string\",\"description\":\"Path to the .ipynb no"
      "tebook\"},\"cell_id\":{\"type\":\"string\",\"description\":\"Target cell id (preferred over cell_index)\"},\"cel"
      "l_index\":{\"type\":\"integer\",\"description\":\"0-based target index; equal to the cell count appends on i"
      "nsert\"},\"new_source\":{\"type\":\"string\",\"description\":\"New source for the cell (replace/insert)\"},\"cel"
      "l_type\":{\"type\":\"string\",\"enum\":[\"code\",\"markdown\",\"raw\"],\"description\":\"Cell type for insert (defau"
      "lt code)\"},\"edit_mode\":{\"type\":\"string\",\"enum\":[\"replace\",\"insert\",\"delete\"],\"description\":\"Edit ope"
      "ration (default replace)\"}},\"required\":[\"notebook_path\"]}" },
    { "TodoWrite",
      "Replace the session's todo checklist. Use it to track multi-step work: "
      "one item per step, with its current status.",
      "{\"type\":\"object\",\"properties\":{"
      "\"todos\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{"
      "\"content\":{\"type\":\"string\",\"description\":\"What to do, imperative\"},"
      "\"status\":{\"type\":\"string\",\"enum\":[\"pending\",\"in_progress\",\"completed\"]},"
      "\"activeForm\":{\"type\":\"string\",\"description\":\"Present continuous form shown while in progress\"}},"
      "\"required\":[\"content\",\"status\"]}}},"
      "\"required\":[\"todos\"]}" },
    { "TaskCreate",
      "Add a task to the session's task list, which the person sees. Use it to track work of several steps: one "
      "task for each step. It starts as pending; TaskUpdate changes it.",
      "{\"type\":\"object\",\"properties\":{"
      "\"subject\":{\"type\":\"string\",\"description\":\"What to do, short and imperative\"},"
      "\"description\":{\"type\":\"string\",\"description\":\"What belongs to it, and when it is done\"},"
      "\"activeForm\":{\"type\":\"string\",\"description\":\"Present continuous form shown while in progress\"},"
      "\"metadata\":{\"type\":\"object\",\"description\":\"Anything to keep with it\"}},"
      "\"required\":[\"subject\",\"description\"]}" },
    { "TaskGet",
      "Read one task with its description, what it waits for and what waits for it.",
      "{\"type\":\"object\",\"properties\":{\"taskId\":{\"type\":\"string\"}},\"required\":[\"taskId\"]}" },
    { "TaskList",
      "List all tasks with status, owner and what they still wait for.",
      "{\"type\":\"object\",\"properties\":{}}" },
    { "TaskUpdate",
      "Change a task: set it to in_progress before you begin with it and to completed when it is really done, "
      "or change its text or dependencies. The status deleted takes it off the list.",
      "{\"type\":\"object\",\"properties\":{"
      "\"taskId\":{\"type\":\"string\"},"
      "\"status\":{\"type\":\"string\",\"enum\":[\"pending\",\"in_progress\",\"completed\",\"deleted\"]},"
      "\"subject\":{\"type\":\"string\"},\"description\":{\"type\":\"string\"},\"activeForm\":{\"type\":\"string\"},"
      "\"owner\":{\"type\":\"string\",\"description\":\"Name of the agent that does it\"},"
      "\"addBlockedBy\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Tasks that must be done before it\"},"
      "\"addBlocks\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Tasks that wait for it\"},"
      "\"metadata\":{\"type\":\"object\",\"description\":\"Merged with what is there; null takes a key away\"}},"
      "\"required\":[\"taskId\"]}" },
    { "EnterPlanMode",
      "Propose plan mode to the person before work that is not simple: several ways to do it, many files, or "
      "unclear requirements. When they agree you only read until your plan is approved, see ExitPlanMode. Not for "
      "small changes or for questions.",
      "{\"type\":\"object\",\"properties\":{}}" },
    { "Monitor",
      "Run a command in the background and get each line it writes as it comes, "
      "also after your turn has ended: errors in a log, a changed CI status, new "
      "files. The command must write only what you want to react to (filter with "
      "grep --line-buffered; print a polled status only when it changes) and "
      "end when it is done. Too many lines at once are left out. The "
      "permission rules of Bash apply. TaskStop with the returned id ends it.",
      "{\"type\":\"object\",\"properties\":{"
      "\"command\":{\"type\":\"string\",\"description\":\"The shell command or script\"},"
      "\"description\":{\"type\":\"string\",\"description\":\"What is watched, in a few words\"},"
      "\"timeout_ms\":{\"type\":\"integer\",\"description\":\"It ends after this time: 300000 (default) to at most 1800000\"}},"
      "\"required\":[\"command\",\"description\"]}" },
    { "CronCreate",
      "Schedule a prompt for later in this session: a reminder for once, or "
      "work that repeats. It is sent to you between turns, as if the user had "
      "typed it, while the user has the session open or in the background. Times are local. A repeated task ends "
      "after 30 days. For a single time name the minute, hour, day and month. "
      "When the exact minute does not matter, take one other than 0 and 30.",
      "{\"type\":\"object\",\"properties\":{"
      "\"cron\":{\"type\":\"string\",\"description\":\"minute hour day-of-month month day-of-week: numbers, *, lists, ranges, steps\"},"
      "\"prompt\":{\"type\":\"string\",\"description\":\"The prompt to send then\"},"
      "\"recurring\":{\"type\":\"boolean\",\"description\":\"true (default): every time it matches; false: once\"}},"
      "\"required\":[\"cron\",\"prompt\"]}" },
    { "CronList",
      "List the scheduled prompts of this session with their ids and next runs.",
      "{\"type\":\"object\",\"properties\":{}}" },
    { "CronDelete",
      "Cancel a scheduled prompt.",
      "{\"type\":\"object\",\"properties\":{"
      "\"id\":{\"type\":\"string\",\"description\":\"The id from CronCreate or CronList\"}},"
      "\"required\":[\"id\"]}" },
    { "ScheduleWakeup",
      "Only in a self-paced loop (/loop without an interval): call it at the "
      "end of every iteration to choose when the next one runs, or with stop "
      "when the task is complete. Wait briefly while something is about to "
      "finish, long when nothing is pending. An iteration that ends without "
      "this call ends the loop.",
      "{\"type\":\"object\",\"properties\":{"
      "\"delay_seconds\":{\"type\":\"integer\",\"description\":\"Seconds until the next iteration, 60 to 3600\"},"
      "\"reason\":{\"type\":\"string\",\"description\":\"Why then, in a few words; the user sees it\"},"
      "\"stop\":{\"type\":\"boolean\",\"description\":\"true ends the loop\"}}}" },
    { "EnterWorktree",
      "Work in a git worktree: a checkout of its own with its own branch, so that changes "
      "do not touch the main checkout. Only when the user asks for a worktree, or the project's "
      "instructions do. Without path a new one is made under .claude/worktrees/ and the session moves "
      "into it; one that has this name is opened. With path the session moves into a worktree that exists.",
      "{\"type\":\"object\",\"properties\":{"
      "\"name\":{\"type\":\"string\",\"description\":\"Name of the new worktree (default: one is made up): letters, "
      "digits, . _ - and / between parts, at most 64 characters\"},"
      "\"path\":{\"type\":\"string\",\"description\":\"An existing worktree of this repository, instead of name\"}}}" },
    { "ExitWorktree",
      "Leave the worktree that the session is in and go back to where it was before. Only when the user asks.",
      "{\"type\":\"object\",\"properties\":{"
      "\"action\":{\"type\":\"string\",\"enum\":[\"keep\",\"remove\"],\"description\":\"keep leaves folder and branch as "
      "they are; remove deletes both, with all the work in them\"},"
      "\"discard_changes\":{\"type\":\"boolean\",\"description\":\"With remove: also while a subagent or a background "
      "command may still work there\"}},"
      "\"required\":[\"action\"]}" },
    { "Skill",
      "Load a skill's instructions into the conversation. The skills there are "
      "stand in a <system-reminder> of the conversation, with what each is for; "
      "the result is the skill's text with the arguments filled in, or the start "
      "of an agent that works on it.",
      "{\"type\":\"object\",\"properties\":{"
      "\"skill\":{\"type\":\"string\",\"description\":\"Skill name, without a leading slash\"},"
      "\"args\":{\"type\":\"string\",\"description\":\"Arguments substituted into the skill\"}},"
      "\"required\":[\"skill\"]}" },
    { "SendMessage",
      "Send a message to a subagent of this session. One at work reads it at its "
      "next step. One that has finished, failed or was stopped with TaskStop goes "
      "on in the background with its whole conversation; collect its new result "
      "with TaskOutput. One that the user stopped takes no message.",
      "{\"type\":\"object\",\"properties\":{"
      "\"to\":{\"type\":\"string\",\"description\":\"Agent id, as Agent or ListAgents gives it\"},"
      "\"message\":{\"type\":\"string\",\"description\":\"What it is to know or do\"}},"
      "\"required\":[\"to\",\"message\"]}" },
    { "ListAgents",
      "List the subagents of this session that SendMessage reaches: id, kind, "
      "state and task.",
      "{\"type\":\"object\",\"properties\":{}}" },
    { "TaskStop",
      "Stop a subagent started with Agent. Its descendants are stopped too.",
      "{\"type\":\"object\",\"properties\":{"
      "\"agent\":{\"type\":\"string\",\"description\":\"Subagent name returned by Agent\"},"
      "\"task_id\":{\"type\":\"string\",\"description\":\"Alias for agent (older clients)\"}}}" },
    { "RemoteFDXSession",
      "Connect to an already-running fdx session through a local (forwarded) "
      "Unix socket. The handle owns only the connection: stop disconnects and "
      "never kills the peer. Actions: connect (socket) returns a handle; send, "
      "receive, ack, stop, attach and list work like LocalFDXSession.",
      "{\"type\":\"object\",\"properties\":{"
      "\"action\":{\"type\":\"string\",\"enum\":[\"connect\",\"send\",\"receive\",\"ack\",\"stop\",\"attach\",\"list\"]},"
      "\"socket\":{\"type\":\"string\",\"description\":\"Absolute path of the forwarded session socket\"},"
      "\"handle\":{\"type\":\"string\"},"
      "\"text\":{\"type\":\"string\"},"
      "\"allow\":{\"type\":\"boolean\"},"
      "\"timeout_ms\":{\"type\":\"integer\"}},"
      "\"required\":[\"action\"]}" },
    { "WebFetch",
      "Fetch a web page and answer a question about it: a small model reads the "
      "page and returns only its answer. Read-only, but it uses "
      "the network, so it follows the network permission policy. A redirect to "
      "another host is reported, not followed: call again with that URL. One call "
      "reads 100,000 characters; the result says how to fetch the next part.",
      "{\"type\":\"object\",\"properties\":{"
      "\"url\":{\"type\":\"string\",\"description\":\"Absolute http(s) URL\"},"
      "\"prompt\":{\"type\":\"string\",\"description\":\"The question about the page, with all that is wanted from it\"},"
      "\"offset\":{\"type\":\"integer\",\"description\":\"Character to begin at, for the next part of a long page\"}},"
      "\"required\":[\"url\",\"prompt\"]}" },
    { "LocalFDXSession",
      "Spawn and drive a private fdx session, on this machine or over SSH. "
      "Actions: spawn (project, task?) returns a handle; spawn_ssh (host, "
      "project, task?, ssh_options?) does so on another machine, where project "
      "is a path; send (handle, text); "
      "receive (handle, timeout_ms) returns the next event; ack (handle, allow) "
      "answers the last approval; stop (handle) ends the process and removes "
      "its private runtime directory; attach (handle) returns its metadata; "
      "list shows live handles.",
      "{\"type\":\"object\",\"properties\":{"
      "\"action\":{\"type\":\"string\",\"enum\":[\"spawn\",\"spawn_ssh\",\"send\",\"receive\",\"ack\",\"stop\",\"attach\",\"list\"]},"
      "\"handle\":{\"type\":\"string\",\"description\":\"Handle returned by spawn\"},"
      "\"project\":{\"type\":\"string\",\"description\":\"Project directory (spawn, spawn_ssh)\"},"
      "\"host\":{\"type\":\"string\",\"description\":\"SSH host, or user@host (spawn_ssh)\"},"
      "\"ssh_options\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Only -p, -i, -l and -J with their values, -4, -6, -v, -q (spawn_ssh)\"},"
      "\"task\":{\"type\":\"string\",\"description\":\"Initial task, optional\"},"
      "\"text\":{\"type\":\"string\",\"description\":\"Message text (send)\"},"
      "\"allow\":{\"type\":\"boolean\",\"description\":\"Approve the pending request (ack)\"},"
      "\"timeout_ms\":{\"type\":\"integer\",\"description\":\"Receive timeout (default 1000)\"}},"
      "\"required\":[\"action\"]}" },
    { "ExitPlanMode",
      "Present a plan for approval and leave plan mode. Only available while "
      "the session is in plan mode: the user accepts (switching to accept-edits "
      "or manual mode), rejects and keeps planning with a comment, or cancels. "
      "Do the read-only research first, then call this with the plan.",
      "{\"type\":\"object\",\"properties\":{"
      "\"plan\":{\"type\":\"string\",\"description\":\"The plan: what you will change and why\"}},"
      "\"required\":[\"plan\"]}" },
    { "WebSearch",
      "Search the web and return the results. Read-only, but it uses the "
      "network, so it follows the network permission policy.",
      "{\"type\":\"object\",\"properties\":{"
      "\"query\":{\"type\":\"string\",\"description\":\"Search query\"},"
      "\"allowed_domains\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Only results from these hosts\"},"
      "\"blocked_domains\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"No results from these hosts; not together with allowed_domains\"}},"
      "\"required\":[\"query\"]}" },
};
#define NTOOLS (sizeof TOOLS / sizeof TOOLS[0])

static void add_decl(JVal *arr, const char *name, const char *description,
                     JVal *schema, int anthropic) {
    JVal *decl = j_obj();
    j_obj_set(decl, "name", j_str(name));
    j_obj_set(decl, "description", j_str(description));
    j_obj_set(decl, anthropic ? "input_schema" : "parameters", schema);
    if (!anthropic) {
        JVal *wrap = j_obj();
        j_obj_set(wrap, "type", j_str("function"));
        j_obj_set(wrap, "function", decl);
        decl = wrap;
    }
    j_arr_add(arr, decl);
}

JVal *tool_schema_build(int anthropic) { return tool_schema_build_only(anthropic, ASKS_PERSON, NULL); }

JVal *tool_schema_build_for(int anthropic, AsksWhom asks) {
    return tool_schema_build_only(anthropic, asks, NULL);
}

JVal *tool_schema_build_only(int anthropic, AsksWhom asks, const char *const *names) {
    JVal *arr = j_arr();
    for (size_t i = 0; i < NTOOLS; i++) {
        const ToolDecl *d = &TOOLS[i];
        size_t k = 0;
        while (names && names[k] && strcmp(names[k], d->name)) k++;
        if (names && !names[k]) continue;
        if (asks == ASKS_NOBODY && (!strcmp(d->name, "AskUserQuestion") || !strcmp(d->name, "ExitPlanMode") ||
                                    !strcmp(d->name, "EnterPlanMode")))
            continue;
        /* a run of `fdx -p` ends with its turn: nothing would come later */
        if ((!strncmp(d->name, "Cron", 4) || !strcmp(d->name, "ScheduleWakeup")) && (asks != ASKS_PERSON || !sched_enabled())) continue;
        if (!run_tool_offered(d->name) || !tasks_offered(d->name)) continue;
        add_decl(arr, d->name, d->description,
                 j_parse(d->schema, strlen(d->schema)), anthropic);
    }
    return arr;
}

void tool_schema_add_output(JVal *arr, const JVal *schema, int anthropic) {
    if (schema)
        add_decl(arr, STRUCTURED_OUTPUT, "Gives the final answer to the person's request. Call it exactly once, when "
                 "the work is done, with the whole answer in the form of this schema. Text outside of it is not read.",
                 prompt_cache_clone(schema), anthropic);
}

int tool_schema_known(const char *name) {
    for (size_t i = 0; i < NTOOLS; i++) if (!strcasecmp(TOOLS[i].name, name)) return 1;
    /* declared only while an MCP server has resources */
    return !strcasecmp(name, TOOL_SEARCH) || !strcasecmp(name, TOOL_MCP_WAIT) || !strcasecmp(name, "ListMcpResourcesTool") || !strcasecmp(name, "ReadMcpResourceTool");
}

/* Documented limits: Messages API names are up to 128 characters; Chat
 * Completions function names up to 64, and 128 tools per request. */
#define OPENAI_NAME_MAX  64
#define OPENAI_TOOLS_MAX 128

static int declared(const JVal *arr, const char *name, int anthropic) {
    for (size_t i = 0; i < j_arr_len(arr); i++) {
        const JVal *d = j_arr_get(arr, i);
        if (!anthropic) d = j_obj_get(d, "function");
        if (!strcmp(j_as_str(j_obj_get(d, "name"), ""), name)) return 1;
    }
    return 0;
}

size_t tool_schema_room(int anthropic) { return anthropic ? SIZE_MAX : OPENAI_TOOLS_MAX; }

static void left_out(JVal *left, const char *name) {
    log_msg(LOG_WARN, "mcp: tool not offered to the model: %s", name);
    if (left) j_arr_add(left, j_str(name));
}

int tool_schema_add_mcp(JVal *arr, const JVal *mcp, int anthropic, JVal *left) {
    int added = 0;
    for (size_t i = 0; i < j_arr_len(mcp); i++) {
        const JVal *t = j_arr_get(mcp, i);
        const char *name = j_as_str(j_obj_get(t, "name"), "");
        if (!name[0] || declared(arr, name, anthropic)) continue;
        if (!anthropic && strlen(name) > OPENAI_NAME_MAX) {
            left_out(left, name);
            continue;
        }
        if (j_arr_len(arr) >= tool_schema_room(anthropic)) {
            left_out(left, name);
            continue;
        }
        const JVal *given = j_obj_get(t, "input_schema");
        JVal *schema = given && given->t == J_OBJ ? prompt_cache_clone(given) : j_obj();
        const char *type = j_as_str(j_obj_get(schema, "type"), "");
        if (strcmp(type, "object")) {
            if (type[0]) { j_free(schema); schema = j_obj(); }
            j_obj_set(schema, "type", j_str("object"));
        }
        const JVal *props = j_obj_get(schema, "properties");
        if (!props || props->t != J_OBJ) j_obj_set(schema, "properties", j_obj());
        const char *desc = j_as_str(j_obj_get(t, "description"), "");
        add_decl(arr, name, desc[0] ? desc : name, schema, anthropic);
        added++;
    }
    return added;
}

/* the part of a declaration that has "name", "description" and the schema */
static JVal *decl_of(JVal *arr, size_t i, int anthropic) {
    JVal *d = j_arr_get(arr, i);
    return anthropic ? d : j_obj_get(d, "function");
}

void tool_schema_set_agents(JVal *arr, const JVal *kinds, int anthropic) {
    for (size_t i = 0; i < j_arr_len(arr); i++) {
        JVal *d = decl_of(arr, i, anthropic);
        if (strcmp(j_as_str(j_obj_get(d, "name"), ""), "Agent") != 0) continue;
        Sb b;
        sb_init(&b);
        sb_addf(&b, "%s\n\nKinds of agents (subagent_type):", j_as_str(j_obj_get(d, "description"), ""));
        JVal *names = j_arr();
        for (size_t k = 0; k < j_arr_len(kinds); k++) {
            const char *name = j_as_str(j_obj_get(j_arr_get(kinds, k), "name"), "");
            sb_addf(&b, "\n- %s: %s", name, j_as_str(j_obj_get(j_arr_get(kinds, k), "description"), ""));
            j_arr_add(names, j_str(name));
        }
        j_obj_set(d, "description", j_str(b.s));
        sb_free(&b);
        JVal *props = j_obj_get(j_obj_get(d, anthropic ? "input_schema" : "parameters"), "properties");
        if (j_arr_len(names)) j_obj_set(j_obj_get(props, "subagent_type"), "enum", names);
        else j_free(names);
    }
}

void tool_schema_keep(JVal *arr, int anthropic, int (*offered)(void *ud, const char *name), void *ud) {
    size_t n = 0;
    for (size_t i = 0; i < arr->n; i++) {
        const char *name = j_as_str(j_obj_get(decl_of(arr, i, anthropic), "name"), "");
        if (offered(ud, name)) arr->items[n++] = arr->items[i];
        else j_free(arr->items[i]);
    }
    arr->n = n;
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
        JVal *spec = props->items[i];
        const char *type = j_as_str(j_obj_get(spec, "type"), "");
        int ok = !strcmp(type, "integer") ? v->t == J_NUM
               : !strcmp(type, "boolean") ? v->t == J_BOOL
               : !strcmp(type, "array") ? v->t == J_ARR
               : !strcmp(type, "object") ? v->t == J_OBJ
               : v->t == J_STR;
        if (!ok) {
            snprintf(err, errn, "%s: argument '%s' must be %s", d->name,
                     props->keys[i],
                     !strcmp(type, "integer") ? "an integer"
                   : !strcmp(type, "boolean") ? "a boolean"
                   : !strcmp(type, "array") ? "an array"
                   : !strcmp(type, "object") ? "an object" : "a string");
            rc = -1;
            break;
        }
        JVal *en = j_obj_get(spec, "enum");
        if (en && v->t == J_STR) {
            int found = 0;
            for (size_t k = 0; k < j_arr_len(en) && !found; k++)
                found = !strcmp(j_as_str(j_arr_get(en, k), ""), v->str);
            if (!found) {
                snprintf(err, errn, "%s: argument '%s' has an unsupported value",
                         d->name, props->keys[i]);
                rc = -1;
            }
        }
    }
    j_free(schema);
    return rc;
}
