/* fdx - tests/test_skills.c: SKILL.md discovery, frontmatter parsing,
 * duplicate precedence, malformed files, body truncation and dynamic
 * slash-command registration. */
#include "../src/skills.h"
#include "../src/bundled_skills.h"
#include "../src/config.h"
#include "../src/agent/effort.h"
#include "../src/ux.h"
#include "../src/util.h"
#include "../src/ipc/json.h"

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

static const Skill *load(SkillSet *set, const char *name, const char *text) {
    reset_dirs();
    char rel[128];
    snprintf(rel, sizeof rel, ".fdx/skills/%s", name);
    write_skill(g_proj, rel, text);
    skills_init(set);
    skills_discover(set, g_proj);
    const Skill *sk = skills_find(set, name);
    CHECK(sk != NULL);
    return sk;
}

static void test_fields(void) {
    SkillSet set;
    const Skill *sk = load(&set, "full",
        "---\n# a comment: with a colon\ndescription: Does it\nwhen_to_use: When asked\n"
        "disable-model-invocation: yes\nallowed-tools: Bash(git add *) Bash(git commit *), Read\n"
        "disallowed-tools:\n  - Write\n  - \"Bash(rm *)\"\nmodel: some-model\ncontext: fork\n"
        "agent: Explore\nbackground: false\npaths: \"src/**/*.{ts,tsx}, docs/*.md\"\n"
        "license: MIT\nmetadata:\n  author: somebody\n---\nBody\n");
    if (sk) {
        CHECK(sk->no_model && sk->user_invocable && sk->fork && !sk->background);
        CHECK(sk->allowed.n == 3 && !strcmp(sk->allowed.v[1], "Bash(git commit *)") &&
              !strcmp(sk->allowed.v[2], "Read"));
        CHECK(sk->disallowed.n == 2 && !strcmp(sk->disallowed.v[1], "Bash(rm *)"));
        CHECK(sk->model && !strcmp(sk->model, "some-model"));
        CHECK(sk->agent && !strcmp(sk->agent, "Explore"));
        CHECK(!strcmp(sk->listing, "Does it - When asked") && !strcmp(sk->desc, "Does it"));
        CHECK(sk->paths.n == 2 && sk->problems == NULL);
        CHECK(skills_path_matches(sk, "src/a.ts") && skills_path_matches(sk, "src/x/y/a.tsx"));
        CHECK(skills_path_matches(sk, "./docs/a.md") && !skills_path_matches(sk, "docs/x/a.md"));
        CHECK(!skills_path_matches(sk, "src/a.c") && !skills_path_matches(sk, "lib/src/a.ts"));
    }
    skills_free(&set);

    /* what has no effect is named */
    sk = load(&set, "odd",
        "---\ndescription: x\neffort: much\nhooks:\n  PreToolUse: *all\n"
        "shell: powershell\nallowed_tools: Read\nmodel: inherit\nagent: Plan\n"
        "allowed-tools: [Read, \"Bash(ls *)\"]\n---\nBody\n");
    if (sk) {
        CHECK(sk->problems && strstr(sk->problems, "effort: much") && !sk->effort && strstr(sk->problems, "hooks") &&
              strstr(sk->problems, "shell: powershell") && strstr(sk->problems, "allowed_tools") &&
              strstr(sk->problems, "agent (without context: fork)"));
        CHECK(sk->problems && !strstr(sk->problems, "PreToolUse") && !sk->hooks);
        CHECK(sk->model == NULL && !sk->fork && sk->background && !sk->no_model);
        CHECK(sk->allowed.n == 2 && !strcmp(sk->allowed.v[1], "Bash(ls *)"));
        char *text = skills_list_text(&set);
        CHECK(strstr(text, "not supported, without effect: effort: much, hooks (line 1: \"*all\" is not supported") != NULL);
        free(text);
    }
    skills_free(&set);
    sk = load(&set, "vague", "---\ndescription: x\ndisable-model-invocation: always\n---\nBody\n");
    if (sk) CHECK(sk->no_model);
    skills_free(&set);
}

static int not_beta(void *ud, const Skill *sk) { (void)ud; return strcmp(sk->name, "beta") != 0; }

static void test_listing(void) {
    reset_dirs();
    SkillSet set;
    skills_init(&set);
    CHECK(skills_listing(&set, NULL, NULL, 1536, 8000) == NULL);
    write_skill(g_home, ".config/fdx/skills/alpha",
        "---\ndescription: Run <branch>\nwhen_to_use: on Fridays\n---\nSECRET BODY\n");
    write_skill(g_home, ".config/fdx/skills/beta", "---\ndescription: Second\n---\nB\n");
    write_skill(g_home, ".config/fdx/skills/gamma",
        "---\ndescription: Third\ndisable-model-invocation: true\n---\nC\n");
    write_skill(g_home, ".config/fdx/skills/omega",
        "---\ndescription: Fourth\nuser-invocable: false\n---\nD\n");
    skills_discover(&set, g_proj);
    char *l = skills_listing(&set, NULL, NULL, 1536, 8000);
    CHECK(l && !strcmp(l, "- alpha: Run &lt;branch&gt; - on Fridays\n- beta: Second\n- omega: Fourth\n"));
    free(l);
    l = skills_listing(&set, not_beta, NULL, 3, 8000);
    CHECK(l && !strcmp(l, "- alpha: Run…\n- omega: Fou…\n"));
    free(l);
    /* over the limit: every name, descriptions from the front */
    l = skills_listing(&set, NULL, NULL, 1536, 64);
    CHECK(l && !strcmp(l, "- alpha: Run &lt;branch&gt; - on Fridays\n- beta: Second\n- omega\n"));
    free(l);
    l = skills_listing(&set, NULL, NULL, 1536, 1);
    CHECK(l && !strcmp(l, "- alpha\n- beta\n- omega\n"));
    free(l);
    skills_free(&set);
}

typedef struct { char seen[512]; const char *refuse; } Cmds;
static char *fake_command(void *ud, const char *command, int run, char **err) {
    Cmds *c = ud;
    size_t n = strlen(c->seen);
    snprintf(c->seen + n, sizeof c->seen - n, "%d:%s;", run, command);
    if (c->refuse && strstr(command, c->refuse)) { *err = xstrdup("no"); return NULL; }
    return xstrdup(run ? "OUT !`again` $0" : "");
}

static void test_commands_and_variables(void) {
    SkillSet set;
    SkillVars vars = { "/the/project", "sess-1", NULL };
    const Skill *sk = load(&set, "cmds",
        "---\ndescription: x\n---\n!`one $0` and\t!`two` but KEY=!`three`\n```!\nfour\nfive\n```\n"
        "${CLAUDE_PROJECT_DIR} ${CLAUDE_SESSION_ID} ${CLAUDE_SKILL_DIR}/x ${OTHER} \\$HOME \\$0 $1\n");
    if (sk) {
        CHECK(skills_has_commands(sk));
        Cmds c = { "", NULL };
        char *err = NULL;
        /* an argument with a command in it stays text */
        char *r = skills_render_run(sk, "A '!`evil`'", &vars, fake_command, &c, &err);
        CHECK(r && !err);
        CHECK(!strcmp(c.seen, "0:one A;0:two;0:four\nfive\n;1:one A;1:two;1:four\nfive\n;"));
        CHECK(r && strstr(r, "OUT !`again` $0 and\tOUT !`again` $0 but KEY=!`three`\nOUT !`again` $0\n"));
        CHECK(r && strstr(r, "/the/project sess-1 ") && strstr(r, "/.fdx/skills/cmds/x ${OTHER} \\$HOME $0 !`evil`"));
        free(r);
        /* the last one is refused: none runs */
        Cmds d = { "", "four" };
        r = skills_render_run(sk, "", &vars, fake_command, &d, &err);
        CHECK(r == NULL && err && !strcmp(err, "no") && !strstr(d.seen, "1:"));
        free(err);
        r = skills_render(sk, "A");
        CHECK(strstr(r, "!`one A` and") != NULL);   /* nobody to run it */
        free(r);
    }
    skills_free(&set);
    sk = load(&set, "plain", "---\ndescription: x\n---\nWow!`no` and ```!x``` $HOME\n");
    if (sk) CHECK(!skills_has_commands(sk));
    skills_free(&set);
}

static const char *body_of(const SkillSet *set, const char *name) {
    const Skill *sk = skills_find(set, name);
    return sk ? sk->body : "(none)";
}

/* A project and a home made for Claude Code work as they are; of two with one
 * name the user's counts, then fdx's own. */
static void test_claude_folders(void) {
    static const char *const SKILLS[] = { ".config/fdx/skills/", ".claude/skills/" };
    static const char *const CMDS[] = { ".config/fdx/commands", ".claude/commands" };
    reset_dirs();
    unsetenv("CLAUDE_CONFIG_DIR");
    for (int claude = 0; claude < 2; claude++) {
        char rel[100];
        const char *who = claude ? "claude" : "fdx";
        snprintf(rel, sizeof rel, "%sboth", SKILLS[claude]);
        write_skill(g_home, rel, who);
        write_command(g_home, CMDS[claude], "cmd.md", who);
        write_skill(g_proj, claude ? ".claude/skills/pboth" : ".fdx/skills/pboth", who);
    }
    write_skill(g_home, ".claude/skills/mine", "mine");
    write_skill(g_proj, ".claude/skills/mine", "the project's");
    write_command(g_proj, ".claude/commands", "deploy.md", "---\nname: other\n---\ndeploy $ARGUMENTS");
    write_command(g_proj, ".claude/commands/frontend", "component.md", "a component");
    write_command(g_proj, ".claude/commands/frontend/deep", "x.md", "deep");
    char loop[600];
    snprintf(loop, sizeof loop, "%s/.claude/commands/frontend/loop", g_proj);
    CHECK(symlink("..", loop) == 0);
    SkillSet set;
    skills_init(&set);
    skills_discover(&set, g_proj);
    CHECK(!strcmp(body_of(&set, "both"), "fdx") && !strcmp(body_of(&set, "cmd"), "fdx"));
    CHECK(!strcmp(body_of(&set, "pboth"), "fdx") && !strcmp(body_of(&set, "mine"), "mine"));
    CHECK(!strcmp(body_of(&set, "deploy"), "deploy $ARGUMENTS"));
    CHECK(!strcmp(body_of(&set, "frontend:component"), "a component"));
    CHECK(!strcmp(body_of(&set, "frontend:deep:x"), "deep"));
    CHECK(skills_find(&set, "deploy") && skills_find(&set, "deploy")->source == SKILL_SRC_PROJECT);
    skills_free(&set);
    /* the folder of Claude Code can be somewhere else */
    char moved[600];
    snprintf(moved, sizeof moved, "%s/moved", g_home);
    write_skill(moved, "skills/elsewhere", "elsewhere");
    setenv("CLAUDE_CONFIG_DIR", moved, 1);
    skills_discover(&set, NULL);
    CHECK(!strcmp(body_of(&set, "elsewhere"), "elsewhere") && !skills_find(&set, "mine"));
    unsetenv("CLAUDE_CONFIG_DIR");
    skills_free(&set);
}

static void in_folder(const char *dir, const char *what) {
    char *path = path_join(g_proj, dir);
    CHECK(fs_mkdir_p(path) == 0);
    write_skill(path, what, dir);
    free(path);
}

/* Project folders above the one fdx runs in, up to the repository root, and
 * those below it, once they are named. */
static void test_other_folders(void) {
    reset_dirs();
    SkillSet set;
    skills_init(&set);
    char web[600], outside[600];
    in_folder("repo", ".claude/skills/deploy");
    in_folder("repo", ".claude/skills/root-only");
    in_folder("repo/apps/web", ".claude/skills/deploy");
    in_folder("repo/apps/web", ".fdx/skills/web-only");
    in_folder("repo/apps", ".fdx/skills/middle");
    snprintf(outside, sizeof outside, "%s/.claude/skills", g_proj);     /* above the repository */
    write_skill(outside, "stranger", "x");
    snprintf(web, sizeof web, "%s/repo/apps/web", g_proj);

    /* no repository: only the folder itself */
    skills_discover(&set, web);
    CHECK(set.n == 2 && !strcmp(body_of(&set, "deploy"), "repo/apps/web"));
    skills_free(&set);
    char *git = path_join(g_proj, "repo/.git");
    CHECK(fs_mkdir_p(git) == 0);
    free(git);
    skills_discover(&set, web);
    CHECK(set.n == 4 && !skills_find(&set, "stranger"));
    CHECK(!strcmp(body_of(&set, "deploy"), "repo/apps/web"));           /* the nearer one */
    CHECK(!strcmp(body_of(&set, "root-only"), "repo") && !strcmp(body_of(&set, "middle"), "repo/apps"));
    const Skill *up = skills_find(&set, "root-only"), *own = skills_find(&set, "web-only");
    CHECK(up && up->above && up->claude && own && !own->above && !own->claude);
    skills_free(&set);

    /* below: not before a file there is used */
    char repo[600], file[700];
    snprintf(repo, sizeof repo, "%s/repo", g_proj);
    skills_discover(&set, repo);
    CHECK(set.n == 2 && !strcmp(body_of(&set, "deploy"), "repo"));
    skills_free(&set);
    snprintf(file, sizeof file, "%s/index.html", web);
    CHECK(fs_write_file(file, "x", 1) == 0);
    snprintf(file, sizeof file, "%s/top.txt", repo);
    CHECK(fs_write_file(file, "x", 1) == 0);
    CHECK(skills_nested_note(repo, "top.txt") == 0 && skills_nested_note(repo, "../nothing") == 0);
    CHECK(skills_nested_note(repo, "apps/web/index.html") == 2 && skills_nested_note(repo, "apps/web/index.html") == 0);
    char *list = skills_nested_list();
    CHECK(!strcmp(list, "apps\napps/web\n"));
    free(list);
    skills_discover(&set, repo);
    CHECK(set.n == 5 && !strcmp(body_of(&set, "deploy"), "repo"));
    CHECK(!strcmp(body_of(&set, "apps/web:deploy"), "repo/apps/web"));
    CHECK(!strcmp(body_of(&set, "web-only"), "repo/apps/web"));
    CHECK(skills_find(&set, "apps/web:web-only") == skills_find(&set, "web-only"));
    const Skill *sk = skills_find(&set, "apps/web:deploy");
    CHECK(sk && strstr(sk->desc, "apps/web/") && skills_menu_visible(sk));
    char *said = skills_listing(&set, NULL, NULL, 1536, 8000);
    CHECK(strstr(said, "- apps/web:deploy: (for files in apps/web/) repo/apps/web") != NULL);
    CHECK(strstr(said, "For files in apps/web/ use the skill apps/web:deploy, not deploy.") != NULL);
    free(said);
    skills_free(&set);
    /* a link that leads out of the project brings nothing in */
    snprintf(file, sizeof file, "%s/link", repo);
    CHECK(symlink(g_proj, file) == 0);
    CHECK(!skills_nested_dir(repo, "link") && skills_nested_note(repo, "link/repo/apps/web/index.html") == 0);
    skills_nested_set("");
    CHECK(skills_nested_dir(repo, "apps/web") && !skills_nested_dir(repo, ".") && !skills_nested_dir(repo, "none"));
    skills_nested_set(NULL);
}

static void test_overrides(void) {
    reset_dirs();
    SkillSet set;
    skills_init(&set);
    write_skill(g_home, ".claude/skills/a", "---\ndescription: about a\n---\nA");
    write_skill(g_home, ".claude/skills/b", "---\ndescription: about b\n---\nB");
    write_skill(g_home, ".claude/skills/c", "---\ndescription: about c\n---\nC");
    write_skill(g_home, ".claude/skills/d", "---\ndescription: about d\n---\nD");
    skills_discover(&set, NULL);
    skills_override(&set, "off a\nname-only b\nuser-invocable-only c\noff d\non d\noff a b\n");
    char *said = skills_listing(&set, NULL, NULL, 1536, 8000);
    CHECK(!strcmp(said, "- b\n- d: about d\n"));
    free(said);
    CHECK(!skills_menu_visible(skills_find(&set, "a")) && skills_menu_visible(skills_find(&set, "b")) &&
          skills_menu_visible(skills_find(&set, "c")) && skills_menu_visible(skills_find(&set, "d")));
    skills_free(&set);
}

static void test_hooks_field(void) {
    reset_dirs();
    SkillSet set;
    const Skill *sk = load(&set, "watch", "---\ndescription: x\nhooks:\n  PreToolUse:\n    - matcher: Bash\n      hooks:\n"
        "        - type: command\n          command: ./check.sh\n          once: true\nmodel: inherit\n---\nBody\n");
    char *json = sk && sk->hooks ? j_dump(sk->hooks) : xstrdup("");
    CHECK(!strcmp(json, "{\"PreToolUse\":[{\"matcher\":\"Bash\",\"hooks\":[{\"type\":\"command\",\"command\":\"./check.sh\",\"once\":true}]}]}"));
    CHECK(sk && !sk->problems);
    free(json);
    skills_free(&set);
}

/* The skills that come with fdx: behind one's own, which wins by its name. */
static void test_bundled(void) {
    reset_dirs();
    unsetenv("CLAUDE_CODE_DISABLE_BUNDLED_SKILLS");
    static Config cfg;
    memset(&cfg, 0, sizeof cfg);
    SkillSet set;
    skills_init(&set);
    write_skill(g_proj, ".claude/skills/verify", "---\ndescription: x\n---\nMY OWN\n");
    skills_for(&set, g_proj, &cfg);
    const Skill *sk = skills_find(&set, "code-review");
    CHECK(sk && sk->source == SKILL_SRC_BUNDLED && sk->fork && sk->background && !sk->problems);
    CHECK(skills_find(&set, "review") == sk);
    sk = skills_find(&set, "verify");
    CHECK(sk && sk->source == SKILL_SRC_PROJECT && skills_own(&set) == 1);
    static const char *const REST[] = { "security-review", "simplify", "run", "fewer-permission-prompts", "debug" };
    for (int i = 0; i < 5; i++) {
        sk = skills_find(&set, REST[i]);
        CHECK(sk && sk->source == SKILL_SRC_BUNDLED && !sk->truncated && !sk->problems && *sk->desc);
    }
    char *text = skills_list_text(&set);
    CHECK(strstr(text, "Skills (1):") && !strstr(text, "simplify"));
    free(text);
    skills_free(&set);

    /* a skill of one's own takes the other name, and settings hide one */
    write_skill(g_proj, ".claude/skills/review", "---\ndescription: x\n---\nMINE\n");
    snprintf(cfg.skill_states, sizeof cfg.skill_states, "off simplify\n");
    skills_init(&set);
    skills_for(&set, g_proj, &cfg);
    sk = skills_find(&set, "review");
    CHECK(sk && !strcmp(sk->name, "review"));
    sk = skills_find(&set, "simplify");
    CHECK(sk && sk->state == SKILL_OFF && !skills_menu_visible(sk));
    skills_free(&set);

    /* turned off, by either of the two; what is a command stays for the person */
    for (int env = 0; env < 2; env++) {
        cfg.bundled_skills_off = !env;
        if (env) setenv("CLAUDE_CODE_DISABLE_BUNDLED_SKILLS", "1", 1);
        skills_init(&set);
        skills_for(&set, g_proj, &cfg);
        CHECK(!skills_find(&set, "code-review") && !skills_find(&set, "debug") && skills_find(&set, "verify"));
        sk = skills_find(&set, "security-review");
        CHECK(sk && sk->no_model && skills_menu_visible(sk));
        skills_free(&set);
    }
    unsetenv("CLAUDE_CODE_DISABLE_BUNDLED_SKILLS");
}

static void test_review_words(void) {
    ReviewKept kept = { EFFORT_HIGH, 7 };
    ReviewAsk a;
    review_parse(" low --fix --max-findings 3 main...my-feature ", &kept, &a);
    CHECK(a.level == EFFORT_LOW && a.typed_level && a.fix && !a.comment && a.max == 3 && a.typed_max && !a.bad);
    CHECK(!strcmp(a.target, "main...my-feature"));
    char *text = review_text(&a, a.level, 0);
    CHECK(strstr(text, "main...my-feature") && strstr(text, "At most 3;") && strstr(text, "fix the findings"));
    CHECK(!strstr(text, "Do not edit files"));
    free(text);
    review_free(&a);
    review_parse("--comment 1234", &kept, &a);
    CHECK(a.level == EFFORT_HIGH && !a.typed_level && a.comment && a.max == 7 && !strcmp(a.target, "1234"));
    review_free(&a);
    review_parse("/fix-issue 123", NULL, &a);       /* a target, not a command */
    CHECK(!a.level && !strcmp(a.target, "/fix-issue 123") && !a.bad);
    review_free(&a);
    review_parse("src/auth high", NULL, &a);        /* the level comes first */
    CHECK(!a.level && !strcmp(a.target, "src/auth high"));
    review_free(&a);
    review_parse("ultra develop", &kept, &a);
    CHECK(a.ultra && !a.level && !strcmp(a.target, "develop"));
    review_free(&a);
    review_parse("--max-findings all", &kept, &a);
    CHECK(a.max == -1 && !*a.target);
    text = review_text(&a, EFFORT_MEDIUM, 1);
    CHECK(strstr(text, "Report all of them") && strstr(text, "Leave out nits and pre-existing bugs") && strstr(text, "Do not edit files"));
    free(text);
    review_free(&a);
    static const char *const BAD[] = { "--max-findings", "--max-findings 0", "--max-findings 3x", "--fixx", "high --nosuch src" };
    for (int i = 0; i < 5; i++) {
        review_parse(BAD[i], &kept, &a);
        CHECK(a.bad != NULL);
        review_free(&a);
    }
    CHECK(review_quiet_model("claude-opus-5-5") && review_quiet_model("us.anthropic.claude-fable-5") && review_quiet_model("claude-opus-6"));
    CHECK(!review_quiet_model("claude-opus-5") && !review_quiet_model("claude-opus-4-5-20251101") && !review_quiet_model("gpt-5.1"));
    reset_dirs();
    CHECK(review_kept().level == 0 && review_kept().max == 0);
    kept.max = -1;
    CHECK(review_keep(&kept) == 0 && review_kept().level == EFFORT_HIGH && review_kept().max == -1);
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
    test_fields();
    test_listing();
    test_commands_and_variables();
    test_claude_folders();
    test_other_folders();
    test_overrides();
    test_hooks_field();
    test_bundled();
    test_review_words();

    char cmd[2200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' '%s'", g_home, g_proj);
    CHECK(system(cmd) == 0);

    if (fails) { fprintf(stderr, "test_skills: %d FAILED\n", fails); return 1; }
    printf("test_skills: all passed\n");
    return 0;
}
