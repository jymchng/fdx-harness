/* fdx - term.c: terminal backend. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "term.h"
#include "text.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <signal.h>

#define ALT_ENTER_SEQ "\033\r"

static struct termios ORIG;
static int raw_on = 0, inited = 0, eof_flag = 0, have_color = 1;
static Cell *front = NULL, *back = NULL;

/* OSC 8 link interning: cells carry a small id, the terminal output carries
 * the URL only on transitions. Links live for the process lifetime. */
#define TERM_LINK_MAX 256
static char *g_link_url[TERM_LINK_MAX];
static int g_link_n;

static int term_link_id(const char *url) {
    if (!url || !*url) return 0;
    for (int i = 1; i <= g_link_n; i++)
        if (!strcmp(g_link_url[i], url)) return i;
    if (g_link_n + 1 >= TERM_LINK_MAX) return 0;
    g_link_url[++g_link_n] = xstrdup(url);
    return g_link_n;
}
static int W = 80, H = 24;
static Sb OUT;

/* ---- input state ---- */
static Sb PEND;
static Sb PASTE;
static int pasting = 0;

static int g_fg = -1, g_attr = -1;
static uint32_t g_xfg, g_xbg;
static int last_x = -1, last_y = -1;

int term_w(void) { return W; }
int term_h(void) { return H; }
int term_has_color(void) { return have_color; }
void term_set_color(int on) { have_color = on; }
int term_eof(void) { return eof_flag; }

Cell *term_back_buffer(void) { return back; }
size_t term_pending(void) { return PEND.len; }

static void term_write(const char *s, size_t n) {
    ssize_t ignored = write(1, s, n);
    (void)ignored;
}
static void term_write_str(const char *s) { term_write(s, strlen(s)); }

/* Ask for keys that have no byte of their own, such as Ctrl+Enter: the kitty
 * protocol (5: tell keys apart, and where the key is on a US keyboard) and
 * xterm's modifyOtherKeys. A terminal that knows neither ignores both. */
static const char KEYS_ON[] = "\033[>5u\033[>4;1m", KEYS_OFF[] = "\033[>4m\033[<u";
static volatile sig_atomic_t reports;

static void keys_report(int on) {
    const char *term = getenv("TERM"), *prog = getenv("TERM_PROGRAM");
    if (on && ((prog && !strcmp(prog, "Apple_Terminal")) ||
               (term && (!strcmp(term, "linux") || !strcmp(term, "dumb"))))) return;
    if (on || reports) term_write_str(on ? KEYS_ON : KEYS_OFF);
    reports = on;
}

/* ---- the ground of the terminal, for the theme "auto" ---- */
static int ground = -1, ground_wanted;
#define ASK_GROUND "\033]11;?\033\\"

/* "rgb:RRRR/GGGG/BBBB" with one to four digits each, or "#RRGGBB" */
static void ground_said(const char *s, size_t n) {
    double v[3] = { 0 };
    int parts = 0;
    char text[64];
    snprintf(text, sizeof text, "%.*s", (int)(n < sizeof text ? n : sizeof text - 1), s);
    char *p = strchr(text, ':');
    if (p) {
        for (p++; parts < 3 && *p; parts++) {
            size_t digits = strspn(p, "0123456789abcdefABCDEF");
            if (digits < 1 || digits > 4) return;
            v[parts] = (double)strtol(p, NULL, 16) / (double)((1L << 4 * digits) - 1);
            p += digits;
            if (*p == '/') p++;
        }
    } else if (text[0] == '#' && strspn(text + 1, "0123456789abcdefABCDEF") >= 6) {
        long rgb = strtol(text + 1, NULL, 16);
        for (; parts < 3; parts++) v[parts] = (double)(rgb >> (16 - 8 * parts) & 255) / 255;
    }
    if (parts == 3) ground = 0.299 * v[0] + 0.587 * v[1] + 0.114 * v[2] > 0.5;
}

/* An answer of the terminal at s, "\033]11;...": its length, 0 = not all of it
 * is here, -1 = something else. */
static long ground_answer(const char *s, size_t n) {
    size_t head = n < 5 ? n : 5;
    if (memcmp(s, "\033]11;", head)) return -1;
    for (size_t i = 5; i < n && i < 128; i++) {
        size_t end = s[i] == 7 ? 1 : s[i] == '\033' && i + 1 < n && s[i + 1] == '\\' ? 2 : 0;
        if (end) { ground_said(s + 5, i - 5); return (long)(i + end); }
    }
    return n >= 128 ? -1 : 0;
}

int term_ground(void) {
    if (ground >= 0) return ground;
    /* COLORFGBG "15;0": the last number is the ground */
    const char *said = getenv("COLORFGBG"), *last = said ? strrchr(said, ';') : NULL;
    return last && isdigit((unsigned char)last[1]) ? atoi(last + 1) == 7 || atoi(last + 1) == 15 : -1;
}

void term_ask_ground(int wait_ms) {
    if (!inited || !have_color) return;
    term_write_str(ground_wanted ? ASK_GROUND : "\033[?2031h" ASK_GROUND);
    ground_wanted = 1;
    int64_t until = now_ms() + wait_ms;
    while (ground < 0 && !eof_flag && now_ms() < until) {
        struct pollfd p = { .fd = 0, .events = POLLIN, .revents = 0 };
        if (poll(&p, 1, (int)(until - now_ms())) <= 0) break;
        char buf[512];
        ssize_t n = read(0, buf, sizeof buf);
        if (n <= 0) { if (n < 0 && errno == EINTR) continue; eof_flag = 1; break; }
        sb_addn(&PEND, buf, (size_t)n);
        /* it can stand behind keys that were typed early: they stay */
        char *at = memmem(PEND.s, PEND.len, "\033]11;", 5);
        long len = at ? ground_answer(at, PEND.len - (size_t)(at - PEND.s)) : 0;
        if (len > 0) {
            size_t from = (size_t)(at - PEND.s);
            memmove(at, at + len, PEND.len - from - (size_t)len);
            PEND.len -= (size_t)len;
            PEND.s[PEND.len] = 0;
        }
    }
}

int term_init(void) {
    if (!isatty(0) || !isatty(1)) return -1;
    tcgetattr(0, &ORIG);
    struct termios t = ORIG;
    cfmakeraw(&t);
    tcsetattr(0, TCSANOW, &t);
    raw_on = 1;
    /* keys typed before this moment stay: they are the start of a prompt.
     * Only a security question drops them, see term_discard_input(). */

    const char *term = getenv("TERM");
    if (!term || !*term || strcmp(term, "dumb") == 0 || getenv("NO_COLOR"))
        have_color = 0;

    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        W = ws.ws_col; H = ws.ws_row;
    }
    front = xcalloc((size_t)W * H, sizeof(Cell));
    back  = xcalloc((size_t)W * H, sizeof(Cell));
    memset(front, 0xff, (size_t)W * H * sizeof(Cell));

    sb_init(&OUT);
    sb_init(&PEND);
    sb_init(&PASTE);

    term_write_str("\033[?1049h\033[?25l\033[?2004h\033[?1000h\033[?1006h\033[?1003h\033[?1004h");
    keys_report(1);
    term_write_str("\033[2J\033[H");
    inited = 1;
    return 0;
}

/* Best-effort terminal restore on an external kill (SIGTERM/SIGHUP/SIGQUIT):
 * the normal exit path already restores; this covers `kill`, a closed
 * terminal or a logout. Only async-signal-safe calls are used. */
static void term_on_fatal_signal(int sig) {
    static const char seq[] =
        "\033[0m\033[?25h\033[?2004l\033[?1006l\033[?1004l\033[?1003l\033[?1000l\033[?1049l";
    ssize_t ignored = reports ? write(STDOUT_FILENO, KEYS_OFF, sizeof KEYS_OFF - 1) : 0;
    if (ground_wanted) ignored = write(STDOUT_FILENO, "\033[?2031l", 8);
    ignored = write(STDOUT_FILENO, seq, sizeof seq - 1);
    (void)ignored;
    if (raw_on) tcsetattr(STDIN_FILENO, TCSANOW, &ORIG);
    signal(sig, SIG_DFL);
    raise(sig);
}

void term_install_signal_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = term_on_fatal_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
}

/* Set the window title. Control bytes are replaced so a project name can
 * never inject another escape sequence. */
void term_set_title(const char *title) {
    if (!inited) return;
    char clean[256];
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)(title ? title : "");
         *p && n + 1 < sizeof clean; p++) {
        clean[n++] = (*p < 32 || *p == 127) ? ' ' : (char)*p;
    }
    clean[n] = 0;
    char seq[300];
    int len = snprintf(seq, sizeof seq, "\033]0;%s\007", clean);
    if (len > 0) {
        ssize_t ignored = write(STDOUT_FILENO, seq, (size_t)len);
        (void)ignored;
    }
}

void term_restore(void) {
    if (!inited) return;
    keys_report(0);
    if (ground_wanted) term_write_str("\033[?2031l");
    term_write_str("\033[0m\033[?25h\033[?2004l\033[?1006l\033[?1004l\033[?1003l\033[?1000l\033[?1049l\033]0;\007");
    if (raw_on) { tcsetattr(0, TCSANOW, &ORIG); raw_on = 0; }
    inited = 0;
}

/* Leave the alternate screen and give the terminal back in cooked mode so an
 * external editor can own it. Unlike term_restore() the backend stays
 * initialized: term_resume() re-enters raw mode and repaints in place. */
void term_suspend(void) {
    if (!inited) return;
    keys_report(0);
    if (ground_wanted) term_write_str("\033[?2031l");
    term_write_str("\033[0m\033[?25h\033[?2004l\033[?1006l\033[?1004l\033[?1003l\033[?1000l\033[?1049l");
    if (raw_on) { tcsetattr(0, TCSANOW, &ORIG); raw_on = 0; }
}

void term_resume(void) {
    if (!inited) return;
    struct termios t = ORIG;
    cfmakeraw(&t);
    tcsetattr(0, TCSANOW, &t);
    raw_on = 1;
    term_write_str("\033[?1049h\033[?25l\033[?2004h\033[?1000h\033[?1006h\033[?1003h\033[?1004h");
    keys_report(1);
    if (ground_wanted) term_write_str("\033[?2031h" ASK_GROUND);
    term_write_str("\033[2J\033[H");
    /* the editor may have changed the size: term_check_resize() in the main
     * loop reallocates if needed; repaint with the current grid either way */
    memset(front, 0xff, (size_t)W * H * sizeof(Cell));
    last_x = last_y = -1;
}

int term_check_resize(void) {
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) != 0) return 0;
    int nw = ws.ws_col > 0 ? ws.ws_col : W;
    int nh = ws.ws_row > 0 ? ws.ws_row : H;
    if (nw == W && nh == H) return 0;
    W = nw; H = nh;
    free(front); free(back);
    front = xcalloc((size_t)W * H, sizeof(Cell));
    back  = xcalloc((size_t)W * H, sizeof(Cell));
    memset(front, 0xff, (size_t)W * H * sizeof(Cell));
    term_write_str("\033[2J\033[H");
    last_x = last_y = -1;
    return 1;
}

/* OSC52: hand text to the terminal's clipboard. Supported by most modern
 * terminals (and tmux with set-clipboard); a no-op otherwise. */
/* OSC52 needs a terminal that understands it; FDX_OSC52=0/1 overrides the
 * TERM-based guess (tmux forwards it when set-clipboard is on). */
int term_osc52_enabled(void) {
    const char *e = getenv("FDX_OSC52");
    if (e && *e) {
        if (!strcmp(e, "0") || !strcasecmp(e, "false") || !strcasecmp(e, "off") ||
            !strcasecmp(e, "no")) return 0;
        if (!strcmp(e, "1") || !strcasecmp(e, "true") || !strcasecmp(e, "on") ||
            !strcasecmp(e, "yes")) return 1;
    }
    const char *t = getenv("TERM");
    if (!t || !*t || !strcasecmp(t, "dumb")) return 0;
    return 1;
}

void term_pass(const char *seq) { term_write_str(seq); }

void term_copy(const char *text) {
    if (!text) return;
    static const char b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t len = strlen(text);
    char *out = malloc(4 * ((len + 2) / 3) + 8);
    if (!out) return;
    size_t o = 0;
    memcpy(out, "\033]52;c;", 7);
    o = 7;
    for (size_t i = 0; i < len; i += 3) {
        unsigned v = (unsigned char)text[i] << 16;
        if (i + 1 < len) v |= (unsigned char)text[i + 1] << 8;
        if (i + 2 < len) v |= (unsigned char)text[i + 2];
        out[o++] = b64[(v >> 18) & 63];
        out[o++] = b64[(v >> 12) & 63];
        out[o++] = i + 1 < len ? b64[(v >> 6) & 63] : (char)'=';
        out[o++] = i + 2 < len ? b64[v & 63] : (char)'=';
    }
    out[o++] = '\a';
    ssize_t written = write(STDOUT_FILENO, out, o);
    (void)written;
    free(out);
}

void term_clear_screen(void) {
    memset(front, 0xff, (size_t)W * H * sizeof(Cell));
    term_write_str("\033[2J");
    last_x = last_y = -1;
}

/* ---- rendering ---- */
static void add_color(uint32_t c, int ground) {
    unsigned v = c & 0xffffff;
    if ((c & ~0xffffffu) == TERM_COLOR_RGB)
        sb_addf(&OUT, ";%d8;2;%u;%u;%u", ground ? 4 : 3, v >> 16, v >> 8 & 255, v & 255);
    else if ((c & ~0xffffffu) == TERM_COLOR_256) sb_addf(&OUT, ";%d8;5;%u", ground ? 4 : 3, v);
    else sb_addf(&OUT, ";%u", (v & 7) + (v > 7 ? 90 : 30) + (ground ? 10 : 0));
}

static void set_style(int fg, int attr, uint32_t xfg, uint32_t xbg) {
    if (fg == g_fg && attr == g_attr && xfg == g_xfg && xbg == g_xbg) return;
    g_fg = fg; g_attr = attr; g_xfg = xfg; g_xbg = xbg;
    if (!have_color) {
        sb_add(&OUT, "\033[0m");
        if (attr & AT_BOLD) sb_add(&OUT, "\033[1m");
        if (attr & AT_DIM) sb_add(&OUT, "\033[2m");
        if (attr & AT_ITALIC) sb_add(&OUT, "\033[3m");
        if (attr & AT_UNDERLINE) sb_add(&OUT, "\033[4m");
        if (attr & AT_REV) sb_add(&OUT, "\033[7m");
        if (attr & AT_STRIKE) sb_add(&OUT, "\033[9m");
        return;
    }
    sb_add(&OUT, "\033[0");
    if (attr & AT_BOLD) sb_add(&OUT, ";1");
    /* grey is dim already: both together can hardly be read */
    if ((attr & AT_DIM) && (fg != FG_GRAY || xfg)) sb_add(&OUT, ";2");
    if (attr & AT_ITALIC) sb_add(&OUT, ";3");
    if (attr & AT_UNDERLINE) sb_add(&OUT, ";4");
    if (attr & AT_REV) sb_add(&OUT, ";7");
    if (attr & AT_STRIKE) sb_add(&OUT, ";9");
    if (xbg) add_color(xbg, 1);
    if (xfg) add_color(xfg, 0);
    else switch (fg) {
        case FG_GRAY:   sb_add(&OUT, ";90"); break;
        case FG_CYAN:   sb_add(&OUT, ";36"); break;
        case FG_GREEN:  sb_add(&OUT, ";32"); break;
        case FG_RED:    sb_add(&OUT, ";31"); break;
        case FG_YELLOW: sb_add(&OUT, ";33"); break;
        case FG_BLUE:   sb_add(&OUT, ";34"); break;
        case FG_MAGENTA:sb_add(&OUT, ";35"); break;
        case FG_PERIWINKLE: sb_add(&OUT, ";38;5;147"); break;
        case FG_INDIGO: sb_add(&OUT, ";38;5;63"); break;
        case FG_ORANGE: sb_add(&OUT, ";38;5;173"); break;
        case FG_PINK:   sb_add(&OUT, ";38;5;205"); break;
        case FG_VIOLET: sb_add(&OUT, ";38;5;141"); break;
        case FG_TEAL:   sb_add(&OUT, ";38;5;73"); break;
        default:        sb_add(&OUT, ";39"); break;
    }
    sb_addch(&OUT, 'm');
}

static void emit_goto(int x, int y) {
    char buf[32];
    snprintf(buf, sizeof buf, "\033[%d;%dH", y + 1, x + 1);
    sb_add(&OUT, buf);
}

static void emit_cp(uint32_t cp) {
    char tmp[8]; int tl = 0;
    if (cp < 0x80) tmp[tl++] = (char)cp;
    else if (cp < 0x800) { tmp[tl++] = (char)(0xC0 | (cp >> 6)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { tmp[tl++] = (char)(0xE0 | (cp >> 12)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
    else { tmp[tl++] = (char)(0xF0 | (cp >> 18)); tmp[tl++] = (char)(0x80 | ((cp >> 12) & 0x3F)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
    sb_addn(&OUT, tmp, (size_t)tl);
}

static void put_cell_link(int x, int y, uint32_t cp, int fg, int attr, int link) {
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    int w = utf8_cp_width(cp);
    Cell *c = &back[y * W + x];
    c->xfg = c->xbg = 0;
    if (w == 2 && x + 1 < W) {
        c->cp = cp; c->fg = (uint8_t)fg; c->attr = (uint8_t)attr; c->flags = 1; c->link = (uint16_t)link;
        Cell *c2 = &back[y * W + x + 1];
        c2->xfg = c2->xbg = 0;
        c2->cp = 0; c2->fg = (uint8_t)fg; c2->attr = (uint8_t)attr; c2->flags = 2; c2->link = (uint16_t)link;
    } else {
        if (w == 0) cp = ' '; /* control chars render as space */
        c->cp = cp; c->fg = (uint8_t)fg; c->attr = (uint8_t)attr; c->flags = 0; c->link = (uint16_t)link;
    }
}

void put_cell(int x, int y, uint32_t cp, int fg, int attr) {
    put_cell_link(x, y, cp, fg, attr, 0);
}

void put_colored(int x, int y, uint32_t cp, int fg, uint32_t xfg, uint32_t xbg, int attr, const char *url) {
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    /* links are kept for good: half of the places stay for the conversation */
    int link = 0;
    for (int i = 1; url && i <= g_link_n && !link; i++) if (!strcmp(g_link_url[i], url)) link = i;
    if (url && !link && g_link_n < TERM_LINK_MAX / 2) link = term_link_id(url);
    put_cell_link(x, y, cp, fg, attr, link);
    Cell *c = &back[y * W + x];
    c->xfg = xfg; c->xbg = xbg;
    if (c->flags & 1) { c[1].xfg = xfg; c[1].xbg = xbg; }
}

void put_text_link(int x, int y, const char *s, int fg, int attr, int max_w,
                   const char *url) {
    if (!s || y < 0 || y >= H) return;
    int link = term_link_id(url);
    int xlim = max_w > 0 ? x + max_w : W;
    if (xlim > W) xlim = W;
    size_t i = 0, len = strlen(s);
    while (i < len && x < xlim) {
        int cw; uint32_t cp = utf8_next(s, len, &i, &cw);
        if (cw == 2 && x + 1 >= xlim) break;
        put_cell_link(x, y, cp, fg, attr, link);
        x += cw ? cw : 1;
    }
}

void put_text(int x, int y, const char *s, int fg, int attr, int max_w) {
    put_text_link(x, y, s, fg, attr, max_w, NULL);
}

void term_flip(void) {
    sb_clear(&OUT);
    g_fg = -1; g_attr = -1;
    int out_link = 0;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; ) {
            Cell *b = &back[y * W + x];
            if (b->flags & 2) { front[y * W + x] = *b; x++; continue; }
            Cell *f = &front[y * W + x];
            if (b->cp == f->cp && b->fg == f->fg && b->attr == f->attr &&
                b->flags == f->flags && b->link == f->link &&
                b->xfg == f->xfg && b->xbg == f->xbg) { x++; continue; }
            if (last_x + 1 != x || last_y != y) emit_goto(x, y);
            set_style(b->fg, b->attr, b->xfg, b->xbg);
            if (b->link != out_link) {
                if (out_link) sb_add(&OUT, "\033]8;;\033\\");
                if (b->link) sb_addf(&OUT, "\033]8;;%s\033\\", g_link_url[b->link]);
                out_link = b->link;
            }
            emit_cp(b->cp ? b->cp : ' '); /* blank cells emit a real space */
            *f = *b;
            last_x = x; last_y = y;
            if (b->flags & 1 && x + 1 < W) {
                front[y * W + x + 1] = back[y * W + x + 1];
                x += 2;
            } else {
                x++;
            }
        }
    }
    if (out_link) sb_add(&OUT, "\033]8;;\033\\");
    if (OUT.len) {
        set_style(-2, 0, 0, 0);
        term_write(OUT.s, OUT.len);
    }
}

/* ---- key parsing ---- */
static void pend_take(size_t n) {
    if (n > PEND.len) n = PEND.len;
    memmove(PEND.s, PEND.s + n, PEND.len - n);
    PEND.len -= n;
    PEND.s[PEND.len] = 0;
}

const char *term_paste(size_t *len) {
    if (len) *len = PASTE.len;
    return PASTE.s;
}

/* how long the rest of a started key sequence may take to come */
#ifndef KEY_GRACE_MS
#define KEY_GRACE_MS 50
#endif

/* How many bytes at the end of the input can be the start of the paste end
 * marker: the marker can be split between two reads. */
static size_t paste_end_part(const char *s, size_t n) {
    static const char mark[] = "\033[201~";
    for (size_t k = n < 5 ? n : 5; k; k--)
        if (!memcmp(s + n - k, mark, k)) return k;
    return 0;
}

static unsigned key_mods(int m) {
    unsigned b = m > 1 ? (unsigned)(m - 1) : 0;
    return (b & 15) | (b & 32 ? KEY_ALT : 0);       /* not Caps Lock and Num Lock */
}

/* A key told by its number: `base` is its place on a US keyboard, or 0. */
static int numbered_key(Key *k, int key, int shifted, int base, int m) {
    static const int PAD[] = {                      /* 57399: the keypad */
        '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '.', '/', '*', '-', '+' };
    static const int PAD_KEYS[] = { K_LEFT, K_RIGHT, K_UP, K_DOWN, K_PGUP, K_PGDN, K_HOME, K_END, K_NONE, K_DEL };
    unsigned mods = key_mods(m);
    k->cp = 0;
    k->mods = 0;
    if (key >= 57399 && key < 57414) key = PAD[key - 57399];
    else if (key == 57414) key = 13;
    else if (key == 57415) key = '=';
    else if (key >= 57417 && key < 57427) { k->code = PAD_KEYS[key - 57417]; k->mods = mods; return k->code != K_NONE; }
    if (mods & KEY_CTRL && key > 127 && base > 0) key = base;       /* a Cyrillic layout */
    if (mods == KEY_CTRL) {                         /* these three are other keys for a terminal */
        if (key == 'i') { key = 9; mods = 0; }
        else if (key == 'm') { key = 13; mods = 0; }
        else if (key == '[') key = 27;
        else if (key == 'h') { key = 127; mods = 0; }
    }
    if (key == 27) { k->code = K_ESC; return 1; }
    if (key == 127 || key == 8) { k->code = K_BSP; k->mods = mods; return 1; }
    if (key == 13 && !mods) { k->code = K_ENTER; return 1; }
    if (key == 13 && !(mods & ~(unsigned)(KEY_SHIFT | KEY_ALT))) { k->code = K_ALTENTER; k->mods = mods; return 1; }
    if (key == 9 && !(mods & ~(unsigned)KEY_SHIFT)) { k->code = mods ? K_BTAB : K_TAB; return 1; }
    if ((key < 32 && key != 9 && key != 13) || (key >= 57344 && key < 63744) || key > 0x10ffff) return 0;
    if (key >= 'A' && key <= 'Z') { key += 32; if (mods) mods |= KEY_SHIFT; else shifted = key - 32; }
    int upper = key >= 'a' && key <= 'z' && mods & KEY_SHIFT ? key - 32 : shifted > 0 ? shifted : key;
    if (!(mods & ~(unsigned)KEY_SHIFT) && key >= 32) { k->code = K_CHAR; k->cp = (uint32_t)upper; return 1; }
    if (!(mods & ~(unsigned)(KEY_SHIFT | KEY_ALT)) && key >= 32) { k->code = K_ALT; k->cp = (uint32_t)upper; return 1; }
    if (mods == KEY_CTRL && key == 'j') { k->code = K_CTRLJ; return 1; }
    if (mods == KEY_CTRL && key >= 'a' && key <= 'z') { k->code = CTRL_KEY(key); return 1; }
    if (mods == KEY_CTRL && (key == '\\' || key == ']' || key == '^')) { k->code = K_CTRL + key - '@'; return 1; }
    if (mods == KEY_CTRL && key == ' ') { k->code = K_CTRL; return 1; }
    if (!(mods & ~(unsigned)(KEY_CTRL | KEY_SHIFT)) && (key == '-' || key == '_' || key == '/')) { k->code = K_CTRL + 31; return 1; }
    k->code = K_MODKEY;
    k->cp = (uint32_t)key;
    k->mods = mods;
    return 1;
}

static int focus = -1;
int term_focus(void) { return focus; }

int term_plain_key(Key *k) {
    if (k->code != K_MODKEY) return 1;
    if (k->cp == 13) k->code = K_ENTER;
    else if (k->mods & KEY_CTRL && k->cp >= 'a' && k->cp <= 'z' && !(k->mods & KEY_SUPER)) k->code = CTRL_KEY((int)k->cp);
    else return 0;
    k->cp = k->mods = 0;
    return 1;
}

/* returns 1 when a full key was parsed into k */
static int parse_one(Key *k, int allow_lone_esc) {
    size_t n = PEND.len;
    if (n == 0) return 0;
    unsigned char c = (unsigned char)PEND.s[0];

    /* bracketed paste */
    if (!pasting && n >= 6 && memcmp(PEND.s, "\033[200~", 6) == 0) {
        pasting = 1;
        sb_clear(&PASTE);
        pend_take(6);
        n -= 6;
    }
    if (pasting) {
        char *end = n >= 6 ? memmem(PEND.s, n, "\033[201~", 6) : NULL;
        size_t take = end ? (size_t)(end - PEND.s) : n - paste_end_part(PEND.s, n);
        for (size_t i = 0; i < take; i++) {
            char ch = PEND.s[i];
            if (ch == '\r') ch = '\n';
            if (ch) sb_addch(&PASTE, ch);     /* a NUL would hide the rest */
        }
        pend_take(end ? take + 6 : take);
        if (end) { pasting = 0; k->code = K_PASTE; k->cp = 0; return 1; }
        return 0;
    }

    if (c == 0x1b) {
        if (n == 1) {
            if (allow_lone_esc) { pend_take(1); k->code = K_ESC; k->cp = 0; return 1; }
            return 0;
        }
        char c1 = PEND.s[1];
        if (c1 == '\r') { pend_take(2); k->code = K_ALTENTER; k->cp = 0; return 1; }
        if (c1 == 0x1b) { pend_take(1); k->code = K_ESC; k->cp = 0; return 1; }
        if (c1 == ']' && ground_wanted) {
            long len = ground_answer(PEND.s, n);
            if (len > 0) { pend_take((size_t)len); return 0; }
            if (!len && !allow_lone_esc) return 0;
        }
        /* light or dark has changed: ESC [ ? 997 ; 1 (dark) or 2 (light) n */
        if (c1 == '[' && n > 2 && PEND.s[2] == '?') {
            size_t j = 3;
            while (j < n && (unsigned char)PEND.s[j] < 0x40) j++;
            if (j >= n) { if (allow_lone_esc || n > 32) pend_take(n); return 0; }
            int what = 0, value = 0;
            if (PEND.s[j] == 'n' && sscanf(PEND.s + 3, "%d;%d", &what, &value) == 2 && what == 997) ground = value == 2;
            pend_take(j + 1);
            return 0;
        }
        if (c1 == '[' || c1 == 'O') {
            size_t j = 2;
            while (j < n) {
                char d = PEND.s[j];
                if ((d >= 'A' && d <= 'Z') || d == '~' || d == 'H' || d == 'F' || d == 'u') break;
                if (d == 'm' && PEND.s[2] == '<') break;      /* mouse button released */
                j++;
            }
            if (j >= n) {
                if (n > 32) { pend_take(n); k->code = K_ESC; k->cp = 0; return 1; }
                if (allow_lone_esc) pend_take(n);   /* the rest never came: Alt+[ */
                return 0; /* incomplete sequence, wait */
            }
            char fin = PEND.s[j];
            if (c1 == '[' && j == 2 && (fin == 'I' || fin == 'O')) {
                focus = fin == 'I';
                if (focus && ground_wanted) term_write_str(ASK_GROUND);      /* not every terminal tells a change */
                pend_take(3);
                return 0;
            }

            /* SGR mouse report: ESC [ < button ; x ; y M/m. Wheel up/down
             * (64/65) is what a touchpad/touchscreen scroll becomes. */
            if ((fin == 'M' || fin == 'm') && n > 3 && PEND.s[2] == '<') {
                int btn = -1, mx = 0, my = 0;
                if (sscanf(PEND.s + 3, "%d;%d;%d", &btn, &mx, &my) == 3) {
                    pend_take(j + 1);
                    if (btn == 64) { k->code = K_WHEELUP; k->cp = 0; return 1; }
                    if (btn == 65) { k->code = K_WHEELDOWN; k->cp = 0; return 1; }
                    if (btn == 35) {   /* pointer motion with no button held */
                        k->code = K_MOUSEMOVE;
                        k->cp = ((uint32_t)(my > 0 ? my - 1 : 0) << 16) |
                                (uint32_t)(mx > 0 ? mx - 1 : 0);
                        return 1;
                    }
                    if ((btn == 0 || btn == 8 || btn == 32) && fin == 'M') {
                        /* left press (alt = 8) or a drag with the button held */
                        k->code = btn == 32 ? K_MOUSEDRAG : btn == 8 ? K_MOUSE_ALT : K_MOUSE;
                        k->cp = ((uint32_t)(my > 0 ? my - 1 : 0) << 16) |
                                (uint32_t)(mx > 0 ? mx - 1 : 0);
                        return 1;
                    }
                    if (btn == 0 && fin == 'm') {   /* left release */
                        k->code = K_MOUSEREL;
                        k->cp = ((uint32_t)(my > 0 ? my - 1 : 0) << 16) |
                                (uint32_t)(mx > 0 ? mx - 1 : 0);
                        return 1;
                    }
                    return 0;
                }
            }
            int code = K_NONE;
            /* xterm-style modifier parameter: ESC [ 1 ; 3 A is Alt+Up. */
            int modifier = 0;
            if (j > 2) {
                int first = 0, mod = 0;
                if (sscanf(PEND.s + 2, "%d;%d", &first, &mod) == 2) modifier = (int)key_mods(mod) + 1;
            }
            if (fin == 'A') code = modifier == 3 ? K_ALTUP : modifier == 2 ? K_SHIFTUP : K_UP;
            else if (fin == 'B') code = modifier == 3 ? K_ALTDOWN : modifier == 2 ? K_SHIFTDOWN : K_DOWN;
            else if (fin == 'Z') code = K_BTAB;      /* Shift+Tab */
            else if (fin == 'C') code = K_RIGHT;
            else if (fin == 'D') code = K_LEFT;
            else if (fin == 'H') code = K_HOME;
            else if (fin == 'F') code = K_END;
            else if (fin == '~') {
                int num = atoi(PEND.s + 2);   /* leading number, modifiers ignored */
                if (num == 1 || num == 7) code = K_HOME;
                else if (num == 3) code = K_DEL;
                else if (num == 4 || num == 8) code = K_END;
                else if (num == 5) code = K_PGUP;
                else if (num == 6) code = K_PGDN;
                else if (num == 27) {
                    /* xterm modifyOtherKeys: CSI 27;2;13 ~ is Shift+Enter */
                    int n0 = 0, mod = 0, key = 0;
                    int ok = sscanf(PEND.s + 2, "%d;%d;%d", &n0, &mod, &key) == 3;
                    pend_take(j + 1);
                    return ok && numbered_key(k, key, 0, 0, mod);
                }
            } else if (fin == 'u') {
                /* kitty keyboard protocol: CSI 13;2 u is Shift+Enter; key can be
                 * key:shifted:base */
                int key = 0, shifted = 0, base = 0, mod = 1;
                sscanf(PEND.s + 2, "%d", &key);
                for (size_t c0 = 2, part = 0; c0 < j && PEND.s[c0] != ';'; c0++)
                    if (PEND.s[c0] == ':' && PEND.s[c0 + 1] >= '0' && PEND.s[c0 + 1] <= '9')
                        *(part++ ? &base : &shifted) = atoi(PEND.s + c0 + 1);
                    else if (PEND.s[c0] == ':') part++;
                const char *semi = memchr(PEND.s + 2, ';', j - 2);
                if (semi) mod = atoi(semi + 1);
                pend_take(j + 1);
                return key > 0 && numbered_key(k, key, shifted, base, mod);
            }
            pend_take(j + 1);
            if (code == K_NONE) return 0;
            k->code = code; k->cp = 0;
            k->mods = (unsigned)(modifier > 1 ? modifier - 1 : 0);
            return 1;
        }
        /* ESC + letter: Alt/Option chord (Alt+B/F/D word ops) */
        if (n >= 2 && ((PEND.s[1] >= 'a' && PEND.s[1] <= 'z') ||
                       (PEND.s[1] >= 'A' && PEND.s[1] <= 'Z'))) {
            k->code = K_ALT; k->cp = (uint32_t)PEND.s[1];
            pend_take(2);
            return 1;
        }
        /* ESC + other: treat as plain ESC, leave rest for next parse */
        pend_take(1);
        k->code = K_ESC; k->cp = 0;
        return 1;
    }

    if (c == '\r') { pend_take(1); k->code = K_ENTER; k->cp = 0; return 1; }
    if (c == '\n') { pend_take(1); k->code = K_CTRLJ; k->cp = 0; return 1; }
    if (c == '\t') { pend_take(1); k->code = K_TAB; k->cp = 0; return 1; }
    if (c == 0x7f || c == 8) { pend_take(1); k->code = K_BSP; k->cp = 0; return 1; }
    if (c < 0x20) { pend_take(1); k->code = K_CTRL + (int)c; k->cp = c; return 1; }

    /* utf-8 character (handle sequences split across reads) */
    int exp = 1;
    if ((c & 0xE0) == 0xC0) exp = 2;
    else if ((c & 0xF0) == 0xE0) exp = 3;
    else if ((c & 0xF8) == 0xF0) exp = 4;
    if (c >= 0x80 && (int)n < exp && !allow_lone_esc) return 0; /* wait for the rest */
    size_t i = 0; int w;
    uint32_t cp = utf8_next(PEND.s, n, &i, &w);
    if (i == 0) i = 1;
    pend_take(i);
    k->code = K_CHAR; k->cp = cp;
    return 1;
}

void term_discard_input(void) {
    tcflush(0, TCIFLUSH);
    sb_clear(&PEND);
    if (ground_wanted && ground < 0) term_write_str(ASK_GROUND);     /* the answer may have been among it */
}

int term_read_key(Key *k, int timeout_ms) {
    k->code = K_NONE; k->cp = 0; k->mods = 0;
    int allow_lone = 0, waited = 0;
    for (;;) {
        size_t had = PEND.len;
        if (parse_one(k, allow_lone)) return 1;
        if (PEND.len && PEND.len < had) {     /* no key, but more input behind it */
            allow_lone = waited = 0;
            continue;
        }
        if (eof_flag) return 0;
        struct pollfd p = { .fd = 0, .events = POLLIN, .revents = 0 };
        int r = poll(&p, 1, timeout_ms);
        if (r < 0) { if (errno == EINTR) continue; return 0; }
        if (r == 0) {
            if (PEND.len == 0 || pasting || allow_lone) return 0;
            if (!waited && !(PEND.len == 1 && PEND.s[0] == 0x1b)) {
                /* half a sequence: the other half can come with a second read */
                waited = 1;
                timeout_ms = KEY_GRACE_MS;
                continue;
            }
            allow_lone = 1;
            continue;
        }
        char buf[512];
        ssize_t rn = read(0, buf, sizeof buf);
        if (rn == 0) { eof_flag = 1; return 0; }
        if (rn < 0) { if (errno == EINTR) continue; eof_flag = 1; return 0; }
        sb_addn(&PEND, buf, (size_t)rn);
        allow_lone = waited = 0;
        timeout_ms = 0; /* drain what is already buffered without blocking */
    }
}
