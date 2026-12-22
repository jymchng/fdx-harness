/* fdx - mention.h: the "@" picker's candidate list.
 *
 * One ranked list mixes the project files/directories from the file index
 * with picker-only rows: agents, skills and MCP resources ("topics"). The
 * ranking is the file-index rule (basename prefix, basename substring, path
 * substring, subsequence, then shorter text and byte order) so a directory
 * stays ahead of its children and a `(agent)` row matches "agent" the way
 * the reference does.
 */
#ifndef FDX_MENTION_H
#define FDX_MENTION_H

#include <stddef.h>
#include <stdint.h>
#include "fileindex.h"

typedef enum {
    MENT_FILE = 0,
    MENT_DIR,
    MENT_AGENT,
    MENT_TOPIC
} MentionKind;

/* A picker-only row. Owned strings. */
typedef struct {
    char *text;        /* display and completion text */
    char *desc;        /* description column (may be NULL) */
    MentionKind kind;
} MentionExtra;

typedef struct {
    const char *text;  /* borrowed: FileList snapshot or MentionExtra */
    const char *desc;  /* borrowed */
    MentionKind kind;
} MentionItem;

typedef struct {
    MentionItem *v;
    size_t n;
} MentionList;

/* Releases the list and leaves it empty; safe on a zeroed list. A caller
 * that builds into a stack value must zero it first: {0}. */
void mention_list_free(MentionList *m);

/* Builds the sorted candidate list. File paths are borrowed from `files`,
 * which must outlive the list; extras are borrowed too (the caller owns
 * them). Duplicate texts are collapsed, preferring the extra row. */
void mention_list_build(MentionList *m, const FileList *files,
                        const MentionExtra *extras, size_t nextra);

/* Fills out[] with the best `max` matches and returns how many were written;
 * *total is the full match count. An empty query lists paths first (agents
 * are not offered) and topics last, like the reference. */
size_t mention_search(const MentionList *m, const char *query,
                      uint32_t *out, size_t max, size_t *total);

const MentionItem *mention_item(const MentionList *m, uint32_t idx);

/* ---- extras ---- */
int mention_extra_push(MentionExtra **v, size_t *n, size_t *cap,
                       const char *text, const char *desc, MentionKind kind);
void mention_extra_free(MentionExtra *v, size_t n);

#endif
