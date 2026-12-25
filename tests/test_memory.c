/* fdx - tests/test_memory.c
 * Which instruction files are loaded, in which order, when, and why not. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/agent/memory.h"
#include "../src/config.h"
#include "../src/runopts.h"
#include "../src/trust.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fails++; \
    } \
} while (0)

static char top[300], home[340], up[340], proj[380];

/* a new home and a new project two folders below it, for each test */
static void world(void) {
    static int n;
    char base[] = "/tmp/fdx_memory_XXXXXX", real[PATH_MAX];
    if (n++) { char *cmd = xstrdupf("rm -rf '%s'", top); CHECK(system(cmd) == 0); free(cmd); }
    CHECK(mkdtemp(base) != NULL && realpath(base, real) != NULL);
    snprintf(top, sizeof top, "%s", real);
    snprintf(home, sizeof home, "%s/home", top);
    snprintf(up, sizeof up, "%s/up", top);
    snprintf(proj, sizeof proj, "%s/proj", up);
    fs_mkdir_p(home);
    fs_mkdir_p(proj);
    setenv("HOME", home, 1);
    unsetenv("CLAUDE_CONFIG_DIR");
    unsetenv("FDX_TRUST_FILE");
    unsetenv("FDX_SETTINGS");
    run_options_set(NULL);
}

static void put(const char *dir, const char *name, const char *text) {
    char *p = path_join(dir, name), *d = xstrdup(p);
    *strrchr(d, '/') = 0;
    fs_mkdir_p(d);
    CHECK(fs_write_file(p, text, strlen(text)) == 0);
    free(d);
    free(p);
}
static void drop(const char *dir, const char *name) {
    char *p = path_join(dir, name);
    CHECK(unlink(p) == 0);
    free(p);
}
static void lead(const char *to, const char *dir, const char *name) {
    char *p = path_join(dir, name), *d = xstrdup(p);
    *strrchr(d, '/') = 0;
    fs_mkdir_p(d);
    CHECK(symlink(to, p) == 0);
    free(d);
    free(p);
}

static char *start(void) {
    Sb b;
    sb_init(&b);
    memory_free(memory_open(NULL, proj, &b));
    sb_add(&b, "");
    return b.s;
}
/* one text holds these words, each once and in this order; "-X": X is not there */
static int holds(char *text, const char *const *words) {
    const char *at = text;
    int ok = 1;
    for (; *words && ok; words++) {
        if (**words == '-') { ok = !strstr(text, *words + 1); continue; }
        const char *p = strstr(at, *words);
        ok = p && !strstr(p + 1, *words) && p == strstr(text, *words);
        if (p) at = p;
    }
    if (!ok) fprintf(stderr, "\"%s\" in:\n%s\n", words[-1], text);
    free(text);
    return ok;
}
#define HOLDS(text, ...) CHECK(holds(text, (const char *const[]){ __VA_ARGS__, NULL }))

static char *report(void) {
    Sb b, r;
    sb_init(&b);
    sb_init(&r);
    Memory *m = memory_open(NULL, proj, &b);
    memory_report(m, &r);
    memory_free(m);
    sb_free(&b);
    return r.s;
}
static char *use(Memory *m, const char *file, int by_read) {
    Sb b;
    sb_init(&b);
    memory_used(m, NULL, file, by_read, &b);
    sb_add(&b, "");
    return b.s;
}
static Memory *begin(void) {
    Sb b;
    sb_init(&b);
    Memory *m = memory_open(NULL, proj, &b);
    sb_free(&b);
    return m;
}

static void test_order(void) {
    world();
    put(home, ".claude/CLAUDE.md", "U-CLAUDE");
    put(home, ".claude/rules/me.md", "U-RULE");
    put(home, ".config/fdx/AGENTS.md", "U-FDX");
    put(up, "CLAUDE.md", "HI-TOP");
    put(up, ".claude/rules/up.md", "HI-RULE");
    put(up, "CLAUDE.local.md", "HI-OWN");
    put(proj, "CLAUDE.md", "P-MAIN");
    put(proj, ".claude/CLAUDE.md", "P-DOT");
    put(proj, ".claude/rules/b.md", "---\nother: 1\n---\nP-RULE-B");
    put(proj, ".claude/rules/a/deep.md", "P-RULE-A");
    put(proj, ".claude/rules/no.txt", "NO-RULE");
    put(proj, "CLAUDE.local.md", "P-OWN");
    put(proj, "AGENTS.md", "P-AGENTS");
    put(proj, "sub/CLAUDE.md", "SUB");
    HOLDS(start(), "U-CLAUDE", "U-RULE", "U-FDX", "HI-TOP", "HI-RULE", "HI-OWN", "P-MAIN", "P-DOT",
          "P-RULE-A", "P-RULE-B", "P-OWN", "-NO-RULE", "-P-AGENTS", "-SUB", "-other: 1");
    HOLDS(report(), "~/.claude/CLAUDE.md", "~/.claude/rules/me.md", "/up/CLAUDE.md", "  CLAUDE.local.md");

    CHECK(run_options_set("{\"sources\":1}") == 0);          /* --setting-sources user */
    HOLDS(start(), "U-CLAUDE", "U-RULE", "U-FDX", "-HI-", "-P-");
    CHECK(run_options_set("{\"sources\":2}") == 0);          /* project */
    HOLDS(start(), "HI-TOP", "P-MAIN", "-U-CLAUDE", "-OWN");
    run_options_set(NULL);

    /* somewhere else than ~/.claude */
    char *moved = path_join(top, "moved");
    put(moved, "CLAUDE.md", "MOVED");
    setenv("CLAUDE_CONFIG_DIR", moved, 1);
    HOLDS(start(), "MOVED", "HI-TOP", "-U-CLAUDE", "-U-RULE");
    unsetenv("CLAUDE_CONFIG_DIR");
    free(moved);

    /* a project in the home folder: ~/.claude is not one of its folders */
    char *in = path_join(home, "code/x");
    fs_mkdir_p(in);
    Sb b;
    sb_init(&b);
    memory_free(memory_open(NULL, in, &b));
    HOLDS(b.s, "U-CLAUDE", "U-RULE");
    put(in, "AGENTS.md", "HOME-AGENTS");         /* and does not count as its CLAUDE.md */
    sb_init(&b);
    memory_free(memory_open(NULL, in, &b));
    HOLDS(b.s, "U-CLAUDE", "U-FDX", "HOME-AGENTS");
    free(in);
}

static void test_agents_md(void) {
    world();
    put(up, "AGENTS.md", "HI-AGENTS");
    put(proj, "AGENTS.md", "P-AGENTS @more.md");
    put(proj, ".claude/AGENTS.md", "P-DOT-AGENTS");
    put(proj, "more.md", "P-MORE");
    put(proj, "AGENTS.local.md", "NEVER");
    put(proj, ".claude/rules/r.md", "P-RULE");
    HOLDS(start(), "HI-AGENTS", "P-RULE", "P-AGENTS", "P-MORE", "P-DOT-AGENTS", "-NEVER");
    /* one CLAUDE.md anywhere above, or one's own notes, are enough */
    put(up, "CLAUDE.local.md", "HI-OWN");
    HOLDS(start(), "HI-OWN", "P-RULE", "-AGENTS");
    /* as the user sets it; a project cannot */
    const char *both = "{\"pluginConfigs\":{\"cc-plugin-agents-md@builtin\":{\"options\":"
                       "{\"instructionFiles\":\"claude-md-and-agents-md\"}}}}";
    put(proj, ".claude/settings.json", both);
    CHECK(trust_set(proj, 1) == 0);
    HOLDS(start(), "HI-OWN", "-AGENTS");
    put(home, ".claude/settings.json", both);
    HOLDS(start(), "HI-OWN", "HI-AGENTS", "P-AGENTS");
    put(home, ".claude/settings.json", "{\"pluginConfigs\":{\"cc-plugin-agents-md@builtin\":{\"options\":"
                                       "{\"instructionFiles\":\"managed-only\"}}}}");
    HOLDS(start(), "-HI-OWN", "-P-RULE", "-AGENTS");
    drop(home, ".claude/settings.json");
    drop(up, "CLAUDE.local.md");
    drop(proj, "AGENTS.md");
    lead("more.md", proj, "CLAUDE.md");
    HOLDS(start(), "P-MORE", "-AGENTS");
}

static void test_imports(void) {
    world();
    put(proj, "CLAUDE.md",
        "TOP, see @one.md. And (@paren.md) mail@one.md \"@quoted.md\" @\"quoted.md\"\n"
        "- item @docs/my\\ file.md, `@span.md` ``a ` @span.md``\n"
        "```sh\n@fence.md\n<!-- KEPT -->\n```\n"
        "~~~\n```\n@fence.md\n~~~\n"
        "<!-- GONE\n@gone.md -->\nBEHIND <!-- INLINE -->\n"
        "`open @open.md\n\n@nobody and @missing.md @docs\n");
    static const char *const NAMES[] = { "one", "paren", "quoted", "span", "fence", "gone", "open", NULL };
    for (int i = 0; NAMES[i]; i++) {
        char *name = xstrdupf("%s.md", NAMES[i]), *text = xstrdupf("IS-%s\n", NAMES[i]);
        put(proj, name, text);
        free(name);
        free(text);
    }
    put(proj, "docs/my file.md", "IS-spaced @../two.md");      /* from where it is itself */
    put(proj, "two.md", "IS-two @CLAUDE.md @one.md");          /* round in a circle */
    HOLDS(start(), "TOP", "KEPT", "BEHIND", "INLINE", "IS-one", "IS-spaced", "IS-two", "IS-open",
          "-GONE", "-IS-paren", "-IS-quoted", "-IS-span", "-IS-fence", "-IS-gone");
    HOLDS(report(), "  one.md (imported by", "missing.md (imported by", "there is no such file", "-nobody");

    /* four hops */
    put(proj, "CLAUDE.md", "@h1.md");
    put(proj, "h1.md", "HOP1 @h2.md");
    put(proj, "h2.md", "HOP2 @h3.md");
    put(proj, "h3.md", "HOP3 @h4.md");
    put(proj, "h4.md", "HOP4 @h5.md");
    put(proj, "h5.md", "HOP5");
    HOLDS(start(), "HOP1", "HOP2", "HOP3", "HOP4", "-HOP5");
    HOLDS(report(), "it is more than four imports deep");
}

static void test_outside(void) {
    world();
    put(top, "far.md", "FAR-TEXT @far2.md");
    put(top, "far2.md", "FAR-TWO");
    put(top, "shared/s.md", "SHARED-RULE");
    put(top, "shared/p.md", "---\npaths: \"*.c\"\n---\nSHARED-PATHS");
    put(up, "CLAUDE.md", "HI-TOP @near.md");      /* its neighbour is outside of the project, too */
    put(up, "near.md", "NEAR-TEXT");
    put(proj, "CLAUDE.md", "MAIN @../../far.md");
    char *shared = path_join(top, "shared");
    lead(shared, proj, ".claude/rules/shared");
    put(proj, "x.c", "int x;");

    /* a folder nobody trusts: no text and no question */
    HOLDS(start(), "HI-TOP", "MAIN @", "-NEAR-TEXT", "-FAR-TEXT", "-SHARED");
    CHECK(memory_outside(NULL, proj) == NULL);
    HOLDS(report(), "/up/CLAUDE.md): it is outside this folder, which is not trusted", "  .claude/rules/shared: it is");
    CHECK(trust_set_imports(proj, 1) != 0);

    CHECK(trust_set(proj, 1) == 0);
    HOLDS(start(), "-NEAR-TEXT", "-FAR-TEXT", "-SHARED");
    HOLDS(memory_outside(NULL, proj), "/up/near.md", "/far.md", "/.claude/rules/shared", "-far2");

    CHECK(trust_set_imports(proj, 0) == 0);
    CHECK(memory_outside(NULL, proj) == NULL && trust_imports(proj) == TRUST_HOOKS_OFF);
    HOLDS(start(), "-NEAR-TEXT", "-FAR-TEXT", "-SHARED");
    HOLDS(report(), "rules/shared: it is outside this folder, and you said no to that");

    CHECK(trust_set_imports(proj, 1) == 0);
    CHECK(memory_outside(NULL, proj) == NULL && trust_imports(proj) == TRUST_HOOKS_ON);
    HOLDS(start(), "NEAR-TEXT", "FAR-TEXT", "FAR-TWO", "SHARED-RULE", "-SHARED-PATHS");
    Memory *m = begin();
    HOLDS(use(m, "x.c", 1), "-SHARED-PATHS");
    memory_free(m);

    /* the trust takes the answer along */
    CHECK(trust_set(proj, 0) == 0 && trust_set(proj, 1) == 0);
    CHECK(trust_imports(proj) == TRUST_HOOKS_NOT_ASKED);

    /* an AGENTS.md: the same limit, but no question */
    drop(up, "CLAUDE.md");
    drop(proj, "CLAUDE.md");
    drop(proj, ".claude/rules/shared");
    put(proj, "AGENTS.md", "AG @../../far.md");
    HOLDS(start(), "AG @", "-FAR-TEXT");
    CHECK(memory_outside(NULL, proj) == NULL);

    /* a CLAUDE.md that is a link to the outside is like an import */
    lead("../../far.md", proj, "CLAUDE.md");
    HOLDS(start(), "AG @", "-FAR-TEXT");
    HOLDS(memory_outside(NULL, proj), "/proj/CLAUDE.md");
    drop(proj, "CLAUDE.md");

    /* the user's own files may lead anywhere, but not to another host */
    put(home, ".claude/CLAUDE.md", "MINE @../../far.md @/net/host/x.md");
    lead("/net/host/rules", home, ".claude/rules/net");
    HOLDS(start(), "MINE", "FAR-TEXT", "FAR-TWO", "AG @");
    HOLDS(report(), "it is a network path", "it leads to a network path");
    free(shared);
}

static void test_later(void) {
    world();
    put(proj, "CLAUDE.md", "MAIN");
    put(proj, "a/CLAUDE.md", "A-MAIN @more.md");
    put(proj, "a/more.md", "A-MORE");
    put(proj, "a/CLAUDE.local.md", "A-OWN");
    put(proj, "a/b/.claude/CLAUDE.md", "B-DOT");
    put(proj, "a/b/.claude/rules/r.md", "B-RULE");
    put(proj, "a/b/.claude/rules/p.md", "---\npaths: [\"/x.c\"]\n---\nB-PATHS");
    put(proj, "a/b/x.c", "x");
    put(proj, "a/y.c", "y");
    put(proj, "c/AGENTS.md", "C-AGENTS");
    put(proj, "c/z.c", "z");
    Memory *m = begin();
    HOLDS(use(m, "CLAUDE.md", 1), "-A-MAIN");
    HOLDS(use(m, "a/CLAUDE.md", 1), "-A-MAIN", "A-OWN");   /* it was just read; the others were not */
    HOLDS(use(m, "a/y.c", 0), "A-MAIN", "A-MORE", "-A-OWN", "-B-DOT");
    char *abs = path_join(proj, "a/b/x.c");
    HOLDS(use(m, abs, 1), "B-DOT", "B-RULE", "B-PATHS", "-A-MAIN");
    HOLDS(use(m, abs, 1), "-B-DOT", "-B-RULE", "-B-PATHS");
    HOLDS(use(m, "c/z.c", 1), "-C-AGENTS");                /* there is a CLAUDE.md at the top */
    CHECK(m->n && !strcmp(m->v[0].reason, "session_start") && !m->v[0].trigger);
    const MemoryFile *last = &m->v[m->n - 1];
    CHECK(!strcmp(last->reason, "path_glob_match") && last->globs && !strcmp(last->globs, "/x.c"));
    CHECK(last->trigger && !strcmp(last->trigger, abs));
    memory_free(m);
    free(abs);

    drop(proj, "CLAUDE.md");
    m = begin();
    HOLDS(use(m, "c/z.c", 0), "-C-AGENTS");                /* only when it is read */
    HOLDS(use(m, "c/z.c", 1), "C-AGENTS");
    memory_free(m);

    /* a large file: its start, and where the rest is */
    Sb big;
    sb_init(&big);
    for (int i = 0; i < MEMORY_LATE_MAX; i++) sb_add(&big, "\xc3\xa9");
    sb_add(&big, "TAIL");
    put(proj, "d/CLAUDE.md", big.s);
    put(proj, "d/f.c", "f");
    put(proj, "CLAUDE.md", big.s);
    HOLDS(start(), "TAIL");
    HOLDS(report(), "large, 40004 characters");
    m = begin();
    HOLDS(use(m, "d/f.c", 1), "Only the first 40000 characters", "-TAIL", "-\xEF\xBF\xBD");
    memory_free(m);
    sb_free(&big);
}

static void test_rules(void) {
    world();
    put(proj, ".claude/rules/api.md", "---\npaths:\n  - \"src/**/*.{ts,tsx}\"\n---\nAPI-RULE");
    put(proj, ".claude/rules/list.md", "---\npaths: \"*.md, lib/*\"\n---\nLIST-RULE");
    put(proj, ".claude/rules/open.md", "---\npaths: x\nOPEN-RULE");       /* never closed: no paths */
    put(home, ".claude/rules/mine.md", "---\npaths: [src/deep/**]\n---\nMINE-RULE");
    put(proj, "src/deep/x.ts", "x");
    put(proj, "src/x.c", "x");
    put(proj, "docs/n.md", "n");
    HOLDS(start(), "OPEN-RULE", "-API-RULE", "-LIST-RULE", "-MINE-RULE");
    HOLDS(report(), "Rules that wait", "mine.md: src/deep/**", "api.md: src/**/*.{ts,tsx}", "list.md: *.md, lib/*");
    Memory *m = begin();
    HOLDS(use(m, "src/x.c", 1), "-RULE");
    HOLDS(use(m, "src/deep/x.ts", 0), "MINE-RULE", "API-RULE", "-paths", "-LIST-RULE");
    HOLDS(use(m, "docs/n.md", 0), "LIST-RULE", "-API-RULE");
    memory_free(m);

    static const struct { const char *pat, *path; int hit; } G[] = {
        { "**/*.ts", "a.ts", 1 }, { "**/*.ts", "a/b/c.ts", 1 }, { "**/*.ts", "a/b.tsx", 0 },
        { "src/**/*", "src/a", 1 }, { "src/**/*", "src/a/b/c", 1 }, { "src/**/*", "lib/src/a", 0 },
        { "*.md", "a/b.md", 1 }, { "/*.md", "a/b.md", 0 }, { "/*.md", "b.md", 1 },
        { "src/components/*.tsx", "src/components/a.tsx", 1 },
        { "src/components/*.tsx", "src/components/x/a.tsx", 0 },
        { "src/components/*.tsx", "x/src/components/a.tsx", 0 },
        { "a/**/b", "a/b", 1 }, { "a/**/b", "a/x/y/b", 1 }, { "a/**/b", "a/xb", 0 },
        { "src/**", "src/a/b", 1 }, { "src/**", "src", 0 }, { "src/", "src/a/b", 1 }, { "src", "x/src/a", 1 },
        { "?.c", "a.c", 1 }, { "a?b", "a/b", 0 }, { "[a-c]x", "bx", 1 }, { "[!a-c]x", "bx", 0 },
        { "[]]x", "]x", 1 }, { "photos [2024/**", "photos [2024/a", 0 }, { "photos \\[2024/**", "photos [2024/a", 1 },
        { "{a,b}/{c,d}/*.{ts,tsx}", "b/c/x.tsx", 1 }, { "{a,b}/{c,d}/*.{ts,tsx}", "b/e/x.tsx", 0 },
        { "x{a,{b,c}d}", "xcd", 1 }, { "x{a}", "x{a}", 1 }, { "./src/*.c", "src/a.c", 1 },
        { "", "a", 0 }, { "a*b*c", "a--b--c", 1 }, { "a*b*c", "a--c--b", 0 },
    };
    for (size_t i = 0; i < sizeof G / sizeof G[0]; i++)
        if (memory_glob(G[i].pat, G[i].path) != G[i].hit) {
            fprintf(stderr, "FAIL pattern %s on %s\n", G[i].pat, G[i].path);
            fails++;
        }
    /* more than 1000 patterns out of braces: taken as they stand; many stars cost nothing */
    CHECK(!memory_glob("{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}", "aaaaaaaaaa"));
    CHECK(!memory_glob("*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
}

static void test_kept_back(void) {
    world();
    put(proj, "CLAUDE.md", "MAIN");
    put(proj, ".claude/rules/a.md", "RULE-A");
    put(proj, ".claude/rules/b.md", "RULE-B");
    put(up, "CLAUDE.md", "HI-TOP");
    /* claudeMdExcludes of a project counts when it is trusted */
    char *leave = xstrdupf("{\"claudeMdExcludes\":[\"**/up/CLAUDE.md\",\"%s/.claude/rules/b.md\"]}", proj);
    put(proj, ".claude/settings.local.json", leave);
    HOLDS(start(), "HI-TOP", "MAIN", "RULE-A", "RULE-B");
    CHECK(trust_set(proj, 1) == 0);
    HOLDS(start(), "MAIN", "RULE-A", "-HI-TOP", "-RULE-B");
    HOLDS(report(), "Not loaded:", "/up/CLAUDE.md: claudeMdExcludes", "rules/b.md: claudeMdExcludes");
    free(leave);

    Config *c = xcalloc(1, sizeof *c);
    c->perm_deny.n = 1;
    snprintf(c->perm_deny.v[0].text, sizeof c->perm_deny.v[0].text, "Read(.claude/rules/**)");
    Sb b;
    sb_init(&b);
    Memory *m = memory_open(c, proj, &b);
    HOLDS(b.s, "MAIN", "-RULE-A");
    int said = 0;
    for (size_t i = 0; i < m->n; i++) said |= m->v[i].withheld && strstr(m->v[i].why, "Read deny rule") != NULL;
    CHECK(said);
    memory_free(m);
    c->perm_deny.n = 0;
    c->perm_block_reads = 1;
    put(home, ".claude/CLAUDE.md", "MINE");
    sb_init(&b);
    memory_free(memory_open(c, proj, &b));
    HOLDS(b.s, "MAIN", "-MINE");
    free(c);

    /* what is no text file does not stop anything */
    drop(proj, ".claude/rules/a.md");
    char *pipe = path_join(proj, ".claude/rules/a.md");
    CHECK(mkfifo(pipe, 0600) == 0);
    free(pipe);
    lead("loop.md", proj, ".claude/rules/loop.md");
    lead(".", proj, ".claude/rules/again");
    HOLDS(start(), "MAIN", "-RULE-B");
    HOLDS(report(), "a.md: it is not a file", "loop.md: where it leads");

    CHECK(run_options_set("{\"bare\":true}") == 0);
    char *s = start();
    CHECK(!*s);
    free(s);
    run_options_set(NULL);
}

static void test_viewed(void) {
    static const struct { const char *cmd, *file; } V[] = {
        { "cat a/b.c", "a/b.c" }, { "head -n 5 'a b.c'", "a b.c" }, { "head -5 a", "a" }, { "tail -c 10 a", "a" },
        { "sed -n '1,20p' a", "a" }, { "sed -n 5p a", "a" }, { "sed -i s/a/b/ a", NULL }, { "sed 1,2p a", NULL },
        { "grep -n x a", "a" }, { "grep -A 3 x a", "a" }, { "grep -e x a", "a" }, { "rg x a", "a" },
        { "cat a b", NULL }, { "cat a | head", NULL }, { "cat a > b", NULL }, { "cat *.c", NULL },
        { "cat a; ls", NULL }, { "grep x", NULL }, { "wc a", NULL }, { "cat $X", NULL }, { "cat -- -a", "-a" },
    };
    for (size_t i = 0; i < sizeof V / sizeof V[0]; i++) {
        char *f = memory_viewed(V[i].cmd);
        if ((f == NULL) != (V[i].file == NULL) || (f && strcmp(f, V[i].file))) {
            fprintf(stderr, "FAIL %s shows %s\n", V[i].cmd, f ? f : "nothing");
            fails++;
        }
        free(f);
    }
}

int main(void) {
    test_order();
    test_agents_md();
    test_imports();
    test_outside();
    test_later();
    test_rules();
    test_kept_back();
    test_viewed();
    char *cmd = xstrdupf("rm -rf '%s'", top);
    CHECK(system(cmd) == 0);
    free(cmd);
    if (fails) { fprintf(stderr, "test_memory: %d failures\n", fails); return 1; }
    printf("test_memory: OK\n");
    return 0;
}
