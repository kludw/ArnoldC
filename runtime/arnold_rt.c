/* arnold_rt.c - the ArnoldC 2 runtime (§2, §4.11).
 *
 * A separate translation unit, compiled once per cache key by the driver
 * (driver/rtcache.c) and linked into every program. Unlike generated code it
 * may include libc headers; the generated TU only sees arnold_rt_api.h.
 *
 * Contents: printing, the legacy read-int, panics, the SIGSEGV/SIGBUS handler
 * on an alternate signal stack, ar_alloc, and the stdio/errno shims.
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
#include <inttypes.h>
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
