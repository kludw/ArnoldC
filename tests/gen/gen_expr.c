/* gen_expr.c - differential generator for typed ArnoldC expressions
 * (REWRITE_PLAN §8 M2 exit, §9 item 6).
 *
 * Usage:
 *   gen_expr --seed S --count N --out DIR [--per-prog K] [--start I]
 *            [--arnoldc PATH] [--cc CC] [--jobs J] [--strict-c] [--keep]
 *            [--max-show M] [--timeout SECS] [--no-untyped-sub]
 *            [--no-stmts] [--no-ctrl] [--no-panics] [--no-calls] [--no-floats]
 *            [--assign] [--quiet]
 *
 * N is the number of EXPRESSIONS (print arguments). They are batched K per
 * program (default 500), so N = 100,000 needs 200 programs. Program index i
 * (0-based, from --start) depends only on (seed, i, feature flags); rerun
 * one with `--start i --count K`.
 *
 * For each program the generator writes into DIR:
 *   pNNNNNN.arnoldc   the ArnoldC program: typed declarations, then
 *                     TALK TO THE HAND / WHISPER TO THE HAND /
 *                     DILLON! YOU SON OF A BITCH lines, each argument a
 *                     random typed expression labelled "eN ", plus
 *                     (unless --no-stmts) one-line, compound and chain
 *                     assignments, IT'S TURBO TIME / HE'LL LIVE, and
 *                     (unless --no-ctrl) if / else-if / else and bounded
 *                     STICK AROUND loops;
 *   pNNNNNN.c         the C ORACLE: the same program in NATURAL C - every
 *                     value in its declared C type, every operation C's own
 *                     operator on those types with an explicit conversion
 *                     back to the operation's type, so the C compiler
 *                     (-fwrapv) supplies the semantics; the only guards are
 *                     those C needs (MIN / -1 at 32 and 64 bits, a shift
 *                     count masked with & (W-1), << done on the unsigned
 *                     type). It shares no code or arithmetic model with
 *                     runtime/arnold_rt_api.h, the compiler, or this
 *                     generator's interpreter (which computes in uint64_t
 *                     and normalises), so three independent models agree;
 *   pNNNNNN.exp.out / .exp.err   the output computed by the generator's own
 *                     interpreter while generating.
 * Then each program is checked by a worker process (at most J at a time):
 *   1. the oracle is compiled with `CC -std=c11 -O0 -fwrapv -w` and run; its
 *      stdout/stderr must equal the generator's own (a mismatch is a bug in
 *      THIS file: "GENERATOR");
 *   2. with --arnoldc, the ArnoldC program is compiled (exit 0 required;
 *      warnings such as W0311 / W0406 / W0407 / W0411 are expected), with
 *      --strict-c its kept C must compile under
 *      `CC -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -fwrapv
 *       -fno-strict-aliasing -c`, and the program's stdout, stderr and exit
 *      status (0) must equal the oracle's. On a mismatch the report names the
 *      first differing line and prints the ArnoldC and C text of every
 *      labelled expression on it.
 * The environment is passed through, so `ARNOLDC_SANITIZE=undefined
 * UBSAN_OPTIONS=halt_on_error=1` (the Makefile's GEN_ENV) builds every
 * program with UBSan; a sanitizer report fails the program.
 * Exit status: 0 iff every program passed.
 *
 * SEMANTICS MODELLED (REWRITE_PLAN §4.2, src/sema/conv.h, src/sema/sema.h):
 *   - types bool, i8 i16 i32 i64 isize u8 u16 u32 u64 usize (isize/usize
 *     are 64-bit on both targets but convert implicitly as "32..64 bits");
 *   - no promotion: an operation on T wraps at T; operands of + - * / %
 *     & | ^ and comparisons are converted to their common type (implicit
 *     widening only: same signedness to wider, unsigned to strictly wider
 *     signed, and bool to the integer next to it - to int next to an
 *     untyped constant; mixed signedness is a compile error, E0315, and is
 *     covered by tests/lang/m2/conv instead);
 *   - / and % truncate, % takes the dividend's sign, MIN / -1 == MIN and
 *     MIN % -1 == 0 (divisors are never zero: the generator evaluates them
 *     or, where values are not known statically, makes them nonzero by
 *     construction, e.g. `(e) | 1`);
 *   - shifts: the count keeps its own type, is masked to the left operand's
 *     width, << is computed unsigned, >> is arithmetic on signed types;
 *   - untyped constants take the other operand's type, or the context type
 *     when every operand is untyped (wrapping at that type, §4.2 rule 3;
 *     `--no-untyped-sub` keeps untyped constants to single literals);
 *     unary minus applies to untyped constants in unsigned contexts too
 *     (`GET DOWN (5)` at u8 is 251); where no target exists - a print
 *     argument with no typed operand, a comparison of two constants - the
 *     type is the first of int, i64, u64 that holds every literal (both
 *     generated, the wide ones only when the generator's own pick agrees);
 *     the operand literal of a cast to an INTEGER type is materialised as
 *     i64 (u64 when it does not fit) first (a cast to a float type follows
 *     the kind rule below);
 *   - every literal fits the type it is converted to (no E0310: compile
 *     errors are covered by tests/lang/m2);
 *   - char literals are u8; @NO PROBLEMO / @I LIED are untyped bools (1/0
 *     in integer context); @min(T) / @max(T) are typed constants;
 *   - comparisons and && || ! yield bool; bool supports == != & | ^ and
 *     the logical operators, and widens to the integer next to it in any
 *     binary operator; integer -> bool needs a cast (x != 0);
 *   - conditions (if, while, ternary) and logical operands use C
 *     truthiness; bools print 1 / 0;
 *   - legacy chains fold top to bottom into an accumulator stored at the
 *     end (operands still read the old value of the target), comparison and
 *     logical steps give 0 / 1;
 *   - operands with only phrases or only symbols are mixed at random, with
 *     the parenthesisation rules of §4.4 (E0402 / E0405 / E0408 parens are
 *     always added; W0406 mixes are sometimes left bare), the `-` spacing
 *     variants `a - 1`, `a -1`, `a-1`, negative literals folded (`-128`,
 *     `GET DOWN 128`), hex / binary / `_` literals, escapes in char
 *     literals, type aliases (BIG MISTAKE ...), SHUT UP / // comments and
 *     parenthesised expressions wrapped across lines.
 * DELIBERATE PANICS (unless --no-panics): a quarter of the programs end with
 * `GET TO THE CHOPPER v HERE IS MY INVITATION a / (z - z)` (or %, sometimes
 * nested in a GET UP). The program must then exit 1 with exactly
 * `WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (FILE:LINE:COL)`
 * (I LET HIM GO BY ZERO for %) on stderr after the output so far, LINE:COL
 * being the operator in the rendered source (§7); the oracle's divisor goes
 * through pz(), which prints the same line. Every other EVALUATED divisor is
 * nonzero; the untaken side of && / || and of a ternary whose condition is
 * known when it is generated sometimes divides by zero (`e / (z - z)`,
 * `e % 0`), which must never be evaluated (and never panic).
 * Lone literals are kept out of legacy statement slots (chain operands,
 * HERE IS MY INVITATION) unless the target is int and the value fits 16
 * bits, so the legacy literal rules (W0005, decision (d)) never matter.
 *
 * M3: SIDE-EFFECTING CALLS (unless --no-calls; REWRITE_PLAN §8 M3 exit,
 * §4.2 "evaluation is strictly left to right, including function
 * arguments"). Every program also declares, at top level and in random
 * order around IT'S SHOWTIME (top-level names are order-independent):
 *   IT CAN'T BE BARGAINED WITH TRACE_MUL: u64 YOU SET US UP 31    a constant
 *   HEY CHRISTMAS TREE trace: u64                     zero-initialised global
 *   IT CAN'T BE BARGAINED WITH GC_BASE ... / HEY CHRISTMAS TREE gc: i64 YOU SET US UP
 *     <constant expression over GC_BASE>              a global counter
 * and typed helper functions for every type T (compact one-line headers or
 * legacy multi-line headers with typed I NEED ... lines; some before and
 * some after main). Each helper first records its id K into the trace
 * accumulator, `trace = trace * TRACE_MUL + K` (u64, wrapping), then:
 *   id_T(v: T) -> T      returns v
 *   bump_T(v: T) -> T    also adds K to gc, returns v
 *   peek_T(v: T) -> T    returns v + (T)gc (its VALUE depends on order)
 *   sub_T(a: T, b: T) -> T   returns a - b (bool: a ^ b)
 *   gcnow() -> i64       returns gc (zero parameters)
 *   tick()               void, zero parameters (statement calls only)
 * Calls appear anywhere an operand of their type can: inside operands, as
 * arguments of other calls (nested), in short-circuit operands and ternary
 * arms (only the evaluated side's calls may happen), in conditions, chain
 * steps and initialisers; arguments are sometimes of a narrower type that
 * widens to the parameter, or untyped constants. `gc` itself is an i64
 * operand and an assignment / compound / chain target, so `gc GET UP
 * bump_i64(1)` must read gc before the call (§4.2: load, then the
 * right-hand side, then store). Statement calls: DO IT NOW f(args),
 * GET YOUR ASS TO MARS x / DO IT NOW f(args), the legacy atom form
 * DO IT NOW f a b (variables only) and DO IT NOW tick. Lines
 * `TALK TO THE HAND "trace ", trace, " gc ", gc` make the order visible.
 * The C oracle does NOT rely on C's (unspecified) operand and argument
 * order: every expression containing a call or a read of gc is rewritten
 * into explicitly sequenced temporaries, left to right (anf()), with
 * `&&` / `||` / ternaries turned into if statements so only the taken side
 * runs; call-free subexpressions stay inline (they read only locals, which
 * no helper writes). Values the generator must know while generating
 * (divisors, short-circuit and ternary conditions it relies on) are
 * evaluated speculatively without side effects and never contain a value
 * that depends on order (peek_T, gcnow, gc).
 *
 * M3: FLOAT EXPRESSIONS (unless --no-floats). main also declares f64
 * variables f0..f3 (literals such as 1e300, -0.0, 0.1) and fz (zero), and
 * f32 variables h0, h1 (1e30, 16777217, 3.4e38, 1e-45, ...) and hz (zero).
 * Float expressions use + - * / and unary minus, untyped float literals
 * (1_000.5, -3.75, 1.5e-7), untyped integer constants (`f0 * 3`), casts of
 * integer expressions to f64 / f32, casts between f64 and f32, f32 operands
 * in f64 expressions (widening), calls of the float helpers id_T / bump_T /
 * sub_T (T = f64, f32; arguments untyped, typed, or f32 widening to f64)
 * and divisions by fz / hz (+-inf, NaN: IEEE, never a panic). They appear as
 * print arguments (shortest round-trip text, §4.11: the fewest digits
 * that read back with strtod for f64 / strtof for f32, the closest such
 * decimal; the oracle finds it from the exact decimal expansion, the
 * generator from C's correctly rounded text and its neighbours), as `GET TO THE CHOPPER fN HERE IS MY
 * INVITATION ...`, in comparisons (bool operands, NaN unordered) and in
 * saturating casts to every integer type (I'M A COP YOU IDIOT(u8, f) - NaN
 * 0, out of range the extremes). Operator typing (§4.2): two typed operands
 * give the wider float type; an untyped constant tree takes the type of the
 * other operand or of its target (print arguments and cast operands: f64).
 * THE KIND RULE (Go's untyped constants): an operator whose operands are all
 * untyped integers is INTEGER arithmetic, folded exactly and converted to
 * the float type once where it meets it (`0 * -5` is +0.0, `7 / 2` is 3,
 * `-7 / 2` is -3, `7 % -2` is 1, `1 << 30` exact; gen_itree() generates
 * such subtrees with + - * / % << >> & | ^, unary minus and ~, non-exact
 * quotients and negative operands, values within 2^40, so integers beyond
 * 2^24 round at f32). The same rule holds for the operand of a cast to a
 * float type (N_FICAST) and for a ternary of such trees (N_ITERN) whose
 * condition is usually known only at run time: each branch is exact and
 * converted on its own. BIG trees (print arguments `I'M A COP YOU
 * IDIOT(f32 | f64, tree)`) have literals up to 2^64 - 1, shift counts up to
 * 100 and values up to 2^125, so they test exactness beyond 64 bits and a
 * single rounding to f32 / f64 of values beyond 2^53; an operator with an
 * untyped float operand is a float operation
 * computed at the target type, its integer operand converted first, and at
 * f32 every leaf and every intermediate result is rounded to f32 (`1e8 +
 * 1.0 - 1e8` is 0; `(7 / 2) + 0.5` is 3.5). The oracle computes integer
 * subtrees with C's int64_t operators and converts them with C's int64_t ->
 * float / double conversion, BIG ones with its own two's complement 128-bit
 * arithmetic (w128) and correctly rounded conversion; the generator's
 * evali() works on 128-bit sign and magnitude and converts through the
 * decimal text with strtod / strtof.
 * Constant trees stay finite and bounded at both float types (sema folds
 * them, and a constant operation on finite operands that overflows is
 * E0310), and are never divided by a constant zero (an integer one would
 * be E0316). Calls in float expressions and in their
 * integer subexpressions are sequenced like every other call (anf()). The
 * oracle computes in C float / double with one operator per IEEE operation
 * (compiled with -ffp-contract=off) and has its own printer, f64 -> f32
 * rounding and saturating conversions (pr_fx, d2f, f2s, f2u); the
 * generator's model (evalf_at, rnd_f32, sat_f2i, fmt_float) is a third
 * implementation.
 *
 * M4: ASSIGNMENT ORDER (--assign): instead of expressions, every program is
 * a sequence of assignments to array / slice / pointer places whose index
 * expressions, dereferenced pointers and right-hand sides call
 * side-effecting helpers; see "M4: ASSIGNMENT-ORDER PROGRAMS" below. N then
 * counts statements (K per program). The other flags are ignored there,
 * except --no-panics. M5: the places include record fields (an array of
 * records whose pointer, slice and pointer-to-array fields point into the
 * same storage, reached by index, through a call returning a pointer and
 * through pointer fields), and whole records are copied by value.
 *
 * Plain C11 + POSIX; no dependency on the compiler's sources. No mutable
 * globals: all state lives in Gen / Harness.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1 /* sysconf(_SC_NPROCESSORS_ONLN) */
#endif

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

/* ------------------------------------------------------------------------ */
/* Utilities                                                                */
/* ------------------------------------------------------------------------ */

typedef struct Buf {
    char *d;
    size_t n, cap;
} Buf;

static void die(const char *fmt, ...) {
    va_list ap;
    fputs("gen_expr: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(2);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

static void bput(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        while (c < b->n + n + 1) c *= 2;
        b->d = xrealloc(b->d, c);
        b->cap = c;
    }
    memcpy(b->d + b->n, s, n);
    b->n += n;
    b->d[b->n] = '\0';
}

static void bputs(Buf *b, const char *s) { bput(b, s, strlen(s)); }
static void bputc(Buf *b, char c) { bput(b, &c, 1); }

static void bprintf(Buf *b, const char *fmt, ...) {
    char tmp[512];
    int n;
    va_list ap;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) die("vsnprintf failed");
    if ((size_t)n < sizeof tmp) {
        bput(b, tmp, (size_t)n);
    } else {
        char *big = xmalloc((size_t)n + 1);
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        bput(b, big, (size_t)n);
        free(big);
    }
}

static void bfree(Buf *b) {
    free(b->d);
    b->d = NULL;
    b->n = b->cap = 0;
}

static bool write_file(const char *path, const Buf *b) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    if (b->n && fwrite(b->d, 1, b->n, f) != b->n) {
        fclose(f);
        return false;
    }
    return fclose(f) == 0;
}

static bool read_file(const char *path, Buf *out) {
    FILE *f = fopen(path, "rb");
    char tmp[8192];
    size_t k;
    out->n = 0;
    if (!f) return false;
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) bput(out, tmp, k);
    fclose(f);
    if (!out->d) bput(out, "", 0);
    return true;
}

/* ------------------------------------------------------------------------ */
/* Random numbers (splitmix64)                                              */
/* ------------------------------------------------------------------------ */

typedef struct Rng {
    uint64_t s;
} Rng;

static uint64_t rng_next(Rng *r) {
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static uint32_t below(Rng *r, uint32_t n) { return n ? (uint32_t)(rng_next(r) % n) : 0; }
static bool pct(Rng *r, unsigned p) { return below(r, 100) < p; }

/* ------------------------------------------------------------------------ */
/* Types and values                                                         */
/* ------------------------------------------------------------------------ */

typedef enum Ty { T_BOOL, T_I8, T_I16, T_I32, T_I64, T_ISIZE, T_U8, T_U16, T_U32, T_U64, T_USIZE, T_COUNT } Ty;
/* M3 floats: f64 and f32 nodes (never index TY[], which covers bool and
 * the integers only; T_COUNT itself marks a void call). */
#define T_F64 ((Ty)(T_COUNT + 1))
#define T_F32 ((Ty)(T_COUNT + 2))

typedef struct TyInfo {
    const char *name;  /* canonical ArnoldC spelling */
    const char *ctype; /* oracle C type */
    unsigned bits;     /* width on both targets (LP64) */
    unsigned minb, maxb; /* width range used by the implicit-conversion rules */
    bool sgn;
} TyInfo;

static const TyInfo TY[T_COUNT] = {
    {"bool", "bool", 1, 1, 1, false},
    {"i8", "int8_t", 8, 8, 8, true},
    {"i16", "int16_t", 16, 16, 16, true},
    {"i32", "int32_t", 32, 32, 32, true},
    {"i64", "int64_t", 64, 64, 64, true},
    {"isize", "int64_t", 64, 32, 64, true},
    {"u8", "uint8_t", 8, 8, 8, false},
    {"u16", "uint16_t", 16, 16, 16, false},
    {"u32", "uint32_t", 32, 32, 32, false},
    {"u64", "uint64_t", 64, 64, 64, false},
    {"usize", "uint64_t", 64, 32, 64, false},
};

static bool is_int(Ty t) { return t != T_BOOL; }
static bool is_fty(Ty t) { return t == T_F64 || t == T_F32; }
/* The oracle C type and the canonical ArnoldC name of any value type. */
static const char *ty_ctype(Ty t) { return t == T_F64 ? "double" : t == T_F32 ? "float" : TY[t].ctype; }
static const char *ty_name(Ty t) { return t == T_F64 ? "f64" : t == T_F32 ? "f32" : TY[t].name; }

/* Implicit widening S -> T (§4.2): same signedness to a wider type, or
 * unsigned to a strictly wider signed type; isize/usize count as 32..64. */
static bool widens(Ty s, Ty t) {
    if (s == t || !is_int(s) || !is_int(t)) return false;
    if (TY[s].sgn == TY[t].sgn) return TY[s].maxb <= TY[t].minb;
    if (!TY[s].sgn && TY[t].sgn) return TY[s].maxb < TY[t].minb;
    return false;
}

/* Normalise 64 bits to type t: sign-extended for signed types, zero-extended
 * for unsigned, 0/1 for bool. */
static uint64_t norm(Ty t, uint64_t v) {
    unsigned b = TY[t].bits;
    if (t == T_BOOL) return v != 0;
    if (b == 64) return v;
    v &= (1ull << b) - 1;
    if (TY[t].sgn && (v >> (b - 1))) v |= ~((1ull << b) - 1);
    return v;
}

static int64_t s64(uint64_t v) { return v >= 0x8000000000000000ull ? -(int64_t)(~v) - 1 : (int64_t)v; }

static uint64_t ty_min(Ty t) {
    if (!TY[t].sgn) return 0;
    return norm(t, 1ull << (TY[t].bits - 1));
}
static uint64_t ty_max(Ty t) {
    if (t == T_BOOL) return 1;
    if (TY[t].sgn) return (1ull << (TY[t].bits - 1)) - 1;
    return TY[t].bits == 64 ? ~0ull : (1ull << TY[t].bits) - 1;
}

/* Value conversion (casts and implicit conversions alike). */
static uint64_t conv(uint64_t v, Ty from, Ty to) {
    (void)from;
    if (to == T_BOOL) return v != 0;
    return norm(to, v);
}

static void fmt_val(Buf *b, Ty t, uint64_t v) {
    if (t == T_BOOL) bputs(b, v ? "1" : "0");
    else if (TY[t].sgn) bprintf(b, "%" PRId64, s64(v));
    else bprintf(b, "%" PRIu64, v);
}

/* Does the literal (neg, mag) fit type t? */
static bool lit_fits(Ty t, bool neg, uint64_t mag) {
    if (!is_int(t)) return false;
    if (neg && mag == 0) neg = false;
    if (TY[t].sgn) {
        uint64_t lim = 1ull << (TY[t].bits - 1);
        return neg ? mag <= lim : mag < lim;
    }
    return !neg && (TY[t].bits == 64 || mag < (1ull << TY[t].bits));
}

/* ------------------------------------------------------------------------ */
/* Expressions                                                              */
/* ------------------------------------------------------------------------ */

/* N_CALL: a call of g->fns[fn] (arguments a, b); N_TEMP: an oracle
 * temporary (anf(); var = its number). */
/* M3 floats (f64 and f32, unless --no-floats): N_FVAR a float variable
 * (Gen.fvars), N_FLIT an untyped float literal, N_FILIT an untyped integer
 * literal in a float expression, N_FBIN + - * / (op), N_FNEG unary minus,
 * N_FCAST I'M A COP YOU IDIOT(f64 | f32, integer expression), N_FCVT
 * I'M A COP YOU IDIOT(f32, f64 expression) / (f64, f32 expression), N_FCALL
 * a call of a float helper, N_F2I I'M A COP YOU IDIOT(T, float expression)
 * (saturating), N_FCMP a float comparison, N_FICAST I'M A COP YOU
 * IDIOT(f64 | f32, untyped integer tree) (the kind rule: the tree, `a`,
 * materialised at the cast's type), N_ITERN a ternary of untyped integer
 * trees (uf == 2; condition c, branches a and b), only at the top of an
 * integer tree or as a branch of another N_ITERN. */
typedef enum NK {
    N_VAR, N_ACC, N_LIT, N_CHAR, N_ATLIT, N_MINMAX, N_CAST, N_UN, N_BIN, N_TERN, N_CALL, N_TEMP,
    N_FVAR, N_FLIT, N_FILIT, N_FBIN, N_FNEG, N_FCAST, N_FCVT, N_FCALL, N_F2I, N_FCMP, N_FICAST, N_ITERN
} NK;

typedef enum Op {
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_SHL, OP_SHR,
    OP_LT, OP_LE, OP_GT, OP_GE, OP_EQ, OP_NE,
    OP_BAND, OP_BXOR, OP_BOR, OP_LAND, OP_LOR, OP_COUNT
} Op;

enum { U_NEG, U_NOT, U_BITNOT };

static const struct {
    const char *phrase, *sym;
    int prec; /* higher binds tighter */
} OPS[OP_COUNT] = {
    {"GET UP", "+", 9},
    {"GET DOWN", "-", 9},
    {"YOU'RE FIRED", "*", 10},
    {"HE HAD TO SPLIT", "/", 10},
    {"I LET HIM GO", "%", 10},
    {"WHAT A HOTHEAD", "<<", 8},
    {"EVERYBODY CHILL", ">>", 8},
    {"YOU HIT LIKE A VEGETARIAN", "<", 7},
    {"I'M AN OBSOLETE DESIGN", "<=", 7},
    {"LET OFF SOME STEAM BENNET", ">", 7},
    {"I'M OLD NOT OBSOLETE", ">=", 7},
    {"YOU ARE NOT YOU YOU ARE ME", "==", 6},
    {"IT'S NOT A TUMOR", "!=", 6},
    {"THEY WERE ALL BAD", "&", 5},
    {"ONLY THEIR MOTHER CAN TELL THEM APART", "^", 4},
    {"COOL PARTY", "|", 3},
    {"KNOCK KNOCK", "&&", 2},
    {"CONSIDER THAT A DIVORCE", "||", 1},
};

static const struct {
    const char *phrase, *sym;
} UNS[3] = {{"GET DOWN", "-"}, {"NOT TO BE", "!"}, {"TONIGHT HELL FREEZES OVER", "~"}};

#define PREC_PREFIX 11
#define PREC_PRIMARY 12

static bool op_is_cmp(int op) { return op >= OP_LT && op <= OP_NE; }
static bool op_is_bitwise(int op) { return op == OP_BAND || op == OP_BXOR || op == OP_BOR; }
static bool op_is_logical(int op) { return op == OP_LAND || op == OP_LOR; }
static bool op_is_shift(int op) { return op == OP_SHL || op == OP_SHR; }

typedef struct Node {
    NK k;
    Ty ty;        /* type the node is computed at (untyped: the context type) */
    bool untyped; /* only untyped constants below: sema types it from context */
    int op;       /* Op, U_*, or for N_MINMAX 0 = @min / 1 = @max */
    Ty opty;      /* N_BIN arithmetic/bitwise/comparison: operand type */
    int var;      /* N_VAR */
    bool neg;     /* N_LIT: value is -mag */
    uint64_t mag; /* N_LIT magnitude; N_CHAR / N_ATLIT value */
    int fn;       /* N_CALL: index into Gen.fns */
    bool panic;   /* the deliberate division by zero (copies keep it) */
    int uf;       /* float nodes: 0 typed (ty is f32 or f64, untyped
                     constants included once materialised), 1 untyped float
                     constant, 2 untyped integer constant (the KIND rule:
                     an operator over untyped integers only is integer
                     arithmetic, one with an untyped float operand a float
                     operation); an untyped tree is materialised at its
                     target type (materialise()) */
    bool itree;   /* an untyped INTEGER tree materialised at the float type
                     ty: computed exactly as integers (its nodes keep uf ==
                     2 and may use % << >> & | ^ ~), then converted to
                     ty once */
    bool big;     /* a node of an untyped integer tree bounded by 2^125
                     instead of 2^40 (BIG_BITS) */
    double fval;  /* N_FLIT value (strtod of ftext) */
    double fval32; /* N_FLIT value at f32 (strtof of ftext: one rounding) */
    const char *ftext; /* N_FLIT spelling (`_` separators allowed) */
    struct Node *a, *b, *c;
} Node;

/* ------------------------------------------------------------------------ */
/* Statements                                                               */
/* ------------------------------------------------------------------------ */

typedef enum SK { S_PRINT, S_ASSIGN, S_COMPOUND, S_INC, S_DEC, S_CHAIN, S_IF, S_WHILE, S_COMMENT, S_CALL, S_TRACE, S_FASSIGN } SK;

typedef struct PArg {
    const char *label; /* string argument (NULL: expression) */
    Node *e;
} PArg;

typedef struct Stmt Stmt;
typedef struct Block {
    Stmt **v;
    size_t n;
} Block;

struct Stmt {
    SK k;
    int stream;     /* S_PRINT: 0 TALK, 1 WHISPER, 2 DILLON */
    PArg *args;
    size_t nargs;
    int var;        /* target variable */
    Node *e;        /* S_ASSIGN value; S_COMPOUND / S_INC / S_DEC: the full
                       `var OP rhs` node; S_CHAIN init; S_WHILE condition */
    int op;         /* S_COMPOUND operator */
    Node **steps;   /* S_CHAIN: the step operands (BIN nodes over N_ACC) */
    size_t nsteps;
    Node **conds;   /* S_IF arms */
    Block *bodies;
    size_t narms;
    bool has_else;
    Block els;
    Block body;     /* S_WHILE */
    Stmt *reset;    /* S_WHILE: counter reset before the loop */
    const char *text; /* S_COMMENT */
    bool mars;      /* S_CALL: GET YOUR ASS TO MARS var (e is the call) */
    bool atoms;     /* S_CALL: legacy atom-list form DO IT NOW f a b */
};

/* ------------------------------------------------------------------------ */
/* Generator state                                                          */
/* ------------------------------------------------------------------------ */

#define MAX_VARS 96

typedef struct Var {
    char name[24];
    Ty ty;
    uint64_t val;      /* current value during generation/execution */
    uint64_t init;     /* initial value */
    bool has_init;
    bool counter;      /* loop counter: never mutated by random statements */
    bool infer;        /* declared without `: T` (type inferred from init) */
    Node *init_e;      /* initialiser expression (typed) when infer */
    bool global;       /* the global `gc` (M3 calls): a top-level variable that
                          bump_T helpers write, so reading it is order-dependent */
} Var;

/* M3 helper functions (see the header comment). */
typedef enum FK { F_ID, F_BUMP, F_PEEK, F_SUB, F_GCNOW, F_TICK } FK;

typedef struct Fn {
    char name[24];
    FK k;
    Ty ty;           /* return and parameter type (F_TICK: none) */
    unsigned id;     /* trace id K */
    int np;          /* number of parameters */
    bool legacy_hdr; /* multi-line header with I NEED ... lines */
    bool untyped_hdr;/* legacy header, i32: untyped params and a bare GIVE */
    bool after_main; /* defined after YOU HAVE BEEN TERMINATED */
    bool via_local;  /* returns through a local (HEY CHRISTMAS TREE r ...) */
} Fn;

#define MAX_FNS 64

/* M3: a float variable of main (f64: f0, f1, ...; f32: h0, h1; fz and hz
 * stay zero for inf / NaN). Values are doubles holding the exact value at
 * the variable's type. */
typedef struct FVar {
    char name[8];
    Ty ty;
    double val, init;
    const char *text; /* initialiser literal */
} FVar;

#define MAX_FV 10

typedef struct Opts {
    uint64_t seed;
    unsigned per_prog;
    bool untyped_sub;
    bool stmts;
    bool ctrl;
    bool panics;
    bool calls;
    bool floats;
    bool assign;   /* M4: assignment-order programs instead (--assign) */
} Opts;

typedef struct Gen {
    Rng rng;
    const Opts *o;
    const char *path; /* the ArnoldC file as passed to arnoldc (panic messages) */
    Var vars[MAX_VARS];
    int nvars;
    int counters[4];
    int ncounters;
    bool env_known;  /* values of vars at this point are known statically */
    int loop_depth;
    int if_depth;
    uint64_t acc;    /* chain accumulator during execution */
    Ty acc_ty;
    unsigned nexpr;  /* print-argument expressions generated */
    unsigned label;
    Block top;
    Buf out, err;    /* expected program output */
    bool zero_div;   /* interpreter hit a zero divisor (generator bug) */
    const Node *panic_node; /* the one deliberate division by zero, or NULL */
    bool panicked;   /* the interpreter reached it: the program stops */
    unsigned panic_line, panic_col; /* its operator in the rendered ArnoldC */
    /* M3 calls */
    bool calls;      /* helpers exist (o->calls, after the declarations) */
    Fn fns[MAX_FNS];
    int nfns;
    int gc;          /* index of the global gc in vars, -1 without calls */
    int fn_tick, fn_gcnow;
    uint64_t trace;  /* trace accumulator during execution */
    uint64_t trace_decl, gc_decl; /* trace and gc after main's declarations */
    int64_t gc_base, gc_mul; /* gc's constant initialiser GC_BASE * gc_mul */
    unsigned spec;   /* >0: speculative evaluation, calls have no effect */
    unsigned no_impure; /* >0: generate no order-dependent value (peek_T,
                           gcnow, gc), because it is evaluated speculatively */
    unsigned ntemp;  /* oracle temporaries */
    /* M3 floats */
    FVar fvars[MAX_FV];
    int nfv;
    int fz;          /* index of the zero f64 variable */
    int hz;          /* index of the zero f32 variable */
    bool floats;     /* f64 expressions are generated (o->floats, after the
                        declarations) */
    /* node / statement arena */
    void **blocks;
    size_t nblocks;
} Gen;

static void *galloc(Gen *g, size_t n) {
    void *p = xmalloc(n);
    memset(p, 0, n);
    g->blocks = xrealloc(g->blocks, (g->nblocks + 1) * sizeof *g->blocks);
    g->blocks[g->nblocks++] = p;
    return p;
}

static void gfree(Gen *g) {
    size_t i;
    for (i = 0; i < g->nblocks; i++) free(g->blocks[i]);
    free(g->blocks);
    g->blocks = NULL;
    g->nblocks = 0;
    bfree(&g->out);
    bfree(&g->err);
}

static Node *nn(Gen *g, NK k, Ty ty) {
    Node *n = galloc(g, sizeof *n);
    n->k = k;
    n->ty = ty;
    return n;
}

static Stmt *ns(Gen *g, SK k) {
    Stmt *s = galloc(g, sizeof *s);
    s->k = k;
    return s;
}

static void block_push(Gen *g, Block *b, Stmt *s) {
    Stmt **v = galloc(g, (b->n + 1) * sizeof *v);
    if (b->n) memcpy(v, b->v, b->n * sizeof *v);
    v[b->n++] = s;
    b->v = v;
}

/* ------------------------------------------------------------------------ */
/* Interpreter (expected output; also used to keep divisors nonzero)        */
/* ------------------------------------------------------------------------ */

static uint64_t lit_bits(const Node *n) { return norm(n->ty, n->neg ? 0 - n->mag : n->mag); }

static uint64_t eval(Gen *g, const Node *n);

/* Value of child c converted to type t. */
static uint64_t eval_as(Gen *g, const Node *c, Ty t) { return conv(eval(g, c), c->ty, t); }

static uint64_t eval_bin(Gen *g, const Node *n) {
    Ty t = n->ty, ot = n->opty;
    uint64_t x, y;
    unsigned bits;
    switch (n->op) {
    case OP_LAND:
        return eval(g, n->a) != 0 && eval(g, n->b) != 0;
    case OP_LOR:
        return eval(g, n->a) != 0 || eval(g, n->b) != 0;
    case OP_SHL:
    case OP_SHR:
        x = eval_as(g, n->a, t);
        y = eval(g, n->b); /* the count keeps its own type */
        bits = TY[t].bits;
        y &= bits - 1;
        if (n->op == OP_SHL) return norm(t, x << y);
        if (TY[t].sgn && (x >> 63)) return norm(t, ~(~x >> y));
        return norm(t, x >> y);
    default:
        break;
    }
    x = eval_as(g, n->a, ot);
    y = eval_as(g, n->b, ot);
    switch (n->op) {
    case OP_ADD: return norm(t, x + y);
    case OP_SUB: return norm(t, x - y);
    case OP_MUL: return norm(t, x * y);
    case OP_DIV:
    case OP_MOD:
        if (y == 0) {
            if (n == g->panic_node) g->panicked = true;
            else g->zero_div = true;
            return 0;
        }
        if (TY[t].sgn) {
            int64_t a = s64(x), b = s64(y);
            if (b == -1) return n->op == OP_DIV ? norm(t, 0 - x) : 0;
            return norm(t, (uint64_t)(n->op == OP_DIV ? a / b : a % b));
        }
        return norm(t, n->op == OP_DIV ? x / y : x % y);
    case OP_LT: return TY[ot].sgn ? s64(x) < s64(y) : x < y;
    case OP_LE: return TY[ot].sgn ? s64(x) <= s64(y) : x <= y;
    case OP_GT: return TY[ot].sgn ? s64(x) > s64(y) : x > y;
    case OP_GE: return TY[ot].sgn ? s64(x) >= s64(y) : x >= y;
    case OP_EQ: return x == y;
    case OP_NE: return x != y;
    case OP_BAND: return norm(t, x & y);
    case OP_BXOR: return norm(t, x ^ y);
    case OP_BOR: return norm(t, x | y);
    default: break;
    }
    die("eval_bin: bad op %d", n->op);
    return 0;
}

/* A call: arguments left to right (converted to the parameter type), then
 * the helper's effect on trace / gc (not while evaluating speculatively),
 * then its value. */
static uint64_t eval_call(Gen *g, const Node *n) {
    const Fn *f = &g->fns[n->fn];
    uint64_t x = 0, y = 0;
    if (f->np > 0) x = eval_as(g, n->a, f->ty);
    if (f->np > 1) y = eval_as(g, n->b, f->ty);
    if (g->spec && (f->k == F_PEEK || f->k == F_GCNOW)) die("internal: order-dependent call evaluated speculatively");
    if (!g->spec) {
        g->trace = g->trace * 31u + f->id;
        if (f->k == F_BUMP) g->vars[g->gc].val = norm(T_I64, g->vars[g->gc].val + f->id);
    }
    switch (f->k) {
    case F_ID:
    case F_BUMP: return x;
    case F_PEEK: return norm(f->ty, x + norm(f->ty, g->vars[g->gc].val));
    case F_SUB: return f->ty == T_BOOL ? (x ^ y) : norm(f->ty, x - y);
    case F_GCNOW: return g->vars[g->gc].val;
    case F_TICK: return 0;
    }
    return 0;
}

/* ---- M3 floats: the generator's own model --------------------------------- */

/* Rounding a double to f32 (the generator's own model, with explicit bounds
 * so it never relies on the conversion of an out-of-range double): FLT_MAX
 * plus half an ulp (2^128 - 2^103) and beyond is infinite, values between
 * FLT_MAX and that bound round down to FLT_MAX, every other value is in
 * range for the C conversion (round to nearest even). */
static double rnd_f32(double v) {
    double bound = ldexp(1.0, 128) - ldexp(1.0, 103), fmax = ldexp(1.0, 128) - ldexp(1.0, 104);
    if (v != v) return v;
    if (v >= bound) return HUGE_VAL;
    if (v <= -bound) return -HUGE_VAL;
    if (v > fmax) return fmax;
    if (v < -fmax) return -fmax;
    return (double)(float)v;
}

/* A value computed in double, rounded to float type t (f64: unchanged; one
 * IEEE operation on f32 operands computed in double and rounded once is
 * exactly the f32 operation, for + - * /). */
static double rnd_at(Ty t, double v) { return t == T_F32 ? rnd_f32(v) : v; }

static double eval_fcall(Gen *g, const Node *n);

/* Bounds on every value of an untyped integer tree in a float expression
 * (generation keeps each node within them, so the generator's sign and
 * magnitude, the oracle's int64_t or two's complement 128-bit arithmetic
 * and the compiler's exact 128-bit folding all agree): |v| <= 2^40 in an
 * ordinary tree (which may also be an operand of float constant
 * arithmetic), |v| <= 2^125 in a BIG one (Node.big: a cast operand or a
 * ternary branch, beyond 64 bits and f32's 2^24 / f64's 2^53). */
#define ITREE_BITS 40
#define BIG_BITS 125

/* An exact integer: sign and 128-bit magnitude (zero is never negative). */
typedef struct IV {
    bool neg;
    uint64_t hi, lo;
} IV;

static IV iv_make(bool neg, uint64_t hi, uint64_t lo) {
    IV v;
    v.neg = neg && (hi | lo) != 0;
    v.hi = hi;
    v.lo = lo;
    return v;
}
static bool iv_zero(IV a) { return (a.hi | a.lo) == 0; }
static int mag_cmp(IV a, IV b) { return a.hi != b.hi ? (a.hi < b.hi ? -1 : 1) : a.lo != b.lo ? (a.lo < b.lo ? -1 : 1) : 0; }
/* bit length of the magnitude */
static int mag_bits(IV a) {
    int n = 0;
    uint64_t w = a.hi ? a.hi : a.lo;
    while (w) {
        n++;
        w >>= 1;
    }
    return a.hi ? 64 + n : n;
}
static bool mag_le_pow2(IV a, int bits) {
    int n = mag_bits(a);
    if (n <= bits) return true;
    if (n > bits + 1) return false;
    /* exactly 2^bits? */
    return bits >= 64 ? a.lo == 0 && a.hi == (UINT64_C(1) << (bits - 64)) : a.hi == 0 && a.lo == (UINT64_C(1) << bits);
}
static IV mag_add(IV a, IV b, bool neg) {
    uint64_t lo = a.lo + b.lo;
    return iv_make(neg, a.hi + b.hi + (lo < a.lo), lo);
}
/* |a| - |b|, |a| >= |b| */
static IV mag_sub(IV a, IV b, bool neg) { return iv_make(neg, a.hi - b.hi - (a.lo < b.lo), a.lo - b.lo); }
static IV iv_add(IV a, IV b) {
    if (a.neg == b.neg) return mag_add(a, b, a.neg);
    return mag_cmp(a, b) >= 0 ? mag_sub(a, b, a.neg) : mag_sub(b, a, b.neg);
}
static IV iv_neg(IV a) { return iv_make(!a.neg, a.hi, a.lo); }
static IV mag_shl1(IV a) { return iv_make(a.neg, (a.hi << 1) | (a.lo >> 63), a.lo << 1); }
/* |a| * |b| by shift and add; false beyond 2^126 */
static bool iv_mul(IV a, IV b, IV *out) {
    IV r = iv_make(false, 0, 0), x = iv_make(false, a.hi, a.lo);
    int i, nb = mag_bits(b);
    if (mag_bits(a) + nb > 127) return false;
    for (i = 0; i < nb; i++) {
        if (i < 64 ? (b.lo >> i) & 1 : (b.hi >> (i - 64)) & 1) r = mag_add(r, x, false);
        x = mag_shl1(x);
    }
    *out = iv_make(a.neg != b.neg, r.hi, r.lo);
    return true;
}
/* truncating |a| / |b| and |a| % |b| (b != 0), long division */
static void mag_divmod(IV a, IV b, IV *q, IV *r) {
    IV qq = iv_make(false, 0, 0), rr = iv_make(false, 0, 0);
    int i;
    for (i = 127; i >= 0; i--) {
        rr = mag_shl1(rr);
        if (i >= 64 ? (a.hi >> (i - 64)) & 1 : (a.lo >> i) & 1) rr.lo |= 1;
        if (mag_cmp(rr, b) >= 0) {
            rr = mag_sub(rr, b, false);
            if (i >= 64) qq.hi |= UINT64_C(1) << (i - 64);
            else qq.lo |= UINT64_C(1) << i;
        }
    }
    *q = qq;
    *r = rr;
}
/* two's complement 128-bit pattern of a (|a| < 2^127) and back */
static void iv_bits(IV a, uint64_t *hi, uint64_t *lo) {
    *hi = a.hi;
    *lo = a.lo;
    if (a.neg) {
        *lo = ~a.lo + 1;
        *hi = ~a.hi + (*lo == 0);
    }
}
static IV iv_of_bits(uint64_t hi, uint64_t lo) {
    if (hi >> 63) {
        uint64_t l = ~lo + 1;
        return iv_make(true, ~hi + (l == 0), l);
    }
    return iv_make(false, hi, lo);
}

/* Exact value of an untyped integer tree (N_FILIT / N_FNEG (- or ~) /
 * N_FBIN with uf == 2, or an itree root; N_ITERN chooses a branch by its
 * condition's current value): / truncates toward zero, % takes the
 * dividend's sign, << is multiplication by 2^n, >> is floor division by 2^n
 * (arithmetic shift), & | ^ ~ act on the infinite two's complement. false:
 * a zero divisor, a count outside [0, 126], or a value beyond the tree's
 * bound (2^40, or 2^125 when n->big). */
static bool evali(Gen *g, const Node *n, IV *v) {
    IV x, y;
    int lim = n->big ? BIG_BITS : ITREE_BITS;
    switch (n->k) {
    case N_FILIT:
        *v = iv_make(n->neg, 0, n->mag);
        break;
    case N_ITERN:
        if (!evali(g, eval(g, n->c) != 0 ? n->a : n->b, v)) return false;
        break;
    case N_FNEG:
        if (!evali(g, n->a, &x)) return false;
        *v = n->op == U_BITNOT ? iv_add(iv_neg(x), iv_make(true, 0, 1)) : iv_neg(x); /* ~x == -x - 1 */
        break;
    case N_FBIN:
        if (!evali(g, n->a, &x) || !evali(g, n->b, &y)) return false;
        switch (n->op) {
        case OP_ADD: *v = iv_add(x, y); break;
        case OP_SUB: *v = iv_add(x, iv_neg(y)); break;
        case OP_MUL:
            if (!iv_mul(x, y, v)) return false;
            break;
        case OP_DIV:
        case OP_MOD: {
            IV q, r;
            if (iv_zero(y)) return false;
            mag_divmod(x, y, &q, &r);
            *v = n->op == OP_DIV ? iv_make(x.neg != y.neg, q.hi, q.lo) : iv_make(x.neg, r.hi, r.lo);
            break;
        }
        case OP_SHL:
        case OP_SHR: {
            int c, i;
            if (y.neg || y.hi || y.lo > 126) return false;
            c = (int)y.lo;
            if (n->op == OP_SHL) {
                if (!iv_zero(x) && mag_bits(x) + c > 127) return false;
                *v = x;
                for (i = 0; i < c; i++) *v = mag_shl1(*v);
            } else {
                /* floor(x / 2^c): truncate the magnitude, and a negative x
                 * with a nonzero remainder goes one further down */
                IV p = iv_make(false, 0, 1), q, r;
                for (i = 0; i < c; i++) p = mag_shl1(p);
                mag_divmod(x, p, &q, &r);
                *v = iv_make(x.neg, q.hi, q.lo);
                if (x.neg && !iv_zero(r)) *v = iv_add(*v, iv_make(true, 0, 1));
            }
            break;
        }
        case OP_BAND:
        case OP_BOR:
        case OP_BXOR: {
            uint64_t ah, al, bh, bl;
            iv_bits(x, &ah, &al);
            iv_bits(y, &bh, &bl);
            *v = n->op == OP_BAND ? iv_of_bits(ah & bh, al & bl)
                 : n->op == OP_BOR ? iv_of_bits(ah | bh, al | bl)
                                   : iv_of_bits(ah ^ bh, al ^ bl);
            break;
        }
        default: return false;
        }
        break;
    default:
        return false;
    }
    return mag_le_pow2(*v, lim);
}

/* The finished integer v of an untyped integer tree at float type t: one
 * rounding, from its decimal text with strtod / strtof (correctly rounded;
 * an implementation independent of the compiler's and the oracle's). */
static double i2f_at(Ty t, IV v) {
    char d[48], *p = d + sizeof d - 1;
    IV ten = iv_make(false, 0, 10), x = iv_make(false, v.hi, v.lo), q, r;
    *p = '\0';
    do {
        mag_divmod(x, ten, &q, &r);
        *--p = (char)('0' + r.lo);
        x = q;
    } while (!iv_zero(x));
    if (v.neg) *--p = '-';
    return t == T_F32 ? (double)strtof(p, NULL) : strtod(p, NULL);
}

/* Value of a float node. An untyped node (uf != 0) is evaluated as if it
 * were materialised at `mt`: an untyped INTEGER tree (uf == 2, or an itree)
 * is integer arithmetic, exact, converted to the float type once (`0 * -5`
 * is +0.0 and `7 / 2` is 3.0); every operation of an untyped FLOAT tree is
 * computed at the target type, its integer operands converted first (at
 * f32 every leaf and intermediate result is rounded to f32); a typed node
 * uses its own type (the generator calls it with mt for the guards on
 * untyped trees, which may still be materialised at either float type). */
static double evalf_at(Gen *g, const Node *n, Ty mt) {
    Ty t = n->uf ? mt : n->ty;
    double x, y;
    if (n->itree || n->uf == 2) {
        IV iv;
        if (!evali(g, n, &iv)) die("internal: an untyped integer tree out of bounds");
        return i2f_at(t, iv);
    }
    switch (n->k) {
    case N_FVAR: return g->fvars[n->var].val;
    case N_FLIT: return t == T_F32 ? n->fval32 : n->fval;
    case N_FNEG: x = evalf_at(g, n->a, mt); return -x;
    case N_FCAST: {
        uint64_t v = eval(g, n->a);
        bool sgn = n->a->ty != T_BOOL && TY[n->a->ty].sgn;
        /* one rounding from the integer (C's int -> float conversion is
         * correctly rounded); never through double for f32 */
        if (t == T_F32) return sgn ? (double)(float)s64(v) : (double)(float)v;
        return sgn ? (double)s64(v) : (double)v;
    }
    case N_FCVT: x = evalf_at(g, n->a, mt); return rnd_at(t, x);
    case N_FICAST: return evalf_at(g, n->a, mt); /* the itree, at the cast's type */
    case N_FCALL: return eval_fcall(g, n);
    case N_FBIN:
        x = evalf_at(g, n->a, mt);
        y = evalf_at(g, n->b, mt);
        switch (n->op) {
        case OP_ADD: return rnd_at(t, x + y);
        case OP_SUB: return rnd_at(t, x - y);
        case OP_MUL: return rnd_at(t, x * y);
        case OP_DIV: return rnd_at(t, x / y);
        default: break;
        }
        break;
    default: break;
    }
    die("internal: evalf of node kind %d", (int)n->k);
    return 0;
}

static double evalf(Gen *g, const Node *n) {
    if (n->uf) die("internal: an untyped float tree evaluated before materialisation");
    return evalf_at(g, n, n->ty);
}

/* A float helper call: arguments left to right (each already at the
 * parameter type, or an f32 value widening exactly to an f64 parameter),
 * then the effect on trace / gc (not while evaluating speculatively), then
 * the value at the helper's type. */
static double eval_fcall(Gen *g, const Node *n) {
    const Fn *f = &g->fns[n->fn];
    double x = 0, y = 0;
    if (f->np > 0) x = evalf(g, n->a);
    if (f->np > 1) y = evalf(g, n->b);
    if (!g->spec) {
        g->trace = g->trace * 31u + f->id;
        if (f->k == F_BUMP) g->vars[g->gc].val = norm(T_I64, g->vars[g->gc].val + f->id);
    }
    if (f->k == F_SUB) return rnd_at(f->ty, x - y);
    return x;
}

/* Saturating f64 -> integer (§4.2): NaN 0, beyond the range the nearest
 * extreme, otherwise truncation toward zero. Bounds are powers of two,
 * built by repeated doubling (exact). */
static uint64_t sat_f2i(double x, Ty t) {
    double lim = 1.0;
    unsigned i, bits = TY[t].bits;
    if (t == T_BOOL) die("internal: f2i to bool");
    if (x != x) return 0;
    for (i = 0; i < (TY[t].sgn ? bits - 1 : bits); i++) lim *= 2.0;
    if (TY[t].sgn) {
        if (x >= lim) return ty_max(t);
        if (x <= -lim) return ty_min(t);
        return norm(t, (uint64_t)(int64_t)x);
    }
    if (x <= 0.0) return 0; /* (-1, 0] truncates to 0 too */
    if (x >= lim) return ty_max(t);
    return (uint64_t)x;
}

/* Does m x 10^sc read back as v (strtof for f32)? */
static bool dec_back(uint64_t m, int sc, double v, bool f32) {
    char t[48];
    if (m == 0) return false;
    snprintf(t, sizeof t, "%" PRIu64 "e%d", m, sc);
    return f32 ? (double)strtof(t, NULL) == v : strtod(t, NULL) == v;
}

/* The shortest round-trip text of §4.11 (generator side): the fewest
 * significant digits that read back (strtod for f64, strtof for f32), the
 * closest such decimal to v. For n = 1, 2, ...: C's correctly rounded
 * n-digit text r (the closest n-digit decimal), else its neighbours one
 * unit in the last digit away; when r is 10^E with v below it, the
 * neighbour below is 99..9 (n nines) x 10^(E-n), a tenth of a unit away. */
static void fmt_float(Buf *b, double v, bool f32) {
    char tmp[64], digits[32];
    int n, e = 0, nd = 0, sc = 0;
    uint64_t m = 0, p10 = 1;
    const char *p;
    if (v != v) {
        bputs(b, "nan");
        return;
    }
    if (v > 1.7976931348623157e308 || v < -1.7976931348623157e308) {
        bputs(b, v > 0 ? "inf" : "-inf");
        return;
    }
    if (signbit(v)) {
        bputc(b, '-');
        v = -v;
    }
    if (v == 0.0) {
        bputc(b, '0');
        return;
    }
    for (n = 1; n <= (f32 ? 9 : 17); n++, p10 *= 10) {
        uint64_t r = 0;
        snprintf(tmp, sizeof tmp, "%.*e", n - 1, v);
        for (p = tmp; *p != 'e'; p++)
            if (*p != '.') r = r * 10 + (uint64_t)(*p - '0');
        sc = atoi(p + 1) - (n - 1);
        if (dec_back(r, sc, v, f32)) m = r;
        else if (r == p10 && dec_back(p10 * 10 - 1, sc - 1, v, f32)) m = p10 * 10 - 1, sc--;
        else if (dec_back(r - 1, sc, v, f32)) m = r - 1;
        else if (dec_back(r + 1, sc, v, f32)) m = r + 1;
        if (m) break;
    }
    if (!m) die("internal: no round-trip text for %a", v);
    while (m % 10 == 0) {
        m /= 10;
        sc++;
    }
    nd = snprintf(digits, sizeof digits, "%" PRIu64, m);
    e = sc + nd - 1;
    if (e >= -6 && e < 21) {
        if (e >= nd - 1) {
            bputs(b, digits);
            for (n = 0; n < e - nd + 1; n++) bputc(b, '0');
        } else if (e >= 0) {
            bput(b, digits, (size_t)e + 1);
            bputc(b, '.');
            bputs(b, digits + e + 1);
        } else {
            bputs(b, "0.");
            for (n = 0; n < -e - 1; n++) bputc(b, '0');
            bputs(b, digits);
        }
    } else {
        bputc(b, digits[0]);
        if (nd > 1) {
            bputc(b, '.');
            bputs(b, digits + 1);
        }
        bprintf(b, "e%c%02d", e < 0 ? '-' : '+', e < 0 ? -e : e);
    }
}

static uint64_t eval(Gen *g, const Node *n) {
    switch (n->k) {
    case N_F2I: return sat_f2i(evalf(g, n->a), n->ty);
    case N_FCMP: {
        double x = evalf(g, n->a), y = evalf(g, n->b);
        switch (n->op) {
        case OP_LT: return x < y;
        case OP_LE: return x <= y;
        case OP_GT: return x > y;
        case OP_GE: return x >= y;
        case OP_EQ: return x == y;
        default: return x != y;
        }
    }
    case N_FVAR:
    case N_FLIT:
    case N_FILIT:
    case N_FBIN:
    case N_FNEG:
    case N_FCAST:
    case N_FCVT:
    case N_FICAST:
    case N_ITERN:
    case N_FCALL: die("internal: eval of a float node"); return 0;
    case N_VAR:
        if (g->spec && g->vars[n->var].global) die("internal: gc read speculatively");
        return g->vars[n->var].val;
    case N_CALL: return eval_call(g, n);
    case N_TEMP: die("internal: N_TEMP evaluated"); return 0;
    case N_ACC: return g->acc;
    case N_LIT: return lit_bits(n);
    case N_CHAR: return n->mag;
    case N_ATLIT: return norm(n->ty, n->mag);
    case N_MINMAX: return n->op ? ty_max(n->ty) : ty_min(n->ty);
    case N_CAST: return eval_as(g, n->a, n->ty);
    case N_UN:
        if (n->op == U_NOT) return eval(g, n->a) == 0;
        if (n->op == U_NEG) return norm(n->ty, 0 - eval_as(g, n->a, n->ty));
        return norm(n->ty, ~eval_as(g, n->a, n->ty));
    case N_BIN: return eval_bin(g, n);
    case N_TERN: return eval(g, n->c) != 0 ? eval_as(g, n->a, n->ty) : eval_as(g, n->b, n->ty);
    }
    return 0;
}

static void exec_block(Gen *g, const Block *b);

static void exec(Gen *g, const Stmt *s) {
    size_t i;
    switch (s->k) {
    case S_PRINT: {
        Buf *o = s->stream == 2 ? &g->err : &g->out;
        for (i = 0; i < s->nargs; i++) {
            if (s->args[i].label) bputs(o, s->args[i].label);
            else if (is_fty(s->args[i].e->ty)) fmt_float(o, evalf(g, s->args[i].e), s->args[i].e->ty == T_F32);
            else fmt_val(o, s->args[i].e->ty, eval(g, s->args[i].e));
        }
        if (s->stream != 1) bputc(o, '\n');
        break;
    }
    case S_ASSIGN:
    case S_COMPOUND:
    case S_INC:
    case S_DEC: {
        uint64_t v = eval_as(g, s->e, g->vars[s->var].ty);
        if (!g->panicked) g->vars[s->var].val = v;
        break;
    }
    case S_CHAIN: {
        Ty t = g->vars[s->var].ty;
        g->acc = eval_as(g, s->e, t);
        for (i = 0; i < s->nsteps; i++) g->acc = eval_as(g, s->steps[i], t);
        g->vars[s->var].val = g->acc;
        break;
    }
    case S_IF:
        for (i = 0; i < s->narms; i++) {
            if (eval(g, s->conds[i]) != 0) {
                exec_block(g, &s->bodies[i]);
                return;
            }
        }
        if (s->has_else) exec_block(g, &s->els);
        break;
    case S_WHILE: {
        unsigned guard = 0;
        exec(g, s->reset);
        while (eval(g, s->e) != 0) {
            exec_block(g, &s->body);
            if (++guard > 1000) die("runaway loop (generator bug)");
        }
        break;
    }
    case S_COMMENT:
        break;
    case S_CALL: {
        uint64_t v = eval(g, s->e);
        if (s->mars && !g->panicked) g->vars[s->var].val = conv(v, s->e->ty, g->vars[s->var].ty);
        break;
    }
    case S_TRACE:
        bprintf(&g->out, "trace %" PRIu64 " gc %" PRId64 "\n", g->trace, s64(g->vars[g->gc].val));
        break;
    case S_FASSIGN:
        g->fvars[s->var].val = evalf(g, s->e);
        break;
    }
}

static void exec_block(Gen *g, const Block *b) {
    size_t i;
    for (i = 0; i < b->n && !g->panicked; i++) exec(g, b->v[i]);
}

/* ------------------------------------------------------------------------ */
/* Expression generation                                                    */
/* ------------------------------------------------------------------------ */

static Ty rand_int_ty(Gen *g) { return (Ty)(T_I8 + below(&g->rng, T_COUNT - 1)); }
static Ty rand_any_ty(Gen *g) { return pct(&g->rng, 15) ? T_BOOL : rand_int_ty(g); }

/* A random type that widens implicitly to t, or t itself if there is none. */
static Ty rand_widening(Gen *g, Ty t) {
    Ty cand[T_COUNT];
    unsigned n = 0, s;
    for (s = T_I8; s < T_COUNT; s++)
        if (widens((Ty)s, t)) cand[n++] = (Ty)s;
    return n ? cand[below(&g->rng, n)] : t;
}

static int rand_var_of(Gen *g, Ty t) {
    int cand[MAX_VARS], n = 0, i;
    for (i = 0; i < g->nvars; i++)
        if (g->vars[i].ty == t && !(g->vars[i].global && g->no_impure)) cand[n++] = i;
    return n ? cand[below(&g->rng, (uint32_t)n)] : -1;
}

static const uint64_t MAGS[] = {
    0, 1, 2, 3, 5, 7, 8, 9, 10, 15, 16, 31, 32, 33, 63, 64, 65, 100, 127, 128, 129, 200, 255, 256, 1000,
    4095, 4096, 30000, 32767, 32768, 32769, 46341, 65535, 65536, 100000, 1000000, 2147483647ull,
    2147483648ull, 2147483649ull, 4294967295ull, 4294967296ull, 1000000000000ull, 9223372036854775807ull,
    9223372036854775808ull, 18446744073709551615ull,
};

/* A literal value fitting t (t an integer type). */
static void rand_lit_val(Gen *g, Ty t, bool *neg, uint64_t *mag) {
    unsigned r = below(&g->rng, 100);
    for (;;) {
        if (r < 45) {
            *mag = MAGS[below(&g->rng, (uint32_t)COUNT_OF(MAGS))];
            if (pct(&g->rng, 30) && *mag) *mag -= below(&g->rng, 2);
        } else if (r < 75) {
            *mag = below(&g->rng, 20);
        } else {
            uint64_t v = norm(t, rng_next(&g->rng));
            if (TY[t].sgn && s64(v) < 0) {
                *neg = true;
                *mag = 0 - v;
            } else {
                *neg = false;
                *mag = v;
            }
            return;
        }
        *neg = TY[t].sgn && pct(&g->rng, 35);
        if (lit_fits(t, *neg, *mag)) return;
        r = 50; /* retry with small values */
    }
}

static Node *mk_lit(Gen *g, Ty t, bool neg, uint64_t mag) {
    Node *n = nn(g, N_LIT, t);
    n->untyped = true;
    n->neg = neg && mag != 0;
    n->mag = mag;
    return n;
}

static Node *gen_lit(Gen *g, Ty t) {
    bool neg = false;
    uint64_t mag = 0;
    if (t == T_BOOL || pct(&g->rng, 4)) {
        Node *n = nn(g, N_ATLIT, t);
        n->untyped = true;
        n->mag = below(&g->rng, 2);
        return n;
    }
    rand_lit_val(g, t, &neg, &mag);
    return mk_lit(g, t, neg, mag);
}

static Node *mk_var(Gen *g, int v) {
    Node *n = nn(g, N_VAR, g->vars[v].ty);
    n->var = v;
    return n;
}

static Node *mk_bin(Gen *g, int op, Ty ty, Ty opty, Node *a, Node *b) {
    Node *n = nn(g, N_BIN, ty);
    n->op = op;
    n->opty = opty;
    n->a = a;
    n->b = b;
    return n;
}

static Node *mk_minmax(Gen *g, Ty t, int which) {
    Node *n = nn(g, N_MINMAX, t);
    n->op = which;
    return n;
}

static Node *gen(Gen *g, Ty t, int depth, int maxd, bool ut);

/* A cast operand literal: materialised as i64 (u64 when it does not fit). */
static Node *gen_cast_lit(Gen *g) {
    Ty src = (Ty)(T_I8 + below(&g->rng, T_COUNT - 1));
    bool neg = false;
    uint64_t mag = 0;
    rand_lit_val(g, src, &neg, &mag);
    return mk_lit(g, lit_fits(T_I64, neg, mag) ? T_I64 : T_U64, neg, mag);
}

static Node *mk_cast(Gen *g, Ty t, Node *x) {
    Node *n = nn(g, N_CAST, t);
    n->a = x;
    return n;
}

/* ---- M3 floats: generation ------------------------------------------------ */

static const char *const FLITS[] = {"0.1", "0.5", "2.5", "3.75", "1e3", "1e-3", "123.456", "0.0",
                                    "1_000.5", "6.25e2", "7.0", "0.3", "1.5e-7", "4.35", "1e10"};

static double flit_value(const char *text) {
    char tmp[64];
    size_t k = 0;
    for (; *text && k + 1 < sizeof tmp; text++)
        if (*text != '_') tmp[k++] = *text;
    tmp[k] = '\0';
    return strtod(tmp, NULL);
}

/* The literal's value at f32: one rounding from the decimal text. */
static double flit_value32(const char *text) {
    char tmp[64];
    size_t k = 0;
    for (; *text && k + 1 < sizeof tmp; text++)
        if (*text != '_') tmp[k++] = *text;
    tmp[k] = '\0';
    return (double)strtof(tmp, NULL);
}

/* Give an untyped tree the float type T of its target: an untyped integer
 * tree becomes an itree (integer arithmetic, converted to T once); every
 * node of an untyped float tree is computed at T, its maximal integer
 * subtrees materialised the same way. Typed subtrees are left alone. */
static void materialise(Node *n, Ty T) {
    if (!n || !n->uf) return;
    if (n->uf == 2) {
        n->uf = 0;
        n->ty = T;
        n->itree = true; /* its nodes keep uf == 2 */
        return;
    }
    n->uf = 0;
    n->ty = T;
    materialise(n->a, T);
    materialise(n->b, T);
}

/* A random float variable of type t (the zero variables included). */
static Node *fvar_of(Gen *g, Ty t) {
    int cand[MAX_FV], n = 0, i;
    Node *v;
    for (i = 0; i < g->nfv; i++)
        if (g->fvars[i].ty == t) cand[n++] = i;
    if (!n) die("internal: no float variable of type %s", ty_name(t));
    v = nn(g, N_FVAR, t);
    v->var = cand[below(&g->rng, (uint32_t)n)];
    return v;
}

static Node *genf(Gen *g, Ty ft, int depth, int maxd);
static Node *gen_fcall(Gen *g, Ty t, int depth, int maxd);
static Node *gen_truthy(Gen *g, int depth, int maxd);

/* An untyped integer literal for a float expression (negative 30%). */
static Node *gen_filit(Gen *g, uint64_t maxmag) {
    Node *n = nn(g, N_FILIT, T_F64);
    n->uf = 2;
    n->mag = below(&g->rng, (uint32_t)maxmag + 1);
    n->neg = n->mag != 0 && pct(&g->rng, 30);
    return n;
}

/* Make the untyped integer operation n (operands already generated and
 * bounded) valid: a shift gets a small count; an operation whose divisor
 * is zero or whose value leaves ITREE_LIMIT becomes `a % b` (|a % b| <=
 * |a|) or, when b is 0, `a - b`. */
static void fix_iop(Gen *g, Node *n) {
    IV v, bv;
    if (evali(g, n, &v)) return;
    if (!evali(g, n->b, &bv)) die("internal: unbounded integer operand");
    n->op = !iv_zero(bv) ? OP_MOD : OP_SUB;
    if (!evali(g, n, &v)) die("internal: integer tree fix failed");
}

/* An untyped integer leaf of a BIG tree: up to 2^64 - 1. */
static Node *gen_big_filit(Gen *g) {
    Node *n = gen_filit(g, 1000);
    if (pct(&g->rng, 50)) {
        n->mag = rng_next(&g->rng) >> below(&g->rng, 64);
        n->neg = n->mag != 0 && pct(&g->rng, 30);
    }
    n->big = true;
    return n;
}

/* An untyped integer tree (the kind rule: integer arithmetic, exact, then
 * converted where it meets a float) with every integer operator: / and %
 * with non-exact quotients and negative operands, << and >>, & | ^, unary
 * minus and ~. big: values up to 2^125 (literals up to 2^64 - 1, shift
 * counts up to 100), else within 2^40. */
static Node *gen_itree(Gen *g, int depth, bool big) {
    static const int ops[] = {OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_SHL, OP_SHR, OP_DIV, OP_MOD,
                              OP_BAND, OP_BOR, OP_BXOR};
    Node *n;
    if (depth >= (big ? 3 : 2) || pct(&g->rng, 30))
        return big ? gen_big_filit(g) : gen_filit(g, pct(&g->rng, 20) ? 100000 : 1000);
    if (pct(&g->rng, 12)) {
        n = nn(g, N_FNEG, T_F64);
        n->uf = 2;
        n->big = big;
        n->op = pct(&g->rng, 30) ? U_BITNOT : U_NEG;
        n->a = gen_itree(g, depth + 1, big);
        return n;
    }
    n = nn(g, N_FBIN, T_F64);
    n->uf = 2;
    n->big = big;
    n->op = ops[below(&g->rng, (uint32_t)COUNT_OF(ops))];
    n->a = gen_itree(g, depth + 1, big);
    if (n->op == OP_SHL || n->op == OP_SHR) {
        n->b = gen_filit(g, big ? 100 : 20);
        n->b->neg = false;
        n->b->big = big;
    } else {
        n->b = gen_itree(g, depth + 1, big);
    }
    fix_iop(g, n);
    return n;
}

/* A ternary of untyped integer trees (N_ITERN) whose condition is usually
 * known only at run time: each branch is exact and converted on its own.
 * The condition calls no helper and reads no global (it is evaluated
 * inline by the oracle). */
static Node *gen_itern(Gen *g, int depth, bool big) {
    Node *n = nn(g, N_ITERN, T_F64);
    bool calls = g->calls;
    n->uf = 2;
    n->big = big;
    g->calls = false;
    g->no_impure++;
    n->c = gen_truthy(g, 1, 2);
    g->no_impure--;
    g->calls = calls;
    n->a = depth < 1 && pct(&g->rng, 20) ? gen_itern(g, depth + 1, big) : gen_itree(g, 0, big);
    n->b = depth < 1 && pct(&g->rng, 20) ? gen_itern(g, depth + 1, big) : gen_itree(g, 0, big);
    return n;
}

/* Does the untyped integer tree n contain an N_ITERN? (It may only be the
 * top of a tree: under an integer operator a run-time ternary is computed
 * at i64 at run time, and the generator could not choose valid divisors
 * for both of its branches.) */
static bool has_itern(const Node *n) {
    if (!n || n->uf != 2) return false;
    return n->k == N_ITERN || has_itern(n->a) || has_itern(n->b);
}

/* I'M A COP YOU IDIOT(f32 | f64, untyped integer tree or N_ITERN): the
 * tree is materialised at the cast's type. */
static Node *gen_ficast(Gen *g, Ty t, bool big) {
    Node *n = nn(g, N_FICAST, t);
    n->a = pct(&g->rng, 35) ? gen_itern(g, 0, big) : gen_itree(g, 0, big);
    materialise(n->a, t);
    return n;
}

/* A float operand for a context of float type ft (f64 contexts sometimes
 * get a typed f32 operand, which widens). */
static Ty rand_fty_in(Gen *g, Ty ft) { return ft == T_F64 && pct(&g->rng, 20) ? T_F32 : ft; }

static Node *genf_leaf(Gen *g, Ty ft, int depth, int maxd) {
    unsigned r = below(&g->rng, 100);
    Node *n;
    if (r < 36) return fvar_of(g, rand_fty_in(g, ft));
    if (r < 56) {
        n = nn(g, N_FLIT, T_F64);
        n->uf = 1;
        n->ftext = FLITS[below(&g->rng, (uint32_t)COUNT_OF(FLITS))];
        n->neg = pct(&g->rng, 30);
        n->fval = n->neg ? -flit_value(n->ftext) : flit_value(n->ftext);
        n->fval32 = n->neg ? -flit_value32(n->ftext) : flit_value32(n->ftext);
        return n;
    }
    if (r < 72) {
        if (pct(&g->rng, 8)) return gen_itern(g, 0, false);
        return pct(&g->rng, 45) ? gen_itree(g, 0, false) : gen_filit(g, 1000);
    }
    if (r < 78 && g->calls && depth <= maxd) {
        n = gen_fcall(g, rand_fty_in(g, ft), depth, maxd);
        if (n) return n;
    }
    if (r < 86) {
        /* a cast between the float types; its operand is typed (the other
         * float type), a variable when the generated one is not */
        Ty st = ft == T_F32 ? T_F64 : T_F32;
        Node *x = genf(g, st, depth + 1, maxd);
        if (x->uf || x->ty != st) x = fvar_of(g, st);
        n = nn(g, N_FCVT, st == T_F64 ? T_F32 : T_F64);
        n->a = x;
        return n;
    }
    /* an untyped integer tree cast to a float type (the kind rule) */
    if (pct(&g->rng, 30)) return gen_ficast(g, rand_fty_in(g, ft), false);
    /* an integer expression cast to a float type (round to nearest) */
    n = nn(g, N_FCAST, rand_fty_in(g, ft));
    n->a = gen(g, rand_int_ty(g), depth + 1, maxd + 1, false);
    return n;
}

/* Is the untyped tree n bounded (finite, |v| < 1e15) at both float types it
 * may still be materialised at? Constant trees are folded by sema, and a
 * constant operation on finite operands that overflows is E0310. */
static bool untyped_bounded(Gen *g, const Node *n) {
    double v32 = evalf_at(g, n, T_F32), v64 = evalf_at(g, n, T_F64);
    return v32 > -1e15 && v32 < 1e15 && v64 > -1e15 && v64 < 1e15;
}

/* A float expression for a context of float type ft: either typed (n->ty is
 * f32, or f64 only when ft is f64) or an untyped constant tree (n->uf != 0)
 * that the caller materialises at its target type. */
static Node *genf(Gen *g, Ty ft, int depth, int maxd) {
    unsigned r = below(&g->rng, 100);
    Node *n;
    if (depth >= maxd || r < 30) return genf_leaf(g, ft, depth, maxd);
    if (r < 85) {
        static const int ops[] = {OP_ADD, OP_SUB, OP_MUL, OP_DIV};
        n = nn(g, N_FBIN, ft);
        n->op = ops[below(&g->rng, 4)];
        n->a = genf(g, ft, depth + 1, maxd);
        if (n->op == OP_DIV && pct(&g->rng, 12)) {
            /* a zero variable: +-inf or NaN, never a panic */
            n->b = nn(g, N_FVAR, rand_fty_in(g, ft));
            n->b->var = n->b->ty == T_F32 ? g->hz : g->fz;
        } else {
            n->b = genf(g, ft, depth + 1, maxd);
        }
        /* the operator's type (§4.2): two typed operands -> the wider one;
         * an untyped operand takes the typed one's type; two untyped
         * operands stay an untyped constant */
        if (!n->a->uf && !n->b->uf) {
            n->ty = n->a->ty == T_F64 || n->b->ty == T_F64 ? T_F64 : T_F32;
        } else if (!n->a->uf) {
            materialise(n->b, n->a->ty);
            n->ty = n->a->ty;
        } else if (!n->b->uf) {
            materialise(n->a, n->b->ty);
            n->ty = n->b->ty;
        } else if (n->a->uf == 2 && n->b->uf == 2) {
            /* integer arithmetic (the kind rule), sometimes % << >> & | ^ */
            n->uf = 2;
            if (has_itern(n->a)) n->a = gen_itree(g, 1, false);
            if (has_itern(n->b)) n->b = gen_itree(g, 1, false);
            if (pct(&g->rng, 40)) {
                static const int iops[] = {OP_MOD, OP_SHL, OP_SHR, OP_DIV, OP_BAND, OP_BOR, OP_BXOR};
                n->op = iops[below(&g->rng, (uint32_t)COUNT_OF(iops))];
                if (n->op == OP_SHL || n->op == OP_SHR) {
                    n->b = gen_filit(g, 20);
                    n->b->neg = false;
                }
            }
            fix_iop(g, n);
        } else {
            n->uf = 1;
            /* a float constant: keep it finite and bounded at both types,
             * never a constant division by zero */
            if (n->op == OP_DIV && (evalf_at(g, n->b, T_F32) == 0.0 || evalf_at(g, n->b, T_F64) == 0.0))
                n->op = OP_SUB;
            if (!untyped_bounded(g, n)) n->op = OP_ADD;
        }
        return n;
    }
    {
        Node *x = genf(g, ft, depth + 1, maxd);
        n = nn(g, N_FNEG, x->ty);
        n->uf = x->uf;
        n->a = x;
        return n;
    }
}

/* A float expression that is not an untyped INTEGER constant (which would
 * print, cast and compare as an integer), for a context of type ft; an
 * untyped float constant is returned unmaterialised. Order-dependent values
 * (peek_T, gcnow, gc) are kept out (no_impure); calls are allowed. */
static Node *gen_float_top(Gen *g, Ty ft) {
    Node *n;
    g->no_impure++;
    do n = genf(g, ft, 0, 1 + (int)below(&g->rng, 3));
    while (n->uf == 2);
    g->no_impure--;
    return n;
}

/* The same, materialised: an untyped constant gets mt (the target's type;
 * f64 where no target exists: a print argument, the operand of a cast to
 * an integer type). */
static Node *gen_float_val(Gen *g, Ty ft, Ty mt) {
    Node *n = gen_float_top(g, ft);
    materialise(n, mt);
    return n;
}

static Node *gen_f2i(Gen *g, Ty t) {
    Node *n = nn(g, N_F2I, t);
    n->a = gen_float_val(g, pct(&g->rng, 25) ? T_F32 : T_F64, T_F64);
    return n;
}

/* M3: a call of a float helper returning t. Arguments: typed (t, or f32
 * widening to an f64 parameter) or untyped constants materialised at the
 * parameter type. */
static Node *gen_fcall(Gen *g, Ty t, int depth, int maxd) {
    int cand[MAX_FNS], n = 0, i, np;
    Node *c;
    const Fn *f;
    for (i = 0; i < g->nfns; i++)
        if (g->fns[i].ty == t) cand[n++] = i;
    if (!n) return NULL;
    i = cand[below(&g->rng, (uint32_t)n)];
    f = &g->fns[i];
    c = nn(g, N_FCALL, t);
    c->fn = i;
    for (np = 0; np < f->np; np++) {
        Node *arg = pct(&g->rng, 5) ? gen_itern(g, 0, false) : genf(g, t, depth + 1, maxd);
        materialise(arg, t);
        if (np == 0) c->a = arg;
        else c->b = arg;
    }
    return c;
}

static Node *gen_fcmp(Gen *g) {
    Node *n = nn(g, N_FCMP, T_BOOL);
    Ty ft = pct(&g->rng, 25) ? T_F32 : T_F64;
    n->op = OP_LT + (int)below(&g->rng, 6);
    n->a = gen_float_top(g, ft);
    g->no_impure++;
    n->b = genf(g, ft, 1, 2);
    g->no_impure--;
    /* operand types as for a binary operator; two constants compare at f64 */
    if (!n->a->uf) materialise(n->b, n->a->ty);
    else if (!n->b->uf) materialise(n->a, n->b->ty);
    materialise(n->a, T_F64);
    materialise(n->b, T_F64);
    return n;
}

static Node *gen_typed_leaf(Gen *g, Ty t) {
    unsigned r;
    int v;
    if (g->floats && t != T_BOOL && pct(&g->rng, 3)) return gen_f2i(g, t);
    r = below(&g->rng, 100);
    if (t == T_BOOL) {
        if (r < 55 && (v = rand_var_of(g, T_BOOL)) >= 0) return mk_var(g, v);
        if (r < 75) {
            Ty s = rand_int_ty(g);
            if ((v = rand_var_of(g, s)) >= 0) return mk_cast(g, T_BOOL, mk_var(g, v));
            return mk_cast(g, T_BOOL, gen_cast_lit(g));
        }
        {
            Ty s = rand_int_ty(g);
            int op = OP_LT + (int)below(&g->rng, 6);
            if ((v = rand_var_of(g, s)) < 0) return mk_cast(g, T_BOOL, gen_cast_lit(g));
            return mk_bin(g, op, T_BOOL, s, mk_var(g, v), gen_lit(g, s));
        }
    }
    if (r < 60 && (v = rand_var_of(g, t)) >= 0) return mk_var(g, v);
    if (r < 72) return mk_minmax(g, t, (int)below(&g->rng, 2));
    if (r < 80 && t == T_U8) {
        Node *n = nn(g, N_CHAR, T_U8);
        n->mag = below(&g->rng, 256);
        return n;
    }
    if (r < 90) {
        Ty s = rand_any_ty(g);
        if ((v = rand_var_of(g, s)) >= 0) return mk_cast(g, t, mk_var(g, v));
    }
    if (r < 96) return mk_cast(g, t, gen_cast_lit(g));
    if ((v = rand_var_of(g, t)) >= 0) return mk_var(g, v);
    return mk_minmax(g, t, 1);
}

/* An untyped node at context type t (t integer, or bool: an @-literal). */
static Node *gen_untyped(Gen *g, Ty t, int depth) {
    unsigned r;
    Node *n;
    if (t == T_BOOL || depth >= 2 || !g->o->untyped_sub || pct(&g->rng, 55)) return gen_lit(g, t);
    r = below(&g->rng, 100);
    if (r < 55) {
        static const int ops[] = {OP_ADD, OP_SUB, OP_MUL, OP_BAND, OP_BOR, OP_BXOR, OP_DIV, OP_MOD};
        int op = ops[below(&g->rng, (uint32_t)COUNT_OF(ops))];
        Node *a = gen_untyped(g, t, depth + 1), *b;
        if (op == OP_DIV || op == OP_MOD) {
            bool neg = false;
            uint64_t mag = 0;
            do rand_lit_val(g, t, &neg, &mag);
            while (mag == 0);
            b = mk_lit(g, t, neg, mag);
        } else {
            b = gen_untyped(g, t, depth + 1);
        }
        n = mk_bin(g, op, t, t, a, b);
    } else if (r < 75) {
        Node *a = gen_untyped(g, t, depth + 1), *cnt;
        if (pct(&g->rng, 60)) {
            cnt = mk_lit(g, T_I32, false, below(&g->rng, TY[t].bits));
        } else {
            Ty s = rand_int_ty(g);
            int v = rand_var_of(g, s);
            cnt = v >= 0 ? mk_var(g, v) : mk_lit(g, T_I32, false, below(&g->rng, 70));
        }
        n = mk_bin(g, pct(&g->rng, 50) ? OP_SHL : OP_SHR, t, t, a, cnt);
    } else {
        /* unary minus also in an unsigned context: `GET DOWN (5)` at u8 is
         * 251 (wraps, W0311); the renderer parenthesises a literal operand
         * there so it is not folded into a negative literal (E0310) */
        int op = pct(&g->rng, TY[t].sgn ? 50 : 30) ? U_NEG : U_BITNOT;
        n = nn(g, N_UN, t);
        n->op = op;
        n->a = gen_untyped(g, t, depth + 1);
    }
    n->untyped = true;
    return n;
}

/* Is n an untyped BOOL constant (an @-literal, or & | ^ / a ternary over
 * them: conv.h, two untyped bools stay an untyped bool)? */
static bool is_ubool(const Node *n) {
    if (!n->untyped) return false;
    if (n->k == N_ATLIT) return true;
    if (n->k == N_BIN) return op_is_bitwise(n->op) && is_ubool(n->a) && is_ubool(n->b);
    if (n->k == N_TERN) return is_ubool(n->a) && is_ubool(n->b);
    return false;
}

/* Two operands converted to the common type `ot` (at least one typed, so
 * the untyped one takes ot; mixed widths only when both are typed). A bool
 * operand next to an integer widens to it (§4.2, 'B'): next to a typed ot,
 * or, for ot int, next to an untyped INTEGER constant (bool + untyped is
 * int). Never a bool next to an untyped bool constant: `b ^ @I LIED` is a
 * bool (conv.h), not the int this operation needs. */
static void gen_pair(Gen *g, Ty ot, int depth, int maxd, Node **pa, Node **pb) {
    unsigned m = below(&g->rng, 10);
    if (m < 5) {
        *pa = gen(g, ot, depth + 1, maxd, false);
        *pb = gen(g, ot, depth + 1, maxd, true);
        if (ot == T_I32 && pct(&g->rng, 8)) {
            *pa = gen(g, T_BOOL, depth + 1, maxd, false);
            if (is_ubool(*pb)) *pb = mk_lit(g, ot, false, below(&g->rng, 2));
        }
    } else if (m < 7) {
        *pa = gen(g, ot, depth + 1, maxd, true);
        *pb = gen(g, ot, depth + 1, maxd, false);
    } else {
        Ty s = pct(&g->rng, 20) ? T_BOOL : rand_widening(g, ot);
        if (pct(&g->rng, 50)) {
            *pa = gen(g, s, depth + 1, maxd, false);
            *pb = gen(g, ot, depth + 1, maxd, false);
        } else {
            *pa = gen(g, ot, depth + 1, maxd, false);
            *pb = gen(g, s, depth + 1, maxd, false);
        }
    }
}

/* Do the literal leaves of the untyped tree n fit t (shift counts are
 * typed on their own and do not count)? */
static bool untyped_fits(const Node *n, Ty t) {
    switch (n->k) {
    case N_LIT: return lit_fits(t, n->neg, n->mag);
    case N_UN: return untyped_fits(n->a, t);
    case N_BIN: return untyped_fits(n->a, t) && (op_is_shift(n->op) || untyped_fits(n->b, t));
    default: return true;
    }
}

/* Does the untyped tree n negate a positive literal of magnitude 2^31 or
 * 2^63? Rendered as `-2147483648` / `GET DOWN 2147483648` the minus folds
 * into the literal (M2), which then fits int (i64) although the unfolded
 * magnitude does not, so the no-target default depends on the spelling. */
static bool untyped_fold_ambiguous(const Node *n) {
    switch (n->k) {
    case N_UN:
        if (n->op == U_NEG && n->a->k == N_LIT && !n->a->neg &&
            (n->a->mag == UINT64_C(1) << 31 || n->a->mag == UINT64_C(1) << 63))
            return true;
        return untyped_fold_ambiguous(n->a);
    case N_BIN: return untyped_fold_ambiguous(n->a) || untyped_fold_ambiguous(n->b);
    default: return false;
    }
}

/* The type a pending constant tree (or the pair a, b of a comparison of two)
 * takes where no target exists - print arguments, comparisons of constants,
 * conditions: the first of int, i64, u64 that holds every literal (T_COUNT,
 * never kept, when that depends on how a minus is spelled). */
static Ty wide_default(const Node *a, const Node *b) {
    static const Ty order[] = {T_I32, T_I64, T_U64};
    unsigned i;
    if (untyped_fold_ambiguous(a) || (b && untyped_fold_ambiguous(b))) return T_COUNT;
    for (i = 0; i < COUNT_OF(order); i++)
        if (untyped_fits(a, order[i]) && (!b || untyped_fits(b, order[i]))) return order[i];
    return T_COUNT;
}

/* An untyped tree whose literals need i64 or u64 (or, with b_out, two
 * compared trees that together do): generated at that type and kept only
 * when the compiler's no-target default picks the same type. NULL when the
 * draws never agreed. */
static Node *gen_wide_untyped(Gen *g, Node **b_out) {
    unsigned tries;
    for (tries = 0; tries < 8; tries++) {
        Ty t = pct(&g->rng, 60) ? T_I64 : T_U64;
        Node *a = gen_untyped(g, t, 0), *b = b_out ? gen_untyped(g, t, 0) : NULL;
        if (wide_default(a, b) != t) continue;
        if (b_out) *b_out = b;
        return a;
    }
    return NULL;
}

/* An integer expression of type t whose evaluation divides by zero, for an
 * operand that is never evaluated (the untaken side of && / || / a
 * ternary): `e / (z - z)` or `e % 0`. */
static Node *gen_zero_division(Gen *g, Ty t, int depth, int maxd) {
    int z = rand_var_of(g, t);
    Node *zero = z >= 0 && pct(&g->rng, 70) ? mk_bin(g, OP_SUB, t, t, mk_var(g, z), mk_var(g, z))
                                            : mk_lit(g, t, false, 0);
    return mk_bin(g, pct(&g->rng, 50) ? OP_DIV : OP_MOD, t, t, gen(g, t, depth + 1, maxd, false), zero);
}

/* A nonzero divisor of type t. need_typed: the dividend is untyped. */
static Node *gen_divisor(Gen *g, Ty t, int depth, int maxd, bool need_typed) {
    int tries;
    Node *b = NULL;
    for (tries = 0; tries < 4; tries++) {
        bool ok;
        if (g->env_known) g->no_impure++;
        b = gen(g, t, depth + 1, maxd, !need_typed && pct(&g->rng, 40));
        if (!g->env_known) break;
        g->no_impure--;
        g->spec++;
        ok = eval_as(g, b, t) != 0;
        g->spec--;
        if (ok) return b;
    }
    if (!g->env_known && pct(&g->rng, 40)) {
        if (need_typed || pct(&g->rng, 40)) return mk_minmax(g, t, TY[t].sgn ? (int)below(&g->rng, 2) : 1);
        {
            bool neg = false;
            uint64_t mag = 0;
            do rand_lit_val(g, t, &neg, &mag);
            while (mag == 0);
            return mk_lit(g, t, neg, mag);
        }
    }
    /* (b) | 1 or, for signed t, (b) | @min(t): nonzero whatever b is. */
    {
        Node *one = (TY[t].sgn && pct(&g->rng, 30)) ? mk_minmax(g, t, 0) : mk_lit(g, t, false, 1);
        Node *n = mk_bin(g, OP_BOR, t, t, b, one);
        n->untyped = b->untyped && one->untyped;
        return n;
    }
}

/* A condition / logical operand: any typed scalar, or a lone constant. */
static Node *gen_truthy(Gen *g, int depth, int maxd) {
    if (pct(&g->rng, 12)) {
        Ty t = pct(&g->rng, 40) ? T_BOOL : T_I32;
        if (t == T_I32) {
            bool neg = false;
            uint64_t mag = 0;
            rand_lit_val(g, T_I32, &neg, &mag);
            return mk_lit(g, T_I32, neg, mag);
        }
        return gen_lit(g, T_BOOL);
    }
    return gen(g, rand_any_ty(g), depth + 1, maxd, false);
}

static Node *gen_tern(Gen *g, Ty t, int depth, int maxd) {
    Node *n = nn(g, N_TERN, t);
    unsigned m = below(&g->rng, 10);
    /* M3: the condition of a ternary whose untaken arm divides by zero is
     * evaluated speculatively, so it must not depend on order; the decision
     * is drawn first only when calls are on (M2 programs stay identical) */
    bool zd_arm = g->calls && g->env_known && pct(&g->rng, 12);
    if (zd_arm) g->no_impure++;
    n->c = gen_truthy(g, depth, maxd);
    if (zd_arm) g->no_impure--;
    if (g->calls ? zd_arm : (g->env_known && pct(&g->rng, 12))) {
        /* the branch not taken divides by zero: it must not be evaluated */
        Ty it = is_int(t) ? t : rand_int_ty(g);
        Node *zd = gen_zero_division(g, it, depth, maxd);
        Node *arm = is_int(t) ? zd : mk_cast(g, T_BOOL, zd);
        bool taken_then;
        g->spec++;
        taken_then = eval(g, n->c) != 0;
        g->spec--;
        n->a = taken_then ? gen(g, t, depth + 1, maxd, false) : arm;
        n->b = taken_then ? arm : gen(g, t, depth + 1, maxd, false);
        return n;
    }
    if (m < 5) {
        n->a = gen(g, t, depth + 1, maxd, false);
        n->b = gen(g, t, depth + 1, maxd, false);
    } else if (m < 8) {
        bool first = pct(&g->rng, 50);
        n->a = gen(g, t, depth + 1, maxd, !first);
        n->b = gen(g, t, depth + 1, maxd, first);
    } else {
        Ty s = rand_widening(g, t);
        bool first = pct(&g->rng, 50);
        n->a = gen(g, first ? s : t, depth + 1, maxd, false);
        n->b = gen(g, first ? t : s, depth + 1, maxd, false);
    }
    return n;
}

static Node *gen_int_op(Gen *g, Ty t, int depth, int maxd) {
    static const int weights[] = {/* ADD SUB MUL DIV MOD SHL SHR BAND BXOR BOR NEG BITNOT CAST TERN */
                                  12, 12, 10, 7, 7, 7, 7, 6, 6, 6, 5, 5, 6, 4};
    unsigned total = 0, r, i;
    for (i = 0; i < COUNT_OF(weights); i++) total += (unsigned)weights[i];
    r = below(&g->rng, total);
    for (i = 0; i < COUNT_OF(weights) && r >= (unsigned)weights[i]; i++) r -= (unsigned)weights[i];
    switch (i) {
    case 0: case 1: case 2: case 7: case 8: case 9: {
        static const int ops[] = {OP_ADD, OP_SUB, OP_MUL, 0, 0, 0, 0, OP_BAND, OP_BXOR, OP_BOR};
        Node *a, *b;
        gen_pair(g, t, depth, maxd, &a, &b);
        return mk_bin(g, ops[i], t, t, a, b);
    }
    case 3: case 4: {
        int op = i == 3 ? OP_DIV : OP_MOD;
        Node *a, *b;
        if (TY[t].sgn && pct(&g->rng, 10)) {
            a = mk_minmax(g, t, 0);
            b = mk_lit(g, t, true, 1);
        } else {
            a = gen(g, t, depth + 1, maxd, pct(&g->rng, 30));
            b = gen_divisor(g, t, depth, maxd, a->untyped);
        }
        return mk_bin(g, op, t, t, a, b);
    }
    case 5: case 6: {
        Node *a = gen(g, t, depth + 1, maxd, false), *cnt;
        unsigned bits = TY[t].bits;
        if (pct(&g->rng, 45)) {
            unsigned q = below(&g->rng, 10);
            bool neg = false;
            uint64_t mag;
            if (q < 6) mag = below(&g->rng, bits);
            else if (q < 8) mag = bits + below(&g->rng, 2 * bits);
            else if (q < 9) {
                neg = true;
                mag = 1 + below(&g->rng, 70);
            } else mag = below(&g->rng, 2147483647u);
            cnt = mk_lit(g, T_I32, neg, mag);
        } else {
            cnt = gen(g, rand_int_ty(g), depth + 1, maxd, false);
        }
        return mk_bin(g, i == 5 ? OP_SHL : OP_SHR, t, t, a, cnt);
    }
    case 10: case 11: {
        Node *n = nn(g, N_UN, t);
        n->op = i == 10 ? U_NEG : U_BITNOT;
        n->a = gen(g, t, depth + 1, maxd, false);
        return n;
    }
    case 12: {
        Node *x = pct(&g->rng, 25) ? gen_cast_lit(g) : gen(g, rand_any_ty(g), depth + 1, maxd, false);
        return mk_cast(g, t, x);
    }
    default:
        return gen_tern(g, t, depth, maxd);
    }
}

static Node *gen_bool_op(Gen *g, int depth, int maxd) {
    unsigned r;
    Node *a, *b;
    if (g->floats && pct(&g->rng, 4)) return gen_fcmp(g);
    r = below(&g->rng, 100);
    if (pct(&g->rng, 3)) {
        /* a comparison of two constants whose literals need i64 / u64: both
         * sides take the wide no-target default */
        b = NULL;
        a = gen_wide_untyped(g, &b);
        if (a) return mk_bin(g, OP_LT + (int)below(&g->rng, 6), T_BOOL, a->ty, a, b);
    }
    if (r < 25) {
        Ty ot = rand_int_ty(g);
        gen_pair(g, ot, depth, maxd, &a, &b);
        return mk_bin(g, OP_LT + (int)below(&g->rng, 4), T_BOOL, ot, a, b);
    }
    if (r < 40) {
        int op = pct(&g->rng, 50) ? OP_EQ : OP_NE;
        if (pct(&g->rng, 30)) {
            bool first = pct(&g->rng, 50);
            a = gen(g, T_BOOL, depth + 1, maxd, !first && pct(&g->rng, 40));
            b = gen(g, T_BOOL, depth + 1, maxd, first && pct(&g->rng, 40));
            if (a->untyped && b->untyped) a = gen_typed_leaf(g, T_BOOL);
            return mk_bin(g, op, T_BOOL, T_BOOL, a, b);
        } else {
            Ty ot = rand_int_ty(g);
            gen_pair(g, ot, depth, maxd, &a, &b);
            return mk_bin(g, op, T_BOOL, ot, a, b);
        }
    }
    if (r < 62) {
        int op = pct(&g->rng, 50) ? OP_LAND : OP_LOR;
        bool sc = false;
        /* M3: decide first (calls on), so the left operand the generator
         * evaluates speculatively cannot depend on order */
        bool want = g->calls && g->env_known && pct(&g->rng, 12);
        if (want) g->no_impure++;
        a = gen_truthy(g, depth, maxd);
        if (want) g->no_impure--;
        if (g->calls ? want : (g->env_known && pct(&g->rng, 12))) {
            g->spec++;
            sc = (eval(g, a) != 0) == (op == OP_LOR);
            g->spec--;
        }
        if (sc) {
            /* short-circuited: the right operand divides by zero and must
             * not be evaluated */
            b = gen_zero_division(g, rand_int_ty(g), depth, maxd);
        } else {
            b = gen_truthy(g, depth, maxd);
        }
        return mk_bin(g, op, T_BOOL, T_BOOL, a, b);
    }
    if (r < 72) {
        Node *n = nn(g, N_UN, T_BOOL);
        n->op = U_NOT;
        n->a = gen_truthy(g, depth, maxd);
        return n;
    }
    if (r < 82) {
        static const int ops[] = {OP_BAND, OP_BXOR, OP_BOR};
        bool first = pct(&g->rng, 50);
        a = gen(g, T_BOOL, depth + 1, maxd, !first && pct(&g->rng, 30));
        b = gen(g, T_BOOL, depth + 1, maxd, first && pct(&g->rng, 30));
        if (a->untyped && b->untyped) a = gen_typed_leaf(g, T_BOOL);
        return mk_bin(g, ops[below(&g->rng, 3)], T_BOOL, T_BOOL, a, b);
    }
    if (r < 90) {
        Node *x = pct(&g->rng, 30) ? gen_cast_lit(g) : gen(g, rand_int_ty(g), depth + 1, maxd, false);
        return mk_cast(g, T_BOOL, x);
    }
    return gen_tern(g, T_BOOL, depth, maxd);
}

/* An expression of type t. ut: the context gives an untyped result type t
 * (the other operand is typed t, or the target is t). */
/* M3: a call of a helper returning t (arguments: t, a type that widens to
 * it, a bool next to an integer, or untyped constants). */
static Node *gen_call(Gen *g, Ty t, int depth, int maxd) {
    int cand[MAX_FNS], n = 0, i, np;
    Node *c;
    const Fn *f;
    for (i = 0; i < g->nfns; i++) {
        const Fn *h = &g->fns[i];
        if (h->k == F_TICK || h->ty != t) continue;
        if (g->no_impure && (h->k == F_PEEK || h->k == F_GCNOW)) continue;
        cand[n++] = i;
    }
    if (!n) return NULL;
    i = cand[below(&g->rng, (uint32_t)n)];
    f = &g->fns[i];
    c = nn(g, N_CALL, t);
    c->fn = i;
    for (np = 0; np < f->np; np++) {
        unsigned r = below(&g->rng, 100);
        Node *arg;
        if (r < 15) arg = gen(g, t, depth + 1, maxd, true);
        else if (r < 28 && is_int(t)) arg = gen(g, pct(&g->rng, 20) ? T_BOOL : rand_widening(g, t), depth + 1, maxd, false);
        else arg = gen(g, t, depth + 1, maxd, false);
        if (np == 0) c->a = arg;
        else c->b = arg;
    }
    return c;
}

static Node *gen(Gen *g, Ty t, int depth, int maxd, bool ut) {
    if (g->calls && depth < maxd + 1 && pct(&g->rng, depth == 0 ? 6 : 9)) {
        Node *c = gen_call(g, t, depth, maxd);
        if (c) return c;
    }
    if (ut && pct(&g->rng, 22)) return gen_untyped(g, t, 0);
    if (depth >= maxd || pct(&g->rng, depth == 0 ? 5 : 20 + 12 * (unsigned)depth)) return gen_typed_leaf(g, t);
    return t == T_BOOL ? gen_bool_op(g, depth, maxd) : gen_int_op(g, t, depth, maxd);
}

static Node *gen_expr_top(Gen *g, Ty t, bool ut) { return gen(g, t, 0, 1 + (int)below(&g->rng, 5), ut); }

/* ------------------------------------------------------------------------ */
/* Statement generation                                                     */
/* ------------------------------------------------------------------------ */

static void gen_stmts(Gen *g, Block *b, unsigned budget);

static const char *mk_label(Gen *g) {
    char *s = galloc(g, 24);
    snprintf(s, 24, "e%u ", g->label++);
    return s;
}

/* Run a top-level statement right away, so later generation sees the
 * variables' current values (divisors stay nonzero). */
static void emit_stmt(Gen *g, Block *b, Stmt *s) {
    block_push(g, b, s);
    if (g->loop_depth == 0 && g->if_depth == 0) {
        exec(g, s);
        if (g->zero_div) die("internal: zero divisor at top level (seed %" PRIu64 ")", g->o->seed);
    }
}

static Stmt *gen_print(Gen *g) {
    Stmt *s = ns(g, S_PRINT);
    unsigned nexpr = 1 + (pct(&g->rng, 25) ? below(&g->rng, 3) : 0), i;
    unsigned r = below(&g->rng, 100);
    s->stream = r < 80 ? 0 : r < 92 ? 1 : 2;
    s->args = galloc(g, (2 * nexpr + 1) * sizeof *s->args);
    for (i = 0; i < nexpr; i++) {
        Ty t = rand_any_ty(g);
        Node *e = NULL;
        s->args[s->nargs++].label = mk_label(g);
        /* a constant print argument whose literals need i64 / u64 prints at
         * that type (the wide no-target default) */
        if (pct(&g->rng, 2)) e = gen_wide_untyped(g, NULL);
        else if (g->floats && pct(&g->rng, 10)) e = gen_float_val(g, pct(&g->rng, 25) ? T_F32 : T_F64, T_F64);
        else if (g->floats && pct(&g->rng, 3)) e = gen_ficast(g, pct(&g->rng, 35) ? T_F32 : T_F64, true);
        s->args[s->nargs++].e = e ? e : gen_expr_top(g, t, t == T_I32);
        g->nexpr++;
    }
    if (s->stream == 1) s->args[s->nargs++].label = "| ";
    return s;
}

/* Mutable (non-counter) variable of a random type. */
static int rand_target(Gen *g, bool want_int) {
    int i, tries;
    for (tries = 0; tries < 50; tries++) {
        i = (int)below(&g->rng, (uint32_t)g->nvars);
        if (g->vars[i].counter) continue;
        if (want_int && !is_int(g->vars[i].ty)) continue;
        return i;
    }
    for (i = 0; i < g->nvars; i++)
        if (!g->vars[i].counter && is_int(g->vars[i].ty)) return i;
    return -1;
}

/* A lone literal in a legacy statement slot (chain operand) keeps the 1.x
 * literal rules (decision (d)): `-5` / `GET DOWN 5` fold into one literal. */
static bool is_lone_lit(const Node *e) {
    return e->k == N_LIT || e->k == N_ATLIT || (e->k == N_UN && e->op == U_NEG && e->a->k == N_LIT);
}

/* Acceptable there only when the target is int and the value fits 16 bits. */
static bool lone_lit_ok(const Node *e, Ty t) {
    if (!is_lone_lit(e)) return true;
    return t == T_I32 && e->k != N_UN && (e->k == N_ATLIT || lit_fits(T_I16, e->neg, e->mag));
}

/* A value for a statement slot of type t: never a lone literal unless
 * t is int and the value fits 16 bits (legacy literal rules). */
static Node *gen_slot_value(Gen *g, Ty t, Ty ot, bool allow_bool) {
    Node *e;
    for (;;) {
        unsigned m = below(&g->rng, 10);
        if (allow_bool && is_int(t) && m == 0) e = gen_expr_top(g, T_BOOL, false);
        else if (m < 3) e = gen_expr_top(g, rand_widening(g, ot), false);
        else e = gen_expr_top(g, ot, true);
        if (!lone_lit_ok(e, t)) continue;
        return e;
    }
}

static Stmt *gen_mutation(Gen *g) {
    int v = rand_target(g, false);
    Ty t;
    Stmt *s;
    unsigned r = below(&g->rng, 100);
    if (v < 0) return NULL;
    t = g->vars[v].ty;
    if (r < 30) {
        s = ns(g, S_ASSIGN);
        s->var = v;
        s->e = gen_slot_value(g, t, t, true);
        return s;
    }
    if (r < 45 && is_int(t)) {
        s = ns(g, pct(&g->rng, 50) ? S_INC : S_DEC);
        s->var = v;
        s->e = mk_bin(g, s->k == S_INC ? OP_ADD : OP_SUB, t, t, mk_var(g, v), mk_lit(g, t, false, 1));
        return s;
    }
    s = ns(g, S_COMPOUND);
    s->var = v;
    if (!is_int(t)) {
        static const int ops[] = {OP_BAND, OP_BXOR, OP_BOR};
        Node *rhs = gen(g, T_BOOL, 0, 1 + (int)below(&g->rng, 3), true);
        s->op = ops[below(&g->rng, 3)];
        s->e = mk_bin(g, s->op, T_BOOL, T_BOOL, mk_var(g, v), rhs);
        return s;
    }
    {
        static const int ops[] = {OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_BAND, OP_BXOR, OP_BOR, OP_SHL, OP_SHR};
        int op = ops[below(&g->rng, (uint32_t)COUNT_OF(ops))];
        Node *rhs;
        int maxd = 1 + (int)below(&g->rng, 3);
        s->op = op;
        if (op_is_shift(op)) {
            rhs = pct(&g->rng, 50) ? mk_lit(g, T_I32, false, below(&g->rng, 2 * TY[t].bits))
                                   : gen(g, rand_int_ty(g), 0, maxd, false);
        } else if (op == OP_DIV || op == OP_MOD) {
            rhs = gen_divisor(g, pct(&g->rng, 70) ? t : rand_widening(g, t), 0, maxd, false);
            if (rhs->ty != t && rhs->untyped) rhs = gen_divisor(g, t, 0, maxd, false);
        } else {
            rhs = pct(&g->rng, 30) ? gen(g, rand_widening(g, t), 0, maxd, false) : gen(g, t, 0, maxd, true);
        }
        s->e = mk_bin(g, op, t, t, mk_var(g, v), rhs);
    }
    return s;
}

static Stmt *gen_chain(Gen *g) {
    int v = rand_target(g, !pct(&g->rng, 15));
    Ty t;
    Stmt *s;
    unsigned n, i;
    if (v < 0) return NULL;
    t = g->vars[v].ty;
    s = ns(g, S_CHAIN);
    s->var = v;
    s->e = gen_slot_value(g, t, t, true);
    n = 1 + below(&g->rng, 4);
    s->steps = galloc(g, n * sizeof *s->steps);
    for (i = 0; i < n; i++) {
        Node *acc = nn(g, N_ACC, t), *rhs;
        int op;
        if (!is_int(t)) {
            static const int ops[] = {OP_LAND, OP_LOR, OP_BAND, OP_BXOR, OP_BOR, OP_EQ, OP_NE};
            op = ops[below(&g->rng, (uint32_t)COUNT_OF(ops))];
            if (op_is_logical(op)) rhs = gen_truthy(g, 1, 3);
            else rhs = gen(g, T_BOOL, 1, 3, false);
            s->steps[s->nsteps++] = mk_bin(g, op, T_BOOL, T_BOOL, acc, rhs);
            continue;
        }
        op = (int)below(&g->rng, OP_COUNT);
        if (op_is_logical(op)) {
            rhs = gen_truthy(g, 1, 3);
            if (is_lone_lit(rhs) && !lone_lit_ok(rhs, T_I32)) rhs = gen(g, T_BOOL, 1, 3, false);
            s->steps[s->nsteps++] = mk_bin(g, op, T_BOOL, T_BOOL, acc, rhs);
        } else if (op_is_shift(op)) {
            rhs = pct(&g->rng, 50) ? mk_lit(g, T_I32, false, below(&g->rng, 2 * TY[t].bits))
                                   : gen(g, rand_int_ty(g), 1, 3, false);
            s->steps[s->nsteps++] = mk_bin(g, op, t, t, acc, rhs);
        } else if (op == OP_DIV || op == OP_MOD) {
            rhs = gen_divisor(g, t, 1, 3, false);
            if (!lone_lit_ok(rhs, t)) rhs = mk_minmax(g, t, 1);
            s->steps[s->nsteps++] = mk_bin(g, op, t, t, acc, rhs);
        } else {
            rhs = gen_slot_value(g, t, t, false);
            s->steps[s->nsteps++] = mk_bin(g, op, op_is_cmp(op) ? T_BOOL : t, t, acc, rhs);
        }
    }
    return s;
}

static Stmt *gen_if(Gen *g, unsigned budget) {
    Stmt *s = ns(g, S_IF);
    unsigned narms = 1 + (pct(&g->rng, 50) ? below(&g->rng, 3) : 0), i;
    bool saved = g->env_known;
    s->conds = galloc(g, narms * sizeof *s->conds);
    s->bodies = galloc(g, narms * sizeof *s->bodies);
    g->if_depth++;
    for (i = 0; i < narms; i++) {
        Node *c;
        /* every condition is evaluated before any arm runs */
        g->env_known = saved;
        do c = gen_expr_top(g, rand_any_ty(g), false);
        while (c->k == N_LIT || c->k == N_ATLIT);
        s->conds[i] = c;
        s->narms++;
        g->env_known = false;
        gen_stmts(g, &s->bodies[i], 1 + below(&g->rng, budget));
    }
    s->has_else = pct(&g->rng, 50);
    if (s->has_else) gen_stmts(g, &s->els, 1 + below(&g->rng, budget));
    g->if_depth--;
    g->env_known = saved;
    return s;
}

static Stmt *gen_while(Gen *g, unsigned budget) {
    Stmt *s;
    int k;
    Ty t;
    Node *lim;
    bool saved = g->env_known;
    if (g->loop_depth >= g->ncounters) return NULL;
    k = g->counters[g->loop_depth];
    t = g->vars[k].ty;
    s = ns(g, S_WHILE);
    s->var = k;
    /* reset: k = 0 in one of three spellings */
    {
        Stmt *r = ns(g, pct(&g->rng, 50) ? S_COMPOUND : S_ASSIGN);
        r->var = k;
        if (r->k == S_COMPOUND) {
            r->op = pct(&g->rng, 50) ? OP_BAND : OP_MUL;
            r->e = mk_bin(g, r->op, t, t, mk_var(g, k), mk_lit(g, t, false, 0));
        } else {
            r->e = mk_cast(g, t, mk_lit(g, T_I64, false, 0));
        }
        s->reset = r;
    }
    lim = mk_lit(g, t, false, 1 + below(&g->rng, 3));
    s->e = mk_bin(g, OP_LT, T_BOOL, t, mk_var(g, k), lim);
    g->loop_depth++;
    g->env_known = false;
    gen_stmts(g, &s->body, 1 + below(&g->rng, budget));
    {
        Stmt *inc = ns(g, S_INC);
        inc->var = k;
        inc->e = mk_bin(g, OP_ADD, t, t, mk_var(g, k), mk_lit(g, t, false, 1));
        block_push(g, &s->body, inc);
    }
    g->loop_depth--;
    g->env_known = saved;
    return s;
}

/* M3: DO IT NOW f(args) (value discarded), GET YOUR ASS TO MARS x /
 * DO IT NOW f(args), the legacy atom form DO IT NOW f a b (variable
 * arguments only), DO IT NOW tick / tick(). */
static Stmt *gen_call_stmt(Gen *g) {
    Stmt *s = ns(g, S_CALL);
    Node *c = NULL;
    if (pct(&g->rng, 12)) {
        c = nn(g, N_CALL, T_COUNT); /* void */
        c->fn = g->fn_tick;
        s->e = c;
        s->atoms = pct(&g->rng, 40);
        return s;
    }
    while (!c) c = gen_call(g, rand_any_ty(g), 0, 1 + (int)below(&g->rng, 3));
    s->e = c;
    if (pct(&g->rng, 55)) {
        int cand[MAX_VARS], n = 0, i;
        for (i = 0; i < g->nvars; i++) {
            Ty vt = g->vars[i].ty;
            if (g->vars[i].counter) continue;
            if (vt == c->ty || widens(c->ty, vt) || (c->ty == T_BOOL && is_int(vt))) cand[n++] = i;
        }
        if (n) {
            s->mars = true;
            s->var = cand[below(&g->rng, (uint32_t)n)];
        }
    }
    if (pct(&g->rng, 30)) {
        /* the legacy atom-list form needs plain variable arguments */
        const Fn *f = &g->fns[c->fn];
        int i;
        for (i = 0; i < f->np; i++) {
            Ty pt = f->ty;
            int v = rand_var_of(g, pct(&g->rng, 25) && is_int(pt) ? rand_widening(g, pt) : pt);
            if (v < 0) v = rand_var_of(g, pt);
            if (v < 0) break;
            if (i == 0) c->a = mk_var(g, v);
            else c->b = mk_var(g, v);
        }
        s->atoms = i == f->np;
    }
    return s;
}

static const char *const COMMENTS[] = {
    "I'll be back", "it's not a tumor", "get to the chopper", "consider that a divorce",
    "who is your daddy", "you're a funny guy, I'll kill you last", "don't do it",
};

static void gen_stmts(Gen *g, Block *b, unsigned budget) {
    unsigned i;
    for (i = 0; i < budget; i++) {
        unsigned r = below(&g->rng, 100);
        Stmt *s = NULL;
        bool nested = g->loop_depth + g->if_depth > 0;
        if (g->o->stmts && r < 15) s = gen_mutation(g);
        else if (g->o->stmts && r < 20) s = gen_chain(g);
        else if (g->o->ctrl && r < 25 && g->if_depth < 2) s = gen_if(g, nested ? 2 : 3);
        else if (g->o->ctrl && r < 28 && g->loop_depth < 2) s = gen_while(g, nested ? 2 : 3);
        else if (r < 30) {
            s = ns(g, S_COMMENT);
            s->text = COMMENTS[below(&g->rng, (uint32_t)COUNT_OF(COMMENTS))];
        } else if (g->calls && r < 37) {
            s = gen_call_stmt(g);
        } else if (g->calls && r < 40) {
            s = ns(g, S_TRACE);
        } else if (g->floats && r < 43) {
            s = ns(g, S_FASSIGN);
            s->var = (int)below(&g->rng, (uint32_t)g->nfv);
            if (s->var == g->fz || s->var == g->hz) s->var = 0;
            s->e = gen_float_val(g, g->fvars[s->var].ty, g->fvars[s->var].ty);
        }
        if (!s) s = gen_print(g);
        if (nested) block_push(g, b, s);
        else emit_stmt(g, b, s);
    }
}

/* ------------------------------------------------------------------------ */
/* Declarations                                                             */
/* ------------------------------------------------------------------------ */

static const char *const ODD_NAMES[] = {"double", "char", "long", "short", "unsigned", "signed", "auto",
                                        "register", "static", "printf", "exit", "malloc", "errno",
                                        "x", "y", "acc", "tmp", "v_x", "_under", "camelCase"};

static void name_var(Gen *g, int i) {
    Var *v = &g->vars[i];
    if (pct(&g->rng, 12)) {
        const char *n = ODD_NAMES[below(&g->rng, (uint32_t)COUNT_OF(ODD_NAMES))];
        int j;
        bool used = false;
        for (j = 0; j < i; j++) used = used || strcmp(g->vars[j].name, n) == 0;
        if (!used) {
            snprintf(v->name, sizeof v->name, "%s", n);
            return;
        }
    }
    snprintf(v->name, sizeof v->name, "v%d%s", i, TY[v->ty].name);
}

static Fn *add_fn(Gen *g, FK k, Ty t, const char *stem) {
    Fn *f = &g->fns[g->nfns];
    memset(f, 0, sizeof *f);
    f->k = k;
    f->ty = t;
    f->id = (unsigned)g->nfns + 1;
    f->np = k == F_SUB ? 2 : (k == F_GCNOW || k == F_TICK) ? 0 : 1;
    if (k == F_GCNOW || k == F_TICK) snprintf(f->name, sizeof f->name, "%s", stem);
    else snprintf(f->name, sizeof f->name, "%s_%s", stem, ty_name(t));
    f->legacy_hdr = f->np > 0 && pct(&g->rng, 30);
    f->untyped_hdr = f->legacy_hdr && t == T_I32 && pct(&g->rng, 50);
    f->after_main = pct(&g->rng, 40);
    f->via_local = f->np > 0 && pct(&g->rng, 20);
    g->nfns++;
    return f;
}

/* M3: the global gc, the helper functions and a few inferred declarations
 * whose initialisers call them (executed in order, at top level). */
static void gen_call_decls(Gen *g) {
    int t, i;
    Var *v;
    g->nfns = 0;
    for (t = 0; t < T_COUNT; t++) {
        add_fn(g, F_ID, (Ty)t, "id");
        add_fn(g, F_BUMP, (Ty)t, "bump");
        if (t != T_BOOL) add_fn(g, F_PEEK, (Ty)t, "peek");
        add_fn(g, F_SUB, (Ty)t, "sub");
    }
    if (g->o->floats) {
        /* float helpers (no peek: the trace shows their order) */
        for (t = 0; t < 2; t++) {
            Ty ft = t ? T_F32 : T_F64;
            add_fn(g, F_ID, ft, "id");
            add_fn(g, F_BUMP, ft, "bump");
            add_fn(g, F_SUB, ft, "sub");
        }
    }
    g->fn_gcnow = g->nfns;
    add_fn(g, F_GCNOW, T_I64, "gcnow");
    g->fn_tick = g->nfns;
    add_fn(g, F_TICK, T_COUNT, "tick");
    /* gc = GC_BASE * gc_mul, both small (constant initialiser) */
    g->gc_base = (int64_t)below(&g->rng, 2001) - 1000;
    g->gc_mul = (int64_t)below(&g->rng, 7) - 3;
    v = &g->vars[g->nvars];
    memset(v, 0, sizeof *v);
    v->ty = T_I64;
    snprintf(v->name, sizeof v->name, "gc");
    v->global = true;
    v->has_init = true;
    v->val = v->init = (uint64_t)(g->gc_base * g->gc_mul);
    g->gc = g->nvars++;
    g->trace = 0;
    g->calls = true;
    for (i = 0; i < 2 && g->nvars < MAX_VARS; i++) {
        Ty ty = rand_any_ty(g);
        Node *e = NULL;
        while (!e) e = gen_call(g, ty, 0, 2);
        v = &g->vars[g->nvars];
        memset(v, 0, sizeof *v);
        v->ty = ty;
        snprintf(v->name, sizeof v->name, "inc%d", i);
        v->infer = true;
        v->has_init = true;
        v->init_e = e;
        v->val = v->init = eval_as(g, e, ty);
        if (g->zero_div) die("internal: zero divisor in an initialiser");
        g->nvars++;
    }
    g->trace_decl = g->trace;
    g->gc_decl = g->vars[g->gc].val;
}

/* M3: float variables of main, initialised with literals: f0..f3 (f64),
 * h0, h1 (f32), and the zero variables fz (f64) and hz (f32). */
static void gen_float_decls(Gen *g) {
    static const char *const inits[] = {"1e300", "-2.5", "0.1", "3.0", "1e-300", "123456.789", "-0.0", "7.25", "1e16"};
    static const char *const inits32[] = {"1e30", "-2.5", "0.1", "3.0", "1e-30", "123456.789", "-0.0", "7.25",
                                          "16777217", "3.4e38", "1e-45"};
    int i;
    g->nfv = 0;
    for (i = 0; i < 7; i++) {
        FVar *f = &g->fvars[g->nfv];
        bool f32 = i >= 4;
        f->ty = f32 ? T_F32 : T_F64;
        if (i == 4 || i == 5) snprintf(f->name, sizeof f->name, "h%d", i - 4);
        else if (i == 6) snprintf(f->name, sizeof f->name, "hz");
        else snprintf(f->name, sizeof f->name, "f%d", i);
        if (i == 6) {
            f->text = NULL;
            f->val = f->init = 0.0;
            g->hz = g->nfv++;
            continue;
        }
        if (f32) {
            f->text = inits32[below(&g->rng, (uint32_t)COUNT_OF(inits32))];
            f->val = f->init = f->text[0] == '-' ? -flit_value32(f->text + 1) : flit_value32(f->text);
        } else {
            f->text = inits[below(&g->rng, (uint32_t)COUNT_OF(inits))];
            f->val = f->init = f->text[0] == '-' ? -flit_value(f->text + 1) : flit_value(f->text);
        }
        g->nfv++;
    }
    g->fz = g->nfv;
    snprintf(g->fvars[g->fz].name, sizeof g->fvars[g->fz].name, "fz");
    g->fvars[g->fz].ty = T_F64;
    g->fvars[g->fz].text = NULL;
    g->fvars[g->fz].val = g->fvars[g->fz].init = 0.0;
    g->nfv++;
    g->floats = true;
}

static void gen_decls(Gen *g) {
    int t, k, i;
    g->nvars = 0;
    for (t = 0; t < T_COUNT; t++) {
        int n = 1 + (int)below(&g->rng, t == T_BOOL ? 2 : 3);
        for (k = 0; k < n && g->nvars < MAX_VARS - 4; k++) {
            Var *v = &g->vars[g->nvars];
            memset(v, 0, sizeof *v);
            v->ty = (Ty)t;
            name_var(g, g->nvars);
            v->has_init = !pct(&g->rng, 10);
            if (v->has_init) {
                if (t == T_BOOL) v->init = below(&g->rng, 2);
                else {
                    unsigned r = below(&g->rng, 10);
                    if (r < 2) v->init = ty_min((Ty)t);
                    else if (r < 4) v->init = ty_max((Ty)t);
                    else {
                        bool neg = false;
                        uint64_t mag = 0;
                        rand_lit_val(g, (Ty)t, &neg, &mag);
                        v->init = norm((Ty)t, neg ? 0 - mag : mag);
                    }
                }
            }
            v->val = v->init;
            g->nvars++;
        }
    }
    g->ncounters = 0;
    for (i = 0; i < 2; i++) {
        Var *v = &g->vars[g->nvars];
        memset(v, 0, sizeof *v);
        v->ty = rand_int_ty(g);
        snprintf(v->name, sizeof v->name, "k%d", i);
        v->counter = true;
        g->counters[g->ncounters++] = g->nvars++;
    }
    /* A few inferred declarations: HEY CHRISTMAS TREE x YOU SET US UP <typed expr>. */
    for (i = 0; i < 3 && g->nvars < MAX_VARS; i++) {
        Var *v = &g->vars[g->nvars];
        Ty t = rand_any_ty(g);
        Node *e = gen(g, t, 0, 2, false);
        memset(v, 0, sizeof *v);
        v->ty = t;
        snprintf(v->name, sizeof v->name, "inf%d", i);
        v->infer = true;
        v->has_init = true;
        v->init_e = e;
        v->val = v->init = eval_as(g, e, t);
        if (g->zero_div) die("internal: zero divisor in an initialiser");
        g->nvars++;
    }
    if (g->o->calls) gen_call_decls(g);
    if (g->o->floats) gen_float_decls(g);
}

/* ------------------------------------------------------------------------ */
/* Rendering: ArnoldC                                                       */
/* ------------------------------------------------------------------------ */

typedef struct Ren {
    Gen *g;
    Buf *b;
} Ren;

static const char *ty_spell(Gen *g, Ty t) {
    switch (t) {
    case T_BOOL: return pct(&g->rng, 30) ? "TRUE LIES" : "bool";
    case T_I8: return pct(&g->rng, 30) ? "MILK IS FOR BABIES" : "i8";
    case T_I32: {
        unsigned r = below(&g->rng, 10);
        return r < 2 ? "YOU'RE ONE UGLY MOTHERFUCKER" : r < 5 ? "int" : "i32";
    }
    case T_I64: return pct(&g->rng, 30) ? "BIG MISTAKE" : "i64";
    default:
        if (t == T_F64) return pct(&g->rng, 30) ? "THE ICE AGE" : "f64";
        return ty_name(t);
    }
}

static void spell_digits(Gen *g, Buf *b, uint64_t mag) {
    unsigned r = below(&g->rng, 100);
    char tmp[80], out[160];
    size_t n, i, k = 0;
    int base = r < 70 ? 10 : r < 88 ? 16 : 2;
    if (base == 2 && mag > 0xFFFFFFFFull && pct(&g->rng, 70)) base = 16;
    if (base == 10) {
        snprintf(tmp, sizeof tmp, "%" PRIu64, mag);
    } else if (base == 16) {
        snprintf(tmp, sizeof tmp, pct(&g->rng, 50) ? "%" PRIx64 : "%" PRIX64, mag);
    } else {
        int bit = 63;
        while (bit > 0 && !((mag >> bit) & 1)) bit--;
        for (n = 0; bit >= 0; bit--) tmp[n++] = (char)('0' + ((mag >> bit) & 1));
        tmp[n] = '\0';
    }
    n = strlen(tmp);
    if (base != 10) {
        out[k++] = '0';
        out[k++] = base == 16 ? (pct(&g->rng, 80) ? 'x' : 'X') : (pct(&g->rng, 80) ? 'b' : 'B');
    }
    if (n > 3 && pct(&g->rng, 25)) {
        unsigned group = base == 10 ? 3 : 4;
        for (i = 0; i < n; i++) {
            out[k++] = tmp[i];
            if (i + 1 < n && (n - 1 - i) % group == 0) out[k++] = '_';
        }
    } else {
        for (i = 0; i < n; i++) out[k++] = tmp[i];
    }
    out[k] = '\0';
    bputs(b, out);
}

static void spell_char(Gen *g, Buf *b, unsigned v) {
    unsigned r = below(&g->rng, 10);
    bputc(b, '\'');
    if (v == '\'' || v == '\\') {
        bputc(b, '\\');
        bputc(b, (char)v);
    } else if (v == '\n' && r < 7) bputs(b, "\\n");
    else if (v == '\t' && r < 7) bputs(b, "\\t");
    else if (v == '\r' && r < 7) bputs(b, "\\r");
    else if (v == 0 && r < 7) bputs(b, "\\0");
    else if (v >= 0x20 && v < 0x7F && r < 8) bputc(b, (char)v);
    else if (r < 5) bprintf(b, "\\x%02X", v);
    else bprintf(b, "\\%o", v);
    bputc(b, '\'');
}

static void ra(Ren *r, const Node *n);

#define PANIC_MARK "\x01"

/* Render n into a fresh string (caller frees). */
static char *ra_str(Gen *g, const Node *n) {
    Buf b = {0};
    Ren r;
    r.g = g;
    r.b = &b;
    ra(&r, n);
    bput(&b, "", 0);
    return b.d;
}

static void wrap_parens(Gen *g, Buf *b, const char *inner) {
    if (pct(&g->rng, 3)) {
        bputs(b, "((");
        bputs(b, inner);
        bputs(b, "))");
    } else if (pct(&g->rng, 4)) {
        /* NEWLINE is suppressed inside ( ... ): wrap after the paren */
        bputs(b, "(\n        ");
        bputs(b, inner);
        bputs(b, ")");
    } else {
        bputc(b, '(');
        bputs(b, inner);
        bputc(b, ')');
    }
}

/* Child of a binary operator: parenthesised when §4.4 requires it. */
static char *ra_operand(Gen *g, const Node *c, int parent_op, bool right) {
    char *s = ra_str(g, c), *res;
    bool need = false;
    Buf b = {0};
    if (c->k == N_TERN || c->k == N_FCMP) need = true; /* E0408; a float comparison (E0402 / E0405) */
    else if (c->k == N_BIN) {
        int cp = OPS[c->op].prec, pp = OPS[parent_op].prec;
        if (cp < pp) need = true;
        else if (cp == pp && right) need = true;
        else if (op_is_cmp(parent_op) && op_is_cmp(c->op)) need = true; /* E0402 */
        else if (op_is_bitwise(parent_op) && op_is_cmp(c->op)) need = true; /* E0405 */
        else if (parent_op == OP_LOR && c->op == OP_LAND) need = pct(&g->rng, 50); /* W0406 otherwise */
    }
    if (!need && pct(&g->rng, 4)) need = true;
    if (!need) return s;
    wrap_parens(g, &b, s);
    free(s);
    bput(&b, "", 0);
    res = b.d;
    return res;
}

static bool word_end(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == ')' || c == '\''; }
static bool word_start(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '(' || c == '@'; }

static void ra(Ren *r, const Node *n) {
    Gen *g = r->g;
    Buf *b = r->b;
    switch (n->k) {
    case N_VAR:
        bputs(b, g->vars[n->var].name);
        break;
    case N_ACC:
        die("internal: N_ACC rendered");
        break;
    case N_LIT:
        if (n->neg) bputs(b, pct(&g->rng, 75) ? "-" : "GET DOWN ");
        spell_digits(g, b, n->mag);
        break;
    case N_CHAR:
        spell_char(g, b, (unsigned)n->mag);
        break;
    case N_ATLIT:
        bputs(b, n->mag ? "@NO PROBLEMO" : "@I LIED");
        break;
    case N_MINMAX:
        bprintf(b, "@%s(%s)", n->op ? "max" : "min", ty_spell(g, n->ty));
        break;
    case N_CAST: {
        char *x = ra_str(g, n->a);
        bprintf(b, "I'M A COP YOU IDIOT%s(%s,%s", pct(&g->rng, 15) ? " " : "", ty_spell(g, n->ty),
                pct(&g->rng, 85) ? " " : "");
        if (pct(&g->rng, 3)) wrap_parens(g, b, x);
        else bputs(b, x);
        bputc(b, ')');
        free(x);
        break;
    }
    case N_UN: {
        char *x = ra_str(g, n->a);
        bool phrase = pct(&g->rng, 50);
        bool need = n->a->k == N_BIN || n->a->k == N_TERN || n->a->k == N_FCMP || pct(&g->rng, 4) ||
                    (n->op == U_NEG && !TY[n->ty].sgn && n->a->k == N_LIT); /* no fold into -5 (E0310) */
        if (phrase) {
            bputs(b, UNS[n->op].phrase);
            bputc(b, ' ');
        } else {
            bputs(b, UNS[n->op].sym);
            /* `- -5` (never `--5`), `- 5` only where no fold can happen */
            if (!need && (x[0] == '-' || (n->a->k != N_LIT && pct(&g->rng, 20)))) bputc(b, ' ');
        }
        if (need) wrap_parens(g, b, x);
        else bputs(b, x);
        free(x);
        break;
    }
    case N_BIN: {
        char *a = ra_operand(g, n->a, n->op, false), *c = ra_operand(g, n->b, n->op, true);
        bool phrase = pct(&g->rng, 50);
        /* PANIC_MARK before the operator of the deliberate division by zero:
         * ra_program turns it into the expected line:col */
        const char *mark = n == g->panic_node ? PANIC_MARK : "";
        bputs(b, a);
        if (phrase) {
            bprintf(b, " %s%s ", mark, OPS[n->op].phrase);
        } else {
            unsigned sp = below(&g->rng, 10);
            bool compact_ok = word_end(a[strlen(a) - 1]) && word_start(c[0]);
            if (sp < 6 || c[0] == '-' || !compact_ok) bprintf(b, " %s%s ", mark, OPS[n->op].sym);
            else if (sp < 8 && n->op == OP_SUB) bprintf(b, " %s%s", mark, OPS[n->op].sym); /* `a -1` */
            else bprintf(b, "%s%s", mark, OPS[n->op].sym);                                 /* `a-1` */
        }
        bputs(b, c);
        free(a);
        free(c);
        break;
    }
    case N_CALL: {
        const Fn *f = &g->fns[n->fn];
        int i;
        bputs(b, f->name);
        if (pct(&g->rng, 8)) bputc(b, ' ');
        bputc(b, '(');
        for (i = 0; i < f->np; i++) {
            const Node *x = i == 0 ? n->a : n->b;
            char *t = ra_str(g, x);
            if (i) bputs(b, pct(&g->rng, 10) ? ",\n        " : pct(&g->rng, 85) ? ", " : ",");
            if (x->k == N_TERN && pct(&g->rng, 50)) wrap_parens(g, b, t);
            else bputs(b, t);
            free(t);
        }
        bputc(b, ')');
        break;
    }
    case N_TEMP:
        die("internal: N_TEMP rendered as ArnoldC");
        break;
    case N_FVAR:
        bputs(b, g->fvars[n->var].name);
        break;
    case N_FLIT:
        if (n->neg) bputs(b, pct(&g->rng, 75) ? "-" : "GET DOWN ");
        bputs(b, n->ftext);
        break;
    case N_FILIT:
        if (n->neg) bputs(b, pct(&g->rng, 75) ? "-" : "GET DOWN ");
        bprintf(b, "%" PRIu64, n->mag);
        break;
    case N_FNEG: {
        char *x = ra_str(g, n->a);
        bool need = n->a->k == N_FBIN || n->a->k == N_FNEG || n->a->k == N_ITERN || pct(&g->rng, 10);
        if (n->op == U_BITNOT) bputs(b, pct(&g->rng, 50) ? "TONIGHT HELL FREEZES OVER " : "~");
        else bputs(b, pct(&g->rng, 50) ? "GET DOWN " : x[0] == '-' ? "- " : "-");
        if (need) wrap_parens(g, b, x);
        else bputs(b, x);
        free(x);
        break;
    }
    case N_FCAST:
    case N_FCVT:
    case N_FICAST:
    case N_F2I: {
        char *x = ra_str(g, n->a);
        if (n->a->k == N_ITERN && pct(&g->rng, 50)) {
            Buf w = {0};
            wrap_parens(g, &w, x);
            bput(&w, "", 0);
            free(x);
            x = w.d;
        }
        bprintf(b, "I'M A COP YOU IDIOT(%s, %s)", ty_spell(g, n->ty), x);
        free(x);
        break;
    }
    case N_FCALL: {
        const Fn *f = &g->fns[n->fn];
        int i;
        bputs(b, f->name);
        bputc(b, '(');
        for (i = 0; i < f->np; i++) {
            char *t = ra_str(g, i == 0 ? n->a : n->b);
            if (i) bputs(b, pct(&g->rng, 85) ? ", " : ",");
            bputs(b, t);
            free(t);
        }
        bputc(b, ')');
        break;
    }
    case N_FBIN:
    case N_FCMP: {
        char *x = ra_str(g, n->a), *y = ra_str(g, n->b);
        int pp = OPS[n->op].prec;
        bool pa = (n->a->k == N_FBIN && OPS[n->a->op].prec < pp) || n->a->k == N_ITERN;
        bool pb = (n->b->k == N_FBIN && OPS[n->b->op].prec <= pp) || n->b->k == N_ITERN;
        if (pa || pct(&g->rng, 4)) wrap_parens(g, b, x);
        else bputs(b, x);
        bprintf(b, " %s ", pct(&g->rng, 50) ? OPS[n->op].phrase : OPS[n->op].sym);
        if (pb || pct(&g->rng, 4)) wrap_parens(g, b, y);
        else bputs(b, y);
        free(x);
        free(y);
        break;
    }
    case N_TERN:
    case N_ITERN: {
        char *c = ra_str(g, n->c), *a = ra_str(g, n->a), *e = ra_str(g, n->b);
        bputs(b, "IF IT BLEEDS ");
        if (n->c->k == N_TERN && pct(&g->rng, 50)) wrap_parens(g, b, c);
        else bputs(b, c);
        bputs(b, " WE CAN KILL IT ");
        if ((n->a->k == N_TERN || n->a->k == N_ITERN) && pct(&g->rng, 50)) wrap_parens(g, b, a);
        else bputs(b, a);
        bputs(b, " BULLSHIT ");
        bputs(b, e);
        free(c);
        free(a);
        free(e);
        break;
    }
    }
}

static void ra_top(Gen *g, Buf *b, const Node *n, bool paren_tern) {
    char *s = ra_str(g, n);
    if ((n->k == N_TERN && paren_tern) || pct(&g->rng, 3)) wrap_parens(g, b, s);
    else bputs(b, s);
    free(s);
}

static void indent(Buf *b, int depth) {
    int i;
    for (i = 0; i < depth; i++) bputs(b, "    ");
}

static void trailing_comment(Gen *g, Buf *b) {
    unsigned r = below(&g->rng, 100);
    if (r < 3) bprintf(b, " SHUT UP %s", COMMENTS[below(&g->rng, (uint32_t)COUNT_OF(COMMENTS))]);
    else if (r < 6) bprintf(b, " // %s", COMMENTS[below(&g->rng, (uint32_t)COUNT_OF(COMMENTS))]);
}

static void ra_block(Gen *g, Buf *b, const Block *blk, int depth);

static void ra_stmt(Gen *g, Buf *b, const Stmt *s, int depth) {
    size_t i;
    const char *name = g->vars[s->var].name;
    indent(b, depth);
    switch (s->k) {
    case S_PRINT:
        bputs(b, s->stream == 0 ? "TALK TO THE HAND " : s->stream == 1 ? "WHISPER TO THE HAND " : "DILLON! YOU SON OF A BITCH ");
        for (i = 0; i < s->nargs; i++) {
            if (i) bputs(b, pct(&g->rng, 85) ? ", " : " , ");
            if (s->args[i].label) bprintf(b, "\"%s\"", s->args[i].label);
            else ra_top(g, b, s->args[i].e, false);
        }
        trailing_comment(g, b);
        bputc(b, '\n');
        break;
    case S_ASSIGN:
        bprintf(b, "GET TO THE CHOPPER %s HERE IS MY INVITATION ", name);
        ra_top(g, b, s->e, false);
        trailing_comment(g, b);
        bputc(b, '\n');
        break;
    case S_COMPOUND: {
        bool phrase = pct(&g->rng, 60);
        bprintf(b, "GET TO THE CHOPPER %s %s ", name, phrase ? OPS[s->op].phrase : OPS[s->op].sym);
        ra_top(g, b, s->e->b, pct(&g->rng, 70));
        trailing_comment(g, b);
        bputc(b, '\n');
        break;
    }
    case S_INC:
    case S_DEC:
        bprintf(b, "%s %s", s->k == S_INC ? "IT'S TURBO TIME" : "HE'LL LIVE", name);
        trailing_comment(g, b);
        bputc(b, '\n');
        break;
    case S_CHAIN:
        bprintf(b, "GET TO THE CHOPPER %s\n", name);
        indent(b, depth);
        bputs(b, "HERE IS MY INVITATION ");
        ra_top(g, b, s->e, pct(&g->rng, 70));
        bputc(b, '\n');
        for (i = 0; i < s->nsteps; i++) {
            indent(b, depth);
            bprintf(b, "%s ", OPS[s->steps[i]->op].phrase);
            ra_top(g, b, s->steps[i]->b, pct(&g->rng, 70));
            bputc(b, '\n');
        }
        indent(b, depth);
        bputs(b, "ENOUGH TALK\n");
        break;
    case S_IF:
        for (i = 0; i < s->narms; i++) {
            if (i) indent(b, depth);
            bputs(b, i ? "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE " : "BECAUSE I'M GOING TO SAY PLEASE ");
            ra_top(g, b, s->conds[i], pct(&g->rng, 50));
            bputc(b, '\n');
            ra_block(g, b, &s->bodies[i], depth + 1);
        }
        if (s->has_else) {
            indent(b, depth);
            bputs(b, "BULLSHIT\n");
            ra_block(g, b, &s->els, depth + 1);
        }
        indent(b, depth);
        bputs(b, "YOU HAVE NO RESPECT FOR LOGIC\n");
        break;
    case S_WHILE:
        /* the reset statement first, at the same depth */
        b->n -= (size_t)depth * 4;
        b->d[b->n] = '\0';
        ra_stmt(g, b, s->reset, depth);
        indent(b, depth);
        bputs(b, "STICK AROUND ");
        ra_top(g, b, s->e, false);
        bputc(b, '\n');
        ra_block(g, b, &s->body, depth + 1);
        indent(b, depth);
        bputs(b, "CHILL\n");
        break;
    case S_COMMENT:
        bprintf(b, "%s %s\n", pct(&g->rng, 50) ? "SHUT UP" : "//", s->text);
        break;
    case S_CALL: {
        const Fn *f = &g->fns[s->e->fn];
        if (s->mars) {
            bprintf(b, "GET YOUR ASS TO MARS %s\n", name);
            indent(b, depth);
        }
        bputs(b, "DO IT NOW ");
        if (s->atoms) {
            /* no trailing comment: SHUT UP would be re-split into names in
             * an atom list (§4.1) */
            bputs(b, f->name);
            if (f->np > 0) bprintf(b, " %s", g->vars[s->e->a->var].name);
            if (f->np > 1) bprintf(b, " %s", g->vars[s->e->b->var].name);
        } else {
            char *t = ra_str(g, s->e); /* never parenthesised: a callee name must follow */
            bputs(b, t);
            free(t);
            trailing_comment(g, b);
        }
        bputc(b, '\n');
        break;
    }
    case S_TRACE:
        bputs(b, "TALK TO THE HAND \"trace \", trace, \" gc \", gc\n");
        break;
    case S_FASSIGN:
        bprintf(b, "GET TO THE CHOPPER %s HERE IS MY INVITATION ", g->fvars[s->var].name);
        ra_top(g, b, s->e, false);
        bputc(b, '\n');
        break;
    }
}

static void ra_block(Gen *g, Buf *b, const Block *blk, int depth) {
    size_t i;
    for (i = 0; i < blk->n; i++) ra_stmt(g, b, blk->v[i], depth);
}

/* M3: one helper function definition. */
static void ra_fn(Gen *g, Buf *b, const Fn *f) {
    const char *tn = f->k == F_TICK ? "" : ty_spell(g, f->ty);
    static const char *const pn[2] = {"v", "w"};
    int i;
    if (f->legacy_hdr) {
        bprintf(b, "LISTEN TO ME VERY CAREFULLY %s\n", f->name);
        for (i = 0; i < f->np; i++) {
            bprintf(b, "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE %s", pn[i]);
            if (!f->untyped_hdr) bprintf(b, ": %s", ty_spell(g, f->ty));
            bputc(b, '\n');
        }
        if (f->untyped_hdr) bputs(b, "GIVE THESE PEOPLE AIR\n");
        else bprintf(b, "GIVE THESE PEOPLE AIR %s\n", tn);
    } else {
        bprintf(b, "LISTEN TO ME VERY CAREFULLY %s(", f->name);
        for (i = 0; i < f->np; i++) bprintf(b, "%s%s: %s", i ? ", " : "", pn[i], ty_spell(g, f->ty));
        bputc(b, ')');
        if (f->k != F_TICK) bprintf(b, " GIVE THESE PEOPLE AIR %s", tn);
        else if (pct(&g->rng, 30)) bputs(b, " GIVE THESE PEOPLE AIR void");
        bputc(b, '\n');
    }
    if (pct(&g->rng, 50)) {
        bprintf(b, "    GET TO THE CHOPPER trace HERE IS MY INVITATION trace YOU'RE FIRED TRACE_MUL GET UP %u\n", f->id);
    } else {
        bputs(b, "    GET TO THE CHOPPER trace YOU'RE FIRED TRACE_MUL\n");
        bprintf(b, "    GET TO THE CHOPPER trace %s %u\n", pct(&g->rng, 50) ? "GET UP" : "+", f->id);
    }
    if (f->k == F_BUMP) bprintf(b, "    GET TO THE CHOPPER gc GET UP %u\n", f->id);
    if (f->k != F_TICK) {
        Buf e = {0};
        switch (f->k) {
        case F_ID:
        case F_BUMP: bputs(&e, "v"); break;
        case F_PEEK: bprintf(&e, "v GET UP I'M A COP YOU IDIOT(%s, gc)", ty_spell(g, f->ty)); break;
        case F_SUB: bputs(&e, f->ty == T_BOOL ? "v ONLY THEIR MOTHER CAN TELL THEM APART w" : "v GET DOWN w"); break;
        case F_GCNOW: bputs(&e, "gc"); break;
        case F_TICK: break;
        }
        if (f->via_local) {
            bprintf(b, "    HEY CHRISTMAS TREE r: %s YOU SET US UP %s\n    I'LL BE BACK r\n", ty_spell(g, f->ty), e.d);
        } else {
            bprintf(b, "    I'LL BE BACK %s\n", e.d);
        }
        bfree(&e);
    }
    bputs(b, "HASTA LA VISTA, BABY\n");
}

/* M3: the globals, constants and helpers before (after = false) or after
 * main; each item's side was drawn once (order independence, §4.3). */
static void ra_top_level(Gen *g, Buf *b, bool after, const bool side[4]) {
    int i;
    if (side[0] == after) bputs(b, "IT CAN'T BE BARGAINED WITH TRACE_MUL: u64 YOU SET US UP 31\n");
    if (side[1] == after) bputs(b, "HEY CHRISTMAS TREE trace: u64\n");
    if (side[2] == after) bprintf(b, "IT CAN'T BE BARGAINED WITH GC_BASE YOU SET US UP %" PRId64 "\n", g->gc_base);
    if (side[3] == after) bprintf(b, "HEY CHRISTMAS TREE gc: i64 YOU SET US UP GC_BASE YOU'RE FIRED %" PRId64 "\n", g->gc_mul);
    for (i = 0; i < g->nfns; i++)
        if (g->fns[i].after_main == after) ra_fn(g, b, &g->fns[i]);
}

static void ra_program(Gen *g, Buf *b, unsigned index) {
    int i;
    bool side[4];
    bprintf(b, "// gen_expr seed %" PRIu64 " program %u (tests/gen/gen_expr.c)\n", g->o->seed, index);
    if (g->calls) {
        for (i = 0; i < 4; i++) side[i] = pct(&g->rng, 40);
        ra_top_level(g, b, false, side);
    }
    bputs(b, "IT'S SHOWTIME\n");
    for (i = 0; i < g->nvars; i++) {
        const Var *v = &g->vars[i];
        if (v->global) continue;
        bprintf(b, "HEY CHRISTMAS TREE %s", v->name);
        if (v->infer) {
            bputs(b, " YOU SET US UP ");
            ra_top(g, b, v->init_e, false);
            bputc(b, '\n');
            continue;
        }
        bprintf(b, ": %s", ty_spell(g, v->ty));
        if (v->has_init) {
            bputs(b, " YOU SET US UP ");
            if (v->ty == T_BOOL) {
                bputs(b, v->init ? "@NO PROBLEMO" : "@I LIED");
            } else if (v->init == ty_min(v->ty) && TY[v->ty].sgn && pct(&g->rng, 40)) {
                bprintf(b, "@min(%s)", ty_spell(g, v->ty));
            } else if (v->init == ty_max(v->ty) && pct(&g->rng, 40)) {
                bprintf(b, "@max(%s)", ty_spell(g, v->ty));
            } else {
                bool neg = TY[v->ty].sgn && s64(v->init) < 0;
                if (neg) bputs(b, pct(&g->rng, 80) ? "-" : "GET DOWN ");
                spell_digits(g, b, neg ? 0 - v->init : v->init);
            }
        }
        bputc(b, '\n');
    }
    for (i = 0; i < (g->floats ? g->nfv : 0); i++) {
        const FVar *f = &g->fvars[i];
        bprintf(b, "HEY CHRISTMAS TREE %s: %s", f->name, ty_spell(g, f->ty));
        if (f->text) bprintf(b, " YOU SET US UP %s", f->text);
        bputc(b, '\n');
    }
    ra_block(g, b, &g->top, 0);
    bputs(b, "YOU HAVE BEEN TERMINATED\n");
    if (g->calls) ra_top_level(g, b, true, side);
    if (g->panic_node) {
        char *m = strstr(b->d, PANIC_MARK), *p;
        if (!m || strstr(m + 1, PANIC_MARK)) die("internal: panic marker missing or repeated");
        g->panic_line = 1;
        g->panic_col = 1;
        for (p = b->d; p < m; p++) {
            if (*p == '\n') {
                g->panic_line++;
                g->panic_col = 1;
            } else {
                g->panic_col++;
            }
        }
        memmove(m, m + 1, strlen(m + 1) + 1);
        b->n--;
    }
}

/* ------------------------------------------------------------------------ */
/* Rendering: C oracle                                                      */
/* ------------------------------------------------------------------------ */

static const char ORACLE_PRELUDE[] =
    "/* C oracle written by tests/gen/gen_expr.c in natural C: every value\n"
    " * lives in its declared C type and every operation is C's own operator on\n"
    " * those types, so the C compiler (built with -fwrapv) supplies the\n"
    " * semantics: promotion, then conversion back to the type (modulo 2^N),\n"
    " * native / % and >>. The only guards are the ones C needs to avoid\n"
    " * undefined behaviour: MIN / -1 for 32- and 64-bit types (div_/mod_),\n"
    " * a shift count masked with & (W-1), and a left shift done on the\n"
    " * unsigned type of the same width. Nothing here is shared with\n"
    " * runtime/arnold_rt_api.h or the generator's own interpreter. */\n"
    "#include <math.h>\n#include <stdbool.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n"
    "static int32_t div_i32(int32_t a, int32_t b) { return a == INT32_MIN && b == -1 ? a : a / b; }\n"
    "static int32_t mod_i32(int32_t a, int32_t b) { return a == INT32_MIN && b == -1 ? 0 : a % b; }\n"
    "static int64_t div_i64(int64_t a, int64_t b) { return a == INT64_MIN && b == -1 ? a : a / b; }\n"
    "static int64_t mod_i64(int64_t a, int64_t b) { return a == INT64_MIN && b == -1 ? 0 : a % b; }\n"
    "static void pr_s(FILE *f, int64_t v) { fprintf(f, \"%lld\", (long long)v); }\n"
    "static void pr_u(FILE *f, uint64_t v) { fprintf(f, \"%llu\", (unsigned long long)v); }\n"
    "static void pr_b(FILE *f, bool v) { fputs(v ? \"1\" : \"0\", f); }\n"
    ;

/* The kind rule beyond 64 bits: two's complement 128-bit integers (a
 * struct of two uint64_t: C11 has no 128-bit type), operations that wrap
 * (the generator keeps values within 2^125) and correctly rounded
 * conversions: the top 64 bits with every lower bit folded into bit 0 as a
 * sticky bit round like the whole value (53 or 24 of the 64 bits are kept),
 * then an exact scaling by 2^k. */
static const char ORACLE_PRELUDE_W128[] =
    "typedef struct w128 { uint64_t hi, lo; } w128;\n"
    "static w128 w_mk(uint64_t hi, uint64_t lo) { w128 r; r.hi = hi; r.lo = lo; return r; }\n"
    "static w128 w_add(w128 a, w128 b) { w128 r; r.lo = a.lo + b.lo; r.hi = a.hi + b.hi + (r.lo < a.lo); return r; }\n"
    "static w128 w_not(w128 a) { return w_mk(~a.hi, ~a.lo); }\n"
    "static w128 w_neg(w128 a) { return w_add(w_not(a), w_mk(0, 1)); }\n"
    "static w128 w_sub(w128 a, w128 b) { return w_add(a, w_neg(b)); }\n"
    "static w128 w_lit(int neg, uint64_t m) { return neg ? w_neg(w_mk(0, m)) : w_mk(0, m); }\n"
    "static int w_isneg(w128 a) { return (int)(a.hi >> 63); }\n"
    "static w128 w_and(w128 a, w128 b) { return w_mk(a.hi & b.hi, a.lo & b.lo); }\n"
    "static w128 w_or(w128 a, w128 b) { return w_mk(a.hi | b.hi, a.lo | b.lo); }\n"
    "static w128 w_xor(w128 a, w128 b) { return w_mk(a.hi ^ b.hi, a.lo ^ b.lo); }\n"
    "static w128 w_mul(w128 a, w128 b) {\n"
    "    uint64_t a0 = a.lo & 0xFFFFFFFFu, a1 = a.lo >> 32, b0 = b.lo & 0xFFFFFFFFu, b1 = b.lo >> 32;\n"
    "    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;\n"
    "    uint64_t mid = (p00 >> 32) + (p01 & 0xFFFFFFFFu) + (p10 & 0xFFFFFFFFu);\n"
    "    w128 r;\n"
    "    r.lo = (mid << 32) | (p00 & 0xFFFFFFFFu);\n"
    "    r.hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32) + a.lo * b.hi + a.hi * b.lo;\n"
    "    return r;\n"
    "}\n"
    "static w128 w_shl(w128 a, w128 c) {\n"
    "    unsigned n = (unsigned)c.lo;\n"
    "    if (n == 0) return a;\n"
    "    if (n >= 64) return w_mk(a.lo << (n - 64), 0);\n"
    "    return w_mk((a.hi << n) | (a.lo >> (64 - n)), a.lo << n);\n"
    "}\n"
    "static w128 w_shru(w128 a, unsigned n) {\n"
    "    if (n == 0) return a;\n"
    "    if (n >= 64) return w_mk(0, a.hi >> (n - 64));\n"
    "    return w_mk(a.hi >> n, (a.lo >> n) | (a.hi << (64 - n)));\n"
    "}\n"
    "static w128 w_sar(w128 a, w128 c) { return w_isneg(a) ? w_not(w_shru(w_not(a), (unsigned)c.lo)) : w_shru(a, (unsigned)c.lo); }\n"
    "static int w_geu(w128 a, w128 b) { return a.hi != b.hi ? a.hi > b.hi : a.lo >= b.lo; }\n"
    "static void w_udivmod(w128 n, w128 d, w128 *q, w128 *r) {\n"
    "    w128 qq = w_mk(0, 0), rr = w_mk(0, 0);\n"
    "    int i;\n"
    "    for (i = 127; i >= 0; i--) {\n"
    "        rr = w_mk((rr.hi << 1) | (rr.lo >> 63), (rr.lo << 1) | ((i >= 64 ? n.hi >> (i - 64) : n.lo >> i) & 1));\n"
    "        if (w_geu(rr, d)) { rr = w_sub(rr, d); if (i >= 64) qq.hi |= (uint64_t)1 << (i - 64); else qq.lo |= (uint64_t)1 << i; }\n"
    "    }\n"
    "    *q = qq; *r = rr;\n"
    "}\n"
    "static w128 w_div(w128 a, w128 b) {\n"
    "    w128 q, r; int na = w_isneg(a), nb = w_isneg(b);\n"
    "    w_udivmod(na ? w_neg(a) : a, nb ? w_neg(b) : b, &q, &r);\n"
    "    return na != nb ? w_neg(q) : q;\n"
    "}\n"
    "static w128 w_mod(w128 a, w128 b) {\n"
    "    w128 q, r; int na = w_isneg(a), nb = w_isneg(b);\n"
    "    w_udivmod(na ? w_neg(a) : a, nb ? w_neg(b) : b, &q, &r);\n"
    "    return na ? w_neg(r) : r;\n"
    "}\n"
    "static uint64_t w_top(w128 u, int *k) {\n"
    "    int n = 0; uint64_t h = u.hi;\n"
    "    while (h) { n++; h >>= 1; }\n"
    "    *k = n;\n"
    "    if (n == 64) return u.hi | (u.lo != 0);\n"
    "    return (u.hi << (64 - n)) | (u.lo >> n) | ((u.lo & ((((uint64_t)1) << n) - 1)) != 0);\n"
    "}\n"
    "static double w2d(w128 a) {\n"
    "    int neg = w_isneg(a), k; w128 u = neg ? w_neg(a) : a; volatile double r;\n"
    "    if (u.hi == 0) r = (double)u.lo; else { uint64_t m = w_top(u, &k); r = (double)m; r = ldexp(r, k); }\n"
    "    return neg ? -r : r;\n"
    "}\n"
    "static float w2f(w128 a) {\n"
    "    int neg = w_isneg(a), k; w128 u = neg ? w_neg(a) : a; volatile float r;\n"
    "    if (u.hi == 0) r = (float)u.lo; else { uint64_t m = w_top(u, &k); r = (float)m; r = ldexpf(r, k); }\n"
    "    return neg ? -r : r;\n"
    "}\n";

/* M3 floats: the oracle's own shortest round-trip printer (§4.11) and
 * saturating conversions with explicit bounds (§4.2); a second string, as
 * one literal would exceed C99's 4095-byte minimum. */
static const char ORACLE_PRELUDE_FLOAT[] =
    /* the exact decimal expansion of v (%.800e: every double has at most
     * 767 significant digits) truncated to n digits is the floor of v on
     * the n-digit grid of its decade, plus one unit its ceiling; the first n
     * where one of them reads back wins, the closer one if both do (an
     * exact tie: the even one) */
    "static void pr_fx(FILE *f, double v, int f32) {\n"
    "    char x[820], c[48], d[24]; int n, e, E, i, k = 0, ne = 0, ok0 = 0, ok1 = 0, ex = 1, cmp = 0;\n"
    "    unsigned long long lo = 0, m;\n"
    "    if (isnan(v)) { fputs(\"nan\", f); return; }\n"
    "    if (isinf(v)) { fputs(v < 0 ? \"-inf\" : \"inf\", f); return; }\n"
    "    if (signbit(v)) { fputc('-', f); v = fabs(v); }\n"
    "    if (v == 0) { fputc('0', f); return; }\n"
    "    sprintf(x, \"%.800e\", v);\n"
    "    E = atoi(strchr(x, 'e') + 1);\n"
    "    for (i = 0; x[i] != 'e'; i++) if (x[i] != '.') x[ne++] = x[i];\n"
    "    for (n = 1; n <= (f32 ? 9 : 17); n++) {\n"
    "        lo = 0; ex = 1;\n"
    "        for (i = 0; i < n; i++) lo = lo * 10 + (unsigned long long)(x[i] - '0');\n"
    "        for (i = n; i < ne; i++) if (x[i] != '0') ex = 0;\n"
    "        sprintf(c, \"%llue%d\", lo, E - n + 1);\n"
    "        ok0 = (f32 ? (double)strtof(c, 0) : strtod(c, 0)) == v;\n"
    "        sprintf(c, \"%llue%d\", lo + 1, E - n + 1);\n"
    "        ok1 = !ex && (f32 ? (double)strtof(c, 0) : strtod(c, 0)) == v;\n"
    "        if (ok0 || ok1) break;\n"
    "    }\n"
    "    if (ok0 && ok1) {\n"
    "        cmp = x[n] > '5' ? 1 : x[n] < '5' ? -1 : 0;\n"
    "        for (i = n + 1; i < ne && cmp == 0; i++) if (x[i] != '0') cmp = 1;\n"
    "        ok0 = cmp < 0 || (cmp == 0 && lo % 2 == 0);\n"
    "    }\n"
    "    m = ok0 ? lo : lo + 1; e = E - n + 1;\n"
    "    while (m % 10 == 0) { m /= 10; e++; }\n"
    "    k = sprintf(d, \"%llu\", m); e += k - 1;\n"
    "    if (e < -6 || e >= 21) {\n"
    "        fputc(d[0], f); if (k > 1) fprintf(f, \".%s\", d + 1);\n"
    "        fprintf(f, \"e%c%02d\", e < 0 ? '-' : '+', e < 0 ? -e : e); return;\n"
    "    }\n"
    "    if (e < 0) { fputs(\"0.\", f); for (i = 1; i < -e; i++) fputc('0', f); fputs(d, f); return; }\n"
    "    for (i = 0; i <= e || i < k; i++) { if (i == e + 1) fputc('.', f); fputc(i < k ? d[i] : '0', f); }\n"
    "}\n"
    "static void pr_f(FILE *f, double v) { pr_fx(f, v, 0); }\n"
    "static void pr_f32(FILE *f, float v) { pr_fx(f, (double)v, 1); }\n"
    /* f64 -> f32 with explicit bounds (never an out-of-range conversion):
     * from FLT_MAX + half an ulp on +-inf, between FLT_MAX and that FLT_MAX */
    "static float d2f(double x) {\n"
    "    double big = ldexp(1.0, 128) - ldexp(1.0, 103), mx = ldexp(1.0, 128) - ldexp(1.0, 104);\n"
    "    if (isnan(x)) return (float)x;\n"
    "    if (x >= big) return INFINITY;\n"
    "    if (x <= -big) return -INFINITY;\n"
    "    if (x > mx) return (float)mx;\n"
    "    if (x < -mx) return (float)-mx;\n"
    "    return (float)x;\n"
    "}\n"
    /* integer -> double through a volatile, so no compiler folds the
     * conversion into the arithmetic around it (gcc 14 turns
     * `-(double)i - -0.0` into -0.0 for i == 0, where IEEE gives +0.0) */
    "static double cvt_s(int64_t x) { volatile double r = (double)x; return r; }\n"
    "static double cvt_u(uint64_t x) { volatile double r = (double)x; return r; }\n"
    "static float cvt_s32(int64_t x) { volatile float r = (float)x; return r; }\n"
    "static float cvt_u32(uint64_t x) { volatile float r = (float)x; return r; }\n"
    /* floor(x / 2^n): a negative x through ~, so only non-negative values
     * are shifted */
    "static int64_t shr_floor(int64_t x, int64_t n) { return x >= 0 ? x >> n : ~(~x >> n); }\n"
    "static int64_t f2s(double x, int bits) {\n"
    "    double hi = ldexp(1.0, bits - 1);\n"
    "    int64_t mx = (int64_t)((((uint64_t)1) << (bits - 1)) - 1);\n"
    "    if (isnan(x)) return 0;\n"
    "    if (x < -hi) return -mx - 1;\n"
    "    if (x >= hi) return mx;\n"
    "    return (int64_t)trunc(x);\n"
    "}\n"
    "static uint64_t f2u(double x, int bits) {\n"
    "    if (isnan(x) || x < 1.0) return 0;\n"
    "    if (x >= ldexp(1.0, bits)) return bits == 64 ? UINT64_MAX : ((((uint64_t)1) << bits) - 1);\n"
    "    return (uint64_t)trunc(x);\n"
    "}\n";

static void rc(Gen *g, Buf *b, const Node *n);
static void rc_as(Gen *g, Buf *b, const Node *n, Ty t);
static void rc_f(Gen *g, Buf *b, const Node *n);

/* The unsigned C type of t's width (left shifts are done there). */
static const char *rc_utype(Ty t) {
    switch (TY[t].bits) {
    case 8: return "uint8_t";
    case 16: return "uint16_t";
    case 32: return "uint32_t";
    default: return "uint64_t";
    }
}

/* A constant of type t (bits normalised to t) as a C literal. */
static void rc_lit(Buf *b, Ty t, uint64_t v) {
    if (t == T_BOOL) {
        bputs(b, v ? "true" : "false");
    } else if (TY[t].sgn) {
        int64_t x = s64(v);
        if (x == INT64_MIN) bprintf(b, "((%s)(-9223372036854775807LL - 1))", TY[t].ctype);
        else bprintf(b, "((%s)%" PRId64 "LL)", TY[t].ctype, x);
    } else {
        bprintf(b, "((%s)%" PRIu64 "ULL)", TY[t].ctype, v);
    }
}

/* The divisor of a division: the deliberate division by zero goes through
 * pz() (which prints the expected panic and exits 1). */
static void rc_divisor(Gen *g, Buf *b, const Node *n, const Node *div, Ty t) {
    if (!div->panic) {
        rc_as(g, b, n, t);
        return;
    }
    bprintf(b, "((%s)pz((uint64_t)(", TY[t].ctype);
    rc_as(g, b, n, t);
    bputs(b, ")))");
}

/* Child n converted to type t: a plain C cast. */
static void rc_as(Gen *g, Buf *b, const Node *n, Ty t) {
    if (n->ty == t) {
        rc(g, b, n);
        return;
    }
    bprintf(b, "((%s)(", TY[t].ctype);
    rc(g, b, n);
    bputs(b, "))");
}

/* A condition: C truthiness of the value as it is. */
static void rc_truth(Gen *g, Buf *b, const Node *n) {
    bputc(b, '(');
    rc(g, b, n);
    bputc(b, ')');
}

static void rc(Gen *g, Buf *b, const Node *n) {
    Ty t = n->ty;
    switch (n->k) {
    case N_VAR:
        bprintf(b, "v_%s", g->vars[n->var].name);
        break;
    case N_ACC:
        bputs(b, "acc");
        break;
    case N_LIT:
    case N_ATLIT:
    case N_MINMAX:
    case N_CHAR:
        rc_lit(b, t, eval(g, n));
        break;
    case N_CAST:
        bprintf(b, "((%s)(", TY[t].ctype);
        rc(g, b, n->a);
        bputs(b, "))");
        break;
    case N_UN:
        if (n->op == U_NOT) {
            bputs(b, "((bool)!");
            rc_truth(g, b, n->a);
            bputc(b, ')');
        } else {
            bprintf(b, "((%s)%s(", TY[t].ctype, n->op == U_NEG ? "-" : "~");
            rc_as(g, b, n->a, t);
            bputs(b, "))");
        }
        break;
    case N_BIN: {
        Ty ot = n->opty;
        switch (n->op) {
        case OP_LAND:
        case OP_LOR:
            bputs(b, "((bool)(");
            rc_truth(g, b, n->a);
            bputs(b, n->op == OP_LAND ? " && " : " || ");
            rc_truth(g, b, n->b);
            bputs(b, "))");
            break;
        case OP_SHL:
        case OP_SHR:
            /* count: its value modulo 2^64, masked to the width */
            if (n->op == OP_SHL) {
                bprintf(b, "((%s)((%s)(", TY[t].ctype, rc_utype(t));
                rc_as(g, b, n->a, t);
                bputs(b, ") << ");
            } else {
                bprintf(b, "((%s)((", TY[t].ctype);
                rc_as(g, b, n->a, t);
                bputs(b, ") >> ");
            }
            bputs(b, "((uint64_t)(");
            rc(g, b, n->b);
            bprintf(b, ") & %uu)))", TY[t].bits - 1);
            break;
        case OP_DIV:
        case OP_MOD:
            if (TY[t].sgn && TY[t].bits >= 32) {
                bprintf(b, "%s_i%u(", n->op == OP_DIV ? "div" : "mod", TY[t].bits);
                rc_as(g, b, n->a, ot);
                bputs(b, ", ");
                rc_divisor(g, b, n->b, n, ot);
                bputc(b, ')');
            } else {
                /* narrower signed types: MIN / -1 cannot overflow after
                 * promotion; the conversion back wraps it */
                bprintf(b, "((%s)((", TY[t].ctype);
                rc_as(g, b, n->a, ot);
                bputs(b, n->op == OP_DIV ? ") / (" : ") % (");
                rc_divisor(g, b, n->b, n, ot);
                bputs(b, ")))");
            }
            break;
        default: {
            static const char *const syms[OP_COUNT] = {"+", "-", "*", "/", "%", "<<", ">>", "<", "<=", ">", ">=",
                                                       "==", "!=", "&", "^", "|", "&&", "||"};
            bprintf(b, "((%s)((", TY[t].ctype);
            rc_as(g, b, n->a, ot);
            bprintf(b, ") %s (", syms[n->op]);
            rc_as(g, b, n->b, ot);
            bputs(b, ")))");
            break;
        }
        }
        break;
    }
    case N_TERN:
        bprintf(b, "((%s)(", TY[t].ctype);
        rc_truth(g, b, n->c);
        bputs(b, " ? ");
        rc_as(g, b, n->a, t);
        bputs(b, " : ");
        rc_as(g, b, n->b, t);
        bputs(b, "))");
        break;
    case N_CALL: {
        /* only after anf(): every argument is call-free or a temporary, so
         * C's unspecified argument order cannot matter */
        const Fn *f = &g->fns[n->fn];
        bprintf(b, "f_%s(", f->name);
        if (f->np > 0) rc_as(g, b, n->a, f->ty);
        if (f->np > 1) {
            bputs(b, ", ");
            rc_as(g, b, n->b, f->ty);
        }
        bputc(b, ')');
        break;
    }
    case N_TEMP:
        bprintf(b, "t%d", n->var);
        break;
    case N_F2I:
        bprintf(b, "((%s)%s(", TY[t].ctype, TY[t].sgn ? "f2s" : "f2u");
        rc_f(g, b, n->a);
        bprintf(b, ", %u))", TY[t].bits);
        break;
    case N_FCMP: {
        static const char *const cmp[] = {"<", "<=", ">", ">=", "==", "!="};
        bputs(b, "((bool)(");
        rc_f(g, b, n->a);
        bprintf(b, " %s ", cmp[n->op - OP_LT]);
        rc_f(g, b, n->b);
        bputs(b, "))");
        break;
    }
    case N_FVAR:
    case N_FLIT:
    case N_FILIT:
    case N_FBIN:
    case N_FNEG:
    case N_FCAST:
    case N_FCVT:
    case N_FICAST:
    case N_ITERN:
    case N_FCALL:
        rc_f(g, b, n);
        break;
    }
}

/* A float value of type t as a C constant: the exact value in hex. */
static void rc_fconst(Buf *b, Ty t, double v) {
    if (t == T_F32) bprintf(b, "((float)%a)", v);
    else bprintf(b, "(%a)", v);
}

/* A float expression as C, one IEEE operation per C operator at the node's
 * type (float or double: FLT_EVAL_METHOD is 0 on both targets; the oracle
 * is compiled with -ffp-contract=off, so nothing is fused). Untyped
 * constants were materialised: every leaf and operation has its type. */
/* An untyped integer tree as a C int64_t expression with C's own operators
 * (C99 / truncates and % takes the dividend's sign; << through uint64_t;
 * >> as floor division written out, never C's implementation-defined
 * shift of a negative value; & | ^ ~ on int64_t's two's complement; an
 * N_ITERN as C's ?:). Values stay within 2^40 by construction. */
static void rc_i(Gen *g, Buf *b, const Node *n) {
    switch (n->k) {
    case N_FILIT: bprintf(b, "((int64_t)%s%" PRIu64 ")", n->neg ? "-" : "", n->mag); break;
    case N_ITERN:
        bputs(b, "(");
        rc_truth(g, b, n->c);
        bputs(b, " ? ");
        rc_i(g, b, n->a);
        bputs(b, " : ");
        rc_i(g, b, n->b);
        bputs(b, ")");
        break;
    case N_FNEG:
        bputs(b, n->op == U_BITNOT ? "(~" : "(-");
        rc_i(g, b, n->a);
        bputs(b, ")");
        break;
    case N_FBIN:
        if (n->op == OP_SHL) {
            bputs(b, "((int64_t)((uint64_t)");
            rc_i(g, b, n->a);
            bputs(b, " << ");
            rc_i(g, b, n->b);
            bputs(b, "))");
        } else if (n->op == OP_SHR) {
            bputs(b, "shr_floor(");
            rc_i(g, b, n->a);
            bputs(b, ", ");
            rc_i(g, b, n->b);
            bputs(b, ")");
        } else {
            static const char *const syms[OP_COUNT] = {"+", "-", "*", "/", "%", "<<", ">>", "<", "<=", ">", ">=",
                                                       "==", "!=", "&", "^", "|", "&&", "||"};
            if (n->op > OP_MOD && !op_is_bitwise(n->op)) die("internal: integer tree operator %d", n->op);
            bputs(b, "(");
            rc_i(g, b, n->a);
            bprintf(b, " %s ", syms[n->op]);
            rc_i(g, b, n->b);
            bputs(b, ")");
        }
        break;
    default: die("internal: rc_i of node kind %d", (int)n->k);
    }
}

/* A BIG untyped integer tree as a w128 expression: two's complement 128-bit
 * arithmetic written out in the oracle's prelude (wrapping operations, a
 * long division, an arithmetic shift through ~), a third implementation
 * beside the generator's sign and magnitude and the compiler's I128. The
 * generator keeps every value within 2^125, so nothing wraps. */
static void rc_w(Gen *g, Buf *b, const Node *n) {
    switch (n->k) {
    case N_FILIT: bprintf(b, "w_lit(%d, UINT64_C(%" PRIu64 "))", n->neg ? 1 : 0, n->mag); break;
    case N_ITERN:
        bputs(b, "(");
        rc_truth(g, b, n->c);
        bputs(b, " ? ");
        rc_w(g, b, n->a);
        bputs(b, " : ");
        rc_w(g, b, n->b);
        bputs(b, ")");
        break;
    case N_FNEG:
        bputs(b, n->op == U_BITNOT ? "w_not(" : "w_neg(");
        rc_w(g, b, n->a);
        bputs(b, ")");
        break;
    case N_FBIN: {
        static const char *const fn[OP_COUNT] = {"w_add", "w_sub", "w_mul", "w_div", "w_mod", "w_shl", "w_sar",
                                                 NULL, NULL, NULL, NULL, NULL, NULL, "w_and", "w_xor", "w_or"};
        if (!fn[n->op]) die("internal: integer tree operator %d", n->op);
        bprintf(b, "%s(", fn[n->op]);
        rc_w(g, b, n->a);
        bputs(b, ", ");
        rc_w(g, b, n->b);
        bputs(b, ")");
        break;
    }
    default: die("internal: rc_w of node kind %d", (int)n->k);
    }
}

static void rc_f(Gen *g, Buf *b, const Node *n) {
    static const char *const ar[] = {"+", "-", "*", "/"};
    const char *ct = ty_ctype(n->ty);
    if (n->itree && n->big) {
        /* exact 128-bit integer arithmetic, then one correctly rounded
         * conversion */
        bputs(b, n->ty == T_F32 ? "w2f(" : "w2d(");
        rc_w(g, b, n);
        bputs(b, ")");
        return;
    }
    if (n->itree) {
        /* integer arithmetic, then one C int64_t -> float conversion */
        bputs(b, n->ty == T_F32 ? "cvt_s32(" : "cvt_s(");
        rc_i(g, b, n);
        bputs(b, ")");
        return;
    }
    if (n->uf) die("internal: an untyped float tree reached the oracle");
    switch (n->k) {
    case N_TEMP: bprintf(b, "t%d", n->var); break;
    case N_FVAR: bprintf(b, "fv_%s", g->fvars[n->var].name); break;
    case N_FLIT: rc_fconst(b, n->ty, n->ty == T_F32 ? n->fval32 : n->fval); break;
    case N_FNEG:
        bprintf(b, "((%s)-", ct);
        rc_f(g, b, n->a);
        bputs(b, ")");
        break;
    case N_FCAST:
        bprintf(b, "%s%s(", n->a->ty != T_BOOL && TY[n->a->ty].sgn ? "cvt_s" : "cvt_u", n->ty == T_F32 ? "32" : "");
        rc(g, b, n->a);
        bputs(b, ")");
        break;
    case N_FCVT:
        bputs(b, n->ty == T_F32 ? "d2f(" : "((double)");
        rc_f(g, b, n->a);
        bputs(b, ")");
        break;
    case N_FICAST:
        rc_f(g, b, n->a); /* the itree, materialised at the cast's type */
        break;
    case N_FCALL: {
        /* only after anf(): the arguments are call-free or temporaries */
        const Fn *f = &g->fns[n->fn];
        bprintf(b, "f_%s(", f->name);
        if (f->np > 0) rc_f(g, b, n->a);
        if (f->np > 1) {
            bputs(b, ", ");
            rc_f(g, b, n->b);
        }
        bputc(b, ')');
        break;
    }
    case N_FBIN:
        bprintf(b, "((%s)(", ct);
        rc_f(g, b, n->a);
        bprintf(b, " %s ", ar[n->op]);
        rc_f(g, b, n->b);
        bputs(b, "))");
        break;
    default: die("internal: rc_f of node kind %d", (int)n->k);
    }
}

/* ---- explicit sequencing (M3 calls) ---------------------------------------- */

/* Does evaluating n call a helper or read the global gc (whose value a
 * helper may change)? Such subtrees are sequenced by anf(); the rest reads
 * only locals and constants, which no helper writes, so it may stay inline
 * and be evaluated at any point of its statement. */
static bool impure(const Gen *g, const Node *n) {
    if (!n) return false;
    switch (n->k) {
    case N_CALL:
    case N_FCALL: return true;
    case N_VAR: return g->vars[n->var].global;
    case N_TEMP: return false;
    default: return impure(g, n->a) || impure(g, n->b) || impure(g, n->c);
    }
}

static Node *temp_node(Gen *g, Ty t) {
    Node *n = nn(g, N_TEMP, t);
    n->var = (int)g->ntemp++;
    return n;
}

static Node *copy_node(Gen *g, const Node *n) {
    Node *c = galloc(g, sizeof *c);
    *c = *n;
    return c;
}

/* `T tN = <n>;` (n's children already sequenced); returns tN. */
static Node *temp_of(Gen *g, Buf *b, const Node *n) {
    Node *t = temp_node(g, n->ty);
    bprintf(b, "%s t%d = ", ty_ctype(n->ty), t->var);
    rc(g, b, n);
    bputs(b, ";\n");
    return t;
}

/* Emit into b the statements that evaluate n strictly left to right and
 * return a call-free node with its value: n itself when it is pure, else a
 * temporary. && / || / ternaries become if statements, so only the side
 * that runs has its calls executed. */
static Node *anf(Gen *g, Buf *b, const Node *n) {
    Node *c, *t;
    if (!impure(g, n)) return (Node *)n;
    switch (n->k) {
    case N_VAR:
        return temp_of(g, b, n);
    case N_CALL:
        c = copy_node(g, n);
        if (c->a) c->a = anf(g, b, n->a);
        if (c->b) c->b = anf(g, b, n->b);
        return temp_of(g, b, c);
    case N_BIN:
        if (n->op == OP_LAND || n->op == OP_LOR) {
            Node *x = anf(g, b, n->a), *y;
            t = temp_node(g, T_BOOL);
            bprintf(b, "bool t%d = ", t->var);
            rc_truth(g, b, x);
            bprintf(b, ";\nif (%st%d) {\n", n->op == OP_LAND ? "" : "!", t->var);
            y = anf(g, b, n->b);
            bprintf(b, "t%d = ", t->var);
            rc_truth(g, b, y);
            bputs(b, ";\n}\n");
            return t;
        }
        c = copy_node(g, n);
        c->a = anf(g, b, n->a);
        c->b = anf(g, b, n->b);
        return temp_of(g, b, c);
    case N_TERN: {
        Node *x = anf(g, b, n->c), *y;
        t = temp_node(g, n->ty);
        bprintf(b, "%s t%d;\nif (", TY[n->ty].ctype, t->var);
        rc_truth(g, b, x);
        bputs(b, ") {\n");
        y = anf(g, b, n->a);
        bprintf(b, "t%d = ", t->var);
        rc_as(g, b, y, n->ty);
        bputs(b, ";\n} else {\n");
        y = anf(g, b, n->b);
        bprintf(b, "t%d = ", t->var);
        rc_as(g, b, y, n->ty);
        bputs(b, ";\n}\n");
        return t;
    }
    case N_UN:
    case N_CAST:
        c = copy_node(g, n);
        c->a = anf(g, b, n->a);
        return temp_of(g, b, c);
    case N_FCALL:
    case N_FBIN:
    case N_FNEG:
    case N_FCAST:
    case N_FCVT:
    case N_FICAST:
    case N_F2I:
    case N_FCMP:
        /* no short-circuit: operands (arguments) left to right */
        c = copy_node(g, n);
        if (n->a) c->a = anf(g, b, n->a);
        if (n->b) c->b = anf(g, b, n->b);
        return temp_of(g, b, c);
    default:
        die("internal: anf of node kind %d", (int)n->k);
        return NULL;
    }
}

static void rc_block(Gen *g, Buf *b, const Block *blk, int depth);

static void rc_stmt(Gen *g, Buf *b, const Stmt *s, int depth) {
    size_t i;
    const Var *v = &g->vars[s->var];
    indent(b, depth + 1);
    switch (s->k) {
    case S_PRINT: {
        const char *f = s->stream == 2 ? "stderr" : "stdout";
        bputs(b, "{ ");
        for (i = 0; i < s->nargs; i++) {
            const Node *e = s->args[i].e;
            if (s->args[i].label) {
                bprintf(b, "fputs(\"%s\", %s); ", s->args[i].label, f);
                continue;
            }
            e = anf(g, b, e);
            bprintf(b, "%s(%s, ", e->ty == T_F64 ? "pr_f" : e->ty == T_F32 ? "pr_f32" : e->ty == T_BOOL ? "pr_b" : TY[e->ty].sgn ? "pr_s" : "pr_u", f);
            rc(g, b, e);
            bputs(b, "); ");
        }
        if (s->stream != 1) bprintf(b, "fputc('\\n', %s); ", f);
        bputs(b, "}\n");
        break;
    }
    case S_ASSIGN:
    case S_COMPOUND:
    case S_INC:
    case S_DEC:
        /* a compound target that is the global gc is read (sequenced) before
         * the right-hand side's calls: load, rhs, store (§4.2) */
        bputs(b, "{ ");
        {
            const Node *e = anf(g, b, s->e);
            bprintf(b, "v_%s = ", v->name);
            rc_as(g, b, e, v->ty);
        }
        bputs(b, "; }\n");
        break;
    case S_CHAIN: {
        const Node *e;
        bprintf(b, "{ %s acc;\n", TY[v->ty].ctype);
        e = anf(g, b, s->e);
        bputs(b, "acc = ");
        rc_as(g, b, e, v->ty);
        bputs(b, ";\n");
        for (i = 0; i < s->nsteps; i++) {
            indent(b, depth + 2);
            e = anf(g, b, s->steps[i]);
            bputs(b, "acc = ");
            rc_as(g, b, e, v->ty);
            bputs(b, ";\n");
        }
        indent(b, depth + 2);
        bprintf(b, "v_%s = acc; }\n", v->name);
        break;
    }
    case S_IF:
        /* else-if conditions are sequenced inside the else branch, so a
         * condition's calls run only when it is reached */
        bputs(b, "{\n");
        for (i = 0; i < s->narms; i++) {
            const Node *c = anf(g, b, s->conds[i]);
            bputs(b, "if (");
            rc_truth(g, b, c);
            bputs(b, ") {\n");
            rc_block(g, b, &s->bodies[i], depth + 1);
            indent(b, depth + 1);
            bputs(b, "} else {\n");
        }
        if (s->has_else) rc_block(g, b, &s->els, depth + 1);
        for (i = 0; i < s->narms; i++) bputc(b, '}');
        bputs(b, "\n}\n");
        break;
    case S_WHILE: {
        const Node *c;
        b->n -= (size_t)(depth + 1) * 4;
        b->d[b->n] = '\0';
        rc_stmt(g, b, s->reset, depth);
        indent(b, depth + 1);
        bputs(b, "for (;;) {\n");
        c = anf(g, b, s->e);
        bputs(b, "if (!");
        rc_truth(g, b, c);
        bputs(b, ") break;\n");
        rc_block(g, b, &s->body, depth + 1);
        indent(b, depth + 1);
        bputs(b, "}\n");
        break;
    }
    case S_COMMENT:
        bprintf(b, "/* %s */\n", s->text);
        break;
    case S_CALL:
        bputs(b, "{\n");
        if (s->e->ty == T_COUNT) {
            bprintf(b, "f_%s();\n", g->fns[s->e->fn].name);
        } else {
            const Node *t = anf(g, b, s->e);
            if (s->mars) {
                bprintf(b, "v_%s = ", v->name);
                rc_as(g, b, t, v->ty);
                bputs(b, ";\n");
            } else {
                bputs(b, "(void)");
                rc(g, b, t);
                bputs(b, ";\n");
            }
        }
        bputs(b, "}\n");
        break;
    case S_TRACE:
        bputs(b, "{ fputs(\"trace \", stdout); pr_u(stdout, g_trace); fputs(\" gc \", stdout); "
                 "pr_s(stdout, v_gc); fputc('\\n', stdout); }\n");
        break;
    case S_FASSIGN: {
        const Node *e;
        bputs(b, "{ ");
        e = anf(g, b, s->e);
        bprintf(b, "fv_%s = ", g->fvars[s->var].name);
        rc_f(g, b, e);
        bputs(b, "; }\n");
        break;
    }
    }
}

static void rc_block(Gen *g, Buf *b, const Block *blk, int depth) {
    size_t i;
    for (i = 0; i < blk->n; i++) rc_stmt(g, b, blk->v[i], depth);
}

static void rc_program(Gen *g, Buf *b, unsigned index) {
    int i;
    bprintf(b, "/* gen_expr seed %" PRIu64 " program %u */\n", g->o->seed, index);
    bputs(b, ORACLE_PRELUDE);
    bputs(b, ORACLE_PRELUDE_FLOAT);
    bputs(b, ORACLE_PRELUDE_W128);
    bputs(b, "static const char PANIC_MSG[] = \"");
    if (g->panic_node) {
        const char *q;
        bprintf(b, "WHAT THE FUCK DID I DO WRONG: %s (", g->panic_node->op == OP_DIV ? "HE HAD TO SPLIT BY ZERO" : "I LET HIM GO BY ZERO");
        for (q = g->path; *q; q++) {
            if (*q == '"' || *q == '\\') bputc(b, '\\');
            bputc(b, *q);
        }
        bprintf(b, ":%u:%u)\\n", g->panic_line, g->panic_col);
    }
    bputs(b, "\";\n");
    bputs(b, "static uint64_t pz(uint64_t x) {\n"
             "    if (x == 0) { fflush(stdout); fputs(PANIC_MSG, stderr); fflush(stderr); exit(1); }\n"
             "    return x;\n}\n");
    if (g->calls) {
        /* M3: the globals and the helpers, written independently of the
         * ArnoldC text (trace = trace * 31 + K, wrapping in uint64_t) */
        bputs(b, "static uint64_t g_trace;\n");
        bprintf(b, "static int64_t v_gc = %" PRId64 "LL;\n", (int64_t)(g->gc_base * g->gc_mul));
        for (i = 0; i < g->nfns; i++) {
            const Fn *f = &g->fns[i];
            const char *ct = f->k == F_TICK ? "void" : ty_ctype(f->ty);
            bprintf(b, "static %s f_%s(", ct, f->name);
            if (f->np == 0) bputs(b, "void");
            if (f->np > 0) bprintf(b, "%s v", ct);
            if (f->np > 1) bprintf(b, ", %s w", ct);
            bprintf(b, ") {\n    g_trace = g_trace * 31u + %uu;\n", f->id);
            if (f->k == F_BUMP) bprintf(b, "    v_gc = v_gc + %u;\n", f->id);
            switch (f->k) {
            case F_ID:
            case F_BUMP: bputs(b, "    return v;\n"); break;
            case F_PEEK: bprintf(b, "    return (%s)(v + (%s)v_gc);\n", ct, ct); break;
            case F_SUB:
                if (f->ty == T_BOOL) bputs(b, "    return (bool)(v ^ w);\n");
                else bprintf(b, "    return (%s)(v - w);\n", ct);
                break;
            case F_GCNOW: bputs(b, "    return v_gc;\n"); break;
            case F_TICK: break;
            }
            bputs(b, "}\n");
        }
    }
    bputs(b, "int main(void) {\n");
    for (i = 0; i < g->nvars; i++) {
        const Var *v = &g->vars[i];
        if (v->global) continue;
        if (v->infer) {
            const Node *e = anf(g, b, v->init_e);
            bprintf(b, "    %s v_%s = ", TY[v->ty].ctype, v->name);
            rc_as(g, b, e, v->ty);
            bputs(b, ";\n");
            continue;
        }
        bprintf(b, "    %s v_%s = ", TY[v->ty].ctype, v->name);
        if (v->ty == T_BOOL) {
            bputs(b, v->init ? "true" : "false");
        } else {
            rc_lit(b, v->ty, v->init);
        }
        bputs(b, ";\n");
    }
    for (i = 0; i < g->nvars; i++)
        if (!g->vars[i].global) bprintf(b, "    (void)v_%s;\n", g->vars[i].name);
    for (i = 0; i < (g->floats ? g->nfv : 0); i++)
        bprintf(b, "    %s fv_%s = %a; (void)fv_%s;\n", ty_ctype(g->fvars[i].ty), g->fvars[i].name, g->fvars[i].init,
                g->fvars[i].name);
    rc_block(g, b, &g->top, 0);
    bputs(b, "    return 0;\n}\n");
}

/* ------------------------------------------------------------------------ */
/* One program                                                              */
/* ------------------------------------------------------------------------ */

/* The deliberate division by zero that ends a quarter of the programs (unless
 * --no-panics): `GET TO THE CHOPPER v HERE IS MY INVITATION a / (z - z)`, an
 * assignment, so nothing is printed by the statement itself. */
/* ======================================================================== */
/* M4: ASSIGNMENT-ORDER PROGRAMS (--assign)                                 */
/* ======================================================================== */
/* REWRITE_PLAN §4.2 / §8 M4 exit, M4 decision (n): an assignment evaluates
 * its target's ADDRESS first (the base, then each index left to right,
 * dereferenced pointers read at their position), then the right-hand side,
 * then stores; a compound assignment loads through the address before the
 * right-hand side; ++ / -- load and store once; GET YOUR ASS TO MARS
 * computes the target address before the call's arguments; a legacy chain
 * computes the address before its first operand.
 *
 * Every program works on i32 storage: the global ga: [8]i32, the global
 * gm: [4][8]i32 (four rows), main's local la: [8]i32; pointers gp (global)
 * and lp (local) into them, slices gs (global) and ls (local) viewing them,
 * gpp: **i32 = &gp, gpa: *[8]i32 = &ga, index variables gi, gj (global)
 * and li (local), and a call counter cnt. Helper functions take a call-site
 * id K first and record it, AFTER their arguments are evaluated, as
 * trace = trace * TRACE_MUL + K:
 *   ix(K, v) i64 -> v            seti(K, v) i64 -> gi = v, v
 *   tick(K) i64 -> ++cnt % 4     vi(K, v) i32 -> v
 *   wr(K, a, v) i32 -> ga[a] = v, v      wrm(K, r, c, v) i32 -> gm[r][c] = v, v
 *   sets(K, r, o) i32 -> gs = gm[r][o:], o
 *   pga(K, a) *i32 -> &ga[a]     pgm(K, r, c) *i32 -> &gm[r][c]
 *   setp(K, r, c) *i32 -> gp = &gm[r][c], gp
 *   sl(K, r, o) []i32 -> gm[r][o:]       say(K, v) i32 -> prints "say K", v
 * Index expressions (literals 0..3, gi gj li, ix / seti / tick calls,
 * (a + b) % 4, casts to u8, (value & 3)) always lie in [0, 4); pointers
 * point at element 0..3 of an array and slices start at element 0..3 with
 * at least 4 elements, so every generated access is in bounds by
 * construction. The targets are every place form: ga[i], gm[i][j], la[i],
 * gs[i], ls[i], *gp, *lp, gp[i], lp[i], (*gpa)[i], **gpp, (*gpp)[i],
 * *pga(K, i), *pgm(K, i, j), pgm(K, i, j)[k], *setp(K, i, j),
 * sl(K, i, j)[k], *(gp + i) - with calls that change gi, gp, gs and the
 * arrays inside their own index expressions and inside the right-hand
 * side, so evaluating in any other order changes the result. Statement
 * forms: one-line assignment, compound assignment with every operator
 * (divisors `(v & 7) | 1`, shift counts `v & 31`), IT'S TURBO TIME /
 * HE'LL LIVE, GET YOUR ASS TO MARS + DO IT NOW f(...), legacy chains, and
 * statements repointing gi / gj / li, gp / lp and gs / ls. After every
 * statement the program prints the trace, a checksum of all storage
 * (ck(&la)), the index variables and cnt, and at the end the contents of
 * every array (dump(&la)).
 * DELIBERATE PANICS (unless --no-panics): a fifth of the programs end with
 * an assignment whose target index is out of range (ix(K, 8)) and whose
 * right-hand side is say(K, 1): under the default -O0 (--checked) the
 * target's bounds check fires when its address is computed, so the program
 * must print `WHAT THE FUCK DID I DO WRONG: index out of bounds: index 8,
 * length N (FILE:LINE:COL)` at the target's `[` and never "say".
 * The C ORACLE is explicitly sequenced: every subexpression is its own
 * temporary in evaluation order, the address of a target is a pointer
 * temporary taken before the right-hand side, so it relies on no
 * unspecified C evaluation order; it shares no code with the compiler or
 * its runtime (its own panic text, bounds checks and wrapping arithmetic
 * through uint32_t). The generator's interpreter below (asg_*) is the third
 * model.
 * M5 (M5 decisions (f), (h), (m)): a record type View {tag: u8, n: i32, p:
 * *i32, s: []i32, row: *[8]i32, next: *View} (declared after its uses) and a
 * global gv: [4]View whose pointer, slice and pointer-to-array fields point
 * into gm (gvp: *View = &gv[0]; next links the views in a ring), set up at
 * the start of main with composite literals. New places: gv[i].n,
 * pv(K, i).n (pv returns &gv[i]), gv[i].p[j], *gv[i].p, gv[i].s[j],
 * (*gv[i].row)[j], gv[i].next.p[j] and gvp.s[j] - each base field (and each
 * `.next`) read at its position, BEFORE the next index runs; a new value
 * call setv(K, i, r, o) -> o repoints gv[i]'s p, s and row into gm[r] at o,
 * so an index that calls it observes the order; and a statement copying a
 * whole record (gv[i] = gv[j], gv[i] = *pv(K, j), *pv(K, i) = gv[j]: the
 * target address first). The deliberate panics include gv[ix(K, 8)].n
 * (length 4), gv[i].s[ix(K, 8)] and (*gv[i].row)[ix(K, 8)]; the checksum
 * and the final dump include every gv[i].n. */

#define A_NARR 7 /* ga, gm[0..3], la; M5: gv[0..3].n in row 6 (A_GVN) */
#define A_LEN 8
#define A_GA 0
#define A_LA 5
#define A_GVN 6 /* M5: mem[A_GVN][0..3] is gv[0..3].n */
#define A_NVIEW 4
#define A_PRINT_MARK '\x01'

typedef enum AK {
    AX_LIT, AX_GI, AX_GJ, AX_LI, AX_IX, AX_SETI, AX_TICK, AX_SUM, AX_U8, AX_MASK,
    AV_LIT, AV_READ, AV_VI, AV_WR, AV_WRM, AV_SETS, AV_BIN, AV_SAY,
    AV_SETV /* M5 */
} AK;

typedef enum PK {
    P_GA, P_GM, P_LA, P_GS, P_LS, P_DGP, P_DLP, P_GPI, P_LPI, P_GPA, P_DDGPP, P_GPPI,
    P_DPGA, P_DPGM, P_PGMI, P_DSETP, P_SLI, P_DGPADD,
    /* M5: record fields (see "M5" in the block comment above) */
    P_VN, P_PVN, P_VPI, P_DVP, P_VSI, P_VROW, P_VNEXT, P_GVPS,
    P_COUNT
} PK;

typedef struct AN AN;
typedef struct APl {
    PK k;
    int id;            /* call-site id of the call inside the place */
    AN *i1, *i2, *i3;  /* operands in evaluation order */
    bool phrase;       /* OPEN YOUR MIND / GET UP instead of * / + */
    bool panic;        /* the last index is the deliberate out-of-range one */
} APl;

struct AN {
    AK k;
    int id;
    int64_t lit;
    int op;            /* AV_BIN: 0 + 1 - 2 * 3 ^ 4 & 5 | */
    bool phrase;
    AN *a, *b, *c;
    APl *pl;
};

typedef enum ASK { AS_ASSIGN, AS_COMPOUND, AS_INC, AS_DEC, AS_MARS, AS_CHAIN, AS_SETIDX, AS_SETPTR, AS_SETSLICE,
                   AS_SETVIEW /* M5: a whole record copied */ } ASK;

#define A_MAX_STEPS 4
typedef struct AStmt {
    ASK k;
    APl *pl;
    int cop;           /* compound: 0 + 1 - 2 * 3 / 4 % 5 & 6 | 7 ^ 8 << 9 >> */
    bool phrase;
    AN *rhs;           /* assign / compound / setidx / mars call */
    int nsteps;        /* chain: steps[0] is HERE IS MY INVITATION */
    int sop[A_MAX_STEPS + 1];
    AN *steps[A_MAX_STEPS + 1];
    int var;           /* setidx: 0 gi 1 gj 2 li; setptr: 0 gp 1 lp; setslice: 0 gs 1 ls */
    int form;          /* setptr: 0 &ARR[i] 1 S.ptr 2 pga(K, i); setslice: 0 ARR 1 ARR[i:] 2 ARR[:i + 4] */
    int arr;           /* 0 ga, 1 gm[row], 2 la (setptr / setslice); S for form 1: 0 gs 1 ls */
    AN *row, *ix;
    int id;
} AStmt;

typedef struct APtr { int arr, off; } APtr;
typedef struct ASl { int arr, off, len; } ASl;

/* M5: one View record of gv (its n field lives in mem[A_GVN]) */
typedef struct AView {
    APtr p;            /* View.p: *i32 */
    ASl s;             /* View.s: []i32 */
    int row;           /* View.row: *[8]i32, the storage row (a gm row) */
    int next;          /* View.next: *View, an index into gv */
} AView;

typedef struct AState {
    int32_t mem[A_NARR][A_LEN];
    AView gv[A_NVIEW]; /* M5 */
    APtr gp, lp;
    ASl gs, ls;
    int64_t gi, gj, li, cnt;
    uint64_t trace;
} AState;

typedef struct AG {
    Rng rng;
    const Opts *o;
    const char *path;
    AState st, init;
    int nid;
    AStmt **stmts;
    int n, cap;
    Buf out, err;
    bool panicked;
    int64_t panic_idx;
    int panic_len;
    unsigned panic_line, panic_col;
    unsigned ntemp;
    void **blocks;
    size_t nblocks;
} AG;

static void *aalloc(AG *g, size_t n) {
    void *p = xmalloc(n);
    memset(p, 0, n);
    g->blocks = xrealloc(g->blocks, (g->nblocks + 1) * sizeof *g->blocks);
    g->blocks[g->nblocks++] = p;
    return p;
}

static void afree(AG *g) {
    size_t i;
    for (i = 0; i < g->nblocks; i++) free(g->blocks[i]);
    free(g->blocks);
    free(g->stmts);
    bfree(&g->out);
    bfree(&g->err);
}

static AN *an(AG *g, AK k) {
    AN *n = aalloc(g, sizeof *n);
    n->k = k;
    n->phrase = pct(&g->rng, 50);
    return n;
}

/* ---- generation ---------------------------------------------------------- */

static AN *agen_val(AG *g, int depth);

static AN *agen_ix(AG *g, int depth) {
    unsigned r = below(&g->rng, depth > 0 ? 100 : 40);
    AN *n;
    if (r < 18) {
        n = an(g, AX_LIT);
        n->lit = below(&g->rng, 4);
    } else if (r < 26) {
        n = an(g, AX_GI);
    } else if (r < 32) {
        n = an(g, AX_GJ);
    } else if (r < 40) {
        n = an(g, AX_LI);
    } else if (r < 54) {
        n = an(g, AX_IX);
        n->id = ++g->nid;
        n->a = agen_ix(g, depth - 1);
    } else if (r < 66) {
        n = an(g, AX_SETI);
        n->id = ++g->nid;
        n->a = agen_ix(g, depth - 1);
    } else if (r < 76) {
        n = an(g, AX_TICK);
        n->id = ++g->nid;
    } else if (r < 86) {
        n = an(g, AX_SUM);
        n->a = agen_ix(g, depth - 1);
        n->b = agen_ix(g, depth - 1);
    } else if (r < 92) {
        n = an(g, AX_U8);
        n->a = agen_ix(g, depth - 1);
    } else {
        n = an(g, AX_MASK);
        n->a = agen_val(g, depth - 1);
    }
    return n;
}

static APl *agen_place(AG *g, int depth, bool for_panic) {
    APl *p = aalloc(g, sizeof *p);
    static const PK panic_kinds[] = {P_GA, P_GM, P_LA, P_GS, P_LS, P_GPA, P_SLI, P_VN, P_VSI, P_VROW};
    p->k = for_panic ? panic_kinds[below(&g->rng, COUNT_OF(panic_kinds))] : (PK)below(&g->rng, P_COUNT);
    p->phrase = pct(&g->rng, 50);
    switch (p->k) {
    case P_GA: case P_LA: case P_GS: case P_LS: case P_GPI: case P_LPI: case P_GPA: case P_GPPI: case P_DGPADD:
        p->i1 = agen_ix(g, depth);
        break;
    case P_GM:
        p->i1 = agen_ix(g, depth);
        p->i2 = agen_ix(g, depth);
        break;
    case P_DPGA:
        p->id = ++g->nid;
        p->i1 = agen_ix(g, depth);
        break;
    case P_DPGM: case P_DSETP:
        p->id = ++g->nid;
        p->i1 = agen_ix(g, depth);
        p->i2 = agen_ix(g, depth);
        break;
    case P_PGMI: case P_SLI:
        p->id = ++g->nid;
        p->i1 = agen_ix(g, depth);
        p->i2 = agen_ix(g, depth);
        p->i3 = agen_ix(g, depth);
        break;
    case P_DGP: case P_DLP: case P_DDGPP: case P_COUNT:
        break;
    /* M5 */
    case P_VN: case P_DVP: case P_GVPS:
        p->i1 = agen_ix(g, depth);
        break;
    case P_PVN:
        p->id = ++g->nid;
        p->i1 = agen_ix(g, depth);
        break;
    case P_VPI: case P_VSI: case P_VROW: case P_VNEXT:
        p->i1 = agen_ix(g, depth);
        p->i2 = agen_ix(g, depth);
        break;
    }
    if (for_panic) {
        /* the last index becomes ix(K, 8): out of range for every length here */
        AN *bad = an(g, AX_IX), **last;
        bad->id = ++g->nid;
        bad->a = an(g, AX_LIT);
        bad->a->lit = 8;
        last = p->k == P_GM || p->k == P_VSI || p->k == P_VROW ? &p->i2 : p->k == P_SLI ? &p->i3 : &p->i1;
        *last = bad;
        p->panic = true;
    }
    return p;
}

static AN *agen_val(AG *g, int depth) {
    unsigned r = below(&g->rng, depth > 0 ? 100 : 45);
    AN *n;
    if (r < 20) {
        n = an(g, AV_LIT);
        n->lit = (int64_t)below(&g->rng, 201) - 100;
    } else if (r < 45) {
        n = an(g, AV_READ);
        n->pl = agen_place(g, depth > 0 ? depth - 1 : 0, false);
    } else if (r < 55) {
        n = an(g, AV_VI);
        n->id = ++g->nid;
        n->a = agen_val(g, depth - 1);
    } else if (r < 63) {
        n = an(g, AV_WR);
        n->id = ++g->nid;
        n->a = agen_ix(g, depth - 1);
        n->b = agen_val(g, depth - 1);
    } else if (r < 69) {
        n = an(g, AV_WRM);
        n->id = ++g->nid;
        n->a = agen_ix(g, depth - 1);
        n->b = agen_ix(g, depth - 1);
        n->c = agen_val(g, depth - 1);
    } else if (r < 75) {
        n = an(g, AV_SETS);
        n->id = ++g->nid;
        n->a = agen_ix(g, depth - 1);
        n->b = agen_ix(g, depth - 1);
    } else if (r < 80) {
        n = an(g, AV_SETV); /* M5 */
        n->id = ++g->nid;
        n->a = agen_ix(g, depth - 1);
        n->b = agen_ix(g, depth - 1);
        n->c = agen_ix(g, depth - 1);
    } else {
        n = an(g, AV_BIN);
        n->op = (int)below(&g->rng, 6);
        n->a = agen_val(g, depth - 1);
        n->b = agen_val(g, depth - 1);
    }
    return n;
}

static AN *agen_call(AG *g, int depth) {
    static const AK kinds[] = {AV_VI, AV_WR, AV_WRM, AV_SETS, AV_SETV};
    AN *n = an(g, kinds[below(&g->rng, COUNT_OF(kinds))]);
    n->id = ++g->nid;
    switch (n->k) {
    case AV_VI: n->a = agen_val(g, depth); break;
    case AV_WR: n->a = agen_ix(g, depth); n->b = agen_val(g, depth); break;
    case AV_WRM: n->a = agen_ix(g, depth); n->b = agen_ix(g, depth); n->c = agen_val(g, depth); break;
    case AV_SETV: n->a = agen_ix(g, depth); n->b = agen_ix(g, depth); n->c = agen_ix(g, depth); break;
    default: n->a = agen_ix(g, depth); n->b = agen_ix(g, depth); break;
    }
    return n;
}

static AStmt *agen_stmt(AG *g) {
    AStmt *s = aalloc(g, sizeof *s);
    unsigned r = below(&g->rng, 100);
    int d = 1 + (int)below(&g->rng, 2);
    s->phrase = pct(&g->rng, 50);
    if (r < 24) {
        s->k = AS_ASSIGN;
    } else if (r < 50) {
        s->k = AS_COMPOUND;
        s->cop = (int)below(&g->rng, 10);
    } else if (r < 55) {
        s->k = AS_INC;
    } else if (r < 60) {
        s->k = AS_DEC;
    } else if (r < 74) {
        s->k = AS_MARS;
    } else if (r < 82) {
        s->k = AS_CHAIN;
    } else if (r < 87) {
        s->k = AS_SETIDX;
    } else if (r < 94) {
        s->k = AS_SETPTR;
    } else if (r < 97) {
        s->k = AS_SETSLICE;
    } else {
        s->k = AS_SETVIEW; /* M5 */
    }
    switch (s->k) {
    case AS_ASSIGN: case AS_COMPOUND:
        s->pl = agen_place(g, d, false);
        s->rhs = agen_val(g, d);
        break;
    case AS_INC: case AS_DEC:
        s->pl = agen_place(g, d, false);
        break;
    case AS_MARS:
        s->pl = agen_place(g, d, false);
        s->rhs = agen_call(g, d);
        break;
    case AS_CHAIN: {
        int i;
        s->pl = agen_place(g, d, false);
        s->nsteps = 1 + (int)below(&g->rng, A_MAX_STEPS);
        for (i = 0; i <= s->nsteps; i++) {
            s->sop[i] = (int)below(&g->rng, 3);
            s->steps[i] = agen_val(g, 1);
        }
        break;
    }
    case AS_SETIDX:
        s->var = (int)below(&g->rng, 3);
        s->rhs = agen_ix(g, d);
        break;
    case AS_SETPTR:
        s->var = (int)below(&g->rng, 2);
        s->form = (int)below(&g->rng, 3);
        s->arr = (int)below(&g->rng, s->form == 1 ? 2 : 3);
        if (s->form == 0 && s->arr == 1) s->row = agen_ix(g, d);
        if (s->form != 1) s->ix = agen_ix(g, d);
        if (s->form == 2) s->id = ++g->nid;
        break;
    case AS_SETSLICE:
        s->var = (int)below(&g->rng, 2);
        s->form = (int)below(&g->rng, 3);
        s->arr = (int)below(&g->rng, 3);
        if (s->arr == 1) s->row = agen_ix(g, d);
        if (s->form != 0) s->ix = agen_ix(g, d);
        break;
    case AS_SETVIEW:
        /* form 0: gv[i] = gv[j]; 1: gv[i] = *pv(K, j); 2: *pv(K, i) = gv[j] */
        s->form = (int)below(&g->rng, 3);
        s->row = agen_ix(g, d);
        s->ix = agen_ix(g, d);
        if (s->form) s->id = ++g->nid;
        break;
    }
    return s;
}

/* ---- the interpreter (the generator's own model) ------------------------- */

static void atr(AG *g, int id) { g->st.trace = g->st.trace * 31u + (uint64_t)id; }

static int32_t awrap(int op, int32_t a, int32_t b) {
    uint32_t x = (uint32_t)a, y = (uint32_t)b, r = 0;
    switch (op) {
    case 0: r = x + y; break;
    case 1: r = x - y; break;
    case 2: r = x * y; break;
    case 3: r = x ^ y; break;
    case 4: r = x & y; break;
    default: r = x | y; break;
    }
    return (int32_t)r; /* two's complement, as -fwrapv / every target */
}

static int64_t aeval_ix(AG *g, const AN *n);
static int32_t aeval_val(AG *g, const AN *n);

/* An address: storage, element. Sets g->panicked for an out-of-range index
 * (only the deliberate one can be). */
typedef struct AAddr { int arr, off; } AAddr;

static bool achk(AG *g, const APl *p, int64_t i, int len) {
    if (i >= 0 && i < len) return true;
    if (!p->panic) die("internal: generated index %" PRId64 " out of range %d", i, len);
    g->panicked = true;
    g->panic_idx = i;
    g->panic_len = len;
    return false;
}

static AAddr aaddr(AG *g, const APl *p) {
    AAddr a = {0, 0};
    int64_t i, j, k;
    APtr q;
    ASl s;
    switch (p->k) {
    case P_GA: case P_LA: case P_GPA:
        i = aeval_ix(g, p->i1);
        if (!achk(g, p, i, A_LEN)) return a;
        a.arr = p->k == P_LA ? A_LA : A_GA;
        a.off = (int)i;
        return a;
    case P_GM:
        i = aeval_ix(g, p->i1);
        j = aeval_ix(g, p->i2);
        if (!achk(g, p, j, A_LEN)) return a;
        a.arr = 1 + (int)i;
        a.off = (int)j;
        return a;
    case P_GS: case P_LS:
        s = p->k == P_GS ? g->st.gs : g->st.ls;
        i = aeval_ix(g, p->i1);
        if (!achk(g, p, i, s.len)) return a;
        a.arr = s.arr;
        a.off = s.off + (int)i;
        return a;
    case P_DGP: case P_DDGPP:
        a.arr = g->st.gp.arr;
        a.off = g->st.gp.off;
        return a;
    case P_DLP:
        a.arr = g->st.lp.arr;
        a.off = g->st.lp.off;
        return a;
    case P_GPI: case P_GPPI: case P_DGPADD: case P_LPI:
        q = p->k == P_LPI ? g->st.lp : g->st.gp;
        i = aeval_ix(g, p->i1);
        a.arr = q.arr;
        a.off = q.off + (int)i;
        return a;
    case P_DPGA:
        i = aeval_ix(g, p->i1);
        atr(g, p->id);
        a.arr = A_GA;
        a.off = (int)i;
        return a;
    case P_DPGM: case P_DSETP: case P_PGMI:
        i = aeval_ix(g, p->i1);
        j = aeval_ix(g, p->i2);
        atr(g, p->id);
        a.arr = 1 + (int)i;
        a.off = (int)j;
        if (p->k == P_DSETP) {
            g->st.gp.arr = a.arr;
            g->st.gp.off = a.off;
        }
        if (p->k == P_PGMI) a.off += (int)aeval_ix(g, p->i3);
        return a;
    case P_SLI:
        i = aeval_ix(g, p->i1);
        j = aeval_ix(g, p->i2);
        atr(g, p->id);
        k = aeval_ix(g, p->i3);
        if (!achk(g, p, k, A_LEN - (int)j)) return a;
        a.arr = 1 + (int)i;
        a.off = (int)j + (int)k;
        return a;
    /* M5: record fields. The base (a pointer, slice or pointer-to-array
     * field, a `.next` pointer) is read at its position, before the next
     * index is evaluated. */
    case P_VN: case P_PVN:
        i = aeval_ix(g, p->i1);
        if (p->k == P_PVN) atr(g, p->id);
        else if (!achk(g, p, i, A_NVIEW)) return a;
        a.arr = A_GVN;
        a.off = (int)i;
        return a;
    case P_VPI: case P_DVP: case P_VNEXT:
        i = aeval_ix(g, p->i1);
        if (!achk(g, p, i, A_NVIEW)) return a;
        q = g->st.gv[p->k == P_VNEXT ? g->st.gv[i].next : (int)i].p;
        j = p->k == P_DVP ? 0 : aeval_ix(g, p->i2);
        a.arr = q.arr;
        a.off = q.off + (int)j;
        return a;
    case P_VSI: case P_GVPS:
        i = p->k == P_GVPS ? 0 : aeval_ix(g, p->i1);
        if (!achk(g, p, i, A_NVIEW)) return a;
        s = g->st.gv[i].s;
        j = aeval_ix(g, p->k == P_GVPS ? p->i1 : p->i2);
        if (!achk(g, p, j, s.len)) return a;
        a.arr = s.arr;
        a.off = s.off + (int)j;
        return a;
    case P_VROW:
        i = aeval_ix(g, p->i1);
        if (!achk(g, p, i, A_NVIEW)) return a;
        k = g->st.gv[i].row;
        j = aeval_ix(g, p->i2);
        if (!achk(g, p, j, A_LEN)) return a;
        a.arr = (int)k;
        a.off = (int)j;
        return a;
    case P_COUNT:
        break;
    }
    return a;
}

static int32_t *amem(AG *g, AAddr a) {
    if (a.arr < 0 || a.arr >= A_NARR || a.off < 0 || a.off >= A_LEN) die("internal: address out of storage");
    return &g->st.mem[a.arr][a.off];
}

static int64_t aeval_ix(AG *g, const AN *n) {
    int64_t v;
    switch (n->k) {
    case AX_LIT: return n->lit;
    case AX_GI: return g->st.gi;
    case AX_GJ: return g->st.gj;
    case AX_LI: return g->st.li;
    case AX_IX:
        v = aeval_ix(g, n->a);
        atr(g, n->id);
        return v;
    case AX_SETI:
        v = aeval_ix(g, n->a);
        atr(g, n->id);
        g->st.gi = v;
        return v;
    case AX_TICK:
        atr(g, n->id);
        g->st.cnt++;
        return g->st.cnt % 4;
    case AX_SUM:
        v = aeval_ix(g, n->a);
        return (v + aeval_ix(g, n->b)) % 4;
    case AX_U8: return aeval_ix(g, n->a);
    case AX_MASK: return aeval_val(g, n->a) & 3;
    default: break;
    }
    die("internal: not an index expression");
    return 0;
}

static int32_t aeval_val(AG *g, const AN *n) {
    int32_t v, w;
    int64_t i, j;
    switch (n->k) {
    case AV_LIT: return (int32_t)n->lit;
    case AV_READ: {
        AAddr a = aaddr(g, n->pl);
        return *amem(g, a);
    }
    case AV_VI:
        v = aeval_val(g, n->a);
        atr(g, n->id);
        return v;
    case AV_SAY:
        v = aeval_val(g, n->a);
        atr(g, n->id);
        bprintf(&g->out, "say %d\n", n->id);
        return v;
    case AV_WR:
        i = aeval_ix(g, n->a);
        v = aeval_val(g, n->b);
        atr(g, n->id);
        g->st.mem[A_GA][i] = v;
        return v;
    case AV_WRM:
        i = aeval_ix(g, n->a);
        j = aeval_ix(g, n->b);
        v = aeval_val(g, n->c);
        atr(g, n->id);
        g->st.mem[1 + i][j] = v;
        return v;
    case AV_SETS:
        i = aeval_ix(g, n->a);
        j = aeval_ix(g, n->b);
        atr(g, n->id);
        g->st.gs.arr = 1 + (int)i;
        g->st.gs.off = (int)j;
        g->st.gs.len = A_LEN - (int)j;
        return (int32_t)j;
    case AV_BIN:
        v = aeval_val(g, n->a);
        w = aeval_val(g, n->b);
        return awrap(n->op, v, w);
    case AV_SETV: { /* M5: setv(K, i, r, o) repoints gv[i]'s fields into gm[r] */
        int64_t o;
        AView *vw;
        i = aeval_ix(g, n->a);
        j = aeval_ix(g, n->b);
        o = aeval_ix(g, n->c);
        atr(g, n->id);
        vw = &g->st.gv[i];
        vw->p.arr = 1 + (int)j;
        vw->p.off = (int)o;
        vw->s.arr = 1 + (int)j;
        vw->s.off = (int)o;
        vw->s.len = A_LEN - (int)o;
        vw->row = 1 + (int)j;
        return (int32_t)o;
    }
    default: break;
    }
    die("internal: not a value expression");
    return 0;
}

static int32_t acompound(int cop, int32_t old, int32_t r) {
    int32_t d;
    switch (cop) {
    case 0: return awrap(0, old, r);
    case 1: return awrap(1, old, r);
    case 2: return awrap(2, old, r);
    case 3: d = (r & 7) | 1; return old / d;
    case 4: d = (r & 7) | 1; return old % d;
    case 5: return awrap(4, old, r);
    case 6: return awrap(5, old, r);
    case 7: return awrap(3, old, r);
    case 8: return (int32_t)((uint32_t)old << (r & 31));
    default: return old >= 0 ? old >> (r & 31) : (int32_t)~(~(uint32_t)old >> (r & 31)); /* arithmetic */
    }
}

static uint64_t ack(const AState *st) {
    uint64_t h = 0;
    int i, r;
    for (i = 0; i < A_LEN; i++) {
        h = h * 3u + (uint64_t)(int64_t)st->mem[A_GA][i];
        for (r = 0; r < 4; r++) h = h * 3u + (uint64_t)(int64_t)st->mem[1 + r][i];
        h = h * 3u + (uint64_t)(int64_t)st->mem[A_LA][i];
    }
    for (i = 0; i < A_NVIEW; i++) h = h * 3u + (uint64_t)(int64_t)st->mem[A_GVN][i]; /* M5: gv[i].n */
    return h;
}

/* Execute statement s (number idx); appends its print line unless it
 * panics. */
static void aexec(AG *g, const AStmt *s, int idx) {
    AAddr a;
    int32_t old, v;
    int i;
    switch (s->k) {
    case AS_ASSIGN:
        a = aaddr(g, s->pl);
        if (g->panicked) return;
        v = aeval_val(g, s->rhs);
        *amem(g, a) = v;
        break;
    case AS_COMPOUND:
        a = aaddr(g, s->pl);
        old = *amem(g, a);
        v = aeval_val(g, s->rhs);
        *amem(g, a) = acompound(s->cop, old, v);
        break;
    case AS_INC: case AS_DEC:
        a = aaddr(g, s->pl);
        *amem(g, a) = awrap(s->k == AS_INC ? 0 : 1, *amem(g, a), 1);
        break;
    case AS_MARS:
        a = aaddr(g, s->pl);
        v = aeval_val(g, s->rhs);
        *amem(g, a) = v;
        break;
    case AS_CHAIN:
        a = aaddr(g, s->pl);
        v = aeval_val(g, s->steps[0]);
        for (i = 1; i <= s->nsteps; i++) {
            int32_t w = aeval_val(g, s->steps[i]);
            v = awrap(s->sop[i], v, w);
        }
        *amem(g, a) = v;
        break;
    case AS_SETIDX: {
        int64_t x = aeval_ix(g, s->rhs);
        if (s->var == 0) g->st.gi = x;
        else if (s->var == 1) g->st.gj = x;
        else g->st.li = x;
        break;
    }
    case AS_SETPTR: {
        APtr p = {0, 0};
        if (s->form == 1) {
            ASl sl = s->arr == 0 ? g->st.gs : g->st.ls;
            p.arr = sl.arr;
            p.off = sl.off;
        } else if (s->form == 2) {
            p.off = (int)aeval_ix(g, s->ix);
            atr(g, s->id);
            p.arr = A_GA;
        } else {
            p.arr = s->arr == 0 ? A_GA : s->arr == 2 ? A_LA : 1 + (int)aeval_ix(g, s->row);
            p.off = (int)aeval_ix(g, s->ix);
        }
        if (s->var == 0) g->st.gp = p;
        else g->st.lp = p;
        break;
    }
    case AS_SETSLICE: {
        ASl sl;
        int64_t x = 0;
        sl.arr = s->arr == 0 ? A_GA : s->arr == 2 ? A_LA : 1 + (int)aeval_ix(g, s->row);
        if (s->form) x = aeval_ix(g, s->ix);
        sl.off = s->form == 1 ? (int)x : 0;
        sl.len = s->form == 0 ? A_LEN : s->form == 1 ? A_LEN - (int)x : (int)x + 4;
        if (s->var == 0) g->st.gs = sl;
        else g->st.ls = sl;
        break;
    }
    case AS_SETVIEW: { /* M5: the target record first, then the source, then the copy */
        int64_t ti = aeval_ix(g, s->row), si;
        if (s->form == 2) atr(g, s->id);
        si = aeval_ix(g, s->ix);
        if (s->form == 1) atr(g, s->id);
        g->st.gv[ti] = g->st.gv[si];
        g->st.mem[A_GVN][ti] = g->st.mem[A_GVN][si];
        break;
    }
    }
    bprintf(&g->out, "s%d %" PRIu64 " %" PRId64 " %" PRId64 " %" PRId64 " %" PRId64 " %" PRId64 "\n", idx,
            g->st.trace, s64(ack(&g->st)), g->st.gi, g->st.gj, g->st.li, g->st.cnt);
}

/* ---- rendering: ArnoldC --------------------------------------------------- */

static void ra_ix(Buf *b, const AN *n);
static void ra_val(Buf *b, const AN *n);

static void ra_place(Buf *b, const APl *p) {
    const char *deref = p->phrase ? "OPEN YOUR MIND " : "*";
    const char *mark = p->panic ? "\x01" : "";
    switch (p->k) {
    case P_GA: case P_LA: case P_GS: case P_LS:
        bprintf(b, "%s%s[", p->k == P_GA ? "ga" : p->k == P_LA ? "la" : p->k == P_GS ? "gs" : "ls", mark);
        ra_ix(b, p->i1);
        bputc(b, ']');
        return;
    case P_GM:
        bputs(b, "gm[");
        ra_ix(b, p->i1);
        bprintf(b, "]%s[", mark);
        ra_ix(b, p->i2);
        bputc(b, ']');
        return;
    case P_DGP: bprintf(b, "%sgp", deref); return;
    case P_DLP: bprintf(b, "%slp", deref); return;
    case P_GPI: case P_LPI:
        bputs(b, p->k == P_GPI ? "gp[" : "lp[");
        ra_ix(b, p->i1);
        bputc(b, ']');
        return;
    case P_GPA:
        bprintf(b, "(%sgpa)%s[", deref, mark);
        ra_ix(b, p->i1);
        bputc(b, ']');
        return;
    case P_DDGPP: bprintf(b, "%s%sgpp", deref, deref); return;
    case P_GPPI:
        bprintf(b, "(%sgpp)[", deref);
        ra_ix(b, p->i1);
        bputc(b, ']');
        return;
    case P_DPGA:
        bprintf(b, "%spga(%d, ", deref, p->id);
        ra_ix(b, p->i1);
        bputc(b, ')');
        return;
    case P_DPGM: case P_DSETP: case P_PGMI:
        bprintf(b, "%s%s(%d, ", p->k == P_PGMI ? "" : deref, p->k == P_DSETP ? "setp" : "pgm", p->id);
        ra_ix(b, p->i1);
        bputs(b, ", ");
        ra_ix(b, p->i2);
        bputc(b, ')');
        if (p->k == P_PGMI) {
            bputc(b, '[');
            ra_ix(b, p->i3);
            bputc(b, ']');
        }
        return;
    case P_SLI:
        bprintf(b, "sl(%d, ", p->id);
        ra_ix(b, p->i1);
        bputs(b, ", ");
        ra_ix(b, p->i2);
        bprintf(b, ")%s[", mark);
        ra_ix(b, p->i3);
        bputc(b, ']');
        return;
    case P_DGPADD:
        bprintf(b, "%s(gp %s ", deref, p->phrase ? "GET UP" : "+");
        ra_ix(b, p->i1);
        bputc(b, ')');
        return;
    /* M5 */
    case P_VN:
        bprintf(b, "gv%s[", mark);
        ra_ix(b, p->i1);
        bputs(b, "].n");
        return;
    case P_PVN:
        bprintf(b, "pv(%d, ", p->id);
        ra_ix(b, p->i1);
        bputs(b, ").n");
        return;
    case P_VPI: case P_VNEXT:
        bputs(b, "gv[");
        ra_ix(b, p->i1);
        bputs(b, p->k == P_VNEXT ? "].next.p[" : "].p[");
        ra_ix(b, p->i2);
        bputc(b, ']');
        return;
    case P_DVP:
        bprintf(b, "%sgv[", deref);
        ra_ix(b, p->i1);
        bputs(b, "].p");
        return;
    case P_VSI:
        bputs(b, "gv[");
        ra_ix(b, p->i1);
        bprintf(b, "].s%s[", mark);
        ra_ix(b, p->i2);
        bputc(b, ']');
        return;
    case P_VROW:
        bprintf(b, "(%sgv[", deref);
        ra_ix(b, p->i1);
        bprintf(b, "].row)%s[", mark);
        ra_ix(b, p->i2);
        bputc(b, ']');
        return;
    case P_GVPS:
        bputs(b, "gvp.s[");
        ra_ix(b, p->i1);
        bputc(b, ']');
        return;
    case P_COUNT: break;
    }
}

static void ra_ix(Buf *b, const AN *n) {
    switch (n->k) {
    case AX_LIT: bprintf(b, "%" PRId64, n->lit); return;
    case AX_GI: bputs(b, "gi"); return;
    case AX_GJ: bputs(b, "gj"); return;
    case AX_LI: bputs(b, "li"); return;
    case AX_IX: case AX_SETI:
        bprintf(b, "%s(%d, ", n->k == AX_IX ? "ix" : "seti", n->id);
        ra_ix(b, n->a);
        bputc(b, ')');
        return;
    case AX_TICK: bprintf(b, "tick(%d)", n->id); return;
    case AX_SUM:
        bputs(b, "((");
        ra_ix(b, n->a);
        bputs(b, n->phrase ? " GET UP " : " + ");
        ra_ix(b, n->b);
        bputs(b, n->phrase ? ") I LET HIM GO 4)" : ") % 4)");
        return;
    case AX_U8:
        bputs(b, "I'M A COP YOU IDIOT(u8, ");
        ra_ix(b, n->a);
        bputc(b, ')');
        return;
    case AX_MASK:
        /* the cast keeps an all-literal operand from being an untyped
         * constant that would take the type of a u8 next to it (E0310) */
        bputs(b, "(I'M A COP YOU IDIOT(i32, ");
        ra_val(b, n->a);
        bputs(b, n->phrase ? ") THEY WERE ALL BAD 3)" : ") & 3)");
        return;
    default: break;
    }
}

static void ra_val(Buf *b, const AN *n) {
    static const char *const sym[] = {"+", "-", "*", "^", "&", "|"};
    static const char *const phr[] = {"GET UP", "GET DOWN", "YOU'RE FIRED", "ONLY THEIR MOTHER CAN TELL THEM APART",
                                      "THEY WERE ALL BAD", "COOL PARTY"};
    switch (n->k) {
    case AV_LIT: bprintf(b, "%" PRId64, n->lit); return;
    case AV_READ: ra_place(b, n->pl); return;
    case AV_VI: case AV_SAY:
        bprintf(b, "%s(%d, ", n->k == AV_VI ? "vi" : "say", n->id);
        ra_val(b, n->a);
        bputc(b, ')');
        return;
    case AV_WR:
        bprintf(b, "wr(%d, ", n->id);
        ra_ix(b, n->a);
        bputs(b, ", ");
        ra_val(b, n->b);
        bputc(b, ')');
        return;
    case AV_WRM:
        bprintf(b, "wrm(%d, ", n->id);
        ra_ix(b, n->a);
        bputs(b, ", ");
        ra_ix(b, n->b);
        bputs(b, ", ");
        ra_val(b, n->c);
        bputc(b, ')');
        return;
    case AV_SETS:
        bprintf(b, "sets(%d, ", n->id);
        ra_ix(b, n->a);
        bputs(b, ", ");
        ra_ix(b, n->b);
        bputc(b, ')');
        return;
    case AV_SETV:
        bprintf(b, "setv(%d, ", n->id);
        ra_ix(b, n->a);
        bputs(b, ", ");
        ra_ix(b, n->b);
        bputs(b, ", ");
        ra_ix(b, n->c);
        bputc(b, ')');
        return;
    case AV_BIN:
        bputc(b, '(');
        ra_val(b, n->a);
        bprintf(b, " %s ", n->phrase ? phr[n->op] : sym[n->op]);
        ra_val(b, n->b);
        bputc(b, ')');
        return;
    default: break;
    }
}

static const char *const A_COP_SYM[] = {"+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>"};
static const char *const A_COP_PHR[] = {"GET UP", "GET DOWN", "YOU'RE FIRED", "HE HAD TO SPLIT", "I LET HIM GO",
                                        "THEY WERE ALL BAD", "COOL PARTY", "ONLY THEIR MOTHER CAN TELL THEM APART",
                                        "WHAT A HOTHEAD", "EVERYBODY CHILL"};
static const char *const A_ARR[] = {"ga", "gm", "la"};

/* Append one rendered source line (a statement line may hold the panic
 * mark, which becomes the recorded column); returns its line number. */
static unsigned ra_line(AG *g, Buf *out, unsigned *lineno, const Buf *line) {
    const char *m = line->d ? memchr(line->d, A_PRINT_MARK, line->n) : NULL;
    ++*lineno;
    if (m) {
        g->panic_line = *lineno;
        g->panic_col = (unsigned)(m - line->d) + 1;
        bput(out, line->d, (size_t)(m - line->d));
        bput(out, m + 1, line->n - (size_t)(m - line->d) - 1);
    } else {
        bput(out, line->d ? line->d : "", line->n);
    }
    bputc(out, '\n');
    return *lineno;
}

static void ra_stmt_lines(AG *g, Buf *out, unsigned *lineno, const AStmt *s, int idx) {
    Buf l = {0};
    int i;
    switch (s->k) {
    case AS_ASSIGN: case AS_COMPOUND:
        bputs(&l, "GET TO THE CHOPPER ");
        ra_place(&l, s->pl);
        if (s->k == AS_ASSIGN) {
            bputs(&l, " HERE IS MY INVITATION ");
            ra_val(&l, s->rhs);
        } else {
            bprintf(&l, " %s ", s->phrase ? A_COP_PHR[s->cop] : A_COP_SYM[s->cop]);
            if (s->cop == 3 || s->cop == 4) {
                bputc(&l, '(');
                ra_val(&l, s->rhs);
                bputs(&l, s->phrase ? " THEY WERE ALL BAD 7) COOL PARTY 1" : " & 7) | 1");
            } else if (s->cop == 8 || s->cop == 9) {
                bputc(&l, '(');
                ra_val(&l, s->rhs);
                bputs(&l, s->phrase ? " THEY WERE ALL BAD 31)" : " & 31)");
            } else {
                ra_val(&l, s->rhs);
            }
        }
        ra_line(g, out, lineno, &l);
        break;
    case AS_INC: case AS_DEC:
        bputs(&l, s->k == AS_INC ? "IT'S TURBO TIME " : "HE'LL LIVE ");
        ra_place(&l, s->pl);
        ra_line(g, out, lineno, &l);
        break;
    case AS_MARS:
        bputs(&l, "GET YOUR ASS TO MARS ");
        ra_place(&l, s->pl);
        ra_line(g, out, lineno, &l);
        l.n = 0;
        bputs(&l, "DO IT NOW ");
        ra_val(&l, s->rhs);
        ra_line(g, out, lineno, &l);
        break;
    case AS_CHAIN:
        bputs(&l, "GET TO THE CHOPPER ");
        ra_place(&l, s->pl);
        ra_line(g, out, lineno, &l);
        for (i = 0; i <= s->nsteps; i++) {
            static const char *const sp[] = {"GET UP ", "GET DOWN ", "YOU'RE FIRED "};
            l.n = 0;
            bputs(&l, i == 0 ? "HERE IS MY INVITATION " : sp[s->sop[i]]);
            ra_val(&l, s->steps[i]);
            ra_line(g, out, lineno, &l);
        }
        l.n = 0;
        bputs(&l, "ENOUGH TALK");
        ra_line(g, out, lineno, &l);
        break;
    case AS_SETIDX:
        bprintf(&l, "GET TO THE CHOPPER %s HERE IS MY INVITATION ", s->var == 0 ? "gi" : s->var == 1 ? "gj" : "li");
        ra_ix(&l, s->rhs);
        ra_line(g, out, lineno, &l);
        break;
    case AS_SETPTR:
        bprintf(&l, "GET TO THE CHOPPER %s HERE IS MY INVITATION ", s->var == 0 ? "gp" : "lp");
        if (s->form == 1) {
            bprintf(&l, "%s.ptr", s->arr == 0 ? "gs" : "ls");
        } else if (s->form == 2) {
            bprintf(&l, "pga(%d, ", s->id);
            ra_ix(&l, s->ix);
            bputc(&l, ')');
        } else {
            bprintf(&l, "%s%s", s->phrase ? "SARAH CONNOR " : "&", A_ARR[s->arr]);
            if (s->arr == 1) {
                bputc(&l, '[');
                ra_ix(&l, s->row);
                bputc(&l, ']');
            }
            bputc(&l, '[');
            ra_ix(&l, s->ix);
            bputc(&l, ']');
        }
        ra_line(g, out, lineno, &l);
        break;
    case AS_SETSLICE:
        bprintf(&l, "GET TO THE CHOPPER %s HERE IS MY INVITATION %s", s->var == 0 ? "gs" : "ls", A_ARR[s->arr]);
        if (s->arr == 1) {
            bputc(&l, '[');
            ra_ix(&l, s->row);
            bputc(&l, ']');
        }
        if (s->form == 1) {
            bputc(&l, '[');
            ra_ix(&l, s->ix);
            bputs(&l, ":]");
        } else if (s->form == 2) {
            bputs(&l, "[:");
            ra_ix(&l, s->ix);
            bputs(&l, s->phrase ? " GET UP 4]" : " + 4]");
        }
        ra_line(g, out, lineno, &l);
        break;
    case AS_SETVIEW: {
        const char *deref = s->phrase ? "OPEN YOUR MIND " : "*";
        bputs(&l, "GET TO THE CHOPPER ");
        if (s->form == 2) bprintf(&l, "%spv(%d, ", deref, s->id);
        else bputs(&l, "gv[");
        ra_ix(&l, s->row);
        bputs(&l, s->form == 2 ? ")" : "]");
        bputs(&l, " HERE IS MY INVITATION ");
        if (s->form == 1) bprintf(&l, "%spv(%d, ", deref, s->id);
        else bputs(&l, "gv[");
        ra_ix(&l, s->ix);
        bputs(&l, s->form == 1 ? ")" : "]");
        ra_line(g, out, lineno, &l);
        break;
    }
    }
    if (idx >= 0) {
        l.n = 0;
        bprintf(&l, "TALK TO THE HAND \"s%d \", trace, \" \", ck(&la), \" \", gi, \" \", gj, \" \", li, \" \", cnt", idx);
        ra_line(g, out, lineno, &l);
    }
    bfree(&l);
}

static const char ASSIGN_HELPERS_ARNOLDC[] =
    "LISTEN TO ME VERY CAREFULLY rec(k: i64)\n"
    "    GET TO THE CHOPPER trace HERE IS MY INVITATION trace YOU'RE FIRED TRACE_MUL GET UP I'M A COP YOU IDIOT(u64, k)\n"
    "HASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY ix(k: i64, v: i64) GIVE THESE PEOPLE AIR i64\n"
    "    DO IT NOW rec(k)\n    I'LL BE BACK v\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY seti(k: i64, v: i64) GIVE THESE PEOPLE AIR i64\n"
    "    DO IT NOW rec(k)\n    GET TO THE CHOPPER gi HERE IS MY INVITATION v\n    I'LL BE BACK v\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY tick(k: i64) GIVE THESE PEOPLE AIR i64\n"
    "    DO IT NOW rec(k)\n    IT'S TURBO TIME cnt\n    I'LL BE BACK cnt I LET HIM GO 4\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY vi(k: i64, v: i32) GIVE THESE PEOPLE AIR i32\n"
    "    DO IT NOW rec(k)\n    I'LL BE BACK v\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY say(k: i64, v: i32) GIVE THESE PEOPLE AIR i32\n"
    "    DO IT NOW rec(k)\n    TALK TO THE HAND \"say \", k\n    I'LL BE BACK v\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY wr(k: i64, a: i64, v: i32) GIVE THESE PEOPLE AIR i32\n"
    "    DO IT NOW rec(k)\n    GET TO THE CHOPPER ga[a] HERE IS MY INVITATION v\n    I'LL BE BACK v\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY wrm(k: i64, r: i64, c: i64, v: i32) GIVE THESE PEOPLE AIR i32\n"
    "    DO IT NOW rec(k)\n    GET TO THE CHOPPER gm[r][c] HERE IS MY INVITATION v\n    I'LL BE BACK v\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY sets(k: i64, r: i64, o: i64) GIVE THESE PEOPLE AIR i32\n"
    "    DO IT NOW rec(k)\n    GET TO THE CHOPPER gs HERE IS MY INVITATION gm[r][o:]\n"
    "    I'LL BE BACK I'M A COP YOU IDIOT(i32, o)\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY pga(k: i64, a: i64) GIVE THESE PEOPLE AIR *i32\n"
    "    DO IT NOW rec(k)\n    I'LL BE BACK &ga[a]\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY pgm(k: i64, r: i64, c: i64) GIVE THESE PEOPLE AIR *i32\n"
    "    DO IT NOW rec(k)\n    I'LL BE BACK SARAH CONNOR gm[r][c]\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY setp(k: i64, r: i64, c: i64) GIVE THESE PEOPLE AIR *i32\n"
    "    DO IT NOW rec(k)\n    GET TO THE CHOPPER gp HERE IS MY INVITATION &gm[r][c]\n    I'LL BE BACK gp\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY sl(k: i64, r: i64, o: i64) GIVE THESE PEOPLE AIR []i32\n"
    "    DO IT NOW rec(k)\n    I'LL BE BACK gm[r][o:]\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY setv(k: i64, i: i64, r: i64, o: i64) GIVE THESE PEOPLE AIR i32\n"
    "    DO IT NOW rec(k)\n"
    "    GET TO THE CHOPPER gv[i].p HERE IS MY INVITATION &gm[r][o]\n"
    "    GET TO THE CHOPPER gv[i].s HERE IS MY INVITATION gm[r][o:]\n"
    "    GET TO THE CHOPPER gv[i].row HERE IS MY INVITATION SARAH CONNOR gm[r]\n"
    "    I'LL BE BACK I'M A COP YOU IDIOT(i32, o)\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY pv(k: i64, i: i64) GIVE THESE PEOPLE AIR *View\n"
    "    DO IT NOW rec(k)\n    I'LL BE BACK &gv[i]\nHASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY row(name: str, r: []i32)\n"
    "    WHISPER TO THE HAND name\n"
    "    TWO WEEKS i FROM 0 UNTIL r.len\n"
    "        WHISPER TO THE HAND \" \", r[i]\n"
    "    CHILL\n"
    "    TALK TO THE HAND \"\"\n"
    "HASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY dump(pla: *[8]i32)\n"
    "    DO IT NOW row(\"ga\", ga)\n"
    "    DO IT NOW row(\"gm0\", gm[0])\n"
    "    DO IT NOW row(\"gm1\", gm[1])\n"
    "    DO IT NOW row(\"gm2\", gm[2])\n"
    "    DO IT NOW row(\"gm3\", gm[3])\n"
    "    DO IT NOW row(\"la\", *pla)\n"
    "    TALK TO THE HAND \"gvn \", gv[0].n, \" \", gv[1].n, \" \", gv[2].n, \" \", gv[3].n\n"
    "HASTA LA VISTA, BABY\n\n"
    "LISTEN TO ME VERY CAREFULLY ck(pla: *[8]i32) GIVE THESE PEOPLE AIR i64\n"
    "    HEY CHRISTMAS TREE h: i64\n"
    "    TWO WEEKS i FROM 0 UNTIL 8\n"
    "        GET TO THE CHOPPER h HERE IS MY INVITATION h YOU'RE FIRED 3 GET UP ga[i]\n"
    "        TWO WEEKS r FROM 0 UNTIL gm.len\n"
    "            GET TO THE CHOPPER h HERE IS MY INVITATION h YOU'RE FIRED 3 GET UP gm[r][i]\n"
    "        CHILL\n"
    "        GET TO THE CHOPPER h HERE IS MY INVITATION h YOU'RE FIRED 3 GET UP (*pla)[i]\n"
    "    CHILL\n"
    "    TWO WEEKS v FROM 0 UNTIL gv.len\n"
    "        GET TO THE CHOPPER h HERE IS MY INVITATION h YOU'RE FIRED 3 GET UP gv[v].n\n"
    "    CHILL\n"
    "    I'LL BE BACK h\n"
    "HASTA LA VISTA, BABY\n";

static void ra_arr_init(Buf *b, const int32_t *v) {
    int i;
    bputc(b, '{');
    for (i = 0; i < A_LEN; i++) bprintf(b, "%s%d", i ? ", " : "", v[i]);
    bputc(b, '}');
}

static void ra_assign_program(AG *g, Buf *b, unsigned index) {
    unsigned lineno = 0;
    int i, r;
    Buf l = {0};
#define LINE(...)                        \
    do {                                 \
        l.n = 0;                         \
        bprintf(&l, __VA_ARGS__);        \
        ra_line(g, b, &lineno, &l);      \
    } while (0)
    LINE("// gen_expr --assign program %u (seed %" PRIu64 "): assignment evaluation order, see tests/gen/gen_expr.c", index,
         g->o->seed);
    LINE("IT CAN'T BE BARGAINED WITH TRACE_MUL: u64 YOU SET US UP 31");
    LINE("HEY CHRISTMAS TREE trace: u64");
    LINE("HEY CHRISTMAS TREE cnt: i64");
    LINE("HEY CHRISTMAS TREE gi: i64 YOU SET US UP %" PRId64, g->init.gi);
    LINE("HEY CHRISTMAS TREE gj: i64 YOU SET US UP %" PRId64, g->init.gj);
    l.n = 0;
    bputs(&l, "HEY CHRISTMAS TREE ga: [8]i32 YOU SET US UP ");
    ra_arr_init(&l, g->init.mem[A_GA]);
    ra_line(g, b, &lineno, &l);
    l.n = 0;
    bputs(&l, "HEY CHRISTMAS TREE gm: [4][8]i32 YOU SET US UP {");
    for (r = 0; r < 4; r++) {
        if (r) bputs(&l, ", ");
        ra_arr_init(&l, g->init.mem[1 + r]);
    }
    bputc(&l, '}');
    ra_line(g, b, &lineno, &l);
    LINE("HEY CHRISTMAS TREE gs: []i32 YOU SET US UP ga");
    LINE("HEY CHRISTMAS TREE gp: *i32 YOU SET US UP &ga[3]");
    LINE("HEY CHRISTMAS TREE gpp: **i32 YOU SET US UP &gp");
    LINE("HEY CHRISTMAS TREE gpa: *[8]i32 YOU SET US UP &ga");
    /* M5: an array of records pointing into gm, declared after its uses */
    LINE("HEY CHRISTMAS TREE gv: [4]View");
    LINE("HEY CHRISTMAS TREE gvp: *View YOU SET US UP &gv[0]");
    LINE("%s", "");
    LINE("I'M A CYBERNETIC ORGANISM View");
    LINE("    HEY CHRISTMAS TREE tag: u8");
    LINE("    HEY CHRISTMAS TREE n: i32");
    LINE("    HEY CHRISTMAS TREE p: *i32");
    LINE("    HEY CHRISTMAS TREE s: []i32");
    LINE("    HEY CHRISTMAS TREE row: *[8]i32");
    LINE("    HEY CHRISTMAS TREE next: *View");
    LINE("LIVING TISSUE OVER A METAL ENDOSKELETON");
    LINE("%s", "");
    LINE("IT'S SHOWTIME");
    for (i = 0; i < A_NVIEW; i++) {
        const AView *v = &g->init.gv[i];
        LINE("GET TO THE CHOPPER gv[%d] HERE IS MY INVITATION View{tag: 7, n: %d, p: &gm[%d][%d], s: gm[%d][%d:], "
             "row: &gm[%d], next: &gv[%d]}",
             i, g->init.mem[A_GVN][i], v->p.arr - 1, v->p.off, v->s.arr - 1, v->s.off, v->row - 1, v->next);
    }
    l.n = 0;
    bputs(&l, "HEY CHRISTMAS TREE la: [8]i32 YOU SET US UP ");
    ra_arr_init(&l, g->init.mem[A_LA]);
    ra_line(g, b, &lineno, &l);
    LINE("HEY CHRISTMAS TREE ls: []i32 YOU SET US UP la");
    LINE("HEY CHRISTMAS TREE lp: *i32 YOU SET US UP &la[1]");
    LINE("HEY CHRISTMAS TREE li: i64 YOU SET US UP %" PRId64, g->init.li);
    for (i = 0; i < g->n; i++) ra_stmt_lines(g, b, &lineno, g->stmts[i], i == g->n - 1 && g->panicked ? -1 : i);
    if (!g->panicked) LINE("DO IT NOW dump(&la)");
    LINE("YOU HAVE BEEN TERMINATED");
    LINE("%s", "");
#undef LINE
    bputs(b, ASSIGN_HELPERS_ARNOLDC);
    bfree(&l);
}

/* ---- rendering: the C oracle ---------------------------------------------- */

static const char ASSIGN_ORACLE_PRELUDE[] =
    "#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <inttypes.h>\n"
    "typedef struct { int32_t *ptr; size_t len; } sl_t;\n"
    "static uint64_t trace;\nstatic int64_t cnt;\n"
    "static int32_t ga[8];\nstatic int32_t gm[4][8];\nstatic int64_t gi, gj;\n"
    "static sl_t gs = {ga, 8};\nstatic int32_t *gp = &ga[3];\nstatic int32_t **gpp = &gp;\n"
    "static int32_t (*gpa)[8] = &ga;\n"
    "typedef struct View { uint8_t tag; int32_t n; int32_t *p; sl_t s; int32_t (*row)[8]; struct View *next; } View;\n"
    "static View gv[4];\nstatic View *gvp = &gv[0];\n"
    "static const char *src_path;\n"
    "static void chk(int64_t i, size_t len, unsigned line, unsigned col) {\n"
    "    if (i < 0 || (uint64_t)i >= (uint64_t)len) {\n"
    "        fflush(stdout);\n"
    "        fprintf(stderr, \"WHAT THE FUCK DID I DO WRONG: index out of bounds: index %\" PRId64 \", length %zu (%s:%u:%u)\\n\",\n"
    "                i, len, src_path, line, col);\n"
    "        exit(1);\n"
    "    }\n"
    "}\n"
    "static void rec(int64_t k) { trace = trace * 31u + (uint64_t)k; }\n"
    "static int64_t ix(int64_t k, int64_t v) { rec(k); return v; }\n"
    "static int64_t seti(int64_t k, int64_t v) { rec(k); gi = v; return v; }\n"
    "static int64_t tick(int64_t k) { rec(k); cnt++; return cnt % 4; }\n"
    "static int32_t vi(int64_t k, int32_t v) { rec(k); return v; }\n"
    "static int32_t say(int64_t k, int32_t v) { rec(k); printf(\"say %\" PRId64 \"\\n\", k); return v; }\n"
    "static int32_t wr(int64_t k, int64_t a, int32_t v) { rec(k); chk(a, 8, 0, 0); ga[a] = v; return v; }\n"
    "static int32_t wrm(int64_t k, int64_t r, int64_t c, int32_t v) { rec(k); chk(r, 4, 0, 0); chk(c, 8, 0, 0); gm[r][c] = v; return v; }\n"
    "static int32_t sets(int64_t k, int64_t r, int64_t o) { rec(k); chk(r, 4, 0, 0); chk(o, 8, 0, 0); gs.ptr = &gm[r][o]; gs.len = (size_t)(8 - o); return (int32_t)o; }\n"
    "static int32_t *pga(int64_t k, int64_t a) { rec(k); chk(a, 8, 0, 0); return &ga[a]; }\n"
    "static int32_t *pgm(int64_t k, int64_t r, int64_t c) { rec(k); chk(r, 4, 0, 0); chk(c, 8, 0, 0); return &gm[r][c]; }\n"
    "static int32_t *setp(int64_t k, int64_t r, int64_t c) { rec(k); chk(r, 4, 0, 0); chk(c, 8, 0, 0); gp = &gm[r][c]; return gp; }\n"
    "static sl_t sl(int64_t k, int64_t r, int64_t o) { sl_t s; rec(k); chk(r, 4, 0, 0); chk(o, 8, 0, 0); s.ptr = &gm[r][o]; s.len = (size_t)(8 - o); return s; }\n"
    "static int32_t setv(int64_t k, int64_t i, int64_t r, int64_t o) {\n"
    "    rec(k); chk(i, 4, 0, 0); chk(r, 4, 0, 0); chk(o, 8, 0, 0);\n"
    "    gv[i].p = &gm[r][o]; gv[i].s.ptr = &gm[r][o]; gv[i].s.len = (size_t)(8 - o); gv[i].row = &gm[r];\n"
    "    return (int32_t)o;\n"
    "}\n"
    "static View *pv(int64_t k, int64_t i) { rec(k); chk(i, 4, 0, 0); return &gv[i]; }\n"
    "static int32_t W(int op, int32_t a, int32_t b) {\n"
    "    uint32_t x = (uint32_t)a, y = (uint32_t)b;\n"
    "    switch (op) { case 0: return (int32_t)(x + y); case 1: return (int32_t)(x - y); case 2: return (int32_t)(x * y);\n"
    "    case 3: return (int32_t)(x ^ y); case 4: return (int32_t)(x & y); default: return (int32_t)(x | y); }\n"
    "}\n"
    "static int64_t ck(int32_t (*pla)[8]) {\n"
    "    uint64_t h = 0;\n"
    "    for (int i = 0; i < 8; i++) {\n"
    "        h = h * 3u + (uint64_t)(int64_t)ga[i];\n"
    "        for (int r = 0; r < 4; r++) h = h * 3u + (uint64_t)(int64_t)gm[r][i];\n"
    "        h = h * 3u + (uint64_t)(int64_t)(*pla)[i];\n"
    "    }\n"
    "    for (int v = 0; v < 4; v++) h = h * 3u + (uint64_t)(int64_t)gv[v].n;\n"
    "    return (int64_t)h;\n"
    "}\n";

static char *rc_tmp(AG *g) {
    char *s = aalloc(g, 16);
    snprintf(s, 16, "t%u", ++g->ntemp);
    return s;
}

static const char *rc_aix(AG *g, Buf *b, const AN *n);
static const char *rc_aval(AG *g, Buf *b, const AN *n);

/* The address of place p as an `int32_t *` temporary. */
static const char *rc_place(AG *g, Buf *b, const APl *p) {
    const char *t = rc_tmp(g), *i, *j, *k, *base;
    unsigned line = p->panic ? g->panic_line : 0, col = p->panic ? g->panic_col : 0;
    switch (p->k) {
    case P_GA: case P_LA: case P_GPA:
        i = rc_aix(g, b, p->i1);
        bprintf(b, "    chk(%s, 8, %u, %u);\n", i, line, col);
        bprintf(b, "    int32_t *%s = &%s[%s];\n", t, p->k == P_LA ? "la" : p->k == P_GA ? "ga" : "(*gpa)", i);
        return t;
    case P_GM:
        i = rc_aix(g, b, p->i1);
        j = rc_aix(g, b, p->i2);
        bprintf(b, "    chk(%s, 4, 0, 0);\n    chk(%s, 8, %u, %u);\n", i, j, line, col);
        bprintf(b, "    int32_t *%s = &gm[%s][%s];\n", t, i, j);
        return t;
    case P_GS: case P_LS:
        base = rc_tmp(g);
        bprintf(b, "    sl_t %s = %s;\n", base, p->k == P_GS ? "gs" : "ls");
        i = rc_aix(g, b, p->i1);
        bprintf(b, "    chk(%s, %s.len, %u, %u);\n", i, base, line, col);
        bprintf(b, "    int32_t *%s = %s.ptr + %s;\n", t, base, i);
        return t;
    case P_DGP: bprintf(b, "    int32_t *%s = gp;\n", t); return t;
    case P_DLP: bprintf(b, "    int32_t *%s = lp;\n", t); return t;
    case P_DDGPP: bprintf(b, "    int32_t *%s = *gpp;\n", t); return t;
    case P_GPI: case P_LPI: case P_GPPI: case P_DGPADD:
        base = rc_tmp(g);
        bprintf(b, "    int32_t *%s = %s;\n", base, p->k == P_LPI ? "lp" : p->k == P_GPPI ? "*gpp" : "gp");
        i = rc_aix(g, b, p->i1);
        bprintf(b, "    int32_t *%s = %s + %s;\n", t, base, i);
        return t;
    case P_DPGA:
        i = rc_aix(g, b, p->i1);
        bprintf(b, "    int32_t *%s = pga(%d, %s);\n", t, p->id, i);
        return t;
    case P_DPGM: case P_DSETP: case P_PGMI:
        i = rc_aix(g, b, p->i1);
        j = rc_aix(g, b, p->i2);
        if (p->k != P_PGMI) {
            bprintf(b, "    int32_t *%s = %s(%d, %s, %s);\n", t, p->k == P_DSETP ? "setp" : "pgm", p->id, i, j);
            return t;
        }
        base = rc_tmp(g);
        bprintf(b, "    int32_t *%s = pgm(%d, %s, %s);\n", base, p->id, i, j);
        k = rc_aix(g, b, p->i3);
        bprintf(b, "    int32_t *%s = %s + %s;\n", t, base, k);
        return t;
    case P_SLI:
        i = rc_aix(g, b, p->i1);
        j = rc_aix(g, b, p->i2);
        base = rc_tmp(g);
        bprintf(b, "    sl_t %s = sl(%d, %s, %s);\n", base, p->id, i, j);
        k = rc_aix(g, b, p->i3);
        bprintf(b, "    chk(%s, %s.len, %u, %u);\n", k, base, line, col);
        bprintf(b, "    int32_t *%s = %s.ptr + %s;\n", t, base, k);
        return t;
    /* M5: record fields; the base field is read before the next index */
    case P_VN:
        i = rc_aix(g, b, p->i1);
        bprintf(b, "    chk(%s, 4, %u, %u);\n", i, line, col);
        bprintf(b, "    int32_t *%s = &gv[%s].n;\n", t, i);
        return t;
    case P_PVN:
        i = rc_aix(g, b, p->i1);
        base = rc_tmp(g);
        bprintf(b, "    View *%s = pv(%d, %s);\n", base, p->id, i);
        bprintf(b, "    int32_t *%s = &%s->n;\n", t, base);
        return t;
    case P_VPI: case P_DVP: case P_VNEXT:
        i = rc_aix(g, b, p->i1);
        bprintf(b, "    chk(%s, 4, 0, 0);\n", i);
        base = rc_tmp(g);
        if (p->k == P_VNEXT) {
            const char *nx = rc_tmp(g);
            bprintf(b, "    View *%s = gv[%s].next;\n", nx, i);
            bprintf(b, "    int32_t *%s = %s->p;\n", base, nx);
        } else {
            bprintf(b, "    int32_t *%s = gv[%s].p;\n", base, i);
        }
        if (p->k == P_DVP) {
            bprintf(b, "    int32_t *%s = %s;\n", t, base);
            return t;
        }
        j = rc_aix(g, b, p->i2);
        bprintf(b, "    int32_t *%s = %s + %s;\n", t, base, j);
        return t;
    case P_VSI: case P_GVPS:
        base = rc_tmp(g);
        if (p->k == P_GVPS) {
            bprintf(b, "    sl_t %s = gvp->s;\n", base);
            j = rc_aix(g, b, p->i1);
        } else {
            i = rc_aix(g, b, p->i1);
            bprintf(b, "    chk(%s, 4, 0, 0);\n", i);
            bprintf(b, "    sl_t %s = gv[%s].s;\n", base, i);
            j = rc_aix(g, b, p->i2);
        }
        bprintf(b, "    chk(%s, %s.len, %u, %u);\n", j, base, line, col);
        bprintf(b, "    int32_t *%s = %s.ptr + %s;\n", t, base, j);
        return t;
    case P_VROW:
        i = rc_aix(g, b, p->i1);
        bprintf(b, "    chk(%s, 4, 0, 0);\n", i);
        base = rc_tmp(g);
        bprintf(b, "    int32_t (*%s)[8] = gv[%s].row;\n", base, i);
        j = rc_aix(g, b, p->i2);
        bprintf(b, "    chk(%s, 8, %u, %u);\n", j, line, col);
        bprintf(b, "    int32_t *%s = &(*%s)[%s];\n", t, base, j);
        return t;
    case P_COUNT: break;
    }
    return t;
}

static const char *rc_aix(AG *g, Buf *b, const AN *n) {
    const char *t = rc_tmp(g), *x, *y;
    switch (n->k) {
    case AX_LIT: bprintf(b, "    int64_t %s = %" PRId64 ";\n", t, n->lit); break;
    case AX_GI: bprintf(b, "    int64_t %s = gi;\n", t); break;
    case AX_GJ: bprintf(b, "    int64_t %s = gj;\n", t); break;
    case AX_LI: bprintf(b, "    int64_t %s = li;\n", t); break;
    case AX_IX: case AX_SETI:
        x = rc_aix(g, b, n->a);
        bprintf(b, "    int64_t %s = %s(%d, %s);\n", t, n->k == AX_IX ? "ix" : "seti", n->id, x);
        break;
    case AX_TICK: bprintf(b, "    int64_t %s = tick(%d);\n", t, n->id); break;
    case AX_SUM:
        x = rc_aix(g, b, n->a);
        y = rc_aix(g, b, n->b);
        bprintf(b, "    int64_t %s = (%s + %s) %% 4;\n", t, x, y);
        break;
    case AX_U8:
        x = rc_aix(g, b, n->a);
        bprintf(b, "    int64_t %s = (uint8_t)%s;\n", t, x);
        break;
    case AX_MASK:
        x = rc_aval(g, b, n->a);
        bprintf(b, "    int64_t %s = %s & 3;\n", t, x);
        break;
    default: die("internal: rc_aix");
    }
    return t;
}

static const char *rc_aval(AG *g, Buf *b, const AN *n) {
    const char *t, *x, *y, *z;
    switch (n->k) {
    case AV_LIT:
        t = rc_tmp(g);
        bprintf(b, "    int32_t %s = %" PRId64 ";\n", t, n->lit);
        return t;
    case AV_READ:
        x = rc_place(g, b, n->pl);
        t = rc_tmp(g);
        bprintf(b, "    int32_t %s = *%s;\n", t, x);
        return t;
    case AV_VI: case AV_SAY:
        x = rc_aval(g, b, n->a);
        t = rc_tmp(g);
        bprintf(b, "    int32_t %s = %s(%d, %s);\n", t, n->k == AV_VI ? "vi" : "say", n->id, x);
        return t;
    case AV_WR:
        x = rc_aix(g, b, n->a);
        y = rc_aval(g, b, n->b);
        t = rc_tmp(g);
        bprintf(b, "    int32_t %s = wr(%d, %s, %s);\n", t, n->id, x, y);
        return t;
    case AV_WRM:
        x = rc_aix(g, b, n->a);
        y = rc_aix(g, b, n->b);
        z = rc_aval(g, b, n->c);
        t = rc_tmp(g);
        bprintf(b, "    int32_t %s = wrm(%d, %s, %s, %s);\n", t, n->id, x, y, z);
        return t;
    case AV_SETS:
        x = rc_aix(g, b, n->a);
        y = rc_aix(g, b, n->b);
        t = rc_tmp(g);
        bprintf(b, "    int32_t %s = sets(%d, %s, %s);\n", t, n->id, x, y);
        return t;
    case AV_BIN:
        x = rc_aval(g, b, n->a);
        y = rc_aval(g, b, n->b);
        t = rc_tmp(g);
        bprintf(b, "    int32_t %s = W(%d, %s, %s);\n", t, n->op, x, y);
        return t;
    case AV_SETV:
        x = rc_aix(g, b, n->a);
        y = rc_aix(g, b, n->b);
        z = rc_aix(g, b, n->c);
        t = rc_tmp(g);
        bprintf(b, "    int32_t %s = setv(%d, %s, %s, %s);\n", t, n->id, x, y, z);
        return t;
    default: die("internal: rc_aval");
    }
    return NULL;
}

static void rc_astmt(AG *g, Buf *b, const AStmt *s, int idx) {
    const char *a, *v, *x;
    int i;
    bprintf(b, "    /* s%d */\n", idx < 0 ? g->n - 1 : idx);
    switch (s->k) {
    case AS_ASSIGN: case AS_MARS:
        a = rc_place(g, b, s->pl);
        v = rc_aval(g, b, s->rhs);
        bprintf(b, "    *%s = %s;\n", a, v);
        break;
    case AS_COMPOUND:
        a = rc_place(g, b, s->pl);
        x = rc_tmp(g);
        bprintf(b, "    int32_t %s = *%s;\n", x, a);
        v = rc_aval(g, b, s->rhs);
        switch (s->cop) {
        case 0: case 1: case 2: bprintf(b, "    *%s = W(%d, %s, %s);\n", a, s->cop, x, v); break;
        case 3: bprintf(b, "    *%s = %s / ((%s & 7) | 1);\n", a, x, v); break;
        case 4: bprintf(b, "    *%s = %s %% ((%s & 7) | 1);\n", a, x, v); break;
        case 5: bprintf(b, "    *%s = W(4, %s, %s);\n", a, x, v); break;
        case 6: bprintf(b, "    *%s = W(5, %s, %s);\n", a, x, v); break;
        case 7: bprintf(b, "    *%s = W(3, %s, %s);\n", a, x, v); break;
        case 8: bprintf(b, "    *%s = (int32_t)((uint32_t)%s << (%s & 31));\n", a, x, v); break;
        default: bprintf(b, "    *%s = %s >> (%s & 31);\n", a, x, v); break;
        }
        break;
    case AS_INC: case AS_DEC:
        a = rc_place(g, b, s->pl);
        bprintf(b, "    *%s = W(%d, *%s, 1);\n", a, s->k == AS_INC ? 0 : 1, a);
        break;
    case AS_CHAIN:
        a = rc_place(g, b, s->pl);
        x = rc_tmp(g);
        v = rc_aval(g, b, s->steps[0]);
        bprintf(b, "    int32_t %s = %s;\n", x, v);
        for (i = 1; i <= s->nsteps; i++) {
            v = rc_aval(g, b, s->steps[i]);
            bprintf(b, "    %s = W(%d, %s, %s);\n", x, s->sop[i], x, v);
        }
        bprintf(b, "    *%s = %s;\n", a, x);
        break;
    case AS_SETIDX:
        v = rc_aix(g, b, s->rhs);
        bprintf(b, "    %s = %s;\n", s->var == 0 ? "gi" : s->var == 1 ? "gj" : "li", v);
        break;
    case AS_SETPTR: {
        const char *dst = s->var == 0 ? "gp" : "lp";
        if (s->form == 1) {
            bprintf(b, "    %s = %s.ptr;\n", dst, s->arr == 0 ? "gs" : "ls");
        } else if (s->form == 2) {
            v = rc_aix(g, b, s->ix);
            bprintf(b, "    %s = pga(%d, %s);\n", dst, s->id, v);
        } else {
            const char *row = s->arr == 1 ? rc_aix(g, b, s->row) : NULL;
            v = rc_aix(g, b, s->ix);
            if (row) bprintf(b, "    %s = &gm[%s][%s];\n", dst, row, v);
            else bprintf(b, "    %s = &%s[%s];\n", dst, s->arr == 0 ? "ga" : "la", v);
        }
        break;
    }
    case AS_SETSLICE: {
        const char *dst = s->var == 0 ? "gs" : "ls", *row = s->arr == 1 ? rc_aix(g, b, s->row) : NULL;
        char arrname[64];
        if (row) snprintf(arrname, sizeof arrname, "gm[%s]", row);
        else snprintf(arrname, sizeof arrname, "%s", s->arr == 0 ? "ga" : "la");
        if (s->form == 0) {
            bprintf(b, "    %s.ptr = %s; %s.len = 8;\n", dst, arrname, dst);
        } else {
            v = rc_aix(g, b, s->ix);
            if (s->form == 1) bprintf(b, "    %s.ptr = %s + %s; %s.len = (size_t)(8 - %s);\n", dst, arrname, v, dst, v);
            else bprintf(b, "    %s.ptr = %s; %s.len = (size_t)(%s + 4);\n", dst, arrname, dst, v);
        }
        break;
    }
    case AS_SETVIEW: { /* M5: the target's address, then the source value, then the copy */
        const char *ta = rc_tmp(g), *tv = rc_tmp(g);
        x = rc_aix(g, b, s->row);
        if (s->form == 2) {
            bprintf(b, "    View *%s = pv(%d, %s);\n", ta, s->id, x);
        } else {
            bprintf(b, "    chk(%s, 4, 0, 0);\n", x);
            bprintf(b, "    View *%s = &gv[%s];\n", ta, x);
        }
        v = rc_aix(g, b, s->ix);
        if (s->form == 1) {
            bprintf(b, "    View %s = *pv(%d, %s);\n", tv, s->id, v);
        } else {
            bprintf(b, "    chk(%s, 4, 0, 0);\n", v);
            bprintf(b, "    View %s = gv[%s];\n", tv, v);
        }
        bprintf(b, "    *%s = %s;\n", ta, tv);
        break;
    }
    }
    if (idx >= 0)
        bprintf(b, "    printf(\"s%d %%\" PRIu64 \" %%\" PRId64 \" %%\" PRId64 \" %%\" PRId64 \" %%\" PRId64 \" %%\" PRId64 \"\\n\", "
                   "trace, ck(&la), gi, gj, li, cnt);\n", idx);
}

static void rc_assign_program(AG *g, Buf *b, unsigned index) {
    int i, r, k;
    bprintf(b, "/* C oracle of gen_expr --assign program %u (seed %" PRIu64 "): explicitly sequenced */\n", index,
            g->o->seed);
    bputs(b, ASSIGN_ORACLE_PRELUDE);
    bputs(b, "int main(void) {\n");
    bputs(b, "    src_path = \"");
    for (k = 0; g->path[k]; k++) {
        if (g->path[k] == '"' || g->path[k] == '\\') bputc(b, '\\');
        bputc(b, g->path[k]);
    }
    bputs(b, "\";\n");
    for (i = 0; i < A_LEN; i++) {
        bprintf(b, "    ga[%d] = %d;\n", i, g->init.mem[A_GA][i]);
        for (r = 0; r < 4; r++) bprintf(b, "    gm[%d][%d] = %d;\n", r, i, g->init.mem[1 + r][i]);
    }
    bprintf(b, "    gi = %" PRId64 "; gj = %" PRId64 ";\n", g->init.gi, g->init.gj);
    bputs(b, "    int32_t la[8] = {");
    for (i = 0; i < A_LEN; i++) bprintf(b, "%s%d", i ? ", " : "", g->init.mem[A_LA][i]);
    bputs(b, "};\n");
    bprintf(b, "    sl_t ls = {la, 8};\n    int32_t *lp = &la[1];\n    int64_t li = %" PRId64 ";\n", g->init.li);
    bputs(b, "    (void)ls; (void)lp; (void)li;\n");
    for (i = 0; i < A_NVIEW; i++) {
        const AView *v = &g->init.gv[i];
        bprintf(b, "    gv[%d] = (View){7, %d, &gm[%d][%d], {&gm[%d][%d], %d}, &gm[%d], &gv[%d]};\n", i,
                g->init.mem[A_GVN][i], v->p.arr - 1, v->p.off, v->s.arr - 1, v->s.off, v->s.len, v->row - 1, v->next);
    }
    for (i = 0; i < g->n; i++) rc_astmt(g, b, g->stmts[i], i == g->n - 1 && g->panicked ? -1 : i);
    if (!g->panicked) {
        bputs(b, "    {\n        static const char *const nm[] = {\"ga\", \"gm0\", \"gm1\", \"gm2\", \"gm3\", \"la\"};\n");
        bputs(b, "        int32_t *rows[6] = {ga, gm[0], gm[1], gm[2], gm[3], la};\n");
        bputs(b, "        for (int a = 0; a < 6; a++) {\n            printf(\"%s\", nm[a]);\n");
        bputs(b, "            for (int i = 0; i < 8; i++) printf(\" %\" PRId32, rows[a][i]);\n");
        bputs(b, "            printf(\"\\n\");\n        }\n");
        bputs(b, "        printf(\"gvn %\" PRId32 \" %\" PRId32 \" %\" PRId32 \" %\" PRId32 \"\\n\", gv[0].n, gv[1].n, gv[2].n, gv[3].n);\n    }\n");
    }
    bputs(b, "    return 0;\n}\n");
}

/* Generate --assign program `index`; returns the number of statements. */
static unsigned generate_assign(const Opts *o, unsigned index, const char *path, Buf *arnold, Buf *oracle,
                                Buf *exp_out, Buf *exp_err, int *exit_code) {
    AG g;
    int i, a;
    unsigned n;
    memset(&g, 0, sizeof g);
    g.o = o;
    g.path = path;
    g.rng.s = o->seed * 0x9E3779B97F4A7C15ull + index * 0xD1B54A32D192ED03ull + 0x5A5A5A5Au;
    (void)rng_next(&g.rng);
    for (a = 0; a < A_NARR; a++)
        for (i = 0; i < A_LEN; i++) g.init.mem[a][i] = (int32_t)below(&g.rng, 2001) - 1000;
    g.init.gi = below(&g.rng, 4);
    g.init.gj = below(&g.rng, 4);
    g.init.li = below(&g.rng, 4);
    g.init.gs.arr = A_GA;
    g.init.gs.len = A_LEN;
    g.init.gp.arr = A_GA;
    g.init.gp.off = 3;
    g.init.ls.arr = A_LA;
    g.init.ls.len = A_LEN;
    g.init.lp.arr = A_LA;
    g.init.lp.off = 1;
    for (i = 0; i < A_NVIEW; i++) { /* M5: every view points into gm, in range for any index in [0, 4) */
        AView *v = &g.init.gv[i];
        v->p.arr = 1 + i;
        v->p.off = (i * 3) % 4;
        v->s.arr = 1 + (i + 1) % 4;
        v->s.off = i;
        v->s.len = A_LEN - i;
        v->row = 1 + (i + 2) % 4;
        v->next = (i + 1) % A_NVIEW;
    }
    g.st = g.init;
    while ((unsigned)g.n < o->per_prog) {
        AStmt *s = agen_stmt(&g);
        if (g.n == g.cap) {
            g.cap = g.cap ? g.cap * 2 : 64;
            g.stmts = xrealloc(g.stmts, (size_t)g.cap * sizeof *g.stmts);
        }
        g.stmts[g.n++] = s;
        aexec(&g, s, g.n - 1);
    }
    if (o->panics && pct(&g.rng, 20)) {
        AStmt *s = aalloc(&g, sizeof *s);
        AN *say = an(&g, AV_SAY);
        s->k = AS_ASSIGN;
        s->pl = agen_place(&g, 1, true);
        say->id = ++g.nid;
        say->a = an(&g, AV_LIT);
        say->a->lit = 1;
        s->rhs = say;
        if (g.n == g.cap) {
            g.cap = g.cap ? g.cap * 2 : 64;
            g.stmts = xrealloc(g.stmts, (size_t)g.cap * sizeof *g.stmts);
        }
        g.stmts[g.n++] = s;
        aexec(&g, s, g.n - 1);
        if (!g.panicked) die("internal: the deliberate out-of-range index did not panic");
    }
    if (!g.panicked) {
        /* the final contents of every array (dump(&la) in the program) */
        static const char *const names[] = {"ga", "gm0", "gm1", "gm2", "gm3", "la"};
        for (a = 0; a < A_GVN; a++) {
            bputs(&g.out, names[a]);
            for (i = 0; i < A_LEN; i++) bprintf(&g.out, " %d", g.st.mem[a][i]);
            bputc(&g.out, '\n');
        }
        bprintf(&g.out, "gvn %d %d %d %d\n", g.st.mem[A_GVN][0], g.st.mem[A_GVN][1], g.st.mem[A_GVN][2],
                g.st.mem[A_GVN][3]);
    }
    ra_assign_program(&g, arnold, index);
    rc_assign_program(&g, oracle, index);
    bput(exp_out, g.out.d ? g.out.d : "", g.out.n);
    *exit_code = 0;
    if (g.panicked) {
        bprintf(exp_err, "WHAT THE FUCK DID I DO WRONG: index out of bounds: index %" PRId64 ", length %d (%s:%u:%u)\n",
                g.panic_idx, g.panic_len, path, g.panic_line, g.panic_col);
        *exit_code = 1;
    }
    n = (unsigned)g.n;
    afree(&g);
    return n;
}

/* ------------------------------------------------------------------------ */

static void add_panic(Gen *g) {
    int v = rand_target(g, true), z;
    Ty t;
    Node *a, *zero, *div;
    Stmt *s;
    if (v < 0) return;
    t = g->vars[v].ty;
    z = rand_var_of(g, t);
    a = gen(g, t, 0, 2, false);
    zero = mk_bin(g, OP_SUB, t, t, mk_var(g, z), mk_var(g, z));
    div = mk_bin(g, pct(&g->rng, 50) ? OP_DIV : OP_MOD, t, t, a, zero);
    if (pct(&g->rng, 30)) div = mk_bin(g, OP_ADD, t, t, gen(g, t, 1, 2, false), div);
    s = ns(g, S_ASSIGN);
    s->var = v;
    s->e = div;
    if (div->op == OP_ADD) div->b->panic = true;
    else div->panic = true;
    g->panic_node = div->op == OP_ADD ? div->b : div;
    block_push(g, &g->top, s);
}

/* Generate program `index` (to be compiled from `path`); returns the number
 * of expressions and sets *exit_code (1 when it ends in a panic). */
static unsigned generate(const Opts *o, unsigned index, const char *path, Buf *arnold, Buf *oracle, Buf *exp_out,
                         Buf *exp_err, int *exit_code) {
    Gen g;
    unsigned n;
    if (o->assign) return generate_assign(o, index, path, arnold, oracle, exp_out, exp_err, exit_code);
    memset(&g, 0, sizeof g);
    g.o = o;
    g.path = path;
    g.rng.s = o->seed * 0x9E3779B97F4A7C15ull + index * 0xD1B54A32D192ED03ull + 0x1234567u;
    (void)rng_next(&g.rng);
    g.env_known = true;
    g.gc = -1;
    gen_decls(&g);
    while (g.nexpr < o->per_prog) gen_stmts(&g, &g.top, 1);
    if (g.calls) block_push(&g, &g.top, ns(&g, S_TRACE)); /* exec'd by the re-run below */
    if (o->panics && pct(&g.rng, 25)) add_panic(&g);
    /* Re-run the whole program from the initial values: the immediate
     * execution above must agree with a clean run. */
    {
        Buf first_out = g.out, first_err = g.err;
        uint64_t trace1 = g.trace, gc1 = g.calls ? g.vars[g.gc].val : 0;
        int i;
        memset(&g.out, 0, sizeof g.out);
        memset(&g.err, 0, sizeof g.err);
        for (i = 0; i < g.nvars; i++) g.vars[i].val = g.vars[i].init;
        for (i = 0; i < g.nfv; i++) g.fvars[i].val = g.fvars[i].init;
        if (g.calls) {
            /* as after main's declarations (their initialisers call helpers) */
            g.trace = g.trace_decl;
            g.vars[g.gc].val = g.gc_decl;
        }
        exec_block(&g, &g.top);
        if (g.panic_node && !g.panicked) die("internal: the deliberate division by zero did not divide by zero");
        /* (the first run never executed the panic statement, which prints
         * nothing, nor the final trace line, which is appended to it) */
        if (g.calls) bprintf(&first_out, "trace %" PRIu64 " gc %" PRId64 "\n", trace1, s64(gc1));
        if (g.zero_div || first_out.n != g.out.n || first_err.n != g.err.n ||
            (first_out.n && memcmp(first_out.d, g.out.d, first_out.n) != 0) ||
            (first_err.n && memcmp(first_err.d, g.err.d, first_err.n) != 0))
            die("internal: re-execution of program %u differs (generator bug)", index);
        bfree(&first_out);
        bfree(&first_err);
    }
    ra_program(&g, arnold, index);
    rc_program(&g, oracle, index);
    bput(exp_out, g.out.d ? g.out.d : "", g.out.n);
    bput(exp_err, g.err.d ? g.err.d : "", g.err.n);
    *exit_code = 0;
    if (g.panicked) {
        bprintf(exp_err, "WHAT THE FUCK DID I DO WRONG: %s (%s:%u:%u)\n",
                g.panic_node->op == OP_DIV ? "HE HAD TO SPLIT BY ZERO" : "I LET HIM GO BY ZERO", path, g.panic_line,
                g.panic_col);
        *exit_code = 1;
    }
    n = g.nexpr;
    gfree(&g);
    return n;
}

/* ------------------------------------------------------------------------ */
/* Harness                                                                  */
/* ------------------------------------------------------------------------ */

typedef struct Harness {
    Opts o;
    const char *out_dir;
    const char *arnoldc;
    char **cc;     /* CC split into words */
    size_t ncc;
    unsigned jobs;
    unsigned start, nprogs;
    bool strict_c;
    bool keep;
    bool quiet;
    unsigned max_show;
    int timeout;
} Harness;

typedef struct Proc {
    bool ok;        /* spawned and exited normally */
    int status;     /* exit status */
    bool timed_out;
    int sig;
} Proc;

static void sleep_ms(long ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static Proc run_proc(char *const argv[], const char *out_path, const char *err_path, int timeout_s) {
    Proc p;
    pid_t pid;
    int st = 0;
    long waited = 0, step = 1;
    memset(&p, 0, sizeof p);
    fflush(NULL);
    pid = fork();
    if (pid < 0) return p;
    if (pid == 0) {
        int in = open("/dev/null", O_RDONLY);
        int out = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        int err = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (in < 0 || out < 0 || err < 0) _exit(126);
        dup2(in, 0);
        dup2(out, 1);
        dup2(err, 2);
        close(in);
        close(out);
        close(err);
        execvp(argv[0], argv);
        fprintf(stderr, "gen_expr: cannot execute %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) return p;
        if (waited >= (long)timeout_s * 1000) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            p.timed_out = true;
            return p;
        }
        sleep_ms(step);
        waited += step;
        if (step < 20) step *= 2;
    }
    if (WIFEXITED(st)) {
        p.ok = true;
        p.status = WEXITSTATUS(st);
    } else if (WIFSIGNALED(st)) {
        p.sig = WTERMSIG(st);
    }
    return p;
}

static char *pathf(const char *fmt, ...) {
    char tmp[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    return strcpy(xmalloc(strlen(tmp) + 1), tmp);
}

static bool memmem_s(const char *hay, size_t n, const char *needle) {
    size_t m = strlen(needle), i;
    for (i = 0; i + m <= n; i++)
        if (memcmp(hay + i, needle, m) == 0) return true;
    return false;
}

static void add_head(Buf *rep, const char *title, const Buf *text, unsigned max_lines) {
    size_t i = 0;
    unsigned lines = 0;
    bprintf(rep, "  %s:\n", title);
    while (i < text->n && lines < max_lines) {
        size_t j = i;
        while (j < text->n && text->d[j] != '\n') j++;
        bputs(rep, "    | ");
        bput(rep, text->d + i, j - i);
        bputc(rep, '\n');
        lines++;
        i = j + 1;
    }
    if (i < text->n) bputs(rep, "    | ...\n");
}

/* The compiler's error diagnostics (each with its source excerpt) first:
 * warnings such as W0407 can fill the stderr head. */
static void add_errors(Buf *rep, const Buf *text) {
    size_t i = 0;
    unsigned lines = 0, tail = 0;
    bool any = false;
    while (i < text->n && lines < 40) {
        size_t j = i;
        while (j < text->n && text->d[j] != '\n') j++;
        if (memmem_s(text->d + i, j - i, "error[") || memmem_s(text->d + i, j - i, "error:")) tail = 4;
        if (tail) {
            if (!any) bputs(rep, "  errors:\n");
            any = true;
            bputs(rep, "    | ");
            bput(rep, text->d + i, j - i);
            bputc(rep, '\n');
            lines++;
            tail--;
        }
        i = j + 1;
    }
}

static bool has_sanitizer_report(const Buf *b) {
    return b->n && (strstr(b->d, "runtime error:") || strstr(b->d, "Sanitizer"));
}

/* Lines of `src` containing `"eN "` (ArnoldC) or `"eN "` (C), for each
 * label on the given output line. */
static void show_labels(Buf *rep, const char *line, size_t len, const Buf *arn, const Buf *c) {
    size_t i = 0;
    unsigned shown = 0;
    while (i < len && shown < 3) {
        /* values print in decimal, so every `e<digits> ` is a label */
        if (line[i] == 'e' && i + 1 < len && line[i + 1] >= '0' && line[i + 1] <= '9') {
            char key[32];
            size_t k = 0, j = i;
            key[k++] = '"';
            while (j < len && k < sizeof key - 3 && line[j] != ' ') key[k++] = line[j++];
            if (j < len && line[j] == ' ') {
                const Buf *srcs[2];
                int s;
                key[k++] = ' ';
                key[k++] = '"';
                key[k] = '\0';
                srcs[0] = arn;
                srcs[1] = c;
                for (s = 0; s < 2; s++) {
                    const char *p = srcs[s]->d ? strstr(srcs[s]->d, key) : NULL;
                    if (p) {
                        const char *lo = p, *hi = p;
                        while (lo > srcs[s]->d && lo[-1] != '\n') lo--;
                        while (*hi && *hi != '\n') hi++;
                        bprintf(rep, "  %s for %s:\n    %.*s\n", s == 0 ? "ArnoldC" : "C oracle", key,
                                (int)(hi - lo > 4000 ? 4000 : hi - lo), lo);
                    }
                }
                shown++;
            }
            i = j;
        } else {
            i++;
        }
    }
}

/* Compare two outputs; on a mismatch describe the first differing line. */
static bool compare_out(Buf *rep, const char *what, const Buf *want, const Buf *got, const Buf *arn, const Buf *c) {
    size_t i = 0, line_start = 0;
    unsigned line = 1;
    if (want->n == got->n && (want->n == 0 || memcmp(want->d, got->d, want->n) == 0)) return true;
    while (i < want->n && i < got->n && want->d[i] == got->d[i]) {
        if (want->d[i] == '\n') {
            line++;
            line_start = i + 1;
        }
        i++;
    }
    {
        size_t we = line_start, ge = line_start;
        while (we < want->n && want->d[we] != '\n') we++;
        while (ge < got->n && got->d[ge] != '\n') ge++;
        bprintf(rep, "  %s differs at line %u:\n    expected: %.*s\n    actual:   %.*s\n", what, line,
                (int)(we - line_start > 2000 ? 2000 : we - line_start), want->d ? want->d + line_start : "",
                (int)(ge > line_start ? (ge - line_start > 2000 ? 2000 : ge - line_start) : 0),
                got->d ? got->d + line_start : "");
        if (we > line_start) show_labels(rep, want->d + line_start, we - line_start, arn, c);
    }
    return false;
}

enum { R_PASS = 0, R_FAIL = 1, R_GEN = 3 };

static void push_cc(Harness *h, char ***argv, size_t *n) {
    size_t i;
    for (i = 0; i < h->ncc; i++) {
        *argv = xrealloc(*argv, (*n + 1) * sizeof **argv);
        (*argv)[(*n)++] = h->cc[i];
    }
}

static void push_arg(char ***argv, size_t *n, const char *s) {
    *argv = xrealloc(*argv, (*n + 1) * sizeof **argv);
    (*argv)[(*n)++] = (char *)s;
}

/* Worker: generate, build and check program `index`; writes
 * DIR/pNNNNNN.result ("<STATUS> <nexpr>\n" + report) and returns R_*. */
static int run_one(Harness *h, unsigned index) {
    Buf arn = {0}, c = {0}, eout = {0}, eerr = {0}, rep = {0}, oout = {0}, oerr = {0}, pout = {0}, perr = {0};
    char *base = pathf("%s/p%06u", h->out_dir, index);
    char *f_arn = pathf("%s.arnoldc", base), *f_c = pathf("%s.c", base), *f_eo = pathf("%s.exp.out", base),
         *f_ee = pathf("%s.exp.err", base), *f_or = pathf("%s.oracle", base), *f_oo = pathf("%s.oracle.out", base),
         *f_oe = pathf("%s.oracle.err", base), *f_pr = pathf("%s.prog", base), *f_po = pathf("%s.prog.out", base),
         *f_pe = pathf("%s.prog.err", base), *f_ce = pathf("%s.compile.err", base), *f_co = pathf("%s.compile.out", base),
         *f_pc = pathf("%s.prog.c", base), *f_so = pathf("%s.strict.o", base), *f_res = pathf("%s.result", base);
    char **argv = NULL;
    size_t argc = 0;
    Proc p;
    int result = R_PASS, want_exit = 0;
    unsigned nexpr = generate(&h->o, index, f_arn, &arn, &c, &eout, &eerr, &want_exit);

    if (!write_file(f_arn, &arn) || !write_file(f_c, &c) || !write_file(f_eo, &eout) || !write_file(f_ee, &eerr))
        die("cannot write %s.*: %s", base, strerror(errno));

    /* 1. oracle */
    push_cc(h, &argv, &argc);
    push_arg(&argv, &argc, "-std=c11");
    push_arg(&argv, &argc, "-O0");
    push_arg(&argv, &argc, "-fwrapv");
    push_arg(&argv, &argc, "-ffp-contract=off");
    push_arg(&argv, &argc, "-frounding-math"); /* gcc: no sign-dependent folds (src/driver/cc.c) */
    push_arg(&argv, &argc, "-w");
    push_arg(&argv, &argc, "-o");
    push_arg(&argv, &argc, f_or);
    push_arg(&argv, &argc, f_c);
    push_arg(&argv, &argc, "-lm");
    push_arg(&argv, &argc, NULL);
    p = run_proc(argv, f_co, f_ce, h->timeout * 6);
    if (!p.ok || p.status != 0) {
        Buf e = {0};
        read_file(f_ce, &e);
        bprintf(&rep, "  the C oracle does not compile (generator bug)\n");
        add_head(&rep, "cc", &e, 15);
        bfree(&e);
        result = R_GEN;
        goto done;
    }
    argc = 0;
    push_arg(&argv, &argc, f_or);
    push_arg(&argv, &argc, NULL);
    p = run_proc(argv, f_oo, f_oe, h->timeout);
    read_file(f_oo, &oout);
    read_file(f_oe, &oerr);
    if (!p.ok || p.status != want_exit) {
        bprintf(&rep, "  the C oracle failed (status %d, expected %d, signal %d%s) (generator bug)\n", p.status, want_exit,
                p.sig, p.timed_out ? ", timed out" : "");
        result = R_GEN;
        goto done;
    }
    if (!compare_out(&rep, "oracle stdout vs generator", &eout, &oout, &arn, &c) ||
        !compare_out(&rep, "oracle stderr vs generator", &eerr, &oerr, &arn, &c)) {
        result = R_GEN;
        goto done;
    }
    if (!h->arnoldc) goto done;

    /* 2. arnoldc */
    argc = 0;
    push_arg(&argv, &argc, h->arnoldc);
    push_arg(&argv, &argc, f_arn);
    push_arg(&argv, &argc, "-o");
    push_arg(&argv, &argc, f_pr);
    if (h->strict_c) push_arg(&argv, &argc, "--keep-c");
    push_arg(&argv, &argc, NULL);
    p = run_proc(argv, f_co, f_ce, h->timeout * 6);
    {
        Buf e = {0};
        read_file(f_ce, &e);
        if (!p.ok || p.status != 0 || has_sanitizer_report(&e)) {
            if (p.timed_out) bprintf(&rep, "  arnoldc timed out\n");
            else if (!p.ok) bprintf(&rep, "  arnoldc killed by signal %d\n", p.sig);
            else bprintf(&rep, "  arnoldc exited with status %d\n", p.status);
            add_errors(&rep, &e);
            add_head(&rep, "arnoldc stderr", &e, 25);
            bfree(&e);
            result = R_FAIL;
            goto done;
        }
        bfree(&e);
    }
    if (h->strict_c) {
        argc = 0;
        push_cc(h, &argv, &argc);
        push_arg(&argv, &argc, "-std=c11");
        push_arg(&argv, &argc, "-Wall");
        push_arg(&argv, &argc, "-Wextra");
        push_arg(&argv, &argc, "-Wpedantic");
        push_arg(&argv, &argc, "-Werror");
        push_arg(&argv, &argc, "-O2");
        push_arg(&argv, &argc, "-fwrapv");
        push_arg(&argv, &argc, "-fno-strict-aliasing");
        push_arg(&argv, &argc, "-c");
        push_arg(&argv, &argc, f_pc);
        push_arg(&argv, &argc, "-o");
        push_arg(&argv, &argc, f_so);
        push_arg(&argv, &argc, NULL);
        p = run_proc(argv, f_co, f_ce, h->timeout * 6);
        if (!p.ok || p.status != 0) {
            Buf e = {0};
            read_file(f_ce, &e);
            bprintf(&rep, "  generated C is not clean under -std=c11 -Wall -Wextra -Wpedantic -Werror -O2\n");
            add_head(&rep, "cc", &e, 15);
            bfree(&e);
            result = R_FAIL;
            goto done;
        }
    }
    argc = 0;
    push_arg(&argv, &argc, f_pr);
    push_arg(&argv, &argc, NULL);
    p = run_proc(argv, f_po, f_pe, h->timeout);
    read_file(f_po, &pout);
    read_file(f_pe, &perr);
    if (!p.ok || p.status != want_exit || has_sanitizer_report(&perr)) {
        if (p.timed_out) bprintf(&rep, "  program timed out\n");
        else if (!p.ok) bprintf(&rep, "  program killed by signal %d\n", p.sig);
        else if (p.status != want_exit) bprintf(&rep, "  program exited with status %d, expected %d\n", p.status, want_exit);
        else bprintf(&rep, "  sanitizer report\n");
        add_head(&rep, "program stderr", &perr, 15);
        result = R_FAIL;
    }
    if (!compare_out(&rep, "stdout", &oout, &pout, &arn, &c)) result = R_FAIL;
    if (result == R_PASS && !compare_out(&rep, "stderr", &oerr, &perr, &arn, &c)) result = R_FAIL;

done : {
    Buf r = {0};
    bprintf(&r, "%s %u\n", result == R_PASS ? "PASS" : result == R_GEN ? "GENERATOR" : "FAIL", nexpr);
    if (result != R_PASS) {
        bprintf(&r, "program %u: %s (reproduce: gen_expr --seed %" PRIu64 " --start %u --count %u --per-prog %u%s%s%s%s%s%s%s)\n",
                index, base, h->o.seed, index, h->o.per_prog, h->o.per_prog, h->o.assign ? " --assign" : "",
                !h->o.untyped_sub ? " --no-untyped-sub" : "", !h->o.panics ? " --no-panics" : "",
                !h->o.stmts ? " --no-stmts" : "", !h->o.ctrl ? " --no-ctrl" : "", !h->o.calls ? " --no-calls" : "", !h->o.floats ? " --no-floats" : "");
        bput(&r, rep.d ? rep.d : "", rep.n);
    }
    write_file(f_res, &r);
    bfree(&r);
}
    if (result == R_PASS && !h->keep) {
        const char *rm[] = {f_c, f_eo, f_ee, f_or, f_oo, f_oe, f_pr, f_po, f_pe, f_ce, f_co, f_pc, f_so, f_arn};
        size_t i;
        for (i = 0; i < COUNT_OF(rm); i++) unlink(rm[i]);
    }
    bfree(&arn);
    bfree(&c);
    bfree(&eout);
    bfree(&eerr);
    bfree(&rep);
    bfree(&oout);
    bfree(&oerr);
    bfree(&pout);
    bfree(&perr);
    free(argv);
    return result;
}

static void usage(FILE *f) {
    fputs("usage: gen_expr --seed S --count N --out DIR [--per-prog K] [--start I] [--arnoldc PATH]\n"
          "                [--cc CC] [--jobs J] [--strict-c] [--keep] [--max-show M] [--timeout SECS]\n"
          "                [--no-untyped-sub] [--no-stmts] [--no-ctrl] [--no-panics] [--no-calls]\n"
          "                [--no-floats] [--assign] [--quiet]\n"
          "N counts expressions (with --assign: assignment statements); without --arnoldc only the\n"
          "generator and its C oracle are checked.\n",
          f);
}

static unsigned long parse_ul(const char *s, const char *what) {
    char *end;
    unsigned long v;
    errno = 0;
    v = strtoul(s, &end, 10);
    if (errno || *s == '\0' || *end != '\0') die("bad %s `%s`", what, s);
    return v;
}

static int default_jobs(void) {
    long n = -1;
#ifdef _SC_NPROCESSORS_ONLN
    n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    if (n < 1) n = 4;
    if (n > 64) n = 64;
    return (int)n;
}

int main(int argc, char **argv) {
    Harness h;
    unsigned long count = 1000;
    const char *cc = "cc";
    int i;
    unsigned *status;
    pid_t *pids;
    unsigned next, running = 0, done = 0, npass = 0, nfail = 0, ngen = 0, shown = 0;
    unsigned long total_expr = 0;
    time_t t0 = time(NULL);

    memset(&h, 0, sizeof h);
    h.o.seed = 1;
    h.o.per_prog = 500;
    h.o.untyped_sub = true;
    h.o.stmts = true;
    h.o.ctrl = true;
    h.o.panics = true;
    h.o.calls = true;
    h.o.floats = true;
    h.jobs = (unsigned)default_jobs();
    h.max_show = 3;
    h.timeout = 20;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
#define NEEDV()                                       \
    do {                                              \
        if (!v) die("%s needs a value", a);           \
        i++;                                          \
    } while (0)
        if (!strcmp(a, "--seed")) { NEEDV(); h.o.seed = strtoull(v, NULL, 10); }
        else if (!strcmp(a, "--count")) { NEEDV(); count = parse_ul(v, "count"); }
        else if (!strcmp(a, "--per-prog")) { NEEDV(); h.o.per_prog = (unsigned)parse_ul(v, "per-prog"); }
        else if (!strcmp(a, "--start")) { NEEDV(); h.start = (unsigned)parse_ul(v, "start"); }
        else if (!strcmp(a, "--out")) { NEEDV(); h.out_dir = v; }
        else if (!strcmp(a, "--arnoldc")) { NEEDV(); h.arnoldc = v; }
        else if (!strcmp(a, "--cc")) { NEEDV(); cc = v; }
        else if (!strcmp(a, "--jobs") || !strcmp(a, "-j")) { NEEDV(); h.jobs = (unsigned)parse_ul(v, "jobs"); }
        else if (!strcmp(a, "--max-show")) { NEEDV(); h.max_show = (unsigned)parse_ul(v, "max-show"); }
        else if (!strcmp(a, "--timeout")) { NEEDV(); h.timeout = (int)parse_ul(v, "timeout"); }
        else if (!strcmp(a, "--strict-c")) h.strict_c = true;
        else if (!strcmp(a, "--keep")) h.keep = true;
        else if (!strcmp(a, "--quiet")) h.quiet = true;
        else if (!strcmp(a, "--no-untyped-sub")) h.o.untyped_sub = false;
        else if (!strcmp(a, "--no-stmts")) h.o.stmts = false;
        else if (!strcmp(a, "--no-ctrl")) h.o.ctrl = false;
        else if (!strcmp(a, "--no-panics")) h.o.panics = false;
        else if (!strcmp(a, "--no-calls")) h.o.calls = false;
        else if (!strcmp(a, "--no-floats")) h.o.floats = false;
        else if (!strcmp(a, "--assign")) h.o.assign = true;
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage(stdout); return 0; }
        else { usage(stderr); die("unknown argument `%s`", a); }
#undef NEEDV
    }
    if (!h.out_dir) {
        usage(stderr);
        return 2;
    }
    if (h.o.per_prog == 0 || h.jobs == 0 || h.timeout <= 0) die("--per-prog, --jobs and --timeout must be positive");
    h.nprogs = (unsigned)((count + h.o.per_prog - 1) / h.o.per_prog);
    if (h.nprogs == 0) h.nprogs = 1;
    {
        /* split CC into words ("ccache clang", "cc -m64") */
        char *s = strcpy(xmalloc(strlen(cc) + 1), cc), *tok = strtok(s, " \t");
        while (tok) {
            h.cc = xrealloc(h.cc, (h.ncc + 1) * sizeof *h.cc);
            h.cc[h.ncc++] = tok;
            tok = strtok(NULL, " \t");
        }
        if (!h.ncc) die("empty --cc");
    }
    if (mkdir(h.out_dir, 0755) != 0 && errno != EEXIST) die("cannot create %s: %s", h.out_dir, strerror(errno));

    status = xmalloc(h.nprogs * sizeof *status);
    pids = xmalloc(h.nprogs * sizeof *pids);
    if (!h.quiet)
        printf("gen-expr: %u programs x %u %s (seed %" PRIu64 ", %u jobs)%s\n", h.nprogs, h.o.per_prog,
               h.o.assign ? "assignment statements" : "expressions", h.o.seed, h.jobs,
               h.arnoldc ? "" : " - generator/oracle self-check only (no --arnoldc)");
    fflush(stdout);
    for (next = 0; done < h.nprogs;) {
        while (next < h.nprogs && running < h.jobs) {
            pid_t pid = fork();
            if (pid < 0) die("fork: %s", strerror(errno));
            if (pid == 0) _exit(run_one(&h, h.start + next));
            pids[next++] = pid;
            running++;
        }
        {
            int st;
            pid_t pid = waitpid(-1, &st, 0);
            unsigned k;
            if (pid < 0) {
                if (errno == EINTR) continue;
                die("waitpid: %s", strerror(errno));
            }
            for (k = 0; k < next; k++) {
                if (pids[k] == pid) {
                    status[k] = WIFEXITED(st) ? (unsigned)WEXITSTATUS(st) : 99u;
                    pids[k] = 0;
                    running--;
                    done++;
                    if (!h.quiet && h.nprogs >= 20 && done % (h.nprogs / 4) == 0) {
                        printf("gen-expr: %u/%u programs done\n", done, h.nprogs);
                        fflush(stdout);
                    }
                    break;
                }
            }
        }
    }
    for (next = 0; next < h.nprogs; next++) {
        Buf r = {0};
        char *res = pathf("%s/p%06u.result", h.out_dir, h.start + next);
        unsigned long ne = 0;
        if (read_file(res, &r) && r.n) {
            const char *sp = strchr(r.d, ' ');
            if (sp) ne = strtoul(sp + 1, NULL, 10);
        }
        total_expr += ne;
        if (status[next] == R_PASS) {
            npass++;
        } else {
            if (status[next] == R_GEN) ngen++;
            else nfail++;
            if (shown < h.max_show) {
                const char *nl = r.d ? strchr(r.d, '\n') : NULL;
                printf("---- %s\n%s", status[next] == R_GEN ? "GENERATOR BUG" : status[next] == 99u ? "CRASH (worker)" : "FAIL",
                       nl ? nl + 1 : "(no report)\n");
                shown++;
            }
        }
        bfree(&r);
        free(res);
    }
    printf("gen-expr: %s: %lu %s in %u programs (seed %" PRIu64 "): %u passed, %u failed%s, %ld s\n",
           (nfail || ngen) ? "FAIL" : "PASS", total_expr, h.o.assign ? "assignment statements" : "expressions", h.nprogs, h.o.seed, npass, nfail + ngen,
           ngen ? " (including generator/oracle disagreements)" : "", (long)(time(NULL) - t0));
    if (!h.arnoldc) printf("gen-expr: no --arnoldc given: checked the generator against its C oracle only\n");
    return (nfail || ngen) ? 1 : 0;
}
