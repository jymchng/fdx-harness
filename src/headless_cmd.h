/* fdx - headless_cmd.h: a prompt of `fdx -p` that begins with a command or a
 * skill. */
#ifndef FDX_HEADLESS_CMD_H
#define FDX_HEADLESS_CMD_H

#include "config.h"
#include "tui_client.h"

typedef struct {
    TuiSession *t;
    const char *project;         /* where the settings of the project are */
    const char *session_id;
    Config *cfg;                 /* provider and model for a name given to /model */
    char *style;                 /* FDX_STYLE_NAME_MAX: the output style of the session */
} HeadlessCmd;

typedef enum {
    HCMD_MESSAGE,                /* send `text`, or the prompt itself when it is NULL */
    HCMD_SKILL,                  /* run the skill `name` with the arguments `text` */
    HCMD_GOAL,                   /* work until `text` is met */
    HCMD_TEXT,                   /* done: `text` is the result, nothing goes to the model */
    HCMD_ERROR                   /* the same, and the run has failed */
} HeadlessCmdKind;

typedef struct {
    HeadlessCmdKind kind;
    char *name;                  /* without the slash, or NULL */
    char *text;
    long compacted;              /* /compact made it shorter: the tokens before, else -1 */
} HeadlessCmdOut;

HeadlessCmdOut headless_command(const HeadlessCmd *c, const char *prompt);
void headless_command_free(HeadlessCmdOut *o);

/* The names for the `init` line: slash_commands, skills and agents. */
void headless_command_names(const char *project, const Config *cfg, JVal *init);

#endif
