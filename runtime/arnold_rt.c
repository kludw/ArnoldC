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

#include "arnold_rt_api.h"

#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
    case AR_PANIC_SIGNAL: return "segmentation fault (null dereference or stack overflow)";
    case AR_PANIC_MOD_ZERO: return "I LET HIM GO BY ZERO";
    case AR_PANIC_LEGACY_LOAD: return "ArnoldC 1.x could not run this program";
    default: return "runtime error";
    }
}

static bool ar_panic_should_abort(void) {
    const char *e = getenv("ARNOLDC_PANIC");
    return e && strcmp(e, "abort") == 0;
}

void ar_panic(int kind, const char *file, int line, int col, const char *msg) {
    fflush(stdout);
    if (kind == AR_PANIC_EXPLICIT && msg)
        fprintf(stderr, "WHAT THE FUCK DID I DO WRONG: %s", msg);
    else if (msg)
        fprintf(stderr, "WHAT THE FUCK DID I DO WRONG: %s: %s", ar_panic_text(kind), msg);
    else
        fprintf(stderr, "WHAT THE FUCK DID I DO WRONG: %s", ar_panic_text(kind));
    if (file && col > 0) fprintf(stderr, " (%s:%d:%d)", file, line, col);
    else if (file) fprintf(stderr, " (%s:%d)", file, line);
    fputc('\n', stderr);
    fflush(stderr);
    if (ar_panic_should_abort()) abort();
    exit(1);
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

static void ar_fault_handler(int sig) {
    static const char msg[] =
        "WHAT THE FUCK DID I DO WRONG: segmentation fault (null dereference or stack overflow)\n";
    /* §7: panics, including caught signals, exit 1 after flushing stdout.
     * fflush is not async-signal-safe; it is a deliberate best effort so the
     * program's earlier output is not lost (faults in generated code do not
     * happen inside stdio). */
    fflush(stdout);
    ar_write_all(2, msg, sizeof msg - 1);
    if (ar_panic_should_abort()) {
        signal(sig, SIG_DFL);
        abort();
    }
    _exit(1);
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
    sa.sa_handler = ar_fault_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_ONSTACK | SA_NODEFER | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}
#endif

void ar_rt_init(int argc, char **argv) {
    ar_argc_ = argc;
    ar_argv_ = argv;
    (void)ar_argc_;
    (void)ar_argv_;
#ifndef AR_RT_UNDER_SANITIZER
    ar_install_fault_handler();
#endif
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
void *ar_alloc(size_t count, size_t size, const char *file, int line, int col) {
    void *p;
    if (size != 0 && count > SIZE_MAX / size) ar_panic(AR_PANIC_OOM, file, line, col, "allocation size overflows");
    if (count == 0 || size == 0) count = size = 1;
    p = calloc(count, size);
    if (!p) ar_panic(AR_PANIC_OOM, file, line, col, (const char *)0);
    return p;
}

void ar_free(void *p) { free(p); }

/* ---- stdio / errno shims ---------------------------------------------------------- */
void *ar_stdin(void) { return stdin; }
void *ar_stdout(void) { return stdout; }
void *ar_stderr(void) { return stderr; }
int *ar_errno_location(void) { return &errno; }
