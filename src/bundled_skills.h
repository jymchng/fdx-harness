/* fdx - bundled_skills.h: the skills that come with fdx. Each is written as a
 * SKILL.md; that of /code-review is put together from its arguments. */
#ifndef FDX_BUNDLED_SKILLS_H
#define FDX_BUNDLED_SKILLS_H

typedef struct {
    const char *name, *file, *alias;             /* alias: a second name, or NULL */
    int command;                 /* disableBundledSkills only hides it from the model */
} BundledSkill;
extern const BundledSkill BUNDLED_SKILLS[];      /* ends with a NULL name */

/* Where /debug puts what fdx knows of the session. */
#define BUNDLED_FACTS "${FDX_DEBUG}"

/* What the person typed last time, from one session to the next. */
typedef struct {
    int level;                   /* EFFORT_*, 0 = never typed one */
    int max;                     /* --max-findings: 0 = that of the level, -1 = all */
} ReviewKept;

typedef struct {
    int level;                   /* EFFORT_* typed or remembered, 0 = as the session */
    int fix, comment, nits, old; /* --fix, --comment, --include-nits, --include-pre-existing */
    int ultra;                   /* the review in the cloud, which fdx does not have */
    int typed_level, typed_max;  /* these are to be remembered */
    int max;
    char *target;                /* malloc'd, "" = the branch */
    char *bad;                   /* malloc'd: why the line cannot be used, or NULL */
} ReviewAsk;

/* [level] [flags] [target]. */
void review_parse(const char *args, const ReviewKept *kept, ReviewAsk *out);
void review_free(ReviewAsk *a);
/* The instructions (malloc'd). level: the one the review runs at; quiet: leave
 * out nits and old bugs unless they were asked for (the model decides it). */
char *review_text(const ReviewAsk *a, int level, int quiet);
/* Models for which that is documented. */
int review_quiet_model(const char *model);

ReviewKept review_kept(void);
int review_keep(const ReviewKept *k);

#endif
