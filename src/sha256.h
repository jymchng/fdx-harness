/* fdx - sha256.h: SHA-256 (FIPS 180-4). */
#ifndef FDX_SHA256_H
#define FDX_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;
    unsigned char block[64];
    size_t used;
} Sha256;

void sha256_init(Sha256 *s);
void sha256_update(Sha256 *s, const void *data, size_t len);
void sha256_final(Sha256 *s, unsigned char out[32]);

/* Lower-case SHA-256 of a buffer or file, as 64 hex characters + NUL. */
void sha256_hex(const void *data, size_t len, char *out);
int sha256_file(const char *path, char *out);

#endif
