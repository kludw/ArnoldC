/* arnold_rt_api.h - ArnoldC 2 runtime interface (§2, §4.11).
 *
 * This text is PASTED verbatim into every generated translation unit (it is
 * never #included from user code) and #included by runtime/arnold_rt.c.
 * It contains exactly four things:
 *   1. the freestanding headers <stdint.h> <stddef.h> <stdbool.h> <stdarg.h>;
 *   2. the AR_* attribute macros;
 *   3. static inline arithmetic helpers with defined semantics:
 *        ar_div_<t>, ar_mod_<t>  checked: a zero divisor panics; INT_MIN / -1
 *                                == INT_MIN, INT_MIN % -1 == 0; % takes the
 *                                dividend's sign (C99+ truncation, as the JVM)
 *        ar_shl_<t>, ar_shr_<t>  count masked to the bit width (any count,
 *                                passed as uint64_t: a negative count of a
 *                                signed type converts modulo 2^64 first),
 *                                computed in the unsigned type of the same
 *                                width and converted back; >> on signed types
 *                                is arithmetic
 *        ar_f2i_<t>              saturating float -> int, NaN -> 0
 *        ar_add_u, ar_sub_u, ar_mul_u, ar_neg_u
 *                                wrapping + - * and unary minus in uint64_t
 *                                (the caller converts the result back to
 *                                the operation's type): a call, so gcc's
 *                                front end never folds a user's constant
 *                                operands into a narrowed signed operation
 *                                and reports -Woverflow
 *        ar_eq_s .. ar_ge_s, ar_eq_u .. ar_ge_u, ar_nz, ar_b2u
 *                                integer comparisons (operands widened to
 *                                int64_t / uint64_t), truth tests (x != 0)
 *                                and bool -> integer: every one the
 *                                generated code makes goes through these,
 *                                so the C compiler's front-end tautology
 *                                checks (gcc -Wtautological-compare on
 *                                `x == x` or `(x | 6) != 0`, -Wtype-limits
 *                                on `u >= 0`, -Wbool-operation on `~` of a
 *                                comparison) see a call, never a pattern
 *                                written by the user's program
 *      for <t> in i8 i16 i32 i64 isize u8 u16 u32 u64 usize (isize is
 *      ptrdiff_t, usize is size_t). `file`/`line`/`col` arguments are the
 *      .arnoldc position: generated code passes __FILE__ and __LINE__ (which
 *      #line directives map back to the source) and the 1-based column as an
 *      integer literal (0 = unknown: the panic then shows file:line only);
 *   4. the ar_* runtime prototypes.
 * No libc header may be included here. Every runtime symbol starts with ar_
 * (reserved: user externs/exports may not use it).
 */
#ifndef ARNOLD_RT_API_H
#define ARNOLD_RT_API_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

#define AR_RT_API_VERSION 2 /* 2 (M2): column in panics, isize/usize helpers, ar_write_* */

/* ---- attribute macros ------------------------------------------------------ */
#if defined(__GNUC__) || defined(__clang__)
#  define AR_PACKED          __attribute__((packed))
#  define AR_ALIGNED(n)      __attribute__((aligned(n)))
#  define AR_EXPORT          __attribute__((visibility("default")))
#  define AR_NOINLINE        __attribute__((noinline))
#  define AR_ALWAYS_INLINE   inline __attribute__((always_inline))
#  define AR_UNUSED          __attribute__((unused))
#else
#  define AR_PACKED
#  define AR_ALIGNED(n)
#  define AR_EXPORT
#  define AR_NOINLINE
#  define AR_ALWAYS_INLINE   inline
#  define AR_UNUSED
#endif
#define AR_NORETURN _Noreturn

/* ---- panics ------------------------------------------------------------------ */
/* Panic kinds; ar_panic prints (§7)
 *   WHAT THE FUCK DID I DO WRONG: <kind text>[: msg] (<file>:<line>:<col>)
 * (or `(<file>:<line>)` when col <= 0; nothing when file is NULL) to stderr
 * after flushing stdout, then exits with status 1 (ARNOLDC_PANIC=abort calls
 * abort() instead). The column is that of the operator or operand that
 * failed (for / and %: the HE HAD TO SPLIT / I LET HIM GO phrase). */
enum {
    AR_PANIC_EXPLICIT = 0,  /* panic statement: msg */
    AR_PANIC_DIV_ZERO,      /* "HE HAD TO SPLIT BY ZERO" */
    AR_PANIC_BAD_INPUT,     /* read-int: "bad numeric input" */
    AR_PANIC_BOUNDS,        /* index out of bounds */
    AR_PANIC_NULL,          /* null dereference */
    AR_PANIC_ASSERT,        /* failed TRUST ME: msg = condition source */
    AR_PANIC_OOM,           /* out of memory */
    AR_PANIC_ZERO_STEP,     /* TWO WEEKS ... BY 0 at run time */
    AR_PANIC_SIGNAL,        /* SIGSEGV/SIGBUS: null dereference or stack overflow */
    AR_PANIC_MOD_ZERO,      /* "I LET HIM GO BY ZERO" (modulo by zero) */
    AR_PANIC_LEGACY_LOAD,   /* --std=t1: the 1.x JVM could not load or start the
                               program (msg says why); raised before any statement */
    AR_PANIC_KIND_COUNT_
};

AR_NORETURN void ar_panic(int kind, const char *file, int line, int col, const char *msg);

/* ---- runtime entry points ----------------------------------------------------- */
/* Called first by the generated C main: records argv, installs the signal
 * handler (not under sanitizers). */
void ar_rt_init(int argc, char **argv);

/* Printing to stdout (shares stdio's stdout buffer with printf). Shorthands
 * for ar_write_*(AR_STREAM_STDOUT, ...). */
void ar_print_str(const char *p, size_t len);
void ar_print_i64(int64_t v);
void ar_print_u64(uint64_t v);
void ar_print_newline(void);

/* Printing to a stream (§4.11: TALK TO THE HAND / WHISPER TO THE HAND to
 * stdout, DILLON! YOU SON OF A BITCH to stderr). Every integer type prints
 * in decimal through the i64 / u64 variant of its signedness; bool prints
 * 1 / 0. Writing to stderr first flushes stdout, so a terminal shows the two
 * streams in program order. The newline is a separate call (WHISPER TO THE
 * HAND simply omits it). */
enum { AR_STREAM_STDOUT = 1, AR_STREAM_STDERR = 2 };
void ar_write_str(int stream, const char *p, size_t len);
void ar_write_i64(int stream, int64_t v);
void ar_write_u64(int stream, uint64_t v);
void ar_write_bool(int stream, bool v);
void ar_write_newline(int stream);

/* Legacy read-int (§4.11): skip ASCII whitespace, optional sign, 1+ digits,
 * ending at whitespace/EOF; anything else, overflow of i32 or EOF before a
 * digit panics with AR_PANIC_BAD_INPUT. The delimiter is not consumed. */
int32_t ar_read_int(const char *file, int line, int col);

/* Heap: overflow-checked, zeroed allocation of count * size bytes (a zero
 * size still returns a unique pointer); out of memory panics with
 * AR_PANIC_OOM. ar_free(NULL) is a no-op. */
void *ar_alloc(size_t count, size_t size, const char *file, int line, int col);
void ar_free(void *p);

/* stdio / errno shims: the generated TU has no libc headers, so `stdout`,
 * `stderr`, `stdin` (macros or differently named objects in each libc) and
 * `errno` are reached through these. The FILE pointers are returned as
 * void *; ar_errno_location() is the address of the calling thread's errno. */
void *ar_stdin(void);
void *ar_stdout(void);
void *ar_stderr(void);
int *ar_errno_location(void);

/* ---- arithmetic helpers -------------------------------------------------------- */
#define AR__SIGNED_HELPERS(N, T, UT, BITS, TMIN, TMAX)                                 \
    static inline AR_UNUSED T ar_div_##N(T a, T b, const char *file, int line, int col) {        \
        if (b == 0) ar_panic(AR_PANIC_DIV_ZERO, file, line, col, (const char *)0);     \
        if (b == -1) return (T)(UT)(0u - (UT)a); /* wraps: MIN / -1 == MIN */          \
        return (T)(a / b);                                                              \
    }                                                                                   \
    static inline AR_UNUSED T ar_mod_##N(T a, T b, const char *file, int line, int col) {        \
        if (b == 0) ar_panic(AR_PANIC_MOD_ZERO, file, line, col, (const char *)0);     \
        if (b == -1) return (T)0;                                                       \
        return (T)(a % b);                                                              \
    }                                                                                   \
    static inline AR_UNUSED T ar_shl_##N(T a, uint64_t n) {                                       \
        unsigned c_ = (unsigned)(n & (uint64_t)((BITS) - 1));                           \
        return (T)(UT)((uint64_t)(UT)a << c_); /* no promoted-int overflow */           \
    }                                                                                   \
    static inline AR_UNUSED T ar_shr_##N(T a, uint64_t n) {                                       \
        unsigned c_ = (unsigned)(n & (uint64_t)((BITS) - 1));                           \
        if (a < 0) return (T)(UT)~(UT)((UT)~(UT)a >> c_);                               \
        return (T)((UT)a >> c_);                                                        \
    }                                                                                   \
    static inline AR_UNUSED T ar_f2i_##N(double x) {                                              \
        if (x != x) return (T)0;                                                        \
        if (x <= (double)(TMIN)) return (TMIN);                                         \
        if (x >= (double)(TMAX)) return (TMAX);                                         \
        return (T)x;                                                                    \
    }

#define AR__UNSIGNED_HELPERS(N, T, BITS, TMAX)                                          \
    static inline AR_UNUSED T ar_div_##N(T a, T b, const char *file, int line, int col) {        \
        if (b == 0) ar_panic(AR_PANIC_DIV_ZERO, file, line, col, (const char *)0);     \
        return (T)(a / b);                                                              \
    }                                                                                   \
    static inline AR_UNUSED T ar_mod_##N(T a, T b, const char *file, int line, int col) {        \
        if (b == 0) ar_panic(AR_PANIC_MOD_ZERO, file, line, col, (const char *)0);     \
        return (T)(a % b);                                                              \
    }                                                                                   \
    static inline AR_UNUSED T ar_shl_##N(T a, uint64_t n) {                                       \
        unsigned c_ = (unsigned)(n & (uint64_t)((BITS) - 1));                           \
        return (T)((uint64_t)a << c_); /* no promoted-int overflow */                   \
    }                                                                                   \
    static inline AR_UNUSED T ar_shr_##N(T a, uint64_t n) {                                       \
        unsigned c_ = (unsigned)(n & (uint64_t)((BITS) - 1));                           \
        return (T)(a >> c_);                                                            \
    }                                                                                   \
    static inline AR_UNUSED T ar_f2i_##N(double x) {                                              \
        if (x != x || x <= 0.0) return (T)0;                                            \
        if (x >= (double)(TMAX)) return (TMAX);                                         \
        return (T)x;                                                                    \
    }

AR__SIGNED_HELPERS(i8,  int8_t,  uint8_t,  8,  INT8_MIN,  INT8_MAX)
AR__SIGNED_HELPERS(i16, int16_t, uint16_t, 16, INT16_MIN, INT16_MAX)
AR__SIGNED_HELPERS(i32, int32_t, uint32_t, 32, INT32_MIN, INT32_MAX)
AR__SIGNED_HELPERS(i64, int64_t, uint64_t, 64, INT64_MIN, INT64_MAX)
AR__UNSIGNED_HELPERS(u8,  uint8_t,  8,  UINT8_MAX)
AR__UNSIGNED_HELPERS(u16, uint16_t, 16, UINT16_MAX)
AR__UNSIGNED_HELPERS(u32, uint32_t, 32, UINT32_MAX)
AR__UNSIGNED_HELPERS(u64, uint64_t, 64, UINT64_MAX)
/* isize / usize: ptrdiff_t / size_t (64 bits on every supported target;
 * size_t is the unsigned type of ptrdiff_t's width there). */
AR__SIGNED_HELPERS(isize, ptrdiff_t, size_t, (int)(sizeof(ptrdiff_t) * 8), PTRDIFF_MIN, PTRDIFF_MAX)
AR__UNSIGNED_HELPERS(usize, size_t, (int)(sizeof(size_t) * 8), SIZE_MAX)

#undef AR__SIGNED_HELPERS
#undef AR__UNSIGNED_HELPERS

/* ---- comparisons and truth tests ------------------------------------------------- */
#define AR__CMP_HELPERS(N, OP)                                                          \
    static inline AR_UNUSED bool ar_##N##_s(int64_t a, int64_t b) { return a OP b; }   \
    static inline AR_UNUSED bool ar_##N##_u(uint64_t a, uint64_t b) { return a OP b; }
AR__CMP_HELPERS(eq, ==)
AR__CMP_HELPERS(ne, !=)
AR__CMP_HELPERS(lt, <)
AR__CMP_HELPERS(le, <=)
AR__CMP_HELPERS(gt, >)
AR__CMP_HELPERS(ge, >=)
#undef AR__CMP_HELPERS
static inline AR_UNUSED bool ar_nz(uint64_t x) { return x != 0; }
static inline AR_UNUSED uint64_t ar_add_u(uint64_t a, uint64_t b) { return a + b; }
static inline AR_UNUSED uint64_t ar_sub_u(uint64_t a, uint64_t b) { return a - b; }
static inline AR_UNUSED uint64_t ar_mul_u(uint64_t a, uint64_t b) { return a * b; }
static inline AR_UNUSED uint64_t ar_neg_u(uint64_t a) { return 0u - a; }
static inline AR_UNUSED uint64_t ar_b2u(bool b) { return b ? 1u : 0u; }

#endif /* ARNOLD_RT_API_H */
