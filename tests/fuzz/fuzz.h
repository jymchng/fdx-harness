/* fdx - tests/fuzz/fuzz.h: a small fuzz driver that needs only a C compiler.
 *
 * Each harness gives a list of tokens of its format and one function,
 * fuzz_one(). The driver changes the seed files at random, a fixed random seed
 * making every run repeatable, and calls it. An input that ends the program (a
 * sanitizer report, a failed REQUIRE, an unexpected exit, 10 seconds without
 * an end) is written to a file, which can be given as the only argument:
 *
 *   fuzz_json [-t SECONDS] [-n RUNS] [-s RANDOM-SEED] FILE...
 *
 * With clang, -DFDX_LIBFUZZER -fsanitize=fuzzer replaces the driver. */
#ifndef FDX_FUZZ_H
#define FDX_FUZZ_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* `data` has a NUL behind its n bytes. */
static void fuzz_one(const char *data, size_t n);
extern const char *const fuzz_tokens[];     /* ends with NULL */

#define REQUIRE(cond) do { if (!(cond)) { \
    fprintf(stderr, "REQUIRE %s:%d: %s\n", __FILE__, __LINE__, #cond); abort(); } } while (0)

#ifdef FDX_LIBFUZZER
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t n);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t n) {
    char *copy = malloc(n + 1);
    if (!copy) return 0;
    if (n) memcpy(copy, data, n);
    copy[n] = 0;
    fuzz_one(copy, n);
    free(copy);
    return 0;
}
#else

#if defined(__SANITIZE_ADDRESS__)
#define FUZZ_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define FUZZ_ASAN 1
#endif
#endif

#define FUZZ_MAX_INPUT (64 * 1024)

static const char *fuzz_name;
static const char *fuzz_cur;
static size_t fuzz_cur_n;
static volatile sig_atomic_t fuzz_running;
static uint64_t fuzz_state = 1;

static uint64_t fuzz_rand(void) {           /* splitmix64 */
    uint64_t z = (fuzz_state += 0x9E3779B97F4A7C15u);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}
static size_t fuzz_below(size_t n) { return n ? (size_t)(fuzz_rand() % n) : 0; }

static void fuzz_save(void) {
    if (!fuzz_running) return;
    fuzz_running = 0;
    char name[128];
    snprintf(name, sizeof name, "crash-%s-%ld", fuzz_name, (long)getpid());
    FILE *f = fopen(name, "wb");
    if (!f) return;
    fwrite(fuzz_cur, 1, fuzz_cur_n, f);
    fclose(f);
    printf("input saved: %s (%zu bytes); run it with FUZZ_STDERR=1 to see all messages\n",
           name, fuzz_cur_n);
    fflush(stdout);
}

static void fuzz_signal(int sig) {
    fprintf(stderr, sig == SIGALRM ? "input takes more than 10 seconds\n" : "signal %d\n", sig);
    fuzz_save();
    signal(sig, SIG_DFL);
    _exit(1);
}

#ifdef FUZZ_ASAN
void __sanitizer_set_death_callback(void (*cb)(void));
int __lsan_do_recoverable_leak_check(void);
const char *__asan_default_options(void);
/* a size taken from the input is a finding, not a reason to use all memory */
const char *__asan_default_options(void) {
    return "max_allocation_size_mb=1024:allocator_may_return_null=1:detect_leaks=1";
}
/* UBSan has a runtime of its own; abort() is what tells this driver */
const char *__ubsan_default_options(void);
const char *__ubsan_default_options(void) { return "abort_on_error=1:print_stacktrace=1"; }
static int fuzz_leaks(void) { return __lsan_do_recoverable_leak_check(); }
#else
static int fuzz_leaks(void) { return 0; }
#endif

static void fuzz_run(const char *data, size_t n) {
    fuzz_cur = data;
    fuzz_cur_n = n;
    fuzz_running = 1;
    alarm(10);
    fuzz_one(data, n);
    alarm(0);
    fuzz_running = 0;
}

typedef struct { char *s; size_t n; } FuzzSeed;

static size_t fuzz_replace(char *b, size_t n, size_t at, size_t del, const char *ins, size_t ni) {
    if (n - del + ni > FUZZ_MAX_INPUT) return n;
    memmove(b + at + ni, b + at + del, n - at - del);
    if (ni) memcpy(b + at, ins, ni);
    return n - del + ni;
}

static size_t fuzz_mutate(char *b, size_t n, const FuzzSeed *seeds, size_t nseeds) {
    static const unsigned char odd[] = { 0, 1, 0x1b, '\n', '\r', '"', '\\', '{', '[', 0x7f, 0x80, 0xc2, 0xff };
    static const char *const nums[] = { "-1", "0", "1e999", "-1e30", "2147483648", "9223372036854775808",
                                        "4294967295", "0.1", "1e-400", "99999999999999999999999999" };
    size_t ntok = 0;
    while (fuzz_tokens[ntok]) ntok++;
    for (size_t left = 1 + fuzz_below(8); left; left--) {
        size_t at = fuzz_below(n + 1), len = n - at;
        char c;
        switch (fuzz_below(9)) {
            case 0:                                     /* change a bit */
                if (len) b[at] = (char)(b[at] ^ (1 << fuzz_below(8)));
                break;
            case 1:                                     /* a byte that means something */
                c = (char)odd[fuzz_below(sizeof odd)];
                n = fuzz_replace(b, n, at, len ? fuzz_below(2) : 0, &c, 1);
                break;
            case 2:                                     /* take a part away */
                n = fuzz_replace(b, n, at, fuzz_below((len < 64 ? len : 64) + 1), NULL, 0);
                break;
            case 3:                                     /* cut the end off */
                if (fuzz_below(4) == 0) n = at;
                break;
            case 4: {                                   /* repeat a part */
                char part[256];
                size_t np = fuzz_below((len < sizeof part ? len : sizeof part) + 1);
                memcpy(part, b + at, np);
                for (size_t k = 1 + fuzz_below(fuzz_below(8) ? 4 : 100); k; k--)
                    n = fuzz_replace(b, n, at, 0, part, np);
                break;
            }
            case 5:
            case 6: {                                   /* a token of the format */
                const char *t = fuzz_tokens[fuzz_below(ntok)];
                n = fuzz_replace(b, n, at, len ? fuzz_below(2) : 0, t, strlen(t));
                break;
            }
            case 7: {                                   /* a number at a limit */
                while (at < n && !(b[at] >= '0' && b[at] <= '9')) at++;
                size_t e = at;
                while (e < n && b[e] >= '0' && b[e] <= '9') e++;
                const char *t = nums[fuzz_below(sizeof nums / sizeof nums[0])];
                n = fuzz_replace(b, n, at, e - at, t, strlen(t));
                break;
            }
            default: {                                  /* a part of another seed */
                const FuzzSeed *o = &seeds[fuzz_below(nseeds)];
                size_t from = fuzz_below(o->n + 1);
                n = fuzz_replace(b, n, at, 0, o->s + from, fuzz_below(o->n - from + 1));
            }
        }
    }
    return n;
}

int main(int argc, char **argv) {
    long seconds = 0, runs = 0;
    int opt;
    fuzz_name = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
    while ((opt = getopt(argc, argv, "t:n:s:")) != -1) {
        if (opt == 't') seconds = atol(optarg);
        else if (opt == 'n') runs = atol(optarg);
        else if (opt == 's') fuzz_state = strtoull(optarg, NULL, 10);
        else return 2;
    }
    size_t nseeds = (size_t)(argc - optind);
    if (!nseeds) { fprintf(stderr, "usage: %s [-t SECONDS] [-n RUNS] [-s SEED] FILE...\n", argv[0]); return 2; }
    signal(SIGALRM, fuzz_signal);
    signal(SIGABRT, fuzz_signal);
    atexit(fuzz_save);              /* the code under test must not call exit() */
#ifdef FUZZ_ASAN
    __sanitizer_set_death_callback(fuzz_save);
#else
    signal(SIGSEGV, fuzz_signal);
#endif
    FuzzSeed *seeds = calloc(nseeds, sizeof *seeds);
    char *buf = malloc(FUZZ_MAX_INPUT + 1);
    if (!seeds || !buf) return 2;
    for (size_t i = 0; i < nseeds; i++) {
        FILE *f = fopen(argv[optind + (int)i], "rb");
        if (!f) { perror(argv[optind + (int)i]); return 2; }
        seeds[i].s = malloc(FUZZ_MAX_INPUT + 1);
        if (!seeds[i].s) return 2;
        seeds[i].n = fread(seeds[i].s, 1, FUZZ_MAX_INPUT, f);
        seeds[i].s[seeds[i].n] = 0;
        fclose(f);
        fuzz_run(seeds[i].s, seeds[i].n);
    }
    time_t end = time(NULL) + seconds;
    long done = 0;
    int leak = fuzz_leaks();
    while (!leak && (runs ? done < runs : time(NULL) < end)) {
        const FuzzSeed *s = &seeds[fuzz_below(nseeds)];
        memcpy(buf, s->s, s->n);
        size_t n = fuzz_mutate(buf, s->n, seeds, nseeds);
        /* a block of its own, so that a read behind the end is seen */
        char *in = malloc(n + 1);
        if (!in) return 2;
        memcpy(in, buf, n);
        in[n] = 0;
        fuzz_run(in, n);
        free(in);
        if (++done % 5000 == 0) leak = fuzz_leaks();
    }
    if (!leak) leak = fuzz_leaks();
    if (leak) { fprintf(stderr, "%s: memory lost within %ld runs\n", fuzz_name, done); return 1; }
    printf("%s: %zu seeds, %ld runs, no finding\n", fuzz_name, nseeds, done);
    for (size_t i = 0; i < nseeds; i++) free(seeds[i].s);
    free(seeds);
    free(buf);
    return 0;
}
#endif
#endif
