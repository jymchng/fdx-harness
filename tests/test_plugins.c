/* fdx - tests/test_plugins.c: what a plugin folder contains, where its
 * manifest may point, and what keeps it or a part of it from loading. */
#include "../src/pluginset.h"
#include "../src/runopts.h"
#include "../src/trust.h"

#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char g_base[64], g_dir[96];

static void fresh(void) {
    static int n;
    snprintf(g_dir, sizeof g_dir, "%s/%d/tools", g_base, ++n);
    CHECK(fs_mkdir_p(g_dir) == 0);
}

static void put(const char *rel, const char *text) {
    char *path = path_join(g_dir, rel);
    char *dir = xstrndup(path, (size_t)(strrchr(path, '/') - path));
    CHECK(fs_mkdir_p(dir) == 0 && fs_write_file(path, text, strlen(text)) == 0);
    free(dir);
    free(path);
}

#define MANIFEST(text) put(".claude-plugin/plugin.json", text)
#define HAS(sb, text) ((sb).len && strstr((sb).s, text) != NULL)

static int ends(const PluginPaths *l, size_t i, const char *suffix) {
    return i < l->n && l->v[i][0] == '/' && str_ends_with(l->v[i], suffix);
}

static const char *server(const Plugin *p, const char *name) {
    const JVal *s = j_obj_get(p->servers, name);
    return s ? j_as_str(j_obj_get(s, "command"), "") : "";
}

static void test_usual_places(void) {
    Plugin p;
    fresh();
    put("skills/review/SKILL.md", "x");
    put("commands/about.md", "x");
    put("agents/a.md", "x");
    put("hooks/hooks.json", "{\"hooks\":{\"Stop\":[]}}");
    put(".mcp.json", "{\"db\":{\"command\":\"one\"}}");       /* without the wrapper */
    put("bin/tool", "x");
    CHECK(plugin_read(&p, g_dir, NULL, NULL) == 0);
    CHECK(!strcmp(p.name, "tools") && p.default_enabled && !p.version);
    CHECK(p.skills.n == 1 && ends(&p.skills, 0, "/tools/skills"));
    CHECK(p.commands.n == 1 && ends(&p.commands, 0, "/tools/commands"));
    CHECK(p.agents.n == 1 && ends(&p.agents, 0, "/tools/agents"));
    CHECK(j_arr_len(p.hooks) == 1 && j_obj_get(j_arr_get(p.hooks, 0), "Stop"));
    CHECK(!strcmp(server(&p, "db"), "one"));
    CHECK(p.bin && str_ends_with(p.bin, "/bin"));
    CHECK(!p.errors.len && !p.warnings.len && !p.unsupported.len);
    plugin_free(&p);

    CHECK(plugin_read(&p, g_dir, "given", NULL) == 0 && !strcmp(p.name, "given"));
    plugin_free(&p);

    fresh();                                                   /* one skill, nothing else */
    put("SKILL.md", "x");
    CHECK(plugin_read(&p, g_dir, NULL, NULL) == 0 && p.skills.n == 1 && ends(&p.skills, 0, "/tools"));
    plugin_free(&p);
    CHECK(plugin_read(&p, "/nonexistent/x", NULL, NULL) == -1 && HAS(p.errors, "no such folder"));
    plugin_free(&p);
}

static void test_manifest(void) {
    Plugin p;
    fresh();
    put("skills/a/SKILL.md", "x");
    put("extra/b/SKILL.md", "x");
    put("commands/old.md", "x");
    put("cmd/status.md", "x");
    put("agents/old.md", "x");
    put("who/reviewer.md", "x");
    put("hooks/hooks.json", "{\"hooks\":{\"Stop\":[]}}");
    put("more.json", "{\"hooks\":{\"PreToolUse\":[]}}");
    put(".mcp.json", "{\"mcpServers\":{\"db\":{\"command\":\"one\"},\"web\":{\"command\":\"w\"}}}");
    put("servers.json", "{\"mcpServers\":{\"db\":{\"command\":\"two\"}}}");
    MANIFEST("{\"name\":\"deploy\",\"displayName\":\"Deploy \\u001b[31mTools\",\"version\":\"1.2\",\"defaultEnabled\":false,"
             "\"skills\":[\"./extra/\"],\"agents\":\"./who/reviewer.md\",\"surprise\":1,"
             "\"commands\":{\"status\":{\"source\":\"./cmd/status.md\"},\"about\":{\"content\":\"Explain.\"}},"
             "\"hooks\":[\"./more.json\",{\"PostToolUse\":[]}],"
             "\"mcpServers\":[\"./servers.json\",{\"api\":{\"command\":\"three\"}},\"./x.mcpb\"],"
             "\"experimental\":{\"monitors\":\"./m.json\"},\"lspServers\":{}}");
    CHECK(plugin_read(&p, g_dir, "entry", NULL) == 0);
    CHECK(!strcmp(p.name, "deploy") && !strcmp(p.version, "1.2") && !p.default_enabled);
    CHECK(p.display && !strchr(p.display, 27));
    CHECK(p.skills.n == 2 && ends(&p.skills, 0, "/skills") && strstr(p.skills.v[1], "/extra"));   /* adds */
    CHECK(p.agents.n == 1 && ends(&p.agents, 0, "/who/reviewer.md"));                             /* replaces */
    CHECK(p.commands.n == 0 && p.inline_commands->n == 2);
    CHECK(str_ends_with(j_as_str(j_obj_get(j_obj_get(p.inline_commands, "status"), "source"), ""), "/tools/cmd/status.md"));
    CHECK(j_arr_len(p.hooks) == 3);
    CHECK(!strcmp(server(&p, "db"), "two") && !strcmp(server(&p, "web"), "w") && !strcmp(server(&p, "api"), "three"));
    CHECK(HAS(p.warnings, "unknown field: surprise") && !p.errors.len);
    CHECK(HAS(p.unsupported, "MCP bundles") && HAS(p.unsupported, "monitors") && HAS(p.unsupported, "lspServers"));
    plugin_free(&p);
}

/* The rest loads; the part that points elsewhere does not. */
static void test_nothing_outside(void) {
    static const char *const BAD[] = {
        "./../secret", "../secret", "./a/../../secret", "/etc", "secret", "./link", "./a\\b", "./absent", "./..",
    };
    Plugin p;
    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        fresh();
        char *up = path_join(g_dir, "../secret"), *link = path_join(g_dir, "link");
        CHECK(fs_mkdir_p(up) == 0 && symlink("../secret", link) == 0);
        put("commands/c.md", "x");
        JVal *m = j_obj(), *list = j_arr();
        j_arr_add(list, j_str(BAD[i]));
        j_obj_set(m, "skills", list);
        char *text = j_dump(m);
        MANIFEST(text);
        CHECK(plugin_read(&p, g_dir, NULL, NULL) == 0);
        if (p.skills.n || !p.errors.len) fprintf(stderr, "  with %s\n", BAD[i]);
        CHECK(p.skills.n == 0 && p.commands.n == 1 && HAS(p.errors, "skills"));
        plugin_free(&p);
        free(text);
        j_free(m);
        free(up);
        free(link);
    }
    /* the usual places as links, and a file behind one */
    fresh();
    put("../out/hooks.json", "{\"hooks\":{\"Stop\":[]}}");
    put("../out/servers.json", "{\"db\":{\"command\":\"x\"}}");
    put("../out/plugin.json", "{\"name\":\"other\"}");
    static const char *const LINKS[] = { "skills", "commands", "agents", "hooks", "bin" };
    for (size_t i = 0; i < 5; i++) {
        char *at = path_join(g_dir, LINKS[i]);
        CHECK(symlink("../out", at) == 0);
        free(at);
    }
    char *at = path_join(g_dir, ".mcp.json");
    CHECK(symlink("../out/servers.json", at) == 0);
    CHECK(plugin_read(&p, g_dir, NULL, NULL) == 0);
    CHECK(!p.skills.n && !p.commands.n && !p.agents.n && !j_arr_len(p.hooks) && !p.servers->n && !p.bin);
    CHECK(!plugin_has(&p, at) && plugin_has(&p, g_dir));
    plugin_free(&p);
    free(at);
    at = path_join(g_dir, ".claude-plugin");                    /* and the manifest itself */
    CHECK(symlink("../out", at) == 0);
    CHECK(plugin_read(&p, g_dir, NULL, NULL) == -1 && HAS(p.errors, "escapes"));
    plugin_free(&p);
    free(at);
}

static void test_does_not_load(void) {
    static const char *const BAD[] = {
        "not json", "[]", "{\"name\":3}", "{\"name\":\"a b\"}", "{\"name\":\"\"}", "{\"name\":\"a:b\"}",
        "{\"name\":\"a/b\"}", "{\"name\":\"..\"}", "{\"name\":\"a\\u202eb\"}", "{\"version\":1}",
        "{\"defaultEnabled\":\"no\"}", "{\"skills\":3}", "{\"agents\":[1]}", "{\"hooks\":true}",
        "{\"mcpServers\":[[]]}", "{\"commands\":{\"a\":{}}}", "{\"commands\":{\"a\":1}}",
        "{\"commands\":{\"a\":{\"source\":\"./a.md\",\"content\":\"b\"}}}",
    };
    Plugin p;
    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        fresh();
        MANIFEST(BAD[i]);
        int rc = plugin_read(&p, g_dir, NULL, NULL);
        if (rc != -1) fprintf(stderr, "  with %s\n", BAD[i]);
        CHECK(rc == -1 && p.errors.len > 0);
        plugin_free(&p);
    }
    fresh();                                /* a broken part does not take the rest along */
    put("commands/c.md", "x");
    put("hooks/hooks.json", "{\"Stop\":[]}");
    put(".mcp.json", "{\"mcpServers\":{\"bad\":1,\"db\":{\"command\":\"one\"}}}");
    CHECK(plugin_read(&p, g_dir, NULL, NULL) == 0 && p.commands.n == 1 && !j_arr_len(p.hooks));
    CHECK(p.servers->n == 1 && !strcmp(server(&p, "db"), "one"));
    CHECK(HAS(p.errors, "hooks/hooks.json") && HAS(p.errors, "bad"));
    plugin_free(&p);
}

/* ---- which plugins there are ---- */

static char g_proj[128];

static const PluginEntry *entry(const PluginSet *s, const char *id, const char *root) {
    for (size_t i = 0; i < s->n; i++)
        if (!strcmp(s->v[i].id, id) && (!root || (s->v[i].p.root && strstr(s->v[i].p.root, root)))) return &s->v[i];
    return NULL;
}

static int loads(const char *id, const char *root) {
    PluginSet s;
    plugins_discover(&s, g_proj);
    const PluginEntry *e = entry(&s, id, root);
    int on = e ? e->on : -1;
    if (e && e->on == (e->why != NULL)) on = -2;          /* on, or a reason */
    plugins_free(&s);
    return on;
}

static void test_which_load(void) {
    fresh();
    char *home = path_join(g_dir, "person");
    snprintf(g_proj, sizeof g_proj, "%s/repo", g_dir);
    CHECK(fs_mkdir_p(home) == 0 && fs_mkdir_p(g_proj) == 0);
    setenv("HOME", home, 1);
    char *trust = path_join(home, "trust.json");
    setenv("FDX_TRUST_FILE", trust, 1);
    put("person/.claude/skills/mine/.claude-plugin/plugin.json", "{\"name\":\"mine\"}");
    put("person/.claude/skills/mine/SKILL.md", "x");
    put("person/.claude/skills/mine/skills/more/SKILL.md", "x");
    put("person/.claude/skills/plain/SKILL.md", "x");                    /* a skill, no plugin */
    put("person/.claude/skills/off/.claude-plugin/plugin.json", "{\"name\":\"off\",\"defaultEnabled\":false}");
    put("repo/.claude/skills/theirs/.claude-plugin/plugin.json", "{\"name\":\"theirs\"}");
    put("repo/.claude/skills/mine/.claude-plugin/plugin.json", "{\"name\":\"mine\"}");
    put("repo/.claude/settings.json", "{\"enabledPlugins\":{\"off@skills-dir\":true,\"mine@inline\":false}}");

    CHECK(loads("mine@skills-dir", "/person/") == 1 && loads("plain@skills-dir", NULL) == -1);
    CHECK(loads("off@skills-dir", NULL) == 0);                          /* the project does not turn it on */
    CHECK(loads("theirs@skills-dir", NULL) == 0);                       /* nobody trusted the folder */
    CHECK(plugins_of_project(g_proj) == 2 && plugins_of_project(home) == 0);
    CHECK(trust_set(g_dir, 1) == 0 && loads("theirs@skills-dir", NULL) == 0);     /* nor does the one above help */
    CHECK(trust_set(g_proj, 1) == 0);
    CHECK(trust_answer(g_proj, TRUST_CLAUDE, 0) == 0);
    CHECK(loads("theirs@skills-dir", NULL) == 0);                       /* a no to .claude/ */
    CHECK(trust_answer(g_proj, TRUST_CLAUDE, 1) == 0);
    CHECK(loads("theirs@skills-dir", NULL) == 1 && loads("off@skills-dir", NULL) == 1);
    CHECK(loads("mine@skills-dir", "/person/") == 1 && loads("mine@skills-dir", "/repo/") == 0);

    put("repo/.claude/settings.local.json", "{\"enabledPlugins\":{\"theirs@skills-dir\":false}}");
    CHECK(loads("theirs@skills-dir", NULL) == 0);

    /* --plugin-dir: a plugin, a folder of them, one folder twice */
    put("dev/mine/.claude-plugin/plugin.json", "{\"name\":\"mine\"}");
    put("many/a/.claude-plugin/plugin.json", "{\"name\":\"a\"}");
    put("many/.b/.claude-plugin/plugin.json", "{\"name\":\"b\"}");
    put("many/c/README.md", "x");
    char *opts = xstrdupf("{\"pluginDirs\":[\"%s/dev/mine\",\"%s/many\",\"%s/dev/mine\"]}", g_dir, g_dir, g_dir);
    CHECK(run_options_set(opts) == 0);
    CHECK(loads("a@inline", NULL) == 1 && loads("b@inline", NULL) == -1 && loads("c@inline", NULL) == -1);
    CHECK(loads("mine@inline", NULL) == 0 && loads("mine@skills-dir", "/person/") == 1);   /* turned off: hides nothing */
    put("repo/.claude/settings.json", "{}");
    CHECK(loads("mine@inline", NULL) == 1 && loads("mine@skills-dir", "/person/") == 0);
    PluginSet s;
    plugins_discover(&s, g_proj);
    size_t twice = 0;
    for (size_t i = 0; i < s.n; i++) twice += !strcmp(s.v[i].id, "mine@inline");
    CHECK(twice == 1);
    const PluginEntry *e = entry(&s, "mine@skills-dir", "/person/");
    CHECK(e && e->p.skills.n == 1 && ends(&e->p.skills, 0, "/mine/skills"));     /* /mine is there already */
    e = entry(&s, "a@inline", NULL);
    CHECK(e && !fs_exists(e->data));
    char *text = plugin_expand(e, "x ${CLAUDE_PLUGIN_ROOT}/y ${CLAUDE_PLUGIN_DATA} $CLAUDE_PLUGIN_ROOT");
    CHECK(strstr(text, "/many/a/y ") && strstr(text, "/plugins/data/a-inline $CLAUDE_PLUGIN_ROOT") && fs_is_dir(e->data));
    free(text);
    plugins_free(&s);
    free(opts);

    opts = xstrdupf("{\"bare\":true,\"pluginDirs\":[\"%s/many\"]}", g_dir);
    CHECK(run_options_set(opts) == 0 && loads("a@inline", NULL) == 1 && loads("mine@skills-dir", NULL) == -1);
    free(opts);
    CHECK(run_options_set("{\"sources\":2}") == 0 && loads("mine@skills-dir", "/person/") == -1);
    CHECK(run_options_set("{\"sources\":1}") == 0 && loads("theirs@skills-dir", NULL) == -1);
    run_options_set(NULL);

    opts = xstrdupf("relative:~/.claude/skills/mine:%s/many", g_dir);
    setenv("CLAUDE_CODE_PLUGIN_DIRS", opts, 1);
    CHECK(loads("a@inline", NULL) == 1 && loads("mine@inline", NULL) == 1 && loads("relative@inline", NULL) == -1);
    unsetenv("CLAUDE_CODE_PLUGIN_DIRS");
    free(opts);
    free(trust);
    free(home);
}

static int rm(const char *path, const struct stat *st, int flag, struct FTW *f) {
    (void)st; (void)flag; (void)f;
    return remove(path);
}

int main(void) {
    snprintf(g_base, sizeof g_base, "/tmp/fdx-test-plugins-XXXXXX");
    if (!mkdtemp(g_base)) return 1;
    test_usual_places();
    test_manifest();
    test_nothing_outside();
    test_does_not_load();
    test_which_load();
    nftw(g_base, rm, 16, FTW_DEPTH | FTW_PHYS);
    if (!fails) printf("PLUGIN TESTS PASSED\n");
    return fails != 0;
}
