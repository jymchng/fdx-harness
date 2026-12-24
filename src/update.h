#ifndef FDX_UPDATE_H
#define FDX_UPDATE_H

#include <stddef.h>

#define UPDATE_TAG_MAX 64
#define UPDATE_ASSET_MAX 128
#define UPDATE_URL_MAX 1024

typedef struct {
    char tag[UPDATE_TAG_MAX];
    char version[UPDATE_TAG_MAX];
    char asset[UPDATE_ASSET_MAX];
    char url[UPDATE_URL_MAX];
} UpdateRelease;

typedef enum {
    UPDATE_UP_TO_DATE = 0,
    UPDATE_AVAILABLE = 1,
    UPDATE_DOWNGRADE = 2,
} UpdateDecision;

/* Numeric dotted-version compare (a leading v is ignored). */
int update_semver_cmp(const char *a, const char *b);

/* Decides whether to update, allowing a downgrade only when forced. */
UpdateDecision update_decide(const char *current, const char *available, int force);

/* One-line JSON for `update --check --json`. */
int update_check_json(const char *current, const char *available, int update_available,
                      char *out, size_t n);

/* Reads one GitHub release. 0 = it has fdx-<os>-<arch>.tar.gz and SHA256SUMS,
 * both fully uploaded; 1 = it lacks one of them (out->tag and out->version are
 * set, err says which release); -1 = not a release. */
int update_parse_release(const char *json, const char *os, const char *arch,
                         UpdateRelease *out, char *err, size_t errn);

/* The same from a list of releases: the highest version that has both files,
 * drafts and pre-releases left out. 1 = none has. */
int update_pick_release(const char *json, const char *os, const char *arch,
                        UpdateRelease *out, char *err, size_t errn);

/* Finds the hex digest for an asset in a SHA256SUMS body. */
int update_checksum_for(const char *sums, const char *asset, char *hex, size_t n);

/* Lower-case SHA-256 of a buffer or file, as 64 hex characters + NUL. */
void update_sha256_hex(const void *data, size_t len, char *out);
int update_sha256_file(const char *path, char *out);

/* `fdx update [...]`. Returns a process exit code. */
int update_cli(int argc, char **argv, const char *current_version, const char *auto_mode);

#endif
