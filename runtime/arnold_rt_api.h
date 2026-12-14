/* arnold_rt_api.h - ArnoldC 2 runtime interface (§2, §4.11).
 *
 * This text is PASTED verbatim into every generated translation unit (it is
 * never #included from user code) and #included by runtime/arnold_rt.c.
 * It contains exactly four things (M4: plus the two struct typedefs ar_str
 * and ar_str_slice, which are part of the runtime interface):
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
 *        ar_f2i_<t>_f32, ar_f2i_<t>_f64   (M3, API 3)
 *                                saturating float -> int: NaN -> 0, x <=
 *                                min -> min, x >= max -> max, otherwise C's
 *                                truncation toward zero. Correct BY
 *                                CONSTRUCTION, never by the hardware's
 *                                out-of-range conversion (x86-64 cvttsd2si
 *                                gives INT_MIN, arm64 fcvtzs saturates): the
 *                                bounds are powers of two (2^(BITS-1) for a
 *                                signed type, 2^BITS for an unsigned one),
 *                                which are exactly representable in f32 and
 *                                f64, the NaN test comes first, and the only
 *                                C conversion left is of a value whose
 *                                truncation is in range (defined behaviour)
 *        ar_f64_to_f32           (M3) f64 -> f32 with explicit overflow to
 *                                +-inf (Annex F behaviour, spelled out so it
 *                                never relies on the ISO-undefined
 *                                out-of-range conversion)
 *        ar_f32_from_bits, ar_f64_from_bits
 *                                (M3) a float from its IEEE-754 encoding
 *                                (union punning, defined in C11): how
 *                                emit_c writes NaN and +-inf constants, which
 *                                have no C literal without <math.h>; finite
 *                                constants are written as exact hexadecimal
 *                                float literals ("%a", C99)
 *        ar_eq_f .. ar_ge_f      (M3) float comparisons on double operands
 *                                (an f32 promotes exactly), IEEE: every
 *                                comparison with NaN is false except !=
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
 *        ar_chk_index_s / _u, ar_chk_slice, ar_chk_null   (M4, API 4)
 *                                the --checked access checks (emitted only
 *                                under --checked, from LS_CHECK): panic
 *                                through ar_panic_index / ar_panic_slice /
 *                                ar_panic(AR_PANIC_NULL) (§7 texts below)
 *        ar_copy_bytes, ar_zero_bytes   (M4) byte copy / zeroing of deeply
 *                                nested arrays and of large arrays
 *                                initialised in place; _v variants for
 *                                volatile objects
 *      for <t> in i8 i16 i32 i64 isize u8 u16 u32 u64 usize (isize is
 *      ptrdiff_t, usize is size_t). `file`/`line`/`col` arguments are the
 *      .arnoldc position: generated code passes __FILE__ and __LINE__ (which
 *      #line directives map back to the source) and the 1-based column as an
 *      integer literal (0 = unknown: the panic then shows file:line only);
 *   4. the ar_* runtime prototypes.
 * No libc header may be included here. Every runtime symbol starts with ar_
 * (reserved: user externs/exports may not use it).
 */
#ifndef AR_RT_API_H
#define AR_RT_API_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

#define AR_RT_API_VERSION 7 /* 2 (M2): column in panics, isize/usize helpers, ar_write_*;
                               3 (M3): ar_f2i_<t>_f32/_f64, float compare and bits
                               helpers, ar_fmod_*, float printing, ar_exit;
                               4 (M4): ar_str / ar_str_slice, ar_args, ar_write_ptr,
                               ar_write_bytes, ar_alloc_s / _u, the ar_chk_* checks,
                               ar_panic_index / _slice, AR_PANIC_SLICE /
                               AR_PANIC_STACK_OVERFLOW, the signal report texts;
                               5 (M5): AR_PANIC_NULL_FN and ar_chk_fn; AR_PACKED /
                               AR_ALIGNED(n) / AR_PACKED_BEGIN / _END are now
                               used by generated record types (§4.7);
                               ar_alloc / _s / _u take the alignment;
                               6 (M6): ar_errno_get / ar_errno_set; AR_EXPORT marks
                               @export functions; the runtime also ships as the
                               static archive libarnold_rt.a (rtcache.h);
                               7 (M7): ar_panic_str (run-time str messages of the
                               panic statement and of a failed TRUST ME), and
                               ar_args_ptr / ar_args_len (std/os.args) */

/* ---- attribute macros ------------------------------------------------------ *
 * M5: generated record types use AR_PACKED and AR_ALIGNED(n) (`struct
 * AR_PACKED AR_ALIGNED(16) t___3Rec { ... AR_ALIGNED(8) int32_t f_x; ... }`,
 * emit.h "M5"). Both are GNU attributes, which -Wpedantic accepts; the
 * layout rules sema assumes (sema/types.h "M5 LAYOUT CONTRACT") are gcc's
 * and clang's, the only compilers the driver supports, so the empty
 * fallback below exists only to keep this header self-contained. Objects
 * (locals, globals) use C11 `_Alignas(n)` instead. */
#if defined(__GNUC__) || defined(__clang__)
#  define AR_PACKED          __attribute__((packed))
#  define AR_ALIGNED(n)      __attribute__((aligned(n)))
#  define AR_EXPORT          __attribute__((visibility("default"))) /* M6: @export */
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
/* M5: gcc (8 and later) warns under -Wall when a packed record holds a
 * member whose type has a raised alignment at an offset that alignment does
 * not divide (-Wpacked-not-aligned). That layout is exactly what `@packed`
 * asks for (sema/types.h "M5 LAYOUT CONTRACT", the same in gcc and clang),
 * so every generated packed record body is bracketed by these. */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#  define AR_PACKED_BEGIN    _Pragma("GCC diagnostic push") \
                             _Pragma("GCC diagnostic ignored \"-Wpacked-not-aligned\"")
#  define AR_PACKED_END      _Pragma("GCC diagnostic pop")
#else
#  define AR_PACKED_BEGIN
#  define AR_PACKED_END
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
    AR_PANIC_ZERO_STEP,     /* TWO WEEKS ... BY 0 at run time (M3; text "TWO WEEKS
                               with a zero step"; col = the BY expression) */
    AR_PANIC_SIGNAL,        /* SIGSEGV/SIGBUS that is neither a null dereference nor a
                               stack overflow; M4 text "segmentation fault" */
    AR_PANIC_MOD_ZERO,      /* "I LET HIM GO BY ZERO" (modulo by zero) */
    AR_PANIC_LEGACY_LOAD,   /* --std=t1: the 1.x JVM could not load or start the
                               program (msg says why); raised before any statement */
    /* M4 (API 4) */
    AR_PANIC_SLICE,         /* "slice bounds out of range" (ar_panic_slice) */
    AR_PANIC_STACK_OVERFLOW,/* "stack overflow" (the signal handler) */
    /* M5 (API 5) */
    AR_PANIC_NULL_FN,       /* "null function call" (ar_chk_fn: --checked call
                               through a null function value) */
    AR_PANIC_KIND_COUNT_
};
/* M4 (§7) EXACT stderr lines of the access panics, each followed by the
 * position as for every panic (" (file:line:col)"; the signal handler has
 * none), then exit status 1:
 *   WHAT THE FUCK DID I DO WRONG: index out of bounds: index I, length N
 *   WHAT THE FUCK DID I DO WRONG: slice bounds out of range [LO:HI] with length N
 *   WHAT THE FUCK DID I DO WRONG: null dereference
 *   WHAT THE FUCK DID I DO WRONG: out of memory[: detail]
 * I, LO, HI in decimal with their sign (a negative signed index prints
 * "-1"), N in decimal. AR_PANIC_BOUNDS / AR_PANIC_NULL / AR_PANIC_OOM keep
 * their M1 texts ("index out of bounds", "null dereference", "out of
 * memory"); the index / slice details come from ar_panic_index /
 * ar_panic_slice.
 * SIGNALS (ar_rt_init installs the SIGSEGV / SIGBUS handler on an alternate
 * stack, not under sanitizers): the handler (SA_SIGINFO) reports
 *   WHAT THE FUCK DID I DO WRONG: null dereference       fault address < 4096
 *   WHAT THE FUCK DID I DO WRONG: stack overflow         fault address within
 *                                                        the far (low) half
 *                                                        of the main thread's
 *                                                        stack reservation
 *                                                        (or just below it),
 *                                                        or (Linux) between
 *                                                        a stack pointer
 *                                                        past the limit and
 *                                                        the stack's top (a
 *                                                        frame larger than
 *                                                        the guard area)
 *   WHAT THE FUCK DID I DO WRONG: segmentation fault     anything else
 * with no position, flushes stdout (best effort) and exits 1
 * (ARNOLDC_PANIC=abort: re-raises the signal with the default action
 * instead). So an --unchecked null dereference still says "null
 * dereference", and unbounded recursion still says "stack overflow". */

AR_NORETURN void ar_panic(int kind, const char *file, int line, int col, const char *msg);
/* M7 (API 7): a panic whose message is a run-time `str` (len bytes from
 * msg, NOT NUL-terminated, embedded NULs written as they are; msg may be
 * NULL when len is 0), after an optional NUL-terminated detail:
 *   WHAT THE FUCK DID I DO WRONG: [<kind text>: ][<detail>: ]<msg> (<pos>)
 * where the kind text is omitted for AR_PANIC_EXPLICIT. So the panic
 * statement `WHAT THE FUCK DID I DO WRONG m` is ar_panic_str(AR_PANIC_EXPLICIT,
 * ..., NULL, m.ptr, m.len) -> "WHAT THE FUCK DID I DO WRONG: <m> (f:l:c)",
 * and a failed `TRUST ME c, m` is ar_panic_str(AR_PANIC_ASSERT, ...,
 * "<condition text>", m.ptr, m.len) -> "WHAT THE FUCK DID I DO WRONG:
 * assertion failed: <condition text>: <m> (f:l:c)". Without a message the
 * generated code calls ar_panic (AR_PANIC_EXPLICIT, NULL -> "panic";
 * AR_PANIC_ASSERT, "<condition text>" -> "assertion failed: <text>").
 * Flushes stdout, never runs pending defers, exits 1 (ARNOLDC_PANIC=abort:
 * abort()). */
AR_NORETURN void ar_panic_str(int kind, const char *file, int line, int col, const char *detail, const uint8_t *msg,
                              size_t len);
/* M4: "index out of bounds: index I, length N"; i is the index's value as a
 * uint64_t, i_signed says whether it is an int64_t (so -1 prints "-1"). */
AR_NORETURN void ar_panic_index(uint64_t i, int i_signed, size_t len, const char *file, int line, int col);
/* M4: "slice bounds out of range [LO:HI] with length N" (as above). */
AR_NORETURN void ar_panic_slice(uint64_t lo, int lo_signed, uint64_t hi, int hi_signed, size_t len, const char *file,
                                int line, int col);

/* ---- M4: str and main's arguments ----------------------------------------------
 * `str` is this struct in every TU (emit_types.c never emits its own), and
 * `[]str` is ar_str_slice (the type of main's `args`). Field names and
 * order are the language's .ptr / .len. */
typedef struct ar_str {
    const uint8_t *ptr;
    size_t len;
} ar_str;
typedef struct ar_str_slice {
    ar_str *ptr;
    size_t len;
} ar_str_slice;

/* ---- runtime entry points ----------------------------------------------------- */
/* Called first by the generated C main: records argv, builds the argument
 * slice (M4, below), installs the signal handler (not under sanitizers). */
void ar_rt_init(int argc, char **argv);
/* M4: main's `args: []str`: argc entries, args[0] the program path as the OS
 * passed it (like C's argv and Go's os.Args), each .len = strlen of the C
 * string, .ptr pointing at argv's own bytes (read-only). Built ONCE by
 * ar_rt_init (an empty slice if argc <= 0); every call returns the same
 * slice; the memory lives for the whole process. */
ar_str_slice ar_args(void);
/* M7 (API 7): the same slice as two extern-friendly calls, for std/os.args
 * (an extern cannot return a slice by value, E0615): ar_args().ptr and
 * ar_args().len. Both are NULL / 0 until ar_rt_init ran, i.e. in an object
 * built with -c whose host never calls ar_rt_init (no generated C main). The
 * std binding spells them `ar_args_ptr() GIVE THESE PEOPLE AIR *str` and
 * `ar_args_len() GIVE THESE PEOPLE AIR c_size` (C: ar_str * / size_t). */
ar_str *ar_args_ptr(void);
size_t ar_args_len(void);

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
/* M4: a pointer as "0x" + lowercase hexadecimal of its address, no padding,
 * no leading zeros; null prints "0x0" on every platform (never %p, whose
 * output differs between libcs). */
void ar_write_ptr(int stream, const volatile void *p);
/* M4: the bytes of a str (len bytes from p, embedded NULs included; p may
 * be NULL when len is 0). */
void ar_write_bytes(int stream, const uint8_t *p, size_t len);

/* ---- M3: floating point (implemented in arnold_rt.c) ------------------------
 * Printing (§4.11): the SHORTEST decimal that reads back exactly (strtod
 * for f64, strtof for f32, so 0.1f prints 0.1, not 0.100000001), and among
 * the shortest the one closest to v. For N = 1 .. 17 (f32: 9) the runtime
 * tries snprintf("%.*e", N - 1, v), the correctly rounded N-digit decimal,
 * and, when that does not read back, its neighbours one unit in the last
 * digit away (at an exact power of two the round-trip interval is
 * asymmetric: 2^-24 prints 5.960464477539063e-08, whose correctly rounded
 * 16-digit form ...062e-08 does not read back; arnold_rt.c). Those N significant digits
 * d1 d2 ... dN with decimal exponent e (v = d1.d2...dN x 10^e) are laid out
 * like JavaScript's Number::toString:
 *   -6 <= e < 21   plain decimal, never a trailing ".0" or trailing zeros
 *                  after the point:
 *                    e >= N - 1   the digits then e - N + 1 zeros
 *                                 (100.0 -> "100", 1e16 -> "10000000000000000")
 *                    0 <= e < N-1 d1..d(e+1) "." d(e+2)..dN   (123.5 -> "123.5")
 *                    e < 0        "0." then -e - 1 zeros then the digits
 *                                 (0.1 -> "0.1", 1e-6 -> "0.000001")
 *   otherwise      exponent form as C prints it: d1, then "." d2..dN only if
 *                  N > 1, then "e", the exponent's sign and at least two
 *                  digits (1e21 -> "1e+21", 1e300 -> "1e+300", 1.5e-7 ->
 *                  "1.5e-07", 1e-7 -> "1e-07")
 *   a leading "-" for negative values, negative zero included (-0.0 ->
 *   "-0"; 0.0 -> "0"). NaN (any sign or payload) prints "nan", infinities
 *   "inf" / "-inf", on every platform (handled before formatting, so
 *   glibc's "-nan" never appears).
 * ar_format_f32 / ar_format_f64 write that text into buf (always
 * NUL-terminated when cap > 0) and return its length; AR_FLOAT_BUF bytes
 * are always enough. They exist so the formatter can be unit-tested
 * without capturing stdout. */
#define AR_FLOAT_BUF 32
size_t ar_format_f32(char *buf, size_t cap, float v);
size_t ar_format_f64(char *buf, size_t cap, double v);
void ar_print_f32(float v);
void ar_print_f64(double v);
void ar_write_f32(int stream, float v);
void ar_write_f64(int stream, double v);
/* % on floats (§4.2): C's fmod / fmodf (result has the dividend's sign;
 * x % 0.0 is NaN, never a panic). Defined in arnold_rt.c, which may include
 * <math.h>; the driver links -lm. The generated TU never declares a libm
 * function itself. */
float ar_fmod_f32(float a, float b);
double ar_fmod_f64(double a, double b);

/* ---- M3: process exit ---------------------------------------------------------
 * I WON'T BE BACK [code]: flush stdout (and stderr), then exit(code). Pending
 * defers (M7) are deliberately not run. The OS keeps the low 8 bits. */
AR_NORETURN void ar_exit(int32_t code);

/* Legacy read-int (§4.11): skip ASCII whitespace, optional sign, 1+ digits,
 * ending at whitespace/EOF; anything else, overflow of i32 or EOF before a
 * digit panics with AR_PANIC_BAD_INPUT. The delimiter is not consumed. */
int32_t ar_read_int(const char *file, int line, int col);

/* Heap: overflow-checked, zeroed allocation of count * size bytes (a zero
 * size still returns a unique pointer); out of memory panics with
 * AR_PANIC_OOM. ar_free(NULL) is a no-op.
 * M4 (REMEMBER IT FOR YOU WHOLESALE): (T) is ar_alloc(1, sizeof(T),
 * _Alignof(T), ...);
 * (T, n) is ar_alloc_s((int64_t)n, ...) for a signed n and
 * ar_alloc_u((uint64_t)n, ...) for an unsigned one: a negative n panics
 * ("out of memory: negative length"), a count * size beyond SIZE_MAX panics
 * ("out of memory: allocation size overflows"), calloc failure panics; n ==
 * 0 returns a pointer that may be NULL (the empty slice). YOU'VE JUST BEEN
 * ERASED calls ar_free (const volatile pointers are cast by the caller).
 * M5 (API 5): every allocation also takes `align`, _Alignof(T): memory for
 * an @align(n) record (n above malloc's 16) is aligned to n, as locals and
 * globals are. */
void *ar_alloc(size_t count, size_t size, size_t align, const char *file, int line, int col);
void *ar_alloc_s(int64_t n, size_t size, size_t align, const char *file, int line, int col);
void *ar_alloc_u(uint64_t n, size_t size, size_t align, const char *file, int line, int col);
void ar_free(void *p);

/* stdio / errno shims: the generated TU has no libc headers, so `stdout`,
 * `stderr`, `stdin` (macros or differently named objects in each libc) and
 * `errno` are reached through these. The FILE pointers are returned as
 * void *; ar_errno_location() is the address of the calling thread's errno.
 * M6 (API 6): std/libc/stdio binds ar_stdin / ar_stdout / ar_stderr and
 * std/libc/errno binds ar_errno_get / ar_errno_set as externs (std modules
 * are exempt from the ar_ rule of E0623). Their extern declarations MUST
 * spell exactly these C types (`void *` results, `int`: *void and c_int in
 * ArnoldC) - the user TU contains both this prototype and the extern's,
 * so a different spelling is a conflicting-types C error; the std wrapper
 * casts *void to *FILE. */
void *ar_stdin(void);
void *ar_stdout(void);
void *ar_stderr(void);
int *ar_errno_location(void);
int ar_errno_get(void);
void ar_errno_set(int value);

/* ---- arithmetic helpers -------------------------------------------------------- */
/* Saturating float -> integer (M3, see the header comment). LIM is 2^(BITS-1)
 * for a signed type and 2^BITS for an unsigned one, computed from a uint64_t
 * power of two (so it is exact in float and double; BITS may be a constant
 * expression such as sizeof(ptrdiff_t) * 8). Order matters: NaN first, then
 * the bounds, then the in-range truncation (the only C conversion, defined
 * because -LIM < x < LIM, resp. 0 < x < LIM). */
#define AR__F2I_SIGNED(N, T, BITS, TMIN, TMAX, F, FN)                                    \
    static inline AR_UNUSED T ar_f2i_##N##_##FN(F x) {                                   \
        const F lim_ = (F)((uint64_t)1 << ((BITS) - 1));                                 \
        if (x != x) return (T)0;                                                         \
        if (x >= lim_) return (TMAX);                                                    \
        if (x <= -lim_) return (TMIN);                                                   \
        return (T)x;                                                                     \
    }
#define AR__F2I_UNSIGNED(N, T, BITS, TMAX, F, FN)                                        \
    static inline AR_UNUSED T ar_f2i_##N##_##FN(F x) {                                   \
        const F lim_ = (F)2 * (F)((uint64_t)1 << ((BITS) - 1));                          \
        if (x != x || x <= (F)0) return (T)0;                                            \
        if (x >= lim_) return (TMAX);                                                    \
        return (T)x;                                                                     \
    }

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
    AR__F2I_SIGNED(N, T, BITS, TMIN, TMAX, float, f32)                                  \
    AR__F2I_SIGNED(N, T, BITS, TMIN, TMAX, double, f64)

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
    AR__F2I_UNSIGNED(N, T, BITS, TMAX, float, f32)                                      \
    AR__F2I_UNSIGNED(N, T, BITS, TMAX, double, f64)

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
#undef AR__F2I_SIGNED
#undef AR__F2I_UNSIGNED

/* ---- M3: float helpers -------------------------------------------------------------- */
static inline AR_UNUSED float ar_f32_from_bits(uint32_t b) {
    union { uint32_t u; float f; } x;
    x.u = b;
    return x.f;
}
static inline AR_UNUSED double ar_f64_from_bits(uint64_t b) {
    union { uint64_t u; double f; } x;
    x.u = b;
    return x.f;
}
/* f64 -> f32, round to nearest even; finite values at or beyond FLT_MAX +
 * half an ulp (2^128 - 2^103) round to +-inf, values between FLT_MAX and that
 * bound to +-FLT_MAX; NaN stays NaN. */
static inline AR_UNUSED float ar_f64_to_f32(double x) {
    const double inf_bound_ = 340282356779733661637539395458142568448.0; /* 2^128 - 2^103 */
    const double flt_max_ = 340282346638528859811704183484516925440.0;   /* FLT_MAX */
    if (x != x) return (float)x;
    if (x >= inf_bound_) return ar_f32_from_bits(0x7f800000u);
    if (x <= -inf_bound_) return ar_f32_from_bits(0xff800000u);
    if (x > flt_max_) return (float)flt_max_;
    if (x < -flt_max_) return (float)-flt_max_;
    return (float)x;
}

/* ---- comparisons and truth tests ------------------------------------------------- */
#define AR__CMP_HELPERS(N, OP)                                                          \
    static inline AR_UNUSED bool ar_##N##_s(int64_t a, int64_t b) { return a OP b; }   \
    static inline AR_UNUSED bool ar_##N##_u(uint64_t a, uint64_t b) { return a OP b; } \
    static inline AR_UNUSED bool ar_##N##_f(double a, double b) { return a OP b; }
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

/* ---- M4: --checked access checks (from LS_CHECK; never under --unchecked) -------
 * Indexes and slice bounds of any integer type are passed as uint64_t with
 * a flag saying whether the value is really an int64_t, so one comparison
 * covers negative indexes ((uint64_t)-1 >= len) and the panic prints the
 * value as written. emit_c passes (uint64_t)(int64_t)x, 1 for a signed x
 * and (uint64_t)x, 0 for an unsigned one. */
static inline AR_UNUSED void ar_chk_index_s(int64_t i, size_t len, const char *file, int line, int col) {
    if ((uint64_t)i >= (uint64_t)len) ar_panic_index((uint64_t)i, 1, len, file, line, col);
}
static inline AR_UNUSED void ar_chk_index_u(uint64_t i, size_t len, const char *file, int line, int col) {
    if (i >= (uint64_t)len) ar_panic_index(i, 0, len, file, line, col);
}
static inline AR_UNUSED void ar_chk_slice(uint64_t lo, int lo_signed, uint64_t hi, int hi_signed, size_t len,
                                          const char *file, int line, int col) {
    /* a negative bound is a huge uint64_t: it fails `<= len` (len <= PTRDIFF_MAX) */
    if (lo > hi || hi > (uint64_t)len) ar_panic_slice(lo, lo_signed, hi, hi_signed, len, file, line, col);
}
static inline AR_UNUSED void ar_chk_null(const volatile void *p, const char *file, int line, int col) {
    if (!p) ar_panic(AR_PANIC_NULL, file, line, col, (const char *)0);
}
/* M5: the --checked test of an indirect call's callee (LCHK_FN). The caller
 * passes `(f) != 0`, never the function pointer itself: converting a
 * function pointer to an object pointer is not ISO C (-Wpedantic). Panics
 *   WHAT THE FUCK DID I DO WRONG: null function call (file:line:col)
 * (col: the call's `(`). Under --unchecked the call jumps to address 0 and
 * the signal handler reports "null dereference". */
static inline AR_UNUSED void ar_chk_fn(int nonnull, const char *file, int line, int col) {
    if (!nonnull) ar_panic(AR_PANIC_NULL_FN, file, line, col, (const char *)0);
}

/* M4: copy n bytes from s to d. emit_c copies values of DEEPLY nested
 * array types (64 levels or more) with it instead of a struct assignment,
 * because C compilers copy and zero-initialise nested structs recursively,
 * once per level, and run out of stack at a few hundred (zeroing) to a few
 * thousand (copying) levels. Compilers turn the loops into memmove.
 * M5: d and s may overlap partially (two members of one union, objects
 * reached through cast pointers): the copy runs backwards when d is above
 * s, as memmove does. */
static inline AR_UNUSED void ar_copy_bytes(void *d, const void *s, size_t n) {
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;
    if (dp == sp) return;
    if ((uintptr_t)dp > (uintptr_t)sp) {
        while (n--) dp[n] = sp[n];
        return;
    }
    while (n--) *dp++ = *sp++;
}
/* M4: zero n bytes at d (a deeply nested array local, see above, or a
 * large array initialised in place). */
static inline AR_UNUSED void ar_zero_bytes(void *d, size_t n) {
    unsigned char *dp = (unsigned char *)d;
    while (n--) *dp++ = 0;
}
/* M4: the same for a volatile object on either side: every byte is its own
 * volatile access (the qualifier is kept, never cast away). */
static inline AR_UNUSED void ar_copy_bytes_v(volatile void *d, const volatile void *s, size_t n) {
    volatile unsigned char *dp = (volatile unsigned char *)d;
    const volatile unsigned char *sp = (const volatile unsigned char *)s;
    if (dp == sp) return;
    if ((uintptr_t)dp > (uintptr_t)sp) {
        while (n--) dp[n] = sp[n];
        return;
    }
    while (n--) *dp++ = *sp++;
}
static inline AR_UNUSED void ar_zero_bytes_v(volatile void *d, size_t n) {
    volatile unsigned char *dp = (volatile unsigned char *)d;
    while (n--) *dp++ = 0;
}

#endif /* AR_RT_API_H */
