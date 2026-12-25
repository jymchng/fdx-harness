#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "update.h"
#include "util.h"
#include "ipc/json.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <unistd.h>

/* ------------------------------------------------------------------ semver */

static int version_part(const char **p) {
    while (**p == 'v' || **p == 'V') (*p)++;
    long value = 0;
    while (isdigit((unsigned char)**p)) {
        value = value * 10 + (**p - '0');
        (*p)++;
    }
    if (**p == '.') (*p)++;
    return (int)value;
}

int update_semver_cmp(const char *a, const char *b) {
    if (!a) a = "0";
    if (!b) b = "0";
    for (int part = 0; part < 3; part++) {
        int left = version_part(&a);
        int right = version_part(&b);
        if (left != right) return left < right ? -1 : 1;
    }
    /* A pre-release suffix sorts below the plain release. */
    int apre = *a && *a != '+';
    int bpre = *b && *b != '+';
    if (apre != bpre) return apre ? -1 : 1;
    return strcmp(a, b);
}

UpdateDecision update_decide(const char *current, const char *available, int force) {
    int cmp = update_semver_cmp(available, current);
    if (cmp > 0) return UPDATE_AVAILABLE;
    if (cmp < 0) return force ? UPDATE_DOWNGRADE : UPDATE_UP_TO_DATE;
    return force ? UPDATE_AVAILABLE : UPDATE_UP_TO_DATE;
}

int update_check_json(const char *current, const char *available, int update_available,
                      char *out, size_t n) {
    if (!out || n == 0) return -1;
    int wrote = snprintf(out, n,
        "{\"current\":\"%s\",\"available\":\"%s\",\"update_available\":%s}",
        current ? current : "", available ? available : "", update_available ? "true" : "false");
    return wrote > 0 && (size_t)wrote < n ? 0 : -1;
}

/* --------------------------------------------------------------- selection */

static int valid_tag(const char *tag) {
    if (!tag || !*tag || strlen(tag) >= UPDATE_TAG_MAX) return 0;
    for (const char *p = tag; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '_' && *p != '-') return 0;
    return 1;
}

/* The download URL of a file that is there: GitHub lists one that is still
 * being uploaded too, with another state. */
static const char *asset_url(JVal *release, const char *name) {
    JVal *assets = j_obj_get(release, "assets");
    if (!assets || assets->t != J_ARR) return NULL;
    for (size_t i = 0; i < assets->n; i++) {
        JVal *item = assets->items[i];
        if (!item || item->t != J_OBJ) continue;
        if (strcmp(j_as_str(j_obj_get(item, "name"), ""), name)) continue;
        if (strcmp(j_as_str(j_obj_get(item, "state"), "uploaded"), "uploaded")) return NULL;
        const char *url = j_as_str(j_obj_get(item, "browser_download_url"), "");
        return strncmp(url, "https://", 8) == 0 ? url : NULL;
    }
    return NULL;
}

/* 0 = usable, 1 = no file for this platform or no checksums (tag and version
 * are set all the same), -1 = not a release */
static int read_release(JVal *release, const char *os, const char *arch, UpdateRelease *out) {
    memset(out, 0, sizeof *out);
    if (!release || release->t != J_OBJ) return -1;
    const char *tag = j_as_str(j_obj_get(release, "tag_name"), "");
    if (!valid_tag(tag)) return -1;
    snprintf(out->tag, sizeof out->tag, "%s", tag);
    snprintf(out->version, sizeof out->version, "%s", tag[0] == 'v' || tag[0] == 'V' ? tag + 1 : tag);
    snprintf(out->asset, sizeof out->asset, "fdx-%s-%s.tar.gz", os, arch);
    const char *url = asset_url(release, out->asset);
    if (!url || strlen(url) >= sizeof out->url || !asset_url(release, "SHA256SUMS")) return 1;
    snprintf(out->url, sizeof out->url, "%s", url);
    return 0;
}

int update_parse_release(const char *json, const char *os, const char *arch,
                         UpdateRelease *out, char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    if (!json || !out) return -1;
    JVal *root = j_parse(json, strlen(json));
    int rc = read_release(root, os, arch, out);
    if (err && rc < 0)
        snprintf(err, errn, root && root->t == J_OBJ ? "release has an invalid tag"
                                                     : "release response is not a JSON object");
    else if (err && rc > 0)
        snprintf(err, errn, "%s has no %s with a checksum", out->tag, out->asset);
    j_free(root);
    return rc;
}

int update_pick_release(const char *json, const char *os, const char *arch,
                        UpdateRelease *out, char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    if (!json || !out) return -1;
    JVal *root = j_parse(json, strlen(json));
    if (!root || root->t != J_ARR) {
        j_free(root);
        if (err) snprintf(err, errn, "release list is not a JSON array");
        return -1;
    }
    int found = 0;
    for (size_t i = 0; i < root->n; i++) {
        UpdateRelease r;
        if (read_release(root->items[i], os, arch, &r) != 0) continue;
        if (j_as_bool(j_obj_get(root->items[i], "draft"), 0) ||
            j_as_bool(j_obj_get(root->items[i], "prerelease"), 0)) continue;
        if (found && update_semver_cmp(r.version, out->version) <= 0) continue;
        *out = r;
        found = 1;
    }
    j_free(root);
    if (!found && err)
        snprintf(err, errn, "no recent release has a file for %s-%s", os, arch);
    return found ? 0 : 1;
}

int update_checksum_for(const char *sums, const char *asset, char *hex, size_t n) {
    if (!sums || !asset || !hex || n < 65) return -1;
    const char *line = sums;
    while (line && *line) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        char copy[512];
        if (len >= sizeof copy) len = sizeof copy - 1;
        memcpy(copy, line, len);
        copy[len] = 0;
        char *name = strstr(copy, asset);
        if (name && (name == copy || name[-1] == ' ' || name[-1] == '*')) {
            size_t nameLen = strlen(asset);
            char after = name[nameLen];
            if (after == 0 || after == ' ' || after == '\r') {
                size_t i = 0;
                while (i < 64 && isxdigit((unsigned char)copy[i])) {
                    hex[i] = (char)tolower((unsigned char)copy[i]);
                    i++;
                }
                hex[i] = 0;
                return i == 64 ? 0 : -1;
            }
        }
        line = end ? end + 1 : NULL;
    }
    return -1;
}

/* ----------------------------------------------------------------- sha-256 */

typedef struct {
    uint32_t h[8];
    uint64_t len;
    unsigned char block[64];
    size_t used;
} Sha256;

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(Sha256 *s, const unsigned char *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    uint32_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha256_init(Sha256 *s) {
    static const uint32_t iv[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    memcpy(s->h, iv, sizeof iv);
    s->len = 0;
    s->used = 0;
}

static void sha256_update(Sha256 *s, const void *data, size_t len) {
    const unsigned char *p = data;
    s->len += len;
    while (len) {
        size_t take = 64 - s->used;
        if (take > len) take = len;
        memcpy(s->block + s->used, p, take);
        s->used += take;
        p += take;
        len -= take;
        if (s->used == 64) {
            sha256_block(s, s->block);
            s->used = 0;
        }
    }
}

static void sha256_final(Sha256 *s, unsigned char out[32]) {
    uint64_t bits = s->len * 8;
    unsigned char pad = 0x80;
    sha256_update(s, &pad, 1);
    unsigned char zero = 0;
    while (s->used != 56) sha256_update(s, &zero, 1);
    unsigned char length[8];
    for (int i = 0; i < 8; i++) length[7 - i] = (unsigned char)(bits >> (i * 8));
    sha256_update(s, length, 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (unsigned char)(s->h[i] >> 24);
        out[i * 4 + 1] = (unsigned char)(s->h[i] >> 16);
        out[i * 4 + 2] = (unsigned char)(s->h[i] >> 8);
        out[i * 4 + 3] = (unsigned char)s->h[i];
    }
}

void update_sha256_hex(const void *data, size_t len, char *out) {
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, data, len);
    unsigned char digest[32];
    sha256_final(&s, digest);
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 15];
    }
    out[64] = 0;
}

int update_sha256_file(const char *path, char *out) {
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return -1;
    Sha256 s;
    sha256_init(&s);
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sha256_update(&s, buf, n);
    int err = ferror(f);
    fclose(f);
    if (err) return -1;
    unsigned char digest[32];
    sha256_final(&s, digest);
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 15];
    }
    out[64] = 0;
    return 0;
}

/* ---------------------------------------------------------------- command */

static void quote(const char *in, char *out, size_t n) {
    size_t used = 0;
    if (used + 1 < n) out[used++] = '\'';
    for (const char *p = in; *p && used + 5 < n; p++) {
        if (*p == '\'') {
            memcpy(out + used, "'\\''", 4);
            used += 4;
        } else {
            out[used++] = *p;
        }
    }
    if (used + 1 < n) out[used++] = '\'';
    out[used] = 0;
}

static int run_capture(const char *cmd, char *out, size_t n) {
    if (n) out[0] = 0;
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t used = 0;
    size_t got;
    while (used + 1 < n && (got = fread(out + used, 1, n - used - 1, fp)) > 0) used += got;
    out[used] = 0;
    int rc = pclose(fp);
    return rc == 0 ? 0 : -1;
}

static int run_status(const char *cmd) {
    int rc = system(cmd);
    return rc == 0 ? 0 : -1;
}

static void install_dir(const char *argv0, char *out, size_t n) {
    const char *env = getenv("FDX_INSTALL_DIR");
    if (env && *env) {
        snprintf(out, n, "%s", env);
        return;
    }
    char exe[4096];
    if (self_exe_path(exe, sizeof exe) == 0) {
        /* exe holds the path */
    } else if (argv0 && strchr(argv0, '/') && realpath(argv0, exe)) {
        /* exe already holds the path */
    } else {
        snprintf(exe, sizeof exe, "fdx");
    }
    char *slash = strrchr(exe, '/');
    if (slash) *slash = 0;
    else snprintf(exe, sizeof exe, ".");
    snprintf(out, n, "%s", exe);
}

static int copy_replace(const char *src, const char *dest_dir, const char *name, char *err, size_t errn) {
    char dest[4096], tmp[4096];
    snprintf(dest, sizeof dest, "%s/%s", dest_dir, name);
    snprintf(tmp, sizeof tmp, "%s/.%s.new-XXXXXX", dest_dir, name);
    int in = open(src, O_RDONLY);
    if (in < 0) { snprintf(err, errn, "cannot open %s: %s", src, strerror(errno)); return -1; }
    int out = mkstemp(tmp);
    if (out < 0) {
        snprintf(err, errn, "cannot write in %s: %s (fdx never uses sudo; set FDX_INSTALL_DIR or fix permissions)",
                 dest_dir, strerror(errno));
        close(in);
        return -1;
    }
    char buf[65536];
    ssize_t n;
    int rc = 0;
    while ((n = read(in, buf, sizeof buf)) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t wrote = write(out, buf + off, (size_t)(n - off));
            if (wrote <= 0) { rc = -1; break; }
            off += wrote;
        }
        if (rc != 0) break;
    }
    if (n < 0) rc = -1;
    if (rc == 0 && fchmod(out, 0755) != 0) rc = -1;
    if (rc == 0 && fsync(out) != 0) rc = -1;
    close(in);
    if (close(out) != 0) rc = -1;
    if (rc == 0 && rename(tmp, dest) != 0) rc = -1;
    if (rc != 0) {
        snprintf(err, errn, "could not install %s: %s", dest, strerror(errno));
        unlink(tmp);
    }
    return rc;
}

static int no_mac_files(void) {
    fprintf(stderr, "fdx update: there are no ready-made files for Macs any more. Build fdx there: "
                    "git clone https://github.com/jymchng/fdx-harness && make -C fdx-harness\n");
    return 1;
}

int update_cli(int argc, char **argv, const char *current_version, const char *auto_mode) {
    int check_only = auto_mode && !strcmp(auto_mode, "check");
    int assume_yes = auto_mode && !strcmp(auto_mode, "true");
    int force = 0, json_out = 0;
    const char *requested = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--check")) check_only = 1;
        else if (!strcmp(argv[i], "--json")) json_out = 1;
        else if (!strcmp(argv[i], "--yes") || !strcmp(argv[i], "-y")) assume_yes = 1;
        else if (!strcmp(argv[i], "--force")) force = 1;
        else if (!strcmp(argv[i], "--version") && i + 1 < argc) requested = argv[++i];
        else if (!strncmp(argv[i], "--version=", 10)) requested = argv[i] + 10;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("usage: fdx update [--check] [--yes] [--version <tag>] [--force] [--json]\n");
            return 0;
        } else {
            fprintf(stderr, "fdx update: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (json_out && !check_only) {
        fprintf(stderr, "fdx update: --json is only supported with --check\n");
        return 2;
    }
    if (requested && !valid_tag(requested)) {
        fprintf(stderr, "fdx update: invalid version tag\n");
        return 2;
    }

    struct utsname uts;
    if (uname(&uts) != 0) { fprintf(stderr, "fdx update: cannot detect platform\n"); return 1; }
    const char *os = !strcmp(uts.sysname, "Darwin") ? "darwin" : !strcmp(uts.sysname, "Linux") ? "linux" : NULL;
    const char *arch = !strcmp(uts.machine, "x86_64") || !strcmp(uts.machine, "amd64") ? "x64"
                     : !strcmp(uts.machine, "aarch64") || !strcmp(uts.machine, "arm64") ? "arm64" : NULL;
    if (!os || !arch) { fprintf(stderr, "fdx update: unsupported platform %s-%s\n", uts.sysname, uts.machine); return 1; }

    int mac = !strcmp(os, "darwin");
    if (mac && !requested) return no_mac_files();      /* an older release has some: by name only */

    char api[512];
    if (requested)
        snprintf(api, sizeof api, "https://api.github.com/repos/jymchng/fdx-harness/releases/tags/%s", requested);
    else
        snprintf(api, sizeof api, "https://api.github.com/repos/jymchng/fdx-harness/releases/latest");
    char qurl[600];
    quote(api, qurl, sizeof qurl);
    char cmd[800];
    snprintf(cmd, sizeof cmd, "curl -fsSL --max-time 30 -H 'Accept: application/vnd.github+json' %s", qurl);
    size_t json_max = 4u << 20;         /* a list of 50 releases is about 350 KB */
    char *json = xmalloc(json_max);
    if (run_capture(cmd, json, json_max) != 0) {
        free(json);
        fprintf(stderr, "fdx update: could not reach GitHub (offline or rate limited)\n");
        return 1;
    }
    UpdateRelease rel;
    char err[256];
    int got_release = update_parse_release(json, os, arch, &rel, err, sizeof err);
    int stay = 0;                       /* nothing newer can be had now */
    if (got_release == 1 && !requested) {
        /* The files of some platforms follow minutes after the release, and
         * a build can fail: take the newest release that has them, like
         * install.sh, but never go back. */
        char newest[UPDATE_TAG_MAX];
        snprintf(newest, sizeof newest, "%s", rel.tag);
        if (!force && update_semver_cmp(rel.version, current_version) <= 0) {
            got_release = 0;
            stay = 1;
        } else {
            quote("https://api.github.com/repos/jymchng/fdx-harness/releases?per_page=50",
                  qurl, sizeof qurl);
            snprintf(cmd, sizeof cmd, "curl -fsSL --max-time 30 -H 'Accept: application/vnd.github+json' %s", qurl);
            if (run_capture(cmd, json, json_max) != 0) {
                free(json);
                fprintf(stderr, "fdx update: %s, and the list of releases could not be read\n", err);
                return 1;
            }
            got_release = update_pick_release(json, os, arch, &rel, err, sizeof err);
            if (got_release == 0) {
                stay = update_semver_cmp(rel.version, current_version) < 0;
                fprintf(stderr, "fdx update: %s has no file for %s-%s yet; the newest that has one is %s\n",
                        newest, os, arch, rel.tag);
            }
        }
    }
    free(json);
    if (mac && got_release == 1) return no_mac_files();
    if (got_release != 0) {
        fprintf(stderr, "fdx update: %s\n", err);
        return 1;
    }
    if (stay) snprintf(rel.version, sizeof rel.version, "%s", current_version);
    UpdateDecision decision = stay ? UPDATE_UP_TO_DATE
                                   : update_decide(current_version, rel.version, force);
    if (check_only) {
        if (json_out) {
            char line[512];
            if (update_check_json(current_version, rel.version, decision != UPDATE_UP_TO_DATE,
                                  line, sizeof line) != 0) {
                fprintf(stderr, "fdx update: could not format JSON\n");
                return 1;
            }
            printf("%s\n", line);
        } else {
            printf("current: %s\navailable: %s\n", current_version, rel.version);
        }
        return decision == UPDATE_UP_TO_DATE ? 0 : 1;
    }
    /* going back takes both: the version by name, and --force */
    if (requested && !force && update_semver_cmp(rel.version, current_version) < 0) {
        fprintf(stderr, "fdx update: %s is older than %s; pass --force to downgrade\n",
                rel.version, current_version);
        return 1;
    }
    if (decision == UPDATE_UP_TO_DATE || (decision == UPDATE_DOWNGRADE && !requested)) {
        printf("fdx %s is up to date\n", current_version);
        return 0;
    }
    if (!assume_yes) {
        printf("Update fdx %s → %s? [y/N] ", current_version, rel.version);
        fflush(stdout);
        char answer[16];
        if (!fgets(answer, sizeof answer, stdin) || !(answer[0] == 'y' || answer[0] == 'Y')) {
            printf("cancelled\n");
            return 0;
        }
    }

    char tmp[] = "/tmp/fdx-update-XXXXXX";
    if (!mkdtemp(tmp)) { fprintf(stderr, "fdx update: cannot create temp dir: %s\n", strerror(errno)); return 1; }
    int rc = 1;
    char qurl2[UPDATE_URL_MAX + 16], qtmp[600], sums_url[UPDATE_URL_MAX + 32];
    snprintf(sums_url, sizeof sums_url, "%s", rel.url);
    char *slash = strrchr(sums_url, '/');
    if (slash) snprintf(slash, sizeof sums_url - (size_t)(slash - sums_url), "/SHA256SUMS");
    quote(rel.url, qurl2, sizeof qurl2);
    quote(tmp, qtmp, sizeof qtmp);
    char asset_path[600];
    snprintf(asset_path, sizeof asset_path, "%s/%s", tmp, rel.asset);

    snprintf(cmd, sizeof cmd, "curl -fsSL --max-time 120 %s -o %s/%s", qurl2, qtmp, rel.asset);
    if (run_status(cmd) != 0) { fprintf(stderr, "fdx update: download failed (404 or network error)\n"); goto done; }
    quote(sums_url, qurl2, sizeof qurl2);
    snprintf(cmd, sizeof cmd, "curl -fsSL --max-time 30 %s -o %s/SHA256SUMS", qurl2, qtmp);
    if (run_status(cmd) != 0) { fprintf(stderr, "fdx update: could not download SHA256SUMS\n"); goto done; }

    char sums[65536];
    FILE *sf = fopen((snprintf(sums_url, sizeof sums_url, "%s/SHA256SUMS", tmp), sums_url), "r");
    if (!sf) { fprintf(stderr, "fdx update: cannot read SHA256SUMS\n"); goto done; }
    size_t got = fread(sums, 1, sizeof sums - 1, sf);
    sums[got] = 0;
    fclose(sf);
    char expected[65];
    if (update_checksum_for(sums, rel.asset, expected, sizeof expected) != 0) {
        fprintf(stderr, "fdx update: SHA256SUMS has no entry for %s\n", rel.asset);
        goto done;
    }
    char actual[65];
    if (update_sha256_file(asset_path, actual) != 0) { fprintf(stderr, "fdx update: cannot hash download\n"); goto done; }
    if (strcasecmp(expected, actual) != 0) {
        fprintf(stderr, "fdx update: checksum mismatch for %s\n", rel.asset);
        goto done;
    }
    snprintf(cmd, sizeof cmd, "tar -xzf %s -C %s", asset_path, qtmp);
    if (run_status(cmd) != 0) { fprintf(stderr, "fdx update: could not extract %s\n", rel.asset); goto done; }
    printf("Checksum OK\n");

    char dir[4096];
    install_dir(argv[0], dir, sizeof dir);
    char staged_fdx[600], staged_sess[600];
    snprintf(staged_fdx, sizeof staged_fdx, "%s/fdx", tmp);
    snprintf(staged_sess, sizeof staged_sess, "%s/fdx-session", tmp);
    if (copy_replace(staged_fdx, dir, "fdx", err, sizeof err) != 0) { fprintf(stderr, "fdx update: %s\n", err); goto done; }
    if (access(staged_sess, R_OK) == 0 && copy_replace(staged_sess, dir, "fdx-session", err, sizeof err) != 0) {
        fprintf(stderr, "fdx update: %s\n", err);
        goto done;
    }
    printf("updated fdx %s → %s in %s\n", current_version, rel.version, dir);
    rc = 0;
done:
    snprintf(cmd, sizeof cmd, "rm -rf %s", qtmp);
    (void)run_status(cmd);
    return rc;
}
