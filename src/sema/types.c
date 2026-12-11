/* types.c - the type table and integer-limit helpers (see types.h). */
#include "sema/types.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "compiler.h"
#include "util/vec.h"

static void add_scalar(TypeTable *tt, Interner *strs, TypeKind kind, const char *name, uint32_t size) {
    Type *t = &tt->scalars[kind];
    t->kind = kind;
    t->name = intern_cstr(strs, name);
    t->size = size;
    t->align = size ? size : 1;
    t->id = tt->next_id++;
    t->unqual = t;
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
    add_scalar(tt, s, TY_UNTYPED_ZERO, "@PLAIN ZERO", 0);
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
    /* M4: str, the one structural singleton (parse_type.c reports E0199 for
     * the name until the M4 parser lands, so this changes nothing before) */
    map_init(&tt->structural, &c->arena);
    {
        Type *str = ARENA_NEW(&c->arena, Type);
        str->kind = TY_STR;
        str->name = intern_cstr(s, "str");
        str->size = 2u * (TYPE_PTR_BITS / 8u);
        str->align = TYPE_PTR_BITS / 8u;
        str->id = tt->next_id++;
        str->unqual = str;
        tt->str = str;
        map_put(&tt->by_name, str->name, str);
    }
    c->types = tt;
    return tt;
}

/* ---- M4: structural types ---------------------------------------------------------- */

static TypeTable *table(Compiler *c) {
    types_get(c);
    return c->types;
}

/* prefix + inner name, bounded by TYPE_NAME_MAX (types.h NAMES). */
static StrId bounded_name(Compiler *c, const char *prefix, const char *inner) {
    size_t lp = strlen(prefix), li = strlen(inner);
    char buf[TYPE_NAME_MAX + 8];
    if (lp + li <= TYPE_NAME_MAX) {
        memcpy(buf, prefix, lp);
        memcpy(buf + lp, inner, li);
        return compiler_intern(c, buf, lp + li);
    }
    {
        /* keep the first half and the last half around "..." */
        const size_t half = (TYPE_NAME_MAX - 3u) / 2u;
        size_t n = 0, take;
        char *joined = arena_printf(&c->scratch, "%s%s", prefix, inner);
        size_t lj = lp + li;
        take = half;
        memcpy(buf, joined, take);
        n = take;
        memcpy(buf + n, "...", 3);
        n += 3;
        memcpy(buf + n, joined + lj - half, half);
        n += half;
        return compiler_intern(c, buf, n);
    }
}

/* Look up or create the structural type with hash-consing key `key`. */
static Type *intern_type(Compiler *c, const char *key, bool *created) {
    TypeTable *tt = table(c);
    StrId k = compiler_intern(c, key, strlen(key));
    Type *t = (Type *)map_get(&tt->structural, k);
    *created = false;
    if (t) return t;
    t = ARENA_NEW(&c->arena, Type);
    memset(t, 0, sizeof *t);
    t->id = tt->next_id++;
    t->unqual = t;
    map_put(&tt->structural, k, t);
    *created = true;
    return t;
}

const Type *type_ptr(Compiler *c, const Type *pointee) {
    char key[32];
    bool created;
    Type *t;
    if (!pointee) return NULL;
    snprintf(key, sizeof key, "P%u", (unsigned)pointee->id);
    t = intern_type(c, key, &created);
    if (created) {
        t->kind = TY_PTR;
        t->elem = pointee;
        t->size = TYPE_PTR_BITS / 8u;
        t->align = TYPE_PTR_BITS / 8u;
        t->name = bounded_name(c, "*", type_name(pointee));
    }
    return t;
}

const Type *type_array(Compiler *c, const Type *elem, uint64_t count) {
    char key[48], prefix[32];
    bool created;
    Type *t;
    if (!elem || count == 0 || elem->size == 0) return NULL;
    if (count > TYPE_MAX_OBJECT_SIZE / elem->size) return NULL;
    snprintf(key, sizeof key, "A%llu:%u", (unsigned long long)count, (unsigned)elem->id);
    t = intern_type(c, key, &created);
    if (created) {
        t->kind = TY_ARRAY;
        t->elem = elem;
        t->count = count;
        t->size = count * elem->size;
        t->align = elem->align;
        snprintf(prefix, sizeof prefix, "[%llu]", (unsigned long long)count);
        t->name = bounded_name(c, prefix, type_name(elem));
    }
    return t;
}

const Type *type_slice(Compiler *c, const Type *elem) {
    char key[32];
    bool created;
    Type *t;
    if (!elem) return NULL;
    snprintf(key, sizeof key, "S%u", (unsigned)elem->id);
    t = intern_type(c, key, &created);
    if (created) {
        t->kind = TY_SLICE;
        t->elem = elem;
        t->size = 2u * (TYPE_PTR_BITS / 8u);
        t->align = TYPE_PTR_BITS / 8u;
        t->name = bounded_name(c, "[]", type_name(elem));
    }
    return t;
}

const Type *type_str(Compiler *c) { return table(c)->str; }

const Type *type_qualified(Compiler *c, const Type *base, unsigned quals) {
    char key[32];
    bool created;
    Type *t;
    const Type *u;
    if (!base) return NULL;
    quals = (quals | base->quals) & (unsigned)(TQ_CONST | TQ_VOLATILE);
    u = type_unqual(base);
    if (quals == 0) return u;
    if (u->kind >= TY_UNTYPED_INT && u->kind <= TY_POISON) return base;
    if (quals == base->quals) return base;
    snprintf(key, sizeof key, "Q%u:%u", quals, (unsigned)u->id);
    t = intern_type(c, key, &created);
    if (created) {
        uint32_t id = t->id;     /* assigned by intern_type */
        *t = *u;                 /* same kind, size, align, elem, count */
        t->id = id;
        t->quals = (uint8_t)quals;
        t->unqual = u;
        t->name = bounded_name(c,
                               quals == (TQ_CONST | TQ_VOLATILE) ? "const volatile "
                               : quals == TQ_CONST               ? "const "
                                                                 : "volatile ",
                               type_name(u));
    }
    return t;
}

/* Parse one prefix of a canonical spelling at *s: "*", "[]", "[N]",
 * "const ", "volatile ". Returns its kind letter ('P', 'S', 'A', 'Q') or 0. */
static char spelling_prefix(const char **s, uint64_t *n, unsigned *quals) {
    const char *p = *s;
    if (*p == '*') {
        *s = p + 1;
        return 'P';
    }
    if (p[0] == '[' && p[1] == ']') {
        *s = p + 2;
        return 'S';
    }
    if (*p == '[') {
        uint64_t v = 0;
        p++;
        if (*p < '0' || *p > '9') return 0;
        while (*p >= '0' && *p <= '9') {
            if (v > (UINT64_MAX - 9u) / 10u) return 0;
            v = v * 10u + (uint64_t)(*p - '0');
            p++;
        }
        if (*p != ']') return 0;
        *n = v;
        *s = p + 1;
        return 'A';
    }
    if (strncmp(p, "const ", 6) == 0 || strncmp(p, "volatile ", 9) == 0) {
        unsigned q = 0;
        for (;;) {
            if (strncmp(p, "const ", 6) == 0) {
                q |= TQ_CONST;
                p += 6;
            } else if (strncmp(p, "volatile ", 9) == 0) {
                q |= TQ_VOLATILE;
                p += 9;
            } else {
                break;
            }
        }
        *quals = q;
        *s = p;
        return 'Q';
    }
    return 0;
}

const Type *type_from_spelling(Compiler *c, const char *spelling) {
    typedef struct Pre {
        char kind;
        uint64_t n;
        unsigned quals;
    } Pre;
    Pre *pres = NULL;
    const char *s = spelling;
    const Type *t;
    size_t i;
    if (!s) return NULL;
    for (;;) {
        Pre pr;
        pr.n = 0;
        pr.quals = 0;
        pr.kind = spelling_prefix(&s, &pr.n, &pr.quals);
        if (!pr.kind) break;
        vec_push(&c->scratch, pres, pr);
    }
    {
        const TypeTable *tt = types_get(c);
        StrId name = compiler_intern(c, s, strlen(s));
        t = type_lookup(tt, name);
        /* pseudo types by their names ("string literal", "@PLAIN ZERO",
         * "untyped integer constant", ...), unprefixed only */
        for (i = 0; !t && vec_len(pres) == 0 && i < TY_SCALAR_COUNT; i++)
            if (tt->scalars[i].name == name) t = &tt->scalars[i];
    }
    for (i = vec_len(pres); t && i-- > 0;) {
        switch (pres[i].kind) {
        case 'P': t = type_ptr(c, t); break;
        case 'S': t = type_slice(c, t); break;
        case 'A': t = type_array(c, t, pres[i].n); break;
        case 'Q': t = type_qualified(c, t, pres[i].quals); break;
        default: t = NULL; break;
        }
    }
    return t;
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
