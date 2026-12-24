/* fdx - fuzz_keys.c: bytes of the terminal to keys, and the keys into the
 * editor. The first byte sets how the input is cut into reads. */
#define KEY_GRACE_MS 0                        /* do not wait for the rest of a sequence */
#include "../../src/term.c"
#include "fuzz.h"
#include "../../src/input.h"
#include "../../src/text.h"

const char *const fuzz_tokens[] = {
    "\033", "\033[", "\033[200~", "\033[201~", "\033[<0;10;5M", "\033[<0;10;5m", "\033[<35;", "\033[A", "\033[1;3A",
    "\033[27;2;13~", "\033[13;2u", "\033OA", "\r", "\n", "\033\r", "\177", "\001", "\013", "\031", "\xE2\x82\xAC",
    "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9", "\xCC\x81", "\xC2", "\xF0\x9F", "!ls ", "/help", "@a", NULL
};

static void check(const Editor *e) {
    REQUIRE(e->cur <= e->buf.len);
    REQUIRE(!e->buf.len || strlen(e->buf.s) == e->buf.len);
}

static void fuzz_one(const char *data, size_t n) {
    static int in = -1;
    if (in < 0) {
        int fd[2];
        REQUIRE(pipe(fd) == 0 && dup2(fd[0], 0) == 0);
        close(fd[0]);
        in = fd[1];
    }
    if (!n) return;
    size_t step = (size_t)(unsigned char)data[0] * 4 + 1;
    if (n > 4096) n = 4096;
    Editor e;
    ed_init(&e);
    static const char tail[] = "\033[201~\033[M";      /* no paste stays open for the next input */
    for (size_t at = 1; at < n + 1; at += step) {
        int last = at + step >= n + 1;
        size_t part = at < n ? (n - at < step ? n - at : step) : 0;
        if (part) REQUIRE(write(in, data + at, part) == (ssize_t)part);
        if (last) REQUIRE(write(in, tail, sizeof tail - 1) == (ssize_t)sizeof tail - 1);
        Key k;
        size_t keys = 0;
        while (term_read_key(&k, 0)) {
            REQUIRE(++keys <= part + term_pending() + sizeof tail + 64 * 4);
            if (k.code == K_PASTE) {
                size_t len = 0;
                const char *p = term_paste(&len);
                if (p && len) ed_insert(&e, p, len);
            } else ed_key(&e, k.code, k.cp);
            check(&e);
            /* cut and paste multiply the text: 3^n for n rounds of ^A^K^Y^Y^Y */
            if (e.buf.len > 1 << 16) { ed_free(&e); ed_init(&e); }
        }
    }
    REQUIRE(term_pending() == 0);             /* no key is left behind */
    if (e.buf.len) {
        size_t a = 0;
        int is_cmd = 0, kind = 0, job = 0;
        const char *arg = NULL;
        char name[64], value[192];
        (void)ed_shell_token(&e, &a, &is_cmd);
        (void)ed_send_kind(e.buf.s);
        (void)ed_shell_job_parse(e.buf.s, &kind, &job);
        if (ed_shell_builtin_parse(e.buf.s, &kind, &arg)) (void)ed_shell_export_parse(arg, name, sizeof name, value, sizeof value);
    }
    ed_free(&e);
}
