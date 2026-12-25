/* fdx - tests/test_ux.c: Claude Code UX parity layer (Phase 4).
 * Covers: command registry + completion, permission model, mode cycle,
 * state-driven spinner, paste thresholds, history matching, editor kill
 * ring / word ops / undo, activity rendering (collapse + grouping). */
#include "../src/ux.h"
#include "../src/input.h"
#include "../src/term.h"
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
    CHECK(ux_command_find("/keybindings") != NULL);
    CHECK(ux_command_find("/background") != NULL);
    CHECK(ux_command_find("/subtask") != NULL);
    CHECK(ux_command_find("/btw") != NULL);
    CHECK(ux_command_find("/color") == ux_command_find("/theme"));
    const char *keyhelp = ux_keybinding_help();
    CHECK(strstr(keyhelp, "Ctrl+R") && strstr(keyhelp, "Shift+Tab") && strstr(keyhelp, "Esc Esc"));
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
    CHECK(ux_theme_get() == 1);
    CHECK(ux_theme_find("auto") == 0 && ux_theme_find("dark") == 1);
    CHECK(ux_theme_find("LIGHT") == 2);
    CHECK(ux_theme_find("no-such-theme") == -1);
    ux_theme_set(0);
    CHECK(ux_theme_apply_name("light") == 2 && ux_theme_get() == 2);
    CHECK(ux_theme_apply_name("no-such-theme") == -1 && ux_theme_get() == 2);
    {   /* auto looks like "dark" or "light", as the terminal does */
        uint32_t light_ground = ux_ground(BG_USER);
        int light_mention = ux_color(UXC_MENTION), look = ux_look(), seen[9], light[9];
        CHECK(ux_theme_slots(2, light) == 0);
        CHECK(!ux_theme_light(1) && !ux_theme_light(0));        /* another theme does not care */
        ux_theme_set(0);
        CHECK(ux_color(UXC_MENTION) != light_mention && ux_ground(BG_USER) != light_ground && ux_look() != look);
        CHECK(ux_theme_light(1) && !ux_theme_light(1));
        CHECK(ux_color(UXC_MENTION) == light_mention && ux_ground(BG_USER) == light_ground && ux_look() == look);
        CHECK(ux_theme_slots(0, seen) == 0 && !memcmp(seen, light, sizeof seen));
        CHECK(ux_theme_light(0));
    }
    ux_theme_set(0);

    ux_theme_clear_custom();
    size_t builtin_themes = ux_theme_count();
    int custom_slots[UXC_SLOT_COUNT] = { 0, 1, 2, 3, 4, 5, 5, 6, 7 };
    char theme_err[128];
    CHECK(ux_theme_add_custom("ocean", custom_slots, theme_err, sizeof theme_err) == 0);
    CHECK(ux_theme_count() == builtin_themes + 1);
    int ocean = ux_theme_find("OCEAN");
    CHECK(ocean == (int)builtin_themes);
    ux_theme_set((size_t)ocean);
    CHECK(ux_color(UXC_ACCENT) == FG_CYAN);
    CHECK(ux_color(UXC_MENTION) == FG_MAGENTA);
    int stored_slots[UXC_SLOT_COUNT];
    CHECK(ux_theme_slots((size_t)ocean, stored_slots) == 0 && stored_slots[8] == FG_MAGENTA);
    CHECK(ux_theme_is_custom((size_t)ocean));
    CHECK(!ux_theme_is_custom(0));
    int preview_slots[UXC_SLOT_COUNT] = { 0, 1, 4, 3, 4, 5, 5, 6, 7 };
    ux_theme_preview(preview_slots);
    CHECK(ux_color(UXC_ACCENT) == FG_RED);
    ux_theme_preview_end();
    CHECK(ux_color(UXC_ACCENT) == FG_CYAN);
    char theme_summary[96];
    ux_theme_import_summary(1, theme_summary, sizeof theme_summary);
    CHECK(strcmp(theme_summary, "Imported 1 theme change") == 0);
    ux_theme_import_summary(3, theme_summary, sizeof theme_summary);
    CHECK(strcmp(theme_summary, "Imported 3 theme changes") == 0);
    CHECK(ux_theme_add_custom("ocean", custom_slots, theme_err, sizeof theme_err) == -1);
    CHECK(ux_theme_add_custom("dark", custom_slots, theme_err, sizeof theme_err) == -1);
    CHECK(ux_theme_add_custom("", custom_slots, theme_err, sizeof theme_err) == -1);
    CHECK(ux_theme_matches((size_t)ocean, "ocean"));
    CHECK(ux_theme_matches((size_t)ocean, "cyan"));
    const char *recent_names[] = { "ocean" };
    const char *favorite_names[] = { "dark" };
    CHECK(ux_theme_in_category((size_t)ocean, UX_THEME_CUSTOM, NULL, 0, NULL, 0));
    CHECK(ux_theme_in_category((size_t)ocean, UX_THEME_RECENT, recent_names, 1, NULL, 0));
    CHECK(ux_theme_in_category(0, UX_THEME_BUILTIN, NULL, 0, NULL, 0));
    CHECK(ux_theme_in_category(1, UX_THEME_FAVORITES, NULL, 0, favorite_names, 1));
    CHECK(!ux_theme_in_category(0, UX_THEME_CUSTOM, NULL, 0, NULL, 0));
    char palette_label[96];
    ux_theme_preview_label((size_t)ocean, palette_label, sizeof palette_label);
    CHECK(strstr(palette_label, "a:cyan") && strstr(palette_label, "m:magenta"));
    CHECK(strcmp(ux_theme_category_name(UX_THEME_RECENT), "recent") == 0);
    char scope_badge[64];
    ux_theme_scope_badge("project (local)", scope_badge, sizeof scope_badge);
    CHECK(strcmp(scope_badge, "scope: project (local)") == 0);
    ux_theme_scope_badge("", scope_badge, sizeof scope_badge);
    CHECK(strcmp(scope_badge, "scope: default") == 0);
    ux_theme_scope_notice("ocean", "workspace ws-1", scope_badge, sizeof scope_badge);
    CHECK(strcmp(scope_badge, "theme: ocean · scope: workspace ws-1") == 0);

    char marks[UX_THEME_MARK_MAX][32] = { "dark", "ocean", "dark", "ghost", "light" };
    int nmarks = 5;
    ux_theme_mark_prune(marks, &nmarks, UX_THEME_MARK_MAX);
    CHECK(nmarks == 3);
    CHECK(!strcmp(marks[0], "dark") && !strcmp(marks[1], "ocean") && !strcmp(marks[2], "light"));
    ux_theme_mark_add(marks, &nmarks, "ocean", 3);
    CHECK(nmarks == 3 && !strcmp(marks[0], "ocean") && !strcmp(marks[1], "dark"));
    CHECK(ux_theme_mark_remove(marks, &nmarks, "dark") == 1);
    CHECK(nmarks == 2);
    CHECK(ux_theme_mark_remove(marks, &nmarks, "missing") == 0);
    ux_theme_clear_custom();
    CHECK(ux_theme_count() == builtin_themes);

    const UxCmd *clear = ux_command_find("/clear");
    CHECK(clear != NULL && ux_command_find("/reset") == clear);
    CHECK(strcmp(ux_command_alias("/quit"), "/exit") == 0);
    CHECK(ux_command_alias("/help") == NULL);
    CHECK(strcmp(ux_command_alias("/cost"), "/usage") == 0);
    CHECK(ux_command_word("/cost") == 5 && ux_command_word("/a:b c\nd") == 4);
    CHECK(!ux_command_word("/") && !ux_command_word("/-- x") && !ux_command_word("/var/log x") && !ux_command_word("x /y"));
    char abuf[96];
    CHECK(ux_command_aliases("/agents", abuf, sizeof abuf) == 2);
    CHECK(strstr(abuf, "/peers") && strstr(abuf, "/list-agents"));
    CHECK(ux_command_aliases("/help", abuf, sizeof abuf) == 0);

    /* argument hint after Tab accepts a command (aliases resolve) */
    CHECK(strcmp(ux_command_arg_hint("/rename"), "[name]") == 0);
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
    CHECK(ux_shell_ink(0) == UXC_ACCENT);
    CHECK(ux_shell_ink(1) == UXC_WARNING);
    char shell_badge[96];
    ux_shell_badge("History 1/2", 0, shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, "History 1/2") == 0);
    ux_shell_badge("History 1/2", 1, shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, "! shell · History 1/2") == 0);
    ux_shell_badge("", 1, shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, "! shell") == 0);
    ux_shell_cwd_suffix("", shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, "") == 0);
    ux_shell_cwd_suffix("/tmp/x", shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, " · /tmp/x") == 0);
    ux_shell_state_suffix("/tmp/x", 0, shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, " · /tmp/x") == 0);
    ux_shell_state_suffix("/tmp/x", 2, shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, " · /tmp/x · 2 exports") == 0);
    ux_shell_restored_notice("/tmp/x", 2, shell_badge, sizeof shell_badge);
    CHECK(strstr(shell_badge, "shell restored") && strstr(shell_badge, "2 exports") && strstr(shell_badge, "!reset-shell"));
    ux_shell_profile_label("work", shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, "profile: work") == 0);
    ux_shell_profile_label("", shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, "profile: custom") == 0);
    CHECK(ux_env_name_secret("GITHUB_TOKEN") == 1);
    CHECK(ux_env_name_secret("PATH") == 0);
    ux_env_redact("API_KEY", "abc", shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, "<redacted>") == 0);
    ux_env_redact("FOO", "bar", shell_badge, sizeof shell_badge);
    CHECK(strcmp(shell_badge, "bar") == 0);
    char *cp_items[] = { "foobar", "foobaz", "foo" };
    char common[16];
    CHECK(ux_common_prefix(cp_items, 3, common, sizeof common) == 3);
    CHECK(strcmp(common, "foo") == 0);
    char job_label[64];
    ux_job_label(3, "sleep 5", job_label, sizeof job_label);
    CHECK(strcmp(job_label, "%3 · sleep 5") == 0);
    ux_job_row(3, 1, 0, "sleep 5", job_label, sizeof job_label);
    CHECK(strcmp(job_label, "%3 running · sleep 5") == 0);
    ux_job_row(3, 0, 7, "sleep 5", job_label, sizeof job_label);
    CHECK(strcmp(job_label, "%3 exit 7 · sleep 5") == 0);
    CHECK(strcmp(ux_perm_label(UX_PERM_YES), "Yes") == 0);
    CHECK(strstr(ux_perm_label(UX_PERM_YES_SESSION), "session") != NULL);
    CHECK(strstr(ux_perm_label(UX_PERM_YES_PROJECT), "in this project") != NULL);
    CHECK(strstr(ux_perm_label(UX_PERM_YES_AUTO), "auto mode") != NULL);
    CHECK(strcmp(ux_perm_label(UX_PERM_NO), ux_perm_label(UX_PERM_NO)) == 0);
    /* file edits keep three options; exec dialogs add project + auto */
    UxPermOption opts[UX_PERM_OPTION_COUNT];
    int n = ux_perm_options(0, opts);
    CHECK(n == 3 && opts[0] == UX_PERM_YES && opts[1] == UX_PERM_YES_SESSION && opts[2] == UX_PERM_NO);
    n = ux_perm_options(1, opts);
    CHECK(n == 5 && opts[2] == UX_PERM_YES_PROJECT && opts[3] == UX_PERM_YES_AUTO && opts[4] == UX_PERM_NO);
    n = ux_perm_options(3, opts);          /* a question that is asked each time */
    CHECK(n == 2 && opts[0] == UX_PERM_YES && opts[1] == UX_PERM_NO);
    CHECK(ux_perm_is_exec("run", "Execute command"));
    CHECK(ux_perm_is_exec("test.run", "Run validation"));
    CHECK(ux_perm_is_exec("mcp__srv__tool", "MCP tool"));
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
    char safe_path[256];
    CHECK(ux_safe_project_path("/tmp/proj", "notes/a.txt", safe_path, sizeof safe_path) == 0);
    CHECK(!strcmp(safe_path, "/tmp/proj/notes/a.txt"));
    CHECK(ux_safe_project_path("/tmp/proj", "a/../b.txt", safe_path, sizeof safe_path) == 0);
    CHECK(!strcmp(safe_path, "/tmp/proj/b.txt"));
    CHECK(ux_safe_project_path("/tmp/proj", "/etc/passwd", safe_path, sizeof safe_path) == -1);
    CHECK(ux_safe_project_path("/tmp/proj", "../x", safe_path, sizeof safe_path) == -1);
    CHECK(ux_safe_project_path("/tmp/proj", "a/../../x", safe_path, sizeof safe_path) == -1);
    CHECK(ux_safe_project_path("/tmp/proj", "", safe_path, sizeof safe_path) == -1);
    char fl[64];
    ux_follow_label(1, 0, fl, sizeof fl);
    CHECK(!strcmp(fl, "follow"));
    ux_follow_label(0, 0, fl, sizeof fl);
    CHECK(!strcmp(fl, "paused"));
    ux_follow_label(0, 7, fl, sizeof fl);
    CHECK(!strcmp(fl, "paused +7 new"));
    const char *argnames[] = { "topic", "style" };
    char acbuf[64];
    CHECK(ux_arg_complete("to", argnames, 2, acbuf, sizeof acbuf) && !strcmp(acbuf, "topic="));
    CHECK(ux_arg_complete("s", argnames, 2, acbuf, sizeof acbuf) && !strcmp(acbuf, "style="));
    CHECK(!ux_arg_complete("x", argnames, 2, acbuf, sizeof acbuf));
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
    CHECK(ux_hub_hints(200, 0, 1, hints, sizeof hints) == 3 && !strcmp(hints, "? for shortcuts · enter to open · space to reply"));
    CHECK(ux_hub_hints(200, 0, 0, hints, sizeof hints) == 1 && !strcmp(hints, "? for shortcuts"));
    CHECK(ux_hub_hints(40, 0, 1, hints, sizeof hints) == 2);
    CHECK(ux_hub_hints(200, 1, 1, hints, sizeof hints) >= 6);
    CHECK(strstr(hints, "alt+s stop") && strstr(hints, "alt+a spawn") &&
          strstr(hints, "alt+j/k agent") && strstr(hints, "? help"));

    /* Shift+Tab cycle follows the observed Claude Code order and wraps */
    UxMode m = UX_MODE_MANUAL;
    const UxMode cycle[] = { UX_MODE_ACCEPT_EDITS, UX_MODE_PLAN, UX_MODE_BYPASS,
                             UX_MODE_AUTO, UX_MODE_MANUAL };
    for (int i = 0; i < 5; i++) { m = ux_mode_next(m); CHECK(m == cycle[i]); }
    CHECK(strcmp(ux_mode_label(UX_MODE_MANUAL), "manual") == 0);
    CHECK(strcmp(ux_vim_mode_label(0), "-- INSERT --") == 0);
    CHECK(strcmp(ux_vim_mode_label(1), "-- NORMAL --") == 0);
    CHECK(strcmp(ux_vim_mode_label(2), "-- VISUAL --") == 0);
    CHECK(strcmp(ux_vim_mode_label(3), "-- VISUAL LINE --") == 0);
    char vreg[32];
    ux_vim_register_label('a', vreg, sizeof vreg);
    CHECK(strcmp(vreg, "register a") == 0);
    ux_vim_register_label('+', vreg, sizeof vreg);
    CHECK(strcmp(vreg, "clipboard") == 0);
    ux_vim_register_label(0, vreg, sizeof vreg);
    CHECK(strcmp(vreg, "") == 0);
    CHECK(strstr(ux_mode_pill(UX_MODE_MANUAL), "manual") != NULL);
    CHECK(strstr(ux_mode_pill(UX_MODE_ACCEPT_EDITS), "accept edits") != NULL);
    CHECK(strstr(ux_mode_pill(UX_MODE_PLAN), "plan") != NULL);
    CHECK(strstr(ux_mode_pill(UX_MODE_AUTO), "auto") != NULL);
    CHECK(strstr(ux_mode_pill(UX_MODE_DONT_ASK), "don't ask") != NULL);
    /* plan approval transitions land in the same mode the engine applies */
    CHECK(ux_plan_approval_mode(1) == UX_MODE_ACCEPT_EDITS);
    CHECK(ux_plan_approval_mode(0) == UX_MODE_MANUAL);

    /* the note sent to the model carries edits and/or the user's comment */
    char *note = ux_plan_note("tighten the scope", "1. Parse\n2. Test\n", 1);
    CHECK(note && strstr(note, "tighten the scope") && strstr(note, "Edited plan:") &&
          strstr(note, "1. Parse"));
    free(note);
    note = ux_plan_note("", "1. Parse\n", 1);
    CHECK(note && strstr(note, "Edited plan:") && strncmp(note, "\n\n", 2) != 0);
    free(note);
    note = ux_plan_note("just a comment", NULL, 0);
    CHECK(note && !strcmp(note, "just a comment"));
    free(note);
    CHECK(ux_plan_note("", NULL, 0) == NULL);

    /* plan revisions: kept, deduped, selectable and bounded */
    UxPlanHistory hist;
    memset(&hist, 0, sizeof hist);
    CHECK(ux_plan_history_current(&hist) == NULL);
    CHECK(ux_plan_history_step(&hist, 1) == 0);
    CHECK(ux_plan_history_push(&hist, "rev one") == 0);
    CHECK(ux_plan_history_push(&hist, "rev two") == 1);
    CHECK(ux_plan_history_push(&hist, "rev two") == 1);   /* consecutive duplicate */
    CHECK(hist.n == 2);
    CHECK(strcmp(ux_plan_history_current(&hist), "rev two") == 0);
    CHECK(ux_plan_history_step(&hist, -1) == 1);
    CHECK(strcmp(ux_plan_history_current(&hist), "rev one") == 0);
    CHECK(ux_plan_history_step(&hist, -1) == 0);          /* clamped */
    CHECK(ux_plan_history_step(&hist, 9) == 1);
    CHECK(strcmp(ux_plan_history_current(&hist), "rev two") == 0);
    for (int i = 3; i < 30; i++) {
        char rev[16]; snprintf(rev, sizeof rev, "rev %d", i);
        ux_plan_history_push(&hist, rev);
    }
    CHECK(hist.n == UX_PLAN_HISTORY_MAX);
    CHECK(strcmp(hist.v[0], "rev 14") == 0);               /* oldest dropped */
    CHECK(strcmp(ux_plan_history_current(&hist), "rev 29") == 0);
    ux_plan_history_free(&hist);
    CHECK(hist.n == 0 && hist.v == NULL);

    /* history matching treats NFC and NFD as the same text, case-insensitively */
    CHECK(ux_hist_match("caf\xC3\xA9 au lait", "cafe\xCC\x81"));
    CHECK(ux_hist_match("cafe\xCC\x81", "CAF\xC3\x89"));
    CHECK(!ux_hist_match("tea", "caf\xC3\xA9"));

    /* prompt display: isolate RTL-mixed text, clip by width */
    char *bidiclip = ux_bidi_clip("src/main.c \u05D0\u05D1", 80);
    CHECK(bidiclip && strstr(bidiclip, "\xE2\x81\xA6src/main.c\xE2\x81\xA9"));
    free(bidiclip);
    bidiclip = ux_bidi_clip("plain ascii", 80);
    CHECK(bidiclip && !strcmp(bidiclip, "plain ascii"));
    free(bidiclip);
    bidiclip = ux_bidi_clip("plain ascii text", 8);
    CHECK(bidiclip && strstr(bidiclip, "…"));
    free(bidiclip);

    /* toast stack: dedupe, sticky permission, expiry, bound, dismiss */
    UxToastStack ts;
    ux_toasts_init(&ts);
    CHECK(ts.n == 0);
    CHECK(ux_toast_push(&ts, UX_TOAST_TURN_DONE, "done", 1000) == 1);
    CHECK(ts.n == 1 && ts.v[0].expires_at == 1000 + ux_toast_ttl_ms(UX_TOAST_TURN_DONE));
    CHECK(ux_toast_push(&ts, UX_TOAST_TURN_DONE, "done", 1500) == 0);   /* refreshed, not duplicated */
    CHECK(ts.n == 1 && ts.v[0].expires_at == 1500 + ux_toast_ttl_ms(UX_TOAST_TURN_DONE));
    CHECK(ux_toast_push(&ts, UX_TOAST_PERMISSION, "needs input", 1600) == 1);
    CHECK(ts.n == 2 && ts.v[0].kind == UX_TOAST_PERMISSION && ts.v[0].expires_at == 0);
    CHECK(ux_toast_push(&ts, UX_TOAST_ERROR, "boom", 1700) == 1);
    CHECK(ux_toast_expire(&ts, 2000) == 0);
    CHECK(ux_toast_expire(&ts, 5000) == 1);      /* the turn-done notice expired */
    CHECK(ts.n == 2);
    CHECK(ux_toast_dismiss(&ts, UX_TOAST_PERMISSION) == 1);
    CHECK(ux_toast_dismiss(&ts, UX_TOAST_PERMISSION) == 0);
    for (int i = 0; i < 6; i++) {
        char b[16]; snprintf(b, sizeof b, "t%d", i);
        ux_toast_push(&ts, UX_TOAST_BACKGROUND, b, 5000);
    }
    CHECK(ts.n == UX_TOAST_MAX);                 /* bounded */
    CHECK(strcmp(ts.v[0].text, "t5") == 0);      /* newest first */
    CHECK(ux_toast_dismiss_top(&ts) == 1);
    CHECK(ts.n == UX_TOAST_MAX - 1);

    /* action target, live announcement and click routing */
    ux_toasts_init(&ts);
    CHECK(ux_toast_push_ex(&ts, UX_TOAST_PERMISSION, "needs input", "sess-1", 1000) == 1);
    CHECK(strcmp(ts.v[0].action, "sess-1") == 0);
    CHECK(strcmp(ux_toast_announcement(&ts), "needs input") == 0);
    char tline[256];
    int tw = ux_toast_line(&ts.v[0], tline, sizeof tline);
    CHECK(ux_toast_hit(&ts, 80 - 1 - tw + 1, 19, 20, 80) == 0);
    CHECK(ux_toast_hit(&ts, 0, 19, 20, 80) == -1);
    for (int i = 0; i < UX_TOAST_MAX + 2; i++) {
        char b[16]; snprintf(b, sizeof b, "n%d", i);
        ux_toast_push(&ts, UX_TOAST_BACKGROUND, b, 2000);
    }
    CHECK(ts.overflow == 3);                     /* pushed past the cap */
    CHECK(ux_toast_dismiss_all(&ts) == 1);
    CHECK(ts.n == 0 && ts.overflow == 0 &&
          !strcmp(ux_toast_announcement(&ts), ""));

    /* pause (hover/focus) freezes expiry; resume shifts the deadline */
    ux_toasts_init(&ts);
    ux_toast_push(&ts, UX_TOAST_TURN_DONE, "done", 1000);   /* expires 4000 */
    ux_toast_pause(&ts, 1, 2000);
    CHECK(ux_toast_expire(&ts, 9000) == 0 && ts.n == 1);
    ux_toast_pause(&ts, 0, 9000);                            /* +7000 */
    CHECK(ts.v[0].expires_at == 11000);
    CHECK(ux_toast_expire(&ts, 10000) == 0);
    CHECK(ux_toast_expire(&ts, 11000) == 1 && ts.n == 0);

    /* mouse routing: row hit-testing and the double-click window */
    int mrows[] = { 5, 8, 11 };
    CHECK(ux_hit_row(8, mrows, 3) == 1);
    CHECK(ux_hit_row(7, mrows, 3) == -1);
    CHECK(ux_hit_row(8, NULL, 0) == -1);
    int targets[] = { 40, 41, 42 };
    CHECK(ux_hit_target(8, mrows, targets, 3) == 41);
    CHECK(ux_hit_target(9, mrows, targets, 3) == -1);
    CHECK(ux_hit_target(8, NULL, targets, 3) == -1);
    CHECK(ux_link_scheme_allowed("https://example.com/x"));
    CHECK(ux_link_scheme_allowed("http://example.com"));
    CHECK(ux_link_scheme_allowed("mailto:a@b.example"));
    CHECK(!ux_link_scheme_allowed("javascript:alert(1)"));
    CHECK(!ux_link_scheme_allowed("file:///etc/passwd"));
    CHECK(!ux_link_scheme_allowed(NULL));
    CHECK(strcmp(ux_link_scheme("https://example.com/x"), "https") == 0);
    CHECK(strcmp(ux_link_scheme("mailto:a@b.example"), "mailto") == 0);
    CHECK(ux_link_scheme("javascript:alert(1)") == NULL);
    /* OSC52 only when allowed and available; otherwise the yank register */
    CHECK(ux_clip_mode(1, 1) == UX_CLIP_OSC52);
    CHECK(ux_clip_mode(0, 1) == UX_CLIP_REGISTER);
    CHECK(ux_clip_mode(1, 0) == UX_CLIP_REGISTER);
    char clipmsg[128];
    ux_clip_feedback("https://example.com", UX_CLIP_OSC52, clipmsg, sizeof clipmsg);
    CHECK(strcmp(clipmsg, "copied https link") == 0);
    ux_clip_feedback("https://example.com", UX_CLIP_REGISTER, clipmsg, sizeof clipmsg);
    CHECK(strstr(clipmsg, "yank register") != NULL);
    ux_clip_feedback("nonsense", UX_CLIP_OSC52, clipmsg, sizeof clipmsg);
    CHECK(strcmp(clipmsg, "copied link") == 0);
    ux_copy_feedback("tool output", UX_CLIP_OSC52, clipmsg, sizeof clipmsg);
    CHECK(strcmp(clipmsg, "copied tool output") == 0);
    ux_copy_feedback("diff", UX_CLIP_REGISTER, clipmsg, sizeof clipmsg);
    CHECK(strstr(clipmsg, "diff saved to the yank register") != NULL);

    /* yank ring: dedupe to the front, bounded, cycling, clear */
    UxYankRing ring;
    ux_yank_init(&ring);
    const char *rk = NULL;
    CHECK(ux_yank_top(&ring, &rk) == NULL);
    CHECK(ux_yank_next(&ring, &rk) == NULL);
    ux_yank_push(&ring, "one", "diff");
    ux_yank_push(&ring, "two", "https link");
    CHECK(strcmp(ux_yank_top(&ring, &rk), "two") == 0 && strcmp(rk, "https link") == 0);
    ux_yank_push(&ring, "one", "tool output");   /* duplicate moves to the front */
    CHECK(ring.n == 2);
    CHECK(strcmp(ring.text[0], "one") == 0 && strcmp(ring.kind[0], "tool output") == 0);
    for (int i = 0; i < 12; i++) {
        char b[16]; snprintf(b, sizeof b, "e%d", i);
        ux_yank_push(&ring, b, "text");
    }
    CHECK(ring.n == UX_YANK_MAX);
    CHECK(strcmp(ux_yank_next(&ring, &rk), "e11") == 0);
    CHECK(strcmp(ux_yank_next(&ring, &rk), "e10") == 0);
    for (int i = 0; i < UX_YANK_MAX; i++) CHECK(ux_yank_next(&ring, &rk) != NULL);
    CHECK(ux_yank_next(&ring, &rk) != NULL);      /* wraps */
    ux_yank_clear(&ring);
    CHECK(ring.n == 0 && ux_yank_top(&ring, &rk) == NULL);
    ux_yank_free(&ring);
    char pfb[64];
    ux_paste_feedback("diff", pfb, sizeof pfb);
    CHECK(strcmp(pfb, "pasted diff") == 0);

    /* approval/plan text for the copy action */
    char *ac = ux_approval_copy("Write file", "a.txt", "wants to write", "1 hello", NULL);
    CHECK(ac && strstr(ac, "Write file") && strstr(ac, "a.txt") && strstr(ac, "1 hello"));
    free(ac);
    ac = ux_approval_copy("Ready to code?", "", "", NULL, "1. Do it");
    CHECK(ac && strstr(ac, "Ready to code?") && strstr(ac, "1. Do it"));
    free(ac);
    CHECK(ux_approval_copy("", "", "", NULL, NULL) == NULL);

    /* visual selection: units, normalization, extraction, cancel */
    UxSelection sel;
    memset(&sel, 0, sizeof sel);
    const char *txt = "alpha beta\nsecond line\nthird";
    ux_selection_start(&sel, 0);
    CHECK(ux_selection_active(&sel));
    CHECK(ux_selection_range(&sel, NULL, NULL) == 0);   /* empty until moved */
    ux_selection_move(&sel, txt, 1, UX_SEL_WORD);
    size_t sa = 0, sb = 0;
    CHECK(ux_selection_range(&sel, &sa, &sb) && sa == 0 && sb == 5);
    char *seltext = ux_selection_text(&sel, txt);
    CHECK(seltext && !strcmp(seltext, "alpha"));
    free(seltext);
    ux_selection_move(&sel, txt, 1, UX_SEL_WORD);
    CHECK(ux_selection_range(&sel, &sa, &sb) && sb == 10);
    ux_selection_move(&sel, txt, 1, UX_SEL_LINE);
    CHECK(ux_selection_range(&sel, &sa, &sb) && sb == 11);
    ux_selection_move(&sel, txt, 1, UX_SEL_LINE);
    CHECK(ux_selection_range(&sel, &sa, &sb) && sb == 23);
    ux_selection_head(&sel, 0);
    CHECK(ux_selection_range(&sel, &sa, &sb) == 0);
    ux_selection_head(&sel, 5);
    CHECK(ux_selection_range(&sel, &sa, &sb) && sa == 0 && sb == 5);
    CHECK(ux_line_offset(txt, 2) == 23);
    CHECK(ux_line_offset(txt, 9) == strlen(txt));
    ux_selection_cancel(&sel);
    CHECK(!ux_selection_active(&sel));

    /* drag selection helpers: multi-click streak, word/line ranges, offsets */
    CHECK(ux_click_count(0, -1, 0, 10, 1000) == 1);
    CHECK(ux_click_count(1000, 10, 1, 10, 1300) == 2);
    CHECK(ux_click_count(1000, 10, 2, 10, 1300) == 3);
    CHECK(ux_click_count(1000, 10, 3, 10, 1300) == 3);
    CHECK(ux_click_count(1000, 10, 1, 11, 1300) == 1);
    CHECK(ux_click_count(1000, 10, 1, 10, 2000) == 1);
    size_t wa = 0, wb = 0;
    ux_word_range("alpha beta", 1, &wa, &wb);
    CHECK(wa == 0 && wb == 5);
    ux_word_range("alpha beta", 7, &wa, &wb);
    CHECK(wa == 6 && wb == 10);
    ux_line_range("one\ntwo\nthree", 5, &wa, &wb);
    CHECK(wa == 4 && wb == 7);
    CHECK(ux_text_offset("one\ntwo\nthree", 1, 2) == 6);
    CHECK(ux_text_offset("one\ntwo\nthree", 1, 99) == 7);
    CHECK(ux_text_offset("one\ntwo\nthree", 9, 0) == strlen("one\ntwo\nthree"));
    CHECK(ux_drag_autoscroll(1, 1, 10) == -1);
    CHECK(ux_drag_autoscroll(10, 1, 10) == 1);
    CHECK(ux_drag_autoscroll(5, 1, 10) == 0);

    /* search inside the selection buffer: next occurrence, wrapping */
    ux_selection_start(&sel, 6);       /* "beta" */
    ux_selection_head(&sel, 10);
    size_t fa = 0, fb = 0;
    CHECK(ux_selection_find(&sel, txt, &fa, &fb) == 0);   /* only itself */
    const char *dup = "beta x beta";
    ux_selection_start(&sel, 0);
    ux_selection_head(&sel, 4);
    CHECK(ux_selection_find(&sel, dup, &fa, &fb) == 1);
    CHECK(fa == 7 && fb == 11);
    ux_selection_start(&sel, 0);
    ux_selection_head(&sel, 1);         /* single char: next 'b' */
    CHECK(ux_selection_find(&sel, dup, &fa, &fb) == 1 && fa == 7);
    const char *none = "zzz";
    ux_selection_start(&sel, 0);
    ux_selection_head(&sel, 3);
    CHECK(ux_selection_find(&sel, none, &fa, &fb) == 0);

    /* bounded regex search: next/previous, wrap, count, invalid pattern */
    const char *rxtext = "a1 bb 22 ccc 333";
    size_t ra = 0, rb = 0;
    char rxerr[128];
    CHECK(ux_regex_find(rxtext, "[0-9]+", 0, 1, &ra, &rb, rxerr, sizeof rxerr) == 1);
    CHECK(ra == 1 && rb == 2);
    CHECK(ux_regex_find(rxtext, "[0-9]+", 3, 1, &ra, &rb, rxerr, sizeof rxerr) == 1);
    CHECK(ra == 6 && rb == 8);
    CHECK(ux_regex_find(rxtext, "[0-9]+", 99, 1, &ra, &rb, rxerr, sizeof rxerr) == 1);
    CHECK(ra == 1);                             /* wraps */
    CHECK(ux_regex_find(rxtext, "[0-9]+", 9, -1, &ra, &rb, rxerr, sizeof rxerr) == 1);
    CHECK(rb == 8);                             /* previous match */
    CHECK(ux_regex_find(rxtext, "zzz", 0, 1, &ra, &rb, rxerr, sizeof rxerr) == 0);
    CHECK(ux_regex_find(rxtext, "(", 0, 1, &ra, &rb, rxerr, sizeof rxerr) == -1);
    CHECK(rxerr[0] != 0);
    CHECK(ux_regex_count(rxtext, "[0-9]", 100) == 6);
    CHECK(ux_regex_count(rxtext, "[0-9]", 2) == 2);
    ux_selection_all(&sel, rxtext);
    CHECK(ux_selection_active(&sel) && sel.anchor == 0 && sel.head == strlen(rxtext));

    /* replace only inside the given range, one or all */
    const char *rt = "a1 b2 c3";
    size_t rep = 0;
    char rerr2[128] = "";
    char *nrep = ux_regex_replace(rt, "[0-9]", "X", 3, 5, 1, 3, &rep, rerr2, sizeof rerr2);
    CHECK(nrep && rep == 1 && !strcmp(nrep, "a1 bX c3"));
    free(nrep);
    nrep = ux_regex_replace(rt, "[0-9]", "X", 0, 5, 1, 0, &rep, rerr2, sizeof rerr2);
    CHECK(nrep && rep == 2 && !strcmp(nrep, "aX bX c3"));
    free(nrep);
    nrep = ux_regex_replace(rt, "[0-9]", "X", 3, 5, 0, 5, &rep, rerr2, sizeof rerr2);
    CHECK(nrep == NULL && rep == 0);
    nrep = ux_regex_replace(rt, "[0-9]", "X", 0, 8, 1, 0, &rep, rerr2, sizeof rerr2);
    CHECK(nrep && rep == 3 && !strcmp(nrep, "aX bX cX"));
    free(nrep);
    CHECK(ux_regex_count_range(rt, "[0-9]", 3, 5, 100) == 1);
    CHECK(ux_regex_count_range(rt, "[0-9]", 0, 8, 100) == 3);
    CHECK(ux_regex_count_range(rt, "(", 0, 8, 100) == 0);

    /* transforms apply inside the range only */
    const char *tt = "keep  Hello World  end";
    char *tv = ux_transform(tt, 6, 17, UX_XFORM_UPPER);
    CHECK(tv && !strcmp(tv, "keep  HELLO WORLD  end"));
    free(tv);
    tv = ux_transform(tt, 6, 17, UX_XFORM_LOWER);
    CHECK(tv && strstr(tv, "hello world"));
    free(tv);
    tv = ux_transform(tt, 6, 17, UX_XFORM_TITLE);
    CHECK(tv && strstr(tv, "Hello World"));
    free(tv);
    tv = ux_transform(tt, 6, 17, UX_XFORM_TRIM);
    CHECK(tv && !strcmp(tv, "keep  Hello World  end"));
    free(tv);
    const char *padded = "  padded  ";
    tv = ux_transform(padded, 0, strlen(padded), UX_XFORM_TRIM);
    CHECK(tv && !strcmp(tv, "padded"));
    free(tv);
    const char *lines = "b\na\nc\na\n";
    tv = ux_transform(lines, 0, strlen(lines), UX_XFORM_SORT);
    CHECK(tv && !strcmp(tv, "a\na\nb\nc\n"));
    free(tv);
    tv = ux_transform(lines, 0, strlen(lines), UX_XFORM_SORT_UNIQUE);
    CHECK(tv && !strcmp(tv, "a\nb\nc\n"));
    free(tv);
    CHECK(ux_transform("abc", 1, 1, UX_XFORM_UPPER) == NULL);
    CHECK(strcmp(ux_transform_label(UX_XFORM_SORT), "sorted lines") == 0);

    /* bounded undo/redo stack for selection edits */
    UxUndoStack us;
    ux_undo_init(&us);
    size_t ua = 0, ub = 0;
    CHECK(ux_undo_depth(&us) == 0 && ux_redo_depth(&us) == 0);
    CHECK(ux_undo_prev(&us, "a", 0, 0, &ua, &ub) == NULL);
    ux_undo_record(&us, "v0", 1, 2);
    ux_undo_record(&us, "v1", 3, 4);
    char *un = ux_undo_prev(&us, "v2", 5, 6, &ua, &ub);
    CHECK(un && !strcmp(un, "v1") && ua == 3 && ub == 4);
    free(un);
    CHECK(ux_redo_depth(&us) == 1);
    un = ux_undo_prev(&us, "v1", 3, 4, &ua, &ub);
    CHECK(un && !strcmp(un, "v0") && ua == 1 && ub == 2);
    free(un);
    char *rn = ux_redo_next(&us, "v0", 1, 2, &ua, &ub);
    CHECK(rn && !strcmp(rn, "v1") && ua == 3 && ub == 4);
    free(rn);
    ux_undo_record(&us, "v9", 9, 9);       /* a new edit clears redo */
    CHECK(ux_redo_depth(&us) == 0);
    for (int i = 0; i < UX_UNDO_MAX * 2; i++) ux_undo_record(&us, "x", 0, 0);
    CHECK(ux_undo_depth(&us) == UX_UNDO_MAX);   /* bounded */
    ux_undo_free(&us);
    CHECK(us.nundo == 0 && us.nredo == 0);

    /* multi-range selection: bounded, deduped, joined, transformed */
    UxSelection mp, mv[4];
    int mn = 0;
    memset(&mp, 0, sizeof mp);
    memset(mv, 0, sizeof mv);
    ux_selection_start(&mp, 0);
    ux_selection_head(&mp, 2);
    CHECK(ux_multisel_add(mv, &mn, 3, 5, 7) == 0);
    CHECK(ux_multisel_add(mv, &mn, 3, 7, 5) == 0);   /* normalized duplicate */
    CHECK(mn == 1);
    CHECK(ux_multisel_add(mv, &mn, 3, 9, 11) == 1);
    CHECK(ux_multisel_add(mv, &mn, 3, 13, 15) == 2);
    CHECK(ux_multisel_add(mv, &mn, 3, 17, 19) == -1); /* bounded */
    const char *mtext = "0123456789abcdefghij";
    char *joined = ux_multisel_text(&mp, mv, mn, mtext);
    CHECK(joined && !strcmp(joined, "01\n56\n9a\nde"));
    free(joined);

    UxSelection np, nv[4];
    int nn = 0;
    memset(&np, 0, sizeof np);
    memset(nv, 0, sizeof nv);
    ux_selection_start(&np, 0);
    ux_selection_head(&np, 2);
    const char *nt = "01 xx 01 yy 01";
    CHECK(ux_multisel_next(&np, nv, &nn, 3, nt) == 0);
    CHECK(nn == 1 && nv[0].anchor == 6);
    CHECK(ux_multisel_next(&np, nv, &nn, 3, nt) == 1);
    CHECK(nn == 2 && nv[1].anchor == 12);

    UxSelection tprim, tsel[2];
    int tn = 0;
    memset(&tprim, 0, sizeof tprim);
    memset(tsel, 0, sizeof tsel);
    ux_selection_start(&tprim, 0);
    ux_selection_head(&tprim, 2);
    ux_multisel_add(tsel, &tn, 2, 6, 8);
    char *tr = ux_multisel_transform(&tprim, tsel, tn, "ab cd ef", UX_XFORM_UPPER);
    CHECK(tr && !strcmp(tr, "AB cd EF"));
    free(tr);
    CHECK(tprim.anchor == 0 && tprim.head == 2 && tsel[0].anchor == 6 && tsel[0].head == 8);

    /* select all occurrences, vertical cursors, skip a range */
    UxSelection ap2, av[8];
    int an = 0;
    memset(&ap2, 0, sizeof ap2);
    memset(av, 0, sizeof av);
    ux_selection_start(&ap2, 0);
    ux_selection_head(&ap2, 2);
    const char *at = "01 xx 01 yy 01";
    CHECK(ux_multisel_all(&ap2, av, &an, UX_SEL_MAX - 1, at) == 2);
    CHECK(an == 2 && av[0].anchor == 6 && av[1].anchor == 12);

    UxSelection vp, vv[4];
    int vn = 0;
    memset(&vp, 0, sizeof vp);
    memset(vv, 0, sizeof vv);
    const char *vt = "abc\ndef\nghi";
    ux_selection_start(&vp, 5);       /* "ef" on line 1, column 1 */
    ux_selection_head(&vp, 7);
    CHECK(ux_multisel_vertical(&vp, vv, &vn, 3, vt, -1) == 0);
    CHECK(vv[0].anchor == 1 && vv[0].head == 3);
    CHECK(ux_multisel_vertical(&vp, vv, &vn, 3, vt, 1) == 1);
    CHECK(vv[1].anchor == 9 && vv[1].head == 11);
    CHECK(ux_multisel_remove(vv, &vn, 0) == 1);
    CHECK(vn == 1 && vv[0].anchor == 9);
    CHECK(ux_multisel_remove(vv, &vn, 5) == 0);

    /* surround, indent/outdent and comment on every range */
    UxSelection sp, sv[2];
    int sn = 0;
    memset(&sp, 0, sizeof sp);
    memset(sv, 0, sizeof sv);
    ux_selection_start(&sp, 0);
    ux_selection_head(&sp, 2);
    ux_multisel_add(sv, &sn, 2, 6, 8);
    char *se = ux_multisel_surround(&sp, sv, sn, "ab cd ef", "[", "]");
    CHECK(se && !strcmp(se, "[ab] cd [ef]"));
    free(se);
    CHECK(sp.anchor == 0 && sp.head == 4 && sv[0].anchor == 8 && sv[0].head == 12);

    UxSelection ip, iv[1];
    int in = 0;
    memset(&ip, 0, sizeof ip);
    memset(iv, 0, sizeof iv);
    ux_selection_start(&ip, 2);       /* line "b" in "a\nb\nc" */
    ux_selection_head(&ip, 3);
    char *ie = ux_multisel_indent(&ip, iv, in, "a\nb\nc", 0);
    CHECK(ie && !strcmp(ie, "a\n  b\nc"));
    free(ie);

    UxSelection op, ov[1];
    int on = 0;
    memset(&op, 0, sizeof op);
    memset(ov, 0, sizeof ov);
    ux_selection_start(&op, 0);       /* "  a\n  b" */
    ux_selection_head(&op, 7);
    char *oe = ux_multisel_indent(&op, ov, on, "  a\n  b", 1);
    CHECK(oe && !strcmp(oe, "a\nb"));
    free(oe);

    UxSelection cp, cv[1];
    int cn = 0;
    memset(&cp, 0, sizeof cp);
    memset(cv, 0, sizeof cv);
    ux_selection_start(&cp, 0);       /* "x\ny" */
    ux_selection_head(&cp, 3);
    char *ce = ux_multisel_comment(&cp, cv, cn, "x\ny", "# ");
    CHECK(ce && !strcmp(ce, "# x\n# y"));
    free(ce);
    ux_selection_start(&cp, 0);
    ux_selection_head(&cp, 7);
    ce = ux_multisel_comment(&cp, cv, cn, "# x\n# y", "# ");
    CHECK(ce && !strcmp(ce, "x\ny"));   /* toggles back */
    free(ce);

    /* line/selection operations */
    UxSelection lp, lv[2];
    int ln = 0;
    memset(&lp, 0, sizeof lp);
    memset(lv, 0, sizeof lv);
    ux_selection_start(&lp, 2);             /* empty range on line "b" */
    ux_selection_head(&lp, 2);
    char *lo = ux_multisel_line_op(&lp, lv, ln, "a\nb\nc\n", UX_LINE_DUP);
    CHECK(lo && !strcmp(lo, "a\nb\nb\nc\n"));
    free(lo);

    memset(&lp, 0, sizeof lp);
    ux_selection_start(&lp, 2);
    ux_selection_head(&lp, 3);
    lo = ux_multisel_line_op(&lp, lv, ln, "a\nb\nc\n", UX_LINE_MOVE_UP);
    CHECK(lo && !strcmp(lo, "b\na\nc\n"));
    free(lo);

    memset(&lp, 0, sizeof lp);
    ux_selection_start(&lp, 2);
    ux_selection_head(&lp, 3);
    lo = ux_multisel_line_op(&lp, lv, ln, "a\nb\nc\n", UX_LINE_MOVE_DOWN);
    CHECK(lo && !strcmp(lo, "a\nc\nb\n"));
    free(lo);

    memset(&lp, 0, sizeof lp);
    ux_selection_start(&lp, 0);
    ux_selection_head(&lp, 3);             /* "a\nb" */
    lo = ux_multisel_line_op(&lp, lv, ln, "a\nb\nc\n", UX_LINE_JOIN);
    CHECK(lo && !strcmp(lo, "a b\nc\n"));
    free(lo);

    memset(&lp, 0, sizeof lp);
    ux_selection_start(&lp, 1);
    ux_selection_head(&lp, 1);             /* join the line with the next */
    lo = ux_multisel_line_op(&lp, lv, ln, "a\nb\nc\n", UX_LINE_JOIN);
    CHECK(lo && !strcmp(lo, "a b\nc\n"));
    free(lo);

    memset(&lp, 0, sizeof lp);
    ux_selection_start(&lp, 0);
    ux_selection_head(&lp, 2);             /* split "abc" at the head */
    lo = ux_multisel_line_op(&lp, lv, ln, "abc", UX_LINE_SPLIT);
    CHECK(lo && !strcmp(lo, "ab\nc"));
    free(lo);
    char *up = ux_multisel_line_op(&lp, lv, ln, "a\nb", UX_LINE_MOVE_UP);
    free(up);                     /* NULL when unchanged, else the new text */

    /* whitespace operations */
    UxSelection wp, wv[2];
    int wn = 0;
    memset(&wp, 0, sizeof wp);
    memset(wv, 0, sizeof wv);
    ux_selection_start(&wp, 0);
    ux_selection_head(&wp, 8);
    char *we = ux_multisel_whitespace(&wp, wv, wn, "a  \nb\t\nc", UX_WS_TRAILING, 4);
    CHECK(we && !strcmp(we, "a\nb\nc"));
    free(we);

    memset(&wp, 0, sizeof wp);
    ux_selection_start(&wp, 0);
    ux_selection_head(&wp, 3);
    we = ux_multisel_whitespace(&wp, wv, wn, "a\tb", UX_WS_TABS_TO_SPACES, 4);
    CHECK(we && !strcmp(we, "a    b"));
    free(we);

    memset(&wp, 0, sizeof wp);
    ux_selection_start(&wp, 0);
    ux_selection_head(&wp, 5);
    we = ux_multisel_whitespace(&wp, wv, wn, "a    b", UX_WS_SPACES_TO_TABS, 4);
    CHECK(we && !strcmp(we, "a\tb"));
    free(we);

    memset(&wp, 0, sizeof wp);
    ux_selection_start(&wp, 0);
    ux_selection_head(&wp, 6);
    we = ux_multisel_whitespace(&wp, wv, wn, "a\r\nb\r\n", UX_WS_CRLF_TO_LF, 4);
    CHECK(we && !strcmp(we, "a\nb\n"));
    free(we);

    memset(&wp, 0, sizeof wp);
    ux_selection_start(&wp, 0);
    ux_selection_head(&wp, 3);
    we = ux_multisel_whitespace(&wp, wv, wn, "a\nb", UX_WS_LF_TO_CRLF, 4);
    CHECK(we && !strcmp(we, "a\r\nb"));
    free(we);

    memset(&wp, 0, sizeof wp);
    ux_selection_start(&wp, 0);
    ux_selection_head(&wp, 6);
    we = ux_multisel_whitespace(&wp, wv, wn, "a\n\n\n\nb", UX_WS_COLLAPSE_BLANKS, 4);
    CHECK(we && !strcmp(we, "a\n\nb"));
    free(we);
    CHECK(ux_is_double_click(1000, 2, 2, 1300));
    CHECK(!ux_is_double_click(1000, 2, 2, 1700));   /* past 500 ms */
    CHECK(!ux_is_double_click(1000, 1, 2, 1100));   /* different row */
    CHECK(!ux_is_double_click(0, 2, 2, 100));       /* no previous click */

    /* hub header summary: nonzero sections only, in urgency order */
    char summary[96];
    ux_hub_count_line(1, 3, 2, summary, sizeof summary);
    CHECK(strcmp(summary, "1 awaiting input · 3 working · 2 completed") == 0);
    ux_hub_count_line(0, 0, 0, summary, sizeof summary);
    CHECK(strcmp(summary, "nothing running") == 0);
    static const char *const LABEL[][2] = { { "claude-opus-5-6", "Opus 5.6" }, { "claude-sonnet-5", "Sonnet 5" },
        { "claude-opus-4-20250514", "Opus 4" }, { "gpt-5", "gpt-5" }, { "claude-3-opus-x", "claude-3-opus-x" }, { "claude-", "claude-" } };
    for (size_t i = 0; i < sizeof LABEL / sizeof *LABEL; i++) {
        ux_model_label(LABEL[i][0], summary, sizeof summary);
        CHECK(!strcmp(summary, LABEL[i][1]));
    }

    /* Claude Code mode names parse (and unknown names are rejected) */
    CHECK(ux_mode_from_name("default") == UX_MODE_MANUAL);
    CHECK(ux_mode_from_name("manual") == UX_MODE_MANUAL);
    CHECK(ux_mode_from_name("acceptEdits") == UX_MODE_ACCEPT_EDITS);
    CHECK(ux_mode_from_name("plan") == UX_MODE_PLAN);
    CHECK(ux_mode_from_name("auto") == UX_MODE_AUTO);
    CHECK(ux_mode_from_name("dontAsk") == UX_MODE_DONT_ASK);
    CHECK(ux_mode_from_name("bypassPermissions") == UX_MODE_BYPASS);
    CHECK(ux_mode_from_name("nonsense") == -1);
    /* every mode round-trips through the wire name the TUI sends to the
     * session, so /permissions and Shift+Tab cannot drift apart */
    for (int i = 0; i < UX_MODE_COUNT; i++)
        CHECK(ux_mode_from_name(ux_mode_ipc_name((UxMode)i)) == i);
    /* every mode exposed by /config is a real UX mode */
    const char *config_modes[] = { "manual", "acceptEdits", "plan", "auto", "dontAsk", "bypassPermissions" };
    for (size_t i = 0; i < sizeof config_modes / sizeof config_modes[0]; i++)
        CHECK(ux_mode_from_name(config_modes[i]) >= 0);

    char leave[128];
    ux_settings_leave_prompt(1, leave, sizeof leave);
    CHECK(strstr(leave, "1 change?") && strstr(leave, "Enter = leave") && strstr(leave, "Esc = keep editing"));
    ux_settings_leave_prompt(3, leave, sizeof leave);
    CHECK(strstr(leave, "3 changes?"));
    ux_settings_import_summary(1, leave, sizeof leave);
    CHECK(strcmp(leave, "Imported 1 setting change") == 0);
    ux_settings_import_summary(4, leave, sizeof leave);
    CHECK(strcmp(leave, "Imported 4 setting changes") == 0);
    ux_settings_profile_label("focus", leave, sizeof leave);
    CHECK(strcmp(leave, "active: focus") == 0);
    ux_settings_profile_label("", leave, sizeof leave);
    CHECK(strcmp(leave, "active: custom") == 0);
    ux_profile_row("focus", "focus", leave, sizeof leave);
    CHECK(strcmp(leave, "focus · active") == 0);
    ux_profile_row("other", "focus", leave, sizeof leave);
    CHECK(strcmp(leave, "other") == 0);
    char help[256];
    ux_settings_key_help(help, sizeof help);
    CHECK(strstr(help, "r reset row") && strstr(help, "R reset all") && strstr(help, "p profiles"));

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

    /* Ctrl+R searches shell entries in the same history, prefix intact. */
    char *shell_hist[] = { "plain prompt", "!git status", "!make test" };
    CHECK(ux_hist_search(shell_hist, 3, 3, "git", -1) == 1);
    CHECK(ux_hist_search(shell_hist, 3, 3, "!make", -1) == 2);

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

/* corrupted, truncated, duplicated and very long history entries */
static void test_history_edges(void) {
    char path[] = "/tmp/fdx_hist_edge_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0) close(fd);

    /* special characters round-trip through the escaped line format */
    const char *special = "quote \"q\" back\\slash\nnew line\rreturn\ttab café";
    CHECK(ed_history_append(path, special) == 0);
    size_t n = 0;
    char **v = ed_history_read(path, &n);
    CHECK(n == 1);
    if (n == 1) CHECK(strcmp(v[0], special) == 0);
    for (size_t i = 0; i < n; i++) free(v[i]);
    free(v);

    /* a very long entry is kept whole */
    unlink(path);
    char *big = xmalloc(200001);
    memset(big, 'x', 200000);
    big[200000] = 0;
    CHECK(ed_history_append(path, big) == 0);
    v = ed_history_read(path, &n);
    CHECK(n == 1 && v && strlen(v[0]) == 200000);
    for (size_t i = 0; i < n; i++) free(v[i]);
    free(v);
    free(big);

    /* duplicates stay in the file; loading into the editor dedupes only
     * consecutive identical entries (the reference keeps separate rows) */
    unlink(path);
    CHECK(ed_history_append(path, "dup") == 0);
    CHECK(ed_history_append(path, "dup") == 0);
    CHECK(ed_history_append(path, "other") == 0);
    CHECK(ed_history_append(path, "dup") == 0);
    v = ed_history_read(path, &n);
    CHECK(n == 4);
    for (size_t i = 0; i < n; i++) free(v[i]);
    free(v);
    Editor e; ed_init(&e);
    CHECK(ed_history_load(&e, path) == 3);
    CHECK(e.nh == 3);
    if (e.nh == 3) {
        CHECK(strcmp(e.hist[0], "dup") == 0);
        CHECK(strcmp(e.hist[1], "other") == 0);
        CHECK(strcmp(e.hist[2], "dup") == 0);
    }
    ed_free(&e);

    /* damaged files: CRLF line endings, a truncated final write and an
     * embedded NUL are handled without injecting garbage entries */
    unlink(path);
    const char raw[] = "win\r\nsecond\\nentry\r\ntruncated-tail";
    CHECK(fs_write_file(path, raw, strlen(raw)) == 0);
    v = ed_history_read(path, &n);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(strcmp(v[0], "win") == 0);
        CHECK(strcmp(v[1], "second\nentry") == 0);
    }
    for (size_t i = 0; i < n; i++) free(v[i]);
    free(v);

    unlink(path);
    const char nuldata[] = "bad\0line\ngood\n";
    CHECK(fs_write_file(path, nuldata, sizeof nuldata - 1) == 0);
    v = ed_history_read(path, &n);
    CHECK(n == 1);
    if (n == 1) CHECK(strcmp(v[0], "good") == 0);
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
    CHECK(!strcmp(lines[0]->segs[0].text, "● "));

    /* completion colours the dot */
    conv_set_activity(c.msgs[0], NULL, "ok\nmore\nlines\nplus\nextra", ACT_DONE);
    c.msgs[0]->dirty = 1;
    n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int saw_led = 0, saw_check = 0, saw_note = 0;
    for (size_t i = 0; i < n; i++) {
        for (size_t s = 0; s < lines[i]->n; s++) {
            if (strstr(lines[i]->segs[s].text, "\u23bf")) saw_led = 1;   /* ⎿ */
            if (!strcmp(lines[i]->segs[s].text, "● ") && lines[i]->segs[s].fg == ux_color(UXC_SUCCESS)) saw_check = 1;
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

    /* grouping: consecutive calls of one tool collapse to one summary row */
    conv_clear(&c);
    for (int i = 0; i < 3; i++) {
        char sum[32];
        snprintf(sum, sizeof sum, "Read f%d.txt", i);
        Msg *m = conv_add_activity(&c, sum, "contents", ACT_DONE);
        (void)m;
    }
    n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int saw_group = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t s = 0; s < lines[i]->n; s++)
            if (strstr(lines[i]->segs[s].text, "Read 3 files")) saw_group = 1;
    CHECK(saw_group);

    /* elapsed stop-condition: elapsed stamped when running -> done */
    Conv c2; conv_init(&c2);
    Msg *m2 = conv_add_activity(&c2, "Bash(x)", NULL, ACT_RUNNING);
    conv_set_activity(m2, NULL, NULL, ACT_DONE);
    CHECK(m2->act.elapsed >= 0);
    conv_free(&c2);

    /* completing without a detail drops the transient running text, while an
     * explicit completion detail is kept */
    Msg *m3 = conv_add_activity(&c, "Bash(make)", "Waiting for the model", ACT_RUNNING);
    conv_set_activity(m3, "Ran `make`", NULL, ACT_DONE);
    CHECK(m3->act.detail == NULL);
    conv_set_activity(m3, "Ran `make`", "exit 1", ACT_FAIL);
    CHECK(m3->act.detail && strcmp(m3->act.detail, "exit 1") == 0);
    conv_clear(&c);

    /* a diff has a ground under removed and added lines */
    Msg *dm = conv_add_activity(&c, "Modified math.py", "@@ -1 +1 @@\n-    return a - b\n+    return a + b\n", ACT_DONE);
    conv_set_activity_kind(dm, ACT_DETAIL_DIFF);
    dm->dirty = 1;
    n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int saw_red = 0, saw_green = 0;
    for (size_t i = 0; i < n; i++) {
        Sb line;            /* its syntax colours cut it into segments */
        sb_init(&line);
        for (size_t s = 0; s < lines[i]->n; s++) sb_add(&line, lines[i]->segs[s].text);
        if (strstr(line.s, "-    return a - b") && lines[i]->bg == BG_REMOVED) saw_red = 1;
        if (strstr(line.s, "+    return a + b") && lines[i]->bg == BG_ADDED) saw_green = 1;
        sb_free(&line);
    }
    CHECK(saw_red);
    CHECK(saw_green);
    conv_free(&c);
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

static void test_notifications(void) {
    static const char *const NAMES[] = { "TERM", "TERM_PROGRAM", "LC_TERMINAL", "KITTY_WINDOW_ID", "GHOSTTY_RESOURCES_DIR", "TMUX" };
    char *kept[6];
    for (int i = 0; i < 6; i++) {
        kept[i] = getenv(NAMES[i]) ? strdup(getenv(NAMES[i])) : NULL;
        unsetenv(NAMES[i]);
    }
    CHECK(ux_notif_find("iterm2_with_bell") == NOTIF_ITERM2_BELL && ux_notif_find("Bell") < 0 && !strcmp(ux_notif_name(0), "auto"));
    CHECK(!ux_notif_sequence(NOTIF_AUTO, "x") && !ux_notif_sequence(NOTIF_OFF, "x"));
    static const struct { int channel; const char *name, *value, *want; } T[] = {
        { NOTIF_BELL, "TERM", "xterm", "\a" },
        { NOTIF_ITERM2_BELL, "TERM", "xterm", "\033]9;fdx: a b\a\a" },
        { NOTIF_AUTO, "LC_TERMINAL", "iTerm2", "\033]9;fdx: a b\a" },
        { NOTIF_AUTO, "TERM", "xterm-kitty", "\033]99;i=fdx:d=0;fdx\033\\\033]99;i=fdx:p=body;a b\033\\" },
        { NOTIF_AUTO, "TERM", "xterm-ghostty", "\033]777;notify;fdx;a b\a" },
        { NOTIF_AUTO, "TERM_PROGRAM", "vscode", NULL },
        { NOTIF_GHOSTTY, "TMUX", "/tmp/x", "\033Ptmux;\033\033]777;notify;fdx;a b\a\033\\" },
        { NOTIF_BELL, "TMUX", "/tmp/x", "\a" },
    };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        setenv(T[i].name, T[i].value, 1);
        char *got = ux_notif_sequence(T[i].channel, "a b");
        CHECK(T[i].want ? got && !strcmp(got, T[i].want) : !got);
        free(got);
        unsetenv(T[i].name);
    }
    char *got = ux_notif_sequence(NOTIF_GHOSTTY, "a\033]0;b\a\xc2\x9b" "c\xc3\xa9");      /* no sequence from inside */
    CHECK(got && !strcmp(got, "\033]777;notify;fdx;a ]0 b  c\xc3\xa9\a"));
    free(got);
    for (int i = 0; i < 6; i++) {
        if (kept[i]) setenv(NAMES[i], kept[i], 1);
        free(kept[i]);
    }
}

static void test_image_paths(void) {
    char out[256];
    CHECK(ux_image_path(" shot.PNG ", out, sizeof out) && !strcmp(out, "shot.PNG"));
    CHECK(ux_image_path("\"a/b/photo.jpeg\"", out, sizeof out) && !strcmp(out, "a/b/photo.jpeg"));
    CHECK(!ux_image_path("notes.txt", out, sizeof out));
    CHECK(!ux_image_path("image.png extra", out, sizeof out));
    CHECK(!ux_image_path("x.png", out, 5));
}

static void test_transient_activity(void) {
    CHECK(ux_transient_activity("Waiting for the model"));
    CHECK(ux_transient_activity("Waiting for the provider"));
    CHECK(!ux_transient_activity("Reading README.md"));
    CHECK(!ux_transient_activity(""));
    CHECK(!ux_transient_activity(NULL));
}

static void test_emoji_shortcodes(void) {
    char out[128];
    CHECK(ux_emoji_expand("plain text", out, sizeof out) == 10);
    CHECK(strcmp(out, "plain text") == 0);
    CHECK(ux_emoji_expand("hi :smile: :ROCKET: :nope:", out, sizeof out) > 0);
    CHECK(strstr(out, "😄") && strstr(out, "🚀") && strstr(out, ":nope:"));
    CHECK(ux_emoji_expand(":thumbsup:", out, 4) == -1);  /* too small */

    CHECK(ux_emoji_count() >= 10);
    CHECK(ux_emoji_glyph(0)[0] != 0);
    int rows[8];
    int matches = ux_emoji_filter("ro", rows, 8);
    CHECK(matches >= 1);
    int found_rocket = 0;
    for (int i = 0; i < matches && i < 8; i++)
        if (!strcmp(ux_emoji_code((size_t)rows[i]), "rocket")) found_rocket = 1;
    CHECK(found_rocket);
    int heart_idx = -1;
    for (size_t i = 0; i < ux_emoji_count(); i++)
        if (!strcmp(ux_emoji_code(i), "heart")) heart_idx = (int)i;
    CHECK(heart_idx >= 0);
    CHECK(strcmp(ux_emoji_description((size_t)heart_idx), "red heart") == 0);
    CHECK(strcmp(ux_emoji_category((size_t)heart_idx), "Symbols") == 0);
    CHECK(ux_emoji_filter("heart", rows, 8) >= 1);
    CHECK(ux_emoji_filter("❤", rows, 8) >= 1);   /* glyph search too */
    CHECK(ux_emoji_filter("no-such-emoji", rows, 8) == 0);
    char completed[32];
    CHECK(ux_emoji_complete("SMILE", completed, sizeof completed) == 0);
    CHECK(strcmp(completed, ":smile:") == 0);
    CHECK(ux_emoji_complete("nope", completed, sizeof completed) == -1);
}

/* /review renders the review log's findings */
static void test_review_text(void) {
    char *r = ux_review_list_text(NULL);
    CHECK(r && strstr(r, "No code-review findings"));
    free(r);
    const char *list = "{\"findings\":["
        "{\"finding_id\":\"rv-1\",\"severity\":\"high\",\"file\":\"src/a.c\",\"line\":12,\"description\":\"leak\",\"waived\":false},"
        "{\"finding_id\":\"rv-2\",\"severity\":\"low\",\"file\":\"b.c\",\"line\":3,\"description\":\"style\",\"waived\":true}],"
        "\"critical_open\":1}";
    JVal *resp = j_parse(list, strlen(list));
    r = ux_review_list_text(resp);
    CHECK(r && strstr(r, "Code-review findings (2, 1 critical open)"));
    CHECK(r && strstr(r, "rv-1") && strstr(r, "src/a.c:12") && strstr(r, "leak"));
    CHECK(r && strstr(r, "rv-2") && strstr(r, "(waived)"));
    free(r);
    const char *one = "{\"finding_id\":\"rv-1\",\"severity\":\"high\",\"file\":\"src/a.c\","
        "\"line\":12,\"description\":\"leak\",\"evidence\":\"line 12\","
        "\"suggested_correction\":\"free it\",\"waived\":false}";
    JVal *f = j_parse(one, strlen(one));
    r = ux_review_finding_text(f);
    CHECK(r && strstr(r, "Finding rv-1") && strstr(r, "evidence: line 12"));
    CHECK(r && strstr(r, "suggested: free it"));
    free(r);
    j_free(f);
    j_free(resp);
    r = ux_review_finding_text(NULL);
    CHECK(r && strstr(r, "No such finding"));
    free(r);
}
/* /statusline expands {placeholders} and leaves unknown ones literal */
static void test_statusline_format(void) {
    char *s = ux_statusline_format("{model} · {mode} · {cwd}", "m1", "plan", "~/p", "sid", "/p");
    CHECK(s && !strcmp(s, "m1 · plan · ~/p"));
    free(s);
    s = ux_statusline_format("{nope} {session}", "m", "auto", "c", "abcdef12", "/x");
    CHECK(s && !strcmp(s, "{nope} abcdef12"));
    free(s);
    s = ux_statusline_format("{project}", NULL, NULL, NULL, NULL, "/proj");
    CHECK(s && !strcmp(s, "/proj"));
    free(s);
    s = ux_statusline_format("{model}", NULL, NULL, NULL, NULL, NULL);
    CHECK(s && !strcmp(s, ""));                          /* known, no value */
    free(s);
    CHECK(ux_statusline_format(NULL, "m", "auto", "c", "s", "p") == NULL);
    CHECK(ux_statusline_is_template("{model} x") && !ux_statusline_is_template("the {branch} and the model"));
    s = ux_statusline_prompt("the branch");
    CHECK(strstr(s, "It should show this: the branch\n") && strstr(s, "~/.config/fdx/statusline.sh") && !strstr(s, "PS1"));
    free(s);
    s = ux_statusline_prompt("");
    CHECK(strstr(s, "PS1") != NULL && strstr(s, "\"statusLine\"") != NULL);
    free(s);
}
/* /notifications lists the notice stack */
static void test_toast_list_text(void) {
    UxToastStack ts;
    ux_toasts_init(&ts);
    char *t = ux_toast_list_text(&ts);
    CHECK(t && strstr(t, "No notifications"));
    free(t);
    ux_toast_push(&ts, UX_TOAST_TURN_DONE, "turn finished", 1000);
    ux_toast_push_ex(&ts, UX_TOAST_ERROR, "provider failed", "target", 1000);
    t = ux_toast_list_text(&ts);
    CHECK(t && strstr(t, "Notifications (2)"));
    CHECK(t && strstr(t, "provider failed") && strstr(t, "turn finished"));
    free(t);
    ts.overflow = 3;
    t = ux_toast_list_text(&ts);
    CHECK(t && strstr(t, "(+3 dropped)"));
    free(t);
}
/* /bug report has the description, environment and the empty sections */
static void test_bug_report_text(void) {
    char *r = ux_bug_report_text("pasting crashes", "4.0.1", "Linux 6.1 (x86_64)",
                                 "/proj", "/run", "/run/fdx.log", "anthropic", "m1", "deadbeef");
    CHECK(r && strstr(r, "# fdx bug report"));
    CHECK(r && strstr(r, "pasting crashes"));
    CHECK(r && strstr(r, "- fdx: 4.0.1") && strstr(r, "- system: Linux 6.1 (x86_64)"));
    CHECK(r && strstr(r, "- provider/model: anthropic / m1") && strstr(r, "- session: deadbeef"));
    CHECK(r && strstr(r, "## Steps to reproduce"));
    free(r);
    r = ux_bug_report_text(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    CHECK(r && strstr(r, "(describe the problem here)"));
    CHECK(r && strstr(r, "- project: (none)") && strstr(r, "- session: (none attached)"));
}
/* user keybinding specs parse into the Key fields the dispatch compares */
static void test_keybindings(void) {
    int code = 0; unsigned cp = 0;
    CHECK(ux_key_spec_parse("ctrl+g", &code, &cp) == 0 && code == CTRL_KEY('g'));
    CHECK(ux_key_spec_parse("alt+p", &code, &cp) == 0 && code == K_ALT && cp == 'p');
    CHECK(ux_key_spec_parse("esc", &code, &cp) == 0 && code == K_ESC);
    CHECK(ux_key_spec_parse("pageup", &code, &cp) == 0 && code == K_PGUP);
    CHECK(ux_key_spec_parse("space", &code, &cp) == 0 && code == K_CHAR && cp == ' ');
    CHECK(ux_key_spec_parse("z", &code, &cp) == 0 && code == K_CHAR && cp == 'z');
    CHECK(ux_key_spec_parse("ctrl+1", &code, &cp) != 0);   /* ctrl needs a letter */
    CHECK(ux_key_spec_parse("hyper+x", &code, &cp) != 0);
    CHECK(ux_key_spec_parse("", &code, &cp) != 0);
    CHECK(ux_key_spec_parse("ctrl+esc", &code, &cp) != 0); /* no modifier on named keys */

    CHECK(ux_key_action("hub") && ux_key_action("transcript") && ux_key_action("paste_yank"));
    CHECK(!ux_key_action("explode") && !ux_key_action(NULL));
    CHECK(strstr(ux_key_action_list(), "hub") != NULL);
}

/* /terminal-setup gives per-terminal advice and always the universal keys */
static void test_terminal_setup_text(void) {
    char *t = ux_terminal_setup_text("iTerm.app");
    CHECK(t && strstr(t, "iTerm2") && strstr(t, "Alt+Enter") && strstr(t, "Ctrl+J"));
    free(t);
    t = ux_terminal_setup_text("Apple_Terminal");
    CHECK(t && strstr(t, "cannot report Shift+Enter"));
    free(t);
    t = ux_terminal_setup_text("kitty");
    CHECK(t && strstr(t, "already reports Shift+Enter"));
    free(t);
    t = ux_terminal_setup_text(NULL);
    CHECK(t && strstr(t, "kitty keyboard protocol") && strstr(t, "Ctrl+J"));
    free(t);
}
/* /todos renders the checklist with a summary */
static void test_todo_list_text(void) {
    char *t = ux_todo_list_text(NULL);
    CHECK(t && strstr(t, "No tasks"));
    free(t);
    const char *js = "{\"todos\":[{\"content\":\"read code\",\"status\":\"completed\"},"
        "{\"content\":\"fix bug\",\"status\":\"in_progress\"},"
        "{\"content\":\"test\",\"status\":\"pending\"}]}";
    JVal *r = j_parse(js, strlen(js));
    t = ux_todo_list_text(r);
    CHECK(t && strstr(t, "Tasks (1/3 done, 1 in progress)"));
    CHECK(t && strstr(t, "☑ read code") && strstr(t, "◐ fix bug") && strstr(t, "☐ test"));
    free(t);
    j_free(r);
}
/* /insights builds a self-contained HTML report */
static void test_insights_html(void) {
    UxInsightSession v[2];
    memset(v, 0, sizeof v);
    snprintf(v[0].id, sizeof v[0].id, "deadbeef");
    v[0].bytes = 2048; v[0].mtime = 1700000000; v[0].errors = 3;
    snprintf(v[1].id, sizeof v[1].id, "<x>");
    v[1].bytes = 1048576; v[1].mtime = 1700000100;
    char *h = ux_insights_html(v, 2, "2026-01-02 03:04");
    CHECK(h && strstr(h, "<!doctype html>"));
    CHECK(h && strstr(h, "2 sessions") && strstr(h, "3 error lines"));
    CHECK(h && strstr(h, "deadbeef") && strstr(h, "&lt;x&gt;"));
    CHECK(h && strstr(h, "2.0 KB") && strstr(h, "1.0 MB"));
    CHECK(h && strstr(h, "Generated 2026-01-02 03:04"));
    free(h);
    h = ux_insights_html(NULL, 0, NULL);
    CHECK(h && strstr(h, "No session logs found"));
    free(h);
}
/* the help overlay scroll offset is clamped to a full last page */
static void test_help_scroll(void) {
    CHECK(ux_help_start_row(0, 10, 4) == 0);
    CHECK(ux_help_start_row(3, 10, 4) == 3);
    CHECK(ux_help_start_row(6, 10, 4) == 6);    /* last full page */
    CHECK(ux_help_start_row(99, 10, 4) == 6);   /* clamped */
    CHECK(ux_help_start_row(-5, 10, 4) == 0);
    CHECK(ux_help_start_row(3, 3, 4) == 0);     /* everything fits */
    CHECK(ux_help_start_row(3, 10, 0) == 0);    /* degenerate rows */
}

static void test_excerpt_lines(void) {
    char *t = ux_excerpt_lines("a\nb\nc\n", 2);
    CHECK(strcmp(t, "a\nb\n\u2026\n") == 0);
    free(t);
    t = ux_excerpt_lines("a\nb\n", 10);
    CHECK(strcmp(t, "a\nb\n") == 0);
    free(t);
    t = ux_excerpt_lines(NULL, 3);
    CHECK(t && !t[0]);
    free(t);
}



static void test_autocompact_parse(void) {
    int pct = -1;
    CHECK(ux_autocompact_parse("", 85, &pct) == 0 && pct == 85);
    CHECK(ux_autocompact_parse("status", 42, &pct) == 0 && pct == 42);
    CHECK(ux_autocompact_parse("on", 0, &pct) == 1 && pct == 85);
    CHECK(ux_autocompact_parse("off", 85, &pct) == 1 && pct == 0);
    CHECK(ux_autocompact_parse("60", 85, &pct) == 1 && pct == 60);
    CHECK(ux_autocompact_parse("101", 85, &pct) == -1);
    CHECK(ux_autocompact_parse("nope", 85, &pct) == -1);
}



static void test_token_counter(void) {
    char buf[80];
    CHECK(ux_estimate_tokens(0) == 0);
    CHECK(ux_estimate_tokens(4) == 1);
    CHECK(ux_estimate_tokens(5) == 2);
    ux_countdown(OP_RETRY "in 12s · attempt 2/10 · HTTP 529", 3400, buf, sizeof buf);
    CHECK(!strcmp(buf, "retrying in 9s · attempt 2/10 · HTTP 529"));
    ux_countdown(OP_WAIT "will retry in 5s · check your network", 60000, buf, sizeof buf);
    CHECK(strstr(buf, "will retry in 0s · check") != NULL);
    ux_countdown(OP_WAIT "will retry in 255s · check your network", 38000, buf, sizeof buf);
    CHECK(strstr(buf, "response · will retry in 3m 37s · check") != NULL);
    ux_countdown("retrying", 60000, buf, sizeof buf);
    CHECK(!strcmp(buf, "retrying") && op_waits(OP_RETRY) && !op_waits("Reading") && !op_waits(NULL));
    ux_token_counter(1, buf, sizeof buf);
    CHECK(strcmp(buf, "\u2193 1 token") == 0);
    ux_token_counter(999, buf, sizeof buf);
    CHECK(strcmp(buf, "\u2193 999 tokens") == 0);
    ux_token_counter(1200, buf, sizeof buf);
    CHECK(strcmp(buf, "\u2193 1.2k tokens") == 0);
}

static void test_questions_text(void) {
    char *t = ux_questions_text(
        "{\"questions\":[{\"header\":\"DB\",\"question\":\"Which?\","
        "\"options\":[{\"label\":\"pg\",\"description\":\"Postgres\"},"
        "{\"label\":\"sqlite\"}],\"multiSelect\":true}]}");
    CHECK(t && strstr(t, "DB: Which?"));
    CHECK(t && strstr(t, "1. pg - Postgres") && strstr(t, "2. sqlite"));
    CHECK(t && strstr(t, "multiple answers allowed"));
    free(t);
    CHECK(ux_questions_text("{}") == NULL);
    CHECK(ux_questions_text("not json") == NULL);
}


static void test_autocompact_slider(void) {
    CHECK(ux_autocompact_slider_count() == 8);
    CHECK(ux_autocompact_slider_pct(0) == 0 && ux_autocompact_slider_pct(7) == 95);
    CHECK(!strcmp(ux_autocompact_slider_label(0), "off"));
    CHECK(!strcmp(ux_autocompact_slider_label(5), "85% (auto)"));
    CHECK(ux_autocompact_slider_index(0) == 0);
    CHECK(ux_autocompact_slider_index(84) == 5);
    CHECK(ux_autocompact_slider_index(100) == 7);
}

static void test_goal_text(void) {
    CHECK(ux_goal_clears("clear") && ux_goal_clears("Cancel") && !ux_goal_clears("") && !ux_goal_clears("stop the leak"));
    static const struct { const char *json, *want, *not_there; } T[] = {
        { "{}", "No goal set", NULL },
        { "{\"active\":true,\"condition\":\"c\",\"seconds\":65,\"turns\":0,\"tokens\":1200}", "active: c\n1m 5s · 1.2k output tokens", "checked" },
        { "{\"active\":true,\"condition\":\"c\",\"seconds\":5,\"turns\":1,\"tokens\":0,\"reason\":\"two fail\"}", "1 turn checked", "ended" },
        { "{\"active\":false,\"condition\":\"c\",\"ended\":\"limit\",\"turns\":3}", "stop rule: c", "/goal clear" },
        { "{\"active\":false,\"condition\":\"c\",\"ended\":\"cleared\"}", "No goal set", NULL },
    };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        JVal *st = j_parse(T[i].json, strlen(T[i].json));
        char *p = ux_goal_text(st);
        if (!strstr(p, T[i].want)) fprintf(stderr, "goal %zu: %s\n", i, p);
        CHECK(strstr(p, T[i].want) && (!T[i].not_there || !strstr(p, T[i].not_there)));
        free(p);
        j_free(st);
    }
}

static void test_side_prompt(void) {
    Conv c; conv_init(&c);
    char *p = ux_side_prompt(&c, 1, "why?");
    CHECK(strstr(p, "side question") && !strstr(p, "---") && strstr(p, "\n\nwhy?"));
    free(p);
    conv_add_user(&c, "old question", NULL, 0);
    conv_add_user(&c, "make it blue", NULL, 0);
    msg_append(conv_add_agent(&c), "Done, it is blue.", 17);
    conv_add_system(&c, "a notice");
    p = ux_side_prompt(&c, 0, "test it");
    CHECK(strstr(p, "--- user ---\nmake it blue\n--- agent ---\nDone, it is blue.\n--- end ---\n\ntest it"));
    CHECK(!strstr(p, "old question") && !strstr(p, "a notice"));
    free(p);
    /* a long text is cut between characters */
    char big[6001];
    for (int i = 0; i < 6000; i += 3) memcpy(big + i, "\xe2\x82\xac", 3);
    big[6000] = 0;
    conv_add_user(&c, big, NULL, 0);
    p = ux_side_prompt(&c, 1, "?");
    CHECK(strstr(p, "\xe2\x82\xac\n[cut]"));
    free(p);
    conv_free(&c);
}

static void test_agent_rows(void) {
    const char *js = "[{\"name\":\"a\",\"status\":\"Working\",\"ran_ms\":15000,\"tokens\":24700},"
        "{\"name\":\"b\",\"status\":\"Failed\",\"ran_ms\":125000,\"ended_ms\":1000},"
        "{\"name\":\"c\",\"parent\":\"a\",\"status\":\"Working\",\"ran_ms\":1000},"
        "{\"name\":\"d\",\"parent\":\"c\",\"status\":\"Awaiting approval\",\"ran_ms\":1000},"
        "{\"name\":\"e\",\"status\":\"Completed\",\"ran_ms\":1000,\"ended_ms\":1000},"
        "{\"name\":\"f\",\"parent\":\"e\",\"status\":\"Working\",\"ran_ms\":1000}]";
    JVal *list = j_parse(js, strlen(js));
    UxAgentRow r[8];
    char buf[96], order[16] = "";
    int done;
    size_t n = ux_agent_rows(list, 1000, "", r, 8, &done);
    for (size_t i = 0; i < n; i++) strcat(order, j_as_str(j_obj_get(r[i].a, "name"), "?"));
    CHECK(!strcmp(order, "acdbf"));             /* a tree; f, whose parent is gone, stands alone */
    CHECK(done == 1);
    CHECK(r[0].below == 2 && r[2].depth == 2 && r[3].over && r[4].depth == 0);
    ux_agent_state(&r[0], 1000, buf, sizeof buf);
    CHECK(!strcmp(buf, "16s \u00b7 \u2193 24.7k tokens"));
    ux_agent_state(&r[3], 1000, buf, sizeof buf);
    CHECK(!strcmp(buf, "failed \u00b7 2m 5s"));
    ux_agent_state(&r[2], 0, buf, sizeof buf);
    CHECK(!strcmp(buf, "needs an answer \u00b7 1s"));
    CHECK(ux_agent_rows(list, 1000, "\nb\n", r, 8, &done) == 4);
    CHECK(ux_agent_rows(list, UX_AGENT_KEEP_MS, "", r, 8, &done) == 4 && done == 0);
    CHECK(ux_agent_rows(list, 0, "", r, 2, &done) == 2);
    CHECK(ux_agent_rows(NULL, 0, "", r, 8, &done) == 0);
    j_free(list);
}

int main(void) {
    test_side_prompt();
    test_questions_text();
    test_excerpt_lines();
    test_autocompact_parse();
    test_autocompact_slider();
    test_goal_text();
    test_token_counter();
    test_command_registry();
    test_emoji_shortcodes();
    test_permissions_and_modes();
    test_spinner_stateful();
    test_paste_and_history();
    test_history_browse();
    test_history_scope();
    test_history_edges();
    test_editor_readline();
    test_editor_external_handoff();
    test_keybindings();
    test_kill_ring();
    test_activity_rendering();
    test_prompt_geometry();
    test_collapse_note();
    test_hyperlinks();
    test_transient_activity();
    test_image_paths();
    test_notifications();
    test_review_text();
    test_statusline_format();
    test_toast_list_text();
    test_bug_report_text();
    test_terminal_setup_text();
    test_todo_list_text();
    test_insights_html();
    test_help_scroll();
    test_agent_rows();
    if (fails == 0) printf("test_ux: all checks passed\n");
    else printf("test_ux: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}
