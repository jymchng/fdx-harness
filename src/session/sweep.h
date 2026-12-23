/* fdx - sweep.h: background session sweep for the TUI.
 *
 * One worker thread discovers sessions and probes each of them with short
 * timeouts, so a session that accepts connections but never answers cannot
 * stall the UI thread. Results are plain values queued under a private
 * mutex: the worker never sees a TuiSession or the SessionManager, and never
 * holds a lock while it waits on a socket. */
#ifndef FDX_SESSION_SWEEP_H
#define FDX_SESSION_SWEEP_H

#include "../runtime/runtime.h"
#include "../ipc/ipc.h"

/* per-request budget; a healthy session answers in well under a millisecond */
#define SWEEP_TIMEOUT_MS 800
/* consecutive misses before a session is reported as not responding. From
 * then on it is probed on every other sweep only (back-off), which still
 * notices a recovery within two sweeps. */
#define SWEEP_MISS_LIMIT 2

typedef enum {
    SWEEP_OK = 0,       /* alive; state is empty when it refused the probe
                         * (client limit), else all fields are valid */
    SWEEP_MISSED,       /* one missed probe: a slow session is not a dead one */
    SWEEP_HUNG          /* SWEEP_MISS_LIMIT misses in a row */
} SweepHealth;

typedef struct {
    char id[FDX_SESSION_ID_LEN + 1];
    SweepHealth health;
    char state[24];
    char agent_status[32];
    char op[256];
    char task[512];
    char model[96];     /* optional metadata; empty/zero when the session omits it */
    long context_tokens, context_window, context_pct;
    int has_agents;     /* this was the focus session and it answered */
    JVal *agents;       /* its agent.list; owned by the entry, may be NULL */
    int has_history;    /* focus agent's conversation snapshot follows */
    char history_agent[32];
    JVal *history;      /* agent.get_history for that agent; owned */
} SweepEntry;

typedef struct Sweeper Sweeper;

/* copies *rt; the worker thread starts with the first request */
Sweeper *sweeper_new(const FdxRuntimeDir *rt);
/* Ask for one sweep; never blocks. focus_id (may be NULL) names the session
 * whose agent.list is wanted too; focus_agent (may be NULL) also asks for that
 * agent's conversation snapshot. 1 = accepted, 0 = one is already in flight. */
int  sweeper_request(Sweeper *s, const char *focus_id, const char *focus_agent);
/* Move every result queued so far to the caller, oldest first; never blocks.
 * Results are queued one by one, so healthy sessions show up before the
 * sweep has finished waiting for the others. Returns the count. */
size_t sweeper_take(Sweeper *s, SweepEntry **out);
void sweeper_entries_free(SweepEntry *v, size_t n);
/* number of completed sweeps */
long sweeper_completed(Sweeper *s);
/* cancel the probe in flight, join the worker, free everything */
void sweeper_free(Sweeper *s);

#endif
