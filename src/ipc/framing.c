/* fdx - framing.c: length-prefixed message framing (PRD 8.1).
 *
 *   [4-byte unsigned length, network byte order][payload bytes]
 *
 * SOCK_STREAM does not preserve message boundaries: the reader accumulates
 * raw bytes and only emits a payload when the full frame (header + body)
 * has arrived. Oversized or invalid frames are protocol errors. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ipc.h"
#include "../log.h"

#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <poll.h>
#include <unistd.h>

#define FDX_SEND_STALL_MS 5000

void fr_init(FdxFrameReader *fr) { sb_init(&fr->buf); }
void fr_free(FdxFrameReader *fr) { sb_free(&fr->buf); }
void fr_reset(FdxFrameReader *fr) { sb_clear(&fr->buf); }

static uint32_t be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

void fr_encode(Sb *sb, const char *payload, size_t len) {
    unsigned char hdr[4] = {
        (unsigned char)((len >> 24) & 0xff),
        (unsigned char)((len >> 16) & 0xff),
        (unsigned char)((len >> 8) & 0xff),
        (unsigned char)(len & 0xff)
    };
    sb_addn(sb, (const char *)hdr, 4);
    sb_addn(sb, payload, len);
}

int fr_feed(FdxFrameReader *fr, const char *data, size_t n,
            char **out, size_t *outlen, size_t max_msg) {
    *out = NULL;
    *outlen = 0;
    if (n) sb_addn(&fr->buf, data, n);

    Sb *b = &fr->buf;
    if (b->len < FDX_FRAME_HEADER) return 0;

    uint32_t declared = be32((const unsigned char *)b->s);
    if (declared > max_msg) {
        log_msg(LOG_WARN, "framing: oversized frame %u > %zu", declared, max_msg);
        return -1;
    }
    if (b->len < FDX_FRAME_HEADER + (size_t)declared) return 0;

    size_t total = FDX_FRAME_HEADER + (size_t)declared;
    char *payload = xmalloc(declared + 1);
    memcpy(payload, b->s + FDX_FRAME_HEADER, declared);
    payload[declared] = 0;                     /* NUL-terminate for JSON */

    /* shift remaining bytes */
    size_t rest = b->len - total;
    if (rest > 0) memmove(b->s, b->s + total, rest);
    b->len = rest;
    if (b->s) b->s[b->len] = 0;

    *out = payload;
    *outlen = declared;
    return 1;
}

/* The socket is full (a large frame): wait for the other side to read. */
static int writable_again(int fd) {
    if (errno != EAGAIN && errno != EWOULDBLOCK) return 0;
    struct pollfd p = { fd, POLLOUT, 0 };
    int rc;
    do rc = poll(&p, 1, FDX_SEND_STALL_MS); while (rc < 0 && errno == EINTR);
    return rc > 0;
}

int fr_send_frame(int fd, const char *payload, size_t len, size_t max_msg) {
    if (len > max_msg) return -1;
    unsigned char hdr[4] = {
        (unsigned char)((len >> 24) & 0xff),
        (unsigned char)((len >> 16) & 0xff),
        (unsigned char)((len >> 8) & 0xff),
        (unsigned char)(len & 0xff)
    };
    size_t off = 0;
    size_t hlen = 4;
    /* header then body with full partial-write handling (PRD 8.1) */
    while (off < hlen) {
        ssize_t w = write(fd, hdr + off, hlen - off);
        if (w < 0) {
            if (errno == EINTR || writable_again(fd)) continue;
            return -1;
        }
        off += (size_t)w;
    }
    off = 0;
    while (off < len) {
        ssize_t w = write(fd, payload + off, len - off);
        if (w < 0) {
            if (errno == EINTR || writable_again(fd)) continue;
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}
