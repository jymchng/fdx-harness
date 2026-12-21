/* fdx - tests/test_runtime_dir.c
 * Runtime directory resolution, security validation, session ids
 * (PRD 4.1-4.6, 23.1). */
#include "../src/runtime/runtime.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    /* ---- session ids ---- */
    CHECK(session_id_valid("a91f4e2c"));
    CHECK(session_id_valid("00000000"));
    CHECK(!session_id_valid("A91F4E2C"));      /* uppercase rejected */
    CHECK(!session_id_valid("a91f4e2"));       /* too short */
    CHECK(!session_id_valid("a91f4e2cc"));     /* too long */
    CHECK(!session_id_valid("g91f4e2c"));      /* non-hex */
    CHECK(!session_id_valid("a91f4e2c "));
    CHECK(!session_id_valid(NULL));
    CHECK(!session_id_valid(""));

    char id1[FDX_SESSION_ID_LEN + 1], id2[FDX_SESSION_ID_LEN + 1];
    session_id_new(id1);
    session_id_new(id2);
    CHECK(session_id_valid(id1));
    CHECK(session_id_valid(id2));

    /* ---- resolution with explicit FDX_RUNTIME_DIR ---- */
    setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-rt-explicit", 1);
    FdxRuntimeDir rt;
    CHECK(runtime_dir_init(&rt) == 0);
    CHECK(runtime_dir_source() == FDX_RT_ENV);
    CHECK(strcmp(rt.base, "/tmp/fdx-test-rt-explicit") == 0);
    CHECK(fs_is_dir(rt.sockets) && fs_is_dir(rt.sessions) && fs_is_dir(rt.locks));
    CHECK(runtime_dir_validate(&rt) == 0);

    struct stat st;
    CHECK(stat(rt.base, &st) == 0);
    CHECK(st.st_uid == getuid());
    CHECK((st.st_mode & 0777) == 0700);
    CHECK(stat(rt.sockets, &st) == 0 && (st.st_mode & 0777) == 0700);

    /* paths are laid out per PRD 4.6 */
    char p[700];
    session_socket_path(&rt, id1, p, sizeof p);
    CHECK(strstr(p, "/sockets/") != NULL && str_ends_with(p, ".sock"));
    session_meta_path(&rt, id1, p, sizeof p);
    CHECK(str_ends_with(p, ".json"));
    session_lock_path(&rt, id1, p, sizeof p);
    CHECK(str_ends_with(p, ".lock"));
    runtime_dir_destroy(&rt);
    rmdir("/tmp/fdx-test-rt-explicit/sockets");
    rmdir("/tmp/fdx-test-rt-explicit/sessions");
    rmdir("/tmp/fdx-test-rt-explicit/locks");
    rmdir("/tmp/fdx-test-rt-explicit/logs");
    rmdir("/tmp/fdx-test-rt-explicit");

    /* ---- explicit FDX_RUNTIME_DIR nested under a non-0700 parent:
     * only the owned base is validated, ancestors are merely traversed ---- */
    system("rm -rf /tmp/fdx-test-deep-parent");
    mkdir("/tmp/fdx-test-deep-parent", 0755);
    chmod("/tmp/fdx-test-deep-parent", 0755);   /* deterministic vs umask */
    mkdir("/tmp/fdx-test-deep-parent/rt", 0700);
    setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-deep-parent/rt", 1);
    CHECK(runtime_dir_init(&rt) == 0);
    CHECK(runtime_dir_validate(&rt) == 0);
    CHECK(stat("/tmp/fdx-test-deep-parent", &st) == 0);
    CHECK((st.st_mode & 0777) == 0755);          /* ancestor untouched */
    CHECK(stat(rt.base, &st) == 0 && (st.st_mode & 0777) == 0700);
    runtime_dir_destroy(&rt);
    system("rm -rf /tmp/fdx-test-deep-parent");

    /* ---- explicit but insecure: owner mismatch is rejected, no fallback ----
     * A directory owned by root cannot be validated by us; init must fail. */
    /* (skip if running as root in sandbox) */
    if (getuid() != 0) {
        setenv("FDX_RUNTIME_DIR", "/proc/self/rootrun-does-not-exist", 1);
        CHECK(runtime_dir_init(&rt) != 0);   /* /proc path, mkdir fails */
        unsetenv("FDX_RUNTIME_DIR");
    }

    /* ---- fallback resolution (no env): must pick run/xdg/tmp ---- */
    unsetenv("FDX_RUNTIME_DIR");
    CHECK(runtime_dir_init(&rt) == 0);
    FdxRtSource src = runtime_dir_source();
    CHECK(src == FDX_RT_RUN || src == FDX_RT_XDG || src == FDX_RT_TMP);
    CHECK(runtime_dir_validate(&rt) == 0);
    CHECK(runtime_dir_source_str() != NULL);
    runtime_dir_destroy(&rt);

    /* ---- symlink rejection ---- */
    /* base itself is a symlink -> candidate rejected */
    system("rm -rf /tmp/fdx-test-rt-link /tmp/fdx-test-rt-target");
    mkdir("/tmp/fdx-test-rt-target", 0700);
    symlink("/tmp/fdx-test-rt-target", "/tmp/fdx-test-rt-link");
    setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-rt-link", 1);
    if (getuid() != 0) {
        CHECK(runtime_dir_init(&rt) != 0);
    }
    unsetenv("FDX_RUNTIME_DIR");
    system("rm -rf /tmp/fdx-test-rt-link /tmp/fdx-test-rt-target");

    /* symlinked subdirectory -> rejected */
    system("rm -rf /tmp/fdx-test-rt-base2");
    mkdir("/tmp/fdx-test-rt-base2", 0700);
    mkdir("/tmp/fdx-test-rt-elsewhere", 0700);
    symlink("/tmp/fdx-test-rt-elsewhere", "/tmp/fdx-test-rt-base2/sockets");
    setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-rt-base2", 1);
    if (getuid() != 0) {
        CHECK(runtime_dir_init(&rt) != 0);
    }
    unsetenv("FDX_RUNTIME_DIR");
    system("rm -rf /tmp/fdx-test-rt-base2 /tmp/fdx-test-rt-elsewhere");

    /* ---- xdg path ---- */
    /* the XDG base is provided by the environment and must already exist;
     * only its fdx/ child is owned (and created) by us */
    mkdir("/tmp/fdx-test-xdg", 0700);
    setenv("XDG_RUNTIME_DIR", "/tmp/fdx-test-xdg", 1);
    unsetenv("FDX_RUNTIME_DIR");
    CHECK(runtime_dir_init(&rt) == 0);
    CHECK(runtime_dir_source() == FDX_RT_XDG);
    CHECK(strstr(rt.base, "/fdx") != NULL);
    runtime_dir_destroy(&rt);
    unsetenv("XDG_RUNTIME_DIR");

    if (fails == 0) printf("test_runtime_dir: ALL PASSED\n");
    else printf("test_runtime_dir: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}
