/* fdx - tests/test_registry.c
 * Session metadata round-trip + atomicity + corruption rejection,
 * lock semantics, discovery + stale detection (PRD 4.6, 6.3, 6.4, 21.3, 23.1). */
#include "../src/runtime/runtime.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static void write_file_raw(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (f) { fputs(content, f); fclose(f); }
}

int main(void) {
    setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-registry", 1);
    system("rm -rf /tmp/fdx-test-registry");
    FdxRuntimeDir rt;
    CHECK(runtime_dir_init(&rt) == 0);

    const char *ID = "a91f4e2c";

    /* ---- metadata round trip ---- */
    FdxSessionMeta m;
    meta_defaults(&m);
    snprintf(m.id, sizeof m.id, "%s", ID);
    snprintf(m.project_path, sizeof m.project_path, "%s", "/home/user/projects/api");
    snprintf(m.task, sizeof m.task, "%s", "Build authentication \"module\"\nline2");
    m.pid = 12345;
    m.created_at = 1700000000;
    m.last_active = 1700000100;
    snprintf(m.status, sizeof m.status, "%s", "READY");
    CHECK(meta_write(&rt, &m) == 0);

    FdxSessionMeta r;
    CHECK(meta_read(&rt, ID, &r) == 0);
    CHECK(strcmp(r.id, ID) == 0);
    CHECK(strcmp(r.project_path, "/home/user/projects/api") == 0);
    CHECK(strcmp(r.task, "Build authentication \"module\"\nline2") == 0);
    CHECK(r.pid == 12345);
    CHECK(r.created_at == 1700000000);
    CHECK(strcmp(r.status, "READY") == 0);

    /* a number that is no process id must not become -1, which means "all" */
    {
        static const char *const pids[] = { "-1", "0", "1", "1e30", "4294967295", "\"7\"" };
        char path[700], text[200];
        session_meta_path(&rt, ID, path, sizeof path);
        for (size_t i = 0; i < sizeof pids / sizeof pids[0]; i++) {
            snprintf(text, sizeof text, "{\"version\":1,\"id\":\"%s\",\"protocol_version\":1,\"pid\":%s}", ID, pids[i]);
            write_file_raw(path, text);
            CHECK(meta_read(&rt, ID, &r) == 0);
            CHECK(r.pid == 0);
        }
    }
    /* id mismatch in file content -> invalid */
    {
        char path[700];
        session_meta_path(&rt, ID, path, sizeof path);
        write_file_raw(path, "{\"version\":1,\"id\":\"ffffffff\",\"pid\":1}");
        CHECK(meta_read(&rt, ID, &r) == -2);
    }
    /* corrupt JSON -> invalid (discovery must survive, PRD 23.5) */
    {
        char path[700];
        session_meta_path(&rt, ID, path, sizeof path);
        write_file_raw(path, "{{{ not json ]]");
        CHECK(meta_read(&rt, ID, &r) == -2);
        write_file_raw(path, "{\"version\":1,\"id\":\"a91f4e2c\",\"pid\":12");
        CHECK(meta_read(&rt, ID, &r) == -2);
        write_file_raw(path, "");
        CHECK(meta_read(&rt, ID, &r) == -2);
    }
    /* bad protocol version -> invalid */
    {
        char path[700];
        session_meta_path(&rt, ID, path, sizeof path);
        write_file_raw(path, "{\"version\":1,\"id\":\"a91f4e2c\",\"protocol_version\":9}");
        CHECK(meta_read(&rt, ID, &r) == -2);
    }

    /* ---- atomic replacement leaves no partial files ---- */
    meta_defaults(&m);
    snprintf(m.id, sizeof m.id, "%s", ID);
    snprintf(m.status, sizeof m.status, "STOPPING");
    CHECK(meta_write(&rt, &m) == 0);
    {
        size_t n = 0;
        char **list = fs_list_dir(rt.sessions, &n);
        int leftovers = 0;
        for (size_t i = 0; i < n; i++)
            if (strstr(list[i], ".tmp")) leftovers++;
        fs_free_list(list, n);
        CHECK(leftovers == 0);
    }
    meta_remove(&rt, ID);
    CHECK(meta_read(&rt, ID, &r) == -1);

    /* ---- manager lock ---- */
    FdxManagerLock lk;
    CHECK(manager_lock_acquire(&rt, &lk) == 0);
    FdxManagerLock lk2;
    CHECK(manager_lock_acquire(&rt, &lk2) != 0);   /* second acquire fails */
    manager_lock_release(&lk);
    CHECK(manager_lock_acquire(&rt, &lk2) == 0);   /* after release it works */
    manager_lock_release(&lk2);

    /* ---- session lock + owner-dead detection ---- */
    int sfd = session_lock_acquire(&rt, ID);
    CHECK(sfd >= 0);
    CHECK(session_lock_acquire(&rt, ID) == -1);    /* already held */
    CHECK(session_lock_owner_dead(&rt, ID) == 0);  /* held -> alive */
    session_lock_release(sfd);
    CHECK(session_lock_owner_dead(&rt, ID) == 1);  /* unheld -> owner dead */
    CHECK(session_lock_acquire(&rt, "zzzzzzzz") == -1);   /* invalid id */

    /* ---- process liveness PID-reuse guard ---- */
    CHECK(process_is_fdx_session(1) == 0);         /* init is not fdx-session */
    CHECK(process_is_fdx_session(getpid()) == 0);  /* this test binary is not */
    CHECK(process_is_fdx_session(-3) == 0);
    /* a real fdx-session is verified in test_sessions (needs the binary) */

    /* ---- discovery on empty runtime ---- */
    FdxDiscoveryEntry *ents = NULL;
    size_t n = 0;
    CHECK(discovery_scan(&rt, &ents, &n) == 0);
    CHECK(n == 0);
    CHECK(discovery_cleanup_stale(&rt) == 0);

    /* ---- stale metadata without socket/lock is cleaned ---- */
    meta_defaults(&m);
    snprintf(m.id, sizeof m.id, "%s", "b82e1d7a");
    m.pid = 999999;                                /* not running */
    snprintf(m.status, sizeof m.status, "READY");
    CHECK(meta_write(&rt, &m) == 0);
    CHECK(discovery_cleanup_stale(&rt) == 0);
    CHECK(meta_read(&rt, "b82e1d7a", &r) == -1);   /* removed */

    /* ---- corrupt metadata + stale socket cleanup ---- */
    char sp[700], mp[700], lp[700];
    session_socket_path(&rt, "c73d9f10", sp, sizeof sp);
    session_meta_path(&rt, "c73d9f10", mp, sizeof mp);
    session_lock_path(&rt, "c73d9f10", lp, sizeof lp);
    write_file_raw(mp, "garbage{{{");
    FILE *sf = fopen(sp, "wb");   /* dummy socket file (no listener) */
    if (sf) fclose(sf);
    CHECK(discovery_cleanup_stale(&rt) == 0);
    CHECK(fs_exists(sp) == 0);      /* stale socket removed */
    CHECK(fs_exists(mp) == 0);      /* stale metadata removed */
    CHECK(fs_exists(lp) == 0);      /* stale lock removed */

    /* ---- registry index ---- */
    char *ids[2] = { (char *)"a91f4e2c", (char *)"b82e1d7a" };
    CHECK(registry_write(&rt, ids, 2) == 0);
    char regpath[700];
    snprintf(regpath, sizeof regpath, "%s/registry.json", rt.base);
    char *data = NULL; size_t dlen = 0;
    CHECK(fs_read_file(regpath, &data, &dlen) == 0);
    CHECK(strstr(data, "a91f4e2c") != NULL);
    free(data);
    /* corrupted registry must not break anything else */
    write_file_raw(regpath, "corrupt!!");
    CHECK(discovery_scan(&rt, &ents, &n) == 0);
    CHECK(n == 0);

    system("rm -rf /tmp/fdx-test-registry");
    if (fails == 0) printf("test_registry: ALL PASSED\n");
    else printf("test_registry: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}
