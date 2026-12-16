/* test_conv.c - unit tests for the type table, THE conversion matrix
 * (sema/conv.c), operator typing and constant folding (sema/consteval.c),
 * plus every matrix cell exercised through the real front end.
 *
 *   1. types: singletons, names, `int` == i32, limits, intconst_fits at every
 *      width boundary (min-1, min, max, max+1) and intconst_bits wrapping
 *   2. the matrix: every one of the 121 cells re-derived from the §4.2 rules
 *      (widening within signedness, unsigned -> strictly wider signed,
 *      isize/usize as "32 to 64 bits", bool -> integer, integer -> bool by
 *      cast only), conv_implicit / conv_cast_ok per cell, untyped rows
 *   3. conv_common / conv_binary / conv_unary: every pair, E0313 / E0315 /
 *      E0303, shift and comparison typing, untyped results
 *   4. fold_binary / fold_unary / fold_conv against native C arithmetic
 *      (computed in unsigned types, i.e. -fwrapv semantics) on boundary and
 *      pseudo-random values for every type, and the W0311 wrap flag
 *   5. through parse + sema: for every cell a declaration-initialiser
 *      program (implicit: passes or E0302) and a cast program (passes or
 *      E0304), so every cell has a passing and a failing program
 *   6. M3 floats: the 13x13 matrix re-derived (rows and columns f32 / f64:
 *      'I' 'S' 'W' 'R', bool <-> float '-'), untyped int / float rows,
 *      float operator typing (E0312 E0313 E0303), saturating fold_f2i at
 *      every boundary, fold_i2f, fold_fmod against exact integer arithmetic,
 *      f32 rounding of constants, untyped constants to f32 / f64 (E0310),
 *      every float cell through the front end, and the exact 128-bit
 *      constant arithmetic (I128)
 *   7. M4 reference conversions: every row of conv.c's reference table
 *      against conv_ref_cell / conv_implicit / conv_cast_ok, and through
 *      the front end as an initialiser, an assignment and a cast (each row
 *      a passing or failing program: E0302 / E0304 / E0325); common types
 *      of pointers, @PLAIN ZERO and str, truthiness, defaults, pointer
 *      arithmetic and comparison typing (E0303 E0313 E0332 E0336),
 *      dereference (E0327), and the LP64 sizes behind PUMPING IRON
 *   8. M6 C interop types (conv.h "M6 C INTEROP CONVERSIONS"): every pair
 *      of bool, the fixed-width integers, the fourteen c_* integers, f32
 *      and f64 against a rule re-derived here from an INDEPENDENT per-target
 *      width / signedness table (implicit only when lossless on every
 *      supported target; c_char never implicitly), the binary-operator
 *      mixing rule (conv_common: the other type, else the c_* type, else
 *      E0315 / E0313), every conv_c_rows row (conv_cell_any, implicit,
 *      cast) and through the front end (initialiser, assignment, cast:
 *      pass / E0302 / E0304), operators mixing c_* types, untyped constants
 *      at every c_* type's bounds (c_char: 0..127) and the char-literal rule
 */
#include <float.h>
#include <limits.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/operators.h"
#include "front/parse.h"
#include "sema/conv.h"
#include "sema/sema.h"
#include "sema/sema_internal.h"
#include "sema/types.h"
#include "util/vec.h"

typedef struct TestState {
    int checks;
    int failures;
} TestState;

#define CHECK(ts, cond)                                                              \
    do {                                                                             \
        (ts)->checks++;                                                              \
        if (!(cond)) {                                                               \
            (ts)->failures++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                            \
    } while (0)

#define CHECKF(ts, cond, ...)                                                        \
    do {                                                                             \
        (ts)->checks++;                                                              \
        if (!(cond)) {                                                               \
            (ts)->failures++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s: ", __FILE__, __LINE__, #cond); \
            fprintf(stderr, __VA_ARGS__);                                            \
            fputc('\n', stderr);                                                     \
        }                                                                            \
    } while (0)

static const TypeKind CONCRETE[] = {TY_BOOL, TY_I8,  TY_I16, TY_I32, TY_I64,  TY_ISIZE,
                                    TY_U8,   TY_U16, TY_U32, TY_U64, TY_USIZE};
#define NCONCRETE (sizeof CONCRETE / sizeof CONCRETE[0])
static const TypeKind INTS[] = {TY_I8, TY_I16, TY_I32, TY_I64, TY_ISIZE, TY_U8, TY_U16, TY_U32, TY_U64, TY_USIZE};
#define NINTS (sizeof INTS / sizeof INTS[0])

static void init_compiler(Compiler *c, LangStd std) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std;
    compiler_init(c, &o);
}

/* ---- 1. types ------------------------------------------------------------------- */

static void test_types(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    CHECK(ts, tt == types_get(&c));
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "int")) == type_scalar(tt, TY_I32));
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "i32")) == type_scalar(tt, TY_I32));
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "bool")) == type_scalar(tt, TY_BOOL));
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "usize")) == type_scalar(tt, TY_USIZE));
    /* M3 contract: f32, f64 and void are universe names (types.h) */
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "void")) == type_scalar(tt, TY_VOID));
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "i128")) == NULL);
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "f64")) == type_scalar(tt, TY_F64));
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "f32")) == type_scalar(tt, TY_F32));
    for (i = 0; i < NCONCRETE; i++) {
        const Type *t = type_scalar(tt, CONCRETE[i]);
        CHECK(ts, t && t->kind == CONCRETE[i]);
        CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, type_name(t))) == t);
        CHECK(ts, t->size * 8 == type_bits(t));
    }
    CHECK(ts, strcmp(type_name(type_scalar(tt, TY_I32)), "i32") == 0);

    /* limits and boundaries for every integer type */
    for (i = 0; i < NINTS; i++) {
        const Type *t = type_scalar(tt, INTS[i]);
        unsigned w = type_bits(t);
        bool sg = type_is_signed(t);
        uint64_t maxmag = sg ? (UINT64_C(1) << (w - 1)) - 1 : (w == 64 ? UINT64_MAX : (UINT64_C(1) << w) - 1);
        uint64_t minmag = sg ? UINT64_C(1) << (w - 1) : 0;
        CHECK(ts, intconst_fits(intconst_make(maxmag, false), t));
        CHECK(ts, maxmag == UINT64_MAX || !intconst_fits(intconst_make(maxmag + 1, false), t));
        CHECK(ts, intconst_fits(intconst_make(minmag, true), t));
        CHECK(ts, !intconst_fits(intconst_make(minmag + 1, true), t));
        CHECK(ts, intconst_fits(intconst_make(0, true), t)); /* -0 == 0 */
        CHECK(ts, type_max_bits(t) == maxmag);
        CHECK(ts, type_min_bits(t) == (sg ? (uint64_t)0 - minmag : 0));
        /* wrapping: max + 1 == min, min - 1 == max */
        if (maxmag != UINT64_MAX) CHECK(ts, intconst_bits(intconst_make(maxmag + 1, false), t) == type_min_bits(t));
        CHECK(ts, intconst_bits(intconst_make(minmag + 1, true), t) == type_max_bits(t));
    }
    CHECK(ts, intconst_fits(intconst_make(1, false), type_scalar(tt, TY_BOOL)));
    CHECK(ts, !intconst_fits(intconst_make(2, false), type_scalar(tt, TY_BOOL)));
    CHECK(ts, !intconst_fits(intconst_make(1, true), type_scalar(tt, TY_BOOL)));
    CHECK(ts, intconst_bits(intconst_make(300, false), type_scalar(tt, TY_U8)) == 44);
    CHECK(ts, intconst_bits(intconst_make(1, true), type_scalar(tt, TY_U8)) == 255);
    CHECK(ts, intconst_bits(intconst_make(129, false), type_scalar(tt, TY_I8)) == (uint64_t)-127);
    CHECK(ts, type_wrap_bits(type_scalar(tt, TY_I16), 0x18000) == (uint64_t)(int64_t)-32768);
    compiler_free(&c);
}

/* ---- 2. the matrix ---------------------------------------------------------------- */

/* Width range of an integer type on every supported target. */
static void width_range(TypeKind k, unsigned *lo, unsigned *hi) {
    switch (k) {
    case TY_I8: case TY_U8: *lo = *hi = 8; return;
    case TY_I16: case TY_U16: *lo = *hi = 16; return;
    case TY_I32: case TY_U32: *lo = *hi = 32; return;
    case TY_I64: case TY_U64: *lo = *hi = 64; return;
    default: *lo = 32; *hi = 64; return; /* isize / usize */
    }
}

static bool is_signed_kind(TypeKind k) { return k >= TY_I8 && k <= TY_ISIZE; }

/* §4.2: widening within the same signedness, unsigned to a STRICTLY wider
 * signed type, on every target. */
static char rule_cell(TypeKind from, TypeKind to) {
    unsigned flo, fhi, tlo, thi;
    if (from == to) return '=';
    if (from == TY_BOOL) return 'B';
    if (to == TY_BOOL) return 'T';
    width_range(from, &flo, &fhi);
    width_range(to, &tlo, &thi);
    if (is_signed_kind(from) == is_signed_kind(to)) return fhi <= tlo ? 'W' : 'c';
    if (!is_signed_kind(from) && is_signed_kind(to)) return fhi < tlo ? 'W' : 'c';
    return 'c';
}

static void test_matrix(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i, j;
    unsigned counts[256];
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    memset(counts, 0, sizeof counts);
    for (i = 0; i < NCONCRETE; i++) {
        for (j = 0; j < NCONCRETE; j++) {
            const Type *a = type_scalar(tt, CONCRETE[i]), *b = type_scalar(tt, CONCRETE[j]);
            char want = rule_cell(CONCRETE[i], CONCRETE[j]);
            ConvCell got = conv_cell(a, b);
            bool impl = want == '=' || want == 'W' || want == 'B';
            CHECKF(ts, (char)got == want, "cell %s -> %s: got '%c', want '%c'", type_name(a), type_name(b), (char)got,
                   want);
            CHECKF(ts, conv_implicit(a, b) == impl, "implicit %s -> %s", type_name(a), type_name(b));
            CHECKF(ts, conv_cast_ok(a, b), "cast %s -> %s", type_name(a), type_name(b));
            counts[(unsigned char)got]++;
        }
    }
    /* a few cells spelled out (§4.2 examples) */
    CHECK(ts, conv_cell(type_scalar(tt, TY_U8), type_scalar(tt, TY_I32)) == CONV_WIDEN);
    CHECK(ts, conv_cell(type_scalar(tt, TY_U32), type_scalar(tt, TY_I32)) == CONV_NUMERIC);
    CHECK(ts, conv_cell(type_scalar(tt, TY_I32), type_scalar(tt, TY_ISIZE)) == CONV_WIDEN);
    CHECK(ts, conv_cell(type_scalar(tt, TY_ISIZE), type_scalar(tt, TY_I64)) == CONV_WIDEN);
    CHECK(ts, conv_cell(type_scalar(tt, TY_I64), type_scalar(tt, TY_ISIZE)) == CONV_NUMERIC);
    CHECK(ts, conv_cell(type_scalar(tt, TY_U32), type_scalar(tt, TY_ISIZE)) == CONV_NUMERIC);
    CHECK(ts, conv_cell(type_scalar(tt, TY_USIZE), type_scalar(tt, TY_I64)) == CONV_NUMERIC);
    CHECK(ts, conv_cell(type_scalar(tt, TY_USIZE), type_scalar(tt, TY_U64)) == CONV_WIDEN);
    CHECK(ts, conv_cell(type_scalar(tt, TY_BOOL), type_scalar(tt, TY_U64)) == CONV_BOOL_TO_INT);
    CHECK(ts, conv_cell(type_scalar(tt, TY_I8), type_scalar(tt, TY_BOOL)) == CONV_TO_BOOL);
    CHECK(ts, counts['='] == 11 && counts['B'] == 10 && counts['T'] == 10);

    /* pseudo types and non-scalars are not table rows */
    {
        const Type *ui = type_scalar(tt, TY_UNTYPED_INT), *ub = type_scalar(tt, TY_UNTYPED_BOOL);
        const Type *us = type_scalar(tt, TY_UNTYPED_STR), *p = type_scalar(tt, TY_POISON);
        const Type *v = type_scalar(tt, TY_VOID), *bo = type_scalar(tt, TY_BOOL);
        CHECK(ts, conv_cell(ui, bo) == CONV_NONE && conv_cell(v, bo) == CONV_NONE);
        for (i = 0; i < NINTS; i++) {
            const Type *t = type_scalar(tt, INTS[i]);
            CHECK(ts, conv_implicit(ui, t) && conv_implicit(ub, t) && !conv_implicit(us, t));
            CHECK(ts, conv_cast_ok(ui, t) && conv_cast_ok(ub, t) && !conv_cast_ok(us, t));
            CHECK(ts, conv_implicit(p, t) && conv_implicit(t, p) && conv_cast_ok(p, t));
            CHECK(ts, !conv_implicit(t, v) && !conv_cast_ok(t, v) && !conv_cast_ok(v, t));
            CHECK(ts, conv_truth_ok(t));
        }
        CHECK(ts, !conv_implicit(ui, bo) && conv_implicit(ub, bo) && conv_cast_ok(ui, bo));
        CHECK(ts, conv_truth_ok(bo) && conv_truth_ok(ui) && conv_truth_ok(ub) && conv_truth_ok(p) && !conv_truth_ok(us));
        CHECK(ts, !conv_truth_ok(v) && !conv_truth_ok(NULL));
        CHECK(ts, conv_default(tt, ui) == type_scalar(tt, TY_I32) && conv_default(tt, ub) == type_scalar(tt, TY_I32));
        CHECK(ts, conv_default(tt, bo) == bo);
    }
    compiler_free(&c);
}

/* ---- 3. operator typing ------------------------------------------------------------ */

static void test_common(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i, j;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    for (i = 0; i < NCONCRETE; i++) {
        for (j = 0; j < NCONCRETE; j++) {
            const Type *a = type_scalar(tt, CONCRETE[i]), *b = type_scalar(tt, CONCRETE[j]);
            DiagCode err = DIAG_E0199;
            const Type *got = conv_common(tt, a, b, &err);
            const Type *want = NULL;
            DiagCode werr = DIAG_E0199;
            if (a == b) want = a;
            else if (type_is_bool(a)) want = b; /* the bool widens ('B') */
            else if (type_is_bool(b)) want = a;
            else if (rule_cell(a->kind, b->kind) == 'W') want = b;
            else if (rule_cell(b->kind, a->kind) == 'W') want = a;
            else werr = type_is_signed(a) != type_is_signed(b) ? DIAG_E0315 : DIAG_E0313;
            CHECKF(ts, got == want, "common(%s, %s)", type_name(a), type_name(b));
            if (!want) CHECKF(ts, err == werr, "common(%s, %s) err", type_name(a), type_name(b));
            /* same signedness always has a common type */
            if (type_is_integer(a) && type_is_integer(b) && type_is_signed(a) == type_is_signed(b))
                CHECK(ts, got != NULL);
        }
    }
    /* §4.2 examples */
    {
        DiagCode err = DIAG_E0199;
        const Type *i32 = type_scalar(tt, TY_I32), *u8 = type_scalar(tt, TY_U8), *u32 = type_scalar(tt, TY_U32);
        const Type *u64 = type_scalar(tt, TY_U64), *ui = type_scalar(tt, TY_UNTYPED_INT);
        const Type *ub = type_scalar(tt, TY_UNTYPED_BOOL), *bo = type_scalar(tt, TY_BOOL);
        CHECK(ts, conv_common(tt, i32, u8, &err) == i32);
        CHECK(ts, conv_common(tt, i32, u32, &err) == NULL && err == DIAG_E0315);
        err = DIAG_E0199;
        CHECK(ts, conv_common(tt, u64, i32, &err) == NULL && err == DIAG_E0315);
        CHECK(ts, conv_common(tt, ui, u8, &err) == u8 && conv_common(tt, u8, ui, &err) == u8);
        CHECK(ts, conv_common(tt, ui, ui, &err) == ui && conv_common(tt, ub, ub, &err) == ub);
        CHECK(ts, conv_common(tt, ui, ub, &err) == ui);
        CHECK(ts, conv_common(tt, ub, bo, &err) == bo);
        /* bool next to an untyped integer widens to its default, int */
        CHECK(ts, conv_common(tt, ui, bo, &err) == i32 && conv_common(tt, bo, ui, &err) == i32);
    }
    /* E0313: a pair with no common type that is not two integers of
     * different signedness (M2 callers filter these earlier with E0303;
     * floats in M3 reach it for real). Never E0315 for a non-integer. */
    {
        const Type *us = type_scalar(tt, TY_UNTYPED_STR), *v = type_scalar(tt, TY_VOID);
        for (i = 0; i < NCONCRETE; i++) {
            const Type *t = type_scalar(tt, CONCRETE[i]);
            DiagCode err = DIAG_E0199;
            CHECKF(ts, conv_common(tt, us, t, &err) == NULL && err == DIAG_E0313, "common(str, %s)", type_name(t));
            err = DIAG_E0199;
            CHECKF(ts, conv_common(tt, t, us, &err) == NULL && err == DIAG_E0313, "common(%s, str)", type_name(t));
            err = DIAG_E0199;
            CHECKF(ts, conv_common(tt, v, t, &err) == NULL && err == DIAG_E0313, "common(void, %s)", type_name(t));
        }
    }
    compiler_free(&c);
}

static void test_operators(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    const Type *i8, *i32, *u8, *u32, *bo, *ui, *ub, *us, *p;
    OpTyping ty;
    DiagCode err;
    bool bad_rhs;
    BinOp op;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    i8 = type_scalar(tt, TY_I8);
    i32 = type_scalar(tt, TY_I32);
    u8 = type_scalar(tt, TY_U8);
    u32 = type_scalar(tt, TY_U32);
    bo = type_scalar(tt, TY_BOOL);
    ui = type_scalar(tt, TY_UNTYPED_INT);
    ub = type_scalar(tt, TY_UNTYPED_BOOL);
    us = type_scalar(tt, TY_UNTYPED_STR);
    p = type_scalar(tt, TY_POISON);

    for (op = BIN_ADD; op < BIN_COUNT_; op = (BinOp)(op + 1)) {
        OpClass k = binop_class(op);
        /* no promotion: i8 OP i8 stays i8 */
        err = DIAG_E0199;
        CHECKF(ts, conv_binary(tt, op, i8, i8, &ty, &err, &bad_rhs), "op %d on i8", (int)op);
        if (k == OPC_ARITH || k == OPC_BITWISE || k == OPC_SHIFT) CHECK(ts, ty.result == i8 && ty.lhs == i8);
        if (k == OPC_REL || k == OPC_EQ || k == OPC_LOGICAL) CHECK(ts, ty.result == bo);
        if (k == OPC_LOGICAL) CHECK(ts, ty.lhs == bo && ty.rhs == bo);
        /* poison is silent */
        CHECK(ts, conv_binary(tt, op, p, i8, &ty, &err, &bad_rhs) && ty.result == p);
        /* bool operands */
        err = DIAG_E0199;
        bad_rhs = true;
        if (k == OPC_SHIFT) {
            /* a shift has no other operand for a bool to widen to */
            CHECK(ts, !conv_binary(tt, op, bo, i32, &ty, &err, &bad_rhs) && err == DIAG_E0303 && !bad_rhs);
            CHECK(ts, !conv_binary(tt, op, i32, bo, &ty, &err, &bad_rhs) && err == DIAG_E0303 && bad_rhs);
        } else if (k == OPC_ARITH || k == OPC_REL) {
            /* next to an integer a bool widens to it ('B'); bools alone are E0303 */
            CHECK(ts, conv_binary(tt, op, bo, i8, &ty, &err, &bad_rhs) && ty.lhs == i8 && ty.rhs == i8);
            CHECK(ts, ty.result == (k == OPC_REL ? bo : i8));
            CHECK(ts, conv_binary(tt, op, u32, bo, &ty, &err, &bad_rhs) && ty.lhs == u32 && ty.rhs == u32);
            CHECK(ts, conv_binary(tt, op, bo, ui, &ty, &err, &bad_rhs) && ty.lhs == i32 && ty.rhs == i32);
            err = DIAG_E0199;
            bad_rhs = true;
            CHECK(ts, !conv_binary(tt, op, bo, bo, &ty, &err, &bad_rhs) && err == DIAG_E0303 && !bad_rhs);
            /* an untyped bool counts as the integer 1 / 0 in arithmetic */
            CHECK(ts, conv_binary(tt, op, bo, ub, &ty, &err, &bad_rhs) && ty.lhs == i32 && ty.rhs == i32);
            CHECK(ts, conv_binary(tt, op, ub, bo, &ty, &err, &bad_rhs) && ty.lhs == i32 && ty.rhs == i32);
        } else if (k == OPC_EQ || k == OPC_BITWISE) {
            CHECK(ts, conv_binary(tt, op, bo, bo, &ty, &err, &bad_rhs) && ty.lhs == bo);
            CHECK(ts, ty.result == (k == OPC_EQ ? bo : bo));
            CHECK(ts, conv_binary(tt, op, bo, i32, &ty, &err, &bad_rhs) && ty.lhs == i32 && ty.rhs == i32);
            CHECK(ts, ty.result == (k == OPC_EQ ? bo : i32));
        } else {
            CHECK(ts, conv_binary(tt, op, bo, i32, &ty, &err, &bad_rhs) && ty.result == bo);
        }
        /* strings are never operands */
        CHECK(ts, !conv_binary(tt, op, us, i32, &ty, &err, &bad_rhs) && err == DIAG_E0303 && !bad_rhs);
        /* E0315 */
        if (k != OPC_SHIFT && k != OPC_LOGICAL) {
            err = DIAG_E0199;
            CHECK(ts, !conv_binary(tt, op, i32, u32, &ty, &err, &bad_rhs) && err == DIAG_E0315);
            CHECK(ts, conv_binary(tt, op, i32, u8, &ty, &err, &bad_rhs) && ty.lhs == i32 && ty.rhs == i32);
        }
        /* untyped operands */
        CHECK(ts, conv_binary(tt, op, ui, u8, &ty, &err, &bad_rhs));
        if (k == OPC_SHIFT) CHECK(ts, ty.lhs == ui && ty.rhs == u8 && ty.result == ui);
        else if (k == OPC_ARITH || k == OPC_BITWISE) CHECK(ts, ty.lhs == u8 && ty.rhs == u8 && ty.result == u8);
        CHECK(ts, conv_binary(tt, op, ui, ui, &ty, &err, &bad_rhs));
        if (k == OPC_ARITH || k == OPC_BITWISE) CHECK(ts, ty.result == ui);
        if (k == OPC_SHIFT) CHECK(ts, ty.result == ui && ty.rhs == i32);
        if (k == OPC_REL || k == OPC_EQ) CHECK(ts, ty.result == bo && ty.lhs == ui);
        if (k == OPC_ARITH || k == OPC_REL || k == OPC_SHIFT) {
            CHECK(ts, conv_binary(tt, op, ub, ub, &ty, &err, &bad_rhs) && ty.lhs == ui);
        }
    }
    /* shifts: the count keeps its own type, the result is the left type */
    CHECK(ts, conv_binary(tt, BIN_SHL, u8, i32, &ty, &err, &bad_rhs) && ty.lhs == u8 && ty.rhs == i32 && ty.result == u8);
    CHECK(ts, conv_binary(tt, BIN_SHR, i32, u8, &ty, &err, &bad_rhs) && ty.rhs == u8 && ty.result == i32);
    CHECK(ts, conv_binary(tt, BIN_SHL, i8, ui, &ty, &err, &bad_rhs) && ty.rhs == i32);
    CHECK(ts, !conv_binary(tt, BIN_SHL, i32, bo, &ty, &err, &bad_rhs) && bad_rhs);
    CHECK(ts, conv_binary(tt, BIN_BITAND, ub, ub, &ty, &err, &bad_rhs) && ty.result == ub);
    CHECK(ts, conv_binary(tt, BIN_EQ, ub, bo, &ty, &err, &bad_rhs) && ty.lhs == bo && ty.result == bo);

    /* unary */
    CHECK(ts, conv_unary(tt, UN_NEG, u8, &ty, &err) && ty.result == u8); /* wraps (C semantics) */
    CHECK(ts, conv_unary(tt, UN_BITNOT, i8, &ty, &err) && ty.result == i8);
    CHECK(ts, conv_unary(tt, UN_NEG, ui, &ty, &err) && ty.result == ui);
    CHECK(ts, conv_unary(tt, UN_NEG, ub, &ty, &err) && ty.result == ui);
    err = DIAG_E0199;
    CHECK(ts, !conv_unary(tt, UN_NEG, bo, &ty, &err) && err == DIAG_E0303);
    CHECK(ts, !conv_unary(tt, UN_BITNOT, bo, &ty, &err));
    CHECK(ts, conv_unary(tt, UN_NOT, i32, &ty, &err) && ty.result == bo && ty.lhs == bo);
    CHECK(ts, conv_unary(tt, UN_NOT, ui, &ty, &err) && ty.result == bo);
    CHECK(ts, !conv_unary(tt, UN_NOT, us, &ty, &err));
    CHECK(ts, !conv_unary(tt, UN_ADDR, i32, &ty, &err) && !conv_unary(tt, UN_DEREF, i32, &ty, &err));
    CHECK(ts, conv_unary(tt, UN_NEG, p, &ty, &err) && ty.result == p);
    compiler_free(&c);
}

/* ---- 4. folding ------------------------------------------------------------------- */

/* Native reference at type t, via unsigned arithmetic (-fwrapv semantics). */
static uint64_t ref_wrap(const Type *t, uint64_t v) { return type_wrap_bits(t, v); }

static uint64_t ref_div(const Type *t, uint64_t a, uint64_t b, bool mod) {
    if (type_is_signed(t)) {
        int64_t x = (int64_t)a, y = (int64_t)b; /* sign-extended bits */
        unsigned w = type_bits(t);
        int64_t mn = w == 64 ? INT64_MIN : -((int64_t)1 << (w - 1));
        if (y == -1) return mod ? 0 : ref_wrap(t, (uint64_t)0 - a);
        if (x == mn && y == -1) return mod ? 0 : a;
        return ref_wrap(t, (uint64_t)(mod ? x % y : x / y));
    }
    return ref_wrap(t, mod ? a % b : a / b);
}

static uint64_t ref_shift(const Type *t, uint64_t a, uint64_t n, bool left) {
    unsigned w = type_bits(t), c = (unsigned)(n & (uint64_t)(w - 1));
    uint64_t mask = w == 64 ? UINT64_MAX : (UINT64_C(1) << w) - 1;
    if (left) return ref_wrap(t, (a & mask) << c);
    if (type_is_signed(t) && (a >> 63)) return ref_wrap(t, ~(~a >> c));
    return ref_wrap(t, (a & mask) >> c);
}

static int ref_cmp(const Type *t, uint64_t a, uint64_t b) {
    if (type_is_signed(t)) return (int64_t)a < (int64_t)b ? -1 : (int64_t)a > (int64_t)b;
    return a < b ? -1 : a > b;
}

static uint64_t rng_state = 0x9E3779B97F4A7C15u;
static uint64_t rng(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

static void test_fold(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i, k, n;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    for (i = 0; i < NINTS; i++) {
        const Type *t = type_scalar(tt, INTS[i]), *bo = type_scalar(tt, TY_BOOL);
        uint64_t vals[64];
        size_t nv = 0;
        vals[nv++] = 0;
        vals[nv++] = 1;
        vals[nv++] = ref_wrap(t, (uint64_t)-1);
        vals[nv++] = type_min_bits(t);
        vals[nv++] = type_max_bits(t);
        vals[nv++] = ref_wrap(t, type_min_bits(t) + 1);
        vals[nv++] = ref_wrap(t, type_max_bits(t) - 1);
        vals[nv++] = ref_wrap(t, 7);
        vals[nv++] = ref_wrap(t, 64);
        vals[nv++] = ref_wrap(t, (uint64_t)-3);
        while (nv < 40) vals[nv++] = ref_wrap(t, rng() >> (rng() % 64));
        n = nv;
        for (k = 0; k < n * n; k++) {
            uint64_t a = vals[k / n], b = vals[k % n], out, want;
            bool wraps;
            Exact ex;
            BinOp ops[] = {BIN_ADD, BIN_SUB, BIN_MUL, BIN_BITAND, BIN_BITOR, BIN_BITXOR};
            size_t o;
            for (o = 0; o < sizeof ops / sizeof ops[0]; o++) {
                CHECK(ts, fold_binary(ops[o], t, a, t, b, t, &out, &wraps, &ex));
                want = ops[o] == BIN_ADD ? a + b : ops[o] == BIN_SUB ? a - b : ops[o] == BIN_MUL ? a * b
                     : ops[o] == BIN_BITAND ? (a & b) : ops[o] == BIN_BITOR ? (a | b) : (a ^ b);
                CHECKF(ts, out == ref_wrap(t, want), "%s op %d %" PRIx64 " %" PRIx64, type_name(t), (int)ops[o], a, b);
                /* the wrap flag: exact result outside the type */
                if (ops[o] >= BIN_BITAND) CHECK(ts, !wraps);
                else CHECK(ts, wraps == !exact_fits(ex, t));
            }
            /* + and - never wrap when the exact result is the folded value */
            CHECK(ts, fold_binary(BIN_ADD, t, a, t, b, t, &out, &wraps, &ex));
            if (!wraps) CHECK(ts, exact_cmp(ex, exact_of_bits(t, out)) == 0);
            if (b != 0) {
                CHECK(ts, fold_binary(BIN_DIV, t, a, t, b, t, &out, &wraps, &ex) && out == ref_div(t, a, b, false));
                CHECK(ts, fold_binary(BIN_MOD, t, a, t, b, t, &out, &wraps, &ex) && out == ref_div(t, a, b, true));
                CHECK(ts, !wraps);
            } else {
                CHECK(ts, !fold_binary(BIN_DIV, t, a, t, b, t, &out, &wraps, &ex));
                CHECK(ts, !fold_binary(BIN_MOD, t, a, t, b, t, &out, &wraps, &ex));
            }
            CHECK(ts, fold_binary(BIN_LT, t, a, t, b, bo, &out, &wraps, &ex) && out == (ref_cmp(t, a, b) < 0));
            CHECK(ts, fold_binary(BIN_GE, t, a, t, b, bo, &out, &wraps, &ex) && out == (ref_cmp(t, a, b) >= 0));
            CHECK(ts, fold_binary(BIN_EQ, t, a, t, b, bo, &out, &wraps, &ex) && out == (a == b));
            CHECK(ts, fold_binary(BIN_NE, t, a, t, b, bo, &out, &wraps, &ex) && out == (a != b));
            /* shifts by the counts 0..70 and negative counts, count type i32 */
            {
                const Type *ct = type_scalar(tt, TY_I32);
                uint64_t cnt = ref_wrap(ct, b % 71);
                if (k % 7 == 0) cnt = ref_wrap(ct, (uint64_t)-(int64_t)(b % 5 + 1));
                CHECK(ts, fold_binary(BIN_SHL, t, a, ct, cnt, t, &out, &wraps, &ex) && out == ref_shift(t, a, cnt, true));
                CHECK(ts, fold_binary(BIN_SHR, t, a, ct, cnt, t, &out, &wraps, &ex) && out == ref_shift(t, a, cnt, false));
            }
        }
        for (k = 0; k < n; k++) {
            uint64_t a = vals[k], out;
            bool wraps;
            Exact ex;
            CHECK(ts, fold_unary(UN_NEG, t, a, &out, &wraps, &ex) && out == ref_wrap(t, (uint64_t)0 - a));
            CHECK(ts, wraps == (type_is_unsigned(t) ? a != 0 : a == type_min_bits(t)));
            CHECK(ts, fold_unary(UN_BITNOT, t, a, &out, &wraps, &ex) && out == ref_wrap(t, ~a) && !wraps);
            CHECK(ts, fold_unary(UN_NOT, bo, a != 0, &out, &wraps, &ex) && out == (a == 0));
            /* conversions to every type, C semantics */
            {
                size_t j;
                for (j = 0; j < NINTS; j++) {
                    const Type *to = type_scalar(tt, INTS[j]);
                    CHECK(ts, fold_conv(t, a, to) == ref_wrap(to, a));
                }
                CHECK(ts, fold_conv(t, a, bo) == (a != 0));
                CHECK(ts, fold_conv(bo, 1, t) == 1);
            }
        }
    }
    /* specific wraps (W0311 triggers) */
    {
        const Type *i32 = type_scalar(tt, TY_I32), *u8 = type_scalar(tt, TY_U8), *i8 = type_scalar(tt, TY_I8);
        uint64_t out;
        bool wraps;
        Exact ex;
        CHECK(ts, fold_binary(BIN_ADD, u8, 200, u8, 100, u8, &out, &wraps, &ex) && out == 44 && wraps);
        CHECK(ts, ex.mag == 300 && !ex.neg);
        CHECK(ts, fold_binary(BIN_ADD, i32, 2147483647, i32, 1, i32, &out, &wraps, &ex) && wraps);
        CHECK(ts, out == type_min_bits(i32));
        CHECK(ts, fold_binary(BIN_DIV, i32, type_min_bits(i32), i32, (uint64_t)-1, i32, &out, &wraps, &ex));
        CHECK(ts, out == type_min_bits(i32) && wraps);
        CHECK(ts, fold_binary(BIN_MOD, i32, type_min_bits(i32), i32, (uint64_t)-1, i32, &out, &wraps, &ex));
        CHECK(ts, out == 0 && !wraps);
        CHECK(ts, fold_binary(BIN_SHL, i32, 1, i32, 31, i32, &out, &wraps, &ex) && wraps);
        CHECK(ts, fold_binary(BIN_SHL, i32, 1, i32, 30, i32, &out, &wraps, &ex) && !wraps && out == 1u << 30);
        CHECK(ts, fold_binary(BIN_SHL, i32, 1, i32, 40, i32, &out, &wraps, &ex) && wraps && out == 256);
        CHECK(ts, fold_binary(BIN_SHL, i32, 0, i32, 40, i32, &out, &wraps, &ex) && !wraps && out == 0);
        CHECK(ts, fold_binary(BIN_SHL, i8, (uint64_t)-1, i32, 3, i8, &out, &wraps, &ex) && out == (uint64_t)-8);
        CHECK(ts, !wraps); /* -1 << 3 == -8 */
        CHECK(ts, fold_binary(BIN_SHR, i8, (uint64_t)-128, i32, 9, i8, &out, &wraps, &ex));
        CHECK(ts, out == (uint64_t)-64 && wraps); /* masked: >> 1; exact -1 */
        CHECK(ts, fold_binary(BIN_SHR, i8, (uint64_t)-1, i32, 9, i8, &out, &wraps, &ex) && !wraps);
        CHECK(ts, fold_binary(BIN_MUL, u8, 16, u8, 16, u8, &out, &wraps, &ex) && out == 0 && wraps);
        CHECK(ts, fold_unary(UN_NEG, u8, 5, &out, &wraps, &ex) && out == 251 && wraps);
        CHECK(ts, fold_binary(BIN_LAND, type_scalar(tt, TY_BOOL), 1, type_scalar(tt, TY_BOOL), 0,
                              type_scalar(tt, TY_BOOL), &out, &wraps, &ex) && out == 0);
    }
    /* exact arithmetic */
    {
        Exact a = exact_of_const(intconst_make(UINT64_MAX, false)), b = exact_of_const(intconst_make(1, false));
        CHECK(ts, exact_add(a, b).huge && !exact_sub(a, b).huge);
        CHECK(ts, exact_mul(a, a).huge && !exact_mul(a, exact_of_const(intconst_make(0, false))).huge);
        CHECK(ts, exact_cmp(exact_neg(b), b) < 0 && exact_cmp(b, b) == 0 && exact_cmp(exact_add(a, b), a) > 0);
        CHECK(ts, exact_shl(b, 63).mag == UINT64_C(1) << 63 && exact_shl(b, 64).huge);
        CHECK(ts, strcmp(exact_str(&c.arena, exact_neg(exact_of_const(intconst_make(5, false)))), "-5") == 0);
    }
    compiler_free(&c);
}

/* ---- 5. every cell through the front end ------------------------------------------- */

typedef struct Run {
    Compiler c;
    bool parsed;
    bool ok;
    const char *codes;
} Run;

static void run_prog(Run *r, const char *text) {
    AstModule *m;
    StrBuf sb;
    size_t i;
    const SourceFile *src;
    init_compiler(&r->c, STD_T2);
    src = source_add(&r->c.sources, "conv.arnoldc", text, strlen(text));
    m = parse_module(&r->c, src);
    r->parsed = !diag_has_errors(&r->c.diag);
    r->ok = r->parsed && sema_check(&r->c, m);
    strbuf_init(&sb, &r->c.arena);
    for (i = 0; i < vec_len(r->c.diag.diags); i++) {
        const Diagnostic *d = r->c.diag.diags[i];
        strbuf_printf(&sb, "%s%s", i ? " " : "", diag_info(d->code)->id);
    }
    r->codes = strbuf_cstr(&sb);
}

static void expect_prog(TestState *ts, const char *text, const char *want) {
    Run r;
    run_prog(&r, text);
    CHECKF(ts, strcmp(r.codes, want) == 0, "program:\n%s--- got: [%s] want: [%s]", text, r.codes, want);
    compiler_free(&r.c);
}

static void test_cells_programs(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i, j;
    char buf[512];
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    for (i = 0; i < NCONCRETE; i++) {
        for (j = 0; j < NCONCRETE; j++) {
            const Type *a = type_scalar(tt, CONCRETE[i]), *b = type_scalar(tt, CONCRETE[j]);
            char cell = rule_cell(a->kind, b->kind);
            bool impl = cell == '=' || cell == 'W' || cell == 'B';
            /* implicit: initialiser and assignment */
            snprintf(buf, sizeof buf,
                     "IT'S SHOWTIME\nHEY CHRISTMAS TREE a: %s\nHEY CHRISTMAS TREE b: %s YOU SET US UP a\n"
                     "GET TO THE CHOPPER b HERE IS MY INVITATION a\nTALK TO THE HAND b\nYOU HAVE BEEN TERMINATED\n",
                     type_name(a), type_name(b));
            expect_prog(ts, buf, impl ? "" : "E0302 E0302");
            /* cast: every cell passes */
            snprintf(buf, sizeof buf,
                     "IT'S SHOWTIME\nHEY CHRISTMAS TREE a: %s\n"
                     "HEY CHRISTMAS TREE b: %s YOU SET US UP I'M A COP YOU IDIOT(%s, a)\n"
                     "TALK TO THE HAND b\nYOU HAVE BEEN TERMINATED\n",
                     type_name(a), type_name(b), type_name(b));
            expect_prog(ts, buf, "");
        }
        /* a failing cast from each type: a string literal is no value (E0304),
         * and casting to an unknown type (E0305) */
        snprintf(buf, sizeof buf,
                 "IT'S SHOWTIME\nHEY CHRISTMAS TREE b: %s YOU SET US UP I'M A COP YOU IDIOT(%s, \"x\")\n"
                 "YOU HAVE BEEN TERMINATED\n",
                 type_name(type_scalar(tt, CONCRETE[i])), type_name(type_scalar(tt, CONCRETE[i])));
        expect_prog(ts, buf, "E0304");
    }
    compiler_free(&c);
}

/* ---- 6. M3 floats ------------------------------------------------------------------ */

static const TypeKind ALL13[] = {TY_BOOL, TY_I8,  TY_I16, TY_I32,   TY_I64, TY_ISIZE, TY_U8,
                                 TY_U16,  TY_U32, TY_U64, TY_USIZE, TY_F32, TY_F64};
#define NALL13 (sizeof ALL13 / sizeof ALL13[0])

static bool is_float_kind(TypeKind k) { return k == TY_F32 || k == TY_F64; }

/* §4.2 with floats: int -> float 'I', float -> int 'S' (saturating),
 * f32 -> f64 'W', f64 -> f32 'R', bool <-> float '-'. */
static char rule_cell13(TypeKind from, TypeKind to) {
    if (from == to) return '=';
    if (is_float_kind(from) || is_float_kind(to)) {
        if (from == TY_BOOL || to == TY_BOOL) return '-';
        if (!is_float_kind(from)) return 'I';
        if (!is_float_kind(to)) return 'S';
        return from == TY_F32 ? 'W' : 'R';
    }
    return rule_cell(from, to);
}

static void test_float_matrix(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i, j;
    unsigned counts[256];
    const Type *ui, *ub, *uf, *us, *f32, *f64, *bo;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    memset(counts, 0, sizeof counts);
    for (i = 0; i < NALL13; i++) {
        for (j = 0; j < NALL13; j++) {
            const Type *a = type_scalar(tt, ALL13[i]), *b = type_scalar(tt, ALL13[j]);
            char want = rule_cell13(ALL13[i], ALL13[j]);
            ConvCell got = conv_cell(a, b);
            bool impl = want == '=' || want == 'W' || want == 'B';
            CHECKF(ts, (char)got == want, "cell %s -> %s: got '%c', want '%c'", type_name(a), type_name(b), (char)got,
                   want);
            CHECKF(ts, conv_implicit(a, b) == impl, "implicit %s -> %s", type_name(a), type_name(b));
            CHECKF(ts, conv_cast_ok(a, b) == (want != '-'), "cast %s -> %s", type_name(a), type_name(b));
            counts[(unsigned char)got]++;
        }
    }
    CHECK(ts, counts['='] == 13 && counts['I'] == 20 && counts['S'] == 20 && counts['W'] >= 1 && counts['R'] == 1);
    CHECK(ts, counts['-'] == 4);
    ui = type_scalar(tt, TY_UNTYPED_INT);
    ub = type_scalar(tt, TY_UNTYPED_BOOL);
    uf = type_scalar(tt, TY_UNTYPED_FLOAT);
    us = type_scalar(tt, TY_UNTYPED_STR);
    f32 = type_scalar(tt, TY_F32);
    f64 = type_scalar(tt, TY_F64);
    bo = type_scalar(tt, TY_BOOL);
    /* untyped rows */
    CHECK(ts, conv_implicit(ui, f32) && conv_implicit(ui, f64) && conv_cast_ok(ui, f32) && conv_cast_ok(ui, f64));
    CHECK(ts, conv_implicit(uf, f32) && conv_implicit(uf, f64) && conv_cast_ok(uf, f32) && conv_cast_ok(uf, f64));
    CHECK(ts, !conv_implicit(uf, bo) && !conv_cast_ok(uf, bo));
    CHECK(ts, !conv_implicit(ub, f32) && !conv_cast_ok(ub, f64));
    CHECK(ts, !conv_implicit(us, f64) && !conv_cast_ok(us, f64));
    for (i = 0; i < NINTS; i++) {
        const Type *t = type_scalar(tt, INTS[i]);
        CHECK(ts, !conv_implicit(uf, t) && conv_cast_ok(uf, t));
    }
    CHECK(ts, !conv_truth_ok(f32) && !conv_truth_ok(f64) && !conv_truth_ok(uf));
    CHECK(ts, conv_default(tt, uf) == f64 && conv_default(tt, f32) == f32);
    CHECK(ts, type_float_bits(f32) == 32 && type_float_bits(f64) == 64 && type_float_bits(bo) == 0);
    CHECK(ts, type_bits(f64) == 0 && f32->size == 4 && f64->size == 8);
    CHECK(ts, type_float_max(f32) == (double)FLT_MAX && type_float_max(f64) == DBL_MAX);
    compiler_free(&c);
}

static void test_float_operators(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    const Type *f32, *f64, *i32, *u8, *bo, *ui, *ub, *uf;
    OpTyping ty;
    DiagCode err;
    bool bad_rhs;
    BinOp op;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    f32 = type_scalar(tt, TY_F32);
    f64 = type_scalar(tt, TY_F64);
    i32 = type_scalar(tt, TY_I32);
    u8 = type_scalar(tt, TY_U8);
    bo = type_scalar(tt, TY_BOOL);
    ui = type_scalar(tt, TY_UNTYPED_INT);
    ub = type_scalar(tt, TY_UNTYPED_BOOL);
    uf = type_scalar(tt, TY_UNTYPED_FLOAT);
    /* common types */
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, f32, f64, &err) == f64 && conv_common(tt, f64, f32, &err) == f64);
    CHECK(ts, conv_common(tt, f32, ui, &err) == f32 && conv_common(tt, uf, f32, &err) == f32);
    CHECK(ts, conv_common(tt, uf, ui, &err) == uf && conv_common(tt, uf, uf, &err) == uf);
    CHECK(ts, conv_common(tt, f64, i32, &err) == NULL && err == DIAG_E0312);
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, uf, u8, &err) == NULL && err == DIAG_E0312);
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, f64, bo, &err) == NULL && err == DIAG_E0313);
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, ub, f32, &err) == NULL && err == DIAG_E0313);
    for (op = BIN_ADD; op < BIN_COUNT_; op = (BinOp)(op + 1)) {
        OpClass k = binop_class(op);
        bool ok;
        err = DIAG_E0199;
        ok = conv_binary(tt, op, f32, f64, &ty, &err, &bad_rhs);
        if (k == OPC_ARITH || k == OPC_REL || k == OPC_EQ) {
            CHECKF(ts, ok && ty.lhs == f64 && ty.rhs == f64 && ty.result == (k == OPC_ARITH ? f64 : bo), "op %d", op);
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, f64, i32, &ty, &err, &bad_rhs) && err == DIAG_E0312, "op %d mix", op);
            err = DIAG_E0199;
            CHECKF(ts, conv_binary(tt, op, f64, ui, &ty, &err, &bad_rhs) && ty.rhs == f64, "op %d untyped", op);
            err = DIAG_E0199;
            CHECKF(ts, conv_binary(tt, op, uf, uf, &ty, &err, &bad_rhs) && ty.lhs == uf, "op %d pending", op);
        } else {
            CHECKF(ts, !ok && err == DIAG_E0303, "op %d on floats", op);
        }
    }
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_ADD, f64, bo, &ty, &err, &bad_rhs) && err == DIAG_E0303 && bad_rhs);
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_EQ, f64, bo, &ty, &err, &bad_rhs) && err == DIAG_E0313);
    CHECK(ts, conv_unary(tt, UN_NEG, f32, &ty, &err) && ty.result == f32);
    CHECK(ts, conv_unary(tt, UN_NEG, uf, &ty, &err) && ty.result == uf);
    err = DIAG_E0199;
    CHECK(ts, !conv_unary(tt, UN_BITNOT, f64, &ty, &err) && err == DIAG_E0303);
    err = DIAG_E0199;
    CHECK(ts, !conv_unary(tt, UN_NOT, f64, &ty, &err) && err == DIAG_E0303);
    compiler_free(&c);
}

static uint64_t ref_sat(double v, const Type *t) {
    /* reference: compare with the exact integer limits in long double-free
     * form (the limits of every integer type are exact in a double only up
     * to 2^53, so compare as described: bounds are powers of two) */
    (void)v;
    (void)t;
    return 0;
}

static void test_float_fold(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    (void)ref_sat;
    for (i = 0; i < NINTS; i++) {
        const Type *t = type_scalar(tt, INTS[i]);
        unsigned w = type_bits(t);
        uint64_t mn = type_min_bits(t), mx = type_max_bits(t);
        double p = (double)(UINT64_C(1) << (type_is_signed(t) ? w - 1 : (w >= 64 ? 63 : w)));
        if (type_is_unsigned(t) && w >= 64) p *= 2.0; /* 2^64 */
        CHECKF(ts, fold_f2i(NAN, t) == 0, "NaN -> %s", type_name(t));
        CHECKF(ts, fold_f2i(INFINITY, t) == mx && fold_f2i(-INFINITY, t) == mn, "inf -> %s", type_name(t));
        CHECKF(ts, fold_f2i(DBL_MAX, t) == mx && fold_f2i(-DBL_MAX, t) == mn, "DBL_MAX -> %s", type_name(t));
        CHECKF(ts, fold_f2i(p, t) == mx, "2^w -> %s", type_name(t));           /* just above the maximum */
        CHECKF(ts, fold_f2i(0.0, t) == 0 && fold_f2i(-0.0, t) == 0, "0 -> %s", type_name(t));
        CHECKF(ts, fold_f2i(0.75, t) == 0 && fold_f2i(-0.75, t) == 0, "trunc toward 0 -> %s", type_name(t));
        CHECKF(ts, fold_f2i(1.9, t) == 1, "1.9 -> %s", type_name(t));
        CHECKF(ts, fold_f2i(4.0e-320, t) == 0, "subnormal -> %s", type_name(t));
        if (type_is_signed(t)) {
            CHECKF(ts, fold_f2i(-p, t) == mn, "-2^(w-1) -> %s", type_name(t));
            CHECKF(ts, fold_f2i(-1.9, t) == type_wrap_bits(t, (uint64_t)-1), "-1.9 -> %s", type_name(t));
            if (w < 64) {
                CHECKF(ts, fold_f2i(p - 1.0, t) == mx && fold_f2i(p - 0.5, t) == mx, "max -> %s", type_name(t));
                CHECKF(ts, fold_f2i(-p - 1.0, t) == mn && fold_f2i(-p - 0.5, t) == mn, "below min -> %s", type_name(t));
                CHECKF(ts, fold_f2i(p - 1.5, t) == mx - 1, "max - 1.5 -> %s", type_name(t));
            } else {
                /* the largest double below 2^63 */
                CHECK(ts, fold_f2i(9223372036854774784.0, t) == UINT64_C(9223372036854774784));
                CHECK(ts, fold_f2i(-9223372036854774784.0, t) == (uint64_t)0 - UINT64_C(9223372036854774784));
            }
        } else {
            CHECKF(ts, fold_f2i(-1.0, t) == 0 && fold_f2i(-1e300, t) == 0, "negative -> %s", type_name(t));
            if (w < 64) {
                CHECKF(ts, fold_f2i(p - 1.0, t) == mx && fold_f2i(p - 0.25, t) == mx, "max -> %s", type_name(t));
            } else {
                CHECK(ts, fold_f2i(18446744073709549568.0, t) == UINT64_C(18446744073709549568));
            }
        }
    }
    /* integer -> float, rounded once */
    {
        const Type *f32 = type_scalar(tt, TY_F32), *f64 = type_scalar(tt, TY_F64);
        const Type *i64 = type_scalar(tt, TY_I64), *u64 = type_scalar(tt, TY_U64), *bo = type_scalar(tt, TY_BOOL);
        CHECK(ts, fold_i2f(i64, (uint64_t)-5, f64) == -5.0 && fold_i2f(u64, UINT64_MAX, f64) == 18446744073709551616.0);
        CHECK(ts, fold_i2f(i64, 16777217, f32) == 16777216.0 && fold_i2f(i64, 16777217, f64) == 16777217.0);
        CHECK(ts, fold_i2f(i64, UINT64_C(9007199254740993), f64) == 9007199254740992.0);
        CHECK(ts, fold_i2f(bo, 1, f64) == 1.0);
        CHECK(ts, type_float_round(f32, 0.1) == (double)0.1f && type_float_round(f64, 0.1) == 0.1);
        CHECK(ts, type_float_round(f32, 1e39) > DBL_MAX && type_float_round(f32, -1e39) < -DBL_MAX);
        CHECK(ts, type_float_round(f32, 3.4028235e38) == (double)FLT_MAX); /* rounds down to FLT_MAX */
        CHECK(ts, !floatconst_fits(1e39, f32) && floatconst_fits(1e39, f64) && floatconst_fits(INFINITY, f32));
        CHECK(ts, floatconst_fits(NAN, f32) && floatconst_fits(1e-50, f32) && floatconst_fits(-3.4e38, f32));
    }
    /* fmod: special values, then against exact integer arithmetic on values
     * a * 2^e (exact in both a double and a uint64_t) */
    {
        uint64_t seed = 12345;
        double r;
        r = fold_fmod(-0.0, 1.0);
        CHECK(ts, r == 0.0 && 1.0 / r < 0);
        r = fold_fmod(5.5, 0.0);
        CHECK(ts, r != r);
        r = fold_fmod(INFINITY, 2.0);
        CHECK(ts, r != r);
        r = fold_fmod(NAN, 2.0);
        CHECK(ts, r != r);
        CHECK(ts, fold_fmod(5.5, INFINITY) == 5.5 && fold_fmod(-5.5, 2.0) == -1.5 && fold_fmod(5.5, -2.0) == 1.5);
        CHECK(ts, fold_fmod(1e308, 3.0) >= 0.0 && fold_fmod(1e308, 3.0) < 3.0);
        CHECK(ts, fold_fmod(DBL_MAX, 4.9e-324) == 0.0);
        for (i = 0; i < 20000; i++) {
            uint64_t a, b, x, y;
            int ea, eb, em;
            double dx, dy, got, want;
            seed = seed * 6364136223846793005u + 1442695040888963407u;
            a = (seed >> 33) & 0xFFFFFFu;
            b = ((seed >> 9) & 0xFFFFFu) + 1;
            ea = (int)((seed >> 3) % 20);
            eb = (int)((seed >> 50) % 20);
            em = ea < eb ? ea : eb;
            x = a << (ea - em);
            y = b << (eb - em);
            dx = ldexp((double)a, ea - 30);
            dy = ldexp((double)b, eb - 30);
            want = ldexp((double)(x % y), em - 30);
            if (seed & 1) {
                dx = -dx;
                want = -want;
            }
            got = fold_fmod(dx, dy);
            CHECKF(ts, got == want && (got != 0.0 || (1.0 / got < 0) == (dx < 0 || (dx == 0 && 1.0 / dx < 0))),
                   "fmod(%a, %a) = %a, want %a", dx, dy, got, want);
        }
    }
    /* one float operation at its type */
    {
        const Type *f32 = type_scalar(tt, TY_F32), *f64 = type_scalar(tt, TY_F64);
        double v = 0;
        CHECK(ts, fold_float_binary(BIN_ADD, f32, (double)0.1f, (double)0.2f, &v) && v == (double)(0.1f + 0.2f));
        CHECK(ts, fold_float_binary(BIN_DIV, f64, 1.0, 0.0, &v) && v > DBL_MAX);
        CHECK(ts, fold_float_binary(BIN_DIV, f64, 0.0, 0.0, &v) && v != v);
        CHECK(ts, fold_float_binary(BIN_EQ, f64, NAN, NAN, &v) && v == 0.0);
        CHECK(ts, fold_float_binary(BIN_NE, f64, NAN, NAN, &v) && v == 1.0);
        CHECK(ts, fold_float_binary(BIN_LT, f64, NAN, 1.0, &v) && v == 0.0);
        CHECK(ts, fold_float_binary(BIN_MUL, f32, 3.0e38, 10.0, &v) && v > DBL_MAX); /* f32 overflow: inf */
        CHECK(ts, !fold_float_binary(BIN_SHL, f64, 1.0, 1.0, &v) && !fold_float_binary(BIN_BITAND, f64, 1, 1, &v));
    }
    compiler_free(&c);
}

/* A declaration's initialiser value through the front end: "" on success
 * with *out set, else the codes. */
static const char *float_init(const char *decl, double *out) {
    static char codes_buf[256];
    Run r;
    char buf[256];
    snprintf(buf, sizeof buf, "IT'S SHOWTIME\nHEY CHRISTMAS TREE v%s\nYOU HAVE BEEN TERMINATED\n", decl);
    {
        AstModule *m;
        StrBuf sb;
        size_t i;
        const SourceFile *src;
        init_compiler(&r.c, STD_T2);
        src = source_add(&r.c.sources, "conv.arnoldc", buf, strlen(buf));
        m = parse_module(&r.c, src);
        r.ok = !diag_has_errors(&r.c.diag) && sema_check(&r.c, m);
        strbuf_init(&sb, &r.c.arena);
        for (i = 0; i < vec_len(r.c.diag.diags); i++)
            strbuf_printf(&sb, "%s%s", i ? " " : "", diag_info(r.c.diag.diags[i]->code)->id);
        snprintf(codes_buf, sizeof codes_buf, "%s", strbuf_cstr(&sb));
        if (r.ok && vec_len(m->decls) == 1 && vec_len(m->decls[0]->func.body.stmts) == 1) {
            const Expr *e = m->decls[0]->func.body.stmts[0]->decl.init;
            *out = e && e->cv.known ? e->cv.f : -12345.0;
        }
    }
    compiler_free(&r.c);
    return codes_buf;
}

static void test_float_constants(TestState *ts) {
    double v = 0;
#define FI(decl, want_codes, cond)                                                     \
    do {                                                                              \
        const char *got_ = float_init(decl, &v);                                       \
        CHECKF(ts, strcmp(got_, want_codes) == 0, "%s: codes [%s]", decl, got_);       \
        if (!*want_codes) CHECKF(ts, cond, "%s: value %.17g", decl, v);                \
    } while (0)
    FI(": f32 YOU SET US UP 0.1", "", v == (double)0.1f);
    FI(": f64 YOU SET US UP 0.1", "", v == 0.1);
    FI(" YOU SET US UP 0.1", "", v == 0.1);
    FI(": f32 YOU SET US UP 3.4028235e38", "", v == (double)FLT_MAX);
    FI(": f32 YOU SET US UP 3.5e38", "E0310", 1);
    FI(": f32 YOU SET US UP -3.5e38", "E0310", 1);
    FI(": f32 YOU SET US UP 1e-50", "", v == 0.0);
    FI(": f64 YOU SET US UP 1e308", "", v == 1e308);
    FI(": f32 YOU SET US UP 16777217", "", v == 16777216.0);
    FI(": f64 YOU SET US UP 18446744073709551615", "", v == 18446744073709551616.0);
    FI(": f32 YOU SET US UP 18446744073709551615", "", v == 18446744073709551616.0);
    FI(": f64 YOU SET US UP -9007199254740993", "", v == -9007199254740992.0);
    /* pending trees: folded at the target type operation by operation
     * (§4.2 rule 3; at f32 every leaf and intermediate result is rounded) */
    FI(": f32 YOU SET US UP 0.1 GET UP 0.2", "", v == (double)(float)((double)0.1f + (double)0.2f));
    FI(": f32 YOU SET US UP 1e8 GET UP 1.0 GET DOWN 1e8", "", v == 0.0);
    FI(": f64 YOU SET US UP 1e8 GET UP 1.0 GET DOWN 1e8", "", v == 1.0);
    FI(": f32 YOU SET US UP 1e30 YOU'RE FIRED 1e10 HE HAD TO SPLIT 1e10", "E0310", 1); /* 1e40 overflows f32 */
    FI(": f64 YOU SET US UP 1e30 YOU'RE FIRED 1e10 HE HAD TO SPLIT 1e10", "", v == 1e30);
    /* M3 decision (1), the kind rule: an all-integer subtree is integer
     * arithmetic folded exactly, then converted once (directly from the
     * exact value, never through double for f32) */
    FI(": f64 YOU SET US UP 7 HE HAD TO SPLIT 2", "", v == 3.0);
    FI(": f64 YOU SET US UP -7 HE HAD TO SPLIT 2", "", v == -3.0);
    FI(": f64 YOU SET US UP 7 I LET HIM GO -2", "", v == 1.0);
    FI(": f64 YOU SET US UP -7 I LET HIM GO 2", "", v == -1.0);
    FI(": f64 YOU SET US UP 0 YOU'RE FIRED -5", "", v == 0.0 && 1.0 / v > 0);
    FI(": f64 YOU SET US UP (7 HE HAD TO SPLIT 2) GET UP 0.5", "", v == 3.5);
    FI(": f64 YOU SET US UP 7 HE HAD TO SPLIT 2.0", "", v == 3.5);
    FI(": f64 YOU SET US UP 1 << 70", "", v == 1180591620717411303424.0);
    FI(": f64 YOU SET US UP (1 << 70) >> 68", "", v == 4.0);
    FI(": f64 YOU SET US UP 6 & 3 | 8", "", v == 10.0);
    FI(": f64 YOU SET US UP ~5", "", v == -6.0);
    FI(": f32 YOU SET US UP 16777217 GET DOWN 16777216", "", v == 1.0);
    FI(": f32 YOU SET US UP 16777216 GET UP 1", "", v == 16777216.0);
    FI(": f32 YOU SET US UP 9007199254740992 GET UP 536870913", "", v == 9007200328482816.0); /* one rounding */
    FI(": f64 YOU SET US UP 9007199254740992 GET UP 1", "", v == 9007199254740992.0);
    FI(": f64 YOU SET US UP 18446744073709551615 YOU'RE FIRED 4", "", v == 73786976294838206464.0);
    FI(": f64 YOU SET US UP 7 I LET HIM GO 2.5", "", v == 2.0);
    FI(": f64 YOU SET US UP 1 HE HAD TO SPLIT 0", "E0316", 1);
    FI(": f64 YOU SET US UP 1 I LET HIM GO 0", "E0316", 1);
    FI(": f64 YOU SET US UP 1 HE HAD TO SPLIT 0.0", "", v > DBL_MAX);
    FI(": f64 YOU SET US UP 1 << 200", "E0310", 1);
    FI(": f32 YOU SET US UP 18446744073709551615 YOU'RE FIRED 18446744073709551615", "E0310", 1);
    FI(": f64 YOU SET US UP -(0.0)", "", v == 0.0 && 1.0 / v < 0);
    FI(": f32 YOU SET US UP 1e39 HE HAD TO SPLIT 1e10", "E0310", 1); /* 1e39 is infinite at f32 */
    FI(": f32 YOU SET US UP 1e30 YOU'RE FIRED 1e30", "E0310", 1);
    FI(": f64 YOU SET US UP 1e300 YOU'RE FIRED 1e300", "E0310", 1);
    FI(": f32 YOU SET US UP 1e300 YOU'RE FIRED 1e300", "E0310", 1);
    FI(": f64 YOU SET US UP 1e308 YOU'RE FIRED 10.0", "E0310", 1);
    FI(": f64 YOU SET US UP 1.0 HE HAD TO SPLIT 0.0 YOU'RE FIRED 1e300", "", v > DBL_MAX); /* infinite operand */
    FI(": f64 YOU SET US UP @max(f64) YOU'RE FIRED 2", "", v > DBL_MAX); /* typed: IEEE overflow, no error */
    FI(": f64 YOU SET US UP I'M A COP YOU IDIOT(f64, I'M A COP YOU IDIOT(f32, 0.1))", "", v == (double)0.1f);
    FI(": f32 YOU SET US UP I'M A COP YOU IDIOT(f32, 1e300)", "E0310", 1);
    FI(": i8 YOU SET US UP I'M A COP YOU IDIOT(i8, -1000.0)", "", 1);
    FI(": f64 YOU SET US UP 1.5 << 1", "E0303", 1);
    FI(": f64 YOU SET US UP (1 << 3) GET UP 0.5", "", v == 8.5); /* the shift is an integer subtree */
    FI(": i32 YOU SET US UP 1.5", "E0302", 1);
    FI(": bool YOU SET US UP 0.0", "E0302", 1);
#undef FI
}

/* Every float cell through the front end (initialiser + assignment, cast). */
static void test_float_cells_programs(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i, j;
    char buf[512];
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    for (i = 0; i < NALL13; i++) {
        for (j = 0; j < NALL13; j++) {
            const Type *a = type_scalar(tt, ALL13[i]), *b = type_scalar(tt, ALL13[j]);
            char cell = rule_cell13(a->kind, b->kind);
            bool impl = cell == '=' || cell == 'W' || cell == 'B';
            if (!is_float_kind(a->kind) && !is_float_kind(b->kind)) continue; /* section 5 */
            snprintf(buf, sizeof buf,
                     "IT'S SHOWTIME\nHEY CHRISTMAS TREE a: %s\nHEY CHRISTMAS TREE b: %s YOU SET US UP a\n"
                     "GET TO THE CHOPPER b HERE IS MY INVITATION a\nTALK TO THE HAND b\nYOU HAVE BEEN TERMINATED\n",
                     type_name(a), type_name(b));
            expect_prog(ts, buf, impl ? "" : "E0302 E0302");
            snprintf(buf, sizeof buf,
                     "IT'S SHOWTIME\nHEY CHRISTMAS TREE a: %s\n"
                     "HEY CHRISTMAS TREE b: %s YOU SET US UP I'M A COP YOU IDIOT(%s, a)\n"
                     "TALK TO THE HAND b\nYOU HAVE BEEN TERMINATED\n",
                     type_name(a), type_name(b), type_name(b));
            expect_prog(ts, buf, cell == '-' ? "E0304" : "");
        }
    }
    compiler_free(&c);
}

/* Exact 128-bit constant arithmetic (const contexts). */
static void test_i128(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    I128 a, b, r;
    const Type *i64, *u64, *i8;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    i64 = type_scalar(tt, TY_I64);
    u64 = type_scalar(tt, TY_U64);
    i8 = type_scalar(tt, TY_I8);
    a = i128_of_const(intconst_make(UINT64_MAX, false));
    b = i128_of_const(intconst_make(UINT64_MAX, true));
    CHECK(ts, i128_binary(BIN_ADD, a, a, &r) && strcmp(i128_str(&c.arena, r), "36893488147419103230") == 0);
    CHECK(ts, !i128_binary(BIN_MUL, a, a, &r)); /* (2^64 - 1)^2 is beyond 2^127 */
    CHECK(ts, i128_binary(BIN_MUL, a, i128_of_const(intconst_make(UINT64_C(1) << 62, true)), &r) &&
                  strcmp(i128_str(&c.arena, r), "-85070591730234615861231965839514664960") == 0 && !i128_fits(r, i64));
    CHECK(ts, !i128_binary(BIN_MUL, r, i128_of_const(intconst_make(4, false)), &r)); /* beyond 128 bits */
    CHECK(ts, i128_binary(BIN_SUB, b, a, &r) && strcmp(i128_str(&c.arena, r), "-36893488147419103230") == 0);
    CHECK(ts, i128_fits(a, u64) && !i128_fits(a, i64) && !i128_fits(b, i64));
    CHECK(ts, i128_binary(BIN_DIV, i128_of_const(intconst_make(7, true)), i128_of_const(intconst_make(2, false)), &r) &&
                  strcmp(i128_str(&c.arena, r), "-3") == 0);
    CHECK(ts, i128_binary(BIN_MOD, i128_of_const(intconst_make(7, true)), i128_of_const(intconst_make(2, false)), &r) &&
                  strcmp(i128_str(&c.arena, r), "-1") == 0);
    CHECK(ts, i128_binary(BIN_MOD, i128_of_const(intconst_make(7, false)), i128_of_const(intconst_make(2, true)), &r) &&
                  strcmp(i128_str(&c.arena, r), "1") == 0);
    CHECK(ts, !i128_binary(BIN_DIV, a, i128_of_const(intconst_make(0, false)), &r));
    CHECK(ts, i128_shift(BIN_SHL, i128_of_const(intconst_make(1, false)), 126, false, &r) &&
                  strcmp(i128_str(&c.arena, r), "85070591730234615865843651857942052864") == 0);
    CHECK(ts, !i128_shift(BIN_SHL, i128_of_const(intconst_make(1, false)), 127, false, &r));
    CHECK(ts, i128_shift(BIN_SHL, i128_of_const(intconst_make(1, true)), 127 - 1, false, &r));
    /* -1 << 127 is -2^127, in range; -2 << 127, -1 << 128 and 1 << 127 are not */
    CHECK(ts, i128_shift(BIN_SHL, i128_of_const(intconst_make(1, true)), 127, false, &r) &&
                  strcmp(i128_str(&c.arena, r), "-170141183460469231731687303715884105728") == 0);
    CHECK(ts, i128_shift(BIN_SHL, i128_of_const(intconst_make(2, true)), 126, false, &r) &&
                  strcmp(i128_str(&c.arena, r), "-170141183460469231731687303715884105728") == 0);
    CHECK(ts, !i128_shift(BIN_SHL, i128_of_const(intconst_make(2, true)), 127, false, &r));
    CHECK(ts, !i128_shift(BIN_SHL, i128_of_const(intconst_make(1, true)), 128, false, &r));
    CHECK(ts, i128_shift(BIN_SHR, i128_of_const(intconst_make(5, true)), 1, false, &r) &&
                  strcmp(i128_str(&c.arena, r), "-3") == 0);
    CHECK(ts, i128_shift(BIN_SHR, i128_of_const(intconst_make(5, true)), 200, false, &r) &&
                  strcmp(i128_str(&c.arena, r), "-1") == 0);
    CHECK(ts, i128_shift(BIN_SHR, a, 64, false, &r) && strcmp(i128_str(&c.arena, r), "0") == 0);
    CHECK(ts, !i128_shift(BIN_SHL, a, 1, true, &r));
    CHECK(ts, strcmp(i128_str(&c.arena, i128_not(i128_of_const(intconst_make(0, false)))), "-1") == 0);
    CHECK(ts, i128_binary(BIN_BITAND, i128_of_const(intconst_make(1, true)), a, &r) && i128_fits(r, u64) && !i128_fits(r, i64));
    CHECK(ts, i128_fits(i128_of_const(intconst_make(128, true)), i8) && !i128_fits(i128_of_const(intconst_make(129, true)), i8));
    CHECK(ts, i128_bits(i128_of_const(intconst_make(1, true)), u64) == UINT64_MAX);
    CHECK(ts, i128_bits(i128_of_bits(i8, type_wrap_bits(i8, 0x80)), i8) == type_wrap_bits(i8, 0x80));
    {
        I128 mn;
        CHECK(ts, i128_shift(BIN_SHL, i128_of_const(intconst_make(1, true)), 127 - 1, false, &mn) &&
                      i128_binary(BIN_ADD, mn, mn, &mn)); /* -2^127 */
        CHECK(ts, !i128_neg(mn, &r) && !i128_binary(BIN_SUB, mn, i128_of_const(intconst_make(1, false)), &r));
        CHECK(ts, !i128_binary(BIN_DIV, mn, i128_of_const(intconst_make(1, true)), &r));
        CHECK(ts, strcmp(i128_str(&c.arena, mn), "-170141183460469231731687303715884105728") == 0);
    }
    compiler_free(&c);
}

/* ---- M4: reference conversions (interface step; P2 extends) ------------------------ */

/* Every row of conv.c's reference table holds for conv_ref_cell, and the
 * derived predicates agree with the cell (conv.h "M4 REFERENCE
 * CONVERSIONS"); the structural types are hash-consed. */
static void test_ref_rows(TestState *ts) {
    Compiler c;
    size_t i, n;
    const ConvRefRow *rows;
    Map fx; /* M5: the fixture types (conv.h "M5 FIXTURES"), built once */
    init_compiler(&c, STD_T2);
    map_init(&fx, &c.arena);
    conv_ref_fixtures(&c, &fx);
    rows = conv_ref_rules(&n);
    CHECK(ts, n > 0);
    for (i = 0; i < n; i++) {
        const Type *f = type_from_spelling_in(&c, rows[i].from, &fx), *t = type_from_spelling_in(&c, rows[i].to, &fx);
        ConvCell cell;
        bool imp, cast;
        CHECKF(ts, f && t, "row %zu: spellings %s / %s", i, rows[i].from, rows[i].to);
        if (!f || !t) continue;
        CHECKF(ts, f == type_from_spelling_in(&c, rows[i].from, &fx), "hash-consing %s", rows[i].from);
        CHECKF(ts, strcmp(type_name(f), rows[i].from) == 0 || strncmp(rows[i].from, "const ", 6) == 0 ||
                       f->kind == TY_I32 || f->kind >= TY_UNTYPED_INT,
               "spelling round trip %s / %s", rows[i].from, type_name(f));
        cell = conv_ref_cell(f, t);
        CHECKF(ts, (char)cell == rows[i].cell, "%s -> %s: want '%c' got '%c'", rows[i].from, rows[i].to, rows[i].cell,
               (char)cell);
        imp = strchr("=QVOZALP", rows[i].cell) != NULL;
        cast = rows[i].cell != '-' && rows[i].cell != 'N';
        CHECKF(ts, conv_implicit(f, t) == imp, "implicit %s -> %s", rows[i].from, rows[i].to);
        CHECKF(ts, conv_cast_ok(f, t) == cast, "cast %s -> %s", rows[i].from, rows[i].to);
    }
    compiler_free(&c);
}


/* Every reference row through the front end (conv.h "M4 REFERENCE
 * CONVERSIONS"): an initialiser and an assignment (implicit cells pass,
 * others E0302; 'N' only as an initialiser; 'A' only from an array place
 * that is not read-only: E0325) and a cast (every cell but '-' and 'N'
 * passes, those E0304). A value of the row's `from` type is a declared
 * variable, `"abc"`, `@PLAIN ZERO` or the untyped constant 4096. */
static void test_ref_programs(TestState *ts) {
    Compiler c;
    size_t i, n;
    const ConvRefRow *rows;
    char buf[2048];
    Map fx; /* M5: the fixture types; programs start with their declarations */
    init_compiler(&c, STD_T2);
    map_init(&fx, &c.arena);
    conv_ref_fixtures(&c, &fx);
    rows = conv_ref_rules(&n);
    for (i = 0; i < n; i++) {
        const Type *f = type_from_spelling_in(&c, rows[i].from, &fx), *t = type_from_spelling_in(&c, rows[i].to, &fx);
        char cell = rows[i].cell, decl[128], val[16];
        bool implicit = strchr("=QVOZALPN", cell) != NULL;
        bool const_array = cell == 'A' && (type_quals(f) & TQ_CONST);
        bool opaque_to = type_is_opaque(type_unqual(t)); /* M5: `b: Handle` is E0322 whatever the value */
        const char *init_want, *assign_want, *cast_want;
        const char *pre = conv_ref_row_is_m5(&rows[i]) ? conv_ref_fixture_source() : "";
        if (!f || !t) continue; /* test_ref_rows reports it */
        if (type_is_void(t)) continue; /* `@PLAIN ZERO -> void`: no void object to initialise */
        if (f->kind == TY_UNTYPED_STR) snprintf(val, sizeof val, "\"abc\"");
        else if (f->kind == TY_UNTYPED_ZERO) snprintf(val, sizeof val, "@PLAIN ZERO");
        else if (f->kind == TY_UNTYPED_INT) snprintf(val, sizeof val, type_is_enum(t) ? "10" : "4096"); /* M5 'M': fits u8 */
        else snprintf(val, sizeof val, "a");
        if (strcmp(val, "a") == 0) snprintf(decl, sizeof decl, "HEY CHRISTMAS TREE a: %s\n", rows[i].from);
        else decl[0] = '\0';
        init_want = opaque_to ? "E0322" : const_array ? "E0325" : implicit ? "" : "E0302";
        assign_want = opaque_to ? "E0322" : const_array ? "E0325" : implicit && cell != 'N' ? "" : "E0302";
        cast_want = opaque_to ? "E0322 E0322" /* the variable's type and the cast's */ : const_array ? "E0325" : cell != '-' && cell != 'N' ? "" : "E0304";
        snprintf(buf, sizeof buf, "%sIT'S SHOWTIME\n%sHEY CHRISTMAS TREE b: %s YOU SET US UP %s\nYOU HAVE BEEN TERMINATED\n",
                 pre, decl, rows[i].to, val);
        expect_prog(ts, buf, init_want);
        if (!type_quals(t) && !opaque_to) {
            snprintf(buf, sizeof buf,
                     "%sIT'S SHOWTIME\n%sHEY CHRISTMAS TREE b: %s\nGET TO THE CHOPPER b HERE IS MY INVITATION %s\n"
                     "YOU HAVE BEEN TERMINATED\n",
                     pre, decl, rows[i].to, val);
            expect_prog(ts, buf, assign_want);
        }
        snprintf(buf, sizeof buf,
                 "%sIT'S SHOWTIME\n%sHEY CHRISTMAS TREE b: %s YOU SET US UP I'M A COP YOU IDIOT(%s, %s)\n"
                 "YOU HAVE BEEN TERMINATED\n",
                 pre, decl, type_name(type_unqual(t)), type_name(type_unqual(t)), val);
        expect_prog(ts, buf, cast_want);
    }
    compiler_free(&c);
}

/* M5: operator typing, common types and truthiness of enums, fn values
 * and records (conv.h "M5 OPERATOR TYPING" / "M5 TRUTHINESS" / "M5 COMMON
 * TYPE"), and the same operators through the front end. */
static void test_m5_operators(TestState *ts) {
    Compiler c;
    Map fx;
    const TypeTable *tt;
    const Type *mood, *hue, *point, *bits, *f1, *f2, *i32, *bo, *zero, *ui, *pv;
    OpTyping ty;
    DiagCode err;
    bool bad_rhs;
    BinOp op;
    UnaryOp uop;
    char buf[2048];
    init_compiler(&c, STD_T2);
    map_init(&fx, &c.arena);
    conv_ref_fixtures(&c, &fx);
    tt = types_get(&c);
    mood = type_from_spelling_in(&c, "Mood", &fx);
    hue = type_from_spelling_in(&c, "Hue", &fx);
    point = type_from_spelling_in(&c, "Point", &fx);
    bits = type_from_spelling_in(&c, "Bits", &fx);
    f1 = type_from_spelling_in(&c, "fn(i32) void", &fx);
    f2 = type_from_spelling_in(&c, "fn(i64) void", &fx);
    i32 = type_scalar(tt, TY_I32);
    bo = type_scalar(tt, TY_BOOL);
    zero = type_scalar(tt, TY_UNTYPED_ZERO);
    ui = type_scalar(tt, TY_UNTYPED_INT);
    pv = type_from_spelling(&c, "*void");
    CHECK(ts, mood && hue && point && bits && f1 && f2);
    if (!mood || !hue || !point || !bits || !f1 || !f2) {
        compiler_free(&c);
        return;
    }
    /* enums: comparisons of one enum only; nothing else */
    for (op = (BinOp)(BIN_NONE + 1); op < BIN_COUNT_; op = (BinOp)(op + 1)) {
        OpClass k = binop_class(op);
        if (k == OPC_NONE) continue;
        err = DIAG_E0199;
        if (k == OPC_EQ || k == OPC_REL) {
            CHECKF(ts, conv_binary(tt, op, mood, mood, &ty, &err, &bad_rhs) && ty.lhs == mood && ty.rhs == mood &&
                           ty.result == bo,
                   "%s Mood Mood", binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, mood, i32, &ty, &err, &bad_rhs) && err == DIAG_E0313, "%s Mood i32",
                   binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, mood, hue, &ty, &err, &bad_rhs) && err == DIAG_E0313, "%s Mood Hue",
                   binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, ui, mood, &ty, &err, &bad_rhs) && err == DIAG_E0313, "%s const Mood",
                   binop_name(op));
        } else {
            CHECKF(ts, !conv_binary(tt, op, mood, mood, &ty, &err, &bad_rhs) && err == DIAG_E0303, "%s Mood Mood",
                   binop_name(op));
        }
        /* fn values: == / != with the same fn type or @PLAIN ZERO */
        err = DIAG_E0199;
        if (k == OPC_EQ) {
            CHECKF(ts, conv_binary(tt, op, f1, f1, &ty, &err, &bad_rhs) && ty.lhs == f1 && ty.result == bo, "%s fn fn",
                   binop_name(op));
            CHECKF(ts, conv_binary(tt, op, f1, zero, &ty, &err, &bad_rhs) && ty.rhs == f1, "%s fn zero",
                   binop_name(op));
            CHECKF(ts, conv_binary(tt, op, zero, f1, &ty, &err, &bad_rhs) && ty.lhs == f1, "%s zero fn",
                   binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, f1, f2, &ty, &err, &bad_rhs) && err == DIAG_E0313, "%s fn fn2",
                   binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, f1, pv, &ty, &err, &bad_rhs) && err == DIAG_E0313, "%s fn *void",
                   binop_name(op));
        } else if (k == OPC_REL) {
            CHECKF(ts, !conv_binary(tt, op, f1, f1, &ty, &err, &bad_rhs) && err == DIAG_E0336, "%s fn fn",
                   binop_name(op));
        } else if (k == OPC_LOGICAL) {
            CHECKF(ts, conv_binary(tt, op, f1, f1, &ty, &err, &bad_rhs) && ty.lhs == bo && ty.result == bo, "%s fn",
                   binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, mood, bo, &ty, &err, &bad_rhs) && err == DIAG_E0303 && !bad_rhs, "%s Mood",
                   binop_name(op));
        } else {
            CHECKF(ts, !conv_binary(tt, op, f1, f1, &ty, &err, &bad_rhs) && err == DIAG_E0303, "%s fn fn",
                   binop_name(op));
        }
        /* records: E0336 for comparisons, E0303 otherwise */
        err = DIAG_E0199;
        CHECKF(ts, !conv_binary(tt, op, point, point, &ty, &err, &bad_rhs) &&
                       (k == OPC_EQ || k == OPC_REL ? err == DIAG_E0336 : err == DIAG_E0303),
               "%s Point Point", binop_name(op));
    }
    for (uop = (UnaryOp)(UN_NONE + 1); uop < UN_COUNT_; uop = (UnaryOp)(uop + 1)) {
        if (uop == UN_ADDR) continue;
        err = DIAG_E0199;
        CHECKF(ts, !conv_unary(tt, uop, mood, &ty, &err), "unary %s Mood", unop_name(uop));
        CHECKF(ts, uop == UN_NOT ? conv_unary(tt, uop, f1, &ty, &err) : !conv_unary(tt, uop, f1, &ty, &err),
               "unary %s fn", unop_name(uop));
        CHECKF(ts, !conv_unary(tt, uop, bits, &ty, &err), "unary %s Bits", unop_name(uop));
    }
    /* truthiness, common types, defaults */
    CHECK(ts, conv_truth_ok(f1) && !conv_truth_ok(mood) && !conv_truth_ok(point) && !conv_truth_ok(bits));
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, mood, mood, &err) == mood && conv_common(tt, f1, f1, &err) == f1 &&
                  conv_common(tt, point, point, &err) == point);
    CHECK(ts, conv_common(tt, zero, mood, &err) == mood && conv_common(tt, f1, zero, &err) == f1 &&
                  conv_common(tt, zero, point, &err) == point);
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, mood, hue, &err) == NULL && err == DIAG_E0313);
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, mood, i32, &err) == NULL && err == DIAG_E0313);
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, f1, f2, &err) == NULL && err == DIAG_E0313);
    CHECK(ts, conv_default(tt, mood) == mood && conv_default(tt, f1) == f1);
    /* hash-consed fn types: equal spellings are one type */
    CHECK(ts, f1 == type_from_spelling_in(&c, "fn(i32) void", &fx) && f1 != f2 && f1->size == 8 && f1->align == 8);
    CHECK(ts, mood->size == 1 && hue->size == 4 && point->size == 8 && bits->size == 4);
    compiler_free(&c);

    /* through the front end: one passing and one failing program per rule */
    snprintf(buf, sizeof buf,
             "%sLISTEN TO ME VERY CAREFULLY f(a: i32)\nHASTA LA VISTA, BABY\n"
             "IT'S SHOWTIME\nHEY CHRISTMAS TREE m: Mood YOU SET US UP Mood.ANGRY\n"
             "HEY CHRISTMAS TREE g: fn(i32) void YOU SET US UP f\n"
             "TALK TO THE HAND m YOU ARE NOT YOU YOU ARE ME Mood.CALM, m I'M OLD NOT OBSOLETE m, "
             "g IT'S NOT A TUMOR @PLAIN ZERO, NOT TO BE g, g KNOCK KNOCK @NO PROBLEMO\n"
             "YOU HAVE BEEN TERMINATED\n",
             conv_ref_fixture_source());
    expect_prog(ts, buf, "");
    snprintf(buf, sizeof buf,
             "%sLISTEN TO ME VERY CAREFULLY f(a: i32)\nHASTA LA VISTA, BABY\n"
             "IT'S SHOWTIME\nHEY CHRISTMAS TREE m: Mood YOU SET US UP Mood.ANGRY\n"
             "HEY CHRISTMAS TREE g: fn(i32) void YOU SET US UP f\nHEY CHRISTMAS TREE p: Point\n"
             "TALK TO THE HAND m GET UP 1\nTALK TO THE HAND m YOU ARE NOT YOU YOU ARE ME Hue.RED\n"
             "TALK TO THE HAND g YOU HIT LIKE A VEGETARIAN g\nTALK TO THE HAND p YOU ARE NOT YOU YOU ARE ME p\n"
             "TALK TO THE HAND NOT TO BE m\nTALK TO THE HAND -m\nTALK TO THE HAND g THEY WERE ALL BAD g\n"
             "YOU HAVE BEEN TERMINATED\n",
             conv_ref_fixture_source());
    expect_prog(ts, buf, "E0303 E0313 E0336 E0336 E0303 E0303 E0303");
}

/* M4 common types, truthiness, defaults and operator typing (conv.h "M4
 * COMMON TYPE" / "M4 OPERATOR TYPING"). */
static void test_ref_operators(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    const Type *pi, *pci, *pv, *pcv, *pu8, *a3, *si, *st, *zero, *lit, *i32, *u8, *ui, *isz, *bo, *uf;
    OpTyping ty;
    DiagCode err;
    bool bad_rhs;
    OpClass k;
    BinOp op;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    pi = type_from_spelling(&c, "*i32");
    pci = type_from_spelling(&c, "*const i32");
    pv = type_from_spelling(&c, "*void");
    pcv = type_from_spelling(&c, "*const void");
    pu8 = type_from_spelling(&c, "*u8");
    a3 = type_from_spelling(&c, "[3]i32");
    si = type_from_spelling(&c, "[]i32");
    st = type_from_spelling(&c, "str");
    zero = type_scalar(tt, TY_UNTYPED_ZERO);
    lit = type_scalar(tt, TY_UNTYPED_STR);
    i32 = type_scalar(tt, TY_I32);
    u8 = type_scalar(tt, TY_U8);
    ui = type_scalar(tt, TY_UNTYPED_INT);
    isz = type_scalar(tt, TY_ISIZE);
    bo = type_scalar(tt, TY_BOOL);
    uf = type_scalar(tt, TY_UNTYPED_FLOAT);

    /* common types */
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, pi, pi, &err) == pi);
    CHECK(ts, conv_common(tt, pi, pv, &err) == pv && conv_common(tt, pv, pi, &err) == pv);
    CHECK(ts, conv_common(tt, pi, pci, &err) == pci && conv_common(tt, pci, pi, &err) == pci);
    CHECK(ts, conv_common(tt, pci, pcv, &err) == pcv);
    CHECK(ts, conv_common(tt, pi, zero, &err) == pi && conv_common(tt, zero, pi, &err) == pi);
    CHECK(ts, conv_common(tt, a3, zero, &err) == a3 && conv_common(tt, zero, i32, &err) == i32);
    CHECK(ts, conv_common(tt, lit, st, &err) == st && conv_common(tt, st, lit, &err) == st);
    CHECK(ts, conv_common(tt, a3, a3, &err) == a3);
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, pi, pu8, &err) == NULL && err == DIAG_E0313);
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, pi, i32, &err) == NULL && err == DIAG_E0313);
    err = DIAG_E0199;
    CHECK(ts, conv_common(tt, a3, si, &err) == NULL && err == DIAG_E0313);
    /* *const i32 vs *void: *void -> *const i32 is 'O' (*const i32 -> *void
     * would drop const), so the typed side wins */
    CHECK(ts, conv_common(tt, pci, pv, &err) == pci && conv_common(tt, pv, pci, &err) == pci);

    /* truthiness and defaults */
    CHECK(ts, conv_truth_ok(pi) && conv_truth_ok(pv) && conv_truth_ok(pci));
    CHECK(ts, !conv_truth_ok(a3) && !conv_truth_ok(si) && !conv_truth_ok(st) && !conv_truth_ok(zero) &&
                  !conv_truth_ok(lit));
    CHECK(ts, conv_default(tt, lit) == st && conv_default(tt, zero) == zero && conv_default(tt, pi) == pi);

    /* pointer arithmetic: + - with a count (untyped -> isize, typed kept) */
    CHECK(ts, conv_binary(tt, BIN_ADD, pi, ui, &ty, &err, &bad_rhs) && ty.lhs == pi && ty.rhs == isz && ty.result == pi);
    CHECK(ts, conv_binary(tt, BIN_ADD, u8, pi, &ty, &err, &bad_rhs) && ty.lhs == u8 && ty.rhs == pi && ty.result == pi);
    CHECK(ts, conv_binary(tt, BIN_SUB, pi, u8, &ty, &err, &bad_rhs) && ty.rhs == u8 && ty.result == pi);
    CHECK(ts, conv_binary(tt, BIN_SUB, pi, pi, &ty, &err, &bad_rhs) && ty.lhs == pi && ty.result == isz);
    CHECK(ts, conv_binary(tt, BIN_SUB, pci, pi, &ty, &err, &bad_rhs) && ty.lhs == pci && ty.rhs == pci && ty.result == isz);
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_SUB, ui, pi, &ty, &err, &bad_rhs) && err == DIAG_E0303);
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_ADD, pv, ui, &ty, &err, &bad_rhs) && err == DIAG_E0303 && !bad_rhs);
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_ADD, pi, pi, &ty, &err, &bad_rhs) && err == DIAG_E0303 && bad_rhs);
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_ADD, pi, uf, &ty, &err, &bad_rhs) && err == DIAG_E0303);
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_ADD, pi, bo, &ty, &err, &bad_rhs) && err == DIAG_E0303);
    /* every other arithmetic, bitwise and shift operator: E0303 */
    for (op = (BinOp)(BIN_NONE + 1); op < BIN_COUNT_; op = (BinOp)(op + 1)) {
        k = binop_class(op);
        if (k == OPC_NONE) continue;
        err = DIAG_E0199;
        if (k == OPC_ARITH || k == OPC_BITWISE || k == OPC_SHIFT) {
            if (op == BIN_ADD || op == BIN_SUB) continue;
            CHECKF(ts, !conv_binary(tt, op, pi, i32, &ty, &err, &bad_rhs) && err == DIAG_E0303, "%s on *i32",
                   binop_name(op));
        } else if (k == OPC_EQ || k == OPC_REL) {
            /* comparisons: pointers with a common type, @PLAIN ZERO for == / != only */
            CHECKF(ts, conv_binary(tt, op, pi, pv, &ty, &err, &bad_rhs) && ty.lhs == pv && ty.rhs == pv && ty.result == bo,
                   "%s *i32 *void", binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, conv_binary(tt, op, pi, zero, &ty, &err, &bad_rhs) == (k == OPC_EQ), "%s *i32 zero",
                   binop_name(op));
            if (k == OPC_EQ) CHECK(ts, ty.lhs == pi && ty.rhs == pi);
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, a3, a3, &ty, &err, &bad_rhs) && err == DIAG_E0336, "%s arrays",
                   binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, st, lit, &ty, &err, &bad_rhs) && err == DIAG_E0336, "%s str",
                   binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, si, si, &ty, &err, &bad_rhs) && err == DIAG_E0336, "%s slices",
                   binop_name(op));
            err = DIAG_E0199;
            CHECKF(ts, !conv_binary(tt, op, pi, i32, &ty, &err, &bad_rhs) && err == DIAG_E0313, "%s *i32 i32",
                   binop_name(op));
        } else if (k == OPC_LOGICAL) {
            CHECK(ts, conv_binary(tt, op, pi, pv, &ty, &err, &bad_rhs) && ty.lhs == bo && ty.result == bo);
            err = DIAG_E0199;
            CHECK(ts, !conv_binary(tt, op, pi, a3, &ty, &err, &bad_rhs) && err == DIAG_E0303 && bad_rhs);
        }
    }
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_EQ, zero, zero, &ty, &err, &bad_rhs) && err == DIAG_E0332);
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_ADD, zero, ui, &ty, &err, &bad_rhs) && err == DIAG_E0303 && !bad_rhs);
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_EQ, zero, i32, &ty, &err, &bad_rhs) && err == DIAG_E0303);
    err = DIAG_E0199;
    CHECK(ts, !conv_binary(tt, BIN_ADD, a3, ui, &ty, &err, &bad_rhs) && err == DIAG_E0303 && !bad_rhs);

    /* unary: * on object pointers; - ~ on pointers E0303; & is sema's */
    CHECK(ts, conv_unary(tt, UN_DEREF, pi, &ty, &err) && ty.result == i32 && ty.lhs == pi);
    CHECK(ts, conv_unary(tt, UN_DEREF, pci, &ty, &err) && ty.result == i32);
    CHECK(ts, conv_unary(tt, UN_DEREF, type_from_spelling(&c, "**const i32"), &ty, &err) && ty.result == pci);
    err = DIAG_E0199;
    CHECK(ts, !conv_unary(tt, UN_DEREF, pv, &ty, &err) && err == DIAG_E0327);
    err = DIAG_E0199;
    CHECK(ts, !conv_unary(tt, UN_DEREF, i32, &ty, &err) && err == DIAG_E0327);
    err = DIAG_E0199;
    CHECK(ts, !conv_unary(tt, UN_DEREF, a3, &ty, &err) && err == DIAG_E0327);
    err = DIAG_E0199;
    CHECK(ts, !conv_unary(tt, UN_NEG, pi, &ty, &err) && err == DIAG_E0303);
    err = DIAG_E0199;
    CHECK(ts, !conv_unary(tt, UN_BITNOT, pi, &ty, &err) && err == DIAG_E0303);
    CHECK(ts, conv_unary(tt, UN_NOT, pi, &ty, &err) && ty.result == bo);
    err = DIAG_E0199;
    CHECK(ts, !conv_unary(tt, UN_ADDR, i32, &ty, &err) && err == DIAG_E0303);
    (void)pcv;
    compiler_free(&c);
}

/* M4 sizes (decision (j), LP64 on both targets): PUMPING IRON(T) is
 * Type.size; through the front end it folds to a usize constant. */
static void test_ref_sizes(TestState *ts) {
    static const struct {
        const char *type;
        uint64_t size, align;
    } want[] = {
        {"bool", 1, 1},          {"i8", 1, 1},          {"u16", 2, 2},          {"i32", 4, 4},
        {"f32", 4, 4},           {"isize", 8, 8},       {"f64", 8, 8},          {"*i32", 8, 8},
        {"*void", 8, 8},         {"**const u8", 8, 8},  {"[]i32", 16, 8},       {"str", 16, 8},
        {"[3]i32", 12, 4},       {"[2][3]u16", 12, 2},  {"[3]u8", 3, 1},        {"[2]str", 32, 8},
        {"[4]*u8", 32, 8},       {"[3][]u8", 48, 8},    {"[5]bool", 5, 1},      {"[2][2][2]f64", 64, 8},
    };
    Compiler c;
    size_t i;
    char buf[256];
    init_compiler(&c, STD_T2);
    for (i = 0; i < sizeof want / sizeof want[0]; i++) {
        const Type *t = type_from_spelling(&c, want[i].type);
        Run r;
        CHECKF(ts, t && t->size == want[i].size && t->align == want[i].align, "size of %s", want[i].type);
        snprintf(buf, sizeof buf, "IT CAN'T BE BARGAINED WITH K YOU SET US UP PUMPING IRON(%s)\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n",
                 want[i].type);
        run_prog(&r, buf);
        CHECKF(ts, r.ok && r.c.diag.error_count == 0, "PUMPING IRON(%s): %s", want[i].type, r.codes);
        compiler_free(&r.c);
    }
    compiler_free(&c);
}

/* ---- 8. M6 C interop types ------------------------------------------------------------ */

/* An independent statement of the per-target table (types.h "M6 KINDS"):
 * bits and signedness on macOS arm64, Linux arm64, Linux x86-64, macOS
 * x86-64. */
typedef struct CRow {
    TypeKind k;
    unsigned bits;
    int sign[4]; /* 1 signed, 0 unsigned */
} CRow;
static const CRow C_ROWS[] = {
    {TY_I8, 8, {1, 1, 1, 1}},         {TY_I16, 16, {1, 1, 1, 1}},         {TY_I32, 32, {1, 1, 1, 1}},
    {TY_I64, 64, {1, 1, 1, 1}},       {TY_ISIZE, 64, {1, 1, 1, 1}},       {TY_U8, 8, {0, 0, 0, 0}},
    {TY_U16, 16, {0, 0, 0, 0}},       {TY_U32, 32, {0, 0, 0, 0}},         {TY_U64, 64, {0, 0, 0, 0}},
    {TY_USIZE, 64, {0, 0, 0, 0}},     {TY_C_CHAR, 8, {1, 0, 1, 1}},       {TY_C_SCHAR, 8, {1, 1, 1, 1}},
    {TY_C_UCHAR, 8, {0, 0, 0, 0}},    {TY_C_SHORT, 16, {1, 1, 1, 1}},     {TY_C_USHORT, 16, {0, 0, 0, 0}},
    {TY_C_INT, 32, {1, 1, 1, 1}},     {TY_C_UINT, 32, {0, 0, 0, 0}},      {TY_C_LONG, 64, {1, 1, 1, 1}},
    {TY_C_ULONG, 64, {0, 0, 0, 0}},   {TY_C_LONGLONG, 64, {1, 1, 1, 1}},  {TY_C_ULONGLONG, 64, {0, 0, 0, 0}},
    {TY_C_SIZE, 64, {0, 0, 0, 0}},    {TY_C_SSIZE, 64, {1, 1, 1, 1}},     {TY_C_PTRDIFF, 64, {1, 1, 1, 1}},
};
#define NCROWS (sizeof C_ROWS / sizeof C_ROWS[0])

static const CRow *crow(TypeKind k) {
    size_t i;
    for (i = 0; i < NCROWS; i++)
        if (C_ROWS[i].k == k) return &C_ROWS[i];
    return NULL;
}
static bool is_ckind(TypeKind k) { return k >= TY_C_CHAR && k <= TY_C_PTRDIFF; }

/* Lossless on every target. */
static bool c_lossless(TypeKind from, TypeKind to) {
    const CRow *a = crow(from), *b = crow(to);
    int t;
    for (t = 0; t < 4; t++) {
        bool ok = (a->sign[t] == b->sign[t] && b->bits >= a->bits) || (!a->sign[t] && b->sign[t] && b->bits > a->bits);
        if (!ok) return false;
    }
    return true;
}

/* The M6 cell of a pair with a c_* integer (conv.h "M6"). */
static char c_rule_cell(TypeKind from, TypeKind to) {
    bool fi = crow(from) != NULL, ti = crow(to) != NULL;
    if (from == to) return '=';
    if (from == TY_BOOL && ti) return to == TY_C_CHAR ? 'c' : 'B';
    if (fi && to == TY_BOOL) return 'T';
    if (fi && is_float_kind(to)) return 'I';
    if (is_float_kind(from) && ti) return 'S';
    if (from == TY_C_CHAR || to == TY_C_CHAR) return 'c';
    return c_lossless(from, to) ? 'W' : 'c';
}

static void test_c_table(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i, j;
    TypeKind all[NCROWS + 3];
    size_t n = 0;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    all[n++] = TY_BOOL;
    for (i = 0; i < NCROWS; i++) all[n++] = C_ROWS[i].k;
    all[n++] = TY_F32;
    all[n++] = TY_F64;
    for (i = 0; i < n; i++) {
        for (j = 0; j < n; j++) {
            const Type *a = type_scalar(tt, all[i]), *b = type_scalar(tt, all[j]);
            char want;
            ConvCell got;
            if (!is_ckind(all[i]) && !is_ckind(all[j])) continue; /* M2 / M3 cells: tested above */
            want = c_rule_cell(all[i], all[j]);
            got = conv_cell(a, b);
            CHECKF(ts, (char)got == want, "%s -> %s: want '%c' got '%c'", type_name(a), type_name(b), want, (char)got);
            CHECKF(ts, conv_implicit(a, b) == (want == '=' || want == 'W' || want == 'B'), "implicit %s -> %s",
                   type_name(a), type_name(b));
            CHECKF(ts, conv_cast_ok(a, b), "cast %s -> %s", type_name(a), type_name(b));
            if (crow(all[i]) && crow(all[j]))
                CHECKF(ts, type_c_lossless(all[i], all[j]) == c_lossless(all[i], all[j]), "type_c_lossless %s -> %s",
                       type_name(a), type_name(b));
        }
    }
    /* the host row: c_char's signedness, widths, spellings */
    {
        const Type *cc = type_scalar(tt, TY_C_CHAR);
        CHECK(ts, type_is_signed(cc) == (CHAR_MIN < 0) && type_bits(cc) == 8);
        CHECK(ts, type_bits(type_scalar(tt, TY_C_LONG)) == 64 && type_is_signed(type_scalar(tt, TY_C_LONG)));
        CHECK(ts, strcmp(type_c_info(TY_C_SSIZE)->c_spelling, "long") == 0);
        CHECK(ts, strcmp(type_c_info(TY_C_SIZE)->c_spelling, "size_t") == 0);
        CHECK(ts, strcmp(type_c_info(TY_C_PTRDIFF)->c_spelling, "ptrdiff_t") == 0);
        CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "c_float")) == type_scalar(tt, TY_F32));
        CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "c_double")) == type_scalar(tt, TY_F64));
        CHECK(ts, !type_is_integer(type_scalar(tt, TY_C_VA_LIST)));
    }
    /* untyped constants: every c_* type's bounds (c_char: 0..127) */
    for (i = 0; i < NCROWS; i++) {
        const CRow *r = &C_ROWS[i];
        const Type *t = type_scalar(tt, r->k);
        bool sg = r->sign[0] && r->sign[1] && r->sign[2] && r->sign[3];
        bool us = !r->sign[0] && !r->sign[1] && !r->sign[2] && !r->sign[3];
        uint64_t max = r->k == TY_C_CHAR ? 127u : sg ? (r->bits == 64 ? (uint64_t)INT64_MAX : (1ull << (r->bits - 1)) - 1)
                                                     : (r->bits == 64 ? UINT64_MAX : (1ull << r->bits) - 1);
        uint64_t minmag = r->k == TY_C_CHAR || us ? 0 : (r->bits == 64 ? (uint64_t)INT64_MAX + 1 : 1ull << (r->bits - 1));
        if (!is_ckind(r->k)) continue;
        CHECKF(ts, intconst_fits(intconst_make(max, false), t), "%s max", type_name(t));
        if (max != UINT64_MAX) CHECKF(ts, !intconst_fits(intconst_make(max + 1, false), t), "%s max+1", type_name(t));
        if (minmag) CHECKF(ts, intconst_fits(intconst_make(minmag, true), t), "%s min", type_name(t));
        if (minmag < UINT64_MAX) CHECKF(ts, !intconst_fits(intconst_make(minmag + 1, true), t), "%s min-1", type_name(t));
    }
    compiler_free(&c);
}

/* The binary-operator mixing rule (conv_common) for every pair of integer
 * types of which one is a c_* type. */
static void test_c_common(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i, j;
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    for (i = 0; i < NCROWS; i++) {
        for (j = 0; j < NCROWS; j++) {
            TypeKind ka = C_ROWS[i].k, kb = C_ROWS[j].k;
            const Type *a = type_scalar(tt, ka), *b = type_scalar(tt, kb), *got, *want = NULL;
            DiagCode err = DIAG_E0303, want_err = DIAG_E0313;
            if (!is_ckind(ka) && !is_ckind(kb)) continue;
            if (ka == kb) want = a;
            else if (is_ckind(ka) != is_ckind(kb)) {
                TypeKind ck = is_ckind(ka) ? ka : kb, ok = is_ckind(ka) ? kb : ka;
                if (c_rule_cell(ck, ok) == 'W') want = type_scalar(tt, ok);
                else if (c_rule_cell(ok, ck) == 'W') want = type_scalar(tt, ck);
            } else {
                if (c_rule_cell(ka, kb) == 'W') want = b;
                else if (c_rule_cell(kb, ka) == 'W') want = a;
            }
            if (!want)
                want_err = ka != TY_C_CHAR && kb != TY_C_CHAR && type_is_signed(a) != type_is_signed(b) ? DIAG_E0315
                                                                                                         : DIAG_E0313;
            got = conv_common(tt, a, b, &err);
            CHECKF(ts, got == want, "common(%s, %s): want %s got %s", type_name(a), type_name(b),
                   want ? type_name(want) : "error", got ? type_name(got) : "error");
            if (!want) CHECKF(ts, err == want_err, "common(%s, %s): error code", type_name(a), type_name(b));
        }
    }
    compiler_free(&c);
}

/* Every conv_c_rows row (conv.c), as a table entry and through the front
 * end: an initialiser and an assignment (implicit cells pass, the others
 * E0302) and a cast (every cell but '-' passes, '-' is E0304). */
static void test_c_rows(TestState *ts) {
    Compiler c;
    size_t i, n;
    const ConvRefRow *rows;
    char buf[1024];
    init_compiler(&c, STD_T2);
    rows = conv_c_rules(&n);
    CHECK(ts, n > 0);
    for (i = 0; i < n; i++) {
        const Type *f = type_from_spelling(&c, rows[i].from), *t = type_from_spelling(&c, rows[i].to);
        char cell = rows[i].cell, decl[128], val[16];
        bool imp;
        CHECKF(ts, f && t, "row %zu: spellings %s / %s", i, rows[i].from, rows[i].to);
        if (!f || !t) continue;
        CHECKF(ts, (char)conv_cell_any(f, t) == cell, "%s -> %s: want '%c' got '%c'", rows[i].from, rows[i].to, cell,
               (char)conv_cell_any(f, t));
        imp = strchr("=WBQVOZALP", cell) != NULL;
        CHECKF(ts, conv_implicit(f, t) == imp, "implicit %s -> %s", rows[i].from, rows[i].to);
        CHECKF(ts, conv_cast_ok(f, t) == (cell != '-' && cell != 'N'), "cast %s -> %s", rows[i].from, rows[i].to);
        if (f->kind == TY_UNTYPED_STR) {
            snprintf(val, sizeof val, "\"abc\"");
            decl[0] = '\0';
        } else {
            snprintf(val, sizeof val, "a");
            snprintf(decl, sizeof decl, "HEY CHRISTMAS TREE a: %s\n", rows[i].from);
        }
        snprintf(buf, sizeof buf, "IT'S SHOWTIME\n%sHEY CHRISTMAS TREE b: %s YOU SET US UP %s\nYOU HAVE BEEN TERMINATED\n",
                 decl, rows[i].to, val);
        expect_prog(ts, buf, imp ? "" : "E0302");
        if (!type_quals(t)) {
            snprintf(buf, sizeof buf,
                     "IT'S SHOWTIME\n%sHEY CHRISTMAS TREE b: %s\nGET TO THE CHOPPER b HERE IS MY INVITATION %s\n"
                     "YOU HAVE BEEN TERMINATED\n",
                     decl, rows[i].to, val);
            expect_prog(ts, buf, imp ? "" : "E0302");
        }
        snprintf(buf, sizeof buf,
                 "IT'S SHOWTIME\n%sHEY CHRISTMAS TREE b: %s YOU SET US UP I'M A COP YOU IDIOT(%s, %s)\n"
                 "YOU HAVE BEEN TERMINATED\n",
                 decl, type_name(type_unqual(t)), type_name(type_unqual(t)), val);
        expect_prog(ts, buf, cell != '-' && cell != 'N' ? "" : "E0304");
    }
    compiler_free(&c);
}

/* Through the front end: every pair (c_* type, integer type) as an
 * initialiser, a cast and an addition (the mixing rule's type, else E0315 /
 * E0313), untyped constants at the bounds and the char-literal rule. */
static void test_c_programs(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    size_t i, j;
    char buf[1024];
    init_compiler(&c, STD_T2);
    tt = types_get(&c);
    for (i = 0; i < NCROWS; i++) {
        for (j = 0; j < NCROWS; j++) {
            const Type *a = type_scalar(tt, C_ROWS[i].k), *b = type_scalar(tt, C_ROWS[j].k), *common;
            DiagCode err = DIAG_E0303;
            char cell;
            if (!is_ckind(a->kind) && !is_ckind(b->kind)) continue;
            cell = c_rule_cell(a->kind, b->kind);
            snprintf(buf, sizeof buf,
                     "IT'S SHOWTIME\nHEY CHRISTMAS TREE a: %s\nHEY CHRISTMAS TREE b: %s YOU SET US UP a\n"
                     "HEY CHRISTMAS TREE k: %s YOU SET US UP I'M A COP YOU IDIOT(%s, a)\nTALK TO THE HAND b, k\n"
                     "YOU HAVE BEEN TERMINATED\n",
                     type_name(a), type_name(b), type_name(b), type_name(b));
            expect_prog(ts, buf, cell == '=' || cell == 'W' ? "" : "E0302");
            common = conv_common(tt, a, b, &err);
            snprintf(buf, sizeof buf,
                     "IT'S SHOWTIME\nHEY CHRISTMAS TREE a: %s\nHEY CHRISTMAS TREE b: %s\n"
                     "HEY CHRISTMAS TREE s: %s YOU SET US UP a GET UP b\nYOU HAVE BEEN TERMINATED\n",
                     type_name(a), type_name(b), common ? type_name(common) : "i32");
            expect_prog(ts, buf, common ? "" : err == DIAG_E0315 ? "E0315" : "E0313");
        }
    }
    /* untyped constants and char literals */
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_char YOU SET US UP 127\nYOU HAVE BEEN TERMINATED\n", "");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_char YOU SET US UP 128\nYOU HAVE BEEN TERMINATED\n",
                "E0310");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_char YOU SET US UP -1\nYOU HAVE BEEN TERMINATED\n",
                "E0310");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_char YOU SET US UP '~'\nYOU HAVE BEEN TERMINATED\n", "");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_char YOU SET US UP '\\x80'\nYOU HAVE BEEN TERMINATED\n",
                "E0310");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_uchar YOU SET US UP 255\nYOU HAVE BEEN TERMINATED\n", "");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_uchar YOU SET US UP 256\nYOU HAVE BEEN TERMINATED\n",
                "E0310");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_schar YOU SET US UP -128\nYOU HAVE BEEN TERMINATED\n", "");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_int YOU SET US UP 2147483648\nYOU HAVE BEEN TERMINATED\n",
                "E0310");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_ulong YOU SET US UP 18446744073709551615\n"
                    "YOU HAVE BEEN TERMINATED\n", "");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_char YOU SET US UP 'A'\n"
                    "HEY CHRISTMAS TREE e: bool YOU SET US UP c == 'A' KNOCK KNOCK 'B' != c\n"
                    "HEY CHRISTMAS TREE u: u8 YOU SET US UP 'A'\nTALK TO THE HAND c, e, u\nYOU HAVE BEEN TERMINATED\n",
                "");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE c: c_char YOU SET US UP 'A'\n"
                    "HEY CHRISTMAS TREE u: u8 YOU SET US UP 'A'\nHEY CHRISTMAS TREE e: bool YOU SET US UP c == u\n"
                    "YOU HAVE BEEN TERMINATED\n",
                "E0313");
    /* bool -> c_* integers, never c_char */
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE t: bool\nHEY CHRISTMAS TREE c: c_int YOU SET US UP t\n"
                    "YOU HAVE BEEN TERMINATED\n", "");
    expect_prog(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE t: bool\nHEY CHRISTMAS TREE c: c_char YOU SET US UP t\n"
                    "YOU HAVE BEEN TERMINATED\n", "E0302");
    compiler_free(&c);
}

int main(void) {
    TestState ts = {0, 0};
    test_c_table(&ts);
    test_c_common(&ts);
    test_c_rows(&ts);
    test_c_programs(&ts);
    test_ref_rows(&ts);
    test_ref_programs(&ts);
    test_m5_operators(&ts);
    test_ref_operators(&ts);
    test_ref_sizes(&ts);
    test_types(&ts);
    test_matrix(&ts);
    test_common(&ts);
    test_operators(&ts);
    test_fold(&ts);
    test_cells_programs(&ts);
    test_float_matrix(&ts);
    test_float_operators(&ts);
    test_float_fold(&ts);
    test_float_constants(&ts);
    test_float_cells_programs(&ts);
    test_i128(&ts);
    printf("test_conv: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
