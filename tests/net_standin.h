/* A web server on this computer for the tests of the sandbox's proxy, and
 * names that lead to it without any DNS. No test here uses a network. */
#ifndef NET_STANDIN_H
#define NET_STANDIN_H
#include <arpa/inet.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

static int standin_port, standin_hits;
static char standin_last[2000];         /* the last request */

/* "/to?URL" redirects there, all else says HELLO and the Host line */
static void *standin_main(void *arg) {
    int l = *(int *)arg;
    for (;;) {
        int c = accept(l, NULL, NULL);
        if (c < 0) return NULL;
        size_t n = 0;
        ssize_t r;
        char buf[2000], out[900], to[500] = "", host[200] = "?";
        while (n < sizeof buf - 1 && (r = recv(c, buf + n, sizeof buf - 1 - n, 0)) > 0) {
            n += (size_t)r;
            buf[n] = 0;
            if (strstr(buf, "\r\n\r\n")) break;
        }
        buf[n] = 0;
        if (n) {
            snprintf(standin_last, sizeof standin_last, "%s", buf);
            __atomic_add_fetch(&standin_hits, 1, __ATOMIC_SEQ_CST);
            const char *h = strcasestr(buf, "\r\nHost: ");
            if (h) sscanf(h + 8, "%199[^\r]", host);
            int len;
            if (sscanf(buf, "GET /to?%499s", to) == 1)
                len = snprintf(out, sizeof out, "HTTP/1.1 302 Found\r\nLocation: %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", to);
            else
                len = snprintf(out, sizeof out, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\nConnection: close\r\n\r\nHELLO %s\n", strlen(host) + 7, host);
            if (send(c, out, (size_t)len, MSG_NOSIGNAL) < 0) n = 0;
        }
        close(c);
    }
}

static void standin_start(void) {
    static int l;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t n = sizeof a;
    pthread_t t;
    l = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 16) || getsockname(l, (struct sockaddr *)&a, &n) ||
        pthread_create(&t, NULL, standin_main, &l)) { perror("stand-in"); _exit(1); }
    pthread_detach(t);
    standin_port = ntohs(a.sin_port);
}

static int looked_up;
static const char *standin_name(const char *host) {
    static const struct { const char *name, *ip; } T[] = {
        { "good.test", "127.0.0.1" }, { "api.good.test", "127.0.0.1" }, { "evil.test", "127.0.0.1" },
        { "asked.test", "127.0.0.1" }, { "inside.test", "10.1.2.3" }, { "meta.test", "169.254.169.254" },
        { "six.test", "::ffff:127.0.0.1" }, { "local6.test", "fd00::1" }, { "company-proxy.test", "127.0.0.1" }, { NULL, NULL } };
    looked_up++;
    for (int i = 0; T[i].name; i++) if (!strcmp(T[i].name, host)) return T[i].ip;
    return strspn(host, "0123456789.:abcdef") == strlen(host) || !strcmp(host, "localhost") ? host : "";
}
#endif
