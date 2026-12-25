/* goal.h - /goal: a condition the session works for, turn after turn, until
 * another model says that it holds. https://code.claude.com/docs/en/goal
 * Safe to use from the agent's thread and from the session's. */
#ifndef FDX_GOAL_H
#define FDX_GOAL_H

#include "../ipc/json.h"
#include <stdint.h>

#define GOAL_TEXT_MAX 4000          /* characters */

typedef struct Goal Goal;
typedef enum { GOAL_MET, GOAL_LIMIT, GOAL_IMPOSSIBLE, GOAL_ERROR, GOAL_CLEARED } GoalEnd;
typedef enum { GOAL_NOTHING, GOAL_RETRY, GOAL_CHECK_IN } GoalDue;

Goal *goal_new(void);
void  goal_free(Goal *g);
/* `tokens`: what the session has written so far, for the count of this goal.
 * -1 and err when it is too long. */
int   goal_set(Goal *g, const char *text, long tokens, int64_t now, char *err, size_t errn);
char *goal_text(Goal *g);                       /* malloc'd, NULL: none is active */
/* Ends the active one; its text (malloc'd), NULL when there was none. */
char *goal_end(Goal *g, GoalEnd how, const char *reason, long tokens, int64_t now);
/* Not met yet. `worked`: the turn used a tool. 1: go on, 0: `cap` turns in a
 * row were only talk (0 = no cap), so it waits for the person. */
int   goal_not_yet(Goal *g, const char *reason, int worked, int cap);
/* A turn failed on something that may pass: the seconds until the next try, 0: no more tries. */
int   goal_retry(Goal *g, int64_t now);
/* A turn ended while work in the background goes on. 1: now ask how that is. */
int   goal_waits(Goal *g, int64_t now);
void  goal_waits_no_more(Goal *g);
/* The person said something: retries and check-ins count from the start. */
void  goal_person(Goal *g);
/* For an idle session: what is due now. *last: the third check-in, the last one before the person is back. */
GoalDue goal_due(Goal *g, int64_t now, int *last);
unsigned goal_version(Goal *g);                 /* another one after every change */
/* {active, condition, seconds, turns, tokens, reason, ended}; without an active one the last that ended, or {} */
JVal *goal_json(Goal *g, long tokens, int64_t now);
void  goal_restore(Goal *g, const char *text, int64_t now);
#endif
