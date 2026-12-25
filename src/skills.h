/* fdx - skills.h: Agent Skills (SKILL.md) discovery and injection.
 *
 * A skill is a directory containing SKILL.md: YAML frontmatter (name,
 * description) followed by markdown instructions. fdx discovers skills in
 * ~/.config/fdx, ~/.claude, <project>/.fdx and <project>/.claude, registers each as a slash
 * command (user skills win on a duplicate name, like Claude Code) and injects the body into
 * the conversation when the command runs. See docs/ux/skills-reference.md. */
#ifndef FDX_SKILLS_H
#define FDX_SKILLS_H

#include <stddef.h>
#include "frontmatter.h"
#include "pluginset.h"

/* Injected body cap: keeps one skill from flooding the context. A longer
 * body is truncated at a UTF-8 boundary and the render adds a notice. */
#define SKILL_MAX_BODY (16 * 1024)
/* Menu description cap (the "/" popup renders one line per command). */
#define SKILL_MAX_DESC 256
/* Command-name cap (without the leading '/'). */
#define SKILL_MAX_NAME 128         /* also with the name of a plugin in front */

/* The activity row of a skill in use starts with this; its detail is the text. */
#define SKILL_ROW "Loaded skill "

typedef enum {
    SKILL_SRC_USER = 0,     /* ~/.config/fdx, ~/.claude */
    SKILL_SRC_PROJECT = 1   /* <project>/.fdx, <project>/.claude */
} SkillSource;

typedef FmList SkillList;

typedef struct {
    char *name;        /* command name, without the leading '/' */
    char *desc;        /* one-line description for the "/" menu */
    char *arg_hint;    /* frontmatter argument-hint, may be NULL */
    char **arg_names;  /* declared "arguments" names, in order (may be NULL) */
    size_t narg_names;
    int user_invocable; /* frontmatter user-invocable, default 1 */
    char *body;        /* markdown instructions, capped at SKILL_MAX_BODY */
    size_t body_len;   /* original body length in bytes */
    int truncated;     /* body_len > strlen(body) */
    char *path;        /* SKILL.md path */
    char *dir;         /* skill directory (supporting files live here) */
    SkillSource source;
    char *plugin_root, *plugin_data;   /* folders of the plugin it is from, or NULL */
    int claude;        /* from the .claude of a project */
    char *listing;     /* description and when_to_use, for the model */
    int no_model;      /* disable-model-invocation */
    SkillList allowed, disallowed;   /* permission rules for the turn */
    SkillList paths;   /* globs; not empty: offered once such a file is used */
    char *model;       /* for the turn a person starts with it, or NULL */
    int effort;        /* EFFORT_*, 0 = as the session */
    int fork;          /* context: fork */
    char *agent;       /* with fork: the kind of agent, or NULL */
    int background;    /* with fork: do not wait for it (default 1) */
    char *problems;    /* fields without effect here, "effort, hooks", or NULL */
} Skill;

typedef struct {
    Skill *v;
    size_t n, cap;
    Sb hidden;         /* files whose name another one took, a line each */
} SkillSet;

void skills_init(SkillSet *s);
void skills_free(SkillSet *s);

/* Discover skills for this project. Missing directories are a no-op.
 * Same-named skills follow Claude Code precedence (user over project).
 * Returns the number of
 * skills loaded (s->n). */
size_t skills_discover(SkillSet *s, const char *project_root);

/* What one plugin brings, as /plugin:name. */
void skills_of_plugin(SkillSet *s, const PluginEntry *e);

/* How many skills in .claude of this project run commands or bring rules that
 * allow something: they wait for the user's trust as its settings do. */
int skills_claude_acting(const char *project_root);
/* The same for all of the project's own, for `fdx -p`. */
int skills_project_acting(const char *project_root);

/* Exact lookup by command name (no leading slash). */
const Skill *skills_find(const SkillSet *s, const char *name);

/* "project"/"user" for the "/" menu source suffix. */
const char *skills_source_label(SkillSource src);
/* Menu text: "<description> (<source>)", malloc'd. */
char *skills_menu_desc(const Skill *sk);
/* Multi-line list of the discovered skills ("  /name (source) - description"),
 * or a hint when there are none. Caller frees. */
char *skills_list_text(const SkillSet *s);
/* 1 when the skill is offered in the "/" menu (user-invocable). */
int skills_menu_visible(const Skill *sk);

/* Render the instruction message injected for a skill (malloc'd):
 * "Skill: <name>" followed by the body, an optional truncation notice and
 * the invocation arguments. */
char *skills_render(const Skill *sk, const char *args);
/* What ${CLAUDE_PROJECT_DIR} and ${CLAUDE_SESSION_ID} stand for; a NULL value
 * leaves the placeholder. ${CLAUDE_SKILL_DIR} comes from the skill. */
typedef struct { const char *project_dir, *session_id, *effort; } SkillVars;
char *skills_expand_vars(const Skill *sk, const SkillVars *vars, const char *text);

/* Called for every !`command` of a body: first with run = 0 for all of them,
 * only to check, then with run = 1. Returns what replaces it (malloc'd); NULL
 * with *err set stops the skill. */
typedef char *(*SkillCommand)(void *ud, const char *command, int run, char **err);
/* skills_render() with the variables and the commands (NULL: commands stay as
 * they are written). NULL with *err (malloc'd) when a command said no. */
char *skills_render_run(const Skill *sk, const char *args, const SkillVars *vars,
                        SkillCommand run, void *ud, char **err);
int skills_has_commands(const Skill *sk);

/* The list of skills for the model, one line for each that it may run and that
 * offered() (or NULL) does not leave out; NULL when there is none. At most
 * max_desc characters of a description, and budget characters together: beyond
 * that only the names are left, from the end of the list on. */
char *skills_listing(const SkillSet *s, int (*offered)(void *ud, const Skill *sk), void *ud,
                     size_t max_desc, size_t budget);
/* 1 when `path` (relative to the project) is one the skill is meant for. */
int skills_path_matches(const Skill *sk, const char *path);

#endif
