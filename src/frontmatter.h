/* fdx - frontmatter.h: the YAML front matter of SKILL.md and agent files.
 *
 * A deliberately small YAML subset: top-level scalars (plain, quoted, folded
 * `>` or literal `|` blocks) and lists. The lines of nested maps such as
 * `metadata:` are skipped, so real files load without a YAML library; those of
 * a FM_RAW field are kept as they are, for yaml.h. */
#ifndef FDX_FRONTMATTER_H
#define FDX_FRONTMATTER_H

#include "util.h"

#define FM_MAX 32                    /* field numbers are below this */

/* One key a file may have. list: one entry on each line may follow, and the
 * lines are kept apart for fm_list_parse(); FM_RAW: nothing is taken away. */
#define FM_RAW 2
typedef struct { const char *key; int field, list; } FmField;

typedef struct {
    Sb v[FM_MAX];
    int have[FM_MAX];
    Sb unknown;                      /* keys that are no field, "a, b" */
    /* while it is read */
    const FmField *fields;
    size_t nfields;
    int field, list, mode;           /* mode: 0 none, 1 plain, 2 folded (>), 3 literal (|), 4 raw */
} Fm;

typedef struct { char **v; size_t n; } FmList;

/* Read the front matter of a file and find its body, without the empty lines
 * around it. 1: there is one, 0: the file has none, -1: it is not closed.
 * fm_free() afterwards in every case. */
int fm_open(Fm *fm, const char *data, size_t len, const FmField *fields, size_t nfields,
            const char **body, size_t *blen);
void fm_free(Fm *fm);
/* the text of a field, NULL when it is absent or empty */
const char *fm_get(const Fm *fm, int field);
/* one value on one line (malloc'd), or NULL */
char *fm_word(const Fm *fm, int field);
int fm_bool(const char *s, int def);
/* every run of white space as one space, trimmed (malloc'd) */
char *fm_one_line(const char *s);

/* "Read, Bash(git add *)", "[Read, ...]" or lines with "- Read". A separator
 * inside ( ) or { } is part of the entry; `blanks`: a space separates too. */
void fm_list_parse(FmList *l, const char *raw, int blanks);
void fm_list_free(FmList *l);

#endif
