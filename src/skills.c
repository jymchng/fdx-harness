/* fdx - skills.c: Agent Skills (SKILL.md) discovery, frontmatter parsing and
 * instruction rendering. See skills.h and docs/ux/skills-reference.md.
 *
 * The frontmatter parser is a deliberately small YAML subset: top-level
 * `name:` / `description:` scalars (plain, quoted, folded `>` or literal `|`
 * blocks with chomping indicators). Every other key - including nested maps
 * such as `metadata:` or `hooks:` - is ignored, so real-world SKILL.md files
 * from Claude Code load without a YAML library. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "skills.h"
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

typedef struct {
    Sb name, desc, arg_hint, arguments;
    int have_name, have_desc, have_arg_hint, have_arguments;
    int user_invocable, have_user_invocable;
    int key;    /* 0 none, 1 name, 2 description, 3 argument-hint, 4 arguments */
    int mode;   /* 0 none, 1 plain, 2 folded (>), 3 literal (|) */
    int chomp;  /* 0 clip, -1 strip, +1 keep */
} Fm;

static Sb *fm_target(Fm *fm) {
    if (fm->key == 1) return &fm->name;
    if (fm->key == 3) return &fm->arg_hint;
    if (fm->key == 4) return &fm->arguments;
    return &fm->desc;
}

static void fm_flush(Fm *fm) {
    if (fm->key == 1 && fm->name.len) fm->have_name = 1;
    if (fm->key == 2 && fm->desc.len) fm->have_desc = 1;
    if (fm->key == 3 && fm->arg_hint.len) fm->have_arg_hint = 1;
    if (fm->key == 4 && fm->arguments.len) fm->have_arguments = 1;
    fm->key = 0;
    fm->mode = 0;
    fm->chomp = 0;
}

static int yaml_bool(const char *s, int def) {
    while (s && *s == ' ') s++;
    if (!s || !*s) return def;
    if (!strncasecmp(s, "true", 4) || !strncasecmp(s, "yes", 3) ||
        !strncasecmp(s, "on", 2) || *s == '1') return 1;
    if (!strncasecmp(s, "false", 5) || !strncasecmp(s, "no", 2) ||
        !strncasecmp(s, "off", 3) || *s == '0') return 0;
    return def;
}

static void fm_line(Fm *fm, const char *line, size_t n) {
    while (n && line[n - 1] == '\r') n--;
    size_t ind = 0;
    while (ind < n && (line[ind] == ' ' || line[ind] == '\t')) ind++;

    if (ind == 0) {
        const char *colon = memchr(line, ':', n);
        if (colon) {
            size_t klen = (size_t)(colon - line);
            while (klen && (line[klen - 1] == ' ' || line[klen - 1] == '\t')) klen--;
            const char *val = colon + 1;
            size_t vlen = n - (size_t)(val - line);
            while (vlen && (val[0] == ' ' || val[0] == '\t')) { val++; vlen--; }

            fm_flush(fm);
            if (klen == 4 && memcmp(line, "name", 4) == 0) {
                fm->key = 1;
                sb_clear(&fm->name);
                fm->have_name = 0;
            } else if (klen == 11 && memcmp(line, "description", 11) == 0) {
                fm->key = 2;
                sb_clear(&fm->desc);
                fm->have_desc = 0;
            } else if (klen == 13 && memcmp(line, "argument-hint", 13) == 0) {
                fm->key = 3;
                sb_clear(&fm->arg_hint);
                fm->have_arg_hint = 0;
            } else if (klen == 9 && memcmp(line, "arguments", 9) == 0) {
                fm->key = 4;
                sb_clear(&fm->arguments);
                fm->have_arguments = 0;
            } else if (klen == 14 && memcmp(line, "user-invocable", 14) == 0) {
                fm->user_invocable = yaml_bool(val, 1);
                fm->have_user_invocable = 1;
            }
            if (!fm->key) return;

            if (vlen && (val[0] == '>' || val[0] == '|')) {
                fm->mode = val[0] == '>' ? 2 : 3;
                for (size_t i = 1; i < vlen; i++) {
                    if (val[i] == '-') fm->chomp = -1;
                    else if (val[i] == '+') fm->chomp = 1;
                }
            } else if (vlen) {
                fm->mode = 1;
                sb_add_scalar(fm_target(fm), val, vlen);
            } else {
                fm->mode = 1;   /* plain multi-line scalar follows */
            }
            return;
        }
    }

    if (!fm->key) return;
    Sb *dst = fm_target(fm);
    if (fm->mode == 3) {                     /* literal block */
        sb_addn(dst, line + ind, n - ind);
        sb_addch(dst, '\n');
    } else if (fm->mode == 2) {              /* folded block */
        if (n == ind) { sb_addch(dst, '\n'); return; }
        if (dst->len) sb_addch(dst, ' ');
        sb_addn(dst, line + ind, n - ind);
    } else if (fm->mode == 1 && n > ind) {   /* plain continuation */
        if (dst->len) sb_addch(dst, ' ');
        sb_addn(dst, line + ind, n - ind);
    }
}

static void fm_parse(const char *start, const char *end, Fm *fm) {
    memset(fm, 0, sizeof *fm);
    sb_init(&fm->name);
    sb_init(&fm->desc);
    sb_init(&fm->arg_hint);
    sb_init(&fm->arguments);
    const char *p = start;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        fm_line(fm, p, (size_t)(le - p));
        p = nl ? nl + 1 : end;
    }
    fm_flush(fm);
}

static void fm_free(Fm *fm) {
    sb_free(&fm->name);
    sb_free(&fm->desc);
    sb_free(&fm->arg_hint);
    sb_free(&fm->arguments);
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
                 : fm.have_name && fm.name.s ? normalize_ws(fm.name.s) : NULL;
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

    char *desc = fm.have_desc && fm.desc.s ? normalize_ws(fm.desc.s) : NULL;
    if (!desc || !*desc) {
        free(desc);
        desc = first_line_desc(b, blen);
    }

    size_t keep = blen > SKILL_MAX_BODY ? SKILL_MAX_BODY : blen;
    if (keep < blen)   /* never split a UTF-8 sequence */
        while (keep > 0 && ((unsigned char)b[keep] & 0xC0) == 0x80) keep--;

    Skill sk;
    memset(&sk, 0, sizeof sk);
    sk.name = name;
    sk.desc = cap_desc(desc);
    sk.arg_hint = fm.have_arg_hint && fm.arg_hint.s ? normalize_ws(fm.arg_hint.s) : NULL;
    sk.body = xstrndup(b, keep);
    sk.body_len = blen;
    sk.truncated = keep < blen;
    sk.path = xstrdup(path);
    sk.dir = xstrdup(dir);
    sk.source = src;
    if (fm.have_arguments && fm.arguments.s) parse_arg_names(&sk, fm.arguments.s);
    sk.user_invocable = fm.have_user_invocable ? fm.user_invocable : 1;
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

/* Legacy single-file commands: every markdown file in <base>. The file name
 * is the command name (frontmatter `name:` is ignored, matching Claude
 * Code); the body is a prompt template with $ARGUMENTS / $N substitution. */
static void discover_commands_dir(SkillSet *s, const char *base, SkillSource src) {
    if (!base || !*base || !fs_is_dir(base)) return;
    size_t n = 0;
    char **ents = fs_list_dir(base, &n);
    for (size_t i = 0; i < n; i++) {
        size_t l = strlen(ents[i]);
        if (l <= 3 || strcmp(ents[i] + l - 3, ".md") != 0) continue;
        char *path = path_join(base, ents[i]);
        if (fs_exists(path) && !fs_is_dir(path)) {
            char stem[SKILL_MAX_NAME + 1];
            size_t k = l - 3;
            if (k > SKILL_MAX_NAME) k = SKILL_MAX_NAME;
            memcpy(stem, ents[i], k);
            stem[k] = 0;
            load_skill(s, base, path, stem, src);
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

size_t skills_discover(SkillSet *s, const char *project_root) {
    if (!s) return 0;
    char *home = fs_home_dir();
    char *userdir = path_join(home, ".config/fdx/skills");
    discover_dir(s, userdir, SKILL_SRC_USER);
    free(userdir);
    char *usercmd = path_join(home, ".config/fdx/commands");
    discover_commands_dir(s, usercmd, SKILL_SRC_USER);
    free(usercmd);
    free(home);
    if (project_root && *project_root) {
        char *pdir = path_join(project_root, ".fdx/skills");
        discover_dir(s, pdir, SKILL_SRC_PROJECT);
        free(pdir);
        char *pcmd = path_join(project_root, ".fdx/commands");
        discover_commands_dir(s, pcmd, SKILL_SRC_PROJECT);
        free(pcmd);
    }
    return s->n;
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
        sb_add(&b, "No skills found (looked in ~/.config/fdx/skills and "
                   "<project>/.fdx/skills).");
        return b.s;
    }
    sb_addf(&b, "Skills (%zu):\n", s->n);
    for (size_t i = 0; i < s->n; i++) {
        const Skill *sk = &s->v[i];
        sb_addf(&b, "  /%s (%s)%s%s\n", sk->name, skills_source_label(sk->source),
                sk->desc && sk->desc[0] ? " - " : "",
                sk->desc && sk->desc[0] ? sk->desc : "");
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

/* Claude Code argument interpolation for skills and command files:
 *   $ARGUMENTS        the full argument string
 *   $ARGUMENTS[N]     the N-th argument, 0-based (quotes group words)
 *   $N                shorthand for $ARGUMENTS[N], one digit
 *   $name             a name declared by the "arguments" frontmatter list
 *   \$                a literal dollar sign
 * An indexed placeholder with no matching argument stays literal; a declared
 * name with no matching argument renders empty (Claude Code behavior). When
 * no placeholder receives the input, it is appended as "ARGUMENTS: <value>"
 * so typed arguments are never silently dropped. */
static char *render_arguments(const char *body, const char *args,
                              char *const *names, size_t nnames) {
    size_t ntok = 0;
    char **tok = split_args(args, &ntok);
    Sb out; sb_init(&out);
    int used = 0;
    const char *p = body ? body : "";
    while (*p) {
        if (*p == '\\' && p[1] == '$') { sb_addch(&out, '$'); p += 2; continue; }
        if (*p == '$') {
            if (strncmp(p, "$ARGUMENTS[", 11) == 0) {
                char *end = NULL;
                long idx = strtol(p + 11, &end, 10);
                if (end && end > p + 11 && *end == ']') {
                    if (idx >= 0 && (size_t)idx < ntok) {
                        sb_add(&out, tok[idx]);
                        used = 1;
                    } else {
                        sb_addn(&out, p, (size_t)(end + 1 - p));
                    }
                    p = end + 1;
                    continue;
                }
            }
            if (strncmp(p, "$ARGUMENTS", 10) == 0) {
                sb_add(&out, args ? args : "");
                used = 1;
                p += 10;
                continue;
            }
            if (p[1] >= '0' && p[1] <= '9') {
                long idx = p[1] - '0';
                if ((size_t)idx < ntok) { sb_add(&out, tok[idx]); used = 1; }
                else sb_addn(&out, p, 2);
                p += 2;
                continue;
            }
            int named = 0;
            for (size_t i = 0; i < nnames; i++) {
                const char *nm = names[i];
                if (!nm || !*nm) continue;
                size_t nl = strlen(nm);
                if (strncmp(p + 1, nm, nl) != 0) continue;
                char after = p[1 + nl];
                if (after && (isalnum((unsigned char)after) || after == '_')) continue;
                /* Declared names are positional: missing ones render empty
                 * (unlike $N, which stays literal). */
                if (i < ntok) sb_add(&out, tok[i]);
                used = 1;
                p += 1 + nl;
                named = 1;
                break;
            }
            if (named) continue;
        }
        sb_addch(&out, *p++);
    }
    if (args && *args && !used)
        sb_addf(&out, "\n\nARGUMENTS: %s", args);
    for (size_t i = 0; i < ntok; i++) free(tok[i]);
    free(tok);
    return out.s;
}

char *skills_render(const Skill *sk, const char *args) {
    Sb b; sb_init(&b);
    if (!sk) {
        sb_add(&b, "Skill: (missing)");
        return b.s;
    }
    sb_addf(&b, "Skill: %s\n\n", sk->name);
    char *body = render_arguments(sk->body ? sk->body : "", args,
                                  sk->arg_names, sk->narg_names);
    sb_add(&b, body);
    free(body);
    if (sk->truncated)
        sb_addf(&b, "\n\n[skill truncated: showing %zu of %zu bytes]",
                strlen(sk->body), sk->body_len);
    sb_add(&b, "");
    return b.s;
}

char *skills_invoke(const char *project_root, const char *name, const char *args,
                    char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    if (!name || !name[0]) {
        if (err && errn) snprintf(err, errn, "a skill name is required");
        return NULL;
    }
    SkillSet set;
    skills_init(&set);
    skills_discover(&set, project_root);
    const Skill *sk = skills_find(&set, name);
    if (!sk) {
        if (err && errn) snprintf(err, errn, "unknown skill '%s'", name);
        skills_free(&set);
        return NULL;
    }
    char *out = skills_render(sk, args);
    skills_free(&set);
    return out;
}
