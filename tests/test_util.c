/* fdx - tests/test_util.c */
#include "../src/util.h"
#include "../src/log.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

/* Which proxy, and what curl is told. */
static void test_way_out(void) {
    static const char *const V[] = { "https_proxy", "HTTPS_PROXY", "http_proxy", "HTTP_PROXY", "all_proxy", "ALL_PROXY",
        "no_proxy", "NO_PROXY", "NODE_EXTRA_CA_CERTS", "CLAUDE_CODE_CLIENT_CERT", "CLAUDE_CODE_CLIENT_KEY",
        "CLAUDE_CODE_CLIENT_KEY_PASSPHRASE" };
    for (size_t i = 0; i < sizeof V / sizeof *V; i++) unsetenv(V[i]);
    char *t = net_curl_config("https://a.example/", 1);
    CHECK(!*t && net_curl_open("https://a.example/", 1) == -1);     /* as ever */
    free(t);
    for (int i = 5; i >= 0; i--) {                                 /* each goes before the one after it */
        setenv(V[i], V[i], 1);
        const char *s = net_proxy("https://a.example/"), *p = net_proxy("http://a.example/");
        CHECK(s && !strcmp(s, V[i]));
        CHECK(p && !strcmp(p, V[i < 2 ? 2 : i]));
    }
    static const struct { const char *no, *url; int direct; } N[] = {
        { "", "https://127.0.0.1:8/", 1 }, { "", "http://localhost/x", 1 }, { "", "http://[::1]:8080/", 1 },
        { "", "https://127.example.com/", 0 }, { "", "https://localhost.example/", 0 },
        { "a.example b.example", "https://b.example/", 1 }, { "a.example,b.example", "https://x.b.example/", 1 },
        { ".b.example", "https://b.example/", 1 }, { "*.b.example", "https://x.B.example/", 1 },
        { "b.example", "https://bb.example/", 0 }, { "*", "https://a.example/", 1 },
        { "a.example:8443", "https://a.example/", 0 }, { "a.example:8443", "https://a.example:8443/", 1 },
        { "192.168.1.1", "http://192.168.1.1:80/", 1 }, { "1.1", "http://192.168.1.1/", 0 },
        { "a.example", "https://me@b.example/a.example", 0 }, { "a.example", "https://b.example@a.example/", 1 },
    };
    for (size_t i = 0; i < sizeof N / sizeof *N; i++) {
        setenv("NO_PROXY", N[i].no, 1);
        int direct = net_proxy(N[i].url) == NULL;
        CHECK(direct == N[i].direct);
        if (direct != N[i].direct) fprintf(stderr, "   %s for %s\n", N[i].no, N[i].url);
    }
    unsetenv("NO_PROXY");
    t = net_curl_config("https://a.example/", 0);                    /* curl does not decide by itself */
    CHECK(strstr(t, "proxy = \"https_proxy\"\n") && strstr(t, "noproxy = \"\"\n"));
    free(t);
    t = net_curl_config("https://127.0.0.1/", 0);
    CHECK(!strcmp(t, "noproxy = \"*\"\n"));
    free(t);
    for (int i = 0; i < 8; i++) unsetenv(V[i]);

    char dir[] = "/tmp/fdx-ca-XXXXXX", path[100], why[300] = "", *home = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    CHECK(mkdtemp(dir) != NULL);
    setenv("HOME", dir, 1);
    snprintf(path, sizeof path, "%s/extra.pem", dir);
#define SIXTY4 "QUJDQUJDQUJDQUJDQUJDQUJDQUJDQUJDQUJDQUJDQUJDQUJDQUJDQUJDQUJDQUJD"
    static const char WHOLE[] = "a note\n-----BEGIN CERTIFICATE-----\n" SIXTY4 "\n-----END CERTIFICATE-----\n",
                      HALF[] = "-----BEGIN CERTIFICATE-----\n" SIXTY4 "\n";
    char both[600];
    snprintf(both, sizeof both, "%s%s%s", HALF, WHOLE, HALF);
    setenv("NODE_EXTRA_CA_CERTS", path, 1);
    CHECK(net_ca_problem(why, sizeof why) && strstr(why, "cannot be read"));
    CHECK(fs_write_file(path, HALF, strlen(HALF)) == 0);
    CHECK(net_ca_problem(why, sizeof why) && strstr(why, "holds no certificate"));
    t = net_curl_config("https://a.example/", 0);
    CHECK(!strstr(t, "cacert"));
    free(t);
    CHECK(fs_write_file(path, both, strlen(both)) == 0);
    CHECK(net_ca_problem(why, sizeof why) && strstr(why, "2 parts"));
    t = net_curl_config("https://a.example/", 0);
    char *at = strstr(t, "cacert = \""), *all = NULL;
    size_t n = 0;
    CHECK(at && !strncmp(at + 10, dir, strlen(dir)));
    if (at) {
        at += 10;
        at[strcspn(at, "\"")] = 0;
        struct stat st;
        CHECK(stat(at, &st) == 0 && (st.st_mode & 077) == 0);
        CHECK(fs_read_file(at, &all, &n) == 0 && strstr(all, "\n" SIXTY4 "\n-----END") && !strstr(all, "a note"));
        free(all);
        unlink(at);
    }
    free(t);
    CHECK(fs_write_file(path, WHOLE, strlen(WHOLE)) == 0 && !net_ca_problem(why, sizeof why));
    setenv("CLAUDE_CODE_CLIENT_CERT", "/c.pem", 1);
    setenv("CLAUDE_CODE_CLIENT_KEY", "/k.pem", 1);
    setenv("CLAUDE_CODE_CLIENT_KEY_PASSPHRASE", "a\"b\\c\nurl = x", 1);
    t = net_curl_config("https://a.example/", 1);
    CHECK(strstr(t, "cert = \"/c.pem\"\nkey = \"/k.pem\"\npass = \"a\\\"b\\\\curl = x\"\n"));
    if ((at = strstr(t, "cacert = \""))) { at += 10; at[strcspn(at, "\"")] = 0; unlink(at); }
    free(t);
    t = net_curl_config("https://a.example/", 0);                    /* for the provider only */
    CHECK(!strstr(t, "/k.pem"));
    if ((at = strstr(t, "cacert = \""))) { at += 10; at[strcspn(at, "\"")] = 0; unlink(at); }
    free(t);
    for (size_t i = 0; i < sizeof V / sizeof *V; i++) unsetenv(V[i]);
    unlink(path);
    snprintf(path, sizeof path, "%s/.fdx/ca", dir);
    rmdir(path);
    snprintf(path, sizeof path, "%s/.fdx", dir);
    rmdir(path);
    CHECK(rmdir(dir) == 0);
    if (home) setenv("HOME", home, 1);
    free(home);
}

int main(void) {
    {   /* xstrdupf has no length limit */
        char *big = xmalloc(5001);
        memset(big, 'b', 5000);
        big[5000] = 0;
        char *f = xstrdupf("<%s>", big);
        CHECK(strlen(f) == 5002 && f[5001] == '>');
        free(f);
        free(big);
    }
    {   /* xstrncut stops at the end of the text (exact blocks: ASan sees a byte too many) */
        char *shorter = xstrdup("ab"), *exact = xstrdup("abc"), *wide = xstrdup("ab\xe2\x82\xac!");
        char *c = xstrncut(shorter, 200);
        CHECK(!strcmp(c, "ab"));
        free(c);
        c = xstrncut(exact, 3);
        CHECK(!strcmp(c, "abc"));
        free(c);
        for (size_t max = 2; max <= 6; max++) {
            c = xstrncut(wide, max);
            CHECK(!strcmp(c, max < 5 ? "ab" : max < 6 ? "ab\xe2\x82\xac" : wide));
            free(c);
        }
        c = xstrncut("\x82\x82", 1);        /* never a loop past the start */
        CHECK(!*c);
        free(c);
        c = xstrncut(NULL, 5);
        CHECK(!*c);
        free(c);
        c = xstrncut(exact, 0);
        CHECK(!*c);
        free(c);
        free(shorter); free(exact); free(wide);
    }
    /* strbuf */
    Sb b; sb_init(&b);
    sb_add(&b, "hello");
    sb_addch(&b, ' ');
    sb_addf(&b, "%s %d", "world", 42);
    CHECK(strcmp(b.s, "hello world 42") == 0);
    sb_clear(&b);
    CHECK(b.len == 0);
    sb_addf(&b, "%s", "x");
    CHECK(strcmp(b.s, "x") == 0);
    sb_free(&b);

    {   /* what is not a file is an error: a directory once ended the program,
         * a named pipe waited for a writer */
        char *text = NULL; size_t n = 7;
        char d[] = "/tmp/fdx-test-util-XXXXXX";
        CHECK(mkdtemp(d) != NULL);
        CHECK(fs_read_file(d, &text, &n) == -1 && text == NULL && n == 0);
        char *fifo = path_join(d, "pipe");
        CHECK(mkfifo(fifo, 0600) == 0);
        CHECK(fs_read_file(fifo, &text, &n) == -1);
        unlink(fifo);
        rmdir(d);
        free(fifo);
    }
    {   /* a long path is made as given, not as its first 1023 bytes */
        char d[] = "/tmp/fdx-test-util-XXXXXX";
        CHECK(mkdtemp(d) != NULL);
        char *deep = xstrdup(d);
        char part[201];
        memset(part, 'd', 200); part[200] = 0;
        char *dirs[6];
        for (int i = 0; i < 6; i++) { dirs[i] = path_join(deep, part); free(deep); deep = xstrdup(dirs[i]); }
#if PATH_MAX > 1400
        CHECK(fs_mkdir_p(deep) == 0);
        CHECK(fs_is_dir(deep));
#else                           /* macOS: longer than any path can be */
        CHECK(fs_mkdir_p(deep) == -1);
#endif
        for (int i = 5; i >= 0; i--) { rmdir(dirs[i]); free(dirs[i]); }
        CHECK(rmdir(d) == 0);
        free(deep);
    }
    /* path normalize */
    char *n = path_normalize("a/./b/../c");
    CHECK(strcmp(n, "a/c") == 0);
    free(n);
    n = path_normalize("/foo//bar/");
    CHECK(strcmp(n, "/foo/bar") == 0);
    free(n);
    n = path_normalize("../x");
    CHECK(strcmp(n, "../x") == 0);
    free(n);

    /* path_is_within */
    CHECK(path_is_within("/root/proj", "/root/proj/src/main.c"));
    CHECK(path_is_within("/root/proj", "/root/proj"));
    CHECK(!path_is_within("/root/proj", "/root/proj2/x"));
    CHECK(!path_is_within("/root/proj", "/etc/passwd"));

    /* path_tilde */
    setenv("HOME", "/home/tester", 1);
    n = path_tilde("/home/tester/code/project");
    CHECK(strcmp(n, "~/code/project") == 0);
    free(n);

    /* fuzzy */
    CHECK(fuzzy_match("mc", "src/main.c"));
    CHECK(fuzzy_match("main", "src/main.c"));
    CHECK(!fuzzy_match("zzz", "src/main.c"));

    /* fs roundtrip */
    const char *tmp = "/tmp/fdx_test_util_dir/f.txt";
    unlink(tmp);
    unlink("/tmp/fdx_test_util_dir/sub/a.txt");
    fs_mkdir_p("/tmp/fdx_test_util_dir");
    fs_mkdir_p("/tmp/fdx_test_util_dir/sub");
    CHECK(fs_write_file(tmp, "hello\nworld\n", 12) == 0);
    CHECK(fs_exists(tmp));
    CHECK(!fs_is_dir(tmp));
    char *data = NULL; size_t len = 0;
    CHECK(fs_read_file(tmp, &data, &len) == 0);
    CHECK(len == 12 && memcmp(data, "hello\nworld\n", 12) == 0);
    free(data);

    /* list + walk */
    fs_write_file("/tmp/fdx_test_util_dir/sub/a.txt", "a", 1);
    size_t cnt = 0;
    char **lst = fs_list_dir("/tmp/fdx_test_util_dir", &cnt);
    CHECK(lst && cnt == 2); /* f.txt + sub/ */
    fs_free_list(lst, cnt);
    lst = fs_walk_files("/tmp/fdx_test_util_dir", &cnt, 100);
    CHECK(lst && cnt == 2); /* f.txt + sub/a.txt */
    fs_free_list(lst, cnt);

    /* what a repository wrote, shown on a terminal */
    char *seen = utf8_visible("a\x1b[2J\tb\xc2\x9b" "c\xe2\x80\xae" "d\xff \xe2\x9c\xbb \xf0\x9f\x98\x80");
    CHECK(strcmp(seen, "a<001B>[2J<0009>b<009B>c<202E>d\xef\xbf\xbd \xe2\x9c\xbb \xf0\x9f\x98\x80") == 0);
    free(seen);
    seen = utf8_visible("a\xd8\x9c" "b\xe2\x80\xa8" "c\xe3\x85\xa4" "d\xf3\xa0\x81\xa1");      /* direction, line, filler, tag */
    CHECK(strcmp(seen, "a<061C>b<2028>c<3164>d<E0061>") == 0);
    free(seen);
    seen = utf8_visible("");
    CHECK(strcmp(seen, "") == 0);
    free(seen);

    /* base64 */
    char *b64 = base64_encode((const unsigned char *)"hello", 5);
    CHECK(strcmp(b64, "aGVsbG8=") == 0);
    free(b64);
    b64 = base64_encode((const unsigned char *)"", 0);
    CHECK(strcmp(b64, "") == 0);
    free(b64);

    /* misc */
    CHECK(str_contains_ci("Hello World", "world"));
    CHECK(str_starts_ci("README.md", "read"));
    CHECK(hash_str("abc") != hash_str("abd"));

    /* log redirection: the TUI sends warnings to a file, not the terminal */
    const char *logpath = "/tmp/fdx_test_util_dir/fdx.log";
    unlink(logpath);
    CHECK(log_set_file(logpath) == 0);
    log_set_level(LOG_WARN);
    log_msg(LOG_WARN, "redirected-%d", 42);
    log_close();
    data = NULL; len = 0;
    CHECK(fs_read_file(logpath, &data, &len) == 0);
    CHECK(data && strstr(data, "redirected-42"));
    free(data);
    unlink(logpath);

    /* a folder below another one goes, what its links lead to stays */
    char below[] = "/tmp/fdx_test_below_XXXXXX";
    CHECK(mkdtemp(below) != NULL);
    char *gone = path_join(below, "gone"), *deep = path_join(gone, "a/b"), *stay = path_join(below, "stay");
    char *file = path_join(deep, "f"), *link = path_join(deep, "l"), *mine = path_join(stay, "mine");
    CHECK(fs_mkdir_p(deep) == 0 && fs_mkdir_p(stay) == 0);
    CHECK(fs_write_file(file, "x", 1) == 0 && fs_write_file(mine, "x", 1) == 0 && symlink(stay, link) == 0);
    CHECK(fs_remove_below(below, "../x") == -1 && fs_remove_below(below, "..") == -1 && fs_remove_below(below, "") == -1);
    CHECK(fs_remove_below(below, "never") == 0);
    CHECK(fs_remove_below(below, "gone") == 0 && !fs_exists(gone) && fs_exists(mine));
    unlink(mine);
    rmdir(stay);
    rmdir(below);
    free(gone); free(deep); free(stay); free(file); free(link); free(mine);

    test_way_out();
    if (fails == 0) { printf("test_util: OK\n"); return 0; }
    return 1;
}
