/* fdx - skills.c: Agent Skills (SKILL.md) discovery, frontmatter parsing and
 * instruction rendering. See skills.h and docs/ux/skills-reference.md.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "skills.h"
#include "bundled_skills.h"
#include "managed.h"
#include "agent/effort.h"
#include "config.h"
#include "runopts.h"
#include "util.h"
#include "yaml.h"

#include <ctype.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- frontmatter ---------- */

/* The fields fdx reads. LIST: one entry on each line may follow; ITEMS of a
 * list are told apart later, so their lines are kept. */
enum { F_NAME, F_DESC, F_HINT, F_ARGS, F_WHEN, F_USER, F_NO_MODEL, F_ALLOW, F_DENY,
       F_MODEL, F_CONTEXT, F_AGENT, F_BACKGROUND, F_PATHS, F_SHELL,
       F_EFFORT, F_HOOKS,
       F_INERT };
static const FmField FIELDS[] = {
    { "name", F_NAME, 0 }, { "description", F_DESC, 0 }, { "argument-hint", F_HINT, 0 },
    { "arguments", F_ARGS, 0 }, { "when_to_use", F_WHEN, 0 }, { "user-invocable", F_USER, 0 },
    { "disable-model-invocation", F_NO_MODEL, 0 }, { "allowed-tools", F_ALLOW, 1 },
    { "disallowed-tools", F_DENY, 1 }, { "model", F_MODEL, 0 }, { "context", F_CONTEXT, 0 },
    { "agent", F_AGENT, 0 }, { "background", F_BACKGROUND, 0 }, { "paths", F_PATHS, 1 },
    { "shell", F_SHELL, 0 }, { "effort", F_EFFORT, 0 }, { "hooks", F_HOOKS, FM_RAW },
    /* accepted, and there is nothing to do for them */
    { "license", F_INERT, 0 }, { "compatibility", F_INERT, 0 }, { "metadata", F_INERT, 0 },
};

/* ---------- skill loading ---------- */

static int valid_name(const char *n) {
    if (!n || !*n || strlen(n) > SKILL_MAX_NAME) return 0;
    for (const unsigned char *p = (const unsigned char *)n; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return 0;
        if (*p == '/' || *p == '<' || *p == '>' || isspace(*p)) return 0;
    }
    return 1;
}

static char *cap_desc(char *d) {
    if (!d) return xstrdup("");
    size_t n = strlen(d);
    if (n <= SKILL_MAX_DESC) return d;
    size_t k = SKILL_MAX_DESC;
    while (k > 0 && ((unsigned char)d[k] & 0xC0) == 0x80) k--;
    d[k] = 0;
    char *r = xstrdupf("%s…", d);
    free(d);
    return r;
}

static char *first_line(const char *s, size_t n) {
    char *tmp = xstrndup(s, n), *r = fm_one_line(tmp);
    free(tmp);
    return r;
}

static char *first_line_desc(const char *b, size_t n) {
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && b[j] != '\n') j++;
        size_t a = i, e = j;
        while (a < e && (b[a] == ' ' || b[a] == '\t' || b[a] == '\r')) a++;
        while (e > a && (b[e - 1] == ' ' || b[e - 1] == '\t' || b[e - 1] == '\r')) e--;
        while (a < e && b[a] == '#') {
            a++;
            while (a < e && b[a] == ' ') a++;
        }
        if (e > a) return first_line(b + a, e - a);
        i = j + 1;
    }
    return xstrdup("");
}

static void skill_fields_free(Skill *sk) {
    free(sk->name);
    free(sk->desc);
    free(sk->arg_hint);
    for (size_t i = 0; i < sk->narg_names; i++) free(sk->arg_names[i]);
    free(sk->arg_names);
    free(sk->body);
    free(sk->path);
    free(sk->dir);
    free(sk->listing);
    free(sk->model);
    free(sk->agent);
    free(sk->problems);
    free(sk->plugin_root);
    free(sk->plugin_data);
    j_free(sk->hooks);
    free(sk->nested);
    fm_list_free(&sk->allowed);
    fm_list_free(&sk->disallowed);
    fm_list_free(&sk->paths);
    memset(sk, 0, sizeof *sk);
}

/* insert or replace: Claude Code's precedence is user over project; within
 * one source the first (directory-sorted) skill keeps the name */
static void note_hidden(SkillSet *s, const Skill *not_used, const Skill *used) {
    char a[PATH_MAX], b[PATH_MAX];
    if (!not_used->path || !used->path || (realpath(not_used->path, a) && realpath(used->path, b) && !strcmp(a, b))) return;
    char *no = path_tilde(not_used->path), *yes = path_tilde(used->path);
    sb_addf(&s->hidden, "/%s of %s is not used: %s has the same name and goes first\n", used->name, no, yes);
    free(no);
    free(yes);
}

static void skills_push(SkillSet *s, Skill sk) {
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->v[i].name, sk.name) != 0) continue;
        if (s->v[i].source <= sk.source) {
            note_hidden(s, &sk, &s->v[i]);
            skill_fields_free(&sk);
            return;
        }
        note_hidden(s, &s->v[i], &sk);
        skill_fields_free(&s->v[i]);
        s->v[i] = sk;
        return;
    }
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->v = xrealloc(s->v, s->cap * sizeof *s->v);
    }
    s->v[s->n++] = sk;
}

/* "arguments: [first, second]" (or a "- first" block list) -> ordered names.
 * Anything that is not an identifier-shaped token is ignored. */
static void parse_arg_names(Skill *sk, const char *raw) {
    size_t cap = 0;
    const char *p = raw ? raw : "";
    while (*p) {
        while (*p && (isspace((unsigned char)*p) || *p == '[' || *p == ']' ||
                      *p == ',' || *p == '-' || *p == '"' || *p == '\''))
            p++;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p) && *p != ',' && *p != ']' && *p != '[')
            p++;
        size_t len = (size_t)(p - start);
        if (!len) continue;
        if (sk->narg_names == cap) {
            cap = cap ? cap * 2 : 4;
            sk->arg_names = xrealloc(sk->arg_names, cap * sizeof *sk->arg_names);
        }
        sk->arg_names[sk->narg_names++] = xstrndup(start, len);
    }
}

/* Everything in the frontmatter that has no effect here, in words. */
static char *field_problems(const Fm *fm, const Skill *sk, int command_file, const char *hooks_bad) {
    Sb b; sb_init(&b);
    char *effort = fm_word(fm, F_EFFORT);
    if (effort && !sk->effort) sb_addf(&b, ", effort: %.40s", effort);
    free(effort);
    if (hooks_bad) sb_addf(&b, ", hooks (%s)", hooks_bad);
    char *shell = fm_word(fm, F_SHELL);
    if (shell && strcasecmp(shell, "bash")) sb_addf(&b, ", shell: %.40s", shell);
    free(shell);
    char *ctx = fm_word(fm, F_CONTEXT);
    if (ctx && strcasecmp(ctx, "fork")) sb_addf(&b, ", context: %.40s", ctx);
    free(ctx);
    if (command_file && fm->have[F_PATHS]) sb_add(&b, ", paths (in a command file)");
    if (!sk->fork && fm->have[F_AGENT]) sb_add(&b, ", agent (without context: fork)");
    if (fm->unknown.len) sb_addf(&b, ", %s", fm->unknown.s);
    char *out = b.len ? xstrdup(b.s + 2) : NULL;
    sb_free(&b);
    return out;
}

/* the text of a SKILL.md or a command file; takes `data` over */
static void load_text(SkillSet *s, const char *dir, const char *path, char *data, size_t len,
                      const char *fallback_name, SkillSource src) {
    Fm fm;
    const char *b;
    size_t blen;
    if (fm_open(&fm, data, len, FIELDS, sizeof FIELDS / sizeof FIELDS[0], &b, &blen) < 0) {
        free(data);             /* unclosed frontmatter: malformed, skip */
        return;
    }

    const char *base = fallback_name && *fallback_name ? fallback_name
                                                      : path_base(dir);
    /* command files are named by their file name: frontmatter name is
     * ignored there (fallback_name set); SKILL.md keeps frontmatter name. */
    char *name = fallback_name && *fallback_name ? xstrdup(fallback_name)
                 : fm_word(&fm, F_NAME);
    if (!valid_name(name)) {
        free(name);
        name = xstrdup(base);
    }
    if (!valid_name(name)) {
        free(name);
        fm_free(&fm);
        free(data);
        return;
    }

    char *desc = fm_word(&fm, F_DESC);
    if (!desc) desc = first_line_desc(b, blen);
    char *when = fm_word(&fm, F_WHEN);

    size_t keep = blen > SKILL_MAX_BODY ? SKILL_MAX_BODY : blen;
    if (keep < blen)   /* never split a UTF-8 sequence */
        while (keep > 0 && ((unsigned char)b[keep] & 0xC0) == 0x80) keep--;

    Skill sk;
    memset(&sk, 0, sizeof sk);
    sk.name = name;
    sk.listing = when ? xstrdupf("%s%s%s", desc, *desc ? " - " : "", when) : xstrdup(desc);
    free(when);
    sk.desc = cap_desc(desc);
    sk.arg_hint = fm_word(&fm, F_HINT);
    sk.body = xstrndup(b, keep);
    sk.body_len = blen;
    sk.truncated = keep < blen;
    sk.path = xstrdup(path);
    sk.dir = xstrdup(dir);
    sk.source = src;
    parse_arg_names(&sk, fm_get(&fm, F_ARGS));
    int command_file = fallback_name && *fallback_name;
    sk.user_invocable = fm_bool(fm_get(&fm, F_USER), 1);
    /* a value that is neither yes nor no still says that somebody cared */
    sk.no_model = fm_bool(fm_get(&fm, F_NO_MODEL), fm_get(&fm, F_NO_MODEL) != NULL);
    fm_list_parse(&sk.allowed, fm_get(&fm, F_ALLOW), 1);
    fm_list_parse(&sk.disallowed, fm_get(&fm, F_DENY), 1);
    if (!command_file) fm_list_parse(&sk.paths, fm_get(&fm, F_PATHS), 0);
    sk.model = fm_word(&fm, F_MODEL);
    if (sk.model && !strcasecmp(sk.model, "inherit")) { free(sk.model); sk.model = NULL; }
    char *effort = fm_word(&fm, F_EFFORT);
    sk.effort = effort_parse(effort);
    free(effort);
    char *ctx = fm_word(&fm, F_CONTEXT);
    sk.fork = ctx && !strcasecmp(ctx, "fork");
    free(ctx);
    sk.agent = sk.fork ? fm_word(&fm, F_AGENT) : NULL;
    sk.background = fm_bool(fm_get(&fm, F_BACKGROUND), 1);
    char bad[200] = "";
    const char *hooks = fm_get(&fm, F_HOOKS);
    if (hooks) {
        sk.hooks = yaml_read(hooks, strlen(hooks), bad, sizeof bad);
        if (sk.hooks && sk.hooks->t != J_OBJ) {
            if (sk.hooks->t != J_NULL) snprintf(bad, sizeof bad, "no map of events");
            j_free(sk.hooks);
            sk.hooks = NULL;
        }
    }
    sk.problems = field_problems(&fm, &sk, command_file, bad[0] ? bad : NULL);
    skills_push(s, sk);

    fm_free(&fm);
    free(data);
}

static void load_skill(SkillSet *s, const char *dir, const char *path,
                       const char *fallback_name, SkillSource src) {
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(path, &data, &len) != 0 || !data) { free(data); return; }
    load_text(s, dir, path, data, len, fallback_name, src);
}

static void discover_dir(SkillSet *s, const char *base, SkillSource src) {
    if (!base || !*base || !fs_is_dir(base)) return;
    size_t n = 0;
    char **ents = fs_list_dir(base, &n);
    for (size_t i = 0; i < n; i++) {
        size_t l = strlen(ents[i]);
        if (l == 0 || ents[i][l - 1] != '/') continue;   /* skill dirs only */
        char *dir = path_join(base, ents[i]);
        dir[strlen(dir) - 1] = 0;                        /* drop trailing '/' */
        char *file = path_join(dir, "SKILL.md");
        if (fs_exists(file)) load_skill(s, dir, file, NULL, src);
        free(file);
        free(dir);
    }
    fs_free_list(ents, n);
}

/* Single-file commands: every markdown file in <base>. The file name is the
 * command name (frontmatter `name:` is ignored, matching Claude Code), after
 * the folders it is in: frontend/component.md is /frontend:component. The body
 * is a prompt template with $ARGUMENTS / $N substitution. */
static void discover_commands_dir(SkillSet *s, const char *base, const char *prefix, SkillSource src) {
    if (!fs_is_dir(base)) return;
    size_t n = 0;
    char **ents = fs_list_dir(base, &n);
    for (size_t i = 0; i < n; i++) {
        size_t l = strlen(ents[i]);
        char *path = path_join(base, ents[i]);
        int depth = 0;
        for (const char *p = prefix; *p; p++) depth += *p == ':';
        if (l > 1 && ents[i][l - 1] == '/' && ents[i][0] != '.' && depth < 8) {   /* a link may lead back */
            path[strlen(path) - 1] = 0;
            char *inner = xstrdupf("%s%.*s:", prefix, (int)l - 1, ents[i]);
            discover_commands_dir(s, path, inner, src);
            free(inner);
        } else if (l > 3 && !strcmp(ents[i] + l - 3, ".md") && fs_exists(path)) {
            char *name = xstrdupf("%s%.*s", prefix, (int)l - 3, ents[i]);
            if (strlen(name) > SKILL_MAX_NAME) name[SKILL_MAX_NAME] = 0;
            load_skill(s, base, path, name, src);
            free(name);
        }
        free(path);
    }
    fs_free_list(ents, n);
}

/* ---------- public API ---------- */

void skills_init(SkillSet *s) {
    if (s) memset(s, 0, sizeof *s);
}

void skills_free(SkillSet *s) {
    if (!s) return;
    for (size_t i = 0; i < s->n; i++) skill_fields_free(&s->v[i]);
    free(s->v);
    sb_free(&s->hidden);
    memset(s, 0, sizeof *s);
}

/* Where skills are looked for, in this order; a user's folder is below the home
 * folder, a project's below the project. Of two skills with one name the
 * user's counts, and of two of the same scope fdx's own, then a skill before a
 * command. $CLAUDE_CONFIG_DIR stands for ~/.claude when it is set. */
static const struct { SkillSource src; const char *dir; int commands; } PLACES[] = {
    { SKILL_SRC_USER,    ".config/fdx/skills",   0 },
    { SKILL_SRC_USER,    ".config/fdx/commands", 1 },
    { SKILL_SRC_USER,    ".claude/skills",       0 },
    { SKILL_SRC_USER,    ".claude/commands",     1 },
    { SKILL_SRC_PROJECT, ".fdx/skills",          0 },
    { SKILL_SRC_PROJECT, ".fdx/commands",        1 },
    { SKILL_SRC_PROJECT, ".claude/skills",       0 },
    { SKILL_SRC_PROJECT, ".claude/commands",     1 },
};

/* a command that the manifest itself describes */
static void inline_command(SkillSet *s, const Plugin *p, const char *name, const JVal *c) {
    const char *source = j_as_str(j_obj_get(c, "source"), NULL), *text = j_as_str(j_obj_get(c, "content"), "");
    size_t before = s->n;
    if (source) load_skill(s, p->root, source, name, SKILL_SRC_USER);
    else load_text(s, p->root, p->root, xstrdup(text), strlen(text), name, SKILL_SRC_USER);
    if (s->n == before) return;
    Skill *sk = &s->v[before];
    const char *desc = j_as_str(j_obj_get(c, "description"), NULL), *hint = j_as_str(j_obj_get(c, "argumentHint"), NULL);
    const char *model = j_as_str(j_obj_get(c, "model"), NULL);
    if (desc) {
        free(sk->desc);
        free(sk->listing);
        sk->desc = cap_desc(fm_one_line(desc));
        sk->listing = fm_one_line(desc);
    }
    if (hint) { free(sk->arg_hint); sk->arg_hint = fm_one_line(hint); }
    if (model && strcasecmp(model, "inherit")) { free(sk->model); sk->model = xstrdup(model); }
    const JVal *tools = j_obj_get(c, "allowedTools");
    if (!tools || tools->t != J_ARR) return;
    fm_list_free(&sk->allowed);
    for (size_t i = 0; i < tools->n; i++) {
        if (tools->items[i]->t != J_STR) continue;
        sk->allowed.v = xrealloc(sk->allowed.v, (sk->allowed.n + 1) * sizeof *sk->allowed.v);
        sk->allowed.v[sk->allowed.n++] = xstrdup(tools->items[i]->str);
    }
}

void skills_of_plugin(SkillSet *s, const PluginEntry *e) {
    SkillSet own = { 0 };
    const Plugin *p = &e->p;
    for (size_t i = 0; i < p->skills.n; i++) {
        char *file = path_join(p->skills.v[i], "SKILL.md");
        if (fs_exists(file)) load_skill(&own, p->skills.v[i], file, NULL, SKILL_SRC_USER);
        free(file);
        discover_dir(&own, p->skills.v[i], SKILL_SRC_USER);
    }
    for (size_t i = 0; i < p->commands.n; i++) {
        const char *at = p->commands.v[i], *base = path_base(at);
        if (fs_is_dir(at)) { discover_commands_dir(&own, at, "", SKILL_SRC_USER); continue; }
        char *name = xstrndup(base, strlen(base) - 3);         /* .md */
        load_skill(&own, p->root, at, name, SKILL_SRC_USER);
        free(name);
    }
    for (size_t i = 0; i < p->inline_commands->n; i++)
        inline_command(&own, p, p->inline_commands->keys[i], p->inline_commands->items[i]);
    for (size_t i = 0; i < own.n; i++) {
        Skill *sk = &own.v[i];
        char *name = xstrdupf("%s:%s", p->name, sk->name);
        if (!valid_name(name) || !plugin_has(p, sk->path)) {    /* a link that leads out of it */
            free(name);
            skill_fields_free(sk);
            continue;
        }
        free(sk->name);
        sk->name = name;
        sk->plugin_root = xstrdup(p->root);
        sk->plugin_data = xstrdup(e->data);
        skills_push(s, *sk);
    }
    free(own.v);
    sb_free(&own.hidden);
}

/* The places below one folder of a scope, the project or one above or below. */
static void places(SkillSet *s, const char *base, SkillSource src, int from, int to, int above, int level) {
    const char *moved = src == SKILL_SRC_USER ? getenv("CLAUDE_CONFIG_DIR") : NULL;
    for (int i = from; i < to; i++) {
        const char *in = base, *below = PLACES[i].dir;
        int claude = !strncmp(below, ".claude/", 8);
        if (moved && *moved && claude) {
            in = moved;
            below += 8;
        }
        char *dir = path_join(in, below);
        size_t before = s->n;
        if (PLACES[i].commands) discover_commands_dir(s, dir, "", src);
        else discover_dir(s, dir, src);
        free(dir);
        for (size_t k = before; k < s->n; k++) {
            s->v[k].claude = src == SKILL_SRC_PROJECT && claude;
            s->v[k].above = above;
            s->v[k].level = level;
        }
    }
}

enum { P_USER = 0, P_FDX = 4, P_CLAUDE = 6, P_END = 8 };       /* in PLACES */

typedef struct { SkillSet *s; const char *root; int seen; } Walk;

/* .fdx/ and .claude/ of the project, then of each folder above it */
static void walk_folder(void *ud, const char *dir, int level) {
    Walk *w = ud;
    int own = w->seen < 2, claude = w->seen++ & 1;
    char *base = own ? xstrdup(w->root) : xstrndup(dir, strlen(dir) - (claude ? 9 : 6)), main_dir[PATH_MAX];
    places(w->s, base, SKILL_SRC_PROJECT, claude ? P_CLAUDE : P_FDX, claude ? P_END : P_CLAUDE, !own, level);
    /* a linked worktree that has none uses those of the main checkout */
    int linked = wt_main_of(base, main_dir, sizeof main_dir);
    for (int i = claude ? P_CLAUDE : P_FDX, end = i + 2; linked && i < end; i++) {
        char *dir = path_join(base, PLACES[i].dir);
        if (!fs_is_dir(dir)) places(w->s, main_dir, SKILL_SRC_PROJECT, i, i + 1, !own, level);
        free(dir);
    }
    free(base);
}

/* ---- below the project ---- */

static pthread_mutex_t g_nested_mx = PTHREAD_MUTEX_INITIALIZER;
static char *g_nested;                  /* "apps/web\n..." */

int skills_nested_add(const char *rel) {
    if (!rel || !*rel || *rel == '/' || strchr(rel, '\n')) return 0;
    char *line = xstrdupf("%s\n", rel);
    size_t n = strlen(line);
    pthread_mutex_lock(&g_nested_mx);
    const char *at = g_nested;
    while (at && *at && strncmp(at, line, n)) at = strchr(at, '\n') + 1;
    int fresh = !at || !*at;
    if (fresh && g_nested && strlen(g_nested) > 64 * 1024) fresh = 0;
    if (fresh) {
        char *all = xstrdupf("%s%s", g_nested ? g_nested : "", line);
        free(g_nested);
        g_nested = all;
    }
    pthread_mutex_unlock(&g_nested_mx);
    free(line);
    return fresh;
}

char *skills_nested_list(void) {
    pthread_mutex_lock(&g_nested_mx);
    char *all = xstrdup(g_nested ? g_nested : "");
    pthread_mutex_unlock(&g_nested_mx);
    return all;
}

void skills_nested_set(const char *list) {
    pthread_mutex_lock(&g_nested_mx);
    free(g_nested);
    g_nested = NULL;
    pthread_mutex_unlock(&g_nested_mx);
    for (const char *p = list ? list : ""; *p;) {
        size_t n = strcspn(p, "\n");
        char *one = xstrndup(p, n);
        skills_nested_add(one);
        free(one);
        p += n + (p[n] == '\n');
    }
}

static int has_skills(const char *dir) {
    char *a = path_join(dir, ".claude/skills"), *b = path_join(dir, ".fdx/skills");
    int yes = fs_is_dir(a) || fs_is_dir(b);
    free(a);
    free(b);
    return yes;
}

/* path from the project, or NULL when it is not below it; real is filled */
static const char *below_project(const char *project_root, const char *path, char real[PATH_MAX]) {
    char root[PATH_MAX];
    char *full = path[0] == '/' ? xstrdup(path) : path_join(project_root, path);
    int ok = realpath(project_root, root) && realpath(full, real);
    free(full);
    size_t n = ok ? strlen(root) : 0;
    return ok && n > 1 && !strncmp(real, root, n) && real[n] == '/' ? real + n + 1 : NULL;
}

int skills_nested_dir(const char *project_root, const char *dir) {
    char real[PATH_MAX];
    const char *rel = below_project(project_root, dir, real);
    if (!rel || !has_skills(real)) return 0;
    skills_nested_add(rel);
    return 1;
}

int skills_nested_note(const char *project_root, const char *file) {
    char real[PATH_MAX];
    if (!project_root || !file || run_options()->plain) return 0;
    char *rel = (char *)below_project(project_root, file, real);
    int n = 0;
    for (char *s = rel ? strchr(rel, '/') : NULL; s; s = strchr(s + 1, '/')) {
        *s = 0;
        const char *base = strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel;
        int inside = !strcmp(base, ".claude") || !strcmp(base, ".fdx") || !strcmp(base, ".git");
        if (!inside && has_skills(real)) n += skills_nested_add(rel);
        *s = '/';
        if (inside) break;
    }
    return n;
}

/* The skills of one folder below. A name that is taken gets the folder in front. */
static void nested_folder(SkillSet *s, const char *project_root, const char *rel) {
    SkillSet own = { 0 };
    char *dir = path_join(project_root, rel);
    places(&own, dir, SKILL_SRC_PROJECT, P_FDX, P_FDX + 1, 0, 0);
    places(&own, dir, SKILL_SRC_PROJECT, P_CLAUDE, P_CLAUDE + 1, 0, 0);
    free(dir);
    for (size_t i = 0; i < own.n; i++) {
        Skill *sk = &own.v[i];
        if (skills_find(s, sk->name)) {
            char *name = xstrdupf("%s:%s", rel, sk->name);
            free(sk->name);
            sk->name = name;
        }
        int typed = strlen(sk->name) <= SKILL_MAX_NAME && !strpbrk(sk->name, " \t<>") && !skills_find(s, sk->name);
        if (!typed) { skill_fields_free(sk); continue; }
        sk->nested = xstrdup(rel);
        char *desc = xstrdupf("%s%s(for %s/)", sk->desc, *sk->desc ? " " : "", rel),
             *listing = xstrdupf("(for files in %s/) %s", rel, sk->listing);
        free(sk->desc);
        free(sk->listing);
        sk->desc = desc;
        sk->listing = listing;
        skills_push(s, *sk);
    }
    free(own.v);
}

static size_t discover(SkillSet *s, const char *project_root) {
    const RunOptions *run = run_options();
    if (!s || run->no_commands) return 0;
    PluginSet plugins;
    plugins_discover(&plugins, project_root);
    for (size_t i = 0; i < plugins.n; i++) if (plugins.v[i].on) skills_of_plugin(s, &plugins.v[i]);
    plugins_free(&plugins);
    if (run->bare || managed_locks(managed_settings(0), "skills")) return s->n;
    char *home = fs_home_dir();
    if (home && *home && (run->sources & SETTINGS_USER)) places(s, home, SKILL_SRC_USER, P_USER, P_FDX, 0, 0);
    free(home);
    if (!project_root || !*project_root || !(run->sources & SETTINGS_PROJECT)) return s->n;
    Walk w = { s, project_root, 0 };
    config_project_folders(project_root, "", PROJECT_TRUSTED, 1, walk_folder, &w);
    if (!w.seen) places(s, project_root, SKILL_SRC_PROJECT, P_FDX, P_END, 0, 0);     /* the home folder itself */
    char *below = skills_nested_list();
    for (char *p = below, *e; (e = strchr(p, '\n')); p = e + 1) {
        *e = 0;
        nested_folder(s, project_root, p);
    }
    free(below);
    return s->n;
}

/* ---- skillOverrides ---- */

static const char *const STATES[SKILL_STATES] = { "on", "name-only", "user-invocable-only", "off" };
const char *skill_state_name(SkillState st) { return STATES[st < SKILL_STATES ? st : 0]; }

int skills_can_override(const Skill *sk) { return !sk->plugin_root; }

void skills_override(SkillSet *s, const char *states) {
    for (size_t i = 0; i < s->n; i++) {
        Skill *sk = &s->v[i];
        int st = skills_can_override(sk) ? config_skill_state(states, sk->name) : 0;
        sk->state = st > 0 ? (SkillState)st : SKILL_ON;
    }
}

static void add_bundled(SkillSet *s, int off) {
    const char *env = getenv("CLAUDE_CODE_DISABLE_BUNDLED_SKILLS");
    off |= env && !strcmp(env, "1");
    for (const BundledSkill *b = BUNDLED_SKILLS; b->name; b++) {
        int own = 0;
        for (size_t i = 0; i < s->n; i++) own |= !strcmp(s->v[i].name, b->name);
        if (own || (off && !b->command)) continue;
        size_t before = s->n;
        load_text(s, "", "", xstrdup(b->file), strlen(b->file), b->name, SKILL_SRC_BUNDLED);
        if (s->n == before) continue;
        s->v[before].alias = b->alias;
        if (off) s->v[before].no_model = 1;     /* a command: it can still be typed */
    }
}

size_t skills_own(const SkillSet *s) {
    size_t n = 0;
    while (n < s->n && s->v[n].source != SKILL_SRC_BUNDLED) n++;
    return n;
}

size_t skills_for(SkillSet *s, const char *project_root, const Config *cfg) {
    const RunOptions *run = run_options();
    skills_discover(s, project_root);
    if (!run->no_commands && !run->bare) add_bundled(s, cfg && cfg->bundled_skills_off);
    if (cfg) skills_override(s, cfg->skill_states);
    return s->n;
}

size_t skills_discover(SkillSet *s, const char *project_root) {
    return run_options()->safe ? 0 : discover(s, project_root);
}

/* also in safe mode: the question about a project names what a yes covers */
static int acting(const char *project_root, int all) {
    SkillSet s;
    skills_init(&s);
    discover(&s, project_root);
    int n = 0;
    for (size_t i = 0; i < s.n; i++)
        n += (all ? s.v[i].source == SKILL_SRC_PROJECT : s.v[i].claude) && (s.v[i].allowed.n || s.v[i].hooks || (s.v[i].body && strstr(s.v[i].body, "!`")));
    skills_free(&s);
    return n;
}

int skills_claude_acting(const char *project_root) { return acting(project_root, 0); }
int skills_project_acting(const char *project_root) { return acting(project_root, 1); }

const Skill *skills_find(const SkillSet *s, const char *name) {
    if (!s || !name) return NULL;
    for (size_t i = 0; i < s->n; i++)
        if (strcmp(s->v[i].name, name) == 0) return &s->v[i];
    for (size_t i = 0; i < s->n; i++)
        if (s->v[i].alias && !strcmp(s->v[i].alias, name)) return &s->v[i];
    const char *colon = strrchr(name, ':');         /* FOLDER:NAME always finds the one from there */
    for (size_t i = 0; colon && i < s->n; i++) {
        const Skill *sk = &s->v[i];
        if (sk->nested && strlen(sk->nested) == (size_t)(colon - name) &&
            !strncmp(sk->nested, name, (size_t)(colon - name)) && !strcmp(sk->name, colon + 1)) return sk;
    }
    return NULL;
}

char *skills_list_text(const SkillSet *s) {
    Sb b; sb_init(&b);
    size_t own = s ? skills_own(s) : 0;
    if (!own) {
        sb_add(&b, "No skills found (looked in ~/.config/fdx/skills, "
                   "~/.claude/skills, <project>/.fdx/skills and <project>/.claude/skills).");
        return b.s;
    }
    sb_addf(&b, "Skills (%zu):\n", own);
    for (size_t i = 0; i < own; i++) {
        const Skill *sk = &s->v[i];
        sb_addf(&b, "  /%s (%s)%s%s\n", sk->name, skills_source_label(sk->source),
                sk->desc && sk->desc[0] ? " - " : "",
                sk->desc && sk->desc[0] ? sk->desc : "");
        if (sk->state) sb_addf(&b, "      %s (skillOverrides)\n", skill_state_name(sk->state));
        if (sk->no_model) sb_add(&b, "      only you can run it\n");
        if (!sk->user_invocable) sb_add(&b, "      only the model can run it\n");
        if (sk->paths.n) {
            sb_add(&b, "      offered to the model for");
            for (size_t k = 0; k < sk->paths.n; k++)
                sb_addf(&b, "%s %s", k ? "," : "", sk->paths.v[k]);
            sb_addch(&b, '\n');
        }
        if (sk->problems) sb_addf(&b, "      not supported, without effect: %s\n", sk->problems);
    }
    return b.s;
}

const char *skills_source_label(SkillSource src) {
    return src == SKILL_SRC_BUNDLED ? "bundled" : src == SKILL_SRC_PROJECT ? "project" : "user";
}

char *skills_menu_desc(const Skill *sk) {
    if (!sk) return NULL;
    return xstrdupf("%s (%s)", sk->desc ? sk->desc : "", skills_source_label(sk->source));
}

int skills_menu_visible(const Skill *sk) {
    return sk && sk->user_invocable && sk->state != SKILL_OFF;
}

/* ---------- argument substitution ---------- */

/* shell-style split: whitespace separates, single/double quotes group,
 * backslash escapes the next character. Caller frees every token. */
static char **split_args(const char *args, size_t *out_n) {
    size_t n = 0, cap = 8;
    char **v = xmalloc(cap * sizeof *v);
    const char *p = args ? args : "";
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n') p++;
        if (!*p) break;
        Sb t; sb_init(&t);
        while (*p && *p != ' ' && *p != '\t' && *p != '\n') {
            if (*p == '"' || *p == '\'') {
                char q = *p++;
                while (*p && *p != q) {
                    if (q == '"' && *p == '\\' && p[1]) p++;
                    sb_addch(&t, *p++);
                }
                if (*p == q) p++;
            } else if (*p == '\\' && p[1]) {
                p++;
                sb_addch(&t, *p++);
            } else {
                sb_addch(&t, *p++);
            }
        }
        if (n == cap) { cap *= 2; v = xrealloc(v, cap * sizeof *v); }
        sb_add(&t, "");
        v[n++] = t.s;
    }
    *out_n = n;
    return v;
}

typedef struct {
    const char *args;
    char **tok; size_t ntok;
    char *const *names; size_t nnames;
    int used;                   /* a placeholder took an argument */
} Args;

/* Length of the argument placeholder that starts at p[0] == '$', 0 when it is
 * none. *index is its position, -1 for all arguments; *named: it was declared. */
static size_t placeholder(const Args *a, const char *p, long *index, int *named) {
    *named = 0;
    if (!strncmp(p, "$ARGUMENTS", 10)) {
        *index = -1;
        size_t d = p[10] == '[' ? strspn(p + 11, "0123456789") : 0;
        if (!d || d > 6 || p[11 + d] != ']') return 10;
        *index = atol(p + 11);
        return 12 + d;
    }
    if (isdigit((unsigned char)p[1])) { *index = p[1] - '0'; return 2; }
    for (size_t i = 0; i < a->nnames; i++) {
        size_t nl = strlen(a->names[i]);
        if (!nl || strncmp(p + 1, a->names[i], nl)) continue;
        if (isalnum((unsigned char)p[1 + nl]) || p[1 + nl] == '_') continue;
        *index = (long)i;
        *named = 1;
        return 1 + nl;
    }
    return 0;
}

/* Claude Code argument interpolation for skills and command files:
 *   $ARGUMENTS        the full argument string
 *   $ARGUMENTS[N]     the N-th argument, 0-based (quotes group words)
 *   $N                shorthand for $ARGUMENTS[N], one digit
 *   $name             a name declared by the "arguments" frontmatter list
 *   \$1               a literal $1; other backslashes stay
 * An indexed placeholder with no matching argument stays literal; a declared
 * name with no matching argument renders empty. What an argument brings in is
 * not looked at again. */
static void add_with_args(Sb *out, Args *a, const char *p, size_t n) {
    char *text = xstrndup(p, n);
    for (p = text; *p;) {
        long at;
        int named;
        size_t len;
        if (p[0] == '\\' && p[1] == '\\') { sb_add(out, "\\\\"); p += 2; continue; }
        if (p[0] == '\\' && p[1] == '$' && (len = placeholder(a, p + 1, &at, &named))) {
            sb_addn(out, p + 1, len);
            p += 1 + len;
            continue;
        }
        if (*p != '$' || !(len = placeholder(a, p, &at, &named))) { sb_addch(out, *p++); continue; }
        if (at < 0) sb_add(out, a->args);
        else if ((size_t)at < a->ntok) sb_add(out, a->tok[at]);
        else if (!named) sb_addn(out, p, len);
        if (named || at < 0 || (size_t)at < a->ntok) a->used = 1;
        p += len;
    }
    free(text);
}

char *skills_expand_vars(const Skill *sk, const SkillVars *vars, const char *text) {
    const struct { const char *name, *value; } V[] = {
        { "${CLAUDE_SKILL_DIR}", sk ? sk->dir : NULL },
        { "${CLAUDE_PROJECT_DIR}", vars ? vars->project_dir : NULL },
        { "${CLAUDE_SESSION_ID}", vars ? vars->session_id : NULL },
        { "${CLAUDE_PLUGIN_ROOT}", sk ? sk->plugin_root : NULL },
        { "${CLAUDE_PLUGIN_DATA}", sk ? sk->plugin_data : NULL },
        { "${CLAUDE_EFFORT}", sk && sk->effort ? effort_name(sk->effort) : vars ? vars->effort : NULL },
    };
    Sb out; sb_init(&out);
    for (const char *p = text ? text : ""; *p;) {
        size_t i = 0, n = sizeof V / sizeof V[0];
        while (i < n && !(V[i].value && !strncmp(p, V[i].name, strlen(V[i].name)))) i++;
        if (i == n) { sb_addch(&out, *p++); continue; }
        if (sk && V[i].value == sk->plugin_data) fs_mkdir_p(sk->plugin_data);
        sb_add(&out, V[i].value);
        p += strlen(V[i].name);
    }
    sb_add(&out, "");
    return out.s;
}

/* The next command of a body from p on: !`command` at the start of a line or
 * behind a blank, or a block that ```! opens. Sets where the placeholder and
 * the command begin and end; 0 when there is none. */
static int next_command(const char *body, const char *p, const char **from, const char **cmd,
                        const char **cmd_end, const char **to) {
    for (; *p; p++) {
        int bol = p == body || p[-1] == '\n';
        if (bol) {
            const char *f = p + strspn(p, " \t");
            size_t rest = !strncmp(f, "```!", 4) ? strspn(f + 4, " \t\r") : 0;
            if (!strncmp(f, "```!", 4) && f[4 + rest] == '\n') {
                *cmd = f + 5 + rest;
                for (const char *l = *cmd; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
                    const char *t = l + strspn(l, " \t");
                    if (strncmp(t, "```", 3)) continue;
                    *from = p;
                    *cmd_end = l;
                    *to = t + 3;
                    return 1;
                }
            }
        }
        if (p[0] != '!' || p[1] != '`' || !(bol || isspace((unsigned char)p[-1]))) continue;
        const char *e = p + 2 + strcspn(p + 2, "`\n");
        if (*e != '`' || e == p + 2) continue;
        *from = p;
        *cmd = p + 2;
        *cmd_end = e;
        *to = e + 1;
        return 1;
    }
    return 0;
}

int skills_has_commands(const Skill *sk) {
    const char *a, *b, *c, *d;
    return sk && sk->body && next_command(sk->body, sk->body, &a, &b, &c, &d);
}

char *skills_render_run(const Skill *sk, const char *args, const SkillVars *vars,
                        SkillCommand run, void *ud, char **err) {
    if (err) *err = NULL;
    if (!sk) return xstrdup("Skill: (missing)");
    const char *body = sk->body ? sk->body : "";
    Args a = { .args = args ? args : "", .names = sk->arg_names, .nnames = sk->narg_names };
    a.tok = split_args(a.args, &a.ntok);
    Sb b; sb_init(&b);
    sb_addf(&b, "Skill: %s\n\n", sk->name);
    /* The commands are found in the file as it is written: neither an argument
     * nor the output of a command can bring in another. All are checked before
     * the first one runs. */
    int ok = 1;
    for (int pass = run ? 0 : 1; pass < 2 && ok; pass++) {
        const char *p = body, *from, *cmd, *cmd_end, *to;
        while (ok && run && next_command(body, p, &from, &cmd, &cmd_end, &to)) {
            Sb line; sb_init(&line);
            add_with_args(&line, &a, cmd, (size_t)(cmd_end - cmd));
            char *full = skills_expand_vars(sk, vars, line.s);
            sb_free(&line);
            char *out = run(ud, full, pass, err);
            free(full);
            if (pass) {
                Sb t; sb_init(&t);
                add_with_args(&t, &a, p, (size_t)(from - p));
                char *text = skills_expand_vars(sk, vars, t.s);
                sb_free(&t);
                sb_add(&b, text);
                free(text);
                sb_add(&b, out ? out : "");
            }
            ok = out != NULL;
            free(out);
            p = to;
        }
        if (!ok || !pass) continue;
        Sb t; sb_init(&t);
        add_with_args(&t, &a, p, strlen(p));
        char *text = skills_expand_vars(sk, vars, t.s);
        sb_free(&t);
        sb_add(&b, text);
        free(text);
    }
    for (size_t i = 0; i < a.ntok; i++) free(a.tok[i]);
    free(a.tok);
    if (!ok) { sb_free(&b); return NULL; }
    if (*a.args && !a.used) sb_addf(&b, "\n\nARGUMENTS: %s", a.args);
    if (sk->truncated)
        sb_addf(&b, "\n\n[skill truncated: showing %zu of %zu bytes]", strlen(body), sk->body_len);
    return b.s;
}

char *skills_render(const Skill *sk, const char *args) {
    return skills_render_run(sk, args, NULL, NULL, NULL, NULL);
}

/* ---------- what the model is told ---------- */

/* s as one entry of the list: at most max characters, no tags */
static void add_listing(Sb *b, const char *s, size_t max) {
    size_t n = 0;
    for (const char *p = s; *p; p++) {
        if (((unsigned char)*p & 0xC0) != 0x80 && n++ == max) { sb_add(b, "…"); return; }
        if (*p == '<') sb_add(b, "&lt;");
        else if (*p == '>') sb_add(b, "&gt;");
        else sb_addch(b, *p);
    }
}

static size_t characters(const char *s) {
    size_t n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}

char *skills_listing(const SkillSet *s, int (*offered)(void *ud, const Skill *sk), void *ud,
                     size_t max_desc, size_t budget) {
    size_t n = s ? s->n : 0, total = 0, kept = 0;
    char **line = xcalloc(n + 1, sizeof *line);
    for (size_t i = 0; i < n; i++) {
        const Skill *sk = &s->v[i];
        if (sk->no_model || sk->state >= SKILL_USER_ONLY || (offered && !offered(ud, sk))) continue;
        Sb b; sb_init(&b);
        sb_addf(&b, sk->state == SKILL_NAME_ONLY ? "- %s" : "- %s: ", sk->name);
        if (sk->state != SKILL_NAME_ONLY) add_listing(&b, sk->listing ? sk->listing : "", max_desc);
        line[i] = b.s;
        total += characters(b.s) + 1;
        kept++;
    }
    /* every name stays; over the limit the last descriptions go first */
    for (size_t i = n; i > 0 && total > budget; i--) {
        if (!line[i - 1]) continue;
        total -= characters(line[i - 1]);
        snprintf(line[i - 1], strlen(line[i - 1]) + 1, "- %s", s->v[i - 1].name);
        total += characters(line[i - 1]);
    }
    Sb out; sb_init(&out);
    for (size_t i = 0; i < n; i++) {
        if (line[i]) sb_addf(&out, "%s\n", line[i]);
    }
    /* two of one name: which is for which files */
    for (size_t i = 0; i < n; i++) {
        const Skill *sk = &s->v[i];
        const char *plain = sk->nested ? strrchr(sk->name, ':') : NULL;
        if (line[i] && plain)
            sb_addf(&out, "For files in %s/ use the skill %s, not %s.\n", sk->nested, sk->name, plain + 1);
    }
    for (size_t i = 0; i < n; i++) free(line[i]);
    free(line);
    if (!kept) { sb_free(&out); return NULL; }
    return out.s;
}

/* a path against one pattern: * and ? stay inside a folder, ** does not,
 * {a,b} is either */
static int path_glob(const char *g, const char *p) {
    for (; *g; g++, p++) {
        if (g[0] == '*' && g[1] == '*') {
            g += 2;
            if (*g == '/') {                      /* "**" + "/" is also no folder */
                if (path_glob(g + 1, p)) return 1;
                for (; *p; p++) if (*p == '/' && path_glob(g + 1, p + 1)) return 1;
                return 0;
            }
            for (;; p++) { if (path_glob(g, p)) return 1; if (!*p) return 0; }
        }
        if (*g == '*') {
            for (;; p++) { if (path_glob(g + 1, p)) return 1; if (!*p || *p == '/') return 0; }
        }
        const char *close = *g == '{' ? strchr(g, '}') : NULL;
        if (close) {
            for (const char *o = g + 1; o <= close; o++) {
                size_t n = strcspn(o, ",}");
                char *one = xstrdupf("%.*s%s", (int)n, o, close + 1);
                int hit = path_glob(one, p);
                free(one);
                if (hit) return 1;
                o += n;
            }
            return 0;
        }
        if (!*p || (*g == '?' ? *p == '/' : *g != *p)) return 0;
    }
    return !*p;
}

int skills_path_matches(const Skill *sk, const char *path) {
    if (!sk || !path) return 0;
    while (!strncmp(path, "./", 2)) path += 2;
    for (size_t i = 0; i < sk->paths.n; i++) {
        const char *g = sk->paths.v[i];
        if (!strncmp(g, "./", 2)) g += 2;
        /* bounded: a pattern with many stars takes very long */
        int stars = 0;
        for (const char *q = g; *q; q++) stars += *q == '*' && q[1] != '*';
        if (stars <= 6 && strlen(g) < 512 && path_glob(g, path)) return 1;
    }
    return 0;
}
