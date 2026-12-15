/* standalone.c - a portable, self-contained mutational fuzzer main for the
 * libFuzzer targets in tests/fuzz (M8, decision (j)).
 *
 * libFuzzer is not available everywhere (Apple clang ships without it; the
 * Linux container has only gcc), so this driver links against any target
 * that exports LLVMFuzzerTestOneInput and runs it in-process, under ASan +
 * UBSan when built with them (make fuzz does). Its command line is a subset
 * of libFuzzer's, so mk/m8-tests.mk drives both engines the same way:
 *
 *   standalone [-flag=value ...] [CORPUS_DIR | FILE ...]
 *
 *   -seed=N              RNG seed (default: from the clock, printed). The
 *                        whole run is deterministic for a given seed,
 *                        corpus and build, except where it stops.
 *   -max_total_time=S    stop after S seconds (default 0: no limit)
 *   -runs=N              stop after N mutated executions (default: no limit)
 *   -max_len=N           largest input generated, bytes (default 1048576)
 *   -timeout=S           an input running longer than S seconds is a
 *                        finding, saved as timeout-<sha1> (default 25)
 *   -slow=S              an input running longer than S seconds is
 *                        reported and saved as slow-unit-<sha1>, not fatal
 *                        (default 5)
 *   -rss_limit_mb=N      the process growing beyond N MiB is a finding,
 *                        saved as oom-<sha1> (default 2048; 0: off)
 *   -artifact_prefix=P   crashing inputs are written to P + crash-<sha1>
 *                        (default "./"; P is a prefix, end a directory
 *                        with '/')
 *   -ext=.arnoldc        files read from corpus DIRECTORIES must end in
 *                        this (default: every regular file); files named on
 *                        the command line are always read
 *   -replay=1            run every input once and stop (the regression
 *                        mode of make test); also implied when every
 *                        positional argument is a regular file, like
 *                        libFuzzer
 *   -dict=, -print_final_stats=, -close_fd_mask=, ...: other libFuzzer flags
 *                        are accepted and ignored, with a note.
 *
 * Directories are walked recursively in sorted order (dot files and
 * README* skipped); inputs larger than -max_len are skipped with a note.
 *
 * MUTATIONS (one to 16 stacked per execution): bit flips, interesting
 * bytes, random byte runs inserted, ranges deleted or duplicated,
 * dictionary insertion and word replacement (every phrase of keywords.def,
 * every symbol, type names, literal edge cases: fuzz_dict.h), numbers
 * replaced by interesting values, splices and chunk insertion between
 * corpus inputs, line duplication / deletion / swap / import from another
 * input, CRLF / BOM / tab conversions, deep-nesting generators (up to 10^4
 * nested parentheses, blocks, loops, unary operators, binary chains, legacy
 * chain steps, brackets, calls, pointer stars, braces; as whole programs or
 * fragments inserted at a line start), long lines (a word repeated up to
 * 10^5 times) and huge literals (digits, strings, identifiers).
 *
 * COVERAGE FEEDBACK. When the library objects are compiled with
 * -fsanitize-coverage=inline-8bit-counters (clang; define FUZZ_COV_INLINE8
 * here), trace-pc-guard (clang; FUZZ_COV_PCGUARD) or trace-pc (gcc;
 * FUZZ_COV_PC), this file provides the callbacks and keeps an AFL-style
 * edge map with hit-count buckets: an input that reaches a new edge or bucket joins the in-memory
 * corpus. Without either it fuzzes blind (mutations of the seeds only).
 * New corpus entries (inputs up to 64 KiB) are kept in memory only;
 * nothing is written next to the seeds.
 *
 * FINDINGS. A crash (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT: also every
 * abort() a target uses to report a violated property), a sanitizer report
 * (when FUZZ_SANITIZERS is defined, a death callback registered with the
 * sanitizer runtime), a timeout or the RSS limit writes the input to
 * -artifact_prefix, prints its path and the input's origin, and ends the
 * process with a failure status (a signal or the sanitizer's exit code).
 *
 * Built with the targets by mk/m8-tests.mk (make fuzz, make
 * test-fuzz-regressions). Test code: the mutable globals below are what a
 * fuzzer main needs (src/ has none).
 */
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "fuzz_dict.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* ---- options ------------------------------------------------------------------------ */

typedef struct Opts {
    uint64_t seed;
    int have_seed;
    double max_total_time;
    unsigned long long runs; /* 0 = unlimited */
    size_t max_len;
    unsigned timeout;
    double slow;
    unsigned long rss_limit_mb;
    const char *artifact_prefix;
    const char *ext;
    int replay;
} Opts;

/* ---- inputs ------------------------------------------------------------------------- */

typedef struct Input {
    uint8_t *data;
    size_t len;
    const char *name; /* origin: a path, or "mutant" */
} Input;

typedef struct Corpus {
    Input *v;
    size_t n, cap;
    size_t nseeds; /* v[0..nseeds) are the seeds */
} Corpus;

#define CORPUS_MAX 100000
#define CORPUS_KEEP_MAX ((size_t)64 << 10)

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "standalone: out of memory\n");
        exit(2);
    }
    return p;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = xmalloc(n + 1);
    memcpy(p, s, n + 1);
    return p;
}

static void corpus_add(Corpus *c, const uint8_t *data, size_t len, const char *name) {
    Input *in;
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 256;
        Input *v = realloc(c->v, cap * sizeof *v);
        if (!v) {
            fprintf(stderr, "standalone: out of memory\n");
            exit(2);
        }
        c->v = v;
        c->cap = cap;
    }
    in = &c->v[c->n++];
    in->data = xmalloc(len);
    if (len) memcpy(in->data, data, len);
    in->len = len;
    in->name = name;
}

/* ---- crash reporting ------------------------------------------------------------------ */

/* The input being executed, for the crash handlers. */
static const uint8_t *volatile g_cur_data;
static volatile size_t g_cur_len;
static const char *volatile g_cur_name = "(none)";
static char g_artifact_prefix[4096] = "./";
static char g_name[64] = "fuzz"; /* the target: basename of argv[0] */
static volatile sig_atomic_t g_dumped;

/* SHA-1 (FIPS 180-4), for libFuzzer-compatible artifact names. Pure
 * computation: safe in a signal handler. */
typedef struct Sha1 {
    uint32_t h[5];
    uint64_t len;
    uint8_t buf[64];
    size_t nbuf;
} Sha1;

static uint32_t rol32(uint32_t x, unsigned n) { return (x << n) | (x >> (32 - n)); }

static void sha1_block(Sha1 *s, const uint8_t *p) {
    uint32_t w[80], a, b, c, d, e, t;
    unsigned i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (i = 16; i < 80; i++) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999u;
        else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1u;
        else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDCu;
        else f = b ^ c ^ d, k = 0xCA62C1D6u;
        t = rol32(a, 5) + f + e + k + w[i];
        e = d, d = c, c = rol32(b, 30), b = a, a = t;
    }
    s->h[0] += a, s->h[1] += b, s->h[2] += c, s->h[3] += d, s->h[4] += e;
}

static void sha1_hex(const uint8_t *data, size_t len, char out[41]) {
    static const char hex[] = "0123456789abcdef";
    Sha1 s;
    uint8_t pad[72];
    size_t i, npad;
    uint64_t bits = (uint64_t)len * 8;
    s.h[0] = 0x67452301u, s.h[1] = 0xEFCDAB89u, s.h[2] = 0x98BADCFEu, s.h[3] = 0x10325476u, s.h[4] = 0xC3D2E1F0u;
    for (i = 0; i + 64 <= len; i += 64) sha1_block(&s, data + i);
    npad = len - i;
    memset(pad, 0, sizeof pad);
    if (npad) memcpy(pad, data + i, npad);
    pad[npad] = 0x80;
    if (npad + 1 > 56) {
        sha1_block(&s, pad);
        memset(pad, 0, 64);
    }
    for (i = 0; i < 8; i++) pad[56 + i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_block(&s, pad);
    for (i = 0; i < 20; i++) {
        uint8_t byte = (uint8_t)(s.h[i / 4] >> (24 - 8 * (i % 4)));
        out[2 * i] = hex[byte >> 4];
        out[2 * i + 1] = hex[byte & 15];
    }
    out[40] = '\0';
}

static void say(const char *s) {
    size_t n = strlen(s);
    while (n > 0) {
        ssize_t w = write(2, s, n);
        if (w <= 0) return;
        s += w;
        n -= (size_t)w;
    }
}

/* Write the current input to <prefix><kind>-<sha1> (async-signal-safe). */
static void dump_input(const char *kind, const char *why) {
    char path[4200], hex[41];
    size_t n = 0, k;
    int fd;
    const uint8_t *data = g_cur_data;
    size_t len = g_cur_len;
    if (g_dumped) return;
    g_dumped = 1;
    say("\n==standalone[");
    say(g_name);
    say("]== ");
    say(why);
    if (!data) { /* e.g. LeakSanitizer at exit */
        say(" outside any input (at startup or exit)\n");
        return;
    }
    say(" on input from ");
    say(g_cur_name);
    say("\n");
    sha1_hex(data, len, hex);
    for (k = 0; g_artifact_prefix[k] && n < sizeof path - 100; k++) path[n++] = g_artifact_prefix[k];
    for (k = 0; kind[k]; k++) path[n++] = kind[k];
    path[n++] = '-';
    for (k = 0; k < 40; k++) path[n++] = hex[k];
    path[n] = '\0';
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        say("==standalone== cannot write the artifact ");
        say(path);
        say("\n");
        return;
    }
    while (len > 0) {
        ssize_t w = write(fd, data, len);
        if (w <= 0) break;
        data += w;
        len -= (size_t)w;
    }
    close(fd);
    say("==standalone== input written to ");
    say(path);
    say("\n");
}

static void on_signal(int sig) {
    const char *why = sig == SIGSEGV ? "deadly signal SIGSEGV"
                      : sig == SIGBUS ? "deadly signal SIGBUS"
                      : sig == SIGILL ? "deadly signal SIGILL"
                      : sig == SIGFPE ? "deadly signal SIGFPE"
                      : sig == SIGABRT ? "abort() (SIGABRT)"
                                       : "deadly signal";
    dump_input(sig == SIGALRM ? "timeout" : "crash", sig == SIGALRM ? "timeout (-timeout)" : why);
    signal(sig, SIG_DFL);
    if (sig == SIGALRM) _exit(70);
    raise(sig);
}

#if defined(FUZZ_SANITIZERS)
/* sanitizer/common_interface_defs.h, declared here to need no header */
void __sanitizer_set_death_callback(void (*callback)(void));
static void on_sanitizer_death(void) { dump_input("crash", "sanitizer report"); }
#endif

static void install_handlers(void) {
    static char altstack[1 << 16];
    stack_t ss;
    struct sigaction sa;
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGALRM};
    size_t i;
    ss.ss_sp = altstack;
    ss.ss_size = sizeof altstack;
    ss.ss_flags = 0;
    (void)sigaltstack(&ss, NULL);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
#if defined(FUZZ_SANITIZERS)
        /* ASan reports SIGSEGV / SIGBUS / SIGFPE itself (then calls the
         * death callback); keep its handler for those. */
        if (sigs[i] == SIGSEGV || sigs[i] == SIGBUS || sigs[i] == SIGFPE) continue;
#endif
        (void)sigaction(sigs[i], &sa, NULL);
    }
#if defined(FUZZ_SANITIZERS)
    __sanitizer_set_death_callback(on_sanitizer_death);
#endif
}

/* ---- coverage ------------------------------------------------------------------------- */

static size_t g_edges; /* edges ever hit (0 without coverage) */

#if defined(FUZZ_COV_INLINE8) || defined(FUZZ_COV_PCGUARD) || defined(FUZZ_COV_PC)
#define FUZZ_HAVE_COV 1
#define MAP_BITS 18
#define MAP_SIZE ((size_t)1 << MAP_BITS)
static uint8_t *g_virgin; /* bucket bits seen so far, per counter (lazy) */
static size_t g_cov_hi;   /* counters in use */

#if defined(FUZZ_COV_INLINE8)
/* clang -fsanitize-coverage=inline-8bit-counters: the compiler increments
 * one byte per edge inline (no call); the counters of the executable are
 * one section, handed over at startup. */
static uint8_t *g_cov;
void __sanitizer_cov_8bit_counters_init(uint8_t *start, uint8_t *stop);
void __sanitizer_cov_8bit_counters_init(uint8_t *start, uint8_t *stop) {
    if (g_cov || start >= stop) return; /* one instrumented module: the executable */
    g_cov = start;
    g_cov_hi = (size_t)(stop - start);
}
#else
static uint8_t g_map[MAP_SIZE]; /* hit counts of the current execution */
static uint8_t *g_cov = g_map;
#if defined(FUZZ_COV_PCGUARD)
static uint32_t g_guards;
void __sanitizer_cov_trace_pc_guard_init(uint32_t *start, uint32_t *stop);
void __sanitizer_cov_trace_pc_guard(uint32_t *guard);
void __sanitizer_cov_trace_pc_guard_init(uint32_t *start, uint32_t *stop) {
    uint32_t *g;
    if (start == stop || *start) return;
    for (g = start; g < stop; g++) *g = (uint32_t)(g_guards++ % (MAP_SIZE - 1)) + 1;
    g_cov_hi = (size_t)g_guards + 1 > MAP_SIZE ? MAP_SIZE : (size_t)g_guards + 1;
}
void __sanitizer_cov_trace_pc_guard(uint32_t *guard) { g_map[*guard]++; }
#else
static uintptr_t g_prev_loc;
void __sanitizer_cov_trace_pc(void);
void __sanitizer_cov_trace_pc(void) {
    uintptr_t pc = (uintptr_t)__builtin_return_address(0);
    uintptr_t cur = ((pc >> 4) ^ (pc >> 17)) * (uintptr_t)0x9E3779B1u;
    cur = (cur >> 8) & (MAP_SIZE - 1);
    g_map[cur ^ g_prev_loc]++;
    g_prev_loc = cur >> 1;
}
#endif
#endif

static uint8_t bucket(uint8_t n) {
    if (n <= 2) return n;
    if (n == 3) return 4;
    if (n < 8) return 8;
    if (n < 16) return 16;
    if (n < 32) return 32;
    if (n < 128) return 64;
    return 128;
}

static void cov_reset(void) {
#if defined(FUZZ_COV_PC)
    g_prev_loc = 0;
    g_cov_hi = MAP_SIZE;
#endif
    if (g_cov_hi) memset(g_cov, 0, g_cov_hi);
}

/* Fold the execution's map into g_virgin; true if anything was new. */
static int cov_merge(void) {
    int fresh = 0;
    size_t i;
    if (!g_virgin && g_cov_hi) g_virgin = calloc(g_cov_hi, 1);
    if (!g_virgin) return 0;
    for (i = 0; i < g_cov_hi; i++) {
        uint8_t b;
        if (!g_cov[i]) continue;
        b = bucket(g_cov[i]);
        if (!(g_virgin[i] & b)) {
            if (!g_virgin[i]) g_edges++;
            g_virgin[i] |= b;
            fresh = 1;
        }
    }
    return fresh;
}
#else
#define FUZZ_HAVE_COV 0
static void cov_reset(void) {}
static int cov_merge(void) { return 0; }
#endif

/* ---- running one input -------------------------------------------------------------- */

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static unsigned long rss_mb(void) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0;
#if defined(__APPLE__)
    return (unsigned long)(ru.ru_maxrss / (1024 * 1024)); /* bytes */
#else
    return (unsigned long)(ru.ru_maxrss / 1024); /* KiB */
#endif
}

static void save_named(const Opts *o, const char *kind, const uint8_t *data, size_t len) {
    char hex[41], *path;
    FILE *f;
    sha1_hex(data, len, hex);
    path = xmalloc(strlen(o->artifact_prefix) + strlen(kind) + 48);
    sprintf(path, "%s%s-%s", o->artifact_prefix, kind, hex);
    f = fopen(path, "wb");
    if (f) {
        if (len) fwrite(data, 1, len, f);
        fclose(f);
        fprintf(stderr, "==standalone== saved %s\n", path);
    }
    free(path);
}

static unsigned long long g_slow;

/* Run the target once; returns 1 if the input found new coverage. */
static int run_one(const Opts *o, const uint8_t *data, size_t len, const char *name) {
    double t0, dt;
    int fresh;
    /* the target gets a private, exactly sized copy, so an overread is caught */
    uint8_t *copy = xmalloc(len);
    if (len) memcpy(copy, data, len);
    g_cur_data = copy;
    g_cur_len = len;
    g_cur_name = name;
    cov_reset();
    t0 = now_s();
    if (o->timeout) alarm(o->timeout);
    (void)LLVMFuzzerTestOneInput(copy, len);
    if (o->timeout) alarm(0);
    dt = now_s() - t0;
    fresh = cov_merge();
    if (o->rss_limit_mb && rss_mb() > o->rss_limit_mb) {
        dump_input("oom", "RSS limit (-rss_limit_mb) exceeded");
        exit(71);
    }
    if (o->slow > 0 && dt > o->slow) {
        g_slow++;
        fprintf(stderr, "==standalone== slow input (%.2fs) from %s\n", dt, name);
        save_named(o, "slow-unit", copy, len);
    }
    g_cur_data = NULL;
    g_cur_len = 0;
    g_cur_name = "(none)";
    free(copy);
    return fresh;
}

/* ---- reading inputs ------------------------------------------------------------------- */

typedef struct PathList {
    char **v;
    size_t n, cap;
} PathList;

static void paths_push(PathList *l, char *p) {
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 256;
        char **v = realloc(l->v, cap * sizeof *v);
        if (!v) {
            fprintf(stderr, "standalone: out of memory\n");
            exit(2);
        }
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = p;
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int has_suffix(const char *s, const char *suf) {
    size_t n = strlen(s), k = strlen(suf);
    return n >= k && strcmp(s + n - k, suf) == 0;
}

/* Every regular file below dir (sorted, recursive; iterative). */
static void walk_dir(const char *root, const char *ext, PathList *out) {
    PathList todo = {0, 0, 0};
    paths_push(&todo, xstrdup(root));
    while (todo.n > 0) {
        char *dir = todo.v[--todo.n];
        DIR *d = opendir(dir);
        PathList here = {0, 0, 0};
        struct dirent *e;
        size_t i;
        if (!d) {
            fprintf(stderr, "standalone: cannot open %s: %s\n", dir, strerror(errno));
            free(dir);
            continue;
        }
        while ((e = readdir(d)) != NULL) {
            char *p;
            if (e->d_name[0] == '.' || strncmp(e->d_name, "README", 6) == 0) continue;
            p = xmalloc(strlen(dir) + strlen(e->d_name) + 2);
            sprintf(p, "%s/%s", dir, e->d_name);
            paths_push(&here, p);
        }
        closedir(d);
        qsort(here.v, here.n, sizeof *here.v, cmp_str);
        /* files now, directories later (pushed in reverse: visited in order) */
        for (i = here.n; i-- > 0;) {
            struct stat st;
            if (stat(here.v[i], &st) == 0 && S_ISDIR(st.st_mode)) {
                paths_push(&todo, here.v[i]);
                here.v[i] = NULL;
            }
        }
        for (i = 0; i < here.n; i++) {
            struct stat st;
            if (!here.v[i]) continue;
            if (stat(here.v[i], &st) == 0 && S_ISREG(st.st_mode) && (!ext || !*ext || has_suffix(here.v[i], ext)))
                paths_push(out, here.v[i]);
            else free(here.v[i]);
        }
        free(here.v);
        free(dir);
    }
    free(todo.v);
}

static uint8_t *read_file(const char *path, size_t max, size_t *len) {
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    size_t n = 0, cap = 4096;
    if (!f) {
        fprintf(stderr, "standalone: cannot read %s: %s\n", path, strerror(errno));
        return NULL;
    }
    buf = xmalloc(cap);
    for (;;) {
        size_t r;
        if (n == cap) {
            uint8_t *nb;
            if (cap > max) break;
            cap *= 2;
            nb = realloc(buf, cap);
            if (!nb) {
                fclose(f);
                free(buf);
                return NULL;
            }
            buf = nb;
        }
        r = fread(buf + n, 1, cap - n, f);
        if (r == 0) break;
        n += r;
    }
    fclose(f);
    if (n > max) {
        fprintf(stderr, "standalone: skipping %s (%zu bytes > -max_len=%zu)\n", path, n, max);
        free(buf);
        return NULL;
    }
    *len = n;
    return buf;
}

/* ---- RNG and mutations ---------------------------------------------------------------- */

static uint64_t g_rng;

static uint64_t rnd(void) { /* splitmix64 */
    uint64_t z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static size_t below(size_t n) { return n ? (size_t)(rnd() % n) : 0; }

/* A mutable buffer of capacity cap (= max_len). */
typedef struct Buf {
    uint8_t *d;
    size_t len, cap;
} Buf;

static int buf_insert(Buf *b, size_t at, const void *src, size_t n) {
    if (n > b->cap - b->len) n = b->cap - b->len;
    if (!n) return 0;
    if (at > b->len) at = b->len;
    memmove(b->d + at + n, b->d + at, b->len - at);
    memcpy(b->d + at, src, n);
    b->len += n;
    return 1;
}

static void buf_erase(Buf *b, size_t at, size_t n) {
    if (at >= b->len) return;
    if (n > b->len - at) n = b->len - at;
    memmove(b->d + at, b->d + at + n, b->len - at - n);
    b->len -= n;
}

/* Insert s repeated `times` times at `at` (truncated at the capacity):
 * one memmove, so long repetitions stay linear. */
static int buf_repeat(Buf *b, size_t at, const char *s, size_t times) {
    size_t n = strlen(s), total, i;
    if (!n || !times) return 0;
    if (at > b->len) at = b->len;
    total = (b->cap - b->len) / n < times ? (b->cap - b->len) / n * n : n * times;
    if (!total) return 0;
    memmove(b->d + at + total, b->d + at, b->len - at);
    for (i = 0; i < total; i += n) memcpy(b->d + at + i, s, n);
    b->len += total;
    return 1;
}

static void buf_append(Buf *b, const char *s) { (void)buf_insert(b, b->len, s, strlen(s)); }

/* A random position at the start of a line (0 if none). */
static size_t line_start(const Buf *b) {
    size_t at = below(b->len + 1);
    while (at > 0 && b->d[at - 1] != '\n') at--;
    return at;
}

static size_t line_end(const Buf *b, size_t at) {
    while (at < b->len && b->d[at] != '\n') at++;
    return at < b->len ? at + 1 : at;
}

/* 10..10^4, log-uniform-ish: the nesting depths of the generators */
static size_t depth_choice(void) {
    static const size_t base[] = {3, 10, 30, 100, 300, 999, 1000, 1001, 3000, 10000};
    size_t k = base[below(sizeof base / sizeof base[0])];
    return k + below(k / 4 + 1);
}

static const char *const g_interesting_numbers[] = {
    "0", "1", "-1", "255", "256", "32767", "32768", "65535", "65536", "2147483647", "2147483648",
    "-2147483648", "4294967295", "4294967296", "9223372036854775807", "9223372036854775808",
    "18446744073709551615", "18446744073709551616", "99999999999999999999999999", "1e308", "1e309",
    "4.9e-324", "0x7FFFFFFF", "0x80000000", "0b11111111"};

static const uint8_t g_interesting_bytes[] = {0,    0xff, '\n', '\r', '\t', ' ',  '"',  '\'', '(',  ')',
                                              '[',  ']',  '{',  '}',  '-',  '@',  '/',  '\\', ',',  '.',
                                              ':',  '!',  '?',  '0',  '9',  'A',  'z',  '_',  0x80, 0xc3,
                                              0xe2, 0xf0, 0x7f, 0x01};

/* Whole-program and fragment templates for deep nesting: open * k, mid,
 * close * k. */
typedef struct Nest {
    const char *open, *mid, *close;
} Nest;

static const Nest g_nests[] = {
    {"(", "1", ")"},
    {"BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n", "TALK TO THE HAND 1\n", "YOU HAVE NO RESPECT FOR LOGIC\n"},
    {"STICK AROUND @I LIED\n", "TALK TO THE HAND 1\n", "CHILL\n"},
    {"NOT TO BE ", "@NO PROBLEMO", ""},
    {"-", "1", ""},
    {"~", "1", ""},
    {"*", "p", ""},
    {"&", "x", ""},
    {"1 + ", "1", ""},
    {"1 GET UP ", "1", ""},
    {"", "1", " YOU'RE FIRED 2"},
    {"x[", "0", "]"},
    {"f(", "1", ")"},
    {"[", "1", "]"},
    {"{", "1", "}"},
    {"fn(", "", ") GIVE THESE PEOPLE AIR i32"},
    {"(", "", ")"},
    {"@I LIED KNOCK KNOCK ", "@NO PROBLEMO", ""},
    {"", "x", ".y"},
    {"I'M A COP YOU IDIOT ", "1", " AS i64"},
};

static void gen_nesting(Buf *b, int whole) {
    const Nest *n = &g_nests[below(sizeof g_nests / sizeof g_nests[0])];
    size_t k = depth_choice();
    size_t at;
    int block = strchr(n->open, '\n') != NULL || strchr(n->close, '\n') != NULL;
    if (whole) {
        b->len = 0;
        if (below(2)) buf_append(b, "HEY CHRISTMAS TREE x: [4]i32\n");
        buf_append(b, "IT'S SHOWTIME\n");
        if (!block) buf_append(b, below(2) ? "TALK TO THE HAND " : "HEY CHRISTMAS TREE y YOU SET US UP ");
        at = b->len;
    } else {
        at = block ? line_start(b) : below(b->len + 1);
    }
    {
        size_t lo = at, no = strlen(n->open), nm = strlen(n->mid);
        buf_repeat(b, lo, n->open, k);
        lo += no * k;
        if (lo > b->len) lo = b->len;
        buf_insert(b, lo, n->mid, nm);
        lo += nm;
        if (lo > b->len) lo = b->len;
        buf_repeat(b, lo, n->close, k);
    }
    if (whole) {
        if (!block) buf_append(b, "\n");
        buf_append(b, "YOU HAVE BEEN TERMINATED\n");
    }
}

/* A legacy chain with k steps (top-to-bottom grouping: tree height k). */
static void gen_chain(Buf *b) {
    size_t k = depth_choice(), i;
    static const char *const steps[] = {"GET UP 1\n", "GET DOWN 1\n", "YOU'RE FIRED 2\n", "HE HAD TO SPLIT 3\n",
                                        "I LET HIM GO 5\n", "KNOCK KNOCK x\n", "YOU ARE NOT YOU YOU ARE ME 1\n"};
    b->len = 0;
    buf_append(b, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x\nYOU SET US UP 1\nGET TO THE CHOPPER x\n"
                  "HERE IS MY INVITATION x\n");
    for (i = 0; i < k && b->len + 64 < b->cap; i++) buf_append(b, steps[below(sizeof steps / sizeof steps[0])]);
    buf_append(b, "ENOUGH TALK\nTALK TO THE HAND x\nYOU HAVE BEEN TERMINATED\n");
}

static void mutate_once(Buf *b, const Corpus *c) {
    size_t at, n, i;
    /* the big generators (cases 17..21: up to a megabyte of input) are
     * rare, so most executions stay fast */
    switch (below(100) < 3 ? 17 + below(5) : below(17)) {
    case 0: /* bit flip */
        if (b->len) b->d[below(b->len)] ^= (uint8_t)(1u << below(8));
        break;
    case 1: /* interesting byte */
        if (b->len) b->d[below(b->len)] = g_interesting_bytes[below(sizeof g_interesting_bytes)];
        break;
    case 2: /* insert random bytes */
    {
        uint8_t tmp[8];
        n = 1 + below(8);
        for (i = 0; i < n; i++) tmp[i] = below(4) ? (uint8_t)(32 + below(95)) : (uint8_t)rnd();
        buf_insert(b, below(b->len + 1), tmp, n);
        break;
    }
    case 3: /* delete a range */
    case 4:
        if (b->len) buf_erase(b, below(b->len), 1 + below(below(4) ? 8 : 256));
        break;
    case 5: /* duplicate a range */
        if (b->len) {
            uint8_t tmp[256];
            at = below(b->len);
            n = 1 + below(sizeof tmp);
            if (n > b->len - at) n = b->len - at;
            memcpy(tmp, b->d + at, n);
            buf_insert(b, below(b->len + 1), tmp, n);
        }
        break;
    case 6: /* dictionary insertion */
    case 7: {
        const char *w = fuzz_dict[below(FUZZ_DICT_COUNT)];
        at = below(b->len + 1);
        if (below(2)) {
            buf_insert(b, at, " ", 1);
            at++;
        }
        buf_insert(b, at, w, strlen(w));
        break;
    }
    case 8: /* replace a word (a run of non-blanks) with a dictionary word */
        if (b->len) {
            const char *w = fuzz_dict[below(FUZZ_DICT_COUNT)];
            at = below(b->len);
            while (at > 0 && b->d[at - 1] != ' ' && b->d[at - 1] != '\n') at--;
            n = 0;
            while (at + n < b->len && b->d[at + n] != ' ' && b->d[at + n] != '\n') n++;
            buf_erase(b, at, n);
            buf_insert(b, at, w, strlen(w));
        }
        break;
    case 9: /* replace a number with an interesting one */
        if (b->len) {
            const char *w = g_interesting_numbers[below(sizeof g_interesting_numbers / sizeof *g_interesting_numbers)];
            at = below(b->len);
            for (i = 0; i < b->len && !(b->d[(at + i) % b->len] >= '0' && b->d[(at + i) % b->len] <= '9'); i++) {
            }
            if (i == b->len) break;
            at = (at + i) % b->len;
            n = 0;
            while (at + n < b->len && ((b->d[at + n] >= '0' && b->d[at + n] <= '9') || b->d[at + n] == '.')) n++;
            buf_erase(b, at, n);
            buf_insert(b, at, w, strlen(w));
        }
        break;
    case 10: /* splice: our prefix + another input's suffix */
        if (c->n) {
            const Input *o = &c->v[below(c->n)];
            size_t cut = below(b->len + 1), from = below(o->len + 1);
            b->len = cut;
            buf_insert(b, cut, o->data + from, o->len - from);
        }
        break;
    case 11: /* insert a chunk of another input */
        if (c->n) {
            const Input *o = &c->v[below(c->n)];
            if (o->len) {
                size_t from = below(o->len);
                n = 1 + below(o->len - from);
                if (n > 4096) n = 1 + below(4096);
                buf_insert(b, below(b->len + 1), o->data + from, n);
            }
        }
        break;
    case 12: /* duplicate a line (several times) */
        if (b->len) {
            size_t lo = line_start(b), hi = line_end(b, lo), times = below(4) ? 1 : 1 + below(64);
            uint8_t tmp[512];
            n = hi - lo;
            if (n > sizeof tmp) n = sizeof tmp;
            memcpy(tmp, b->d + lo, n);
            for (i = 0; i < times; i++) buf_insert(b, lo, tmp, n);
        }
        break;
    case 13: /* delete a line */
        if (b->len) {
            size_t lo = line_start(b);
            buf_erase(b, lo, line_end(b, lo) - lo);
        }
        break;
    case 14: /* swap two lines (move one to another line start) */
        if (b->len) {
            uint8_t tmp[512];
            size_t lo = line_start(b), hi = line_end(b, lo);
            n = hi - lo;
            if (n > sizeof tmp) break;
            memcpy(tmp, b->d + lo, n);
            buf_erase(b, lo, n);
            buf_insert(b, line_start(b), tmp, n);
        }
        break;
    case 15: /* a line of another input at a line start */
        if (c->n) {
            const Input *o = &c->v[below(c->n)];
            Buf ob;
            size_t lo, hi;
            ob.d = o->data, ob.len = o->len, ob.cap = o->len;
            lo = line_start(&ob);
            hi = line_end(&ob, lo);
            buf_insert(b, line_start(b), o->data + lo, hi - lo);
        }
        break;
    case 16: /* CRLF / BOM / tabs */
        switch (below(4)) {
        case 0:
            for (i = 0; i < b->len; i++)
                if (b->d[i] == '\n' && (i == 0 || b->d[i - 1] != '\r') && buf_insert(b, i, "\r", 1)) i++;
            break;
        case 1:
            buf_insert(b, 0, "\xef\xbb\xbf", 3);
            break;
        case 2:
            for (i = 0; i < b->len; i++)
                if (b->d[i] == ' ' && below(3) == 0) b->d[i] = '\t';
            break;
        default:
            if (b->len) b->d[below(b->len)] = '\r';
            break;
        }
        break;
    case 17: /* deep nesting: a whole program */
        gen_nesting(b, 1);
        break;
    case 18: /* deep nesting: a fragment */
        gen_nesting(b, 0);
        break;
    case 19: /* a long legacy chain */
        gen_chain(b);
        break;
    case 20: /* long line: a word repeated */
    {
        const char *w = fuzz_dict[below(FUZZ_DICT_COUNT)];
        size_t times = (size_t)10 << below(14); /* 10 .. 81920 */
        char unit[128];
        snprintf(unit, sizeof unit, "%s%s", w, below(2) ? " " : ", ");
        buf_repeat(b, below(b->len + 1), unit, times);
        break;
    }
    default: /* huge literal or identifier */
    {
        size_t len = (size_t)1 << (4 + below(14)); /* 16 .. 128 Ki */
        at = below(b->len + 1);
        switch (below(4)) {
        case 0:
            buf_repeat(b, at, "9", len);
            break;
        case 1:
            if (buf_insert(b, at, "\"", 1)) {
                buf_repeat(b, at + 1, below(2) ? "a" : "\\n", len);
                buf_insert(b, at + 1 + len, "\"", 1);
            }
            break;
        case 2:
            buf_repeat(b, at, "x", len);
            break;
        default:
            buf_insert(b, at, "0x", 2);
            buf_repeat(b, at + 2, "F", len);
            break;
        }
        break;
    }
    }
}

/* ---- main --------------------------------------------------------------------------- */

/* Free everything main allocated (LeakSanitizer runs after main returns). */
static void release(Corpus *c, PathList *files) {
    size_t k;
    for (k = 0; k < c->n; k++) free(c->v[k].data);
    free(c->v);
    for (k = 0; k < files->n; k++) free(files->v[k]);
    free(files->v);
#if FUZZ_HAVE_COV
    free(g_virgin);
    g_virgin = NULL;
#endif
}

static int parse_flag(const char *a, Opts *o) {
    const char *v = strchr(a, '=');
    size_t k;
    if (a[0] != '-' || a[1] == '\0' || !v) return 0;
    k = (size_t)(v - a);
    v++;
#define IS(name) (k == sizeof(name) - 1 && strncmp(a, name, k) == 0)
    if (IS("-seed")) o->seed = strtoull(v, NULL, 10), o->have_seed = 1;
    else if (IS("-max_total_time")) o->max_total_time = atof(v);
    else if (IS("-runs")) o->runs = strtoull(v, NULL, 10);
    else if (IS("-max_len")) o->max_len = (size_t)strtoull(v, NULL, 10);
    else if (IS("-timeout")) o->timeout = (unsigned)strtoul(v, NULL, 10);
    else if (IS("-slow")) o->slow = atof(v);
    else if (IS("-rss_limit_mb")) o->rss_limit_mb = strtoul(v, NULL, 10);
    else if (IS("-artifact_prefix")) o->artifact_prefix = v;
    else if (IS("-ext")) o->ext = v;
    else if (IS("-replay")) o->replay = atoi(v);
    else fprintf(stderr, "standalone: ignoring the libFuzzer flag %s\n", a);
#undef IS
    return 1;
}

int main(int argc, char **argv) {
    Opts o;
    Corpus corpus = {0, 0, 0, 0};
    PathList files = {0, 0, 0};
    int i, nfiles = 0, ndirs = 0;
    size_t k;
    double t0, last;
    unsigned long long execs = 0, added = 0;
    Buf b;

    memset(&o, 0, sizeof o);
    o.max_len = (size_t)1 << 20;
    o.timeout = 25;
    o.slow = 5;
    o.rss_limit_mb = 2048;
    o.artifact_prefix = "./";
    o.ext = "";
    for (i = 1; i < argc; i++) {
        struct stat st;
        if (parse_flag(argv[i], &o)) continue;
        if (argv[i][0] == '-') {
            fprintf(stderr, "standalone: unknown argument %s (flags are -name=value)\n", argv[i]);
            return 2;
        }
        if (stat(argv[i], &st) != 0) {
            fprintf(stderr, "standalone: %s: %s\n", argv[i], strerror(errno));
            return 2;
        }
        if (S_ISDIR(st.st_mode)) ndirs++;
        else nfiles++;
    }
    {
        const char *slash = strrchr(argv[0], '/');
        snprintf(g_name, sizeof g_name, "%s", slash ? slash + 1 : argv[0]);
    }
    if (nfiles > 0 && ndirs == 0) o.replay = 1;
    if (strlen(o.artifact_prefix) >= sizeof g_artifact_prefix) {
        fprintf(stderr, "standalone: -artifact_prefix too long\n");
        return 2;
    }
    strcpy(g_artifact_prefix, o.artifact_prefix);
    /* fuzz_check follows imports: no search path from the environment */
    unsetenv("ARNOLDC_STD");
    unsetenv("ARNOLDC_PATH");
    install_handlers();

    for (i = 1; i < argc; i++) {
        struct stat st;
        if (argv[i][0] == '-') continue;
        if (stat(argv[i], &st) == 0 && S_ISDIR(st.st_mode)) walk_dir(argv[i], o.replay ? "" : o.ext, &files);
        else paths_push(&files, xstrdup(argv[i]));
    }
    for (k = 0; k < files.n; k++) {
        size_t len = 0;
        uint8_t *data = read_file(files.v[k], o.max_len, &len);
        if (!data) continue;
        corpus_add(&corpus, data, len, files.v[k]);
        free(data);
    }
    corpus.nseeds = corpus.n;

    t0 = now_s();
    if (o.replay) {
        for (k = 0; k < corpus.n; k++) (void)run_one(&o, corpus.v[k].data, corpus.v[k].len, corpus.v[k].name);
        fprintf(stderr, "standalone[%s]: replayed %zu input(s) in %.1fs: no crash\n", g_name, corpus.n,
                now_s() - t0);
        release(&corpus, &files);
        return 0;
    }

    if (!o.have_seed) o.seed = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 32);
    g_rng = o.seed;
    fprintf(stderr,
            "standalone[%s]: seed %llu, %zu seed input(s), coverage %s, max_len %zu, max_total_time %.0fs, "
            "artifacts %s\n",
            g_name, (unsigned long long)o.seed, corpus.n,
            FUZZ_HAVE_COV ? "on" : "off (blind mutation)", o.max_len, o.max_total_time, o.artifact_prefix);
    if (corpus.n == 0) corpus_add(&corpus, (const uint8_t *)"", 0, "(empty)");
    for (k = 0; k < corpus.n; k++) (void)run_one(&o, corpus.v[k].data, corpus.v[k].len, corpus.v[k].name);
    fprintf(stderr, "standalone[%s]: seeds done in %.1fs, %zu edges\n", g_name, now_s() - t0, g_edges);

    b.cap = o.max_len;
    b.d = xmalloc(b.cap);
    last = now_s();
    for (;;) {
        const Input *base;
        unsigned nmut, m;
        double t = now_s();
        if (o.runs && execs >= o.runs) break;
        if (o.max_total_time > 0 && t - t0 >= o.max_total_time) break;
        if (t - last >= 10.0) {
            fprintf(stderr, "#%llu\tcov: %zu corp: %zu (+%llu) exec/s: %.0f rss: %luMb slow: %llu\n", execs, g_edges,
                    corpus.n, added, (double)execs / (t - t0), rss_mb(), g_slow);
            last = t;
        }
        /* a third of the time, one of the inputs this run discovered */
        if (corpus.n > corpus.nseeds && below(3) == 0) base = &corpus.v[corpus.nseeds + below(corpus.n - corpus.nseeds)];
        else base = &corpus.v[below(corpus.n)];
        b.len = base->len < b.cap ? base->len : b.cap;
        memcpy(b.d, base->data, b.len);
        nmut = 1u << below(5);
        for (m = 0; m < nmut; m++) mutate_once(&b, &corpus);
        execs++;
        /* large inputs are run but not kept: mutating them would slow
         * every later execution down */
        if (run_one(&o, b.d, b.len, "mutant") && corpus.n < CORPUS_MAX && b.len <= CORPUS_KEEP_MAX) {
            corpus_add(&corpus, b.d, b.len, "mutant");
            added++;
        }
    }
    {
        double dt = now_s() - t0;
        fprintf(stderr,
                "standalone[%s]: done: %llu executions in %.0fs (%.0f exec/s), %zu edges, corpus %zu (+%llu), %llu "
                "slow input(s), no crash\n",
                g_name, execs, dt, dt > 0 ? (double)execs / dt : 0.0, g_edges, corpus.n, added, g_slow);
    }
    free(b.d);
    release(&corpus, &files);
    return 0;
}
