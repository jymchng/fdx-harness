/* fdx - provider_mock.c: simulated backend.
 *
 * A rule-based "agent brain" that exercises the full engine pipeline with real
 * tool execution (project inspection, file reads, searches, file creation with
 * approval, command execution with approval) so fdx is fully usable without a
 * model API key. It streams text in small chunks exactly like a remote model
 * would, and honours cancellation.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "provider.h"
#include "config.h"
#include "../util.h"
#include "../text.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef struct {
    const Config *cfg;
    int animated;
} MockCtx;

static int is_cancelled(AgentOps *o) { return o->cancel && *o->cancel; }

/* stream text in small chunks, checking cancellation */
static void emit(AgentOps *o, const char *s) {
    size_t n = strlen(s);
    size_t i = 0;
    while (i < n) {
        if (is_cancelled(o)) return;
        size_t c = 3 + (i % 5);
        if (i + c > n) c = n - i;
        o->text(o->ud, s + i, c);
        i += c;
        if (o->cancel && *o->cancel) return;
        if (o->ud) msleep(10);
    }
}

/* ---- helpers ---- */
static char *word_after(const char *s, const char *kw) {
    const char *p = strcasestr(s, kw);
    if (!p) return NULL;
    p += strlen(kw);
    while (*p == ' ' || *p == ':') p++;
    const char *e = p;
    while (*e && *e != ' ' && *e != '\n' && *e != '"') e++;
    if (e == p) return NULL;
    return xstrndup(p, (size_t)(e - p));
}
static char *rest_after(const char *s, const char *kw) {
    const char *p = strcasestr(s, kw);
    if (!p) return NULL;
    p += strlen(kw);
    while (*p == ' ') p++;
    const char *e = p + strlen(p);
    while (e > p && (e[-1] == ' ' || e[-1] == '\n')) e--;
    if (e == p) return NULL;
    return xstrndup(p, (size_t)(e - p));
}
/* extract @file tokens */
static char **extract_refs(const char *s, size_t *n_out) {
    char **out = NULL; size_t n = 0, cap = 0;
    for (const char *p = s; (p = strchr(p, '@')) != NULL; p++) {
        const char *st = p + 1;
        if (!*st) break;
        const char *e = st;
        while (*e && *e != ' ' && *e != '\t' && *e != '\n' && *e != ',' && *e != ')' && *e != '"') e++;
        if (e == st) continue;
        if (n == cap) { cap = cap ? cap * 2 : 4; out = xrealloc(out, cap * sizeof *out); }
        out[n++] = xstrndup(st, (size_t)(e - st));
        p = e - 1;
    }
    *n_out = n;
    return out;
}
static void free_refs(char **refs, size_t n) {
    for (size_t i = 0; i < n; i++) free(refs[i]);
    free(refs);
}
/* call a tool; returns malloc'd output or NULL (frees on failure paths) */
static char *call_tool(AgentOps *o, const char *name, const char *p, const char *q, const char *r) {
    char *out = NULL; size_t outlen = 0; int fail = 0;
    int rc = o->tool(o->ud, name, p, q, r, &out, &outlen, &fail);
    if (rc == -2) { free(out); return NULL; }
    return out;
}
static void indent_output(AgentOps *o, const char *out, int max_lines) {
    if (!out || !*out) return;
    int lines = 0;
    const char *p = out;
    while (p && *p && lines < max_lines) {
        const char *nl = strchr(p, '\n');
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        o->text(o->ud, "  ", 2);
        o->text(o->ud, p, ll);
        o->text(o->ud, "\n", 1);
        lines++;
        if (!nl) break;
        p = nl + 1;
    }
    if (p && *p && lines >= max_lines) emit(o, "  ...\n");
}

/* ---- scenarios ---- */
static void scenario_list(AgentOps *o) {
    emit(o, "I'll inspect the project structure.\n\n");
    o->op(o->ud, "Listing project structure");
    char *out = call_tool(o, "list", ".", NULL, NULL);
    if (is_cancelled(o)) { free(out); return; }
    if (out) {
        int count = 0;
        for (const char *p = out; *p; p++) if (*p == '\n') count++;
        emit(o, "Here is what the project contains:\n\n");
        o->brk(o->ud);
        indent_output(o, out, 40);
        o->brk(o->ud);
        char msg[256];
        snprintf(msg, sizeof msg, "%d top-level entries. Ask me to read a specific file (e.g. @%s) for details.",
                 count, "README.md");
        emit(o, msg);
        free(out);
    } else {
        emit(o, "I could not list the project directory.");
    }
}

static void scenario_read(AgentOps *o, char **refs, size_t nref) {
    emit(o, "I'll read the referenced files and summarise what I find.\n\n");
    o->brk(o->ud);
    for (size_t i = 0; i < nref; i++) {
        if (is_cancelled(o)) return;
        char desc[256];
        snprintf(desc, sizeof desc, "Reading %s", refs[i]);
        o->op(o->ud, desc);
        char *out = call_tool(o, "read", refs[i], NULL, NULL);
        if (is_cancelled(o)) { free(out); return; }
        if (!out) {
            emit(o, "I could not read ");
            emit(o, refs[i]);
            emit(o, " — check the path (relative to the project root).\n\n");
            o->brk(o->ud);
            continue;
        }
        size_t lines = 0, bytes = strlen(out);
        for (const char *p = out; *p; p++) if (*p == '\n') lines++;
        char head[512];
        snprintf(head, sizeof head, "%s — %zu lines, %.1f KB.\n\n", refs[i], lines + 1, bytes / 1024.0);
        emit(o, head);
        emit(o, "Outline of what I see:\n\n");
        o->brk(o->ud);
        /* crude definition scan: non-indented lines containing "(" and not starting with space */
        int found = 0;
        const char *p = out;
        while (p && *p && found < 8) {
            const char *nl = strchr(p, '\n');
            size_t ll = nl ? (size_t)(nl - p) : strlen(p);
            if (ll > 0 && p[0] != ' ' && p[0] != '\t' && memchr(p, '(', ll) && p[0] != '#') {
                char *line = xstrndup(p, ll);
                char *tr = ellipsize(line, 76);
                o->text(o->ud, "  - ", 4);
                o->text(o->ud, tr, strlen(tr));
                o->text(o->ud, "\n", 1);
                free(tr); free(line);
                found++;
            }
            if (!nl) break;
            p = nl + 1;
        }
        if (found == 0) emit(o, "  - (no obvious top-level definitions found)\n");
        o->brk(o->ud);
        emit(o, "Tell me what to do with it — e.g. 'search usage of it' or 'add a comment to ");
        emit(o, refs[i]);
        emit(o, "'.");
        if (i + 1 < nref) { o->brk(o->ud); }
        free(out);
    }
}

static void scenario_search(AgentOps *o, const char *term) {
    emit(o, "I'll search the project for '");
    emit(o, term);
    emit(o, "'.\n\n");
    o->brk(o->ud);
    o->op(o->ud, "Searching project code");
    int nmatch = 0;
    char *out = call_tool(o, "search", term, NULL, NULL);
    if (is_cancelled(o)) { free(out); return; }
    if (!out) { emit(o, "The search failed."); return; }
    for (const char *p = out; *p; p++) if (*p == '\n') nmatch++;
    char head[128];
    snprintf(head, sizeof head, "Found %d matching %s:\n\n", nmatch, nmatch == 1 ? "line" : "lines");
    emit(o, head);
    o->brk(o->ud);
    indent_output(o, out, 12);
    o->brk(o->ud);
    emit(o, "I can read any of these files next — reference one with @.");
    free(out);
}

static void scenario_create(AgentOps *o, const char *fname, const char *task) {
    emit(o, "I'll create ");
    emit(o, fname);
    emit(o, " with a starter template. This will ask for your approval first.\n\n");
    o->brk(o->ud);

    Sb content; sb_init(&content);
    char datebuf[32];
    now_str(datebuf, sizeof datebuf);
    if (str_ends_with(fname, ".c")) {
        sb_addf(&content, "/* %s - created by fdx agent on %s */\n", fname, datebuf);
        sb_add(&content, "#include <stdio.h>\n\nint main(void) {\n    printf(\"hello from fdx\\n\");\n    return 0;\n}\n");
    } else if (str_ends_with(fname, ".h")) {
        sb_add(&content, "#ifndef FDX_GENERATED_H\n#define FDX_GENERATED_H\n\n/* created by fdx agent */\n\n#endif\n");
    } else if (str_ends_with(fname, ".md")) {
        sb_addf(&content, "# %s\n\nCreated by fdx agent on %s.\n\nTask context: %s\n", path_base(fname), datebuf, task ? task : "(none)");
    } else {
        sb_addf(&content, "created by fdx agent on %s\ntask: %s\n", datebuf, task ? task : "(none)");
    }
    o->op(o->ud, "Creating file");
    char *out = call_tool(o, "create", fname, content.s, NULL);
    sb_free(&content);
    if (is_cancelled(o)) { free(out); return; }
    o->brk(o->ud);
    if (out) {
        emit(o, "The file could not be created: ");
        emit(o, out);
        emit(o, "\n");
        free(out);
    } else {
        emit(o, "Created ");
        emit(o, fname);
        emit(o, ".\n\nType /diff to review the change, or ask me to edit it further.");
    }
}

static void scenario_edit(AgentOps *o, const char *fname) {
    emit(o, "I'll add a review comment to the top of ");
    emit(o, fname);
    emit(o, ". This needs your approval.\n\n");
    o->brk(o->ud);
    o->op(o->ud, "Reading file for edit");
    char *out = call_tool(o, "read", fname, NULL, NULL);
    if (is_cancelled(o)) { free(out); return; }
    if (!out || !*out) { emit(o, "I could not read the file, so I stopped."); free(out); return; }
    /* first line */
    const char *nl = strchr(out, '\n');
    size_t ll = nl ? (size_t)(nl - out) : strlen(out);
    char *first = xstrndup(out, ll);
    free(out);
    char datebuf[32];
    now_str(datebuf, sizeof datebuf);
    Sb newfirst; sb_init(&newfirst);
    if (str_ends_with(fname, ".c") || str_ends_with(fname, ".h") || str_ends_with(fname, ".js") ||
        str_ends_with(fname, ".java") || str_ends_with(fname, ".go"))
        sb_addf(&newfirst, "// Reviewed by fdx agent on %s\n%s", datebuf, first);
    else if (str_ends_with(fname, ".py") || str_ends_with(fname, ".sh") || str_ends_with(fname, ".toml"))
        sb_addf(&newfirst, "# Reviewed by fdx agent on %s\n%s", datebuf, first);
    else
        sb_addf(&newfirst, "%s\n(Reviewed by fdx agent on %s)", first, datebuf);
    o->op(o->ud, "Editing file");
    char *err = call_tool(o, "edit", fname, first, newfirst.s);
    free(first); sb_free(&newfirst);
    if (is_cancelled(o)) { free(err); return; }
    o->brk(o->ud);
    if (err) {
        emit(o, "The edit did not happen: ");
        emit(o, err);
        emit(o, "\n");
        free(err);
    } else {
        emit(o, "Edited ");
        emit(o, fname);
        emit(o, ".\n\nOpen /diff to inspect the change, then press A to accept or R to revert it.");
    }
}

static void scenario_run(AgentOps *o, const char *cmd) {
    emit(o, "I'll run `");
    emit(o, cmd);
    emit(o, "` in the project directory.\n\n");
    o->brk(o->ud);
    o->op(o->ud, "Running command");
    char *out = call_tool(o, "run", cmd, NULL, NULL);
    if (is_cancelled(o)) { free(out); return; }
    o->brk(o->ud);
    if (!out) out = xstrdup("");
    emit(o, "Command output:\n\n");
    o->brk(o->ud);
    indent_output(o, out, 20);
    o->brk(o->ud);
    emit(o, "Anything above is the raw command output. Ask me to run a fix if it failed.");
    free(out);
}

static void scenario_git(AgentOps *o, const char *sub) {
    emit(o, "I'll check git ");
    emit(o, sub);
    emit(o, ".\n\n");
    o->brk(o->ud);
    o->op(o->ud, "Running git");
    char *out = call_tool(o, "git", sub, NULL, NULL);
    if (is_cancelled(o)) { free(out); return; }
    indent_output(o, out ? out : "(no output)", 30);
    free(out);
}

/* plan mode: research, present a plan through ExitPlanMode, then act only
 * when the plan was approved. */
static void scenario_plan(AgentOps *o, const char *task) {
    emit(o, "I'll research the project first, then present a plan.\n\n");
    o->brk(o->ud);
    o->op(o->ud, "Inspecting project structure");
    char *out = call_tool(o, "list", ".", NULL, NULL);
    if (is_cancelled(o)) { free(out); return; }
    if (out) { indent_output(o, out, 10); o->brk(o->ud); free(out); }

    Sb plan; sb_init(&plan);
    sb_addf(&plan, "## Plan for: %s\n\n", task && *task ? task : "the task");
    sb_add(&plan, "1. Inspect the project structure and the relevant files.\n");
    sb_add(&plan, "2. Create plan-demo.txt with a short summary.\n");
    sb_add(&plan, "3. Report what changed.\n");
    emit(o, "Here is the plan I would like to run:\n\n");
    emit(o, plan.s);
    o->brk(o->ud);

    char *res = call_tool(o, "ExitPlanMode", plan.s, NULL, NULL);
    sb_free(&plan);
    if (is_cancelled(o)) { free(res); return; }
    emit(o, "Plan decision: ");
    emit(o, res ? res : "(no answer)");
    emit(o, "\n\n");
    o->brk(o->ud);
    int approved = res && strstr(res, "Plan approved") != NULL;
    free(res);
    if (approved) {
        o->op(o->ud, "Writing plan-demo.txt");
        char *w = call_tool(o, "create", "plan-demo.txt",
                            "created after the plan was approved\n", NULL);
        if (w) { indent_output(o, w, 5); free(w); }
    } else {
        emit(o, "I'll keep planning and wait for your direction.");
    }
}

/* probe <tool> <arg>: deterministic hook for engine gate tests. Calls the
 * named tool once with positional arguments and reports the result. */
static void scenario_probe(AgentOps *o, const char *rest) {
    char tool[64] = "", arg[512] = "";
    sscanf(rest ? rest : "", "%63s %511[^\n]", tool, arg);
    if (!tool[0]) { emit(o, "probe: no tool given"); return; }
    o->op(o->ud, "Probing tool");
    char *out = call_tool(o, tool, arg, "probe content", "probe new content");
    if (is_cancelled(o)) { free(out); return; }
    emit(o, "probe ");
    emit(o, tool);
    emit(o, ": ");
    emit(o, out ? out : "(no output)");
    emit(o, "\n");
    free(out);
}

static void scenario_terminal_long(AgentOps *o) {
    emit(o, "I'll start two long background commands and leave them running.\n\n");
    o->brk(o->ud);
    static const char *cmds[] = {
        "echo first task; sleep 30",
        "echo second task; sleep 25",
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
        o->op(o->ud, "Starting long background command");
        char *out = call_tool(o, "terminal.start", cmds[i], NULL, NULL);
        if (out) out[strcspn(out, "\n")] = 0;     /* the number, without the hint for a model */
        emit(o, "Started ");
        emit(o, out && *out ? out : "nothing");
        emit(o, ".\n");
        free(out);
    }
}

static void scenario_terminal(AgentOps *o) {
    emit(o, "I'll start a background command, read it and stop it.\n\n");
    o->brk(o->ud);

    o->op(o->ud, "Starting background command");
    char *out = call_tool(o, "terminal.start", "echo hello from background; sleep 30", NULL, NULL);
    char id[32] = "";
    if (out) snprintf(id, sizeof id, "%.*s", (int)strcspn(out, "\n"), out);
    free(out);
    emit(o, "Started ");
    emit(o, id[0] ? id : "nothing");
    emit(o, ".\n\n");
    o->brk(o->ud);
    if (!id[0]) return;

    o->op(o->ud, "Reading background output");
    out = call_tool(o, "terminal.read", id, NULL, NULL);
    emit(o, "Output: ");
    emit(o, out && *out ? out : "(no output yet)");
    emit(o, "\n\n");
    o->brk(o->ud);
    free(out);

    o->op(o->ud, "Stopping background command");
    out = call_tool(o, "terminal.stop", id, NULL, NULL);
    emit(o, "Stopped the background command.\n");
    free(out);
}

static void scenario_default(AgentOps *o, const char *task) {
    emit(o, "I'll start by looking at the project so the plan is grounded in the real code.\n\n");
    o->brk(o->ud);
    o->op(o->ud, "Inspecting project structure");
    char *out = call_tool(o, "list", ".", NULL, NULL);
    if (is_cancelled(o)) { free(out); return; }
    if (out) {
        indent_output(o, out, 15);
        o->brk(o->ud);
        free(out);
    }
    emit(o, "Task: ");
    emit(o, task);
    emit(o, "\n\nHere is how I would proceed:\n\n");
    o->brk(o->ud);
    emit(o, "  1. Inspect the relevant files (reference them with @, e.g. @src/main.c).\n");
    emit(o, "  2. Make the changes (I will ask for your approval before writing).\n");
    emit(o, "  3. Run the project's checks and report the results.\n\n");
    o->brk(o->ud);
    emit(o, "fdx is running on the simulated backend, so I paused after planning. Say 'read @file', 'create file.txt', 'search term' or 'run make' to see real executed steps.");
}

static void scenario_markdown(AgentOps *o) {
    emit(o, "# Markdown demo\n\n");
    o->brk(o->ud);
    emit(o, "- top level\n  - nested\n    - deeper nested\n\n");
    emit(o, "1. first ordered\n2. second ordered\n\n");
    emit(o, "> a quoted line\n\n---\n");
}

static void scenario_greet(AgentOps *o) {
    emit(o, "Hi — I'm an fdx agent working in this project.\n\n");
    o->brk(o->ud);
    emit(o, "On the simulated backend you can ask me to:\n\n");
    o->brk(o->ud);
    emit(o, "  - list the files — inspect the project structure\n");
    emit(o, "  - read @path/file.c — read and outline a file\n");
    emit(o, "  - search term — find text across the project\n");
    emit(o, "  - create notes.txt — create a file (with approval)\n");
    emit(o, "  - add a comment to @src/main.c — edit a file (with approval)\n");
    emit(o, "  - run make — execute a command (with approval)\n");
    emit(o, "  - git status / git diff / git log\n\n");
    o->brk(o->ud);
    emit(o, "Anything else becomes a plan you can steer. Ctrl+C interrupts me at any time.");
}

/* ---------------- engine directives (Execution Engine PRD) ----------------
 * The orchestrator hands workers structured prompts starting with "@do:".
 * The simulated backend executes them deterministically: worker tasks write
 * their target artifact, validation tasks run the detected build/test
 * commands, messages answer conversationally, "spawn"/"wait" exercise
 * subagent delegation, "fail" is a test hook that simulates a crashing agent
 * so recovery can be exercised. */

/* parse "@key: value" out of the directive body */
static void directive_field(const char *body, const char *key, char *out, size_t n) {
    out[0] = 0;
    char needle[64];
    snprintf(needle, sizeof needle, "@%s:", key);
    const char *p = strstr(body, needle);
    if (!p) return;
    p += strlen(needle);
    while (*p == ' ') p++;
    const char *e = p;
    while (*e && *e != '\n') e++;
    size_t l = (size_t)(e - p);
    while (l && (p[l - 1] == ' ' || p[l - 1] == '\r')) l--;
    snprintf(out, n, "%.*s", (int)l, p);
}

/* the free-text part of the prompt (title on the first line, then desc) */
static void directive_text(const char *body, char *out, size_t n) {
    const char *p = body;
    const char *nl = strchr(p, '\n');
    if (nl) p = nl + 1;
    /* skip directive lines */
    Sb s; sb_init(&s);
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l && p[0] == '@') { /* directive line */ }
        else { sb_addn(&s, p, l); sb_addch(&s, '\n'); }
        if (!e) break;
        p = e + 1;
    }
    char *t = str_trim(s.s);
    snprintf(out, n, "%s", t[0] ? t : "");
    sb_free(&s);
}

/* helper: does the target already exist? (fs.stat probe; success output
 * starts with "path:", failures carry an error message instead) */
static int target_exists_check(AgentOps *o, const char *path) {
    char *out = call_tool(o, "fs.stat", path, NULL, NULL);
    int exists = out && strncmp(out, "path:", 5) == 0;
    free(out);
    return exists;
}

static void do_task(AgentOps *o, const char *body) {
    char task_id[64] = "", target[192] = "", retry[32] = "";
    char text[1024];
    directive_field(body, "task", task_id, sizeof task_id);
    directive_field(body, "target", target, sizeof target);
    directive_field(body, "retry", retry, sizeof retry);
    directive_text(body, text, sizeof text);
    const char *title = text[0] ? text : "task";

    char *low = str_lower(title);
    int is_validation = strstr(low, "build") || strstr(low, "test") ||
                        strstr(low, "run ") || strstr(low, "make") ||
                        strstr(low, "validate") || strstr(low, "compile");
    int is_research = strstr(low, "research") || strstr(low, "explore") ||
                      strstr(low, "investigate") || strstr(low, "analyze") ||
                      strstr(low, "analyse");
    free(low);

    /* inspect the (isolated) workspace first — grounding in the real tree */
    o->op(o->ud, "Inspecting workspace");
    char *listing = call_tool(o, "list", ".", NULL, NULL);
    free(listing);

    if (is_validation) {
        emit(o, "Running the project's quality gate.\n\n");
        o->brk(o->ud);
        o->op(o->ud, "Building project");
        char *bout = call_tool(o, "build.run", NULL, NULL, NULL);
        if (is_cancelled(o)) return;
        o->brk(o->ud);
        emit(o, "Build: ");
        if (bout && *bout) { emit(o, "see output below.\n\n"); o->brk(o->ud); indent_output(o, bout, 10); o->brk(o->ud); }
        else emit(o, "no build system detected — recorded in the report.\n\n");
        o->brk(o->ud);
        o->op(o->ud, "Running tests");
        char *tout = call_tool(o, "test.run", NULL, NULL, NULL);
        if (is_cancelled(o)) { free(tout); return; }
        o->brk(o->ud);
        if (tout && *tout) { emit(o, "Test output:\n\n"); o->brk(o->ud); indent_output(o, tout, 10); o->brk(o->ud); }
        else emit(o, "Tests: no test runner detected — recorded in the report.\n");
        o->brk(o->ud);
        emit(o, "Validation finished; exit codes were recorded by the tool runtime.");
        free(bout); free(tout);
        return;
    }

    if (is_research && !target[0]) {
        o->op(o->ud, "Researching project");
        emit(o, "Research notes for the shared context:\n\n");
        o->brk(o->ud);
        emit(o, "  - project inspected; findings recorded in this report\n");
        emit(o, "  - see the workspace listing above (activity feed)\n");
        return;
    }

    if (!target[0]) {
        emit(o, "Task ");
        emit(o, task_id[0] ? task_id : "-");
        emit(o, " acknowledged: ");
        emit(o, title);
        emit(o, "\nNo target artifact was specified, so no file changes were made.");
        return;
    }

    /* coding task: produce the target artifact */
    Sb content; sb_init(&content);
    char datebuf[32];
    now_str(datebuf, sizeof datebuf);
    if (str_ends_with(target, ".c") || str_ends_with(target, ".cc")) {
        /* identifier-safe task symbol */
        char sym[64] = "fdx_task";
        for (const char *p = task_id[0] ? task_id : "000"; *p; p++)
            if ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z'))
                snprintf(sym + strlen(sym), sizeof sym - strlen(sym), "%c", *p);
        sb_addf(&content, "/* %s — generated by fdx worker for %s (%s) */\n", target, task_id, datebuf);
        sb_addf(&content, "/* Task: %s */\n", title);
        if (retry[0]) sb_addf(&content, "/* Attempt: %s */\n", retry);
        sb_add(&content, "#include <stdio.h>\n\n");
        sb_addf(&content, "int %s(void) {\n    printf(\"%s: implemented\\\\n\");\n    return 0;\n}\n", sym, task_id);
    } else if (str_ends_with(target, ".h")) {
        sb_addf(&content, "/* %s — generated by fdx worker for %s (%s) */\n", target, task_id, datebuf);
        sb_addf(&content, "#ifndef FDX_%s_H\n#define FDX_%s_H\n\n/* Task: %s */\n\n#endif\n",
                task_id, task_id, title);
    } else if (str_ends_with(target, ".md")) {
        sb_addf(&content, "# %s\n\n", title);
        sb_addf(&content, "Generated by fdx worker for %s on %s.\n\n", task_id, datebuf);
        if (retry[0]) sb_addf(&content, "Attempt: %s.\n\n", retry);
        sb_addf(&content, "Status: implemented.\n");
    } else {
        sb_addf(&content, "task: %s\ngenerated by fdx worker for %s on %s\n",
                title, task_id, datebuf);
    }

    o->op(o->ud, "Writing target artifact");
    char *err = call_tool(o, target_exists_check(o, target) ? "write" : "create",
                          target, content.s, NULL);
    sb_free(&content);
    if (is_cancelled(o)) { free(err); return; }
    o->brk(o->ud);
    if (err) {
        emit(o, "Failed to write ");
        emit(o, target);
        emit(o, ": ");
        emit(o, err);
        emit(o, "\n");
        free(err);
        return;
    }
    emit(o, "Task ");
    emit(o, task_id[0] ? task_id : "-");
    emit(o, " complete: artifact ");
    emit(o, target);
    emit(o, " written in this workspace.\n");
}

/* @do: spawn
 * @role: coder          (optional, default coder)
 * @target: src/x.c      (optional: the subagent produces this artifact)
 * @label: alpha         (optional task label)
 * @wait: 5000           (optional: wait for the result after spawning)
 * free text = the subagent's task description */
static void do_spawn(AgentOps *o, const char *body) {
    char role[32] = "coder", target[192] = "", label[64] = "", waitms[32] = "";
    directive_field(body, "role", role, sizeof role);
    directive_field(body, "target", target, sizeof target);
    directive_field(body, "label", label, sizeof label);
    directive_field(body, "wait", waitms, sizeof waitms);
    char text[1024];
    directive_text(body, text, sizeof text);
    if (!role[0]) snprintf(role, sizeof role, "coder");

    Sb prompt; sb_init(&prompt);
    sb_addf(&prompt, "@do: task\n");
    sb_addf(&prompt, "@task: sub-%s\n", label[0] ? label : "task");
    if (target[0]) sb_addf(&prompt, "@target: %s\n", target);
    sb_addf(&prompt, "%s\n", text[0] ? text : "Subagent task");

    emit(o, "Delegating to a subagent");
    if (label[0]) { emit(o, " ("); emit(o, label); emit(o, ")"); }
    emit(o, ".\n\n");
    o->brk(o->ud);
    o->op(o->ud, "Spawning subagent");
    char *out = call_tool(o, "spawn_agent", prompt.s, role, label);
    sb_free(&prompt);
    if (is_cancelled(o)) { free(out); return; }
    o->brk(o->ud);
    if (out) { emit(o, out); emit(o, "\n"); }
    else emit(o, "The subagent could not be spawned.\n");

    char *name = out ? word_after(out, "spawned") : NULL;
    int ms = waitms[0] ? atoi(waitms) : 0;
    if (name && ms > 0) {
        char tbuf[32];
        snprintf(tbuf, sizeof tbuf, "%d", ms);
        char *wout = call_tool(o, "wait_agent", name, tbuf, NULL);
        if (!is_cancelled(o)) {
            o->brk(o->ud);
            emit(o, wout ? wout : "The subagent did not report back.\n");
            emit(o, "\n");
        }
        free(wout);
    }
    free(name);
    free(out);
}

/* @do: wait
 * @agent: name|all      (optional, default all children)
 * @timeout: 30000       (optional milliseconds) */
static void do_wait(AgentOps *o, const char *body) {
    char who[64] = "", timeout[32] = "";
    directive_field(body, "agent", who, sizeof who);
    directive_field(body, "timeout", timeout, sizeof timeout);
    o->op(o->ud, "Waiting for subagent");
    emit(o, "Waiting for ");
    emit(o, who[0] ? who : "my subagents");
    emit(o, " to finish.\n\n");
    o->brk(o->ud);
    char *out = call_tool(o, "wait_agent", who[0] ? who : "all",
                          timeout[0] ? timeout : "30000", NULL);
    if (is_cancelled(o)) { free(out); return; }
    o->brk(o->ud);
    emit(o, out ? out : "(no result)\n");
    free(out);
}

static void do_message(AgentOps *o, const char *body) {
    /* body: "from <name> (<kind>)\n<text>" */
    const char *nl = strchr(body, '\n');
    const char *text = nl ? nl + 1 : "";
    emit(o, "Message received:\n\n");
    o->brk(o->ud);
    if (*text) {
        emit(o, "  ");
        emit(o, text);
        emit(o, "\n\n");
        o->brk(o->ud);
    }
    emit(o, "Acknowledged — recorded in this agent's conversation.");
}

/* entry point for engine-directed prompts; returns -1 to simulate a crash */
static int handle_directive(AgentOps *ops, const char *prompt) {
    const char *p = prompt + strlen("@do:");
    while (*p == ' ') p++;
    char kind[32] = "";
    for (size_t i = 0; p[i] && p[i] != '\n' && i < sizeof kind - 1; i++)
        kind[i] = p[i];
    kind[sizeof kind - 1] = 0;
    const char *after_kind = p + strlen(kind);
    while (*after_kind == '\n') after_kind++;

    if (strcmp(kind, "fail") == 0) {
        emit(ops, "Simulated agent failure (test hook).");
        return -1;
    }
    if (strcmp(kind, "task") == 0) { do_task(ops, after_kind); return 0; }
    if (strcmp(kind, "spawn") == 0) { do_spawn(ops, after_kind); return 0; }
    if (strcmp(kind, "wait") == 0) { do_wait(ops, after_kind); return 0; }
    if (strcmp(kind, "message") == 0) { do_message(ops, after_kind); return 0; }
    emit(ops, "Unknown engine directive ignored.");
    return 0;
}

/* Test hook: when FDX_MOCK_PROMPT_CAPTURE names a file, append the exact
 * prompt the model would receive (the full conversation context). */
static void capture_prompt(const char *prompt) {
    const char *path = getenv("FDX_MOCK_PROMPT_CAPTURE");
    if (!path || !*path) return;
    FILE *f = fopen(path, "ab");
    if (!f) return;
    fprintf(f, "===PROMPT===\n%s\n", prompt ? prompt : "");
    fclose(f);
}

static int mock_run(AgentOps *ops, const char *prompt) {
    capture_prompt(prompt);
    const MockCtx *mock = ops->prov_ctx;
    if (mock && mock->cfg && mock->cfg->login == LOGIN_NONE) {      /* never an answer that looks real */
        static const char NONE[] = "Not logged in: no model provider is connected. Start fdx to sign in, or set ANTHROPIC_API_KEY.";
        if (ops->failed) ops->failed(ops->ud, "authentication_failed", NULL, NONE);
        emit(ops, NONE);
        return -1;
    }
    if (str_starts_ci(prompt, "@do:"))
        return handle_directive(ops, prompt);

    char *low = str_lower(prompt);

    size_t nref = 0;
    char **refs = extract_refs(prompt, &nref);

    /* decide scenario */
    if (str_starts_ci(prompt, "probe ")) {
        scenario_probe(ops, prompt + 6);
    } else if (nref > 0 && (str_contains_ci(low, "read") || str_contains_ci(low, "explain") ||
                     str_contains_ci(low, "review") || str_contains_ci(low, "analyze") ||
                     str_contains_ci(low, "analyse") || str_contains_ci(low, "understand"))) {
        scenario_read(ops, refs, nref);
    } else if (nref > 0 && (str_contains_ci(low, "comment") || str_contains_ci(low, "edit") ||
                            str_contains_ci(low, "refactor"))) {
        scenario_edit(ops, refs[0]);
    } else if (str_contains_ci(low, "run ") || str_contains_ci(low, "execute") ||
               str_contains_ci(low, "make test") || str_contains_ci(low, "npm test") ||
               str_contains_ci(low, "compile") ||
               (str_contains_ci(low, "build") && !str_contains_ci(low, "build a") && !str_contains_ci(low, "build an"))) {
        char *cmd = rest_after(low, "run");
        if (!cmd) cmd = rest_after(prompt, "execute");
        if (!cmd) {
            if (str_contains_ci(low, "test")) cmd = fs_exists("Makefile") ? xstrdup("make test") : xstrdup("echo no test runner found");
            else cmd = fs_exists("Makefile") ? xstrdup("make") : xstrdup("echo no build system found");
        }
        scenario_run(ops, cmd);
        free(cmd);
    } else if ((str_contains_ci(low, "create") || str_contains_ci(low, "new file") ||
                str_contains_ci(low, "add file")) ) {
        char *fname = word_after(low, "create");
        if (!fname) fname = word_after(low, "new file");
        if (!fname) fname = word_after(low, "add file");
        if (fname && strchr(fname, '.')) {
            scenario_create(ops, fname, prompt);
        } else {
            emit(ops, "Which file should I create? Give it a name with an extension, e.g. 'create notes.md'.");
        }
        free(fname);
    } else if (str_contains_ci(low, "search") || str_contains_ci(low, "find") ||
               str_contains_ci(low, "grep") || str_contains_ci(low, "look for")) {
        char *term = rest_after(low, "search");
        if (!term) term = rest_after(low, "find");
        if (!term) term = rest_after(low, "grep");
        if (!term) term = rest_after(low, "look for");
        if (term) {
            scenario_search(ops, term);
            free(term);
        } else {
            emit(ops, "What should I search for?");
        }
    } else if (str_starts_ci(prompt, "plan ") || str_ieq(prompt, "plan")) {
        scenario_plan(ops, prompt);
    } else if (str_contains_ci(low, "markdown demo")) {
        scenario_markdown(ops);
    } else if (str_contains_ci(low, "terminal long")) {
        scenario_terminal_long(ops);
    } else if (str_contains_ci(low, "terminal demo")) {
        scenario_terminal(ops);
    } else if (str_contains_ci(low, "git status")) {
        scenario_git(ops, "status");
    } else if (str_contains_ci(low, "git diff")) {
        scenario_git(ops, "diff");
    } else if (str_contains_ci(low, "git log")) {
        scenario_git(ops, "log");
    } else if (str_contains_ci(low, "list") || str_contains_ci(low, "files") ||
               str_contains_ci(low, "structure") || str_contains_ci(low, "directory") ||
               str_contains_ci(low, "what's here") || str_contains_ci(low, "project")) {
        scenario_list(ops);
    } else if (str_contains_ci(low, "hello") || str_contains_ci(low, "hi ") ||
               strcmp(low, "hi") == 0 || strcmp(low, "hey") == 0) {
        scenario_greet(ops);
    } else {
        scenario_default(ops, prompt);
    }

    free_refs(refs, nref);
    free(low);
    return 0;
}

static void mock_free(Provider *p) {
    free(p->ctx);
    free(p);
}

/* The mock keeps no model history, so /clear is a no-op and /compact has
 * nothing to summarize. */
static int mock_reset(Provider *p) {
    (void)p;
    return 0;
}

/* The mock has no context window; the session keeps the setting for the UI. */
static void mock_set_autocompact(Provider *p, int pct) { (void)p; (void)pct; }

static int mock_compact(Provider *p, const char *focus, JVal *out) {
    (void)p; (void)focus;
    if (out) {
        j_obj_set(out, "compacted", j_bool(0));
        j_obj_set(out, "error", j_str("the mock provider keeps no model history"));
    }
    return -1;
}

Provider *provider_mock_new(const struct Config *cfg) {
    MockCtx *m = xcalloc(1, sizeof *m);
    m->cfg = cfg;
    m->animated = cfg ? cfg->animation : 1;
    Provider *p = xcalloc(1, sizeof *p);
    p->name = "mock";
    p->model = "simulated-v1";
    p->ctx = m;
    p->run = mock_run;
    p->free = mock_free;
    p->set_autocompact = mock_set_autocompact;
    p->reset = mock_reset;
    p->compact = mock_compact;
    return p;
}
