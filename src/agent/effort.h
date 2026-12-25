/* fdx - effort.h: how much a model thinks (docs: model-config, "Effort and
 * thinking"; platform docs: "Thinking configuration" and "Effort").
 *
 * What a model can do is known from its name. The level of a request is the
 * first of: CLAUDE_CODE_EFFORT_LEVEL, the `effort` of a skill or an agent, the
 * pick of the session (/effort), --effort, the settings, the model's default;
 * then the caps, then the highest level the model has at or below it. */
#ifndef FDX_EFFORT_H
#define FDX_EFFORT_H

#include <string.h>
#include "config.h"
#include "../ipc/json.h"

/* EFFORT_NOT: none is given, or none is sent */
enum { EFFORT_NOT = 0, EFFORT_LOW, EFFORT_MEDIUM, EFFORT_HIGH, EFFORT_XHIGH, EFFORT_MAX };

static inline const char *effort_name(int level) {
    static const char *const NAMES[] = { "", "low", "medium", "high", "xhigh", "max" };
    return level > EFFORT_NOT && level <= EFFORT_MAX ? NAMES[level] : "";
}

/* EFFORT_NOT when it is no level */
static inline int effort_parse(const char *s) {
    for (int i = EFFORT_LOW; s && i <= EFFORT_MAX; i++)
        if (!strcmp(s, effort_name(i))) return i;
    return EFFORT_NOT;
}

typedef enum { THINK_NOT, THINK_BUDGET, THINK_ADAPTIVE } ThinkKind;

typedef struct {
    unsigned levels;          /* bit (1 << level) */
    int def;                  /* the level Claude Code gives it by default */
    ThinkKind think;
    int can_stop;             /* thinking can be turned off */
    int stop_max;             /* the highest level it takes with thinking off */
    int deep;                 /* "ultrathink" raises a turn */
    long max_out, ask_out;    /* output tokens: its limit, and what fdx asks for */
} ModelThinking;

void model_thinking(const char *model, int openai, ModelThinking *out);
/* the same model: by family and version when both are Claude's, else by name */
int  model_same(const char *a, const char *b);

/* The name a level is saved under: without what a provider adds. */
void model_plain_name(const char *model, char *out, size_t n);

/* ---- the pick of this session (one process) ---- */
#define EFFORT_AUTO (-1)                    /* and what the person saved for a model does not count */
void effort_pick(int level);                /* EFFORT_NOT: none */
void session_picks(int *level, int *think);  /* both, as they were given */
void thinking_pick(int on);                 /* 1, 0; -1: as the settings say */

typedef enum { FROM_NOWHERE, FROM_DEFAULT, FROM_SETTINGS, FROM_FLAG, FROM_SESSION, FROM_FIELD, FROM_ENV } EffortFrom;

typedef struct {
    const Config *cfg;
    const char *url, *model;
    int openai;               /* dialect */
    int subagent;
    int other_model;          /* not the one of the conversation: its pick does not count */
    int asked;                /* `effort` of a skill or an agent, or EFFORT_NOT */
    int ultra;                /* the person typed "ultrathink" */
} EffortAsk;

typedef struct {
    int level;                /* EFFORT_NOT: none is sent */
    EffortFrom from;
    int wanted;               /* before the caps and the model's own limit */
    ThinkKind think;
    unsigned levels;          /* what the model has, see ModelThinking */
    char model[128];
    int can_stop, stop;       /* thinking can be, and is turned off */
    long budget;              /* for THINK_BUDGET */
    long max_out;             /* the output limit of the request */
    int summaries;            /* the text of the thinking is wanted */
} EffortTerms;

void effort_terms(const EffortAsk *ask, EffortTerms *out);
/* The auto-compact window for a model: of the environment, --autocompact, this
 * session's /autocompact, then the settings, where the last file that has one
 * counts, in it the entry of the model first. 0: the whole window of the model. */
long compact_window_of(const Config *c, const char *model);
/* Without one: what "auto" is for a model with this window. */
long compact_window_auto(const char *model, long window);
/* The size at which a window is compacted, with fdx's percentage. The
 * documentation has two: 367,000 for a window of 400,000 and 967,000 for 1M. */
long compact_point(long window, int pct);
/* The documented context window of a Claude model at Anthropic's own address,
 * 0 for any other model. CLAUDE_CODE_DISABLE_1M_CONTEXT makes it 200,000. */
long model_window(const char *model);
/* Is this the address of Anthropic's own API? */
int  anthropic_address(const char *base);
/* The window behind the address `base`, 0 = unknown. `limit` is what the
 * catalog says. At an address that is not Anthropic's nobody knows what is
 * passed on: a Claude model has 200,000 there, until the person sets more. */
long model_window_at(const char *base, const char *model, long limit);
/* A variable that switches something on: set, and not 0, false, no or off. */
int  env_on(const char *name);
/* Is `model` of the family that a short name (opus, sonnet ...) means? */
int  model_of_family(const char *model, const char *alias);
long compact_window_saved(const Config *c, const char *model);     /* the settings alone */
/* Writes them into a request that has its other fields. */
void effort_apply(JVal *req, const EffortTerms *t, int openai);

/* What an endpoint refused to take, remembered for this process. */
enum { REFUSED_EFFORT = 1, REFUSED_THINKING = 2 };
void effort_refused(const char *url, const char *model, int what);

/* "ultrathink" in a prompt: 0 no, 1 somewhere, 2 as a word of its own, outside
 * quotes, brackets, paths and commands. */
int  ultrathink_in(const char *prompt);

/* Remove the thinking blocks of a Messages API history. Returns how many. */
int  thinking_strip(JVal *msgs);

#endif
