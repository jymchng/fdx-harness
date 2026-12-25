/* fdx - copyblocks.h: the parts of a reply that /copy offers one by one: code
 * blocks and block quotes. */
#ifndef FDX_COPYBLOCKS_H
#define FDX_COPYBLOCKS_H

#include <stddef.h>

typedef struct {
    char *text;         /* without the fence, or without the ">" */
    char lang[24];      /* of a code block, may be empty */
    int quote;
} CopyBlock;

/* The number of blocks in *out (malloc'd). */
size_t copy_blocks(const char *markdown, CopyBlock **out);
void   copy_blocks_free(CopyBlock *v, size_t n);

#endif
