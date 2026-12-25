/* fdx - panel.c: the rows and keys of /help, /permissions and /mcp. */
#include "panel.h"
#include "term.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

void panel_init(Panel *p, int kind) {
    memset(p, 0, sizeof *p);
    p->kind = kind;
    p->sel = -1;
    ed_init(&p->ed);
}

void panel_clear(Panel *p) {
    for (int i = 0; i < p->n; i++) { free(p->v[i].text); free(p->v[i].note); }
    p->n = 0;
    free(p->about);
    p->about = NULL;
    p->title = p->hint = NULL;
    p->search = p->typing = p->columns = p->ntabs = 0;
}

void panel_free(Panel *p) {
    panel_clear(p);
    free(p->v);
    free(p->said);
    ed_free(&p->ed);
    memset(p, 0, sizeof *p);
}

void panel_add(Panel *p, int kind, int id, const char *text, const char *note, int tone) {
    if (p->n == p->cap) { p->cap = p->cap ? p->cap * 2 : 32; p->v = xrealloc(p->v, (size_t)p->cap * sizeof *p->v); }
    p->v[p->n++] = (PanelRow){ .text = utf8_visible(text ? text : ""), .note = note && *note ? utf8_visible(note) : NULL,
                               .kind = kind, .tone = tone, .id = id };
}

static int can_choose(const PanelRow *r) { return r->kind == PR_CHOICE || r->kind == PR_FIXED; }

int panel_shown(const Panel *p, int row) {
    const PanelRow *r = &p->v[row];
    if (!p->search || !p->ed.buf.len || r->kind == PR_FIXED || r->kind == PR_LINE) return 1;
    if (r->kind == PR_HEAD) {                /* with the first row below it that is found */
        for (int i = row + 1; i < p->n && p->v[i].kind != PR_HEAD; i++)
            if (can_choose(&p->v[i]) && panel_shown(p, i)) return 1;
        return 0;
    }
    return strcasestr(r->text, p->ed.buf.s) || (r->note && strcasestr(r->note, p->ed.buf.s));
}

/* From `from` on in this direction, around both ends; -1 = there is none. */
static int next_choice(const Panel *p, int from, int step) {
    for (int k = 0; k < p->n; k++) {
        int i = ((from + k * step) % p->n + p->n) % p->n;
        if (can_choose(&p->v[i]) && panel_shown(p, i)) return i;
    }
    return -1;
}

void panel_settle(Panel *p) {
    if (p->sel >= p->n) p->sel = p->n - 1;
    p->sel = next_choice(p, p->sel < 0 ? 0 : p->sel, 1);
}

/* What is searched for: the best row is the first that was found. */
static void searched(Panel *p) {
    int found = -1;
    for (int i = 0; i < p->n && found < 0; i++) if (p->v[i].kind == PR_CHOICE && panel_shown(p, i)) found = i;
    p->sel = found >= 0 ? found : 0;
    panel_settle(p);
}

void panel_go(Panel *p, int page) {
    int from = p->page;
    if (from >= 0 && from < 8 && page > from) p->was[from] = p->sel;
    p->sel = page < from ? p->was[page] : 0;
    p->page = page;
    p->off = 0;
    ed_clear(&p->ed);
}

char *panel_visible(const char *text) {
    Sb b; sb_init(&b);
    while (*text) {
        size_t n = strcspn(text, "\n");
        char *line = xstrndup(text, n), *clean = utf8_visible(line);
        sb_add(&b, clean);
        free(clean);
        free(line);
        text += n;
        if (*text) sb_addch(&b, *text++);
    }
    return b.s ? b.s : xstrdup("");
}

void panel_say(Panel *p, char *text, int bad) {
    free(p->said);
    p->said = text ? panel_visible(text) : NULL;
    free(text);
    p->bad = bad;
}

static PanelDid turn(Panel *p, int step) {
    if (p->ntabs < 2) return PANEL_STAYS;
    p->tab = (p->tab + step + p->ntabs) % p->ntabs;
    panel_go(p, p->page);
    return PANEL_TAB;
}

static int kills(Editor *e, int code) {
    if (code == CTRL_KEY('u')) ed_kill_home(e);
    else if (code == CTRL_KEY('k')) ed_kill_end(e);
    else if (code == CTRL_KEY('w')) ed_kill_word(e);
    else return 0;
    return 1;
}

PanelDid panel_key(Panel *p, int code, uint32_t cp) {
    if (p->said && code != K_MOUSE && code != K_MOUSEREL && code != K_MOUSEMOVE) panel_say(p, NULL, 0);
    if (code == CTRL_KEY('c')) return PANEL_BACK;
    if (p->typing) {
        if (code == K_ESC) return PANEL_BACK;
        if (code == K_ENTER) return p->ed.buf.len ? PANEL_ENTER : PANEL_STAYS;
        if (code == K_ALTENTER || code == K_CTRLJ || code == K_TAB) return PANEL_STAYS;      /* one line */
        if (!kills(&p->ed, code)) ed_key(&p->ed, code, cp);
        return PANEL_STAYS;
    }
    size_t len = p->ed.buf.len;
    if (len && kills(&p->ed, code)) { searched(p); return PANEL_STAYS; }
    int step = code == K_UP || code == K_WHEELUP || code == CTRL_KEY('p') ? -1
             : code == K_DOWN || code == K_WHEELDOWN || code == CTRL_KEY('n') ? 1 : 0;
    if (step) {
        if (p->sel < 0) p->off = p->off + step < 0 ? 0 : p->off + step;
        else p->sel = next_choice(p, p->sel + step, step);
        return PANEL_STAYS;
    }
    switch (code) {
        case K_LEFT: case K_BTAB: return turn(p, -1);
        case K_RIGHT: case K_TAB: return turn(p, 1);
        case K_PGUP: case K_PGDN:
            for (int i = 0; i < 10; i++) {           /* does not go around */
                int to = p->sel < 0 ? -1 : next_choice(p, p->sel + (code == K_PGUP ? -1 : 1), code == K_PGUP ? -1 : 1);
                if (to < 0) p->off = code == K_PGDN ? p->off + 1 : p->off ? p->off - 1 : 0;
                else if (code == K_PGUP ? to < p->sel : to > p->sel) p->sel = to;
            }
            break;
        case K_HOME: if (p->sel >= 0) p->sel = next_choice(p, 0, 1); p->off = 0; break;
        case K_END: if (p->sel >= 0) p->sel = next_choice(p, p->n - 1, -1); break;
        case K_ENTER: return p->sel >= 0 ? PANEL_ENTER : PANEL_STAYS;
        case K_ESC:
            if (!len) return PANEL_BACK;
            ed_clear(&p->ed);
            searched(p);
            break;
        case K_BSP: case K_CHAR: case K_PASTE:
            if (!p->search || (code == K_CHAR && cp == ' ' && !len)) break;
            ed_key(&p->ed, code, cp);
            if (p->ed.buf.len != len) searched(p);
            break;
        default: break;
    }
    return PANEL_STAYS;
}
