/* The sandbox for commands, with real commands in it. Where it cannot run,
 * the parts that need it are skipped with a message; FDX_NEED_SANDBOX=1 makes
 * that a failure. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/agent/boxnet.h"
#include "../src/agent/sandbox.h"
#include "../src/engine/engine.h"
#include "../src/permissions.h"
#include "../src/trust.h"

#include "net_standin.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/un.h>
#include <unistd.h>

static int fails;
#define CHECK(x) do { if (!(x)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static char base[400], home[420], proj[440], added[440];
static Config *cfg;
static char *said;

static void put(const char *path, const char *text) {
    char *dir = xstrdup(path);
    *strrchr(dir, '/') = 0;
    fs_mkdir_p(dir);
    free(dir);
    CHECK(fs_write_file(path, text, strlen(text)) == 0);
}
#define PUT(text, ...) do { char *p_ = xstrdupf(__VA_ARGS__); put(p_, text); free(p_); } while (0)
static int there(const char *dir, const char *name) {
    char *p = path_join(dir, name);
    int is = fs_exists(p);
    free(p);
    return is;
}

/* exit code of a command in the sandbox; its output in `said` */
static int in_box(const char *cmd) {
    const char *const av[] = { "/bin/bash", "-c", cmd, NULL };
    ExecSpec x = { .argv = av, .cwd = proj, .timeout_ms = 20000, .keep = 4000 };
    SandboxUse u = { cfg, proj, NULL, NULL, NULL };
    ToolResult t = sandbox_exec(&u, &x, NULL);
    free(said);
    said = xstrdupf("%s%s", t.out ? t.out : "", t.code < 0 && t.err ? t.err : "");
    int code = t.code;
    tr_free(&t);
    return code;
}
static void sh(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sh(const char *fmt, ...) {
    char cmd[2000];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    CHECK(system(cmd) == 0);
}

/* the settings: of the person, of the project, and how far it is trusted */
static void settings(const char *user, const char *project, int level) {
    PUT(user, "%s/.claude/settings.json", home);
    PUT(project, "%s/.claude/settings.json", proj);
    config_load(cfg, NULL);
    config_load_settings(cfg, proj, level);
}

static int has(int what, const char *path) {
    for (int i = 0; i < cfg->box.npaths; i++)
        if (cfg->box.paths[i].what == what && !strcmp(cfg->box.paths[i].path, path)) return 1;
    return 0;
}

static void test_settings(void) {
    settings("{}", "{}", PROJECT_TRUSTED);
    CHECK(!cfg->sandbox_enabled && !sandbox_active(cfg) && !sandbox_problem(cfg));      /* off by default */
    const char *all = "{\"sandbox\":{\"enabled\":true,\"autoAllowBashIfSandboxed\":true,\"excludedCommands\":[\"docker *\"],"
        "\"network\":{\"allowedDomains\":[\"example.com\"]},\"credentials\":{\"envVars\":[{\"name\":\"A_TOKEN\",\"mode\":\"deny\"}]},"
        "\"filesystem\":{\"allowWrite\":[\"./out\",\"~/w\",\"//etc/x\"],\"denyWrite\":[\"/a/b/\"],\"denyRead\":[\"secret/**\"],"
        "\"allowRead\":[\".\"]}}}";
    char *p = xstrdupf("%s/out", proj), *w = xstrdupf("%s/w", home), *s = xstrdupf("%s/secret", proj);
    settings("{}", all, PROJECT_TRUSTED);
    CHECK(cfg->sandbox_enabled && cfg->box.auto_allow && cfg->box.ncommands == 1 && cfg->box.nhosts == 1 && cfg->box.nvars == 1);
    CHECK(has(BOX_ALLOW_WRITE, p) && has(BOX_ALLOW_WRITE, w) && has(BOX_ALLOW_WRITE, "/etc/x"));
    CHECK(has(BOX_DENY_WRITE, "/a/b") && has(BOX_DENY_READ, s) && has(BOX_ALLOW_READ, proj));
    /* one that is not trusted only takes away */
    settings("{}", all, PROJECT_UNTRUSTED);
    CHECK(cfg->sandbox_enabled && !cfg->box.auto_allow && !cfg->box.ncommands && cfg->box.nvars == 1);
    CHECK(!has(BOX_ALLOW_WRITE, p) && has(BOX_DENY_WRITE, "/a/b") && has(BOX_DENY_READ, s) && !has(BOX_ALLOW_READ, proj));
    const char *on = "{\"sandbox\":{\"enabled\":true,\"failIfUnavailable\":true,\"allowUnsandboxedCommands\":false}}";
    const char *off = "{\"sandbox\":{\"enabled\":false,\"failIfUnavailable\":false,\"allowUnsandboxedCommands\":true,"
                      "\"filesystem\":{\"disabled\":true},\"credentials\":{\"preset\":\"none\"}}}";
    settings(on, off, PROJECT_UNTRUSTED);
    CHECK(cfg->sandbox_enabled && cfg->sandbox_required && cfg->box.strict);
    settings(on, off, PROJECT_PRINT);
    CHECK(cfg->sandbox_enabled && cfg->sandbox_required && cfg->box.strict);
    /* a trusted one decides, but not about what is the person's alone */
    settings(on, off, PROJECT_TRUSTED);
    CHECK(!cfg->sandbox_enabled && !cfg->sandbox_required && cfg->box.strict);
    CHECK(!cfg->box.open_files && !cfg->box.show_credentials);
    settings(off, on, PROJECT_TRUSTED);
    CHECK(cfg->sandbox_enabled && cfg->box.strict && cfg->box.open_files && cfg->box.show_credentials);
    free(p); free(w); free(s);

    char *file = xstrdupf("%s/.fdx/settings.local.json", proj);
    PUT("{\"permissions\":{\"deny\":[\"Read(x)\"]}}", "%s", file);
    CHECK(config_sandbox_set(file, 1, 0, -1) == 0);
    char *text = NULL;
    size_t n = 0;
    CHECK(fs_read_file(file, &text, &n) == 0 && strstr(text, "Read(x)") && strstr(text, "\"enabled\":true") &&
          !strstr(text, "allowUnsandboxedCommands"));
    free(text);
    PUT("not json", "%s", file);
    CHECK(config_sandbox_set(file, 1, 0, -1) != 0);             /* nothing is written over */
    unlink(file);
    free(file);
    sh("rmdir '%s/.fdx'", proj);
}

/* Which hosts and ports count, from whom. */
static int own_port(void) {
    Sb b; sb_init(&b);
    sandbox_report(cfg, &b);
    int is = b.s && strstr(b.s, "your own proxy") != NULL;
    sb_free(&b);
    return is;
}

static void test_net_settings(void) {
    const char *on = "{\"sandbox\":{\"enabled\":true}}";
    const char *all = "{\"sandbox\":{\"network\":{\"allowedDomains\":[\"a.test\"],\"deniedDomains\":[\"b.test\"],\"httpProxyPort\":8080,"
                      "\"socksProxyPort\":70000,\"strictAllowlist\":false,\"allowLocalBinding\":true,\"allowUnixSockets\":[\"~/s\"]}}}";
    settings(on, all, PROJECT_UNTRUSTED);
    CHECK(cfg->box.nhosts == 1 && cfg->box.hosts[0].denies && !cfg->box.http_port && !cfg->box.local_binding && !cfg->box.npaths);
    settings(on, all, PROJECT_PRINT);
    CHECK(cfg->box.nhosts == 1 && !cfg->box.http_port);
    settings(on, all, PROJECT_TRUSTED);
    CHECK(cfg->box.nhosts == 2 && cfg->box.http_port == 8080 && !cfg->box.socks_port && cfg->box.local_binding && cfg->box.npaths == 1);
    CHECK(sandbox_problem(cfg) || own_port());
    /* a person who closed something keeps it closed */
    static const char *const CLOSED[] = { "\"network\":{\"strictAllowlist\":true}",
        "\"network\":{\"deniedDomains\":[\"c.test\"]}", "\"allowUnsandboxedCommands\":false" };
    for (size_t i = 0; i < sizeof CLOSED / sizeof *CLOSED; i++) {
        char *user = xstrdupf("{\"sandbox\":{\"enabled\":true,%s}}", CLOSED[i]);
        settings(user, all, PROJECT_TRUSTED);
        CHECK(!own_port() && (cfg->box.only_listed == (i == 0)));
        free(user);
    }
    settings(on, "{\"sandbox\":{\"network\":{\"strictAllowlist\":true}}}", PROJECT_TRUSTED);
    CHECK(!cfg->box.only_listed);               /* as documented a project cannot turn it on either */
}

static void test_excluded(void) {
    settings("{\"sandbox\":{\"enabled\":true,\"excludedCommands\":[\"docker *\",\"git *\",\"cd *\",\"make\"]}}", "{}", PROJECT_TRUSTED);
    static const struct { const char *cmd; int out; } T[] = {
        { "docker ps", 1 }, { "docker ps && docker build .", 1 }, { "make", 1 }, { "git clone u vendor/lib", 1 },
        { "docker ps 2>&1", 1 },
        { "make up", 0 }, { "npm ci && docker build .", 0 }, { "cd build && docker ps", 0 }, { "docker ps; id", 0 },
        { "docker ps $(id)", 0 }, { "docker ps `id`", 0 }, { "(docker ps)", 0 }, { "docker ps > x", 0 }, { "docker ps & id", 0 },
        { "/usr/bin/docker ps", 0 }, { "sudo docker ps", 0 }, { "D=docker; $D ps", 0 }, { "docker ps | sh", 0 },
        { "if true; then docker ps; fi", 0 }, { "docker ps\nid", 0 }, { "docker run <<EOF\nx\nEOF", 0 },
        { "git clone u ~/tools", 0 }, { "git clone u /opt/x", 0 }, { "git worktree add ../x", 0 },
        { "git -C . clone u /opt/x", 0 }, { "PATH=. docker ps", 0 }, { "", 0 },
    };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++)
        if (sandbox_excluded(cfg, T[i].cmd) != T[i].out) { fails++; printf("FAIL excluded: %s\n", T[i].cmd); }
}

static void test_missing(void) {
    char *path = xstrdup(getenv("PATH"));
    settings("{\"sandbox\":{\"enabled\":true,\"failIfUnavailable\":true}}", "{}", PROJECT_TRUSTED);
    setenv("PATH", "/nonexistent", 1);
    /* another key: the answer for this one is not kept from before */
    cfg->box.nested_userns = 1;
#ifdef __linux__
    const char *why = sandbox_problem(cfg);
    CHECK(why && strstr(why, "bubblewrap is not installed") && !sandbox_active(cfg));
    CHECK(sandbox_start_refused(cfg) && strstr(sandbox_start_refused(cfg), "sandbox required but unavailable"));
    Sb b; sb_init(&b);
    CHECK(sandbox_start_note(cfg, &b) && strstr(b.s, "commands run without it"));
    sb_free(&b);
    cfg->sandbox_required = 0;
    CHECK(!sandbox_start_refused(cfg));
#endif
    setenv("PATH", path, 1);
    free(path);
}

static void test_files(void) {
    char cmd[1200];
    CHECK(in_box("echo a > new && cat new") == 0 && !strcmp(said, "a\n") && there(proj, "new"));
    snprintf(cmd, sizeof cmd, "echo a > %s/new", added);
    CHECK(in_box(cmd) == 0 && there(added, "new"));
    CHECK(in_box("echo a > $TMPDIR/new && rm $TMPDIR/new") == 0);
    snprintf(cmd, sizeof cmd, "echo a > %s/new", home);
    CHECK(in_box(cmd) != 0 && !there(home, "new"));
    snprintf(cmd, sizeof cmd, "echo a > %s/outside", base);
    CHECK(in_box(cmd) != 0 && !there(base, "outside"));
    snprintf(cmd, sizeof cmd, "ln -s %s l && echo a > l/outside", base);        /* through a link of its own */
    CHECK(in_box(cmd) != 0 && !there(base, "outside"));

    /* settings, hooks and what other programs run */
    static const char *const NO[] = {
        "echo '{}' > .claude/settings.json", "echo '{}' > .claude/settings.local.json", "mkdir .claude/skills",
        "mv .claude .c", "rm -r .claude", "mkdir .fdx/x", "echo '{}' > .fdx/settings.json", "echo '{}' > .mcp.json",
        "echo x > .git/hooks/pre-commit", "echo x >> .git/config", "git config core.fsmonitor x", "mv .git .g",
        "mv .git/hooks .git/h", "echo x > .vscode/tasks.json", "mv .vscode v", "echo x > sub/../.claude/x" };
    for (size_t i = 0; i < sizeof NO / sizeof *NO; i++)
        if (in_box(NO[i]) == 0) { fails++; printf("FAIL it ran: %s\n", NO[i]); }
    CHECK(there(proj, ".claude/settings.json") && !there(proj, ".mcp.json") && !there(proj, ".fdx"));   /* nothing stays */
    CHECK(in_box("git add new && git commit -qm x && git log --oneline | grep -q x") == 0);
    CHECK(in_box("echo ../../evil > .git/commondir") == 0 && !there(proj, ".git/commondir"));

    /* somebody else's file in the place of an empty one stays */
    PUT("{}", "%s/.mcp.json", proj);
    CHECK(in_box("cat .mcp.json") == 0 && there(proj, ".mcp.json"));
    sh("rm '%s/.mcp.json'", proj);
}

static void test_reads(void) {
    char cmd[2000];
    snprintf(cmd, sizeof cmd, "cat %s/.ssh/id_x", home);
    CHECK(in_box(cmd) != 0 && !strstr(said, "PRIVATE"));
    snprintf(cmd, sizeof cmd, "cat %s/.ssh/known_hosts %s/.ssh/id_x.pub", home, home);
    CHECK(in_box(cmd) == 0 && strstr(said, "host1") && strstr(said, "public1"));
    snprintf(cmd, sizeof cmd, "cat %s/.config/fdx/auth/credentials.json", home);
    CHECK(in_box(cmd) != 0 && !strstr(said, "PRIVATE"));
    snprintf(cmd, sizeof cmd, "cat %s/.fdx/auth.json %s/.fdx/auth/credentials.json", home, home);
    CHECK(in_box(cmd) != 0 && !strstr(said, "PRIVATE"));
    snprintf(cmd, sizeof cmd, "cat %s/.fdx/rules/r.md", home);
    CHECK(in_box(cmd) == 0 && strstr(said, "no secret"));
    /* a key is stored while a command runs: the new file is as closed as the old */
    pid_t pid = fork();
    if (pid == 0) {
        for (int i = 0; i < 200 && !there(proj, "running"); i++) usleep(50 * 1000);
        PUT("PRIVATE", "%s/.fdx/auth.json.new", home);
        sh("mv '%s/.fdx/auth.json.new' '%s/.fdx/auth.json' && touch '%s/replaced'", home, home, proj);
        _exit(0);
    }
    snprintf(cmd, sizeof cmd, "touch running; for i in $(seq 100); do [ -e replaced ] && break; sleep 0.1; done; [ -e replaced ] && echo seen; "
             "cat %s/.fdx/auth.json %s/.fdx/auth.json.new", home, home);
    CHECK(in_box(cmd) != 0 && strstr(said, "seen") && !strstr(said, "PRIVATE"));
    waitpid(pid, NULL, 0);
    sh("rm '%s/running' '%s/replaced'", proj, proj);
    snprintf(cmd, sizeof cmd, "cat %s/notes", home);
    CHECK(in_box(cmd) == 0);

    char *user = xstrdupf("{\"sandbox\":{\"enabled\":true,%s\"filesystem\":{\"denyRead\":[\"%s/sub/*.key\",\"~/notes\",\"%s/deep/**/*.key\",\"%s\"],"
        "\"allowWrite\":[\"%s/may\",\"%s/may/not/but\"],\"denyWrite\":[\"%s/may/not\",\"%s/keep\"],\"allowRead\":[\"~/.ssh/id_x\"]},"
        "\"credentials\":{\"envVars\":[{\"name\":\"A_TOKEN\",\"mode\":\"deny\"}]}},"
        "\"permissions\":{\"deny\":[\"Read(.env)\",\"Edit(/fixed.txt)\"]}}",
        cfg->box.weak_proc ? "\"enableWeakerNestedSandbox\":true," : "", proj, proj, proj, base, base, base, proj);
    settings(user, "{\"sandbox\":{\"filesystem\":{\"allowRead\":[\"~/.gnupg\"]}}}", PROJECT_TRUSTED);
    free(user);
    CHECK(in_box("cat sub/a.key") != 0 && in_box("cat sub/a.txt") == 0);
    CHECK(in_box("cat deep/er/one.key") != 0 && in_box("cat deep/er/another-one.key") != 0 && in_box("rm -r deep/er") != 0);
    CHECK(in_box("cat .env") != 0 && in_box("cat sub/.env") != 0 && !strstr(said, "PRIVATE"));
    CHECK(in_box("echo x > fixed.txt") != 0 && in_box("rm fixed.txt") != 0 && in_box("cat fixed.txt") == 0);
    CHECK(in_box("echo x > keep") != 0 && !there(proj, "keep"));
    CHECK(in_box(cmd) != 0);
    snprintf(cmd, sizeof cmd, "echo a > %s/may/new", base);
    CHECK(in_box(cmd) == 0);
    snprintf(cmd, sizeof cmd, "echo a > %s/may/not/new", base);
    CHECK(in_box(cmd) != 0);
    snprintf(cmd, sizeof cmd, "echo a > %s/may/not/but/new", base);
    CHECK(in_box(cmd) != 0);                                    /* a wish to deny goes first */
    snprintf(cmd, sizeof cmd, "cat %s/.ssh/id_x", home);
    CHECK(in_box(cmd) == 0 && strstr(said, "PRIVATE"));         /* the person opened it */
    snprintf(cmd, sizeof cmd, "cat %s/.gnupg/k", home);
    CHECK(in_box(cmd) != 0);                                    /* a project cannot */
    setenv("A_TOKEN", "PRIVATE", 1);
    CHECK(in_box("echo \"[$A_TOKEN]\"") == 0 && !strcmp(said, "[]\n"));
}

/* fdx dies while the command runs */
static void *end_soon(void *net) { msleep(700); boxnet_end(net); return NULL; }

static void test_network(void) {
    if (system("command -v curl >/dev/null") != 0) { printf("test_sandbox: SKIPPED the network: no curl\n"); return; }
    standin_start();
    boxnet_name_test = standin_name;
    char *user = xstrdupf("{\"sandbox\":{\"enabled\":true,%s\"network\":{\"allowedDomains\":[\"good.test\",\"127.0.0.1:%d\"]}}}",
                          cfg->box.weak_proc ? "\"enableWeakerNestedSandbox\":true," : "", standin_port);
    settings(user, "{}", PROJECT_TRUSTED);
    free(user);
    char cmd[1000];
    snprintf(cmd, sizeof cmd, "curl -sSf http://good.test:%d/", standin_port);
    CHECK(in_box(cmd) == 0 && strstr(said, "HELLO good.test"));
    snprintf(cmd, sizeof cmd, "curl -sSfp http://good.test:%d/", standin_port);
    CHECK(in_box(cmd) == 0 && strstr(said, "HELLO good.test"));
    int hits = standin_hits;
    /* around the proxy: by number, by another number, with no proxy at all */
    static const char *const AROUND[] = {
        "curl -sSf --noproxy '*' http://127.0.0.1:%d/", "curl -sSf --noproxy '*' http://2130706433:%d/",
        "env -u http_proxy -u HTTP_PROXY -u ALL_PROXY -u all_proxy curl -sSf http://127.0.0.1:%d/",
        "exec 5<>/dev/tcp/127.0.0.1/%d", "unset HTTPS_PROXY https_proxy; exec 5<>/dev/udp/192.0.2.1/%d && echo x >&5",
        "curl -sSf http://evil.test:%d/" };
    for (size_t i = 0; i < sizeof AROUND / sizeof *AROUND; i++) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
        snprintf(cmd, sizeof cmd, AROUND[i], standin_port);
#pragma GCC diagnostic pop
        if (in_box(cmd) == 0) { fails++; printf("FAIL it got out: %s\n", cmd); }
    }
    CHECK(standin_hits == hits);
    CHECK(in_box("[ ! -e /proc/self/fd/3 ]") == 0);         /* the way to fdx is not left open */
    /* its own loopback works */
    if (system("command -v python3 >/dev/null") == 0)
        CHECK(in_box("python3 -m http.server 8123 --bind 127.0.0.1 >/dev/null 2>&1 & sleep 1.5; curl -sSf http://127.0.0.1:8123/ >/dev/null") == 0);

    snprintf(cmd, sizeof cmd, "curl -sSf http://good.test:%d/one; sleep 1.5; curl -sSf http://good.test:%d/two || "
             "curl -sSf --noproxy '*' http://127.0.0.1:%d/three || echo closed", standin_port, standin_port, standin_port);
    const char *const av[] = { "/bin/bash", "-c", cmd, NULL };
    BoxedCommand b;
    char err[300];
    pthread_t t;
    CHECK(sandbox_wrap(cfg, proj, proj, av, NULL, NULL, &b, err, sizeof err) == 0 && b.net);
    CHECK(pthread_create(&t, NULL, end_soon, b.net) == 0);
    ExecSpec x = { .argv = (const char *const *)b.argv, .cwd = proj, .timeout_ms = 20000, .keep = 4000, .close_fds = 1, .pass_fd = b.pass_fd };
    ToolResult r = tool_exec(&x);
    CHECK(r.ok && strstr(r.out, "HELLO") && strstr(r.out, "closed") && standin_hits == hits + 1);
    pthread_join(t, NULL);
    b.net = NULL;
    close(b.pass_fd);
    sandbox_done(&b);
    tr_free(&r);
    boxnet_name_test = NULL;
}

static void test_ways_out(void) {
    /* the network, also that of this machine */
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t n = sizeof a;
    CHECK(bind(s, (struct sockaddr *)&a, sizeof a) == 0 && listen(s, 5) == 0 && getsockname(s, (struct sockaddr *)&a, &n) == 0);
    char cmd[1400];
    snprintf(cmd, sizeof cmd, "exec 3<>/dev/tcp/127.0.0.1/%d", ntohs(a.sin_port));
    CHECK(in_box(cmd) != 0);
    close(s);
    /* a socket of the file system leads to a program outside */
    if (system("command -v python3 >/dev/null") == 0) {
        struct sockaddr_un u = { .sun_family = AF_UNIX };
        snprintf(u.sun_path, sizeof u.sun_path, "%s/s", base);
        int l = socket(AF_UNIX, SOCK_STREAM, 0);
        CHECK(bind(l, (struct sockaddr *)&u, sizeof u) == 0 && listen(l, 5) == 0);
        snprintf(cmd, sizeof cmd, "python3 -c 'import socket;socket.socket(socket.AF_UNIX).connect(\"%s\")'", u.sun_path);
        CHECK(in_box(cmd) != 0 && strstr(said, "Operation not permitted"));
        close(l);
    }
    /* what fdx has open does not go along */
    int fd = open(base, O_RDONLY | O_DIRECTORY);
    CHECK(fd >= 0 && dup2(fd, 47) == 47);
    CHECK(in_box("[ ! -e /proc/self/fd/47 ]") == 0);
    close(fd);
    close(47);
    /* no namespaces of its own, in which it could mount */
    if (system("command -v unshare >/dev/null && unshare -Ur true 2>/dev/null") == 0) CHECK(in_box("unshare -Ur true") != 0);
    /* a link in the place of what is closed */
    sh("mkdir '%s/other' && mv '%s/.claude' '%s/real' && ln -s real '%s/.claude'", proj, proj, proj, proj);
    CHECK(in_box("echo ran") == -1 && strstr(said, "is a link") && !strstr(said, "ran\n"));
    sh("rm '%s/.claude' && mv '%s/real' '%s/.claude'", proj, proj, proj);
}

/* What hooks, the status line and servers start outside is not written by a command. */
static void test_started_outside(void) {
    PUT("x", "%s/tools/lint.sh", proj);
    PUT("x", "%s/tools/two words.py", proj);
    PUT("x", "%s/tools/other.sh", proj);
    PUT("x", "%s/line.sh", proj);
    PUT("x", "%s/key.sh", proj);
    PUT("x", "%s/srv/server.js", proj);
    PUT("x", "%s/real/run.js", proj);
    sh("mkdir -p '%s/bin' && ln -s ../real/run.js '%s/bin/run'", proj, proj);
    settings("{\"sandbox\":{\"enabled\":true,\"enableWeakerNestedSandbox\":true},\"apiKeyHelper\":\"sh ./key.sh\","
             "\"statusLine\":{\"type\":\"command\",\"command\":\"FOO=1 $CLAUDE_PROJECT_DIR/line.sh | cat\"},"
             "\"hooks\":{\"Stop\":[{\"hooks\":[{\"type\":\"command\",\"command\":\"\\\"$CLAUDE_PROJECT_DIR\\\"/tools/lint.sh --fix\"},"
             "{\"type\":\"command\",\"command\":\"bash -c 'cd . && bin/run'\"},"
             "{\"type\":\"command\",\"command\":\"python3\",\"args\":[\"tools/two words.py\"]}]}]}}", "{}", PROJECT_TRUSTED);
    sandbox_keep(proj, "--entry=srv/server.js");
    static const char *const NO[] = {
        "echo y > tools/lint.sh", "mv tools t", "rm tools/lint.sh", "echo y > 'tools/two words.py'", "echo y > line.sh",
        "echo y > key.sh", "echo y > srv/server.js", "mv srv s", "echo y > real/run.js", "echo y > new && mv -f new bin/run" };
    for (size_t i = 0; i < sizeof NO / sizeof *NO; i++)
        if (in_box(NO[i]) == 0) { fails++; printf("FAIL it ran: %s\n", NO[i]); }
    CHECK(in_box("echo y > tools/other.sh && echo y > tools/new && cat tools/lint.sh") == 0);
    /* the folder of a plugin of this session */
    PUT("{}", "%s/plug/hooks/hooks.json", proj);
    PUT("x", "%s/plug/run.sh", proj);
    PUT("x", "%s/bin/program", proj);
    char dirs[900];
    snprintf(dirs, sizeof dirs, "%s/plug", proj);
    setenv("CLAUDE_CODE_PLUGIN_DIRS", dirs, 1);
    CHECK(in_box("echo y > plug/run.sh") != 0 && in_box("echo y > plug/hooks/hooks.json") != 0 && in_box("mv plug p") != 0);
    snprintf(dirs, sizeof dirs, "/none:%s", proj);          /* the project is one */
    setenv("CLAUDE_CODE_PLUGIN_DIRS", dirs, 1);
    CHECK(in_box("echo y > bin/program") != 0 && in_box("echo y > tools/other.sh") == 0);
    unsetenv("CLAUDE_CODE_PLUGIN_DIRS");
    settings("{\"sandbox\":{\"enabled\":true,\"enableWeakerNestedSandbox\":true}}", "{}", PROJECT_TRUSTED);
    CHECK(in_box("echo y > tools/lint.sh") == 0 && in_box("echo y > srv/server.js") != 0);
}

static int adopt(void *pm, pid_t pid, int fd, const char *out, size_t n, const char *file) { return pm_adopt(pm, "it", "lead", pid, fd, out, n, file); }

/* All that an agent is told until `last` and shortly after it. */
static char *told(ProcMgr *pm, const char *last) {
    Sb all; sb_init(&all);
    for (int i = 0, after = 0; i < 1000 && after < 10; i++) {
        char *shown = NULL;
        pm_pump(pm);
        char *t = pm_watch_take(pm, "lead", 0, &shown);
        if (t) sb_add(&all, t);
        free(t); free(shown);
        after += strstr(all.s, last) != NULL;
        msleep(20);
    }
    return all.s;
}

/* The Monitor tool, and a command that moves to the background, stay in it. */
static void test_goes_on(void) {
    ProcMgr *pm = pm_new();
    char err[500] = "", cmd[1400];
    snprintf(cmd, sizeof cmd, "cat '%s/.ssh/id_x'; echo x > '%s/out1'; echo seen; exit 3", home, home);
    CHECK(sandbox_start(cfg, pm, proj, proj, cmd, "lead", "the watch", 20000, NULL, err, sizeof err) > 0);
    char *t = told(pm, "exit code 3");
    CHECK(strstr(t, "the watch:") && strstr(t, "seen\n") && strstr(t, "exit code 3") && !strstr(t, "PRIVATE") && !there(home, "out1"));
    free(t);
    /* it closed its output, so only its end tells that it is over: once */
    volatile int move = 1;
    snprintf(cmd, sizeof cmd, "exec >&- 2>&-; sleep 0.5; echo x > '%s/out2'; echo x > .claude/settings.json; touch moved; exit 5", home);
    const char *const av[] = { "/bin/bash", "-c", cmd, NULL };
    ExecSpec x = { .argv = av, .cwd = proj, .timeout_ms = 20000, .keep = 4000, .move = &move, .adopt = adopt, .adopt_ud = pm };
    SandboxUse u = { cfg, proj, NULL, pm, NULL };
    char *file = path_join(proj, ".claude/settings.json"), *was = NULL, *is = NULL;
    size_t n;
    CHECK(fs_read_file(file, &was, &n) == 0);
    ToolResult r = sandbox_exec(&u, &x, NULL);
    CHECK(r.ok && x.moved > 0 && pm_running_count(pm) == 1 && !there(proj, "moved"));
    tr_free(&r);
    t = told(pm, "exit code 5");
    char *first = strstr(t, "this command has ended with exit code 5");
    CHECK(first && !strstr(first + strlen("this command has ended"), "has ended"));
    CHECK(there(proj, "moved") && !there(home, "out2"));
    CHECK(fs_read_file(file, &is, &n) == 0 && was && is && !strcmp(was, is));
    free(t); free(file); free(was); free(is);
    pm_free(pm);
}

int main(int argc, char **argv) {
    int step = boxnet_main(argc, argv);
    if (step >= 0) return step;
    signal(SIGPIPE, SIG_IGN);
    const char *tmp = getenv("TMPDIR");
    snprintf(base, sizeof base, "%.300s/fdxboxXXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(base)) { perror("mkdtemp"); return 1; }
    char real[PATH_MAX];
    CHECK(realpath(base, real) != NULL);
    snprintf(base, sizeof base, "%.399s", real);
    snprintf(home, sizeof home, "%s/home", base);
    snprintf(proj, sizeof proj, "%s/home/proj", base);
    snprintf(added, sizeof added, "%s/added", base);
    fs_mkdir_p(proj);
    fs_mkdir_p(added);
    setenv("HOME", home, 1);
    static const char *const GONE[] = { "CLAUDE_CONFIG_DIR", "FDX_SETTINGS", "FDX_AUTH_FILE", "FDX_TRUST_FILE", "XDG_CONFIG_HOME", "GIT_DIR" };
    for (size_t i = 0; i < sizeof GONE / sizeof *GONE; i++) unsetenv(GONE[i]);
    cfg = xmalloc(sizeof *cfg);
    PUT("PRIVATE", "%s/.ssh/id_x", home);
    PUT("public1", "%s/.ssh/id_x.pub", home);
    PUT("host1", "%s/.ssh/known_hosts", home);
    PUT("PRIVATE", "%s/.gnupg/k", home);
    PUT("PRIVATE", "%s/.config/fdx/auth/credentials.json", home);
    PUT("{\"credentials\":{\"xai\":{\"type\":\"api_key\",\"key\":\"PRIVATE\"}}}", "%s/.fdx/auth.json", home);
    PUT("PRIVATE", "%s/.fdx/auth/credentials.json", home);
    PUT("no secret", "%s/.fdx/rules/r.md", home);
    PUT("n", "%s/notes", home);
    PUT("k", "%s/sub/a.key", proj);
    PUT("t", "%s/sub/a.txt", proj);
    PUT("k", "%s/deep/er/one.key", proj);
    PUT("k", "%s/deep/er/another-one.key", proj);
    PUT("k", "%s/deep/er/x/z.key", proj);
    PUT("PRIVATE", "%s/.env", proj);
    PUT("PRIVATE", "%s/sub/.env", proj);
    PUT("f", "%s/fixed.txt", proj);
    PUT("{}", "%s/.vscode/tasks.json", proj);
    PUT("x", "%s/may/not/but/x", base);
    sh("cd '%s' && git init -q && git config user.name n && git config user.email e", proj);

    CHECK(trust_set(proj, 1) == 0);        /* .claude counts like .fdx */
    test_settings();
    test_excluded();
    test_missing();
    test_net_settings();

    char err[200];
    CHECK(workdirs_add(proj, added, WORKDIR_SESSION, err, sizeof err) == 0);
    settings("{\"sandbox\":{\"enabled\":true}}", "{}", PROJECT_TRUSTED);
    const char *why = sandbox_problem(cfg);
    if (why) {
        printf("test_sandbox: the full sandbox cannot run here: %s\n", why);
        settings("{\"sandbox\":{\"enabled\":true,\"enableWeakerNestedSandbox\":true}}", "{}", PROJECT_TRUSTED);
        if (!getenv("FDX_NEED_SANDBOX")) why = sandbox_problem(cfg);
        if (!why) printf("test_sandbox: testing with enableWeakerNestedSandbox\n");
    }
    if (why) {
        printf("test_sandbox: SKIPPED what runs in it: %s\n", why);
        if (getenv("FDX_NEED_SANDBOX")) fails++;
    } else {
        test_files();
        test_reads();
        test_ways_out();
        test_network();
        test_goes_on();
        test_started_outside();
    }
    free(said);
    free(cfg);
    workdirs_clear();
    char *rm = xstrdupf("rm -rf '%s'", base);
    CHECK(strstr(rm, "/fdxbox") && system(rm) == 0);
    free(rm);
    printf(fails ? "test_sandbox: %d FAILED\n" : "test_sandbox: ok\n", fails);
    return fails != 0;
}
