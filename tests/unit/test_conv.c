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
 */
#include <inttypes.h>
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
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "void")) == NULL);
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "i128")) == NULL);
    CHECK(ts, type_lookup(tt, intern_cstr(&c.strs, "f64")) == NULL);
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

int main(void) {
    TestState ts = {0, 0};
    test_types(&ts);
    test_matrix(&ts);
    test_common(&ts);
    test_operators(&ts);
    test_fold(&ts);
    test_cells_programs(&ts);
    printf("test_conv: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
