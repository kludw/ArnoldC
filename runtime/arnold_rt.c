/* arnold_rt.c - the ArnoldC 2 runtime (§2, §4.11).
 *
 * A separate translation unit, compiled once per cache key by the driver
 * (driver/rtcache.c) and linked into every program. Unlike generated code it
 * may include libc headers; the generated TU only sees arnold_rt_api.h.
 *
 * Contents: printing (M3: floats in the shortest round-trip form), the
 * legacy read-int, panics, the SIGSEGV/SIGBUS handler on an alternate signal
 * stack, ar_alloc, the stdio/errno shims and (M3) ar_fmod_* and ar_exit. It
 * uses libm (fmod / fmodf): the driver links -lm.
 * M4 (API 4): main's argument slice (ar_args), pointer and byte printing,
 * the access panics (ar_panic_index / ar_panic_slice), counted allocation
 * (ar_alloc_s / ar_alloc_u), and a signal handler that tells a null
 * dereference (fault address below 4096) from a stack overflow (fault
 * address in or just below the main thread's stack) from any other fault.
 * M7 (API 7): ar_panic_str (run-time str panic messages) and ar_args_ptr /
 * ar_args_len (std/os.args).
 * Every exported symbol starts with ar_.
 *
 * This file is the runtime, not the compiler: the "no mutable globals" rule
 * of src/ does not apply, but the little state there is stays file-static.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#  undef _POSIX_C_SOURCE
#  define _POSIX_C_SOURCE 200809L
#endif
/* sigaltstack / SA_ONSTACK are XSI. */
#if !defined(_XOPEN_SOURCE) || _XOPEN_SOURCE < 700
#  undef _XOPEN_SOURCE
#  define _XOPEN_SOURCE 700
#endif
#ifndef _DARWIN_C_SOURCE
#  define _DARWIN_C_SOURCE 1
#endif
/* glibc: the register names of mcontext_t (`sp`, `gregs`) for the fault
 * handler's stack-pointer check. */
#ifndef _DEFAULT_SOURCE
#  define _DEFAULT_SOURCE 1
#endif

#include "arnold_rt_api.h"

#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#  include <ucontext.h>
#  define AR_RT_FAULT_SP 1
#endif

/* ---- sanitizer detection ----------------------------------------------------- */
/* Under a sanitizer the runtime leaves SIGSEGV/SIGBUS to the sanitizer's own
 * handler (§2). The driver also passes -DAR_RT_SANITIZED when it builds the
 * runtime with -fsanitize=..., which covers compilers without feature macros. */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#  define AR_RT_UNDER_SANITIZER 1
#endif
#if defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || \
      __has_feature(memory_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#    ifndef AR_RT_UNDER_SANITIZER
#      define AR_RT_UNDER_SANITIZER 1
#    endif
#  endif
#endif
#if defined(AR_RT_SANITIZED) && !defined(AR_RT_UNDER_SANITIZER)
#  define AR_RT_UNDER_SANITIZER 1
#endif

/* ---- state ---------------------------------------------------------------------- */
static int ar_argc_;
static char **ar_argv_;
static ar_str_slice ar_args_;       /* M4: built once by ar_rt_init */
#ifndef AR_RT_UNDER_SANITIZER
static uintptr_t ar_stack_hi_;      /* M4: an address near the top of the main stack */
static uintptr_t ar_stack_lo_;      /* M4: lowest address still counted as the stack */
static uintptr_t ar_stack_lim_;     /* M4: the top minus RLIMIT_STACK */
static uintptr_t ar_stack_mid_;     /* M4: halfway between the top and the limit */
#endif

/* ---- panics ---------------------------------------------------------------------- */
static const char *ar_panic_text(int kind) {
    switch (kind) {
    case AR_PANIC_EXPLICIT: return "panic";
    case AR_PANIC_DIV_ZERO: return "HE HAD TO SPLIT BY ZERO";
    case AR_PANIC_BAD_INPUT: return "bad numeric input";
    case AR_PANIC_BOUNDS: return "index out of bounds";
    case AR_PANIC_NULL: return "null dereference";
    case AR_PANIC_ASSERT: return "assertion failed";
    case AR_PANIC_OOM: return "out of memory";
    case AR_PANIC_ZERO_STEP: return "TWO WEEKS with a zero step";
    case AR_PANIC_SIGNAL: return "segmentation fault";
    case AR_PANIC_MOD_ZERO: return "I LET HIM GO BY ZERO";
    case AR_PANIC_LEGACY_LOAD: return "ArnoldC 1.x could not run this program";
    case AR_PANIC_SLICE: return "slice bounds out of range";
    case AR_PANIC_STACK_OVERFLOW: return "stack overflow";
    case AR_PANIC_NULL_FN: return "null function call"; /* M5 */
    default: return "runtime error";
    }
}

static bool ar_panic_should_abort(void) {
    const char *e = getenv("ARNOLDC_PANIC");
    return e && strcmp(e, "abort") == 0;
}

/* The rest of a panic line: <text> (<file>:<line>[:<col>]), newline, then
 * exit 1 (ARNOLDC_PANIC=abort: abort()). */
static AR_NORETURN void ar_panic_finish(const char *text, const char *file, int line, int col) {
    fprintf(stderr, "%s", text);
    if (file && col > 0) fprintf(stderr, " (%s:%d:%d)", file, line, col);
    else if (file) fprintf(stderr, " (%s:%d)", file, line);
    fputc('\n', stderr);
    fflush(stderr);
    if (ar_panic_should_abort()) abort();
    exit(1);
}

static AR_NORETURN void ar_panic_text_at(const char *text, const char *file, int line, int col) {
    fflush(stdout);
    fputs("WHAT THE FUCK DID I DO WRONG: ", stderr);
    ar_panic_finish(text, file, line, col);
}

void ar_panic(int kind, const char *file, int line, int col, const char *msg) {
    if (kind == AR_PANIC_EXPLICIT && msg) ar_panic_text_at(msg, file, line, col);
    if (!msg) ar_panic_text_at(ar_panic_text(kind), file, line, col);
    fflush(stdout);
    fprintf(stderr, "WHAT THE FUCK DID I DO WRONG: %s: ", ar_panic_text(kind));
    ar_panic_finish(msg, file, line, col);
}

/* M7 (API 7): a panic with a run-time str message (arnold_rt_api.h). */
void ar_panic_str(int kind, const char *file, int line, int col, const char *detail, const uint8_t *msg, size_t len) {
    fflush(stdout);
    fputs("WHAT THE FUCK DID I DO WRONG: ", stderr);
    if (kind != AR_PANIC_EXPLICIT) fprintf(stderr, "%s: ", ar_panic_text(kind));
    if (detail) fprintf(stderr, "%s: ", detail);
    if (msg && len) fwrite(msg, 1, len, stderr);
    ar_panic_finish("", file, line, col);
}

/* M4: a bound as written: signed values (sign flag set) print with their
 * sign, so index -1 reads "-1", not 18446744073709551615. */
static void ar_fmt_bound(char *buf, size_t cap, uint64_t v, int is_signed) {
    if (is_signed) {
        int64_t s;
        memcpy(&s, &v, sizeof s);
        snprintf(buf, cap, "%" PRId64, s);
    } else {
        snprintf(buf, cap, "%" PRIu64, v);
    }
}

void ar_panic_index(uint64_t i, int i_signed, size_t len, const char *file, int line, int col) {
    char is[32], text[128];
    ar_fmt_bound(is, sizeof is, i, i_signed);
    snprintf(text, sizeof text, "index out of bounds: index %s, length %zu", is, len);
    ar_panic_text_at(text, file, line, col);
}

void ar_panic_slice(uint64_t lo, int lo_signed, uint64_t hi, int hi_signed, size_t len, const char *file, int line,
                    int col) {
    char ls[32], hs[32], text[160];
    ar_fmt_bound(ls, sizeof ls, lo, lo_signed);
    ar_fmt_bound(hs, sizeof hs, hi, hi_signed);
    snprintf(text, sizeof text, "slice bounds out of range [%s:%s] with length %zu", ls, hs, len);
    ar_panic_text_at(text, file, line, col);
}

/* ---- signal handler ----------------------------------------------------------- */
#ifndef AR_RT_UNDER_SANITIZER
static void ar_write_all(int fd, const char *s, size_t n) {
    while (n > 0) {
        ssize_t w = write(fd, s, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return;
        }
        s += (size_t)w;
        n -= (size_t)w;
    }
}

/* M4: what a fault at `addr` was (arnold_rt_api.h "SIGNALS"): the first
 * page is never mapped, so an access there is a null dereference (also
 * p[i] / auto-deref through a null p with a small offset); an address in
 * the far (low) half of the main thread's stack reservation, or in the
 * guard area just below it, is a stack overflow (the stack grows down, so
 * an overflow faults near the limit, never near the top); anything else,
 * including a run off the TOP of the stack (an unchecked p[0:n] read past
 * a local buffer), is a plain segmentation fault. */
static const char *ar_fault_text(uintptr_t addr, uintptr_t sp) {
    if (addr < 4096u) return "WHAT THE FUCK DID I DO WRONG: null dereference\n";
    if (ar_stack_hi_ && addr >= ar_stack_lo_ && addr < ar_stack_mid_)
        return "WHAT THE FUCK DID I DO WRONG: stack overflow\n";
    /* A frame larger than the slack (a big local array; gcc does not probe
     * the stack page by page as Apple clang does) faults far below the
     * guard area: still a stack overflow when the faulting thread's stack
     * pointer is itself past the limit and the fault lies between it (less
     * a red zone) and the top. */
    if (sp && ar_stack_hi_ && sp < ar_stack_lim_ && sp <= addr + 65536u && addr <= ar_stack_hi_)
        return "WHAT THE FUCK DID I DO WRONG: stack overflow\n";
    return "WHAT THE FUCK DID I DO WRONG: segmentation fault\n";
}

/* The stack pointer at the fault, from the signal context (0: unknown). */
static uintptr_t ar_fault_sp(void *uctx) {
#if defined(AR_RT_FAULT_SP)
    const ucontext_t *uc = (const ucontext_t *)uctx;
    if (!uc) return 0;
#  if defined(__x86_64__)
    return (uintptr_t)uc->uc_mcontext.gregs[15]; /* REG_RSP */
#  else
    return (uintptr_t)uc->uc_mcontext.sp;
#  endif
#else
    (void)uctx;
    return 0;
#endif
}

static void ar_fault_handler(int sig, siginfo_t *info, void *uctx) {
    const char *msg = ar_fault_text(info ? (uintptr_t)info->si_addr : (uintptr_t)1 << 20, ar_fault_sp(uctx));
    /* §7: panics, including caught signals, exit 1 after flushing stdout.
     * fflush is not async-signal-safe; it is a deliberate best effort so the
     * program's earlier output is not lost (faults in generated code do not
     * happen inside stdio). */
    fflush(stdout);
    ar_write_all(2, msg, strlen(msg));
    if (ar_panic_should_abort()) {
        /* the default action (a core dump) on return: SA_RESETHAND already
         * restored it, and the faulting instruction runs again */
        signal(sig, SIG_DFL);
        return;
    }
    _exit(1);
}

/* The main thread's stack range, from an address near its top (a local of
 * ar_rt_init, called first thing by the generated main) and RLIMIT_STACK
 * (unlimited or unknown: 4 GiB), plus 16 MiB below for the guard area and
 * the frame that overflowed. */
static void ar_note_stack(uintptr_t hi) {
    struct rlimit rl;
    uintptr_t size = (uintptr_t)1 << 32, slack = (uintptr_t)16 << 20;
    if (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < ((rlim_t)1 << 40))
        size = (uintptr_t)rl.rlim_cur;
    ar_stack_hi_ = hi;
    ar_stack_lo_ = hi > size + slack ? hi - size - slack : 0;
    ar_stack_lim_ = hi > size ? hi - size : 0;
    ar_stack_mid_ = hi > size / 2u ? hi - size / 2u : 0;
}

static void ar_install_fault_handler(void) {
    stack_t ss;
    struct sigaction sa;
    /* SIGSTKSZ is not a constant on recent glibc; use a generous fixed size. */
    size_t size = 64u * 1024u;
    if ((size_t)SIGSTKSZ > size) size = (size_t)SIGSTKSZ;
    memset(&ss, 0, sizeof ss);
    ss.ss_sp = malloc(size); /* lives for the whole process */
    if (!ss.ss_sp) return;
    ss.ss_size = size;
    ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) != 0) return;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = ar_fault_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}
#endif

/* M4: main's `args: []str` (argv's own bytes, lengths by strlen). */
static void ar_build_args(int argc, char **argv) {
    ar_str *a;
    int i;
    if (argc <= 0 || !argv) return;
    a = (ar_str *)calloc((size_t)argc, sizeof *a);
    if (!a) ar_panic(AR_PANIC_OOM, NULL, 0, 0, (const char *)0);
    for (i = 0; i < argc; i++) {
        const char *s = argv[i] ? argv[i] : "";
        a[i].ptr = (const uint8_t *)s;
        a[i].len = strlen(s);
    }
    ar_args_.ptr = a;
    ar_args_.len = (size_t)argc;
}

ar_str_slice ar_args(void) { return ar_args_; }
ar_str *ar_args_ptr(void) { return ar_args_.ptr; } /* M7 (API 7): std/os.args */
size_t ar_args_len(void) { return ar_args_.len; }

void ar_rt_init(int argc, char **argv) {
    volatile char top = 0;
    ar_argc_ = argc;
    ar_argv_ = argv;
    (void)ar_argc_;
    (void)ar_argv_;
    ar_build_args(argc, argv);
#ifndef AR_RT_UNDER_SANITIZER
    ar_note_stack((uintptr_t)&top);
    ar_install_fault_handler();
#endif
    (void)top;
}

/* ---- printing -------------------------------------------------------------------- */
void ar_print_str(const char *p, size_t len) {
    if (len) fwrite(p, 1, len, stdout);
}

void ar_print_i64(int64_t v) { printf("%" PRId64, v); }

void ar_print_u64(uint64_t v) { printf("%" PRIu64, v); }

void ar_print_newline(void) { putchar('\n'); }

static FILE *ar_stream(int stream) {
    if (stream == AR_STREAM_STDERR) {
        fflush(stdout); /* keep the two streams in program order on a terminal */
        return stderr;
    }
    return stdout;
}

void ar_write_str(int stream, const char *p, size_t len) {
    FILE *f = ar_stream(stream);
    if (len) fwrite(p, 1, len, f);
}

void ar_write_i64(int stream, int64_t v) { fprintf(ar_stream(stream), "%" PRId64, v); }

void ar_write_u64(int stream, uint64_t v) { fprintf(ar_stream(stream), "%" PRIu64, v); }

void ar_write_bool(int stream, bool v) { fputc(v ? '1' : '0', ar_stream(stream)); }

void ar_write_newline(int stream) { fputc('\n', ar_stream(stream)); }

/* M4: "0x" + lowercase hex, no padding; null is "0x0" everywhere (%p differs
 * between libcs: "(nil)", "0x0", zero-padded). */
void ar_write_ptr(int stream, const volatile void *p) {
    char buf[2 + 2 * sizeof(uintptr_t)];
    uintptr_t v = (uintptr_t)p;
    size_t n = sizeof buf;
    do {
        buf[--n] = "0123456789abcdef"[v & 15u];
        v >>= 4;
    } while (v != 0);
    buf[--n] = 'x';
    buf[--n] = '0';
    fwrite(buf + n, 1, sizeof buf - n, ar_stream(stream));
}

void ar_write_bytes(int stream, const uint8_t *p, size_t len) {
    FILE *f = ar_stream(stream);
    if (len && p) fwrite(p, 1, len, f);
}

/* ---- float printing (M3, §4.11; layout rules in arnold_rt_api.h) ------------------ */

/* Copy the n bytes of s into buf (truncated to cap - 1, always terminated
 * when cap > 0); returns n. */
static size_t ar_fmt_copy(char *buf, size_t cap, const char *s, size_t n) {
    if (cap > 0) {
        size_t k = n < cap - 1 ? n : cap - 1;
        memcpy(buf, s, k);
        buf[k] = '\0';
    }
    return n;
}

/* Lay out the significant digits d[0..nd) (no trailing zeros, nd >= 1) of a
 * value d0.d1d2... x 10^e like JavaScript's Number::toString, with C's
 * exponent spelling (sign and at least two digits). */
static size_t ar_fmt_layout(char *buf, size_t cap, bool neg, const char *d, int nd, int e) {
    char out[AR_FLOAT_BUF + 16];
    size_t n = 0;
    int i;
    if (neg) out[n++] = '-';
    if (e >= -6 && e < 21) {
        if (e >= nd - 1) {
            for (i = 0; i < nd; i++) out[n++] = d[i];
            for (i = 0; i < e - nd + 1; i++) out[n++] = '0';
        } else if (e >= 0) {
            for (i = 0; i <= e; i++) out[n++] = d[i];
            out[n++] = '.';
            for (i = e + 1; i < nd; i++) out[n++] = d[i];
        } else {
            out[n++] = '0';
            out[n++] = '.';
            for (i = 0; i < -e - 1; i++) out[n++] = '0';
            for (i = 0; i < nd; i++) out[n++] = d[i];
        }
    } else {
        unsigned ae = (unsigned)(e < 0 ? -e : e);
        out[n++] = d[0];
        if (nd > 1) {
            out[n++] = '.';
            for (i = 1; i < nd; i++) out[n++] = d[i];
        }
        out[n++] = 'e';
        out[n++] = e < 0 ? '-' : '+';
        if (ae >= 100) out[n++] = (char)('0' + ae / 100);
        out[n++] = (char)('0' + ae / 10 % 10);
        out[n++] = (char)('0' + ae % 10);
    }
    return ar_fmt_copy(buf, cap, out, n);
}

/* nan / inf / -inf / 0 / -0: 0 when v is finite and nonzero. */
static size_t ar_fmt_special(char *buf, size_t cap, double v, bool sign) {
    if (v != v) return ar_fmt_copy(buf, cap, "nan", 3);
    if (v == 0.0) return sign ? ar_fmt_copy(buf, cap, "-0", 2) : ar_fmt_copy(buf, cap, "0", 1);
    if (v > DBL_MAX) return ar_fmt_copy(buf, cap, "inf", 3);
    if (v < -DBL_MAX) return ar_fmt_copy(buf, cap, "-inf", 4);
    return 0;
}

/* SHORTEST ROUND-TRIP DIGITS (§4.11: "the shortest form that round-trips",
 * closest to the value among the shortest).
 *
 * For n = 1, 2, ... the n-significant-digit decimals nearest to v on either
 * side - the floor and the ceiling of v on the n-digit grid of v's decade -
 * are the only n-digit candidates: the set of decimals that read back as v
 * is an interval around v, so if any n-digit decimal is in it, the floor or
 * the ceiling is too. C's "%.*e" gives c0, the correctly rounded n-digit
 * decimal, which is one of the two (the one closer to v; ties to even). The
 * other is c0 with its last digit decreased or increased by one, except
 * when the rounding carried into the next decade (c0 = 1.00..e(E) while
 * v < 10^E): then the floor is 9.99..9e(E-1) with n nines. At an exact power
 * of two the interval is asymmetric (the gap below is half the gap above),
 * so the shortest decimal may be a neighbour of c0: 2^-24 is exactly
 * 5.9604644775390625e-08; the correctly rounded 16-digit c0 ...062e-08 lies
 * below the interval, its neighbour ...063e-08 reads back, so 16 digits
 * suffice where trying c0 alone needs 17 (46 powers of two among the
 * doubles, 3 among the floats: tests/lang/m3/float/
 * print_powers_of_two.arnoldc). Preference among the candidates that read
 * back as v: c0 (it is the closest); else the carried floor (closer to c0
 * than c0 - 1); else c0 - 1; else c0 + 1 (at most one of the last two can
 * read back when c0 does not: they lie on opposite sides of c0).
 *
 * A candidate is m x 10^s with m < 10^18 (uint64_t). */
typedef struct ArDec {
    uint64_t m;
    int s;
} ArDec;

/* "d.ddde+XX" (no sign; v is positive) -> m (n digits) and the scale s. */
static ArDec ar_dec_parse(const char *t) {
    ArDec d;
    int nd = 0, e = 0, esign = 1;
    d.m = 0;
    for (; *t && *t != 'e' && *t != 'E'; t++)
        if (*t >= '0' && *t <= '9') {
            d.m = d.m * 10u + (uint64_t)(*t - '0');
            nd++;
        }
    if (*t) t++;
    if (*t == '-' || *t == '+') {
        if (*t == '-') esign = -1;
        t++;
    }
    for (; *t >= '0' && *t <= '9'; t++) e = e * 10 + (*t - '0');
    d.s = esign * e - (nd - 1);
    return d;
}

/* Does the decimal d read back as v (f32: as the float v)? */
static bool ar_dec_roundtrips(ArDec d, double v, bool f32) {
    char t[48];
    if (d.m == 0) return false;
    snprintf(t, sizeof t, "%" PRIu64 "e%d", d.m, d.s);
    if (f32) return (double)strtof(t, NULL) == v;
    return strtod(t, NULL) == v;
}

/* The shortest closest decimal of the finite positive v (f32: v is a float
 * widened exactly to double), laid out per arnold_rt_api.h. */
static size_t ar_fmt_shortest(char *buf, size_t cap, bool neg, double v, bool f32) {
    char t[48], d[24];
    int n, nd, i;
    ArDec c0, cand[4], best;
    uint64_t p10 = 1, m;
    bool done = false;
    best.m = 0;
    best.s = 0;
    for (n = 1; n <= (f32 ? 9 : 17) && !done; n++, p10 *= 10u) {
        int k = 0;
        snprintf(t, sizeof t, "%.*e", n - 1, v);
        c0 = ar_dec_parse(t);
        cand[k++] = c0;
        if (c0.m == p10) { /* 1.00..0: the floor may lie in the decade below */
            cand[k].m = p10 * 10u - 1u;
            cand[k++].s = c0.s - 1;
        }
        cand[k].m = c0.m - 1u; /* 0 when c0.m == 1 (never round-trips) */
        cand[k++].s = c0.s;
        cand[k].m = c0.m + 1u;
        cand[k++].s = c0.s;
        best = c0; /* 17 (9) digits always read back: never kept unchecked */
        for (i = 0; i < k && !done; i++) {
            if (ar_dec_roundtrips(cand[i], v, f32)) {
                best = cand[i];
                done = true;
            }
        }
    }
    m = best.m;
    while (m % 10u == 0 && m != 0) {
        m /= 10u;
        best.s++;
    }
    nd = 0;
    for (; m != 0 && nd < (int)sizeof d; m /= 10u) d[nd++] = (char)('0' + (int)(m % 10u));
    for (i = 0; i < nd / 2; i++) {
        char c = d[i];
        d[i] = d[nd - 1 - i];
        d[nd - 1 - i] = c;
    }
    return ar_fmt_layout(buf, cap, neg, d, nd, best.s + nd - 1);
}

size_t ar_format_f64(char *buf, size_t cap, double v) {
    uint64_t bits;
    size_t s;
    memcpy(&bits, &v, sizeof bits);
    if ((s = ar_fmt_special(buf, cap, v, (bits >> 63) != 0)) != 0) return s;
    return ar_fmt_shortest(buf, cap, v < 0, v < 0 ? -v : v, false);
}

size_t ar_format_f32(char *buf, size_t cap, float v) {
    uint32_t bits;
    size_t s;
    memcpy(&bits, &v, sizeof bits);
    if ((s = ar_fmt_special(buf, cap, (double)v, (bits >> 31) != 0)) != 0) return s;
    /* (double)v is exact, so "%.*e" of it is the correctly rounded n-digit
     * form of the float itself */
    return ar_fmt_shortest(buf, cap, v < 0, v < 0 ? -(double)v : (double)v, true);
}

void ar_write_f64(int stream, double v) {
    char b[AR_FLOAT_BUF];
    size_t n = ar_format_f64(b, sizeof b, v);
    fwrite(b, 1, n, ar_stream(stream));
}

void ar_write_f32(int stream, float v) {
    char b[AR_FLOAT_BUF];
    size_t n = ar_format_f32(b, sizeof b, v);
    fwrite(b, 1, n, ar_stream(stream));
}

void ar_print_f64(double v) { ar_write_f64(AR_STREAM_STDOUT, v); }

void ar_print_f32(float v) { ar_write_f32(AR_STREAM_STDOUT, v); }

/* ---- float remainder (M3, §4.2) ------------------------------------------------------ */
float ar_fmod_f32(float a, float b) { return fmodf(a, b); }

double ar_fmod_f64(double a, double b) { return fmod(a, b); }

/* ---- exit (M3: I WON'T BE BACK) ------------------------------------------------------ */
void ar_exit(int32_t code) {
    fflush(stdout);
    fflush(stderr);
    exit((int)code);
}

/* ---- read-int (§4.11) ------------------------------------------------------------ */
static bool ar_is_space(int ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\v' || ch == '\f' || ch == '\r';
}

int32_t ar_read_int(const char *file, int line, int col) {
    int ch;
    bool neg = false;
    int64_t mag = 0;
    unsigned digits = 0;
    /* Interactive programs: a prompt printed without a newline must be
     * visible before we block on input. */
    fflush(stdout);
    do {
        ch = getc(stdin);
    } while (ch != EOF && ar_is_space(ch));
    if (ch == '+' || ch == '-') {
        neg = ch == '-';
        ch = getc(stdin);
    }
    while (ch >= '0' && ch <= '9') {
        mag = mag * 10 + (ch - '0');
        if (mag > (int64_t)INT32_MAX + 1) ar_panic(AR_PANIC_BAD_INPUT, file, line, col, "value out of range");
        digits++;
        ch = getc(stdin);
    }
    if (digits == 0) {
        if (ch == EOF) ar_panic(AR_PANIC_BAD_INPUT, file, line, col, "end of input");
        ar_panic(AR_PANIC_BAD_INPUT, file, line, col, (const char *)0);
    }
    if (ch != EOF) {
        if (!ar_is_space(ch)) ar_panic(AR_PANIC_BAD_INPUT, file, line, col, (const char *)0);
        ungetc(ch, stdin); /* the delimiter is not consumed */
    }
    if (!neg && mag > (int64_t)INT32_MAX) ar_panic(AR_PANIC_BAD_INPUT, file, line, col, "value out of range");
    return (int32_t)(neg ? -mag : mag);
}

/* ---- heap ------------------------------------------------------------------------- */
/* Objects stay below PTRDIFF_MAX bytes, so a pointer difference within one
 * is always representable (isize). M5: `align` is _Alignof the element
 * type; malloc's own alignment (16 on every LP64 target the driver
 * supports) covers everything up to AR_RT_MALLOC_ALIGN, an @align(n)
 * record above it goes through posix_memalign (zeroed by hand; free still
 * releases it). */
#define AR_RT_MALLOC_ALIGN 16u
void *ar_alloc(size_t count, size_t size, size_t align, const char *file, int line, int col) {
    void *p;
    if (size != 0 && count > (size_t)PTRDIFF_MAX / size)
        ar_panic(AR_PANIC_OOM, file, line, col, "allocation size overflows");
    if (count == 0 || size == 0) count = size = 1;
    if (align > AR_RT_MALLOC_ALIGN) {
        /* align is a power of two (a C type's alignment), so a multiple of
         * sizeof(void *) as posix_memalign wants */
        p = NULL;
        if (posix_memalign(&p, align, count * size) != 0) p = NULL;
        if (p) memset(p, 0, count * size);
    } else {
        p = calloc(count, size);
    }
    if (!p) ar_panic(AR_PANIC_OOM, file, line, col, (const char *)0);
    return p;
}

/* M4: REMEMBER IT FOR YOU WHOLESALE(T, n): n == 0 is the empty slice (NULL,
 * nothing allocated, so nothing to free or leak). */
void *ar_alloc_u(uint64_t n, size_t size, size_t align, const char *file, int line, int col) {
    if (n == 0) return NULL;
    if (n > (uint64_t)SIZE_MAX || (size != 0 && (size_t)n > (size_t)PTRDIFF_MAX / size))
        ar_panic(AR_PANIC_OOM, file, line, col, "allocation size overflows");
    return ar_alloc((size_t)n, size, align, file, line, col);
}

void *ar_alloc_s(int64_t n, size_t size, size_t align, const char *file, int line, int col) {
    if (n < 0) ar_panic(AR_PANIC_OOM, file, line, col, "negative length");
    return ar_alloc_u((uint64_t)n, size, align, file, line, col);
}

void ar_free(void *p) { free(p); }

/* ---- stdio / errno shims ---------------------------------------------------------- */
void *ar_stdin(void) { return stdin; }
void *ar_stdout(void) { return stdout; }
void *ar_stderr(void) { return stderr; }
int *ar_errno_location(void) { return &errno; }
int ar_errno_get(void) { return errno; }            /* M6 (API 6) */
void ar_errno_set(int value) { errno = value; }    /* M6 (API 6) */
