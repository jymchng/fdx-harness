/* fdx - term.h: self-contained terminal backend (termios raw mode + ANSI
 * double-buffered cell renderer + key/bracketed-paste parsing). */
#ifndef FDX_TERM_H
#define FDX_TERM_H

#include <stdint.h>
#include <stddef.h>

/* flags: 1=wide start, 2=wide cont; link = OSC 8 id; xfg and xbg: TERM_COLOR_*,
 * 0 = fg and no background */
typedef struct { uint32_t cp; uint8_t fg, attr, flags; uint16_t link; uint32_t xfg, xbg; } Cell;
/* a colour of the terminal's 16 or 256, or red, green and blue */
enum { TERM_COLOR_16 = 0x1000000, TERM_COLOR_256 = 0x2000000, TERM_COLOR_RGB = 0x3000000 };

int  term_init(void);          /* 0 ok, -1 if not a tty */
void term_restore(void);
/* Set the terminal window title (sanitized); term_restore clears it. */
void term_set_title(const char *title);
/* Restore the terminal if the process is killed externally (best effort). */
void term_install_signal_handlers(void);
/* hand the terminal to an external program (Ctrl+X Ctrl+E editor): leave the
 * alternate screen and restore the original mode; term_resume() re-enters raw
 * mode and forces a full repaint. Buffers are kept across the pair. */
void term_suspend(void);
void term_resume(void);
int  term_check_resize(void);  /* 1 if size changed */
int  term_w(void);
int  term_h(void);
int  term_has_color(void);
void term_set_color(int on);   /* runtime override (config theme) */
int  term_focus(void);         /* the window has the focus: 1, 0, or -1 when the terminal does not tell */
/* The ground of the terminal: 1 light, 0 dark, -1 not known. Asking waits so long
 * for the answer; one that comes later, and a change, are heard as well. */
int  term_ground(void);
void term_ask_ground(int wait_ms);
int  term_eof(void);           /* stdin hit EOF */

void put_cell(int x, int y, uint32_t cp, int fg, int attr);
void put_text(int x, int y, const char *s, int fg, int attr, int max_w);
/* Same, but every cell carries an OSC 8 hyperlink (NULL clears it). */
void put_text_link(int x, int y, const char *s, int fg, int attr, int max_w,
                   const char *url);
/* One character with colours of its own (TERM_COLOR_*, 0 = fg, no background). */
void put_colored(int x, int y, uint32_t cp, int fg, uint32_t xfg, uint32_t xbg, int attr, const char *url);
void term_flip(void);          /* emit diff of back buffer vs front buffer */
void term_clear_screen(void);  /* force full repaint next flip */
void term_pass(const char *seq);   /* a checked title/notification sequence */
void term_copy(const char *text);  /* OSC52 copy to the terminal clipboard */
int  term_osc52_enabled(void);     /* FDX_OSC52 / TERM capability */
Cell *term_back_buffer(void);  /* renderer clears this at frame start */
size_t term_pending(void);     /* debug: pending input bytes */

/* input */
typedef struct { int code; uint32_t cp; unsigned mods; } Key;
enum { KEY_SHIFT = 1, KEY_ALT = 2, KEY_CTRL = 4, KEY_SUPER = 8 };   /* mods; only what `code` does not say */
enum {
    K_NONE = 0, K_CHAR, K_ENTER, K_ALTENTER, K_CTRLJ, K_ESC, K_TAB, K_BTAB,
    K_UP, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_PGUP, K_PGDN,
    K_BSP, K_DEL, K_PASTE, K_WHEELUP, K_WHEELDOWN, K_MOUSE, K_MOUSEREL, K_MOUSEDRAG, K_MOUSE_ALT, K_MOUSEMOVE,
    K_SHIFTUP, K_SHIFTDOWN,
    K_ALTUP, K_ALTDOWN,        /* Alt/Option + arrow (group jumps) */
    K_ALT,                     /* Alt/Option + printable: cp holds the char */
    K_MODKEY,                  /* cp with mods, for what has no code of its own: Ctrl+Enter (cp 13) */
    K_CTRL = 100 /* K_CTRL + control byte, e.g. Ctrl+C arrives as byte 3 */
};
/* Ctrl+letter: the terminal sends byte (letter - 'a' + 1) */
#define CTRL_KEY(c) (K_CTRL + ((c) - 'a' + 1))
/* returns 1 when a key is available, 0 on timeout */
int  term_read_key(Key *k, int timeout_ms);
/* The key an older terminal sends for a K_MODKEY; 0: none. */
int  term_plain_key(Key *k);
/* Forget what was typed so far: for a question whose answer must not come from
 * keys that were typed before it could be read (workspace trust). */
void term_discard_input(void);
/* paste buffer of the last K_PASTE event (valid until the next key read) */
const char *term_paste(size_t *len);

#endif
