/* types.h - hash-consed types (§3.2 sema/types.{c,h}, §4.2). Owner: sema (P3).
 *
 * Types are canonical: one Type object per distinct type per Compiler, so
 * type equality is pointer equality. Scalar types are singletons created
 * with the table; structural types (pointers, arrays, slices, fn types:
 * M4/M5) will be hash-consed through the same TypeTable. Every Type lives
 * in c->arena and is never freed. No globals: the table hangs off the
 * Compiler (types_get(c) builds it lazily, like trie_get).
 *
 * M2 KINDS
 *   TY_VOID                      `void` (no values; function results, M3)
 *   TY_BOOL                      `bool` / TRUE LIES: 1 byte, prints 1/0
 *   TY_I8 .. TY_I64, TY_ISIZE    signed integers (isize = ptrdiff_t)
 *   TY_U8 .. TY_U64, TY_USIZE    unsigned integers (usize = size_t)
 *   `int` is NOT a kind: the name `int` (and YOU'RE ONE UGLY MOTHERFUCKER)
 *   resolves to the TY_I32 singleton. Messages print `i32`.
 *
 * M3 KINDS
 *   TY_F32, TY_F64               IEEE-754 binary32 / binary64 (`f32`, `f64`,
 *                                THE ICE AGE = f64). Concrete scalar types
 *                                like the integers (conv.h rows 'W' f32->f64,
 *                                'R', 'S', 'I'); NOT truth-testable (a float
 *                                condition is E0306), no bitwise operators.
 *   TY_VOID                      now nameable as `void`, but only as a
 *                                function's return type (E0307 elsewhere);
 *                                also the type of a call to a void function
 *                                (sema.h S13) and FuncSig.ret of one.
 *   Universe names added in M3: f32, f64, void. (THE ICE AGE maps to "f64"
 *   through its keywords.def doc, like the M2 alias phrases.)
 *
 * PSEUDO TYPES (never the type of a variable, never reach lowering)
 *   TY_UNTYPED_INT   an integer literal (not a char literal) before sema
 *                    gives it a type; also an operator whose operands are
 *                    all untyped. Converts implicitly to every integer type
 *                    if the value fits (E0310 otherwise); defaults to int.
 *   TY_UNTYPED_BOOL  @NO PROBLEMO / @I LIED. Converts implicitly to bool and
 *                    (as 1/0) to every integer type; defaults to int
 *                    (§4.2 inference: `YOU SET US UP @NO PROBLEMO` is int).
 *   TY_UNTYPED_FLOAT (M3) a floating-point literal (1.5, 1e9) before sema
 *                    gives it a type; also an operator whose operands are
 *                    all untyped and at least one is a float constant
 *                    (`1.5 GET UP 2`). Its exact value is a double
 *                    (ExprConst.f; untyped float arithmetic is folded in
 *                    double). Converts implicitly to f32 and f64 (to f32:
 *                    E0310 when the value is finite but rounds to +-inf in
 *                    f32); never implicitly to an integer or bool (E0302);
 *                    defaults to f64. An untyped INT constant also converts
 *                    implicitly to f32/f64 (always in range: rounded to
 *                    nearest when the integer has more than 24/53 bits).
 *   TY_UNTYPED_STR   a string literal: printable only (str is M4)
 *   TY_POISON        the type of an expression that already produced an
 *                    error; every check accepts it silently so one cause
 *                    produces one error (§7 recovery)
 *
 * TARGETS. Both supported targets (macOS arm64, Linux x86-64) are LP64:
 * isize/usize are 64 bits (TYPE_PTR_BITS). The conversion rules in conv.h
 * nevertheless treat isize/usize as "at least 32, at most 64 bits", so
 * that code stays portable (i64 -> isize needs a cast).
 */
#ifndef ARNOLDC_SEMA_TYPES_H
#define ARNOLDC_SEMA_TYPES_H

#include <stdbool.h>
#include <stdint.h>

#include "util/intern.h"
#include "util/map.h"
#include "util/strbuf.h"

struct Compiler;

#define TYPE_PTR_BITS 64u

typedef enum TypeKind {
    TY_VOID,
    TY_BOOL,
    TY_I8, TY_I16, TY_I32, TY_I64, TY_ISIZE,
    TY_U8, TY_U16, TY_U32, TY_U64, TY_USIZE,
    TY_F32, TY_F64,                             /* M3 */
    /* pseudo types */
    TY_UNTYPED_INT,
    TY_UNTYPED_BOOL,
    TY_UNTYPED_FLOAT,                           /* M3 */
    TY_UNTYPED_STR,
    TY_POISON,
    /* later milestones (placeholders: no Type of these kinds exists in M3) */
    TY_PTR, TY_ARRAY, TY_SLICE, TY_STR,         /* M4 */
    TY_STRUCT, TY_UNION, TY_ENUM, TY_FN,        /* M5 */
    TY_C_INT,                                   /* M6: c_* primitives (a subkind field will say which) */
    TY_KIND_COUNT_
} TypeKind;

/* Kinds TY_VOID .. TY_POISON are singletons, stored in TypeTable.scalars. */
#define TY_SCALAR_COUNT ((unsigned)TY_POISON + 1u)

typedef struct Type {
    TypeKind kind;
    StrId name;          /* canonical spelling for messages: "i32", "bool",
                            "untyped integer constant", ... (interned) */
    uint32_t size;       /* bytes (bool 1, i8 1, ..., isize 8, f32 4, f64 8); 0 for void
                            and pseudo types */
    uint32_t align;      /* bytes */
    uint32_t id;         /* unique per TypeTable, in creation order (deterministic
                            ordering, hash-consing keys) */
    /* M4/M5 structural fields (elem, count, fields, params, ...) go here. */
} Type;

typedef struct TypeTable {
    Type scalars[TY_SCALAR_COUNT]; /* indexed by kind */
    Map by_name;         /* StrId -> const Type*: the universe scope of type
                            names (i8 ... usize, int, bool; M3: f32, f64,
                            void). Type names live in
                            their own namespace: a variable named `int` (legal
                            in legacy code) never hides the type `int`. */
    uint32_t next_id;
} TypeTable;

/* The Compiler's table, built on first use in c->arena (types.c). */
const TypeTable *types_get(struct Compiler *c);

/* The singleton of a scalar or pseudo kind (kind <= TY_POISON). */
const Type *type_scalar(const TypeTable *tt, TypeKind kind);
/* Universe lookup: "i8" ... "usize", "int" (== i32), "bool". NULL if unknown
 * (the caller reports E0305). Alias phrases are mapped to these names by the
 * parser (TypeExpr.name), so this is the only lookup sema needs. */
const Type *type_lookup(const TypeTable *tt, StrId name);

/* ---- queries (all accept NULL and return false / 0) ------------------------ */
static inline bool type_is_bool(const Type *t) { return t && t->kind == TY_BOOL; }
static inline bool type_is_signed(const Type *t) { return t && t->kind >= TY_I8 && t->kind <= TY_ISIZE; }
static inline bool type_is_unsigned(const Type *t) { return t && t->kind >= TY_U8 && t->kind <= TY_USIZE; }
/* A concrete integer type (not bool, not untyped). */
static inline bool type_is_integer(const Type *t) { return type_is_signed(t) || type_is_unsigned(t); }
/* M3: f32 or f64 (concrete). */
static inline bool type_is_float(const Type *t) { return t && (t->kind == TY_F32 || t->kind == TY_F64); }
/* M3: a concrete integer or float type (not bool). */
static inline bool type_is_numeric(const Type *t) { return type_is_integer(t) || type_is_float(t); }
static inline bool type_is_void(const Type *t) { return t && t->kind == TY_VOID; }
static inline bool type_is_untyped(const Type *t) {
    return t && (t->kind == TY_UNTYPED_INT || t->kind == TY_UNTYPED_BOOL || t->kind == TY_UNTYPED_FLOAT ||
                 t->kind == TY_UNTYPED_STR);
}
static inline bool type_is_poison(const Type *t) { return t && t->kind == TY_POISON; }
/* bool, a concrete integer type, or an untyped int/bool constant (M2
 * meaning, unchanged: floats are NOT included; use type_is_float). */
static inline bool type_is_scalar_value(const Type *t) {
    return type_is_bool(t) || type_is_integer(t) || (t && (t->kind == TY_UNTYPED_INT || t->kind == TY_UNTYPED_BOOL));
}

/* Width in bits on the current targets: bool 8 (its storage; values are
 * 0/1), i8/u8 8, ..., isize/usize TYPE_PTR_BITS; 0 for anything else
 * (floats included: integer helpers below must not see them; use
 * type_float_bits). */
unsigned type_bits(const Type *t);
/* M3: 32 for f32, 64 for f64, 0 otherwise. */
unsigned type_float_bits(const Type *t);
/* M3: the largest finite value of f32 / f64 (FLT_MAX / DBL_MAX) as a double;
 * @max(T) is this, @min(T) its negation (§4.2 Limits: the finite extremes,
 * not +-inf and not the smallest subnormal). 0 for other types. */
double type_float_max(const Type *t);
/* M3: v (a double) converted to float type t: f64 -> v; f32 -> (double)(float)v
 * (round to nearest even). */
double type_float_round(const Type *t, double v);
/* M3: E0310 check for an untyped float constant converted to float type t:
 * false iff v is finite and type_float_round(t, v) is +-inf (a finite
 * constant overflowing f32). NaN and +-inf (from folding, e.g. 1.0 / 0.0)
 * always fit: IEEE values, not range errors. Always true for f64. */
bool floatconst_fits(double v, const Type *t);
/* Limits of a concrete integer type, as two's complement bits (see
 * ExprConst.bits in ast.h: sign-extended for signed types). bool: 0 / 1. */
uint64_t type_min_bits(const Type *t);
uint64_t type_max_bits(const Type *t);

/* ---- exact integer constants -------------------------------------------------
 * The value of an untyped integer constant (a literal, possibly with a folded
 * minus): sign and magnitude, so the whole range [-(2^64-1), 2^64-1] of
 * written literals is representable (`-0` is normalised to 0). */
typedef struct IntConst {
    uint64_t mag;
    bool neg;
} IntConst;

static inline IntConst intconst_make(uint64_t mag, bool neg) {
    IntConst v;
    v.mag = mag;
    v.neg = neg && mag != 0;
    return v;
}
/* Does v lie within the range of the concrete integer type t (bool: 0 or 1)?
 * This is the E0310 check for a single untyped constant (§4.2 rule 2). */
bool intconst_fits(IntConst v, const Type *t);
/* v converted to t with wrapping (two's complement), in ExprConst.bits form. */
uint64_t intconst_bits(IntConst v, const Type *t);
/* Normalise raw bits to t's width: truncate, then sign- or zero-extend (the
 * ExprConst.bits form). */
uint64_t type_wrap_bits(const Type *t, uint64_t bits);

/* ---- function signatures (M3; internal: NOT a user-visible fn type, which
 * arrives with function values in M5) ------------------------------------------
 * Built by sema's collection pass for every DECL_FUNC (and for main) after
 * its header types are resolved, and hung on Symbol.sig (SYM_FUNC) and
 * FuncDecl.sig. Arena-allocated, never hash-consed (no type equality on
 * signatures is needed before fn types exist). */
typedef struct FuncSig {
    const Type *ret;            /* TY_VOID singleton for a void function (no
                                   GIVE THESE PEOPLE AIR, or `... AIR void`);
                                   i32 for a bare GIVE THESE PEOPLE AIR */
    const Type *const *params;  /* nparams entries, in order; an untyped
                                   parameter is i32; poison after E0305 /
                                   E0307 */
    uint32_t nparams;
    bool legacy;                /* "legacy shape" (§4.6): multi-line header,
                                   every parameter untyped and no return
                                   type written. Falling off the end of a
                                   value-returning legacy function returns 1
                                   with W0502; any other function returning
                                   a value gets E0501 instead. Main without a
                                   GIVE THESE PEOPLE AIR line is legacy too. */
} FuncSig;

/* "i32", "bool", "untyped integer constant", ... (for messages: callers add
 * the backticks). */
const char *type_name(const Type *t);
void type_print(StrBuf *sb, const Type *t);

#endif
