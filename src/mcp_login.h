/* fdx - mcp_login.h: signing in to an MCP server from the terminal. */
#ifndef FDX_MCP_LOGIN_H
#define FDX_MCP_LOGIN_H

#include "agent/mcp.h"

/* Runs the sign-in of one configured server of `project` on the terminal: opens
 * the browser or shows the address, and waits for the answer on 127.0.0.1 or
 * for the person to paste it. Ctrl+C ends it. Returns 0 or 1; `said` gets the
 * outcome, which is not printed. */
int mcp_login(const char *project, const char *name, int no_browser, char *said, size_t n);
/* Forgets the sign-in, and asks the authorization server to do the same. */
int mcp_logout(const char *project, const char *name, char *said, size_t n);

/* Is there a browser to open here (not over SSH)? Open an address in it: 0 =
 * started. No shell sees the address. */
int mcp_has_browser(void);
int mcp_open_browser(const char *url);

#endif
