/* fdx - skills.h: Agent Skills (SKILL.md) discovery and injection.
 *
 * A skill is a directory containing SKILL.md: YAML frontmatter (name,
 * description) followed by markdown instructions. fdx discovers skills in
 * ~/.config/fdx/skills and <project>/.fdx/skills, registers each as a slash
 * command (user skills win on a duplicate name, like Claude Code) and injects the body into
 * the conversation when the command runs. See docs/ux/skills-reference.md. */
#ifndef FDX_SKILLS_H
#define FDX_SKILLS_H

#include <stddef.h>

/* Injected body cap: keeps one skill from flooding the context. A longer
 * body is truncated at a UTF-8 boundary and the render adds a notice. */
#define SKILL_MAX_BODY (16 * 1024)
/* Menu description cap (the "/" popup renders one line per command). */
#define SKILL_MAX_DESC 256
/* Command-name cap (without the leading '/'). */
#define SKILL_MAX_NAME 64

typedef enum {
    SKILL_SRC_USER = 0,     /* ~/.config/fdx/skills */
    SKILL_SRC_PROJECT = 1   /* <project>/.fdx/skills */
} SkillSource;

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
} Skill;

typedef struct {
    Skill *v;
    size_t n, cap;
} SkillSet;

void skills_init(SkillSet *s);
void skills_free(SkillSet *s);

/* Discover skills for this project. Missing directories are a no-op.
 * Same-named skills follow Claude Code precedence (user over project).
 * Returns the number of
 * skills loaded (s->n). */
size_t skills_discover(SkillSet *s, const char *project_root);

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
/* Discover project skills, find `name` and render it with `args`.
 * NULL with err filled when the skill does not exist. Caller frees. */
char *skills_invoke(const char *project_root, const char *name, const char *args,
                    char *err, size_t errn);

#endif
