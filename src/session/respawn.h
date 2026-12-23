/* fdx - respawn.h: bounded automatic respawn of a dead hub session.
 *
 * The policy is pure: the caller decides when a session looks dead, then
 * asks this state machine whether an attempt is due. Attempts are capped and
 * spaced with exponential backoff so a crash loop cannot spin. */
#ifndef FDX_SESSION_RESPAWN_H
#define FDX_SESSION_RESPAWN_H

#include <stdint.h>
#include <stddef.h>

#define RESPAWN_MAX_ATTEMPTS 3
#define RESPAWN_BASE_MS 2000
#define RESPAWN_MAX_MS 30000

typedef struct {
    int enabled;        /* policy on for this session */
    int attempts;       /* attempts used so far (bounded by MAX) */
    int running;        /* one attempt is in flight */
    int64_t next_at;    /* earliest ms timestamp for the next attempt */
    int64_t last_fail;  /* ms timestamp of the last failure, 0 = none */
    char note[96];      /* one-line state for the hub row */
} Respawn;

void respawn_init(Respawn *r, int enabled);
/* 1 when an attempt may start now (enabled, idle, under the cap, backoff elapsed) */
int  respawn_ready(const Respawn *r, int64_t now_ms);
/* Mark the attempt as started: counts it and sets the running note. */
void respawn_started(Respawn *r, int64_t now_ms);
/* Record the outcome. Success clears the counter; failure schedules the next
 * attempt with exponential backoff, or gives up at the cap. */
void respawn_result(Respawn *r, int ok, int64_t now_ms);
/* Forget attempts/notes (explicit restart or recovered session). */
void respawn_reset(Respawn *r);
/* Backoff for the given (1-based) attempt number, clamped to RESPAWN_MAX_MS. */
int  respawn_backoff_ms(int attempt);

#endif
