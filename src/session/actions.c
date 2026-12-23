/* fdx - actions.c: two-step hub action confirmation. See actions.h. */
#include "actions.h"

#include <stdio.h>
#include <string.h>

void stop_confirm_clear(StopConfirm *s) {
    memset(s, 0, sizeof *s);
}

void stop_confirm_arm(StopConfirm *s, const char *id, int64_t now_ms) {
    memset(s, 0, sizeof *s);
    s->armed = 1;
    s->armed_at = now_ms;
    snprintf(s->id, sizeof s->id, "%s", id ? id : "");
}

int stop_confirm_active(const StopConfirm *s, const char *id, int64_t now_ms) {
    if (!s->armed || !id || strcmp(s->id, id) != 0) return 0;
    return now_ms - s->armed_at <= STOP_CONFIRM_TIMEOUT_MS;
}

int stop_confirm_hit(StopConfirm *s, const char *id, int64_t now_ms) {
    if (!s->armed || !id || strcmp(s->id, id) != 0) return 0;
    if (now_ms - s->armed_at > STOP_CONFIRM_TIMEOUT_MS) {
        stop_confirm_clear(s);
        return -1;
    }
    stop_confirm_clear(s);
    return 1;
}
