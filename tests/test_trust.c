/* fdx - tests/test_trust.c
 *
 * Per-directory workspace trust: absent file trusts nothing, grant/revoke are
 * remembered by canonical path, the list is sorted and idempotent, and a
 * corrupted sidecar fails closed (untrusted) but can be rewritten.
 */
#include "../src/trust.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    char path[256];
    snprintf(path, sizeof path, "/tmp/fdx-test-trust-%ld.json", (long)getpid());
    setenv("FDX_TRUST_FILE", path, 1);
    unlink(path);

    CHECK(trust_is_trusted("/tmp") == 0);
    CHECK(trust_set("/tmp", 1) == 0);
    CHECK(trust_is_trusted("/tmp") == 1);
    CHECK(trust_set("/tmp", 1) == 0);              /* idempotent */
    CHECK(trust_set("/data", 1) == 0);

    char **paths = NULL;
    size_t n = 0;
    CHECK(trust_list(&paths, &n) == 2);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(strcmp(paths[0], "/data") == 0);      /* sorted */
        CHECK(strcmp(paths[1], "/tmp") == 0);
    }
    for (size_t i = 0; i < n; i++) free(paths[i]);
    free(paths);

    CHECK(trust_set("/tmp", 0) == 0);
    CHECK(trust_is_trusted("/tmp") == 0);
    CHECK(trust_is_trusted("/data") == 1);
    CHECK(trust_set("/tmp", 0) == 0);              /* revoking twice is a no-op */

    /* A broken sidecar trusts nothing, and the next grant repairs it. */
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) { fputs("{not json", f); fclose(f); }
    CHECK(trust_is_trusted("/data") == 0);
    CHECK(trust_set("/data", 1) == 0);
    CHECK(trust_is_trusted("/data") == 1);

    CHECK(trust_clear() == 0);
    CHECK(trust_list(&paths, &n) == 0);
    CHECK(n == 0);
    CHECK(trust_is_trusted("/data") == 0);

    unlink(path);
    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("test_trust: all checks passed\n");
    return 0;
}
