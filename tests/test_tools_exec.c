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
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

#define CAP (256 * 1024)
#define NOTICE "\n(truncated: first "

static char dir[] = "/tmp/fdx-test-exec-XXXXXX";

static ToolResult run(const char *cmd, int timeout_s, volatile int *cancel,
                      int *code, int64_t *ms) {
    int64_t t0 = now_ms();
    ToolResult t = tool_run_command(dir, cmd, timeout_s, cancel, code);
    *ms = now_ms() - t0;
    return t;
}

static int count_fds(void) {
    DIR *d = opendir("/proc/self/fd");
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
    const char *sh = "#!/bin/sh\nfor a; do :; done\nprintf %s \"$a\"\n";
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

int main(void) {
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

        test_web_long();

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
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) fails++;
    if (fails) { fprintf(stderr, "test_tools_exec: %d failure(s)\n", fails); return 1; }
    printf("test_tools_exec: ok\n");
    return 0;
}
