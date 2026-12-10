/* types.c - the type table and integer-limit helpers (see types.h). */
#include "sema/types.h"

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
    add_scalar(tt, s, TY_UNTYPED_INT, "untyped integer constant", 0);
    add_scalar(tt, s, TY_UNTYPED_BOOL, "untyped boolean constant", 0);
    add_scalar(tt, s, TY_UNTYPED_STR, "string literal", 0);
    add_scalar(tt, s, TY_POISON, "<error>", 0);
    /* The universe of type names. `void` is not nameable in M2 (M3 return
     * types use THERE IS NO BATHROOM / void). */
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
