/* fdx - media.h: what Read returns beside plain text: pictures, PDF files and
 * notebooks. The model gets them as content blocks in the format of the
 * Messages API; the provider turns them into its own dialect. */
#ifndef FDX_MEDIA_H
#define FDX_MEDIA_H

#include "tools.h"
#include "../ipc/json.h"

/* Between the engine, which reads, and the provider, which sends. */
typedef struct MediaSlot {
    int images, documents;  /* the provider says what its model may get */
    JVal *blocks;           /* content blocks that go with the last result, or NULL */
    int whole;              /* the last result is no list of lines to cut */
} MediaSlot;

/* The largest picture: 5 MB as base64, the smallest limit a provider of Claude
 * documents. */
#define MEDIA_IMAGE_MAX 3750000

/* The pictures of one message together, as base64: the session takes 8 MB. */
#define IMAGES_MESSAGE_MAX 7000000

/* Media type of the picture in this file, or NULL. `head` holds 16 bytes. */
const char *media_peek_image(const char *abs, char *head, size_t n);

/* Read a picture for the model. Returns base64 (malloc'd) and sets *type, or
 * NULL with a message that says what to do. */
char *media_load_image(const char *abs, const char **type, char *err, size_t errn);

/* The same for one that came as base64: what is returned has no line breaks. */
char *media_check_image(const char *base64, const char **type, char *err, size_t errn);

/* One content block with base64 data: "image" or "document". */
JVal *media_block(const char *kind, const char *type, const char *data);

/* A picture as a new private file in dir: its path (malloc'd), or NULL. */
char *media_save_picture(const char *dir, const char *base64);
/* A picture that a tool returned, `n` pictures after the first of its result:
 * it goes to the model, and its bytes into a file of `dir` (NULL: none).
 * (slot->images < 0: only that, the model is not there to see it).
 * Returns what stands for it in the text, or NULL when it is no PNG, JPEG, GIF
 * or WebP picture. */
char *media_tool_picture(MediaSlot *slot, const char *base64, int n, const char *dir);

/* Pictures and documents in a history of either dialect. media_strip() puts
 * `note` in their place: of all of them, or only of the newest or the oldest
 * message that has any. Returns how many. */
typedef enum { MEDIA_ALL, MEDIA_NEWEST, MEDIA_OLDEST } MediaWhich;
int media_strip(JVal *msgs, MediaWhich which, int documents_only, const char *note);

/* Did the provider refuse the request because of a picture or a document?
 * MEDIA_REFUSED: this one. MEDIA_NO_IMAGES, MEDIA_NO_DOCUMENTS: the model takes
 * none. */
typedef enum { MEDIA_FINE, MEDIA_REFUSED, MEDIA_NO_IMAGES, MEDIA_NO_DOCUMENTS } MediaAnswer;
MediaAnswer media_refusal(int status, const char *error);

/* The Read tool for every file. `in`: its arguments (offset, limit, pages), or
 * NULL. A text file comes back whole, as from tool_read_file(). */
ToolResult media_read(const char *root, const char *rel, const JVal *in,
                      MediaSlot *slot, volatile int *cancel);

#endif
