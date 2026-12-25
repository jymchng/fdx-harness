/* fdx - mcp_login.c: see mcp_login.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mcp_login.h"
#include "trust.h"
#include "util.h"
#include "agent/mcp_http.h"
#include "agent/mcp_oauth.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define WAIT_MS   300000
#define CLIENTS   8                /* a browser opens connections that it may never use */

static volatile int STOP;
static void on_int(int sig) { STOP = 1; }

/* The server that a name means, as a session of the project has it, or NULL with
 * the reason. */
static const McpServerCfg *find(McpSet *set, const char *project, const char *name, char *said, size_t n) {
    char want[64], have[64], *shown = utf8_visible(name);
    const McpServerCfg *c = NULL;
    mcp_sanitize_name(name, want, sizeof want);
    mcp_config_load(set, project);
    for (int i = 0; i < set->n && !c; i++) {
        mcp_sanitize_name(set->srv[i].cfg.name, have, sizeof have);
        if (!strcmp(set->srv[i].cfg.name, name) || !strcmp(have, want)) c = &set->srv[i].cfg;
    }
    const char *why = !c ? "there is no such server; `fdx mcp list` shows all"
        : c->unusable ? c->problem
        : !c->url ? "it is started as a command, and needs no sign-in"
        : c->blocked ? "it is blocked by the settings (allowedMcpServers or deniedMcpServers)"
        : c->rejected ? "you said no to it; `fdx mcp reset-project-choices` asks again"
        : c->pending ? "nobody has approved it yet: start fdx here and answer the question"
        : c->project && !trust_is_trusted(project) ? "it comes with this folder, which you have not trusted" : NULL;
    if (why) snprintf(said, n, "MCP server '%.64s': %s", shown, why);
    free(shown);
    return why ? NULL : c;
}

int sign_in_listen(int port, int *got, char *said, size_t n) {
    struct sockaddr_in a;
    socklen_t len = sizeof a;
    int one = 1, fd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((unsigned short)port);
    if (fd >= 0) {
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, (struct sockaddr *)&a, sizeof a) == 0 && listen(fd, CLIENTS) == 0 &&
            getsockname(fd, (struct sockaddr *)&a, &len) == 0) {
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
            *got = ntohs(a.sin_port);
            return fd;
        }
    }
    if (errno == EADDRINUSE)
        snprintf(said, n, "OAuth callback port %d is already in use - another process may be holding it. "
                 "Run `lsof -ti:%d -sTCP:LISTEN` to find it.", port, port);
    else snprintf(said, n, "the listener for the answer could not be opened: %s", strerror(errno));
    if (fd >= 0) close(fd);
    return -1;
}

int mcp_has_browser(void) {
    static const char *const SSH[] = { "SSH_CONNECTION", "SSH_CLIENT", "SSH_TTY", NULL };
    for (int i = 0; SSH[i]; i++) if (getenv(SSH[i])) return 0;
#ifdef __APPLE__
    return 1;
#else
    const char *x = getenv("DISPLAY"), *w = getenv("WAYLAND_DISPLAY"), *b = getenv("BROWSER");
    return (x && *x) || (w && *w) || (b && *b);
#endif
}

/* No shell sees the address. The browser may stay in the foreground of its
 * process and outlive fdx. 0 = it was started. */
int mcp_open_browser(const char *url) {
    const char *own = getenv("BROWSER");
#ifdef __APPLE__
    const char *usual = "open";
#else
    const char *usual = "xdg-open";
#endif
    int tell[2];
    if (pipe(tell) != 0) return -1;
    fcntl(tell[0], F_SETFD, FD_CLOEXEC);
    fcntl(tell[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        signal(SIGINT, SIG_DFL);
        if (fork() != 0) _exit(0);
        int null = open("/dev/null", O_RDWR);
        for (int i = 0; i < 3; i++) dup2(null, i);
        if (own && *own) execlp(own, own, url, (char *)NULL);
        execlp(usual, usual, url, (char *)NULL);
        (void)!write(tell[1], "x", 1);
        _exit(127);
    }
    close(tell[1]);
    char c;
    ssize_t failed = -1;
    if (pid > 0) {
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        do failed = read(tell[0], &c, 1); while (failed < 0 && errno == EINTR);
    }
    close(tell[0]);
    return failed == 0 ? 0 : -1;
}

static void send_page(int fd, const char *page, int n) {
    if (n > 0) (void)!send(fd, page, (size_t)n,
#ifdef MSG_NOSIGNAL
                           MSG_NOSIGNAL
#else
                           0
#endif
                           );
}

/* go: the browser is sent there instead of seeing `text`. */
static void answer_page(int fd, int status, const char *text, const char *go) {
    char page[1000];
    if (go) {
        int n = snprintf(page, sizeof page, "HTTP/1.1 303 See Other\r\nLocation: %s\r\nContent-Length: 0\r\n"
                         "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n\r\n", go);
        send_page(fd, page, n);
        return;
    }
    int n = snprintf(page, sizeof page, "HTTP/1.1 %d %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n\r\n%s",
                     status, status == 200 ? "OK" : status == 404 ? "Not Found" : "Bad Request", strlen(text), text);
    send_page(fd, page, n);
}

typedef struct { int fd; char in[8192]; size_t n; } Client;

/* A request that is complete goes to w->answer; its outcome is that one's. */
static int client_reads(Client *c, const SignInWait *w, char *said, size_t n) {
    ssize_t got = recv(c->fd, c->in + c->n, sizeof c->in - 1 - c->n, 0);
    if (got < 0 && (errno == EINTR || errno == EAGAIN)) return 1;
    if (got > 0) c->n += (size_t)got;
    c->in[c->n] = 0;
    char *end = strpbrk(c->in, "\r\n");
    int rc = 1;
    if (got > 0 && !end && c->n < sizeof c->in - 1) return 1;
    if (end) {
        *end = 0;
        char *path = !strncmp(c->in, "GET ", 4) ? c->in + 4 : NULL, *stop = path ? strchr(path, ' ') : NULL;
        if (stop) *stop = 0;
        if (!path || strncmp(path, "/callback?", 10)) answer_page(c->fd, 404, "<p>Nothing is here.</p>", NULL);
        else {
            rc = w->answer(w->ctx, path, said, n);
            answer_page(c->fd, rc ? 400 : 200, rc == 0
                        ? "<title>fdx</title><p>fdx has the answer. You can close this window and go back to the terminal.</p>"
                        : rc > 0 ? "<title>fdx</title><p>This answer is not of the sign-in that fdx waits for.</p>"
                                 : "<title>fdx</title><p>The sign-in did not work. The terminal says why.</p>",
                        rc == 0 ? w->done_url : NULL);
            if (rc > 0) fprintf(w->out, "%s; still waiting.\n", said);
        }
    }
    close(c->fd);
    memset(c, 0, sizeof *c);
    c->fd = -1;
    return rc;
}

int sign_in_wait(int lfd, const SignInWait *w, int typed, char *said, size_t n) {
    Client v[CLIENTS];
    for (int i = 0; i < CLIENTS; i++) { v[i].fd = -1; v[i].n = 0; }
    struct termios was, now;
    int tty = typed && tcgetattr(STDIN_FILENO, &was) == 0, rc = 1;
    if (tty) {                              /* a line of the terminal has a limit that an address may exceed */
        now = was;
        now.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        now.c_cc[VMIN] = 1;
        now.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &now);
    }
    Sb line; sb_init(&line);
    int64_t deadline = now_ms() + w->wait_ms;
    said[0] = 0;
    while (rc == 1 && !STOP && now_ms() < deadline) {
        struct pollfd p[CLIENTS + 2];
        p[0] = (struct pollfd){ .fd = lfd, .events = POLLIN };
        p[1] = (struct pollfd){ .fd = typed ? STDIN_FILENO : -1, .events = POLLIN };
        for (int i = 0; i < CLIENTS; i++) p[i + 2] = (struct pollfd){ .fd = v[i].fd, .events = POLLIN };
        if (poll(p, CLIENTS + 2, 200) <= 0) continue;
        for (int i = 0; i < CLIENTS && rc == 1; i++)
            if (v[i].fd >= 0 && p[i + 2].revents) rc = client_reads(&v[i], w, said, n);
        if (rc == 1 && p[1].revents) {
            char buf[1024];
            ssize_t got = read(STDIN_FILENO, buf, sizeof buf);
            if (got == 0 || (got < 0 && errno != EINTR && errno != EAGAIN)) typed = 0;
            for (ssize_t i = 0; i < got && rc == 1; i++) {
                char ch = buf[i];
                if (ch == '\n' || ch == '\r') {
                    if (tty) fprintf(w->out, "\n");
                    if (line.len) rc = w->answer(w->ctx, line.s, said, n);
                    if (line.len && rc > 0) {
                        size_t end = strlen(said);
                        fprintf(w->out, "%s%s\n%s", said, end && said[end - 1] == '.' ? "" : ".", w->again);
                    }
                    if (line.s) memset(line.s, 0, line.len);
                    sb_clear(&line);
                } else if (ch == 0x7f || ch == 8) {
                    if (line.len) { line.s[--line.len] = 0; if (tty) fprintf(w->out, "\b \b"); }
                } else if ((unsigned char)ch > 0x20 && line.len < 16384) {
                    sb_addch(&line, ch);
                    if (tty) fputc(ch, w->out);
                }
            }
            fflush(w->out);
        }
        if (rc == 1 && p[0].revents) {
            int fd = accept(lfd, NULL, NULL), at = 0;
            while (at < CLIENTS - 1 && v[at].fd >= 0) at++;
            if (fd >= 0) {
                if (v[at].fd >= 0) close(v[at].fd);
                fcntl(fd, F_SETFD, FD_CLOEXEC);
                fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
                int one = 1;
                setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
                v[at].fd = fd;
                v[at].n = 0;
            }
        }
    }
    if (rc == 1) {
        snprintf(said, n, STOP ? "the sign-in was cancelled" : "nobody answered within %d minutes", w->wait_ms / 60000);
        rc = -1;
    }
    for (int i = 0; i < CLIENTS; i++) if (v[i].fd >= 0) close(v[i].fd);
    if (line.s) memset(line.s, 0, line.len);
    sb_free(&line);
    if (tty) { tcsetattr(STDIN_FILENO, TCSANOW, &was); fprintf(w->out, "\n"); }
    return rc;
}

void sign_in_show(FILE *out, const char *url) {
    int link = isatty(fileno(out));
    fprintf(out, link ? "\033]8;;%s\033\\%s\033]8;;\033\\\n\n" : "%s%s\n\n", link ? url : "", url);
}

static struct sigaction INT_WAS;

volatile int *sign_in_start(void) {
    struct sigaction now;
    memset(&now, 0, sizeof now);
    now.sa_handler = on_int;
    sigemptyset(&now.sa_mask);
    STOP = 0;
    sigaction(SIGINT, &now, &INT_WAS);
    return &STOP;
}

void sign_in_end(void) { sigaction(SIGINT, &INT_WAS, NULL); }

typedef struct { const McpSignIn *in; char *code; } McpAnswer;

static int take_answer(void *ctx, const char *text, char *said, size_t n) {
    McpAnswer *a = ctx;
    return mcp_oauth_answer(a->in, text, &a->code, said, n);
}

static int sign_in(const McpServerCfg *c, const char *shown, int no_browser, char *said, size_t n) {
    for (int i = 0; i < c->nheaders; i++)
        if (!strncasecmp(c->headers[i], "authorization:", 14)) {
            snprintf(said, n, "MCP server '%s' has an Authorization header in its entry, which is used instead of a sign-in; "
                     "take it out first", shown);
            return 1;
        }
    int typed = isatty(STDIN_FILENO) || no_browser, browser = !no_browser && mcp_has_browser();
    if (!typed && !browser) {
        snprintf(said, n, "there is no browser here, and no terminal to paste the answer into; "
                 "over SSH connect with `ssh -t`");
        return 1;
    }
    const char *fixed = getenv("MCP_OAUTH_CALLBACK_PORT");
    int port = (int)j_as_long(j_obj_get(j_obj_get(c->written, "oauth"), "callbackPort"), fixed ? atoi(fixed) : 0);
    char why[700] = "";
    int lfd = port < 0 || port > 65535 ? -1 : sign_in_listen(port, &port, why, sizeof why);
    if (lfd < 0) {
        snprintf(said, n, "%s", why[0] ? why : "MCP_OAUTH_CALLBACK_PORT is not a port");
        return 1;
    }
    char *origin = mcp_http_origin(c->url), *code = NULL;
    printf("Signing in to MCP server '%s' (%s) ...\n", shown, origin);
    fflush(stdout);
    McpSignIn in;
    int rc = mcp_oauth_begin(&in, c, port, &STOP, why, sizeof why);
    if (rc == 0) {
        int opened = browser && mcp_open_browser(in.url) == 0;
        printf(opened ? "\nYour browser opens to sign in. If it does not, open this address yourself:\n\n"
                      : "\nOpen this address in a browser to sign in:\n\n");
        sign_in_show(stdout, in.url);
        if (typed) printf("If the browser cannot reach fdx afterwards, copy the whole address from its address bar "
                          "(it begins with %s) and paste it here:\n> ", in.redirect);
        fflush(stdout);
        McpAnswer got = { &in, NULL };
        SignInWait w = { take_answer, &got, "Paste the whole address:\n> ", NULL, stdout, WAIT_MS };
        rc = sign_in_wait(lfd, &w, typed, why, sizeof why);
        code = got.code;
    }
    close(lfd);
    if (rc == 0) rc = mcp_oauth_finish(&in, code, &STOP, why, sizeof why);
    if (code) { memset(code, 0, strlen(code)); free(code); }
    mcp_oauth_end(&in);
    if (rc == 0) snprintf(said, n, "Signed in to MCP server '%s' (%s).", shown, origin);
    else snprintf(said, n, "Couldn't complete authentication for \"%s\": %s", shown,
                  STOP ? "the sign-in was cancelled" : why);
    free(origin);
    return rc ? 1 : 0;
}

int mcp_login(const char *project, const char *name, int no_browser, char *said, size_t n) {
    McpSet *set = mcp_set_new();
    const McpServerCfg *c = find(set, project, name, said, n);
    int rc = 1;
    if (c) {
        sign_in_start();
        char *shown = utf8_visible(c->name);        /* a repository can have chosen it */
        rc = sign_in(c, shown, no_browser, said, n);
        free(shown);
        sign_in_end();
        fflush(stdout);
    }
    mcp_set_free(set);
    return rc;
}

int mcp_logout(const char *project, const char *name, char *said, size_t n) {
    McpSet *set = mcp_set_new();
    const McpServerCfg *c = find(set, project, name, said, n);
    int rc = 1;
    if (c) {
        char note[400], *shown = utf8_visible(c->name);
        int out = mcp_oauth_logout(c, 0, note, sizeof note);
        rc = out < 0;
        if (out < 0) snprintf(said, n, "Couldn't remove the saved sign-in for \"%s\"", shown);
        else if (out) snprintf(said, n, "There is no saved sign-in for MCP server '%s'.", shown);
        else snprintf(said, n, "Signed out of MCP server '%s'.%s%.300s%s", shown,
                      *note ? " The authorization server did not confirm it: " : "", note, *note ? "." : "");
        free(shown);
    }
    mcp_set_free(set);
    return rc;
}
