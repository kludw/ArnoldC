/* conv.c - the conversion matrix (one table) and operator typing (conv.h). */
#include "sema/conv.h"

#include <ctype.h>
#include <string.h>

#include "compiler.h"

#include "front/operators.h"

/* Row / column index of a concrete scalar type in conv_table, -1 otherwise. */
static int conv_index(const Type *t) {
    if (!t) return -1;
    switch (t->kind) {
    case TY_BOOL: return 0;
    case TY_I8: return 1;
    case TY_I16: return 2;
    case TY_I32: return 3;
    case TY_I64: return 4;
    case TY_ISIZE: return 5;
    case TY_U8: return 6;
    case TY_U16: return 7;
    case TY_U32: return 8;
    case TY_U64: return 9;
    case TY_USIZE: return 10;
    case TY_F32: return 11;
    case TY_F64: return 12;
    default: return -1;
    }
}

#define CONV_N CONV_TABLE_SIZE

/* THE conversion matrix (§4.2): row = from, column = to. Cell legend in
 * conv.h. Every cell is covered by tests (test_conv.c, tests/lang/m2/conv,
 * M3: tests/lang/m3/conv for the float rows and columns). Keep the layout:
 * tools/gen_conv_tests.py may parse these lines (format in conv.h). */
static const char conv_table[CONV_N][CONV_N + 1] = {
    /*            to: bool i8 i16 i32 i64 isize u8 u16 u32 u64 usize f32 f64 */
    /* bool  */ "=BBBBBBBBBB--",
    /* i8    */ "T=WWWWcccccII",
    /* i16   */ "Tc=WWWcccccII",
    /* i32   */ "Tcc=WWcccccII",
    /* i64   */ "Tccc=ccccccII",
    /* isize */ "TcccW=cccccII",
    /* u8    */ "TcWWWW=WWWWII",
    /* u16   */ "TccWWWc=WWWII",
    /* u32   */ "TcccWccc=WWII",
    /* u64   */ "Tcccccccc=cII",
    /* usize */ "TccccccccW=II",
    /* f32   */ "-SSSSSSSSSS=W",
    /* f64   */ "-SSSSSSSSSSR=",
};

/* M6 (conv.h "M6 C INTEROP CONVERSIONS"): a pair of concrete scalars at
 * least one of which is a c_* integer kind. Mechanical from the per-target
 * table (type_c_lossless), except c_char, which converts implicitly to and
 * from nothing (constants are the caller's: intconst_fits [0, 127]). */
static ConvCell conv_c_cell(const Type *from, const Type *to) {
    bool fi = type_is_integer(from), ti = type_is_integer(to);
    if (from == to) return CONV_IDENTITY;
    if (type_is_bool(from) && ti) return to->kind == TY_C_CHAR ? CONV_NUMERIC : CONV_BOOL_TO_INT;
    if (fi && type_is_bool(to)) return CONV_TO_BOOL;
    if (fi && type_is_float(to)) return CONV_INT_TO_FLOAT;
    if (type_is_float(from) && ti) return CONV_FLOAT_TO_INT;
    if (!fi || !ti) return CONV_NONE;
    if (from->kind == TY_C_CHAR || to->kind == TY_C_CHAR) return CONV_NUMERIC;
    return type_c_lossless(from->kind, to->kind) ? CONV_WIDEN : CONV_NUMERIC;
}

ConvCell conv_cell(const Type *from, const Type *to) {
    int i = conv_index(from), j = conv_index(to);
    if (type_is_c_int(from) || type_is_c_int(to)) { /* M6 */
        if ((i >= 0 || type_is_c_int(from)) && (j >= 0 || type_is_c_int(to))) return conv_c_cell(from, to);
        return CONV_NONE;
    }
    if (i < 0 || j < 0) return CONV_NONE;
    return (ConvCell)conv_table[i][j];
}

ConvCell conv_cell_any(const Type *from, const Type *to) {
    ConvCell c = conv_ref_cell(from, to);
    if (c != CONV_NONE) return c;
    return conv_cell(type_unqual(from), type_unqual(to));
}

/* ---- M6: the C interop table (conv.h "M6 C INTEROP CONVERSIONS") ------------
 * Every rule as an example pair, in type_name spelling, in the SAME line
 * format as conv_ref_rows below (one `{"<from>", "<to>", '<cell>'},` per
 * line between the `conv_c_rows[] = {` line and `};`), so
 * tools/gen_conv_tests.py can parse it (its M6 files; conv_ref_rows'
 * parser stops at its own `};`). The cell of each row is
 * conv_cell_any(from, to); test_conv.c checks every row and, independently,
 * every pair of the per-target table. */
static const ConvRefRow conv_c_rows[] = {
    /* the natural C <-> fixed-width pairs: lossless both ways everywhere */
    {"c_int",                    "c_int",                '='},
    {"c_int",                    "i32",                  'W'},
    {"i32",                      "c_int",                'W'},
    {"c_uint",                   "u32",                  'W'},
    {"u32",                      "c_uint",               'W'},
    {"c_short",                  "i16",                  'W'},
    {"i16",                      "c_short",              'W'},
    {"c_ushort",                 "u16",                  'W'},
    {"u16",                      "c_ushort",             'W'},
    {"c_schar",                  "i8",                   'W'},
    {"i8",                       "c_schar",              'W'},
    {"c_uchar",                  "u8",                   'W'},
    {"u8",                       "c_uchar",              'W'},
    {"c_long",                   "i64",                  'W'},
    {"i64",                      "c_long",               'W'},
    {"c_ulong",                  "u64",                  'W'},
    {"u64",                      "c_ulong",              'W'},
    {"c_longlong",               "i64",                  'W'},
    {"i64",                      "c_longlong",           'W'},
    {"c_ulonglong",              "u64",                  'W'},
    {"c_size",                   "usize",                'W'},
    {"usize",                    "c_size",               'W'},
    {"c_size",                   "u64",                  'W'},
    {"c_ptrdiff",                "isize",                'W'},
    {"isize",                    "c_ptrdiff",            'W'},
    {"c_ssize",                  "isize",                'W'},
    {"c_ssize",                  "i64",                  'W'},
    /* widening and narrowing */
    {"u32",                      "c_size",               'W'},
    {"c_size",                   "u32",                  'c'},
    {"c_int",                    "i64",                  'W'},
    {"i64",                      "c_int",                'c'},
    {"c_int",                    "c_long",               'W'},
    {"c_long",                   "c_int",                'c'},
    {"c_long",                   "c_longlong",           'W'},
    {"c_uint",                   "i64",                  'W'},
    {"c_uint",                   "i32",                  'c'},
    {"c_int",                    "u32",                  'c'},
    {"c_int",                    "c_uint",               'c'},
    {"c_long",                   "c_ulong",              'c'},
    {"u8",                       "c_int",                'W'},
    {"c_uchar",                  "c_int",                'W'},
    {"c_ushort",                 "c_int",                'W'},
    {"c_size",                   "i64",                  'c'},
    {"c_size",                   "c_ssize",              'c'},
    /* c_char: never implicit (its signedness is target-defined) */
    {"c_char",                   "c_char",               '='},
    {"c_char",                   "i8",                   'c'},
    {"c_char",                   "i16",                  'c'},
    {"c_char",                   "c_int",                'c'},
    {"c_char",                   "u8",                   'c'},
    {"c_char",                   "c_schar",              'c'},
    {"c_char",                   "c_uchar",              'c'},
    {"i8",                       "c_char",               'c'},
    {"u8",                       "c_char",               'c'},
    {"c_schar",                  "c_char",               'c'},
    {"c_int",                    "c_char",               'c'},
    /* bool and floats */
    {"bool",                     "c_int",                'B'},
    {"bool",                     "c_size",               'B'},
    {"bool",                     "c_char",               'c'},
    {"c_int",                    "bool",                 'T'},
    {"c_char",                   "bool",                 'T'},
    {"c_int",                    "f64",                  'I'},
    {"c_long",                   "f32",                  'I'},
    {"f64",                      "c_int",                'S'},
    {"f32",                      "c_size",               'S'},
    /* string literals and pointers (pointees never convert implicitly) */
    {"string literal",           "*const c_char",        'P'},
    {"string literal",           "*c_char",              '-'},
    {"string literal",           "*const c_schar",       '-'},
    {"string literal",           "*const c_uchar",       '-'},
    {"*c_char",                  "*const c_char",        'Q'},
    {"*const c_char",            "*c_char",              'X'},
    {"*c_char",                  "*u8",                  'X'},
    {"*u8",                      "*c_char",              'X'},
    {"*const c_char",            "*const u8",            'X'},
    {"*c_char",                  "*i8",                  'X'},
    {"*const c_char",            "*const void",          'V'},
    {"*void",                    "*const c_char",        'O'},
    {"*c_long",                  "*i64",                 'X'},
    {"*i64",                     "*c_long",              'X'},
    {"*c_int",                   "*i32",                 'X'},
    {"*c_size",                  "*usize",               'X'},
    {"*const c_char",            "usize",                'Y'},
    {"c_size",                   "*void",                '-'},
    {"c_int",                    "*c_int",               '-'},
};

const ConvRefRow *conv_c_rules(size_t *n) {
    if (n) *n = sizeof conv_c_rows / sizeof conv_c_rows[0];
    return conv_c_rows;
}

/* ---- M4: reference conversions ------------------------------------------------------ */

/* THE M4 reference table (conv.h "M4 REFERENCE CONVERSIONS"): every rule
 * as an example pair, in type_name spelling. test_conv.c checks
 * conv_ref_cell against every row; tools/gen_conv_tests.py may parse these
 * lines. Keep the layout: one row per line, exactly
 *     {"<from>", "<to>", '<cell>'},
 * (any amount of blank space between the fields), between the
 * `conv_ref_rows[] = {` line and the closing `};`. T is i32 or u8 and U
 * another type where the relation matters. */
static const ConvRefRow conv_ref_rows[] = {
    /* pointers: qualifiers and void */
    {"*i32",                     "*i32",                 '='},
    {"*i32",                     "*const i32",           'Q'},
    {"*i32",                     "*volatile i32",        'Q'},
    {"*i32",                     "*const volatile i32",  'Q'},
    {"*const i32",               "*const volatile i32",  'Q'},
    {"*const i32",               "*i32",                 'X'},
    {"*volatile i32",            "*i32",                 'X'},
    {"*volatile i32",            "*const i32",           'X'},
    {"**i32",                    "*const *i32",          'Q'},
    {"**i32",                    "**const i32",          'X'},
    {"*i32",                     "*void",                'V'},
    {"*const i32",               "*const void",          'V'},
    {"*const i32",               "*void",                'X'},
    {"**i32",                    "*void",                'V'},
    {"*void",                    "*i32",                 'O'},
    {"*void",                    "*const i32",           'O'},
    {"*const void",              "*const i32",           'O'},
    {"*const void",              "*i32",                 'X'},
    {"*void",                    "*const void",          'Q'},
    {"*void",                    "*void",                '='},
    /* pointers: reinterpretation */
    {"*i32",                     "*u8",                  'X'},
    {"*i32",                     "*i64",                 'X'},
    {"*[3]i32",                  "*i32",                 'X'},
    {"*i32",                     "**i32",                'X'},
    /* pointers and integers */
    {"*i32",                     "usize",                'Y'},
    {"*i32",                     "isize",                'Y'},
    {"*void",                    "usize",                'Y'},
    {"*i32",                     "u64",                  '-'},
    {"*i32",                     "i64",                  '-'},
    {"*i32",                     "u32",                  '-'},
    {"*i32",                     "bool",                 '-'},
    {"*i32",                     "f64",                  '-'},
    {"usize",                    "*i32",                 'U'},
    {"isize",                    "*void",                'U'},
    {"untyped integer constant", "*u8",                  'U'},
    {"u64",                      "*i32",                 '-'},
    {"i64",                      "*i32",                 '-'},
    {"i32",                      "*i32",                 '-'},
    {"bool",                     "*i32",                 '-'},
    /* arrays */
    {"[3]i32",                   "[3]i32",               '='},
    {"[3]i32",                   "[]i32",                'A'},
    {"[2][3]i32",                "[][3]i32",             'A'},
    {"[3]i32",                   "[]u8",                 '-'},
    {"[3]i32",                   "[4]i32",               '-'},
    {"[3]i32",                   "*i32",                 '-'},
    {"[3]i32",                   "*[3]i32",              '-'},
    {"[3]u8",                    "str",                  '-'},
    {"[3]i32",                   "i32",                  '-'},
    /* slices */
    {"[]i32",                    "[]i32",                '='},
    {"[]i32",                    "[]u8",                 '-'},
    {"[]i32",                    "[3]i32",               '-'},
    {"[]i32",                    "*i32",                 '-'},
    {"*i32",                     "[]i32",                '-'},
    {"[]u8",                     "str",                  'E'},
    {"[]i8",                     "str",                  '-'},
    {"[]i32",                    "usize",                '-'},
    /* str */
    {"str",                      "str",                  '='},
    {"str",                      "[]u8",                 '-'},
    {"str",                      "*const u8",            '-'},
    {"str",                      "*u8",                  '-'},
    {"str",                      "[4]u8",                '-'},
    /* string literals */
    {"string literal",           "str",                  'L'},
    {"string literal",           "*const u8",            'P'},
    {"string literal",           "*u8",                  '-'},
    {"string literal",           "*const i8",            '-'},
    {"string literal",           "*const void",          '-'},
    {"string literal",           "[4]u8",                'N'},
    {"string literal",           "[4]i8",                '-'},
    {"string literal",           "[]u8",                 '-'},
    {"string literal",           "i32",                  '-'},
    /* @PLAIN ZERO */
    {"@PLAIN ZERO",              "*i32",                 'Z'},
    {"@PLAIN ZERO",              "*const void",          'Z'},
    {"@PLAIN ZERO",              "[]i32",                'Z'},
    {"@PLAIN ZERO",              "str",                  'Z'},
    {"@PLAIN ZERO",              "[3]i32",               'Z'},
    {"@PLAIN ZERO",              "i32",                  'Z'},
    {"@PLAIN ZERO",              "bool",                 'Z'},
    {"@PLAIN ZERO",              "f64",                  'Z'},
    {"@PLAIN ZERO",              "void",                 '-'},
    /* top-level qualifiers are ignored BY THE CELL. The last row is still
     * never allowed: 'A' needs an array place that may be written (legend),
     * and sema rejects a const or volatile array in every context with
     * E0325, so its generated test is a failing one only. */
    {"const *i32",               "*i32",                 '='},
    {"*i32",                     "const *const i32",     'Q'},
    {"const [3]i32",             "[]i32",                'A'},
    /* ---- M5: user types (conv.h "M5 USER-TYPE CONVERSIONS"; the names are
     * the fixtures, conv_ref_fixtures / conv_ref_fixture_source) ---- */
    /* enums */
    {"Mood",                     "Mood",                 '='},
    {"Mood",                     "u8",                   'K'},
    {"Mood",                     "i32",                  'K'},
    {"Mood",                     "u64",                  'K'},
    {"Hue",                      "i8",                   'K'},
    {"Mood",                     "bool",                 '-'},
    {"Mood",                     "f64",                  '-'},
    {"Mood",                     "Hue",                  '-'},
    {"Mood",                     "*u8",                  '-'},
    {"u8",                       "Mood",                 'M'},
    {"i64",                      "Mood",                 'M'},
    {"untyped integer constant", "Mood",                 'M'},
    {"bool",                     "Mood",                 '-'},
    {"f64",                      "Mood",                 '-'},
    {"Hue",                      "Mood",                 '-'},
    {"@PLAIN ZERO",              "Mood",                 'Z'},
    {"*Mood",                    "*u8",                  'X'},
    /* function types */
    {"fn(i32) void",             "fn(i32) void",         '='},
    {"fn(i32) void",             "fn(i64) void",         '-'},
    {"fn(i32) void",             "fn(i32) i32",          '-'},
    {"fn() void",                "fn(i32) void",         '-'},
    {"fn(i32) void",             "*void",                'F'},
    {"fn(i32) void",             "*const void",          'F'},
    {"fn(i32) void",             "*i32",                 '-'},
    {"fn(i32) void",             "usize",                '-'},
    {"fn(i32) void",             "bool",                 '-'},
    {"*void",                    "fn(i32) void",         'G'},
    {"*const void",              "fn(i32) void",         'G'},
    {"*i32",                     "fn(i32) void",         '-'},
    {"usize",                    "fn(i32) void",         '-'},
    {"untyped integer constant", "fn(i32) void",         '-'},
    {"@PLAIN ZERO",              "fn(i32) void",         'Z'},
    {"fn(Point, *Bits) Point",   "fn(Point, *Bits) Point", '='},
    /* records */
    {"Point",                    "Point",                '='},
    {"Point",                    "Pair",                 '-'},
    {"Point",                    "Bits",                 '-'},
    {"Bits",                     "Bits",                 '='},
    {"Bits",                     "u32",                  '-'},
    {"Point",                    "*Point",               '-'},
    {"Point",                    "i64",                  '-'},
    {"@PLAIN ZERO",              "Point",                'Z'},
    {"@PLAIN ZERO",              "Bits",                 'Z'},
    {"@PLAIN ZERO",              "Handle",               '-'},
    {"const Point",              "Point",                '='},
    {"*Point",                   "*void",                'V'},
    {"*Point",                   "*const Point",         'Q'},
    {"*Handle",                  "*void",                'V'},
    {"*void",                    "*Handle",              'O'},
    {"*Point",                   "*Pair",                'X'},
};

const ConvRefRow *conv_ref_rules(size_t *n) {
    if (n) *n = sizeof conv_ref_rows / sizeof conv_ref_rows[0];
    return conv_ref_rows;
}

static bool is_ref_kind(const Type *t) {
    if (!t) return false;
    switch (t->kind) {
    case TY_PTR: case TY_ARRAY: case TY_SLICE: case TY_STR: case TY_UNTYPED_STR: case TY_UNTYPED_ZERO: return true;
    case TY_ENUM: case TY_FN: case TY_STRUCT: case TY_UNION: return true; /* M5 */
    default: return false;
    }
}

/* ---- M5 fixtures (conv.h "M5 FIXTURES") ---- */

static const char *const fixture_names[] = {"Mood", "Hue", "Point", "Pair", "Bits", "Handle"};

bool conv_ref_row_is_m5(const ConvRefRow *row) {
    size_t i, k;
    for (k = 0; k < 2; k++) {
        const char *s = k ? row->to : row->from;
        if (strstr(s, "fn(")) return true;
        for (i = 0; i < sizeof fixture_names / sizeof fixture_names[0]; i++) {
            const char *hit = strstr(s, fixture_names[i]);
            size_t n = strlen(fixture_names[i]);
            /* a whole word: not inside a longer identifier */
            while (hit) {
                bool before = hit == s || !(isalnum((unsigned char)hit[-1]) || hit[-1] == '_');
                bool after = !(isalnum((unsigned char)hit[n]) || hit[n] == '_');
                if (before && after) return true;
                hit = strstr(hit + 1, fixture_names[i]);
            }
        }
    }
    return false;
}

const char *conv_ref_fixture_source(void) {
    return "CRUSH YOUR ENEMIES Mood: u8\n"
           "    CALM\n"
           "    ANGRY YOU SET US UP 10\n"
           "HEAR THE LAMENTATION OF THEIR WOMEN\n"
           "CRUSH YOUR ENEMIES Hue\n"
           "    RED\n"
           "    GREEN\n"
           "HEAR THE LAMENTATION OF THEIR WOMEN\n"
           "I'M A CYBERNETIC ORGANISM Point\n"
           "    HEY CHRISTMAS TREE x: i32\n"
           "    HEY CHRISTMAS TREE y: i32\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM Pair\n"
           "    HEY CHRISTMAS TREE x: i32\n"
           "    HEY CHRISTMAS TREE y: i32\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "WE'RE TWINS Bits\n"
           "    HEY CHRISTMAS TREE f: f32\n"
           "    HEY CHRISTMAS TREE u: u32\n"
           "WE'RE BASICALLY THE SAME\n"
           "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM Handle\n";
}

static Type *fixture_record(Compiler *c, TypeKind kind, const char *name, const char *f1, TypeKind t1, const char *f2,
                            TypeKind t2) {
    const TypeTable *tt = types_get(c);
    Type *r = type_record_new(c, kind, intern_cstr(&c->strs, name), false, NULL, span_none());
    Field *fs = ARENA_NEW_ARRAY(&c->arena, Field, 2);
    memset(fs, 0, 2 * sizeof *fs);
    fs[0].name = intern_cstr(&c->strs, f1);
    fs[0].type = type_scalar(tt, t1);
    fs[0].span = span_none();
    fs[1].name = intern_cstr(&c->strs, f2);
    fs[1].type = type_scalar(tt, t2);
    fs[1].span = span_none();
    type_record_set_fields(r, fs, 2, false, 0);
    (void)type_record_layout(c, r, NULL, NULL);
    return r;
}

static Type *fixture_enum(Compiler *c, const char *name, TypeKind base, const char *m1, uint64_t v1, const char *m2,
                          uint64_t v2) {
    const TypeTable *tt = types_get(c);
    Type *e = type_enum_new(c, intern_cstr(&c->strs, name), type_scalar(tt, base), span_none());
    EnumMemberInfo *ms = ARENA_NEW_ARRAY(&c->arena, EnumMemberInfo, 2);
    memset(ms, 0, 2 * sizeof *ms);
    ms[0].name = intern_cstr(&c->strs, m1);
    ms[0].bits = v1;
    ms[0].span = span_none();
    ms[1].name = intern_cstr(&c->strs, m2);
    ms[1].bits = v2;
    ms[1].span = span_none();
    type_enum_set_members(e, ms, 2);
    return e;
}

void conv_ref_fixtures(Compiler *c, Map *out) {
    Type *t;
    t = fixture_enum(c, "Mood", TY_U8, "CALM", 0, "ANGRY", 10);
    map_put(out, t->name, t);
    t = fixture_enum(c, "Hue", TY_I32, "RED", 0, "GREEN", 1);
    map_put(out, t->name, t);
    t = fixture_record(c, TY_STRUCT, "Point", "x", TY_I32, "y", TY_I32);
    map_put(out, t->name, t);
    t = fixture_record(c, TY_STRUCT, "Pair", "x", TY_I32, "y", TY_I32);
    map_put(out, t->name, t);
    t = fixture_record(c, TY_UNION, "Bits", "f", TY_F32, "u", TY_U32);
    map_put(out, t->name, t);
    t = type_record_new(c, TY_STRUCT, intern_cstr(&c->strs, "Handle"), true, NULL, span_none());
    map_put(out, t->name, t);
}

static bool is_ptr_int(const Type *t) { return t && (t->kind == TY_USIZE || t->kind == TY_ISIZE); }

/* *A -> *B (a != b after dropping top-level qualifiers). */
static ConvCell ptr_ptr_cell(const Type *a, const Type *b) {
    const Type *A = a->elem, *B = b->elem, *ua = type_unqual(A), *ub = type_unqual(B);
    unsigned qa = type_quals(A), qb = type_quals(B);
    if ((qb & qa) == qa) { /* B keeps every qualifier of A */
        if (ua == ub) return qa == qb ? CONV_IDENTITY : CONV_PTR_QUAL;
        if (ub->kind == TY_VOID && ua->kind != TY_VOID) return CONV_PTR_TO_VOID;
        if (ua->kind == TY_VOID && ub->kind != TY_VOID) return CONV_PTR_FROM_VOID;
    }
    return CONV_PTR_CAST;
}

ConvCell conv_ref_cell(const Type *from, const Type *to) {
    if (!from || !to) return CONV_NONE;
    from = type_unqual(from);
    to = type_unqual(to);
    if (!is_ref_kind(from) && !is_ref_kind(to)) return CONV_NONE;
    if (from == to) return CONV_IDENTITY;
    /* M5: user types (conv.h "M5 USER-TYPE CONVERSIONS") */
    if (to->kind == TY_ENUM && from->kind != TY_UNTYPED_ZERO)
        return type_is_integer(from) || from->kind == TY_UNTYPED_INT ? CONV_INT_TO_ENUM : CONV_NONE;
    if (to->kind == TY_FN && from->kind != TY_UNTYPED_ZERO) return type_is_void_ptr(from) ? CONV_PTR_TO_FN : CONV_NONE;
    if (type_is_record(to) && from->kind != TY_UNTYPED_ZERO) return CONV_NONE;
    switch (from->kind) {
    case TY_ENUM: return type_is_integer(to) ? CONV_ENUM_TO_INT : CONV_NONE;
    case TY_FN: return type_is_void_ptr(to) ? CONV_FN_TO_PTR : CONV_NONE;
    case TY_STRUCT: case TY_UNION: return CONV_NONE;
    case TY_UNTYPED_ZERO:
        return type_is_value(to) ? CONV_ZERO : CONV_NONE;
    case TY_UNTYPED_STR:
        if (to->kind == TY_STR) return CONV_LIT_STR;
        if (to->kind == TY_PTR && (type_unqual(to->elem)->kind == TY_U8 || type_unqual(to->elem)->kind == TY_C_CHAR) &&
            type_quals(to->elem) == TQ_CONST) /* M6: also *const c_char */
            return CONV_LIT_PTR;
        if (to->kind == TY_ARRAY && to->elem && to->elem->kind == TY_U8) return CONV_LIT_ARRAY;
        return CONV_NONE;
    case TY_PTR:
        if (to->kind == TY_PTR) return ptr_ptr_cell(from, to);
        return is_ptr_int(to) ? CONV_PTR_TO_INT : CONV_NONE;
    case TY_ARRAY:
        return to->kind == TY_SLICE && to->elem == from->elem ? CONV_ARRAY_SLICE : CONV_NONE;
    case TY_SLICE:
        return to->kind == TY_STR && from->elem && from->elem->kind == TY_U8 ? CONV_BYTES_STR : CONV_NONE;
    default:
        break;
    }
    if (to->kind == TY_PTR && (is_ptr_int(from) || from->kind == TY_UNTYPED_INT)) return CONV_INT_TO_PTR;
    return CONV_NONE;
}

static bool ref_cell_implicit(ConvCell c) {
    return c == CONV_IDENTITY || c == CONV_PTR_QUAL || c == CONV_PTR_TO_VOID || c == CONV_PTR_FROM_VOID ||
           c == CONV_ZERO || c == CONV_ARRAY_SLICE || c == CONV_LIT_STR || c == CONV_LIT_PTR;
}

static bool is_untyped_num(const Type *t) {
    return t && (t->kind == TY_UNTYPED_INT || t->kind == TY_UNTYPED_BOOL);
}

/* M3: an untyped float constant. */
static bool is_untyped_float(const Type *t) { return t && t->kind == TY_UNTYPED_FLOAT; }
/* M3: a float or an untyped float constant. */
static bool is_floatish(const Type *t) { return type_is_float(t) || is_untyped_float(t); }

bool conv_implicit(const Type *from, const Type *to) {
    ConvCell c;
    if (!from || !to) return false;
    if (type_is_poison(from) || type_is_poison(to)) return true;
    if (from == to) return true;
    if (is_ref_kind(type_unqual(from)) || is_ref_kind(type_unqual(to))) /* M4 */
        return ref_cell_implicit(conv_ref_cell(from, to));
    if (from->kind == TY_UNTYPED_INT) return type_is_integer(to) || type_is_float(to);
    if (from->kind == TY_UNTYPED_BOOL) return type_is_integer(to) || type_is_bool(to);
    if (from->kind == TY_UNTYPED_FLOAT) return type_is_float(to);
    c = conv_cell(from, to);
    return c == CONV_IDENTITY || c == CONV_WIDEN || c == CONV_BOOL_TO_INT;
}

bool conv_cast_ok(const Type *from, const Type *to) {
    if (!from || !to) return false;
    if (type_is_poison(from) || type_is_poison(to)) return true;
    if (is_ref_kind(type_unqual(from)) || is_ref_kind(type_unqual(to))) { /* M4 */
        ConvCell c = conv_ref_cell(from, to);
        return c != CONV_NONE && c != CONV_LIT_ARRAY;
    }
    if (from->kind == TY_UNTYPED_INT) return type_is_integer(to) || type_is_bool(to) || type_is_float(to);
    if (from->kind == TY_UNTYPED_BOOL) return type_is_integer(to) || type_is_bool(to);
    if (from->kind == TY_UNTYPED_FLOAT) return type_is_integer(to) || type_is_float(to);
    return conv_cell(from, to) != CONV_NONE;
}

/* The M2/M3 meaning of conv_truth_ok: bool, integers, untyped int/bool
 * constants, poison (the operand check of == != & | ^ on scalars). */
static bool scalar_value_ok(const Type *t) {
    return t && (type_is_poison(t) || type_is_bool(t) || type_is_integer(t) || is_untyped_num(t));
}

bool conv_truth_ok(const Type *t) {
    return scalar_value_ok(t) || type_is_ptr(t) /* M4: pointers */ || type_is_fn(t) /* M5: fn values */;
}

const Type *conv_default(const TypeTable *tt, const Type *t) {
    if (is_untyped_num(t)) return type_scalar(tt, TY_I32);
    if (is_untyped_float(t)) return type_scalar(tt, TY_F64);
    if (t && t->kind == TY_UNTYPED_STR && tt->str) return tt->str; /* M4 */
    return t;
}

/* M4: common type when a pointer, aggregate, string literal or @PLAIN
 * ZERO is involved (conv.h "M4 COMMON TYPE"); neither is poison, a != b. */
static const Type *conv_common_ref(const Type *a, const Type *b, DiagCode *err) {
    ConvCell ab, ba;
    if (a->kind == TY_UNTYPED_ZERO && type_is_value(b)) return b;
    if (b->kind == TY_UNTYPED_ZERO && type_is_value(a)) return a;
    if (a->kind == TY_UNTYPED_STR && type_is_str(b)) return b;
    if (b->kind == TY_UNTYPED_STR && type_is_str(a)) return a;
    if (type_is_ptr(a) && type_is_ptr(b)) {
        ab = conv_ref_cell(a, b);
        ba = conv_ref_cell(b, a);
        if (ab == CONV_PTR_TO_VOID) return b;
        if (ba == CONV_PTR_TO_VOID) return a;
        if (ab == CONV_PTR_QUAL) return b;
        if (ba == CONV_PTR_QUAL) return a;
        if (ab == CONV_PTR_FROM_VOID) return b;
        if (ba == CONV_PTR_FROM_VOID) return a;
    }
    if (err) *err = DIAG_E0313;
    return NULL;
}

/* M3: common type when at least one operand is a float or an untyped float
 * (conv.h "M3 FLOATS IN OPERATORS"); neither is poison and a != b. */
static const Type *conv_common_float(const TypeTable *tt, const Type *a, const Type *b, DiagCode *err) {
    const Type *f = is_floatish(a) ? a : b, *o = is_floatish(a) ? b : a;
    if (is_floatish(o)) {
        if (is_untyped_float(f) && is_untyped_float(o)) return f;
        if (is_untyped_float(f)) return o; /* untyped float + float T -> T */
        if (is_untyped_float(o)) return f;
        return type_scalar(tt, TY_F64); /* f32 and f64 */
    }
    if (o->kind == TY_UNTYPED_INT) return f; /* untyped float stays untyped */
    if (err) *err = type_is_integer(o) ? DIAG_E0312 : DIAG_E0313;
    return NULL;
}

const Type *conv_common(const TypeTable *tt, const Type *a, const Type *b, DiagCode *err) {
    if (!a || !b) return NULL;
    if (type_is_poison(a)) return a;
    if (type_is_poison(b)) return b;
    if (a == b) return a;
    if (is_ref_kind(a) || is_ref_kind(b)) return conv_common_ref(a, b, err); /* M4 */
    if (is_floatish(a) || is_floatish(b)) return conv_common_float(tt, a, b, err);
    if (is_untyped_num(a) && is_untyped_num(b)) {
        /* different untyped kinds: an untyped bool counts as the integer 1/0 */
        return type_scalar(tt, TY_UNTYPED_INT);
    }
    if (is_untyped_num(a) || is_untyped_num(b)) {
        const Type *u = is_untyped_num(a) ? a : b, *t = is_untyped_num(a) ? b : a;
        if (type_is_integer(t)) return t;
        if (type_is_bool(t)) {
            /* bool and an untyped bool stay bool; bool and an untyped integer:
             * the bool widens ('B') to the integer constant's default, int */
            return u->kind == TY_UNTYPED_BOOL ? t : type_scalar(tt, TY_I32);
        }
        if (err) *err = DIAG_E0313;
        return NULL;
    }
    /* bool and a concrete integer: the bool widens ('B') to the integer
     * (M6: not to c_char, which converts implicitly from nothing) */
    if (type_is_bool(a) && type_is_integer(b) && b->kind != TY_C_CHAR) return b;
    if (type_is_bool(b) && type_is_integer(a) && a->kind != TY_C_CHAR) return a;
    /* M6 mixing rule (conv.h "M6"): a c_* operand next to a DIFFERENT
     * integer type: the other type when the c_* one converts to it
     * losslessly, else the c_* type when the other converts to it, else an
     * error (E0315 for mixed signedness, E0313 otherwise). */
    if (type_is_c_int(a) != type_is_c_int(b) && type_is_integer(a) && type_is_integer(b)) {
        const Type *ct = type_is_c_int(a) ? a : b, *o = type_is_c_int(a) ? b : a;
        if (conv_cell(ct, o) == CONV_WIDEN) return o;
        if (conv_cell(o, ct) == CONV_WIDEN) return ct;
    }
    if (conv_cell(a, b) == CONV_WIDEN) return b;
    if (conv_cell(b, a) == CONV_WIDEN) return a;
    /* E0315 only for two integers of different signedness; any other pair
     * without a common type is E0313. In M2 the callers reject strings and
     * other non-operands first (E0303), so E0313 is reached only from this
     * function's unit test; floats (M3) and pointers (M4) make it live. */
    if (err)
        *err = type_is_integer(a) && type_is_integer(b) && type_is_signed(a) != type_is_signed(b) &&
                       a->kind != TY_C_CHAR && b->kind != TY_C_CHAR /* M6: host-independent code */
                   ? DIAG_E0315
                   : DIAG_E0313;
    return NULL;
}

/* May `t` be an operand of + - * / % < <= > >= next to `other`? A concrete
 * bool only next to an integer: a typed one, or an untyped constant (an
 * untyped bool counts as the integer 1 / 0 here). */
static bool arith_operand_ok(const Type *t, const Type *other) {
    if (type_is_integer(t) || is_untyped_num(t) || is_floatish(t)) return true;
    return type_is_bool(t) && (type_is_integer(other) || is_untyped_num(other));
}

static void set_typing(OpTyping *out, const Type *l, const Type *r, const Type *res) {
    if (!out) return;
    out->lhs = l;
    out->rhs = r;
    out->result = res;
}

/* M4: an operand that makes an operator a pointer / aggregate operation. */
static bool is_ref_operand(const Type *t) {
    return type_is_ptr(t) || type_is_aggregate(t) || (t && t->kind == TY_UNTYPED_ZERO);
}
static bool is_aggregateish(const Type *t) { return type_is_aggregate(t) || (t && t->kind == TY_UNTYPED_STR); }
/* An element count of pointer arithmetic: a concrete integer or an untyped
 * integer constant (which becomes isize). */
static bool is_count(const Type *t) { return type_is_integer(t) || (t && t->kind == TY_UNTYPED_INT); }
static const Type *count_type(const TypeTable *tt, const Type *t) {
    return t->kind == TY_UNTYPED_INT ? type_scalar(tt, TY_ISIZE) : t;
}
static bool is_object_ptr(const Type *t) { return type_is_ptr(t) && !type_is_void_ptr(t); }

/* M4: conv.h "M4 OPERATOR TYPING"; at least one operand is_ref_operand. */
static bool conv_binary_ref(const TypeTable *tt, BinOp op, const Type *lhs, const Type *rhs, OpTyping *out,
                            DiagCode *err, bool *bad_rhs) {
    const Type *b = type_scalar(tt, TY_BOOL), *common;
    OpClass k = binop_class(op);
    if (k == OPC_LOGICAL) {
        if (!conv_truth_ok(lhs) || !conv_truth_ok(rhs)) {
            if (bad_rhs) *bad_rhs = conv_truth_ok(lhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        set_typing(out, b, b, b);
        return true;
    }
    if (is_aggregateish(lhs) || is_aggregateish(rhs)) {
        if (bad_rhs) *bad_rhs = !is_aggregateish(lhs);
        if (err) *err = k == OPC_EQ || k == OPC_REL ? DIAG_E0336 : DIAG_E0303;
        return false;
    }
    if (lhs->kind == TY_UNTYPED_ZERO || rhs->kind == TY_UNTYPED_ZERO) {
        /* @PLAIN ZERO is an operand only of == / != next to a pointer
         * (sema.h S35); both @PLAIN ZERO: no type at all */
        const Type *other = lhs->kind == TY_UNTYPED_ZERO ? rhs : lhs;
        if (k != OPC_EQ || !type_is_ptr(other)) {
            if (bad_rhs) *bad_rhs = rhs->kind == TY_UNTYPED_ZERO && lhs->kind != TY_UNTYPED_ZERO;
            if (err) *err = other->kind == TY_UNTYPED_ZERO ? DIAG_E0332 : DIAG_E0303;
            return false;
        }
    }
    if (k == OPC_EQ || k == OPC_REL) {
        common = conv_common(tt, lhs, rhs, err);
        if (!common) return false;
        set_typing(out, common, common, b);
        return true;
    }
    if (op == BIN_ADD && is_object_ptr(lhs) && is_count(rhs)) {
        set_typing(out, lhs, count_type(tt, rhs), lhs);
        return true;
    }
    if (op == BIN_ADD && is_count(lhs) && is_object_ptr(rhs)) {
        set_typing(out, count_type(tt, lhs), rhs, rhs);
        return true;
    }
    if (op == BIN_SUB && is_object_ptr(lhs) && is_count(rhs)) {
        set_typing(out, lhs, count_type(tt, rhs), lhs);
        return true;
    }
    if (op == BIN_SUB && is_object_ptr(lhs) && is_object_ptr(rhs)) {
        common = conv_common(tt, lhs, rhs, err);
        if (!common) return false;
        set_typing(out, common, common, type_scalar(tt, TY_ISIZE));
        return true;
    }
    if (bad_rhs) *bad_rhs = !is_ref_operand(lhs) || (is_object_ptr(lhs) && (op == BIN_ADD || op == BIN_SUB));
    if (err) *err = DIAG_E0303;
    return false;
}

/* M5: conv.h "M5 OPERATOR TYPING"; at least one operand is an enum or a fn
 * value (records are M4 aggregates). */
static bool conv_binary_user(const TypeTable *tt, BinOp op, const Type *lhs, const Type *rhs, OpTyping *out,
                             DiagCode *err, bool *bad_rhs) {
    const Type *b = type_scalar(tt, TY_BOOL);
    OpClass k = binop_class(op);
    bool lu = type_is_enum(lhs) || type_is_fn(lhs);
    if (k == OPC_LOGICAL) {
        if (!conv_truth_ok(lhs) || !conv_truth_ok(rhs)) {
            if (bad_rhs) *bad_rhs = conv_truth_ok(lhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        set_typing(out, b, b, b);
        return true;
    }
    if (type_is_fn(lhs) || type_is_fn(rhs)) {
        const Type *f = type_is_fn(lhs) ? lhs : rhs, *o = type_is_fn(lhs) ? rhs : lhs;
        if (k == OPC_REL) {
            if (bad_rhs) *bad_rhs = !type_is_fn(lhs);
            if (err) *err = DIAG_E0336;
            return false;
        }
        if (k != OPC_EQ) {
            if (bad_rhs) *bad_rhs = !lu;
            if (err) *err = DIAG_E0303;
            return false;
        }
        if (o != f && o->kind != TY_UNTYPED_ZERO) {
            if (bad_rhs) *bad_rhs = type_is_fn(lhs);
            if (err) *err = DIAG_E0313;
            return false;
        }
        set_typing(out, f, f, b);
        return true;
    }
    /* enums */
    if (k != OPC_EQ && k != OPC_REL) {
        if (bad_rhs) *bad_rhs = !lu;
        if (err) *err = DIAG_E0303;
        return false;
    }
    if (lhs != rhs) {
        if (bad_rhs) *bad_rhs = lu;
        if (err) *err = DIAG_E0313;
        return false;
    }
    set_typing(out, lhs, rhs, b);
    return true;
}

bool conv_binary(const TypeTable *tt, BinOp op, const Type *lhs, const Type *rhs, OpTyping *out, DiagCode *err,
                 bool *bad_rhs) {
    const Type *b = type_scalar(tt, TY_BOOL), *common;
    OpClass k = binop_class(op);
    if (bad_rhs) *bad_rhs = false;
    if (type_is_poison(lhs) || type_is_poison(rhs)) {
        const Type *p = type_scalar(tt, TY_POISON);
        set_typing(out, p, p, p);
        return true;
    }
    if (type_is_enum(type_unqual(lhs)) || type_is_enum(type_unqual(rhs)) || type_is_fn(type_unqual(lhs)) ||
        type_is_fn(type_unqual(rhs))) /* M5 */
        return conv_binary_user(tt, op, type_unqual(lhs), type_unqual(rhs), out, err, bad_rhs);
    if (is_ref_operand(lhs) || is_ref_operand(rhs)) /* M4 */
        return conv_binary_ref(tt, op, lhs, rhs, out, err, bad_rhs);
    if (k == OPC_EQ && (is_floatish(lhs) || is_floatish(rhs))) { /* M3: IEEE == / != */
        bool lok = is_floatish(lhs) || conv_truth_ok(lhs), rok = is_floatish(rhs) || conv_truth_ok(rhs);
        if (!lok || !rok) {
            if (bad_rhs) *bad_rhs = lok;
            if (err) *err = DIAG_E0303;
            return false;
        }
        common = conv_common(tt, lhs, rhs, err);
        if (!common) return false;
        set_typing(out, common, common, b);
        return true;
    }
    switch (k) {
    case OPC_LOGICAL:
        if (!conv_truth_ok(lhs) || !conv_truth_ok(rhs)) {
            if (bad_rhs) *bad_rhs = conv_truth_ok(lhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        set_typing(out, b, b, b);
        return true;
    case OPC_SHIFT: {
        const Type *count;
        if (!(type_is_integer(lhs) || is_untyped_num(lhs)) || !(type_is_integer(rhs) || is_untyped_num(rhs))) {
            if (bad_rhs) *bad_rhs = type_is_integer(lhs) || is_untyped_num(lhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        count = is_untyped_num(rhs) ? type_scalar(tt, TY_I32) : rhs;
        lhs = lhs->kind == TY_UNTYPED_BOOL ? type_scalar(tt, TY_UNTYPED_INT) : lhs;
        set_typing(out, lhs, count, lhs);
        return true;
    }
    case OPC_ARITH:
    case OPC_REL:
        /* integers and untyped constants; a concrete bool only next to an
         * integer operand, which it widens to (bool -> integer is implicit,
         * §4.2), so `b + b` is still E0303 */
        if (!arith_operand_ok(lhs, rhs) || !arith_operand_ok(rhs, lhs)) {
            if (bad_rhs) *bad_rhs = arith_operand_ok(lhs, rhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        if ((type_is_bool(lhs) && is_untyped_num(rhs)) || (is_untyped_num(lhs) && type_is_bool(rhs)))
            common = type_scalar(tt, TY_I32); /* bool + constant: both int */
        else
            common = conv_common(tt, lhs, rhs, err);
        if (!common) return false;
        if (common->kind == TY_UNTYPED_BOOL) common = type_scalar(tt, TY_UNTYPED_INT);
        set_typing(out, common, common, k == OPC_REL ? b : common);
        return true;
    case OPC_EQ:
    case OPC_BITWISE:
        if (!scalar_value_ok(lhs) || !scalar_value_ok(rhs)) { /* scalar values only (floats: E0303 for & | ^) */
            if (bad_rhs) *bad_rhs = scalar_value_ok(lhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        common = conv_common(tt, lhs, rhs, err);
        if (!common) return false;
        set_typing(out, common, common, k == OPC_EQ ? b : common);
        return true;
    case OPC_NONE:
        break;
    }
    if (err) *err = DIAG_E0303;
    return false;
}

bool conv_unary(const TypeTable *tt, UnaryOp op, const Type *operand, OpTyping *out, DiagCode *err) {
    if (type_is_poison(operand)) {
        set_typing(out, operand, NULL, operand);
        return true;
    }
    switch (op) {
    case UN_NOT:
        if (!conv_truth_ok(operand)) break;
        set_typing(out, type_scalar(tt, TY_BOOL), NULL, type_scalar(tt, TY_BOOL));
        return true;
    case UN_NEG:
    case UN_BITNOT:
        if (op == UN_NEG && is_floatish(operand)) { /* M3 */
            set_typing(out, operand, NULL, operand);
            return true;
        }
        if (type_is_integer(operand)) {
            set_typing(out, operand, NULL, operand);
            return true;
        }
        if (is_untyped_num(operand)) {
            const Type *u = type_scalar(tt, TY_UNTYPED_INT);
            set_typing(out, u, NULL, u);
            return true;
        }
        break;
    case UN_DEREF: /* M4 */
        if (is_object_ptr(operand)) {
            set_typing(out, operand, NULL, type_unqual(operand->elem));
            return true;
        }
        if (err) *err = DIAG_E0327;
        return false;
    case UN_ADDR: /* M4: typed by sema (needs Expr.place) */
    case UN_NONE:
    case UN_COUNT_:
        break;
    }
    if (err) *err = DIAG_E0303;
    return false;
}
