/* fdx - agent_hooks.h: lifecycle hooks at the places where things happen in a
 * session: what the hook is told, and what its answer means for the agent.
 * The runner itself is engine/hooks.h. */
#ifndef FDX_AGENT_HOOKS_H
#define FDX_AGENT_HOOKS_H

#include "agent.h"
#include "../engine/hooks.h"
#include "../worktree.h"

/* One event, from its input to its outcome:
 *     AgentHook h;
 *     if (agent_hook_begin(&h, m, a, HOOK_STOP, NULL)) {
 *         agent_hook_str(&h, "key", value);
 *         agent_hook_fire(&h);          ... h.o ...
 *         agent_hook_end(&h);
 *     }                                                                    */
typedef struct AgentHook {
    AgentMgr *m;
    Agent *a;
    HookCall call;
    HookOutcome o;
    HookServices services;
    char *own[4];           /* strings the call points to */
} AgentHook;

/* 0 when nobody configured a hook for this event: nothing to do, nothing to
 * free. `a` NULL: the session's own agent. */
int  agent_hooks_wanted(const AgentMgr *m, const Agent *a, HookEvent ev);
int  agent_hook_begin(AgentHook *h, AgentMgr *m, Agent *a, HookEvent ev, const char *match);
void agent_hook_set(AgentHook *h, const char *key, JVal *v);        /* takes v over */
void agent_hook_str(AgentHook *h, const char *key, const char *v);  /* NULL = null */
/* Run the hooks and wait. What they have for the user is in the transcript
 * afterwards; a session title, a terminal sequence and files to watch are
 * passed on. Returns 1 when the event is blocked. */
int  agent_hook_fire(AgentHook *h);
void agent_hook_end(AgentHook *h);
/* Run them without waiting; ends h. */
void agent_hook_send(AgentHook *h);

/* The hooks of a skill that `a` (NULL: the session's agent) begins to use run
 * from now on: in the session until the conversation is left, in a subagent as
 * long as it works. The caller has asked for trust. Text about what is wrong
 * with them (malloc'd), or NULL. */
char *agent_hooks_of_skill(AgentMgr *m, Agent *a, const char *name, const JVal *hooks, HookSource src,
                           const char *const plugin[3]);
/* The conversation is left: those of its skills end. */
void agent_hooks_forget_skills(AgentMgr *m);
/* The hooks in the file of its kind, once before it works. */
void agent_hooks_of_kind(Agent *a);

/* A line in the agent's transcript; detail may be NULL. */
void agent_hook_note(Agent *a, const char *summary, const char *detail, int failed);

/* Text for the model with its next request (a system reminder). */
void agent_hook_context(Agent *a, const char *label, const char *text);
char *agent_hook_take_context(Agent *a);        /* malloc'd or NULL */

/* Tools as Claude Code names them. `in` is the model's own argument object. */
const char *agent_hook_tool(const char *model_name);
/* The object as hooks see it: absolute paths, the keys of the reference. */
JVal *agent_hook_tool_input(const char *root, const char *model_name, const JVal *in);
/* Does the "if" rule cover this call? */
int agent_hook_condition(const char *root, const char *tool, const JVal *in, const char *rule);
/* What PostToolUse gets as tool_response, and an updated one back as text. */
JVal *agent_hook_tool_response(const char *tool, const JVal *in, const char *out);
char *agent_hook_output_text(const JVal *v);

/* subagent roles <-> the agent types of the reference */
const char *agent_hook_type(const Agent *a);

/* Compaction. pre: 1 = blocked, *why says why; *instructions is what the
 * hooks printed for the summary. Both malloc'd or NULL. */
int  agent_hooks_pre_compact(AgentMgr *m, Agent *a, const char *trigger, const char *custom,
                             char **instructions, char **why);
void agent_hooks_post_compact(AgentMgr *m, Agent *a, const char *trigger, const char *summary);

/* The model is about to change. 1 = refused, *why malloc'd. */
int  agent_hooks_pre_model(AgentMgr *m, const char *from, const char *to, const char *source,
                           const char *requested, char **why);
/* Runs beside the session; the next prompt waits a few seconds for its text
 * (agent_hooks_settle). */
void agent_hooks_post_model(AgentMgr *m, const char *from, const char *to, const char *source,
                            const char *requested);

void agent_hooks_settle(void);

/* The commands of this session run this file first (CLAUDE_ENV_FILE). The path
 * is malloc'd; NULL when there is nothing in it. */
char *agent_hooks_env_file(AgentMgr *m);
/* The folder of this session's long tool results, malloc'd; NULL without a session. */
char *agent_results_dir(const AgentMgr *m);

/* WorktreeCreate and WorktreeRemove in place of git, of a session (m, a) or
 * before there is one (m NULL: the hooks of cfg). `from` is where the session
 * is. 0: nobody configured such a hook. 1: done. -1: err says why not. */
int agent_hook_tree_make(AgentMgr *m, Agent *a, const Config *cfg, const char *from, const char *name,
                         Worktree *w, char *err, size_t errn);
int agent_hook_tree_remove(AgentMgr *m, Agent *a, const Config *cfg, const char *from, const Worktree *w,
                           char *err, size_t errn);
/* Open or make the worktree of that name: with the hook, else with git. */
int agent_tree_open(AgentMgr *m, Agent *a, const char *from, const char *name, const WtOptions *o,
                    Worktree *w, char *err, size_t errn);

/* fdx itself has just written settings for this session, on the word of the
 * person: that is no change for ConfigChange. */
void agent_hooks_config_own(void);

/* Called again and again by the session's main loop: files that changed, a
 * session that waits for the user, a background hook that wakes it. */
void agent_hooks_tick(AgentMgr *m);
/* The process of the session begins and ends. */
/* A text for an event: its first 64 KB, whole characters. */
JVal *agent_told_text(const char *s);
void agent_hooks_start(AgentMgr *m);
void agent_hooks_stop(AgentMgr *m, const char *reason);

/* A model answers a question of a hook; engine.c. As HookServices.judge, with
 * the AgentMgr as ud. */
int agent_hook_judge(void *ud, int agent, const char *model, const char *prompt, const char *cwd,
                     volatile int *stop, char **out, char *err, size_t errn);

/* A prompt that a background hook asked for: only what it has to say. */
#define AGENT_HOOK_WAKE "\x01" "FDXWAKE" "\x01"

#endif
