/* fdx - tests/test_fileindex.c: "@" picker index (git and plain projects),
 * ranking, limits, symlink containment and cancellation. */
#include "../src/fileindex.h"
#include "../src/mention.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char top[256];        /* scratch directory */

static void sh(const char *dir, const char *cmd) {
    char *c = xstrdupf("cd '%s' && %s", dir, cmd);
    if (system(c) != 0) { fprintf(stderr, "setup failed: %s\n", c); exit(1); }
    free(c);
}
static char *project(const char *name) {
    char *p = path_join(top, name);
    fs_mkdir_p(p);
    return p;
}
static void touch(const char *root, const char *rel) {
    char *p = path_join(root, rel);
    char *dir = xstrndup(p, (size_t)(strrchr(p, '/') - p));
    fs_mkdir_p(dir);
    CHECK(fs_write_file(p, "x\n", 2) == 0);
    free(dir); free(p);
}
static FileList *index_now(FileIndex *ix) {
    fileindex_refresh(ix);
    for (int i = 0; i < 3000 && fileindex_busy(ix); i++) msleep(10);
    FileList *l = fileindex_acquire(ix);
    if (!l) { fprintf(stderr, "no index\n"); exit(1); }
    return l;
}
static int has(const FileList *l, const char *path) {
    for (size_t i = 0; i < l->n; i++) if (!strcmp(filelist_path(l, i), path)) return 1;
    return 0;
}
static int is_dir(const char *p) {
    size_t n = strlen(p);
    return n > 0 && p[n - 1] == '/';
}
static size_t count_dirs(const FileList *l) {
    size_t n = 0;
    for (size_t i = 0; i < l->n; i++) n += is_dir(filelist_path(l, i)) ? 1 : 0;
    return n;
}
static size_t count_files(const FileList *l) { return l->n - count_dirs(l); }
/* the nth best match, "" when there is none */
static const char *best(const FileList *l, const char *q, size_t nth) {
    uint32_t hit[200]; size_t total;
    size_t n = filelist_search(l, q, hit, 200, &total);
    return nth < n ? filelist_path(l, hit[nth]) : "";
}

static void test_large_plain(void) {
    char *root = project("large");
    for (int i = 0; i < 6000; i++) {
        char rel[64];
        snprintf(rel, sizeof rel, "pkg%02d/file_%04d.txt", i / 100, i);
        touch(root, rel);
    }
    touch(root, "zz/zeta_main.c");
    touch(root, "node_modules/dep/zeta_main.c");
    FileIndex *ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    CHECK(fileindex_acquire(ix) == NULL);
    FileList *l = index_now(ix);
    CHECK(l->n == 6062 && !l->truncated);       /* 6001 files + 61 directories */
    CHECK(count_files(l) == 6001 && count_dirs(l) == 61);
    CHECK(has(l, "pkg00/") && has(l, "zz/"));
    CHECK(!strcmp(best(l, "zeta", 0), "zz/zeta_main.c"));       /* last in path order */
    CHECK(!strcmp(best(l, "zeta", 1), ""));
    uint32_t hit[200]; size_t total;
    CHECK(filelist_search(l, "file_", hit, 200, &total) == 200 && total == 6000);
    CHECK(filelist_search(l, "", hit, 200, &total) == 200 && total == 6062);
    CHECK(filelist_search(l, "file_5999", hit, 200, &total) == 1 && total == 1);
    CHECK(filelist_search(l, "file_", hit, 200, &total) == 200 && total == 6000); /* widens */
    size_t pref = filelist_prefix(l, "pkg00/", hit, 200, &total);
    CHECK(pref > 0 && total >= pref);
    for (size_t i = 0; i < pref; i++) CHECK(!strncmp(filelist_path(l, hit[i]), "pkg00/", 6));
    /* subsequence search finds these, strict shell prefix does not */
    CHECK(filelist_prefix(l, "file_", hit, 200, &total) == 0 && total == 0);
    fileindex_release(ix, l);
    fileindex_free(ix);

    ix = fileindex_new(root, 500, NULL, NULL);                  /* cap */
    l = index_now(ix);
    CHECK(l->truncated && count_files(l) == 500);               /* dirs are not capped */
    fileindex_release(ix, l);
    fileindex_free(ix);
    free(root);
}

static void test_ranking(void) {
    char *root = project("rank");
    const char *f[] = { "lib/main.c", "main.c", "src/domain.c", "main/other.c",
                        "m/a_i_n.c", "a/MAIN.h", "zzz.c" };
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) touch(root, f[i]);
    FileIndex *ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    FileList *l = index_now(ix);
    const char *want[] = { "main/", "main.c", "a/MAIN.h", "lib/main.c",
                           "src/domain.c", "main/other.c", "m/a_i_n.c", "" };
    for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
        CHECK(!strcmp(best(l, "main", i), want[i]));
        CHECK(!strcmp(best(l, "MAIN", i), want[i]));
    }
    CHECK(!strcmp(best(l, "nomatch", 0), ""));
    /* the bounded selection agrees with the full order */
    uint32_t all[200], few[3]; size_t total;
    filelist_search(l, "c", all, 200, &total);
    CHECK(filelist_search(l, "c", few, 3, &total) == 3 && !memcmp(all, few, sizeof few));
    fileindex_release(ix, l);
    fileindex_free(ix);
    free(root);
}

static void test_names(const char *kind) {
    char *root = project(kind);
    touch(root, "a dir/my notes.txt");
    touch(root, "new\nline.txt");
    touch(root, "docs/caf\xc3\xa9_\xe6\x97\xa5.md");
    touch(root, "-rf");
    if (!strcmp(kind, "names-git")) sh(root, "git init -q && git add docs");
    FileIndex *ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    FileList *l = index_now(ix);
    CHECK(count_files(l) == 4 && count_dirs(l) == 2);
    CHECK(has(l, "a dir/") && has(l, "docs/"));
    CHECK(!strcmp(best(l, "my notes", 0), "a dir/my notes.txt"));
    CHECK(!strcmp(best(l, "new\nline", 0), "new\nline.txt"));
    CHECK(!strcmp(best(l, "\xe6\x97\xa5", 0), "docs/caf\xc3\xa9_\xe6\x97\xa5.md"));
    CHECK(!strcmp(best(l, "a txt", 0), ""));       /* no subsequence across spaces */
    CHECK(has(l, "-rf"));
    fileindex_release(ix, l);
    fileindex_free(ix);
    free(root);
}

static void test_git(void) {
    char *root = project("git"), *out = project("outside");
    touch(out, "private.txt");
    touch(root, "src/a.c"); touch(root, "gone.c"); touch(root, "swap/inner.c");
    touch(root, "build/tracked.c");                /* tracked beats the skip list */
    sh(root, "git init -q && git add . && rm gone.c && rm -r swap && ln -s ../outside swap");
    touch(out, "inner.c");
    sh(root, "printf '*.log\\nign/\\n' > .gitignore");
    touch(root, "x.log"); touch(root, "ign/deep.c"); touch(root, "untracked.c");
    touch(root, "nested/in.c"); touch(root, "nested/in.log");
    sh(root, "git -C nested init -q && ln -s ../outside/private.txt leak && ln -s src/a.c ok_link"
             " && ln -s ../outside outdir");
    /* a monitor configured by the repository must not run */
    sh(root, "printf '#!/bin/sh\\ntouch ../PWNED\\n' > ../mon && chmod +x ../mon"
             " && git config core.fsmonitor \"$PWD/../mon\"");
    setenv("GIT_DIR", "/nonexistent", 1);          /* inherited settings do not redirect us */
    FileIndex *ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    FileList *l = index_now(ix);
    CHECK(has(l, "src/a.c") && has(l, "untracked.c") && has(l, "build/tracked.c"));
    CHECK(has(l, "nested/in.c") && has(l, "nested/in.log") && has(l, "ok_link"));
    CHECK(!has(l, "x.log") && !has(l, "ign/deep.c") && !has(l, "gone.c"));
    CHECK(!has(l, "leak") && !has(l, "swap") && !has(l, "swap/inner.c") && !has(l, "outdir"));
    CHECK(count_files(l) == 7);                   /* + .gitignore; nothing else */
    CHECK(has(l, "src/") && has(l, "build/") && has(l, "nested/"));
    char *pwned = path_join(top, "PWNED");
    CHECK(!fs_exists(pwned));
    fileindex_release(ix, l);
    fileindex_free(ix);
    /* respectGitignore: false */
    ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    fileindex_with_ignored(ix);
    l = index_now(ix);
    CHECK(has(l, "x.log") && has(l, "ign/deep.c") && has(l, "src/a.c") && !has(l, "leak"));
    for (size_t i = 0; i < l->n; i++) CHECK(!has(l, ".git/config") && !has(l, ".git/HEAD"));
    fileindex_release(ix, l);
    fileindex_free(ix);
    /* a project directory that the parent repository ignores is still listed */
    char *ign = path_join(root, "ign");
    ix = fileindex_new(ign, FILEINDEX_MAX_FILES, NULL, NULL);
    l = index_now(ix);
    CHECK(l->n == 1 && has(l, "deep.c"));
    fileindex_release(ix, l);
    fileindex_free(ix);
    unsetenv("GIT_DIR");
    free(ign); free(pwned); free(root); free(out);
}

static void test_plain_links_and_empty(void) {
    char *root = project("plain");
    FileIndex *ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    FileList *l = index_now(ix);
    CHECK(l->n == 0 && !l->truncated && !strcmp(best(l, "", 0), ""));
    touch(root, "a/b.c");
    sh(root, "ln -s ../outside out && ln -s .. up && ln -s . self && ln -s a/b.c in"
             " && ln -s ../outside/private.txt leak && mkfifo pipe");
    FileList *l2 = index_now(ix);
    CHECK(l->n == 0);                              /* the held snapshot is immutable */
    CHECK(count_files(l2) == 2 && count_dirs(l2) == 1);
    CHECK(has(l2, "a/b.c") && has(l2, "in") && has(l2, "a/"));
    fileindex_release(ix, l);
    fileindex_release(ix, l2);
    fileindex_free(ix);
    ix = fileindex_new("/nonexistent/dir", FILEINDEX_MAX_FILES, NULL, NULL);
    l = index_now(ix);
    CHECK(l->n == 0);
    fileindex_release(ix, l);
    fileindex_free(ix);
    sh(root, "rm -rf * && git init -q");           /* empty git project */
    ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    l = index_now(ix);
    CHECK(l->n == 0);
    fileindex_release(ix, l);
    fileindex_free(ix);
    free(root);
}

/* free / search / refresh while a build runs, at varying moments */
static void test_cancel(void) {
    const char *roots[] = { "large", "git" };
    for (int i = 0; i < 40; i++) {
        char *root = path_join(top, roots[i % 2]);
        FileIndex *ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
        fileindex_refresh(ix);
        msleep(i / 2);
        FileList *l = fileindex_acquire(ix);
        fileindex_refresh(ix);
        if (l) best(l, "e", 0);
        fileindex_release(ix, l);
        int64_t t = now_ms();
        fileindex_free(ix);
        CHECK(now_ms() - t < 2000);
        free(root);
    }
    /* a git that hangs is killed on cancel */
    char *bin = project("bin"), *root = path_join(top, "git"), *old = xstrdup(getenv("PATH"));
    sh(bin, "printf '#!/bin/sh\\nexec sleep 60\\n' > git && chmod +x git");
    char *path = xstrdupf("%s:%s", bin, old);
    setenv("PATH", path, 1);
    FileIndex *ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    fileindex_refresh(ix);
    msleep(200);
    CHECK(fileindex_busy(ix));
    int64_t t = now_ms();
    fileindex_free(ix);
    CHECK(now_ms() - t < 2000);
    setenv("PATH", "/nonexistent", 1);             /* no git at all: plain walk */
    ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    FileList *l = index_now(ix);
    CHECK(has(l, "src/a.c") && has(l, "x.log"));
    fileindex_release(ix, l);
    fileindex_free(ix);
    setenv("PATH", old, 1);
    free(old); free(path); free(bin); free(root);
}

/* ---- the "@" candidate list: files, dirs, agents, topics ---- */

static const MentionItem *mention_nth(const MentionList *m, const char *q, size_t nth) {
    uint32_t hit[64]; size_t total;
    size_t n = mention_search(m, q, hit, 64, &total);
    return nth < n ? mention_item(m, hit[nth]) : NULL;
}

static void test_mention_list(void) {
    char *root = project("mention");
    touch(root, "README.md");
    touch(root, "src/main.c");
    touch(root, "src/zeta.c");
    FileIndex *ix = fileindex_new(root, FILEINDEX_MAX_FILES, NULL, NULL);
    FileList *l = index_now(ix);

    MentionExtra *ex = NULL; size_t ne = 0, cap = 0;
    mention_extra_push(&ex, &ne, &cap, "main.c (agent)", "An agent row", MENT_AGENT);
    mention_extra_push(&ex, &ne, &cap, "instabox://topic/desktop", "Desktop topic", MENT_TOPIC);
    /* duplicate of the indexed src/ directory: the described extra wins */
    mention_extra_push(&ex, &ne, &cap, "src/", "source directory", MENT_DIR);
    MentionList m = { 0 };
    mention_list_build(&m, l, ex, ne);
    CHECK(m.n == 6);                       /* 4 index rows + 3 extras - 1 duplicate */

    const MentionItem *it = mention_nth(&m, "", 0);
    CHECK(it && !strcmp(it->text, "README.md") && it->kind == MENT_FILE);
    it = mention_nth(&m, "", 1);
    CHECK(it && !strcmp(it->text, "src/") && it->kind == MENT_DIR);
    CHECK(it && it->desc && !strcmp(it->desc, "source directory"));
    it = mention_nth(&m, "", 2);
    CHECK(it && !strcmp(it->text, "src/main.c"));
    it = mention_nth(&m, "", 3);
    CHECK(it && !strcmp(it->text, "src/zeta.c"));
    it = mention_nth(&m, "", 4);           /* topics last, agents not offered */
    CHECK(it && !strcmp(it->text, "instabox://topic/desktop") && it->kind == MENT_TOPIC);
    CHECK(mention_nth(&m, "", 5) == NULL);

    /* a directory outranks its children on a prefix match */
    it = mention_nth(&m, "src", 0);
    CHECK(it && !strcmp(it->text, "src/"));
    it = mention_nth(&m, "src", 1);
    CHECK(it && !strcmp(it->text, "src/main.c"));
    it = mention_nth(&m, "src", 2);
    CHECK(it && !strcmp(it->text, "src/zeta.c"));

    it = mention_nth(&m, "main", 0);       /* shorter file path before the agent */
    CHECK(it && !strcmp(it->text, "src/main.c"));
    it = mention_nth(&m, "main", 1);
    CHECK(it && !strcmp(it->text, "main.c (agent)") && it->kind == MENT_AGENT);
    CHECK(mention_nth(&m, "main", 2) == NULL);

    it = mention_nth(&m, "agent", 0);      /* the "(agent)" suffix matches too */
    CHECK(it && it->kind == MENT_AGENT);
    it = mention_nth(&m, "topic", 0);
    CHECK(it && it->kind == MENT_TOPIC);

    mention_list_free(&m);
    mention_extra_free(ex, ne);
    fileindex_release(ix, l);
    fileindex_free(ix);
    free(root);
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    snprintf(top, sizeof top, "%s/fdx_fidx_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(top)) { perror("mkdtemp"); return 1; }
    test_large_plain();
    test_ranking();
    test_names("names");
    test_names("names-git");
    test_git();
    test_plain_links_and_empty();
    test_mention_list();
    test_cancel();
    sh(top, "rm -rf \"$PWD\"");
    printf("test_fileindex: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
