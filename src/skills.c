/* fdx - skills.c: Agent Skills (SKILL.md) discovery, frontmatter parsing and
 * instruction rendering. See skills.h and docs/ux/skills-reference.md.
 *
 * The frontmatter parser is a deliberately small YAML subset: top-level
 * scalars (plain, quoted, folded `>` or literal `|` blocks) and lists. The
 * lines of nested maps such as `metadata:` or `hooks:` are skipped, so
 * real-world SKILL.md files load without a YAML library. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "skills.h"
#include "agent/effort.h"
#include "runopts.h"
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- small string helpers ---------- */

/* collapse every whitespace run to one space and trim (frontmatter values
 * are single-line menu text / instruction prefixes, never multi-line) */
static char *normalize_ws(const char *s) {
    Sb out; sb_init(&out);
    int pending = 0;
    for (const char *p = s ? s : ""; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (out.len) pending = 1;
            continue;
        }
        if (pending) { sb_addch(&out, ' '); pending = 0; }
        sb_addch(&out, (char)c);
    }
    sb_add(&out, "");
    return out.s;
}

static char *normalize_range(const char *s, size_t n) {
    char *tmp = xstrndup(s, n);
    char *r = normalize_ws(tmp);
    free(tmp);
    return r;
}

/* append one YAML scalar value (plain, "double" or 'single' quoted) */
static void sb_add_scalar(Sb *b, const char *v, size_t n) {
    if (n >= 2 && v[0] == '"') {
        Sb tmp; sb_init(&tmp);
        size_t i = 1;
        int closed = 0;
        while (i < n) {
            char c = v[i];
            if (c == '\\' && i + 1 < n) {
                char e = v[++i];
                if (e == 'n') sb_addch(&tmp, '\n');
                else if (e == 't') sb_addch(&tmp, '\t');
                else sb_addch(&tmp, e);
            } else if (c == '"') {
                closed = 1;
                break;
            } else {
                sb_addch(&tmp, c);
            }
            i++;
        }
        if (closed) {
            sb_add(b, tmp.s ? tmp.s : "");
            sb_free(&tmp);
            return;
        }
        sb_free(&tmp);
    } else if (n >= 2 && v[0] == '\'') {
        Sb tmp; sb_init(&tmp);
        size_t i = 1;
        int closed = 0;
        while (i < n) {
            if (v[i] == '\'') {
                if (i + 1 < n && v[i + 1] == '\'') { sb_addch(&tmp, '\''); i += 2; continue; }
                closed = 1;
                break;
            }
            sb_addch(&tmp, v[i++]);
        }
        if (closed) {
            sb_add(b, tmp.s ? tmp.s : "");
            sb_free(&tmp);
            return;
        }
        sb_free(&tmp);
    }
    /* plain scalar: drop a trailing " # comment" and surrounding blanks */
    size_t m = n;
    for (size_t i = 1; i < m; i++) {
        if (v[i] == '#' && (v[i - 1] == ' ' || v[i - 1] == '\t')) { m = i; break; }
    }
    while (m && (v[m - 1] == ' ' || v[m - 1] == '\t' || v[m - 1] == '\r')) m--;
    while (m && (v[0] == ' ' || v[0] == '\t')) { v++; m--; }
    sb_addn(b, v, m);
}

/* ---------- frontmatter ---------- */

/* The fields fdx reads. LIST: one entry on each line may follow; ITEMS of a
 * list are told apart later, so their lines are kept. */
enum { F_NAME, F_DESC, F_HINT, F_ARGS, F_WHEN, F_USER, F_NO_MODEL, F_ALLOW, F_DENY,
       F_MODEL, F_CONTEXT, F_AGENT, F_BACKGROUND, F_PATHS, F_SHELL,
       F_EFFORT,
       F_KNOWN,                     /* the rest is only looked at to name it */
       F_HOOKS = F_KNOWN, F_INERT, F_N };
static const struct { const char *key; int field, list; } FIELDS[] = {
    { "name", F_NAME, 0 }, { "description", F_DESC, 0 }, { "argument-hint", F_HINT, 0 },
    { "arguments", F_ARGS, 0 }, { "when_to_use", F_WHEN, 0 }, { "user-invocable", F_USER, 0 },
    { "disable-model-invocation", F_NO_MODEL, 0 }, { "allowed-tools", F_ALLOW, 1 },
    { "disallowed-tools", F_DENY, 1 }, { "model", F_MODEL, 0 }, { "context", F_CONTEXT, 0 },
    { "agent", F_AGENT, 0 }, { "background", F_BACKGROUND, 0 }, { "paths", F_PATHS, 1 },
    { "shell", F_SHELL, 0 }, { "effort", F_EFFORT, 0 }, { "hooks", F_HOOKS, 0 },
    /* accepted, and there is nothing to do for them */
    { "license", F_INERT, 0 }, { "compatibility", F_INERT, 0 }, { "metadata", F_INERT, 0 },
};

typedef struct {
    Sb v[F_N];
    int have[F_N];
    Sb unknown; /* keys that are no field, "a, b" */
    int field;  /* the one being read, -1 none */
    int list;
    int mode;   /* 0 none, 1 plain, 2 folded (>), 3 literal (|) */
} Fm;

static int yaml_bool(const char *s, int def) {
    while (s && *s == ' ') s++;
    if (!s || !*s) return def;
    if (!strncasecmp(s, "true", 4) || !strncasecmp(s, "yes", 3) ||
        !strncasecmp(s, "on", 2) || *s == '1') return 1;
    if (!strncasecmp(s, "false", 5) || !strncasecmp(s, "no", 2) ||
        !strncasecmp(s, "off", 3) || *s == '0') return 0;
    return def;
}

static void fm_key(Fm *fm, const char *key, size_t klen) {
    fm->field = -1;
    fm->mode = fm->list = 0;
    for (size_t i = 0; i < sizeof FIELDS / sizeof FIELDS[0]; i++) {
        if (strlen(FIELDS[i].key) != klen || memcmp(FIELDS[i].key, key, klen) != 0) continue;
        fm->field = FIELDS[i].field;
        fm->list = FIELDS[i].list;
        fm->have[fm->field] = 1;
        sb_clear(&fm->v[fm->field]);
        return;
    }
    if (!klen || klen > 64 || fm->unknown.len > 256) return;
    for (size_t i = 0; i < klen; i++)
        if (!isalnum((unsigned char)key[i]) && key[i] != '-' && key[i] != '_') return;
    if (fm->unknown.len) sb_add(&fm->unknown, ", ");
    sb_addn(&fm->unknown, key, klen);
}

static void fm_line(Fm *fm, const char *line, size_t n) {
    while (n && line[n - 1] == '\r') n--;
    size_t ind = 0;
    while (ind < n && (line[ind] == ' ' || line[ind] == '\t')) ind++;

    if (ind == 0 && n && line[0] == '#') return;
    if (ind == 0 && !(n && line[0] == '-')) {
        const char *colon = memchr(line, ':', n);
        if (colon) {
            size_t klen = (size_t)(colon - line);
            while (klen && (line[klen - 1] == ' ' || line[klen - 1] == '\t')) klen--;
            const char *val = colon + 1;
            size_t vlen = n - (size_t)(val - line);
            while (vlen && (val[0] == ' ' || val[0] == '\t')) { val++; vlen--; }

            fm_key(fm, line, klen);
            if (fm->field < 0) return;
            if (vlen && (val[0] == '>' || val[0] == '|')) {
                fm->mode = val[0] == '>' ? 2 : 3;
            } else {
                fm->mode = 1;   /* without a value, lines with it follow */
                if (vlen) sb_add_scalar(&fm->v[fm->field], val, vlen);
            }
            return;
        }
    }

    if (fm->field < 0) return;
    Sb *dst = &fm->v[fm->field];
    if (fm->mode == 3) {                     /* literal block */
        sb_addn(dst, line + ind, n - ind);
        sb_addch(dst, '\n');
    } else if (fm->mode == 2) {              /* folded block */
        if (n == ind) { sb_addch(dst, '\n'); return; }
        if (dst->len) sb_addch(dst, fm->list ? '\n' : ' ');
        sb_addn(dst, line + ind, n - ind);
    } else if (fm->mode == 1 && n > ind) {   /* plain continuation */
        if (dst->len) sb_addch(dst, fm->list ? '\n' : ' ');
        sb_addn(dst, line + ind, n - ind);
    }
}

static void fm_parse(const char *start, const char *end, Fm *fm) {
    fm->field = -1;
    const char *p = start;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        fm_line(fm, p, (size_t)(le - p));
        p = nl ? nl + 1 : end;
    }
}

static void fm_free(Fm *fm) {
    for (int i = 0; i < F_N; i++) sb_free(&fm->v[i]);
    sb_free(&fm->unknown);
}

/* the text of a field, NULL when it is absent or empty */
static const char *fm_get(const Fm *fm, int field) {
    return fm->have[field] && fm->v[field].len ? fm->v[field].s : NULL;
}

/* one value on one line, or NULL */
static char *fm_word(const Fm *fm, int field) {
    char *w = fm_get(fm, field) ? normalize_ws(fm->v[field].s) : NULL;
    if (w && !*w) { free(w); w = NULL; }
    return w;
}

static void list_add(SkillList *l, const char *s, size_t n) {
    while (n && isspace((unsigned char)*s)) { s++; n--; }
    while (n && isspace((unsigned char)s[n - 1])) n--;
    if (n >= 2 && (*s == '"' || *s == '\'') && s[n - 1] == *s) { s++; n -= 2; }
    if (!n) return;
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = xstrndup(s, n);
}

static void list_free(SkillList *l) {
    for (size_t i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}

/* "Read, Bash(git add *)", "Read Bash(git add *)", "[Read, ...]" or lines with
 * "- Read". A separator inside ( ) or { } is part of the entry; `blanks`: a
 * space separates too. */
static void parse_list(SkillList *l, const char *raw, int blanks) {
    for (const char *p = raw ? raw : ""; *p;) {
        size_t n = strcspn(p, "\n");
        const char *s = p, *e = p + n;
        p += n + (p[n] == '\n');
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
        int item = e - s >= 2 && s[0] == '-' && isspace((unsigned char)s[1]);
        if (item) s += 2;
        else if (e - s >= 2 && *s == '[' && e[-1] == ']') { s++; e--; }
        while (s < e && isspace((unsigned char)*s)) s++;
        if (item && e - s >= 2 && (*s == '"' || *s == '\'') && e[-1] == *s) { s++; e--; }
        const char *from = s;
        int depth = 0;
        for (; s < e; s++) {
            if (*s == '(' || *s == '{') depth++;
            else if ((*s == ')' || *s == '}') && depth) depth--;
            else if (!depth && (*s == ',' || (blanks && isspace((unsigned char)*s)))) {
                list_add(l, from, (size_t)(s - from));
                from = s + 1;
            }
        }
        list_add(l, from, (size_t)(e - from));
    }
}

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
        if (e > a) return normalize_range(b + a, e - a);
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
    list_free(&sk->allowed);
    list_free(&sk->disallowed);
    list_free(&sk->paths);
    memset(sk, 0, sizeof *sk);
}

/* insert or replace: Claude Code's precedence is user over project; within
 * one source the first (directory-sorted) skill keeps the name */
static void skills_push(SkillSet *s, Skill sk) {
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->v[i].name, sk.name) != 0) continue;
        if (s->v[i].source <= sk.source) {
            skill_fields_free(&sk);
            return;
        }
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
static char *field_problems(const Fm *fm, const Skill *sk, int command_file) {
    Sb b; sb_init(&b);
    char *effort = fm_word(fm, F_EFFORT);
    if (effort && !sk->effort) sb_addf(&b, ", effort: %.40s", effort);
    free(effort);
    if (fm->have[F_HOOKS]) sb_add(&b, ", hooks");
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

static void load_skill(SkillSet *s, const char *dir, const char *path,
                       const char *fallback_name, SkillSource src) {
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(path, &data, &len) != 0 || !data) { free(data); return; }

    const char *end = data + len;
    const char *p = data;
    /* tolerate a UTF-8 BOM before the opening delimiter */
    if (len >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB &&
        (unsigned char)p[2] == 0xBF) p += 3;

    const char *first_nl = memchr(p, '\n', (size_t)(end - p));
    const char *first_end = first_nl ? first_nl : end;
    size_t first_len = (size_t)(first_end - p);
    if (first_len && p[first_len - 1] == '\r') first_len--;
    int has_fm = first_len == 3 && memcmp(p, "---", 3) == 0;

    Fm fm;
    memset(&fm, 0, sizeof fm);
    const char *body = p;
    if (has_fm) {
        const char *q = first_nl ? first_nl + 1 : end;
        const char *close = NULL;
        while (q < end) {
            const char *nl = memchr(q, '\n', (size_t)(end - q));
            const char *le = nl ? nl : end;
            size_t ln = (size_t)(le - q);
            if (ln && q[ln - 1] == '\r') ln--;
            if (ln == 3 && (memcmp(q, "---", 3) == 0 || memcmp(q, "...", 3) == 0)) {
                close = q;
                break;
            }
            q = nl ? nl + 1 : end;
        }
        if (!close) {           /* unclosed frontmatter: malformed, skip */
            free(data);
            fm_free(&fm);
            return;
        }
        fm_parse(first_nl ? first_nl + 1 : end, close, &fm);
        const char *after = memchr(close, '\n', (size_t)(end - close));
        body = after ? after + 1 : end;
    }

    const char *b = body;
    while (b < end && (*b == '\n' || *b == '\r')) b++;
    size_t blen = (size_t)(end - b);
    while (blen && (b[blen - 1] == '\n' || b[blen - 1] == '\r' ||
                    b[blen - 1] == ' ' || b[blen - 1] == '\t')) blen--;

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
    sk.user_invocable = yaml_bool(fm_get(&fm, F_USER), 1);
    /* a value that is neither yes nor no still says that somebody cared */
    sk.no_model = yaml_bool(fm_get(&fm, F_NO_MODEL), fm_get(&fm, F_NO_MODEL) != NULL);
    parse_list(&sk.allowed, fm_get(&fm, F_ALLOW), 1);
    parse_list(&sk.disallowed, fm_get(&fm, F_DENY), 1);
    if (!command_file) parse_list(&sk.paths, fm_get(&fm, F_PATHS), 0);
    sk.model = fm_word(&fm, F_MODEL);
    if (sk.model && !strcasecmp(sk.model, "inherit")) { free(sk.model); sk.model = NULL; }
    char *effort = fm_word(&fm, F_EFFORT);
    sk.effort = effort_parse(effort);
    free(effort);
    char *ctx = fm_word(&fm, F_CONTEXT);
    sk.fork = ctx && !strcasecmp(ctx, "fork");
    free(ctx);
    sk.agent = sk.fork ? fm_word(&fm, F_AGENT) : NULL;
    sk.background = yaml_bool(fm_get(&fm, F_BACKGROUND), 1);
    sk.problems = field_problems(&fm, &sk, command_file);
    skills_push(s, sk);

    fm_free(&fm);
    free(data);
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

size_t skills_discover(SkillSet *s, const char *project_root) {
    const RunOptions *run = run_options();
    if (!s || run->no_commands || run->bare) return 0;
    char *home = fs_home_dir();
    const char *moved = getenv("CLAUDE_CONFIG_DIR");
    for (size_t i = 0; i < sizeof PLACES / sizeof PLACES[0]; i++) {
        const char *base = PLACES[i].src == SKILL_SRC_USER ? home : project_root, *below = PLACES[i].dir;
        if (!base || !*base) continue;
        if (!(run->sources & (PLACES[i].src == SKILL_SRC_USER ? SETTINGS_USER : SETTINGS_PROJECT)))
            continue;
        if (base == home && moved && *moved && !strncmp(below, ".claude/", 8)) {
            base = moved;
            below += 8;
        }
        char *dir = path_join(base, below);
        size_t before = s->n;
        if (PLACES[i].commands) discover_commands_dir(s, dir, "", PLACES[i].src);
        else discover_dir(s, dir, PLACES[i].src);
        free(dir);
        for (size_t k = before; k < s->n; k++)
            s->v[k].claude = PLACES[i].src == SKILL_SRC_PROJECT && !strncmp(PLACES[i].dir, ".claude/", 8);
    }
    free(home);
    return s->n;
}

int skills_claude_acting(const char *project_root) {
    SkillSet s;
    skills_init(&s);
    skills_discover(&s, project_root);
    int n = 0;
    for (size_t i = 0; i < s.n; i++)
        n += s.v[i].claude && (s.v[i].allowed.n || (s.v[i].body && strstr(s.v[i].body, "!`")));
    skills_free(&s);
    return n;
}

const Skill *skills_find(const SkillSet *s, const char *name) {
    if (!s || !name) return NULL;
    for (size_t i = 0; i < s->n; i++)
        if (strcmp(s->v[i].name, name) == 0) return &s->v[i];
    return NULL;
}

char *skills_list_text(const SkillSet *s) {
    Sb b; sb_init(&b);
    if (!s || s->n == 0) {
        sb_add(&b, "No skills found (looked in ~/.config/fdx/skills, "
                   "~/.claude/skills, <project>/.fdx/skills and <project>/.claude/skills).");
        return b.s;
    }
    sb_addf(&b, "Skills (%zu):\n", s->n);
    for (size_t i = 0; i < s->n; i++) {
        const Skill *sk = &s->v[i];
        sb_addf(&b, "  /%s (%s)%s%s\n", sk->name, skills_source_label(sk->source),
                sk->desc && sk->desc[0] ? " - " : "",
                sk->desc && sk->desc[0] ? sk->desc : "");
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
    return src == SKILL_SRC_PROJECT ? "project" : "user";
}

char *skills_menu_desc(const Skill *sk) {
    if (!sk) return NULL;
    return xstrdupf("%s (%s)", sk->desc ? sk->desc : "", skills_source_label(sk->source));
}

int skills_menu_visible(const Skill *sk) {
    return sk && sk->user_invocable;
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
        { "${CLAUDE_EFFORT}", sk && sk->effort ? effort_name(sk->effort) : vars ? vars->effort : NULL },
    };
    Sb out; sb_init(&out);
    for (const char *p = text ? text : ""; *p;) {
        size_t i = 0, n = sizeof V / sizeof V[0];
        while (i < n && !(V[i].value && !strncmp(p, V[i].name, strlen(V[i].name)))) i++;
        if (i == n) { sb_addch(&out, *p++); continue; }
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
        if (sk->no_model || (offered && !offered(ud, sk))) continue;
        Sb b; sb_init(&b);
        sb_addf(&b, "- %s: ", sk->name);
        add_listing(&b, sk->listing ? sk->listing : "", max_desc);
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
        free(line[i]);
    }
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
