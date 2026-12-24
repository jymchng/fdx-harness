/* fdx - weburl.c: which address is this, and may fdx go there. Shared by
 * WebFetch and by MCP servers over HTTP. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "weburl.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>

/* Loopback, private, link-local, CGNAT, "this host", protocol assignments,
 * multicast and reserved IPv4 networks. 198.18.0.0/15 is left out on purpose:
 * VPN clients answer every name with an address in it. */
static int ipv4_public(const unsigned char *a) {
    return !(a[0] == 0 || a[0] == 10 || a[0] == 127 || (a[0] == 169 && a[1] == 254) ||
             (a[0] == 172 && a[1] >= 16 && a[1] <= 31) || (a[0] == 192 && a[1] == 168) ||
             (a[0] == 100 && a[1] >= 64 && a[1] <= 127) ||
             (a[0] == 192 && a[1] == 0 && a[2] == 0) || a[0] >= 224);
}

static int ipv6_public(const unsigned char *a) {
    static const unsigned char zero[10], nat64[12] = { 0x00, 0x64, 0xff, 0x9b },
                               isatap[3] = { 0x00, 0x5e, 0xfe };
    /* forms that carry an IPv4 address: compatible, mapped, NAT64, 6to4, ISATAP */
    if (!memcmp(a, zero, 10) && ((!a[10] && !a[11]) || (a[10] == 0xff && a[11] == 0xff)))
        return ipv4_public(a + 12);
    if (!memcmp(a, nat64, 12)) return ipv4_public(a + 12);
    if (a[0] == 0x20 && a[1] == 0x02) return ipv4_public(a + 2);
    if ((a[8] & 0xfd) == 0 && !memcmp(a + 9, isatap, 3) && !ipv4_public(a + 12)) return 0;
    if (a[0] == 0x20 && a[1] == 0x01 && !a[2] && !a[3]) return 0;   /* Teredo */
    return (a[0] & 0xe0) == 0x20;                      /* global unicast */
}

/* http(s) only, no user:password@, and only plain host characters: whatever
 * curl would still translate (percent signs, international names, numeric
 * shorthand) could become a host that nobody has checked. */
int web_url_parse(const char *url, WebUrl *u) {
    memset(u, 0, sizeof *u);
    if (!url) return -1;
    for (const char *c = url; *c; c++)
        if ((unsigned char)*c <= 0x20 || *c == 0x7f) return -1;
    const char *p;
    if (!strncasecmp(url, "http://", 7)) p = url + 7;
    else if (!strncasecmp(url, "https://", 8)) { p = url + 8; u->https = 1; }
    else return -1;
    const char *rest = p + strcspn(p, "/?#");
    if (memchr(p, '@', (size_t)(rest - p)) || memchr(p, '\\', (size_t)(rest - p))) return -1;
    const char *end;
    int v6 = *p == '[';
    if (v6) {
        p++;
        end = memchr(p, ']', (size_t)(rest - p));
        if (!end) return -1;
    } else {
        end = p + strcspn(p, ":/?#");
    }
    size_t n = (size_t)(end - p);
    if (n == 0 || n >= sizeof u->host) return -1;
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              (v6 ? c == ':' || c == '.' : c == '.' || c == '-' || c == '_'))) return -1;
        u->host[i] = c;
    }
    while (!v6 && n && u->host[n - 1] == '.') u->host[--n] = 0;
    if (!n) return -1;
    if (v6) end++;
    u->port = u->https ? 443 : 80;
    if (*end == ':' && end + 1 < rest) {
        long port = 0;
        for (const char *c = end + 1; c < rest; c++) {
            if (*c < '0' || *c > '9' || port > 65535) return -1;
            port = port * 10 + (*c - '0');
        }
        if (port < 1 || port > 65535) return -1;
        u->port = (int)port;
    } else if (*end != ':' && end != rest) return -1;

    unsigned char a[16];
    char canon[INET_ADDRSTRLEN];
    if (v6) {
        if (inet_pton(AF_INET6, u->host, a) != 1) return -1;
        u->literal = 6;
    } else if (inet_pton(AF_INET, u->host, a) == 1 &&
               inet_ntop(AF_INET, a, canon, sizeof canon) && !strcmp(canon, u->host)) {
        /* only the canonical spelling: macOS takes 0177.0.0.1 here as
         * 177.0.0.1, and curl then connects to 127.0.0.1 */
        u->literal = 4;
    } else {
        /* a last label of digits (or 0x..) is a number to curl, not a name */
        const char *last = strrchr(u->host, '.');
        last = last ? last + 1 : u->host;
        if (last[0] == '0' && last[1] == 'x') return -1;
        if (!last[strspn(last, "0123456789")]) return -1;
    }
    Sb b; sb_init(&b);
    sb_addf(&b, "%s://%s%s%s", u->https ? "https" : "http", v6 ? "[" : "", u->host, v6 ? "]" : "");
    if (u->port != (u->https ? 443 : 80)) sb_addf(&b, ":%d", u->port);
    if (*rest != '/') sb_addch(&b, '/');
    sb_add(&b, rest);
    u->url = b.s;
    return 0;
}

/* The part of the policy that needs no network: http(s), and neither a local
 * name nor the address of a loopback, private or otherwise internal host. */
int web_url_public(const WebUrl *u) {
    unsigned char a[16];
    if (u->literal == 4) return inet_pton(AF_INET, u->host, a) == 1 && ipv4_public(a);
    if (u->literal == 6) return inet_pton(AF_INET6, u->host, a) == 1 && ipv6_public(a);
    return strcmp(u->host, "localhost") && !str_ends_with(u->host, ".localhost") &&
           strcmp(u->host, "localhost.localdomain");
}

/* A name lookup in a thread of its own: getaddrinfo() cannot be told how long
 * it may take. Whoever is last frees it. */
typedef struct {
    pthread_mutex_t mx;
    pthread_cond_t cv;
    char host[256];
    int done, refs, rc;
    struct addrinfo *res;
} WebLookup;

static void web_lookup_release(WebLookup *l) {      /* called with mx held */
    int last = --l->refs == 0;
    pthread_mutex_unlock(&l->mx);
    if (!last) return;
    if (l->res) freeaddrinfo(l->res);
    pthread_cond_destroy(&l->cv);
    pthread_mutex_destroy(&l->mx);
    free(l);
}

static void *web_lookup_thread(void *arg) {
    WebLookup *l = arg;
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *res = NULL;
    int rc = getaddrinfo(l->host, NULL, &hints, &res);
    pthread_mutex_lock(&l->mx);
    l->rc = rc;
    l->res = rc == 0 ? res : NULL;
    l->done = 1;
    pthread_cond_signal(&l->cv);
    web_lookup_release(l);
    return NULL;
}

/* The addresses of `host` as curl's --resolve wants them, "1.2.3.4,[2001::1]".
 * 0 = all are public, 1 = one is not, -1 = no address in time. */
static int web_lookup(const char *host, int64_t deadline, Sb *addrs) {
    WebLookup *l = xcalloc(1, sizeof *l);
    pthread_mutex_init(&l->mx, NULL);
    pthread_cond_init(&l->cv, NULL);
    snprintf(l->host, sizeof l->host, "%s", host);
    l->refs = 2;
    pthread_t th;
    pthread_mutex_lock(&l->mx);
    if (pthread_create(&th, NULL, web_lookup_thread, l) != 0) {
        l->refs = 1;
        web_lookup_release(l);
        return -1;
    }
    pthread_detach(th);
    int64_t left = deadline - now_ms();
    if (left < 0) left = 0;
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += (time_t)(left / 1000);
    until.tv_nsec += (long)(left % 1000) * 1000000L;
    if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
    while (!l->done && pthread_cond_timedwait(&l->cv, &l->mx, &until) != ETIMEDOUT) {}
    int rc = -1;
    for (struct addrinfo *r = l->done ? l->res : NULL; r && rc != 1; r = r->ai_next) {
        char text[INET6_ADDRSTRLEN];
        const void *a;
        int ok;
        if (r->ai_family == AF_INET) {
            a = &((struct sockaddr_in *)(void *)r->ai_addr)->sin_addr;
            ok = ipv4_public(a);
        } else if (r->ai_family == AF_INET6) {
            a = &((struct sockaddr_in6 *)(void *)r->ai_addr)->sin6_addr;
            ok = ipv6_public(a);
        } else continue;
        if (!ok || !inet_ntop(r->ai_family, a, text, sizeof text)) { rc = 1; break; }
        rc = 0;
        sb_addf(addrs, r->ai_family == AF_INET6 ? "%s[%s]" : "%s%s", addrs->len ? "," : "", text);
    }
    web_lookup_release(l);
    return rc;
}

/* The proxy that curl would take from the environment for this address, or
 * NULL. curl does not read HTTP_PROXY in capitals: a web server sets it. */
static const char *web_proxy(const WebUrl *u) {
    const char *names[] = { u->https ? "https_proxy" : "http_proxy",
                            u->https ? "HTTPS_PROXY" : NULL, "all_proxy", "ALL_PROXY" };
    const char *proxy = NULL;
    for (size_t i = 0; i < sizeof names / sizeof names[0] && !(proxy && *proxy); i++)
        if (names[i]) proxy = getenv(names[i]);
    if (!proxy || !*proxy) return NULL;
    const char *no = getenv("no_proxy");
    if (!no || !*no) no = getenv("NO_PROXY");
    size_t hn = strlen(u->host);
    for (const char *p = no ? no : ""; *p; ) {
        size_t n = strcspn(p, ", ");
        const char *e = p;
        size_t en = n;
        if (en == 1 && *e == '*') return NULL;
        if (en > 1 && e[0] == '[' && e[en - 1] == ']') { e++; en -= 2; }
        while (en && *e == '.') { e++; en--; }
        while (en && e[en - 1] == '.') en--;
        if (en && en <= hn && !strncasecmp(u->host + hn - en, e, en) &&
            (en == hn || (!u->literal && u->host[hn - en - 1] == '.'))) return NULL;
        p += n;
        p += strspn(p, ", ");
    }
    return proxy;
}

int web_url_pin(const WebUrl *u, int64_t deadline, Sb *pin, const char **proxy) {
    if (!web_url_public(u)) return 1;
    /* A proxy from the environment is the user's: it is used, and it looks
     * the name up itself (often only it can). A name that this machine finds
     * at an internal address is refused all the same; when it finds nothing
     * within three seconds, the proxy is asked. SOCKS proxies without
     * the h leave the lookup to curl, so there the rule is as without one. */
    *proxy = web_proxy(u);
    int proxy_looks_up = *proxy && strncasecmp(*proxy, "socks4://", 9) &&
                         strncasecmp(*proxy, "socks5://", 9) && strncasecmp(*proxy, "socks://", 8);
    if (u->literal) return 0;
    Sb addrs; sb_init(&addrs);
    int64_t until = now_ms() + 3000;
    int found = web_lookup(u->host, proxy_looks_up && until < deadline ? until : deadline, &addrs);
    if (found == 0) sb_addf(pin, "%s:%d:%s", u->host, u->port, addrs.s);
    sb_free(&addrs);
    return found < 0 && proxy_looks_up ? 0 : found;
}
