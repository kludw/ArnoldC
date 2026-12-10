/* types.c - the type table and integer-limit helpers (see types.h). */
#include "sema/types.h"

#include <float.h>
#include <math.h>

#include "compiler.h"

static void add_scalar(TypeTable *tt, Interner *strs, TypeKind kind, const char *name, uint32_t size) {
    Type *t = &tt->scalars[kind];
    t->kind = kind;
    t->name = intern_cstr(strs, name);
    t->size = size;
    t->align = size ? size : 1;
    t->id = tt->next_id++;
}

static void add_name(TypeTable *tt, Interner *strs, const char *name, TypeKind kind) {
    map_put(&tt->by_name, intern_cstr(strs, name), &tt->scalars[kind]);
}

const TypeTable *types_get(Compiler *c) {
    TypeTable *tt;
    Interner *s = &c->strs;
    if (c->types) return c->types;
    tt = ARENA_NEW(&c->arena, TypeTable);
    map_init(&tt->by_name, &c->arena);
    add_scalar(tt, s, TY_VOID, "void", 0);
    add_scalar(tt, s, TY_BOOL, "bool", 1);
    add_scalar(tt, s, TY_I8, "i8", 1);
    add_scalar(tt, s, TY_I16, "i16", 2);
    add_scalar(tt, s, TY_I32, "i32", 4);
    add_scalar(tt, s, TY_I64, "i64", 8);
    add_scalar(tt, s, TY_ISIZE, "isize", TYPE_PTR_BITS / 8);
    add_scalar(tt, s, TY_U8, "u8", 1);
    add_scalar(tt, s, TY_U16, "u16", 2);
    add_scalar(tt, s, TY_U32, "u32", 4);
    add_scalar(tt, s, TY_U64, "u64", 8);
    add_scalar(tt, s, TY_USIZE, "usize", TYPE_PTR_BITS / 8);
    add_scalar(tt, s, TY_F32, "f32", 4);
    add_scalar(tt, s, TY_F64, "f64", 8);
    add_scalar(tt, s, TY_UNTYPED_INT, "untyped integer constant", 0);
    add_scalar(tt, s, TY_UNTYPED_BOOL, "untyped boolean constant", 0);
    add_scalar(tt, s, TY_UNTYPED_FLOAT, "untyped floating-point constant", 0);
    add_scalar(tt, s, TY_UNTYPED_STR, "string literal", 0);
    add_scalar(tt, s, TY_POISON, "<error>", 0);
    /* The universe of type names. M3 adds f32, f64 and void (void is valid
     * only as a return type: sema reports E0307 elsewhere). Until the M3
     * parser accepts them, parse_type.c still reports E0199 for the names
     * f32 / f64 / void, so registering them changes nothing for M2 input. */
    add_name(tt, s, "bool", TY_BOOL);
    add_name(tt, s, "i8", TY_I8);
    add_name(tt, s, "i16", TY_I16);
    add_name(tt, s, "i32", TY_I32);
    add_name(tt, s, "int", TY_I32); /* legacy int == i32 */
    add_name(tt, s, "i64", TY_I64);
    add_name(tt, s, "isize", TY_ISIZE);
    add_name(tt, s, "u8", TY_U8);
    add_name(tt, s, "u16", TY_U16);
    add_name(tt, s, "u32", TY_U32);
    add_name(tt, s, "u64", TY_U64);
    add_name(tt, s, "usize", TY_USIZE);
    add_name(tt, s, "f32", TY_F32);
    add_name(tt, s, "f64", TY_F64);
    add_name(tt, s, "void", TY_VOID);
    c->types = tt;
    return tt;
}

const Type *type_scalar(const TypeTable *tt, TypeKind kind) {
    if (!tt || (unsigned)kind >= TY_SCALAR_COUNT) return NULL;
    return &tt->scalars[kind];
}

const Type *type_lookup(const TypeTable *tt, StrId name) {
    if (!tt || !name) return NULL;
    return (const Type *)map_get(&tt->by_name, name);
}

unsigned type_bits(const Type *t) {
    if (!t) return 0;
    switch (t->kind) {
    case TY_BOOL: case TY_I8: case TY_U8: return 8;
    case TY_I16: case TY_U16: return 16;
    case TY_I32: case TY_U32: return 32;
    case TY_I64: case TY_U64: return 64;
    case TY_ISIZE: case TY_USIZE: return TYPE_PTR_BITS;
    default: return 0;
    }
}

unsigned type_float_bits(const Type *t) {
    if (!t) return 0;
    return t->kind == TY_F32 ? 32u : t->kind == TY_F64 ? 64u : 0u;
}

double type_float_max(const Type *t) {
    if (!t) return 0.0;
    if (t->kind == TY_F32) return (double)FLT_MAX;
    if (t->kind == TY_F64) return DBL_MAX;
    return 0.0;
}

/* Rounding to f32 without relying on the (undefined in ISO C, IEEE in
 * Annex F) conversion of an out-of-range double: FLT_MAX + half an ulp
 * (2^128 - 2^103) and beyond round to infinity (ties-to-even: FLT_MAX's
 * significand is odd), anything between FLT_MAX and that bound rounds down
 * to FLT_MAX, and every other finite value is in range for the cast. */
double type_float_round(const Type *t, double v) {
    const double f32_inf_bound = 0x1.ffffffp127;
    if (!t || t->kind != TY_F32 || v != v) return v;
    if (v >= f32_inf_bound) return (double)INFINITY;
    if (v <= -f32_inf_bound) return -(double)INFINITY;
    if (v > FLT_MAX) return (double)FLT_MAX;
    if (v < -FLT_MAX) return -(double)FLT_MAX;
    return (double)(float)v;
}

bool floatconst_fits(double v, const Type *t) {
    double r;
    if (!type_is_float(t)) return false;
    if (v != v || v > DBL_MAX || v < -DBL_MAX) return true; /* NaN, +-inf */
    r = type_float_round(t, v);
    return r <= DBL_MAX && r >= -DBL_MAX;
}

uint64_t type_wrap_bits(const Type *t, uint64_t bits) {
    unsigned w = type_bits(t);
    uint64_t mask;
    if (type_is_bool(t)) return bits & 1u;
    if (w == 0 || w >= 64) return bits;
    mask = (UINT64_C(1) << w) - 1;
    bits &= mask;
    if (type_is_signed(t) && ((bits >> (w - 1)) & 1u)) bits |= ~mask;
    return bits;
}

uint64_t type_min_bits(const Type *t) {
    unsigned w = type_bits(t);
    if (!type_is_signed(t)) return 0;
    return type_wrap_bits(t, UINT64_C(1) << (w - 1));
}

uint64_t type_max_bits(const Type *t) {
    unsigned w = type_bits(t);
    if (type_is_bool(t)) return 1;
    if (type_is_signed(t)) return (UINT64_C(1) << (w - 1)) - 1;
    if (type_is_unsigned(t)) return w >= 64 ? UINT64_MAX : (UINT64_C(1) << w) - 1;
    return 0;
}

bool intconst_fits(IntConst v, const Type *t) {
    unsigned w = type_bits(t);
    if (type_is_bool(t)) return !v.neg && v.mag <= 1;
    if (type_is_unsigned(t)) return !v.neg && (w >= 64 || v.mag <= ((UINT64_C(1) << w) - 1));
    if (type_is_signed(t)) {
        uint64_t limit = UINT64_C(1) << (w - 1); /* |min|; max = limit - 1 */
        return v.neg ? v.mag <= limit : v.mag < limit;
    }
    return false;
}

uint64_t intconst_bits(IntConst v, const Type *t) {
    uint64_t bits = v.neg ? (uint64_t)0 - v.mag : v.mag;
    if (type_is_bool(t)) return v.mag != 0;
    return type_wrap_bits(t, bits);
}

const char *type_name(const Type *t) { return t && t->name ? t->name : "<no type>"; }

void type_print(StrBuf *sb, const Type *t) { strbuf_puts(sb, type_name(t)); }
