/* fdx - tests/test_tools_exec.c
 * tool_run_command: throughput, output cap, background children, timeout,
 * cancel, exit codes, descriptor hygiene. tool_search_content: project root
 * other than the process cwd. Time bounds are generous for loaded CI hosts. */
#include "../src/agent/bash.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

#define CAP (256 * 1024)
#define NOTICE "\n(truncated: first "

/* The name server of these tests: no lookup leaves the machine. Takes the
 * place of the C library's function in this program. */
static const struct { const char *name, *addr[3]; } HOSTS[] = {
    { "example.com",     { "93.184.216.34", "2606:2800:220:1::1" } },
    { "www.example.com", { "93.184.216.34" } },
    { "other.example",   { "93.184.216.35" } },
    { "inside.example",  { "10.1.2.3" } },
    { "inside6.example", { "fd00::1" } },
    { "mapped.example",  { "::ffff:127.0.0.1" } },
    { "mixed.example",   { "93.184.216.34", "127.0.0.1" } },
};

int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                struct addrinfo **res) {
    (void)service; (void)hints;
    *res = NULL;
    for (size_t i = 0; i < sizeof HOSTS / sizeof HOSTS[0]; i++) {
        if (!node || strcmp(node, HOSTS[i].name)) continue;
        struct addrinfo **tail = res;
        for (int k = 0; k < 3 && HOSTS[i].addr[k]; k++) {
            struct addrinfo *r = xcalloc(1, sizeof *r);
            struct sockaddr_storage *sa = xcalloc(1, sizeof *sa);
            int v6 = strchr(HOSTS[i].addr[k], ':') != NULL;
            r->ai_family = sa->ss_family = v6 ? AF_INET6 : AF_INET;
            inet_pton(r->ai_family, HOSTS[i].addr[k],
                      v6 ? (void *)&((struct sockaddr_in6 *)(void *)sa)->sin6_addr
                         : (void *)&((struct sockaddr_in *)(void *)sa)->sin_addr);
            r->ai_addr = (struct sockaddr *)(void *)sa;
            r->ai_addrlen = v6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in);
            *tail = r;
            tail = &r->ai_next;
        }
        return 0;
    }
    return EAI_NONAME;
}

void freeaddrinfo(struct addrinfo *r) {
    while (r) {
        struct addrinfo *next = r->ai_next;
        free(r->ai_addr);
        free(r);
        r = next;
    }
}

static char dir[] = "/tmp/fdx-test-exec-XXXXXX";

static ToolResult run(const char *cmd, int timeout_s, volatile int *cancel,
                      int *code, int64_t *ms) {
    int64_t t0 = now_ms();
    ToolResult t = tool_run_command(dir, cmd, timeout_s, cancel, code);
    *ms = now_ms() - t0;
    return t;
}

static int count_fds(void) {
    DIR *d = opendir("/dev/fd");
    if (!d) return -1;
    int n = 0;
    while (readdir(d)) n++;
    closedir(d);
    return n;
}

static long read_pid(const char *name) {
    char path[256];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    char *data = NULL; size_t len = 0;
    if (fs_read_file(path, &data, &len) != 0) return -1;
    long pid = atol(data);
    free(data);
    return pid > 1 ? pid : -1;
}

/* a killed orphan may linger as a zombie until init reaps it */
static int gone(long pid) {
    for (int i = 0; i < 100; i++) {
        if (kill((pid_t)pid, 0) != 0 && errno == ESRCH) return 1;
        char path[64], line[256];
        snprintf(path, sizeof path, "/proc/%ld/stat", pid);
        FILE *f = fopen(path, "r");
        if (f) {
            char *ok = fgets(line, sizeof line, f);
            char *paren = ok ? strrchr(line, ')') : NULL;
            fclose(f);
            if (paren && paren[1] == ' ' && paren[2] == 'Z') return 1;
        }
        msleep(20);
    }
    return 0;
}

static volatile int cancel_flag;
static void *cancel_later(void *arg) {
    (void)arg;
    msleep(300);
    cancel_flag = 1;
    return NULL;
}

static void test_output(void) {
    int code; int64_t ms;
    ToolResult t = run("head -c 4000000 /dev/zero | tr '\\0' a", 60, NULL, &code, &ms);
    CHECK(t.ok && code == 0 && !t.err);
    CHECK(ms < 3000);
    char *note = t.out ? strstr(t.out, NOTICE) : NULL;
    CHECK(note && note - t.out == CAP);
    CHECK(note && strstr(note, "of 4000000 output bytes"));
    tr_free(&t);

    t = run("head -c 262143 /dev/zero | tr '\\0' a", 60, NULL, &code, &ms);
    CHECK(t.ok && t.out && strlen(t.out) == CAP - 1);
    tr_free(&t);
    t = run("head -c 262144 /dev/zero | tr '\\0' a", 60, NULL, &code, &ms);
    CHECK(t.ok && t.out && strlen(t.out) == CAP);
    tr_free(&t);
    t = run("head -c 262145 /dev/zero | tr '\\0' a", 60, NULL, &code, &ms);
    note = t.out ? strstr(t.out, NOTICE) : NULL;
    CHECK(t.ok && note && note - t.out == CAP);
    tr_free(&t);
}

static void test_status(void) {
    int code; int64_t ms;
    ToolResult t = run("echo out; echo err >&2; exit 7", 60, NULL, &code, &ms);
    CHECK(!t.ok && code == 7 && t.code == 7);
    CHECK(t.out && strcmp(t.out, "out\nerr\n") == 0);
    CHECK(t.err && strcmp(t.err, "exit 7") == 0);
    tr_free(&t);
    t = run("true", 60, NULL, &code, &ms);
    CHECK(t.ok && code == 0 && !t.err && (!t.out || !*t.out));
    tr_free(&t);
    t = run("kill -TERM $$", 60, NULL, &code, &ms);
    CHECK(!t.ok && code == 128 + SIGTERM);
    tr_free(&t);
    /* output closed early: the tool still waits for the exit status */
    t = run("echo x; exec >&- 2>&-; sleep 0.3; exit 3", 60, NULL, &code, &ms);
    CHECK(code == 3 && ms >= 290 && t.out && strcmp(t.out, "x\n") == 0);
    tr_free(&t);
}

static void test_background(void) {
    int code; int64_t ms;
    ToolResult t = run("sleep 20 & echo $! > bg; echo done", 60, NULL, &code, &ms);
    CHECK(t.ok && code == 0 && ms < 2000);
    CHECK(t.out && strcmp(t.out, "done\n") == 0);
    tr_free(&t);
    long pid = read_pid("bg");
    CHECK(pid > 0 && !kill((pid_t)pid, 0));
    if (pid > 0) kill((pid_t)pid, SIGKILL);

    /* a child that keeps writing neither blocks the tool nor dies of SIGPIPE */
    t = run("(i=0; while [ $i -lt 10 ]; do echo tick; sleep 0.1; i=$((i+1)); done;"
            " echo yes > survived) & echo done", 60, NULL, &code, &ms);
    CHECK(t.ok && ms < 900);
    CHECK(t.out && strstr(t.out, "done\n"));
    tr_free(&t);
    char path[256];
    snprintf(path, sizeof path, "%s/survived", dir);
    for (int i = 0; i < 200 && !fs_exists(path); i++) msleep(50);
    CHECK(fs_exists(path));

    /* a flooding background child is bounded by the grace period */
    t = run("yes & echo $! > bg2", 60, NULL, &code, &ms);
    pid = read_pid("bg2");
    if (pid > 0) kill((pid_t)pid, SIGKILL);
    CHECK(pid > 0 && t.ok && ms < 2000);
    tr_free(&t);
}

/* It writes without end, but not 5 GB in a second as a fast `yes` can: that
 * is a limit of its own. */
#define FLOOD "while :; do echo yes, and once more, as long as nobody stops it; done"

static void test_kill(void) {
    int code; int64_t ms;
    /* the inner sleep belongs to the group: it must die with the shell */
    ToolResult t = run("sleep 60 & echo $! > k1; " FLOOD, 1, NULL, &code, &ms);
    if (code != 128 + SIGKILL || ms < 1000) fprintf(stderr, "ended after %lld ms: %s\n", (long long)ms, t.err ? t.err : "");
    CHECK(!t.ok && t.err && strcmp(t.err, "command timed out") == 0);
    CHECK(code == 128 + SIGKILL && ms >= 1000 && ms < 4000);
    CHECK(t.out && strstr(t.out, NOTICE));
    tr_free(&t);
    long pid = read_pid("k1");
    CHECK(pid > 0 && gone(pid));

    pthread_t th;
    cancel_flag = 0;
    pthread_create(&th, NULL, cancel_later, NULL);
    t = run("sleep 60 & echo $! > k2; " FLOOD, 60, &cancel_flag, &code, &ms);
    pthread_join(th, NULL);
    CHECK(!t.ok && t.err && strcmp(t.err, "command cancelled") == 0);
    if (t.err && strcmp(t.err, "command cancelled")) fprintf(stderr, "ended after %lld ms: %s\n", (long long)ms, t.err);
    CHECK(code == 128 + SIGKILL && ms < 3000);
    tr_free(&t);
    pid = read_pid("k2");
    CHECK(pid > 0 && gone(pid));

    /* cancelled before the start: returns at once, nothing runs to the end */
    cancel_flag = 1;
    t = run("sleep 30", 60, &cancel_flag, &code, &ms);
    CHECK(!t.ok && ms < 2000);
    tr_free(&t);
}

static void test_fds(void) {
    int code; int64_t ms;
    int before = count_fds();
    for (int i = 0; i < 200; i++) {
        ToolResult t = run(i % 20 ? "echo hi" : "sleep 0.3 & echo hi", 60, NULL, &code, &ms);
        CHECK(t.ok && t.out && strcmp(t.out, "hi\n") == 0);
        tr_free(&t);
    }
    /* discarding threads close their pipe when the background child ends */
    for (int i = 0; i < 100 && count_fds() > before; i++) msleep(50);
    CHECK(count_fds() == before);
}

static void test_search(void) {
    char path[256], out[256];
    snprintf(path, sizeof path, "%s/proj/src", dir);
    CHECK(fs_mkdir_p(path) == 0);
    snprintf(path, sizeof path, "%s/proj/src/a.txt", dir);
    CHECK(fs_write_file(path, "one\nneedle_here\n", 16) == 0);
    snprintf(out, sizeof out, "%s/outside.txt", dir);
    CHECK(fs_write_file(out, "needle_outside\n", 15) == 0);
    snprintf(path, sizeof path, "%s/proj/link.txt", dir);
    CHECK(symlink(out, path) == 0);
    snprintf(path, sizeof path, "%s/proj/fifo", dir);
    CHECK(mkfifo(path, 0600) == 0);

    snprintf(path, sizeof path, "%s/proj", dir);
    CHECK(chdir("/") == 0);
    int n = 0;
    ToolResult t = tool_search_content(path, "NEEDLE_", &n);
    CHECK(t.ok && n == 1);
    CHECK(t.out && strcmp(t.out, "src/a.txt:2: needle_here\n") == 0);
    tr_free(&t);
}

/* A stand-in curl on PATH prints its last argument: the address arrives whole,
 * whatever its length and quotes. The command was once cut at 4 KB. */
/* An argument of a git tool is a name, not shell text; a link that leads
 * nowhere is not a way out of the project. */
static void test_arguments(void) {
    char mark[256], link[256], outside[256], cmd[1200];
    snprintf(mark, sizeof mark, "%s/marker", dir);
    snprintf(link, sizeof link, "%s/dangling", dir);
    snprintf(outside, sizeof outside, "%s-outside", dir);
    snprintf(cmd, sizeof cmd, "cd %s && git init -q . && git config user.name t && "
             "git config user.email t@localhost && echo a > 'a b.txt' && echo c > c.txt", dir);
    CHECK(system(cmd) == 0);
    static const char *const SUBS[] = { "add", "commit", "checkout" };
    static const char *const TRICKS[] = { "x; touch marker", "x$(touch marker)", "x`touch marker`",
                                          "x\ntouch marker", "x' ; touch marker ; '", "x\\\"; touch marker; \"" };
    for (size_t i = 0; i < 3; i++)
        for (size_t k = 0; k < sizeof TRICKS / sizeof TRICKS[0]; k++) {
            ToolResult t = tool_git_ext(dir, SUBS[i], TRICKS[k]);
            tr_free(&t);
            CHECK(access(mark, F_OK) != 0);
            unlink(mark);
        }
    ToolResult t = tool_git_ext(dir, "add", "a b.txt");
    CHECK(t.ok); tr_free(&t);
    t = tool_git_ext(dir, "add", "c.txt a*");
    CHECK(t.ok); tr_free(&t);
    t = tool_git_ext(dir, "commit", "costs $5 \"today\"");
    CHECK(t.ok); tr_free(&t);
    snprintf(cmd, sizeof cmd, "cd %s && git log --format=%%s | grep -qF 'costs $5 \"today\"' && "
             "test \"$(git ls-files | wc -l)\" -eq 2", dir);
    CHECK(system(cmd) == 0);

    CHECK(symlink(outside, link) == 0);
    static const char *const LINKED[] = { "dangling", "dangling/x", "./dangling" };
    for (size_t i = 0; i < 3; i++) {
        t = tool_write_file(dir, LINKED[i], "x");
        CHECK(!t.ok); tr_free(&t);
        t = tool_create_file(dir, LINKED[i], "x");
        CHECK(!t.ok); tr_free(&t);
        CHECK(access(outside, F_OK) != 0);
        unlink(outside);
    }
}

static void test_web_long(void) {
    char bin[] = "/tmp/fdx-test-curl-XXXXXX";
    CHECK(mkdtemp(bin) != NULL);
    char *curl = path_join(bin, "curl"), *old = xstrdup(getenv("PATH"));
    const char *sh = "#!/bin/sh\nfor a; do :; done\n"
                     "printf '%s\\n__FDX_HTTP__200 ' \"$a\"\n";
    CHECK(fs_write_file(curl, sh, strlen(sh)) == 0 && chmod(curl, 0700) == 0);
    char *path = xstrdupf("%s:%s", bin, old);
    setenv("PATH", path, 1);
    for (size_t n = 1900; n < 2020; n += 1 + (n % 7)) {
        Sb u; sb_init(&u);
        sb_add(&u, "https://example.com/");
        while (u.len < n) sb_addch(&u, u.len % 2 ? '\'' : 'a');
        ToolResult t = tool_web_fetch(u.s, NULL);
        CHECK(n > 2000 ? t.err && strstr(t.err, "longer than 2000") : t.ok && t.out && !strcmp(t.out, u.s));
        tr_free(&t);
        sb_free(&u);
    }
    web_fetch_cache_clear();
    setenv("PATH", old, 1);
    unlink(curl);
    rmdir(bin);
    free(path); free(old); free(curl);
}

/* an empty folder is readable: it has nothing in it */
static void test_list_empty_dir(void) {
    char sub[256];
    snprintf(sub, sizeof sub, "%s/nothing", dir);
    CHECK(mkdir(sub, 0700) == 0);
    ToolResult t = tool_list_dir(dir, "nothing");
    CHECK(t.ok);
    CHECK(t.out && strstr(t.out, "empty") != NULL);
    tr_free(&t);
    rmdir(sub);
}

/* One fetch; what the stand-in curl was started with is left in *args. */
static ToolResult fetch(const char *log, const char *url, char **args) {
    size_t n = 0;
    unlink(log);
    web_fetch_cache_clear();
    ToolResult t = tool_web_fetch(url, NULL);
    *args = NULL;
    if (fs_read_file(log, args, &n) != 0) *args = xstrdup("");
    return t;
}

static int count_of(const char *s, const char *what) {
    int n = 0;
    for (; (s = strstr(s, what)); s++) n++;
    return n;
}

/* Which requests go out: a stand-in curl notes its arguments and answers by
 * the last one, the address. */
static void test_web_requests(void) {
    char bin[] = "/tmp/fdx-test-web-XXXXXX";
    CHECK(mkdtemp(bin) != NULL);
    char *curl = path_join(bin, "curl"), *log = path_join(bin, "log");
    char *old = xstrdup(getenv("PATH")), *path = xstrdupf("%s:%s", bin, old), *args;
    const char *sh =
        "#!/bin/sh\n"
        "for a; do printf '%s ' \"$a\" >> \"${0%/*}/log\"; done; echo >> \"${0%/*}/log\"\n"
        "to() { printf 'moved\\n__FDX_HTTP__302 %s' \"$1\"; exit 0; }\n"
        "case \"$a\" in\n"
        "*/in-site) to http://example.com/end ;;\n"
        "*/www) to https://www.example.com/end ;;\n"
        "*/away) to http://other.example/x?y=1 ;;\n"
        "*/port) to http://example.com:8080/ ;;\n"
        "*/inside) to http://127.0.0.1/ ;;\n"
        "*/file) to file:///etc/hosts ;;\n"
        "*/round) to http://example.com/round ;;\n"
        "*/missing) printf 'no\\n__FDX_HTTP__404 ' ;;\n"
        "*/tags) printf '<html>\\n__FDX_HTTP__200 ' ;;\n"
        "*/fake) printf 'a\\n__FDX_HTTP__302 http://other.example/ b\\n__FDX_HTTP__200 ' ;;\n"
        "*/endless) while :; do printf '%01000d' 0; done ;;\n"
        "*) printf 'the page\\n__FDX_HTTP__200 ' ;;\n"
        "esac\n";
    CHECK(fs_write_file(curl, sh, strlen(sh)) == 0 && chmod(curl, 0700) == 0);
    setenv("PATH", path, 1);

    /* the checked addresses are the ones curl gets */
    ToolResult t = fetch(log, "http://Example.COM./page", &args);
    CHECK(t.ok && t.out && !strcmp(t.out, "the page"));
    CHECK(strstr(args, "--resolve example.com:80:93.184.216.34,[2606:2800:220:1::1] ") != NULL);
    CHECK(strstr(args, "--url http://example.com/page ") != NULL);
    CHECK(strstr(args, "=http,https ") != NULL);
    tr_free(&t); free(args);

    /* no request to a name with an internal address, not even one of several */
    static const char *const REFUSED[] = {
        "http://inside.example/", "http://inside6.example/", "https://mapped.example/",
        "http://mixed.example/", "http://unknown.example/", NULL };
    for (int i = 0; REFUSED[i]; i++) {
        t = fetch(log, REFUSED[i], &args);
        CHECK(t.err != NULL && !args[0]);
        tr_free(&t); free(args);
    }

    /* redirects: one request for each step, each with its own check */
    t = fetch(log, "http://example.com/in-site", &args);
    CHECK(t.out && !strcmp(t.out, "the page") && count_of(args, "--resolve") == 2);
    tr_free(&t); free(args);
    t = fetch(log, "http://example.com/www", &args);
    CHECK(t.out && !strcmp(t.out, "the page"));
    CHECK(strstr(args, "www.example.com:443:93.184.216.34 ") != NULL);
    tr_free(&t); free(args);
    static const char *const AWAY[][2] = {
        { "http://example.com/away", "http://other.example/x?y=1" },
        { "http://example.com/port", "http://example.com:8080/" } };
    for (int i = 0; i < 2; i++) {
        t = fetch(log, AWAY[i][0], &args);
        CHECK(t.ok && t.out && strstr(t.out, AWAY[i][1]) && strstr(t.out, "redirects"));
        CHECK(t.out && !strstr(t.out, "the page"));
        CHECK(count_of(args, "--url") == 1 && web_fetch_cache_count() == 0);
        tr_free(&t); free(args);
    }
    static const char *const BAD[] = { "http://example.com/inside", "http://example.com/file", NULL };
    for (int i = 0; BAD[i]; i++) {
        t = fetch(log, BAD[i], &args);
        CHECK(t.err != NULL && count_of(args, "--url") == 1);
        tr_free(&t); free(args);
    }
    t = fetch(log, "http://example.com/round", &args);
    CHECK(t.err && strstr(t.err, "too many redirects") && count_of(args, "--url") == 6);
    tr_free(&t); free(args);

    t = fetch(log, "http://example.com/missing", &args);
    CHECK(t.err && strstr(t.err, "404"));
    tr_free(&t); free(args);
    t = fetch(log, "http://example.com/tags", &args);
    CHECK(t.ok && t.out && !t.out[strspn(t.out, "\n")]);
    tr_free(&t); free(args);
    t = fetch(log, "http://example.com/fake", &args);
    CHECK(t.ok && t.out && strstr(t.out, "a\n") == t.out);
    tr_free(&t); free(args);
    int64_t t0 = now_ms();
    t = fetch(log, "http://example.com/endless", &args);
    CHECK(t.err && strstr(t.err, "larger than 2 MB") && now_ms() - t0 < 20000);
    tr_free(&t); free(args);

    /* a proxy of the environment: it finds names that this machine does not,
     * but internal addresses stay refused, and no_proxy counts */
    setenv("http_proxy", "http://127.0.0.1:9", 1);
    t = fetch(log, "http://unknown.example/", &args);
    CHECK(t.ok && args[0]);
    tr_free(&t); free(args);
    static const char *const VIA[] = { "http://inside.example/", "http://10.0.0.1/", NULL };
    for (int i = 0; VIA[i]; i++) {
        t = fetch(log, VIA[i], &args);
        CHECK(t.err != NULL && !args[0]);
        tr_free(&t); free(args);
    }
    setenv("no_proxy", "a.test, .example", 1);
    t = fetch(log, "http://unknown.example/", &args);
    CHECK(t.err != NULL && !args[0]);
    tr_free(&t); free(args);
    unsetenv("no_proxy");
    setenv("http_proxy", "socks5://127.0.0.1:9", 1);
    t = fetch(log, "http://unknown.example/", &args);
    CHECK(t.err != NULL && !args[0]);
    tr_free(&t); free(args);
    unsetenv("http_proxy");

    web_fetch_cache_clear();
    setenv("PATH", old, 1);
    unlink(curl); unlink(log); rmdir(bin);
    free(path); free(old); free(curl); free(log);
}

/* The real curl against a stand-in proxy on this machine. */
static void test_web_real_curl(void) {
    static const char SERVER[] =
        "import http.server\n"
        "class H(http.server.BaseHTTPRequestHandler):\n"
        "  def log_message(self,*a): pass\n"
        "  def do_GET(self):\n"
        "    p=self.path\n"
        "    if p.endswith('/go'):\n"
        "      self.send_response(302); self.send_header('Location','/end'); self.end_headers(); return\n"
        "    self.send_response(200); self.end_headers()\n"
        "    if p.endswith('/endless'):\n"
        "      try:\n"
        "        while 1: self.wfile.write(b'x'*65536)\n"
        "      except OSError: return\n"
        "    self.wfile.write(('asked '+p).encode())\n"
        "s=http.server.ThreadingHTTPServer(('127.0.0.1',0),H)\n"
        "print(s.server_port,flush=True)\n"
        "s.serve_forever()\n";
    int fds[2];
    CHECK(pipe(fds) == 0);
    pid_t pid = fork();
    if (pid == 0) {
        dup2(fds[1], 1);
        close(fds[0]); close(fds[1]);
        execlp("python3", "python3", "-c", SERVER, (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    FILE *f = fdopen(fds[0], "r");
    char line[64] = "", proxy[96];
    CHECK(f && fgets(line, sizeof line, f) != NULL);
    snprintf(proxy, sizeof proxy, "http://127.0.0.1:%d", atoi(line));
    setenv("http_proxy", proxy, 1);
    web_fetch_cache_clear();
    ToolResult t = tool_web_fetch("http://93.184.216.34/go", NULL);
    CHECK(t.out && !strcmp(t.out, "asked http://93.184.216.34/end"));
    tr_free(&t);
    t = tool_web_fetch("http://example.com/a?b={c,d}[1-2]", NULL);
    CHECK(t.out && !strcmp(t.out, "asked http://example.com/a?b={c,d}[1-2]"));
    tr_free(&t);
    t = tool_web_fetch("http://example.com/endless", NULL);
    CHECK(t.err && strstr(t.err, "larger than 2 MB"));
    tr_free(&t);
    unsetenv("http_proxy");
    web_fetch_cache_clear();
    if (f) fclose(f);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

/* Patterns that a model can send: heavy ones end soon or are refused. */
static void test_heavy_patterns(void) {
    char d[] = "/tmp/fdx-test-pat-XXXXXX";
    CHECK(mkdtemp(d) != NULL);
    char *f = path_join(d, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    CHECK(fs_write_file(f, "2026-12-24 ab\n", 14) == 0);
    int64_t t0 = now_ms();
    ToolResult t = tool_glob(d, "*a*a*a*a*a*a*a*a*a*a*a*a*b", NULL);
    CHECK(t.ok && t.out && !strcmp(t.out, "no files found"));
    tr_free(&t);
    t = tool_glob(d, "*a*a*a*a*a*a*a*a", NULL);
    CHECK(t.ok && t.out && strstr(t.out, "aaaa"));
    tr_free(&t);
    CHECK(now_ms() - t0 < 5000);

    GrepOpts o;
    memset(&o, 0, sizeof o);
    o.line_numbers = -1;
    char deep[3001], *path = xstrdup(getenv("PATH"));
    setenv("PATH", "/nonexistent", 1);          /* the built-in search: regcomp() */
    memset(deep, '(', 1000); deep[1000] = 'a'; memset(deep + 1001, ')', 1000); deep[2001] = 0;
    const char *bad[] = { "((a{1,1000}){1,1000}){1,1000}", "a{200}{200}{200}", deep };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        t = tool_grep(d, bad[i], &o, NULL);
        CHECK(!t.ok && t.err && strstr(t.err, "too much"));
        tr_free(&t);
    }
    const char *good[] = { "[0-9]{4}-[0-9]{2}-[0-9]{2}", "([[:digit:]]{2,4}-?){3}", "[]a]b|\\{x" };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        t = tool_grep(d, good[i], &o, NULL);
        CHECK(t.ok && t.out && strstr(t.out, "2026"));
        tr_free(&t);
    }
    setenv("PATH", path, 1);
    free(path);
    unlink(f);
    rmdir(d);
    free(f);
}

static int done(ToolResult t) { int ok = t.ok; tr_free(&t); return ok; }

static int says(ToolResult t, const char *a, const char *not) {
    int ok = t.ok && t.out && strstr(t.out, a) && !(not && strstr(t.out, not));
    if (!ok) fprintf(stderr, "%s\n", t.ok ? t.out : t.err);
    tr_free(&t);
    return ok;
}

/* ---- Bash: the person's shell, limits, folder ---- */

static ToolResult bash(const char *home, const char *cmd, char **ended) {
    char *results = path_join(home, "results");
    BashCall b = { .root = home, .cwd = home, .cmd = cmd, .results = results };
    ToolResult t = tool_bash(&b);
    free(results);
    if (ended) *ended = b.ended_in;
    else free(b.ended_in);
    return t;
}

static int bash_says(const char *home, const char *cmd, const char *want) {
    ToolResult t = bash(home, cmd, NULL);
    int ok = t.ok && !strcmp(t.out ? t.out : "", want);
    if (!ok) fprintf(stderr, "%s: %s %s\n", cmd, t.err ? t.err : "ok", t.out ? t.out : "");
    tr_free(&t);
    return ok;
}

/* ---- a command that goes on in the background ---- */

typedef struct { pid_t pid; int fd, full; char file[PATH_MAX], out[100]; } Taken;

static int take(void *ud, pid_t pid, int fd, const char *out, size_t n, const char *file) {
    Taken *t = ud;
    if (t->full) return -1;
    *t = (Taken){ .pid = pid, .fd = fd };
    snprintf(t->file, sizeof t->file, "%s", file ? file : "");
    snprintf(t->out, sizeof t->out, "%.*s", (int)n, out);
    return 6;
}

static void drop_taken(Taken *t) {
    if (t->pid <= 0) return;
    kill(-t->pid, SIGKILL);
    waitpid(t->pid, NULL, 0);
    close(t->fd);
    t->pid = 0;
}

static void test_moves(const char *home) {
    char *results = path_join(home, "results"), *data = NULL;
    size_t len = 0;
    Taken got = { .pid = 0 };
    BashCall b = { .root = home, .cwd = home, .cmd = "echo so far; cd sub; sleep 20", .results = results, .timeout_ms = 1000,
                   .move_at_limit = 1, .adopt = take, .adopt_ud = &got };
    ToolResult t = tool_bash(&b);
    CHECK(t.ok && t.out && !strncmp(t.out, "Command did not complete within its 1s timeout and was moved to the background. ID: proc-6.", 91));
    CHECK(got.pid > 0 && kill(got.pid, 0) == 0 && !strcmp(got.out, "so far\n") && got.file[0] && strstr(t.out, got.file));
    CHECK(fs_read_file(got.file, &data, &len) == 0 && !strcmp(data, "so far\n") && strstr(t.out, "Output so far:\nso far\n"));
    char *cwd = xstrdupf("Session cwd remains %s; directory changes made by the backgrounded command do not apply to subsequent commands.", home);
    CHECK(strstr(t.out, cwd) && strstr(t.out, "without a time limit") && !b.ended_in);
    free(cwd); free(data);
    tr_free(&t);
    drop_taken(&got);
    /* earlier than its limit */
    b.cmd = "sleep 20";
    b.move_after_ms = 1000;
    b.goes_on_ms = 600000;
    b.timeout_ms = 60000;
    int64_t from = now_ms();
    t = tool_bash(&b);
    CHECK(t.ok && strstr(t.out, "Command was moved to the background (ID: proc-6) after running for 1s.") && now_ms() - from < 15000);
    CHECK(strstr(t.out, "at most 10 more minutes") && !strstr(t.out, "Session cwd") && !strstr(t.out, "so far"));
    tr_free(&t);
    drop_taken(&got);
    /* no room there: it is stopped as before */
    got.full = 1;
    b.move_after_ms = 0;
    b.timeout_ms = 500;
    t = tool_bash(&b);
    CHECK(!t.ok && t.err && strstr(t.err, "timed out after 1 s"));
    tr_free(&t);
    /* one that ends in time stays here */
    got.full = 0;
    b.cmd = "echo quick";
    b.timeout_ms = 20000;
    t = tool_bash(&b);
    CHECK(t.ok && !strcmp(t.out, "quick\n") && got.pid <= 0);
    tr_free(&t);
    free(b.ended_in);
    free(results);

    CHECK(bash_background_ms(0, 0, 0) == 1800000 && bash_background_ms(0, 0, 1) == 600000 && bash_background_ms(5000, 0, 1) == 5000);
    CHECK(bash_background_ms(9999999, 0, 1) == 7200000 && bash_background_ms(5000, 1, 1) == 600000 && bash_background_ms(900000, 1, 1) == 900000);
    setenv("BASH_DEFAULT_TIMEOUT_MS", "700000", 1);
    setenv("BASH_MAX_TIMEOUT_MS", "7300000", 1);
    CHECK(bash_background_ms(0, 0, 1) == 700000 && bash_background_ms(0, 0, 0) == 1800000 && bash_background_ms(9999999, 0, 1) == 7300000);
    setenv("BASH_DEFAULT_TIMEOUT_MS", "1000", 1);
    setenv("BASH_MAX_TIMEOUT_MS", "1000", 1);
    CHECK(bash_background_ms(0, 0, 1) == 600000 && bash_background_ms(9999999, 0, 1) == 7200000);
    unsetenv("BASH_DEFAULT_TIMEOUT_MS");
    unsetenv("BASH_MAX_TIMEOUT_MS");
}

/* Leave for one place outside the project: that place, and not what is put there later. */
static void test_permitted(const char *home) {
    char *a = path_join(home, "pa"), *b = path_join(home, "pb"), *f = path_join(a, "f"), *g = path_join(b, "f");
    char *link = path_join(home, "plink"), *full, *real;
    fs_mkdir_p(a);
    fs_mkdir_p(b);
    CHECK(fs_write_file(f, "one", 3) == 0 && fs_write_file(g, "two", 3) == 0 && symlink(f, link) == 0);
    CHECK(tools_place("/usr", link, &full, &real) == TOOLS_OUTSIDE && !strcmp(full, link) && !strcmp(real, f));
    free(full);
    CHECK(!done(tool_read_file("/usr", link)));
    tools_permit(real);
    CHECK(says(tool_read_file("/usr", link), "one", NULL) && !done(tool_read_file("/usr", g)));
    CHECK(done(tool_write_file("/usr", f, "new")));
    CHECK(unlink(link) == 0 && symlink(g, link) == 0 && !done(tool_read_file("/usr", link)));
    /* a folder on the way becomes a link after the path was looked at */
    char *data = NULL, *old = path_join(home, "pold");
    size_t len;
    CHECK(rename(a, old) == 0 && symlink(b, a) == 0);
    CHECK(fs_read_file(f, &data, &len) != 0 && fs_write_file(f, "x", 1) != 0);
    tools_permit(NULL);
    CHECK(fs_read_file(f, &data, &len) == 0 && !strcmp(data, "two"));
    CHECK(!done(tool_read_file("/usr", f)));
    free(data);
    CHECK(tools_place(home, "pb/f", &full, &real) == TOOLS_INSIDE && !full && !real);
    CHECK(unlink(link) == 0 && symlink("plink", link) == 0 && tools_place("/usr", link, &full, &real) == TOOLS_LOST && !real);
    free(full); free(old); free(a); free(b); free(f); free(g); free(link);
}

static void test_bash(void) {
    char tmp[] = "/tmp/fdx-test-bash-XXXXXX", home[PATH_MAX], *ended;
    CHECK(mkdtemp(tmp) && realpath(tmp, home));
    char *old = xstrdup(getenv("HOME") ? getenv("HOME") : "/"), *sh = getenv("SHELL") ? xstrdup(getenv("SHELL")) : NULL;
    char *cmd = xstrdupf("cd %s && mkdir sub \"it's\" && printf '%%s\\n' 'echo noise' \"alias hi='echo aliased'\" "
                         "'greet() { echo \"hello $1\"; }' 'export FDX_RC=1' >.bashrc", home);
    CHECK(system(cmd) == 0);
    free(cmd);
    setenv("HOME", home, 1);
    setenv("SHELL", "/bin/fish", 1);            /* not one it can use */
    char *shell = bash_shell(home);
    CHECK(strstr(shell, "/zsh") || strstr(shell, "/bash") || !strcmp(shell, "/bin/sh"));
    free(shell);
    setenv("CLAUDE_CODE_SHELL", "/bin/sh", 1);  /* neither */
    setenv("SHELL", "/bin/bash", 1);
    shell = bash_shell(home);
    if (!strcmp(shell, "/bin/bash")) {
        CHECK(bash_says(home, "hi there", "aliased there\n"));
        CHECK(bash_says(home, "greet you", "hello you\n"));
        CHECK(bash_says(home, "[[ -z $FDX_RC ]] && echo 'not \"kept\"'", "not \"kept\"\n"));
        CHECK(bash_says(home, "cat <<'X'\nit's\nX", "it's\n"));
    } else fprintf(stderr, "no /bin/bash: aliases are not tested\n");
    free(shell);
    unsetenv("CLAUDE_CODE_SHELL");

    CHECK(bash_timeout_ms(0) == 120000 && bash_timeout_ms(5) == 5 && bash_timeout_ms(9999999) == 600000);
    setenv("BASH_DEFAULT_TIMEOUT_MS", "700000", 1);
    CHECK(bash_timeout_ms(0) == 700000 && bash_timeout_ms(9999999) == 700000);
    setenv("BASH_DEFAULT_TIMEOUT_MS", "300", 1);
    ToolResult t = bash(home, "echo so far; sleep 20", NULL);
    CHECK(!t.ok && t.err && strstr(t.err, "timed out after 1 s") && t.out && !strcmp(t.out, "so far\n"));
    tr_free(&t);
    unsetenv("BASH_DEFAULT_TIMEOUT_MS");

    t = bash(home, "cd sub", &ended);
    CHECK(t.ok && ended && !strcmp(path_base(ended), "sub"));
    tr_free(&t); free(ended);
    t = bash(home, "cd \"it's\"; false", &ended);
    CHECK(!t.ok && t.code == 1 && !ended);
    tr_free(&t); free(ended);

    /* exit 1 as an answer, and as a failure */
    CHECK(bash_says(home, "grep -q nothing .bashrc", "") && bash_says(home, "ls >/dev/null; diff .bashrc /dev/null >/dev/null", ""));
    CHECK(!done(bash(home, "cmp -s .bashrc /dev/null", NULL)) && !done(bash(home, "grep -q x /nowhere", NULL)));

    /* over the limit: a file and how it begins; a failure: head and tail */
    t = bash(home, "echo first; head -c 40000 /dev/zero | tr '\\0' a; echo last", NULL);
    char *at = t.out ? strstr(t.out, home) : NULL, *file = at ? xstrndup(at, strcspn(at, "\n")) : NULL, *data = NULL;
    size_t len = 0;
    CHECK(t.ok && file && strstr(t.out, "40011 bytes") && strstr(t.out, "\nfirst\naaa") && strlen(t.out) < 2600);
    CHECK(file && fs_read_file(file, &data, &len) == 0 && len == 40011 && !strcmp(data + len - 6, "alast\n"));
    free(data);
    tr_free(&t);
    if (file) {
        char *results = path_join(home, "results");
        GrepOpts o = { .path = file, .only_matching = 1 };
        CHECK(!done(tool_read_file("/usr", file)) && !done(tool_grep("/usr", "last", &o, NULL)));
        tools_set_results(results);
        CHECK(done(tool_read_file("/usr", file)) && says(tool_grep("/usr", "last", &o, NULL), ":last\n", NULL));
        CHECK(!done(tool_read_file("/usr", "/etc/passwd")) && !done(tool_write_file("/usr", file, "x")));
        tools_set_results(NULL);
        free(results);
    }
    free(file);
    test_permitted(home);
    t = bash(home, "echo first; head -c 20000 /dev/zero | tr '\\0' a; echo last; exit 3", NULL);
    CHECK(!t.ok && t.code == 3 && !strncmp(t.out, "first\na", 7) && strlen(t.out) < 10200 &&
          !strcmp(t.out + strlen(t.out) - 6, "alast\n") && strstr(t.out, "bytes left out"));
    tr_free(&t);
    setenv("BASH_MAX_OUTPUT_LENGTH", "50000", 1);
    t = bash(home, "head -c 40000 /dev/zero | tr '\\0' a", NULL);
    CHECK(t.ok && t.out && strlen(t.out) == 40000);
    tr_free(&t);
    bash_output_setting(4000);          /* "bashOutputMaxChars" comes before the variable */
    t = bash(home, "head -c 40000 /dev/zero | tr '\\0' a", NULL);
    CHECK(t.ok && t.out && strlen(t.out) < 2600 && strstr(t.out, "40000 bytes"));
    tr_free(&t);
    bash_output_setting(0);
    unsetenv("BASH_MAX_OUTPUT_LENGTH");
    test_moves(home);

    setenv("HOME", old, 1);
    if (sh) setenv("SHELL", sh, 1); else unsetenv("SHELL");
    cmd = xstrdupf("rm -rf -- %s", home);
    CHECK(!strncmp(home, "/tmp/fdx-test-bash-", 19) && system(cmd) == 0);
    free(cmd); free(old); free(sh);
}

/* ---- Grep: the same answer with ripgrep and without ---- */

static char *grepped(const char *root, const char *pattern, GrepOpts o) {
    ToolResult t = tool_grep(root, pattern, &o, NULL);
    char *out = xstrdupf("%s%s", t.ok ? "" : "error: ", t.ok ? t.out : t.err);
    tr_free(&t);
    return out;
}

static int no_secrets(void *ud, const char *rel) { (void)ud; return strstr(rel, "secret") != NULL; }

static void test_grep(void) {
    char tmp[] = "/tmp/fdx-test-grep-XXXXXX", d[PATH_MAX];
    CHECK(mkdtemp(tmp) && realpath(tmp, d));
    char *cmd = xstrdupf(
        "cd %s && mkdir -p src/sub build keep .git .hid && "
        "printf 'one\\nint needle(void) {\\n  return 1;\\n}\\nfive\\nsix\\nneedle two needle\\neight\\n' >src/a.c && "
        "printf 'needle = {\\n  \"a\": 12\\n}\\n' >src/b.py && printf 'Needle\\ttab\\n' >src/sub/c.md && "
        "printf 'needle\\n' | tee build/out.c keep/x.log keep/y.log src/sub/local.txt .git/config .hid/h.c src/secret.c >/dev/null && "
        "printf 'needle\\0bin\\n' >src/bin.dat && ln -s ../src keep/link && "
        "printf '# made\\nbuild/\\n*.log\\n!y.log\\n' >.gitignore && printf '/local.txt\\n' >src/sub/.gitignore", d);
    CHECK(system(cmd) == 0);
    free(cmd);
    const struct { const char *pattern; GrepOpts o; const char *want; } T[] = {
        { "needle", { .mode = GREP_FILES }, ".hid/h.c\nkeep/y.log\nsrc/a.c\nsrc/b.py\n" },
        { "needle", { .mode = GREP_COUNT, .path = "src" }, "src/a.c:2\nsrc/b.py:1\n\nTotal: 3 matching lines in 2 files\n" },
        { "needle", { .mode = GREP_FILES, .path = "build" }, "build/out.c\n" },
        { "needle", { .mode = GREP_FILES, .path = "keep/x.log" }, "keep/x.log\n" },
        { "needle", { .path = "src/sub/local.txt", .line_numbers = 1 }, "src/sub/local.txt:1:needle\n" },
        { "needle", { .path = "src/secret.c" }, "no matches" },
        { "NEEDLE", { .type = "md", .case_insensitive = 1 }, "src/sub/c.md:Needle\ttab\n" },
        { "needle", { .mode = GREP_FILES, .type = "py" }, "src/b.py\n" },
        { "needle", { .mode = GREP_FILES, .glob = "*.{py,c}" }, ".hid/h.c\nsrc/a.c\nsrc/b.py\n" },
        { "needle", { .mode = GREP_FILES, .glob = "src/**/*.c" }, "src/a.c\n" },
        { "needle", { .path = "src", .glob = "*.c", .line_numbers = 1, .context = 1 },
          "src/a.c-1-one\nsrc/a.c:2:int needle(void) {\nsrc/a.c-3-  return 1;\n--\n"
          "src/a.c-6-six\nsrc/a.c:7:needle two needle\nsrc/a.c-8-eight\n" },
        { "needle", { .path = "src", .glob = "*.c", .line_numbers = 1, .after = 2, .before = 3 },
          "src/a.c-1-one\nsrc/a.c:2:int needle(void) {\nsrc/a.c-3-  return 1;\nsrc/a.c-4-}\nsrc/a.c-5-five\n"
          "src/a.c-6-six\nsrc/a.c:7:needle two needle\nsrc/a.c-8-eight\n" },
        { "needle|two", { .path = "src/a.c", .only_matching = 1, .line_numbers = 1 },
          "src/a.c:2:needle\nsrc/a.c:7:needle\nsrc/a.c:7:two\nsrc/a.c:7:needle\n" },
        { "needle", { .path = "src", .head_limit = 1 }, "src/a.c:int needle(void) {\n(1 to 1 of 3; offset 1 shows more)\n" },
        { "needle", { .path = "src", .head_limit = 1, .offset = 2 }, "src/b.py:needle = {\n" },
        { "needle", { .path = "src", .offset = 9 }, "No entries at this offset\n" },
        { "nothing", { .offset = 9 }, "no matches" },
        { "^\\w+ = \\{$", { .line_numbers = 1 }, "src/b.py:1:needle = {\n" },
        { "\"a\":\\s\\d{2}\\b", { .line_numbers = 1 }, "src/b.py:2:  \"a\": 12\n" },
        { "(?:int|void) [\\w-]+\\(", { 0 }, "src/a.c:int needle(void) {\n" },
        { "[\\]\\}^-]$", { .mode = GREP_COUNT }, "src/a.c:1\nsrc/b.py:1\n\nTotal: 2 matching lines in 2 files\n" },
        { "\\{\\n.*12\\n\\}", { .multiline = 1, .line_numbers = 1 }, "src/b.py:1:needle = {\nsrc/b.py:2:  \"a\": 12\nsrc/b.py:3:}\n" },
        { "\\{\\n", { .multiline = 1, .mode = GREP_COUNT }, "src/a.c:1\nsrc/b.py:1\n\nTotal: 2 matches in 2 files\n" },
        { "\\{\\n", { 0 }, NULL },              /* a line break needs multiline */
        { "interface{}", { 0 }, NULL }, { "(", { 0 }, NULL }, { "[a", { 0 }, NULL }, { "*a", { 0 }, NULL },
        { "x", { .glob = "*.{c" }, NULL }, { "x", { .type = "klingon" }, NULL }, { "x", { .path = "gone" }, NULL },
        { "x", { .path = "../" }, NULL },
    };
    char *path = xstrdup(getenv("PATH"));
    int with = system("command -v rg >/dev/null 2>&1") == 0;
    if (!with) fprintf(stderr, "ripgrep is not installed: only the built-in search is tested\n");
    tools_set_hidden(no_secrets, NULL);
    for (int rg = 0; rg <= with; rg++) {
        setenv("PATH", rg ? path : "/nonexistent", 1);
        for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
            char *got = grepped(d, T[i].pattern, T[i].o);
            int ok = T[i].want ? !strcmp(got, T[i].want) : !strncmp(got, "error: ", 7) && strlen(got) > 20;
            if (!ok) fprintf(stderr, "%s, search %zu for %s:\n%s\n", rg ? "ripgrep" : "built in", i, T[i].pattern, got);
            CHECK(ok);
            free(got);
        }
    }
    /* a program of the project is not started, wherever PATH points */
    setenv("PATH", path, 1);
    char *own = path_join(d, "rg"), *mark = path_join(d, "started");
    cmd = xstrdupf("printf '#!/bin/sh\\ntouch %s\\n' >%s && chmod +x %s", mark, own, own);
    CHECK(system(cmd) == 0);
    free(cmd);
    setenv("PATH", d, 1);
    char *got = grepped(d, "needle", (GrepOpts){ .mode = GREP_FILES, .type = "py" });
    CHECK(!strcmp(got, "src/b.py\n") && !fs_exists(mark));
    free(got);
    setenv("PATH", path, 1);
    tools_set_hidden(NULL, NULL);
    volatile int stop = 1;
    got = grepped(d, "needle", (GrepOpts){ .cancel = &stop });
    CHECK(!strcmp(got, "error: search cancelled"));
    free(got);
    cmd = xstrdupf("rm -rf -- %s", d);
    CHECK(!strncmp(d, "/tmp/fdx-test-grep-", 19) && system(cmd) == 0);
    free(cmd); free(own); free(mark); free(path);
}

static int reads(const char *root, const char *path, const char *want) {
    ToolResult t = tool_read_file(root, path);
    int ok = want ? t.ok && t.out && !strcmp(t.out, want) : !t.ok;
    if (!ok) fprintf(stderr, "read %s: %s%s\n", path, t.ok ? "ok " : "", t.ok ? t.out : t.err);
    tr_free(&t);
    return ok;
}

/* A folder added to the project: every file tool works in it, and nothing
 * leads out of it that would not lead out of the project. */
static void test_added_folder(void) {
    char tmp[] = "/tmp/fdx-test-dirs-XXXXXX", top[PATH_MAX], root[PATH_MAX], err[400], p[PATH_MAX + 64];
    CHECK(mkdtemp(tmp) && realpath(tmp, top));
    snprintf(root, sizeof root, "%s/proj", top);
    char *cmd = xstrdupf("cd %s && mkdir -p proj/sub lib/deep lib2 out && echo own >proj/own && echo a needle >lib/a.c && "
                         "echo no >lib2/x && echo secret needle >out/x && ln -s ../out/x lib/leaves && "
                         "ln -s ../out lib/leavesdir && ln -s ../nothing lib/dangling && ln -s a.c lib/alias && "
                         "ln -s ../lib proj/tolib && ln -s ../out proj/toout && ln -s lib short", top);
    CHECK(system(cmd) == 0);
    free(cmd);
#define P(rel) (snprintf(p, sizeof p, "%s/%s", top, rel), p)
    CHECK(reads(root, P("lib/a.c"), NULL) && reads(root, "../lib/a.c", NULL) && reads(root, "tolib/a.c", NULL));

    CHECK(workdirs_add(root, "../lib", WORKDIR_SESSION, err, sizeof err) == 0);
    CHECK(workdirs_add(root, P("short"), WORKDIR_SESSION, err, sizeof err) == 1);   /* the same one */
    CHECK(workdirs_add(root, "sub", WORKDIR_SESSION, err, sizeof err) == 1 && strstr(err, "in the project"));
    CHECK(workdirs_add(root, "../gone", WORKDIR_SESSION, err, sizeof err) == -1);
    CHECK(workdirs_add(root, "own", WORKDIR_SESSION, err, sizeof err) == -1);
    CHECK(workdirs_add(root, "/", WORKDIR_SESSION, err, sizeof err) == -1);
    CHECK(workdirs_add(root, "/net/host/x", WORKDIR_SESSION, err, sizeof err) == -1);

    CHECK(reads(root, P("lib/a.c"), "a needle\n") && reads(root, "../lib/a.c", "a needle\n"));
    CHECK(reads(root, P("short/a.c"), "a needle\n") && reads(root, "tolib/a.c", "a needle\n"));
    CHECK(reads(root, P("lib/alias"), "a needle\n") && reads(root, "own", "own\n"));
    CHECK(reads(root, P("lib2/x"), NULL) && reads(root, P("out/x"), NULL) && reads(root, "../out/x", NULL));
    CHECK(reads(root, P("lib/../out/x"), NULL) && reads(root, P("lib/leaves"), NULL));
    CHECK(reads(root, P("lib/leavesdir/x"), NULL) && reads(root, "toout/x", NULL));

    CHECK(done(tool_write_file(root, P("lib/new/dir/f"), "1\n")) && reads(root, P("lib/new/dir/f"), "1\n"));
    CHECK(done(tool_create_file(root, "../lib/g", "2\n")) && !done(tool_create_file(root, P("lib/g"), "3\n")));
    CHECK(done(tool_edit_file_once(root, P("lib/g"), "2", "4")) && reads(root, P("lib/g"), "4\n"));
    CHECK(!done(tool_write_file(root, P("lib/leaves"), "x")) && !done(tool_write_file(root, P("lib/leavesdir/y"), "x")));
    CHECK(!done(tool_write_file(root, P("lib/dangling"), "x")) && !fs_exists(P("nothing")));
    CHECK(!done(tool_write_file(root, P("lib2/y"), "x")) && !fs_exists(P("lib2/y")));
    CHECK(done(tool_move_file(root, "own", P("lib/own"))) && !fs_exists(P("proj/own")));
    CHECK(done(tool_delete_file(root, P("lib/alias"))) && fs_exists(P("lib/a.c")));    /* the link only */

    CHECK(says(tool_list_dir(root, P("lib")), "a.c\n", NULL));
    CHECK(says(tool_glob(root, "**/*.c", P("lib")), "/lib/a.c\n", NULL));
    CHECK(says(tool_glob(root, "*", P("lib")), "/lib/g\n", "leaves"));
    GrepOpts o = { .path = P("lib") };
    CHECK(says(tool_grep(root, "needle", &o, NULL), "/lib/a.c:a needle", "secret"));
    o.path = P("lib2");
    CHECK(!done(tool_grep(root, "no", &o, NULL)) && !done(tool_glob(root, "*", P("lib2"))));

    /* an agent's own workspace is not the added folder */
    CHECK(tools_path_own(root, "sub/x") && !tools_path_own(root, "../lib/a.c") && !tools_path_own(root, "tolib/a.c"));
    CHECK(!tools_path_own(root, P("lib/a.c")));

    /* what the settings say stays when the session's own entry goes */
    CHECK(workdirs_add(root, P("lib"), WORKDIR_SETTINGS, err, sizeof err) == 1);
    CHECK(workdirs_remove(P("lib")) == 1 && reads(root, P("lib/a.c"), "a needle\n"));
    workdirs_clear();
    CHECK(workdirs_remove(P("lib")) == -1 && reads(root, P("lib/a.c"), NULL));
#undef P
}

/* A deny list that does not fit whole turns the search off. */
static void test_search_deny_cut(void) {
    ToolResult t = tool_web_search("http://127.0.0.1:1/", "q", "", "!5000");
    CHECK(!t.ok && strstr(t.err, "too long"));
    tr_free(&t);
}

int main(void) {
    test_added_folder();
    test_search_deny_cut();
    static const char *const PROXY[] = { "http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY",
                                         "all_proxy", "ALL_PROXY", "no_proxy", "NO_PROXY" };
    for (size_t i = 0; i < sizeof PROXY / sizeof PROXY[0]; i++) unsetenv(PROXY[i]);
    test_heavy_patterns();
    test_grep();
    test_bash();
    {
        /* web.fetch validates before any network use */
        ToolResult w = tool_web_fetch("ftp://example.com", NULL);
        CHECK(w.err != NULL);
        tr_free(&w);
        w = tool_web_fetch("", NULL);
        CHECK(w.err != NULL);
        tr_free(&w);

        /* SSRF policy: public http(s) only, never loopback/private/link-local */
        CHECK(web_fetch_url_allowed("https://example.com/page"));
        CHECK(web_fetch_url_allowed("http://sub.example.org:8080/x?q=1"));
        CHECK(!web_fetch_url_allowed("file:///etc/passwd"));
        CHECK(!web_fetch_url_allowed("http://localhost:8080/"));
        CHECK(!web_fetch_url_allowed("http://127.0.0.1/"));
        CHECK(!web_fetch_url_allowed("http://127.1/"));
        CHECK(!web_fetch_url_allowed("http://10.0.0.5/"));
        CHECK(!web_fetch_url_allowed("http://192.168.1.1/"));
        CHECK(!web_fetch_url_allowed("http://169.254.169.254/latest/meta-data"));
        CHECK(!web_fetch_url_allowed("http://[::1]/"));
        CHECK(!web_fetch_url_allowed(""));
        /* the host that is checked is the host curl connects to */
        CHECK(!web_fetch_url_allowed("http://user@127.0.0.1/"));
        CHECK(!web_fetch_url_allowed("http://example.com:80@127.0.0.1/"));
        CHECK(!web_fetch_url_allowed("http://0177.0.0.1/"));
        CHECK(!web_fetch_url_allowed("http://[::]/"));
        CHECK(!web_fetch_url_allowed("http://[0:0:0:0:0:0:0:1]/"));
        CHECK(!web_fetch_url_allowed("http://[::ffff:7f00:1]/"));
        CHECK(!web_fetch_url_allowed("http://[::ffff:10.0.0.1]/"));
        CHECK(!web_fetch_url_allowed("http://[64:ff9b::a9fe:a9fe]/"));
        CHECK(web_fetch_url_allowed("http://[2606:4700::1111]/"));
        CHECK(web_fetch_url_allowed("http://1.1.1.1/"));
        CHECK(web_fetch_url_allowed("https://example.com/@user?to=a@b"));

        /* other forms that carry an internal address, or are no address at all */
        static const char *const INSIDE[] = {
            "http://[2002:7f00:1::1]/", "http://[2002:a00:1::]/", "http://[64:ff9b:1::a00:1]/",
            "http://[::7f00:1]/", "http://[fec0::1]/", "http://[ff02::1]/", "http://[fd00::1]/",
            "http://[fe80::1]/", "http://[2001:0:1::1]/", "http://[2606:4700::5efe:a00:1]/",
            "http://224.0.0.1/", "http://255.255.255.255/", "http://192.0.0.8/",
            "http://localhost./", "http://a.localhost/", "http://2130706433/", "http://0x7f.0.0.1/",
            "http://1.2.3/", "http://%31%32%37.0.0.1/", "http://exa mple.com/", "http://[::1%25lo]/",
            "http://example.com:0/", "http://example.com:99999/", "http://example.com:8a/", NULL };
        for (int i = 0; INSIDE[i]; i++) {
            if (web_fetch_url_allowed(INSIDE[i])) fprintf(stderr, "allowed: %s\n", INSIDE[i]);
            CHECK(!web_fetch_url_allowed(INSIDE[i]));
        }
        CHECK(web_fetch_url_allowed("HTTP://[2002:5db8:d822::1]:8080"));
        CHECK(web_fetch_url_allowed("https://xn--bcher-kva.example?q"));

        test_web_long();
        test_web_requests();
        test_web_real_curl();

        /* HTML is reduced to text; plain text is untouched */
        char *txt = web_html_to_text("<html><body><h1>Hi &amp; bye</h1><p>one</p><p>two</p></body></html>");
        CHECK(txt && strstr(txt, "Hi & bye") && strstr(txt, "one") && strstr(txt, "two"));
        CHECK(txt && !strstr(txt, "<h1>"));
        free(txt);
        txt = web_html_to_text("plain text stays");
        CHECK(txt && !strcmp(txt, "plain text stays"));
        free(txt);

        /* WebSearch: unconfigured and bad endpoints fail before any network */
        ToolResult ws = tool_web_search(NULL, "fdx", NULL, NULL);
        CHECK(ws.err && strstr(ws.err, "FDX_WEB_SEARCH_URL"));
        tr_free(&ws);
        ws = tool_web_search("ftp://example.com", "fdx", NULL, NULL);
        CHECK(ws.err != NULL);
        tr_free(&ws);
        ws = tool_web_search("https://example.com/search", "", NULL, NULL);
        CHECK(ws.err != NULL);
        tr_free(&ws);

        /* structured results: title/url/snippet, deduped by URL */
        const char *raw = "{\"results\":["
            "{\"title\":\"Alpha\",\"url\":\"https://a.example/1\",\"snippet\":\"first\"},"
            "{\"title\":\"Beta\",\"url\":\"https://b.example/2\",\"description\":\"second\"},"
            "{\"title\":\"Alpha again\",\"url\":\"https://a.example/1\",\"snippet\":\"dup\"}]}";
        int nres = 0;
        char *fmt = web_search_format(raw, NULL, NULL, &nres);
        CHECK(nres == 2 && fmt && strstr(fmt, "1. Alpha") && strstr(fmt, "https://b.example/2") &&
              strstr(fmt, "second") && !strstr(fmt, "dup"));
        free(fmt);
        /* allow restricts, deny wins over it */
        fmt = web_search_format(raw, "example", "b.example", &nres);
        CHECK(nres == 1 && fmt && strstr(fmt, "Alpha") && !strstr(fmt, "b.example"));
        free(fmt);
        CHECK(web_search_domain_allowed("https://docs.example.com/x", "example.com", NULL));
        CHECK(!web_search_domain_allowed("https://docs.example.com/x", "other.com", NULL));
        CHECK(!web_search_domain_allowed("https://docs.example.com/x", NULL, "example.com"));
        fmt = web_search_format("{}", NULL, NULL, &nres);
        CHECK(fmt == NULL && nres == 0);
        /* capped at WEB_SEARCH_MAX_RESULTS */
        char many[4096];
        size_t off = (size_t)snprintf(many, sizeof many, "{\"items\":[");
        for (int i = 0; i < 12; i++)
            off += (size_t)snprintf(many + off, sizeof many - off,
                                   "%s{\"title\":\"R%d\",\"url\":\"https://r%d.example/\"}",
                                   i ? "," : "", i, i);
        snprintf(many + off, sizeof many - off, "]}");
        fmt = web_search_format(many, NULL, NULL, &nres);
        CHECK(nres == WEB_SEARCH_MAX_RESULTS && fmt && strstr(fmt, "R9"));
        CHECK(fmt && !strstr(fmt, "R10"));
        free(fmt);
        /* a refused connection maps to an actionable message, fast and local */
        ws = tool_web_search("http://127.0.0.1:1", "fdx", NULL, NULL);
        CHECK(ws.err && strstr(ws.err, "could not connect"));
        tr_free(&ws);

        web_fetch_cache_clear();
        CHECK(web_fetch_cache_count() == 0);
    }
    signal(SIGPIPE, SIG_DFL);
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    test_output();
    test_status();
    test_background();
    test_kill();
    test_fds();
    test_search();
    test_arguments();
    test_list_empty_dir();
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) fails++;
    if (fails) { fprintf(stderr, "test_tools_exec: %d failure(s)\n", fails); return 1; }
    printf("test_tools_exec: ok\n");
    return 0;
}
