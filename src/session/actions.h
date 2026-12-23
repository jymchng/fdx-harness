/* fdx - actions.h: two-step confirmation for destructive hub actions.
 *
 * Claude's agents view asks for a second Ctrl+X before stopping a session.
 * The state is pure so the timeout and the id check are testable. */
#ifndef FDX_SESSION_ACTIONS_H
#define FDX_SESSION_ACTIONS_H

#include <stdint.h>

#define STOP_CONFIRM_TIMEOUT_MS 4000

typedef struct {
    int armed;
    int64_t armed_at;
    char id[16];
} StopConfirm;

void stop_confirm_clear(StopConfirm *s);
/* Arm the confirmation for id (replaces any previous one). */
void stop_confirm_arm(StopConfirm *s, const char *id, int64_t now_ms);
/* 1 = the second press confirms id, 0 = not armed for it, -1 = expired. */
int  stop_confirm_hit(StopConfirm *s, const char *id, int64_t now_ms);
/* Still armed for id and within the timeout? */
int  stop_confirm_active(const StopConfirm *s, const char *id, int64_t now_ms);

#endif
