/* gen_expr.c - differential generator for typed ArnoldC expressions
 * (REWRITE_PLAN §8 M2 exit, §9 item 6).
 *
 * Usage:
 *   gen_expr --seed S --count N --out DIR [--per-prog K] [--start I]
 *            [--arnoldc PATH] [--cc CC] [--jobs J] [--strict-c] [--keep]
 *            [--max-show M] [--timeout SECS] [--no-untyped-sub]
 *            [--no-stmts] [--no-ctrl] [--no-panics] [--quiet]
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
 *     a cast operand literal is materialised as i64 (u64 when it does not
 *     fit) first;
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

typedef enum NK { N_VAR, N_ACC, N_LIT, N_CHAR, N_ATLIT, N_MINMAX, N_CAST, N_UN, N_BIN, N_TERN } NK;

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
    struct Node *a, *b, *c;
} Node;

/* ------------------------------------------------------------------------ */
/* Statements                                                               */
/* ------------------------------------------------------------------------ */

typedef enum SK { S_PRINT, S_ASSIGN, S_COMPOUND, S_INC, S_DEC, S_CHAIN, S_IF, S_WHILE, S_COMMENT } SK;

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
} Var;

typedef struct Opts {
    uint64_t seed;
    unsigned per_prog;
    bool untyped_sub;
    bool stmts;
    bool ctrl;
    bool panics;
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

static uint64_t eval(Gen *g, const Node *n) {
    switch (n->k) {
    case N_VAR: return g->vars[n->var].val;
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
        if (g->vars[i].ty == t) cand[n++] = i;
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

static Node *gen_typed_leaf(Gen *g, Ty t) {
    unsigned r = below(&g->rng, 100);
    int v;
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

/* Two operands converted to the common type `ot` (at least one typed, so
 * the untyped one takes ot; mixed widths only when both are typed). A bool
 * operand next to an integer widens to it (§4.2, 'B'): next to a typed ot,
 * or, for ot int, next to an untyped constant (bool + untyped is int). */
static void gen_pair(Gen *g, Ty ot, int depth, int maxd, Node **pa, Node **pb) {
    unsigned m = below(&g->rng, 10);
    if (m < 5) {
        *pa = gen(g, ot, depth + 1, maxd, false);
        *pb = gen(g, ot, depth + 1, maxd, true);
        if (ot == T_I32 && pct(&g->rng, 8)) *pa = gen(g, T_BOOL, depth + 1, maxd, false);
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

/* The type a pending constant tree (or the pair a, b of a comparison of two)
 * takes where no target exists - print arguments, comparisons of constants,
 * conditions: the first of int, i64, u64 that holds every literal. */
static Ty wide_default(const Node *a, const Node *b) {
    static const Ty order[] = {T_I32, T_I64, T_U64};
    unsigned i;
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
        b = gen(g, t, depth + 1, maxd, !need_typed && pct(&g->rng, 40));
        if (g->env_known && eval_as(g, b, t) != 0) return b;
        if (!g->env_known) break;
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
    n->c = gen_truthy(g, depth, maxd);
    if (g->env_known && pct(&g->rng, 12)) {
        /* the branch not taken divides by zero: it must not be evaluated */
        Ty it = is_int(t) ? t : rand_int_ty(g);
        Node *zd = gen_zero_division(g, it, depth, maxd);
        Node *arm = is_int(t) ? zd : mk_cast(g, T_BOOL, zd);
        bool taken_then = eval(g, n->c) != 0;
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
    unsigned r = below(&g->rng, 100);
    Node *a, *b;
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
        a = gen_truthy(g, depth, maxd);
        if (g->env_known && pct(&g->rng, 12) && (eval(g, a) != 0) == (op == OP_LOR)) {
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
static Node *gen(Gen *g, Ty t, int depth, int maxd, bool ut) {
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
    default: return TY[t].name;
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
    if (c->k == N_TERN) need = true; /* E0408 */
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
        bool need = n->a->k == N_BIN || n->a->k == N_TERN || pct(&g->rng, 4) ||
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
    case N_TERN: {
        char *c = ra_str(g, n->c), *a = ra_str(g, n->a), *e = ra_str(g, n->b);
        bputs(b, "IF IT BLEEDS ");
        if (n->c->k == N_TERN && pct(&g->rng, 50)) wrap_parens(g, b, c);
        else bputs(b, c);
        bputs(b, " WE CAN KILL IT ");
        if (n->a->k == N_TERN && pct(&g->rng, 50)) wrap_parens(g, b, a);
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
    }
}

static void ra_block(Gen *g, Buf *b, const Block *blk, int depth) {
    size_t i;
    for (i = 0; i < blk->n; i++) ra_stmt(g, b, blk->v[i], depth);
}

static void ra_program(Gen *g, Buf *b, unsigned index) {
    int i;
    bprintf(b, "// gen_expr seed %" PRIu64 " program %u (tests/gen/gen_expr.c)\n", g->o->seed, index);
    bputs(b, "IT'S SHOWTIME\n");
    for (i = 0; i < g->nvars; i++) {
        const Var *v = &g->vars[i];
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
    ra_block(g, b, &g->top, 0);
    bputs(b, "YOU HAVE BEEN TERMINATED\n");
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
    "#include <stdbool.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n"
    "static int32_t div_i32(int32_t a, int32_t b) { return a == INT32_MIN && b == -1 ? a : a / b; }\n"
    "static int32_t mod_i32(int32_t a, int32_t b) { return a == INT32_MIN && b == -1 ? 0 : a % b; }\n"
    "static int64_t div_i64(int64_t a, int64_t b) { return a == INT64_MIN && b == -1 ? a : a / b; }\n"
    "static int64_t mod_i64(int64_t a, int64_t b) { return a == INT64_MIN && b == -1 ? 0 : a % b; }\n"
    "static void pr_s(FILE *f, int64_t v) { fprintf(f, \"%lld\", (long long)v); }\n"
    "static void pr_u(FILE *f, uint64_t v) { fprintf(f, \"%llu\", (unsigned long long)v); }\n"
    "static void pr_b(FILE *f, bool v) { fputs(v ? \"1\" : \"0\", f); }\n";

static void rc(Gen *g, Buf *b, const Node *n);
static void rc_as(Gen *g, Buf *b, const Node *n, Ty t);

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
    if (div != g->panic_node) {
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
            bprintf(b, "%s(%s, ", e->ty == T_BOOL ? "pr_b" : TY[e->ty].sgn ? "pr_s" : "pr_u", f);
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
        bprintf(b, "v_%s = ", v->name);
        rc_as(g, b, s->e, v->ty);
        bputs(b, ";\n");
        break;
    case S_CHAIN:
        bprintf(b, "{ %s acc = ", TY[v->ty].ctype);
        rc_as(g, b, s->e, v->ty);
        bputs(b, ";\n");
        for (i = 0; i < s->nsteps; i++) {
            indent(b, depth + 2);
            bputs(b, "acc = ");
            rc_as(g, b, s->steps[i], v->ty);
            bputs(b, ";\n");
        }
        indent(b, depth + 2);
        bprintf(b, "v_%s = acc; }\n", v->name);
        break;
    case S_IF:
        for (i = 0; i < s->narms; i++) {
            bputs(b, i ? " else if (" : "if (");
            rc_truth(g, b, s->conds[i]);
            bputs(b, ") {\n");
            rc_block(g, b, &s->bodies[i], depth + 1);
            indent(b, depth + 1);
            bputc(b, '}');
        }
        if (s->has_else) {
            bputs(b, " else {\n");
            rc_block(g, b, &s->els, depth + 1);
            indent(b, depth + 1);
            bputc(b, '}');
        }
        bputc(b, '\n');
        break;
    case S_WHILE:
        b->n -= (size_t)(depth + 1) * 4;
        b->d[b->n] = '\0';
        rc_stmt(g, b, s->reset, depth);
        indent(b, depth + 1);
        bputs(b, "while (");
        rc_truth(g, b, s->e);
        bputs(b, ") {\n");
        rc_block(g, b, &s->body, depth + 1);
        indent(b, depth + 1);
        bputs(b, "}\n");
        break;
    case S_COMMENT:
        bprintf(b, "/* %s */\n", s->text);
        break;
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
    bputs(b, "int main(void) {\n");
    for (i = 0; i < g->nvars; i++) {
        const Var *v = &g->vars[i];
        bprintf(b, "    %s v_%s = ", TY[v->ty].ctype, v->name);
        if (v->infer) {
            rc_as(g, b, v->init_e, v->ty);
        } else if (v->ty == T_BOOL) {
            bputs(b, v->init ? "true" : "false");
        } else {
            rc_lit(b, v->ty, v->init);
        }
        bputs(b, ";\n");
    }
    for (i = 0; i < g->nvars; i++) bprintf(b, "    (void)v_%s;\n", g->vars[i].name);
    rc_block(g, b, &g->top, 0);
    bputs(b, "    return 0;\n}\n");
}

/* ------------------------------------------------------------------------ */
/* One program                                                              */
/* ------------------------------------------------------------------------ */

/* The deliberate division by zero that ends a quarter of the programs (unless
 * --no-panics): `GET TO THE CHOPPER v HERE IS MY INVITATION a / (z - z)`, an
 * assignment, so nothing is printed by the statement itself. */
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
    g->panic_node = div->op == OP_ADD ? div->b : div;
    block_push(g, &g->top, s);
}

/* Generate program `index` (to be compiled from `path`); returns the number
 * of expressions and sets *exit_code (1 when it ends in a panic). */
static unsigned generate(const Opts *o, unsigned index, const char *path, Buf *arnold, Buf *oracle, Buf *exp_out,
                         Buf *exp_err, int *exit_code) {
    Gen g;
    unsigned n;
    memset(&g, 0, sizeof g);
    g.o = o;
    g.path = path;
    g.rng.s = o->seed * 0x9E3779B97F4A7C15ull + index * 0xD1B54A32D192ED03ull + 0x1234567u;
    (void)rng_next(&g.rng);
    g.env_known = true;
    gen_decls(&g);
    while (g.nexpr < o->per_prog) gen_stmts(&g, &g.top, 1);
    if (o->panics && pct(&g.rng, 25)) add_panic(&g);
    /* Re-run the whole program from the initial values: the immediate
     * execution above must agree with a clean run. */
    {
        Buf first_out = g.out, first_err = g.err;
        int i;
        memset(&g.out, 0, sizeof g.out);
        memset(&g.err, 0, sizeof g.err);
        for (i = 0; i < g.nvars; i++) g.vars[i].val = g.vars[i].init;
        exec_block(&g, &g.top);
        if (g.panic_node && !g.panicked) die("internal: the deliberate division by zero did not divide by zero");
        /* (the first run never executed the panic statement, which prints nothing) */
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
    push_arg(&argv, &argc, "-w");
    push_arg(&argv, &argc, "-o");
    push_arg(&argv, &argc, f_or);
    push_arg(&argv, &argc, f_c);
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
        bprintf(&r, "program %u: %s (reproduce: gen_expr --seed %" PRIu64 " --start %u --count %u --per-prog %u%s%s)\n",
                index, base, h->o.seed, index, h->o.per_prog, h->o.per_prog,
                !h->o.untyped_sub ? " --no-untyped-sub" : "", !h->o.panics ? " --no-panics" : "");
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
          "                [--no-untyped-sub] [--no-stmts] [--no-ctrl] [--no-panics] [--quiet]\n"
          "N counts expressions; without --arnoldc only the generator and its C oracle are checked.\n",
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
        printf("gen-expr: %u programs x %u expressions (seed %" PRIu64 ", %u jobs)%s\n", h.nprogs, h.o.per_prog,
               h.o.seed, h.jobs, h.arnoldc ? "" : " - generator/oracle self-check only (no --arnoldc)");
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
    printf("gen-expr: %s: %lu expressions in %u programs (seed %" PRIu64 "): %u passed, %u failed%s, %ld s\n",
           (nfail || ngen) ? "FAIL" : "PASS", total_expr, h.nprogs, h.o.seed, npass, nfail + ngen,
           ngen ? " (including generator/oracle disagreements)" : "", (long)(time(NULL) - t0));
    if (!h.arnoldc) printf("gen-expr: no --arnoldc given: checked the generator against its C oracle only\n");
    return (nfail || ngen) ? 1 : 0;
}
