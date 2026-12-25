/* fdx - permissions.h: approval requests + destructive command detection. */
#ifndef FDX_PERMISSIONS_H
#define FDX_PERMISSIONS_H

#include "config.h"
#include <strings.h>
#include "util.h"

typedef enum { PC_READ, PC_WRITE, PC_EXEC } PermClass;

/* Result of evaluating the allow/deny/ask rule lists for one tool call. */
typedef enum { PERM_NONE = 0, PERM_ALLOW, PERM_ASK, PERM_DENY } PermDecision;

/* 1 = this class of operation may run without prompting (per config) */
int perm_allows(const Config *cfg, PermClass cls);
/* Does this allow rule approve calls? With allowManagedPermissionRulesOnly
 * only one of the organization does. */
int perm_allow_counts(const Config *cfg, const PermRule *r);

/* Does `pattern` (a rule's tool part, e.g. "Bash", "mcp__*") match this fdx
 * tool name? Both the fdx name and its Claude Code alias are considered. */
int perm_tool_matches(const char *pattern, const char *tool);
/* Does one rule ("Tool" or "Tool(spec)") match a concrete invocation? */
int perm_rule_matches(const char *rule, const char *tool, const char *arg);
/* Evaluate deny -> ask -> allow, first match wins. PERM_NONE = no rule.
 * A command line is split first: deny and ask apply when any command in it
 * matches, allow only when every one is covered and its output stays inside
 * `root` (NULL: only relative paths can be checked). */
PermDecision perm_evaluate_in(const Config *cfg, const char *root, const char *tool,
                              const char *arg);
PermDecision perm_evaluate(const Config *cfg, const char *tool, const char *arg);
/* The same with the call's whole input (a JSON object, or NULL), for the deny
 * and ask rules that name a parameter, a subagent type or a skill. */
PermDecision perm_evaluate_call(const Config *cfg, const char *root, const char *tool,
                                const char *arg, const char *input_json);
/* Is `name` a tool as the model knows it, with this parameter (or NULL)? */
int perm_tool_known(const char *name, const char *param);
/* The fdx role a subagent type stands for ("Explore": "researcher"); a name
 * that is none is returned as it is. */
static inline const char *perm_agent_role(const char *t) {
    static const char *const ROLES[][2] = {
        { "", "coder" }, { "general-purpose", "coder" }, { "general", "coder" }, { "default", "coder" },
        { "explore", "researcher" }, { "explorer", "researcher" }, { "search", "researcher" },
        { "plan", "planner" }, { "planning", "planner" },
        { "code-reviewer", "reviewer" }, { "review", "reviewer" },
        { "test", "tester" }, { "testing", "tester" }, { "test-runner", "tester" },
        { "debug", "debugger" }, { "integrate", "integrator" }, { "integration", "integrator" },
    };
    for (size_t i = 0; i < sizeof ROLES / sizeof ROLES[0]; i++)
        if (!strcasecmp(t ? t : "", ROLES[i][0])) return ROLES[i][1];
    return t;
}
/* Names, one on a line, that perm_rule_problem() accepts in Agent(NAME) besides
 * the built-in ones. Set before the rules are checked. */
void perm_agent_types(const char *names);
/* 1 when the Cd rules keep /cd from going to `target`. */
int perm_cd_refused(const Config *cfg, const char *root, const char *target);
/* 1 when a rule of this list ("deny", "ask", "allow") is not understood; why
 * then says what to write. */
int perm_rule_problem(const char *list, const char *rule, char *why, size_t n);
/* One line for each rule of cfg that is not understood or was not read;
 * returns how many. */
int perm_rules_report(const Config *cfg, Sb *out);
/* The two halves of it, for a caller with rule lists of its own. */
int perm_rules_hit(const char *const *rules, size_t n, const char *root,
                   const char *tool, const char *arg);
int perm_rules_allow(const char *const *rules, size_t n, const char *root,
                     const char *tool, const char *arg);
/* Does `path`, as the shell or a tool would open it from `root`, stay inside
 * root once links are followed? */
int perm_path_inside(const char *root, const char *path);
/* Files that make other programs run something or hold fdx's own settings
 * (.git, .fdx, shell start files, ...), looked at from `root`. */
int perm_path_protected(const char *root, const char *path);
/* 1 when a file tool would write to such a path. Only the user (or bypass
 * mode) can agree to that: no allow rule and no other mode does. */
int perm_writes_protected(const char *tool, const char *target, const char *root);
/* 1 when a deny rule keeps this file from being read. */
int perm_read_denied(const Config *cfg, const char *root, const char *path);
/* 1 for what the file tools do not touch outside the project, whatever anybody
 * answers: the keys, credentials and settings of fdx, also under another name,
 * and with device set, /proc and /dev. */
int perm_path_closed(const char *root, const char *path, int *device);
/* Files with keys and passwords, in the project or not (the project may be the
 * home folder), also through a link: 2 = those of fdx, which no tool opens;
 * 1 = of other programs, only after a yes or by a rule; else 0. */
int perm_path_secret(const char *root, const char *path);
/* 1 when such files lie below this folder. */
int perm_secrets_below(const char *root, const char *path);
/* 1 when the line may read the stored keys of fdx or Claude Code: it names such
 * a file, also through a link, a wildcard, `cd` or a variable, or goes through a
 * folder with one in it. A program that puts the name together by itself is out
 * of its sight. Such a call needs a person, in every mode. */
int perm_command_reads_keys(const char *root, const char *command);
/* In the home folder, with NULL at the end; ~/.ssh has public files too. */
extern const char *const PERM_SECRETS[];
const char *perm_decision_name(PermDecision d);

/* destructive-command detection */
int perm_is_destructive(const char *command);
const char *perm_destructive_reason(const char *command);

/* 1 when the command reaches the network (curl, wget, ssh, ...). */
int perm_is_network(const char *command);
/* 1 when accept-edits mode may auto-approve the line: every command in it is
 * mkdir, touch, mv or cp (or only inspects), on unprotected paths in root. */
int perm_is_fs_edit_command(const char *command, const char *root);
/* 1 when accept-edits mode covers this call: a file tool, or such a line.
 * Decided by the tool's name, never by a title an MCP server can choose. */
int perm_accept_edits(const char *tool, const char *target, const char *root);
/* True for a single simple command that only inspects (no chaining,
 * redirects, substitutions or write flags). Plan mode uses it to stay
 * read-only without blocking `ls`, `git status`, `grep`, ... */
int perm_command_read_only(const char *command);
/* 1 when auto mode does not go by this allow rule: one with a wildcard for
 * anything but a plain program that starts no other, "Bash", "Bash(python *)",
 * "Bash(make *)", or "Agent(x)", ... `all_shell`: no
 * rule for a shell command counts (autoMode.classifyAllShell). */
int perm_rule_broad(const char *rule, int all_shell);
/* May this line read files outside root? Also 1 when it cannot be followed. */
int perm_may_read_outside(const char *root, const char *command);
/* A settings file of fdx or Claude Code, by its name or through a link. */
int perm_is_settings_file(const char *root, const char *path);
/* 1 when every path the command names is inside root. */
int perm_command_inside(const char *command, const char *root);
/* 1 when the line runs without a question in every mode, as nobody would learn
 * anything from it: a trusted project, every command in it only looks, at
 * files of the project that are not protected, with options that are known.
 * Rules come first: ask for this only after perm_evaluate_in() found none. */
int perm_reads_unasked(const Config *cfg, const char *root, const char *command);
/* The same for auto mode, which has nothing to ask the classifier about such a
 * command. In `fdx -p` it holds for a project that nobody has trusted, too, but
 * not for git: the repository's own configuration can start programs. */
int perm_reads_unjudged(const Config *cfg, const char *root, const char *command);
/* Risk level recorded with an approval: 0 read-only, 1 write,
 * 2 command/network, 3 destructive. */
int perm_risk_level(const char *tool, const char *arg, int destructive);
/* Session "don't ask again" key for one invocation ("tool:argument"),
 * shared by the permission gate and the approval that remembers it.
 * Returns an owned string: a cut key would also allow every other command
 * that starts the same way. */
char *perm_remember_key(const char *tool, const char *arg);

/* The question about a host that a command in the sandbox wants to reach. Its
 * target is "host:port"; its rules are those of WebFetch(domain:host). */
#define PERM_NETWORK_TOOL "sandbox.network"
/* The host in that target, without a port; malloc'd. */
char *perm_network_host(const char *target);

typedef struct Approval {
    char *tool;     /* fdx tool name that triggered it ("run", "create", ...) */
    char *title;    /* "Execute command", "Create file", ... */
    char *target;   /* the command line or path */
    char *reason;   /* human explanation */
    char *preview;  /* optional content/diff of the pending write */
    char *about;    /* what the model says a command does, or NULL */
    int destructive;
    int by_rule;    /* an ask rule wants the person's answer, in every mode; or: */
#define APPROVAL_PERSON 3       /* an MCP tool that wants a person each time: nothing is remembered */
#define APPROVAL_LEAVES_BOX 2   /* the command leaves the sandbox: an allow rule may answer, a mode not */
#define APPROVAL_JUDGED 4       /* the classifier let it through, or need not see it: only then auto mode answers */
    /* resolution (guarded by the owning agent's mutex) */
    int resolved;
    int allow;
    int always;     /* always allow this exact target */
    int published;  /* approval_required event already sent (session IPC) */
    /* plan approval (ExitPlanMode): kind "plan" carries the plan text; the
     * response may pick a follow-up mode and return a comment to the model. */
    char kind[16];  /* "tool" (default), "plan", "question" or "network" */
    char *plan;
    char *comment;
    int choice;     /* plan: 1 = accept edits, 2 = manual, 0 = keep planning */
    int to_host;    /* resolved, but the MCP tool in `comment` decides (--permission-prompt-tool) */
} Approval;

Approval *approval_new(const char *tool, const char *title, const char *target,
                       const char *reason, const char *preview, int destructive);
Approval *approval_new_plan(const char *plan);
/* Bounded, line-oriented preview of a pending write (old_text NULL) or edit. */
#define PERM_PREVIEW_MAX (32 * 1024)
char *perm_preview_cut(const char *text, size_t max);
char *perm_approval_preview(const char *old_text, const char *new_text);
void approval_free(Approval *a);

#endif
