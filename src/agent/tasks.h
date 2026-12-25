/* fdx - tasks.h: the task list of a session: what TaskCreate, TaskGet, TaskList
 * and TaskUpdate do with it. TodoWrite writes the same list.
 *
 * The list is a JSON array of
 *   {id, content, description, activeForm, status, owner, blockedBy: [id], metadata}
 * where only content and status are always there: `content` is what the Task
 * tools call the subject, and an entry of TodoWrite has no id until a Task tool
 * sees it. */
#ifndef FDX_TASKS_H
#define FDX_TASKS_H

#include "../ipc/json.h"

typedef struct {
    char *said;             /* for the model (malloc'd) */
    int failed;
    int changed;            /* the list is another now */
    const JVal *created;    /* the new task, in the list */
    const JVal *completed;  /* the one that was not completed before, in the list */
} TaskResult;

/* 1 when `tool` is one of the four. */
int tasks_tool(const char *tool);
/* Runs one of them on the list, which may be changed. */
TaskResult tasks_call(JVal *list, const char *tool, const JVal *args);

/* Is this checklist tool in use? The model gets the Task tools, or TodoWrite in
 * their place with CLAUDE_CODE_ENABLE_TASKS=0. 1 for every other tool. */
int tasks_offered(const char *tool);

#endif
