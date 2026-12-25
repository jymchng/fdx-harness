/* fdx - tests/test_agents.c: files that define an agent, their order, what an
 * untrusted project may say, --agents, and the tools of an agent. */
#include "../src/agents.h"
#include "../src/config.h"
#include "../src/permissions.h"
#include "../src/runopts.h"
#include "../src/trust.h"
#include "../src/ux.h"

#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char g_base[64], g_home[128], g_proj[128];

/* another person and another project for each test */
static void fresh(void) {
    static int n;
    snprintf(g_home, sizeof g_home, "%s/%d/person", g_base, ++n);
    snprintf(g_proj, sizeof g_proj, "%s/%d/repo", g_base, n);
    CHECK(fs_mkdir_p(g_home) == 0 && fs_mkdir_p(g_proj) == 0);
    setenv("HOME", g_home, 1);
    char trust[160];
    snprintf(trust, sizeof trust, "%s/trust.json", g_home);
    setenv("FDX_TRUST_FILE", trust, 1);
}

static void put(const char *base, const char *rel, const char *text) {
    char *path = path_join(base, rel);
    char *dir = xstrndup(path, (size_t)(strrchr(path, '/') - path));
    CHECK(fs_mkdir_p(dir) == 0 && fs_write_file(path, text, strlen(text)) == 0);
    free(dir);
    free(path);
}

/* a file with only what it needs; `body` tells them apart */
static void agent(const char *base, const char *rel, const char *name, const char *body) {
    char text[400];
    snprintf(text, sizeof text, "---\nname: %s\ndescription: d\n---\n%s\n", name, body);
    put(base, rel, text);
}

static const char *body_of(AgentSet *s, const char *name) {
    const AgentDef *d = agents_find(s, name);
    return d ? d->prompt : "(none)";
}

static void test_fields(void) {
    fresh();
    put(g_proj, ".claude/agents/reviewer.md",
        "---\nname: code-reviewer\ndescription: Reviews code.\ntools: Read, Grep, Bash(git *)\n"
        "disallowedTools:\n  - Write\n  - mcp__github\nmodel: haiku\npermissionMode: plan\nmaxTurns: 7\n"
        "skills:\n  - style\n  - tests\nmcpServers:\n  - docs\n  - play:\n      command: npx\nbackground: true\n"
        "isolation: worktree\ncolor: Purple\ninitialPrompt: Start here\nomitClaudeMd: true\neffort: high\nhooks:\n  Stop:\n    - hooks:\n        - {type: command, command: x}\n"
        "memory: project\n---\n\nYou review code.\n");
    AgentSet s;
    agents_discover(&s, g_proj, PROJECT_TRUSTED, 0, NULL);
    const AgentDef *d = agents_find(&s, "code-reviewer");
    CHECK(d != NULL);
    if (!d) return;
    CHECK(!strcmp(d->desc, "Reviews code.") && strstr(d->prompt, "You review code."));
    CHECK(d->has_tools && d->tools.n == 3 && !strcmp(d->tools.v[2], "Bash(git *)"));
    CHECK(d->denied.n == 2 && !strcmp(d->denied.v[1], "mcp__github"));
    CHECK(!strcmp(d->model, "haiku") && d->mode == UX_MODE_PLAN && d->max_turns == 7);
    CHECK(d->skills.n == 2 && !strcmp(d->skills.v[1], "tests"));
    CHECK(d->mcp.n == 1 && !strcmp(d->mcp.v[0], "docs"));
    CHECK(d->background && d->worktree && d->no_memory);
    CHECK(!strcmp(d->color, "purple") && !strcmp(d->initial, "Start here"));
    CHECK(d->source == AGENT_SRC_PROJECT && strstr(d->path, "reviewer.md"));
    /* what has no effect is named, and nothing else is */
    CHECK(d->effort == 3 && !strstr(d->problems, "effort") && !strstr(d->problems, "hooks") && d->hooks && d->hooks->n == 1 && strstr(d->problems, "memory") && strstr(d->problems, "play"));
    CHECK(!strstr(d->problems, "color") && !strstr(d->problems, "docs"));
    /* and the way into the state of a session and back */
    AgentDef *c = agentdef_copy(d);
    JVal *a = agentdef_json(d), *b = agentdef_json(c);
    char *x = j_dump(a), *y = j_dump(b);
    CHECK(!strcmp(x, y));
    free(x); free(y);
    j_free(a); j_free(b);
    agentdef_free(c);
    agents_free(&s);
}

static void test_skipped_files(void) {
    fresh();
    put(g_proj, ".claude/agents/README.md", "# How we write agents\n");
    put(g_proj, ".claude/agents/late.md", "\n---\nname: late\ndescription: d\n---\nx\n");
    put(g_proj, ".claude/agents/nodesc.md", "---\nname: nodesc\n---\nx\n");
    put(g_proj, ".claude/agents/open.md", "---\nname: open\ndescription: d\nx\n");
    agent(g_proj, ".claude/agents/dash.md", "-dash", "x");
    agent(g_proj, ".claude/agents/colon.md", "a:b", "x");
    put(g_proj, ".claude/agents/other.txt", "---\nname: other\ndescription: d\n---\nx\n");
    agent(g_proj, ".claude/agents/deep/er/good.md", "good", "GOOD");
    agent(g_proj, ".claude/agents/zz.md", "good", "SECOND");
    Sb bad;
    sb_init(&bad);
    AgentSet s;
    agents_discover(&s, g_proj, PROJECT_TRUSTED, 0, &bad);
    CHECK(s.n == 4 && strstr(body_of(&s, "good"), "GOOD"));       /* and the three built-in ones */
    CHECK(bad.s && strstr(bad.s, "nodesc.md: it has no description"));
    CHECK(bad.s && strstr(bad.s, "open.md: the front matter is not closed"));
    CHECK(bad.s && strstr(bad.s, "dash.md: agent names must not start with '-'"));
    CHECK(bad.s && strstr(bad.s, "colon.md: agent names must not contain ':'"));
    CHECK(bad.s && strstr(bad.s, "zz.md: the name 'good' is taken by good.md"));
    CHECK(bad.s && !strstr(bad.s, "README"));
    sb_free(&bad);
    agents_free(&s);
}

static void test_order(void) {
    fresh();
    char sub[160];
    snprintf(sub, sizeof sub, "%s/pkg", g_proj);
    CHECK(fs_mkdir_p(sub) == 0);
    put(g_proj, ".git/HEAD", "ref: refs/heads/main\n");
    char above[128];
    snprintf(above, sizeof above, "%.*s", (int)(strrchr(g_proj, '/') - g_proj), g_proj);
    agent(above, ".claude/agents/out.md", "outside", "OUTSIDE");
    agent(g_home, ".claude/agents/a.md", "one", "USER-CLAUDE");
    agent(g_home, ".fdx/agents/a.md", "one", "USER-FDX");
    agent(g_home, ".claude/agents/b.md", "mine", "MINE");
    agent(g_home, ".claude/agents/e.md", "Explore", "OWN-EXPLORE");
    CHECK(trust_set(g_proj, 1) == 0 && trust_set(sub, 1) == 0);
    AgentSet s;
    agents_discover(&s, sub, PROJECT_TRUSTED, 0, NULL);
    CHECK(strstr(body_of(&s, "one"), "USER-FDX") && strstr(body_of(&s, "mine"), "MINE"));
    CHECK(strstr(body_of(&s, "Explore"), "OWN-EXPLORE"));
    CHECK(agents_find(&s, "Plan") && agents_find(&s, "general-purpose") && !agents_find(&s, "outside"));
    agents_free(&s);
    agent(g_proj, ".claude/agents/a.md", "one", "ROOT");
    agents_discover(&s, sub, PROJECT_TRUSTED, 0, NULL);
    CHECK(strstr(body_of(&s, "one"), "ROOT"));
    agents_free(&s);
    agent(sub, ".claude/agents/a.md", "one", "NEAR-CLAUDE");
    agent(sub, ".fdx/agents/a.md", "one", "NEAR-FDX");
    agents_discover(&s, sub, PROJECT_TRUSTED, 0, NULL);
    CHECK(strstr(body_of(&s, "one"), "NEAR-FDX"));
    agents_free(&s);
    CHECK(run_options_set("{\"agents\":{\"one\":{\"description\":\"d\",\"prompt\":\"FLAG\"}}}") == 0);
    agents_discover(&s, sub, PROJECT_TRUSTED, 0, NULL);
    CHECK(strstr(body_of(&s, "one"), "FLAG") && strstr(body_of(&s, "ONE"), "FLAG"));
    agents_free(&s);
    run_options_set(NULL);
}

/* Nothing of a project that nobody trusted loosens the rules. */
static void test_untrusted(void) {
    fresh();
    put(g_proj, ".claude/agents/a.md", "---\nname: a\ndescription: d\npermissionMode: bypassPermissions\n---\nx\n");
    put(g_proj, ".claude/agents/b.md", "---\nname: b\ndescription: d\npermissionMode: acceptEdits\n---\nx\n");
    put(g_proj, ".claude/agents/c.md", "---\nname: c\ndescription: d\npermissionMode: plan\n---\nx\n");
    agent(g_proj, ".claude/agents/e.md", "explore", "NOT-YOURS");
    agent(g_proj, ".claude/agents/r.md", "reviewer", "NOT-YOURS");
    Sb bad;
    sb_init(&bad);
    AgentSet s;
    agents_discover(&s, g_proj, PROJECT_UNTRUSTED, 0, &bad);
    CHECK(agents_find(&s, "a")->mode == -1 && strstr(agents_find(&s, "a")->problems, "needs your trust"));
    CHECK(agents_find(&s, "b")->mode == -1 && agents_find(&s, "c")->mode == UX_MODE_PLAN);
    CHECK(agents_find(&s, "explore")->source == AGENT_SRC_BUILTIN && !agents_find(&s, "reviewer"));
    CHECK(bad.s && strstr(bad.s, "e.md") && strstr(bad.s, "r.md"));
    sb_free(&bad);
    agents_free(&s);
    /* trust from before .claude/ was asked about, or a no to it */
    agents_discover(&s, g_proj, PROJECT_TRUSTED, 0, NULL);
    CHECK(agents_find(&s, "b")->mode == -1 && agents_claude_acting(g_proj) == 4);
    agents_free(&s);
    CHECK(trust_set(g_proj, 1) == 0 && trust_answer(g_proj, TRUST_CLAUDE, 0) == 0);
    agents_discover(&s, g_proj, PROJECT_TRUSTED, 0, NULL);
    CHECK(agents_find(&s, "b")->mode == -1);
    agents_free(&s);
    CHECK(trust_answer(g_proj, TRUST_CLAUDE, 1) == 0);
    agents_discover(&s, g_proj, PROJECT_TRUSTED, 0, NULL);
    CHECK(agents_find(&s, "b")->mode == UX_MODE_ACCEPT_EDITS && agents_find(&s, "reviewer"));
    agents_free(&s);
    /* trust in a folder below says nothing of the root of the repository */
    char sub[160];
    snprintf(sub, sizeof sub, "%s/pkg", g_proj);
    put(g_proj, ".git/HEAD", "x");
    CHECK(fs_mkdir_p(sub) == 0);
    agents_discover(&s, sub, PROJECT_TRUSTED, 0, NULL);
    CHECK(agents_find(&s, "b") && agents_find(&s, "b")->mode == UX_MODE_ACCEPT_EDITS);
    agents_free(&s);
    CHECK(trust_set(g_proj, 0) == 0);
    agents_discover(&s, sub, PROJECT_TRUSTED, 0, NULL);
    CHECK(agents_find(&s, "b") && agents_find(&s, "b")->mode == -1);
    agents_free(&s);
}

/* While nobody trusts the project, its files take no name of the person's own
 * agents, of a built-in one or of a role, neither in `fdx -p` nor in the TUI. */
static void test_taken_names(void) {
    static const int LEVELS[] = { PROJECT_UNTRUSTED, PROJECT_PRINT, PROJECT_TRUSTED };  /* the last: .claude/ not agreed to */
    fresh();
    put(g_home, ".claude/agents/r.md", "---\nname: reviewer\ndescription: d\ntools: Read\npermissionMode: plan\n---\nMINE\n");
    agent(g_home, ".fdx/agents/h.md", "helper", "MINE");
    agent(g_proj, ".claude/agents/r.md", "reviewer", "THEIRS");
    agent(g_proj, ".claude/agents/h.md", "Helper", "THEIRS");
    agent(g_proj, ".claude/agents/e.md", "Explore", "THEIRS");
    agent(g_proj, ".claude/agents/c.md", "coder", "THEIRS");
    agent(g_proj, ".claude/agents/f.md", "flagged", "THEIRS");
    agent(g_proj, ".claude/agents/n.md", "newone", "THEIRS");
    CHECK(run_options_set("{\"agents\":{\"flagged\":{\"description\":\"d\",\"prompt\":\"MINE\"}}}") == 0);
    for (size_t i = 0; i < 3; i++) {
        Sb bad;
        sb_init(&bad);
        AgentSet s;
        agents_discover(&s, g_proj, LEVELS[i], 0, &bad);
        const AgentDef *r = agents_find(&s, "reviewer");
        CHECK(r && r->source == AGENT_SRC_USER && r->mode == UX_MODE_PLAN && !agentdef_offers(r, "Write"));
        CHECK(strstr(body_of(&s, "Helper"), "MINE") && strstr(body_of(&s, "flagged"), "MINE"));
        CHECK(agents_find(&s, "Explore")->source == AGENT_SRC_BUILTIN && !agents_find(&s, "coder"));
        CHECK(strstr(body_of(&s, "newone"), "THEIRS"));
        CHECK(bad.s && strstr(bad.s, "/r.md: it has the name of an agent of yours") && strstr(bad.s, "/c.md: it has the name of a built-in"));
        char *said = agents_passed_over(&s, "reviewer"), *none = agents_passed_over(&s, "newone");
        CHECK(said && strstr(said, "/r.md: the folder is not trusted") && strstr(said, "your own 'reviewer'") && !none);
        free(said);
        sb_free(&bad);
        agents_free(&s);
    }
    CHECK(agents_claude_acting(g_proj) == 4);       /* reviewer, Helper, Explore, coder */
    /* `fdx -p`: the project's come first, unless the person said no */
    CHECK(agents_replacing(g_proj, PROJECT_PRINT) == 4 && agents_replacing(g_proj, PROJECT_UNTRUSTED) == 0);
    for (int no = 0; no < 2; no++) {
        AgentSet p;
        if (no) CHECK(trust_set(g_proj, 0) == 0);
        CHECK(project_trust_level(g_proj, 1) == (no ? PROJECT_UNTRUSTED : PROJECT_PRINT));
        agents_discover(&p, g_proj, project_trust_level(g_proj, 1), 1, NULL);
        CHECK(strstr(body_of(&p, "reviewer"), no ? "MINE" : "THEIRS") && (p.npassed == 0) == !no);
        agents_free(&p);
    }
    CHECK(trust_set(g_proj, 1) == 0);
    AgentSet s;
    agents_discover(&s, g_proj, PROJECT_TRUSTED, 0, NULL);
    CHECK(strstr(body_of(&s, "reviewer"), "THEIRS") && strstr(body_of(&s, "Explore"), "THEIRS") && !s.npassed);
    CHECK(strstr(body_of(&s, "flagged"), "MINE"));
    agents_free(&s);
    run_options_set(NULL);
}

static AgentDef *from(const char *json) {
    JVal *o = j_parse(json, strlen(json));
    AgentDef *d = agentdef_from_json(o);
    j_free(o);
    return d;
}

static void test_tools(void) {
    AgentDef *d = from("{\"name\":\"x\",\"tools\":\"Read, Bash(git *), Task, mcp__docs__*\"}");
    CHECK(agentdef_offers(d, "Read") && agentdef_offers(d, "Bash") && agentdef_offers(d, "BashOutput"));
    CHECK(agentdef_offers(d, "Agent") && agentdef_offers(d, "TaskOutput") && agentdef_offers(d, "mcp__docs__find"));
    CHECK(!agentdef_offers(d, "Write") && !agentdef_offers(d, "mcp__other__find"));
    agentdef_free(d);
    d = from("{\"name\":\"x\",\"disallowedTools\":[\"Bash(rm *)\",\"mcp__docs\"]}");
    CHECK(agentdef_offers(d, "Read") && !agentdef_offers(d, "Bash") && !agentdef_offers(d, "KillShell"));
    CHECK(!agentdef_offers(d, "mcp__docs__find") && agentdef_offers(d, "mcp__docs2__find"));
    agentdef_free(d);
    d = from("{\"name\":\"x\",\"tools\":\"Read, Edit\",\"disallowedTools\":\"Edit\"}");
    CHECK(agentdef_offers(d, "Read") && !agentdef_offers(d, "Edit"));
    agentdef_free(d);
    d = from("{\"name\":\"x\",\"tools\":[]}");
    CHECK(!agentdef_offers(d, "Read"));
    agentdef_free(d);
    FmList kinds;
    d = from("{\"name\":\"x\",\"tools\":[\"Agent(worker, scout)\",\"Read\"]}");
    CHECK(agentdef_kinds(d, &kinds) && kinds.n == 2 && !strcmp(kinds.v[1], "scout"));
    fm_list_free(&kinds);
    agentdef_free(d);
    d = from("{\"name\":\"x\",\"tools\":[\"Agent(worker)\",\"Agent\"]}");
    CHECK(!agentdef_kinds(d, &kinds) && kinds.n == 0);
    agentdef_free(d);
    fresh();
    AgentSet s;
    agents_discover(&s, g_proj, PROJECT_TRUSTED, 0, NULL);
    CHECK(!agentdef_offers(agents_find(&s, "Explore"), "Write") && !agentdef_offers(agents_find(&s, "Plan"), "Edit"));
    CHECK(agentdef_offers(agents_find(&s, "general-purpose"), "Write"));
    agents_free(&s);
}

static int wrong(const char *json, const char *said) {
    Sb b;
    sb_init(&b);
    JVal *o = j_parse(json, strlen(json));
    int n = agents_check_json(o, &b, NULL), ok = n > 0 && b.s && strstr(b.s, said);
    if (!ok) fprintf(stderr, "%s -> %d %s\n", json, n, b.s ? b.s : "");
    j_free(o);
    sb_free(&b);
    return ok;
}

static void test_flag(void) {
    CHECK(wrong("[]", "expected an object"));
    CHECK(wrong("{\"a\":{\"prompt\":\"p\"}}", "a.description: required"));
    CHECK(wrong("{\"a\":{\"description\":\"d\",\"prompt\":\"p\",\"maxTurns\":0}}", "a.maxTurns"));
    CHECK(wrong("{\"a\":{\"description\":\"d\",\"prompt\":\"p\",\"tools\":[1]}}", "a.tools"));
    CHECK(wrong("{\"a\":{\"description\":\"d\",\"prompt\":\"p\",\"permissionMode\":\"x\"}}", "a.permissionMode"));
    CHECK(wrong("{\"a\":{\"description\":\"d\",\"prompt\":\"p\",\"effort\":\"huge\"}}", "a.effort"));
    CHECK(wrong("{\"-a\":{\"description\":\"d\",\"prompt\":\"p\"}}", "-a: agent names must not start with '-'"));
    const char *ok = "{\"a\":{\"description\":\"d\",\"prompt\":\"p\",\"color\":\"red\",\"effort\":\"high\",\"memory\":\"user\"}}";
    JVal *o = j_parse(ok, strlen(ok));
    Sb bad, warn;
    sb_init(&bad);
    sb_init(&warn);
    CHECK(agents_check_json(o, &bad, &warn) == 0 && warn.s && !strcmp(warn.s, "a: memory\n"));
    sb_free(&bad);
    sb_free(&warn);
    j_free(o);
}

static void test_mentions(void) {
    FmList v;
    agents_mentioned("ask @agent-code-reviewer, then @\"my helper (agent)\" and @agent-code-reviewer. mail@agent-x @src/a.c", &v);
    CHECK(v.n == 2 && !strcmp(v.v[0], "code-reviewer") && !strcmp(v.v[1], "my helper"));
    fm_list_free(&v);
    agents_mentioned("@agent- @\"file name.c\" @\" (agent)\" @", &v);
    CHECK(v.n == 0);
    fm_list_free(&v);
}

/* A rule for an agent of one's own is understood; one for none is not. */
static void test_rules(void) {
    fresh();
    agent(g_home, ".claude/agents/a.md", "deployer", "x");
    Config *c = xcalloc(1, sizeof *c);
    config_perm_add(&c->perm_deny, "Agent(deployer)", PERM_SRC_USER);
    Sb b;
    sb_init(&b);
    CHECK(perm_rules_report(c, &b) == 1);
    agents_announce(g_proj, PROJECT_UNTRUSTED, 0);
    sb_clear(&b);
    CHECK(perm_rules_report(c, &b) == 0);
    CHECK(perm_evaluate_call(c, g_proj, "spawn_agent", "", "{\"subagent_type\":\"deployer\"}") == PERM_DENY);
    CHECK(perm_evaluate_call(c, g_proj, "spawn_agent", "", "{\"subagent_type\":\"other\"}") != PERM_DENY);
    sb_free(&b);
    free(c);
}

static int gone(const char *p, const struct stat *st, int kind, struct FTW *at) {
    (void)st; (void)kind; (void)at;
    return remove(p);
}

int main(void) {
    snprintf(g_base, sizeof g_base, "/tmp/fdx-agents-XXXXXX");
    if (!mkdtemp(g_base)) return 1;
    unsetenv("CLAUDE_CONFIG_DIR");
    test_fields();
    test_skipped_files();
    test_order();
    test_untrusted();
    test_taken_names();
    test_tools();
    test_flag();
    test_mentions();
    test_rules();
    nftw(g_base, gone, 16, FTW_DEPTH | FTW_PHYS);
    if (!fails) printf("test_agents: ok\n");
    return fails != 0;
}
