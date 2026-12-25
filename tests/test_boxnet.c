/* The proxy of the sandbox: what the lists say, and real programs that go
 * through it. The box itself is not here: these commands could also connect
 * without the proxy. That they cannot in the box is in test_sandbox.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/agent/boxnet.h"
#include "../src/agent/tools.h"
#include "../src/permissions.h"
#include "net_standin.h"

#include <signal.h>
#include <stdlib.h>

static int fails;
#define CHECK(x) do { if (!(x)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static Config *cfg;
static BoxSettings *box;
static char *said, *refused;

static void host(const char *name, int denies, int of_project) {
    int i = box->nhosts++;
    snprintf(box->hosts[i].name, sizeof box->hosts[i].name, "%s", name);
    box->hosts[i].denies = (unsigned char)denies;
    box->hosts[i].of_project = (unsigned char)of_project;
}
static void rule(PermRuleSet *set, const char *text, int source) {
    snprintf(set->v[set->n].text, sizeof set->v[0].text, "%s", text);
    set->v[set->n++].source = (unsigned char)source;
}
static void fresh(void) {
    memset(box, 0, sizeof *box);
    cfg->perm_allow.n = cfg->perm_deny.n = 0;
}

static NetSays says(const char *name, int port) {
    char h[256], why[300];
    boxnet_host(name, h, sizeof h);
    return h[0] ? boxnet_says(cfg, box, h, port, why, sizeof why) : NET_NO;
}

static void test_names(void) {
    static const struct { const char *given, *is; } T[] = {
        { "Example.COM.", "example.com" }, { "a_b.example.com", "a_b.example.com" }, { "xn--bcher-kva.example", "xn--bcher-kva.example" },
        { "127.0.0.1", "127.0.0.1" }, { "127.1", "127.0.0.1" }, { "2130706433", "127.0.0.1" }, { "0x7f.1", "127.0.0.1" },
        { "0177.0.0.1", "127.0.0.1" }, { "0x7f000001", "127.0.0.1" }, { "[::1]", "::1" }, { "0:0:0:0:0:0:0:1", "::1" },
        { "::ffff:10.0.0.1", "10.0.0.1" }, { "[::ffff:7f00:1]", "127.0.0.1" },
        { "", "" }, { ".", "" }, { "a..b", "" }, { "a.com/x", "" }, { "a@b.com", "" }, { "a b", "" }, { "a.com\r\nHost: b", "" },
        { "1.2.3.4.5", "" }, { "300.1.1.1", "" }, { "-x.com", "" }, { "b\xc3\xbc.com", "" }, { "fe80::1%lo", "" }, { "%6c", "" } };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        char h[256];
        boxnet_host(T[i].given, h, sizeof h);
        if (strcmp(h, T[i].is)) { fails++; printf("FAIL name %s: %s\n", T[i].given, h); }
    }
}

static void test_lists(void) {
    fresh();
    CHECK(says("example.com", 443) == NET_ASK);
    host("example.com", 0, 0); host("*.example.org", 0, 0); host("api.test:443", 0, 0); host("[::1]:80", 0, 0);
    host("bad.*", 0, 0); host("*", 0, 0); host("https://url.test", 0, 0); host("10.0.0.1:x", 0, 0);
    CHECK(says("EXAMPLE.com.", 1) == NET_YES && says("www.example.com", 443) == NET_ASK && says("notexample.com", 443) == NET_ASK);
    CHECK(says("a.b.example.org", 443) == NET_YES && says("example.org", 443) == NET_ASK && says("xexample.org", 443) == NET_ASK);
    CHECK(says("example.com.evil.test", 443) == NET_ASK);
    CHECK(says("api.test", 443) == NET_YES && says("api.test", 80) == NET_ASK && says("::1", 80) == NET_YES && says("::1", 81) == NET_ASK);
    CHECK(says("bad.com", 80) == NET_ASK && says("url.test", 443) == NET_ASK && says("10.0.0.1", 80) == NET_ASK);
    Sb b; sb_init(&b);
    CHECK(boxnet_unusable(box, &b) == 4 && strstr(b.s, "bad.*") && strstr(b.s, "https://url.test"));
    sb_clear(&b);
    boxnet_allowed(cfg, box, &b, 2);
    CHECK(!strcmp(b.s, "example.com, *.example.org, 2 more"));
    sb_free(&b);

    /* a no goes first, however it is written */
    host("sub.example.org", 1, 1); host("https://example.com/x", 1, 0); host("127.0.0.1", 1, 0);
    CHECK(says("sub.example.org", 1) == NET_NO && says("x.example.org", 1) == NET_YES && says("example.com", 1) == NET_NO);
    CHECK(says("0x7f000001", 80) == NET_NO && says("::ffff:127.0.0.1", 80) == NET_NO);
    host("*", 1, 0);
    CHECK(says("x.example.org", 1) == NET_NO);

    /* rules for WebFetch, only those that name a domain */
    fresh();
    rule(&cfg->perm_allow, "WebFetch(domain:docs.test)", PERM_SRC_USER);
    rule(&cfg->perm_allow, "WebFetch", PERM_SRC_USER);
    rule(&cfg->perm_allow, "WebFetch(domain:wild.*)", PERM_SRC_USER);
    rule(&cfg->perm_deny, "WebFetch(domain:no.docs.test)", PERM_SRC_PROJECT);
    rule(&cfg->perm_deny, "WebFetch(domain:closed.*)", PERM_SRC_USER);
    CHECK(says("docs.test", 443) == NET_YES && says("other.test", 443) == NET_ASK && says("wild.test", 443) == NET_ASK);
    CHECK(says("no.docs.test", 443) == NET_NO && says("closed.test", 443) == NET_NO);
    rule(&cfg->perm_allow, "WebFetch(domain:*)", PERM_SRC_USER);
    CHECK(says("other.test", 443) == NET_YES && says("closed.test", 443) == NET_NO);

    /* strictAllowlist: nobody is asked, and a project adds nothing */
    fresh();
    box->only_listed = 1;
    host("mine.test", 0, 0); host("project.test", 0, 1);
    rule(&cfg->perm_allow, "WebFetch(domain:rule.test)", PERM_SRC_LOCAL);
    CHECK(says("mine.test", 1) == NET_YES && says("project.test", 1) == NET_NO && says("rule.test", 1) == NET_NO && says("x.test", 1) == NET_NO);
}

static int questions, person_says, hold_ms;
static char asked_host[300];
static int person(void *who, const char *h, int port, const char *note, const int *over) {
    CHECK(who == &fails && port > 0);
    snprintf(asked_host, sizeof asked_host, "%s|%s", h, note ? note : "");
    __atomic_add_fetch(&questions, 1, __ATOMIC_SEQ_CST);
    for (int i = 0; i < hold_ms && !__atomic_load_n(over, __ATOMIC_ACQUIRE); i += 20) msleep(20);
    return person_says;
}

/* a command with the proxy; %d in it is the port of the stand-in */
static int run_ms(const char *cmd, int ms) {
    char line[2000], self[PATH_MAX];
    snprintf(line, sizeof line, "%s", "");
    size_t n = 0;
    for (const char *p = cmd; *p && n < sizeof line - 8; p++)
        if (*p == '@') n += (size_t)snprintf(line + n, 8, "%d", standin_port);
        else { line[n++] = *p; line[n] = 0; }
    int child, port;
    BoxNet *net = boxnet_start(cfg, box, &fails, &child, &port);
    CHECK(net != NULL && self_exe_path(self, sizeof self) == 0);
    const char *const av[] = { self, "--sandbox-net", "--", "/bin/bash", "-c", line, NULL };
    ExecSpec x = { .argv = av, .cwd = "/", .timeout_ms = ms, .keep = 8000, .close_fds = 1, .pass_fd = child,
                   .hold = boxnet_asking(net) };
    ToolResult t = tool_exec(&x);
    free(said);
    free(refused);
    said = xstrdup(t.out ? t.out : "");
    refused = boxnet_refusals(net);
    if (!refused) refused = xstrdup("");
    boxnet_end(net);
    if (child >= 0) close(child);
    int code = t.code;
    tr_free(&t);
    return code;
}
static int run(const char *cmd) { return run_ms(cmd, 20000); }

static void allow_standin(void) {
    char at[40];
    fresh();
    snprintf(at, sizeof at, "127.0.0.1:%d", standin_port);
    host("good.test", 0, 0);
    host(at, 0, 0);
}

static void test_http(void) {
    allow_standin();
    questions = person_says = 0;
    CHECK(run("curl -sS http://good.test:@/x") == 0 && strstr(said, "HELLO good.test:") && !*refused && !questions);
    CHECK(run("curl -sSp http://good.test:@/x") == 0 && strstr(said, "HELLO"));                 /* CONNECT */
    CHECK(run("curl -sS -x socks5h://$FDX_SANDBOX_PROXY http://good.test:@/x") == 0 && strstr(said, "HELLO"));
    CHECK(run("curl -sS http://good.test:@/a http://good.test:@/b") == 0 && strstr(said, "HELLO"));
    CHECK(run("head -c 300000 /dev/zero | curl -sS --data-binary @- -H Expect: http://good.test:@/ >/dev/null; true") == 0);
    /* the Host line is the name that was judged, and the login for a proxy stays here */
    CHECK(run("curl -sS -H 'Host: evil.test' -H 'Proxy-Authorization: Basic eA==' http://good.test:@/x") == 0 && strstr(said, "HELLO good.test"));
    CHECK(!strstr(standin_last, "evil") && !strcasestr(standin_last, "proxy-"));

    /* not allowed: asked, and said why; nothing was looked up */
    int hits = standin_hits;
    looked_up = 0;
    CHECK(run("curl -sSf http://evil.test:@/x") != 0 && questions == 1 && !looked_up);
    CHECK(strstr(refused, "no connection to evil.test:") && strstr(refused, "not approved"));
    CHECK(run("curl -sSp http://evil.test:@/x") != 0 && strstr(said, "403"));
    CHECK(run("curl -sS -x socks5h://$FDX_SANDBOX_PROXY http://evil.test:@/x") != 0);
    CHECK(run("curl -sS http://evil.test:@/x") == 0 && strstr(said, "Connection blocked by network allowlist"));
    /* one no is enough for a command, however often it tries */
    questions = 0;
    CHECK(run("for i in 1 2 3; do curl -sSf http://evil.test:@/$i & done; wait; curl -sSf http://evil.test:@/") != 0 && questions == 1);
    /* a redirect is a request like every other */
    CHECK(run("curl -sSfL 'http://good.test:@/to?http://evil.test:@/x'") != 0 && !strstr(said, "HELLO"));
    CHECK(strstr(refused, "evil.test") && standin_hits == hits + 1);
    CHECK(run("curl -sSfL 'http://good.test:@/to?http://10.9.8.7:1/x'") != 0 && strstr(refused, "10.9.8.7:1"));

    /* a denied one is not asked about */
    host("evil.test", 1, 1);
    questions = 0;
    person_says = 1;
    CHECK(run("curl -sSf http://evil.test:@/x") != 0 && !questions && strstr(refused, "on the deny list"));
    CHECK(run("curl -sSf http://asked.test:@/x") == 0 && questions == 1 && !strcmp(asked_host, "asked.test|"));

    /* no request that the proxy could be led astray with */
    static const char *const BAD[] = { "GET / HTTP/1.1", "CONNECT good.test HTTP/1.1", "CONNECT good.test:0 HTTP/1.1",
        "CONNECT good.test:99999 HTTP/1.1", "GET http://x\\x40good.test/ HTTP/1.1", "GET ftp://good.test:@/ HTTP/1.1", "hello" };
    hits = standin_hits;
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        char *c = xstrdupf("exec 3<>/dev/tcp/${FDX_SANDBOX_PROXY/://}; printf '%s\\r\\n\\r\\n' >&3; head -1 <&3", BAD[i]);
        if (run(c) != 0 || !strstr(said, "HTTP/1.1 40")) { fails++; printf("FAIL request %s: %s\n", BAD[i], said); }
        free(c);
    }
    CHECK(standin_hits == hits);
}

static void test_addresses(void) {
    static const struct { const char *url, *why; } T[] = {
        { "inside.test", "private address, 10.1.2.3" }, { "meta.test", "private address, 169.254.169.254" },
        { "six.test", "loopback address, 127.0.0.1" }, { "local6.test", "private address, fd00::1" }, { "evil.test", "loopback address" } };
    allow_standin();
    box->nhosts = 0;
    questions = 0;
    person_says = 1;                /* also when the person said yes to the name */
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        char *c = xstrdupf("curl -sSf http://%s:@/", T[i].url);
        if (run(c) == 0 || !strstr(refused, T[i].why)) { fails++; printf("FAIL %s: %s\n", T[i].url, refused); }
        free(c);
    }
    /* by number: judged as what it is, and the person learns that */
    questions = 0;
    CHECK(run("curl -sSf --noproxy '' http://127.0.0.1:@/") == 0 && questions == 1 && strstr(asked_host, "127.0.0.1|This is your own computer"));
    CHECK(run("curl -sSf --noproxy '' http://localhost:@/") == 0 && strstr(asked_host, "localhost|This is your own computer"));
    person_says = 0;
    CHECK(run("curl -sSfp --noproxy '' http://2130706433:@/") != 0 && strstr(refused, "127.0.0.1:"));
    CHECK(run("curl -sSfp --noproxy '' 'http://[::ffff:127.0.0.1]:@/'") != 0 && strstr(refused, "127.0.0.1:"));
    CHECK(run("curl -sSf http://10.9.8.7:@/") != 0 && strstr(asked_host, "private network"));
    /* a name with an allowed address beside it, and with a forbidden one */
    allow_standin();
    host("six.test", 0, 0);
    CHECK(run("curl -sSf http://six.test:@/") == 0);
    host("127.0.0.1", 1, 0);
    CHECK(run("curl -sSf http://six.test:@/") != 0 && strstr(refused, "127.0.0.1, which is on the deny list"));
}

static void test_time(void) {
    allow_standin();
    /* the time of a command does not run while the person thinks */
    person_says = 1;
    hold_ms = 2500;
    CHECK(run_ms("curl -sSf http://asked.test:@/x >/dev/null; curl -sSf http://good.test:@/", 1500) == 0 && strstr(said, "HELLO"));
    /* the command ends while somebody is asked */
    hold_ms = 60000;
    int64_t from = now_ms();
    CHECK(run("curl -sSf -m 1 http://asked.test:@/x") != 0 && now_ms() - from < 10000);
    hold_ms = 0;
}

static void test_others(void) {
    /* the person's own proxy: here the stand-in, which gets everything unchecked */
    allow_standin();
    questions = 0;
    box->http_port = standin_port;
    CHECK(run("curl -sSf http://whatever.test/x") == 0 && strstr(said, "HELLO whatever.test") && !questions);
    CHECK(strstr(standin_last, "GET http://whatever.test/x"));
    CHECK(run("curl -sSf -x socks5h://$FDX_SANDBOX_PROXY http://good.test:@/x") == 0);
    box->http_port = 1;
    CHECK(run("curl -sSf http://good.test:@/x") != 0 && strstr(refused, "httpProxyPort"));

    /* the company's proxy: asked only for what is allowed */
    allow_standin();
    person_says = 0;
    char *at = xstrdupf("http://us%%20er:pw@company-proxy.test:%d", standin_port);
    setenv("https_proxy", at, 1);
    setenv("no_proxy", "good.test", 1);
    host("far.example", 0, 0);
    CHECK(run("curl -sS https://far.example/") != 0 && strstr(standin_last, "CONNECT far.example:443 HTTP/1.1"));
    CHECK(strstr(standin_last, "Proxy-Authorization: Basic dXMgZXI6cHc=\r\n"));
    standin_last[0] = 0;
    CHECK(run("curl -sS https://evil.test/") != 0 && !standin_last[0]);
    CHECK(run("curl -sSp http://good.test:@/x") == 0 && strstr(said, "HELLO"));             /* no_proxy */
    setenv("https_proxy", "https://company-proxy.test", 1);
    CHECK(run("curl -sS https://far.example/") != 0 && strstr(refused, "http:// address"));
    unsetenv("https_proxy");
    unsetenv("no_proxy");
    free(at);

    /* ssh gets there with fdx itself */
    CHECK(run("[ -n \"$GIT_SSH_COMMAND\" ] && p=${GIT_SSH_COMMAND#*ProxyCommand=\\'} && p=${p%% *} && "
              "printf 'GET / HTTP/1.1\\r\\nHost: ssh\\r\\n\\r\\n' | $p --sandbox-connect good.test @") == 0 && strstr(said, "HELLO ssh"));
    CHECK(run("p=${GIT_SSH_COMMAND#*ProxyCommand=\\'}; ${p%% *} --sandbox-connect evil.test 22 </dev/null") != 0 && strstr(said, "blocked by network"));

    /* fdx is gone: so is its port */
    int child, port;
    char self[PATH_MAX];
    BoxNet *net = boxnet_start(cfg, box, NULL, &child, &port);
    CHECK(self_exe_path(self, sizeof self) == 0);
    boxnet_end(net);
    const char *const av[] = { self, "--sandbox-net", "--", "/bin/sh", "-c", "echo \"[$HTTPS_PROXY]\"", NULL };
    ExecSpec x = { .argv = av, .cwd = "/", .timeout_ms = 20000, .keep = 1000, .close_fds = 1, .pass_fd = child };
    ToolResult t = tool_exec(&x);
    CHECK(t.ok && strstr(t.out, "has no network") && strstr(t.out, "[]"));
    tr_free(&t);
    close(child);
}

int main(int argc, char **argv) {
    int step = boxnet_main(argc, argv);
    if (step >= 0) return step;
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; BOXNET_TO_PROXY[i]; i++) unsetenv(BOXNET_TO_PROXY[i]);
    unsetenv("no_proxy"); unsetenv("NO_PROXY"); unsetenv("GIT_SSH_COMMAND"); unsetenv("GIT_SSH");
    cfg = xcalloc(1, sizeof *cfg);
    box = xcalloc(1, sizeof *box);
    test_names();
    test_lists();
#ifdef __linux__
    if (system("command -v curl >/dev/null") == 0) {
        boxnet_name_test = standin_name;
        boxnet_set_ask(person);
        standin_start();
        test_http();
        test_addresses();
        test_time();
        test_others();
    } else printf("test_boxnet: SKIPPED what needs curl\n");
#endif
    free(said); free(refused); free(cfg); free(box);
    printf(fails ? "test_boxnet: %d FAILED\n" : "test_boxnet: ok\n", fails);
    return fails != 0;
}
