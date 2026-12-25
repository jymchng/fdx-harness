/* fdx - tests/test_media.c: what Read makes of pictures, PDF files, notebooks
 * and other binary files. pdftoppm and pdfinfo are stand-ins on PATH. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/agent/media.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static char dir[256], root[300], bin[300];

static void put(const char *where, const char *name, const char *data, size_t n) {
    char *p = path_join(where, name);
    CHECK(fs_write_file(p, data, n) == 0);
    free(p);
}
#define PUT(name, text) put(root, name, text, sizeof text - 1)

static void program(const char *name, const char *script) {
    char *p = path_join(bin, name);
    CHECK(fs_write_file(p, script, strlen(script)) == 0 && chmod(p, 0755) == 0);
    free(p);
}

static MediaSlot slot;
static ToolResult last;
/* Read `name` with these arguments; the text or the error. */
static const char *rd(const char *name, const char *args) {
    JVal *in = args ? j_parse(args, strlen(args)) : NULL;
    tr_free(&last);
    last = media_read(root, name, in, &slot, NULL);
    j_free(in);
    return last.err ? last.err : last.out ? last.out : "";
}
static const char *kind(size_t i) {
    return j_as_str(j_obj_get(j_arr_get(slot.blocks, i), "type"), "");
}
static const char *source(size_t i, const char *key) {
    return j_as_str(j_obj_get(j_obj_get(j_arr_get(slot.blocks, i), "source"), key), "");
}

static void test_types(void) {
    CHECK(!strcmp(image_type_of("\x89PNG\r\n\x1a\n", 8), "image/png"));
    CHECK(!strcmp(image_type_of("\xff\xd8\xff\xe0", 4), "image/jpeg"));
    CHECK(!strcmp(image_type_of("GIF89a", 6), "image/gif"));
    CHECK(!strcmp(image_type_of("RIFF\1\2\3\4WEBPVP8 ", 16), "image/webp"));
    CHECK(!image_type_of("RIFF\1\2\3\4WAVEfmt ", 16));
    CHECK(!image_type_of("\x89PN", 3));
}

/* A long result that fdx has kept, and the log for /debug: outside the project. */
static void test_kept_files(void) {
    char *kept = path_join(dir, "kept"), *file = path_join(kept, "r.txt"), *log = path_join(dir, "s.log"), *other = path_join(dir, "o.log");
    fs_mkdir_p(kept);
    put(kept, "r.txt", "long\n", 5);
    put(dir, "s.log", "INFO\n", 5);
    put(dir, "o.log", "no\n", 3);
    CHECK(strstr(rd(file, NULL), "invalid path") && strstr(rd(log, NULL), "invalid path"));
    tools_set_results(kept);
    tools_open_log(log);
    CHECK(!strcmp(rd(file, NULL), "long\n") && !strcmp(rd(log, NULL), "INFO\n") && strstr(rd(other, NULL), "invalid path"));
    tools_open_log(log);
    tools_open_log(other);      /* the one of --debug */
    CHECK(!strcmp(rd(log, NULL), "INFO\n") && !strcmp(rd(other, NULL), "no\n"));
    CHECK(!tool_write_file(root, log, "x").ok);
    tools_set_results(NULL);
    free(kept); free(file); free(log); free(other);
}

static void test_images(void) {
    PUT("a.txt", "\x89PNG\r\n\x1a\nxyz");
    PUT("text.png", "only words\n");
    CHECK(strstr(rd("a.txt", NULL), "a.txt (image/png, 11 bytes)") && last.ok);
    CHECK(j_arr_len(slot.blocks) == 1 && !strcmp(kind(0), "image") && slot.whole);
    CHECK(!strcmp(source(0, "media_type"), "image/png") && !strcmp(source(0, "data"), "iVBORw0KGgp4eXo="));
    CHECK(!strcmp(rd("text.png", NULL), "only words\n") && !slot.blocks && !slot.whole);

    char *p = path_join(root, "big.png");
    PUT("big.png", "\x89PNG\r\n\x1a\n");
    CHECK(truncate(p, MEDIA_IMAGE_MAX + 1) == 0);
    CHECK(strstr(rd("big.png", NULL), "too large") && strstr(last.err, "smaller copy") && !slot.blocks);
    free(p);
    p = path_join(root, "pipe.png");
    CHECK(mkfifo(p, 0600) == 0);
    CHECK(strstr(rd("pipe.png", NULL), "not a regular file"));     /* and does not wait */
    free(p);

    slot.images = 0;
    CHECK(strstr(rd("a.txt", NULL), "takes no pictures") && last.ok && !slot.blocks);
    slot.images = 1;
    CHECK(strstr(rd("../a.txt", NULL), "invalid path"));
}

#define PAGE "<< /Type /Page >>\n"
/* Pictures in the results of other tools. */
static void test_tool_pictures(void) {
    static const char PNG[] = "iVBORw0K\nGgp4 eXo=";
    char *keep = path_join(dir, "kept"), *said = media_tool_picture(&slot, PNG, 0, keep);
    j_free(slot.blocks);
    slot.blocks = NULL;
    free(said);
    said = media_tool_picture(&slot, PNG, 0, keep);
    CHECK(said && strstr(said, "[image/png, 11 bytes, shown below; saved as ") && said[strlen(said) - 1] == ']');
    CHECK(j_arr_len(slot.blocks) == 1 && !strcmp(source(0, "data"), "iVBORw0KGgp4eXo="));
    char *path = said ? xstrdup(strstr(said, " as ") + 4) : xstrdup("]"), *data = NULL;
    path[strlen(path) - 1] = 0;
    size_t n = 0;
    struct stat st;
    CHECK(fs_read_file(path, &data, &n) == 0 && n == 11 && !memcmp(data, "\x89PNG\r\n\x1a\nxyz", 11));
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600 && stat(keep, &st) == 0 && (st.st_mode & 0777) == 0700);
    free(data); free(path); free(said); free(keep);
    said = media_tool_picture(&slot, PNG, 20, NULL);
    CHECK(said && strstr(said, "too many") && !strstr(said, "saved") && j_arr_len(slot.blocks) == 1);
    free(said);
    slot.images = 0;
    said = media_tool_picture(&slot, PNG, 0, NULL);
    CHECK(said && strstr(said, "takes none") && j_arr_len(slot.blocks) == 1);
    free(said);
    slot.images = 1;
    CHECK(!media_tool_picture(&slot, "aGVsbG8=", 0, NULL) && !media_tool_picture(&slot, "iVBORw0KGgp%", 0, NULL));
    CHECK(!media_tool_picture(&slot, "", 0, NULL));
}

static void test_pdf(void) {
    PUT("two.pdf", "%PDF-1.4\n<< /Type /Pages /Count 2 >>\n" PAGE PAGE);
    PUT("twelve.pdf", "%PDF-1.4\n" PAGE PAGE PAGE PAGE PAGE PAGE PAGE PAGE PAGE PAGE PAGE PAGE);
    slot.documents = 1;
    CHECK(strstr(rd("two.pdf", NULL), "2 pages") && j_arr_len(slot.blocks) == 1 && !strcmp(kind(0), "document"));
    CHECK(!strcmp(source(0, "media_type"), "application/pdf"));
    CHECK(strstr(rd("twelve.pdf", NULL), "12 pages") && strstr(last.err, "\"1-5\"") && !slot.blocks);

    CHECK(strstr(rd("two.pdf", "{\"pages\":\"1-2\"}"), "pdftoppm is not installed"));
    CHECK(strstr(last.err, "brew install poppler") && strstr(last.err, "apt-get install poppler-utils"));
    /* a page for each number, and one that is asked for with the right words */
    program("pdftoppm", "#!/bin/sh\n[ \"$1 $2 $3 $4 $6\" = '-r 100 -jpeg -f -l' ] || exit 9\n"
                        "i=$5\nwhile [ $i -le $7 ]; do printf '\\377\\330\\377%s' \"$8\" > \"$9-$i.jpg\"; i=$((i+1)); done\n");
    PUT("it's $(x).pdf", "%PDF-1.4\n" PAGE);
    CHECK(strstr(rd("it's $(x).pdf", "{\"pages\":\"2-4\"}"), "pages 2-4 as pictures"));
    CHECK(j_arr_len(slot.blocks) == 3 && !strcmp(source(2, "media_type"), "image/jpeg"));
    CHECK(rd("two.pdf", "{\"pages\":\"3\"}") && j_arr_len(slot.blocks) == 1);
    CHECK(strstr(rd("two.pdf", "{\"pages\":\"1-21\"}"), "at most 20"));
    static const char *const BAD[] = { "6,9,15", "0", "5-1", "x", "1-", "-3", "1-2;id" };
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        char *args = xstrdupf("{\"pages\":\"%s\"}", BAD[i]);
        CHECK(strstr(rd("two.pdf", args), "a call of its own") && !last.ok);
        free(args);
    }
    slot.documents = 0;                 /* chat completions: as pictures */
    CHECK(strstr(rd("two.pdf", NULL), "pages 1-2 as pictures") && j_arr_len(slot.blocks) == 2);
    slot.images = 0;
    CHECK(strstr(rd("two.pdf", NULL), "takes neither") && last.ok);
    slot.images = slot.documents = 1;
    /* a title cannot lower the count */
    program("pdfinfo", "#!/bin/sh\nprintf 'Title: x\\nPages: 1\\nPages:           40\\n'\n");
    CHECK(strstr(rd("two.pdf", NULL), "40 pages"));
    char *tmp = path_join(dir, "tmp");
    size_t n = 1;
    char **left = fs_list_dir(tmp, &n);
    CHECK(n == 0);                      /* nothing stays behind */
    fs_free_list(left, n);
    free(tmp);
}

static void test_notebook(void) {
    PUT("n.ipynb", "{\"cells\":[{\"cell_type\":\"markdown\",\"id\":\"m1\",\"source\":[\"# Title\\n\",\"words\"]},"
        "{\"cell_type\":\"code\",\"id\":\"c2\",\"source\":\"plot()\",\"outputs\":["
        "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":[\"one\\n\",\"two\\n\"]},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":[\"<Figure>\"],\"image/jpeg\":\"iVBORw0KGgo\\nAAAA\\n\"}},"
        "{\"output_type\":\"error\",\"ename\":\"ValueError\",\"evalue\":\"no\",\"traceback\":[\"\\u001b[31mline 1\\u001b[0m\"]}]},"
        "{\"cell_type\":\"raw\",\"source\":\"last\"}],\"metadata\":{}}");
    const char *s = rd("n.ipynb", NULL);
    CHECK(last.ok && slot.whole);
    CHECK(strstr(s, "<cell index=\"0\" id=\"m1\" type=\"markdown\">\n# Title\nwords\n</cell>"));
    CHECK(strstr(s, "<cell index=\"1\" id=\"c2\" type=\"code\">\nplot()\n</cell>\n<output>\none\ntwo\n<Figure>\n[picture 1, shown below]\n"));
    CHECK(strstr(s, "ValueError: no\nline 1\n") && strstr(s, "last"));
    CHECK(j_arr_len(slot.blocks) == 1 && !strcmp(source(0, "media_type"), "image/png"));   /* what it is */
    CHECK(!strcmp(source(0, "data"), "iVBORw0KGgoAAAA"));
    s = rd("n.ipynb", "{\"offset\":3,\"limit\":1}");
    CHECK(strstr(s, "last") && !strstr(s, "plot"));
    s = rd("n.ipynb", "{\"limit\":1}");
    CHECK(strstr(s, "Title") && !strstr(s, "plot") && strstr(s, "offset 2"));
    CHECK(strstr(rd("n.ipynb", "{\"offset\":9}"), "has 3 cells"));
    slot.images = 0;
    CHECK(strstr(rd("n.ipynb", NULL), "[a picture; the model in use takes none]") && !slot.blocks);
    slot.images = 1;
    PUT("bad.ipynb", "{\"cells\":3}");
    CHECK(strstr(rd("bad.ipynb", NULL), "not a notebook"));

    Sb b;
    sb_init(&b);
    sb_add(&b, "{\"cells\":[");
    for (int i = 0; i < 40; i++)
        sb_addf(&b, "%s{\"cell_type\":\"code\",\"source\":\"%d%03000d\"}", i ? "," : "", i, 0);
    sb_add(&b, "]}");
    put(root, "long.ipynb", b.s, b.len);
    sb_free(&b);
    CHECK(strstr(rd("long.ipynb", NULL), "too large to read at once") && strstr(last.err, "offset"));
    CHECK(rd("long.ipynb", "{\"offset\":38,\"limit\":3}") && last.ok);
}

static void test_other(void) {
    put(root, "a.zip", "PK\3\4\0\0\0\0", 8);
    CHECK(strstr(rd("a.zip", NULL), "binary file") && strstr(last.err, "Use a command") && !last.ok);
    PUT("empty", "");
    CHECK(!strcmp(rd("empty", NULL), "") && last.ok);
    CHECK(strstr(rd("missing", NULL), "cannot read file: missing"));
    char *sub = path_join(root, "sub.png");
    fs_mkdir_p(sub);
    CHECK(strstr(rd("sub.png", NULL), "is a directory"));
    free(sub);
}

static void test_refusals(void) {
    CHECK(media_refusal(400, "This model does not support image input.") == MEDIA_NO_IMAGES);
    CHECK(media_refusal(404, "No endpoints found that support image input") == MEDIA_NO_IMAGES);
    CHECK(media_refusal(400, "unknown variant `image_url`, expected `text`") == MEDIA_NO_IMAGES);
    CHECK(media_refusal(400, "PDF input is not supported by this model") == MEDIA_NO_DOCUMENTS);
    CHECK(media_refusal(400, "messages.1: Could not process image") == MEDIA_REFUSED);
    CHECK(media_refusal(400, "unsupported image format") == MEDIA_REFUSED);
    CHECK(media_refusal(400, "image exceeds 5 MB maximum") == MEDIA_REFUSED);
    CHECK(media_refusal(400, "max_tokens: too high") == MEDIA_FINE);
    CHECK(media_refusal(500, "image service down") == MEDIA_FINE);
    CHECK(media_refusal(400, NULL) == MEDIA_FINE);
}

int main(void) {
    const char *base = getenv("TMPDIR");
    char made[200];
    snprintf(made, sizeof made, "%s/fdxmediaXXXXXX", base && *base ? base : "/tmp");
    char *real = mkdtemp(made) ? realpath(made, NULL) : NULL;
    if (!real) { perror("mkdtemp"); return 1; }
    snprintf(dir, sizeof dir, "%s", real);
    free(real);
    snprintf(root, sizeof root, "%s/proj", dir);
    snprintf(bin, sizeof bin, "%s/bin", dir);
    char *tmp = path_join(dir, "tmp");
    fs_mkdir_p(root);
    fs_mkdir_p(bin);
    fs_mkdir_p(tmp);
    setenv("TMPDIR", tmp, 1);
    free(tmp);
    /* only the stand-ins: a machine may have poppler */
    static const char *const NEEDS[] = { "sh", "printf", "test" };
    for (size_t i = 0; i < sizeof NEEDS / sizeof *NEEDS; i++) {
        char *from = path_join("/bin", NEEDS[i]), *to = path_join(bin, NEEDS[i]);
        if (fs_exists(from)) CHECK(symlink(from, to) == 0);
        free(from);
        free(to);
    }
    setenv("PATH", bin, 1);
    slot.images = 1;
    test_kept_files();
    test_types();
    test_images();
    test_tool_pictures();
    test_pdf();
    test_notebook();
    test_other();
    test_refusals();
    tr_free(&last);
    j_free(slot.blocks);
    setenv("PATH", "/usr/bin:/bin", 1);
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -r '%s'", dir);
    if (system(cmd) != 0) fails++;
    if (fails) { fprintf(stderr, "test_media: %d failure(s)\n", fails); return 1; }
    printf("test_media: ok\n");
    return 0;
}
