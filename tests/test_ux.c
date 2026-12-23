/* fdx - tests/test_ux.c: Claude Code UX parity layer (Phase 4).
 * Covers: command registry + completion, permission model, mode cycle,
 * state-driven spinner, paste thresholds, history matching, editor kill
 * ring / word ops / undo, activity rendering (collapse + grouping). */
#include "../src/ux.h"
#include "../src/input.h"
#include "../src/conversation.h"
#include "../src/text.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static void test_command_registry(void) {
    CHECK(ux_command_count() >= 20);
    CHECK(ux_command_find("/help") != NULL);
    CHECK(ux_command_find("/nope") == NULL);
    CHECK(ux_command_find("/heapdump") && ux_command_find("/heapdump")->hidden);

    /* ghost completion: prefix match gives the remainder; an ambiguous
     * prefix ghosts the top match and reports the rest as "+N" (CC) */
    const char *g = ux_command_ghost("cle");
    CHECK(g && strcmp(g, "ar") == 0);            /* /clear -> "ar" */
    CHECK(ux_command_ghost_extra("cle") == 0);
    CHECK(ux_command_ghost("c") != NULL);
    CHECK(ux_command_ghost_extra("c") >= 2);
    CHECK(ux_command_ghost("") == NULL);

    /* aliases resolve to their target but stay out of the menu */
    const UxCmd *clear = ux_command_find("/clear");
    CHECK(clear != NULL && ux_command_find("/reset") == clear);
    CHECK(strcmp(ux_command_alias("/quit"), "/exit") == 0);
    CHECK(ux_command_alias("/help") == NULL);
    char abuf[96];
    CHECK(ux_command_aliases("/agents", abuf, sizeof abuf) == 2);
    CHECK(strstr(abuf, "/peers") && strstr(abuf, "/list-agents"));
    CHECK(ux_command_aliases("/help", abuf, sizeof abuf) == 0);

    /* argument hint after Tab accepts a command (aliases resolve) */
    CHECK(strcmp(ux_command_arg_hint("/rename"), "<name>") == 0);
    CHECK(strcmp(ux_command_arg_hint("/model"), "[name]") == 0);
    CHECK(strcmp(ux_command_arg_hint("/help"), "") == 0);
    CHECK(strcmp(ux_command_arg_hint("/quit"), "") == 0);
    CHECK(strcmp(ux_command_arg_hint("/nope"), "") == 0);

    /* filter: prefix match first, substring second */
    size_t n = 0;
    const UxCmd **m = ux_command_filter("he", &n);
    CHECK(n >= 1);                               /* /help */
    CHECK(strcmp(m[0]->name, "/help") == 0);
    free(m);
    m = ux_command_filter("", &n);
    CHECK(n == ux_command_count() - 1);          /* hidden excluded */
    free(m);

    /* all commands documented with a description and an args string */
    for (size_t i = 0; UX_COMMANDS[i].name; i++) {
        CHECK(UX_COMMANDS[i].name[0] == '/');
        CHECK(UX_COMMANDS[i].desc && UX_COMMANDS[i].desc[0]);
        CHECK(UX_COMMANDS[i].args != NULL);
    }
}

static void test_permissions_and_modes(void) {
    CHECK(strcmp(ux_perm_label(UX_PERM_YES), "Yes") == 0);
    CHECK(strstr(ux_perm_label(UX_PERM_YES_SESSION), "session") != NULL);
    CHECK(strstr(ux_perm_label(UX_PERM_YES_PROJECT), "from this project") != NULL);
    CHECK(strstr(ux_perm_label(UX_PERM_YES_AUTO), "auto mode") != NULL);
    CHECK(strcmp(ux_perm_label(UX_PERM_NO), ux_perm_label(UX_PERM_NO)) == 0);
    /* file edits keep three options; exec dialogs add project + auto */
    UxPermOption opts[UX_PERM_OPTION_COUNT];
    int n = ux_perm_options(0, opts);
    CHECK(n == 3 && opts[0] == UX_PERM_YES && opts[1] == UX_PERM_YES_SESSION && opts[2] == UX_PERM_NO);
    n = ux_perm_options(1, opts);
    CHECK(n == 5 && opts[2] == UX_PERM_YES_PROJECT && opts[3] == UX_PERM_YES_AUTO && opts[4] == UX_PERM_NO);
    CHECK(ux_perm_is_exec("run", "Execute command"));
    CHECK(ux_perm_is_exec("test.run", "Run validation"));
    CHECK(!ux_perm_is_exec("create", "Create file"));
    CHECK(ux_agent_action_enabled("Running", 's') && ux_agent_action_enabled("Running", 'm'));
    CHECK(!ux_agent_action_enabled("Running", 'r') && !ux_agent_action_enabled("Running", 'a'));
    CHECK(ux_agent_action_enabled("Completed", 'a') && !ux_agent_action_enabled("Completed", 'm'));
    CHECK(ux_agent_action_enabled("Paused", 'r') && ux_agent_action_enabled("Paused", 'm'));
    CHECK(ux_agent_action_enabled("Running", 'p'));
    CHECK(!ux_agent_action_enabled("Paused", 'p') && !ux_agent_action_enabled("Completed", 'p'));
    CHECK(!ux_agent_action_enabled("Stopped", 's'));
    CHECK(!strcmp(ux_team_filter_name(UX_TEAM_RUNNING), "running"));
    CHECK(ux_team_matches("lead-1", "hello", "Running", "", UX_TEAM_RUNNING));
    CHECK(!ux_team_matches("lead-1", "hello", "Completed", "", UX_TEAM_RUNNING));
    CHECK(ux_team_matches("coder-2", "nested", "Completed", "coder", UX_TEAM_ALL));
    CHECK(!ux_team_matches("coder-2", "nested", "Completed", "zzz", UX_TEAM_ALL));
    CHECK(ux_team_matches("x", "y", "Paused", "", UX_TEAM_PAUSED));
    CHECK(!strcmp(ux_team_sort_name(UX_TEAM_SORT_ELAPSED), "elapsed"));
    CHECK(!strcmp(ux_team_sort_name(99), "default"));
    CHECK(!strcmp(ux_team_group_name(UX_TEAM_GROUP_PARENT), "parent"));
    CHECK(!strcmp(ux_team_group_name(99), "off"));
    CHECK(!strcmp(ux_team_status_group("Running"), "running"));
    CHECK(!strcmp(ux_team_status_group("Paused"), "paused"));
    CHECK(!strcmp(ux_team_status_group("Failed"), "stopped"));
    CHECK(!strcmp(ux_team_status_group("Completed"), "completed"));
    UxTeamAgent rv[2] = {
        { "lead-1", "Completed", "main", "hello", 12, 0, "remember" },
        { "coder-2", "Running", "lead-1", "nested|x", 5, 2 },
    };
    char *rm = ux_team_roster(rv, 2, UX_ROSTER_MD);
    CHECK(rm && strstr(rm, "| lead-1 | Completed | main | 12s | hello | 0 | remember |"));
    CHECK(rm && strstr(rm, "nested\\|x"));
    free(rm);
    char *rj = ux_team_roster(rv, 2, UX_ROSTER_JSON);
    CHECK(rj && strstr(rj, "\"name\":\"coder-2\""));
    CHECK(rj && strstr(rj, "\"elapsed_seconds\":5") && strstr(rj, "\"queued\":2"));
    CHECK(rj && strstr(rj, "\"note\":\"remember\""));
    CHECK(!strcmp(ux_roster_format_ext(UX_ROSTER_JSON), "json"));
    CHECK(!strcmp(ux_roster_format_name(UX_ROSTER_MD), "Markdown"));
    free(rj);

    UxRosterEntry rows[8];
    size_t nr = 0;
    char rerr[128];
    const char *md = "| Agent | Status | Parent | Elapsed | Task | Queued |\n"
                     "| --- | --- | --- | --- | --- | --- |\n"
                     "| lead-1 | Completed | main | 12s | hello | 0 |\n"
                     "| coder-2 | Running | lead-1 | 5s | nested\\|x | 2 |\n";
    CHECK(ux_roster_parse(md, rows, 8, &nr, rerr, sizeof rerr) == 0);
    CHECK(nr == 2 && !strcmp(rows[0].name, "lead-1") && !strcmp(rows[0].status, "Completed"));
    CHECK(!strcmp(rows[1].task, "nested|x"));
    const char *js = "[{\"name\":\"lead-1\",\"status\":\"Running\",\"task\":\"hello\"}]";
    CHECK(ux_roster_parse(js, rows, 8, &nr, rerr, sizeof rerr) == 0 && nr == 1);
    CHECK(ux_roster_parse("{}", rows, 8, &nr, rerr, sizeof rerr) == -1);
    char warn[1024];
    const char *badmd =
        "| Agent | Status | Parent | Elapsed | Task | Queued |\n"
        "| --- | --- | --- | --- | --- | --- |\n"
        "| lead-1 | Running | main | 1s | a | 0 |\n"
        "| lead-1 | Completed | main | 2s | b | 0 |\n"
        "| ghost | banana | main | 3s | c | 0 |\n"
        "{\"name\":\"mixed\"}\n";
    CHECK(ux_roster_parse_ex(badmd, rows, 8, &nr, rerr, sizeof rerr, warn, sizeof warn) == 0);
    CHECK(nr == 2);
    CHECK(strstr(warn, "duplicate agent name \"lead-1\""));
    CHECK(strstr(warn, "unrecognized status \"banana\""));
    CHECK(strstr(warn, "mixed formats"));
    CHECK(ux_roster_parse_policy(badmd, rows, 8, &nr, rerr, sizeof rerr, warn, sizeof warn,
                                  UX_DUP_KEEP_LAST) == 0);
    CHECK(nr == 2 && !strcmp(rows[0].name, "lead-1"));
    CHECK(!strcmp(rows[0].status, "Completed") && !strcmp(rows[0].task, "b"));
    CHECK(strstr(warn, "kept last"));
    CHECK(ux_roster_parse_policy(badmd, rows, 8, &nr, rerr, sizeof rerr, warn, sizeof warn,
                                  UX_DUP_MERGE) == 0);
    CHECK(nr == 2 && !strcmp(rows[0].status, "Completed") && !strcmp(rows[0].task, "b"));
    CHECK(strstr(warn, "merged") && strstr(warn, "preview:"));
    CHECK(!strcmp(ux_dup_policy_name(UX_DUP_MERGE), "merge-fields"));
    CHECK(!strcmp(ux_dup_policy_name(UX_DUP_KEEP_FIRST), "keep-first"));
    const char *badjson = "[{\"name\":\"a\",\"status\":\"Running\",\"bogus\":1},"
                          "{\"status\":\"Completed\"}]";
    CHECK(ux_roster_parse_ex(badjson, rows, 8, &nr, rerr, sizeof rerr, warn, sizeof warn) == 0);
    CHECK(nr == 1);
    CHECK(strstr(warn, "unknown field \"bogus\""));
    CHECK(strstr(warn, "missing name"));
    UxTeamAgent cur[2] = {
        { "lead-1", "Completed", "main", "hello", 12, 0, "remember" },
        { "coder-2", "Completed", "lead-1", "nested", 5, 0 },
    };
    UxRosterEntry imp[2] = {
        { .name = "lead-1", .status = "Running", .parent = "lead-0", .queued = 2,
          .task = "hello", .note = "imported-note" },
        { .name = "ghost", .status = "Completed", .task = "gone" },
    };
    char *rd = ux_roster_diff(cur, 2, imp, 2);
    CHECK(rd && strstr(rd, "~ lead-1") && strstr(rd, "Completed -> Running"));
    CHECK(rd && strstr(rd, "parent main -> lead-0") && strstr(rd, "queued 0 -> 2"));
    CHECK(rd && strstr(rd, "note \"remember\" -> \"imported-note\""));
    CHECK(rd && strstr(rd, "- coder-2") && strstr(rd, "+ ghost"));
    CHECK(rd && strstr(rd, "Summary: 0 unchanged") && strstr(rd, "1 changed") &&
          strstr(rd, "1 missing") && strstr(rd, "1 new"));
    free(rd);
    char *rdj = ux_roster_diff_fmt(cur, 2, imp, 2, UX_ROSTER_JSON);
    CHECK(rdj && strstr(rdj, "\"summary\"") && strstr(rdj, "\"changed\":1"));
    CHECK(rdj && strstr(rdj, "\"status\":[\"Completed\",\"Running\"]"));
    CHECK(rdj && strstr(rdj, "\"queued\":[0,2]"));
    free(rdj);
    char bc[128];
    ux_agent_breadcrumb("lead-1", "coder-2", bc, sizeof bc);
    CHECK(!strcmp(bc, "From main / lead-1 / coder-2"));
    ux_agent_breadcrumb(NULL, "lead-1", bc, sizeof bc);
    CHECK(!strcmp(bc, "From main / lead-1"));
    char sp[256];
    CHECK(ux_safe_project_path("/tmp/proj", "notes/a.txt", sp, sizeof sp) == 0);
    CHECK(!strcmp(sp, "/tmp/proj/notes/a.txt"));
    CHECK(ux_safe_project_path("/tmp/proj", "a/../b.txt", sp, sizeof sp) == 0);
    CHECK(!strcmp(sp, "/tmp/proj/b.txt"));
    CHECK(ux_safe_project_path("/tmp/proj", "/etc/passwd", sp, sizeof sp) == -1);
    CHECK(ux_safe_project_path("/tmp/proj", "../x", sp, sizeof sp) == -1);
    CHECK(ux_safe_project_path("/tmp/proj", "a/../../x", sp, sizeof sp) == -1);
    CHECK(ux_safe_project_path("/tmp/proj", "", sp, sizeof sp) == -1);
    char fl[64];
    ux_follow_label(1, 0, fl, sizeof fl);
    CHECK(!strcmp(fl, "follow"));
    ux_follow_label(0, 0, fl, sizeof fl);
    CHECK(!strcmp(fl, "paused"));
    ux_follow_label(0, 7, fl, sizeof fl);
    CHECK(!strcmp(fl, "paused +7 new"));
    const char *ls[] = {"> do it", "⏺ Listed .", "⏺ Read x", "✗ Failed y", "● done"};
    char *sum = ux_subagent_summary("coder-2", "Completed", 75, "nested task", ls, 5,
                                    UX_SUMMARY_MD);
    CHECK(sum && strstr(sum, "# Subagent coder-2"));
    CHECK(sum && strstr(sum, "- Status: Completed"));
    CHECK(sum && strstr(sum, "- Elapsed: 1m15s"));
    CHECK(sum && strstr(sum, "- Tool calls: 2 (Listed 1, Read 1)"));
    CHECK(sum && strstr(sum, "- Errors: 1"));
    CHECK(sum && strstr(sum, "- ⏺ Listed .") && strstr(sum, "- ✗ Failed y"));
    CHECK(sum && !strstr(sum, "> do it"));
    free(sum);
    sum = ux_subagent_summary("coder-2", "Completed", 75, "nested task", ls, 5,
                               UX_SUMMARY_JSON);
    CHECK(sum && strstr(sum, "\"elapsed_seconds\":75"));
    CHECK(sum && strstr(sum, "\"tool_calls\":2"));
    CHECK(sum && strstr(sum, "\"Listed\":1") && strstr(sum, "\"Read\":1"));
    CHECK(sum && strstr(sum, "\"errors\":1"));
    free(sum);
    sum = ux_subagent_summary("coder-2", "Completed", 75, "nested task", ls, 5,
                               UX_SUMMARY_TEXT);
    CHECK(sum && strstr(sum, "Tool calls: 2 (Listed 1, Read 1)"));
    CHECK(sum && strstr(sum, "Timeline:\n  ⏺ Listed ."));
    free(sum);
    CHECK(!strcmp(ux_summary_format_name(UX_SUMMARY_JSON), "JSON"));
    CHECK(!strcmp(ux_summary_format_ext(UX_SUMMARY_JSON), "json"));
    CHECK(!strcmp(ux_summary_format_ext(UX_SUMMARY_MD), "md"));
    CHECK(!strcmp(ux_summary_format_ext(UX_SUMMARY_TEXT), "txt"));
    char mline[128];
    ux_subagent_msg_line(0, "queued", "hello", mline, sizeof mline);
    CHECK(strstr(mline, "↳") && strstr(mline, "queued") && strstr(mline, "hello"));
    ux_subagent_msg_line(0, "failed", "retry me", mline, sizeof mline);
    CHECK(strstr(mline, "failed") && strstr(mline, "retry me"));

    /* plan approval: the reference's default is manual, not accept-edits */
    CHECK(UX_PLAN_MANUAL == 0 && UX_PLAN_ACCEPT_EDITS == 1 && UX_PLAN_KEEP == 2);
    CHECK(strstr(ux_plan_label(UX_PLAN_MANUAL), "manually") != NULL);
    CHECK(strstr(ux_plan_label(UX_PLAN_ACCEPT_EDITS), "accept edits") != NULL);
    CHECK(strstr(ux_plan_label(UX_PLAN_KEEP), "keep planning") != NULL);

    /* hub footer hints fill with width, widest first */
    char hints[256];
    CHECK(ux_hub_hints(200, 0, hints, sizeof hints) >= 9);
    CHECK(strstr(hints, "enter attach") && strstr(hints, "space reply") &&
          strstr(hints, "tab details") && strstr(hints, "? help") &&
          strstr(hints, "↑↓ select") && strstr(hints, "n new session") &&
          strstr(hints, "ctrl+r rename") && strstr(hints, "ctrl+s compact"));
    CHECK(ux_hub_hints(40, 0, hints, sizeof hints) >= 2);
    CHECK(strstr(hints, "enter attach") && strstr(hints, "? help"));
    CHECK(!strstr(hints, "rename"));
    CHECK(ux_hub_hints(200, 1, hints, sizeof hints) >= 6);
    CHECK(strstr(hints, "x stop") && strstr(hints, "A spawn") &&
          strstr(hints, "j/k agent") && strstr(hints, "? help"));

    /* Shift+Tab cycle follows the observed Claude Code order and wraps */
    UxMode m = UX_MODE_MANUAL;
    const UxMode cycle[] = { UX_MODE_ACCEPT_EDITS, UX_MODE_PLAN,
                             UX_MODE_AUTO, UX_MODE_MANUAL };
    for (int i = 0; i < 4; i++) { m = ux_mode_next(m); CHECK(m == cycle[i]); }
    CHECK(strcmp(ux_mode_label(UX_MODE_MANUAL), "manual") == 0);
    CHECK(strstr(ux_mode_pill(UX_MODE_MANUAL), "manual") != NULL);
    CHECK(strstr(ux_mode_pill(UX_MODE_ACCEPT_EDITS), "accept edits") != NULL);
    CHECK(strstr(ux_mode_pill(UX_MODE_PLAN), "plan") != NULL);
    CHECK(strstr(ux_mode_pill(UX_MODE_AUTO), "auto") != NULL);
    CHECK(strstr(ux_mode_pill(UX_MODE_DONT_ASK), "don't ask") != NULL);

    /* Claude Code mode names parse (and unknown names are rejected) */
    CHECK(ux_mode_from_name("default") == UX_MODE_MANUAL);
    CHECK(ux_mode_from_name("acceptEdits") == UX_MODE_ACCEPT_EDITS);
    CHECK(ux_mode_from_name("plan") == UX_MODE_PLAN);
    CHECK(ux_mode_from_name("auto") == UX_MODE_AUTO);
    CHECK(ux_mode_from_name("dontAsk") == UX_MODE_DONT_ASK);
    CHECK(ux_mode_from_name("bypassPermissions") == UX_MODE_BYPASS);
    CHECK(ux_mode_from_name("nonsense") == -1);

    /* mode auto-responses: destructive requests are never auto-approved */
    CHECK(ux_mode_decide(UX_MODE_MANUAL, 1, 0) == UX_DECIDE_ASK);
    CHECK(ux_mode_decide(UX_MODE_ACCEPT_EDITS, 1, 0) == UX_DECIDE_APPROVE);
    CHECK(ux_mode_decide(UX_MODE_ACCEPT_EDITS, 0, 0) == UX_DECIDE_ASK);
    CHECK(ux_mode_decide(UX_MODE_AUTO, 0, 0) == UX_DECIDE_APPROVE);
    CHECK(ux_mode_decide(UX_MODE_BYPASS, 0, 1) == UX_DECIDE_ASK);
    CHECK(ux_mode_decide(UX_MODE_DONT_ASK, 1, 0) == UX_DECIDE_DECLINE);
}

static void test_spinner_stateful(void) {
    /* animated frames cycle through the CC frame set */
    const char *f0 = ux_spin(0, 1);
    const char *f1 = ux_spin(1, 1);
    const char *fw = ux_spin(UX_SPIN_FRAMES, 1);
    CHECK(f0 && f1 && strcmp(f0, f1) != 0);
    CHECK(strcmp(fw, f0) == 0);                  /* wraps at UX_SPIN_FRAMES */
    /* static fallback when animations are off */
    CHECK(strcmp(ux_spin(0, 0), ux_spin(3, 0)) == 0);
    CHECK(ux_spin(0, 0)[0] == '\xe2');           /* UTF-8 multi-byte glyph */

    /* verbs derive from the operation (event-driven wording) */
    CHECK(strcmp(ux_verb(1, "read src/main.c"), "Reading") == 0);
    CHECK(strcmp(ux_verb(1, "edit src/app.c"), "Editing") == 0);
    CHECK(strcmp(ux_verb(1, "bash make test"), "Running commands") == 0);
    CHECK(strcmp(ux_verb(1, NULL), "Thinking") == 0);

    /* rotating thinking verbs: change as the tick advances, wrap after a
     * full cycle, and never override an operation-derived verb */
    const char *r0 = ux_verb_rot(1, NULL, 0);
    const char *r1 = ux_verb_rot(1, NULL, 8);
    CHECK(r0 && r1 && strcmp(r0, r1) != 0);
    CHECK(strcmp(ux_verb_rot(1, NULL, 8 * 8), r0) == 0);
    CHECK(strcmp(ux_verb_rot(1, "read src/main.c", 8), "Reading") == 0);
}

static void test_paste_and_history(void) {
    /* CC thresholds: >800 chars or >3 lines */
    CHECK(ux_paste_should_collapse(801, 1) == 1);
    CHECK(ux_paste_should_collapse(100, 4) == 1);
    CHECK(ux_paste_should_collapse(800, 3) == 0);
    CHECK(ux_paste_should_collapse(10, 1) == 0);

    CHECK(ux_hist_match("build the parser", "pars") == 1);
    CHECK(ux_hist_match("build the parser", "PARSE") == 1);   /* case-insensitive */
    CHECK(ux_hist_match("build the parser", "zzz") == 0);
    CHECK(ux_hist_match("anything", "") == 1);

    /* search walks older/newer matches without wrapping; a changed query is
     * restarted from the newest entry by the caller */
    char *hist[] = { "alpha one", "beta two", "alpha three", "gamma one" };
    CHECK(ux_hist_search(hist, 4, 4, "alpha", -1) == 2);   /* newest alpha */
    CHECK(ux_hist_search(hist, 4, 2, "alpha", -1) == 0);   /* older alpha */
    CHECK(ux_hist_search(hist, 4, 0, "alpha", -1) == -1);  /* oldest edge */
    CHECK(ux_hist_search(hist, 4, 0, "alpha", 1) == 2);    /* newer alpha */
    CHECK(ux_hist_search(hist, 4, 2, "alpha", 1) == -1);   /* newest edge */
    CHECK(ux_hist_search(hist, 4, 4, "", -1) == 3);        /* empty = newest */
    CHECK(ux_hist_search(hist, 4, 4, "zzz", -1) == -1);    /* no match */
    CHECK(ux_hist_search(hist, 0, 0, "alpha", -1) == -1);  /* no history */

    /* paste chip: exact reference spelling (line count = lines beyond 1) */
    char ref[64];
    Attachment *one = att_new("1", "single line");
    att_ref(ref, sizeof ref, one);
    CHECK(strcmp(ref, "[Pasted text #1]") == 0);
    Attachment *many = att_new("7", "l1\nl2\nl3");
    att_ref(ref, sizeof ref, many);
    CHECK(strcmp(ref, "[Pasted text #7 +2 lines]") == 0);
    att_free(one); att_free(many);
}

static void test_history_scope(void) {
    /* the reference cycle is everywhere -> session -> project -> everywhere */
    CHECK(strcmp(ux_hist_scope_label(0), "everywhere") == 0);
    CHECK(strcmp(ux_hist_scope_label(1), "session") == 0);
    CHECK(strcmp(ux_hist_scope_label(2), "project") == 0);
    int s = 0;
    s = ux_hist_scope_next(s); CHECK(s == 1);
    s = ux_hist_scope_next(s); CHECK(s == 2);
    s = ux_hist_scope_next(s); CHECK(s == 0);
    CHECK(ux_hist_scope_next(-1) == 0);
    CHECK(ux_hist_scope_next(99) == 0);

    /* the everywhere scope reads persisted history files without touching
     * the editor's own history */
    char path[] = "/tmp/fdx_hist_read_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0) close(fd);
    unlink(path);
    CHECK(ed_history_append(path, "first entry") == 0);
    CHECK(ed_history_append(path, "second\nentry") == 0);
    size_t n = 0;
    char **v = ed_history_read(path, &n);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(strcmp(v[0], "first entry") == 0);
        CHECK(strcmp(v[1], "second\nentry") == 0);   /* escaped newline decoded */
    }
    for (size_t i = 0; i < n; i++) free(v[i]);
    free(v);
    unlink(path);
}

static void test_history_browse(void) {
    char path[] = "/tmp/fdx_hist_test_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0) close(fd);
    unlink(path);                       /* append creates the file */
    CHECK(ed_history_append(path, "first") == 0);
    CHECK(ed_history_append(path, "second") == 0);

    Editor e; ed_init(&e);
    CHECK(ed_history_load(&e, path) == 2);
    char label[64];
    CHECK(!ed_history_label(&e, label, sizeof label));

    /* repeated Up walks older entries (it used to recall the newest again) */
    ed_history_prev(&e);
    CHECK(strcmp(e.buf.s, "second") == 0);
    CHECK(ed_history_label(&e, label, sizeof label));
    CHECK(strcmp(label, "History 2/2") == 0);
    ed_history_prev(&e);
    CHECK(strcmp(e.buf.s, "first") == 0);
    CHECK(ed_history_label(&e, label, sizeof label));
    CHECK(strcmp(label, "History 1/2") == 0);
    ed_history_prev(&e);                /* edge: stays on the oldest */
    CHECK(strcmp(e.buf.s, "first") == 0);
    CHECK(ed_history_label(&e, label, sizeof label));
    CHECK(strcmp(label, "History 1/2") == 0);

    /* Down walks back and the last Down restores the empty draft */
    ed_history_next(&e);
    CHECK(strcmp(e.buf.s, "second") == 0);
    CHECK(ed_history_label(&e, label, sizeof label));
    CHECK(strcmp(label, "History 2/2") == 0);
    ed_history_next(&e);
    CHECK(e.buf.len == 0);
    CHECK(!ed_history_label(&e, label, sizeof label));

    ed_free(&e);
    unlink(path);
}

static void test_editor_readline(void) {
    Editor e; ed_init(&e);

    /* word rule A: punctuation separates words (src/utils/foo.ts) */
    ed_set_text(&e, "src/utils/foo.ts");
    e.cur = e.buf.len;
    CHECK(ed_word_start(&e) == strlen("src/utils/foo."));
    ed_word_left(&e);                            /* -> before foo */
    CHECK(ed_word_start(&e) == strlen("src/utils/"));
    ed_word_left(&e);
    CHECK(ed_word_start(&e) == strlen("src/"));

    /* Alt+D: kill to word end (rule A) */
    ed_set_text(&e, "hello world");
    e.cur = 0;
    ed_kill_word_end(&e);
    CHECK(strcmp(e.buf.s, " world") == 0);
    /* Ctrl+Y restores the kill */
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "hello world") == 0);

    /* Ctrl+W: whitespace rule (one press removes whole path) */
    ed_set_text(&e, "run src/utils/foo.ts");
    e.cur = e.buf.len;
    ed_kill_word(&e);
    CHECK(strcmp(e.buf.s, "run ") == 0);

    /* Ctrl+K / Ctrl+U */
    ed_set_text(&e, "keep this");
    e.cur = 5;
    ed_kill_end(&e);
    CHECK(strcmp(e.buf.s, "keep ") == 0);
    ed_kill_home(&e);
    CHECK(e.buf.len == 0);

    /* multiline: the kills are scoped to the current logical line, like the
     * reference (readline): Ctrl+U stops at the line start, Ctrl+K at the
     * line end and joins the next line when already at EOL. */
    ed_set_text(&e, "aa\nbb\ncc");
    e.cur = 5;                          /* end of "bb" */
    ed_kill_home(&e);
    CHECK(strcmp(e.buf.s, "aa\n\ncc") == 0);
    CHECK(e.cur == 3);                  /* start of the now-empty line */
    CHECK(e.buf.len == 6);
    ed_set_text(&e, "aa\nbb\ncc");
    e.cur = 5;
    ed_kill_end(&e);
    CHECK(strcmp(e.buf.s, "aa\nbbcc") == 0);
    CHECK(e.cur == 5);
    ed_set_text(&e, "aa\nbb\ncc");
    e.cur = 4;                          /* inside "bb": the newline stays */
    ed_kill_end(&e);
    CHECK(strcmp(e.buf.s, "aa\nb\ncc") == 0);

    /* multiline: Ctrl+A/E are line-scoped, like the reference */
    ed_set_text(&e, "aa\nbb\ncc");
    e.cur = 4;                          /* inside "bb" */
    ed_home(&e);
    CHECK(e.cur == 3);                  /* start of "bb" */
    ed_end(&e);
    CHECK(e.cur == 5);                  /* end of "bb", before the newline */
    e.cur = 7;                          /* end of "cc" */
    ed_home(&e);
    CHECK(e.cur == 6);
    e.cur = 0;
    ed_end(&e);
    CHECK(e.cur == 2);                  /* end of "aa" */

    /* Ctrl+_: undo restores the previous edit */
    ed_set_text(&e, "undo me");
    e.cur = e.buf.len;
    ed_backspace(&e);
    CHECK(strcmp(e.buf.s, "undo m") == 0);
    ed_undo(&e);
    CHECK(strcmp(e.buf.s, "undo me") == 0);

    /* Ctrl+D forward delete with text */
    ed_set_text(&e, "abc");
    e.cur = 1;
    ed_delete(&e);
    CHECK(strcmp(e.buf.s, "ac") == 0);

    ed_free(&e);
}

static void test_editor_external_handoff(void) {
    Editor e; ed_init(&e);
    char path[] = "/tmp/fdx_test_editor_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);

    /* draft -> file */
    ed_set_text(&e, "first line");
    CHECK(ed_draft_write(&e, fd) == 0);
    close(fd);

    /* edited file -> draft (trailing editor newline dropped) */
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs("edited line\n", f);
    fclose(f);
    CHECK(ed_draft_load(&e, path) == 1);
    CHECK(strcmp(e.buf.s, "edited line") == 0);
    CHECK(e.cur == e.buf.len);
    ed_undo(&e);                                 /* Ctrl+_ restores the draft */
    CHECK(strcmp(e.buf.s, "first line") == 0);

    /* an empty result keeps the draft */
    f = fopen(path, "w");
    CHECK(f != NULL);
    fputs("\n", f);
    fclose(f);
    CHECK(ed_draft_load(&e, path) == 0);
    CHECK(strcmp(e.buf.s, "first line") == 0);

    /* unreadable path is an error */
    CHECK(ed_draft_load(&e, "/nonexistent/fdx/editor") == -1);

    unlink(path);
    ed_free(&e);
}

static void test_kill_ring(void) {
    Editor e; ed_init(&e);

    /* ring order: the newest kill is yanked first, Alt+Y goes older */
    ed_set_text(&e, "ring-one"); e.cur = 0; ed_kill_end(&e);
    ed_set_text(&e, "ring-two"); e.cur = 0; ed_kill_end(&e);
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "ring-two") == 0);
    CHECK(e.cur == e.buf.len);
    ed_yank_pop(&e);
    CHECK(strcmp(e.buf.s, "ring-one") == 0);
    CHECK(e.cur == e.buf.len);

    /* identical consecutive kills are deduped: the older entry is next */
    ed_set_text(&e, "dedupe-a"); e.cur = 0; ed_kill_end(&e);
    ed_set_text(&e, "dedupe-b"); e.cur = 0; ed_kill_end(&e);
    ed_set_text(&e, "dedupe-b"); e.cur = 0; ed_kill_end(&e);
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "dedupe-b") == 0);
    ed_yank_pop(&e);
    CHECK(strcmp(e.buf.s, "dedupe-a") == 0);

    /* consecutive kills combine in buffer order: backward kills prepend
     * (Ctrl+U after Ctrl+K) and forward kills append */
    ed_set_text(&e, "XY"); e.cur = 1;
    ed_kill_end(&e);                    /* kills "Y" */
    ed_kill_home(&e);                   /* prepends "X" -> "XY" */
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "XY") == 0);
    ed_set_text(&e, "abc def"); e.cur = e.buf.len;
    ed_kill_word(&e);                   /* kills "def" */
    ed_kill_word(&e);                   /* prepends "abc " */
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "abc def") == 0);

    /* yank-pop replaces exactly the yanked region, cursor at its end */
    ed_set_text(&e, "hello"); e.cur = 0; ed_kill_end(&e);
    ed_set_text(&e, "world"); e.cur = 0; ed_kill_end(&e);
    ed_set_text(&e, "keep "); e.cur = e.buf.len;
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "keep world") == 0);
    ed_yank_pop(&e);
    CHECK(strcmp(e.buf.s, "keep hello") == 0);
    CHECK(e.cur == e.buf.len);

    /* no-op without a preceding yank, and after moving away from the yank */
    ed_set_text(&e, "no-yank");
    ed_yank_pop(&e);
    CHECK(strcmp(e.buf.s, "no-yank") == 0);
    ed_yank(&e);
    char before[256];
    snprintf(before, sizeof before, "%s", e.buf.s);
    ed_left(&e);
    ed_yank_pop(&e);
    CHECK(strcmp(e.buf.s, before) == 0);

    /* cycling wraps back to the entry we started from */
    ed_set_text(&e, "wrap-a"); e.cur = 0; ed_kill_end(&e);
    ed_set_text(&e, "wrap-b"); e.cur = 0; ed_kill_end(&e);
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "wrap-b") == 0);
    int back = 0;
    for (int i = 0; i < 32 && !back; i++) {
        ed_yank_pop(&e);
        if (strcmp(e.buf.s, "wrap-b") == 0) back = 1;
    }
    CHECK(back);

    ed_free(&e);
}

static void test_activity_rendering(void) {
    Conv c; conv_init(&c);

    /* running activity renders the CC tool block */
    Msg *a = conv_add_activity(&c, "Bash(make)", NULL, ACT_RUNNING);
    (void)a;
    SegLine **lines = NULL;
    size_t n = conv_build_lines(&c, 80, "\xc2\xb7", 0, &lines);
    CHECK(n >= 1);
    CHECK(strstr(lines[0]->segs[0].text, "\u23fa") != NULL);   /* ⏺ */

    /* completion stamps elapsed + ✓ marker */
    conv_set_activity(c.msgs[0], NULL, "ok\nmore\nlines\nplus\nextra", ACT_DONE);
    c.msgs[0]->dirty = 1;
    n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int saw_led = 0, saw_check = 0, saw_note = 0;
    for (size_t i = 0; i < n; i++) {
        for (size_t s = 0; s < lines[i]->n; s++) {
            if (strstr(lines[i]->segs[s].text, "\u23bf")) saw_led = 1;   /* ⎿ */
            if (strstr(lines[i]->segs[s].text, "\u2713")) saw_check = 1; /* ✓ */
            if (strstr(lines[i]->segs[s].text, "ctrl+o to expand")) saw_note = 1;
        }
    }
    CHECK(saw_led);
    CHECK(saw_check);
    CHECK(saw_note);                             /* 3 detail lines -> collapsed note */

    /* transcript view expands everything */
    n = conv_build_lines(&c, 80, NULL, 1, &lines);
    saw_note = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t s = 0; s < lines[i]->n; s++)
            if (strstr(lines[i]->segs[s].text, "ctrl+o to expand")) saw_note = 1;
    CHECK(!saw_note);

    /* grouping: >= 3 identical done runs collapse to a ×N row */
    conv_clear(&c);
    for (int i = 0; i < 3; i++) {
        Msg *m = conv_add_activity(&c, "Read(file)", "contents", ACT_DONE);
        (void)m;
    }
    n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int saw_group = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t s = 0; s < lines[i]->n; s++)
            if (strstr(lines[i]->segs[s].text, "\u00d73")) saw_group = 1;   /* ×3 */
    CHECK(saw_group);

    /* elapsed stop-condition: elapsed stamped when running -> done */
    Conv c2; conv_init(&c2);
    Msg *m2 = conv_add_activity(&c2, "Bash(x)", NULL, ACT_RUNNING);
    conv_set_activity(m2, NULL, NULL, ACT_DONE);
    CHECK(m2->act.elapsed >= 0);
    conv_clear(&c2);

    /* completing without a detail drops the transient running text, while an
     * explicit completion detail is kept */
    Msg *m3 = conv_add_activity(&c, "Bash(make)", "Waiting for the model", ACT_RUNNING);
    conv_set_activity(m3, "Ran `make`", NULL, ACT_DONE);
    CHECK(m3->act.detail == NULL);
    conv_set_activity(m3, "Ran `make`", "exit 1", ACT_FAIL);
    CHECK(m3->act.detail && strcmp(m3->act.detail, "exit 1") == 0);
    conv_clear(&c);

    /* diff details color removed lines red and added lines green */
    Msg *dm = conv_add_activity(&c, "Modified math.py", "@@ -1 +1 @@\n-    return a - b\n+    return a + b\n", ACT_DONE);
    conv_set_activity_kind(dm, ACT_DETAIL_DIFF);
    dm->dirty = 1;
    n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int saw_red = 0, saw_green = 0;
    for (size_t i = 0; i < n; i++) {
        for (size_t s = 0; s < lines[i]->n; s++) {
            const char *txt = lines[i]->segs[s].text;
            if (strstr(txt, "-    return a - b") && lines[i]->segs[s].fg == ux_color(UXC_ERROR)) saw_red = 1;
            if (strstr(txt, "+    return a + b") && lines[i]->segs[s].fg == ux_color(UXC_SUCCESS)) saw_green = 1;
        }
    }
    CHECK(saw_red);
    CHECK(saw_green);
    conv_clear(&c);
}

static void test_prompt_geometry(void) {
    /* empty buffer: the caret sits on the placeholder's first glyph */
    UxPromptGeometry g = ux_prompt_geometry("", 80);
    CHECK(g.text_x == 2);
    CHECK(g.text_cols == 78);
    CHECK(g.caret == 2);
    CHECK(g.caret_on_placeholder == 1);

    /* typed text: the caret follows the text and leaves the placeholder */
    g = ux_prompt_geometry("hello", 80);
    CHECK(g.caret == 7);
    CHECK(g.caret_on_placeholder == 0);
    /* multibyte text is measured in display columns, not bytes */
    g = ux_prompt_geometry("héllo", 80);
    CHECK(g.caret == 7);
    g = ux_prompt_geometry("你好", 80);          /* two wide glyphs */
    CHECK(g.caret == 6);

    /* long input: the caret is clamped inside the line at every width */
    char big[201];
    memset(big, 'x', 200);
    big[200] = 0;
    int widths[] = { 120, 100, 80, 60, 40, 20, 5, 3, 2, 1 };
    for (size_t i = 0; i < sizeof widths / sizeof widths[0]; i++) {
        int W = widths[i];
        g = ux_prompt_geometry(big, W);
        CHECK(g.caret >= 0);
        CHECK(g.caret <= W - 1);
        CHECK(g.text_x >= 0);
        CHECK(g.text_x <= W - 1);
        CHECK(g.text_cols >= 1);
        CHECK(g.text_x + g.text_cols <= W);
        g = ux_prompt_geometry("", W);
        CHECK(g.caret == g.text_x);
        CHECK(g.caret <= W - 1);
    }
}

static void test_collapse_note(void) {
    char buf[96];
    ux_collapse_note(buf, sizeof buf, 42);
    CHECK(strstr(buf, "+42 lines") != NULL);
    CHECK(strstr(buf, "ctrl+o") != NULL);
}

static void test_hyperlinks(void) {
    char *term = getenv("TERM") ? xstrdup(getenv("TERM")) : NULL;
    unsetenv("TMUX"); unsetenv("TERM_PROGRAM"); unsetenv("COLORTERM");
    setenv("FDX_HYPERLINKS", "0", 1);
    CHECK(!ux_hyperlinks_supported());
    setenv("FDX_HYPERLINKS", "1", 1);
    CHECK(ux_hyperlinks_supported());
    unsetenv("FDX_HYPERLINKS");
    setenv("TERM", "dumb", 1);
    CHECK(!ux_hyperlinks_supported());
    setenv("TERM", "xterm-256color", 1);
    CHECK(ux_hyperlinks_supported());
    setenv("TERM", "vt100", 1);
    CHECK(!ux_hyperlinks_supported());
    setenv("TMUX", "/tmp/tmux", 1);
    CHECK(ux_hyperlinks_supported());
    unsetenv("TMUX");
    if (term) setenv("TERM", term, 1); else unsetenv("TERM");
    free(term);
}

static void test_image_paths(void) {
    char out[256];
    CHECK(ux_image_path(" shot.PNG ", out, sizeof out) && !strcmp(out, "shot.PNG"));
    CHECK(ux_image_path("\"a/b/photo.jpeg\"", out, sizeof out) && !strcmp(out, "a/b/photo.jpeg"));
    CHECK(!ux_image_path("notes.txt", out, sizeof out));
    CHECK(!ux_image_path("image.png extra", out, sizeof out));
    CHECK(!ux_image_path("x.png", out, 5));
}

int main(void) {
    test_command_registry();
    test_permissions_and_modes();
    test_spinner_stateful();
    test_paste_and_history();
    test_history_browse();
    test_history_scope();
    test_editor_readline();
    test_editor_external_handoff();
    test_kill_ring();
    test_activity_rendering();
    test_prompt_geometry();
    test_collapse_note();
    test_hyperlinks();
    test_image_paths();
    if (fails == 0) printf("test_ux: all checks passed\n");
    else printf("test_ux: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}
