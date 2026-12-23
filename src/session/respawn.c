/* fdx - respawn.c: bounded automatic respawn policy. See respawn.h. */
#include "respawn.h"

#include <stdio.h>
#include <string.h>

void respawn_init(Respawn *r, int enabled) {
    memset(r, 0, sizeof *r);
    r->enabled = enabled ? 1 : 0;
}

int respawn_backoff_ms(int attempt) {
    if (attempt < 1) attempt = 1;
    long long ms = (long long)RESPAWN_BASE_MS << (attempt - 1 > 5 ? 5 : attempt - 1);
    if (ms > RESPAWN_MAX_MS) ms = RESPAWN_MAX_MS;
    return (int)ms;
}

int respawn_ready(const Respawn *r, int64_t now_ms) {
    return r->enabled && !r->running && r->attempts < RESPAWN_MAX_ATTEMPTS &&
           now_ms >= r->next_at;
}

void respawn_started(Respawn *r, int64_t now_ms) {
    (void)now_ms;
    r->running = 1;
    r->attempts++;
    snprintf(r->note, sizeof r->note, "SIGKILL; respawning (%d/%d)…",
             r->attempts, RESPAWN_MAX_ATTEMPTS);
}

void respawn_result(Respawn *r, int ok, int64_t now_ms) {
    r->running = 0;
    if (ok) {
        /* Keep the attempt count: a session that dies again soon must not
         * restart the budget. The grace window avoids a second attempt while
         * the fresh process is still starting up and has not answered yet. */
        r->next_at = now_ms + 15000;
        snprintf(r->note, sizeof r->note, "respawned (%d/%d)",
                 r->attempts, RESPAWN_MAX_ATTEMPTS);
        return;
    }
    r->last_fail = now_ms;
    r->next_at = now_ms + respawn_backoff_ms(r->attempts);
    if (r->attempts >= RESPAWN_MAX_ATTEMPTS)
        snprintf(r->note, sizeof r->note, "respawn failed (%d/%d), giving up",
                 r->attempts, RESPAWN_MAX_ATTEMPTS);
    else
        snprintf(r->note, sizeof r->note, "respawn failed (%d/%d), retrying…",
                 r->attempts, RESPAWN_MAX_ATTEMPTS);
}

void respawn_reset(Respawn *r) {
    int enabled = r->enabled;
    memset(r, 0, sizeof *r);
    r->enabled = enabled;
}
