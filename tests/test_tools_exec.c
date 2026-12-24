/* fdx - tests/test_tools_exec.c
 * tool_run_command: throughput, output cap, background children, timeout,
 * cancel, exit codes, descriptor hygiene. tool_search_content: project root
 * other than the process cwd. Time bounds are generous for loaded CI hosts. */
#include "../src/agent/tools.h"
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

static void test_kill(void) {
    int code; int64_t ms;
    /* the inner sleep belongs to the group: it must die with the shell */
    ToolResult t = run("sleep 60 & echo $! > k1; yes", 1, NULL, &code, &ms);
    CHECK(!t.ok && t.err && strcmp(t.err, "command timed out") == 0);
    CHECK(code == 128 + SIGKILL && ms >= 1000 && ms < 4000);
    CHECK(t.out && strstr(t.out, NOTICE));
    tr_free(&t);
    long pid = read_pid("k1");
    CHECK(pid > 0 && gone(pid));

    pthread_t th;
    cancel_flag = 0;
    pthread_create(&th, NULL, cancel_later, NULL);
    t = run("sleep 60 & echo $! > k2; yes", 60, &cancel_flag, &code, &ms);
    pthread_join(th, NULL);
    CHECK(!t.ok && t.err && strcmp(t.err, "command cancelled") == 0);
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
    for (size_t n = 3900; n < 4100; n += 1 + (n % 7)) {
        Sb u; sb_init(&u);
        sb_add(&u, "https://example.com/");
        while (u.len < n) sb_addch(&u, u.len % 2 ? '\'' : 'a');
        ToolResult t = tool_web_fetch(u.s);
        CHECK(t.ok && t.out && !strcmp(t.out, u.s));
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
    ToolResult t = tool_web_fetch(url);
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
    ToolResult t = tool_web_fetch("http://93.184.216.34/go");
    CHECK(t.out && !strcmp(t.out, "asked http://93.184.216.34/end"));
    tr_free(&t);
    t = tool_web_fetch("http://example.com/a?b={c,d}[1-2]");
    CHECK(t.out && !strcmp(t.out, "asked http://example.com/a?b={c,d}[1-2]"));
    tr_free(&t);
    t = tool_web_fetch("http://example.com/endless");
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
    char deep[3001];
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
    unlink(f);
    rmdir(d);
    free(f);
}

static int reads(const char *root, const char *path, const char *want) {
    ToolResult t = tool_read_file(root, path);
    int ok = want ? t.ok && t.out && !strcmp(t.out, want) : !t.ok;
    if (!ok) fprintf(stderr, "read %s: %s%s\n", path, t.ok ? "ok " : "", t.ok ? t.out : t.err);
    tr_free(&t);
    return ok;
}

static int done(ToolResult t) { int ok = t.ok; tr_free(&t); return ok; }

static int says(ToolResult t, const char *a, const char *not) {
    int ok = t.ok && t.out && strstr(t.out, a) && !(not && strstr(t.out, not));
    if (!ok) fprintf(stderr, "%s\n", t.ok ? t.out : t.err);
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
    static const char *const PROXY[] = { "http_proxy", "https_proxy", "HTTPS_PROXY",
                                         "all_proxy", "ALL_PROXY", "no_proxy", "NO_PROXY" };
    for (size_t i = 0; i < sizeof PROXY / sizeof PROXY[0]; i++) unsetenv(PROXY[i]);
    test_heavy_patterns();
    {
        /* web.fetch validates before any network use */
        ToolResult w = tool_web_fetch("ftp://example.com");
        CHECK(w.err != NULL);
        tr_free(&w);
        w = tool_web_fetch("");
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
