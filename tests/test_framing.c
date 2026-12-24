/* fdx - tests/test_framing.c: length-prefix framing (PRD 8.1, 23.2):
 * partial reads, multiple buffered messages, oversized rejection. */
#include "../src/ipc/ipc.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

/* The other side: it begins to read when the sender's socket is long full. */
static void *read_late(void *arg) {
    int fd = *(int *)arg;
    size_t *total = xmalloc(sizeof *total);
    char buf[4096];
    ssize_t n;
    *total = 0;
    msleep(200);
    while ((n = read(fd, buf, sizeof buf)) > 0) *total += (size_t)n;
    return total;
}

/* A client's socket does not block. A frame larger than its buffer, which is
 * small on macOS, must wait for the reader and not be given up. */
static void test_small_socket_buffer(void) {
    enum { LEN = 300000 };
    int sv[2], small = 4096;
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof small) == 0);
    CHECK(fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL) | O_NONBLOCK) == 0);
    char *text = xmalloc(LEN);
    memset(text, 'x', LEN);
    pthread_t th;
    void *total = NULL;
    CHECK(pthread_create(&th, NULL, read_late, &sv[1]) == 0);
    CHECK(fr_send_frame(sv[0], text, LEN, LEN) == 0);
    close(sv[0]);
    pthread_join(th, &total);
    CHECK(total && *(size_t *)total == LEN + 4);
    free(total);
    free(text);
    close(sv[1]);
}

int main(void) {
    test_small_socket_buffer();
    /* encode + single feed */
    Sb sb; sb_init(&sb);
    fr_encode(&sb, "{\"x\":1}", 8);
    CHECK(sb.len == 12);
    FdxFrameReader fr;
    fr_init(&fr);
    char *out = NULL; size_t olen = 0;
    CHECK(fr_feed(&fr, sb.s, sb.len, &out, &olen, 1024) == 1);
    CHECK(olen == 8 && strcmp(out, "{\"x\":1}") == 0);
    free(out);
    CHECK(fr_feed(&fr, NULL, 0, &out, &olen, 1024) == 0);  /* drained */
    sb_free(&sb);

    /* partial delivery: one byte at a time */
    sb_init(&sb);
    fr_encode(&sb, "hello-frame-body", 16);
    fr_reset(&fr);
    int got = 0;
    for (size_t i = 0; i < sb.len; i++) {
        int rc = fr_feed(&fr, sb.s + i, 1, &out, &olen, 1024);
        if (rc == 1) { got++; CHECK(olen == 16 && strcmp(out, "hello-frame-body") == 0); free(out); }
        else CHECK(rc == 0);
    }
    CHECK(got == 1);
    sb_free(&sb);

    /* two frames in one write -> both extracted in order */
    sb_init(&sb);
    fr_encode(&sb, "AAAA", 4);
    fr_encode(&sb, "BBBBBB", 6);
    fr_reset(&fr);
    CHECK(fr_feed(&fr, sb.s, sb.len, &out, &olen, 1024) == 1);
    CHECK(olen == 4 && memcmp(out, "AAAA", 4) == 0); free(out);
    CHECK(fr_feed(&fr, NULL, 0, &out, &olen, 1024) == 1);
    CHECK(olen == 6 && memcmp(out, "BBBBBB", 6) == 0); free(out);
    sb_free(&sb);

    /* oversized frame is a protocol error (8 MiB cap, PRD 8.1) */
    {
        Sb big; sb_init(&big);
        fr_encode(&big, "x", 1);
        /* rewrite header to claim a huge length */
        big.s[0] = 0x00; big.s[1] = 0x10; big.s[2] = 0x00; big.s[3] = 0x00; /* 1 MiB */
        fr_reset(&fr);
        CHECK(fr_feed(&fr, big.s, big.len, &out, &olen, 1024) == -1);
        sb_free(&big);
    }

    /* max message size exactly at the limit passes */
    {
        Sb m; sb_init(&m);
        fr_encode(&m, "0123456789", 10);
        fr_reset(&fr);
        CHECK(fr_feed(&fr, m.s, m.len, &out, &olen, 10) == 1);
        CHECK(olen == 10);
        free(out);
        sb_free(&m);
    }

    /* split across feed boundaries mid-header and mid-body */
    {
        Sb m; sb_init(&m);
        fr_encode(&m, "abcdefgh", 8);
        fr_reset(&fr);
        int rc = fr_feed(&fr, m.s, 2, &out, &olen, 100);
        CHECK(rc == 0);
        rc = fr_feed(&fr, m.s + 2, 5, &out, &olen, 100);
        CHECK(rc == 0);
        rc = fr_feed(&fr, m.s + 7, m.len - 7, &out, &olen, 100);
        CHECK(rc == 1 && olen == 8 && strcmp(out, "abcdefgh") == 0);
        free(out);
        sb_free(&m);
    }

    fr_free(&fr);
    if (fails == 0) printf("test_framing: ALL PASSED\n");
    else printf("test_framing: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}
