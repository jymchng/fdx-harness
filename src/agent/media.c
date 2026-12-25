/* fdx - media.c: pictures, PDF files and notebooks for the Read tool. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "media.h"
#include "../util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PDF_MAX        (10 * 1024 * 1024)   /* a PDF file sent whole */
#define PDF_WHOLE      10                   /* pages of it */
#define PDF_RANGE      20                   /* pages of one `pages` */
#define PDF_FILE_MAX   (100L * 1024 * 1024) /* a file that is opened at all */
#define PAGES_TOTAL    (15 * 1024 * 1024)   /* rendered pages of one call, as base64 */
#define NOTEBOOK_FILE  (100L * 1024 * 1024)
#define NOTEBOOK_TEXT  (60 * 1024)          /* of one call; a result holds 64 KB */
#define PDF_SECONDS    120

#define INSTALL_POPPLER "install it with `brew install poppler` on macOS or " \
                        "`apt-get install poppler-utils` on Debian and Ubuntu"
#define SMALLER "Make a smaller copy with a command, such as ImageMagick (magick in.png " \
                "-resize 1600x1600 out.jpg) or sips on macOS, and read the copy; or crop the part you need."

/* First bytes and size of a regular file; -1 with errno. Never waits. */
static int peek(const char *path, char *head, size_t n, size_t *got, off_t *size) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    int rc = fstat(fd, &st);
    if (rc == 0 && !S_ISREG(st.st_mode)) { errno = EINVAL; rc = -1; }
    ssize_t r = rc == 0 ? read(fd, head, n) : -1;
    int e = errno;
    close(fd);
    errno = e;
    if (r < 0) return -1;
    *got = (size_t)r;
    *size = st.st_size;
    return 0;
}

const char *media_peek_image(const char *abs, char *head, size_t n) {
    size_t got = 0;
    off_t size;
    return peek(abs, head, n, &got, &size) == 0 ? image_type_of(head, got) : NULL;
}

static int fits(double size, char *err, size_t errn) {
    if (size <= MEDIA_IMAGE_MAX) return 1;
    snprintf(err, errn, "the picture is too large (%.2f MB, at most %.2f MB). " SMALLER, size / 1e6, MEDIA_IMAGE_MAX / 1e6);
    return 0;
}

char *media_load_image(const char *abs, const char **type, char *err, size_t errn) {
    char head[16];
    size_t got = 0;
    off_t size = 0;
    if (peek(abs, head, sizeof head, &got, &size) != 0) {
        snprintf(err, errn, "it cannot be read: %s", strerror(errno));
        return NULL;
    }
    *type = image_type_of(head, got);
    if (!*type) {
        snprintf(err, errn, "it is not a PNG, JPEG, GIF or WebP picture");
        return NULL;
    }
    if (!fits((double)size, err, errn)) return NULL;
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(abs, &data, &len) != 0 || len > MEDIA_IMAGE_MAX) {
        free(data);
        snprintf(err, errn, "it cannot be read");
        return NULL;
    }
    char *b64 = base64_encode((unsigned char *)data, len);
    free(data);
    return b64;
}

char *media_check_image(const char *base64, const char **type, char *err, size_t errn) {
    size_t len = 0;
    unsigned char *data = base64_decode(base64, &len);
    *type = data ? image_type_of((const char *)data, len) : NULL;
    if (!*type) snprintf(err, errn, "it is not a PNG, JPEG, GIF or WebP picture");
    char *b64 = *type && fits((double)len, err, errn) ? base64_encode(data, len) : NULL;
    free(data);
    return b64;
}

JVal *media_block(const char *kind, const char *type, const char *data) {
    JVal *src = j_obj(), *b = j_obj();
    j_obj_set(src, "type", j_str("base64"));
    j_obj_set(src, "media_type", j_str(type));
    j_obj_set(src, "data", j_str(data));
    j_obj_set(b, "type", j_str(kind));
    j_obj_set(b, "source", src);
    return b;
}

static void add_block(MediaSlot *slot, JVal *b) {
    if (!slot->blocks) slot->blocks = j_arr();
    j_arr_add(slot->blocks, b);
}

static ToolResult read_image(const char *abs, const char *rel, off_t size, MediaSlot *slot) {
    const char *type = NULL;
    char err[400];
    slot->whole = 1;
    if (!slot->images)
        return tr_ok(xstrdupf("%s is a picture (%lld bytes). The model in use takes no pictures, so it "
                              "is not shown. Go on without it, or use a command that reads what you "
                              "need from it.", rel, (long long)size));
    char *b64 = media_load_image(abs, &type, err, sizeof err);
    if (!b64) return tr_err("%s: %s", rel, err);
    add_block(slot, media_block("image", type, b64));
    free(b64);
    return tr_ok(xstrdupf("%s (%s, %lld bytes)", rel, type, (long long)size));
}

/* ---- PDF ---- */

/* 'abs' for the shell */
static char *quoted(const char *s) {
    Sb b;
    sb_init(&b);
    sb_addch(&b, '\'');
    for (; *s; s++) {
        if (*s == '\'') sb_add(&b, "'\\''");
        else sb_addch(&b, *s);
    }
    sb_addch(&b, '\'');
    return b.s;
}

/* Pages of the file, 0 = unknown. The line of pdfinfo is the last one that looks
 * like it: a title may hold the same words. */
static long pdf_pages(const char *abs, volatile int *cancel) {
    char *q = quoted(abs), *cmd = xstrdupf("pdfinfo %s 2>/dev/null", q);
    ToolResult r = tool_run_command("/", cmd, 20, cancel, NULL);
    free(q);
    free(cmd);
    long n = 0;
    for (const char *p = r.ok && r.out ? r.out : ""; *p; ) {
        if (!strncmp(p, "Pages:", 6)) n = strtol(p + 6, NULL, 10);
        p = strchr(p, '\n');
        if (!p) break;
        p++;
    }
    tr_free(&r);
    if (n > 0) return n;
    /* without it: files that are not packed name each page */
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(abs, &data, &len) != 0) return 0;
    n = 0;
    for (char *p = data, *end = data + len; (p = memmem(p, (size_t)(end - p), "/Type", 5)); ) {
        p += 5;
        while (p < end && isspace((unsigned char)*p)) p++;
        if (end - p > 5 && !memcmp(p, "/Page", 5) && !isalpha((unsigned char)p[5])) n++;
    }
    free(data);
    return n;
}

/* "3" or "1-5"; 0 with a message for the model */
static int page_range(const char *s, long *from, long *to, char *err, size_t errn) {
    char *end;
    while (*s == ' ') s++;
    *from = isdigit((unsigned char)*s) ? strtol(s, &end, 10) : 0;
    if (*from > 0) {
        *to = *from;
        while (*end == ' ') end++;
        if (*end == '-') {
            do end++; while (*end == ' ');
            *to = isdigit((unsigned char)*end) ? strtol(end, &end, 10) : 0;
            while (*end == ' ') end++;
        }
        if (!*end && *to >= *from && *to < 1000000) {
            if (*to - *from < PDF_RANGE) return 1;
            snprintf(err, errn, "pages: at most %d pages at a time", PDF_RANGE);
            return 0;
        }
    }
    snprintf(err, errn, "pages must be one page or one range, such as \"3\" or \"1-5\"; read each "
                        "page or range of a list in a call of its own");
    return 0;
}

static void remove_dir(const char *dir, char **names, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char *f = path_join(dir, names[i]);
        unlink(f);
        free(f);
    }
    rmdir(dir);
}

static ToolResult pdf_render(const char *abs, const char *rel, long from, long to,
                             MediaSlot *slot, volatile int *cancel) {
    const char *tmp = getenv("TMPDIR");
    char *dir = xstrdupf("%s/fdx-pdf-XXXXXX", tmp && *tmp == '/' ? tmp : "/tmp");
    if (!mkdtemp(dir)) { free(dir); return tr_err("no temporary folder for the pages"); }
    char *q = quoted(abs), *qd = quoted(dir);
    char *cmd = xstrdupf("command -v pdftoppm >/dev/null || exit 127\n"
                         "pdftoppm -r 100 -jpeg -f %ld -l %ld %s %s/p", from, to, q, qd);
    int code = -1;
    ToolResult r = tool_run_command("/", cmd, PDF_SECONDS, cancel, &code), out;
    free(cmd);
    free(q);
    free(qd);
    size_t n = 0, sent = 0;
    char **names = fs_list_dir(dir, &n);
    long shown = 0;
    if (code == 127) {
        out = tr_err("pdftoppm is not installed, and pages of a PDF file are read with it: "
                     INSTALL_POPPLER ".");
    } else if (code != 0 || !n) {
        out = tr_err("%s: %s", rel, r.out && *r.out ? r.out
                     : code == 0 ? "it has no such pages" : "its pages could not be drawn");
    } else {
        char err[400] = "";
        for (size_t i = 0; i < n; i++) {
            const char *type;
            char *f = path_join(dir, names[i]);
            char *b64 = media_load_image(f, &type, err, sizeof err);
            free(f);
            if (!b64) break;
            sent += strlen(b64);
            if (sent <= PAGES_TOTAL) { add_block(slot, media_block("image", type, b64)); shown++; }
            free(b64);
            if (sent > PAGES_TOTAL) break;
        }
        if (!shown) out = tr_err("%s: %s", rel, err);
        else if (shown < (long)n)
            out = tr_ok(xstrdupf("%s, pages %ld-%ld as pictures. The later ones are too much for one "
                                 "call: go on with pages \"%ld-%ld\".", rel, from, from + shown - 1,
                                 from + shown, to));
        else out = tr_ok(xstrdupf("%s, pages %ld-%ld as pictures", rel, from, from + shown - 1));
    }
    if (names) {
        remove_dir(dir, names, n);
        fs_free_list(names, n);
    } else rmdir(dir);
    tr_free(&r);
    free(dir);
    return out;
}

static ToolResult read_pdf(const char *abs, const char *rel, off_t size, const JVal *in,
                           MediaSlot *slot, volatile int *cancel) {
    const char *pages = j_as_str(j_obj_get(in, "pages"), "");
    slot->whole = 1;
    if (size > PDF_FILE_MAX) return tr_err("%s: a PDF file of more than 100 MB is not read", rel);
    if (!slot->images && !slot->documents)
        return tr_ok(xstrdupf("%s is a PDF file. The model in use takes neither PDF files nor pictures. "
                              "Get its text with a command, such as pdftotext.", rel));
    long from, to;
    char err[200];
    if (*pages) {
        if (!page_range(pages, &from, &to, err, sizeof err)) return tr_err("%s", err);
        if (!slot->images) return tr_err("the model in use takes no pictures of pages");
        return pdf_render(abs, rel, from, to, slot, cancel);
    }
    long n = pdf_pages(abs, cancel);
    if (n > PDF_WHOLE || size > PDF_MAX) {
        char many[40] = "an unknown number of";
        if (n) snprintf(many, sizeof many, "%ld", n);
        return tr_err("%s has %s pages, too much to read at once. Read a part with pages, such as "
                      "\"1-5\", at most %d pages at a time.", rel, many, PDF_RANGE);
    }
    if (!slot->documents) return pdf_render(abs, rel, 1, n ? n : PDF_WHOLE, slot, cancel);
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(abs, &data, &len) != 0 || len > PDF_MAX) {
        free(data);
        return tr_err("cannot read file: %s", rel);
    }
    char *b64 = base64_encode((unsigned char *)data, len);
    add_block(slot, media_block("document", "application/pdf", b64));
    free(b64);
    free(data);
    return tr_ok(n ? xstrdupf("%s (PDF file, %ld page%s)", rel, n, n == 1 ? "" : "s")
                   : xstrdupf("%s (PDF file, page count unknown)", rel));
}

/* ---- notebooks ---- */

/* Text of a notebook: a string or a list of strings. Colours are left out. */
static void add_lines(Sb *b, const JVal *v) {
    size_t n = v && v->t == J_ARR ? v->n : 1, start = b->len;
    for (size_t i = 0; i < n; i++) {
        const char *s = j_as_str(v && v->t == J_ARR ? v->items[i] : v, "");
        while (*s) {
            if (s[0] == '\x1b' && s[1] == '[') {
                for (s += 2; *s && !isalpha((unsigned char)*s); s++) { }
                if (*s) s++;
            } else sb_addch(b, *s++);
        }
    }
    if (b->len > start && b->s[b->len - 1] != '\n') sb_addch(b, '\n');
}

/* What the picture is, by its first bytes: the notebook may be wrong. */
static const char *type_of_base64(const char *s) {
    return !strncmp(s, "iVBORw0KGgo", 11) ? "image/png" : !strncmp(s, "/9j/", 4) ? "image/jpeg"
         : !strncmp(s, "R0lGOD", 6) ? "image/gif" : !strncmp(s, "UklGR", 5) ? "image/webp" : NULL;
}

static void add_picture(Sb *b, const JVal *v, MediaSlot *slot, JVal *pictures) {
    Sb raw;
    sb_init(&raw);
    for (size_t i = 0; i < (v->t == J_ARR ? v->n : 1); i++)
        for (const char *s = j_as_str(v->t == J_ARR ? v->items[i] : v, ""); *s; s++)
            if (!isspace((unsigned char)*s)) sb_addch(&raw, *s);
    const char *type = raw.len ? type_of_base64(raw.s) : NULL;
    if (!type) sb_add(b, "[a picture that cannot be shown]\n");
    else if (!slot->images) sb_add(b, "[a picture; the model in use takes none]\n");
    else if (raw.len > MEDIA_IMAGE_MAX / 3 * 4) sb_add(b, "[a picture that is too large to show]\n");
    else {
        j_arr_add(pictures, media_block("image", type, raw.s));
        sb_addf(b, "[picture %zu, shown below]\n", j_arr_len(pictures));
    }
    sb_free(&raw);
}

static void add_output(Sb *b, const JVal *o, MediaSlot *slot, JVal *pictures) {
    const char *type = j_as_str(j_obj_get(o, "output_type"), "");
    const JVal *data = j_obj_get(o, "data");
    if (!strcmp(type, "stream")) add_lines(b, j_obj_get(o, "text"));
    else if (!strcmp(type, "error")) {
        sb_addf(b, "%s: %s\n", j_as_str(j_obj_get(o, "ename"), "Error"), j_as_str(j_obj_get(o, "evalue"), ""));
        const JVal *trace = j_obj_get(o, "traceback");
        for (size_t i = 0; i < j_arr_len(trace); i++) add_lines(b, j_arr_get(trace, i));
    } else if (data && data->t == J_OBJ) {
        const JVal *text = j_obj_get(data, "text/plain");
        if (text) add_lines(b, text);
        static const char *const KINDS[] = { "image/png", "image/jpeg", "image/gif", "image/webp" };
        for (size_t i = 0; i < sizeof KINDS / sizeof *KINDS; i++) {
            const JVal *v = j_obj_get(data, KINDS[i]);
            if (v) { add_picture(b, v, slot, pictures); break; }
        }
    }
}

static ToolResult read_notebook(const char *abs, const char *rel, off_t size, const JVal *in, MediaSlot *slot) {
    if (size > NOTEBOOK_FILE) return tr_err("%s: a notebook of more than 100 MB is not read", rel);
    char *text = NULL;
    size_t len = 0;
    if (fs_read_file(abs, &text, &len) != 0) return tr_err("cannot read file: %s", rel);
    size_t bom = len >= 3 && !memcmp(text, "\xef\xbb\xbf", 3) ? 3 : 0;
    JVal *root = j_parse(text + bom, len - bom);
    free(text);
    const JVal *cells = j_obj_get(root, "cells");
    if (!cells || cells->t != J_ARR) {
        j_free(root);
        return tr_err("%s is not a notebook: it has no list of cells", rel);
    }
    slot->whole = 1;
    long first = j_as_long(j_obj_get(in, "offset"), 1), count = j_as_long(j_obj_get(in, "limit"), 0);
    if (first < 1) first = 1;
    Sb b;
    sb_init(&b);
    JVal *pictures = j_arr();
    size_t i = (size_t)first - 1, end = count > 0 && (size_t)count < cells->n - (i < cells->n ? i : cells->n)
                                        ? i + (size_t)count : cells->n;
    if (i >= cells->n) sb_addf(&b, "(%s has %zu cells)\n", rel, cells->n);
    for (; i < end; i++) {
        const JVal *c = cells->items[i], *outs = j_obj_get(c, "outputs");
        size_t before = b.len;
        sb_addf(&b, "<cell index=\"%zu\" id=\"%s\" type=\"%s\">\n", i, j_as_str(j_obj_get(c, "id"), ""),
                j_as_str(j_obj_get(c, "cell_type"), "code"));
        add_lines(&b, j_obj_get(c, "source"));
        sb_add(&b, "</cell>\n");
        if (j_arr_len(outs)) {
            sb_add(&b, "<output>\n");
            for (size_t k = 0; k < outs->n; k++) add_output(&b, outs->items[k], slot, pictures);
            sb_add(&b, "</output>\n");
        }
        if (b.len > NOTEBOOK_TEXT) {
            ToolResult r = tr_err("%s is too large to read at once: cell %zu of %zu ends at %zu bytes%s, and one "
                                  "call returns at most %d. Read fewer cells with offset (first cell, from 1) "
                                  "and limit (number of cells)%s.", rel, i + 1, cells->n, b.len,
                                  before ? "" : " by itself", NOTEBOOK_TEXT,
                                  before ? "" : ", or get this one with a command such as jq");
            sb_free(&b);
            j_free(pictures);
            j_free(root);
            return r;
        }
    }
    if (end < cells->n) sb_addf(&b, "(more cells follow: go on with offset %zu)\n", end + 1);
    j_free(root);
    if (j_arr_len(pictures)) slot->blocks = pictures;
    else j_free(pictures);
    return tr_ok(b.s);
}

/* ---- pictures of other tools ---- */

#define TOOL_PICTURES 20                    /* of one result */

/* The path (malloc'd), or NULL. */
static char *save_picture(const char *dir, const char *type, const unsigned char *data, size_t len) {
    static unsigned count;
    if (!dir || fs_mkdir_p(dir) != 0 || chmod(dir, 0700) != 0) return NULL;
    const char *ext = !strcmp(type, "image/jpeg") ? "jpg" : type + 6;
    char *path = NULL;
    int fd = -1;
    for (int i = 0; i < 100 && fd < 0; i++) {
        free(path);
        path = xstrdupf("%s/picture-%ld-%u.%s", dir, (long)getpid(), __sync_add_and_fetch(&count, 1), ext);
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0 && errno != EEXIST) break;
    }
    size_t at = 0;
    while (fd >= 0 && at < len) {
        ssize_t w = write(fd, data + at, len - at);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        at += (size_t)w;
    }
    int ok = fd >= 0 && close(fd) == 0 && at == len;
    if (fd >= 0 && !ok) unlink(path);
    if (ok) return path;
    free(path);
    return NULL;
}

char *media_save_picture(const char *dir, const char *base64) {
    size_t len = 0;
    unsigned char *data = base64_decode(base64, &len);
    const char *type = data ? image_type_of((const char *)data, len) : NULL;
    char *path = type ? save_picture(dir, type, data, len) : NULL;
    free(data);
    return path;
}

char *media_tool_picture(MediaSlot *slot, const char *base64, int n, const char *dir) {
    size_t len = 0, sent = 0;
    unsigned char *data = base64_decode(base64, &len);
    const char *type = data ? image_type_of((const char *)data, len) : NULL;
    if (!type) { free(data); return NULL; }
    char *path = save_picture(dir, type, data, len);
    for (size_t i = 0; i < j_arr_len(slot->blocks); i++)
        sent += strlen(j_as_str(j_obj_get(j_obj_get(slot->blocks->items[i], "source"), "data"), ""));
    const char *why = slot->images < 0 ? "the call went on in the background; Read shows the file"
                    : !slot->images ? "the model in use takes none"
                    : len > MEDIA_IMAGE_MAX ? "too large to show"
                    : n >= TOOL_PICTURES || sent + len / 3 * 4 > PAGES_TOTAL ? "too many to show in one result" : NULL;
    if (!why) {
        char *b64 = base64_encode(data, len);       /* without line breaks */
        add_block(slot, media_block("image", type, b64));
        free(b64);
    }
    free(data);
    char *said = xstrdupf("[%s, %zu bytes, %s%s%s]", type, len, why ? "not shown: " : "shown below",
                          why ? why : "", path ? "; saved as " : "");
    if (path) {
        said[strlen(said) - 1] = 0;
        char *all = xstrdupf("%s%s]", said, path);
        free(said);
        said = all;
    }
    free(path);
    return said;
}

/* ---- in the history ---- */

static int is_media(const JVal *b, int documents_only) {
    const char *t = j_as_str(j_obj_get(b, "type"), "");
    return !strcmp(t, "document") || (!documents_only && (!strcmp(t, "image") || !strcmp(t, "image_url")));
}

static int strip_blocks(JVal *content, int documents_only, const char *note) {
    int n = 0;
    if (!content || content->t != J_ARR) return 0;
    for (size_t i = 0; i < content->n; i++) {
        JVal *b = content->items[i];
        if (is_media(b, documents_only)) {
            JVal *t = j_obj();
            j_obj_set(t, "type", j_str("text"));
            j_obj_set(t, "text", j_str(note));
            j_free(b);
            content->items[i] = t;
            n++;
        } else if (b->t == J_OBJ) n += strip_blocks(j_obj_get(b, "content"), documents_only, note);
    }
    return n;
}

int media_strip(JVal *msgs, MediaWhich which, int documents_only, const char *note) {
    int n = 0;
    size_t len = j_arr_len(msgs);
    for (size_t i = 0; i < len; i++) {
        n += strip_blocks(j_obj_get(msgs->items[which == MEDIA_NEWEST ? len - 1 - i : i], "content"),
                          documents_only, note);
        if (n && which != MEDIA_ALL) break;
    }
    return n;
}

static int says(const char *s, const char *const *words) {
    for (; *words; words++) if (str_contains_ci(s, *words)) return 1;
    return 0;
}

MediaAnswer media_refusal(int status, const char *error) {
    static const char *const PICTURE[] = { "image", "vision", "multimodal", "multi-modal", "modalit", NULL };
    static const char *const DOCUMENT[] = { "document", "pdf", NULL };
    static const char *const NEVER[] = { "support", "vision", "modal", "unknown variant", "text only", "only text",
                                         "must be a string", "invalid content type", NULL };
    static const char *const THIS_ONE[] = { "format", "media type", "media_type", "mime", "too large", "exceed",
                                            "size", "dimension", "corrupt", "decode", NULL };
    if (status != 400 && status != 404 && status != 415 && status != 422) return MEDIA_FINE;
    if (!error) return MEDIA_FINE;
    int picture = says(error, PICTURE);
    if (!picture && !says(error, DOCUMENT)) return MEDIA_FINE;
    if (says(error, NEVER) && !says(error, THIS_ONE)) return picture ? MEDIA_NO_IMAGES : MEDIA_NO_DOCUMENTS;
    return MEDIA_REFUSED;
}

/* ---- the tool ---- */

ToolResult media_read(const char *root, const char *rel, const JVal *in,
                      MediaSlot *slot, volatile int *cancel) {
    j_free(slot->blocks);
    slot->blocks = NULL;
    slot->whole = 0;
    char *abs;
    if (tools_validate_read(root, rel, &abs) != 0) return tr_err("invalid path '%s'", rel);
    char head[8192];
    size_t got = 0;
    off_t size = 0;
    ToolResult r;
    if (fs_is_dir(abs)) r = tr_err("is a directory: %s", rel);
    else if (peek(abs, head, sizeof head, &got, &size) != 0)
        r = errno == EINVAL ? tr_err("not a regular file: %s", rel) : tr_err("cannot read file: %s", rel);
    else if (image_type_of(head, got)) r = read_image(abs, rel, size, slot);
    else if (got > 5 && !memcmp(head, "%PDF-", 5)) r = read_pdf(abs, rel, size, in, slot, cancel);
    else if (str_ends_with(rel, ".ipynb") && got) r = read_notebook(abs, rel, size, in, slot);
    else if (memchr(head, 0, got))
        r = tr_err("%s is a binary file, which Read does not show. Use a command or a script that reads "
                   "its format, or a skill for it if there is one.", rel);
    else r = tool_read_file(root, rel);
    free(abs);
    return r;
}
