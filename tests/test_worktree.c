/* fdx - test_worktree.c: git worktrees (src/worktree.c), and whose trust one
 * goes by. Every repository is made here; nothing is fetched. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/trust.h"
#include "../src/util.h"
#include "../src/worktree.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char top[PATH_MAX];

static const char *at(const char *fmt, ...) {
    static char buf[8][PATH_MAX];
    static int n;
    char *b = buf[n = (n + 1) % 8];
    va_list ap;
    size_t k = (size_t)snprintf(b, PATH_MAX, "%s/", top);
    va_start(ap, fmt);
    vsnprintf(b + k, PATH_MAX - k, fmt, ap);
    va_end(ap);
    return b;
}

static void sh(const char *dir, const char *cmd) {
    char line[PATH_MAX + 2000];
    snprintf(line, sizeof line, "cd '%s' && { %s; } >/dev/null 2>&1", dir, cmd);
    int rc = system(line);
    if (rc) { fprintf(stderr, "FAIL set-up: %s\n", cmd); fails++; }
}

static void put(const char *path, const char *text) { CHECK(fs_write_file(path, text, strlen(text)) == 0); }

static int has(const char *path, const char *text) {
    char *s = NULL;
    size_t n = 0;
    int ok = fs_read_file(path, &s, &n) == 0 && strstr(s, text);
    free(s);
    return ok;
}

static void repo(const char *dir) {
    CHECK(fs_mkdir_p(dir) == 0);
    sh(dir, "git init -q -b main . && echo one > a.txt && printf '.env\\n*.key\\nvendor/\\nnode_modules/\\n' > .gitignore && "
            "git add . && git commit -qm one");
}

static const WtOptions HEAD_BASE = { .from_head = 1, .links = "" }, FRESH = { .links = "" };

static void test_names(void) {
    static const char *const GOOD[] = { "a", "feature-auth", "v1.2_x", "team/fix-1", "agent-62330f34-3" };
    static const char *const BAD[] = { "", ".", "..", "../x", "a/../b", "/a", "a/", "a//b", ".git", "a b", "a+b", "a;b", "$(x)",
                                       "a..b", "a.", "x.lock", "a\nb", "\xc3\xa4", "a\\b", "#12" };
    for (size_t i = 0; i < sizeof GOOD / sizeof *GOOD; i++) CHECK(wt_name_ok(GOOD[i]));
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++)
        if (wt_name_ok(BAD[i])) { fprintf(stderr, "FAIL name accepted: %s\n", BAD[i]); fails++; }
    char longer[66];
    memset(longer, 'a', 65);
    longer[65] = 0;
    CHECK(!wt_name_ok(longer) && wt_name_ok(longer + 1) && !wt_name_ok(NULL));
    char made[40];
    wt_random_name(made, sizeof made);
    CHECK(wt_name_ok(made) && strchr(made, '-') != strrchr(made, '-'));
}

static void test_open_and_remove(void) {
    Worktree w, again;
    WtWork k;
    char err[500], text[120];
    const char *r = at("r");
    repo(r);
    CHECK(wt_open(&w, r, "team/one", &HEAD_BASE, err, sizeof err) == 0);
    CHECK(w.created && !strcmp(w.path, at("r/.claude/worktrees/team+one")) && !strcmp(w.branch, "worktree-team+one"));
    CHECK(fs_exists(at("r/.claude/worktrees/team+one/a.txt")) && wt_ours(r, w.path) && !wt_ours(r, at("r/other")));
    CHECK(!wt_work(&w, &k) && !k.files && !k.commits && !strcmp(k.branch, w.branch));

    /* the same name opens it, also from inside another worktree */
    CHECK(wt_open(&again, w.path, "team/one", &HEAD_BASE, err, sizeof err) == 0 && !again.created && !strcmp(again.path, w.path));

    /* work in it: a changed file, a new one, a commit */
    put(at("r/.claude/worktrees/team+one/a.txt"), "two\n");
    put(at("r/.claude/worktrees/team+one/new.txt"), "x\n");
    CHECK(wt_work(&w, &k) && k.files == 2 && k.commits == 0);
    sh(w.path, "git add a.txt && git commit -qm two");
    CHECK(wt_work(&w, &k) && k.files == 1 && k.commits == 1);
    wt_work_text(&k, text, sizeof text);
    CHECK(!strcmp(text, "1 changed file and 1 commit"));
    /* it is still seen when something else is checked out */
    sh(w.path, "git checkout -q --detach HEAD~1");
    CHECK(wt_work(&w, &k) && k.commits == 1 && !k.branch[0]);

    CHECK(wt_remove(&w, err, sizeof err) == 0 && !fs_exists(w.path));
    sh(r, "! git rev-parse --verify -q worktree-team+one");
    CHECK(has(at("r/a.txt"), "one"));

    /* one that lost its .git is not asked about with the main checkout's git */
    CHECK(wt_open(&w, r, "broken", &HEAD_BASE, err, sizeof err) == 0);
    CHECK(unlink(at("r/.claude/worktrees/broken/.git")) == 0);
    CHECK(wt_work(&w, &k) && k.unknown && wt_remove(&w, err, sizeof err) != 0 && fs_exists(w.path));
    CHECK(wt_open(&w, r, "broken", &HEAD_BASE, err, sizeof err) != 0 && strstr(err, "leftover"));

    /* one of the user's own is never removed */
    sh(r, "git worktree add -q ../mine -b mine");
    CHECK(wt_load(&w, at("mine")) != 0);
    /* no commit, no repository */
    CHECK(fs_mkdir_p(at("none")) == 0);
    CHECK(wt_open(&w, at("none"), "x", &FRESH, err, sizeof err) != 0 && strstr(err, "git repository"));
    sh(at("none"), "git init -q .");
    CHECK(wt_open(&w, at("none"), "x", &FRESH, err, sizeof err) != 0 && strstr(err, "no commit"));
}

static void test_no_way_out(void) {
    Worktree w;
    char err[500];
    const char *r = at("links");
    repo(r);
    CHECK(fs_mkdir_p(at("outside")) == 0);
    CHECK(symlink(at("outside"), at("links/.claude")) == 0);
    CHECK(wt_open(&w, r, "x", &HEAD_BASE, err, sizeof err) != 0 && strstr(err, "symlink"));
    CHECK(unlink(at("links/.claude")) == 0 && mkdir(at("links/.claude"), 0755) == 0);
    CHECK(symlink(at("outside"), at("links/.claude/worktrees")) == 0);
    CHECK(wt_open(&w, r, "x", &HEAD_BASE, err, sizeof err) != 0 && strstr(err, "symlink"));
    CHECK(unlink(at("links/.claude/worktrees")) == 0 && mkdir(at("links/.claude/worktrees"), 0755) == 0);
    CHECK(symlink(at("outside"), at("links/.claude/worktrees/x")) == 0);
    CHECK(wt_open(&w, r, "x", &HEAD_BASE, err, sizeof err) != 0 && strstr(err, "symlink"));
    CHECK(rmdir(at("outside")) == 0);            /* nothing was made there */

    /* a filter that the repository's own config names does not run */
    sh(r, "printf '*.txt filter=bad\\n' > .gitattributes && git add . && git commit -qm attributes && "
          "git config filter.bad.smudge 'touch ../ran; cat' && git config filter.bad.required true");
    CHECK(wt_open(&w, r, "y", &HEAD_BASE, err, sizeof err) == 0);
    CHECK(has(at("links/.claude/worktrees/y/a.txt"), "one"));
    sh(r, "test -z \"$(find .. -name ran)\"");
}

static void test_files_that_come_along(void) {
    Worktree w;
    WtWork k;
    char err[500];
    const char *r = at("inc");
    repo(r);
    put(at("inc/.env"), "SECRET\n");
    chmod(at("inc/.env"), 0600);
    put(at("inc/notes"), "not ignored\n");
    CHECK(fs_mkdir_p(at("inc/sub")) == 0 && fs_mkdir_p(at("inc/vendor/lib")) == 0 && fs_mkdir_p(at("inc/node_modules/x")) == 0);
    put(at("inc/sub/b.key"), "k\n");
    put(at("inc/vendor/lib/c.json"), "c\n");
    put(at("inc/vendor/lib/d.json"), "d\n");
    put(at("inc/node_modules/x/c.json"), "n\n");
    put(at("inc/.worktreeinclude"), "# what a new one needs\n.env\nnotes\n*.key\nvendor/**/c.json\n**/d.json\n");
    WtOptions o = { 1, "node_modules\n../outside\n/etc\n.git/hooks\nmissing\n" };
    CHECK(wt_open(&w, r, "z", &o, err, sizeof err) == 0);
#define IN(p) at("inc/.claude/worktrees/z/" p)
    struct stat st;
    CHECK(has(IN(".env"), "SECRET") && stat(IN(".env"), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(fs_exists(IN("sub/b.key")) && fs_exists(IN("vendor/lib/c.json")));
    CHECK(!fs_exists(IN("notes")));             /* it is not ignored */
    CHECK(!fs_exists(IN("vendor/lib/d.json"))); /* a leading double star does not reach into an ignored folder */
    CHECK(lstat(IN("node_modules"), &st) == 0 && S_ISLNK(st.st_mode) && fs_exists(IN("node_modules/x/c.json")));
    CHECK(!fs_exists(IN("missing")) && !fs_exists(at("inc/.claude/worktrees/outside")));
    CHECK(!wt_work(&w, &k));                    /* its own link is no work */
    CHECK(wt_remove(&w, err, sizeof err) == 0 && fs_exists(at("inc/node_modules/x/c.json")));
}

static void test_base(void) {
    Worktree w;
    char err[500];
    repo(at("remote"));
    sh(top, "git clone -q remote clone && cd clone && echo local >> a.txt && git commit -qam local");
    const char *r = at("clone");
    CHECK(wt_open(&w, r, "fresh", &FRESH, err, sizeof err) == 0 && !has(at("clone/.claude/worktrees/fresh/a.txt"), "local"));
    CHECK(wt_open(&w, r, "head", &HEAD_BASE, err, sizeof err) == 0 && has(at("clone/.claude/worktrees/head/a.txt"), "local"));
    /* a clean one that is opened again goes on from the newest default branch */
    sh(at("remote"), "echo later > later.txt && git add . && git commit -qm later");
    sh(r, "git fetch -q");
    CHECK(wt_open(&w, r, "fresh", &FRESH, err, sizeof err) == 0 && !w.created && fs_exists(at("clone/.claude/worktrees/fresh/later.txt")));
    sh(w.path, "echo mine > mine.txt && git add . && git commit -qm mine");
    sh(at("remote"), "echo last > last.txt && git add . && git commit -qm last");
    sh(r, "git fetch -q");
    CHECK(wt_open(&w, r, "fresh", &FRESH, err, sizeof err) == 0 && fs_exists(at("clone/.claude/worktrees/fresh/mine.txt")) &&
          !fs_exists(at("clone/.claude/worktrees/fresh/last.txt")));
}

/* Pull and merge requests of a forge, which here is a folder */
static void test_changes(void) {
    static const struct { const char *text; long number; int kind; } REF[] = {
        { "#12", 12, WT_ANY }, { "https://github.com/a/b/pull/7", 7, WT_PULL }, { "https://github.com/a/b/pull/7/files#x", 7, WT_PULL },
        { "https://gitlab.com/g/s/r/-/merge_requests/123", 123, WT_MERGE }, { "12", 0, 0 }, { "#", 0, 0 }, { "#1x", 0, 0 },
        { "#0", 0, 0 }, { "https://github.com/a/b/issues/7", 0, 0 }, { "https://github.com/a/b/pull/x", 0, 0 },
        { "file:///a/pull/7", 0, 0 }, { NULL, 0, 0 } };
    WtChange c;
    for (size_t i = 0; i < sizeof REF / sizeof *REF; i++) {
        int is = wt_change(REF[i].text, &c);
        if (is != (REF[i].number > 0) || (is && (c.number != REF[i].number || (int)c.kind != REF[i].kind))) {
            fprintf(stderr, "FAIL %s\n", REF[i].text ? REF[i].text : "NULL");
            fails++;
        }
    }
    Worktree w;
    char err[500];
    repo(at("forge"));
    sh(at("forge"), "git checkout -qb change && echo pull > pull.txt && git add . && git commit -qm pull && "
                    "git update-ref refs/pull/5/head HEAD && git update-ref refs/pull/6/head HEAD && "
                    "git update-ref refs/merge-requests/6/head main && git update-ref refs/merge-requests/8/head HEAD && "
                    "git checkout -q main && git branch -qD change");
    sh(top, "git clone -q forge user");
    char r[PATH_MAX];
    snprintf(r, sizeof r, "%s", at("user"));
    WtOptions o = { .links = "", .change = &c };
    CHECK(wt_change("#5", &c) && wt_open(&w, r, "pr-5", &o, err, sizeof err) == 0 && w.created);
    CHECK(fs_exists(at("user/.claude/worktrees/pr-5/pull.txt")) && !strcmp(w.branch, "worktree-pr-5"));
    CHECK(wt_open(&w, r, "pr-5", &o, err, sizeof err) == 0 && !w.created && fs_exists(at("user/.claude/worktrees/pr-5/pull.txt")));
    CHECK(wt_change("#8", &c) && wt_open(&w, r, "pr-8", &o, err, sizeof err) == 0);
    CHECK(wt_change("#6", &c) && wt_open(&w, r, "pr-6", &o, err, sizeof err) != 0 && strstr(err, "Cannot use PR/MR #6"));
    CHECK(wt_change("https://git.example.com/a/b/pull/6", &c) && wt_open(&w, r, "pr-6", &o, err, sizeof err) == 0 &&
          fs_exists(at("user/.claude/worktrees/pr-6/pull.txt")));
    CHECK(wt_change("#9", &c) && wt_open(&w, r, "pr-9", &o, err, sizeof err) != 0 && strstr(err, "Failed to fetch PR/MR #9"));
    /* nobody can be asked for a password: it fails at once */
    sh(top, "printf '#!/bin/sh\\n(: < /dev/tty) 2>/dev/null && echo tty >> \"%s/asked\"\\nexit 255\\n' \"$PWD\" > ask.sh && chmod +x ask.sh");
    sh(r, "git config core.sshCommand \"$PWD/../ask.sh\" && git remote set-url origin ssh://nowhere.invalid/x");
    CHECK(wt_change("#5", &c) && wt_open(&w, r, "pr-11", &o, err, sizeof err) != 0 && strstr(err, "Failed to fetch PR/MR #5"));
    CHECK(!fs_exists(at("asked")) && !fs_exists(at("user/.claude/worktrees/pr-11")));
    wt_careful(1);
    CHECK(wt_open(&w, r, "pr-12", &o, err, sizeof err) != 0 && strstr(err, "trust"));
    wt_careful(0);
}

static const char *g_used;
static int in_use(void *ud, const char *path) { (void)ud; return g_used && !strcmp(path, g_used); }

/* make it look as if nobody had been there for years */
static void age(const Worktree *w) {
    sh(w->path, "d=$(git rev-parse --absolute-git-dir) && find \"$PWD\" \"$d\" -exec touch -h -t 202001010000 {} +");
}

static void test_sweep(void) {
    Worktree w[9];
    char err[500];
    static const char *const NAME[9] = { "agent-1-1", "agent-1-2", "agent-1-3", "agent-1-4", "agent-1-5", "agent-1-6", "agent-1-7", "mine", "left" };
    repo(at("far"));
    sh(top, "git clone -q far swept");
    char r[PATH_MAX];
    snprintf(r, sizeof r, "%s", at("swept"));
    WtOptions held = { .from_head = 1, .links = "", .lock = 1 };
    for (int i = 0; i < 9; i++) CHECK(wt_open(&w[i], r, NAME[i], i == 0 || i == 5 ? &held : &HEAD_BASE, err, sizeof err) == 0);
    /* git itself refuses while this process holds it */
    sh(r, "! git worktree remove .claude/worktrees/agent-1-1 2>/dev/null");
    sh(w[1].path, "echo x > new.txt");                                          /* work */
    sh(w[2].path, "echo x > new.txt && git add . && git commit -qm unpushed");    /* a commit only here */
    sh(w[3].path, "echo x > new.txt && git add . && git commit -qm pushed && git push -q origin HEAD:refs/heads/topic && git fetch -q");
    sh(r, "git worktree lock --reason 'mine, do not touch' .claude/worktrees/agent-1-5");
    /* a lock of a session that is gone: no process has this number */
    sh(w[5].path, "printf 'fdx session 999999999' > \"$(git rev-parse --absolute-git-dir)/locked\"");
    wt_background(&w[8]);
    for (int i = 0; i < 9; i++) age(&w[i]);
    g_used = w[6].path;
    WtWork k;
    CHECK(!wt_work(&w[6], &k));                 /* looking at it is no use of it */
    CHECK(wt_sweep(r, 0, in_use, NULL) == 0);
    int n = wt_sweep(r, 30, in_use, NULL);
    if (n != 3) { fprintf(stderr, "FAIL %d swept\n", n); fails++; }
    /* gone: the pushed one, the one of a dead session, the background one */
    static const int THERE[9] = { 1, 1, 1, 0, 1, 0, 1, 1, 0 };
    for (int i = 0; i < 9; i++)
        if (fs_exists(w[i].path) != THERE[i]) { fprintf(stderr, "FAIL sweep: %s\n", NAME[i]); fails++; }
    wt_unlock(&w[0]);
    g_used = NULL;
    age(&w[0]);
    CHECK(wt_sweep(r, 30, in_use, NULL) == 2 && !fs_exists(w[0].path) && !fs_exists(w[6].path));
    /* a new one stays, but a lock that nobody holds any more goes at once */
    CHECK(wt_open(&w[0], r, "agent-2-1", &HEAD_BASE, err, sizeof err) == 0);
    sh(w[0].path, "printf 'fdx session 999999999' > \"$(git rev-parse --absolute-git-dir)/locked\"");
    CHECK(wt_sweep(r, 30, in_use, NULL) == 0 && fs_exists(w[0].path));
    sh(w[0].path, "[ ! -e \"$(git rev-parse --absolute-git-dir)/locked\" ]");
    CHECK(wt_remove(&w[4], err, sizeof err) != 0 && strstr(err, "locked"));
}

/* What a WorktreeCreate hook may answer */
static void test_adopt(void) {
    Worktree w;
    WtWork k;
    char err[500], r[PATH_MAX];
    setenv("HOME", at("home"), 1);
    CHECK(fs_mkdir_p(at("home")) == 0 && fs_mkdir_p(at("svn/tree")) == 0 && fs_mkdir_p(at("plain")) == 0);
    snprintf(r, sizeof r, "%s", at("hooked"));
    repo(r);
    CHECK(wt_adopt(&w, at("svn/tree"), r, r, err, sizeof err) == 0 && w.hooked && !strcmp(w.main, r));
    CHECK(wt_work(&w, &k) && k.unknown);        /* git sees nothing there */
    CHECK(wt_remove(&w, err, sizeof err) != 0 && fs_exists(w.path));
    CHECK(wt_adopt(&w, "../svn/tree", r, r, err, sizeof err) == 0 && !strcmp(w.path, at("svn/tree")));
    CHECK(wt_load_hooked(&w, at("svn/tree")) == 0 && wt_load_hooked(&w, at("plain")) != 0);
    wt_hook_forget(at("svn/tree"));
    CHECK(wt_load_hooked(&w, at("svn/tree")) != 0);
    CHECK(wt_adopt(&w, at("svn/../svn/tree"), r, r, err, sizeof err) != 0 && strstr(err, "'..'"));
    CHECK(wt_adopt(&w, at("nowhere"), r, r, err, sizeof err) != 0 && strstr(err, "no folder"));
    CHECK(wt_adopt(&w, r, r, r, err, sizeof err) != 0 && strstr(err, "main checkout"));
    CHECK(wt_adopt(&w, top, r, r, err, sizeof err) != 0 && strstr(err, "contains"));
    CHECK(fs_mkdir_p(at("hooked/inner")) == 0);
    CHECK(wt_adopt(&w, at("hooked/inner"), r, r, err, sizeof err) != 0 && strstr(err, "another checkout"));
    char svn[PATH_MAX];
    snprintf(svn, sizeof svn, "%s", at("svn"));
    CHECK(symlink(svn, at("hooked/link")) == 0);
    CHECK(wt_adopt(&w, at("hooked/link/tree"), r, r, err, sizeof err) != 0 && strstr(err, "symlink"));
    /* one of git: its folder goes, the branch stays */
    sh(r, "git worktree add -q ../byhook -b byhook");
    CHECK(wt_adopt(&w, at("byhook"), r, r, err, sizeof err) == 0 && !wt_work(&w, &k));
    CHECK(wt_remove(&w, err, sizeof err) == 0 && !fs_exists(at("byhook")));
    sh(r, "git rev-parse --verify -q byhook > /dev/null");
    setenv("HOME", "/nonexistent", 1);
}

/* A repository that names programs: hooks, how to connect, a filter. Each
 * leaves a line in ran.txt. */
static void test_careful(void) {
    Worktree w;
    WtWork k;
    char err[500];
    repo(at("origin2"));
    sh(at("origin2"), "echo '*.dat filter=f' > .gitattributes && echo x > x.dat && git add . && git commit -qm two");
    sh(top, "git clone -q origin2 stranger && mkdir hooks && for h in post-checkout post-index-change reference-transaction post-merge; "
            "do printf '#!/bin/sh\\necho %s >> \"%s/ran.txt\"\\n' $h \"$PWD\" > hooks/$h; chmod +x hooks/$h; done && "
            "printf '#!/bin/sh\\necho ssh >> \"%s/ran.txt\"\\nexit 1\\n' \"$PWD\" > ssh.sh && "
            "printf '#!/bin/sh\\necho filter >> \"%s/ran.txt\"\\ncat\\n' \"$PWD\" > filter.sh && chmod +x ssh.sh filter.sh");
    sh(at("stranger"), "git config core.hooksPath \"$PWD/../hooks\" && git config core.sshCommand \"$PWD/../ssh.sh\" && "
                  "git config remote.origin.url ssh://nowhere.invalid/x && "
                  "printf '[filter \"f\"]\\n\\tclean = %s\\n\\tsmudge = %s\\n' \"$PWD/../filter.sh\" \"$PWD/../filter.sh\" > .git/more && "
                  "git config include.path more && git config hook.x.event post-checkout && "
                  "git config hook.x.command \"echo config-hook >> '$PWD/../ran.txt'\"");     /* git 2.54 and later */
    char r[PATH_MAX], ran[PATH_MAX];
    snprintf(r, sizeof r, "%s", at("stranger"));
    snprintf(ran, sizeof ran, "%s", at("ran.txt"));
    /* the trap works: with trust git does what the repository says */
    CHECK(wt_open(&w, r, "one", &FRESH, err, sizeof err) == 0);
    CHECK(has(ran, "ssh") && has(ran, "post-checkout"));
    unlink(ran);
    wt_careful(1);
    CHECK(wt_open(&w, r, "two", &FRESH, err, sizeof err) == 0 && w.created);
    CHECK(has(at("stranger/.claude/worktrees/two/x.dat"), "x"));
    CHECK(!wt_work(&w, &k));
    sh(w.path, "touch -d 2001-01-01 x.dat 2>/dev/null || touch -t 200101010000 x.dat");
    CHECK(!wt_work(&w, &k));
    CHECK(wt_open(&w, r, "two", &FRESH, err, sizeof err) == 0 && !w.created);
    sh(w.path, "echo more >> x.dat");
    CHECK(wt_work(&w, &k) && k.files == 1);
    CHECK(wt_remove(&w, err, sizeof err) == 0 && !fs_exists(w.path));
    char *text = NULL;
    size_t n = 0;
    if (fs_read_file(ran, &text, &n) == 0) { fprintf(stderr, "FAIL these ran: %s\n", text); fails++; }
    free(text);
    wt_careful(0);
}

static void test_trust(void) {
    char main_dir[PATH_MAX], forged[4 * PATH_MAX];
    const char *r = at("trusted");
    repo(r);
    sh(r, "git worktree add -q ../tree -b tree && git worktree add -q ../other -b other");
    CHECK(wt_main_of(at("tree"), main_dir, sizeof main_dir) && !strcmp(main_dir, r));
    CHECK(!wt_main_of(r, main_dir, sizeof main_dir));
    CHECK(!trust_is_trusted(at("tree")));
    CHECK(trust_set(r, 1) == 0 && trust_is_trusted(at("tree")) && trust_hooks(at("tree")) == TRUST_HOOKS_ON);
    /* a no given in the main checkout holds in the worktree */
    CHECK(trust_answer(r, TRUST_HOOKS, 0) == 0 && trust_hooks(at("tree")) == TRUST_HOOKS_OFF &&
          trust_claude(at("tree")) == TRUST_HOOKS_ON);
    CHECK(trust_answer(r, TRUST_CLAUDE, 0) == 0 && trust_claude(at("tree")) == TRUST_HOOKS_OFF);
    /* a folder below it is not the worktree itself */
    CHECK(mkdir(at("tree/sub"), 0755) == 0 && !trust_is_trusted(at("tree/sub")));

    /* A downloaded folder says that it is a worktree of the trusted one. */
    CHECK(fs_mkdir_p(at("bad")) == 0);
    snprintf(forged, sizeof forged, "gitdir: %s/.git/worktrees/tree\n", r);      /* git's folder of another one */
    put(at("bad/.git"), forged);
    CHECK(!wt_main_of(at("bad"), main_dir, sizeof main_dir) && !trust_is_trusted(at("bad")));
    snprintf(forged, sizeof forged, "gitdir: %s/.git\n", r);                      /* the main one itself */
    put(at("bad/.git"), forged);
    CHECK(!trust_is_trusted(at("bad")));
    /* it brings a git folder of its own that names the trusted one, and itself */
    CHECK(fs_mkdir_p(at("bad/git/worktrees/x")) == 0);
    put(at("bad/.git"), "gitdir: git/worktrees/x\n");
    snprintf(forged, sizeof forged, "%s/.git\n", r);
    put(at("bad/git/worktrees/x/commondir"), forged);
    snprintf(forged, sizeof forged, "%s\n", at("bad/.git"));
    put(at("bad/git/worktrees/x/gitdir"), forged);
    CHECK(!wt_main_of(at("bad"), main_dir, sizeof main_dir) && !trust_is_trusted(at("bad")));
    /* the same beside it: not where the trusted one keeps its worktrees */
    CHECK(rename(at("bad/git"), at("badgit")) == 0);
    snprintf(forged, sizeof forged, "gitdir: %s\n", at("badgit/worktrees/x"));
    put(at("bad/.git"), forged);
    CHECK(!wt_main_of(at("bad"), main_dir, sizeof main_dir) && !trust_is_trusted(at("bad")));
    /* a link into the trusted one's git folder does not name this folder */
    CHECK(symlink(at("trusted/.git/worktrees/other"), at("bad/link")) == 0);
    put(at("bad/.git"), "gitdir: link\n");
    CHECK(!wt_main_of(at("bad"), main_dir, sizeof main_dir) && !trust_is_trusted(at("bad")));

    CHECK(trust_set(at("tree"), 0) == 0 && !trust_is_trusted(at("tree")) && !trust_is_trusted(r));
    CHECK(trust_refused(at("tree")) && trust_refused(at("trusted")));
    /* the no of the main checkout holds, whatever an older fdx has written for the worktree */
    char *old = xstrdupf("{\"trusted\":[\"%s\"],\"refused\":[\"%s\"]}", at("tree"), at("trusted"));
    put(at("trust.json"), old);
    free(old);
    CHECK(!trust_is_trusted(at("tree")) && trust_refused(at("tree")));
}

static void test_leaving(void) {
    const char *r = at("trusted"), *t = at("trusted/.claude/worktrees/w");
    Worktree w;
    char err[500], line[3 * PATH_MAX];
    CHECK(wt_open(&w, r, "w", &HEAD_BASE, err, sizeof err) == 0);
    CHECK(wt_open(&w, r, "v", &HEAD_BASE, err, sizeof err) == 0);
    static const char *const OUT[] = { "cd %s && ls", "git -C %s status", "git --git-dir=%s/.git log", "GIT_DIR=%s/.git git log",
                                       "true; cd '%s'; git reset --hard", "git -c a=b -C \"%s\" status", "cd ../../.. && git status" };
    static const char *const STAY[] = { "ls", "git status", "cat %s/a.txt", "git commit -m 'cd %s && git x'", "echo git -C %s",
                                        "cd %s/.claude/worktrees/v && git status", "cd src && make" };
    for (size_t i = 0; i < sizeof OUT / sizeof *OUT; i++) {
        snprintf(line, sizeof line, OUT[i], r);
        /* `cd` alone only moves what follows; git there, or the folder a line starts in, is what counts */
        int want = i != 0;
        if (wt_line_leaves(line, t, t, r) != want) { fprintf(stderr, "FAIL line: %s\n", line); fails++; }
    }
    for (size_t i = 0; i < sizeof STAY / sizeof *STAY; i++) {
        snprintf(line, sizeof line, STAY[i], r);
        if (wt_line_leaves(line, t, t, r)) { fprintf(stderr, "FAIL line refused: %s\n", line); fails++; }
    }
    CHECK(wt_line_leaves("ls", r, t, r));       /* it would start in the main checkout */
    CHECK(wt_path_leaves(at("trusted/a.txt"), t, t, r) && wt_path_leaves(at("trusted/new.txt"), t, t, r) &&
          wt_path_leaves("../../../a.txt", t, t, r));
    CHECK(!wt_path_leaves("a.txt", t, t, r) && !wt_path_leaves(at("elsewhere"), t, t, r));
}

int main(void) {
    char tmp[] = "/tmp/fdx_worktree_XXXXXX";
    if (!mkdtemp(tmp) || !realpath(tmp, top)) return 1;
    static const char *const ENV[][2] = { { "GIT_AUTHOR_NAME", "t" }, { "GIT_AUTHOR_EMAIL", "t@example.com" },
        { "GIT_COMMITTER_NAME", "t" }, { "GIT_COMMITTER_EMAIL", "t@example.com" }, { "GIT_CONFIG_NOSYSTEM", "1" } };
    for (size_t i = 0; i < sizeof ENV / sizeof *ENV; i++) setenv(ENV[i][0], ENV[i][1], 1);
    setenv("HOME", "/nonexistent", 1);          /* neither git nor fdx looks at the real one */
    setenv("GIT_CONFIG_GLOBAL", "/dev/null", 1);
    setenv("FDX_TRUST_FILE", at("trust.json"), 1);
    test_names();
    test_open_and_remove();
    test_no_way_out();
    test_files_that_come_along();
    test_base();
    test_careful();
    test_changes();
    test_sweep();
    test_adopt();
    test_trust();
    test_leaving();
    if (!strncmp(top, "/tmp/fdx_worktree_", 18) || !strncmp(top, "/private/tmp/fdx_worktree_", 26)) {
        char *rm = xstrdupf("rm -rf -- '%s'", top);     /* the folder that mkdtemp() made */
        if (system(rm) != 0) fails++;
        free(rm);
    }
    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("test_worktree: all checks passed\n");
    return 0;
}
