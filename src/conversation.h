/* fdx - conversation.h: conversation model (messages, tool activity, pasted
 * attachments) with per-message render caches. */
#ifndef FDX_CONVERSATION_H
#define FDX_CONVERSATION_H

#include "util.h"
#include "text.h"

typedef enum { MSG_USER, MSG_AGENT, MSG_ACTIVITY, MSG_PASTED, MSG_ERROR, MSG_SYSTEM,
               MSG_THINKING   /* text "" = the provider kept it to itself */ } MsgType;
typedef enum { ACT_PENDING, ACT_RUNNING, ACT_DONE, ACT_FAIL } ActStatus;
/* How to present an activity's detail lines. Diff lines are colored by their
 * +/-/@@ prefix; everything else is plain text. */
typedef enum { ACT_DETAIL_TEXT, ACT_DETAIL_DIFF, ACT_DETAIL_PLAN,
               ACT_DETAIL_GRID /* a notice: the glyphs of /context have colours */ } ActDetailKind;

typedef struct {
    char *summary;
    char *detail;
    ActDetailKind detail_kind;
    char *expanded;            /* full args/result, transcript view only */
    ActStatus status;
    int elapsed;
} Activity;

typedef struct {
    char *id;
    char *content;
    size_t lines;
    int expanded;
    int image;        /* content is empty; path is the source file */
    char *path;
    size_t bytes;
} Attachment;

struct Conv;
typedef struct Msg {
    MsgType type;
    int id;
    char *text;
    char *shown;                  /* what the screen shows of it (MessageDisplay hooks), NULL = text */
    Activity act;                 /* MSG_ACTIVITY */
    Attachment **atts; size_t natt; /* borrowed pointers, MSG_USER ... */
    int own_atts;                   /* ... unless the storage made them for this message */
    time_t ts;
    /* render cache (owned by UI thread only) */
    SegLines cache;
    int cache_w;
    int act_expand;               /* cache built with expand_all */
    int force_expand;             /* per-message expand override (mouse) */
    unsigned cache_look;          /* and with these colours and settings of the screen */
    int cache_cont;               /* cache built as a continued reply block */
    int cache_sep;                /* cache built with a leading blank line */
    int dirty;
    int mirrored;                 /* terminal: the session has it (or ends it);
                                     unset on a notice of the terminal itself */
    struct Conv *conv;            /* where it was added */
    int unsent;                   /* session: an activity that changed since its last event */
    unsigned long sent;           /* and a hash of what that said, 0 = none yet */
    int restarts;                 /* times its text began anew */
    int ends;                     /* terminal: a tool without a row was called after it, the next text is a new answer */
    int open;                     /* terminal: its text is still arriving, see msg_set_open */
    int from_id;                  /* terminal: its id in the session, 0 = not known */
} Msg;

typedef struct Conv {
    int unsent_from;            /* no activity with a lower id is `unsent`, 0 = none is */
    Msg **msgs; size_t n, cap;  /* pointer-stable: messages live on the heap */
    int next_msg_id;
    int scroll_off; /* lines above viewport bottom; 0 = follow bottom */
    /* synthetic grouped-tool rows (owned; rebuilt with the flattened view) */
    SegLines synth;
    /* flattened viewport index (owned by Conv; conv_build_lines returns it
       borrowed). Cache invariants:
       - flat[] points into msgs[]->cache.lines and synth.lines, so it stays
         valid only until the next rebuild.
       - It is reused while flat_gen == gen, flat_w == width and
         flat_expand == expand_all.
       - gen is bumped whenever a message cache is rebuilt (dirty message,
         width change or expand_all change) or the message list mutates
         (add, clear, compact). Per-message caches rebuild independently, so
         one changed message does not re-render the rest.
       - synth is rebuilt together with flat, never on its own. */
    SegLine **flat;
    /* Parallel maps for the flattened view (owned, rebuilt with flat):
     * the message each line came from (-1 synthetic) and the first link on
     * the line (borrowed from the segment, NULL when none). */
    int *flat_msg;
    const char **flat_link;
    size_t flat_n;
    int flat_w;
    int flat_expand;
    unsigned flat_gen;
    unsigned gen;
    unsigned flat_builds;   /* flattened-view rebuilds so far (tests/diagnostics) */
} Conv;

void conv_init(Conv *c);
void conv_free(Conv *c);

Attachment *att_new(const char *id, const char *content);
Attachment *att_new_image(const char *id, const char *path, size_t bytes);
void att_free(Attachment *a);
/* Reference chip as the input and transcript render it (Claude Code
 * 2.1.336): `[Pasted text #N]` for a one-line paste, and
 * `[Pasted text #N +K lines]` with K = lines beyond the first otherwise. */
void att_ref(char *buf, size_t n, const Attachment *a);
size_t count_lines(const char *s);

Msg *conv_add_user(Conv *c, const char *text, Attachment **atts, size_t natt);
/* How a message from another session is shown and stored: the sender on a line
 * of its own, then the text (malloc'd). Without a sender: just the text. */
char *conv_sender_text(const char *from, const char *text);
Msg *conv_add_agent(Conv *c);
Msg *conv_add_activity(Conv *c, const char *summary, const char *detail, ActStatus st);
Msg *conv_add_error(Conv *c, const char *text);
Msg *conv_add_thinking(Conv *c, const char *text);
/* Behind a message that waits for the running step. */
/* A command that was typed: a system message that begins with this. What the
 * command said follows below its line, or is the next message. */
#define FDX_COMMAND_ROW "❯ /"

#define FDX_QUEUED_NOTE "Queued · ctrl+x ctrl+s to send now"
void conv_drop_system(Conv *c, const char *text);      /* take these notices away again */
void conv_before_queued(Conv *c);      /* the last message goes above those that wait */
size_t conv_queued(const Conv *c);      /* how many wait */
/* The nth of them, counted from the last one (0), waits no more: its notice
 * goes, and with `row` the message too. */
void conv_unqueue(Conv *c, size_t nth, int row);
void conv_remove(Conv *c, int id);
Msg *conv_add_system(Conv *c, const char *text);
void msg_append(Msg *m, const char *text, size_t n);
/* While the text of an answer arrives, half markup (an open backtick, the first
 * row of a table) is not shown as text. */
void msg_set_open(Msg *m, int open);
/* Its text is void and begins anew. */
void msg_restart(Msg *m);
void conv_set_activity(Msg *m, const char *summary, const char *detail, ActStatus st);
/* Classify the detail lines set by the last conv_set_activity call. */
void conv_set_activity_kind(Msg *m, ActDetailKind kind);
/* Full tool arguments/result shown only in the expanded transcript. */
void conv_set_activity_expanded(Msg *m, const char *text);
void conv_clear(Conv *c);
void conv_free_msgs(Conv *c);
void conv_compact(Conv *c, size_t keep);
/* drop every message from index `keep` on (rewind); no-op when keep >= n */
void conv_insert(Conv *c, size_t at, Msg *m);   /* takes m over */
void msg_free(Msg *m);
/* The long text behind a notice, shown in the transcript view only. */
void msg_set_detail(Msg *m, const char *detail);
void conv_truncate(Conv *c, size_t keep);
void conv_toggle_last_attachment(Conv *c);

/* Build (and cache) display lines for every message; returns total line count.
   *out receives a borrowed array of pointers into the per-message caches
   (and, when tool-run grouping applies, into c->synth) owned by the Conv:
   the caller must not free it, and it is invalidated by the next call that
   rebuilds the view or by conv_clear/conv_free. spin = current spinner glyph
   or NULL. When expand_all is set (transcript view) nothing is collapsed and
   timestamps are shown. */
/* maxProseWidth: paragraphs, headings, lists and quotes of an answer are no wider,
 * tables and code are. 0 = as wide as the screen. Call it, too, when the format
 * of times has changed: what is drawn already is drawn again. */
void conv_look(int prose_width);
/* expand_all: 1 for the transcript, with the time of each row; CONV_VERBOSE
 * for the same without it. */
#define CONV_VERBOSE 2
size_t conv_build_lines(Conv *c, int width, const char *spin, int expand_all,
                        SegLine ***out);
/* Line maps for the last conv_build_lines result: the message index that
 * produced a flattened line (-1 for synthetic lines) and the line's first
 * hyperlink (borrowed, NULL when none). Both return safe defaults when the
 * line is out of range or the view has not been built. */
int conv_line_msg(Conv *c, size_t line);
/* Copyable text of one message (expanded tool detail first, then detail,
 * summary or text) and a short kind for the feedback ("diff", "tool output",
 * "error", "code", "message"). The caller frees the text; NULL means there is
 * nothing to copy. */
char *conv_copy_block(const Msg *m, const char **kind);
/* One-screen recap of the conversation: message counts, the tools that ran
 * and the last few user prompts. Caller frees. */
char *conv_recap_text(const Conv *c);
/* The nth latest agent reply with text (1 = latest), or NULL. Borrowed. */
Msg *conv_nth_agent_reply(const Conv *c, int n);
/* The whole conversation as plain text, one line per rendered row with every
 * detail expanded (the transcript view), for export to scrollback or an
 * editor. The caller frees it; NULL when there is nothing to export. */
char *conv_export_text(Conv *c, int width);
/* Fills dst (already conv_init'ed) with the focus view of src: the last user
 * prompt, one line summarizing the tool runs after it, the final agent reply
 * and any errors. */
void conv_focus_view(const Conv *src, Conv *dst);
const char *conv_line_link(Conv *c, size_t line);

/* spinner glyph helper (declared here so app/render share one animation) */
const char *spin_frame(int idx, int animated);

/* A conversation as text to read (storage_read_text): one message is added,
 * and at the end what is longer than max bytes loses its beginning. */
void conv_text_add(Sb *out, int type, const char *content);
char *conv_text_end(Sb *b, size_t max);          /* takes b over; NULL when it is empty */

#endif
