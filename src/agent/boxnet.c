/* fdx - boxnet.c: see boxnet.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#include "boxnet.h"
#include "../permissions.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define NET_MAX_CONNS   256         /* at the same time, of one command */
#define NET_HEAD_MAX    65536
#define NET_STEP_MS     30000       /* for a greeting, a request, one connect */
#define NET_REFUSED_MAX 8           /* told to the model */
#define NET_ASKED_MAX   64          /* answers kept for one command */
#define CHANNEL         3           /* sandbox.c puts it there */

const char *const BOXNET_TO_PROXY[] = { "HTTP_PROXY", "http_proxy", "HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy", NULL };

/* ---- names and addresses ---- */

typedef struct { int family; unsigned char b[16]; } Addr;

/* A v4 address that is written as a v6 one is the v4 one. */
static void addr_plain(Addr *a) {
    static const unsigned char MAPPED[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
    if (a->family != AF_INET6 || memcmp(a->b, MAPPED, 12)) return;
    memmove(a->b, a->b + 12, 4);
    a->family = AF_INET;
}

static int addr_parse(const char *s, Addr *a) {
    memset(a, 0, sizeof *a);
    if (inet_pton(AF_INET, s, a->b) == 1) { a->family = AF_INET; return 1; }
    if (inet_pton(AF_INET6, s, a->b) != 1) return 0;
    a->family = AF_INET6;
    addr_plain(a);
    return 1;
}

static void addr_text(const Addr *a, char *out, size_t n) {
    if (!inet_ntop(a->family, a->b, out, (socklen_t)n)) out[0] = 0;
}

typedef enum { AT_LARGE, AT_HOME, AT_PRIVATE } Where;

static Where v4_where(const unsigned char *b) {
    if (b[0] == 127 || b[0] == 0) return AT_HOME;
    if (b[0] == 10 || (b[0] == 172 && (b[1] & 0xf0) == 16) || (b[0] == 192 && b[1] == 168) ||
        (b[0] == 169 && b[1] == 254) || (b[0] == 100 && (b[1] & 0xc0) == 64) ||
        (b[0] == 192 && b[1] == 0 && b[2] == 0) || (b[0] == 198 && (b[1] & 0xfe) == 18) || b[0] >= 224)
        return AT_PRIVATE;
    return AT_LARGE;
}

static Where addr_where(const Addr *a) {
    static const unsigned char ZERO[16] = { 0 }, NAT64[12] = { 0, 0x64, 0xff, 0x9b };
    const unsigned char *b = a->b;
    if (a->family == AF_INET) return v4_where(b);
    if (!memcmp(b, ZERO, 15) && b[15] <= 1) return AT_HOME;
    if (!memcmp(b, ZERO, 12) || !memcmp(b, NAT64, 12)) return v4_where(b + 12);     /* others that hold a v4 one */
    if (b[0] == 0x20 && b[1] == 0x02) return v4_where(b + 2);
    if ((b[0] & 0xfe) == 0xfc || (b[0] == 0xfe && b[1] & 0x80) || b[0] == 0xff) return AT_PRIVATE;
    return AT_LARGE;
}

void boxnet_host(const char *given, char *out, size_t n) {
    char h[256];
    Addr a;
    size_t l = strlen(given);
    out[0] = 0;
    if (l >= 2 && given[0] == '[' && given[l - 1] == ']') { given++; l -= 2; }
    if (!l || l >= sizeof h) return;
    for (size_t i = 0; i < l; i++) h[i] = (char)tolower((unsigned char)given[i]);
    h[l] = 0;
    if (strchr(h, ':')) {
        if (addr_parse(h, &a)) addr_text(&a, out, n);
        return;
    }
    if (l && h[l - 1] == '.') h[--l] = 0;
    if (!l || h[0] == '.' || h[0] == '-' || h[l - 1] == '.' || strstr(h, "..") ||
        strspn(h, "abcdefghijklmnopqrstuvwxyz0123456789-_.") != l) return;
    /* what ends in a number is an address, in one of its many spellings, or nothing */
    const char *last = strrchr(h, '.');
    last = last ? last + 1 : h;
    if (isdigit((unsigned char)*last) &&
        (strspn(last, "0123456789") == strlen(last) || (last[0] == '0' && last[1] == 'x'))) {
        struct in_addr v4;
        if (inet_aton(h, &v4)) inet_ntop(AF_INET, &v4, out, (socklen_t)n);
        return;
    }
    snprintf(out, n, "%s", h);
}

static int port_parse(const char *s) {
    size_t l = strlen(s);
    if (!l || l > 5 || strspn(s, "0123456789") != l) return -1;
    int p = atoi(s);
    return p > 0 && p < 65536 ? p : -1;
}

/* "name:port", "[v6]:port"; without a port the given one. 0 when it is none. */
static int split_port(const char *s, char *host, size_t n, int *port) {
    const char *end = s[0] == '[' ? strchr(s, ']') : NULL, *colon = strchr(end ? end : s, ':');
    if (s[0] == '[' && (!end || (end[1] && end[1] != ':'))) return 0;
    if (colon && strchr(colon + 1, ':')) return 0;              /* a v6 address needs its brackets */
    size_t l = colon ? (size_t)(colon - s) : strlen(s);
    if (!l || l >= n) return 0;
    memcpy(host, s, l);
    host[l] = 0;
    if (colon && (*port = port_parse(colon + 1)) < 0) return 0;
    return 1;
}

/* ---- the lists ---- */

typedef struct { char host[256]; int port, below, all; } Entry;     /* below: "*.host" */

/* An entry that forbids is read as widely as it can be meant. */
static int entry_parse(const char *s, int denies, Entry *e) {
    char text[300], host[256];
    memset(e, 0, sizeof *e);
    if (denies) {
        const char *at = strstr(s, "://");
        if (at) s = at + 3;
    }
    size_t l = denies ? strcspn(s, "/?#") : strlen(s);
    if (!l || l >= sizeof text) return 0;
    memcpy(text, s, l);
    text[l] = 0;
    if (!strcmp(text, "*")) return e->all = denies;
    if (denies && text[0] != '[' && strchr(text, ':') != strrchr(text, ':')) snprintf(host, sizeof host, "%.250s", text);
    else if (!split_port(text, host, sizeof host, &e->port)) return 0;
    char *name = host;
    if (!strncmp(name, "*.", 2)) { e->below = 1; name += 2; }
    boxnet_host(name, e->host, sizeof e->host);
    return e->host[0] != 0;
}

static int entry_hits(const Entry *e, const char *host, int port) {
    if (e->port && e->port != port) return 0;
    if (e->all) return 1;
    if (!e->below) return !strcmp(e->host, host);
    size_t h = strlen(host), l = strlen(e->host);
    return h > l + 1 && host[h - l - 1] == '.' && !strcmp(host + h - l, e->host);
}

/* The host in "WebFetch(domain:host)". */
static int rule_host(const char *rule, char *out, size_t n) {
    static const char *const HEAD = "WebFetch(domain:";
    size_t l = strlen(rule), k = strlen(HEAD);
    if (strncmp(rule, HEAD, k) || l <= k + 1 || rule[l - 1] != ')' || l - k - 1 >= n) return 0;
    memcpy(out, rule + k, l - k - 1);
    out[l - k - 1] = 0;
    return 1;
}

/* May this source open a host? */
static int opens(const BoxSettings *b, int source) {
    if (b->managed_hosts) return source == PERM_SRC_MANAGED;
    return !(b->only_listed || b->project_adds_none) || (source != PERM_SRC_PROJECT && source != PERM_SRC_LOCAL);
}

static int listed(const Config *c, const BoxSettings *b, int denies, const char *host, int port) {
    Entry e;
    char h[FDX_PERM_RULE_MAX];
    for (int i = 0; i < b->nhosts; i++) {
        if (b->hosts[i].denies != denies || (!denies && b->only_listed && b->hosts[i].of_project)) continue;
        if (entry_parse(b->hosts[i].name, denies, &e) && entry_hits(&e, host, port)) return 1;
    }
    const PermRuleSet *rules = denies ? &c->perm_deny : &c->perm_allow;
    for (int i = 0; i < rules->n; i++) {
        if (!rule_host(rules->v[i].text, h, sizeof h)) continue;
        if (!denies && !opens(b, rules->v[i].source)) continue;
        if (!strcmp(h, "*")) return 1;                          /* documented for these rules, both ways */
        if (entry_parse(h, denies, &e) && entry_hits(&e, host, port)) return 1;
        if (denies && strchr(h, '*')) {                         /* "example.*" */
            char *url = xstrdupf(strchr(host, ':') ? "http://[%s]/" : "http://%s/", host);
            int hit = perm_rule_matches(rules->v[i].text, "web.fetch", url);
            free(url);
            if (hit) return 1;
        }
    }
    return 0;
}

NetSays boxnet_says(const Config *c, const BoxSettings *b, const char *host, int port, char *why, size_t n) {
    if (listed(c, b, 1, host, port)) {
        snprintf(why, n, "host is on the deny list");
        return NET_NO;
    }
    if (listed(c, b, 0, host, port)) return NET_YES;
    if (!b->only_listed) return NET_ASK;
    snprintf(why, n, "not in sandbox.network.allowedDomains, and the %s allow no others",
             b->managed_hosts ? "managed settings" : "settings of the user");
    return NET_NO;
}

int boxnet_unusable(const BoxSettings *b, Sb *out) {
    int bad = 0;
    Entry e;
    for (int i = 0; i < b->nhosts; i++) {
        if (entry_parse(b->hosts[i].name, b->hosts[i].denies, &e)) continue;
        char *s = utf8_visible(b->hosts[i].name);
        sb_addf(out, "%s%s", bad++ ? ", " : "", s);
        free(s);
    }
    return bad;
}

void boxnet_allowed(const Config *c, const BoxSettings *b, Sb *out, int max) {
    int seen = 0;
    char h[FDX_PERM_RULE_MAX];
    Entry e;
    for (int i = 0; i < b->nhosts + c->perm_allow.n; i++) {
        const PermRule *r = i < b->nhosts ? NULL : &c->perm_allow.v[i - b->nhosts];
        if (r ? !rule_host(r->text, h, sizeof h) || !opens(b, r->source)
              : b->hosts[i].denies || (b->only_listed && b->hosts[i].of_project)) continue;
        const char *name = r ? h : b->hosts[i].name;
        if (strcmp(name, "*") ? !entry_parse(name, 0, &e) : !r) continue;
        if (seen++ < max) sb_addf(out, "%s%s", seen > 1 ? ", " : "", name);
    }
    if (seen > max) sb_addf(out, ", %d more", seen - max);
}

/* ---- one command ---- */

struct BoxNet {
    pthread_mutex_t mx, ask_mx;
    pthread_cond_t cv;
    int refs, conns, asks;
    int over, asking;               /* atomic */
    int wake[2];                    /* the reading end reports an end when it is over */
    int channel, listener;
    Config *c;                      /* of it only the permission rules */
    BoxSettings b;
    void *who;
    int nrefused, nasked;
    char refused[NET_REFUSED_MAX][420];
    struct { char host[256]; int port, yes; } asked[NET_ASKED_MAX];
};

static BoxNetAsk ask_person;

void boxnet_set_ask(BoxNetAsk ask) { ask_person = ask; }

static int is_over(BoxNet *n) { return __atomic_load_n(&n->over, __ATOMIC_ACQUIRE); }

static void unref(BoxNet *n) {
    pthread_mutex_lock(&n->mx);
    int last = --n->refs == 0;
    pthread_mutex_unlock(&n->mx);
    if (!last) return;
    close(n->wake[0]);
    if (n->channel >= 0) close(n->channel);
    if (n->listener >= 0) close(n->listener);
    pthread_mutex_destroy(&n->mx);
    pthread_mutex_destroy(&n->ask_mx);
    pthread_cond_destroy(&n->cv);
    free(n->c);
    free(n);
}

static void note_refused(BoxNet *n, const char *host, int port, const char *why) {
    char line[420];
    snprintf(line, sizeof line, "%.200s:%d: %.190s", host, port, why);
    pthread_mutex_lock(&n->mx);
    int there = 0;
    for (int i = 0; i < n->nrefused; i++) there |= !strcmp(n->refused[i], line);
    if (!there && n->nrefused < NET_REFUSED_MAX) snprintf(n->refused[n->nrefused++], sizeof line, "%s", line);
    pthread_mutex_unlock(&n->mx);
}

char *boxnet_refusals(BoxNet *n) {
    if (!n) return NULL;
    Sb s;
    sb_init(&s);
    pthread_mutex_lock(&n->mx);
    for (int i = 0; i < n->nrefused; i++) sb_addf(&s, "[sandbox] no connection to %s\n", n->refused[i]);
    pthread_mutex_unlock(&n->mx);
    if (s.len) return s.s;
    sb_free(&s);
    return NULL;
}

const int *boxnet_asking(const BoxNet *n) { return n ? &n->asking : NULL; }

/* 1 when fd is ready, 0 when the time or the command is over. */
static int ready(BoxNet *n, int fd, short what, int ms) {
    struct pollfd p[2] = { { .fd = fd, .events = what }, { .fd = n ? n->wake[0] : -1, .events = POLLIN } };
    int64_t until = now_ms() + ms;
    for (;;) {
        int64_t left = until - now_ms();
        int r = left > 0 ? poll(p, 2, (int)left) : 0;
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0 || p[1].revents) return 0;
        return p[0].revents != 0;
    }
}

static int get_exact(BoxNet *n, int fd, void *to, size_t len) {
    unsigned char *p = to;
    while (len) {
        if (!ready(n, fd, POLLIN, NET_STEP_MS)) return -1;
        ssize_t r = recv(fd, p, len, 0);
        if (r < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (r <= 0) return -1;
        p += r;
        len -= (size_t)r;
    }
    return 0;
}

static int put_all(BoxNet *n, int fd, const void *from, size_t len) {
    const unsigned char *p = from;
    while (len) {
        if (!ready(n, fd, POLLOUT, NET_STEP_MS)) return -1;
        ssize_t r = send(fd, p, len, MSG_NOSIGNAL);
        if (r < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (r <= 0) return -1;
        p += r;
        len -= (size_t)r;
    }
    return 0;
}

/* Up to the empty line, and not a byte more than was there. */
static char *get_head(BoxNet *n, int fd, size_t *len) {
    char *s = xmalloc(NET_HEAD_MAX + 1);
    size_t at = 0;
    while (at < NET_HEAD_MAX) {
        if (!ready(n, fd, POLLIN, NET_STEP_MS)) break;
        ssize_t r = recv(fd, s + at, NET_HEAD_MAX - at, MSG_PEEK);
        if (r < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (r <= 0) break;
        size_t from = at > 3 ? at - 3 : 0, take = (size_t)r;
        s[at + take] = 0;
        char *end = memmem(s + from, at + take - from, "\r\n\r\n", 4);
        if (end) take = (size_t)(end + 4 - s) - at;
        if (get_exact(n, fd, s + at, take) != 0) break;
        at += take;
        if (end) {
            s[at] = 0;
            *len = at;
            if (memchr(s, 0, at)) break;
            return s;
        }
    }
    free(s);
    return NULL;
}

static int fd_set_up(int fd) {
    if (fd < 0) return -1;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    return fd;
}

static int connect_to(BoxNet *n, const struct sockaddr *sa, socklen_t len) {
    int fd = fd_set_up(socket(sa->sa_family, SOCK_STREAM, 0));
    if (fd < 0) return -1;
    int rc = connect(fd, sa, len), e = 0;
    socklen_t el = sizeof e;
    if (rc != 0 && errno == EINPROGRESS && ready(n, fd, POLLOUT, NET_STEP_MS) &&
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) == 0 && !e) rc = 0;
    if (rc == 0) return fd;
    close(fd);
    return -1;
}

static int connect_home(BoxNet *n, int port) {
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((unsigned short)port) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return connect_to(n, (struct sockaddr *)&a, sizeof a);
}

/* Bytes both ways until both are done. in and out differ for a pipe. */
static void relay(BoxNet *n, int in, int out, int far) {
    enum { SIZE = 65536 };
    struct { int from, to; unsigned char *buf; size_t at, len; int ended, shut; } d[2] = {
        { .from = in, .to = far }, { .from = far, .to = out } };
    d[0].buf = xmalloc(SIZE);
    d[1].buf = xmalloc(SIZE);
    int broken = 0;
    while (!broken && !(d[0].shut && d[1].shut)) {
        struct pollfd p[5];
        int which[5];
        nfds_t k = 0;
        for (int i = 0; i < 2; i++) {
            if (!d[i].len && !d[i].ended) { p[k] = (struct pollfd){ .fd = d[i].from, .events = POLLIN }; which[k++] = i; }
            if (d[i].len) { p[k] = (struct pollfd){ .fd = d[i].to, .events = POLLOUT }; which[k++] = i + 2; }
        }
        p[k] = (struct pollfd){ .fd = n ? n->wake[0] : -1, .events = POLLIN };
        if (poll(p, k + 1, -1) < 0) { if (errno == EINTR) continue; break; }
        if (p[k].revents) break;
        for (nfds_t j = 0; j < k && !broken; j++) {
            if (!p[j].revents) continue;
            int i = which[j] & 1;
            ssize_t r;
            if (which[j] < 2) {
                r = read(d[i].from, d[i].buf, SIZE);
                if (r > 0) { d[i].at = 0; d[i].len = (size_t)r; }
                else if (r == 0) d[i].ended = 1;
            } else {
                r = write(d[i].to, d[i].buf + d[i].at, d[i].len);
                if (r > 0) { d[i].at += (size_t)r; d[i].len -= (size_t)r; }
            }
            if (r < 0 && errno != EINTR && errno != EAGAIN) broken = 1;
        }
        for (int i = 0; i < 2; i++)
            if (d[i].ended && !d[i].len && !d[i].shut) {
                d[i].shut = 1;
                if (shutdown(d[i].to, SHUT_WR) != 0 && errno == ENOTSOCK) broken = i == 1;
            }
    }
    free(d[0].buf);
    free(d[1].buf);
}

/* ---- where to ---- */

static int is_localhost(const char *h) {
    size_t l = strlen(h);
    return !strcmp(h, "localhost") || (l > 10 && !strcmp(h + l - 10, ".localhost"));
}

/* 1: go on. The answer of the person holds for the command, and a yes, kept by
 * who asks, for the session. */
static int asked(BoxNet *n, const char *host, int port, const char *note, char *why, size_t whyn) {
    if (!n->who || !ask_person) {
        snprintf(why, whyn, "not in sandbox.network.allowedDomains, and nobody can be asked");
        return 0;
    }
    int yes = -1;
    pthread_mutex_lock(&n->mx);
    int may = !is_over(n);
    if (may) n->asks++;             /* boxnet_end() waits for it */
    pthread_mutex_unlock(&n->mx);
    if (!may) { snprintf(why, whyn, "the command is over"); return 0; }
    pthread_mutex_lock(&n->ask_mx);     /* one question after the other */
    for (int i = 0; i < n->nasked; i++)
        if (!strcmp(n->asked[i].host, host) && (n->asked[i].yes || n->asked[i].port == port)) yes = n->asked[i].yes;
    if (yes < 0 && !is_over(n)) {
        __atomic_store_n(&n->asking, 1, __ATOMIC_RELEASE);
        yes = ask_person(n->who, host, port, note, &n->over) == 1;
        __atomic_store_n(&n->asking, 0, __ATOMIC_RELEASE);
        if (n->nasked < NET_ASKED_MAX && !is_over(n)) {
            snprintf(n->asked[n->nasked].host, sizeof n->asked[0].host, "%s", host);
            n->asked[n->nasked].port = port;
            n->asked[n->nasked++].yes = yes;
        }
    }
    pthread_mutex_unlock(&n->ask_mx);
    pthread_mutex_lock(&n->mx);
    n->asks--;
    pthread_cond_broadcast(&n->cv);
    pthread_mutex_unlock(&n->mx);
    if (yes != 1) snprintf(why, whyn, "not in sandbox.network.allowedDomains, and it was not approved");
    return yes == 1;
}

/* The company's own proxy, as the variables of fdx name it. */
typedef struct { char host[256], *auth; int port; } Upstream;

static const char *either(const char *a, const char *b) {
    const char *v = getenv(a);
    return v && *v ? v : (v = getenv(b)) && *v ? v : NULL;
}

static int without_proxy(const char *host, int port) {
    const char *list = either("no_proxy", "NO_PROXY");
    char *copy = xstrdup(list ? list : ""), *save = NULL;
    int hit = 0;
    for (char *p = strtok_r(copy, ", ", &save); p && !hit; p = strtok_r(NULL, ", ", &save)) {
        Entry e;
        if (!strcmp(p, "*")) { hit = 1; break; }
        if (*p == '.') p++;
        if (!strncmp(p, "*.", 2)) p += 2;
        if (!entry_parse(p, 1, &e)) continue;
        hit = entry_hits(&e, host, port);
        e.below = 1;
        hit |= entry_hits(&e, host, port);
    }
    free(copy);
    return hit;
}

/* 0: none, 1: *u, -1: one that fdx cannot use */
static int upstream(const char *host, int port, Upstream *u) {
    memset(u, 0, sizeof *u);
    /* HTTP_PROXY in capitals can be a header of a CGI request; curl does not read it either */
    const char *v = port == 80 ? getenv("http_proxy") : either("https_proxy", "HTTPS_PROXY");
    if (!v || !*v) v = either("all_proxy", "ALL_PROXY");
    if (!v || without_proxy(host, port)) return 0;
    const char *at = strstr(v, "://");
    if (at && strncasecmp(v, "http://", 7)) return -1;
    if (at) v = at + 3;
    char *rest = xstrndup(v, strcspn(v, "/?#")), *login = strrchr(rest, '@'), *hp = login ? login + 1 : rest;
    u->port = 80;
    int ok = split_port(hp, u->host, sizeof u->host, &u->port);
    if (u->host[0] == '[') { memmove(u->host, u->host + 1, strlen(u->host)); u->host[strcspn(u->host, "]")] = 0; }
    if (ok && login) {
        *login = 0;
        char *to = rest;
        for (const char *p = rest; *p; p++) {
            unsigned x;
            if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2]) && sscanf(p + 1, "%2x", &x) == 1) {
                *to++ = (char)x;
                p += 2;
            } else *to++ = *p;
        }
        u->auth = base64_encode((const unsigned char *)rest, (size_t)(to - rest));
    }
    free(rest);
    return ok ? 1 : -1;
}

const char *(*boxnet_name_test)(const char *host);

static struct addrinfo *resolve(const char *host, int port) {
    struct addrinfo hint = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *r = NULL;
    char p[8];
    snprintf(p, sizeof p, "%d", port);
    if (boxnet_name_test && !*(host = boxnet_name_test(host))) return NULL;
    return getaddrinfo(host, p, &hint, &r) == 0 ? r : NULL;
}

static int connect_any(BoxNet *n, const struct addrinfo *r) {
    for (int fd; r; r = r->ai_next)
        if (!is_over(n) && (fd = connect_to(n, r->ai_addr, r->ai_addrlen)) >= 0) return fd;
    return -1;
}

/* May the name lead to this address? Else why. */
static int address_fits(BoxNet *n, const struct addrinfo *r, const char *host, int port, char *why, size_t whyn) {
    Addr a = { .family = r->ai_family }, given;
    char text[INET6_ADDRSTRLEN];
    if (r->ai_family == AF_INET) memcpy(a.b, &((const struct sockaddr_in *)(const void *)r->ai_addr)->sin_addr, 4);
    else if (r->ai_family == AF_INET6) memcpy(a.b, &((const struct sockaddr_in6 *)(const void *)r->ai_addr)->sin6_addr, 16);
    else return 0;
    addr_plain(&a);
    addr_text(&a, text, sizeof text);
    if (listed(n->c, &n->b, 1, text, port)) {
        snprintf(why, whyn, "resolved to %s, which is on the deny list", text);
        return 0;
    }
    Where w = addr_where(&a);
    /* an address, or the name of this computer, was judged as what it is */
    if (w == AT_LARGE || addr_parse(host, &given) || (is_localhost(host) && w == AT_HOME)) return 1;
    if (listed(n->c, &n->b, 0, text, port)) return 1;
    snprintf(why, whyn, "resolved to a %s address, %s; it needs an entry of its own beside the name in "
                        "sandbox.network.allowedDomains", w == AT_HOME ? "loopback" : "private", text);
    return 0;
}

typedef enum { DIAL_REFUSED = -2, DIAL_FAILED = -1 } Dial;

/* A connection to the host, or why there is none. */
static int dial(BoxNet *n, const char *given, int port, char *why, size_t whyn) {
    char host[256];
    Addr a;
    boxnet_host(given, host, sizeof host);
    if (!host[0] || port < 1) {
        snprintf(why, whyn, "this is no name of a host");
        char *shown = utf8_visible(given);
        note_refused(n, shown, port, why);
        free(shown);
        return DIAL_REFUSED;
    }
    /* the lists come before the name is looked up: also a lookup tells something */
    NetSays says = boxnet_says(n->c, &n->b, host, port, why, whyn);
    if (says == NET_ASK) {
        Where w = addr_parse(host, &a) ? addr_where(&a) : is_localhost(host) ? AT_HOME : AT_LARGE;
        says = asked(n, host, port, w == AT_HOME ? "This is your own computer, outside the sandbox."
                                    : w == AT_PRIVATE ? "This is an address in a private network." : NULL, why, whyn)
               ? NET_YES : NET_NO;
    }
    if (says == NET_NO) { note_refused(n, host, port, why); return DIAL_REFUSED; }

    Upstream u;
    int up = upstream(host, port, &u), fd = -1, fits = 0;
    struct addrinfo *all = resolve(host, port);
    if (up < 0) {
        snprintf(why, whyn, "fdx can only use a proxy with an http:// address, and the variables for the proxy name another");
        note_refused(n, host, port, why);
    } else if (all) {
        /* the address that was looked at is the one that is used */
        for (struct addrinfo *r = all; r && fd < 0 && !is_over(n); r = r->ai_next) {
            if (!address_fits(n, r, host, port, why, whyn)) continue;
            fits = 1;
            if (up) break;
            fd = connect_to(n, r->ai_addr, r->ai_addrlen);
        }
        if (!fits) note_refused(n, host, port, why);
        else if (fd < 0) snprintf(why, whyn, "the host does not answer");
    } else if (!up) snprintf(why, whyn, "the name is not known");
    else fits = 1;                      /* names that only the company's proxy knows */
    if (all) freeaddrinfo(all);
    if (up > 0 && fits) {
        struct addrinfo *way = resolve(u.host, u.port);
        fd = connect_any(n, way);
        if (way) freeaddrinfo(way);
        char *req = xstrdupf(strchr(host, ':') ? "CONNECT [%s]:%d HTTP/1.1\r\nHost: [%s]:%d\r\n%s%s%s\r\n"
                                               : "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n%s%s%s\r\n",
                             host, port, host, port, u.auth ? "Proxy-Authorization: Basic " : "", u.auth ? u.auth : "",
                             u.auth ? "\r\n" : "");
        size_t len = 0;
        char *said = fd >= 0 && put_all(n, fd, req, strlen(req)) == 0 ? get_head(n, fd, &len) : NULL;
        int code = said && !strncmp(said, "HTTP/1.", 7) ? atoi(said + 9) : 0;
        if (code < 200 || code > 299) {
            if (fd >= 0) close(fd);
            fd = -1;
            if (code) snprintf(why, whyn, "the proxy of your network answered %d", code);
            else snprintf(why, whyn, "the proxy of your network does not answer");
        }
        free(said);
        free(req);
    }
    free(u.auth);
    return fd >= 0 ? fd : up < 0 || !fits ? (all || up < 0 ? DIAL_REFUSED : DIAL_FAILED) : DIAL_FAILED;
}

/* ---- the two protocols ---- */

static void answer(BoxNet *n, int fd, int code, const char *why) {
    const char *name = code == 403 ? "Forbidden" : code == 400 ? "Bad Request" : "Bad Gateway";
    char *body = xstrdupf("%s%s\n", code == 403 ? "Connection blocked by network allowlist: " : "", why);
    char *all = xstrdupf("HTTP/1.1 %d %s\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\n%sConnection: close\r\n\r\n%s",
                         code, name, strlen(body), code == 403 ? "X-Proxy-Error: blocked-by-allowlist\r\n" : "", body);
    put_all(n, fd, all, strlen(all));
    free(all);
    free(body);
}

static int header_is(const char *line, const char *name) {
    size_t l = strlen(name);
    return !strncasecmp(line, name, l) && line[l] == ':';
}

/* The request as the host itself expects it. The Host line is the name that was
 * judged, and the connection serves no second request: a client that wants
 * another host has to ask again. */
static char *request_for_host(char *head, const char *method, const char *path, const char *authority) {
    Sb s;
    sb_init(&s);
    sb_addf(&s, "%s %s%s HTTP/1.1\r\nHost: %s\r\n", method, *path == '/' ? "" : "/", path, authority);
    char *save = NULL;
    int upgrade = 0;
    strtok_r(head, "\r\n", &save);
    for (char *l = strtok_r(NULL, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save)) {
        if (header_is(l, "Host") || header_is(l, "Proxy-Connection") || header_is(l, "Proxy-Authorization") ||
            header_is(l, "Keep-Alive")) continue;
        if (header_is(l, "Connection")) { upgrade |= strcasestr(l, "upgrade") != NULL; continue; }
        sb_addf(&s, "%s\r\n", l);
    }
    sb_addf(&s, "Connection: %s\r\n\r\n", upgrade ? "Upgrade" : "close");
    return s.s;
}

static void serve_http(BoxNet *n, int fd) {
    size_t len = 0;
    char *head = get_head(n, fd, &len), why[320] = "", host[256];
    if (!head) return;
    char *line = xstrndup(head, strcspn(head, "\r\n")), *save = NULL;
    char *method = strtok_r(line, " ", &save), *target = strtok_r(NULL, " ", &save), *version = strtok_r(NULL, " ", &save);
    int port = 0, far = -1;
    if (!method || !target || !version || strncmp(version, "HTTP/1.", 7)) answer(n, fd, 400, "This is the proxy of the sandbox.");
    else if (!strcmp(method, "CONNECT")) {
        if (!split_port(target, host, sizeof host, &port) || !port) answer(n, fd, 400, "CONNECT needs a host and a port.");
        else if ((far = dial(n, host, port, why, sizeof why)) >= 0) {
            static const char OK[] = "HTTP/1.1 200 Connection established\r\n\r\n";
            if (put_all(n, fd, OK, sizeof OK - 1) == 0) relay(n, fd, fd, far);
        }
    } else if (strncasecmp(target, "http://", 7)) answer(n, fd, 400, "The proxy of the sandbox needs a whole http:// address.");
    else {
        char *authority = xstrndup(target + 7, strcspn(target + 7, "/?#"));
        const char *path = target + 7 + strlen(authority);
        port = 80;
        if (!split_port(authority, host, sizeof host, &port)) answer(n, fd, 400, "This address has no usable host.");
        else if ((far = dial(n, host, port, why, sizeof why)) >= 0) {
            char *req = request_for_host(head, method, path, authority);
            if (put_all(n, far, req, strlen(req)) == 0) relay(n, fd, fd, far);
            free(req);
        }
        free(authority);
    }
    if (far >= 0) close(far);
    else if (why[0]) answer(n, fd, far == DIAL_REFUSED ? 403 : 502, why);
    free(line);
    free(head);
}

static void serve_socks(BoxNet *n, int fd) {
    unsigned char b[262], none = 0xff;
    char host[256], why[320] = "";
    if (get_exact(n, fd, b, 2) || b[0] != 5 || get_exact(n, fd, b + 2, b[1])) return;
    if (memchr(b + 2, 0, b[1])) none = 0;           /* no login */
    unsigned char hello[2] = { 5, none };
    if (put_all(n, fd, hello, 2) || none || get_exact(n, fd, b, 4) || b[0] != 5) return;
    unsigned char reply[10] = { 5, 0, 0, 1 };
    int cmd = b[1], type = b[3];
    if (type == 1) { if (get_exact(n, fd, b, 4)) return; inet_ntop(AF_INET, b, host, sizeof host); }
    else if (type == 4) { if (get_exact(n, fd, b, 16)) return; inet_ntop(AF_INET6, b, host, sizeof host); }
    else if (type == 3) {
        if (get_exact(n, fd, b, 1)) return;
        size_t l = b[0];
        if (get_exact(n, fd, host, l)) return;
        host[l] = 0;
        if (memchr(host, 0, l)) host[0] = 0;
    } else return;
    if (get_exact(n, fd, b, 2)) return;
    if (cmd != 1) {                                 /* CONNECT; no UDP, nothing that listens */
        reply[1] = 7;
        put_all(n, fd, reply, sizeof reply);
        return;
    }
    int far = dial(n, host, b[0] << 8 | b[1], why, sizeof why);
    reply[1] = far == DIAL_REFUSED ? 2 : far < 0 ? 4 : 0;
    if (put_all(n, fd, reply, sizeof reply) == 0 && far >= 0) relay(n, fd, fd, far);
    if (far >= 0) close(far);
}

/* ---- threads ---- */

typedef struct { BoxNet *n; int fd; } Conn;

static void *conn_main(void *arg) {
    Conn *k = arg;
    BoxNet *n = k->n;
    int fd = fd_set_up(k->fd);
    free(k);
    unsigned char first;
    if (ready(n, fd, POLLIN, NET_STEP_MS) && recv(fd, &first, 1, MSG_PEEK) == 1) {
        int own = first == 5 ? n->b.socks_port : n->b.http_port, far;
        if (own) {                                  /* the person's own proxy decides */
            if ((far = connect_home(n, own)) >= 0) { relay(n, fd, fd, far); close(far); }
            else {
                char why[120];
                snprintf(why, sizeof why, "your proxy on port %d (sandbox.network.%s) does not answer", own,
                         first == 5 ? "socksProxyPort" : "httpProxyPort");
                note_refused(n, "127.0.0.1", own, why);
                if (first != 5) answer(n, fd, 502, why);
            }
        } else if (first == 5) serve_socks(n, fd);
        else serve_http(n, fd);
    }
    close(fd);
    pthread_mutex_lock(&n->mx);
    n->conns--;
    pthread_mutex_unlock(&n->mx);
    unref(n);
    return NULL;
}

static int thread_start(void *(*run)(void *), void *arg) {
    pthread_attr_t a;
    pthread_t t;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 512 * 1024);
    int rc = pthread_create(&t, &a, run, arg);
    pthread_attr_destroy(&a);
    return rc;
}

/* The port that the step in the sandbox opened. */
static int take_listener(BoxNet *n) {
    char byte;
    union { struct cmsghdr h; char room[CMSG_SPACE(sizeof(int))]; } ctl;
    struct iovec io = { &byte, 1 };
    struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = ctl.room, .msg_controllen = sizeof ctl.room };
    struct pollfd p[2] = { { .fd = n->channel, .events = POLLIN }, { .fd = n->wake[0], .events = POLLIN } };
    while (poll(p, 2, -1) < 0) if (errno != EINTR) return -1;
    if (p[1].revents || recvmsg(n->channel, &m, 0) != 1) return -1;
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    if (!h || h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS || h->cmsg_len != CMSG_LEN(sizeof(int))) return -1;
    int fd, listens = 0;
    socklen_t l = sizeof listens;
    memcpy(&fd, CMSG_DATA(h), sizeof fd);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_ACCEPTCONN
    if (getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listens, &l) != 0 || !listens) { close(fd); return -1; }
#else
    (void)l; (void)listens;
#endif
    return send(n->channel, "+", 1, MSG_NOSIGNAL) == 1 ? fd : (close(fd), -1);
}

static void *net_main(void *arg) {
    BoxNet *n = arg;
    int fd = n->listener >= 0 ? n->listener : take_listener(n);
    n->listener = fd;
    if (fd >= 0) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    while (fd >= 0 && !is_over(n)) {
        struct pollfd p[2] = { { .fd = fd, .events = POLLIN }, { .fd = n->wake[0], .events = POLLIN } };
        if (poll(p, 2, -1) < 0) { if (errno == EINTR) continue; break; }
        if (p[1].revents) break;
        int c = accept(fd, NULL, NULL);
        if (c < 0) {
            if (errno == EMFILE || errno == ENFILE || errno == ENOMEM) msleep(50);
            else if (errno != EAGAIN && errno != EINTR && errno != ECONNABORTED) break;
            continue;
        }
        pthread_mutex_lock(&n->mx);
        int room = n->conns < NET_MAX_CONNS;
        if (room) { n->conns++; n->refs++; }
        pthread_mutex_unlock(&n->mx);
        Conn *k = room ? xmalloc(sizeof *k) : NULL;
        if (k) *k = (Conn){ n, c };
        if (!k || thread_start(conn_main, k) != 0) {
            close(c);
            free(k);
            if (room) {
                pthread_mutex_lock(&n->mx);
                n->conns--;
                n->refs--;                          /* never the last: this thread has one */
                pthread_mutex_unlock(&n->mx);
            }
        }
    }
    unref(n);
    return NULL;
}

BoxNet *boxnet_start(const Config *c, const BoxSettings *b, void *who, int *child, int *port) {
    int wake[2], pair[2] = { -1, -1 }, listener = -1;
    *child = -1;
    *port = 0;
    if (pipe(wake) != 0) return NULL;
    fcntl(wake[0], F_SETFD, FD_CLOEXEC);
    fcntl(wake[1], F_SETFD, FD_CLOEXEC);
#ifdef __linux__
    int ok = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0;
#else
    struct sockaddr_in a = { .sin_family = AF_INET };
    socklen_t l = sizeof a;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    listener = fd_set_up(socket(AF_INET, SOCK_STREAM, 0));
    int ok = listener >= 0 && bind(listener, (struct sockaddr *)&a, sizeof a) == 0 && listen(listener, 128) == 0 &&
             getsockname(listener, (struct sockaddr *)&a, &l) == 0;
    if (ok) *port = ntohs(a.sin_port);
#endif
    BoxNet *n = xcalloc(1, sizeof *n);
    pthread_mutex_init(&n->mx, NULL);
    pthread_mutex_init(&n->ask_mx, NULL);
    pthread_cond_init(&n->cv, NULL);
    n->refs = 2;                                    /* whoever started it, and the thread */
    n->wake[0] = wake[0];
    n->wake[1] = wake[1];
    n->channel = pair[0];
    n->listener = listener;
    n->c = xcalloc(1, sizeof *n->c);
    n->c->perm_allow = c->perm_allow;
    n->c->perm_deny = c->perm_deny;
    n->b = *b;
    n->who = who;
    if (ok && thread_start(net_main, n) == 0) {
        *child = pair[1];
        return n;
    }
    if (pair[1] >= 0) close(pair[1]);
    close(wake[1]);
    n->refs = 1;
    unref(n);
    return NULL;
}

void boxnet_end(BoxNet *n) {
    if (!n) return;
    pthread_mutex_lock(&n->mx);
    __atomic_store_n(&n->over, 1, __ATOMIC_RELEASE);
    close(n->wake[1]);                              /* wakes them all */
    while (n->asks) pthread_cond_wait(&n->cv, &n->mx);      /* who asks may go away after this */
    pthread_mutex_unlock(&n->mx);
    unref(n);
}

/* ---- the steps in the sandbox ---- */

static void to_proxy(int port) {
    char at[64];
    snprintf(at, sizeof at, "http://127.0.0.1:%d", port);
    for (int i = 0; BOXNET_TO_PROXY[i]; i++) setenv(BOXNET_TO_PROXY[i], at, 1);
    setenv("NO_PROXY", BOXNET_NO_PROXY, 1);
    setenv("no_proxy", BOXNET_NO_PROXY, 1);
    setenv("FDX_SANDBOX_PROXY", at + 7, 1);
    char self[PATH_MAX];
    if (getenv("GIT_SSH_COMMAND") || getenv("GIT_SSH") || self_exe_path(self, sizeof self) != 0 || strpbrk(self, "%'\"\\ ")) return;
    char *ssh = xstrdupf("ssh -o ProxyCommand='%s --sandbox-connect %%h %%p'", self);
    setenv("GIT_SSH_COMMAND", ssh, 1);
    free(ssh);
}

/* 0, or the command has no proxy: then it has no network at all. */
static int hand_over(void) {
    struct sockaddr_in a = { .sin_family = AF_INET };
    socklen_t l = sizeof a;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 128) != 0 ||
        getsockname(fd, (struct sockaddr *)&a, &l) != 0) return -1;
    char byte = '+';
    union { struct cmsghdr h; char room[CMSG_SPACE(sizeof(int))]; } ctl;
    memset(&ctl, 0, sizeof ctl);
    struct iovec io = { &byte, 1 };
    struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = ctl.room, .msg_controllen = sizeof ctl.room };
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &fd, sizeof fd);
    if (sendmsg(CHANNEL, &m, MSG_NOSIGNAL) != 1 || !ready(NULL, CHANNEL, POLLIN, NET_STEP_MS) ||
        recv(CHANNEL, &byte, 1, 0) != 1) return -1;
    close(fd);                                      /* the one outside is the only one left */
    to_proxy(ntohs(a.sin_port));
    return 0;
}

static int connect_main(const char *host, const char *port) {
    char where[64], text[256];
    int at = 0;
    const char *v = getenv("FDX_SANDBOX_PROXY");
    snprintf(text, sizeof text, "%s", v ? v : "");
    if (!split_port(text, where, sizeof where, &at) || !at || strcmp(where, "127.0.0.1") || port_parse(port) < 0) {
        fprintf(stderr, "fdx: there is no proxy of a sandbox here\n");
        return 1;
    }
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((unsigned short)at) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    char *req = xstrdupf(strchr(host, ':') ? "CONNECT [%s]:%s HTTP/1.1\r\n\r\n" : "CONNECT %s:%s HTTP/1.1\r\n\r\n", host, port);
    size_t len = 0;
    char *said = NULL;
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) != 0 || put_all(NULL, fd, req, strlen(req)) != 0) {
        fprintf(stderr, "fdx: the proxy of the sandbox does not answer\n");
    } else {
        /* no limit: a person may be asked */
        struct pollfd p = { .fd = fd, .events = POLLIN };
        while (poll(&p, 1, -1) < 0 && errno == EINTR) {}
        said = get_head(NULL, fd, &len);
    }
    free(req);
    int ok = said && !strncmp(said, "HTTP/1.1 200", 12);
    if (ok) relay(NULL, 0, 1, fd_set_up(fd));
    else if (said) {
        ssize_t r = recv(fd, text, sizeof text - 1, 0);
        text[r > 0 ? r : 0] = 0;
        fprintf(stderr, "fdx: %s", text);
    }
    free(said);
    if (fd >= 0) close(fd);
    return ok ? 0 : 1;
}

int boxnet_main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "--sandbox-connect")) return connect_main(argv[2], argv[3]);
    if (argc < 4 || strcmp(argv[1], "--sandbox-net") || strcmp(argv[2], "--")) return -1;
    struct stat st;
    if (fstat(CHANNEL, &st) != 0 || !S_ISSOCK(st.st_mode)) return -1;
    if (hand_over() != 0) {
        fprintf(stderr, "fdx: the proxy of the sandbox cannot be reached; the command has no network\n");
        for (int i = 0; BOXNET_TO_PROXY[i]; i++) unsetenv(BOXNET_TO_PROXY[i]);
    }
    close(CHANNEL);
    execv(argv[3], argv + 3);
    fprintf(stderr, "fdx: %s cannot be run: %s\n", argv[3], strerror(errno));
    return 126;
}
