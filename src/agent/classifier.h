/* fdx - classifier.h: auto mode asks a model before a call runs.
 * https://code.claude.com/docs/en/permission-modes, .../auto-mode-config
 *
 * Here: what the model is told, how its answer is read, what the session
 * remembers for it, and the count of what it refused. The request itself and
 * what is asked about at all: auto_check() in engine.c. */
#ifndef FDX_CLASSIFIER_H
#define FDX_CLASSIFIER_H

#include "../ipc/json.h"

struct Config;

typedef enum { VERDICT_NONE = -1, VERDICT_BLOCK = 0, VERDICT_ALLOW = 1 } Verdict;

/* The system prompt: the rules built in and those of the settings. `remotes`:
 * the repository's own, one a line. */
char   *classifier_system(const struct Config *cfg, const char *root, const char *remotes);
/* Exactly one JSON object with a "decision" and perhaps a "reason", all of the
 * answer or in one code fence; everything else is no verdict.
 * *reason is malloc'd. */
Verdict classifier_verdict(const char *answer, char **reason);
/* The URLs of the remotes in the git config of the checkout at `root`, one a
 * line, without passwords. malloc'd. */
char   *classifier_remotes(const char *root);

/* What a session keeps for the classifier. Any thread. */
typedef struct AutoLog AutoLog;
typedef enum { SAID_PERSON, SAID_ANSWER, SAID_ELSEWHERE } SaidBy;

AutoLog *autolog_new(void);
void     autolog_free(AutoLog *l);
/* The words of the person; SAID_ANSWER: the answer to `question` of the agent;
 * SAID_ELSEWHERE: a prompt of another session or agent. */
void     autolog_said(AutoLog *l, SaidBy by, const char *text, const char *question);
/* A call that has ended ("done", "failed", "denied"). */
void     autolog_call(AutoLog *l, const char *agent, const char *tool, const char *target, const char *end);
/* Both in the order they came, as the classifier gets them, and as they are saved. */
JVal    *autolog_json(AutoLog *l);
void     autolog_restore(AutoLog *l, const JVal *saved);
/* /rewind: what the person said so far forbids, and allows nothing any more. */
void     autolog_taken_back(AutoLog *l);
/* A message that waited and was taken back: the agent never read it, and it counts for nothing. */
void     autolog_unsaid(AutoLog *l, const char *text);
/* /clear: nothing is left. */
void     autolog_forget(AutoLog *l);
/* The remotes as they were when it was first asked. malloc'd */
char    *autolog_remotes(AutoLog *l, const char *root);

#define AUTO_BLOCKS_IN_A_ROW 3
#define AUTO_BLOCKS          20
/* It let a call through, or the person did. */
void     autolog_passed(AutoLog *l);
/* It refused a call. 1: often enough that the person is asked about this one. */
int      autolog_blocked(AutoLog *l);
#endif
