/* fdx - account.h: the person's account at onlybash.uvwx.ai, with Google or
 * GitHub. It is optional: nothing in fdx asks for it or works differently with
 * it, and before the first `fdx login` or /login nothing is sent there.
 *
 * It is the account that OnlyBash uses, kept as OnlyBash keeps it: the entry
 * "account:onlybash" in the file of `fdx auth`. The token goes to that website
 * alone, and only to be renewed; no text from here holds it. */
#ifndef FDX_ACCOUNT_H
#define FDX_ACCOUNT_H

#include <stddef.h>

/* `fdx login`, `logout` and `setup-token` (argv[0]). */
int account_cli(int argc, char **argv);
/* /login: runs on the terminal, as mcp_login(). 0 or 1; `said` gets the outcome. */
int account_login(char *said, size_t n);
int account_logout(char *said, size_t n);
/* One line for /status, malloc'd. */
char *account_status(void);
/* Takes FDX_LOGIN_TOKEN out of the environment: no command gets it. */
void account_take_env(void);
/* Renews a login that is a week old, in a process of its own that nobody waits
 * for. Does nothing for somebody who never signed in. */
void account_renew_behind(void);

#endif
