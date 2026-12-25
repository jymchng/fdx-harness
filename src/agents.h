/* fdx - agents.h: the kinds of subagents: files, --agents and the built-in ones.
 *
 * A definition is a Markdown file with front matter (name, description, ...)
 * whose body is the system prompt. In this order, the first of a name counts:
 *   --agents,
 *   <dir>/.fdx/agents and <dir>/.claude/agents from the project folder up to
 *   the root of its repository,
 *   the same below the home folder (~/.config/fdx/agents, ~/.fdx/agents,
 *   ~/.claude/agents),
 *   those of plugins, as PLUGIN:NAME,
 *   Explore, Plan and general-purpose.
 * The seven roles of fdx (planner ... reviewer) come after them.
 * With print (`fdx -p`) that order holds unless the person said no to the folder,
 * as documented; otherwise a project that is not trusted comes last: it takes no name of the person's own
 * agents, of a built-in one or of a role.
 * See docs/ux/subagents.md. */
#ifndef FDX_AGENTS_H
#define FDX_AGENTS_H

#include "frontmatter.h"
#include "ipc/json.h"
#include "pluginset.h"

#define AGENT_NAME_MAX   256         /* as documented */
#define AGENT_FILE_MAX   (1u << 20)
#define AGENT_DESC_MAX   1536        /* characters the model gets of a description */
#define AGENT_SKILLS_MAX 32

typedef enum { AGENT_SRC_FLAG, AGENT_SRC_PROJECT, AGENT_SRC_USER, AGENT_SRC_PLUGIN, AGENT_SRC_BUILTIN } AgentSource;

typedef struct AgentDef {
    char *name, *desc;
    char *prompt;               /* may be "" */
    char *model;                /* NULL: that of the agent that starts it, or CLAUDE_CODE_SUBAGENT_MODEL */
    int inherit;                /* model: inherit was written: not that variable */
    char *color;                /* one of the documented names, or NULL */
    char *initial;              /* initialPrompt, or NULL */
    char *path;                 /* the file, or NULL */
    JVal *hooks;                /* as in the settings, or NULL */
    char *problems;             /* fields without effect, "effort, memory", or NULL */
    AgentSource source;
    int has_tools;              /* tools: was given, also when it is empty */
    FmList tools, denied;       /* as written: "Read", "Agent(worker)", "mcp__x__*" */
    FmList skills;              /* names */
    FmList mcp;                 /* mcpServers: names of configured servers */
    int mode;                   /* permissionMode as UxMode, -1 = none */
    int max_turns;              /* 0 = none */
    int effort;                 /* EFFORT_*, 0 = that of the session */
    int background;             /* accepted: every subagent runs in the background */
    int worktree;               /* isolation: worktree */
    int no_memory;              /* omitClaudeMd: without the memory files */
} AgentDef;

typedef struct { char *name, *path; int builtin; } AgentPassed;
typedef struct {
    AgentDef *v; size_t n;
    AgentPassed *passed; size_t npassed;    /* a project's files whose name is taken, see agents_passed_over() */
} AgentSet;

/* Read all definitions for a project. level: PROJECT_*, what the project may
 * say (config.h). problems (or NULL): one line for each file that was skipped. */
void agents_discover(AgentSet *s, const char *project, int level, int print, Sb *problems);
/* How many of the project's agents take a name of the person's own or of a
 * built-in one, in an `fdx -p` with this level. */
int agents_replacing(const char *project, int level);
void agents_free(AgentSet *s);
/* What one plugin brings, as PLUGIN:NAME. */
void agents_of_plugin(AgentSet *s, const PluginEntry *e);
/* How many agents in the project's .claude/ need the person's trust, for a
 * permission mode, hooks or a name that is taken: for the question about it. */
int agents_claude_acting(const char *project);
/* What a session says whose agent is not there any more (malloc'd). */
char *agents_gone_text(const char *name, const char *project);
/* By name; when none is written that way, without regard to case. */
const AgentDef *agents_find(const AgentSet *s, const char *name);
const char *agents_source_label(AgentSource src);

/* A project that is not trusted has a file for this name too, and it is not
 * used: text that says so (malloc'd), or NULL. For when the agent is started
 * or chosen. */
char *agents_passed_over(const AgentSet *s, const char *name);

/* 1 for Explore, Plan, general-purpose and the roles. */
int agent_name_builtin(const char *name);

/* The value of --agents: what is wrong with it, one line each; returns how
 * many lines, *warn (or NULL) gets the fields without effect. */
int agents_check_json(const JVal *o, Sb *errors, Sb *warn);

/* One definition as JSON, with the keys of --agents and "name", and back
 * (NULL when it is none): for the state of a session. */
JVal *agentdef_json(const AgentDef *d);
AgentDef *agentdef_from_json(const JVal *o);
AgentDef *agentdef_copy(const AgentDef *d);
void agentdef_free(AgentDef *d);        /* with d itself */

/* May an agent of this kind use the tool (by the name the model knows)? */
int agentdef_offers(const AgentDef *d, const char *tool);
/* Does one entry of tools: name this tool? */
int agent_entry_names(const char *entry, const char *tool);
/* The kinds in "Agent(worker, researcher)" of tools:. 0: it names no kinds. */
int agentdef_kinds(const AgentDef *d, FmList *out);

/* The @-mentions of agents in a prompt: @agent-NAME and @"NAME (agent)". */
void agents_mentioned(const char *text, FmList *names);

/* Make the names known to the check of Agent(NAME) rules. */
void agents_announce(const char *project, int level, int print);

#endif
