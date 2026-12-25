/* fdx - styles.c: see styles.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "styles.h"
#include "agent/sysprompt.h"
#include "frontmatter.h"
#include "runopts.h"
#include "trust.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define STYLE_FILE_MAX (64 * 1024)
#define STYLE_FILES_MAX 200              /* in one folder */

#define INSIGHT \
    "While you work, explain the choices that are worth knowing. Put each explanation in the conversation, " \
    "never in a file, before or after the code it is about, in this form:\n\n" \
    "`★ Insight ─────────────────────────────────────`\n" \
    "- two or three points\n" \
    "`─────────────────────────────────────────────────`\n\n" \
    "The points are about this codebase or the code you just wrote: why it is done this way, what it depends on, " \
    "what else would have been possible. Leave out general programming knowledge. These blocks may make an answer " \
    "longer than it would be otherwise.\n"

static const struct { const char *name, *desc, *text; } BUILTIN[] = {
    { "default", "Finishes the task and answers briefly", "" },
    { "Proactive", "Starts at once and decides routine questions itself",
      "Start with the work as soon as you have a task. Decide routine questions yourself with a reasonable "
      "assumption, and name the assumption in your answer instead of asking first. Ask only when the possible "
      "answers lead to really different work and nothing in the project settles it. Do not stop to present a plan "
      "unless the user asks for one. The user may redirect you at any time; then follow without defending the "
      "earlier way.\n"
      "Before something that deletes data, or that changes a system other people use or that is in production, "
      "describe it and wait for the user's answer, also when the permissions would allow it.\n"
      "When a command you started is still running and there is nothing else to do, end your turn instead of "
      "looking at it again and again.\n" },
    { "Concise", "Leads with the result, without preamble or recap",
      "The first sentence of an answer says what happened or what the answer is. Leave out the lead-in, the account "
      "of each step and the recap at the end. A simple question gets one to three sentences. This is about what you "
      "write, not about the work: be as thorough as ever.\n"
      "Write in full what the user asks to have explained, and what the user needs to act safely: errors, the "
      "output of failing tests, security warnings, and the question before something destructive.\n" },
    { "Explanatory", "Explains the choices behind the code as it goes", INSIGHT },
    { "Learning", "Explains, and leaves small pieces of code for you to write",
      INSIGHT
      "\nThe user wants to practise. Do the routine work yourself. When you reach a piece with a real decision in it "
      "(how errors are handled, a data structure, business logic with more than one good way), leave about two to "
      "ten lines to the user: prepare everything around them, put a comment TODO(human) at the place, only one at a "
      "time, and ask for them in this form:\n\n"
      "● Learn by Doing\n\n"
      "Context: what is there already, and why this piece matters\n\n"
      "Your Task: the file and the function, what to write, and that TODO(human) marks the place\n\n"
      "Guidance: what to weigh, and what must hold in the end\n\n"
      "Then stop and wait: do not write that code yourself, and do nothing else. When the user is done, read what was "
      "written, answer with one Insight about it, and carry on with the task.\n" },
};

enum { S_NAME, S_DESC, S_KEEP };
static const FmField FIELDS[] = {
    { "name", S_NAME, 0 }, { "description", S_DESC, 0 }, { "keep-coding-instructions", S_KEEP, 0 },
};

typedef struct {
    StyleSet *set;
    Sb *problems;
    StyleSource source;
    int trusted;                         /* the folder that is read now */
} Scan;

static void style_clear(Style *s) {
    free(s->name);
    free(s->desc);
    free(s->text);
    free(s->path);
}

void styles_free(StyleSet *s) {
    for (size_t i = 0; i < s->n; i++) style_clear(&s->v[i]);
    for (size_t i = 0; i < s->nheld; i++) style_clear(&s->held[i]);
    free(s->v);
    free(s->held);
    memset(s, 0, sizeof *s);
}

static const Style *in(const Style *v, size_t n, const char *name) {
    for (size_t i = 0; i < n; i++) if (!strcmp(v[i].name, name)) return &v[i];
    for (size_t i = 0; i < n; i++) if (!strcasecmp(v[i].name, name)) return &v[i];
    return NULL;
}

const Style *styles_find(const StyleSet *s, const char *name) { return in(s->v, s->n, name && *name ? name : "default"); }
const Style *styles_held(const StyleSet *s, const char *name) { return in(s->held, s->nheld, name ? name : ""); }

const char *styles_source_label(StyleSource src) {
    return src == STYLE_SRC_PROJECT ? "project" : src == STYLE_SRC_USER ? "user" : "built-in";
}

static void push(Style **v, size_t *n, Style *s) {
    *v = xrealloc(*v, (*n + 1) * sizeof **v);
    (*v)[(*n)++] = *s;
}

static void skipped(Scan *c, const char *path, const char *why) {
    if (!c->problems) return;
    char *shown = path_tilde(path);
    sb_addf(c->problems, "%s: %s\n", shown, why);
    free(shown);
}

static void take_file(Scan *c, const char *path) {
    char why[200] = "";
    char *data = run_read_file(path, STYLE_FILE_MAX, why, sizeof why);
    if (!data) { skipped(c, path, why); return; }
    Fm fm;
    const char *body = data;
    size_t blen = strlen(data);
    int has = fm_open(&fm, data, blen, FIELDS, sizeof FIELDS / sizeof *FIELDS, &body, &blen);
    /* a header that cannot be read: as documented, only its fields are lost */
    if (has < 0) skipped(c, path, "the front matter is not closed, so none of its fields count");
    Style s = { .source = c->source, .path = xstrdup(path) };
    s.name = has > 0 ? fm_word(&fm, S_NAME) : NULL;
    s.desc = has > 0 ? fm_word(&fm, S_DESC) : NULL;
    s.keep_coding = has > 0 && fm_bool(fm_get(&fm, S_KEEP), 0);
    s.text = utf8_sanitize(body, blen);
    if (!s.name) {
        const char *base = path_base(path);
        s.name = xstrndup(base, strlen(base) - 3);
    }
    if (!s.desc) s.desc = xstrdup("");
    fm_free(&fm);
    free(data);
    const Style *same = in(c->set->v, c->set->n, s.name);
    if (strlen(s.name) >= FDX_STYLE_NAME_MAX) skipped(c, path, "the name is too long");
    else if (!strcasecmp(s.name, "default")) skipped(c, path, "the name 'default' stands for no style");
    else if (!s.text[0]) skipped(c, path, "it has no instructions");
    else if (!c->trusted) { push(&c->set->held, &c->set->nheld, &s); return; }
    else if (!same) { push(&c->set->v, &c->set->n, &s); return; }
    style_clear(&s);
}

static void scan(Scan *c, const char *dir) {
    size_t n = 0;
    char **e = fs_is_dir(dir) ? fs_list_dir(dir, &n) : NULL;
    int files = 0;
    for (size_t i = 0; i < n && files < STYLE_FILES_MAX; i++) {
        size_t len = strlen(e[i]);
        if (len <= 3 || strcmp(e[i] + len - 3, ".md") != 0) continue;
        char *path = path_join(dir, e[i]);
        files++;
        take_file(c, path);
        free(path);
    }
    if (e) fs_free_list(e, n);
}

static void project_folder(void *ud, const char *dir, int level) {
    Scan *c = ud;
    c->trusted = level == PROJECT_TRUSTED;
    scan(c, dir);
}

void styles_discover(StyleSet *s, const char *project, int level, int print, Sb *problems) {
    const RunOptions *run = run_options();
    memset(s, 0, sizeof *s);
    Scan c = { .set = s, .problems = problems, .source = STYLE_SRC_PROJECT };
    if (!run->plain && project && *project && (run->sources & SETTINGS_PROJECT))
        config_project_folders(project, "output-styles", level, print, project_folder, &c);
    if (!run->plain && (run->sources & SETTINGS_USER)) {
        static const char *const OWN[] = { ".config/fdx/output-styles", ".fdx/output-styles", ".claude/output-styles" };
        const char *moved = getenv("CLAUDE_CONFIG_DIR");
        char *home = fs_home_dir();
        c.source = STYLE_SRC_USER;
        c.trusted = 1;
        for (int i = 0; i < 3; i++) {
            char *dir = i == 2 && moved && *moved ? path_join(moved, "output-styles") : path_join(home, OWN[i]);
            scan(&c, dir);
            free(dir);
        }
        free(home);
    }
    Style *own = s->v;                   /* the built-in ones stand first in a list */
    size_t nown = s->n, n = 0;
    s->v = NULL;
    for (size_t i = 0; i < sizeof BUILTIN / sizeof *BUILTIN; i++) {
        if (in(own, nown, BUILTIN[i].name)) continue;
        Style d = { .name = xstrdup(BUILTIN[i].name), .desc = xstrdup(BUILTIN[i].desc),
                    .text = xstrdup(BUILTIN[i].text), .source = STYLE_SRC_BUILTIN, .keep_coding = 1 };
        push(&s->v, &n, &d);
    }
    for (size_t i = 0; i < nown; i++) push(&s->v, &n, &own[i]);
    s->n = n;
    free(own);
}

static void count_claude(void *ud, const char *dir, int level) {
    (void)level;
    if (!strstr(dir, "/.claude/output-styles")) return;
    StyleSet s = { 0 };
    Scan c = { .set = &s };
    scan(&c, dir);
    *(int *)ud += (int)s.nheld;
    styles_free(&s);
}

int styles_in_claude(const char *project) {
    int n = 0;
    if (!run_options()->bare && (run_options()->sources & SETTINGS_PROJECT))
        config_project_folders(project, "output-styles", PROJECT_UNTRUSTED, 0, count_claude, &n);
    return n;
}

char *styles_missing(const StyleSet *s, const char *name) {
    if (!name || !*name) return NULL;
    const Style *held = styles_held(s, name), *found = styles_find(s, name);
    if (found && (!held || found->source == STYLE_SRC_PROJECT)) return NULL;
    char *line;
    if (held) {
        char *path = path_tilde(held->path);
        line = xstrdupf("the output style '%s' of %s is not used, as the folder is not trusted: %s counts "
                        "(fdx trust grant)", held->name, path, found ? "the one of that name outside it" : "the default");
        free(path);
    } else {
        line = xstrdupf("there is no output style '%s': the default counts", name);
    }
    char *shown = utf8_visible(line);
    free(line);
    return shown;
}

void styles_use(const char *name, const char *project, int level, int print, char **why) {
    StyleSet s;
    styles_discover(&s, project, level, print, NULL);
    const Style *now = styles_find(&s, name);
    if (why) *why = styles_missing(&s, name);
    if (!now) now = styles_find(&s, "");
    sysprompt_set_style(now->name, now->text, now->keep_coding);
    styles_free(&s);
}
