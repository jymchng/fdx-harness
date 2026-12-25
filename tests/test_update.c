/* fdx - tests/test_update.c: pure self-update helpers */
#include "../src/sha256.h"
#include "../src/update.h"
#include "../src/util.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static const char *RELEASE =
    "{\"tag_name\":\"v4.0.10\",\"assets\":["
    "{\"name\":\"fdx-darwin-arm64.tar.gz\",\"browser_download_url\":\"https://example.test/darwin-arm64\"},"
    "{\"name\":\"fdx-linux-x64.tar.gz\",\"browser_download_url\":\"https://example.test/linux-x64\"},"
    "{\"name\":\"fdx-linux-arm64.tar.gz\",\"browser_download_url\":\"https://example.test/linux-arm64\"},"
    "{\"name\":\"SHA256SUMS\",\"browser_download_url\":\"https://example.test/SHA256SUMS\"}]}";

#define FILE_(name, more) "{\"name\":\"" name "\",\"browser_download_url\":\"https://example.test/" name "\"" more "}"
#define MAC "fdx-darwin-arm64.tar.gz"

int main(void) {
    /* semver ordering and normalization */
    CHECK(update_semver_cmp("4.0.9", "4.0.10") < 0);
    CHECK(update_semver_cmp("v4.0.4", "4.0.4") == 0);
    CHECK(update_semver_cmp("4.1.0", "4.0.99") > 0);
    CHECK(update_semver_cmp("4.0.0-rc1", "4.0.0") < 0);
    CHECK(update_semver_cmp("5", "4.9.9") > 0);

    /* decision, including the downgrade guard */
    CHECK(update_decide("4.0.4", "4.0.4", 0) == UPDATE_UP_TO_DATE);
    CHECK(update_decide("4.0.4", "4.0.5", 0) == UPDATE_AVAILABLE);
    CHECK(update_decide("4.0.5", "4.0.4", 0) == UPDATE_UP_TO_DATE);
    CHECK(update_decide("4.0.5", "4.0.4", 1) == UPDATE_DOWNGRADE);
    CHECK(update_decide("4.0.4", "4.0.4", 1) == UPDATE_AVAILABLE);

    /* platform asset selection */
    UpdateRelease rel;
    char err[128];
    CHECK(update_parse_release(RELEASE, "linux", "x64", &rel, err, sizeof err) == 0);
    CHECK(strcmp(rel.tag, "v4.0.10") == 0);
    CHECK(strcmp(rel.version, "4.0.10") == 0);
    CHECK(strcmp(rel.asset, "fdx-linux-x64.tar.gz") == 0);
    CHECK(strcmp(rel.url, "https://example.test/linux-x64") == 0);
    CHECK(update_parse_release(RELEASE, "linux", "x64", &rel, err, sizeof err) == 0);
    CHECK(update_parse_release(RELEASE, "windows", "x64", &rel, err, sizeof err) != 0);
    CHECK(update_parse_release("{\"tag_name\":\"bad tag\",\"assets\":[]}", "linux", "x64", &rel, err, sizeof err) != 0);

    CHECK(update_parse_release("[]", "linux", "x64", &rel, err, sizeof err) == -1);

    /* a release without the file, without checksums, or with one of them
     * still being uploaded: said, and the tag is known all the same */
    CHECK(update_parse_release("{\"tag_name\":\"v5.0.1\",\"assets\":[]}", "darwin", "arm64", &rel, err, sizeof err) == 1);
    CHECK(strcmp(rel.version, "5.0.1") == 0 && strstr(err, "v5.0.1") != NULL);
    CHECK(update_parse_release("{\"tag_name\":\"v5.0.1\",\"assets\":[" FILE_(MAC, "") "]}",
                               "darwin", "arm64", &rel, err, sizeof err) == 1);
    CHECK(update_parse_release("{\"tag_name\":\"v5.0.1\",\"assets\":[" FILE_(MAC, ",\"state\":\"starter\"") ","
                               FILE_("SHA256SUMS", ",\"state\":\"uploaded\"") "]}",
                               "darwin", "arm64", &rel, err, sizeof err) == 1);

    /* the highest version that has both, whatever the order of the list */
#define BOTH "\"assets\":[" FILE_(MAC, "") "," FILE_("SHA256SUMS", "") "]}"
    const char *list =
        "[{\"tag_name\":\"v4.0.13\",\"draft\":true," BOTH ","
        "{\"tag_name\":\"v4.0.12\",\"prerelease\":true," BOTH ","
        "{\"tag_name\":\"v4.0.11\",\"assets\":[" FILE_("SHA256SUMS", "") "]},"
        "{\"tag_name\":\"v4.0.9\"," BOTH ",7,{\"tag_name\":\"v4.0.10\"," BOTH "]";
    CHECK(update_pick_release(list, "darwin", "arm64", &rel, err, sizeof err) == 0);
    CHECK(strcmp(rel.tag, "v4.0.10") == 0);
    CHECK(update_pick_release(list, "linux", "x64", &rel, err, sizeof err) == 1);
    CHECK(strstr(err, "linux-x64") != NULL);
    CHECK(update_pick_release("{}", "linux", "x64", &rel, err, sizeof err) == -1);
    CHECK(update_pick_release("[{", "linux", "x64", &rel, err, sizeof err) == -1);

    /* checksum line lookup */
    const char *sums =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  fdx-linux-x64.tar.gz\n"
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855 *fdx-darwin-arm64.tar.gz\n";
    char hex[65];
    CHECK(update_checksum_for(sums, "fdx-linux-x64.tar.gz", hex, sizeof hex) == 0);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    CHECK(update_checksum_for(sums, "fdx-darwin-arm64.tar.gz", hex, sizeof hex) == 0);
    CHECK(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
    CHECK(update_checksum_for(sums, "fdx-linux-arm64.tar.gz", hex, sizeof hex) != 0);
    CHECK(update_checksum_for("", "fdx-linux-x64.tar.gz", hex, sizeof hex) != 0);

    /* SHA-256 known vectors; the second is the mismatch case for the first */
    char sha[65];
    sha256_hex("", 0, sha);
    CHECK(strcmp(sha, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
    sha256_hex("abc", 3, sha);
    CHECK(strcmp(sha, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    CHECK(strcmp(sha, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") != 0);

    /* machine-readable check output */
    char out[256];
    CHECK(update_check_json("4.0.4", "4.0.5", 1, out, sizeof out) == 0);
    CHECK(strcmp(out, "{\"current\":\"4.0.4\",\"available\":\"4.0.5\",\"update_available\":true}") == 0);
    CHECK(update_check_json("4.0.4", "4.0.4", 0, out, sizeof out) == 0);
    CHECK(strcmp(out, "{\"current\":\"4.0.4\",\"available\":\"4.0.4\",\"update_available\":false}") == 0);
    CHECK(update_check_json("4.0.4", "4.0.5", 1, out, 8) != 0);

    if (fails == 0) printf("test_update: all checks passed\n");
    return fails ? 1 : 0;
}
