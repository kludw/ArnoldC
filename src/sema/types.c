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

/* ---- M6: the per-target integer table (types.h "M6 KINDS") ------------------
 * Columns: macOS arm64, Linux arm64, Linux x86-64, macOS x86-64 (CTarget
 * order). Every supported target is LP64; c_char is unsigned on Linux arm64
 * (AAPCS64) and signed elsewhere. Rows in TypeKind order: the fixed-width
 * types, isize / usize, then the c_* kinds. */
#define ROW4(b) {b, b, b, b}
#define SGN4(v) {v, v, v, v}
static const CTypeInfo c_type_table[] = {
    {TY_I8, "i8", "int8_t", ROW4(8), SGN4(true)},
    {TY_I16, "i16", "int16_t", ROW4(16), SGN4(true)},
    {TY_I32, "i32", "int32_t", ROW4(32), SGN4(true)},
    {TY_I64, "i64", "int64_t", ROW4(64), SGN4(true)},
    {TY_ISIZE, "isize", "ptrdiff_t", ROW4(64), SGN4(true)},
    {TY_U8, "u8", "uint8_t", ROW4(8), SGN4(false)},
    {TY_U16, "u16", "uint16_t", ROW4(16), SGN4(false)},
    {TY_U32, "u32", "uint32_t", ROW4(32), SGN4(false)},
    {TY_U64, "u64", "uint64_t", ROW4(64), SGN4(false)},
    {TY_USIZE, "usize", "size_t", ROW4(64), SGN4(false)},
    {TY_C_CHAR, "c_char", "char", ROW4(8), {true, false, true, true}},
    {TY_C_SCHAR, "c_schar", "signed char", ROW4(8), SGN4(true)},
    {TY_C_UCHAR, "c_uchar", "unsigned char", ROW4(8), SGN4(false)},
    {TY_C_SHORT, "c_short", "short", ROW4(16), SGN4(true)},
    {TY_C_USHORT, "c_ushort", "unsigned short", ROW4(16), SGN4(false)},
    {TY_C_INT, "c_int", "int", ROW4(32), SGN4(true)},
    {TY_C_UINT, "c_uint", "unsigned int", ROW4(32), SGN4(false)},
    {TY_C_LONG, "c_long", "long", ROW4(64), SGN4(true)},
    {TY_C_ULONG, "c_ulong", "unsigned long", ROW4(64), SGN4(false)},
    {TY_C_LONGLONG, "c_longlong", "long long", ROW4(64), SGN4(true)},
    {TY_C_ULONGLONG, "c_ulonglong", "unsigned long long", ROW4(64), SGN4(false)},
    {TY_C_SIZE, "c_size", "size_t", ROW4(64), SGN4(false)},
    {TY_C_SSIZE, "c_ssize", "long", ROW4(64), SGN4(true)},
    {TY_C_PTRDIFF, "c_ptrdiff", "ptrdiff_t", ROW4(64), SGN4(true)},
};
#undef ROW4
#undef SGN4

const CTypeInfo *type_c_info(TypeKind kind) {
    size_t i;
    for (i = 0; i < sizeof c_type_table / sizeof c_type_table[0]; i++)
        if (c_type_table[i].kind == kind) return &c_type_table[i];
    return NULL;
}

CTarget type_host_target(void) {
#if defined(__APPLE__) && (defined(__x86_64__) || defined(_M_X64))
    return CTARGET_MACOS_X86_64;
#elif defined(__APPLE__)
    return CTARGET_MACOS_ARM64;
#elif defined(__x86_64__)
    return CTARGET_LINUX_X86_64;
#else
    return CTARGET_LINUX_ARM64;
#endif
}

/* Range of (bits, signed) within range of (bits2, signed2)? */
static bool int_range_within(unsigned bits, bool sgn, unsigned bits2, bool sgn2) {
    if (sgn == sgn2) return bits <= bits2;
    if (!sgn && sgn2) return bits < bits2; /* unsigned into strictly wider signed */
    return false;                          /* signed into unsigned: negatives */
}

bool type_c_lossless(TypeKind from, TypeKind to) {
    const CTypeInfo *a = type_c_info(from), *b = type_c_info(to);
    unsigned t;
    if (!a || !b) return false;
    for (t = 0; t < CTARGET_COUNT_; t++)
        if (!int_range_within(a->bits[t], a->is_signed[t], b->bits[t], b->is_signed[t])) return false;
    return true;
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
    /* M6: the C interop scalars (types.h "M6 KINDS"; sizes from the host row) */
    {
        CTarget host = type_host_target();
        unsigned k;
        for (k = TY_C_CHAR; k <= TY_C_PTRDIFF; k++) {
            const CTypeInfo *ci = type_c_info((TypeKind)k);
            add_scalar(tt, s, (TypeKind)k, ci->name, ci->bits[host] / 8u);
        }
        add_scalar(tt, s, TY_C_VA_LIST, "c_va_list", 0);
    }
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
    /* M6: c_* names (type position only: this is the type namespace, so
     * legacy variables named c_int keep working); c_float / c_double are
     * transparent aliases of f32 / f64, like int of i32. The parser reports
     * E0199 for these names until the M6 parser lands, so registering them
     * changes nothing for M5 input. */
    {
        unsigned k;
        for (k = TY_C_CHAR; k <= TY_C_PTRDIFF; k++) add_name(tt, s, type_c_info((TypeKind)k)->name, (TypeKind)k);
        add_name(tt, s, "c_va_list", TY_C_VA_LIST);
        add_name(tt, s, "c_float", TY_F32);
        add_name(tt, s, "c_double", TY_F64);
    }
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
    default: break;
    }
    if (type_is_c_int(t)) return type_c_info(t->kind)->bits[type_host_target()]; /* M6 */
    return 0;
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
    /* M6: c_char accepts constants valid for either signedness (conv.h "M6") */
    if (t && t->kind == TY_C_CHAR) return !v.neg && v.mag <= 127;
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

/* ---- M5: records, enums, function types (types.h "M5") ---------------------------- */

Type *type_record_new(Compiler *c, TypeKind kind, StrId name, bool opaque, const Type *parent, Span span) {
    TypeTable *tt = table(c);
    Type *t = ARENA_NEW(&c->arena, Type);
    RecordInfo *r = ARENA_NEW(&c->arena, RecordInfo);
    memset(t, 0, sizeof *t);
    memset(r, 0, sizeof *r);
    t->kind = kind == TY_UNION ? TY_UNION : TY_STRUCT;
    t->id = tt->next_id++;
    t->unqual = t;
    t->align = 1;
    t->rec = r;
    r->name = name;
    r->is_union = t->kind == TY_UNION;
    r->opaque = opaque;
    r->parent = parent;
    r->span = span;
    r->state = REC_DECLARED;
    map_init(&r->by_name, &c->arena);
    if (name) {
        t->name = name;
    } else {
        StrId n = bounded_name(c, r->is_union ? "union <anonymous in " : "struct <anonymous in ",
                               arena_printf(&c->scratch, "%s>", parent ? type_name(parent) : "?"));
        t->name = n;
    }
    return t;
}

void type_record_set_fields(Type *rec, Field *fields, uint32_t n, bool packed, uint32_t align_attr) {
    RecordInfo *r;
    uint32_t i;
    if (!rec || !rec->rec) return;
    r = rec->rec;
    r->fields = fields;
    r->nfields = n;
    r->packed = packed;
    r->align_attr = align_attr;
    for (i = 0; i < n; i++) {
        fields[i].index = i;
        fields[i].record = rec;
    }
    r->state = REC_FIELDS;
}

static uint64_t round_up(uint64_t v, uint64_t a) { return a <= 1 ? v : (v + (a - 1)) / a * a; }

LayoutResult type_record_layout(Compiler *c, Type *rec, const Field **dup_first, const Field **dup_second) {
    RecordInfo *r;
    uint64_t off = 0, size = 0, end;
    uint32_t align = 1, i, j;
    FieldHit *flat = NULL;
    if (dup_first) *dup_first = NULL;
    if (dup_second) *dup_second = NULL;
    if (!rec || !rec->rec) return LAYOUT_INCOMPLETE;
    r = rec->rec;
    if (r->state == REC_COMPLETE) return LAYOUT_OK;
    if (r->nfields == 0) {
        r->state = REC_ERROR;
        return LAYOUT_EMPTY;
    }
    for (i = 0; i < r->nfields; i++) {
        Field *f = &r->fields[i];
        uint32_t fa;
        const Type *ft = type_unqual(f->type);
        if (!ft) {
            r->state = REC_ERROR;
            return LAYOUT_INCOMPLETE;
        }
        if (!f->name && type_is_record(ft) && ft->rec->state != REC_COMPLETE) {
            /* an anonymous member: bounded nesting (MAX_ANON_DEPTH) */
            LayoutResult sub = type_record_layout(c, (Type *)ft, dup_first, dup_second);
            if (sub != LAYOUT_OK) {
                r->state = REC_ERROR;
                return sub;
            }
        }
        if (ft->size == 0 || (type_is_record(ft) && ft->rec->state != REC_COMPLETE)) {
            r->state = REC_ERROR;
            return LAYOUT_INCOMPLETE;
        }
        fa = r->packed ? (f->align_attr ? f->align_attr : 1u) : (ft->align > f->align_attr ? ft->align : f->align_attr);
        if (fa == 0) fa = 1;
        f->align = fa;
        if (fa > align) align = fa;
        if (r->is_union) {
            f->offset = 0;
            end = ft->size;
        } else {
            off = round_up(off, fa);
            f->offset = off;
            if (ft->size > TYPE_MAX_OBJECT_SIZE || off > TYPE_MAX_OBJECT_SIZE - ft->size) {
                r->state = REC_ERROR;
                return LAYOUT_TOO_LARGE;
            }
            off += ft->size;
            end = off;
        }
        if (end > size) size = end;
    }
    if (r->align_attr > align) align = r->align_attr;
    size = round_up(size, align);
    if (size > TYPE_MAX_OBJECT_SIZE) {
        r->state = REC_ERROR;
        return LAYOUT_TOO_LARGE;
    }
    /* the flattened names, declaration order, anonymous members in place */
    for (i = 0; i < r->nfields; i++) {
        const Field *f = &r->fields[i];
        if (f->name) {
            FieldHit h;
            h.field = f;
            h.offset = f->offset;
            h.depth = 0;
            vec_push(&c->arena, flat, h);
        } else {
            const RecordInfo *sub = type_unqual(f->type)->rec;
            for (j = 0; j < sub->nflat; j++) {
                FieldHit h = sub->flat[j];
                h.offset += f->offset;
                h.depth++;
                vec_push(&c->arena, flat, h);
            }
        }
    }
    r->nflat = (uint32_t)vec_len(flat);
    r->flat = flat;
    for (i = 0; i < r->nflat; i++) {
        FieldHit *prev = (FieldHit *)map_get(&r->by_name, flat[i].field->name);
        if (prev) {
            if (dup_first) *dup_first = prev->field;
            if (dup_second) *dup_second = flat[i].field;
            r->state = REC_ERROR;
            return LAYOUT_DUP_FIELD;
        }
        map_put(&r->by_name, flat[i].field->name, &flat[i]);
    }
    rec->size = size;
    rec->align = align;
    r->state = REC_COMPLETE;
    {
        /* qualified versions made before the layout (`*const Node` inside
         * Node's own fields) copied size 0: give them the real layout */
        unsigned q;
        for (q = 1; q <= (unsigned)(TQ_CONST | TQ_VOLATILE); q++) {
            char key[32];
            Type *qt;
            snprintf(key, sizeof key, "Q%u:%u", q, (unsigned)rec->id);
            qt = (Type *)map_get(&table(c)->structural, compiler_intern(c, key, strlen(key)));
            if (qt) {
                qt->size = size;
                qt->align = align;
            }
        }
    }
    return LAYOUT_OK;
}

const FieldHit *type_record_lookup(const Type *rec, StrId name) {
    const Type *u = type_unqual(rec);
    if (!type_is_record(u) || !u->rec || u->rec->state != REC_COMPLETE || !name) return NULL;
    return (const FieldHit *)map_get(&u->rec->by_name, name);
}

Type *type_enum_new(Compiler *c, StrId name, const Type *base, Span span) {
    TypeTable *tt = table(c);
    Type *t = ARENA_NEW(&c->arena, Type);
    EnumInfo *e = ARENA_NEW(&c->arena, EnumInfo);
    memset(t, 0, sizeof *t);
    memset(e, 0, sizeof *e);
    if (!base) base = &tt->scalars[TY_I32];
    t->kind = TY_ENUM;
    t->id = tt->next_id++;
    t->unqual = t;
    t->name = name ? name : intern_cstr(&c->strs, "<enum>");
    t->elem = type_unqual(base);
    t->size = base->size;
    t->align = base->align;
    t->enm = e;
    e->name = name;
    e->span = span;
    map_init(&e->by_name, &c->arena);
    return t;
}

void type_enum_set_base(Type *t, const Type *base) {
    if (!type_is_enum(t) || !base) return;
    t->elem = type_unqual(base);
    t->size = base->size;
    t->align = base->align;
}

void type_enum_set_members(Type *t, EnumMemberInfo *members, uint32_t n) {
    EnumInfo *e;
    uint32_t i;
    if (!type_is_enum(t) || !t->enm) return;
    e = t->enm;
    e->members = members;
    e->nmembers = n;
    for (i = 0; i < n; i++)
        if (members[i].name && !map_has(&e->by_name, members[i].name))
            map_put(&e->by_name, members[i].name, (void *)(uintptr_t)(i + 1u));
    e->complete = true;
}

const EnumMemberInfo *type_enum_lookup(const Type *t, StrId name, uint32_t *index) {
    const Type *u = type_unqual(t);
    void *v;
    uint32_t i;
    if (!type_is_enum(u) || !u->enm || !name || !map_get_ex(&u->enm->by_name, name, &v)) return NULL;
    i = (uint32_t)((uintptr_t)v - 1u);
    if (index) *index = i;
    return &u->enm->members[i];
}

const Type *type_fn(Compiler *c, const Type *const *params, uint32_t nparams, const Type *result) {
    return type_fn_v(c, params, nparams, result, false);
}

const Type *type_fn_v(Compiler *c, const Type *const *params, uint32_t nparams, const Type *result, bool variadic) {
    StrBuf key, name;
    uint32_t i;
    bool created;
    Type *t;
    if (!result || (nparams && !params) || (variadic && nparams == 0)) return NULL;
    for (i = 0; i < nparams; i++)
        if (!params[i]) return NULL;
    strbuf_init(&key, &c->scratch);
    strbuf_printf(&key, "F%u", (unsigned)nparams);
    for (i = 0; i < nparams; i++) strbuf_printf(&key, ":%u", (unsigned)type_unqual(params[i])->id);
    if (variadic) strbuf_puts(&key, ":..."); /* M6 */
    strbuf_printf(&key, ">%u", (unsigned)result->id);
    t = intern_type(c, strbuf_cstr(&key), &created);
    if (created) {
        const Type **ps = nparams ? ARENA_NEW_ARRAY(&c->arena, const Type *, nparams) : NULL;
        for (i = 0; i < nparams; i++) ps[i] = type_unqual(params[i]);
        t->kind = TY_FN;
        t->params = ps;
        t->nparams = nparams;
        t->variadic = variadic;
        t->elem = result;
        t->size = TYPE_PTR_BITS / 8u;
        t->align = TYPE_PTR_BITS / 8u;
        strbuf_init(&name, &c->scratch);
        for (i = 0; i < nparams; i++) {
            if (i) strbuf_puts(&name, ", ");
            strbuf_puts(&name, type_name(ps[i]));
        }
        if (variadic) strbuf_puts(&name, ", ...");
        strbuf_puts(&name, ") ");
        strbuf_puts(&name, type_name(result));
        t->name = bounded_name(c, "fn(", strbuf_cstr(&name));
    }
    return t;
}

const char *type_name_aka(Compiler *c, StrId alias, const Type *t) {
    if (!alias || (t && t->name == alias)) return type_name(t);
    return arena_printf(&c->arena, "%s (aka %s)", alias, type_name(t));
}

/* "fn(A, B) R" at *s (s points at "fn("); params recurse (a test hook: the
 * spellings are short fixed rows). */
static const Type *fn_from_spelling(Compiler *c, const char **s, const Map *user);

/* One whole type at *s, stopping at ',' / ')' / end (prefixes, then a base:
 * a name, "fn(...) R", or a pseudo type name when nothing else). */
static const Type *spelling_at(Compiler *c, const char **sp, const Map *user, bool whole) {
    typedef struct Pre {
        char kind;
        uint64_t n;
        unsigned quals;
    } Pre;
    Pre *pres = NULL;
    const char *s = *sp;
    const Type *t = NULL;
    size_t i;
    for (;;) {
        Pre pr;
        pr.n = 0;
        pr.quals = 0;
        pr.kind = spelling_prefix(&s, &pr.n, &pr.quals);
        if (!pr.kind) break;
        vec_push(&c->scratch, pres, pr);
    }
    if (strncmp(s, "fn(", 3) == 0) {
        t = fn_from_spelling(c, &s, user);
    } else {
        const TypeTable *tt = types_get(c);
        const char *e = s;
        StrId name;
        if (whole) e = s + strlen(s);
        else
            while (*e && *e != ',' && *e != ')') e++;
        name = compiler_intern(c, s, (size_t)(e - s));
        t = type_lookup(tt, name);
        if (!t && user) t = (const Type *)map_get(user, name);
        /* pseudo types by their names ("string literal", "@PLAIN ZERO",
         * "untyped integer constant", ...), unprefixed only */
        for (i = 0; !t && vec_len(pres) == 0 && i < TY_SCALAR_COUNT; i++)
            if (tt->scalars[i].name == name) t = &tt->scalars[i];
        s = e;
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
    *sp = s;
    return t;
}

static const Type *fn_from_spelling(Compiler *c, const char **sp, const Map *user) {
    const char *s = *sp + 3; /* after "fn(" */
    const Type **ps = NULL;
    const Type *r;
    bool variadic = false;
    if (*s != ')') {
        for (;;) {
            const Type *p;
            if (strncmp(s, "...", 3) == 0) { /* M6: ", ..." last */
                variadic = true;
                s += 3;
                break;
            }
            p = spelling_at(c, &s, user, false);
            if (!p) return NULL;
            vec_push(&c->scratch, ps, p);
            if (strncmp(s, ", ", 2) == 0) {
                s += 2;
                continue;
            }
            break;
        }
    }
    if (strncmp(s, ") ", 2) != 0) return NULL;
    s += 2;
    r = spelling_at(c, &s, user, false);
    *sp = s;
    return r ? type_fn_v(c, ps, (uint32_t)vec_len(ps), r, variadic) : NULL;
}

const Type *type_from_spelling_in(Compiler *c, const char *spelling, const Map *user) {
    const char *s = spelling;
    const Type *t;
    if (!s) return NULL;
    if (strstr(s, "fn(") == NULL) return user ? spelling_at(c, &s, user, true) : type_from_spelling(c, s);
    t = spelling_at(c, &s, user, false);
    return t && *s == '\0' ? t : NULL;
}
