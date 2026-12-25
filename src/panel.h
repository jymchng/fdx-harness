/* fdx - panel.h: /help, /permissions and /mcp are lists with tabs, a search
 * row and pages below them. This is what such a panel holds and how its keys
 * move in it; app.c fills it and acts, render.c draws it. */
#ifndef FDX_PANEL_H
#define FDX_PANEL_H
#include <stdint.h>
#include "input.h"

enum { PANEL_HELP = 1, PANEL_PERMISSIONS, PANEL_MCP, PANEL_BACKGROUND };
enum { TONE_PLAIN, TONE_GREY, TONE_GOOD, TONE_WARN, TONE_BAD };
/* PR_FIXED is a choice that no search hides; PR_HEAD and PR_LINE are only read */
enum { PR_CHOICE, PR_FIXED, PR_HEAD, PR_LINE };

typedef struct {
    char *text, *note;       /* the note stands behind it, in the colour of `tone` */
    int kind, tone, id;
    char key[48];            /* the owner's, where rows come and go */
} PanelRow;

typedef enum { PANEL_STAYS, PANEL_TAB, PANEL_ENTER, PANEL_BACK } PanelDid;

typedef struct {
    int kind, page;          /* page 0 is the first; the others belong to the owner */
    const char *title;
    const char *tabs[6];
    int ntabs, tab;
    char *about, *said;      /* below the title; what the last action did */
    int bad;                 /* `said` is an error */
    PanelRow *v;
    int was[8];              /* the choice on each page, for the way back */
    int n, cap, sel, off;    /* sel: -1 when there is nothing to choose, then `off` scrolls */
    int columns;             /* the notes stand in a column of their own */
    int search, typing;      /* a search row; a line to type into instead of a list */
    const char *hint;        /* in the empty line */
    Editor ed;               /* what is searched for, or typed */
    char list[8], arg[512], server[64];   /* the owner's: which list, rule or folder, server */
    int64_t at;              /* when it was filled */
} Panel;

void panel_init(Panel *p, int kind);
void panel_free(Panel *p);
/* Takes the rows out, before the owner puts in others; the choice stays. */
void panel_clear(Panel *p);
void panel_add(Panel *p, int kind, int id, const char *text, const char *note, int tone);
/* After the rows are in: the choice is on a row that can be chosen. */
void panel_settle(Panel *p);
/* Goes to a page, with an empty line. Further in, the choice is on its first
 * row; on the way back it is where it was. */
void panel_go(Panel *p, int page);
void panel_say(Panel *p, char *text, int bad);      /* takes the text */
/* Text of a server or a file, without what could move the cursor; lines stay. */
char *panel_visible(const char *text);
int panel_shown(const Panel *p, int row);
PanelDid panel_key(Panel *p, int code, uint32_t cp);
#endif
