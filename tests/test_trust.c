/* fdx - tests/test_trust.c
 *
 * Per-directory workspace trust: absent file trusts nothing, grant/revoke are
 * remembered by canonical path, the list is sorted and idempotent, and a
 * corrupted sidecar fails closed (untrusted) but can be rewritten.
 */
#include "../src/trust.h"
#include "../src/util.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
static void put(const char *path, const char *fmt, const char *dir) {
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, fmt, dir, dir);
    fclose(f);
}
static int has(const char *path, const char *text) {
    char buf[4096] = "";
    FILE *f = fopen(path, "r");
    if (f) { buf[fread(buf, 1, sizeof buf - 1, f)] = 0; fclose(f); }
    return strstr(buf, text) != NULL;
}
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    char path[256], dirA[256], dirB[256];
    snprintf(path, sizeof path, "/tmp/fdx-test-trust-%ld.json", (long)getpid());
    snprintf(dirA, sizeof dirA, "/tmp/fdx-test-trust-a-%ld", (long)getpid());
    snprintf(dirB, sizeof dirB, "/tmp/fdx-test-trust-b-%ld", (long)getpid());
    setenv("FDX_TRUST_FILE", path, 1);
    unlink(path);
    rmdir(dirA); rmdir(dirB);
    mkdir(dirA, 0700);
    mkdir(dirB, 0700);

    /* the store keeps resolved paths, and macOS has /tmp as a link */
    char real[PATH_MAX];
    if (realpath(dirA, real)) snprintf(dirA, sizeof dirA, "%.255s", real);
    if (realpath(dirB, real)) snprintf(dirB, sizeof dirB, "%.255s", real);

    CHECK(trust_is_trusted(dirA) == 0);
    CHECK(trust_set(dirA, 1) == 0);
    CHECK(trust_is_trusted(dirA) == 1);
    CHECK(trust_set(dirA, 1) == 0);                /* idempotent */
    CHECK(trust_set(dirB, 1) == 0);

    char **paths = NULL;
    size_t n = 0;
    CHECK(trust_list(&paths, &n) == 2);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(strcmp(paths[0], dirA) == 0);         /* sorted */
        CHECK(strcmp(paths[1], dirB) == 0);
    }
    for (size_t i = 0; i < n; i++) free(paths[i]);
    free(paths);

    CHECK(trust_set(dirA, 0) == 0);
    CHECK(trust_is_trusted(dirA) == 0);
    CHECK(trust_is_trusted(dirB) == 1);
    CHECK(trust_set(dirA, 0) == 0);                /* revoking twice is a no-op */

    /* A broken sidecar trusts nothing, and the next grant repairs it. */
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) { fputs("{not json", f); fclose(f); }
    CHECK(trust_is_trusted(dirB) == 0);
    CHECK(trust_set(dirB, 1) == 0);
    CHECK(trust_is_trusted(dirB) == 1);

    CHECK(trust_clear() == 0);
    CHECK(trust_list(&paths, &n) == 0);
    CHECK(n == 0);
    CHECK(trust_is_trusted(dirB) == 0);

    /* A directory that does not exist is never trusted and cannot be added. */
    char missing[256];
    snprintf(missing, sizeof missing, "/tmp/fdx-test-trust-missing-%ld", (long)getpid());
    rmdir(missing);
    CHECK(trust_is_trusted(missing) == 0);
    CHECK(trust_set(missing, 1) != 0);

    /* Nested projects: a trusted parent is reported but never inherited;
     * trusting the child is an explicit opt-in that survives revoking the
     * parent. */
    char child[300], ancestor[300];
    snprintf(child, sizeof child, "%s/child", dirA);
    rmdir(child);
    mkdir(child, 0700);
    CHECK(trust_set(dirA, 1) == 0);
    CHECK(trust_is_trusted(child) == 0);
    CHECK(trust_parent_trusted(child, ancestor, sizeof ancestor) == 1);
    CHECK(strcmp(ancestor, dirA) == 0);
    CHECK(trust_set(child, 1) == 0);
    CHECK(trust_is_trusted(child) == 1);
    CHECK(trust_set(dirA, 0) == 0);
    CHECK(trust_is_trusted(child) == 1);
    rmdir(child);

    /* A file from before trust covered hooks: trusted, and nobody was asked. */
    put(path, "{\"version\":1,\"trusted\":[\"%s\"]}", dirA);
    CHECK(trust_is_trusted(dirA) == 1);
    CHECK(trust_hooks(dirA) == TRUST_HOOKS_NOT_ASKED);
    CHECK(trust_answer(dirA, TRUST_HOOKS, 0) == 0);                       /* "no" is kept too */
    CHECK(trust_is_trusted(dirA) == 1 && trust_hooks(dirA) == TRUST_HOOKS_OFF);
    CHECK(trust_claude(dirA) == TRUST_HOOKS_NOT_ASKED);         /* the question did not name it */
    CHECK(!strcmp(trust_kept_off(dirA), "its hooks"));
    CHECK(trust_answer(dirA, TRUST_CLAUDE, 1) == 0);
    CHECK(trust_claude(dirA) == TRUST_HOOKS_ON && trust_hooks(dirA) == TRUST_HOOKS_OFF);
    CHECK(trust_answer(dirA, TRUST_CLAUDE, 0) == 0 && trust_claude(dirA) == TRUST_HOOKS_OFF);
    CHECK(trust_set(dirA, 1) == 0);                             /* a new grant covers them */
    CHECK(trust_claude(dirA) == TRUST_HOOKS_ON && !trust_kept_off(dirA));
    CHECK(trust_hooks(dirA) == TRUST_HOOKS_ON);
    CHECK(trust_hooks(dirB) == TRUST_HOOKS_NOT_ASKED);
    CHECK(trust_answer(dirB, TRUST_HOOKS, 1) != 0 && trust_is_trusted(dirB) == 0);
    /* An older fdx reads "trusted" as a list of texts: it keeps that form. */
    char want[600];
    snprintf(want, sizeof want, "\"trusted\":[\"%s\"]", dirA);
    CHECK(has(path, want) && has(path, "\"version\":1"));
    CHECK(trust_set(dirA, 0) == 0 && trust_set(dirB, 1) == 0);
    CHECK(trust_hooks(dirA) == TRUST_HOOKS_NOT_ASKED);
    CHECK(trust_refused(dirA) == 1 && trust_refused(dirB) == 0);    /* the no is kept, until the next grant */
    CHECK(trust_set(dirA, 1) == 0 && trust_refused(dirA) == 0);
    CHECK(trust_set(dirB, 0) == 0 && trust_refused(dirB) == 1 && trust_clear() == 0 && trust_refused(dirB) == 0);
    /* on the list of hooks alone is nothing, and what a later fdx writes stays */
    put(path, "{\"version\":1,\"trusted\":[],\"hooks\":[\"%s\"],\"later\":{\"a\":\"%s\"}}", dirA);
    CHECK(trust_hooks(dirA) == TRUST_HOOKS_NOT_ASKED && trust_is_trusted(dirA) == 0);
    CHECK(trust_set(dirB, 1) == 0 && has(path, "\"later\""));

    /* fdx purge: a yes is forgotten, a no stays, also to a part */
    put(path, "{\"version\":1,\"trusted\":[\"%s\"],\"claude\":[\"%s\"]}", dirA);
    CHECK(trust_forget(dirA, 0) == 1 && trust_is_trusted(dirA) == 1);
    CHECK(trust_forget(dirA, 1) == 1 && trust_is_trusted(dirA) == 0 && trust_refused(dirA) == 0);
    CHECK(trust_forget(dirA, 1) == 0);
    put(path, "{\"version\":1,\"trusted\":[\"%s\"],\"hooksOff\":[\"%s\"]}", dirA);
    CHECK(trust_forget(dirA, 1) == 0 && trust_hooks(dirA) == TRUST_HOOKS_OFF);

    unlink(path);
    rmdir(dirA); rmdir(dirB);
    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("test_trust: all checks passed\n");
    return 0;
}
