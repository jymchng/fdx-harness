/* fdx - checkpoint.h: what a turn did to files, for /rewind.
 *
 * A prompt that starts a turn is a checkpoint. For each turn and file the
 * content before and after is kept, in the memory of the session. A file is
 * known from the first edit with a file tool on; what else happens to it during
 * a turn (a command, a hook) counts as done by that turn, what happens between
 * two turns as done outside of fdx. */
#ifndef FDX_CHECKPOINT_H
#define FDX_CHECKPOINT_H

#include <stddef.h>
#include <sys/types.h>
#include <time.h>

#define CHECKPOINTS_MAX 100      /* older ones are forgotten */

typedef struct {
    char *path;                  /* absolute */
    int msg;                     /* the prompt whose turn it was */
    char *before; size_t before_len;   /* NULL: there was no file */
    char *after;  size_t after_len;
    int outside;                 /* changed outside of fdx after this turn */
    off_t size; ino_t ino; struct timespec at;    /* the file as `after` */
} FileStep;

typedef struct {
    FileStep *v; size_t n, cap;
    int turns[CHECKPOINTS_MAX]; size_t nturns;    /* message ids, ascending */
} FileSteps;

typedef enum {
    RESTORE_YES = 0,
    RESTORE_OUTSIDE,             /* changed outside of fdx: left alone */
    RESTORE_LINK,                /* a link or no regular file: left alone */
    RESTORE_FAILED               /* could not be written */
} RestoreState;
const char *restore_state_str(RestoreState s);

typedef struct {
    char *path;
    RestoreState state;
    char *to; size_t to_len;     /* what it had then; NULL: no file */
    int add, del;                /* lines, seen from the present content */
} RestoreFile;

void steps_free(FileSteps *s);
/* The prompt msg starts a turn; one without a message belongs to the turn before. */
void steps_turn(FileSteps *s, int msg);
int  steps_is_turn(const FileSteps *s, int msg);
/* A file tool changed path in the present turn. */
void steps_add(FileSteps *s, const char *path, const char *before, size_t before_len,
               const char *after, size_t after_len);
/* Take note of what else changed the known files: in the turn that ends, or
 * (outside) while no turn ran. */
void steps_sync(FileSteps *s, int outside);
/* How many files the turn of msg changed. */
int  steps_changed(const FileSteps *s, int msg);
/* What going back to before the prompt msg does to files; those that are as
 * they were are not in it. */
RestoreFile *steps_plan(FileSteps *s, int msg, size_t *n);
/* Do it: RESTORE_YES becomes RESTORE_FAILED where it did not work. */
void steps_restore(FileSteps *s, int msg, RestoreFile *f, size_t n);
void restore_files_free(RestoreFile *f, size_t n);
/* The prompts from msg on are gone. */
void steps_forget_turns(FileSteps *s, int msg);

#endif
