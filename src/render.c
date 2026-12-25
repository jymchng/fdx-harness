/* fdx - render.c: single-column UI composition (Claude Code-style layout).
 * Screens: header / status row / scrollable conversation / input / footer,
 * plus the Agents Hub, Approval, Change Review, New Agent, Help overlay and
 * Transcript viewer states. The terminal backend paints from cell buffers,
 * so full-screen recomposition is cheap (flicker-free diff flip). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "syntax.h"
#include "agent/effort.h"
#include "render.h"
#include "app.h"
#include "plugin_panel.h"
#include "agent/mcp_http.h"
#include "form.h"
#include "term.h"
#include "conversation.h"
#include "diffutil.h"
#include "util.h"
#include "trust.h"
#include "version.h"
#include "cmdtext.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <stdio.h>
#include <time.h>

static void put_right(int y, const char *s, int fg, int attr) {
    int w = str_disp_width(s);
    int x = term_w() - w;
    if (x < 0) x = 0;
    put_text(x, y, s, fg, attr, term_w() - x);
}

/* full-width horizontal rule framing the input (Claude Code `─` separator) */
static void draw_rule_colored(int y, int fg) {
    if (y < 0 || y >= term_h()) return;
    int W = term_w();
    for (int x = 0; x < W; x++) put_cell(x, y, 0x2500, fg, 0);
}

static void draw_rule(int y) { draw_rule_colored(y, FG_GRAY); }

/* rule with a scroll badge embedded at the left, as Claude Code draws it:
 * `─── ↑ N more ───…` (top) / `─── ↓ N more ───…` (bottom) */
static void draw_rule_more_color(int y, const char *label, int fg) {
    draw_rule_colored(y, fg);
    char left[64];
    snprintf(left, sizeof left, "─── %s ", label);
    put_text(0, y, left, fg, 0, term_w());
}

static void draw_rule_more(int y, const char *label) {
    draw_rule_more_color(y, label, FG_GRAY);
}

/* working status for the current session (drives spinner + status row) */
/* One row of the conversation, with its ground up to the edge. */
static void draw_segline(const SegLine *l, int x, int y, int W) {
    uint32_t ground = ux_ground(l->bg);
    int at = x;
    for (size_t s = 0; s < l->n && at < W; s++) {
        put_text_link(at, y, l->segs[s].text, l->segs[s].fg, l->segs[s].attr, W - at, l->segs[s].link);
        at += str_disp_width(l->segs[s].text);
    }
    if (!ground || y < 0 || y >= term_h()) return;
    Cell *row = term_back_buffer() + y * term_w();
    for (int i = x + l->bg_from; i < W; i++) row[i].xbg = ground;
}

static int session_working(App *ap) {
    if (ap->shell_busy) return 1;
    if (!ap->cur) return 0;
    return ap->cur->status == AG_WORKING || ap->cur->status == AG_WAITING;
}

/* ---- header ----
 * As in Claude Code: an empty row, the logo with three lines beside it, an
 * empty row. A narrow window has the lines alone. */
static const char *FDX_LOGO[3] = {
    " ▟██████▙",
    " █  ✻   █",
    " ▜██████▛",
};

static int hub_rank(AgentStatus s);
/* Bytes of `s` that fit into maxw columns, up to the end of a word */
static int wrap_cut(const char *s, int maxw) {
    size_t i = 0, len = strlen(s), cut = 0;
    int w = 0;
    while (i < len) {
        int cw;
        utf8_next(s, len, &i, &cw);
        if ((w += cw) > maxw) return (int)(cut ? cut : i);
        if (!s[i] || s[i] == ' ') cut = i;
    }
    return (int)len;
}

static int wrapped_rows(const char *s, int maxw) {
    int rows = 0;
    while (*s) {
        s += wrap_cut(s, maxw);
        while (*s == ' ') s++;
        rows++;
    }
    return rows;
}

static int put_wrapped(int x, int y, const char *s, int fg, int attr, int maxw) {
    while (*s) {
        int cut = wrap_cut(s, maxw);
        char *row = xstrndup(s, (size_t)cut);
        put_text(x, y++, row, fg, attr, maxw);
        free(row);
        s += cut;
        while (*s == ' ') s++;
    }
    return y;
}
static int is_hub(const App *ap) { return ap->state == ST_AGENTS_HUB || (ap->state == ST_NEW_AGENT && !ap->opening); }
/* the conversation, also while its session is still starting */
static int is_talk(const App *ap) { return ap->state == ST_CONVERSATION || (ap->state == ST_NEW_AGENT && ap->opening); }

/* "2 awaiting input · 1 completed" */
static void hub_count_text(App *ap, char *out, size_t n) {
    int count[4] = { 0 };
    for (size_t i = 0; i < ap->nsess; i++)
        if (!app_session_blank(ap, ap->sess[i])) count[hub_rank(ap->sess[i]->status)]++;
    ux_hub_count_line(count[0], count[1], count[3], out, n);
}

/* How the requests are paid */
static const char *header_billing(const App *ap, const char *provider) {
    if (!strcmp(provider, "mock")) return ap->cfg.login == LOGIN_NONE ? "Not logged in" : "no provider";
    const char *key = getenv("CODEX_API_KEY");
    return !strcmp(provider, "chatgpt") && !(key && *key) ? "ChatGPT subscription" : "API Usage Billing";
}

#define HEADER_MAX 7
/* The details of a session need the room of a small screen */
static int header_little(const App *ap) { return is_hub(ap) && ap->hub_details && term_h() < 22; }

static int header_lines(App *ap, SegLine *out, int max) {
    int W = term_w(), hub = is_hub(ap), n = 0, nt = 0, logo = W >= (hub ? 70 : 50);
    char text[4][400], model[160], prov[FDX_PROVIDER_ID_MAX];
    const char *id = ap->cfg.default_model;
    cmdtext_model_split(&ap->cfg, !hub && ap->cur && ap->cur->model[0] ? ap->cur->model : id, prov, sizeof prov, &id);
    int simulated = !strcmp(prov, "mock");
    ux_model_label(simulated ? ap->cfg.login == LOGIN_NONE ? "No model" : "Simulated model" : id, model, sizeof model);
    snprintf(text[nt++], sizeof text[0], "fdx v%s", FDX_VERSION);
    if (hub) {
        const TuiSession *t = ap->cur;
        char effort[32] = "";
        if (t && t->effort[0] && strcmp(t->effort, "auto") && (!t->model[0] || strstr(t->model, id)))
            snprintf(effort, sizeof effort, " · %.15s effort", t->effort);
        else if (!simulated && (!t || !t->effort_known)) {              /* no session has said it yet */
            EffortAsk ask = { .cfg = &ap->cfg, .url = ap->cfg.provider_base_url, .model = id, .openai = strcmp(prov, "anthropic") != 0 };
            EffortTerms terms;
            effort_terms(&ask, &terms);
            if (terms.levels && terms.level) snprintf(effort, sizeof effort, " · %s effort", effort_name(terms.level));
        }
        if (W >= 50) snprintf(text[nt++], sizeof text[0], "New sessions: %s%s · %s", model, effort, ap->root_label);
        else {
            snprintf(text[nt++], sizeof text[0], "New sessions: %s", model);
            snprintf(text[nt++], sizeof text[0], "%s", ap->root_label);
        }
        hub_count_text(ap, text[nt++], sizeof text[0]);
    } else {
        if (W >= 50) snprintf(text[nt++], sizeof text[0], "%s · %s", model, header_billing(ap, prov));
        else {
            snprintf(text[nt++], sizeof text[0], "%s", model);
            snprintf(text[nt++], sizeof text[0], "%s", header_billing(ap, prov));
        }
        snprintf(text[nt++], sizeof text[0], "%s", ap->root_label);
    }
    int little = header_little(ap);
    int air = term_h() >= 14 && !little;
    if (little) nt = 1, logo = 0;
#define ROW() (memset(&out[n], 0, sizeof out[n]), &out[n++])
    if (air && n < max) (void)ROW();
    for (int i = 0; i < nt && n < max; i++) {
        SegLine *l = ROW();
        if (logo) {
            seg_add(l, FDX_LOGO[i], ux_color(UXC_ACCENT), 0);
            seg_add(l, "  ", FG_DEFAULT, 0);
        }
        char *cut = ellipsize(text[i], W - (logo ? 11 : 0));
        if (i) seg_add(l, cut, FG_GRAY, 0);
        else {
            seg_add(l, "fdx ", FG_DEFAULT, AT_BOLD);
            seg_add(l, cut + 4, FG_GRAY, 0);
        }
        free(cut);
    }
    if (air && n < max) (void)ROW();
#undef ROW
    return n;
}

static int draws_own_title(App *ap) {
    return ap->state == ST_SKILLS || ap->state == ST_PLUGINS || ap->state == ST_TRUST_MANAGER;
}

int ui_header_rows(App *ap) {
    if (!is_hub(ap) && !is_talk(ap)) return draws_own_title(ap) || term_h() < 12 ? 1 : term_h() < 18 ? 2 : 3;
    if (header_little(ap)) return 1;
    return (term_w() >= 50 ? 3 : 4) + (term_h() >= 14 ? 2 : 0);
}

static void draw_logo_header(App *ap) {
    SegLine l[HEADER_MAX];
    int n = header_lines(ap, l, HEADER_MAX);
    for (int i = 0; i < n; i++) {
        int x = 0;
        for (size_t k = 0; k < l[i].n; k++) {
            put_text(x, i, l[i].segs[k].text, l[i].segs[k].fg, l[i].segs[k].attr, term_w() - x);
            x += str_disp_width(l[i].segs[k].text);
        }
        segline_free(&l[i]);
    }
}

static void draw_header(App *ap) {
    int W = term_w();
    if (ap->state == ST_CONVERSATION && ap->cur && ap->cur->conv.n > 0)
        return;   /* the header lives in the transcript (scrolls away) */
    if (is_hub(ap) || is_talk(ap)) { draw_logo_header(ap); return; }
    /* the other screens open like a dialog: a rule, then the title */
    char right[64] = "";
    const char *title = "";
    if (ap->state == ST_TEAM) {
        size_t n = ap->team ? j_arr_len(ap->team) : 0;
        title = "Agents";
        snprintf(right, sizeof right, "%zu agent%s", n, n == 1 ? "" : "s");
    } else if (ap->state == ST_SUBAGENT) {
        title = "Subagent";
        snprintf(right, sizeof right, "read-only");
    } else if (ap->state == ST_TASKS) {
        JVal *procs = ap->tasks ? j_obj_get(ap->tasks, "processes") : NULL;
        int running = 0;
        for (size_t i = 0; procs && i < j_arr_len(procs); i++)
            if (j_as_bool(j_obj_get(j_arr_get(procs, i), "running"), 0)) running++;
        title = "Background tasks";
        snprintf(right, sizeof right, "%d running", running);
    } else if (ap->state == ST_CHANGE_REVIEW) {
        title = "Changes";
        snprintf(right, sizeof right, "%zu files", ap->cur ? ap->cur->nch : 0);
    } else if (ap->state == ST_HELP) {
        title = "Keyboard shortcuts";
    } else if (ap->state == ST_REWIND) {
        title = "Rewind";
        snprintf(right, sizeof right, "%zu checkpoint%s", ap->rewind_n, ap->rewind_n == 1 ? "" : "s");
    }
    int own = draws_own_title(ap), y = ui_header_rows(ap) > 1;
    if (own || y) for (int x = 0; x < W; x++) put_cell(x, 0, 0x2594, ux_color(UXC_PERMISSION), 0);
    if (own) return;
    put_text(2, y, title, ux_color(UXC_PERMISSION), AT_BOLD, W - 2);
    if (str_disp_width(title) + str_disp_width(right) + 6 <= W) put_text(W - 2 - str_disp_width(right), y, right, FG_GRAY, 0, W);
}

/* working status row: spinner + verb + elapsed + interrupt hint */
/* The task list under the conversation (Ctrl+T): a line that counts and up to
 * five tasks. 0 rows when it is closed, empty, or the window is too low. */
#define TASKS_SHOWN 5
static int task_rows(App *ap) {
    size_t n = ap->cur ? j_arr_len(ap->cur->todos) : 0;
    if (!ap->tasks_open || ap->state != ST_CONVERSATION || !n || term_h() < 16) return 0;
    return 1 + (int)(n < TASKS_SHOWN ? n : TASKS_SHOWN);
}

static void draw_task_rows(App *ap, int y) {
    const JVal *todos = ap->cur->todos;
    size_t pick[TASKS_SHOWN], n = ux_todo_pick(todos, TASKS_SHOWN, pick), all = j_arr_len(todos), done = 0;
    for (size_t i = 0; i < all; i++)
        done += !strcmp(j_as_str(j_obj_get(j_arr_get(todos, i), "status"), ""), "completed");
    char head[120];
    snprintf(head, sizeof head, all > n ? "Tasks · %zu of %zu done · /todos shows all · ctrl+t hides"
                                        : "Tasks · %zu of %zu done · ctrl+t hides", done, all);
    put_text(2, y++, head, FG_GRAY, AT_DIM, term_w() - 3);
    for (size_t i = 0; i < n; i++) {
        const char *status = j_as_str(j_obj_get(j_arr_get(todos, pick[i]), "status"), "");
        int over = !strcmp(status, "completed"), now = !strcmp(status, "in_progress");
        char *line = ux_todo_line(todos, pick[i]);
        put_text(2, y++, line, over ? FG_GRAY : now ? ux_color(UXC_ACCENT) : FG_DEFAULT, over ? AT_DIM : 0, term_w() - 3);
        free(line);
    }
}

/* The rows of the running turn: an empty one, `✽ Baking… (3s · ↓ 9 tokens)`, a
 * tip behind `⎿`. The verb and the tip stay the same for a turn. */
static int turn_seed(const App *ap) {
    return ap->cfg.animation && ap->cur ? (int)(ap->cur->turn_started / 1000 % 9973) : 0;
}

static int status_lines(App *ap, SegLines *tip) {
    memset(tip, 0, sizeof *tip);
    int H = term_h();
    if (H >= 20 && !ap->cfg.hide_tips && !ap->shell_busy && !ap->compacting) {
        char *text = xstrdupf("Tip: %s", ux_tip(turn_seed(ap)));
        wrap_text(text, term_w(), "  ⎿  ", FG_GRAY, 0, "     ", FG_GRAY, 0, FG_GRAY, 0, tip);
        free(text);
    }
    return (H >= 14) + 1 + (int)tip->n;
}

static void draw_status_row(App *ap, int y, const SegLines *tip) {
    int W = term_w();
    char line[256], more[320] = "";
    const char *op = ap->cur ? ap->cur->op : "", *verb;
    int64_t since = ap->compacting ? ap->compacting : ap->cur ? ap->cur->turn_started : 0;
    if (ap->compacting) verb = "Compacting conversation";
    else if (ap->shell_busy) verb = "Running commands";
    else if (!strncmp(op, "Waiting", 7) || !strncmp(op, "Checking the goal", 17)) verb = op;
    else verb = ux_verb_rot(0, NULL, turn_seed(ap) * 8);
    snprintf(line, sizeof line, "%s %.200s…", ux_spin(ap->spin, ap->cfg.animation), verb);
    if (ap->cur) {
        char took[32] = "", counter[48] = "";
        if (since && !ap->shell_busy) ux_duration((long)((now_ms() - since) / 1000), took, sizeof took);
        long tokens = ap->compacting ? 0 : ux_estimate_tokens((size_t)ap->cur->turn_output_chars);
        if (tokens > 0 && !ap->cur->retry_note[0]) ux_token_counter(tokens, counter, sizeof counter);
        if (took[0] || counter[0]) snprintf(more, sizeof more, " (%s%s%s)", took, took[0] && counter[0] ? " · " : "", counter);
        if (ap->cur->retry_note[0] && !ap->shell_busy) {
            char note[sizeof ap->cur->retry_note + 8];
            ux_countdown(ap->cur->retry_note, (long)(now_ms() - ap->cur->retry_at), note, sizeof note);
            size_t used = strlen(more);
            /* a long silence is all there is to say: it needs the width */
            if (!strncmp(note, OP_WAIT, strlen(OP_WAIT))) {
                snprintf(line, sizeof line, "%s %.230s", ux_spin(ap->spin, ap->cfg.animation), note);
                more[0] = 0;
            } else snprintf(more + used, sizeof more - used, " · %s", note);
        }
    }
    y += term_h() >= 14;
    put_text(0, y, line, ux_color(UXC_ACCENT), 0, W);
    int x = str_disp_width(line);
    if (x < W) put_text(x, y, more, FG_GRAY, 0, W - x);
    for (size_t i = 0; i < tip->n; i++) draw_segline(&tip->lines[i], 0, y + 1 + (int)i, W);
}

/* `◐ medium · /effort`, on the row above the input until a turn has ended. */
static void draw_effort_row(const App *ap, int y) {
    const TuiSession *t = ap->cur;
    if (!t || t->had_turn || t->turn_started || !t->effort[0]) return;
    const char *mark = !strcmp(t->effort, "low") ? "○" : !strcmp(t->effort, "medium") || !strcmp(t->effort, "auto") ? "◐" : "●";
    char text[64];
    snprintf(text, sizeof text, "%s %s · /effort", mark, t->effort);
    int w = str_disp_width(text), x = term_w() - w - 2;
    if (x > 0) put_text(x, y, text, FG_GRAY, 0, w);
}

/* Transient notices above the footer: newest at the bottom, older stacked
 * upward, bounded by UX_TOAST_MAX, with an overflow badge above them. */
static void draw_toasts(App *ap, int y0) {
    int W = term_w();
    int y = y0 - 1;
    for (int i = 0; i < ap->toasts.n && y >= 0; i++, y--) {
        UxToast *t = &ap->toasts.v[i];
        int fg = (t->kind == UX_TOAST_ERROR || t->kind == UX_TOAST_PERMISSION)
                 ? ux_color(UXC_ERROR)
                 : t->kind == UX_TOAST_RETRY ? ux_color(UXC_WARNING)
                 : t->kind == UX_TOAST_TURN_DONE ? ux_color(UXC_SUCCESS) : FG_GRAY;
        char line[256];
        int w = ux_toast_line(t, line, sizeof line);
        char *cut = ellipsize(line, W - 2);
        int cw = str_disp_width(cut);
        (void)w;
        put_text(W - 1 - cw, y, cut, fg, AT_REV, cw);
        free(cut);
    }
    if (y >= 0 && (ap->toasts.overflow > 0 || ap->toasts.paused)) {
        char more[64];
        if (ap->toasts.overflow > 0)
            snprintf(more, sizeof more, " +%d more%s ", ap->toasts.overflow,
                     ap->toasts.paused ? " · paused" : "");
        else
            snprintf(more, sizeof more, " notices paused ");
        int w = str_disp_width(more);
        put_text(W - 1 - w, y, more, FG_GRAY, AT_REV, w);
    }
}

/* ---- conversation viewport (PRD 5.3, 9) ---- */

/* The header is content, not chrome: it scrolls away with the conversation. */
static int build_header_lines(App *ap, SegLine *out, int max) { return header_lines(ap, out, max); }

static void draw_conversation(App *ap, int y0, int rows) {
    if (rows <= 0 || !ap->cur) return;
    int W = term_w();
    ap->conv_hit_n = 0;
    const char *spin = spin_frame(ap->spin, ap->cfg.animation);

    /* focus view: draw a condensed copy of the mirror instead */
    Conv focus;
    Conv *view = &ap->cur->conv;
    if (ap->focus) {
        conv_init(&focus);
        conv_focus_view(view, &focus);
        view = &focus;
    }

    /* mark running activities dirty so their spinner animates */
    for (size_t i = 0; i < view->n; i++) {
        Msg *m = view->msgs[i];
        if (m->type == MSG_ACTIVITY && m->act.status == ACT_RUNNING) m->dirty = 1;
    }

    /* the mirror is owned by the UI thread: no locking needed */
    SegLine **lines = NULL;
    size_t total = conv_build_lines(view, W, spin, ap->cfg.verbose ? CONV_VERBOSE : 0, &lines);
    SegLine hdr[HEADER_MAX];
    int nh = build_header_lines(ap, hdr, HEADER_MAX);
    size_t gtotal = total + (size_t)nh;
    int off = ap->cur->conv.scroll_off;
    int hint = (off > 0 && rows >= 3) ? 1 : 0;
    int avail = rows - hint;
    int maxoff = gtotal > (size_t)avail ? (int)(gtotal - (size_t)avail) : 0;
    if (off > maxoff) off = maxoff;
    if (off < 0) off = 0;
    ap->cur->conv.scroll_off = off;
    size_t start = (size_t)((int)gtotal - avail - off);
    if ((int)start < 0) start = 0;
    for (int r = 0; r < avail && start + (size_t)r < gtotal; r++) {
        size_t gi = start + (size_t)r;
        SegLine *l = gi < (size_t)nh ? &hdr[gi] : lines[gi - (size_t)nh];
        if (!ap->focus && gi >= (size_t)nh && ap->conv_hit_n < 256) {
            ap->conv_hit_y[ap->conv_hit_n] = y0 + r;
            ap->conv_hit_line[ap->conv_hit_n] = (int)(gi - (size_t)nh);
            ap->conv_hit_n++;
        }
        draw_segline(l, 0, y0 + r, W);
    }
    for (int i = 0; i < nh; i++) segline_free(&hdr[i]);

    if (hint) {
        char buf[96];
        snprintf(buf, sizeof buf, "↑ %d lines above · End = latest", (int)start);
        put_right(y0 + rows - 1, buf, FG_GRAY, AT_DIM);
    }
    if (ap->focus) conv_free(&focus);
}

/* ---- transcript viewer (Ctrl+O): everything expanded + timestamps ---- */
static void draw_transcript(App *ap, int y0, int rows) {
    if (!ap->cur || rows <= 0) return;
    int W = term_w();
    sb_clear(&ap->pane_copy);
    snprintf(ap->pane_copy_kind, sizeof ap->pane_copy_kind, "transcript");
    TuiSession *t = ap->cur;
    for (size_t i = 0; i < t->conv.n; i++) {
        Msg *m = t->conv.msgs[i];
        if (m->type == MSG_ACTIVITY && m->act.status == ACT_RUNNING) m->dirty = 1;
    }
    SegLine **lines = NULL;
    size_t total = conv_build_lines(&t->conv, W, NULL, 1, &lines);
    int maxoff = total > (size_t)rows ? (int)(total - (size_t)rows) : 0;
    int off = ap->transcript_off;
    if (off > maxoff) off = maxoff;
    if (off < 0) off = 0;
    ap->transcript_off = off;
    size_t start = (size_t)((int)total - rows - off);
    if ((int)start < 0) start = 0;
    /* the footer: what this is, and where in it */
    draw_rule(y0 + rows);
    put_text(2, y0 + rows + 1, "Showing detailed transcript · ctrl+o to toggle", FG_GRAY, AT_DIM, W - 2);
    if (total > (size_t)rows && W >= 80) {
        char at[96];
        snprintf(at, sizeof at, "lines %zu-%zu of %zu  ", start + 1, start + (size_t)rows, total);
        put_right(y0 + rows + 1, at, FG_GRAY, AT_DIM);
    }
    for (int r = 0; r < rows && start + (size_t)r < total; r++) {
        SegLine *l = lines[start + (size_t)r];
        draw_segline(l, 0, y0 + r, W);
        for (size_t k = 0; k < l->n && ap->pane_copy.len < 65536; k++) sb_add(&ap->pane_copy, l->segs[k].text);
        if (ap->pane_copy.len < 65536) sb_addch(&ap->pane_copy, '\n');
    }
    if (ap->transcript_help) {
        const char *help = "↑↓ scroll · PgUp/PgDn page · { } prompts · ? close help · q/Esc close";
        put_right(y0 + rows - 1, help, ux_color(UXC_ACCENT), 0);
    }
}

/* ---- popups (commands w/ argument hints + count badge, files, pickers) ---- */

/* single-character ellipsis: Claude truncates menu text with U+2026 */
static char *ellipsis1(const char *s, int maxw) {
    if (!s) return xstrdup("");
    if (maxw < 2 || str_disp_width(s) <= maxw) return xstrdup(s);
    Sb b; sb_init(&b);
    size_t i = 0, len = strlen(s);
    int w = 0;
    while (i < len) {
        int cw; uint32_t cp = utf8_next(s, len, &i, &cw);
        if (w + cw > maxw - 1) break;
        sb_add_cp(&b, cp);
        w += cw;
    }
    sb_add(&b, "…");
    char *r = xstrdup(b.s);
    sb_free(&b);
    return r;
}

/* description column measured from Claude Code: 37 at 100 cols, 28 at 60,
 * 20 at 40. Clamped so the menu stays readable on very narrow panes. */
static int popup_desc_col(int W) {
    int c = W - 32;
    if (c > 37) c = 37;
    if (c < 20) c = 20;
    if (c > W - 8) c = W - 8;
    if (c < 8) c = 8;
    return c;
}

/* a popup row overlays conversation content: wipe it before drawing */
static void clear_row(int y, int W) {
    for (int x = 0; x < W; x++) put_cell(x, y, ' ', FG_DEFAULT, 0);
}

/* The slash menu as measured: at most five commands, three on a small screen,
 * the chosen one in the middle, a description over up to two rows. */
static void draw_command_menu(App *ap, int y_bottom) {
    Popup *p = &ap->popup;
    int W = term_w(), H = term_h();
    int col = W >= 80 ? 32 : W >= 60 ? 28 : W / 2 > 12 ? W / 2 : 12;
    int most = H >= 30 ? 5 : 3, total = (int)p->n, count = total < most ? total : most;
    int first = p->sel - most / 2, w = W - col - 1 > 4 ? W - col - 1 : 4;
    if (first > total - count) first = total - count;
    if (first < 0) first = 0;
    SegLines text[5];
    int rows = 0;
    for (int i = 0; i < count; i++) {
        const char *ds = p->descs && p->descs[first + i] ? p->descs[first + i] : "";
        wrap_text(ds, w, "", 0, 0, "", 0, 0, 0, 0, &text[i]);
        rows += text[i].n > 1 ? 2 : 1;
    }
    int y = y_bottom - rows;
    ap->popup_hit_n = 0;
    for (int i = 0; i < count; i++) {
        int sel = first + i == p->sel, fg = sel ? ux_color(UXC_MENTION) : FG_GRAY;
        int lines = text[i].n > 1 ? 2 : 1;
        const char *raw = p->items[first + i];
        /* the command without its arguments, but with the mark of an MCP prompt */
        char *word = str_ends_with(raw, " (MCP)") ? xstrdup(raw) : xstrndup(raw, strcspn(raw, " "));
        char *name = ellipsis1(word, col - 5);
        for (int l = 0; l < lines; l++, y++) {
            if (y < 1) continue;
            clear_row(y, W);
            if (l == 0) {
                if (ap->popup_hit_n < 32) {
                    ap->popup_hit_y[ap->popup_hit_n] = y;
                    ap->popup_hit_idx[ap->popup_hit_n++] = first + i;
                }
                put_text(2, y, sel ? "❯" : " ", fg, 0, W - 2);
                put_text(4, y, name, fg, 0, W - 4);
            }
            if ((size_t)l >= text[i].n) continue;
            Sb b; sb_init(&b);
            /* the second row takes what is left and says when it is not all */
            for (size_t k = (size_t)l; k < (l ? text[i].n : (size_t)l + 1); k++) {
                if (k > (size_t)l) sb_add(&b, " ");
                for (size_t s = 0; s < text[i].lines[k].n; s++) sb_add(&b, text[i].lines[k].segs[s].text);
            }
            char *cut = ellipsis1(b.s ? b.s : "", w);
            put_text(col, y, cut, fg, 0, W - col);
            free(cut);
            sb_free(&b);
        }
        free(name); free(word);
        seglines_free(&text[i]);
    }
}

static int draw_popup(App *ap, int y_bottom) {
    if (ap->popup.kind == POPUP_NONE) return 0;
    const FileList *files = ap->popup.files;
    if (ap->popup.n == 0) {
        if (ap->popup.kind == POPUP_COMMANDS) {
            if (y_bottom < 3) return 0;
            Editor *e = ap->cur ? &ap->cur->ed : &ap->new_ed;
            char tok[64] = "";
            size_t ts = ap->popup.token_start;
            if (e->buf.s && e->cur > ts + 1 && ts < e->buf.len) {
                size_t l = e->cur - ts - 1;
                if (l >= sizeof tok) l = sizeof tok - 1;
                memcpy(tok, e->buf.s + ts + 1, l);
                tok[l] = 0;
            }
            char msg[128];
            snprintf(msg, sizeof msg, "No commands match \"/%s\"", tok);
            clear_row(y_bottom - 1, term_w());
            put_text(2, y_bottom - 1, msg, FG_GRAY, 0, term_w() - 2);
            return 1;
        }
        if (ap->popup.kind == POPUP_SETTINGS || ap->popup.kind == POPUP_PROFILES) {
            if (y_bottom < 3) return 0;
            clear_row(y_bottom - 1, term_w());
            char msg[160];
            if (ap->popup.kind == POPUP_SETTINGS)
                snprintf(msg, sizeof msg, "No settings match \"%.100s\"", ap->popup.query);
            else
                snprintf(msg, sizeof msg, "No profiles match \"%.100s\"", ap->popup.profile_query);
            put_text(4, y_bottom - 1, msg, FG_GRAY, AT_DIM, term_w() - 4);
            return 1;
        }
        if (ap->popup.kind != POPUP_FILES || y_bottom < 3) return 0;
        clear_row(y_bottom - 1, term_w());
        put_text(4, y_bottom - 1, !files ? "indexing files…" : !files->n ? "no files in this project" :
                 files->truncated ? "no matching files (index is partial: project too large)" :
                 "no matching files", FG_GRAY, AT_DIM, term_w() - 4);
        return 1;
    }
    if (ap->popup.kind == POPUP_COMMANDS) {
        draw_command_menu(ap, y_bottom);
        return (int)ap->popup.n;
    }
    int W = term_w();
    ap->popup_hit_n = 0;
    int note_y = y_bottom - 1;
    if (ap->popup.kind == POPUP_EFFORT || ap->popup.kind == POPUP_STYLE || ap->popup.kind == POPUP_MEMORY ||
        (ap->popup.kind == POPUP_SETTINGS && ap->popup.notice[0])) y_bottom--;     /* all its rows and the line below */
    int avail = y_bottom - 1;              /* never overwrite the top row */
    if (ap->popup.kind == POPUP_HUB && y_bottom > 8) {     /* as measured: below the header, with air above the prompt */
        clear_row(--y_bottom, W);
        avail = y_bottom - 5;
    }
    if (avail < 2) return 0;
    int cap = 17;
    int maxrows = avail < cap ? avail : cap;
    int total = (int)ap->popup.n;
    int sel = ap->popup.sel;
    int desc_col = popup_desc_col(W), dw = W - desc_col - 1;
    /* the description of the chosen row takes a second one */
    const char *said = ap->popup.descs && sel >= 0 && sel < total && ap->popup.descs[sel] ? ap->popup.descs[sel] : "";
    int extra = maxrows > 3 && dw > 0 && str_disp_width(said) > dw;

    /* one row is reserved for the ↑/↓ overflow indicator when needed */
    int rows_avail = total + extra <= maxrows ? total : maxrows - 1 - extra;
    int first = sel >= rows_avail ? sel - rows_avail + 1 : 0;
    int more_above = first > 0;
    int more_below = first + rows_avail < total;
    int partial = files && files->truncated;
    int indicator = more_above || more_below || partial;
    if (indicator) rows_avail = maxrows - 1 - extra;
    if (rows_avail < 1) rows_avail = 1;
    if (sel >= rows_avail) first = sel - rows_avail + 1;
    if (first < 0) first = 0;

    int ytop = y_bottom - (indicator ? 1 : 0) - rows_avail - extra;
    if (ytop < 1) ytop = 1;
    int y = ytop;
    int idx = first;
    while (y < y_bottom - (indicator ? 1 : 0) && idx < total) {
        int is_sel = idx == sel;
        if (ap->popup_hit_n < 32) {
            ap->popup_hit_y[ap->popup_hit_n] = y;
            ap->popup_hit_idx[ap->popup_hit_n] = idx;
            ap->popup_hit_n++;
        }
        clear_row(y, W);
        const char *raw = ap->popup.items[idx] ? ap->popup.items[idx] : "";
        const char *marker = "";
        int marker_col = -1;
        size_t rawlen = strlen(raw);
        if (ap->popup.kind == POPUP_FILES) {
            int kind = ap->popup.kinds ? ap->popup.kinds[idx] : -1;
            if (kind < 0)
                kind = rawlen && raw[rawlen - 1] == '/' ? MENT_DIR : MENT_FILE;
            marker_col = 4;
            switch (kind) {
                case MENT_AGENT: marker = "*"; break;
                case MENT_TOPIC: marker = "\u25c7"; break;
                case MENT_DIR:   marker = "+"; break;
                default:         marker = "+"; break;
            }
        }
        int namew = desc_col - (marker_col >= 0 ? 8 : 6);
        if (namew < 4) namew = 4;
        char *nm = ellipsis1(raw, namew);
        for (char *c = nm; *c; c++)            /* file names may hold newlines */
            if ((unsigned char)*c < 32 || *c == 127) *c = '?';
        int fg = is_sel ? ux_color(UXC_MENTION) : FG_DEFAULT;
        put_text(0, y, is_sel ? "  ❯ " : "    ", fg, 0, W);
        char *nmd = ux_bidi_clip(nm, namew);
        if (marker_col >= 0) {
            put_text(marker_col, y, marker, FG_GRAY, 0, W - marker_col);
            put_text(marker_col + 2, y, nmd, fg, 0,
                     W - marker_col - 2);
        } else {
            put_text(4, y, nmd, fg, 0, W - 4);
        }
        free(nmd);
        free(nm);

        const char *full = ap->popup.descs && ap->popup.descs[idx] ? ap->popup.descs[idx] : "";

        if (dw > 0 && full[0]) {
            SegLines sl;
            wrap_text(full, dw, "", 0, 0, "", 0, 0, 0, 0, &sl);
            int rows = is_sel && extra && sl.n > 1 ? 2 : 1;
            for (int l = 0; l < rows; l++) {
                Sb b; sb_init(&b);
                /* the last row takes what is left and says when it is not all */
                if (l == rows - 1 && !l) sb_add(&b, full);
                else for (size_t k = (size_t)l; k < (l ? sl.n : 1); k++) {
                    if (k > (size_t)l) sb_add(&b, " ");
                    for (size_t g = 0; g < sl.lines[k].n; g++) sb_add(&b, sl.lines[k].segs[g].text);
                }
                char *d = ellipsis1(b.s ? b.s : "", dw);
                if (l) clear_row(++y, W);
                put_text(desc_col, y, d, is_sel ? fg : FG_GRAY, 0, W - desc_col);
                free(d);
                sb_free(&b);
            }
            seglines_free(&sl);
        }
        y++;
        idx++;
    }

    if (indicator) {
        char badge[160] = "";
        if (idx < total)
            snprintf(badge, sizeof badge, "↓ %zu more", ap->popup.total - (size_t)idx);
        else if (ap->popup.total > ap->popup.n)
            snprintf(badge, sizeof badge, "%zu more · keep typing to narrow",
                     ap->popup.total - ap->popup.n);
        else if (more_above)
            snprintf(badge, sizeof badge, "↑ %d more", first);
        if (partial)
            snprintf(badge + strlen(badge), sizeof badge - strlen(badge),
                     "%sonly the first %zu files are indexed", *badge ? " · " : "", files->n);
        clear_row(y_bottom - 1, W);
        put_text(4, y_bottom - 1, badge, FG_GRAY, AT_DIM, W - 4);
    }
    if (ap->popup.notice[0]) {
        clear_row(note_y, W);
        put_text(4, note_y, ap->popup.notice, FG_GRAY, AT_DIM, W - 4);
    }
    return maxrows;
}

/* ---- input area (PRD 7) ---- */
typedef struct { SegLine *lines; size_t n, cap; int cur_row, cur_col; uint32_t cur_cp; } InputRender;

/* hard-wraps editor content into display rows and tracks the cursor cell */
static void render_input_content(Editor *e, int width, InputRender *ir) {
    memset(ir, 0, sizeof *ir);
    int w = width - 2;
    if (w < 2) w = 2;

    Sb *rows = NULL; size_t nrow = 0, cap = 0;
    Sb cur; sb_init(&cur);
    int x = 0;
    int cursor_set = 0, cursor_row = -1;
    size_t cursor_prefix = 0;
    uint32_t cursor_cp = ' ';
    size_t len = e->buf.len;
    size_t i = 0;

    #define IPUSH_ROW() do { \
        if (nrow == cap) { cap = cap ? cap * 2 : 4; rows = xrealloc(rows, cap * sizeof *rows); } \
        rows[nrow++] = cur; sb_init(&cur); x = 0; } while (0)

    while (i <= len) {
        if (i == len) {
            if (!cursor_set && i == e->cur) { cursor_row = (int)nrow; cursor_prefix = cur.len; cursor_cp = ' '; cursor_set = 1; }
            break;
        }
        if (e->buf.s[i] == '\n') {
            if (!cursor_set && i == e->cur) { cursor_row = (int)nrow; cursor_prefix = cur.len; cursor_cp = ' '; cursor_set = 1; }
            IPUSH_ROW();
            i++;
            continue;
        }
        size_t cp_start = i;
        int cw; uint32_t cp = utf8_next(e->buf.s, len, &i, &cw);
        /* wrap first: a character that does not fit starts the next row,
         * and the cursor must then be on that row at column 0 */
        if (x + cw > w && x > 0) {
            IPUSH_ROW();
        }
        if (!cursor_set && cp_start == e->cur) {
            cursor_row = (int)nrow; cursor_prefix = cur.len; cursor_cp = cp; cursor_set = 1;
        }
        sb_add_cp(&cur, cp);
        x += cw;
    }
    if (!cursor_set) { cursor_row = (int)nrow; cursor_prefix = cur.len; cursor_cp = ' '; }
    IPUSH_ROW(); /* flush last row */

    /* the cursor is placed in visual columns: an RTL run displays reversed,
     * so the logical offset maps from the right edge of its run */
    int saved_col = 2;
    if (cursor_row >= 0 && (size_t)cursor_row < nrow)
        saved_col = 2 + utf8_bidi_col(rows[cursor_row].s, cursor_prefix);
    /* convert to SegLines: first row gets "❯ ", others "  " */
    memset(ir, 0, sizeof *ir);
    ir->cur_row = cursor_row;
    ir->cur_col = saved_col;
    ir->cur_cp = cursor_cp;
    int shell = ed_shell_mode(e);
    int ink = ux_color(ux_shell_ink(shell));
    for (size_t r = 0; r < nrow; r++) {
        SegLine l; memset(&l, 0, sizeof l);
        seg_add(&l, r == 0 ? "❯ " : "  ", shell && r == 0 ? ink : FG_DEFAULT, 0);
        char *disp = utf8_bidi_display(rows[r].s);
        seg_add(&l, disp, shell ? ink : FG_DEFAULT, 0);
        free(disp);
        sb_free(&rows[r]);
        if (ir->n == ir->cap) { ir->cap = ir->cap ? ir->cap * 2 : 4; ir->lines = xrealloc(ir->lines, ir->cap * sizeof *ir->lines); }
        ir->lines[ir->n++] = l;
    }
    free(rows);
}

/* What the person types in: the agents view has a prompt of its own. */
static int hint_name(const char *n) {
    static const char *const EXT[] = { ".c", ".cc", ".cpp", ".cs", ".ex", ".go", ".java", ".js", ".jsx", ".kt", ".php", ".py",
                                       ".rb", ".rs", ".scala", ".sh", ".swift", ".ts", ".tsx", ".zig" };
    const char *dot = strrchr(n, '.');
    if (!dot || dot == n || strlen(n) > 40) return 0;
    for (const char *p = n; *p; p++) if (!isalnum((unsigned char)*p) && !strchr("._-", *p)) return 0;
    for (size_t i = 0; i < sizeof EXT / sizeof *EXT; i++) if (!strcmp(dot, EXT[i])) return 1;
    return 0;
}

/* The empty prompt asks about a real file, as far as one look into two folders finds it. */
static const char *try_hint(const App *ap) {
    static char hint[96], of[1024];
    if (hint[0] && ap->root && !strcmp(of, ap->root)) return hint;
    snprintf(of, sizeof of, "%s", ap->root ? ap->root : "");
    char best[64] = "";
    for (int i = 0; i < 2 && !best[0] && of[0]; i++) {
        char *dir = path_join(of, i ? "." : "src");
        DIR *d = opendir(dir);
        struct dirent *e;
        for (int n = 0; d && n < 1000 && (e = readdir(d)); n++)
            if (hint_name(e->d_name) && (!best[0] || strcmp(e->d_name, best) < 0)) snprintf(best, sizeof best, "%s", e->d_name);
        if (d) closedir(d);
        free(dir);
        if (best[0]) snprintf(hint, sizeof hint, "Try \"how does %s%s work?\"", i ? "" : "src/", best);
    }
    if (!best[0]) snprintf(hint, sizeof hint, "Try \"how does this project work?\"");
    return hint;
}

static Editor *front_editor(App *ap) { return is_talk(ap) && ap->cur && !ap->opening ? &ap->cur->ed : &ap->new_ed; }

static void draw_input(App *ap, int y0, int rows) {
    int W = term_w();
    Editor *e = front_editor(ap);
    InputRender ir;
    render_input_content(e, W, &ir);
    int n = (int)ir.n;
    /* window follows the cursor: it stays visible while the view scrolls */
    int start = ir.cur_row - (rows - 1);
    if (start < 0) start = 0;
    if (start > n - rows) start = n - rows > 0 ? n - rows : 0;
    int above = start;
    int below = n - (start + rows);
    if (below < 0) below = 0;

    char badge[64];
    int shell = ed_shell_mode(e);
    int ink = ux_color(ux_shell_ink(shell));
    char cwd_suffix[192] = "";
    if (shell) {
        char *short_cwd = ap->shell_cwd[0] ? path_tilde(ap->shell_cwd) : xstrdup("");
        ux_shell_state_suffix(short_cwd, ap->shell_nexports, cwd_suffix, sizeof cwd_suffix);
        free(short_cwd);
        char profile[64];
        ux_shell_profile_label(ap->shell_profile, profile, sizeof profile);
        size_t used = strlen(cwd_suffix);
        snprintf(cwd_suffix + used, sizeof cwd_suffix - used, " · %s", profile);
    }
    const char *mode = ed_mode_label(e);
    char combined[96];
    if (ed_history_label(e, badge, sizeof badge)) {
        /* history browsing: Claude Code puts `History N/M` on the top rule */
        ux_shell_badge(badge, shell, combined, sizeof combined);
        if (cwd_suffix[0]) snprintf(combined + strlen(combined), sizeof combined - strlen(combined), "%s", cwd_suffix);
        draw_rule_more_color(y0 - 1, combined, shell ? ink : FG_GRAY);
    } else if (mode || above > 0) {
        /* mode label first, then the scroll badge (both live on the rule) */
        if (shell) {
            if (above > 0) snprintf(badge, sizeof badge, "↑ %d more", above);
            else badge[0] = 0;
        } else if (mode && above > 0)
            snprintf(badge, sizeof badge, "%s · ↑ %d more", mode, above);
        else if (mode)
            snprintf(badge, sizeof badge, "%s", mode);
        else
            snprintf(badge, sizeof badge, "↑ %d more", above);
        ux_shell_badge(badge, shell, combined, sizeof combined);
        if (cwd_suffix[0]) snprintf(combined + strlen(combined), sizeof combined - strlen(combined), "%s", cwd_suffix);
        draw_rule_more_color(y0 - 1, combined, shell ? ink : FG_GRAY);
    } else if (shell) {
        draw_rule_colored(y0 - 1, ink);
    } else {
        draw_rule(y0 - 1);
    }

    for (int r = 0; r < rows; r++) {
        int idx = start + r;
        if (idx >= n) {
            if (r == 0 && n == 0) put_text(0, y0 + r, "❯ ", FG_DEFAULT, 0, W);
            continue;
        }
        SegLine *l = &ir.lines[idx];
        int x = 0;
        for (size_t s = 0; s < l->n; s++) {
            put_text(x, y0 + r, l->segs[s].text, l->segs[s].fg, l->segs[s].attr, W - x);
            x += str_disp_width(l->segs[s].text);
            if (x >= W) break;
        }
        if (idx == ir.cur_row) {
            uint32_t cp = ir.cur_cp ? ir.cur_cp : ' ';
            put_cell(ir.cur_col, y0 + r, cp, shell ? ink : FG_DEFAULT, AT_REV);
        }
        /* Empty prompt: show a dim placeholder with the caret on its first
         * glyph, like the reference's rotating "Try ..." hint. */
        int waits = ap->cur && e == &ap->cur->ed && ap->cur->attached && ap->cur->queue_editable > 0;
        if (r == 0 && idx == ir.cur_row && e->buf.len == 0 && !ap->search_active &&
            (is_hub(ap) || waits || !(ap->cur && ap->cur->conv.n))) {
            const char *ph = is_hub(ap) ? "describe a task for a new session"
                           : waits ? "Press up to edit queued messages" : try_hint(ap);
            char *cut = ellipsize(ph, W - 2);
            put_text(2, y0, cut, FG_GRAY, AT_DIM, W - 2);
            size_t ci = 0; int cw = 0;
            uint32_t cp = utf8_next(cut, strlen(cut), &ci, &cw);
            put_cell(2, y0, cp, FG_DEFAULT, AT_REV);
            free(cut);
        }
        if (r == 0 && ap->search_active) {
            char sr[160];
            const char *scope = ux_hist_scope_label(ap->search_scope);
            char *qdisp = ux_bidi_clip(ap->search_query.s, 80);
            if (ap->search_found || ap->search_query.len == 0)
                snprintf(sr, sizeof sr, "reverse-search·%s: %s  (enter use · esc cancel)",
                         scope, qdisp);
            else
                snprintf(sr, sizeof sr, "reverse-search·%s: %s  (no match · esc cancel)",
                         scope, qdisp);
            free(qdisp);
            put_right(y0 + r, sr, ux_color(UXC_ACCENT), 0);
        }
    }
    /* ghost completion (classic style): dim remainder of the top match when
     * the editor starts with '/' and no menu is open */
    if (ap->popup.kind == POPUP_NONE && !ap->search_active && is_talk(ap) &&
        e->buf.len > 1 && e->buf.s[0] == '/') {
        char token[64] = "";
        size_t tl = 0;
        for (size_t i = 1; i < e->buf.len && tl + 1 < sizeof token; i++) {
            if (e->buf.s[i] == ' ') break;
            token[tl++] = e->buf.s[i];
        }
        token[tl] = 0;
        const char *ghost = ux_command_ghost(token);
        if (ghost && *ghost) {
            char full[96];
            snprintf(full, sizeof full, "%s%s", token, ghost);
            int gx = 3 + str_disp_width(token);      /* behind the "/" and the word */
            int extra = ux_command_ghost_extra(token);
            char gtxt[96];
            if (extra > 0) snprintf(gtxt, sizeof gtxt, "%s +%d", ghost, extra);
            else snprintf(gtxt, sizeof gtxt, "%s", ghost);
            put_text(gx, y0 + ir.cur_row, gtxt, FG_GRAY, AT_DIM, W - gx);
            (void)full;
        }
        /* after Tab accepts a command, show its argument hint in the input
         * (`/rename  [<name>]`), like the reference */
        if ((!ghost || !*ghost) && e->cur == e->buf.len && tl) {
            const char *rest = e->buf.s + 1 + tl;
            if (!strncmp(rest, "  ", 2) && rest[2] == 0) {
                char slash[96];
                snprintf(slash, sizeof slash, "/%s", token);
                const char *args = ux_command_arg_hint(slash);
                if (args && *args) {
                    char hint[128];
                    snprintf(hint, sizeof hint, "[%s]", args);
                    put_text(ir.cur_col, y0 + ir.cur_row, hint, FG_GRAY, AT_DIM,
                             W - ir.cur_col);
                }
            }
        }
    }
    if (below > 0) {
        snprintf(badge, sizeof badge, "↓ %d more", below);
        draw_rule_more(y0 + rows, badge);
    } else {
        draw_rule(y0 + rows);
    }

    for (size_t i = 0; i < ir.n; i++) segline_free(&ir.lines[i]);
    free(ir.lines);
}

int ui_input_rows(App *ap) {
    int W = term_w();
    int rows = is_talk(ap) || is_hub(ap) ? ed_count_lines(front_editor(ap), W) : 1;
    if (rows < 1) rows = 1;
    if (rows > 11) rows = 11;
    /* height budget: leave the conversation at least 3 rows between the
     * header and the footer, with the input framed by two rules */
    int H = term_h();
    int header = (ap->state == ST_CONVERSATION && ap->cur && ap->cur->conv.n > 0)
                 ? 0 : ui_header_rows(ap);
    int budget = H - header - 1 /* footer */ - statusbar_rows(ap) - ui_agent_rows(ap) - 2 /* rules */ - 3 /* conversation */;
    if (budget > 11) budget = 11;
    if (budget < 1) budget = 1;
    if (rows > budget) rows = budget;
    return rows;
}

/* ---- `?` at an empty prompt: the keys in place of the footer ---- */
static const char *const HELP_KEYS[3][8] = {
    { "! for shell mode", "/ for commands", "@ for file paths", "/btw for side question" },
    { "esc esc to clear input", "shift+tab to cycle modes", "ctrl+x =/- to change effort",
      "ctrl+o to see full transcript", "ctrl+t to toggle tasks", "backslash (\\) then enter for newline" },
    { "ctrl+shift+_ to undo", "ctrl+z to suspend", "ctrl+v to paste images", "alt+p to switch model",
      "ctrl+s to stash prompt", "ctrl+g to edit in $EDITOR", "/keybindings to customize" },
};
static int help_panel(int y0, const App *ap) {              /* y0 < 0: only count the rows */
    static const char *const HUB[3][8] = {
        { "ctrl+f to find", "alt+↑/↓ to jump groups", "ctrl+s to switch views", "tab for details", "space to reply" },
        { "ctrl+j for newline", "esc to quit", "? to close", "ctrl+r to rename", "ctrl+x to stop" },
        { "alt+p to switch model", "alt+d to detach", "alt+t for trusted folders", "ctrl+g to edit in $EDITOR", "/help for all keys" },
    };
    const char *const (*KEYS)[8] = is_talk(ap) ? HELP_KEYS : HUB;
    /* three columns as measured at 100, closer at 80; fewer when they would not fit */
    int W = term_w(), cols = W >= 80 ? 3 : W >= 60 ? 2 : 1, most = 0, used[3] = { 0, 0, 0 };
    const int AT[3] = { 2, KEYS == HUB ? 28 : 26, KEYS == HUB ? 53 : W >= 88 ? 61 : 55 };
    for (int c = 0; c < 3; c++) {
        int col = c < cols ? c : cols - 1, x = AT[col], w = (col + 1 < cols ? AT[col + 1] - 2 : W) - x;
        for (int i = 0; i < 8 && KEYS[c][i]; i++) {
            SegLines sl;
            const char *key = KEYS[c][i];
            if (ap->cur && !strcmp(key, "esc to quit")) key = "esc to go back";
            wrap_text(key, w, "", 0, 0, "", 0, 0, 0, 0, &sl);
            for (size_t l = 0; l < sl.n; l++, used[col]++) {
                int at = x;
                for (size_t s = 0; y0 >= 0 && y0 + used[col] < term_h() && s < sl.lines[l].n; s++) {
                    put_text(at, y0 + used[col], sl.lines[l].segs[s].text, FG_GRAY, 0, W - at);
                    at += str_disp_width(sl.lines[l].segs[s].text);
                }
            }
            seglines_free(&sl);
        }
        if (used[col] > most) most = used[col];
    }
    return most;
}

/* ---- help overlay ("?") ---- */
static void draw_help(App *ap, int y0, int rows) {
    int W = term_w();
    sb_clear(&ap->pane_copy);
    snprintf(ap->pane_copy_kind, sizeof ap->pane_copy_kind, "help");
    typedef struct { const char *k, *d; } HelpItem;
    static const HelpItem ITEMS[] = {
        { "Enter",           "send message" },
        { "Ctrl+C",          "interrupt · clear input · exit" },
        { "Esc",             "interrupt the agent (work is kept)" },
        { "Esc Esc",         "clear the draft (Up recalls it)" },
        { "Ctrl+D",          "exit (press twice)" },
        { "Ctrl+O",          "transcript viewer (full detail)" },
        { "Ctrl+R",          "search prompt history" },
        { "Ctrl+T",          "show / hide the task list" },
        { "Ctrl+G",          "write the prompt in your editor" },
        { "←",               "agents view (empty prompt)" },
        { "Ctrl+B",          "send what runs to the background" },
        { "Ctrl+Enter",      "send queued messages now (Ctrl+X Ctrl+S)" },
        { "Ctrl+X Ctrl+K",   "stop the subagents (press twice)" },
        { "Ctrl+L",          "redraw screen" },
        { "Ctrl+S",          "stash / restore the prompt" },
        { "Ctrl+U/K/W",      "kill to start / end / whitespace" },
        { "Ctrl+Y/_",        "paste last kill / undo input edit" },
        { "Shift+Tab",       "cycle permission mode" },
        { "Alt+P/T",         "model picker / thinking on, off" },
        { "Shift+↑/↓",       "effort level (or Ctrl+X = and -)" },
        { "Alt+B/F/D",       "word motion / delete (punctuation-aware)" },
        { "Up/Down",         "move cursor, then history" },
        { "PgUp/PgDn",       "scroll conversation" },
        { "/",               "commands (Tab mid-prompt lists all)" },
        { "@",               "mention a project file, attach a picture" },
        { "Ctrl+V",          "paste a picture" },
        { "!",               "shell mode" },
        { "#",               "note (saved to session memory)" },
        { "?",               "this help" },
    };
    /* Every action of the Agents Hub, including the details-pane ones. */
    static const HelpItem HUB_ITEMS[] = {
        { "any text",    "a task for a new session" },
        { "Up/Down",     "move the session selection" },
        { "Enter/Right", "open the selected session" },
        { "Space",       "reply in place (composer)" },
        { "Tab",         "details pane" },
        { "Alt+J/K",     "select agent (details)" },
        { "Alt+S",       "stop agent (details, press twice)" },
        { "Alt+A",       "spawn subagent (details)" },
        { "Ctrl+F",      "filter by name, task, project, state or section" },
        { "Alt+P",       "model for new sessions from this window" },
        { "Ctrl+S",      "compact / section view" },
        { "Ctrl+R",      "rename the selected session" },
        { "Ctrl+X",      "stop the selected session (press twice)" },
        { "Ctrl+N",      "new session" },
        { "Alt+T",       "trusted directories (also /trust)" },
        { "Alt+D",       "detach (the session keeps running)" },
        { "Ctrl+C",      "quit the TUI (press twice)" },
        { "Ctrl+G",      "write the task in your editor" },
        { "Esc",         "back to the conversation" },
        { "?",           "this help" },
    };
    int hub = ap->state == ST_AGENTS_HUB || ap->help_return == ST_AGENTS_HUB;
    const HelpItem *items = hub ? HUB_ITEMS : ITEMS;
    int n = hub ? (int)(sizeof HUB_ITEMS / sizeof HUB_ITEMS[0])
                : (int)(sizeof ITEMS / sizeof ITEMS[0]);
    int keyw = 0, descw = 0;
    for (int i = 0; i < n; i++) {
        int w = str_disp_width(items[i].k);
        if (w > keyw) keyw = w;
        w = str_disp_width(items[i].d);
        if (w > descw) descw = w;
    }
    /* width-aware: add a column only when every description still fits
     * whole, so narrow panes never truncate */
    int need = keyw + 2 + descw + 2;
    int cols = need > 0 ? W / need : 1;
    if (cols > 3) cols = 3;
    if (cols < 1) cols = 1;
    int colw = W / cols;
    int maxrows = rows - 2;
    if (maxrows < 1) maxrows = 1;
    int nrows = (n + cols - 1) / cols;
    int start_row = ux_help_start_row(ap->help_off, nrows, maxrows);
    ap->help_off = start_row;
    for (int i = start_row * cols; i < n; i++) {
        int row = i / cols - start_row, col = i % cols;
        if (row >= maxrows || row < 0) break;
        int x = 2 + col * colw;
        int y = y0 + 1 + row;
        put_text(x, y, items[i].k, ux_color(UXC_ACCENT), AT_BOLD, keyw);
        int dw = colw - keyw - 3;
        if (dw < 6) dw = 6;
        char *cut = ellipsize(items[i].d, dw);
        put_text(x + keyw + 2, y, cut, FG_GRAY, 0, dw);
        sb_addf(&ap->pane_copy, "%s  %s\n", items[i].k, items[i].d);
        free(cut);
    }
    char foot[128];
    if (nrows > maxrows)
        snprintf(foot, sizeof foot, "↑↓ PgUp/PgDn scroll · rows %d-%d of %d · ? close",
                 start_row + 1, start_row + maxrows, nrows);
    else
        snprintf(foot, sizeof foot, "%s", hub ? "? close · esc back to the agents view" : "? close");
    put_text(0, y0 + rows - 1, foot, FG_GRAY, AT_DIM, W);
}

static int agent_color_of(JVal *a);

/* ---- the subagents of the session, below the mode line ---- */

/* How many of them fit; the others are counted. */
static int agents_fit(size_t n) {
    int H = term_h(), most = H < 16 ? 0 : H < 24 ? 2 : H < 32 ? 4 : 6;
    return n < (size_t)most ? (int)n : most;
}

/* An empty row, main, theirs, and "+N more". */
int ui_agent_rows(App *ap) {
    UxAgentRow r[FOOT_AGENTS_MAX];
    int done;
    size_t n = app_agent_rows(ap, r, &done);
    int fit = agents_fit(n);
    return fit ? 2 + fit + ((size_t)fit < n) : 0;
}

static void draw_agent_rows(App *ap, int y) {
    UxAgentRow r[FOOT_AGENTS_MAX];
    int done, W = term_w(), at = -1;
    size_t n = app_agent_rows(ap, r, &done);
    int fit = agents_fit(n), from = 0;
    for (size_t i = 0; i < n; i++)
        if (ap->foot_on && !strcmp(j_as_str(j_obj_get(r[i].a, "name"), ""), ap->foot_agent)) at = (int)i;
    if (at >= fit) from = at - fit + 1;
    y++;
    int on = ap->foot_on && !ap->foot_agent[0];
    if (on) put_text(0, y, "❯", ux_color(UXC_MENTION), 0, W);
    put_text(2, y++, "● main", on ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, W - 2);
    for (int i = from; i < from + fit; i++, y++) {
        const JVal *a = r[i].a;
        int sel = i == at, x = 2 + 2 * (r[i].depth < 4 ? r[i].depth : 4);
        char state[96], more[24] = "";
        ux_agent_state(&r[i], now_ms() - ap->cur->agents_at, state, sizeof state);
        if (str_disp_width(state) > W / 2) { char *dot = strstr(state, " · ↓"); if (dot) *dot = 0; }
        int right = W - str_disp_width(state) - 1;
        const char *type = j_as_str(j_obj_get(a, "type"), "agent"), *task = j_as_str(j_obj_get(a, "task"), "");
        if (sel) put_text(0, y, "❯", ux_color(UXC_MENTION), 0, W);
        put_text(x, y, "◯", r[i].over ? ux_color(UXC_ERROR) : FG_GRAY, 0, W - x);
        x += 2;
        char *cut = ellipsize(type, right - x > 1 ? right - x - 1 : 1);
        put_text(x, y, cut, agent_color_of((JVal *)a), sel ? AT_BOLD : 0, right - x);
        x += str_disp_width(cut) + 2;
        free(cut);
        if (r[i].below) snprintf(more, sizeof more, " (+%d)", r[i].below);
        int room = right - x - 1 - (int)strlen(more);
        if (room > 3 && *task) {
            char *line = xstrdup(task);
            line[strcspn(line, "\n")] = 0;
            cut = ellipsize(line, room);
            put_text(x, y, cut, sel ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, room);
            x += str_disp_width(cut);
            free(cut);
            free(line);
        }
        if (more[0] && right - x > (int)strlen(more)) put_text(x, y, more, FG_GRAY, 0, right - x);
        put_text(right, y, state, r[i].over ? ux_color(UXC_ERROR) : FG_GRAY, 0, W - right);
    }
    if ((size_t)fit < n) {
        char rest[48];
        snprintf(rest, sizeof rest, "… +%zu more", n - (size_t)fit);
        put_text(4, y, rest, FG_GRAY, AT_DIM, W - 4);
    }
}

/* What the mode line says of them: before "esc to interrupt", like Claude Code. */
static void agents_hint(App *ap, char *line, size_t size) {
    UxAgentRow r[FOOT_AGENTS_MAX];
    char hint[160] = "";
    int done;
    size_t n = app_agent_rows(ap, r, &done);
    if (ap->popup.kind != POPUP_NONE || ap->search_active || ap->esc_arm) return;
    char what[120], runs[96];
    int bg = app_background(ap, runs, sizeof runs), rows = agents_fit(n);
    if (n && !rows) snprintf(what, sizeof what, "%zu subagent%s%s%s", n, n == 1 ? "" : "s", bg ? " · " : "", runs);
    else snprintf(what, sizeof what, "%s", runs);
    if (!rows && what[0] && ap->foot_on) {
        snprintf(line, size, "  ❯ %s · enter to view tasks · esc back", what);
        return;
    }
    if (what[0] && !(rows && ap->foot_on)) snprintf(hint, sizeof hint, " · %s · ↓ to manage", what);
    else if (n && ap->foot_on) {
        int over = 0;
        for (size_t i = 0; i < n; i++)
            if (!strcmp(j_as_str(j_obj_get(r[i].a, "name"), ""), ap->foot_agent)) over = r[i].over;
        snprintf(line, size, ap->foot_agent[0] ? "  ↑↓ select · enter to view · x to %s · esc back"
                                               : "  ↑↓ select · esc back", over ? "remove" : "stop");
        return;
    } else if (n) snprintf(hint, sizeof hint, " · ↓ to manage");
    else if (done) snprintf(hint, sizeof hint, " · /tasks to see subagents");
    if (!hint[0]) return;
    char *old = xstrdup(line), *cycle = strstr(old, " (shift+tab to cycle)");
    if (cycle && str_disp_width(old) + str_disp_width(hint) > term_w())
        memmove(cycle, cycle + strlen(" (shift+tab to cycle)"), strlen(cycle + strlen(" (shift+tab to cycle)")) + 1);
    const char *esc = strstr(old, " · esc to interrupt");
    int upto = esc ? (int)(esc - old) : (int)strlen(old);
    snprintf(line, size, "%.*s%s%s", upto, old, hint, old + upto);
    free(old);
}

/* ---- footer (PRD 10, 13.3): one hint row, Claude-style ---- */
static void draw_footer(App *ap, int y0) {
    int W = term_w();
    if (ux_selection_active(&ap->sel)) {
        size_t a = 0, b = 0;
        ux_selection_range(&ap->sel, &a, &b);
        char vline[384];
        if (ap->sel_pair_active) {
            snprintf(vline, sizeof vline, "  PAIR: %s█ · enter surround · esc cancel",
                     ap->sel_pair.s ? ap->sel_pair.s : "");
        } else if (ap->sel_replace_active) {
            size_t ra = 0, rb = 0;
            ux_selection_range(&ap->sel, &ra, &rb);
            size_t cnt = ux_regex_count_range(ap->sel_text.s, ap->sel_regex, ra, rb, 200);
            snprintf(vline, sizeof vline,
                     "  REPLACE %s -> \"%s\" · %zu matches · enter one · tab all · esc cancel",
                     ap->sel_regex, ap->sel_replace.s ? ap->sel_replace.s : "", cnt);
        } else if (ap->sel_pattern_active)
            snprintf(vline, sizeof vline, "  REGEX: %s█ · enter search · esc cancel",
                     ap->sel_pattern.s ? ap->sel_pattern.s : "");
        else if (ap->sel_regex[0])
            snprintf(vline, sizeof vline,
                     "  VISUAL %zu chars │ %zu matches │ n/N match │ y copy │ a append │ esc cancel",
                     b > a ? b - a : 0, ap->sel_match_count);
        else
            snprintf(vline, sizeof vline,
                     "  VISUAL %zu chars · %d selection%s │ y copy │ a append │ g/G next/all │ alt+↑↓ cursor │ x skip │ ()[]{} surround │ P pair │ > < indent │ # comment │ ctrl+d dup │ ctrl+k/j move │ J join │ S split │ e trim │ t/V tabs │ F eol │ B blanks │ r regex │ U/L/T/W/O/D transform │ esc cancel",
                     b > a ? b - a : 0, ap->nmulti + 1, ap->nmulti ? "s" : "");
        char *vcut = ellipsize(vline, W);
        put_text(0, y0, vcut, ux_color(UXC_ACCENT), AT_BOLD, W);
        free(vcut);
        return;
    }
    char line[512];
    const char *pill = is_talk(ap) ? ux_mode_pill(ap->mode) : NULL;
    if (is_talk(ap)) {
        /* the reference footer is the mode line, not a key list */
        if (ap->cfg.statusline[0]) {
            char *sl = ux_statusline_format(ap->cfg.statusline, ap->cfg.default_model,
                                            ux_mode_label(ap->mode),
                                            ap->root_label ? ap->root_label : "",
                                            ap->cur ? ap->cur->id : "",
                                            ap->root ? ap->root : "");
            snprintf(line, sizeof line, "  %s", sl ? sl : "");
            free(sl);
        } else if (session_working(ap))
            snprintf(line, sizeof line, "  %s%s · esc to interrupt", pill ? pill : "",
                     pill && ap->mode != UX_MODE_MANUAL ? " (shift+tab to cycle)" : "");
        else if (ap->popup.kind != POPUP_NONE && ap->popup.kind != POPUP_COMMANDS && ap->popup.kind != POPUP_FILES)
            snprintf(line, sizeof line, "  %s · ↑↓ select · tab/enter accept · esc close", pill ? pill : "");
        else if (ap->search_active)
            snprintf(line, sizeof line,
                     "  %s · type to search · ctrl+s scope · ↑↓ nav · enter use · tab accept · esc cancel",
                     pill ? pill : "");
        else if (ap->esc_arm && ap->cur && ap->cur->ed.buf.len &&
                 now_ms() - ap->esc_arm_ms < 800)
            snprintf(line, sizeof line, "  esc again to clear · %s", pill ? pill : "");
        else switch (ap->mode) {
            case UX_MODE_ACCEPT_EDITS:
                snprintf(line, sizeof line, "  ⏵⏵ accept edits on (shift+tab to cycle)"); break;
            case UX_MODE_PLAN:
                snprintf(line, sizeof line, "  ⏸ plan mode on (shift+tab to cycle)"); break;
            case UX_MODE_BYPASS:
                snprintf(line, sizeof line, "  ⏵⏵⏵ bypass permissions on (shift+tab to cycle)"); break;
            case UX_MODE_AUTO:
                snprintf(line, sizeof line, "  ⏵⏵ auto mode on (shift+tab to cycle)"); break;
            case UX_MODE_DONT_ASK:
                snprintf(line, sizeof line, "  ⏵⏵ don't ask mode on (shift+tab to cycle)"); break;
            default:
                snprintf(line, sizeof line, "  ⏸ manual mode on%s",
                         ap->cfg.status.command[0] ? "" : " · ? for shortcuts"); break;
        }
    } else {
        char hubhints[256];
        const char *hints;
        if (ap->state == ST_AGENTS_HUB) {
            if (ap->hub_stop.armed)
                hints = "ctrl+x to confirm · esc cancel";
            else if (ap->hub_filter_active)
                hints = "enter resume · space show · type to search · esc close";
            else if (ap->hub_reply_active)
                hints = "enter send · space close · esc cancel";
            else if (ap->hub_spawn_active)
                hints = "enter spawn · esc cancel";
            else if (ap->rename_active)
                hints = "enter save · esc cancel";
            else if (ap->hub_error[0] || (ap->hub_note[0] && !ap->hub_details)) {
                snprintf(hubhints, sizeof hubhints, "%s", ap->hub_error[0] ? ap->hub_error : ap->hub_note);
                hints = hubhints;
            } else {
                ux_hub_hints(W, ap->hub_details, ap->hub_rows_n > 0, hubhints, sizeof hubhints);
                hints = hubhints;
            }
        } else if (ap->state == ST_REWIND)
            hints = ap->rewind_open ? "↑↓ or number select · enter confirm · esc back"
                                    : "↑↓ select · enter choose · esc cancel";
        else if (ap->state == ST_TEAM)
            hints = "↑↓ agent · enter expand · V view · S stop · M message · R resume · A ack · esc back";
        else if (ap->state == ST_SUBAGENT)
            hints = "↑↓/PgUp/PgDn scroll · esc back · read-only";
        else if (ap->state == ST_TASKS)
            hints = ap->tasks_confirm ? "y confirm stop · n cancel"
                                      : "↑↓ select · x stop · X stop visible · s status · a agent · o sort · g group · r refresh · esc back";
        else if (ap->state == ST_CHANGE_REVIEW)
            hints = ap->diff_ask ? "revert this file? ctrl+x to confirm · esc cancel"
                  : "↑↓ files · ↵ diff · A accept · R revert · esc back";
        else if (ap->state == ST_HELP)
            hints = "? or esc close";
        else if (ap->state == ST_PLUGINS)
            hints = plugin_panel_hints(ap->plugins);
        else if (ap->state == ST_SKILLS)
            hints = "↑↓ select · space change · esc save and close";
        else if (ap->state == ST_TRUST_MANAGER)
            hints = ap->trustm_ask ? "ctrl+x to confirm · esc cancel"
                  : "↑↓ select · r revoke · R reset all · g trust current · esc back";
        else if (ap->state == ST_NEW_AGENT && ap->new_ed.buf.len && !ap->opening) {
            const char *m = ux_mode_pill(ap->mode), *on = m ? strstr(m, " on") : NULL;
            if (ap->esc_arm && now_ms() - ap->esc_arm_ms < 800)
                snprintf(hubhints, sizeof hubhints, "esc again to clear · ctrl+y brings a cleared text back");
            else
                snprintf(hubhints, sizeof hubhints, "%.*s · enter to create · esc×2 to clear · ctrl+f to find",
                         on ? (int)(on - m) : 0, m ? m : "");
            hints = hubhints;
        } else
            hints = "? for shortcuts";
        if (pill && pill[0]) snprintf(line, sizeof line, "  %s · %s", pill, hints);
        else snprintf(line, sizeof line, "  %s", hints);
    }
    if (ap->popup.kind == POPUP_HUB) return;        /* the menu says it all */
    if (is_talk(ap)) agents_hint(ap, line, sizeof line);
    if (ap->state == ST_CONVERSATION) {
        Editor *ve = ap->cur ? &ap->cur->ed : &ap->new_ed;
        if (ve->vim && !(ap->cfg.status.command[0] && ap->cfg.status.hide_vim)) {
            char vline[512], reg[32] = "";
            if (ve->vim_register) ux_vim_register_label(ve->vim_register, reg, sizeof reg);
            snprintf(vline, sizeof vline, "  %s%s%s · %.380s", ux_vim_mode_label(ve->vim_mode),
                     reg[0] ? " · " : "", reg, line[0] ? line + 2 : "");
            snprintf(line, sizeof line, "%s", vline);
        }
    }
    if (ap->state == ST_CONVERSATION && ap->cur && ap->cur->goal) {
        char took[32];
        long s = (long)((now_ms() - ap->cur->goal_since) / 1000);
        if (s < 60) snprintf(took, sizeof took, "%lds", s < 0 ? 0 : s);
        else if (s < 3600) snprintf(took, sizeof took, "%ldm", s / 60);
        else snprintf(took, sizeof took, "%ldh %ldm", s / 3600, s / 60 % 60);
        char *rest = xstrdup(line);
        snprintf(line, sizeof line, "  ◎ /goal active %s · %s", took, rest[0] ? rest + 2 : "");
        free(rest);
    }
    /* background work counters (reference: "N background task(s)",
     * "M shell(s)"): sessions still working plus a session being created,
     * and the local shell command running in its worker thread. */
    {
        int nt = ap->pending_create && !ap->opening ? 1 : 0;
        for (size_t i = 0; i < ap->nsess; i++)
            if (ap->sess[i]->status == AG_WORKING && (ap->state != ST_CONVERSATION || ap->sess[i] != ap->cur)) nt++;
        int ns = ap->shell_busy ? 1 : 0;
        size_t used = strlen(line);
        if (nt > 0 && used + 32 < sizeof line)
            used += (size_t)snprintf(line + used, sizeof line - used,
                                    " · %d background task%s", nt, nt == 1 ? "" : "s");
        if (ns > 0 && used + 16 < sizeof line)
            snprintf(line + used, sizeof line - used, " · %d shell%s", ns, ns == 1 ? "" : "s");
    }
    /* the other view, until a turn has ended */
    if (is_talk(ap) && (ap->opening || (ap->cur && !ap->cur->had_turn && !session_working(ap))) && !front_editor(ap)->buf.len &&
        ap->popup.kind == POPUP_NONE && !ap->search_active && !ap->cfg.statusline[0] && strlen(line) + 32 < sizeof line)
        strcat(line, " · ← for agents");
    char asks[64] = "";
    if (is_talk(ap)) {
        int n = 0;
        for (size_t i = 0; i < ap->nsess; i++) n += ap->sess[i]->status == AG_WAITING && ap->sess[i] != ap->cur;
        if (n && strlen(line) + sizeof asks < sizeof line) {
            snprintf(asks, sizeof asks, n == 1 ? "1 session needs an answer" : "%d sessions need an answer", n);
            strcat(line, strstr(line, "for agents") ? " · " : " · ← ");
            strcat(line, asks);
        }
    }
    char *cut = ellipsize(line, W);
    put_text(0, y0, cut, FG_GRAY, 0, W);
    const char *ask = asks[0] ? strstr(cut, asks) : NULL;
    if (ask) {
        char *before = xstrndup(cut, (size_t)(ask - cut));
        put_text(str_disp_width(before), y0, asks, ux_color(UXC_WARNING), 0, W);
        free(before);
    }
    /* the mode in its color */
    const char *on = ap->state == ST_CONVERSATION ? ux_mode_pill(ap->mode) : NULL, *at = on ? strstr(cut, on) : NULL;
    if (at && ap->mode != UX_MODE_MANUAL) {
        char *before = xstrndup(cut, (size_t)(at - cut));
        int x = str_disp_width(before);
        put_text(x, y0, on, ux_mode_color(ap->mode), 0, W - x);
        free(before);
    }
    free(cut);
}

/* ---- in-session agents panel (Execution Engine PRD 15.1) ---- */
static int prefix_width(const char *s, size_t n);

static int team_acked(App *ap, const char *name) {
    for (int i = 0; name && i < ap->team_nack; i++)
        if (!strcmp(ap->team_ack[i], name)) return 1;
    return 0;
}

/* The kind of an agent (its role when it has none of its own) as wide as its
 * column, malloc'd, and the color its definition gives it. */
static char *agent_kind_cell(JVal *a, int width) {
    char *shown = utf8_visible(j_as_str(j_obj_get(a, "type"), j_as_str(j_obj_get(a, "role"), "?")));
    char *cut = ellipsize(shown, width);
    free(shown);
    return cut;
}

static int agent_color_of(JVal *a) {
    static const struct { const char *name; int fg; } C[] = {
        { "red", FG_RED }, { "blue", FG_BLUE }, { "green", FG_GREEN }, { "yellow", FG_YELLOW },
        { "purple", FG_MAGENTA }, { "orange", FG_YELLOW }, { "pink", FG_MAGENTA }, { "cyan", FG_CYAN },
    };
    const char *name = j_as_str(j_obj_get(a, "color"), "");
    for (size_t i = 0; i < sizeof C / sizeof *C; i++) if (!strcmp(C[i].name, name)) return C[i].fg;
    return ux_color(UXC_ACCENT);
}

static void draw_team(App *ap, int y0, int rows) {
    int W = term_w();
    int y = y0;
    if (!ap->team || j_arr_len(ap->team) == 0) {
        put_text(0, y, "No agents on the board.", FG_GRAY, AT_DIM, W);
        return;
    }
    int foot = (ap->team_msg_active || ap->team_search_active ||
                ap->team_save_active || ap->team_export_active ||
                ap->team_import_active || ap->team_note_active ||
                ap->team_search_ed.buf.len || ap->team_filter != UX_TEAM_ALL ||
                ap->team_note[0]) ? 1 : 0;
    int listrows = rows - foot;
    if (listrows < 1) listrows = 1;
    if (ap->team_import_diff) {
        /* read-only roster diff, scrolled by PgUp/PgDn */
        int top = y0;
        if (ap->team_import_warn[0]) {
            const char *w = ap->team_import_warn;
            int wl = 0;
            while (w && *w && wl < 3 && top < y0 + rows - 2) {
                const char *nl = strchr(w, '\n');
                size_t len = nl ? (size_t)(nl - w) : strlen(w);
                char *raw = xstrndup(w, len);
                char *cut = ellipsize(raw, W);
                put_text(0, top++, cut, ux_color(UXC_WARNING), 0, W);
                free(cut); free(raw);
                wl++;
                w = nl ? nl + 1 : w + len;
            }
            if (top < y0 + rows - 1) top++;
        }
        const char *d = ap->team_import_diff;
        int total = 0;
        for (const char *q = d; *q; q++) if (*q == '\n') total++;
        total++;
        int view = rows - 1 - (top - y0);
        if (view < 1) view = 1;
        int maxoff = total > view ? total - view : 0;
        if (ap->team_import_scroll > maxoff) ap->team_import_scroll = maxoff;
        if (ap->team_import_scroll < 0) ap->team_import_scroll = 0;
        int line = 0, shown = 0;
        const char *q = d;
        while (*q && shown < view) {
            const char *nl = strchr(q, '\n');
            size_t len = nl ? (size_t)(nl - q) : strlen(q);
            if (line++ >= ap->team_import_scroll) {
                char *raw = xstrndup(q, len);
                char *cut = ellipsize(raw, W);
                int fg = raw[0] == '+' ? ux_color(UXC_SUCCESS)
                       : raw[0] == '-' ? ux_color(UXC_ERROR)
                       : raw[0] == '~' ? ux_color(UXC_WARNING) : FG_GRAY;
                put_text(0, top + shown++, cut, fg, 0, W);
                free(cut); free(raw);
            }
            q = nl ? nl + 1 : q + len;
        }
        char fhint[160];
        snprintf(fhint, sizeof fhint,
                 "M Markdown · J JSON · D dup: %s · C copy · PgUp/PgDn · Esc",
                 ux_dup_policy_name(ap->team_dup_policy));
        put_text(0, y0 + rows - 1, fhint, FG_GRAY, AT_DIM, W);
        return;
    }
    team_refresh_view(ap);
    size_t n = ap->team_view_n;
    char last_group[64] = "";
    for (size_t i = 0; i < n && y < y0 + listrows; i++) {
        JVal *a = j_arr_get(ap->team, (size_t)ap->team_view[i]);
        if (ap->team_group != UX_TEAM_GROUP_NONE) {
            const char *gk = team_group_key(ap, a);
            if (strcmp(gk, last_group) != 0) {
                snprintf(last_group, sizeof last_group, "%s", gk);
                char hdr[96];
                snprintf(hdr, sizeof hdr, "  %s", gk);
                put_text(0, y++, hdr, ux_color(UXC_ACCENT), AT_BOLD, W);
                if (y >= y0 + listrows) break;
            }
        }
        const char *name = j_as_str(j_obj_get(a, "name"), "?");
        char *role = agent_kind_cell(a, 13);
        const char *status = j_as_str(j_obj_get(a, "status"), "?");
        int depth = (int)j_as_long(j_obj_get(a, "delegation_depth"), 0);
        if (depth < 0) depth = 0;
        if (depth > 4) depth = 4;
        int sel = (int)i == ap->team_sel;
        int marked = team_is_marked(ap, name);
        int name_x = 4 + depth * 2;
        put_text(0, y, sel ? "❯ " : "  ", ux_color(UXC_MENTION), 0, W);
        put_text(2, y, marked ? "▣" : "▢", marked ? ux_color(UXC_ACCENT) : FG_GRAY, 0, W - 2);
        if (depth) put_text(4, y, "└", FG_GRAY, AT_DIM, W - 4);
        put_text(name_x, y, name, sel ? ux_color(UXC_MENTION) : FG_DEFAULT, AT_BOLD, W - name_x);
        int role_x = name_x + 16;
        if (role_x < 24) role_x = 24;
        put_text(role_x, y, role, agent_color_of(a), 0, W - role_x);
        free(role);
        int status_x = role_x + 14;
        if (status_x < 40) status_x = 40;
        char stbuf[96];
        int acked = team_acked(ap, name);
        snprintf(stbuf, sizeof stbuf, "%s%s", status, acked ? " ✓ack" : "");
        put_text(status_x, y, stbuf,
                 acked ? FG_GRAY : strcasestr(status, "run") ? ux_color(UXC_SUCCESS) : FG_GRAY,
                 0, W - status_x);
        long secs = j_as_long(j_obj_get(a, "elapsed_seconds"), 0);
        char age[24];
        if (secs >= 60) snprintf(age, sizeof age, "%ldm%02lds", secs / 60, secs % 60);
        else snprintf(age, sizeof age, "%lds", secs);
        put_right(y, age, FG_GRAY, AT_DIM);
        const char *what = j_as_str(j_obj_get(a, "operation"), "");
        if (!what[0]) what = j_as_str(j_obj_get(a, "task"), "");
        const char *task_text = j_as_str(j_obj_get(a, "task"), "");
        const char *op_text = j_as_str(j_obj_get(a, "operation"), "");
        int what_x = status_x + 12;
        if (what[0] && W > what_x + 8) {
            char *cut = ellipsize(what, W - what_x - 8);
            put_text(what_x, y, cut, FG_GRAY, AT_DIM, W - what_x);
            free(cut);
        }
        if (sel && ap->team_expanded && y + 1 < y0 + listrows) {
            const char *parent = j_as_str(j_obj_get(a, "parent"), "");
            const char *ws = j_as_str(j_obj_get(a, "workspace"), "");
            long restarts = j_as_long(j_obj_get(a, "restarts"), 0);
            long queued = j_as_long(j_obj_get(a, "pending_messages"), 0);
            y++;
            char line[512];
            snprintf(line, sizeof line, "From %s · workspace %s · restarts %ld · queued %ld",
                     parent[0] ? parent : "main", ws[0] ? ws : "shared", restarts, queued);
            char *cut = ellipsize(line, W - name_x - 2);
            put_text(name_x + 2, y++, cut, FG_GRAY, AT_DIM, W - name_x - 2);
            free(cut);
            if (y < y0 + listrows && task_text[0]) {
                cut = ellipsize(task_text, W - name_x - 2);
                put_text(name_x + 2, y++, cut, FG_GRAY, AT_DIM, W - name_x - 2);
                free(cut);
            }
            if (y < y0 + listrows && op_text[0]) {
                cut = ellipsize(op_text, W - name_x - 2);
                put_text(name_x + 2, y++, cut, FG_GRAY, AT_DIM, W - name_x - 2);
                free(cut);
            }
            if (y < y0 + listrows) {
                const char *nt = agent_note(ap, name);
                snprintf(line, sizeof line, "note: %s", nt[0] ? nt : "(none)");
                put_text(name_x + 2, y++, line, FG_GRAY, AT_DIM, W - name_x - 2);
            }
            if (y < y0 + listrows) {
                snprintf(line, sizeof line,
                         "S stop %s · M message %s · R resume %s · A ack %s",
                         ux_agent_action_enabled(status, 's') ? "on" : "off",
                         ux_agent_action_enabled(status, 'm') ? "on" : "off",
                         ux_agent_action_enabled(status, 'r') ? "on" : "off",
                         ux_agent_action_enabled(status, 'a') ? "on" : "off");
                put_text(name_x + 2, y++, line, FG_GRAY, AT_DIM, W - name_x - 2);
            }
        }
        y++;
    }
    if (ap->team_note_active) {
        char label[80];
        snprintf(label, sizeof label, "Note %s: ", ap->team_note_id);
        int lw = str_disp_width(label);
        put_text(0, y0 + rows - 1, label, FG_GRAY, AT_DIM, W);
        put_text(lw, y0 + rows - 1, ap->team_note_ed.buf.s, FG_DEFAULT, 0, W - lw);
        int cx = lw + prefix_width(ap->team_note_ed.buf.s, ap->team_note_ed.cur);
        if (cx < W) put_cell(cx, y0 + rows - 1, ' ', FG_DEFAULT, AT_REV);
        put_right(y0 + rows - 1, "enter save · esc cancel", FG_GRAY, AT_DIM);
        return;
    }
    if (ap->team_import_active) {
        const char *label = "Import roster (Markdown/JSON): ";
        int lw = str_disp_width(label);
        put_text(0, y0 + rows - 1, label, FG_GRAY, AT_DIM, W);
        char flat[512];
        size_t fi = 0;
        for (const char *q = ap->team_import_ed.buf.s; q && *q && fi < sizeof flat - 2; q++)
            flat[fi++] = *q == '\n' ? ' ' : *q;
        flat[fi] = 0;
        put_text(lw, y0 + rows - 1, flat, FG_DEFAULT, 0, W - lw);
        put_right(y0 + rows - 1, "enter diff · esc cancel", FG_GRAY, AT_DIM);
        return;
    }
    if (ap->team_save_active) {
        const char *label = ap->team_save_confirm ? "Confirm roster save: " : "Save roster: ";
        int lw = str_disp_width(label);
        put_text(0, y0 + rows - 1, label, FG_GRAY, AT_DIM, W);
        put_text(lw, y0 + rows - 1, ap->team_save_ed.buf.s, FG_DEFAULT, 0, W - lw);
        int cx = lw + prefix_width(ap->team_save_ed.buf.s, ap->team_save_ed.cur);
        if (cx < W) put_cell(cx, y0 + rows - 1, ' ', FG_DEFAULT, AT_REV);
        put_right(y0 + rows - 1, ap->team_save_confirm ? "enter write · esc cancel"
                                                      : "enter next · esc cancel",
                  FG_GRAY, AT_DIM);
        return;
    }
    if (ap->team_export_active) {
        char line[256];
        snprintf(line, sizeof line, "Roster: %s · J JSON · M Markdown · C copy · S save · Esc close",
                 ux_roster_format_name(ap->team_export_format));
        char *cut = ellipsize(line, W);
        put_text(0, y0 + rows - 1, cut, FG_GRAY, AT_DIM, W);
        free(cut);
        return;
    }
    if (ap->team_msg_active) {
        int yb = y0 + rows - 1;
        char label[80];
        if (ap->team_msg_nt > 1)
            snprintf(label, sizeof label, "Message %d agents: ", ap->team_msg_nt);
        else if (ap->team_msg_nt == 1)
            snprintf(label, sizeof label, "Message %s: ", ap->team_msg_targets[0]);
        else
            snprintf(label, sizeof label, "Message: ");
        int lw = str_disp_width(label);
        put_text(0, yb, label, FG_GRAY, AT_DIM, W);
        put_text(lw, yb, ap->team_msg_ed.buf.s, FG_DEFAULT, 0, W - lw);
        int cx = lw + prefix_width(ap->team_msg_ed.buf.s, ap->team_msg_ed.cur);
        if (cx < W) put_cell(cx, yb, ' ', FG_DEFAULT, AT_REV);
        const char *hint = "enter send · esc cancel";
        if (W - lw - (int)ap->team_msg_ed.buf.len > (int)strlen(hint) + 2)
            put_right(yb, hint, FG_GRAY, AT_DIM);
    } else if (ap->team_search_active) {
        const char *label = "Search: ";
        int lw = str_disp_width(label);
        put_text(0, y0 + rows - 1, label, FG_GRAY, AT_DIM, W);
        put_text(lw, y0 + rows - 1, ap->team_search_ed.buf.s, FG_DEFAULT, 0, W - lw);
        int cx = lw + prefix_width(ap->team_search_ed.buf.s, ap->team_search_ed.cur);
        if (cx < W) put_cell(cx, y0 + rows - 1, ' ', FG_DEFAULT, AT_REV);
        put_right(y0 + rows - 1, "enter apply · esc clear", FG_GRAY, AT_DIM);
    } else if (ap->team_search_ed.buf.len || ap->team_filter != UX_TEAM_ALL) {
        char line[256];
        snprintf(line, sizeof line, "filter: %s · %s · sort: %s · group: %s%s",
                 ap->team_search_ed.buf.len ? ap->team_search_ed.buf.s : "*",
                 ux_team_filter_name(ap->team_filter),
                 ux_team_sort_name(ap->team_sort),
                 ux_team_group_name(ap->team_group),
                 ap->team_nmarked ? " · MARKED" : "");
        char *cut = ellipsize(line, W);
        put_text(0, y0 + rows - 1, cut, FG_GRAY, AT_DIM, W);
        free(cut);
    } else if (ap->team_note[0]) {
        char *cut = ellipsize(ap->team_note, W);
        put_text(0, y0 + rows - 1, cut, ap->team_note_err ? ux_color(UXC_ERROR) : FG_GRAY, 0, W);
        free(cut);
    }
}

/* ---- read-only subagent transcript ---- */
typedef struct { const char *text; char *owned; int logical; } DispLine;

static void disp_add(DispLine **v, size_t *n, size_t *cap, const char *text,
                     char *owned, int logical) {
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 64;
        *v = xrealloc(*v, *cap * sizeof **v);
    }
    (*v)[*n].text = text;
    (*v)[*n].owned = owned;
    (*v)[*n].logical = logical;
    (*n)++;
}

static void draw_subagent(App *ap, int y0, int rows) {
    int W = term_w();
    char bc[256];
    ux_agent_breadcrumb(ap->subagent_parent, ap->subagent_name, bc, sizeof bc);
    const char *nt = agent_note(ap, ap->subagent_name);
    if (nt[0]) {
        size_t l = strlen(bc);
        snprintf(bc + l, sizeof bc - l, " · note: %s", nt);
    }
    put_text(0, y0, bc, FG_DEFAULT, AT_BOLD, W);
    char right[64];
    snprintf(right, sizeof right, "%s · %lds · read-only",
             ap->subagent_status[0] ? ap->subagent_status : "?", ap->subagent_elapsed);
    put_right(y0, right, FG_GRAY, AT_DIM);
    if (rows < 3) return;

    int viewrows = rows - 2;
    DispLine *d = NULL; size_t dn = 0, dcap = 0;
    for (size_t i = 0; i < ap->subagent_nlines; i++) {
        const char *s = ap->subagent_lines[i];
        if (!ap->subagent_wrap) {
            disp_add(&d, &dn, &dcap, s, NULL, (int)i);
            continue;
        }
        size_t len = strlen(s), pos = 0;
        if (len == 0) { disp_add(&d, &dn, &dcap, "", NULL, (int)i); continue; }
        while (pos < len) {
            size_t seg = pos;
            int wsum = 0;
            while (pos < len) {
                size_t j = pos; int cw = 0;
                utf8_next(s, len, &j, &cw);
                if (wsum + cw > W && wsum > 0) break;
                wsum += cw;
                pos = j;
            }
            char *chunk = xstrndup(s + seg, pos - seg);
            disp_add(&d, &dn, &dcap, chunk, chunk, (int)i);
        }
    }

    int maxoff = dn > (size_t)viewrows ? (int)dn - viewrows : 0;
    if (ap->subagent_off > maxoff) ap->subagent_off = maxoff;
    if (ap->subagent_off < 0) ap->subagent_off = 0;
    int start = dn > (size_t)(ap->subagent_off + viewrows)
                ? (int)dn - ap->subagent_off - viewrows : 0;
    if (ap->subagent_match >= 0) {
        int target = -1;
        for (size_t i = 0; i < dn; i++)
            if (d[i].logical == ap->subagent_match) { target = (int)i; break; }
        if (target >= 0 && (target < start || target >= start + viewrows)) {
            int top = target - viewrows / 2;
            if (top < 0) top = 0;
            ap->subagent_off = (int)dn - viewrows - top;
            if (ap->subagent_off < 0) ap->subagent_off = 0;
            if (ap->subagent_off > maxoff) ap->subagent_off = maxoff;
            start = dn > (size_t)(ap->subagent_off + viewrows)
                    ? (int)dn - ap->subagent_off - viewrows : 0;
        }
    }

    for (int r = 0; r < viewrows && start + r < (int)dn; r++) {
        DispLine *line = &d[start + r];
        const char *text = line->text;
        int fg = FG_GRAY, attr = AT_DIM;
        if (!strncmp(text, "❯ ", strlen("❯ ")) || !strncmp(text, "● ", strlen("● "))) {
            fg = FG_DEFAULT; attr = 0;
        } else if (!strncmp(text, "⏺ ", strlen("⏺ "))) {
            fg = FG_GRAY; attr = 0;
        } else if (!strncmp(text, "✗ ", strlen("✗ "))) {
            fg = ux_color(UXC_ERROR); attr = 0;
        }
        if (line->logical == ap->subagent_match) attr |= AT_REV;
        char *cut = ellipsize(text, W);
        put_text(0, y0 + 1 + r, cut, fg, attr, W);
        free(cut);
    }
    for (size_t i = 0; i < dn; i++) free(d[i].owned);
    free(d);

    int fy = y0 + rows - 1;
    if (ap->subagent_save_active) {
        const char *label = ap->subagent_save_confirm ? "Confirm save: " : "Save as: ";
        int lw = str_disp_width(label);
        put_text(0, fy, label, FG_GRAY, AT_DIM, W);
        put_text(lw, fy, ap->subagent_save_ed.buf.s, FG_DEFAULT, 0, W - lw);
        int cx = lw + prefix_width(ap->subagent_save_ed.buf.s, ap->subagent_save_ed.cur);
        if (cx < W) put_cell(cx, fy, ' ', FG_DEFAULT, AT_REV);
        put_right(fy, ap->subagent_save_confirm ? "enter write · esc cancel"
                                                : "enter next · esc cancel",
                  FG_GRAY, AT_DIM);
        return;
    }
    if (ap->subagent_msg_active) {
        char label[80];
        snprintf(label, sizeof label, "Message %s: ", ap->subagent_name);
        int lw = str_disp_width(label);
        put_text(0, fy, label, FG_GRAY, AT_DIM, W);
        put_text(lw, fy, ap->subagent_msg_ed.buf.s, FG_DEFAULT, 0, W - lw);
        int cx = lw + prefix_width(ap->subagent_msg_ed.buf.s, ap->subagent_msg_ed.cur);
        if (cx < W) put_cell(cx, fy, ' ', FG_DEFAULT, AT_REV);
        put_right(fy, "enter send · esc cancel", FG_GRAY, AT_DIM);
        return;
    }
    if (ap->subagent_search_active) {
        const char *label = "Find: ";
        int lw = str_disp_width(label);
        put_text(0, fy, label, FG_GRAY, AT_DIM, W);
        put_text(lw, fy, ap->subagent_search_ed.buf.s, FG_DEFAULT, 0, W - lw);
        int cx = lw + prefix_width(ap->subagent_search_ed.buf.s, ap->subagent_search_ed.cur);
        if (cx < W) put_cell(cx, fy, ' ', FG_DEFAULT, AT_REV);
        put_right(fy, "enter search · esc cancel", FG_GRAY, AT_DIM);
        return;
    }
    char foot[256];
    if (ap->subagent_note[0])
        snprintf(foot, sizeof foot, "%s", ap->subagent_note);
    else
        snprintf(foot, sizeof foot,
                 "read-only content · m message · t retry · / find · y/Y copy · w wrap · f follow · S summary · F format · s save · P pause · R resume · X stop · p parent · g lead · [ ] child · esc back");
    char *cut = ellipsize(foot, W - 24);
    put_text(0, fy, cut, FG_GRAY, AT_DIM, W);
    free(cut);
    char pos[192];
    if (ap->subagent_query[0])
        snprintf(pos, sizeof pos, "%s · %d hit", ap->subagent_query,
                 ap->subagent_match >= 0 ? ap->subagent_match + 1 : 0);
    else {
        char follow[64];
        ux_follow_label(ap->subagent_follow, ap->subagent_new_lines, follow, sizeof follow);
        snprintf(pos, sizeof pos, "%d/%d · wrap %s · %s",
                 start + viewrows > (int)dn ? (int)dn : start + viewrows, (int)dn,
                 ap->subagent_wrap ? "on" : "off", follow);
    }
    put_right(fy, pos, FG_GRAY, AT_DIM);
}

/* ---- background terminal task manager ---- */
static const char *task_status_name(int f) {
    return f == 1 ? "running" : f == 2 ? "finished" : "all";
}

static const char *task_sort_name(int s) {
    return s == 1 ? "runtime" : s == 2 ? "status" : "default";
}

static void task_runtime(int seconds, char *buf, size_t n) {
    if (seconds >= 60) snprintf(buf, n, "%dm%02ds", seconds / 60, seconds % 60);
    else snprintf(buf, n, "%ds", seconds);
}

static void draw_tasks(App *ap, int y0, int rows) {
    int W = term_w();
    ap->tasks_hit_n = 0;
    sb_clear(&ap->pane_copy);
    snprintf(ap->pane_copy_kind, sizeof ap->pane_copy_kind, "task");
    JVal *procs = ap->tasks ? j_obj_get(ap->tasks, "processes") : NULL;
    size_t total = procs ? j_arr_len(procs) : 0;
    int y = y0;
    char bar[512];
    snprintf(bar, sizeof bar,
             "filter: %s · agent: %s · sort: %s · group: %s",
             task_status_name(ap->tasks_status_filter),
             ap->tasks_agent_filter[0] ? ap->tasks_agent_filter : "all",
             task_sort_name(ap->tasks_sort),
             ap->tasks_group ? "by agent" : "off");
    put_text(0, y++, bar, FG_GRAY, AT_DIM, W);
    if (total == 0) {
        put_text(0, y++, "No background tasks.", FG_GRAY, AT_DIM, W);
        put_text(0, y, "Terminal tools (start/read/stop) appear here while they run.",
                 FG_GRAY, AT_DIM, W);
        return;
    }
    if (ap->tasks_order_n == 0) {
        put_text(0, y, "No tasks match these filters.", FG_GRAY, AT_DIM, W);
        return;
    }
    const char *group = NULL;
    for (size_t row = 0; row < ap->tasks_order_n && y < y0 + rows; row++) {
        size_t i = (size_t)ap->tasks_order[row];
        JVal *p = j_arr_get(procs, i);
        int sel = (int)row == ap->tasks_sel;
        const char *pid = j_as_str(j_obj_get(p, "proc_id"), "?");
        const char *cmd = j_as_str(j_obj_get(p, "command"), "");
        const char *agent = j_as_str(j_obj_get(p, "agent"), "");
        int running = j_as_bool(j_obj_get(p, "running"), 0);
        int exitc = (int)j_as_long(j_obj_get(p, "exit_code"), -1);
        int runtime = (int)j_as_long(j_obj_get(p, "runtime_seconds"), 0);
        if (ap->tasks_group && (!group || strcmp(group, agent))) {
            group = agent;
            char head[256];
            snprintf(head, sizeof head, "─ %s %s", agent[0] ? agent : "(no agent)",
                     "────────────────────────────────────────");
            put_text(0, y++, head, ux_color(UXC_ACCENT), AT_DIM, W);
            if (y >= y0 + rows) break;
        }
        char rt[24], status[40];
        task_runtime(runtime, rt, sizeof rt);
        if (j_as_bool(j_obj_get(p, "waiting"), 0)) snprintf(status, sizeof status, "scheduled");
        else if (running) snprintf(status, sizeof status, "running %s", rt);
        else snprintf(status, sizeof status, "done");
        if (ap->tasks_hit_n < 64) {
            ap->tasks_hit_y[ap->tasks_hit_n] = y;
            ap->tasks_hit_row[ap->tasks_hit_n] = (int)row;
            ap->tasks_hit_n++;
        }
        put_text(0, y, sel ? "❯ " : "  ", ux_color(UXC_MENTION), 0, W);
        char rowbuf[700];
        snprintf(rowbuf, sizeof rowbuf, "%s%s  %-12s  %s  %s", isdigit((unsigned char)*pid) ? "proc-" : "", pid, status,
                 agent[0] ? agent : "-", cmd);
        if (sel) sb_add(&ap->pane_copy, rowbuf);
        put_text(2, y, rowbuf, sel ? ux_color(UXC_MENTION) : running ? FG_DEFAULT : FG_GRAY, 0, W - 2);
        if (!running && exitc >= 0) {
            char ec[32];
            snprintf(ec, sizeof ec, "exit %d", exitc);
            put_right(y, ec, exitc == 0 ? ux_color(UXC_SUCCESS) : ux_color(UXC_ERROR), 0);
        }
        y++;
        if (sel) {
            const char *out = j_as_str(j_obj_get(p, "output"), "");
            size_t lines = count_lines(out);
            size_t skip = lines > 6 ? lines - 6 : 0;
            const char *q = out;
            size_t lineNo = 0;
            while (q && *q && y < y0 + rows - 1) {
                const char *nl = strchr(q, '\n');
                size_t len = nl ? (size_t)(nl - q) : strlen(q);
                if (lineNo++ >= skip) {
                    char *line = xstrndup(q, len);
                    put_text(4, y, line, FG_GRAY, AT_DIM, W - 4);
                    free(line);
                    y++;
                }
                if (!nl) break;
                q = nl + 1;
            }
            if (lines == 0) put_text(4, y++, "(no output yet)", FG_GRAY, AT_DIM, W - 4);
            if (ap->tasks_confirm) {
                char ask[96];
                if (ap->tasks_confirm == 2)
                    snprintf(ask, sizeof ask, "Stop %d running task(s) shown?  y confirm · n cancel", ap->tasks_stop_n);
                else
                    snprintf(ask, sizeof ask, "Stop proc-%s?  y confirm · n cancel", pid);
                put_text(4, y++, ask, ux_color(UXC_WARNING), AT_BOLD, W - 4);
            }
        }
    }
}

/* hub rendering */
/* The three sections of Claude Code's agents view. */
static int hub_rank(AgentStatus s) {
    return s == AG_WAITING ? 0 : s == AG_WORKING ? 1 : 3;
}
static const char *hub_section_name(int rank) {
    return rank == 0 ? "Needs input" : rank == 1 ? "Working" : "Completed";
}
static const char *hub_section_desc(int rank) {
    return rank == 0 ? "Sessions that have a question or need your decision land here"
         : rank == 1 ? "Sessions at work, even after you exit"
         : "Finished sessions wait here for you to review";
}
/* stable order by urgency so the hub reads like Claude's agents view */
static void hub_sort(App *ap) {
    for (size_t i = 1; i < ap->nsess; i++) {
        TuiSession *t = ap->sess[i];
        size_t j = i;
        while (j > 0 && hub_rank(ap->sess[j - 1]->status) > hub_rank(t->status)) {
            ap->sess[j] = ap->sess[j - 1];
            j--;
        }
        ap->sess[j] = t;
    }
}

/* Ctrl+F narrows the hub to sessions whose id, task, project, state or
 * lifecycle section contains the query (case-insensitive). */
static int hub_matches(App *ap, TuiSession *t, const char *q) {
    if (app_session_blank(ap, t)) return 0;         /* nothing was said in it yet */
    if (!q[0]) return 1;
    return strcasestr(t->id, q) || strcasestr(t->task, q) ||
           strcasestr(t->project, q) || strcasestr(t->state, q) ||
           strcasestr(hub_section_name(hub_rank(t->status)), q);
}

void hub_refresh(App *ap) {
    char keep[32] = "";
    if (ap->hub_rows && ap->hub_sel >= 0 && (size_t)ap->hub_sel < ap->hub_rows_n) {
        HubRow *row = &ap->hub_rows[ap->hub_sel];
        if (row->header) snprintf(keep, sizeof keep, "h%d", row->rank);
        else snprintf(keep, sizeof keep, "s%s", row->sess->id);
    }
    hub_sort(ap);
    free(ap->hub_rows);
    ap->hub_rows = xmalloc((ap->nsess + 6) * sizeof *ap->hub_rows);
    ap->hub_rows_n = 0;
    const char *q = ap->hub_filter_ed.buf.s;
    int rank_count[6] = {0};
    for (size_t i = 0; i < ap->nsess; i++)
        if (hub_matches(ap, ap->sess[i], q)) rank_count[hub_rank(ap->sess[i]->status)]++;

    int last = -1;
    for (size_t i = 0; i < ap->nsess; i++) {
        TuiSession *t = ap->sess[i];
        if (!hub_matches(ap, t, q)) continue;
        if (!t->since || t->since_status != t->status) { t->since = now_ms(); t->since_status = t->status; }
        int r = hub_rank(t->status);
        if (!ap->hub_compact && r != last) {
            ap->hub_rows[ap->hub_rows_n++] = (HubRow){ .header = 1, .rank = r, .count = rank_count[r] };
            last = r;
        }
        if (!ap->hub_compact && ap->hub_collapsed[r]) continue;
        ap->hub_rows[ap->hub_rows_n++] = (HubRow){ .rank = r, .sess = t };
    }
    /* A status change reorders the list; follow the selected row instead of
     * leaving the index pointing at whatever took its place. */
    if (keep[0]) {
        for (size_t i = 0; i < ap->hub_rows_n; i++) {
            HubRow *row = &ap->hub_rows[i];
            char key[32];
            if (row->header) snprintf(key, sizeof key, "h%d", row->rank);
            else snprintf(key, sizeof key, "s%s", row->sess->id);
            if (!strcmp(key, keep)) { ap->hub_sel = (int)i; return; }
        }
    }
    if (ap->hub_sel >= (int)ap->hub_rows_n)
        ap->hub_sel = ap->hub_rows_n ? (int)ap->hub_rows_n - 1 : 0;
    if (ap->hub_sel < 0) ap->hub_sel = 0;
    /* Opening the hub (or losing the selected row to a filter) should land
     * on a session when one is visible, not on its section header. */
    if (ap->hub_rows_n && ap->hub_rows[ap->hub_sel].header)
        for (size_t i = 0; i < ap->hub_rows_n; i++)
            if (!ap->hub_rows[i].header) { ap->hub_sel = (int)i; break; }
}

/* Rank of a hub row: its section for a header, its status group otherwise. */
static int hub_row_rank(HubRow *row) { return row->header ? row->rank : hub_rank(row->sess->status); }

/* Alt+Up/Down: move the selection to the header of the previous/next group. */
void hub_jump_group(App *ap, int dir) {
    hub_refresh(ap);
    if (ap->hub_rows_n == 0) return;
    int rank = hub_row_rank(&ap->hub_rows[ap->hub_sel]);
    for (int r = rank + dir; r >= 0 && r <= 5; r += dir) {
        for (size_t i = 0; i < ap->hub_rows_n; i++)
            if (ap->hub_rows[i].header && ap->hub_rows[i].rank == r) { ap->hub_sel = (int)i; return; }
    }
}

static int hub_status_color(AgentStatus s) {
    switch (s) {
        case AG_WORKING: return ux_color(UXC_ACCENT);
        case AG_WAITING: return ux_color(UXC_WARNING);
        case AG_FAILED:  return ux_color(UXC_ERROR);
        case AG_DONE:    return ux_color(UXC_SUCCESS);
        default:         return FG_GRAY;
    }
}

/* The first line of a text, cut to a width */
static char *one_line(const char *s, int w) {
    char *line = xstrndup(s, strcspn(s, "\n")), *cut = ellipsize(line, w);
    free(line);
    return cut;
}

static const char *hub_status_str(TuiSession *t, char *buf, size_t n) {
    if (t->status == AG_STOPPED) snprintf(buf, n, "stopped");
    else if (t->hung) snprintf(buf, n, "not responding");
    else if (!t->responds) snprintf(buf, n, "dead");
    else switch (t->status) {
        case AG_WORKING: snprintf(buf, n, "working"); break;
        case AG_WAITING: snprintf(buf, n, "needs input"); break;
        case AG_DONE:    snprintf(buf, n, "done"); break;
        case AG_FAILED:  snprintf(buf, n, "failed"); break;
        case AG_STOPPED: break;
        default:         snprintf(buf, n, "ready"); break;
    }
    return buf;
}

/* Optional session metadata: model and context use. Empty when the session
 * is old or its provider does not report context stats. */
static const char *hub_meta_str(TuiSession *t, char *buf, size_t n) {
    if (t->context_known && t->context_window > 0)
        snprintf(buf, n, "%s%s%d%% ctx", t->model[0] ? t->model : "",
                 t->model[0] ? " · " : "", t->context_pct);
    else
        snprintf(buf, n, "%s", t->model);
    return buf;
}

/* One row: sign, title, what it is about now, for how long. */
static void draw_hub_row(App *ap, int y, TuiSession *t, int sel, int W) {
    if (ap->state == ST_NEW_AGENT && ap->new_ed.buf.len) sel = 0;       /* Enter creates one */
    if (sel) put_text(0, y, "❯", ux_color(UXC_ACCENT), 0, W);
    put_text(2, y, t->status == AG_WORKING || t->status == AG_WAITING ? "✻" : "∙", hub_status_color(t->status), 0, W - 2);
    char age[16], name[40], st[24];
    long s = (long)((now_ms() - t->since) / 1000);
    if (s < 60) snprintf(age, sizeof age, "%lds", s < 0 ? 0 : s);
    else if (s < 3600) snprintf(age, sizeof age, "%ldm", s / 60);
    else if (s < 86400) snprintf(age, sizeof age, "%ldh", s / 3600);
    else snprintf(age, sizeof age, "%ldd", s / 86400);
    put_right(y, age, FG_GRAY, 0);
    snprintf(name, sizeof name, "session-%s", t->id);
    int tw = W >= 90 ? 24 : W / 4 + 2;
    char *title = one_line(t->task[0] ? t->task : t == ap->cur ? "current session" : name, tw);
    put_text(4, y, title, FG_DEFAULT, sel ? AT_BOLD : 0, tw);
    free(title);
    int stuck = t->status != AG_STOPPED && (t->hung || !t->responds);
    const char *what = t->respawn.note[0] ? t->respawn.note
                     : stuck || t->status == AG_FAILED || t->status == AG_STOPPED ? hub_status_str(t, st, sizeof st)
                     : t->op[0] ? t->op : NULL;
    for (size_t i = t->conv.n; !what && i-- > 0;)        /* what it said last */
        if (t->conv.msgs[i]->type == MSG_AGENT && t->conv.msgs[i]->text && t->conv.msgs[i]->text[0]) what = t->conv.msgs[i]->text;
    if (!what) what = path_base(t->project);
    int x = 4 + tw + 2, room = W - x - 6;
    if (room < 4) return;
    char *cut = one_line(what, room);
    put_text(x, y, cut, stuck ? ux_color(UXC_ERROR) : t->respawn.note[0] ? ux_color(UXC_WARNING) : FG_GRAY, 0, room);
    free(cut);
}

static int prefix_width(const char *s, size_t n) {
    int w = 0; size_t i = 0;
    while (i < n) { int cw; utf8_next(s, n, &i, &cw); w += cw; }
    return w;
}

static void draw_rename_bar(App *ap, int y, int W) {
    char label[64];
    snprintf(label, sizeof label, "Rename session-%s: ", ap->rename_id);
    int lw = str_disp_width(label);
    put_text(0, y, label, FG_GRAY, AT_DIM, W);
    char *rdisp = ux_bidi_clip(ap->rename_ed.buf.s, W - lw);
    put_text(lw, y, rdisp, FG_DEFAULT, 0, W - lw);
    free(rdisp);
    int cx = lw + utf8_bidi_col(ap->rename_ed.buf.s, ap->rename_ed.cur);
    if (cx < W) put_cell(cx, y, ' ', FG_DEFAULT, AT_REV);
    const char *hint = "enter save · esc cancel";
    if (W - lw - (int)ap->rename_ed.buf.len > (int)strlen(hint) + 2)
        put_right(y, hint, FG_GRAY, AT_DIM);
}

static void draw_spawn_bar(App *ap, int y, int W) {
    const char *label = "New subagent: ";
    int lw = str_disp_width(label);
    put_text(0, y, label, FG_GRAY, AT_DIM, W);
    char *sdisp = ux_bidi_clip(ap->hub_spawn_ed.buf.s, W - lw);
    put_text(lw, y, sdisp, FG_DEFAULT, 0, W - lw);
    free(sdisp);
    int cx = lw + utf8_bidi_col(ap->hub_spawn_ed.buf.s, ap->hub_spawn_ed.cur);
    if (cx < W) put_cell(cx, y, ' ', FG_DEFAULT, AT_REV);
    const char *hint = "enter spawn · esc cancel";
    if (W - lw - (int)ap->hub_spawn_ed.buf.len > (int)strlen(hint) + 2)
        put_right(y, hint, FG_GRAY, AT_DIM);
}

/* Framed one-line reply composer, like the reference's hub reply box. */
static void draw_reply_box(App *ap, int y, int W) {
    TuiSession *t = app_session_by_id(ap, ap->hub_reply_id);
    const char *title = t && t->task[0] ? t->task : "reply";
    const char *busy = t && t->status == AG_WORKING ? " · session busy (reply will queue)" : "";
    Sb top, bot;
    sb_init(&top); sb_init(&bot);
    sb_addf(&top, "╭─ %s%s ", title, busy);
    sb_add(&bot, "╰");
    while (str_disp_width(top.s) < W - 1) sb_add(&top, "─");
    while (str_disp_width(bot.s) < W - 1) sb_add(&bot, "─");
    sb_add(&top, "╮");
    sb_add(&bot, "╯");
    char *tcut = ellipsize(top.s, W), *bcut = ellipsize(bot.s, W);
    put_text(0, y, tcut, FG_GRAY, AT_DIM, W);
    put_text(0, y + 2, bcut, FG_GRAY, AT_DIM, W);
    free(tcut); free(bcut); sb_free(&top); sb_free(&bot);

    put_text(0, y + 1, "│ ", FG_GRAY, AT_DIM, W);
    int avail = W > 4 ? W - 3 : 1;
    const char *text = ap->hub_reply_ed.buf.len ? ap->hub_reply_ed.buf.s : "reply";
    char *ydisp = ux_bidi_clip(text, avail);
    int dim = ap->hub_reply_ed.buf.len ? 0 : AT_DIM;
    put_text(2, y + 1, ydisp, ap->hub_reply_ed.buf.len ? FG_DEFAULT : FG_GRAY, dim, avail);
    free(ydisp);
    int cx = 2 + utf8_bidi_col(ap->hub_reply_ed.buf.s, ap->hub_reply_ed.cur);
    if (cx < W - 1) put_cell(cx, y + 1, ' ', FG_DEFAULT, AT_REV);
    put_text(W - 1, y + 1, "│", FG_GRAY, AT_DIM, 1);
}

static void draw_filter_bar(App *ap, int y, int W) {
    const char *label = "Filter: ";
    int lw = str_disp_width(label);
    put_text(0, y, label, FG_GRAY, AT_DIM, W);
    put_text(lw, y, ap->hub_filter_ed.buf.s, FG_DEFAULT, 0, W - lw);
    if (ap->hub_filter_active) {
        int cx = lw + prefix_width(ap->hub_filter_ed.buf.s, ap->hub_filter_ed.cur);
        if (cx < W) put_cell(cx, y, ' ', FG_DEFAULT, AT_REV);
    }
    const char *hint = ap->hub_filter_active ? "enter apply · esc clear"
                                            : "ctrl+f edit · esc clear";
    if (W - lw - (int)ap->hub_filter_ed.buf.len > (int)strlen(hint) + 2)
        put_right(y, hint, FG_GRAY, AT_DIM);
}

/* ---- hub details pane (Tab): metadata + agent.list mirror ---- */

static int hub_agent_status_color(const char *s) {
    if (strcasestr(s, "run") || strcasestr(s, "work") ||
        strcasestr(s, "complet") || strcasestr(s, "done"))
        return ux_color(UXC_SUCCESS);
    if (strcasestr(s, "wait") || strcasestr(s, "approv"))
        return ux_color(UXC_WARNING);
    if (strcasestr(s, "fail") || strcasestr(s, "stop"))
        return ux_color(UXC_ERROR);
    return FG_GRAY;
}

/* one agent row: name, kind, status (agent.list fields) */
static void draw_hub_agent_row(int y, int W, JVal *a, int compact, int sel) {
    const char *name = j_as_str(j_obj_get(a, "name"), "?");
    char *role = agent_kind_cell(a, compact ? 20 : 9);
    const char *status = j_as_str(j_obj_get(a, "status"), "?");
    int depth = (int)j_as_long(j_obj_get(a, "delegation_depth"), 0);
    if (depth < 0) depth = 0;
    if (depth > 4) depth = 4;
    int stfg = hub_agent_status_color(status);
    if (compact) {
        char line[256];
        snprintf(line, sizeof line, "%s%*s%s %s", sel ? "❯ " : " ",
                 depth * 2, "", name, role);
        put_text(0, y, line, FG_DEFAULT, sel ? AT_BOLD : 0, W);
        int lw = str_disp_width(line);
        int sw = str_disp_width(status);
        if (lw + sw + 2 <= W) put_text(lw + 1, y, status, stfg, 0, W - lw - 1);
    } else {
        if (sel) put_text(0, y, "❯", ux_color(UXC_ACCENT), 0, W);
        if (depth) put_text(2, y, "└", FG_GRAY, AT_DIM, W);
        int nx = 2 + depth * 2;
        put_text(nx, y, name, FG_DEFAULT, sel ? AT_BOLD : 0, W - nx);
        if (W > 24) put_text(18, y, role, agent_color_of(a), 0, W - 18);
        if (W > 34) put_text(28, y, status, stfg, 0, W - 28);
    }
    free(role);
}

/* Details pane: session id / project / task / status / process state plus
 * the agents in the session. Rows are compacted (short labels, joined
 * status line) below 56 columns so 60x20 and 40x16 stay usable. */
static void draw_hub_details(App *ap, int y0, int rows, int W) {
    if (rows <= 0 || ap->hub_rows_n == 0) return;
    int y = y0, ymax = y0 + rows;
    TuiSession *t = ap->hub_rows[ap->hub_sel].sess;
    if (!t) return;
    int compact = W < 56;

    char hdr[96];
    snprintf(hdr, sizeof hdr, "Details · session-%s", t->id);
    put_text(0, y, hdr, ux_color(UXC_ACCENT), AT_BOLD, W);
    if (W >= 48) put_right(y, "tab close", FG_GRAY, AT_DIM);
    y++;
    if (y >= ymax) return;

    char line[1400];
    snprintf(line, sizeof line, "  %s%s", compact ? "proj " : "project  ",
             t->project[0] ? t->project : "·");
    char *cut = ellipsize(line, W);
    put_text(0, y, cut, FG_GRAY, 0, W);
    free(cut);
    y++;
    if (y >= ymax) return;

    snprintf(line, sizeof line, "  %s%s", compact ? "task " : "task     ",
             t->task[0] ? t->task : "(untitled)");
    cut = ellipsize(line, W);
    put_text(0, y, cut, FG_DEFAULT, 0, W);
    free(cut);
    y++;
    if (y >= ymax) return;

    char st[24];
    hub_status_str(t, st, sizeof st);
    if (compact)
        snprintf(line, sizeof line, "  stat %s · proc %s", st,
                 t->responds && !t->hung ? t->state : "unreachable");
    else
        snprintf(line, sizeof line, "  status   %s · process %s", st,
                 t->responds && !t->hung ? t->state : "unreachable");
    cut = ellipsize(line, W);
    put_text(0, y, cut, t->responds && !t->hung ? hub_status_color(t->status)
                                   : ux_color(UXC_ERROR), 0, W);
    free(cut);
    y++;
    if (y >= ymax) return;

    if (t->model[0] || t->context_known) {
        char meta[160];
        hub_meta_str(t, meta, sizeof meta);
        if (compact)
            snprintf(line, sizeof line, "  meta %s · tok %ld/%ld", meta,
                     t->context_tokens, t->context_window);
        else
            snprintf(line, sizeof line, "  model    %s · context %ld/%ld tokens", meta,
                     t->context_tokens, t->context_window);
        cut = ellipsize(line, W);
        put_text(0, y, cut, FG_DEFAULT, 0, W);
        free(cut);
        y++;
        if (y >= ymax) return;
    }

    /* agents section: mirror of the selected session's agent.list */
    int have = ap->hub_agents && !strcmp(ap->hub_agents_id, t->id);
    size_t na = have ? j_arr_len(ap->hub_agents) : 0;
    if (have) snprintf(line, sizeof line, "  agents · %zu", na);
    else snprintf(line, sizeof line, "  agents · unavailable");
    put_text(0, y, line, FG_DEFAULT, AT_BOLD, W);
    if (W >= 72 && !ap->hub_spawn_active && !ap->hub_reply_active)
        put_right(y, "alt+a spawn · alt+j/k select · alt+s stop", FG_GRAY, AT_DIM);
    else if (W >= 44 && !ap->hub_spawn_active && !ap->hub_reply_active)
        put_right(y, "alt+a spawn", FG_GRAY, AT_DIM);
    y++;
    if (ap->hub_note[0] && y < ymax) {
        cut = ellipsize(ap->hub_note, W);
        put_text(0, y, cut, ap->hub_note_err ? ux_color(UXC_ERROR)
                                            : ux_color(UXC_SUCCESS), 0, W);
        free(cut);
        y++;
    }
    if (!have) {
        if (y < ymax)
            put_text(0, y, "  could not reach the session", FG_GRAY, AT_DIM, W);
        return;
    }
    int avail = ymax - y;
    if (avail <= 0) return;
    size_t show = na;
    int badge = na > (size_t)avail;
    if (badge) show = avail > 1 ? (size_t)(avail - 1) : 0;
    for (size_t i = 0; i < show; i++)
        draw_hub_agent_row(y++, W, j_arr_get(ap->hub_agents, i), compact,
                           (int)i == ap->hub_agent_sel);
    if (badge && avail > 1) {
        char b[48];
        snprintf(b, sizeof b, "↓ %zu more", na - show);
        put_text(0, ymax - 1, b, FG_GRAY, AT_DIM, W);
    }
}

/* ---- persisted-conversation picker (--resume, /resume): the whole screen ---- */
static void resume_age(long ts, char *out, size_t n) {
    static const struct { long secs; const char *name; } UNIT[] = {
        { 86400, "day" }, { 3600, "hour" }, { 60, "minute" }, { 1, "second" }
    };
    if (ts <= 0) { snprintf(out, n, "unknown"); return; }
    long d = (long)time(NULL) - ts;
    snprintf(out, n, "just now");
    for (size_t i = 0; i < sizeof UNIT / sizeof *UNIT; i++)
        if (d >= UNIT[i].secs) {
            long k = d / UNIT[i].secs;
            snprintf(out, n, "%ld %s%s ago", k, UNIT[i].name, k == 1 ? "" : "s");
            return;
        }
}

/* The rule and the title; returns the row below. */
static int resume_head(const char *title) {
    int W = term_w();
    for (int x = 0; x < W; x++) put_cell(x, 0, 0x2500, ux_color(UXC_PERMISSION), 0);
    char *cut = ellipsize(title, W - 4);
    put_text(2, 1, cut, ux_color(UXC_PERMISSION), AT_BOLD, W - 2);
    free(cut);
    return 2;
}

/* The keys, on as many of the last rows as they need; returns the first one. */
static int resume_keys(const char *text) {
    int W = term_w(), H = term_h();
    SegLines sl;
    wrap_text(text, W - 4, "", FG_GRAY, 0, "", FG_GRAY, 0, FG_GRAY, AT_DIM, &sl);
    int n = (int)sl.n, y = H - n;
    for (int i = 0; i < n; i++) {
        int x = 2;
        for (size_t k = 0; k < sl.lines[i].n; k++) {
            put_text(x, y + i, sl.lines[i].segs[k].text, FG_GRAY, AT_DIM, W - x);
            x += str_disp_width(sl.lines[i].segs[k].text);
        }
    }
    seglines_free(&sl);
    return y;
}

/* What Space shows, and the command for a conversation of another project. */
static void draw_resume_text(App *ap) {
    int W = term_w(), y0 = resume_head(ap->resume_text_title[0] ? ap->resume_text_title : "(untitled)") + 1;
    int end = resume_keys(ap->resume_text_talk ? "↑/↓ to scroll · Enter to resume · Esc to go back" : "Esc to go back");
    int show = end - 2 - y0;
    if (show < 1) return;
    SegLines sl;
    wrap_text(ap->resume_text, W - 4, "", FG_DEFAULT, 0, "", FG_DEFAULT, 0, FG_DEFAULT, 0, &sl);
    int last = (int)sl.n > show ? (int)sl.n - show : 0;
    if (ap->resume_text_top > last) ap->resume_text_top = last;
    for (int i = 0; i < show && ap->resume_text_top + i < (int)sl.n; i++) {
        const SegLine *l = &sl.lines[ap->resume_text_top + i];
        int x = 2;
        for (size_t k = 0; k < l->n; k++) {
            put_text(x, y0 + i, l->segs[k].text, l->segs[k].fg, l->segs[k].attr, W - x);
            x += str_disp_width(l->segs[k].text);
        }
    }
    if (last > ap->resume_text_top) {
        char more[48];
        snprintf(more, sizeof more, "↓ %d more", last - ap->resume_text_top);
        put_text(2, y0 + show, more, FG_GRAY, 0, W - 2);
    }
    seglines_free(&sl);
}

/* A line that is typed: what comes before it, the text, the cursor. */
static void resume_field(int y, const char *label, const Editor *ed) {
    int W = term_w(), x = 2 + str_disp_width(label);
    put_text(2, y, label, FG_GRAY, 0, W - 2);
    char *shown = ux_bidi_clip(ed->buf.s ? ed->buf.s : "", W - x - 1);
    put_text(x, y, shown, FG_DEFAULT, 0, W - x);
    free(shown);
    int cx = x + utf8_bidi_col(ed->buf.s ? ed->buf.s : "", ed->cur);
    if (cx < W) put_cell(cx, y, ' ', FG_DEFAULT, AT_REV);
}

static void draw_resume_keys(App *ap, int *first) {
    if (ap->resume_rename_active) { *first = resume_keys("Enter to save · Esc to cancel"); return; }
    char *text = xstrdupf("%s · %s%s · %sCtrl+R to rename · Ctrl+E to archive · Ctrl+S to %s archived · "
                          "Tab for the agents view · Enter to resume · Esc to %s",
                          ap->resume_scope == RESUME_ALL ? "Ctrl+A to show this folder" : "Ctrl+A to show all projects",
                          !ap->resume_trees ? "" : ap->resume_scope == RESUME_TREES ? "Ctrl+W to show this worktree · " : "Ctrl+W to show all worktrees · ",
                          ap->resume_branch[0] ? "Ctrl+B to show all branches" : "Ctrl+B to only show current branch",
                          ap->resume_searching ? "" : "Space to preview · ",
                          ap->resume_show_archived ? "hide" : "show", ap->resume_searching ? "end the search" : "close");
    *first = resume_keys(text);
    free(text);
}

static void draw_resume(App *ap) {
    int W = term_w(), roomy = term_h() >= 16, end;
    ap->toast_y = term_h() - 1;
    if (ap->resume_text) { draw_resume_text(ap); return; }
    char line[512];
    if (ap->resume_m) snprintf(line, sizeof line, "Resume session (%d of %zu)", ap->resume_sel + 1, ap->resume_m);
    else snprintf(line, sizeof line, "Resume session");
    int y = resume_head(line);
    draw_resume_keys(ap, &end);
    ap->toast_y = end;
    if (ap->resume_rename_active) resume_field(y++, "Rename: ", &ap->resume_rename_ed);
    else if (ap->resume_searching) resume_field(y++, "⌕ ", &ap->resume_ed);
    else put_text(2, y++, "⌕ type to search", FG_GRAY, 0, W - 2);
    y += roomy;

    /* whose conversations these are */
    char *root = utf8_visible(ap->root);
    const char *slash = strrchr(root, '/'), *name = slash && slash[1] ? slash + 1 : root;
    snprintf(line, sizeof line, "%.200s%s%s%.128s", ap->resume_scope == RESUME_ALL ? "All projects" : name,
             ap->resume_scope == RESUME_TREES ? " · all worktrees" : "",
             ap->resume_branch[0] ? " · only the branch " : "", ap->resume_branch);
    free(root);
    put_text(4, y++, line, FG_GRAY, 0, W - 4);
    y += roomy;

    if (ap->resume_note[0]) {
        end -= 2;
        char *cut = ellipsize(ap->resume_note, W - 4);
        put_text(2, end, cut, ux_color(UXC_ERROR), 0, W - 2);
        free(cut);
    }
    end--;                                   /* an empty row above the keys */
    if (!ap->resume_m) {
        const char *none = line;
        if (!ap->resume_n) none = ap->resume_scope == RESUME_ALL ? "No saved conversations." : "No saved conversations for this project.";
        else if (ap->resume_ed.buf.len) snprintf(line, sizeof line, "No match for '%.300s'.", ap->resume_ed.buf.s);
        else snprintf(line, sizeof line, "No conversation of the branch %s.", ap->resume_branch);
        if (y < end) put_text(4, y, none, FG_GRAY, 0, W - 4);
        return;
    }

    /* the name, a line about it, an empty row; the last row is for "↓ n more" */
    int each = roomy ? 3 : 2, m = (int)ap->resume_m, cap = (end - y + roomy) / each;
    if (m > cap) cap = (end - y - 1 + roomy) / each;
    if (cap < 1) cap = 1;
    int first = ap->resume_sel >= cap ? ap->resume_sel - cap + 1 : 0;
    for (int idx = first; idx < first + cap && idx < m && y < end; idx++, y += each) {
        StoredSession *s = &ap->resume_v[ap->resume_idx[idx]];
        int sel = idx == ap->resume_sel;
        if (sel) put_text(2, y, "❯", ux_color(UXC_MENTION), 0, 2);
        char *title = utf8_visible(s->title[0] ? s->title : "(untitled)"), *cut = ellipsize(title, W - 5);
        put_text(4, y, cut, sel ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, W - 4);
        free(cut);
        free(title);
        if (y + 1 >= end) break;
        char age[48], *path = path_tilde(s->project), *where = utf8_visible(path);
        resume_age(s->last_active, age, sizeof age);
        int far = ap->resume_scope != RESUME_HERE;
        char *about = xstrdupf("%s%s%s%s · %ld message%s%s%s", s->archived ? "archived · " : "", age, s->branch[0] ? " · " : "",
                               s->branch, s->msg_count, s->msg_count == 1 ? "" : "s", far ? " · " : "", far ? where : "");
        cut = ellipsize(about, W - 5);
        put_text(4, y + 1, cut, FG_GRAY, 0, W - 4);
        free(cut);
        free(about);
        free(where);
        free(path);
    }
    if (first + cap < m && end > 0) {
        snprintf(line, sizeof line, "↓ %d more", m - first - cap);
        put_text(4, y - roomy < end ? y - roomy : end - 1, line, FG_GRAY, 0, W - 4);
    }
}

/* The chosen prompt, what going back does to files, and the actions. */
static void draw_rewind_actions(App *ap, int y0, int rows) {
    int W = term_w(), y = y0, end = y0 + rows;
    RewindItem *it = &ap->rewind_v[ap->rewind_sel];
    char *cut = ellipsize(it->label, W - 6 > 0 ? W - 6 : 1);
    put_text(2, y, ">", FG_GRAY, 0, W);
    put_text(4, y++, cut, FG_DEFAULT, AT_BOLD, W - 4);
    free(cut);
    /* first what is left alone, then the files that would change */
    size_t n = j_arr_len(ap->rewind_files), room = 0, shown = 0;
    if (rows > ap->rewind_nact + 5) room = (size_t)(rows - ap->rewind_nact - 5);
    if (!it->turn) put_text(4, y++, "No code restore: there is no checkpoint of the files here", FG_GRAY, AT_DIM, W - 4);
    else if (!n) put_text(4, y++, "No file changed since", FG_GRAY, AT_DIM, W - 4);
    for (int pass = 0; pass < 2; pass++) {
        size_t of = 0;
        for (size_t i = 0; i < n; i++) {
            const JVal *f = j_arr_get(ap->rewind_files, i);
            int restore = !strcmp(j_as_str(j_obj_get(f, "state"), ""), "restore");
            if (restore != pass) continue;
            if (shown >= room) continue;
            if (!of++) put_text(4, y++, pass ? "Restoring code changes:" : "Left alone:", FG_GRAY, AT_DIM, W - 4);
            char *line = app_rewind_file(ap, f);
            cut = ellipsize(line, W - 8 > 0 ? W - 8 : 1);
            put_text(6, y++, cut, pass ? FG_DEFAULT : ux_color(UXC_WARNING), 0, W - 6);
            free(cut);
            free(line);
            shown++;
        }
    }
    if (shown < n) {
        char more[48];
        snprintf(more, sizeof more, "and %zu more file%s", n - shown, n - shown == 1 ? "" : "s");
        put_text(6, y++, more, FG_GRAY, AT_DIM, W - 6);
    }
    if (rows > ap->rewind_nact + 4) y++;
    for (int i = 0; i < ap->rewind_nact && y < end; i++, y++) {
        int act = ap->rewind_act[i], sel = i == ap->rewind_at;
        char line[80];
        snprintf(line, sizeof line, "%d. %s", i + 1, app_rewind_action(act));
        put_text(2, y, sel ? "❯" : " ", ux_color(UXC_MENTION), 0, W);
        put_text(4, y, line, sel ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, W - 4);
        if (act != RW_SUM_LATER && act != RW_SUM_EARLIER) continue;
        int x = 4 + str_disp_width(line) + 2;
        const char *typed = ap->rewind_ed.buf.s;
        if (!sel || !typed[0]) {
            put_text(x, y, "add context (optional)", FG_GRAY, AT_DIM, W - x);
        } else {
            size_t from = 0;                /* the end of a long text is what is typed */
            while (typed[from] && str_disp_width(typed + from) > W - x - 2)
                do from++; while (((unsigned char)typed[from] & 0xC0) == 0x80);
            put_text(x, y, typed + from, FG_DEFAULT, 0, W - x);
        }
        if (sel) {
            char *head = xstrndup(typed, ap->rewind_ed.cur);
            int cx = x + str_disp_width(head);
            if (cx >= W - 1) cx = W - 1;
            put_cell(cx, y, typed[0] ? ' ' : 'a', FG_DEFAULT, AT_REV);
            free(head);
        }
    }
    if (ap->rewind_note[0] && y < end) {
        cut = ellipsize(ap->rewind_note, W);
        put_text(0, end - 1, cut, ux_color(UXC_ERROR), 0, W);
        free(cut);
    }
}

/* The prompts, each with what its turn did to files below it. */
static void draw_rewind(App *ap, int y0, int rows) {
    int W = term_w();
    if (rows < 1 || ap->rewind_n == 0) return;
    if (ap->rewind_open) {
        draw_rewind_actions(ap, y0, rows);
        return;
    }
    int each = rows >= 8 ? 2 : 1, cap = (rows - (rows > 3 ? 1 : 0)) / each;
    if (cap < 1) cap = 1;
    int first = ap->rewind_sel >= cap ? ap->rewind_sel - cap + 1 : 0, y = y0;
    for (int idx = first; idx < (int)ap->rewind_n && idx < first + cap; idx++, y += each) {
        RewindItem *it = &ap->rewind_v[idx];
        int sel = idx == ap->rewind_sel;
        put_text(0, y, sel ? "  ❯ " : "    ", sel ? ux_color(UXC_MENTION) : FG_GRAY, 0, W);
        char *cut = ellipsize(it->label, W - 6 > 0 ? W - 6 : 1);
        put_text(4, y, cut, sel ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, W - 4);
        free(cut);
        if (each == 1) continue;
        char sub[64];
        if (!it->msg_id) snprintf(sub, sizeof sub, "the conversation before /clear");
        else if (!it->turn) snprintf(sub, sizeof sub, "No code restore");
        else if (!it->files) snprintf(sub, sizeof sub, "No code changes");
        else snprintf(sub, sizeof sub, "%d file%s changed", it->files, it->files == 1 ? "" : "s");
        put_text(4, y + 1, sub, FG_GRAY, AT_DIM, W - 4);
    }
    if (first + cap < (int)ap->rewind_n && rows > 3) {
        char badge[48];
        snprintf(badge, sizeof badge, "↓ %d more", (int)ap->rewind_n - first - cap);
        put_right(y0 + rows - 1, badge, FG_GRAY, AT_DIM);
    }
}

/* A lifecycle group header: selectable and collapsible. The count is shown
 * only while collapsed, like Claude's agents view. */
static void draw_hub_header(App *ap, int y, HubRow *row, int sel, int W) {
    if (sel) put_text(0, y, "❯", ux_color(UXC_ACCENT), 0, W);
    char label[96];
    if (ap->hub_collapsed[row->rank])
        snprintf(label, sizeof label, "%s %d", hub_section_name(row->rank), row->count);
    else
        snprintf(label, sizeof label, "%s", hub_section_name(row->rank));
    put_text(2, y, label, FG_DEFAULT, AT_BOLD, W - 2);
}

/* No session yet: the sections say what lands in them, as far as there is room. */
static void draw_hub_empty(App *ap, int y0, int rows, int W) {
    static const char TAG[] = "A different way to work with fdx: hand off a bigger task than you would chat through, and "
                              "fdx organizes it in the sections above so you know when it needs you.";
    static const int RANKS[] = { 0, 1, 3 };
    int tag = wrapped_rows(TAG, W - 2), end = y0 + rows - tag - 1;
    if (tag + 1 <= rows) put_wrapped(2, end, TAG, FG_GRAY, 0, W - 2);
    else end = y0 + rows;
    for (int i = 0, y = y0; i < 3 && !ap->hub_compact; i++) {
        const char *desc = hub_section_desc(RANKS[i]);
        int need = 1 + wrapped_rows(desc, W - 2);
        if (y + need >= end) break;
        put_text(2, y, hub_section_name(RANKS[i]), FG_DEFAULT, AT_BOLD, W - 2);
        put_wrapped(2, y + 1, desc, FG_GRAY, 0, W - 2);
        y += need + 1;
    }
}

static void draw_hub(App *ap, int y0, int height) {
    int W = term_w(), bottom = y0 + height;
    int filter_bar = ap->hub_filter_active || ap->hub_filter_ed.buf.len > 0;
    int prompt = ap->hub_reply_active ? 3
               : (ap->rename_active || ap->hub_spawn_active || filter_bar) ? 1 : 0;
    int rows = height - prompt;
    if (rows < 1) rows = 1;
    if (ap->rename_active) draw_rename_bar(ap, y0 + height - 1, W);
    else if (ap->hub_spawn_active) draw_spawn_bar(ap, y0 + height - 1, W);
    else if (ap->hub_reply_active) draw_reply_box(ap, y0 + height - 3, W);
    else if (filter_bar) draw_filter_bar(ap, y0 + height - 1, W);
    hub_refresh(ap);

    if (ap->hub_moved && rows > 6 && !ap->hub_details) {
        y0 = put_wrapped(2, y0, "Your session moved to the background · enter opens it · esc returns to it · ctrl+c twice exits",
                         FG_GRAY, 0, W - 2) + 1;
        rows = height - prompt - (y0 - ui_header_rows(ap));
    }
    if (ap->hub_rows_n == 0) {
        if (ap->hub_filter_ed.buf.len) {
            char empty[360];
            snprintf(empty, sizeof empty, "No sessions match \"%s\".",
                     ap->hub_filter_ed.buf.s);
            put_text(2, y0, empty, FG_GRAY, AT_DIM, W - 2);
            put_text(2, y0 + 1, "Ctrl+F edits the filter · Esc clears it.",
                     FG_GRAY, AT_DIM, W - 2);
        } else {
            draw_hub_empty(ap, y0, rows, W);
        }
        if (ap->popup.kind != POPUP_NONE) draw_popup(ap, bottom);
        return;
    }

    /* details pane takes the lower part; the list keeps at least 3 rows.
     * Hidden entirely on panes too short to show anything useful. */
    int det = 0;
    if (ap->hub_details && rows >= 8) {
        det = rows >= 16 ? rows / 2 : 6;
        /* grow for a longer agent list, but never squeeze the list below 3 */
        TuiSession *sel = ap->hub_rows[ap->hub_sel].sess;
        size_t na = sel && ap->hub_agents && !strcmp(ap->hub_agents_id, sel->id)
                    ? j_arr_len(ap->hub_agents) : 0;
        int want = 5 + (int)(na > 5 ? 5 : na) + (ap->hub_note[0] ? 1 : 0);
        if (want > det) det = want;
        if (det > rows - 3) det = rows - 3;
        if (det < 4) det = 0;
    }
    int listrows = rows - det, need = 0;
    for (size_t i = 0; i < ap->hub_rows_n; i++) need += 1 + (ap->hub_rows[i].header && i > 0);
    /* too long: without the empty rows, and as a window around the selection */
    int fits = need <= listrows, first = fits || ap->hub_sel < listrows ? 0 : ap->hub_sel - listrows + 1;
    for (size_t i = 0; i < ap->hub_rows_n; i++) ap->hub_rows[i].screen_y = -1;
    int y = y0;
    for (size_t i = (size_t)first; i < ap->hub_rows_n && y < y0 + listrows; i++) {
        HubRow *row = &ap->hub_rows[i];
        if (row->header && fits && i > 0) y++;
        row->screen_y = y;
        if (row->header) draw_hub_header(ap, y++, row, (int)i == ap->hub_sel, W);
        else draw_hub_row(ap, y++, row->sess, (int)i == ap->hub_sel, W);
    }
    int more = (int)ap->hub_rows_n - first - listrows;
    if (!fits && more > 0) {
        char badge[48];
        snprintf(badge, sizeof badge, " ↓ %d more", more);
        put_right(y0 + listrows - 1, badge, FG_GRAY, AT_DIM);
    }
    if (det > 0) draw_hub_details(ap, y0 + listrows, det, W);
    if (ap->popup.kind != POPUP_NONE) draw_popup(ap, bottom);
}

/* ---- dialogs below the conversation (measured from Claude Code v2.1.336) ----
 * An approval, a question or a picker takes the place of the prompt: a rule,
 * the text, the choices and one line of keys, at the bottom of the screen. The
 * conversation stays visible above. The rows are gathered first, so that the
 * dialog is exactly as high as it has to be. */
enum { DLG_KEEP = 0, DLG_KEYS, DLG_NOTE, DLG_AIR };   /* what goes first when the screen is too small: the last */
typedef struct {
    char *text; int x, fg, attr, option, give; int broken; uint32_t fill;
    uint8_t *ink; int ground;              /* a colour for each byte of the text, and BG_* */
    char *note; int note_x, note_fg;       /* a second text in the row, in its own colour */
    int mark_x, mark_w;                    /* the tab that is open */
} DlgRow;
typedef struct {
    DlgRow *v;
    int n, cap;
    int body, body_n;      /* the rows that scroll when not all of them fit */
    int follow;            /* a body row that must be visible, or -1 */
    int from_top;          /* a screen of its own, before there is a conversation */
    int exact;             /* the first column tells a row that was broken for the width from a new line */
    int most;              /* no more body rows than these, 0 = all that fit */
    const char *more;      /* says how many "%d" rows are not visible */
    int more_fg;
} Dlg;

static void dlg_init(Dlg *d) { memset(d, 0, sizeof *d); d->follow = -1; d->more_fg = ux_color(UXC_WARNING); }

static DlgRow *dlg_row(Dlg *d, int x, const char *text, int fg, int attr, int give) {
    if (d->n == d->cap) { d->cap = d->cap ? d->cap * 2 : 32; d->v = xrealloc(d->v, (size_t)d->cap * sizeof *d->v); }
    DlgRow *r = &d->v[d->n++];
    *r = (DlgRow){ .text = xstrdup(text), .x = x, .fg = fg, .attr = attr, .option = -1, .give = give };
    return r;
}

static void dlg_fill(Dlg *d, uint32_t cp, int fg, int give) { dlg_row(d, 0, "", fg, 0, give)->fill = cp; }
static void dlg_air(Dlg *d) { dlg_row(d, 0, "", FG_DEFAULT, 0, DLG_AIR); }

/* One line of text on as many rows as it needs. Nothing is left out: every
 * blank of a command is seen, as that is what will run. Breaks after a blank. */
static void dlg_wrap(Dlg *d, int x, const char *lead, const char *rest, const char *text, int fg, int attr, int give) {
    char *line = plain_sight(text, 0);
    size_t len = strlen(line), at = 0;
    int first = 1;
    do {
        const char *head = first ? lead : rest;
        int room = term_w() - x - 1 - str_disp_width(head), cx = 0;
        if (room < 4) room = 4;
        size_t i = at, blank = at;
        while (i < len) {
            size_t next = utf8_next_grapheme(line, len, i);
            if (next <= i) next = i + 1;
            char *one = xstrndup(line + i, next - i);
            int w = str_disp_width(one);
            free(one);
            if (cx + w > room && i > at) break;
            cx += w;
            i = next;
            if (line[i - 1] == ' ') blank = i;
        }
        if (i < len && blank > at) i = blank;
        Sb b; sb_init(&b);
        sb_add(&b, head);
        sb_addn(&b, line + at, i - at);
        at = i;
        dlg_row(d, x, b.s ? b.s : "", fg, attr, give)->broken = !first;
        sb_free(&b);
        first = 0;
    } while (at < len);
    free(line);
}

/* All of a text; the rows of a line that is broken keep its indentation. */
static void dlg_text(Dlg *d, int x, const char *text, int fg, int attr, int give) {
    do {
        size_t len = strcspn(text, "\n"), in = strspn(text, " ");
        if (in > 24) in = 24;                /* what is more is part of the text */
        char *line = xstrndup(text + in, len - in), pad[32];
        snprintf(pad, sizeof pad, "%*s", (int)in, "");
        dlg_wrap(d, x, pad, pad, line, fg, attr, give);
        free(line);
        text += len;
    } while (*text++);
}

/* `❯ 1. text`; n = 0 leaves the number out */
static void dlg_option(Dlg *d, int x, int index, int n, int sel, const char *text) {
    char lead[24];
    if (n) snprintf(lead, sizeof lead, "%s %d. ", sel ? "❯" : " ", n);
    else snprintf(lead, sizeof lead, "%s ", sel ? "❯" : " ");
    int from = d->n;
    dlg_wrap(d, x, lead, n ? "     " : "  ", text, sel ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, DLG_KEEP);
    for (int i = from; i < d->n; i++) d->v[i].option = index;
}

/* Leaves out up to `over` rows of this kind; the body stays. */
static void dlg_drop(Dlg *d, int give, int over) {
    int out = 0, body = d->body;
    for (int i = 0; i < d->n; i++) {
        if (i == d->body) body = out;
        int in_body = i >= d->body && i < d->body + d->body_n;
        if (over > 0 && d->v[i].give == give && !in_body) { free(d->v[i].text); free(d->v[i].note); over--; }
        else d->v[out++] = d->v[i];
    }
    d->n = out;
    d->body = body;
}

/* Draws the dialog at the bottom and frees it; returns its first row. `off`
 * is the first visible row of a body that scrolls. */
static int dlg_draw(App *ap, Dlg *d, int *off) {
    int H = term_h(), W = term_w();
    int over = d->n - H, room = d->body_n;
    if (over > 0) {                      /* the body gives way first, but not all of it */
        int least = d->body_n < 6 ? d->body_n : 6;
        room = d->body_n - over;
        if (room < least) {
            for (int give = DLG_AIR; give > DLG_KEEP && d->n - d->body_n + least > H; give--)
                dlg_drop(d, give, d->n - d->body_n + least - H);
            room = H - (d->n - d->body_n);
            if (room < 2) room = d->body_n < 2 ? d->body_n : 2;
        }
        if (room > d->body_n) room = d->body_n;
    }
    if (d->most && room > d->most) room = d->most;
    int rows = d->n - d->body_n + room, first = 0, cut = room < d->body_n;
    int shown = cut ? room - 1 : room;   /* one row says how much is missing */
    if (cut) {
        first = off ? *off : 0;
        if (d->follow >= 0) first = d->follow - shown / 2;
        if (first > d->body_n - shown) first = d->body_n - shown;
        if (first < 0) first = 0;
    }
    if (off) *off = first;
    for (int i = 0; i < 8; i++) ap->appr_opt_y[i] = -1;
    int top = d->from_top && rows < H ? 1 : H - rows, y = top;
    for (int i = 0; i < d->n; i++) {
        DlgRow *r = &d->v[i];
        int at = i - d->body;
        int hidden = cut && at >= 0 && at < d->body_n && (at < first || at >= first + shown);
        if (!hidden && y >= 0) {
            if (r->fill) for (int x = 0; x < W; x++) put_cell(x, y, r->fill, r->fg, 0);
            else {
                if (!r->ink) put_text(r->x, y, r->text, r->fg, r->attr, W - r->x);
                for (size_t k = 0, e; r->ink && r->text[k]; k = e) {         /* only ASCII has ink */
                    for (e = k + 1; r->text[e] && r->ink[e] == r->ink[k]; e++) { }
                    char *part = xstrndup(r->text + k, e - k);
                    if (r->x + (int)k < W) put_text(r->x + (int)k, y, part, r->ink[k], r->attr, W - r->x - (int)k);
                    free(part);
                }
                for (int x = r->x; r->ground && x < W - r->x + 1; x++) term_back_buffer()[y * W + x].xbg = ux_ground(r->ground);
                /* no text of the question can stand there */
                if (d->exact && r->broken && r->x > 0 && at >= 0 && at < d->body_n) put_text(0, y, "↳", FG_GRAY, 0, 1);
            }
            if (r->note && r->note_x < W) put_text(r->note_x, y, r->note, r->note_fg, 0, W - r->note_x);
            for (int x = r->mark_x; x < r->mark_x + r->mark_w && x < W; x++) term_back_buffer()[y * W + x].attr |= AT_REV;
            if (r->option >= 0 && r->option < 8 && ap->appr_opt_y[r->option] < 0) ap->appr_opt_y[r->option] = y;
        }
        if (!hidden) y++;
        if (cut && at == d->body_n - 1) {        /* after the last row, which can be scrolled to as well */
            char more[96];
            snprintf(more, sizeof more, d->more ? d->more : "… %d more", d->body_n - shown);
            if (y >= 0) put_text(r->x > 0 ? r->x : 1, y, more, d->more_fg, 0, W - 2);
            y++;
        }
    }
    for (int i = 0; i < d->n; i++) { free(d->v[i].text); free(d->v[i].note); free(d->v[i].ink); }
    free(d->v);
    dlg_init(d);
    return top < 0 ? 0 : top;
}

static void dlg_open(Dlg *d) {
    dlg_init(d);
    dlg_fill(d, 0x2500, ux_color(UXC_PERMISSION), DLG_KEYS);
}

/* The title and the tabs behind it, the open one inverse; on a second row when
 * they do not fit beside it. */
static void dlg_tabs(Dlg *d, int x, const char *title, const char *const *tabs, int n, int open) {
    int need = str_disp_width(title) + 2, at = x + need;
    for (int i = 0; i < n; i++) need += str_disp_width(tabs[i]) + 3;
    dlg_row(d, x, title, ux_color(UXC_PERMISSION), AT_BOLD, DLG_KEEP);
    if (x + need > term_w()) at = dlg_row(d, x, "", FG_DEFAULT, 0, DLG_KEEP)->x;
    DlgRow *row = &d->v[d->n - 1];
    Sb b; sb_init(&b);
    for (int i = 0, cx = at; i < n; i++) {
        int w = str_disp_width(tabs[i]) + 2;
        sb_addf(&b, " %s  ", tabs[i]);
        if (i == open) { row->mark_x = cx; row->mark_w = w; }
        cx += w + 1;
    }
    row->note = b.s;
    row->note_x = at;
    row->note_fg = FG_DEFAULT;
}

/* One line: what is searched for, or that one can. */
static void dlg_search(Dlg *d, int x, const char *what, int len) {
    char *row = len ? xstrdupf("⌕ %s█", what) : xstrdup("⌕ Search…");
    dlg_row(d, x, row, len ? FG_DEFAULT : FG_GRAY, 0, DLG_KEEP);
    free(row);
}

static void dlg_body_from(Dlg *d) { d->body = d->n; }
static void dlg_body_to(Dlg *d) { d->body_n = d->n - d->body; }

/* The heading, and whose question it is when another conversation is open. */
static void dlg_title(App *ap, Dlg *d, TuiSession *t, const char *title) {
    char *whose = t && ap->cur != t ? xstrdupf("%s · session-%s", title, t->id) : xstrdup(title);
    dlg_text(d, 1, whose, ux_color(UXC_PERMISSION), AT_BOLD, DLG_KEEP);
    free(whose);
}

/* The note that Tab opens is written into the chosen answer itself. */
static char *option_with_note(App *ap, int sel, const char *label, const char *lead, const char *hint) {
    if (!sel || !ap->appr_comment_open) return xstrdup(label);
    char *note = ux_bidi_clip(ap->appr_comment.s ? ap->appr_comment.s : "", 1 << 20);
    char *row = note[0] ? xstrdupf("%s, %s█", lead, note) : xstrdupf("%s, █%s", lead, hint);
    free(note);
    return row;
}

/* Lines of a diff: what goes in red, what comes in green. */
static void diff_rows(Dlg *d, const char *at, int numbered, int signs, int fg) {
    while (*at) {
        size_t len = strcspn(at, "\n");
        char *line = xstrndup(at, len);
        size_t at_sign = 0;
        if (numbered) {                     /* "  12 -text": only the sign counts, not what the text begins with */
            at_sign = strspn(line, " ");
            size_t no = strspn(line + at_sign, "0123456789");
            at_sign += no && line[at_sign + no] == ' ' ? no + 1 : 0;
        }
        char sign = line[at_sign];
        dlg_text(d, 1, line, signs && sign == '+' ? ux_color(UXC_SUCCESS) : signs && sign == '-' ? ux_color(UXC_ERROR) : fg, 0, DLG_KEEP);
        free(line);
        at += len + (at[len] == '\n');
    }
}

static int plan_dialog(App *ap, TuiSession *t) {
    Dlg d;
    dlg_open(&d);
    dlg_title(ap, &d, t, "Ready to code?");
    dlg_air(&d);
    if (t->plan_hist.n > 1) {
        char rev[192];
        snprintf(rev, sizeof rev, "Here is the plan, revision %zu of %zu (←/→ to switch%s):",
                 t->plan_hist.sel + 1, t->plan_hist.n, t->plan_hist.sel > 0 ? ", d for the changes" : "");
        dlg_text(&d, 1, rev, FG_DEFAULT, 0, DLG_NOTE);
    } else dlg_text(&d, 1, "Here is the plan:", FG_DEFAULT, 0, DLG_NOTE);
    dlg_fill(&d, 0x254C, FG_GRAY, DLG_NOTE);
    dlg_body_from(&d);
    int diff = t->plan_diff && t->appr_plan_diff;
    const char *plan = diff ? t->appr_plan_diff : t->appr_plan ? t->appr_plan : "";
    if (!plan[0]) dlg_row(&d, 1, "(the plan is empty)", FG_GRAY, AT_DIM, DLG_KEEP);
    if (diff) diff_rows(&d, plan, 0, 1, FG_GRAY);
    else if (plan[0]) dlg_text(&d, 1, plan, FG_DEFAULT, 0, DLG_KEEP);
    dlg_body_to(&d);
    d.more = "… %d more lines · PgUp/PgDn";
    dlg_fill(&d, 0x254C, FG_GRAY, DLG_NOTE);
    dlg_air(&d);
    dlg_text(&d, 1, "Would you like to proceed?", FG_DEFAULT, 0, DLG_KEEP);
    UxPlanOption opts[UX_PLAN_OPTION_COUNT + 1];
    int nopts = ux_plan_options(ap->cfg.clear_on_plan, opts);
    for (int i = 0; i < nopts; i++) {
        int no = opts[i] == UX_PLAN_KEEP;
        char label[96], used[32] = "";
        if (opts[i] == UX_PLAN_CLEAR && t->context_known) snprintf(used, sizeof used, " (%d%% used)", t->context_pct);
        snprintf(label, sizeof label, "%s%s", ux_plan_label(opts[i]), used);
        char *row = option_with_note(ap, ap->appr_sel == i, label, no ? "No" : label,
                                     no ? "and tell fdx what to change" : "and tell fdx what to do next");
        dlg_option(&d, 1, i, i + 1, ap->appr_sel == i, row);
        free(row);
    }
    dlg_air(&d);
    dlg_text(&d, 1, ap->appr_comment_open ? "Enter to confirm · Esc to cancel"
                                             : "Esc to cancel · Tab to amend · e to edit the plan", FG_GRAY, AT_DIM, DLG_KEYS);
    return dlg_draw(ap, &d, &ap->appr_plan_off);
}

/* AskUserQuestion: the question with its options, then the answer. */
static int question_dialog(App *ap, TuiSession *t) {
    Dlg d;
    dlg_open(&d);
    dlg_title(ap, &d, t, "Question");
    dlg_air(&d);
    dlg_body_from(&d);
    dlg_text(&d, 1, t->appr_plan ? t->appr_plan : "", FG_DEFAULT, 0, DLG_KEEP);
    dlg_body_to(&d);
    d.more = "… %d more lines · PgUp/PgDn";
    dlg_air(&d);
    char *said = ux_bidi_clip(ap->appr_comment.s ? ap->appr_comment.s : "", 1 << 20);
    char *row = !ap->appr_comment_open ? xstrdup("Type something") :
                said[0] ? xstrdupf("%s█", said) : xstrdup("█Type something");
    dlg_option(&d, 1, 0, 0, 1, row);
    free(row); free(said);
    if (ap->ask_left > 0) {
        dlg_air(&d);
        char *left = xstrdupf("No answer: goes on in %d s · any key starts the time again", ap->ask_left);
        dlg_text(&d, 1, left, ux_color(UXC_WARNING), 0, DLG_KEEP);
        free(left);
    }
    dlg_air(&d);
    dlg_text(&d, 1, ap->appr_comment_open ? "Enter to send · Esc to cancel" : "Enter to type an answer · Esc to cancel",
             FG_GRAY, AT_DIM, DLG_KEYS);
    return dlg_draw(ap, &d, &ap->appr_plan_off);
}

/* The question of an MCP server: a form or a link. */
static int form_dialog(App *ap, TuiSession *t, const Form *f) {
    int W = term_w();
    Dlg d;
    dlg_open(&d);
    char head[160];
    snprintf(head, sizeof head, f->url ? "The MCP server %.64s wants to open a link" : "The MCP server %.64s asks", f->server);
    dlg_title(ap, &d, t, head);
    dlg_air(&d);
    dlg_body_from(&d);
    dlg_text(&d, 1, f->message, FG_DEFAULT, 0, DLG_KEEP);
    dlg_row(&d, 1, "", FG_DEFAULT, 0, DLG_KEEP);
    if (f->url) {
        dlg_text(&d, 1, f->url, ux_color(UXC_ACCENT), 0, DLG_KEEP);
        dlg_row(&d, 1, "", FG_DEFAULT, 0, DLG_KEEP);
    }
    for (int i = 0; i < f->n; i++) {
        const FormField *x = &f->f[i];
        int here = f->sel == i;
        if (here) d.follow = d.n - d.body;
        char *shown = form_shown(f, i), *end = ux_bidi_clip(shown, W - 8 > 20 ? W - 8 : 20);
        char *row = xstrdupf("%s %s%s: %s", here ? "❯" : " ", x->label, x->required ? " *" : "", x->kind <= FORM_WHOLE ? end : shown);
        dlg_row(&d, 1, row, here ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, DLG_KEEP);
        if (here && x->hint[0]) dlg_row(&d, 3, x->hint, FG_GRAY, AT_DIM, DLG_KEEP);
        free(row); free(end); free(shown);
    }
    dlg_body_to(&d);
    d.more = "… %d more rows";
    if (f->bad[0]) dlg_text(&d, 1, f->bad, ux_color(UXC_ERROR), 0, DLG_KEEP);
    const char *yes = !f->url ? "Submit" : strlen(f->url) > FORM_LINK_MAX ? "(too long to open)" : "Open the link";
    dlg_option(&d, 1, 0, 0, f->sel == f->n, yes);
    dlg_option(&d, 1, 1, 0, f->sel == f->n + 1, "Decline");
    dlg_air(&d);
    dlg_text(&d, 1, "↑/↓ to navigate · ←/→ to choose · Enter to continue · Esc to cancel", FG_GRAY, AT_DIM, DLG_KEYS);
    int top = dlg_draw(ap, &d, &ap->appr_plan_off);
    for (int i = 0; i < 8; i++) ap->appr_opt_y[i] = -1;     /* a form is answered with the keys */
    return top;
}

/* What the title and the command say already is not said a second time. */
static int reason_adds_nothing(const TuiSession *t) {
    const char *why = t->appr_reason;
    if (!strncmp(why, "The agent wants to call this MCP tool", 37)) return !strchr(why, '\n');
    if (strncmp(why, "The agent wants to ", 19) || strchr(why, '\n')) return 0;
    if (!strcmp(why + 19, "run this command in the project directory.")) return 1;
    return t->appr_target[0] && strstr(why, t->appr_target) && !strstr(why, ". ");
}

/* Why it is asked, where a path leads: this stays when the window is small. */
static void reason_rows(Dlg *d, const char *why) {
    while (*why) {
        size_t len = strcspn(why, "\n");
        char *line = xstrndup(why, len);
        int from = d->n;
        dlg_wrap(d, 1, "│ ", "│ ", line, FG_GRAY, 0, DLG_KEEP);
        for (int i = from; i < d->n; i++) d->v[i].broken = 0;
        free(line);
        why += len + (why[len] == '\n');
    }
}

/* The question of the session `t`; returns the first row it covers. */
static int draw_approval(App *ap, TuiSession *t) {
    if (t->form) return form_dialog(ap, t, t->form);
    if (!strcmp(t->appr_kind, "question")) return question_dialog(ap, t);
    if (!strcmp(t->appr_kind, "plan")) return plan_dialog(ap, t);

    const char *title = t->appr_title[0] ? t->appr_title : "Permission required";
    if (!strcmp(title, "Execute command")) title = "Bash command";
    else if (!strcmp(title, "Execute command unsandboxed")) title = "Bash command (unsandboxed)";
    if (t->appr_tool && !strcmp(t->appr_tool, "terminal.start") && !strncmp(title, "Bash command", 12))
        title = strstr(title, "unsandboxed") ? "Bash command (in the background, unsandboxed)" : "Bash command (in the background)";
    int is_exec = ux_perm_is_exec(t->appr_tool, t->appr_title), is_host = !strcmp(t->appr_kind, "network");
    const char *tool = t->appr_tool ? t->appr_tool : "";
    int is_edit = !strncmp(tool, "edit", 4) || !strcmp(tool, "fs.edit");
    const char *preview = t->appr_preview && strcmp(t->appr_preview, t->appr_target) ? t->appr_preview : "";

    char *target = plain_sight(t->appr_target, 1), *reason = plain_sight(t->appr_reason, 0);

    Dlg d;
    dlg_open(&d);
    dlg_title(ap, &d, t, title);
    if (t->appr_about && t->appr_about[0]) {     /* the model's own words: one row, in grey */
        char *said = xstrdup(t->appr_about);
        for (char *c = said; *c; c++) if (*c == '\n') *c = ' ';
        char *seen = plain_sight(said, 1), *row = ellipsis1(seen, term_w() - 2);
        dlg_row(&d, 1, row, FG_GRAY, 0, DLG_NOTE);
        free(row); free(seen); free(said);
    }
    /* All of it: nobody can approve the part of a command that is not shown.
     * What does not fit on the screen is counted and can be scrolled to. */
    d.exact = 1;
    const char *why = t->appr_reason[0] && !reason_adds_nothing(t) ? reason : "";
    Dlg probe;
    dlg_init(&probe);
    reason_rows(&probe, why);
    int why_scrolls = probe.n > 5 && (preview[0] || target[0]);
    for (int i = 0; i < probe.n; i++) free(probe.v[i].text);
    free(probe.v);
    if (preview[0]) {
        dlg_body_from(&d);
        if (target[0]) dlg_text(&d, 1, target, FG_DEFAULT, 0, DLG_KEEP);
        dlg_fill(&d, 0x254C, FG_GRAY, DLG_KEEP);
        diff_rows(&d, preview, 1, is_edit, FG_DEFAULT);
        if (why_scrolls) reason_rows(&d, why);
        dlg_body_to(&d);
        dlg_fill(&d, 0x254C, FG_GRAY, DLG_NOTE);
    } else if (target[0]) {
        dlg_fill(&d, 0x254C, FG_GRAY, DLG_NOTE);
        dlg_body_from(&d);
        dlg_text(&d, 1, target, FG_DEFAULT, 0, DLG_KEEP);
        if (why_scrolls) reason_rows(&d, why);
        dlg_body_to(&d);
        dlg_fill(&d, 0x254C, FG_GRAY, DLG_NOTE);
    }
    d.more = "… %d more lines not shown here · PgUp/PgDn";

    if (why[0] && !why_scrolls) reason_rows(&d, why);
    if (t->appr_destructive) dlg_text(&d, 1, "⚠ destructive operation", ux_color(UXC_ERROR), AT_BOLD, DLG_KEEP);
    dlg_air(&d);
    dlg_text(&d, 1, "Do you want to proceed?", FG_DEFAULT, 0, DLG_KEEP);

    UxPermOption opts[UX_PERM_OPTION_COUNT];
    int nopts = ux_perm_options(ap->cfg.managed_rules_only || t->appr_once || !strcmp(t->appr_tool ? t->appr_tool : "", "EnterPlanMode") ? UX_PERM_ONLY_ONCE
                                : is_host ? UX_PERM_FOR_HOST : is_exec && t->appr_no_auto ? 2 : is_exec, opts);
    int mcp = t->appr_tool && !strncmp(t->appr_tool, "mcp__", 5);
    for (int i = 0; i < nopts; i++) {
        int no = opts[i] == UX_PERM_NO;
        const char *label = opts[i] == UX_PERM_YES_PROJECT && mcp ? "Yes, and always allow this tool in this project"
                          : opts[i] == UX_PERM_YES && is_host ? "Yes, for this session" : ux_perm_label(opts[i]);
        char *row = option_with_note(ap, ap->appr_sel == i, label, label,
                                     no ? "and tell fdx what to do differently" : "and tell fdx what to do next");
        dlg_option(&d, 1, i, i + 1, ap->appr_sel == i, row);
        free(row);
    }
    dlg_air(&d);
    dlg_text(&d, 1, ap->appr_comment_open ? "Enter to confirm · Esc to cancel" : "Esc to cancel · Tab to amend",
             FG_GRAY, AT_DIM, DLG_KEYS);
    free(target);
    free(reason);
    return dlg_draw(ap, &d, &ap->appr_plan_off);
}

/* The dialog below, and above it the conversation it is about. */
static void draw_approval_screen(App *ap) {
    TuiSession *t = app_pending_approval_session(ap);
    if (!t) return;
    int top = draw_approval(ap, t);
    TuiSession *open = ap->cur;
    ap->cur = t;                     /* asked from the agents view: show whose question it is */
    if (top > 1) draw_conversation(ap, 0, top - 1);
    ap->cur = open;
}

/* ---- pickers: /model, /theme, /config, /effort and their like ---- */
static const char *theme_label(const char *name) {
    static const char *const LABEL[][2] = {
        { "auto", "Auto (match terminal)" }, { "dark", "Dark mode" }, { "light", "Light mode" },
        { "dark-daltonized", "Dark mode (colorblind-friendly)" }, { "light-daltonized", "Light mode (colorblind-friendly)" },
        { "dark-ansi", "Dark mode (ANSI colors only)" }, { "light-ansi", "Light mode (ANSI colors only)" },
    };
    for (size_t i = 0; i < sizeof LABEL / sizeof *LABEL; i++)
        if (!strcmp(name, LABEL[i][0])) return LABEL[i][1];
    return name;
}

/* What the colours of the chosen theme look like. */
static void theme_sample(Dlg *d) {
    char line[600];
    int at = 0, in = d->from_top ? 1 : 2;
    for (int i = in + 1; i < term_w() && at < (int)sizeof line - 4; i++) at += snprintf(line + at, sizeof line - (size_t)at, "╌");
    dlg_air(d);
    dlg_row(d, in, line, FG_GRAY, 0, DLG_AIR);
    static const struct { const char *text; int ground; } CODE[] = {
        { "1  function greet() {", BG_NONE }, { "2 -  console.log(\"Hello, World!\");", BG_REMOVED },
        { "2 +  console.log(\"Hello, fdx!\");", BG_ADDED }, { "3  }", BG_NONE } };
    int state = 0;
    for (int i = 0; i < 4; i++) {
        int g = CODE[i].ground;
        DlgRow *r = dlg_row(d, in + 1, CODE[i].text, g == BG_ADDED ? ux_color(UXC_SUCCESS) : g ? ux_color(UXC_ERROR) : FG_DEFAULT, 0, DLG_NOTE);
        r->ground = g;
        /* as in the conversation: without a ground only the colour of the text tells a change */
        if (syntax_enabled() && (!g || ux_ground(g))) {
            r->ink = xcalloc(strlen(r->text) + 1, 1);
            if (strlen(r->text) > 3) syntax_ink("js", r->text + 3, strlen(r->text) - 3, &state, r->ink + 3);
        }
    }
    dlg_row(d, in, line, FG_GRAY, 0, DLG_AIR);
    dlg_row(d, in + 1, syntax_enabled() ? "Syntax colors on (ctrl+t to disable)" : "Syntax colors off (ctrl+t to enable)",
            FG_GRAY, 0, DLG_AIR);
}

/* The pickers that are typed into the prompt stand above it. */
static int picker_is_dialog(const Popup *p) {
    return p->kind != POPUP_NONE && p->kind != POPUP_COMMANDS && p->kind != POPUP_FILES &&
           p->kind != POPUP_SHELL && p->kind != POPUP_EMOJI;
}

/* Takes the place of the prompt, as in the reference; returns its first row. */
static int draw_picker(App *ap) {
    static const struct { int kind; const char *title, *about, *none; } HEAD[] = {
        { POPUP_MODEL, "Select model", "Your pick is the model of new sessions too. For other models, use --model.", NULL },
        { POPUP_THEME, "Theme", "Choose the text style that looks best with your terminal", "No theme matches" },
        { POPUP_SETTINGS, "Config", NULL, "No settings match" },
        { POPUP_PROFILES, "Profiles", NULL, "No profiles match" },
        { POPUP_AUTOCOMPACT, "Auto-compact", NULL, NULL },
        { POPUP_EFFORT, "Effort", NULL, NULL },
        { POPUP_SANDBOX, "Sandbox", NULL, NULL },
        { POPUP_STYLE, "Output style", NULL, NULL },
        { POPUP_MEMORY, "Memory", NULL, NULL },
        { POPUP_JOB_OUTPUT, "Shell output", NULL, "(no output)" },
        { POPUP_COPY, "Copy", NULL, NULL },
        { POPUP_EXPORT, "Export the conversation", NULL, NULL },
        { POPUP_STATUS, "Status", NULL, NULL },
        { POPUP_USAGE, "Usage", NULL, NULL },
    };
    Popup *p = &ap->popup;
    int W = term_w(), widest = 0, model = p->kind == POPUP_MODEL;
    int gallery = p->kind == POPUP_THEME && p->theme_mode != 1, output = popup_is_text(p);
    const char *title = "", *about = NULL, *none = NULL;
    for (size_t i = 0; i < sizeof HEAD / sizeof *HEAD; i++)
        if (HEAD[i].kind == p->kind) { title = HEAD[i].title; about = HEAD[i].about; none = HEAD[i].none; }
    Dlg d;
    dlg_init(&d);
    dlg_fill(&d, 0x2594, ux_color(UXC_PERMISSION), DLG_KEYS);
    dlg_text(&d, 2, title, ux_color(UXC_PERMISSION), AT_BOLD, DLG_KEEP);
    if (gallery) dlg_air(&d);
    if (about) dlg_text(&d, 2, about, FG_GRAY, 0, DLG_NOTE);
    dlg_air(&d);
    for (size_t i = 0; i < p->n; i++) {
        int w = str_disp_width(p->items[i]);
        if (w > widest) widest = w;
    }
    int col = 4 + (!model ? 0 : p->n > 9 ? 4 : 3) + widest + 2;
    if (col < 32) col = 32;
    if (col > W / 2) col = W / 2;
    dlg_body_from(&d);
    for (size_t i = 0; i < p->n; i++) {
        const char *item = p->items[i] ? p->items[i] : "", *desc = p->descs && p->descs[i] ? p->descs[i] : "";
        int sel = (int)i == p->sel, unusable = model && strstr(desc, "no API key") != NULL;
        int fg = sel ? ux_color(UXC_MENTION) : unusable ? FG_GRAY : FG_DEFAULT;
        if (sel) d.follow = d.n - d.body;
        if (output) { dlg_text(&d, 2, item, FG_DEFAULT, 0, DLG_KEEP); continue; }
        if (gallery) {
            char *row = xstrdupf("%s %s %s", sel ? "❯" : " ", strstr(desc, " · active") ? "✔" : " ", theme_label(item));
            dlg_row(&d, 2, row, fg, 0, DLG_KEEP);
            free(row);
            continue;
        }
        char *num = model ? xstrdupf("%zu. %s", i + 1, item) : xstrdup(item);
        char *name = ellipsis1(num, col - 5);
        int pad = col - 4 - str_disp_width(name);
        char *lead = xstrdupf("%s %s%*s", sel ? "❯" : " ", name, pad > 0 ? pad : 0, "");
        char *rest = xstrdupf("%*s", col - 2, "");
        dlg_wrap(&d, 2, lead, rest, desc, fg, 0, DLG_KEEP);
        free(rest); free(lead); free(name); free(num);
    }
    if (!p->n && none) dlg_row(&d, 4, none, FG_GRAY, 0, DLG_KEEP);
    dlg_body_to(&d);
    d.most = model ? 11 : 17;
    d.more = "  ↓ %d more";
    d.more_fg = FG_GRAY;
    if (gallery) theme_sample(&d);
    dlg_air(&d);
    if (p->notice[0]) dlg_text(&d, 2, p->notice, FG_GRAY, model ? 0 : AT_DIM, DLG_NOTE);
    if (model) {
        if (p->notice[0]) dlg_air(&d);
        dlg_text(&d, 2, "s to use this session only · Enter to save · Esc to cancel", FG_GRAY, AT_DIM, DLG_KEYS);
    } else if (!p->notice[0]) {
        dlg_text(&d, 2, "Enter to select · Esc to cancel", FG_GRAY, AT_DIM, DLG_KEYS);
    }
    int off = output ? p->sel : 0, top = dlg_draw(ap, &d, &off);
    for (int i = 0; i < 8; i++) ap->appr_opt_y[i] = -1;
    ap->popup_hit_n = 0;
    return top;
}

/* ---- diff review ---- */
static void draw_diff(App *ap, int y0, int rows) {
    int W = term_w();
    TuiSession *t = ap->cur;
    if (!t) return;
    int y = y0;
    if (t->nch == 0) {
        put_text(0, y, "No changes.", FG_GRAY, AT_DIM, W);
        return;
    }
    if (!ap->diff_open) {
        put_text(0, y, "Modified files:", FG_DEFAULT, AT_BOLD, W);
        y++;
        for (size_t i = 0; i < t->nch && y < y0 + rows; i++) {
            Change *ch = &t->changes[i];
            int sel = (int)i == ap->diff_sel;
            put_text(0, y, sel ? "❯ " : "  ", ux_color(UXC_MENTION), 0, W);
            put_text(2, y, ch->path, sel ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, W - 20);
            char st[40];
            snprintf(st, sizeof st, "%c +%d -%d%s", ch->status, ch->add, ch->del,
                     ch->reverted ? " (reverted)" : "");
            put_right(y, st, ch->reverted ? FG_GRAY :
                      ch->status == 'A' ? ux_color(UXC_SUCCESS) : ux_color(UXC_ACCENT), 0);
            y++;
        }
    } else {
        Change *ch = &t->changes[ap->diff_sel];
        if (ch->diff_text) {
            /* render diff lines with +/- coloring (word-level P2) */
            const char *p = ch->diff_text;
            int off = ap->diff_off;
            int shown = 0;
            while (*p && shown < off) {           /* skip scrolled lines */
                const char *nl = strchr(p, '\n');
                if (!nl) break;
                p = nl + 1;
                shown++;
            }
            for (int r = 0; r < rows && *p; r++) {
                const char *nl = strchr(p, '\n');
                size_t ll = nl ? (size_t)(nl - p) : strlen(p);
                int fg = FG_DEFAULT, attr = 0;
                if (ll > 0) {
                    if (p[0] == '+') fg = ux_color(UXC_SUCCESS);
                    else if (p[0] == '-') fg = ux_color(UXC_ERROR);
                    else if (p[0] == '@') { fg = ux_color(UXC_ACCENT); attr = AT_BOLD; }
                }
                char *line = xstrndup(p, ll);
                char *cut = ellipsize(line, W - 1);
                put_text(1, y0 + r, cut, fg, attr, W - 1);
                free(cut); free(line);
                if (!nl) break;
                p = nl + 1;
            }
        } else {
            put_text(0, y0, "(diff unavailable)", FG_GRAY, AT_DIM, W);
        }
    }
}

/* truncate to maxw display columns with a single … marker (malloc'd) */
/* Text over as many rows as it needs, broken at spaces. The row after it. */
/* The first tab of /help: the keys of `?`, side by side where there is room. */
static void help_general(Dlg *d) {
    int W = term_w();
    dlg_text(d, 2, "Shortcuts", FG_DEFAULT, AT_BOLD, DLG_KEEP);
    /* three columns, two or one: the third group stands beside the others first */
    const char *col[3][20] = { { 0 } };
    int used[3] = { 0, 0, 0 }, cols = W >= 90 ? 3 : W >= 66 ? 2 : 1, most = 0;
    for (int g = 0; g < 3; g++) {
        int c = cols == 3 ? g : cols == 2 ? g / 2 : 0;
        for (int i = 0; i < 8 && HELP_KEYS[g][i] && used[c] < 20; i++) col[c][used[c]++] = HELP_KEYS[g][i];
        if (used[c] > most) most = used[c];
    }
    dlg_body_from(d);
    for (int i = 0; i < most; i++) {
        char *row = cols == 3 ? xstrdupf("%-24s%-38s%s", col[0][i] ? col[0][i] : "", col[1][i] ? col[1][i] : "", col[2][i] ? col[2][i] : "")
                  : cols == 2 ? xstrdupf("%-38s%s", col[0][i] ? col[0][i] : "", col[1][i] ? col[1][i] : "") : xstrdup(col[0][i]);
        dlg_row(d, 2, row, FG_GRAY, 0, DLG_KEEP);
        free(row);
    }
    dlg_body_to(d);
    dlg_air(d);
    dlg_text(d, 2, "For more help: https://github.com/jymchng/fdx-harness/tree/main/docs", FG_DEFAULT, 0, DLG_NOTE);
}

/* /help, /permissions, /mcp: a dialog in place of the prompt; returns its first row. */
static int draw_panel_dialog(App *ap) {
    Panel *p = &ap->panel;
    const int TONE[] = { [TONE_PLAIN] = FG_DEFAULT, [TONE_GREY] = FG_GRAY, [TONE_GOOD] = ux_color(UXC_SUCCESS),
                         [TONE_WARN] = ux_color(UXC_WARNING), [TONE_BAD] = ux_color(UXC_ERROR) };
    int W = term_w(), widest = 0, found = 0, more = p->kind == PANEL_HELP && !p->tab;
    Dlg d;
    dlg_init(&d);
    dlg_fill(&d, 0x2594, ux_color(UXC_PERMISSION), DLG_KEYS);
    if (p->ntabs) dlg_tabs(&d, 2, p->title, p->tabs, p->ntabs, p->tab);
    else dlg_text(&d, 2, p->title ? p->title : "", ux_color(UXC_PERMISSION), AT_BOLD, DLG_KEEP);
    dlg_air(&d);
    if (p->about) dlg_text(&d, 2, p->about, p->page ? FG_DEFAULT : FG_GRAY, 0, p->page ? DLG_KEEP : DLG_NOTE);
    if (p->search) dlg_search(&d, 2, p->ed.buf.s, (int)p->ed.buf.len);
    if (p->about || p->search) dlg_air(&d);
    if (more) help_general(&d);
    if (p->typing) {
        char *line = p->ed.buf.len ? xstrdupf("%.*s█%s", (int)p->ed.cur, p->ed.buf.s, p->ed.buf.s + p->ed.cur)
                                   : xstrdupf("█%s", p->hint ? p->hint : "");
        dlg_wrap(&d, 2, "❯ ", "  ", line, p->ed.buf.len ? FG_DEFAULT : FG_GRAY, 0, DLG_KEEP);
        free(line);
    } else if (!more) {
        for (int i = 0; i < p->n; i++) {
            int w = str_disp_width(p->v[i].text);
            if (p->v[i].kind < PR_HEAD && w > widest) widest = w;
        }
        int col = widest + 6 > W / 2 ? W / 2 : widest + 6;
        dlg_body_from(&d);
        for (int i = 0; i < p->n; i++) {
            const PanelRow *r = &p->v[i];
            if (!panel_shown(p, i)) continue;
            if (r->kind == PR_HEAD) {
                if (d.n > d.body) dlg_row(&d, 0, "", FG_DEFAULT, 0, DLG_KEEP);
                dlg_text(&d, 4, r->text, FG_DEFAULT, AT_BOLD, DLG_KEEP);
                continue;
            }
            found += r->kind == PR_CHOICE;
            if (r->kind == PR_LINE) {
                if (!r->note) dlg_text(&d, 2, r->text, TONE[r->tone], 0, DLG_KEEP);
                else if (!strcmp(r->text, "Status:")) {
                    DlgRow *row = dlg_row(&d, 2, r->text, FG_DEFAULT, 0, DLG_KEEP);
                    row->note = xstrdup(r->note); row->note_x = 17; row->note_fg = TONE[r->tone];
                } else if (p->kind == PANEL_PERMISSIONS) {      /* a folder that stays */
                    char *line = xstrdupf("%s · %s", r->text, r->note);
                    dlg_wrap(&d, 4, "", "", line, TONE[r->tone], 0, DLG_KEEP);
                    free(line);
                } else {
                    char *lead = xstrdupf("%-15s", r->text);
                    dlg_wrap(&d, 2, lead, "               ", r->note, r->tone == TONE_BAD ? TONE[TONE_BAD] : FG_DEFAULT, 0, DLG_KEEP);
                    free(lead);
                }
                continue;
            }
            int sel = i == p->sel, fg = sel ? ux_color(UXC_MENTION) : FG_DEFAULT;
            if (sel) d.follow = d.n - d.body;
            if (p->columns) {
                char *name = ellipsis1(r->text, col - 5);
                char *lead = xstrdupf("%s %s%*s", sel ? "❯" : " ", name, col - 4 - str_disp_width(name), "");
                char *rest = xstrdupf("%*s", col - 2, "");
                dlg_wrap(&d, 2, lead, rest, r->note ? r->note : "", fg, 0, DLG_KEEP);
                free(rest); free(lead); free(name);
                continue;
            }
            dlg_wrap(&d, 2, sel ? "❯ " : "  ", "  ", r->text, fg, 0, DLG_KEEP);
            int at = 4 + str_disp_width(r->text) + 3;
            if (r->note && at + str_disp_width(r->note) <= W) {
                DlgRow *row = &d.v[d.n - 1];
                row->note = xstrdupf("· %s", r->note);
                row->note_x = at - 2;
                row->note_fg = TONE[r->tone];
            } else if (r->note) dlg_wrap(&d, 6, "", "", r->note, TONE[r->tone], 0, DLG_KEEP);
        }
        if (p->search && p->ed.buf.len && !found) dlg_row(&d, 4, "No matches", FG_GRAY, 0, DLG_KEEP);
        dlg_body_to(&d);
        d.most = 14;
    }
    d.more = "  ↓ %d more";
    d.more_fg = FG_GRAY;
    if (p->said) {
        dlg_air(&d);
        dlg_text(&d, 2, p->said, p->bad ? ux_color(UXC_ERROR) : FG_GRAY, 0, DLG_KEEP);
    }
    dlg_air(&d);
    const char *esc = p->page || (p->search && p->ed.buf.len) ? "Esc to go back" : "Esc to close";
    char *keys = p->typing ? xstrdup("Enter to submit · Esc to cancel")
               : p->kind == PANEL_BACKGROUND
                   ? xstrdup(p->page ? "← to go back · Esc to close · x to stop" : p->sel < 0 ? "a for the board of agents · Esc to close"
                             : "↑/↓ to navigate · Enter to view · x to stop · a for the board of agents · Esc to close")
               : p->kind == PANEL_HELP ? xstrdupf("←/→ to switch tabs · %s%s", p->search ? "Type to search · " : "", esc)
               : xstrdupf("%s%s%s%s", p->sel >= 0 ? "↑/↓ to navigate · Enter to select · " : "", p->search ? "Type to search · " : "",
                          p->ntabs ? "←/→ to switch tabs · " : "", esc);
    dlg_text(&d, 2, keys, FG_GRAY, AT_DIM, DLG_KEYS);
    free(keys);
    int top = dlg_draw(ap, &d, &p->off);
    for (int i = 0; i < 8; i++) ap->appr_opt_y[i] = -1;
    return top;
}

/* A question before or after the conversation: the same dialog, from the top. */
static void ask_open(Dlg *d, const char *title) {
    dlg_init(d);
    d->from_top = 1;
    dlg_fill(d, 0x2500, ux_color(UXC_PERMISSION), DLG_KEYS);
    dlg_text(d, 1, title, ux_color(UXC_PERMISSION), AT_BOLD, DLG_KEEP);
    dlg_air(d);
}

static void ask_close(App *ap, Dlg *d, const char *const *options, int n, int sel, const char *keys, int *off) {
    dlg_air(d);
    for (int i = 0; i < n; i++) dlg_option(d, 1, i, 0, sel == i, options[i]);
    dlg_air(d);
    dlg_text(d, 1, keys, FG_GRAY, AT_DIM, DLG_KEYS);
    dlg_draw(ap, d, off);
    for (int i = 0; i < 8; i++) ap->appr_opt_y[i] = -1;
}

/* Workspace trust prompt: the first interactive run in a directory. The
 * reference (Claude Code 2.1.336) asks once, remembers Yes per directory and
 * exits on No/Esc. */
static void draw_trust(App *ap) {
    const ProjectHooks *ph = &ap->trust_ph;
    int hooks = ap->trust_ask == TRUST_ASK_HOOKS;
    Sb has; sb_init(&has);
    config_project_has(ph, &has);
    char *brings = xstrdupf("It has %s: %s", has.len ? has.s : "", ph->files);
    sb_free(&has);
    Dlg d;
    ask_open(&d, hooks ? "New from this project:" : "Accessing workspace:");
    dlg_text(&d, 1, ap->root ? ap->root : "", FG_DEFAULT, AT_BOLD, DLG_KEEP);
    dlg_air(&d);
    if (hooks) {
        dlg_text(&d, 1, "You trusted this folder with an earlier fdx, which did not read all that it brings: "
                 "hooks run by themselves while you work, allow rules and modes save questions, and "
                 "variables can send requests elsewhere.", FG_DEFAULT, 0, DLG_KEEP);
        dlg_air(&d);
        dlg_text(&d, 1, brings, FG_DEFAULT, AT_BOLD, DLG_KEEP);
        dlg_air(&d);
        dlg_text(&d, 1, "Until you say yes fdx uses none of it. /trust changes it later.", FG_GRAY, 0, DLG_NOTE);
    } else {
        dlg_text(&d, 1, "Quick safety check: Is this a project you created or one you trust? If not, take a "
                 "moment to look at what is in this folder first.", FG_DEFAULT, 0, DLG_KEEP);
        dlg_air(&d);
        dlg_text(&d, 1, "fdx can read, edit and execute files here. Hooks, MCP servers and commands in skills "
                 "that come with the project run by themselves.", FG_DEFAULT, 0, DLG_KEEP);
        if (ph->files[0]) {
            dlg_air(&d);
            dlg_text(&d, 1, brings, FG_DEFAULT, AT_BOLD, DLG_KEEP);
        }
        char main_dir[PATH_MAX], *note = NULL;
        if (ap->root && wt_main_of(ap->root, main_dir, sizeof main_dir))
            note = xstrdupf("It is a git worktree: the answer is for its main checkout %s.", main_dir);
        else if (ap->trust_parent_found)
            note = xstrdupf("%s is trusted, but that does not count for the folders in it.", ap->trust_parent);
        if (note) {
            dlg_air(&d);
            dlg_text(&d, 1, note, FG_GRAY, 0, DLG_NOTE);
        }
        free(note);
    }
    free(brings);
    static const char *const OPTIONS[][2] = {
        [TRUST_ASK_FOLDER] = { "No, exit", "Yes, I trust this folder" },
        [TRUST_ASK_HOOKS] = { "No, keep them off", "Yes, use them" },
    };
    ask_close(ap, &d, OPTIONS[ap->trust_ask], 2, ap->trust_sel, "Enter to confirm · Esc to cancel", NULL);
}

/* rows: of the whole screen with the logo; it is not shown in part */
static void welcome(Dlg *d, int rows) {
    char line[80];
    dlg_init(d);
    d->from_top = 1;
    snprintf(line, sizeof line, "Welcome to fdx v%s", FDX_VERSION);
    dlg_text(d, 0, line, ux_color(UXC_ACCENT), 0, DLG_NOTE);
    dlg_air(d);
    if (term_h() < rows) return;
    for (int i = 0; i < 3; i++) dlg_row(d, 1, FDX_LOGO[i], ux_color(UXC_ACCENT), 0, DLG_AIR);
    dlg_air(d);
}

/* The very first question */
static void draw_theme_ask(App *ap) {
    Dlg d;
    welcome(&d, 28);
    dlg_text(&d, 1, "Let's get started.", FG_DEFAULT, 0, DLG_NOTE);
    dlg_air(&d);
    dlg_text(&d, 1, "Choose the text style that looks best with your terminal", FG_DEFAULT, AT_BOLD, DLG_KEEP);
    dlg_text(&d, 1, "To change this later, run /theme", FG_GRAY, 0, DLG_NOTE);
    dlg_air(&d);
    for (int i = 0; i < START_THEMES; i++) {
        char *row = xstrdupf("%s %s", ap->signin_sel == i ? "✔" : " ", theme_label(ux_theme_name((size_t)i)));
        dlg_option(&d, 1, i, 0, ap->signin_sel == i, row);
        free(row);
    }
    theme_sample(&d);
    dlg_air(&d);
    dlg_text(&d, 1, "Enter to confirm", FG_GRAY, 0, DLG_KEYS);
    dlg_draw(ap, &d, NULL);
}

/* The question about the key of the environment, and which login to use */
static void draw_sign_in(App *ap) {
    static const char *const FIRST[] = { "Anthropic Console account · API usage billing", "ChatGPT account · Codex with a subscription",
                                         "Another provider · OpenAI, Google, xAI" };
    static const char *const OTHER[] = { "OpenAI", "Google", "xAI" };
    static const char *const YES[] = { "Yes", "No (recommended)" };
    char line[200];
    Dlg d;
    welcome(&d, 20);
    if (ap->state == ST_KEY_ASK) {
        const char *key = getenv("ANTHROPIC_API_KEY");
        size_t len = key ? strlen(key) : 0;
        dlg_fill(&d, 0x2500, ux_color(UXC_PERMISSION), DLG_KEYS);
        dlg_text(&d, 2, "Detected a custom API key in your environment", ux_color(UXC_PERMISSION), AT_BOLD, DLG_KEEP);
        dlg_air(&d);
        snprintf(line, sizeof line, "ANTHROPIC_API_KEY: sk-ant-...%s", len > 40 ? key + len - 20 : "");
        dlg_text(&d, 2, line, FG_DEFAULT, 0, DLG_KEEP);
        dlg_air(&d);
        dlg_text(&d, 2, "Do you want to use this API key?", FG_DEFAULT, 0, DLG_KEEP);
        dlg_air(&d);
        for (int i = 0; i < 2; i++) dlg_option(&d, 2, i, 0, ap->signin_sel == i, YES[i]);
        dlg_air(&d);
        dlg_text(&d, 2, "Enter to confirm · Esc to cancel", FG_GRAY, 0, DLG_KEYS);
    } else if (ap->signin_step == 2) {
        const char *p = ap->signin_provider;
        snprintf(line, sizeof line, "Paste the API key of your %s account:", !strcmp(p, "anthropic") ? "Anthropic"
                 : !strcmp(p, "openai") ? "OpenAI" : !strcmp(p, "gemini") ? "Google" : "xAI");
        dlg_text(&d, 1, line, FG_DEFAULT, AT_BOLD, DLG_KEEP);
        dlg_air(&d);
        int stars = (int)ap->signin_ed.buf.len, most = term_w() - 8;
        if (most > 150) most = 150;
        if (stars > most) stars = most < 0 ? 0 : most;
        memset(line, '*', (size_t)stars);
        snprintf(line + stars, sizeof line - (size_t)stars, "█");
        char *field = xstrdupf("❯ %s", line);
        dlg_row(&d, 1, field, FG_DEFAULT, 0, DLG_KEEP);
        free(field);
        dlg_air(&d);
        if (ap->signin_note) dlg_text(&d, 1, ap->signin_note, ux_color(UXC_ERROR), 0, DLG_KEEP);
        dlg_text(&d, 1, "It is saved in ~/.fdx/auth.json, readable by you alone.", FG_GRAY, 0, DLG_NOTE);
        dlg_air(&d);
        dlg_text(&d, 1, "Enter to save · Esc to go back", FG_GRAY, 0, DLG_KEYS);
    } else {
        dlg_text(&d, 1, "fdx can be used with an API key, billed by use, or with a ChatGPT subscription.", FG_DEFAULT, 0, DLG_NOTE);
        dlg_air(&d);
        if (ap->signin_several[0]) { dlg_text(&d, 1, ap->signin_several, ux_color(UXC_WARNING), 0, DLG_KEEP); dlg_air(&d); }
        dlg_text(&d, 1, ap->signin_step ? "Select a provider:" : "Select login method:", FG_DEFAULT, AT_BOLD, DLG_KEEP);
        dlg_air(&d);
        for (int i = 0; i < 3; i++) dlg_option(&d, 1, i, i + 1, ap->signin_sel == i, (ap->signin_step ? OTHER : FIRST)[i]);
        dlg_air(&d);
        dlg_text(&d, 1, "Enter to confirm · Esc to cancel", FG_GRAY, 0, DLG_KEYS);
    }
    dlg_draw(ap, &d, NULL);
}

/* Files from outside that the project's instruction files import */
static void draw_import_ask(App *ap) {
    if (!ap->import_ask) return;
    Dlg d;
    ask_open(&d, "Imports from outside this folder");
    dlg_text(&d, 1, "The instruction files of this project import:", FG_DEFAULT, 0, DLG_KEEP);
    dlg_air(&d);
    dlg_body_from(&d);
    for (const char *p = ap->import_ask; *p;) {
        size_t n = strcspn(p, "\n");
        char *one = xstrndup(p, n), *t = path_tilde(one), *shown = utf8_visible(t);
        dlg_text(&d, 3, shown, FG_DEFAULT, AT_BOLD, DLG_KEEP);
        free(shown);
        free(t);
        free(one);
        p += n + (p[n] == '\n');
    }
    dlg_body_to(&d);
    d.more = "… and %d more";
    dlg_air(&d);
    dlg_text(&d, 1, "Yes sends their text to the model, now and later.", FG_DEFAULT, 0, DLG_KEEP);
    static const char *const OPTIONS[2] = { "No, leave such files out", "Yes, load them for this project" };
    ask_close(ap, &d, OPTIONS, 2, ap->import_sel, "Enter to confirm · Esc to ask me later", NULL);
}

/* A server that the project brings and that needs the person's yes */
static void draw_mcp_ask(App *ap) {
    const McpServerCfg *c = ap->mcp_ask;
    if (!c) return;
    char *name = utf8_visible(c->name);
    char *title = xstrdupf("New MCP server in %s: %s", c->shared ? ".mcp.json" :
                           strcmp(c->scope, "local") ? ".fdx/settings.json" : ".fdx/settings.local.json", name);
    Dlg d;
    ask_open(&d, title);
    if (!c->url) {
        dlg_text(&d, 1, "This project wants to run a program on your computer:", FG_DEFAULT, 0, DLG_KEEP);
    } else {
        /* the host that the variables of the address lead to now */
        char *origin = mcp_http_origin(c->url);
        char *to = xstrdupf("This project wants to connect to %s", origin ? origin : "a server");
        dlg_text(&d, 1, to, FG_DEFAULT, 0, DLG_KEEP);
        if (*ap->mcp_ask_where) {
            char *where = xstrdupf("This address is on %s.", ap->mcp_ask_where);
            dlg_text(&d, 1, where, ux_color(UXC_WARNING), AT_BOLD, DLG_KEEP);
            free(where);
        }
        free(to);
        free(origin);
    }
    dlg_air(&d);
    char *said = mcp_command_text(c, 1), *text = plain_sight(said, 1);
    free(said);
    dlg_body_from(&d);
    dlg_text(&d, 3, text, FG_DEFAULT, AT_BOLD, DLG_KEEP);
    dlg_body_to(&d);
    d.exact = 1;
    d.more = "… %d more rows not shown here · PgUp/PgDn";
    dlg_air(&d);
    dlg_text(&d, 1, "Your answer holds until this entry changes.", FG_GRAY, 0, DLG_NOTE);
    char *all = ap->mcp_ask_others ? xstrdupf("Use this one and the others in .mcp.json: %s", ap->mcp_ask_others) : NULL;
    const char *options[3] = { "Continue without this server", "Use this server", all };
    ask_close(ap, &d, options, all ? 3 : 2, ap->mcp_ask_sel, "Enter to confirm · Esc to ask me later", &ap->appr_plan_off);
    free(all);
    free(text);
    free(title);
    free(name);
}

/* Plugins that Claude Code installed and that nobody has said yes or no to */
static void draw_plugin_ask(App *ap) {
    Dlg d;
    ask_open(&d, "Plugins of Claude Code");
    dlg_text(&d, 1, "Claude Code has these plugins installed. Hooks, servers and programs of a plugin run with your rights:",
             FG_DEFAULT, 0, DLG_KEEP);
    dlg_air(&d);
    dlg_body_from(&d);
    if (ap->plugin_ask) dlg_text(&d, 3, ap->plugin_ask, FG_DEFAULT, AT_BOLD, DLG_KEEP);
    if (d.n > d.body + 1 && !d.v[d.n - 1].text[0]) free(d.v[--d.n].text);     /* after the last newline */
    dlg_body_to(&d);
    d.more = "… and %d more: fdx plugin list";
    dlg_air(&d);
    dlg_text(&d, 1, "fdx changes nothing in ~/.claude. A yes holds for these files as they are now. /plugin changes it later.",
             FG_GRAY, 0, DLG_NOTE);
    static const char *const OPTIONS[] = { "Do not use them in fdx", "Use these plugins in fdx, too" };
    ask_close(ap, &d, OPTIONS, 2, ap->plugin_ask_sel, "Enter to confirm · Esc to ask me later", NULL);
}

/* At the end of a session in a worktree */
static void draw_tree_ask(App *ap) {
    Dlg d;
    ask_open(&d, "Exiting worktree session");
    char *line = xstrdupf("This worktree has %s:", ap->tree_work);
    dlg_text(&d, 1, line, FG_DEFAULT, 0, DLG_KEEP);
    free(line);
    dlg_body_from(&d);
    dlg_text(&d, 3, ap->tree_ask, FG_DEFAULT, AT_BOLD, DLG_KEEP);
    dlg_body_to(&d);
    dlg_air(&d);
    dlg_text(&d, 1, "Files that git ignores are not counted, and go with it.", FG_GRAY, 0, DLG_NOTE);
    char *off = xstrdupf("Remove the worktree and its branch %s", ap->tree_branch);
    const char *options[2] = { "Keep the worktree", off };
    ask_close(ap, &d, options, 2, ap->tree_sel, "Enter to confirm · Esc to keep it", NULL);
    free(off);
}

/* Trusted-directory settings view (/trust, T in the hub): list, revoke and
 * reset. Trust entries are exact canonical directories, never prefixes. */
/* /skills: one row for each, and what is to say about the selected one. */
static void draw_skills(App *ap, int y0, int rows) {
    static const char *const SHOWN[SKILL_STATES] = { "on", "name-only", "user-only", "off" };
    static const char *const MEANS[SKILL_STATES] = {
        "The model sees its name and description, and it is in the / menu.",
        "The model sees only its name; it is in the / menu.",
        "Hidden from the model; it is in the / menu.",
        "Hidden from the model and from the / menu.",
    };
    int maxw = term_w() - 4, y = y0, n = (int)skills_own(&ap->skills);
    char head[80];
    snprintf(head, sizeof head, "Skills (%d)", n);
    put_text(2, y, head, ux_color(UXC_PERMISSION), AT_BOLD, maxw);
    y += 2;
    int visible = rows - 10;
    if (visible < 1) visible = 1;
    int first = ap->skills_sel - visible + 1;
    if (first < 0) first = 0;
    for (int i = first; i < n && i < first + visible; i++, y++) {
        const Skill *sk = &ap->skills.v[i];
        int sel = i == ap->skills_sel, st = ap->skills_state[i], own = skills_can_override(sk);
        put_text(2, y, sel ? "❯ " : "  ", ux_color(UXC_MENTION), 0, 2);
        put_text(4, y, own ? SHOWN[st] : "plugin", !own || st == SKILL_OFF ? FG_GRAY : ux_color(st ? UXC_WARNING : UXC_SUCCESS), 0, 10);
        char *line = xstrdupf("/%s", sk->name), *desc = xstrdupf(" · %s", *sk->desc ? sk->desc : "no description");
        int w = str_disp_width(line);
        put_text(15, y, line, sel ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, maxw - 13);
        if (w < maxw - 13) put_text(15 + w, y, desc, FG_GRAY, AT_DIM, maxw - 13 - w);
        free(line);
        free(desc);
    }
    const Skill *sk = &ap->skills.v[ap->skills_sel];
    y++;
    char *path = path_tilde(sk->path);
    put_text(4, y++, path, FG_GRAY, AT_DIM, maxw - 2);
    free(path);
    put_text(4, y++, skills_can_override(sk) ? MEANS[ap->skills_state[ap->skills_sel]] : "It comes with a plugin: /plugin manages it.",
             FG_GRAY, 0, maxw - 2);
    if (sk->no_model || !sk->user_invocable)
        put_text(4, y++, sk->no_model ? "Its file says that only you can run it." : "Its file says that only the model can run it.",
                 FG_GRAY, 0, maxw - 2);
    if (sk->hooks) put_text(4, y++, "It has hooks, which run once the skill is in use.", FG_GRAY, 0, maxw - 2);
    if (sk->problems) {
        char *line = xstrdupf("not supported, without effect: %s", sk->problems);
        put_text(4, y++, line, ux_color(UXC_WARNING), 0, maxw - 2);
        free(line);
    }
}

static void draw_trust_manager(App *ap, int y0, int rows) {
    int W = term_w();
    int maxw = W - 4;
    int y = y0;
    put_text(2, y++, "Workspace trust", ux_color(UXC_PERMISSION), AT_BOLD, maxw);
    y++;
    put_text(2, y++, "Current project:", FG_GRAY, AT_DIM, maxw);
    put_text(4, y++, ap->root ? ap->root : "", ux_color(UXC_ACCENT), 0, maxw);
    const char *off = trust_kept_off(ap->root);
    char state[120];
    snprintf(state, sizeof state, off ? "trusted, but not %s (g changes that)" : "%s",
             off ? off : trust_is_trusted(ap->root) ? "trusted" : "not trusted");
    put_text(4, y++, state,
             trust_is_trusted(ap->root) ? ux_color(UXC_SUCCESS) : FG_GRAY, 0, maxw);
    put_text(2, y++, "Trust is for one directory, not for the projects in it.",
             FG_GRAY, AT_DIM, maxw);
    y++;
    if (ap->trust_n == 0) {
        put_text(2, y++, "No directories are trusted.", FG_GRAY, AT_DIM, maxw);
    } else {
        put_text(2, y++, "Trusted directories:", FG_DEFAULT, AT_BOLD, maxw);
        int visible = rows - 8;
        if (visible < 1) visible = 1;
        int first = ap->trustm_sel - visible + 1;
        if (first < 0) first = 0;
        for (size_t i = (size_t)first; i < ap->trust_n && y < y0 + rows - 2; i++) {
            int sel = (int)i == ap->trustm_sel;
            put_text(2, y, sel ? "❯ " : "  ", ux_color(UXC_MENTION), 0, 2);
            put_text(4, y, ap->trust_v[i], sel ? ux_color(UXC_MENTION) : FG_DEFAULT, 0, maxw - 2);
            y++;
        }
    }
    if (ap->trustm_ask) {
        char ask[1200];
        if (ap->trustm_ask == 'R')
            snprintf(ask, sizeof ask, "Forget every trusted directory? ctrl+x to confirm");
        else
            snprintf(ask, sizeof ask, "Stop trusting %s? ctrl+x to confirm",
                     ap->trust_n ? path_base(ap->trust_v[ap->trustm_sel]) : "");
        put_text(2, y0 + rows - 1, ask, ux_color(UXC_ERROR), AT_BOLD, maxw);
    }
}

void ui_render(App *ap) {
    int H = term_h();
    int W = term_w();
    (void)W;

    int status = statusbar_rows(ap);
    int agents = ui_agent_rows(ap);
    int footer = 1 + status + agents, panel = ap->help_panel && (ap->state == ST_CONVERSATION || ap->state == ST_AGENTS_HUB || ap->state == ST_NEW_AGENT);
    if (panel) {                             /* the keys, but never the prompt itself */
        footer = help_panel(-1, ap);
        if (footer > H - 6) footer = H > 7 ? H - 6 : 1;
        status = agents = 0;
    }
    int input_rows = ui_input_rows(ap);
    int working = (session_working(ap) || ap->compacting) && ap->state == ST_CONVERSATION;
    int tasks = task_rows(ap);
    int gap = is_talk(ap) && H >= 12;       /* the row above the input */
    SegLines tip = { 0 };
    int status_rows = working ? status_lines(ap, &tip) : 0;
    int header = (ap->state == ST_CONVERSATION && ap->cur && ap->cur->conv.n > 0)
                 ? 0 : ui_header_rows(ap);
    int rules = is_talk(ap) || is_hub(ap) ? 2 : 0;

    int conv_rows = H - header - footer - input_rows - gap - rules;
    if (conv_rows < 0) conv_rows = 0;

    int show_conv = ap->state == ST_CONVERSATION || ap->state == ST_AGENTS_HUB ||
                    ap->state == ST_TEAM || ap->state == ST_APPROVAL ||
                    ap->state == ST_CHANGE_REVIEW || ap->state == ST_NEW_AGENT ||
                    ap->state == ST_HELP || ap->state == ST_TRANSCRIPT;
    (void)show_conv;

    /* clear back buffer for this frame */
    Cell *bb = term_back_buffer();
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            bb[y * W + x].cp = ' ';
            bb[y * W + x].fg = FG_DEFAULT;
            bb[y * W + x].attr = 0;
            bb[y * W + x].flags = 0;
            bb[y * W + x].xfg = bb[y * W + x].xbg = 0;
        }

    /* these take the place of the prompt and its lines; the notices wait */
    if (ap->state == ST_APPROVAL) {
        draw_approval_screen(ap);
        term_flip();
        return;
    }
    void (*ask)(App *) = ap->state == ST_TRUST ? draw_trust : ap->state == ST_IMPORT_ASK ? draw_import_ask
                       : ap->state == ST_MCP_ASK ? draw_mcp_ask : ap->state == ST_PLUGIN_ASK ? draw_plugin_ask
                       : ap->state == ST_TREE_ASK ? draw_tree_ask
                       : ap->state == ST_THEME_ASK ? draw_theme_ask
                       : ap->state == ST_KEY_ASK || ap->state == ST_SIGN_IN ? draw_sign_in : NULL;
    if (ask || ap->state == ST_TRANSCRIPT || ap->state == ST_RESUME) {
        if (ask) ask(ap);
        else if (ap->state == ST_RESUME) { draw_resume(ap); draw_toasts(ap, ap->toast_y); }
        else draw_transcript(ap, 0, H - 2);
        term_flip();
        return;
    }
    int panel_open = ap->state == ST_PANEL;
    if (ap->cur && (panel_open || (ap->state == ST_CONVERSATION && picker_is_dialog(&ap->popup)))) {
        int top = panel_open ? draw_panel_dialog(ap) : draw_picker(ap);
        if (ap->cur->conv.n) { if (top > 0) draw_conversation(ap, 0, top); }
        else if (top >= ui_header_rows(ap)) draw_logo_header(ap);
        seglines_free(&tip);
        term_flip();
        return;
    }

    draw_header(ap);

    if (is_talk(ap)) {
        if (ap->cur && !ap->opening && ap->cur->conv.n)
            draw_conversation(ap, header, conv_rows - status_rows - tasks);
        if (working) draw_status_row(ap, header + conv_rows - status_rows - tasks, &tip);
        if (tasks) draw_task_rows(ap, header + conv_rows - tasks);
        /* menu overlays the conversation; the input stays anchored between
         * its two rules (measured: Claude Code never moves the input) */
        if (gap && !ap->opening) draw_effort_row(ap, header + conv_rows);
        draw_popup(ap, header + conv_rows + gap);
        /* the input draws its own top/bottom rules so scroll badges can be
         * embedded in them */
        draw_input(ap, header + conv_rows + gap + 1, input_rows);
    } else if (ap->state == ST_PLUGINS) {
        plugin_panel_draw(ap->plugins, header, conv_rows);
    } else if (ap->state == ST_SKILLS) {
        draw_skills(ap, header, conv_rows);
    } else if (ap->state == ST_TRUST_MANAGER) {
        draw_trust_manager(ap, header, conv_rows);
    } else if (is_hub(ap)) {
        draw_hub(ap, header, conv_rows);
        draw_input(ap, header + conv_rows + 1, input_rows);
    } else if (ap->state == ST_REWIND) {
        draw_rewind(ap, header, conv_rows);
    } else if (ap->state == ST_TEAM) {
        draw_team(ap, header, conv_rows);
    } else if (ap->state == ST_SUBAGENT) {
        draw_subagent(ap, header, conv_rows);
    } else if (ap->state == ST_TASKS) {
        draw_tasks(ap, header, conv_rows);
    } else if (ap->state == ST_CHANGE_REVIEW) {
        draw_diff(ap, header, conv_rows);
    } else if (ap->state == ST_HELP) {
        draw_help(ap, header, conv_rows);
    }

    /* notices live above the input, never on top of it */
    ap->toast_y = H - footer - input_rows - rules;
    draw_toasts(ap, ap->toast_y);
    seglines_free(&tip);
    if (status) statusbar_draw(ap, H - footer, status);
    if (panel) help_panel(H - footer, ap);
    else {
        draw_footer(ap, H - 1 - agents);
        if (agents) draw_agent_rows(ap, H - agents);
    }
    term_flip();
}
