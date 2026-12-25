/* fdx - headless_cmd.c: see headless_cmd.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "headless_cmd.h"
#include "agent/effort.h"
#include "agents.h"
#include "cmdtext.h"
#include "runopts.h"
#include "session/manager.h"
#include "skills.h"
#include "trust.h"
#include "util.h"
#include "ux.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define WIDTH 100                /* of /context: nobody says how wide the reader is */

/* The commands of fdx that work here. The others need the screen. */
static const char *const HERE[] = {
    "code-review", "compact", "config", "context", "cost", "effort", "goal", "init", "mcp", "model", "output-style",
    "rename", "security-review", "usage", NULL
};

/* A command of fdx has this name, so no skill runs by it. As documented, two of
 * them are free here. */
static int name_taken(const char *name) {
    char slash[SKILL_MAX_NAME + 8];
    snprintf(slash, sizeof slash, "/%s", name);
    return strcmp(name, "help") && strcmp(name, "feedback") && ux_command_find(slash) != NULL;
}

static char *model_switch(const HeadlessCmd *c, const char *arg, int *bad) {
    if (!*arg) { *bad = 1; return xstrdup("Usage: /model <name>"); }
    char prov[FDX_PROVIDER_ID_MAX], refused[512] = "";
    const char *model;
    Config *next = xmalloc(sizeof *next);
    *next = *c->cfg;
    cmdtext_model_split(next, arg, prov, sizeof prov, &model);
    cmdtext_model_config(next, prov, model);
    char *text;
    if (tui_set_model(c->t, next, "command", model, refused, sizeof refused) == 0) {
        *c->cfg = *next;
        snprintf(c->t->model, sizeof c->t->model, "%s", next->default_model);
        text = xstrdupf("Model set to %s/%s · this session only", next->provider, next->default_model);
    } else {
        *bad = 1;
        text = *refused ? xstrdupf("A PreModelSwitch hook blocked the switch to %s: %s", next->default_model, refused)
                        : xstrdupf("The model was not changed to %s.", next->default_model);
    }
    free(next);
    return text;
}

static char *effort_command(const HeadlessCmd *c, const char *arg, int *bad) {
    int level = effort_parse(arg);
    if (!strcmp(arg, "status")) return cmdtext_effort_status(c->t, bad);
    if (level || !strcmp(arg, "auto")) return cmdtext_effort(c->t, level, NULL, bad);
    *bad = 1;
    return cmdtext_effort_usage(arg);
}

static char *style_command(const HeadlessCmd *c, const char *arg, int *bad) {
    StyleSet s;
    styles_discover(&s, c->project, project_trust_level(c->project, 1), 1, NULL);
    char *text;
    if (*arg) text = cmdtext_style(c->t, c->project, &s, arg, c->style, FDX_STYLE_NAME_MAX, bad);
    else {
        char now[FDX_STYLE_NAME_MAX];
        if (tui_style(c->t, NULL, now, sizeof now) != 0 || !*now) snprintf(now, sizeof now, "%s", c->style);
        text = cmdtext_styles(&s, now);
    }
    styles_free(&s);
    return text;
}

static char *config_keys(void) {
    Sb b; sb_init(&b);
    sb_add(&b, "Usage: /config key=value [key=value ...]\nKeys:");
    for (int i = 0; i < config_setting_count(); i++) sb_addf(&b, "%s %s", i ? "," : "", config_setting_key(i));
    sb_add(&b, ", theme, output_style, model");
    return b.s;
}

static int theme_known(const Config *c, const char *name) {
    for (size_t i = 0; i < ux_theme_count(); i++)
        if (!strcasecmp(ux_theme_name(i), name)) return 1;
    for (int i = 0; i < c->ncustom_themes; i++)
        if (!strcasecmp(c->custom_themes[i].name, name)) return 1;
    return 0;
}

/* One key=value. What it changes for a person is saved as in the window. */
static char *config_one(const HeadlessCmd *c, const char *key, const char *val, int *bad) {
    if (!strcmp(key, "model")) return model_switch(c, val, bad);
    if (!strcmp(key, "output_style") || !strcmp(key, "outputStyle")) {
        if (*val) return style_command(c, val, bad);
        *bad = 1;
        return xstrdup("output_style needs a name; /output-style lists them.");
    }
    char *home = fs_home_dir(), *path = xstrdupf("%s/.config/fdx/settings.json", home), *text = NULL, err[192] = "";
    free(home);
    int setting = config_setting_find(key), rc = -1;
    if (!strcmp(key, "theme")) {
        if (!theme_known(c->cfg, val)) snprintf(err, sizeof err, "There is no theme '%.64s'.", val);
        else rc = config_theme_save(path, val);
    } else if (setting < 0) {
        char *keys = config_keys();
        text = xstrdupf("There is no setting '%.64s'.\n%s", key, keys);
        free(keys);
    } else if (config_setting_validate(setting, val, err, sizeof err) == 0) {
        config_setting_set(c->cfg, setting, val);
        rc = config_setting_save(c->cfg, setting, path);
    }
    *bad = rc != 0;
    if (!text) text = rc == 0 ? xstrdupf("%s = %s · saved in %s", key, val, path)
                    : *err ? xstrdup(err) : xstrdupf("%s could not be saved in %s", key, path);
    free(path);
    return text;
}

/* key=value, several of them with spaces between; a word without a = goes on
 * with the value before it. */
static char *config_command(const HeadlessCmd *c, const char *arg, int *bad) {
    if (!strcmp(arg, "--help")) return config_keys();
    Sb said; sb_init(&said);
    const char *p = arg;
    while (*p && !*bad) {
        size_t key = strcspn(p, "= \t\r\n"), end = key;
        if (p[key] != '=' || !key) break;
        for (;;) {
            end += strcspn(p + end, " \t\r\n");
            size_t next = end + strspn(p + end, " \t\r\n"), word = next + strcspn(p + next, "= \t\r\n");
            if (!p[next] || p[word] == '=') {
                char *k = xstrndup(p, key), *v = xstrndup(p + key + 1, end - key - 1);
                char *one = config_one(c, k, v, bad);
                sb_addf(&said, "%s%s", said.len ? "\n" : "", one);
                free(k); free(v); free(one);
                p += next;
                break;
            }
            end = word;
        }
    }
    if (*bad || (!*p && said.len)) return said.s;
    sb_free(&said);
    *bad = 1;
    return config_keys();
}

static char *rename_command(const HeadlessCmd *c, const char *arg, int *bad) {
    char *name = cmdtext_name(arg), *text;
    *bad = 1;
    if (!name) return xstrdup(*arg ? CMDTEXT_NAME_EMPTY : CMDTEXT_NAME_USAGE);
    if (tui_rename(c->t, "", name) != 0 ||
        (!run_options()->no_save && smgr_rename_persisted(c->project, c->session_id, name) != 0))
        text = xstrdup("Could not rename the session.");
    else {
        *bad = 0;
        text = xstrdupf("Session renamed to: %s", name);
    }
    free(name);
    return text;
}

static char *compact_command(const HeadlessCmd *c, const char *arg, long *before, int *bad) {
    char err[256] = "";
    JVal *st = tui_compact(c->t, arg, err, sizeof err);
    const char *why = j_as_str(j_obj_get(st, "error"), "");
    char *text;
    if (j_as_bool(j_obj_get(st, "compacted"), 0)) {
        *before = j_as_long(j_obj_get(st, "before_tokens"), 0);
        text = xstrdupf("Compacted: %ld tokens, %ld before (estimated).",
                        j_as_long(j_obj_get(st, "after_tokens"), 0), *before);
    } else {
        *bad = !st || (*why && !strstr(why, "nothing to compact"));     /* as documented, that is no failure */
        text = xstrdup(*why ? why : *err ? err : "Compaction failed.");
    }
    j_free(st);
    return text;
}

static char *goal_command(const HeadlessCmd *c, int clear, int *bad) {
    char err[256] = "", *text;
    JVal *r = tui_goal(c->t, clear ? "goal.clear" : "goal.status", NULL, err, sizeof err);
    const char *was = j_as_str(j_obj_get(r, "cleared"), NULL);
    *bad = !r;
    text = !r ? xstrdupf("/goal: %s", err) : !clear ? ux_goal_text(r)
         : was ? xstrdupf("Goal cleared: %s", was) : xstrdup("No goal set");
    j_free(r);
    return text;
}

HeadlessCmdOut headless_command(const HeadlessCmd *c, const char *prompt) {
    HeadlessCmdOut o = { .kind = HCMD_MESSAGE, .compacted = -1 };
    size_t len = run_options()->no_commands ? 0 : ux_command_word(prompt);
    if (!len) return o;
    char *slash = xstrndup(prompt, len);
    char *rest = xstrdup(prompt + len + strspn(prompt + len, " \t\r\n")), *arg = rest;
    for (size_t n = strlen(arg); n && isspace((unsigned char)arg[n - 1]); n--) arg[n - 1] = 0;
    const char *canon = ux_command_alias(slash);
    o.name = xstrdup((canon ? canon : slash) + 1);
    const char *name = o.name;
    int bad = 0, known = ux_command_find(slash) != NULL;

    SkillSet skills;
    skills_init(&skills);
    skills_for(&skills, c->project, c->cfg);
    const Skill *sk = name_taken(slash + 1) ? NULL : skills_find(&skills, slash + 1);

    if (sk) {
        o.kind = HCMD_SKILL;
        free(o.name);
        o.name = xstrdup(sk->name);
        o.text = xstrdup(arg);
    } else if (!known) {
        /* sent as it is, and the session tells the model that nothing was run */
    } else if (!strcmp(name, "goal") && *arg && !ux_goal_clears(arg)) {
        o.kind = HCMD_GOAL;
        o.text = xstrdup(arg);
    } else if (!strcmp(name, "init")) {
        o.text = ux_init_prompt(c->project, arg);
    } else if (!strcmp(name, "code-review") || !strcmp(name, "security-review")) {
        o.text = ux_review_prompt(name[0] == 's', arg);
    } else {
        o.kind = HCMD_TEXT;
        if (!strcmp(name, "compact")) o.text = compact_command(c, arg, &o.compacted, &bad);
        else if (!strcmp(name, "goal")) o.text = goal_command(c, *arg != 0, &bad);
        else if (!strcmp(name, "context")) o.text = cmdtext_context(c->t, arg, WIDTH, &bad);
        else if (!strcmp(name, "cost")) o.text = cmdtext_cost(c->t, &bad);
        else if (!strcmp(name, "model")) o.text = model_switch(c, arg, &bad);
        else if (!strcmp(name, "effort")) o.text = effort_command(c, arg, &bad);
        else if (!strcmp(name, "config")) o.text = config_command(c, arg, &bad);
        else if (!strcmp(name, "rename")) o.text = rename_command(c, arg, &bad);
        else if (!strcmp(name, "output-style")) o.text = style_command(c, arg, &bad);
        else if (!strcmp(name, "mcp") && !*arg) o.text = cmdtext_mcp(c->t, &bad);
        else {
            bad = 1;
            o.text = !strcmp(name, "mcp")
                   ? xstrdup("With -p, /mcp takes no argument: it prints the state of the servers.")
                   : xstrdupf("%s needs the fdx window; it does nothing with -p.", slash);
        }
        if (bad) o.kind = HCMD_ERROR;
    }
    skills_free(&skills);
    free(slash);
    free(rest);
    return o;
}

void headless_command_free(HeadlessCmdOut *o) {
    free(o->name);
    free(o->text);
    o->name = o->text = NULL;
}

void headless_command_names(const char *project, const Config *cfg, JVal *init) {
    JVal *commands = j_arr(), *skills = j_arr(), *agents = j_arr();
    if (!run_options()->no_commands) {
        for (size_t i = 0; HERE[i]; i++) j_arr_add(commands, j_str(HERE[i]));
        SkillSet set;
        skills_init(&set);
        skills_for(&set, project, cfg);
        for (size_t i = 0; i < set.n; i++) {
            j_arr_add(skills, j_str(set.v[i].name));
            if (set.v[i].user_invocable && !name_taken(set.v[i].name)) j_arr_add(commands, j_str(set.v[i].name));
        }
        skills_free(&set);
    }
    AgentSet known;
    agents_discover(&known, project, project_trust_level(project, 1), 1, NULL);
    for (size_t i = 0; i < known.n; i++) j_arr_add(agents, j_str(known.v[i].name));
    agents_free(&known);
    j_obj_set(init, "slash_commands", commands);
    j_obj_set(init, "skills", skills);
    j_obj_set(init, "agents", agents);
}
