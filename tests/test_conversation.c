/* fdx - tests/test_conversation.c: message model + line building. */
#include "../src/conversation.h"
#include "../src/syntax.h"
#include "../src/ux.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static int line_has(SegLine **lines, size_t n, size_t idx, const char *needle) {
    if (idx >= n) return 0;
    Sb all; sb_init(&all);
    for (size_t s = 0; s < lines[idx]->n; s++) sb_add(&all, lines[idx]->segs[s].text);
    int hit = strstr(all.s, needle) != NULL;
    sb_free(&all);
    return hit;
}

/* render one assistant message containing `md` at `width`; returns the
   joined display text (caller frees) */
static char *render_md(const char *md, int width) {
    Conv c;
    conv_init(&c);
    Msg *m = conv_add_agent(&c);
    msg_append(m, md, strlen(md));
    SegLine **lines = NULL;
    size_t total = conv_build_lines(&c, width, NULL, 0, &lines);
    Sb all; sb_init(&all);
    for (size_t i = 0; i < total; i++) {
        for (size_t s = 0; s < lines[i]->n; s++) sb_add(&all, lines[i]->segs[s].text);
        sb_addch(&all, '\n');
    }
    conv_free(&c);
    char *r = xstrdup(all.s);
    sb_free(&all);
    return r;
}

static int has(const char *hay, const char *needle) { return strstr(hay, needle) != NULL; }

/* flattened view cache: unchanged frames reuse the index, changes rebuild it,
   and one dirty message does not re-render the rest */
static void test_view_cache(void) {
    Conv c; conv_init(&c);
    for (int i = 0; i < 40; i++) {
        conv_add_activity(&c, "Read(file)", "ok", ACT_DONE);
        Msg *m = conv_add_agent(&c);
        msg_append(m, "line one\nline two", strlen("line one\nline two"));
    }
    SegLine **a = NULL, **b = NULL;
    size_t na = conv_build_lines(&c, 80, NULL, 0, &a);
    unsigned builds = c.flat_builds;
    size_t nb = conv_build_lines(&c, 80, NULL, 0, &b);
    CHECK(na == nb && na > 0);
    CHECK(a == b);                   /* unchanged: same borrowed index */
    CHECK(c.flat_builds == builds);   /* and no rebuild at all */

    /* a width change invalidates the cache; the same width reuses it */
    SegLine **w = NULL;
    conv_build_lines(&c, 60, NULL, 0, &w);
    CHECK(c.flat_builds == builds + 1);
    builds = c.flat_builds;
    SegLine **w2 = NULL;
    conv_build_lines(&c, 60, NULL, 0, &w2);
    CHECK(w == w2 && c.flat_builds == builds);

    /* transcript mode (expand_all) is a different view */
    conv_build_lines(&c, 60, NULL, 1, &w);
    CHECK(c.flat_builds == builds + 1);
    builds = c.flat_builds;

    /* one activity turning dirty re-renders only that message */
    Msg *act = c.msgs[10];            /* even index: activity */
    CHECK(act->type == MSG_ACTIVITY);
    SegLine *untouched = c.msgs[0]->cache.lines;
    conv_set_activity(act, "Read(file)", NULL, ACT_RUNNING);
    conv_build_lines(&c, 60, "\xc2\xb7", 1, &w);
    CHECK(c.flat_builds == builds + 1);
    CHECK(c.msgs[0]->cache.lines == untouched);

    /* compaction invalidates as well */
    builds = c.flat_builds;
    conv_compact(&c, 5);
    conv_build_lines(&c, 60, NULL, 1, &w);
    CHECK(c.flat_builds == builds + 1);

    conv_free(&c);
}

/* one reply renders as one block: a blank line after the prompt and between
   separate agent responses, one ● on the first paragraph, and a 2-column
   continuation for later ones */
static void test_reply_block(void) {
    Conv c; conv_init(&c);
    conv_add_user(&c, "hello", NULL, 0);
    Msg *m1 = conv_add_agent(&c);
    msg_append(m1, "First paragraph.", strlen("First paragraph."));
    Msg *m2 = conv_add_agent(&c);
    msg_append(m2, "Second paragraph.", strlen("Second paragraph."));
    SegLine **lines = NULL;
    size_t total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int user_i = -1, first_i = -1, second_i = -1;
    for (size_t i = 0; i < total; i++) {
        if (line_has(lines, total, i, "hello")) user_i = (int)i;
        if (line_has(lines, total, i, "First paragraph")) first_i = (int)i;
        if (line_has(lines, total, i, "Second paragraph")) second_i = (int)i;
    }
    CHECK(user_i >= 0 && first_i == user_i + 2);   /* exactly one blank line */
    CHECK(first_i >= 0 && second_i == first_i + 2); /* blank line between agent responses */
    CHECK(line_has(lines, total, (size_t)first_i, "\u25cf "));    /* ● */
    CHECK(!line_has(lines, total, (size_t)second_i, "\u25cf "));  /* continuation */
    conv_free(&c);
}

/* The Ctrl+O transcript view timestamps tool rows too, matching the
   reference's detailed transcript. */
static void test_transcript_timestamps(void) {
    Conv c; conv_init(&c);
    Msg *a = conv_add_agent(&c);
    msg_append(a, "reply", 5);
    a->ts = 1700000000;
    Msg *act = conv_add_activity(&c, "Read(file)", NULL, ACT_DONE);
    act->ts = 1700000060;
    conv_set_activity_expanded(act, "args: read README.md\nresult:\nHIDDEN-CONTENT");

    SegLine **lines = NULL;
    size_t total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int stamps = 0;
    int saw_hidden = 0;
    for (size_t i = 0; i < total; i++) {
        if (lines[i]->n && lines[i]->segs[0].text[0] == '[') stamps++;
        for (size_t j = 0; j < lines[i]->n; j++)
            if (strstr(lines[i]->segs[j].text, "HIDDEN-CONTENT")) saw_hidden = 1;
    }
    CHECK(stamps == 0);                    /* normal view stays compact */
    CHECK(!saw_hidden);                    /* full args/result are transcript-only */

    total = conv_build_lines(&c, 60, NULL, 1, &lines);
    stamps = 0; saw_hidden = 0;
    for (size_t i = 0; i < total; i++) {
        if (lines[i]->n && lines[i]->segs[0].text[0] == '[') stamps++;
        for (size_t j = 0; j < lines[i]->n; j++)
            if (strstr(lines[i]->segs[j].text, "HIDDEN-CONTENT")) saw_hidden = 1;
    }
    CHECK(stamps >= 1);                    /* the tool row carries the timestamp */
    CHECK(saw_hidden);                     /* the transcript expands args/result */
    CHECK(lines[0]->segs[0].text[0] != '['); /* the reply stays untimestamped */
    conv_free(&c);
}

/* Image attachments are chips with a metadata box; they never carry the
   binary into the prompt as pasted text. */
/* one line, or the text; and its place between the prompt and the answer */
static void test_thinking_folded(void) {
    Conv c;
    memset(&c, 0, sizeof c);
    conv_add_user(&c, "q", NULL, 0);
    conv_add_thinking(&c, "one\ntwo");
    Msg *m = conv_add_agent(&c);
    msg_append(m, "a", 1);
    conv_add_thinking(&c, "");
    SegLine **v;
    size_t folded = conv_build_lines(&c, 40, 0, 0, &v), marks = 0, hints = 0;
    for (size_t i = 0; i < folded; i++)
        for (size_t k = 0; k < v[i]->n; k++) {
            marks += strstr(v[i]->segs[k].text, "Thinking") != NULL;
            hints += strstr(v[i]->segs[k].text, "ctrl+o") != NULL;
        }
    CHECK(marks == 2 && hints == 1);
    CHECK(conv_build_lines(&c, 40, 0, 1, &v) == folded + 2);
    conv_free(&c);
}

static void test_image_attachment(void) {
    Attachment *a = att_new_image("7", "/tmp/shot.png", 2048);
    char ref[128];
    att_ref(ref, sizeof ref, a);
    CHECK(strstr(ref, "[Image #7 shot.png]") != NULL);
    a->expanded = 1;

    Conv ic; conv_init(&ic);
    Attachment *list[1] = { a };
    conv_add_user(&ic, "see this", list, 1);
    SegLine **img_lines = NULL;
    size_t img_total = conv_build_lines(&ic, 60, NULL, 0, &img_lines);
    int saw_name = 0, saw_notice = 0;
    for (size_t i = 0; i < img_total; i++) {
        for (size_t j = 0; j < img_lines[i]->n; j++) {
            if (strstr(img_lines[i]->segs[j].text, "shot.png")) saw_name = 1;
            if (strstr(img_lines[i]->segs[j].text, "not supported")) saw_notice = 1;
        }
    }
    CHECK(saw_name);
    CHECK(!saw_notice);          /* what the provider takes is said when it is attached */
    conv_free(&ic);
    att_free(a);
}

/* maxProseWidth: text is narrower, tables and code are not; what is drawn is drawn again */
static void test_prose_width(void) {
    const char *md = "aaaa bbbb cccc dddd eeee ffff gggg\n\n- aaaa bbbb cccc dddd eeee ffff gggg\n\n"
                     "```\naaaa bbbb cccc dddd eeee ffff gggg\n```\n\n"
                     "| aaaa bbbb cccc | dddd eeee ffff |\n|---|---|\n| x | y |\n";
    char *wide = render_md(md, 80);
    conv_look(20);
    char *o = render_md(md, 80);
    CHECK(has(o, "aaaa bbbb cccc dddd eeee ffff gggg"));         /* the code */
    CHECK(has(o, "aaaa bbbb cccc │ dddd eeee ffff"));
    int whole = 0;
    for (const char *p = o; (p = strstr(p, "aaaa bbbb cccc dddd eeee ffff gggg")); p++) whole++;
    CHECK(whole == 1);
    free(o);
    conv_look(200);
    o = render_md(md, 80);
    CHECK(!strcmp(o, wide));
    free(o);
    conv_look(0);
    free(wide);
}

/* the flattened view carries a line -> message/link map, and a message can
   override its own expansion without touching the global view mode */
/* table columns honour alignment rows and wrap long cells */
static void test_table_layout(void) {
    char *o = render_md("| h1 | h2 |\n|:---|--:|\n| x | y |", 80);
    CHECK(has(o, "┌────┬────┐"));
    CHECK(has(o, "│ h1 │ h2 │"));
    CHECK(has(o, "├────┼────┤"));
    CHECK(has(o, "│ x  │  y │"));    /* left, right */
    free(o);
    o = render_md("| header |\n| --- |\n| one two three |", 14);
    CHECK(has(o, "┌"));
    CHECK(has(o, "one two"));
    CHECK(has(o, "three"));
    int tops = 0;
    for (const char *q = o; (q = strstr(q, "┌")) != NULL; q++) tops++;
    CHECK(tops == 1);               /* one box, not one per line */
    free(o);
}

/* inline emphasis keeps its style as a segment attribute */
static void test_inline_bold(void) {
    Conv c;
    conv_init(&c);
    Msg *m = conv_add_agent(&c);
    const char *src = "**bold** *ital* _under_ plain";
    msg_append(m, src, strlen(src));
    SegLine **lines = NULL;
    size_t n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int bold = 0, ital = 0, ital2 = 0, plain = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < lines[i]->n; j++) {
            const char *t = lines[i]->segs[j].text;
            int at = lines[i]->segs[j].attr;
            if (t && strstr(t, "bold") && (at & AT_BOLD)) bold = 1;
            if (t && strstr(t, "ital") && (at & AT_ITALIC)) ital = 1;
            if (t && strstr(t, "under") && (at & AT_ITALIC)) ital2 = 1;
            if (t && strstr(t, "plain") && at == 0) plain = 1;
        }
    CHECK(bold);
    CHECK(ital);
    CHECK(ital2);
    CHECK(plain);
    conv_free(&c);
}

/* a link covers exactly its label, not the whole segment around it */
static void test_inline_link(void) {
    setenv("FDX_HYPERLINKS", "1", 1);
    Conv c;
    conv_init(&c);
    Msg *m = conv_add_agent(&c);
    const char *src = "before [link](https://example.com) after [rel](README.md) "
                      "end [t](https://example.com/t \"T\") done";
    msg_append(m, src, strlen(src));
    SegLine **lines = NULL;
    size_t n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int linked = 0, leaked = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < lines[i]->n; j++) {
            Seg *sg = &lines[i]->segs[j];
            if (!sg->link) continue;
            if (!strcmp(sg->text, "link") || !strcmp(sg->text, "t")) linked++;
            else leaked++;
            CHECK(strchr(sg->link, ' ') == NULL);   /* title is not part of the URL */
        }
    CHECK(linked == 2);
    CHECK(leaked == 0);
    conv_free(&c);
}

/* consecutive calls of one tool collapse like the reference */
static void test_tool_grouping(void) {
    Conv c;
    conv_init(&c);
    conv_add_activity(&c, "Read a.txt", "err", ACT_FAIL);
    conv_add_activity(&c, "Read b.txt", NULL, ACT_DONE);
    SegLine **lines = NULL;
    size_t n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int grouped = 0, separate = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < lines[i]->n; j++) {
            const char *t = lines[i]->segs[j].text;
            if (t && !strcmp(t, "Read 2 files") && j + 1 < lines[i]->n &&
                !strcmp(lines[i]->segs[j + 1].text, " · 1 failed")) grouped = 1;
            if (t && strstr(t, "Read a.txt")) separate = 1;
        }
    CHECK(grouped);
    CHECK(!separate);
    /* the transcript keeps the individual rows */
    n = conv_build_lines(&c, 80, NULL, 1, &lines);
    separate = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < lines[i]->n; j++)
            if (lines[i]->segs[j].text && strstr(lines[i]->segs[j].text, "(a.txt)"))
                separate = 1;
    CHECK(separate);
    conv_free(&c);
}

/* assistant text after a tool result starts a new bullet block */
static void test_agent_bullet_after_tool(void) {
    Conv c;
    conv_init(&c);
    conv_add_activity(&c, "Read a.txt", NULL, ACT_DONE);
    Msg *m = conv_add_agent(&c);
    msg_append(m, "done", 4);
    SegLine **lines = NULL;
    size_t n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int bullet = 0;
    for (size_t i = 0; i < n; i++) {
        int has_done = 0, has_bullet = 0;
        for (size_t j = 0; j < lines[i]->n; j++) {
            const char *t = lines[i]->segs[j].text;
            if (t && strstr(t, "done")) has_done = 1;
            if (t && strstr(t, "●")) has_bullet = 1;
        }
        if (has_done && has_bullet) bullet = 1;
    }
    CHECK(bullet);
    conv_free(&c);
}

/* mixed RTL/LTR markdown is isolated for display only */
static void test_bidi_isolation(void) {
    Conv c;
    conv_init(&c);
    Msg *m = conv_add_agent(&c);
    const char *src = "טקסט src/main.c ועוד";
    msg_append(m, src, strlen(src));
    SegLine **lines = NULL;
    size_t n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int isolated = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < lines[i]->n; j++)
            if (lines[i]->segs[j].text &&
                strstr(lines[i]->segs[j].text, "\xE2\x81\xA6src/main.c\xE2\x81\xA9"))
                isolated = 1;
    CHECK(isolated);
    CHECK(strcmp(m->text, src) == 0);   /* logical content untouched */
    conv_free(&c);
}

static void test_line_maps(void) {
    setenv("FDX_HYPERLINKS", "1", 1);   /* links are only embedded when the terminal supports them */
    Conv c;
    conv_init(&c);
    Msg *agent = conv_add_agent(&c);
    const char *md = "see [docs](https://example.com/page)";
    msg_append(agent, md, strlen(md));
    Msg *act = conv_add_activity(&c, "Ran(cmd)", "l1\nl2\nl3\nl4\nl5", ACT_DONE);
    SegLine **lines = NULL;
    size_t n = conv_build_lines(&c, 80, NULL, 0, &lines);
    int saw_agent = 0, saw_link = 0;
    for (size_t i = 0; i < n; i++) {
        if (conv_line_msg(&c, i) == 0) saw_agent = 1;
        const char *lnk = conv_line_link(&c, i);
        if (lnk) {
            saw_link = 1;
            CHECK(strcmp(lnk, "https://example.com/page") == 0);
        }
    }
    CHECK(saw_agent);
    CHECK(saw_link);
    CHECK(conv_line_msg(&c, n) == -1);
    CHECK(conv_line_link(&c, n) == NULL);

    size_t before = act->cache.n;
    act->force_expand = 1;
    act->dirty = 1;
    n = conv_build_lines(&c, 80, NULL, 0, &lines);
    CHECK(act->cache.n > before);
    conv_free(&c);
}

/* the generic copy action picks the richest text of a message */
static void test_copy_block(void) {
    Conv c;
    conv_init(&c);
    const char *kind = NULL;
    Msg *err = conv_add_error(&c, "boom");
    char *t = conv_copy_block(err, &kind);
    CHECK(t && !strcmp(t, "boom") && !strcmp(kind, "error"));
    free(t);
    Msg *act = conv_add_activity(&c, "Ran(cmd)", "out line", ACT_FAIL);
    act->act.detail_kind = ACT_DETAIL_DIFF;
    t = conv_copy_block(act, &kind);
    CHECK(t && !strcmp(kind, "diff") && strstr(t, "out line"));
    free(t);
    Msg *code = conv_add_agent(&c);
    const char *src = "```c\nint x;\n```";
    msg_append(code, src, strlen(src));
    t = conv_copy_block(code, &kind);
    CHECK(t && !strcmp(kind, "code"));
    free(t);
    Msg *plain = conv_add_agent(&c);
    msg_append(plain, "hello", 5);
    t = conv_copy_block(plain, &kind);
    CHECK(t && !strcmp(kind, "message"));
    free(t);
    Msg *user = conv_add_user(&c, "hi", NULL, 0);
    CHECK(conv_copy_block(user, &kind) == NULL);
    conv_free(&c);
}

static void test_sender_text(void) {
    char *t = conv_sender_text("build box", "it is red");
    CHECK(!strcmp(t, "Message from build box:\nit is red"));
    free(t);
    t = conv_sender_text("", "hi");
    CHECK(!strcmp(t, "hi"));
    free(t);
    char big[6001];
    memset(big, 'x', 6000);
    big[6000] = 0;
    t = conv_sender_text("a", big);
    CHECK(strlen(t) == 6000 + strlen("Message from a:\n"));
    free(t);
    t = conv_sender_text(NULL, NULL);
    CHECK(!strcmp(t, ""));
    free(t);
}

/* The rows as text; `~` ends a row with a ground (BG_*). */
static char *screen_of(Conv *c, int width, int expand) {
    SegLine **lines = NULL;
    size_t n = conv_build_lines(c, width, NULL, expand, &lines);
    Sb s; sb_init(&s);
    for (size_t i = 0; i < n; i++) {
        for (size_t j = 0; j < lines[i]->n; j++) sb_add(&s, lines[i]->segs[j].text);
        sb_add(&s, lines[i]->bg ? "~\n" : "\n");
    }
    return s.s ? s.s : xstrdup("");
}

static void shows(Conv *c, const char *want) {
    char *got = screen_of(c, 60, 0);
    if (strcmp(got, want)) fprintf(stderr, "--- want\n%s--- got\n%s", want, got);
    CHECK(!strcmp(got, want));
    free(got);
    conv_clear(c);
}

static void act(Conv *c, const char *summary, const char *detail, ActStatus st, ActDetailKind kind) {
    conv_add_activity(c, summary, detail, st)->act.detail_kind = kind;
}

/* the marks, the empty rows and the tools of a turn, as research/claude-code has them */
static void test_turn(void) {
    Conv c; conv_init(&c);
    conv_add_user(&c, "TOOL", NULL, 0);
    Msg *a = conv_add_agent(&c);
    msg_append(a, "I'll read it.", 13);
    act(&c, "Read README.md", NULL, ACT_DONE, ACT_DETAIL_TEXT);
    a = conv_add_agent(&c);
    msg_append(a, "One.\n\n- two\n", 12);
    conv_add_system(&c, "✻ Baked for 2s · done 8:27 AM");
    conv_add_user(&c, "a second message that needs more than one row of the screen, so it wraps", NULL, 0);
    a = conv_add_agent(&c);
    msg_append(a, "cut o", 5);
    conv_add_system(&c, "Interrupted · What should fdx do instead?");
    shows(&c, "❯ TOOL~\n\n● I'll read it.\n\n  Read 1 file\n\n● One.\n\n  - two\n\n✻ Baked for 2s · done 8:27 AM\n\n"
              "❯ a second message that needs more than one row of the~\n  screen, so it wraps~\n\n"
              "● cut o\n  ⎿  Interrupted · What should fdx do instead?\n");

    act(&c, "Searched TODO", NULL, ACT_DONE, ACT_DETAIL_TEXT);
    act(&c, "Read 2 files · a.c, b.c", NULL, ACT_DONE, ACT_DETAIL_TEXT);
    act(&c, "Listed src", NULL, ACT_DONE, ACT_DETAIL_TEXT);
    act(&c, "Read c.c", NULL, ACT_RUNNING, ACT_DETAIL_TEXT);
    shows(&c, "  Searching for 1 pattern, reading 3 files, listing 1 direc…\n");

    act(&c, "Running `sleep 6`", "an operation", ACT_RUNNING, ACT_DETAIL_TEXT);
    act(&c, "Ran `seq 5`", "1\n2\n3\n4\n… (7 more lines)\n", ACT_DONE, ACT_DETAIL_TEXT);
    act(&c, "Ran `grep x y` · exit 1", NULL, ACT_DONE, ACT_DETAIL_TEXT);
    act(&c, "Ran make · exit 2", "Error: exit 2\nno rule\n", ACT_FAIL, ACT_DETAIL_TEXT);
    shows(&c, "● Bash(sleep 6)\n  ⎿  Running…\n\n● Bash(seq 5)\n  ⎿  1\n     2\n     3\n     … +8 lines (ctrl+o to expand)\n\n"
              "● Bash(grep x y)\n  ⎿  exit 1\n\n● Bash(make)\n  ⎿  Error: exit 2\n     no rule\n");

    act(&c, "Modified a.c", "Added 1 line, removed 1 line\n@@ -9,3 +9,3 @@\n x\n-y\n+z\n w\n", ACT_DONE, ACT_DETAIL_DIFF);
    act(&c, "Created n.txt", "Wrote 2 lines to n.txt\n1 one\n2 two\n", ACT_DONE, ACT_DETAIL_TEXT);
    act(&c, "Called tracker · add", "ok", ACT_DONE, ACT_DETAIL_TEXT);
    act(&c, "Denied Execute command · make install", NULL, ACT_FAIL, ACT_DETAIL_TEXT);
    act(&c, "Denied MCP tool · srv · add · {\"a\":1}", NULL, ACT_FAIL, ACT_DETAIL_TEXT);
    shows(&c, "● Update(a.c)\n  ⎿  Added 1 line, removed 1 line\n         9  x\n        10 -y~\n        10 +z~\n        11  w\n\n"
              "● Write(n.txt)\n  ⎿  Wrote 2 lines to n.txt\n         1 one\n         2 two\n\n"
              "● tracker - add (MCP)\n  ⎿  ok\n\n● Bash(make install)\n  ⎿  Denied\n\n● srv - add (MCP)({\"a\":1})\n  ⎿  Denied\n");

    a = conv_add_agent(&c);
    msg_append(a, "cut", 3);
    conv_add_user(&c, "next", NULL, 0);
    conv_add_system(&c, FDX_QUEUED_NOTE);
    conv_add_system(&c, "Interrupted · x");
    conv_before_queued(&c);
    shows(&c, "● cut\n  ⎿  Interrupted · x\n\n❯ next~\n  ⎿  Queued · ctrl+x ctrl+s to send now\n");

    conv_add_system(&c, FDX_QUEUED_NOTE);
    conv_add_system(&c, "stays");
    conv_drop_system(&c, FDX_QUEUED_NOTE);
    shows(&c, "  ⎿  stays\n");
    conv_free(&c);
}

/* messages that wait: what comes goes above them, and they leave one by one */
static void test_queued(void) {
    Conv c; conv_init(&c);
    const char *texts[] = { "one", "two", "three" };
    for (int i = 0; i < 3; i++) {
        conv_add_user(&c, texts[i], NULL, 0);
        if (i == 1) conv_add_system(&c, "Attached x");
        conv_add_system(&c, FDX_QUEUED_NOTE);
    }
    CHECK(conv_queued(&c) == 3);
    msg_append(conv_add_agent(&c), "said", 4);
    conv_before_queued(&c);
    CHECK(c.msgs[0]->type == MSG_AGENT && !strcmp(c.msgs[1]->text, "one"));
    conv_unqueue(&c, 2, 0);                 /* the first has been read */
    CHECK(conv_queued(&c) == 2 && !strcmp(c.msgs[1]->text, "one"));
    msg_append(conv_add_agent(&c), "more", 4);
    conv_before_queued(&c);
    CHECK(!strcmp(c.msgs[1]->text, "one") && !strcmp(c.msgs[2]->text, "more") && !strcmp(c.msgs[3]->text, "two"));
    conv_unqueue(&c, 1, 1);                 /* the second goes, with what was attached to it */
    CHECK(conv_queued(&c) == 1 && c.n == 5 && !strcmp(c.msgs[3]->text, "three"));
    conv_unqueue(&c, 7, 1);
    conv_remove(&c, c.msgs[3]->id);
    CHECK(c.n == 4 && conv_queued(&c) == 1);
    conv_free(&c);
}

/* a blank line separates tool activity from the agent text after it */
static void test_blank_after_activity(void) {
    Conv c; conv_init(&c);
    conv_add_user(&c, "run it", NULL, 0);
    conv_add_activity(&c, "Ran(cmd)", "out", ACT_DONE);
    Msg *a = conv_add_agent(&c);
    msg_append(a, "Done.", strlen("Done."));
    SegLine **lines = NULL;
    size_t nlines = conv_build_lines(&c, 60, NULL, 0, &lines);
    int agent_i = -1;
    for (size_t i = 0; i < nlines; i++)
        if (line_has(lines, nlines, i, "Done.")) agent_i = (int)i;
    CHECK(agent_i > 0);
    CHECK(lines[agent_i - 1]->n == 0);   /* exactly one blank line before it */
    conv_free(&c);
}

/* the transcript export joins every expanded row, for `[` dump / `v` editor */
static void test_export_text(void) {
    Conv c; conv_init(&c);
    CHECK(conv_export_text(&c, 80) == NULL);     /* nothing to export */
    conv_add_user(&c, "run the checks", NULL, 0);
    conv_add_activity(&c, "Ran(make test)", "line one\nline two\nline three", ACT_DONE);
    Msg *a = conv_add_agent(&c);
    msg_append(a, "All green.", strlen("All green."));
    char *text = conv_export_text(&c, 80);
    CHECK(text != NULL);
    CHECK(strstr(text, "run the checks") != NULL);
    CHECK(strstr(text, "All green.") != NULL);
    CHECK(strstr(text, "Ran(make test)") != NULL);
    /* expand_all: a multi-line detail is exported in full, not collapsed */
    CHECK(strstr(text, "line one") && strstr(text, "line three") != NULL);
    CHECK(text[strlen(text) - 1] == '\n');
    free(text);
    conv_free(&c);
}

/* focus view keeps the last prompt, a tool summary, the reply and errors */
static int focus_has(SegLine **lines, size_t n, const char *needle) {
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < lines[i]->n; j++)
            if (lines[i]->segs[j].text && strstr(lines[i]->segs[j].text, needle)) return 1;
    return 0;
}

static void test_focus_view(void) {
    Conv c; conv_init(&c);
    conv_add_user(&c, "first prompt", NULL, 0);
    conv_add_activity(&c, "Read a.txt", NULL, ACT_DONE);
    Msg *a1 = conv_add_agent(&c);
    msg_append(a1, "first answer", strlen("first answer"));
    conv_add_user(&c, "second prompt", NULL, 0);
    conv_add_activity(&c, "Read b.txt", NULL, ACT_DONE);
    conv_add_activity(&c, "Ran(ls)", NULL, ACT_DONE);
    conv_add_error(&c, "boom");
    Msg *a2 = conv_add_agent(&c);
    msg_append(a2, "final answer", strlen("final answer"));

    Conv f; conv_init(&f);
    conv_focus_view(&c, &f);
    SegLine **lines = NULL;
    size_t n = conv_build_lines(&f, 80, NULL, 0, &lines);
    CHECK(focus_has(lines, n, "second prompt"));
    CHECK(focus_has(lines, n, "2 tool calls: Read 1, Ran 1"));
    CHECK(focus_has(lines, n, "final answer"));
    CHECK(focus_has(lines, n, "boom"));
    CHECK(!focus_has(lines, n, "first prompt"));
    CHECK(!focus_has(lines, n, "first answer"));
    conv_free(&f);
}
/* /recap summarizes counts, tools and the latest prompts */
static void test_recap_text(void) {
    Conv c; conv_init(&c);
    char *r = conv_recap_text(&c);
    CHECK(r && strstr(r, "Nothing to recap"));
    free(r);
    conv_add_user(&c, "first prompt", NULL, 0);
    conv_add_activity(&c, "Read a.txt", NULL, ACT_DONE);
    conv_add_activity(&c, "Read b.txt", NULL, ACT_DONE);
    conv_add_activity(&c, "Ran(ls)", NULL, ACT_DONE);
    Msg *a = conv_add_agent(&c);
    msg_append(a, "done", 4);
    conv_add_error(&c, "boom");
    conv_add_user(&c, "second prompt\nwith a second line", NULL, 0);
    r = conv_recap_text(&c);
    CHECK(r && strstr(r, "Recap · 7 messages"));
    CHECK(r && strstr(r, "user 2") && strstr(r, "agent 1") &&
          strstr(r, "tools 3") && strstr(r, "errors 1"));
    CHECK(r && strstr(r, "Read 2") && strstr(r, "Ran 1"));
    CHECK(r && strstr(r, "- first prompt") && strstr(r, "- second prompt"));
    CHECK(r && !strstr(r, "with a second line"));   /* prompts stay one line */
    free(r);
    conv_free(&c);
}

static void test_nth_agent_reply(void) {
    Conv c; conv_init(&c);
    conv_add_user(&c, "question", NULL, 0);
    Msg *first = conv_add_agent(&c);
    msg_append(first, "first", strlen("first"));
    conv_add_activity(&c, "tool", NULL, ACT_DONE);
    Msg *empty = conv_add_agent(&c);
    (void)empty;
    Msg *second = conv_add_agent(&c);
    msg_append(second, "second", strlen("second"));

    CHECK(conv_nth_agent_reply(&c, 1) == second);
    CHECK(conv_nth_agent_reply(&c, 2) == first);   /* the empty reply is skipped */
    CHECK(conv_nth_agent_reply(&c, 3) == NULL);
    CHECK(conv_nth_agent_reply(&c, 0) == NULL);
    conv_free(&c);
}

/* No character of an answer shows that the next one makes disappear. */
static void test_arriving_text(void) {
    static const char SAID[] =
        "# Two `names`\n\nThe **bold _part_** calls `subtotal()` and *then* [the guide](https://example.com/a_b).\n\n"
        "- first `one two`\n- **second** thing\n\n"
        "| Name | What it does |\n|---|:--|\n| `subtotal` | adds **all** |\n| `tax` | the rest |\n\n"
        "```c\nint a = 1;\n```\n\nThe end of `it`.\n";
    char part[sizeof SAID];
    for (size_t len = 1; len < sizeof SAID; len++) {
        if (((unsigned char)SAID[len] & 0xC0) == 0x80) continue;
        memcpy(part, SAID, len);
        part[len] = 0;
        Conv c; conv_init(&c);
        Msg *m = conv_add_agent(&c);
        msg_append(m, part, len);
        msg_set_open(m, 1);
        char *shown = conv_export_text(&c, 60);
        if (shown && (strpbrk(shown, "`|") || strstr(shown, "**") || strstr(shown, "](") || strstr(shown, "---")))
            printf("after %zu: %s\n", len, shown);
        CHECK(!shown || (!strpbrk(shown, "`|") && !strstr(shown, "**") && !strstr(shown, "](") && !strstr(shown, "---")));
        if (strstr(part, "| the rest |\n")) CHECK(shown && strstr(shown, "│ tax "));
        free(shown);
        msg_set_open(m, 0);                         /* and the end is as if it had come at once */
        char *end = conv_export_text(&c, 60), *once = render_md(part, 60);
        CHECK(end && once && !strcmp(end, once));
        free(end);
        free(once);
        conv_free(&c);
    }
    /* what is meant as it stands comes back when the text is whole */
    Conv c; conv_init(&c);
    Msg *m = conv_add_agent(&c);
    msg_append(m, "a ` b", 5);
    msg_set_open(m, 1);
    msg_set_open(m, 0);
    char *t = conv_export_text(&c, 60);
    CHECK(t && strstr(t, "a ` b"));
    free(t);
    conv_free(&c);
}

static void test_command_row(void) {
    Conv c; conv_init(&c);
    Msg *a = conv_add_agent(&c);
    msg_append(a, "done", 4);
    conv_add_system(&c, FDX_COMMAND_ROW "compact the plan\nCompacted.");
    conv_add_system(&c, FDX_COMMAND_ROW "goal");
    conv_add_system(&c, "No goal set\n");
    static const char *const ROWS[] = { "● done", "", "❯ /compact the plan", "  ⎿  Compacted.", "", "❯ /goal", "  ⎿  No goal set" };
    SegLine **lines = NULL;
    size_t n = conv_build_lines(&c, 60, NULL, 0, &lines);
    CHECK(n == sizeof ROWS / sizeof *ROWS);
    for (size_t i = 0; i < n && i < sizeof ROWS / sizeof *ROWS; i++) {
        Sb b; sb_init(&b);
        for (size_t k = 0; k < lines[i]->n; k++) sb_add(&b, lines[i]->segs[k].text);
        CHECK(!strcmp(b.s ? b.s : "", ROWS[i]));
        CHECK((lines[i]->bg == BG_USER) == !strncmp(ROWS[i], "❯", 3));
        sb_free(&b);
    }
    conv_free(&c);
}

/* one letter for the colour of each byte of a line */
static const char *inks(const char *lang, const char *line, int *state) {
    static char out[200];
    uint8_t ink[200] = { 0 };
    size_t n = strlen(line);
    if (!syntax_ink(lang, line, n, state, ink)) return "unknown";
    for (size_t i = 0; i < n; i++)
        out[i] = ink[i] == FG_DEFAULT ? '.' : ink[i] == FG_GRAY ? 'c' : ink[i] == ux_syntax_color(UX_SYN_WORD) ? 'w'
               : ink[i] == ux_syntax_color(UX_SYN_TEXT) ? 't' : ink[i] == ux_syntax_color(UX_SYN_NUMBER) ? 'n' : 'f';
    out[n] = 0;
    return out;
}

static void test_syntax(void) {
    static const struct { const char *lang, *line, *want; } ONE[] = {
        { "c", "int f(char c) { return 'x' + 12; } // end", "www.f.wwww......wwwwww.ttt...nn....cccccc" },
        { "src/a.py", "def f(a): return \"#no\"  # yes", "www.f.....wwwwww.ttttt..ccccc" },
        { "js", "console.log(\"a\\\"b\");", "........fff.tttttt.." },
        { "json", "{\"a\": true, \"b\": 1.5}", ".fff..wwww..fff..nnn." },
        { "rust", "fn f<'a>(c: 'x')", "ww..........ttt." },
        { "SQL", "SELECT x FROM t -- c", "wwwwww...wwww...cccc" },
        { "bash", "echo ${#x} \"y", "wwww.......tt" },
        { "nothing", "int x", "unknown" }, { "", "int x", "unknown" }, { "/a.b/c", "int x", "www.." },
        { "c", "'", "t" }, { "c", "\"\\", "tt" },
    };
    for (size_t i = 0; i < sizeof ONE / sizeof *ONE; i++) {
        int state = 0;
        const char *got = inks(ONE[i].lang, ONE[i].line, &state);
        if (strcmp(got, ONE[i].want)) printf("%s\n%s\n%s\n", ONE[i].line, got, ONE[i].want);
        CHECK(!strcmp(got, ONE[i].want));
    }
    int state = 0;                              /* over several lines */
    CHECK(!strcmp(inks("c", "a /* b", &state), "..cccc") && !strcmp(inks("c", "int", &state), "ccc"));
    CHECK(!strcmp(inks("c", "x */ int", &state), "cccc.www") && !state);
    CHECK(!strcmp(inks("py", "\"\"\"a", &state), "tttt") && !strcmp(inks("py", "if\"\"\" if", &state), "ttttt.ww") && !state);

    /* a block of code in an answer: the same text, more colours; and none when they are off */
    for (int on = 1; on >= 0; on--) {
        syntax_enable(on);
        Conv c; conv_init(&c);
        Msg *a = conv_add_agent(&c);
        const char *said = "```c\nreturn 12345678901234567890;\n```";
        msg_append(a, said, strlen(said));
        SegLine **lines = NULL;
        size_t n = conv_build_lines(&c, 20, NULL, 0, &lines), most = 0;
        CHECK(n == 2);
        for (size_t i = 0; i < n; i++) if (lines[i]->n > most) most = lines[i]->n;
        CHECK(on ? most >= 4 : most == 2);
        n = conv_build_lines(&c, 60, NULL, 0, &lines);
        CHECK(n == 1);
        Sb b; sb_init(&b);
        for (size_t k = 0; n && k < lines[0]->n; k++) sb_add(&b, lines[0]->segs[k].text);
        CHECK(!strcmp(b.s, "● return 12345678901234567890;"));
        sb_free(&b);
        conv_free(&c);
    }
    syntax_enable(1);
}

int main(void) {
    test_arriving_text();
    test_command_row();
    test_syntax();
    test_reply_block();
    test_sender_text();
    test_queued();
    test_blank_after_activity();
    test_turn();
    test_transcript_timestamps();
    test_thinking_folded();
    test_image_attachment();
    test_export_text();
    test_focus_view();
    test_recap_text();
    test_nth_agent_reply();
    Conv c;
    conv_init(&c);

    conv_add_system(&c, "welcome");
    conv_add_user(&c, "Add authentication to the app", NULL, 0);
    Msg *agent = conv_add_agent(&c);
    msg_append(agent, "I'll inspect the project and implement JWT authentication.", strlen("I'll inspect the project and implement JWT authentication."));
    Msg *act = conv_add_activity(&c, "Read 2 files · main.c, server.c", NULL, ACT_DONE);
    (void)act;

    SegLine **lines = NULL;
    size_t total = conv_build_lines(&c, 60, NULL, 0, &lines);
    CHECK(total >= 4);
    CHECK(line_has(lines, total, 0, "welcome"));
    CHECK(line_has(lines, total, 2, "Add authentication"));
    int found_agent = 0, found_act = 0;
    for (size_t i = 0; i < total; i++) {
        if (line_has(lines, total, i, "JWT") && line_has(lines, total, i, "\u25cf ")) found_agent = 1;
        if (line_has(lines, total, i, "Read 2 files") && !line_has(lines, total, i, "\u25cf")) found_act = 1;
    }
    CHECK(found_agent);
    CHECK(found_act);

    /* activity status update flows into cache */
    conv_set_activity(act, "Read 2 files · main.c, server.c", NULL, ACT_FAIL);
    lines = NULL;
    total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int found_fail = 0;
    for (size_t i = 0; i < total; i++)
        if (line_has(lines, total, i, "Read 2 files") && line_has(lines, total, i, "1 failed")) found_fail = 1;
    CHECK(found_fail);

    /* attachments render as compact refs and expand on toggle */
    Attachment *at = att_new("1", "Error: cannot connect\nat db.js:24\n");
    Msg *um = conv_add_user(&c, "fix this", NULL, 0);
    um->atts = xrealloc(um->atts, sizeof *um->atts);
    um->atts[0] = at;
    um->natt = 1;
    total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int found_ref = 0;
    for (size_t i = 0; i < total; i++)
        if (line_has(lines, total, i, "[Pasted text #1 +2 lines]")) found_ref = 1;
    CHECK(found_ref);

    at->expanded = 1;
    um->dirty = 1;
    total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int found_box = 0;
    for (size_t i = 0; i < total; i++)
        if (line_has(lines, total, i, "Error: cannot connect")) found_box = 1;
    CHECK(found_box);

    /* streaming append marks dirty and shows new content */
    msg_append(agent, " Additional details.", strlen(" Additional details."));
    total = conv_build_lines(&c, 60, NULL, 0, &lines);
    int found_more = 0;
    for (size_t i = 0; i < total; i++)
        if (line_has(lines, total, i, "Additional details")) found_more = 1;
    CHECK(found_more);

    /* compaction keeps last N */
    conv_compact(&c, 3);
    CHECK(c.n <= 3);

    conv_free(&c);
    att_free(at);

    /* ---- truncation (session rewind) keeps the prefix, drops the tail ---- */
    {
        Conv tc;
        conv_init(&tc);
        conv_add_user(&tc, "one", NULL, 0);
        Msg *a2 = conv_add_agent(&tc);
        msg_append(a2, "two", 3);
        conv_add_user(&tc, "three", NULL, 0);
        CHECK(tc.n == 3);
        conv_truncate(&tc, 1);
        CHECK(tc.n == 1);
        CHECK(tc.msgs[0]->type == MSG_USER);
        conv_truncate(&tc, 5);          /* no-op when keep >= n */
        CHECK(tc.n == 1);
        conv_free(&tc);
    }

    /* ---- markdown rendering of assistant messages ---- */
    {
        /* heading: marker stripped, first line keeps the ● prefix, later
           blocks use the 2-space indent */
        char *o = render_md("# Mock heading\n\nbody text", 80);
        CHECK(has(o, "● Mock heading\n"));
        CHECK(!has(o, "# Mock heading"));
        CHECK(has(o, "\n  body text\n"));
        free(o);
    }
    {
        /* inline markers: bold/italic/code/underscore stripped, link → label */
        char *o = render_md("A **bold**, *italic*, `code`, [link](https://x.test) and __u__ _i_.", 80);
        CHECK(has(o, "A bold, italic, code, link and u i."));
        free(o);
        static const char *const PLAIN[] = { "Cron 0 5 * * * runs", "2 * 3 * 4", "a ** b ** c", "x _ y _ z", "p __ q __ r", "*a * b", "**a ** b", "_a _ b" };
        for (size_t i = 0; i < sizeof PLAIN / sizeof *PLAIN; i++) {     /* a blank inside: no marker */
            o = render_md(PLAIN[i], 80);
            CHECK(has(o, PLAIN[i]));
            free(o);
        }
        o = render_md("0 5 * * * is *each* day at **five** and 2 * 3", 80);
        CHECK(has(o, "0 5 * * * is each day at five and 2 * 3"));
        CHECK(!has(o, "**"));
        CHECK(!has(o, "`"));
        CHECK(!has(o, "]("));
        free(o);
    }
    {
        /* with OSC 8 enabled the label keeps its URL on the segment */
        setenv("FDX_HYPERLINKS", "1", 1);
        Conv c; conv_init(&c);
        Msg *m = conv_add_agent(&c);
        msg_append(m, "see [the docs](https://example.test/x)", 38);
        SegLine **lines = NULL;
        size_t total = conv_build_lines(&c, 80, NULL, 0, &lines);
        int found = 0;
        for (size_t i = 0; i < total; i++)
            for (size_t j = 0; j < lines[i]->n; j++)
                if (strstr(lines[i]->segs[j].text, "the docs") &&
                    lines[i]->segs[j].link &&
                    !strcmp(lines[i]->segs[j].link, "https://example.test/x"))
                    found = 1;
        CHECK(found);
        conv_free(&c);
        unsetenv("FDX_HYPERLINKS");
    }
    {
        /* bullet + numbered lists; nested bullets 2 columns deeper */
        char *o = render_md("- one\n- two\n  - nested\n\n1. first\n2. second", 80);
        CHECK(has(o, "● - one\n"));
        CHECK(has(o, "\n  - two\n"));
        CHECK(has(o, "\n    - nested\n"));
        CHECK(has(o, "\n  1. first\n"));
        CHECK(has(o, "\n  2. second\n"));
        free(o);
    }
    {
        /* no row between a sentence and the list right under it */
        char *o = render_md("Here is:\n- one\n\nMore:\n\n- two", 80);
        CHECK(has(o, "● Here is:\n  - one\n\n  More:\n\n  - two\n"));
        free(o);
    }
    {
        /* block quote gets the ▎ bar, not the raw > */
        char *o = render_md("> A block quote with some text.", 80);
        CHECK(has(o, "● ▎ A block quote with some text.\n"));
        CHECK(!has(o, "> A block"));
        free(o);
    }
    {
        /* fenced code: fences dropped, 2-space indent plus own indentation */
        /* an image keeps its alt and source, like the reference */
        char *img = render_md("![alt text](https://example.com/pic.png)", 80);
        CHECK(has(img, "alt text (https://example.com/pic.png)"));
        free(img);
        /* autolinks drop the angle brackets; titled links show url + title */
        img = render_md("see <https://example.com/x> now", 80);
        CHECK(has(img, "see https://example.com/x now"));
        CHECK(!has(img, "<https"));
        free(img);
        img = render_md("[doc](docs/a.md \"Read me\")", 80);
        CHECK(has(img, "doc (docs/a.md) (\"Read me\")"));
        free(img);
        img = render_md("[web](https://example.com \"Web title\")", 80);
        CHECK(has(img, "web (https://example.com) (\"Web title\")"));
        free(img);
        /* entities: only &nbsp; becomes a space, like the reference */
        char *ent = render_md("a&nbsp;b &amp; c", 80);
        CHECK(has(ent, "a b &amp; c"));
        free(ent);
        /* raw HTML keeps its lines and indentation (not joined) */
        char *raw = render_md("<div>\n  <p>hi <b>there</b></p>\n</div>", 80);
        CHECK(has(raw, "<div>\n"));
        CHECK(has(raw, "    <p>hi <b>there</b></p>\n"));
        CHECK(has(raw, "  </div>"));
        CHECK(!has(raw, "<div> <p>"));
        free(raw);
        /* blockquotes keep line structure, nesting and inner constructs */
        char *bq = render_md("> one\n> two", 80);
        CHECK(has(bq, "● ▎ one\n"));
        CHECK(has(bq, "\n  ▎ two\n"));
        free(bq);
        bq = render_md("> outer\n> > nested", 80);
        CHECK(has(bq, "▎ outer"));
        CHECK(has(bq, "▎ ▎ nested"));
        free(bq);
        bq = render_md("> # head\n> ```c\n> int x;\n> ```", 80);
        CHECK(has(bq, "▎ head"));
        CHECK(has(bq, "▎ int x;"));
        CHECK(!has(bq, "```"));
        free(bq);
        /* list items keep continuation rows; fences and quotes normalize */
        char *ls = render_md("- outer\n  continuation\n  - nested", 80);
        CHECK(has(ls, "● - outer\n"));
        CHECK(has(ls, "\n    continuation\n"));
        CHECK(has(ls, "\n    - nested\n"));
        free(ls);
        ls = render_md("1. item\n   ```c\n   int x;\n   ```", 80);
        CHECK(has(ls, "1. item"));
        CHECK(has(ls, "int x;"));
        CHECK(!has(ls, "```"));
        free(ls);
        ls = render_md("- item\n  > quoted", 80);
        CHECK(has(ls, "▎ quoted"));
        free(ls);
        /* setext headings are headings, not text plus a rule */
        char *st = render_md("Title\n=====\n\nSub\n---", 80);
        CHECK(has(st, "● Title\n"));
        CHECK(has(st, "  Sub\n"));
        CHECK(!has(st, "====="));
        CHECK(!has(st, "─"));
        free(st);
        st = render_md("## H2 ##", 80);
        CHECK(has(st, "H2"));
        CHECK(!has(st, "##"));
        free(st);
        /* every line end of the model starts a new line, marked or not */
        char *hb = render_md("one  \ntwo\nthree\\\nfour", 80);
        CHECK(has(hb, "● one\n"));
        CHECK(has(hb, "  two\n  three\n"));
        CHECK(!has(hb, "\\"));
        CHECK(has(hb, "  four\n"));
        free(hb);
        /* emphasis runs over a line end; a long line still wraps */
        hb = render_md("a **bold\nstill** end\nlast", 80);
        CHECK(has(hb, "● a bold\n  still end\n  last\n"));
        free(hb);
        hb = render_md("one two three four five six seven\nnext", 20);
        CHECK(has(hb, "● one two three") && !has(hb, "three four five"));
        CHECK(has(hb, "\n  next\n"));
        free(hb);
        /* the text behind a notice belongs to the transcript view */
        Conv nc; conv_init(&nc);
        msg_set_detail(conv_add_system(&nc, "Compacted."), "THE-SUMMARY");
        SegLine **nl;
        size_t nn = conv_build_lines(&nc, 80, NULL, 0, &nl);
        CHECK(nn == 1);
        nn = conv_build_lines(&nc, 80, NULL, 1, &nl);
        CHECK(nn == 2);
        conv_free(&nc);
        /* thematic breaks are a short literal rule, like the reference */
        char *hr = render_md("above\n\n---\n\nbelow", 80);
        CHECK(has(hr, "  ---\n"));
        CHECK(!has(hr, "────"));
        free(hr);
        /* a pipe line without a delimiter row is text, not a table */
        char *pt = render_md("| not | a table |", 80);
        CHECK(!has(pt, "┌"));
        CHECK(has(pt, "not"));
        free(pt);
        /* an escaped delimiter never closes emphasis */
        char *es = render_md("\\**bold?\\** and `a\\*b`", 80);
        CHECK(has(es, "*bold?*"));
        CHECK(!has(es, "\\*bold"));
        CHECK(has(es, "a\\*b"));     /* code spans keep the backslash */
        free(es);
        /* An ATX heading wins over setext; --- stays a rule. */
        st = render_md("# Title\n---", 80);
        CHECK(has(st, "Title"));
        CHECK(has(st, "---"));
        free(st);
        /* Indented code is not a setext paragraph; --- stays a rule. */
        st = render_md("    code\n---", 80);
        CHECK(has(st, "code"));
        CHECK(has(st, "---"));
        free(st);
        char *o = render_md("```c\nint main(void) {\n    return 0;\n}\n```", 80);
        CHECK(has(o, "● int main(void) {\n"));
        CHECK(has(o, "\n      return 0;\n"));
        CHECK(has(o, "\n  }\n"));
        CHECK(!has(o, "```"));
        free(o);
    }
    {
        /* pipe table becomes a padded box-drawing table */
        char *o = render_md("| col a | col b |\n|---|---|\n| 1 | 2 |", 80);
        CHECK(has(o, "● ┌───────┬───────┐\n"));
        CHECK(has(o, "\n  │ col a │ col b │\n"));
        CHECK(has(o, "\n  ├───────┼───────┤\n"));
        CHECK(has(o, "\n  │ 1     │ 2     │\n"));
        CHECK(has(o, "\n  └───────┴───────┘\n"));
        CHECK(!has(o, "| col a"));
        free(o);
    }
    {
        /* the full capture-50 sample renders exactly like the reference */
        const char *src =
            "# Mock heading\n\n"
            "A paragraph with **bold**, *italic*, `inline code` and a [link](https://example.com).\n\n"
            "A list\n\n"
            "1. first item\n2. second item\n   - nested bullet\n   - another bullet\n\n"
            "> A block quote with some text.\n\n"
            "```c\nint main(void) {\n    return 0;\n}\n```\n\n"
            "| col a | col b |\n|---|---|\n| 1 | 2 |\n";
        const char *want =
            "● Mock heading\n"
            "\n"
            "  A paragraph with bold, italic, inline code and a link.\n"
            "\n"
            "  A list\n"
            "\n"
            "  1. first item\n"
            "  2. second item\n"
            "     - nested bullet\n"
            "     - another bullet\n"
            "\n"
            "  ▎ A block quote with some text.\n"
            "\n"
            "  int main(void) {\n"
            "      return 0;\n"
            "  }\n"
            "\n"
            "  ┌───────┬───────┐\n"
            "  │ col a │ col b │\n"
            "  ├───────┼───────┤\n"
            "  │ 1     │ 2     │\n"
            "  └───────┴───────┘\n";
        char *o = render_md(src, 100);
        if (!has(o, want)) fprintf(stderr, "markdown sample mismatch:\n--- got ---\n%s--- want ---\n%s", o, want);
        CHECK(has(o, want));
        free(o);
    }
    test_view_cache();
    test_line_maps();
    test_bidi_isolation();
    test_inline_bold();
    test_inline_link();
    test_tool_grouping();
    test_agent_bullet_after_tool();
    test_table_layout();
    test_prose_width();
    test_copy_block();
    if (fails == 0) { printf("test_conversation: OK\n"); return 0; }
    return 1;
}
