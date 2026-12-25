/* fdx - boxnet.h: the only way out of the sandbox (sandbox.h) to the network.
 *
 * A command in the sandbox has no network but its own loopback. A step of fdx
 * that runs in there before the command opens a port and hands it, through an
 * inherited socket, to the fdx outside, which answers on it as an HTTP and
 * SOCKS5 proxy. When fdx ends, the port ends with it: nothing is left open.
 *
 * It filters by the name of the host (or the address) and the port. It does not
 * look into TLS: a host that is allowed can pass on what it is sent. */
#ifndef FDX_BOXNET_H
#define FDX_BOXNET_H

#include "../config.h"
#include "../util.h"

typedef struct BoxNet BoxNet;

/* Asks the person about a host that no list names. Gives up when *over is set.
 * 1: yes. who is what sandbox.h was given; only called with one. */
typedef int (*BoxNetAsk)(void *who, const char *host, int port, const char *note, const int *over);
void boxnet_set_ask(BoxNetAsk ask);

/* For one command. *child: the descriptor that the command gets as number 3
 * (Linux), else -1 and *port is where it listens. NULL: it cannot be made. */
BoxNet *boxnet_start(const Config *c, const BoxSettings *b, void *who, int *child, int *port);
const int *boxnet_asking(const BoxNet *n);      /* not 0 while somebody is asked */
char *boxnet_refusals(BoxNet *n);               /* for the model, or NULL */
void boxnet_end(BoxNet *n);                     /* closes every connection */

typedef enum { NET_NO, NET_YES, NET_ASK } NetSays;
/* What the lists say about it. why: of a no. */
NetSays boxnet_says(const Config *c, const BoxSettings *b, const char *host, int port, char *why, size_t n);
/* The name as it is compared, "" when it is none: lower case, no last dot, an
 * address in its usual spelling. */
void boxnet_host(const char *given, char *out, size_t n);
/* Entries of the lists that match nothing as they are written; how many. */
int boxnet_unusable(const BoxSettings *b, Sb *out);
void boxnet_allowed(const Config *c, const BoxSettings *b, Sb *out, int max);  /* "a, b, 3 more" */

/* The steps of fdx in the sandbox: fdx --sandbox-net -- COMMAND... and, for ssh,
 * fdx --sandbox-connect HOST PORT. -1: this is neither. */
int boxnet_main(int argc, char **argv);

/* For tests: the address of a name, "" for none, in place of a lookup. */
extern const char *(*boxnet_name_test)(const char *host);

/* The variables that lead programs to the proxy; the names alone, NULL at the end. */
extern const char *const BOXNET_TO_PROXY[];
#define BOXNET_NO_PROXY "localhost,127.0.0.1,::1"

#endif
