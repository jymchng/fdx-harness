/* fdx - tests/test_skills.c: SKILL.md discovery, frontmatter parsing,
 * duplicate precedence, malformed files, body truncation and dynamic
 * slash-command registration. */
#include "../src/skills.h"
#include "../src/ux.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char g_home[512];
static char g_proj[512];

/* fresh HOME + project trees (discovery reads $HOME each call) */
static void reset_dirs(void) {
    char cmd[2200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' '%s' && mkdir -p '%s' '%s'",
             g_home, g_proj, g_home, g_proj);
    CHECK(system(cmd) == 0);
    setenv("HOME", g_home, 1);
}

static void write_skill(const char *base, const char *rel, const char *content) {
    char *dir = path_join(base, rel);
    CHECK(fs_mkdir_p(dir) == 0);
    char *file = path_join(dir, "SKILL.md");
    CHECK(fs_write_file(file, content, strlen(content)) == 0);
    free(file);
    free(dir);
}

static void write_command(const char *base, const char *rel, const char *file,
                          const char *content) {
    char *dir = path_join(base, rel);
    CHECK(fs_mkdir_p(dir) == 0);
    char *path = path_join(dir, file);
    CHECK(fs_write_file(path, content, strlen(content)) == 0);
    free(path);
    free(dir);
}

static void test_missing_dirs(void) {
    reset_dirs();
    SkillSet set;
    skills_init(&set);
    CHECK(skills_discover(&set, "/nonexistent/fdx/project") == 0);
    CHECK(set.n == 0);
    CHECK(skills_find(&set, "anything") == NULL);
    skills_free(&set);
}

static void test_discovery_and_frontmatter(void) {
    reset_dirs();
    write_skill(g_home, ".config/fdx/skills/alpha",
        "---\n"
        "name: alpha\n"
        "description: Alpha does a thing\n"
        "argument-hint: [topic]\n"
        "---\n"
        "\n"
        "# Alpha\n"
        "Follow these steps.\n");
    /* no name -> directory name; folded description; unknown keys ignored */
    write_skill(g_home, ".config/fdx/skills/beta",
        "---\n"
        "description: >-\n"
        "  Beta handles many things\n"
        "  across two lines.\n"
        "metadata:\n"
        "  version: 1\n"
        "---\n"
        "Beta body.\n");
    /* quoted description with an inline comment after the closing quote */
    write_skill(g_home, ".config/fdx/skills/gamma",
        "---\n"
        "name: 'gamma'\n"
        "description: \"Quoted: yes\"  # menu text\n"
        "---\n"
        "Gamma body.\n");

    SkillSet set;
    skills_init(&set);
    CHECK(skills_discover(&set, g_proj) == 3);

    const Skill *sk = skills_find(&set, "alpha");
    CHECK(sk != NULL);
    if (sk) {
        CHECK(strcmp(sk->desc, "Alpha does a thing") == 0);
        CHECK(strstr(sk->body, "Follow these steps.") != NULL);
        CHECK(!sk->truncated);
        CHECK(sk->source == SKILL_SRC_USER);
        CHECK(strstr(sk->path, "SKILL.md") != NULL);
        CHECK(sk->arg_hint && strcmp(sk->arg_hint, "[topic]") == 0);
        CHECK(strcmp(skills_source_label(sk->source), "user") == 0);
        char *menu = skills_menu_desc(sk);
        CHECK(menu && strcmp(menu, "Alpha does a thing (user)") == 0);
        free(menu);
    }
    sk = skills_find(&set, "beta");
    CHECK(sk != NULL);
    if (sk) {
        CHECK(strcmp(sk->name, "beta") == 0);
        CHECK(strcmp(sk->desc, "Beta handles many things across two lines.") == 0);
        CHECK(strstr(sk->body, "Beta body.") != NULL);
    }
    sk = skills_find(&set, "gamma");
    CHECK(sk != NULL);
    if (sk) CHECK(strcmp(sk->desc, "Quoted: yes") == 0);

    char *list = skills_list_text(&set);
    CHECK(list && strstr(list, "Skills (3):"));
    CHECK(list && strstr(list, "/alpha (user) - Alpha does a thing"));
    CHECK(list && strstr(list, "/beta"));
    free(list);
    skills_free(&set);
    skills_init(&set);
    list = skills_list_text(&set);
    CHECK(list && strstr(list, "No skills found"));
    free(list);
    skills_free(&set);
}

static void test_project_precedence(void) {
    reset_dirs();
    write_skill(g_home, ".config/fdx/skills/dup",
        "---\nname: dup\ndescription: from user\n---\nuser body\n");
    write_skill(g_proj, ".fdx/skills/dup",
        "---\nname: dup\ndescription: from project\n---\nproject body\n");

    SkillSet set;
    skills_init(&set);
    CHECK(skills_discover(&set, g_proj) == 1);
    const Skill *sk = skills_find(&set, "dup");
    CHECK(sk != NULL);
    if (sk) {
        /* Claude Code: personal/user skills win over project skills. */
        CHECK(strcmp(sk->desc, "from user") == 0);
        CHECK(sk->source == SKILL_SRC_USER);
        CHECK(strstr(sk->body, "user body") != NULL);
        CHECK(strstr(sk->body, "project body") == NULL);
        CHECK(strcmp(skills_source_label(sk->source), "user") == 0);
        char *menu = skills_menu_desc(sk);
        CHECK(menu && strcmp(menu, "from user (user)") == 0);
        free(menu);
    }
    skills_free(&set);
}

static void test_same_source_precedence(void) {
    reset_dirs();
    write_skill(g_home, ".config/fdx/skills/dup-a",
        "---\nname: same\ndescription: user-a\n---\na\n");
    write_skill(g_home, ".config/fdx/skills/dup-b",
        "---\nname: same\ndescription: user-b\n---\nb\n");
    write_skill(g_proj, ".fdx/skills/pdup-a",
        "---\nname: psame\ndescription: project-a\n---\na\n");
    write_skill(g_proj, ".fdx/skills/pdup-b",
        "---\nname: psame\ndescription: project-b\n---\nb\n");

    SkillSet set;
    skills_init(&set);
    CHECK(skills_discover(&set, g_proj) == 2);
    const Skill *sk = skills_find(&set, "same");
    CHECK(sk && sk->source == SKILL_SRC_USER && strcmp(sk->desc, "user-a") == 0);
    sk = skills_find(&set, "psame");
    CHECK(sk && sk->source == SKILL_SRC_PROJECT && strcmp(sk->desc, "project-a") == 0);
    skills_free(&set);
}

static void test_malformed(void) {
    reset_dirs();
    /* unclosed frontmatter: malformed, skipped entirely */
    write_skill(g_home, ".config/fdx/skills/broken",
        "---\nname: broken\ndescription: never closed\nbody\n");
    /* garbage field lines but a closed block: loads with defaults */
    write_skill(g_home, ".config/fdx/skills/sloppy",
        "---\n"
        "name:\n"
        "  : : not yaml\n"
        "description\n"
        "---\n"
        "Sloppy body first line.\n");

    SkillSet set;
    skills_init(&set);
    CHECK(skills_discover(&set, g_proj) == 1);
    CHECK(skills_find(&set, "broken") == NULL);
    const Skill *sk = skills_find(&set, "sloppy");
    CHECK(sk != NULL);
    if (sk) CHECK(strcmp(sk->desc, "Sloppy body first line.") == 0);
    skills_free(&set);
}

static void test_truncation(void) {
    reset_dirs();
    size_t big = SKILL_MAX_BODY + 100;
    char *content = xmalloc(big + 128);
    int off = snprintf(content, 128, "---\nname: long\ndescription: long body\n---\n");
    memset(content + off, 'x', big);
    content[off + big] = 0;
    write_skill(g_home, ".config/fdx/skills/long", content);
    free(content);

    SkillSet set;
    skills_init(&set);
    CHECK(skills_discover(&set, g_proj) == 1);
    const Skill *sk = skills_find(&set, "long");
    CHECK(sk != NULL);
    if (sk) {
        CHECK(sk->truncated);
        CHECK(strlen(sk->body) == SKILL_MAX_BODY);
        CHECK(sk->body_len == big);
        char *r = skills_render(sk, NULL);
        CHECK(strncmp(r, "Skill: long\n\n", 13) == 0);
        CHECK(strstr(r, "truncated") != NULL);
        free(r);
    }
    skills_free(&set);

    /* render includes invocation arguments */
    char *r = skills_render(NULL, NULL);
    CHECK(r != NULL && strstr(r, "Skill:") != NULL);
    free(r);
}

static void test_arguments_and_command_files(void) {
    reset_dirs();
    /* SKILL.md with argument placeholders */
    write_skill(g_home, ".config/fdx/skills/argy",
        "---\nname: argy\ndescription: argument template\n---\n"
        "Fix $ARGUMENTS now.\n"
        "First: $0 · Second: $1 · Indexed: $ARGUMENTS[1]\n"
        "Missing: $5 stays · Cost: \\$1.00\n");
    /* user command file: name comes from the file name, not frontmatter */
    write_command(g_home, ".config/fdx/commands", "deploy.md",
        "---\nname: ignored\ndescription: Deploy a build\n---\n"
        "Deploy $ARGUMENTS to production.\n");
    /* declared named arguments: inline and block list forms */
    write_skill(g_home, ".config/fdx/skills/named",
        "---\nname: named\ndescription: named arguments\n"
        "arguments: [first, second]\n---\n"
        "F=$first S=$second ONE=$1 TWO=$2 ALL=$ARGUMENTS\n");
    write_skill(g_home, ".config/fdx/skills/blockargs",
        "---\nname: blockargs\ndescription: block arguments\n"
        "arguments:\n  - left\n  - right\n---\n"
        "L=$left R=$right\n");
    /* project command file: plain body, no placeholder -> args appended */
    write_command(g_proj, ".fdx/commands", "triage.md",
        "Triage this report.\n");

    SkillSet set;
    skills_init(&set);
    CHECK(skills_discover(&set, g_proj) == 5);
    CHECK(skills_find(&set, "ignored") == NULL);

    const Skill *sk = skills_find(&set, "argy");
    CHECK(sk != NULL);
    if (sk) {
        char *r = skills_render(sk, "\"high bit\" low");
        CHECK(strstr(r, "Fix \"high bit\" low now.") != NULL);
        CHECK(strstr(r, "First: high bit · Second: low · Indexed: low") != NULL);
        CHECK(strstr(r, "Missing: $5 stays") != NULL);   /* unmatched stays */
        CHECK(strstr(r, "Cost: $1.00") != NULL);          /* escaped dollar */
        free(r);
        r = skills_render(sk, "");
        CHECK(strstr(r, "Fix  now.") != NULL);
        free(r);
    }

    sk = skills_find(&set, "deploy");
    CHECK(sk != NULL);
    if (sk) {
        CHECK(strcmp(sk->desc, "Deploy a build") == 0);
        char *r = skills_render(sk, "staging");
        CHECK(strstr(r, "Deploy staging to production.") != NULL);
        free(r);
    }

    sk = skills_find(&set, "triage");
    CHECK(sk != NULL);
    if (sk) {
        char *r = skills_render(sk, "one two");
        CHECK(strstr(r, "Triage this report.") != NULL);
        CHECK(strstr(r, "ARGUMENTS: one two") != NULL);   /* fallback append */
        free(r);
    }
    sk = skills_find(&set, "named");
    CHECK(sk != NULL);
    if (sk) {
        CHECK(sk->narg_names == 2);
        char *r = skills_render(sk, "\"alpha beta\" gamma");
        CHECK(strstr(r, "F=alpha beta S=gamma ONE=gamma TWO=$2 ALL=\"alpha beta\" gamma") != NULL);
        free(r);
        r = skills_render(sk, "");
        CHECK(strstr(r, "F= S= ONE=$1 TWO=$2 ALL=") != NULL);
        free(r);
    }
    sk = skills_find(&set, "blockargs");
    CHECK(sk != NULL);
    if (sk) {
        CHECK(sk->narg_names == 2);
        char *r = skills_render(sk, "one two");
        CHECK(strstr(r, "L=one R=two") != NULL);
        free(r);
    }
    skills_free(&set);
}

static void test_command_lookup(void) {
    ux_command_clear_dynamic();
    size_t base = ux_command_count();
    CHECK(ux_command_add_dynamic("/alpha", "", "Alpha does a thing") == 0);
    CHECK(ux_command_count() == base + 1);

    const UxCmd *c = ux_command_find("/alpha");
    CHECK(c != NULL);
    if (c) CHECK(strcmp(c->desc, "Alpha does a thing") == 0);
    CHECK(ux_command_at(base) == c);
    CHECK(ux_command_at(base + 1) == NULL);

    CHECK(ux_command_add_dynamic("/alpha", "", "duplicate") != 0);  /* dup */
    CHECK(ux_command_add_dynamic("/help", "", "shadow") != 0);      /* built-in */
    CHECK(ux_command_add_dynamic("alpha", "", "no slash") != 0);    /* malformed */

    size_t n = 0;
    const UxCmd **m = ux_command_filter("alp", &n);
    CHECK(n == 1);
    if (n == 1) CHECK(strcmp(m[0]->name, "/alpha") == 0);
    free(m);

    const char *ghost = ux_command_ghost("alp");
    CHECK(ghost && strcmp(ghost, "ha") == 0);

    ux_command_clear_dynamic();
    CHECK(ux_command_find("/alpha") == NULL);
    CHECK(ux_command_count() == base);
}

static void test_user_invocable(void) {
    reset_dirs();
    write_skill(g_home, ".config/fdx/skills/visible",
        "---\nname: visible\ndescription: Visible.\n---\nbody\n");
    write_skill(g_home, ".config/fdx/skills/hidden",
        "---\nname: hidden\ndescription: Hidden from the menu.\n"
        "user-invocable: false\n---\nhidden body\n");
    SkillSet set;
    skills_init(&set);
    CHECK(skills_discover(&set, g_proj) == 2);
    const Skill *sk = skills_find(&set, "visible");
    CHECK(sk && sk->user_invocable == 1 && skills_menu_visible(sk));
    sk = skills_find(&set, "hidden");
    CHECK(sk && sk->user_invocable == 0 && !skills_menu_visible(sk));
    skills_free(&set);
}

static void test_invoke(void) {
    reset_dirs();
    write_skill(g_proj, ".fdx/skills/greet",
        "---\nname: greet\ndescription: Greet.\n---\nSay hello to $ARGUMENTS.\n");
    char err[128] = "";
    char *out = skills_invoke(g_proj, "greet", "world", err, sizeof err);
    CHECK(out && strstr(out, "Skill: greet") && strstr(out, "Say hello to world."));
    free(out);
    out = skills_invoke(g_proj, "missing", NULL, err, sizeof err);
    CHECK(out == NULL && strstr(err, "missing"));
}

int main(void) {
    snprintf(g_home, sizeof g_home, "/tmp/fdx-test-skills-home-%ld", (long)getpid());
    snprintf(g_proj, sizeof g_proj, "/tmp/fdx-test-skills-proj-%ld", (long)getpid());

    test_missing_dirs();
    test_discovery_and_frontmatter();
    test_project_precedence();
    test_same_source_precedence();
    test_malformed();
    test_truncation();
    test_arguments_and_command_files();
    test_user_invocable();
    test_command_lookup();
    test_invoke();

    char cmd[2200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' '%s'", g_home, g_proj);
    CHECK(system(cmd) == 0);

    if (fails) { fprintf(stderr, "test_skills: %d FAILED\n", fails); return 1; }
    printf("test_skills: all passed\n");
    return 0;
}
