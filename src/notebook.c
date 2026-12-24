/* fdx - notebook.c: .ipynb cell editing.
 *
 * Only the bytes of the cell concerned are rewritten: the rest of the file
 * (layout, numbers, outputs, metadata) stays exactly as Jupyter wrote it, so
 * an edit is a small diff and loses nothing the JSON model cannot hold. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "notebook.h"
#include "util.h"
#include "ipc/json.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { size_t at, end; } Span;

/* ---- scanner: only used on text j_parse() has accepted ---- */

static size_t skip_ws(const char *s, size_t i) {
    while (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r') i++;
    return i;
}

static size_t skip_string(const char *s, size_t i) {
    for (i++; s[i] && s[i] != '"'; i++)
        if (s[i] == '\\' && s[i + 1]) i++;
    return s[i] ? i + 1 : i;
}

/* the end of the value at i */
static size_t skip_value(const char *s, size_t i) {
    int depth = 0;
    do {
        if (s[i] == '"') { i = skip_string(s, i); continue; }
        if (s[i] == '{' || s[i] == '[') depth++;
        else if (s[i] == '}' || s[i] == ']') depth--;
        else if (!depth) {
            while (s[i] && !strchr(",]} \t\r\n", s[i])) i++;
            return i;
        }
        i++;
    } while (s[i] && depth > 0);
    return i;
}

/* the value of key in the object at obj; at == end when it is not there */
static Span find_member(const char *s, size_t obj, const char *key) {
    Span none = { 0, 0 };
    size_t kl = strlen(key), i = skip_ws(s, obj + 1);
    while (s[i] == '"') {
        size_t ke = skip_string(s, i);
        int hit = ke - i == kl + 2 && !strncmp(s + i + 1, key, kl);
        i = skip_ws(s, skip_ws(s, ke) + 1);          /* the colon */
        size_t end = skip_value(s, i);
        if (hit) return (Span){ i, end };
        i = skip_ws(s, end);
        if (s[i] != ',') break;
        i = skip_ws(s, i + 1);
    }
    return none;
}

/* ---- writer: Jupyter's layout, or none when the file has none ---- */

typedef struct { int on; char base[64], unit[32]; } Layout;

/* read the layout off the white space in front of the first cell, which is
 * two levels deep */
static Layout layout_of(const char *s, Span arr, size_t ncells) {
    Layout l = { 1, "  ", " " };
    size_t first = skip_ws(s, arr.at + 1);
    if (!ncells) { l.on = memchr(s, '\n', arr.at) != NULL; return l; }
    size_t nl = first;
    while (nl > arr.at + 1 && s[nl - 1] != '\n') nl--;
    if (nl == arr.at + 1) { l.on = 0; return l; }
    size_t n = first - nl;
    if (n >= sizeof l.base || n / 2 >= sizeof l.unit) return l;
    snprintf(l.base, sizeof l.base, "%.*s", (int)n, s + nl);
    snprintf(l.unit, sizeof l.unit, "%.*s", (int)(n / 2), s + nl);
    return l;
}

static void line_at(Sb *b, const Layout *l, int depth) {
    if (!l->on) return;
    sb_addch(b, '\n');
    sb_add(b, l->base);
    while (depth-- > 0) sb_add(b, l->unit);
}

static void add_string(Sb *b, const char *s) { j_escape_sb(b, s, strlen(s)); }

/* Jupyter keeps a source as one string per line */
static void add_source(Sb *b, const Layout *l, const char *src) {
    if (!*src) { sb_add(b, "[]"); return; }
    sb_addch(b, '[');
    for (const char *p = src; *p; ) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) + 1 : strlen(p);
        if (p != src) sb_addch(b, ',');
        line_at(b, l, 2);
        j_escape_sb(b, p, n);
        p += n;
    }
    line_at(b, l, 1);
    sb_addch(b, ']');
}

static void add_key(Sb *b, const Layout *l, const char *key, int first) {
    if (!first) sb_addch(b, ',');
    line_at(b, l, 1);
    add_string(b, key);
    sb_add(b, l->on ? ": " : ":");
}

/* keys in the order Jupyter sorts them */
static void add_cell(Sb *b, const Layout *l, const char *type, const char *id,
                     const char *src) {
    int code = !strcmp(type, "code");
    sb_addch(b, '{');
    add_key(b, l, "cell_type", 1); add_string(b, type);
    if (code) { add_key(b, l, "execution_count", 0); sb_add(b, "null"); }
    if (id[0]) { add_key(b, l, "id", 0); add_string(b, id); }
    add_key(b, l, "metadata", 0); sb_add(b, "{}");
    if (code) { add_key(b, l, "outputs", 0); sb_add(b, "[]"); }
    add_key(b, l, "source", 0); add_source(b, l, src);
    line_at(b, l, 0);
    sb_addch(b, '}');
}

/* ---- cells ---- */

static long cell_by_id(const JVal *cells, const char *id) {
    for (size_t i = 0; i < j_arr_len(cells); i++)
        if (!strcmp(j_as_str(j_obj_get(j_arr_get(cells, i), "id"), ""), id)) return (long)i;
    return -1;
}

/* Cells have ids since nbformat 4.5; an older notebook must not get one. */
static void new_cell_id(const JVal *root, const JVal *cells, char *id, size_t n) {
    id[0] = 0;
    long major = j_as_long(j_obj_get(root, "nbformat"), 0);
    long minor = j_as_long(j_obj_get(root, "nbformat_minor"), 0);
    if (major < 4 || (major == 4 && minor < 5)) return;
    unsigned v = (unsigned)now_ms() ^ ((unsigned)getpid() << 16);
    do snprintf(id, n, "%08x", v++); while (cell_by_id(cells, id) >= 0);
}

/* Written next to the file and renamed over it, so a failure leaves the old
 * notebook whole. A symbolic link stays one: its target is replaced. */
static int write_atomic(const char *path, const char *data, size_t len,
                        char *msg, size_t msgn) {
    char *real = realpath(path, NULL);
    struct stat st;
    if (!real || stat(real, &st) != 0) {
        snprintf(msg, msgn, "cannot write notebook: %s", strerror(errno));
        free(real);
        return -1;
    }
    char *tmp = xstrdupf("%s.XXXXXX", real);
    int fd = access(real, W_OK) == 0 ? mkstemp(tmp) : -1;
    if (fd < 0) {
        snprintf(msg, msgn, "cannot write notebook: %s", strerror(errno));
        free(tmp); free(real);
        return -1;
    }
    int ok = fchmod(fd, st.st_mode & 07777) == 0;
    for (size_t done = 0; ok && done < len; ) {
        ssize_t w = write(fd, data + done, len - done);
        if (w > 0) done += (size_t)w;
        else if (w == 0 || errno != EINTR) ok = 0;
    }
    if (ok && fsync(fd) != 0) ok = 0;
    int e = errno;
    if (close(fd) != 0 && ok) { ok = 0; e = errno; }
    if (ok && rename(tmp, real) != 0) { ok = 0; e = errno; }
    if (!ok) {
        snprintf(msg, msgn, "cannot write notebook: %s", strerror(e));
        unlink(tmp);
    }
    free(tmp); free(real);
    return ok ? 0 : -1;
}

/* A replacement of text; edits are given in the order of the file. */
typedef struct { Span span; char *text; } Edit;

static char *apply(const char *s, size_t len, const Edit *e, int n, size_t *out_len) {
    Sb b; sb_init(&b);
    size_t at = 0;
    for (int i = 0; i < n; i++) {
        sb_addn(&b, s + at, e[i].span.at - at);
        sb_add(&b, e[i].text);
        at = e[i].span.end;
    }
    sb_addn(&b, s + at, len - at);
    *out_len = b.len;
    return b.s;
}

static int edit_cmp(const void *a, const void *b) {
    const Edit *x = a, *y = b;
    return x->span.at < y->span.at ? -1 : x->span.at > y->span.at;
}

static int edit_text(const char *s, size_t len, const JVal *root, const char *cell_id,
                     long at, const char *src, const char *type, const char *mode,
                     char **out, size_t *out_len, char *msg, size_t msgn) {
    const JVal *cells = j_obj_get(root, "cells");
    if (!cells || cells->t != J_ARR) {
        snprintf(msg, msgn, "not a notebook: it has no list of cells");
        return -1;
    }
    size_t n = cells->n;
    int insert = !strcmp(mode, "insert"), delete = !strcmp(mode, "delete");
    if (!insert && !delete && strcmp(mode, "replace")) {
        snprintf(msg, msgn, "edit_mode must be replace, insert or delete");
        return -1;
    }
    if (type[0] && strcmp(type, "code") && strcmp(type, "markdown") && strcmp(type, "raw")) {
        snprintf(msg, msgn, "cell_type must be code, markdown or raw");
        return -1;
    }
    if (!delete && !src) {
        snprintf(msg, msgn, "new_source is required to %s a cell", mode);
        return -1;
    }
    if (cell_id[0]) {
        at = cell_by_id(cells, cell_id);
        if (at < 0) { snprintf(msg, msgn, "no cell with id '%s'", cell_id); return -1; }
        if (insert) at++;                               /* after that cell */
    } else if (at < 0 && insert) {
        at = 0;
    } else if (at < 0) {
        snprintf(msg, msgn, "cell_id or cell_index is required to %s a cell", mode);
        return -1;
    }
    if ((size_t)at > n || (!insert && (size_t)at == n)) {
        snprintf(msg, msgn, "no cell with index %ld: the notebook has %zu cells", at, n);
        return -1;
    }

    /* where each cell is in the text */
    size_t obj = skip_ws(s, 0);
    Span arr = find_member(s, obj, "cells");
    Span *c = xcalloc(n + 1, sizeof *c);
    size_t found = 0;
    if (s[arr.at] == '[')
        for (size_t i = skip_ws(s, arr.at + 1); s[i] && s[i] != ']'; ) {
            Span v = { i, skip_value(s, i) };
            if (found < n) c[found] = v;
            found++;
            i = skip_ws(s, v.end);
            if (s[i] == ',') i = skip_ws(s, i + 1);
        }
    if (found != n) {
        snprintf(msg, msgn, "the notebook's cells could not be located");
        free(c);
        return -1;
    }

    Layout l = layout_of(s, arr, n);
    Edit e[3];
    int ne = 0, rc = 0;
    Sb b; sb_init(&b);
    if (insert) {
        char id[16];
        new_cell_id(root, cells, id, sizeof id);
        Span where;
        if (!n) {
            where = (Span){ arr.at + 1, arr.end - 1 };
            line_at(&b, &l, 0);
        } else if ((size_t)at == n) {
            where = (Span){ c[n - 1].end, c[n - 1].end };
            sb_addch(&b, ',');
            line_at(&b, &l, 0);
        } else where = (Span){ c[at].at, c[at].at };
        add_cell(&b, &l, type[0] ? type : "code", id, src);
        if (n && (size_t)at < n) { sb_addch(&b, ','); line_at(&b, &l, 0); }
        if (!n && l.on) { sb_addch(&b, '\n'); sb_add(&b, l.unit); }
        e[ne++] = (Edit){ where, b.s };
        snprintf(msg, msgn, "Inserted cell %ld%s%s%s. The notebook has %zu cells.", at,
                 id[0] ? " (id " : "", id, id[0] ? ")" : "", n + 1);
    } else if (delete) {
        Span cut = c[at];
        if ((size_t)at + 1 < n) cut.end = c[at + 1].at;
        else if (at > 0) cut.at = c[at - 1].end;
        sb_add(&b, "");
        e[ne++] = (Edit){ cut, b.s };
        snprintf(msg, msgn, "Deleted cell %ld. The notebook has %zu cells.", at, n - 1);
    } else {
        JVal *cell = j_arr_get(cells, (size_t)at);
        const char *now = j_as_str(j_obj_get(cell, "cell_type"), "");
        Span old = find_member(s, c[at].at, "source");
        if (type[0] && strcmp(type, now)) {
            snprintf(msg, msgn, "cell %ld is a %s cell: to change its type, delete it "
                                "and insert a %s cell", at, now, type);
            rc = -1;
        } else if (!cell || cell->t != J_OBJ || old.at == old.end) {
            snprintf(msg, msgn, "cell %ld has no source", at);
            rc = -1;
        } else {
            add_source(&b, &l, src);
            e[ne++] = (Edit){ old, b.s };
            if (!strcmp(now, "code")) {
                /* what the old code printed is not what the new code prints */
                Span o = find_member(s, c[at].at, "outputs");
                Span x = find_member(s, c[at].at, "execution_count");
                if (o.at != o.end) e[ne++] = (Edit){ o, "[]" };
                if (x.at != x.end) e[ne++] = (Edit){ x, "null" };
                qsort(e, (size_t)ne, sizeof *e, edit_cmp);
            }
            snprintf(msg, msgn, "Replaced the source of cell %ld.", at);
        }
    }
    if (rc == 0) *out = apply(s, len, e, ne, out_len);
    sb_free(&b);
    free(c);
    return rc;
}

int notebook_edit(const char *path, const char *cell_id, long cell_index,
                  const char *new_source, const char *cell_type,
                  const char *edit_mode, char *msg, size_t msgn) {
    msg[0] = 0;
    size_t pl = path ? strlen(path) : 0;
    if (pl < 6 || strcasecmp(path + pl - 6, ".ipynb")) {
        snprintf(msg, msgn, "not a notebook: the file name must end in .ipynb");
        return -1;
    }
    char *data = NULL, *out = NULL;
    size_t len = 0, out_len = 0;
    if (fs_read_file(path, &data, &len) != 0 || !data) {
        snprintf(msg, msgn, "cannot read notebook");
        free(data);
        return -1;
    }
    JVal *root = j_parse(data, len);
    int rc = -1;
    if (!root || root->t != J_OBJ) snprintf(msg, msgn, "not a notebook: it is not a JSON object");
    else rc = edit_text(data, len, root, cell_id ? cell_id : "", cell_index, new_source,
                        cell_type ? cell_type : "",
                        edit_mode && *edit_mode ? edit_mode : "replace",
                        &out, &out_len, msg, msgn);
    if (rc == 0) rc = write_atomic(path, out, out_len, msg, msgn);
    free(out);
    j_free(root);
    free(data);
    return rc;
}
