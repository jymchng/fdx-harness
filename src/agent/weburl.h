/* fdx - weburl.h: http(s) addresses taken apart, and the rule that tells a
 * public host from an internal one. */
#ifndef FDX_WEBURL_H
#define FDX_WEBURL_H

#include <stdint.h>
#include "../util.h"

/* What a request needs of a URL. `host` is in lower case, without brackets and
 * final dots; `url` is the same address written with exactly that host. */
typedef struct {
    char host[256];
    int https, port, literal;          /* literal: 4 or 6 for an IP address */
    char *url;                         /* owned */
} WebUrl;

int web_url_parse(const char *url, WebUrl *u);
/* No local name and no internal address, as far as the URL itself tells. */
int web_url_public(const WebUrl *u);
/* May a request go there, and to which addresses? 0 = yes: `pin`, unless
 * empty, is for curl's --resolve, so that a later answer of the name server
 * cannot lead elsewhere; `proxy` is the one to use, or NULL. 1 = an internal
 * host, -1 = the name was not found in time. */
int web_url_pin(const WebUrl *u, int64_t deadline, Sb *pin, const char **proxy);

#endif
