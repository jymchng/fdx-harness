/* fdx - events.h: thread-safe event queue between agent threads and the UI. */
#ifndef FDX_EVENTS_H
#define FDX_EVENTS_H

enum {
    EV_MSG = 1,      /* a message was added or appended */
    EV_ACT,          /* tool activity changed */
    EV_STATUS,       /* agent status changed */
    EV_APPROVAL,     /* agent has an unresolved approval request */
    EV_CHANGES,      /* file-change list updated */
    EV_SESS_CREATED, /* background session creation finished (TUI) */
    EV_SHELL_DONE,   /* `!` shell-mode command finished (TUI-local) */
    EV_FILES_INDEXED /* the "@" picker has a new file list (TUI-local) */
};

typedef struct { int type; int agent_id; } Ev;

void ev_post(int type, int agent_id);
/* returns 1 and fills *e if an event is pending */
int  ev_poll(Ev *e);
void ev_clear_agent(int agent_id);

#endif
