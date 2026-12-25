/* fdx - tests/test_statusline.c
 * The status line command: what it is told, how it ends, what is shown of it. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/statusline.h"
#include "../src/term.h"
#include "../src/text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fails++; \
    } \
} while (0)

/* the rows as text with '|' between them */
static char *shown(const char *out) {
    static char buf[4096];
    StatusText t;
    Sb b;
    sb_init(&b);
    statusline_parse(&t, out, strlen(out));
    for (int i = 0; i < t.n; i++) {
        if (i) sb_addch(&b, '|');
        for (size_t k = 0; k < t.rows[i].n; k++) sb_add_cp(&b, t.rows[i].v[k].cp);
    }
    statusline_text_free(&t);
    snprintf(buf, sizeof buf, "%s", b.s ? b.s : "");
    sb_free(&b);
    return buf;
}

static StatusCell last(const char *out) {
    StatusText t;
    StatusCell c = { 0 };
    statusline_parse(&t, out, strlen(out));
    if (t.n && t.rows[t.n - 1].n) c = t.rows[t.n - 1].v[t.rows[t.n - 1].n - 1];
    statusline_text_free(&t);
    return c;
}

static void test_text(void) {
    static const char *const V[][2] = {
        { "one\n", "one" }, { "one\ntwo\n\n", "one|two" }, { "one\r\n\r\ntwo", "one||two" }, { "", "" }, { "\n\n", "" },
        { "a\tb", "a       b" }, { "\033[31mred\033[0m x", "red x" },
        /* what moves the cursor, clears, asks or sets something is left out */
        { "a\033[2J\033[H\033[10;5Hb\033[?1049hc\033[6nd", "abcd" }, { "a\033cb\0337c\033(Bd\033#8e", "abcde" },
        { "a\033]0;title\007b\033]52;c;aGk=\033\\c", "abc" }, { "a\033Pq#0\033\\b\033_x\033\\c\033^y\033\\d", "abcd" },
        { "a\bb\rc\ad\033", "abcd" }, { "a\302\233b\177c", "abc" }, { "a\033]0;no end\nnext", "a|next" },
        { "a\033[31", "a" }, { "\033[31;1mok\033[<5mx\033[>1my", "okxy" },
    };
    for (size_t i = 0; i < sizeof V / sizeof V[0]; i++)
        if (strcmp(shown(V[i][0]), V[i][1])) {
            fprintf(stderr, "FAIL text %zu: \"%s\", not \"%s\"\n", i, shown(V[i][0]), V[i][1]);
            fails++;
        }
    char *many = xcalloc(1, 5001), *wide = xcalloc(1, 5001);
    memset(many, 'x', 5000);
    memset(wide, 'x', 5000);
    for (int i = 1; i < 5000; i += 2) many[i] = '\n';
    StatusText t;
    statusline_parse(&t, many, 5000);
    CHECK(t.n == STATUS_ROWS_MAX);
    statusline_text_free(&t);
    statusline_parse(&t, wide, 5000);
    CHECK(t.n == 1 && t.rows[0].n == STATUS_COLS_MAX);
    statusline_text_free(&t);
    free(many);
    free(wide);
}

static void test_colors(void) {
    CHECK(!last("x").fg && !last("x").bg && !last("x").attr);
    CHECK(last("\033[32mx").fg == (TERM_COLOR_16 | 2) && last("\033[95mx").fg == (TERM_COLOR_16 | 13));
    CHECK(last("\033[44mx").bg == (TERM_COLOR_16 | 4) && last("\033[101mx").bg == (TERM_COLOR_16 | 9));
    CHECK(last("\033[38;5;208mx").fg == (TERM_COLOR_256 | 208));
    CHECK(last("\033[38;2;1;2;3;1mx").fg == (TERM_COLOR_RGB | 0x010203) && last("\033[38;2;1;2;3;1mx").attr == AT_BOLD);
    CHECK(last("\033[48:2::10:20:30mx").bg == (TERM_COLOR_RGB | 0x0a141e));
    CHECK(last("\033[38:2:10:20:30mx").fg == (TERM_COLOR_RGB | 0x0a141e));
    CHECK(last("\033[38:5:9;4mx").fg == (TERM_COLOR_256 | 9) && last("\033[38:5:9;4mx").attr == AT_UNDERLINE);
    CHECK(last("\033[4:3mx").attr == AT_UNDERLINE && !last("\033[4m\033[4:0mx").attr);
    CHECK(last("\033[1;31;42mx\033[mx").attr == 0 && !last("\033[1;31;42mx\033[mx").fg);
    CHECK(last("\033[1;2;3mx\033[22mx").attr == AT_ITALIC);
    CHECK(!last("\033[38;5;999mx").fg && !last("\033[38;5mx").fg && !last("\033[38;2;1mx").fg && !last("\033[38mx").fg);
    CHECK(last("\033[31mone\ntwo").fg == (TERM_COLOR_16 | 1));        /* goes on in the next row */

    StatusText t;
    const char *link = "\033]8;;https://example.com/a\033\\here\033]8;;\033\\ there";
    statusline_parse(&t, link, strlen(link));
    CHECK(t.nlinks == 1 && !strcmp(t.links[0], "https://example.com/a"));
    CHECK(t.rows[0].v[0].link == 1 && t.rows[0].v[3].link == 1 && t.rows[0].v[5].link == 0);
    statusline_text_free(&t);
    CHECK(!last("\033]8;;http://a b\007x").link && last("\033]8;id=1;http://a\007x").link == 1);
}

static const JVal *at(const JVal *o, const char *path) {
    char buf[200], *save = NULL;
    snprintf(buf, sizeof buf, "%s", path);
    for (char *k = strtok_r(buf, ".", &save); k && o; k = strtok_r(NULL, ".", &save)) o = j_obj_get(o, k);
    return o;
}
#define NUM(o, path) j_as_long(at(o, path), -1)
#define STR(o, path) j_as_str(at(o, path), "-")

static void test_input(void) {
    static const char STATS[] = "{\"model\":\"m-2\",\"context_window\":200000,\"autocompact_threshold\":160000,"
        "\"input_tokens\":40000,\"output_tokens\":500,\"cache_read_tokens\":30000,\"cache_write_tokens\":4000,"
        "\"total_usage\":{\"total_cost_usd\":0.25,\"api_ms\":1200},\"running_ms\":9000,\"lines_added\":3,"
        "\"lines_removed\":1,\"session_name\":\"my work\",\"prompt_id\":\"p-1\",\"effort\":\"high\"}";
    JVal *stats = j_parse(STATS, sizeof STATS - 1);
    StatusFacts f = { .session_id = "abc", .cwd = "/w/p", .project = "/w/p", .dirs = "/a b\n/c", .model = "m-1",
                      .version = "9.9", .vim_mode = "NORMAL", .stats = stats };
    JVal *o = statusline_input(&f);
    CHECK(!strcmp(STR(o, "model.id"), "m-2") && !strcmp(STR(o, "model.display_name"), "m-2"));
    CHECK(!strcmp(STR(o, "cwd"), "/w/p") && !strcmp(STR(o, "workspace.current_dir"), "/w/p"));
    CHECK(!strcmp(STR(o, "workspace.project_dir"), "/w/p") && j_arr_len(at(o, "workspace.added_dirs")) == 2);
    CHECK(!strcmp(STR(o, "session_id"), "abc") && !strcmp(STR(o, "session_name"), "my work"));
    CHECK(!strcmp(STR(o, "prompt_id"), "p-1") && !strcmp(STR(o, "version"), "9.9"));
    CHECK(!strcmp(STR(o, "vim.mode"), "NORMAL") && !strcmp(STR(o, "effort.level"), "high"));
    CHECK(j_as_num(at(o, "cost.total_cost_usd"), 0) == 0.25 && NUM(o, "cost.total_duration_ms") == 9000);
    CHECK(NUM(o, "cost.total_api_duration_ms") == 1200 && NUM(o, "cost.total_lines_added") == 3);
    CHECK(NUM(o, "context_window.total_input_tokens") == 40000 && NUM(o, "context_window.context_window_size") == 200000);
    /* of the auto-compact window, as documented */
    CHECK(NUM(o, "context_window.used_percentage") == 25 && NUM(o, "context_window.remaining_percentage") == 75);
    CHECK(NUM(o, "context_window.current_usage.input_tokens") == 6000);
    CHECK(NUM(o, "context_window.current_usage.cache_creation_input_tokens") == 4000);
    CHECK(NUM(o, "context_window.current_usage.cache_read_input_tokens") == 30000);
    CHECK(at(o, "exceeds_200k_tokens") && !j_as_bool(at(o, "exceeds_200k_tokens"), 1));
    j_free(o);
    j_free(stats);

    /* before the first answer; a price that is not known is null, not 0 */
    static const char EARLY[] = "{\"model\":\"m\",\"context_window\":1000,\"input_tokens\":0,"
                                "\"total_usage\":{\"total_cost_usd\":null}}";
    f = (StatusFacts){ .cwd = "/", .project = "/", .model = "m", .stats = stats = j_parse(EARLY, sizeof EARLY - 1) };
    o = statusline_input(&f);
    CHECK(at(o, "context_window.used_percentage")->t == J_NULL && at(o, "context_window.current_usage")->t == J_NULL);
    CHECK(NUM(o, "context_window.total_input_tokens") == 0 && at(o, "cost.total_cost_usd")->t == J_NULL);
    CHECK(!at(o, "vim") && !at(o, "session_id") && !at(o, "session_name") && !at(o, "effort") && !at(o, "worktree"));
    j_free(o);
    j_free(stats);
    f.stats = NULL;
    o = statusline_input(&f);
    CHECK(!strcmp(STR(o, "model.id"), "m") && !at(o, "context_window") && !at(o, "cost"));
    j_free(o);
}

static char top[200];
static void file(const char *name, const char *text) {
    char *p = path_join(top, name), *d = xstrdup(p);
    *strrchr(d, '/') = 0;
    fs_mkdir_p(d);
    CHECK(fs_write_file(p, text, strlen(text)) == 0);
    free(d);
    free(p);
}

static JVal *with_git(const char *dir) {
    char *cwd = path_join(top, dir);
    StatusFacts f = { .cwd = cwd, .project = cwd };
    JVal *o = statusline_input(&f);
    statusline_add_git(o, cwd);
    free(cwd);
    return o;
}

static void test_git(void) {
    static const struct { const char *url, *host, *owner, *name; } U[] = {
        { "https://github.com/one/two.git", "github.com", "one", "two" },
        { "https://user:key@git.example.com:8443/a/b/c/", "git.example.com", "a/b", "c" },
        { "git@github.com:one/two.git", "github.com", "one", "two" },
        { "ssh://git@example.com:22/one/two", "example.com", "one", "two" },
        { "/srv/git/two.git", "-", "-", "-" }, { "../two", "-", "-", "-" }, { "file:///srv/git/two.git", "-", "-", "-" },
        { "https://example.com/two", "-", "-", "-" },
    };
    for (size_t i = 0; i < sizeof U / sizeof U[0]; i++) {
        char *text = xstrdupf("[core]\n\turl = no\n[remote \"other\"]\n\turl = https://x.y/no/no\n"
                              "[remote \"origin\"]\n\tfetch = x\n\turl = %s\n[branch \"main\"]\n", U[i].url);
        file("main/.git/config", text);
        free(text);
        JVal *o = with_git("main/src");
        if (strcmp(STR(o, "workspace.repo.host"), U[i].host) || strcmp(STR(o, "workspace.repo.owner"), U[i].owner) ||
            strcmp(STR(o, "workspace.repo.name"), U[i].name)) {
            fprintf(stderr, "FAIL %s is %s, %s, %s\n", U[i].url, STR(o, "workspace.repo.host"),
                    STR(o, "workspace.repo.owner"), STR(o, "workspace.repo.name"));
            fails++;
        }
        CHECK(!at(o, "workspace.git_worktree"));
        j_free(o);
    }
    file("main/.git/config", "[remote \"origin\"]\nurl=git@github.com:one/two\n");
    file("main/.git/worktrees/side/commondir", "../..\n");
    char *link = xstrdupf("gitdir: %s/main/.git/worktrees/side\n", top);
    file("tree/.git", link);
    free(link);
    JVal *o = with_git("tree");
    CHECK(!strcmp(STR(o, "workspace.git_worktree"), "side") && !strcmp(STR(o, "workspace.repo.name"), "two"));
    j_free(o);
    file("odd/.git", "nothing");
    o = with_git("odd");
    CHECK(!at(o, "workspace.repo") && !at(o, "workspace.git_worktree"));
    j_free(o);
}

static char *run(const char *command) {
    StatusFacts f = { .session_id = "abc", .cwd = top, .project = top };
    StatusRun *r = statusline_start(command, top, top, statusline_input(&f), 77, 22);
    char *out = NULL;
    for (int i = 0; r && !statusline_done(r, &out); i++) {
        if (i > 3000) { statusline_cancel(r); return xstrdup("too slow"); }
        msleep(5);
    }
    return out;
}

static void test_run(void) {
    setenv("COLUMNS", "5", 1);
    char *out = run("cat; echo \" $COLUMNS $LINES $(pwd)\"");
    char *want = xstrdupf(" 77 22 %s\n", top);
    CHECK(out && strstr(out, "\"session_id\":\"abc\"") && strstr(out, want));
    free(want);
    free(out);
    CHECK((out = run("echo half; exit 3")) == NULL);        /* only with exit code 0 */
    CHECK((out = run("echo no >&2; no-such-command-here")) == NULL);
    out = run("yes | head -c 100000 >/dev/null; echo fine");      /* reads no input */
    CHECK(out && !strcmp(out, "fine\n"));
    free(out);

    /* one that hangs, or prints without end, is ended with what it started */
    static const char *const LONG[] = { "sleep 300 & echo $! > pid; wait", "echo $$ > pid; exec yes" };
    for (int i = 0; i < 2; i++) {
        char *pid = path_join(top, "pid"), *text = NULL, *proc;
        size_t len;
        unlink(pid);
        StatusRun *r = statusline_start(LONG[i], top, top, j_obj(), 80, 24);
        for (int k = 0; k < 2000 && fs_size(pid) <= 0; k++) msleep(5);
        CHECK(!statusline_done(r, &out));
        int64_t before = now_ms();
        statusline_cancel(r);
        CHECK(now_ms() - before < 1000);
        statusline_settle(10000);
        CHECK(fs_read_file(pid, &text, &len) == 0);
        proc = xstrdupf("kill -0 %d 2>/dev/null", text ? atoi(text) : 0);
        int gone = 0;
        for (int k = 0; k < 400 && !gone; k++) { gone = system(proc) != 0; if (!gone) msleep(5); }
        CHECK(gone);
        free(proc);
        free(text);
        free(pid);
    }
}

int main(void) {
    char base[] = "/tmp/fdx_statusline_XXXXXX";
    CHECK(mkdtemp(base) != NULL);
    char *real = path_canonical(base);
    snprintf(top, sizeof top, "%s", real ? real : base);
    free(real);
    test_text();
    test_colors();
    test_input();
    test_git();
    test_run();
    char *cmd = xstrdupf("rm -rf '%s'", top);
    CHECK(system(cmd) == 0);
    free(cmd);
    if (fails) { fprintf(stderr, "test_statusline: %d failures\n", fails); return 1; }
    printf("test_statusline: OK\n");
    return 0;
}
