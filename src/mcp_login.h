/* fdx - mcp_login.h: signing in to an MCP server from the terminal. */
#ifndef FDX_MCP_LOGIN_H
#define FDX_MCP_LOGIN_H

#include "agent/mcp.h"

#include <stdio.h>

/* Runs the sign-in of one configured server of `project` on the terminal: opens
 * the browser or shows the address, and waits for the answer on 127.0.0.1 or
 * for the person to paste it. Ctrl+C ends it. Returns 0 or 1; `said` gets the
 * outcome, which is not printed. */
int mcp_login(const char *project, const char *name, int no_browser, char *said, size_t n);
/* Forgets the sign-in, and asks the authorization server to do the same. */
int mcp_logout(const char *project, const char *name, char *said, size_t n);

/* ---- what every sign-in in a browser needs (account.c as well) ---- */

typedef struct SignInWait {
    /* Takes an answer: "/callback?.." from the browser, or what was pasted.
     * 0 it is good, 1 it is not of this sign-in, which goes on, -1 it failed. */
    int (*answer)(void *ctx, const char *text, char *said, size_t n);
    void *ctx;
    const char *again;            /* asks for another paste, behind the reason */
    const char *done_url;         /* the browser goes there after 0; NULL: a short page */
    FILE *out;                    /* what the person reads and types */
    int wait_ms;
} SignInWait;

/* A listener on 127.0.0.1; port 0: any that is free. -1 with the reason. */
int sign_in_listen(int port, int *got, char *said, size_t n);
/* Waits for the answer until Ctrl+C or the time is over. typed: a paste counts
 * too. lfd -1: only a paste. 0, or -1 with the reason. */
int sign_in_wait(int lfd, const SignInWait *w, int typed, char *said, size_t n);
/* Shows the address, as a link on a terminal. */
void sign_in_show(FILE *out, const char *url);
/* Ctrl+C ends the sign-in between the two; `stop` is non-zero then. */
volatile int *sign_in_start(void);
void sign_in_end(void);

/* Is there a browser to open here (not over SSH)? Open an address in it: 0 =
 * started. No shell sees the address. */
int mcp_has_browser(void);
int mcp_open_browser(const char *url);

#endif
