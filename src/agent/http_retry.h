/* fdx - agent/http_retry.h: when a request is sent again, and how long one is
 * waited for. The variables have the names and limits that Claude Code
 * documents (errors, network-config, env-vars). They come from the environment
 * of the session, which holds the `env` of the settings; an untrusted project
 * has no part in it. */
#ifndef FDX_HTTP_RETRY_H
#define FDX_HTTP_RETRY_H

#include <stddef.h>

typedef enum {
    FAIL_FINAL,          /* the same request would fail the same way */
    FAIL_BUSY,           /* 429, 529: no room now */
    FAIL_SERVER,         /* the other 5xx, and what the network did */
    FAIL_THOUGHT,        /* broken after the thinking, before anything else */
    FAIL_STALLED,        /* the answer began and then nothing came */
    FAIL_SILENT          /* no answer at all in the time for the first byte */
} FailKind;

/* The attempts of one request. All zero to begin with. */
typedef struct {
    int n;               /* sent again so far, for any reason */
    int thought, stalled, silent;
    long waited;         /* ms spent on FAIL_BUSY */
} Attempts;

typedef struct {
    int max;             /* times it may be sent again in all */
    long delay;          /* ms until then */
} Again;

/* 1 and *out: send it again. `retry_after`: ms the server asked for, or -1.
 * `spare`: another model can answer, so this one gets fewer tries. */
int retry_again(Attempts *a, FailKind why, int status, long retry_after, int spare, Again *out);

/* How long one attempt is waited for, in ms; 0 = no limit. */
typedef struct {
    long first;          /* for the head of the answer */
    long idle;           /* without a byte, once it has come */
    long note;           /* until the person is told of the silence */
    int silent;          /* `first` is the deadline for the first byte */
} HttpLimits;

/* `direct`: Anthropic's own address. `size` of the request, `again`: it was
 * sent before and nothing came. */
void http_limits(HttpLimits *l, int direct, size_t size, int again);

#endif
