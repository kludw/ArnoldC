/* emit_c.c - LIR -> portable C11 text (see emit.h for the TU layout).
 *
 * Naming (mangle.h): functions a_<...> / MANGLE_MAIN_FUNC, locals and
 * params v_<name>, temps a_t<N>, labels a_L<N> (after "a_" a mangled global
 * always has a digit or "__", so these never collide). Every generated
 * function is `static AR_UNUSED` and every local/temp is zero-initialised
 * and `(void)`-referenced, so the TU is clean under
 * -std=c11 -Wall -Wextra -Wpedantic -Werror. Each LIR statement is preceded
 * by `#line N "file"` pointing back at the .arnoldc source.
 *
 * Arithmetic follows §2/§4.2 for every integer width: + - * and unary minus
 * are computed in uint64_t (ar_add_u / ar_sub_u / ar_mul_u / ar_neg_u) and
 * converted back to the operation's type
 * (wrapping, no signed overflow even without -fwrapv, and no promotion to
 * int: the cast truncates an i8 sum to 8 bits); / % << >> go through the
 * ar_div_/ar_mod_/ar_shl_/ar_shr_ helpers of arnold_rt_api.h (checked
 * division, masked shift counts); every result of & | ^ ~ is cast back to its
 * type too. Conversions are C casts (integer -> integer modulo 2^N under
 * gcc/clang). Comparisons, truth tests and the bool conversions go through
 * the ar_eq_s .. ar_ge_u / ar_nz / ar_b2u helpers of arnold_rt_api.h, so
 * the C compiler never sees a user's `x == x`, `u >= 0` or `(x | 6) != 0`
 * as written (gcc -Wextra rejects those under -Werror; §9 item 8).
 *
 * Runtime positions (§7): ar_div_/ar_mod_ get the operator's line and column
 * as integer literals; ar_read_int and ar_panic get __LINE__ (mapped by the
 * statement's #line) and the statement's column.
 *
 * Printing: stdout uses the ar_print_* shorthands (TALK TO THE HAND, WHISPER
 * TO THE HAND), stderr ar_write_*(AR_STREAM_STDERR, ...) (DILLON! YOU SON OF
 * A BITCH); bools print 1 / 0 through the i64 printer.
 *
 * M3:
 *   floats     + - * / of f32 / f64 are plain C operators whose result is
 *              cast back to the operation's type (`((float)(a * b))`), so
 *              an f32 operation stays f32 whatever FLT_EVAL_METHOD is;
 *              clang's FP contraction (fusing a * b + c into an fma) is
 *              switched off with `#pragma STDC FP_CONTRACT OFF` (gcc does
 *              not contract under -std=c11, and the driver also passes
 *              -ffp-contract=off). % is ar_fmod_f32 / ar_fmod_f64,
 *              comparisons ar_eq_f .. ar_ge_f (IEEE: NaN is unordered),
 *              float -> integer ar_f2i_<int>_<f32|f64> (saturating, NaN ->
 *              0; never a bare C cast, which is undefined out of range),
 *              f64 -> f32 ar_f64_to_f32, integer -> float and f32 -> f64
 *              plain casts. Finite constants are exact hexadecimal float
 *              literals (`0x1.999999999999ap-4`, `0x1.99999ap-4f`); NaN and
 *              +-inf are ar_f64_from_bits / ar_f32_from_bits calls, or in a
 *              global's (constant) initialiser `(1.0 / 0.0)`-style constant
 *              expressions.
 *   globals    `static AR_UNUSED T a_g<seg(module)>*__<seg(name)> = init;`
 *              (mangle_global_var: never the C name of a function with the
 *              same source name, W0205); constants are not emitted (every
 *              use is folded).
 *   control    LS_SWITCH is a C switch whose every arm is a goto (no break
 *              or continue is ever written); LS_EXIT is ar_exit(code).
 *   main       a main that gives an i32 is returned by the C main.
 *
 * M4 (lir.h "M4 LOWERING CONTRACT"; types spelled by emit_types.c):
 *   values     pointers are C pointers spelled from their sty (`uint8_t
 *              const *`); arrays, slices and str are C structs (t_A<id>,
 *              t_S<id>, ar_str) copied, passed and returned by value. Every
 *              local / temp / global starts zeroed: `= 0`, or `= {0}` for a
 *              struct (the universal zero initialiser, exempt from
 *              -Wmissing-braces / -Wmissing-field-initializers). A volatile
 *              local / parameter / global is declared volatile; const is
 *              never emitted on objects (sema enforces it).
 *   memory     LE_ADDR `(&v_x)`, LE_ARRAY_ELEMS `(p->a)`, LE_PTR_ADD `(p +
 *              i)` (a nullable one - a slice's buffer - adds only a nonzero
 *              i: `(ar_nz((uint64_t)(i)) ? p + i : p)`, because even null + 0
 *              is undefined in C), LE_LOAD `(*p)`, LS_STORE `*p = v;`,
 *              LE_FIELD `(s.ptr)` / `(s.len)`, LE_MAKE_SLICE a compound
 *              literal `((t_S7){(int32_t *)(p), n})` (the cast adapts a
 *              qualified pointee, e.g. slicing a *const T).
 *   operators  pointer comparisons compare the addresses as uintptr_t
 *              through ar_<op>_u; *T - *T is `((ptrdiff_t)(a - b))`;
 *              pointer <-> integer casts go through uintptr_t / intptr_t.
 *   literals   str `((ar_str){(const uint8_t *)"..", n})`, *const u8
 *              `((uint8_t const *)"..")`, [N]u8 and brace literals compound
 *              literals with every element written out; @PLAIN ZERO
 *              `((T){0})` / `((T *)0)`. A literal longer than
 *              EMIT_MAX_STRING_CHUNK bytes is a file-scope byte array
 *              `a_s<k>` (NUL-terminated) declared before its first use.
 *   globals    constant initialiser trees in C initialiser syntax (`{{1, 2}}`,
 *              `{(const uint8_t *)"..", n}`, `(&g)`, `((&g)->a + 2)`); when an
 *              initialiser takes the address of a global, every global is
 *              first declared without an initialiser (a tentative
 *              definition), so the order of the globals does not matter.
 *   checks     LS_CHECK -> ar_chk_index_s / _u, ar_chk_slice, ar_chk_null
 *              with the operator's line and column; heap LS_ALLOC ->
 *              ar_alloc / ar_alloc_s / ar_alloc_u, LS_FREE -> ar_free.
 *   printing   LS_PRINT_PTR ar_write_ptr, LS_PRINT_BYTES ar_write_bytes of a
 *              str copied into a block-local `a_sv`.
 *   main       a main with `args: []str` is called with ar_args().
 */
#include "emit/emit.h"

#include <inttypes.h>
#include <string.h>

#include "compiler.h"
#include "driver/rtcache.h"
#include "emit/mangle.h"
#include "sema/types.h"
#include "util/map.h"

/* Keep every C string literal under the C11 minimum limit (4095 bytes),
 * which -Wpedantic enforces through -Woverlength-strings. */
#define EMIT_MAX_STRING_CHUNK 4000

const char *ltype_c_name(LType t) {
    switch (t) {
    case LT_VOID: return "void";
    case LT_BOOL: return "bool";
    case LT_I8: return "int8_t";
    case LT_I16: return "int16_t";
    case LT_I32: return "int32_t";
    case LT_I64: return "int64_t";
    case LT_ISIZE: return "ptrdiff_t";
    case LT_U8: return "uint8_t";
    case LT_U16: return "uint16_t";
    case LT_U32: return "uint32_t";
    case LT_U64: return "uint64_t";
    case LT_USIZE: return "size_t";
    case LT_F32: return "float";
    case LT_F64: return "double";
    case LT_PTR: return "void *";
    case LT_AGG: break; /* M4: no single C name; emit_c_type(sty) (emit.h) */
    case LT_COUNT_: break;
    }
    return "void";
}

typedef struct Emitter {
    Compiler *c;
    const LProgram *p;
    StrBuf *out;
    const char *file_lit; /* escaped body of the #line file name */
    bool ok;
    /* M4 */
    bool const_ctx;       /* emitting a global's (constant) initialiser */
    Map ctypes;           /* const Type* -> its C spelling (emit_c_type) */
    StrBuf *strtab;       /* file-scope byte arrays of long string literals */
    unsigned nstr;        /* a_s<k> counter */
} Emitter;

static void ice(Emitter *E, Span span, const char *what) {
    Diagnostic *d = diag_report(&E->c->diag, DIAG_E0699, span, "C emission: %s", what);
    diag_help(&E->c->diag, d, "this is a compiler bug; please report it with the source file");
    E->ok = false;
}

static unsigned lt_bits(LType t) { return ltype_bits(t); }

/* M4: the C spelling of a sema type (cached per emission). */
static const char *sty_c(Emitter *E, const Type *t) {
    const char *s;
    if (!t) {
        ice(E, span_none(), "pointer or aggregate value without its sema type");
        return "void *";
    }
    s = (const char *)map_get(&E->ctypes, t);
    if (!s) {
        s = emit_c_type(E->c, t);
        map_put(&E->ctypes, t, (void *)s);
    }
    return s;
}

/* The C type of a value of LType t (sty: its sema type, needed for LT_PTR
 * and LT_AGG). */
static const char *val_c(Emitter *E, LType t, const Type *sty) {
    if (t == LT_PTR || t == LT_AGG) return sty_c(E, sty);
    return ltype_c_name(t);
}

/* Values of arrays nested at least this deep are copied and zeroed byte by
 * byte (ar_copy_bytes / ar_zero_bytes) rather than by struct assignment
 * and `{0}`: clang copies and zero-initialises nested structs recursively,
 * once per level, and overflows its own stack at a few hundred (zeroing)
 * to a few thousand (copying) levels. (A GLOBAL of such a type, or one
 * passed or returned by value, can still exceed the C compiler's limits.) */
#define DEEP_ARRAY_NESTING 64u

/* Is a value of this type a deeply nested array (see DEEP_ARRAY_NESTING),
 * copied with ar_copy_bytes and zeroed from a zero object? */
static bool deep_array(LType t, const Type *sty) {
    const Type *u = type_unqual(sty);
    unsigned depth = 0;
    if (t != LT_AGG) return false;
    while (u && u->kind == TY_ARRAY && depth < DEEP_ARRAY_NESTING) {
        depth++;
        u = type_unqual(u->elem);
    }
    return depth >= DEEP_ARRAY_NESTING;
}

/* The zero initialiser of an aggregate. */
static const char *agg_zero(Emitter *E, const Type *sty) {
    (void)E;
    (void)sty;
    return "{0}";
}

/* The FULLY BRACED zero initialiser of an aggregate inside a compound
 * literal, `{{{{0}}}}` for a [2][2]i32 wrapper: gcc's -Wmissing-braces
 * accepts the `{0}` shorthand only at the top of a declaration's
 * initialiser, not for a compound literal used as an element of another
 * one (`((t_A28){{((t_A27){{1, 2}}), ((t_A27){0})}})` is rejected). Each
 * array level is the wrapper struct's brace and the array's brace; the
 * innermost element is a scalar or pointer (`0`) or a slice / str (`{0}`).
 * Iterative; types nested DEEP_ARRAY_NESTING levels or more keep `{0}`,
 * which stays within the C compilers' bracket-nesting limits (they are
 * zeroed byte-wise anyway, see deep_array). */
static void emit_full_zero(Emitter *E, const Type *sty) {
    const Type *u = type_unqual(sty);
    unsigned depth = 0, i;
    while (u && u->kind == TY_ARRAY && depth < DEEP_ARRAY_NESTING) {
        depth++;
        u = type_unqual(u->elem);
    }
    if (depth == 0 || depth >= DEEP_ARRAY_NESTING) {
        strbuf_puts(E->out, agg_zero(E, sty));
        return;
    }
    for (i = 0; i < depth; i++) strbuf_puts(E->out, "{{");
    strbuf_puts(E->out, u && (u->kind == TY_SLICE || u->kind == TY_STR) ? "{0}" : "0");
    for (i = 0; i < depth; i++) strbuf_puts(E->out, "}}");
}

/* The C type of a declared object (local, parameter, global) with its
 * top-level qualifier: `volatile T` for scalars and structs, but `T *
 * volatile` for a pointer, whose qualifier must follow the `*` to qualify
 * the object rather than its pointee (const is never emitted on objects). */
static const char *obj_type(Emitter *E, unsigned quals, LType t, const Type *sty) {
    const char *c = val_c(E, t, sty);
    if (!(quals & TQ_VOLATILE)) return c;
    if (t == LT_PTR) return arena_printf(&E->c->arena, "%s volatile", c);
    return arena_printf(&E->c->arena, "volatile %s", c);
}

/* Line and column of a span in the main source (0, 0 when unknown). */
static LineCol span_pos(Emitter *E, Span s) {
    LineCol lc;
    lc.line = 0;
    lc.col = 0;
    if (span_is_none(s) || !E->p->src || s.file != E->p->src->id) return lc;
    return source_line_col(E->p->src, s.lo);
}

/* `, __FILE__, <line>, <col>` (a known span) or `, __FILE__, __LINE__, <col>`
 * where <col> is the column of `col_span` or 0: the position arguments of
 * ar_div_ / ar_mod_ / ar_read_int / ar_panic. */
static void emit_pos_args(Emitter *E, Span line_span, Span col_span) {
    LineCol l = span_pos(E, line_span);
    LineCol c = span_pos(E, col_span);
    if (l.line) strbuf_printf(E->out, ", __FILE__, %u, %u", (unsigned)l.line, (unsigned)(c.line ? c.col : 0));
    else strbuf_printf(E->out, ", __FILE__, __LINE__, %u", (unsigned)(c.line ? c.col : 0));
}

static void line_directive(Emitter *E, Span s) {
    LineCol lc;
    if (span_is_none(s) || !E->p->src || s.file != E->p->src->id) return;
    lc = source_line_col(E->p->src, s.lo);
    strbuf_printf(E->out, "#line %u \"%s\"\n", (unsigned)lc.line, E->file_lit);
}

static const char *func_c_name(Emitter *E, const LFunc *f) {
    if (f->is_main) return MANGLE_MAIN_FUNC;
    return mangle_global(&E->c->arena, E->p->module_path, f->name ? f->name : "");
}

static const char *global_c_name(Emitter *E, LGlobalId g) {
    const char *name = g < vec_len(E->p->globals) && E->p->globals[g].name ? E->p->globals[g].name : "";
    return mangle_global_var(&E->c->arena, E->p->module_path, name);
}

/* v_<name> for the first local of a name; a_l<id>_<name> for later
 * same-named locals (sibling block scopes, LVar.dup > 0) and a_l<id> for
 * unnamed ones. After "a_l" + digits nothing else generated can follow. */
static const char *local_c_name(Emitter *E, const LFunc *f, LLocalId id) {
    if (id < vec_len(f->locals) && f->locals[id].name) {
        if (f->locals[id].dup == 0) return mangle_local(&E->c->arena, f->locals[id].name);
        return arena_printf(&E->c->arena, "a_l%u_%s", (unsigned)id, f->locals[id].name);
    }
    return arena_printf(&E->c->arena, "a_l%u", (unsigned)id);
}

/* Integer constant of type t from its bits. */
static void emit_imm(Emitter *E, LType t, uint64_t bits) {
    unsigned w = lt_bits(t);
    uint64_t mask = w == 64 ? UINT64_MAX : ((UINT64_C(1) << w) - 1);
    uint64_t m = bits & mask;
    if (t == LT_BOOL) {
        strbuf_puts(E->out, bits ? "true" : "false");
    } else if (ltype_is_signed(t)) {
        int64_t v;
        if (w < 64 && ((m >> (w - 1)) & 1)) m |= ~mask;
        memcpy(&v, &m, sizeof v);
        if (v == INT64_MIN)
            strbuf_printf(E->out, "((%s)(-INT64_MAX - 1))", ltype_c_name(t));
        else
            strbuf_printf(E->out, "((%s)%" PRId64 "LL)", ltype_c_name(t), v);
    } else if (ltype_is_unsigned(t)) {
        strbuf_printf(E->out, "((%s)%" PRIu64 "ULL)", ltype_c_name(t), m);
    } else if (t == LT_PTR && bits == 0) {
        strbuf_puts(E->out, "((void *)0)");
    } else {
        ice(E, span_none(), "unsupported constant type");
        strbuf_puts(E->out, "0");
    }
}

/* An exact hexadecimal literal of a finite double (C99 6.4.4.2), written
 * from its bits so the text is the same on every host: 0x1.<hex>p<exp> for
 * normal numbers, 0x0.<hex>p-1022 for subnormals, 0x0p+0 for zero; negative
 * values get a leading '-' (the caller parenthesises). */
static void emit_hexfloat(StrBuf *out, double v) {
    uint64_t b, m;
    int ex;
    char hex[14];
    int n;
    memcpy(&b, &v, sizeof b);
    m = b & ((UINT64_C(1) << 52) - 1);
    ex = (int)((b >> 52) & 0x7ff);
    if (b >> 63) strbuf_push(out, '-');
    if (ex == 0 && m == 0) {
        strbuf_puts(out, "0x0p+0");
        return;
    }
    for (n = 0; n < 13; n++) hex[n] = "0123456789abcdef"[(m >> (48 - 4 * n)) & 15];
    while (n > 0 && hex[n - 1] == '0') n--;
    strbuf_puts(out, ex == 0 ? "0x0" : "0x1");
    if (n > 0) {
        strbuf_push(out, '.');
        strbuf_append(out, hex, (size_t)n);
    }
    strbuf_printf(out, "p%+d", ex == 0 ? -1022 : ex - 1023);
}

/* A float constant of type t (LT_F32: v is exactly a float value). In a
 * function body NaN and +-inf go through ar_f*_from_bits; in a constant
 * initialiser (const_ctx) they are constant expressions instead: (1.0 /
 * 0.0) is +inf and (0.0 / 0.0) a NaN under IEEE (Annex F), and gcc and
 * clang fold them without a diagnostic. */
static void emit_fimm(Emitter *E, LType t, double v, bool const_ctx) {
    bool f32 = t == LT_F32;
    uint64_t b;
    memcpy(&b, &v, sizeof b);
    if (v != v || v > 1.7976931348623157e308 || v < -1.7976931348623157e308) {
        bool neg = (b >> 63) != 0;
        if (const_ctx) {
            if (v != v) strbuf_puts(E->out, f32 ? "(0.0f / 0.0f)" : "(0.0 / 0.0)");
            else strbuf_printf(E->out, f32 ? "(%s1.0f / 0.0f)" : "(%s1.0 / 0.0)", neg ? "-" : "");
        } else if (f32) {
            uint32_t fb = v != v ? 0x7fc00000u : 0x7f800000u;
            if (neg) fb |= 0x80000000u;
            strbuf_printf(E->out, "ar_f32_from_bits((uint32_t)0x%08" PRIx32 "UL)", fb);
        } else {
            uint64_t db = v != v ? UINT64_C(0x7ff8000000000000) : UINT64_C(0x7ff0000000000000);
            if (neg) db |= UINT64_C(1) << 63;
            strbuf_printf(E->out, "ar_f64_from_bits((uint64_t)0x%016" PRIx64 "ULL)", db);
        }
        return;
    }
    strbuf_push(E->out, '(');
    emit_hexfloat(E->out, v);
    if (f32) strbuf_push(E->out, 'f');
    strbuf_push(E->out, ')');
}

static void emit_expr(Emitter *E, const LFunc *f, const LExpr *e);
static void emit_m4_expr(Emitter *E, const LFunc *f, const LExpr *e);
static void emit_ptr_conv(Emitter *E, const LFunc *f, const LExpr *e);

/* `x != 0` for an integer x, as ar_nz((uint64_t)(x)) (arnold_rt_api.h:
 * gcc's -Wtautological-compare would reject `(x | 6) != 0`). */
static void emit_nz(Emitter *E, const LFunc *f, const LExpr *e) {
    strbuf_puts(E->out, "ar_nz((uint64_t)(");
    emit_expr(E, f, e);
    strbuf_puts(E->out, "))");
}

/* A truth value: bool as is, an integer through ar_nz, anything else (M3
 * floats) as `(x != 0)`. */
static void emit_truth(Emitter *E, const LFunc *f, const LExpr *e) {
    if (e && e->type == LT_BOOL) {
        emit_expr(E, f, e);
        return;
    }
    if (e && ltype_is_int(e->type)) {
        emit_nz(E, f, e);
        return;
    }
    strbuf_push(E->out, '(');
    emit_expr(E, f, e);
    strbuf_puts(E->out, " != 0)");
}

/* An integer or bool comparison through ar_<op>_s / ar_<op>_u (both
 * operands have the same LIR type; signed ones widen to int64_t, unsigned
 * ones and bools to uint64_t, which preserves every comparison). gcc's
 * front end would otherwise reject user-written `x == x`
 * (-Wtautological-compare) and `u >= 0` (-Wtype-limits). */
static bool emit_compare(Emitter *E, const LFunc *f, const LExpr *e) {
    static const char *const names[] = {"eq", "ne", "lt", "le", "gt", "ge"};
    LType ot = e->bin.a ? e->bin.a->type : LT_VOID;
    bool sgn;
    const char *name;
    switch (e->bin.op) {
    case BIN_EQ: name = names[0]; break;
    case BIN_NE: name = names[1]; break;
    case BIN_LT: name = names[2]; break;
    case BIN_LE: name = names[3]; break;
    case BIN_GT: name = names[4]; break;
    case BIN_GE: name = names[5]; break;
    default: return false;
    }
    if (ltype_is_float(ot)) {
        /* IEEE comparison on doubles (an f32 widens exactly) */
        strbuf_printf(E->out, "ar_%s_f((double)", name);
        emit_expr(E, f, e->bin.a);
        strbuf_puts(E->out, ", (double)");
        emit_expr(E, f, e->bin.b);
        strbuf_push(E->out, ')');
        return true;
    }
    if (ot == LT_PTR) {
        /* M4: addresses compared as integers (any two pointers, no
         * relational-operator UB across objects) */
        strbuf_printf(E->out, "ar_%s_u((uint64_t)(uintptr_t)", name);
        emit_expr(E, f, e->bin.a);
        strbuf_puts(E->out, ", (uint64_t)(uintptr_t)");
        emit_expr(E, f, e->bin.b);
        strbuf_push(E->out, ')');
        return true;
    }
    if (!ltype_is_int(ot) && ot != LT_BOOL) return false;
    sgn = ltype_is_signed(ot);
    strbuf_printf(E->out, "ar_%s_%c((%s)", name, sgn ? 's' : 'u', sgn ? "int64_t" : "uint64_t");
    emit_expr(E, f, e->bin.a);
    strbuf_printf(E->out, ", (%s)", sgn ? "int64_t" : "uint64_t");
    emit_expr(E, f, e->bin.b);
    strbuf_push(E->out, ')');
    return true;
}

static void emit_binary(Emitter *E, const LFunc *f, const LExpr *e) {
    LType t = e->type;
    const char *sym = binop_c_symbol(e->bin.op);
    switch (e->bin.op) {
    case BIN_ADD: case BIN_SUB: case BIN_MUL:
        if (e->bin.op == BIN_SUB && e->bin.a && e->bin.a->type == LT_PTR) {
            /* M4: *T - *T, the distance in elements */
            strbuf_puts(E->out, "((ptrdiff_t)(");
            emit_expr(E, f, e->bin.a);
            strbuf_puts(E->out, " - ");
            emit_expr(E, f, e->bin.b);
            strbuf_puts(E->out, "))");
            return;
        }
        if (ltype_is_int(t)) {
            /* wrapping in uint64_t through ar_add_u / ar_sub_u / ar_mul_u,
             * then converted back (gcc folds `(int32_t)((uint64_t)x *
             * (uint64_t)c)` into a narrowed int multiplication and reports
             * -Woverflow when x folds to a constant) */
            strbuf_printf(E->out, "((%s)ar_%s_u((uint64_t)", ltype_c_name(t),
                          e->bin.op == BIN_ADD ? "add" : e->bin.op == BIN_SUB ? "sub" : "mul");
            emit_expr(E, f, e->bin.a);
            strbuf_puts(E->out, ", (uint64_t)");
            emit_expr(E, f, e->bin.b);
            strbuf_puts(E->out, "))");
            return;
        }
        if (ltype_is_float(t)) goto float_op;
        break;
    case BIN_DIV: case BIN_MOD:
        if (ltype_is_int(t)) {
            strbuf_printf(E->out, "ar_%s_%s(", e->bin.op == BIN_DIV ? "div" : "mod", ltype_name(t));
            emit_expr(E, f, e->bin.a);
            strbuf_puts(E->out, ", ");
            emit_expr(E, f, e->bin.b);
            /* the panic position is the operator's (§7) */
            emit_pos_args(E, e->bin.span, e->bin.span);
            strbuf_push(E->out, ')');
            return;
        }
        if (ltype_is_float(t) && e->bin.op == BIN_MOD) {
            /* fmod: the dividend's sign, x % 0.0 is NaN (§4.2) */
            strbuf_printf(E->out, "ar_fmod_%s(", ltype_name(t));
            emit_expr(E, f, e->bin.a);
            strbuf_puts(E->out, ", ");
            emit_expr(E, f, e->bin.b);
            strbuf_push(E->out, ')');
            return;
        }
        /* IEEE division: never panics (x / 0.0 is +-inf or NaN) */
        if (ltype_is_float(t)) goto float_op;
        break;
    case BIN_SHL: case BIN_SHR:
        if (!ltype_is_int(t)) {
            ice(E, span_none(), "shift of a non-integer type");
            return;
        }
        strbuf_printf(E->out, "ar_%s_%s(", e->bin.op == BIN_SHL ? "shl" : "shr", ltype_name(t));
        emit_expr(E, f, e->bin.a);
        strbuf_puts(E->out, ", (uint64_t)");
        emit_expr(E, f, e->bin.b);
        strbuf_push(E->out, ')');
        return;
    case BIN_BITAND: case BIN_BITOR: case BIN_BITXOR:
        /* integers (promoted, then cast back) and bools (bool & bool: the
         * operands go through unsigned, which clang's
         * -Wbitwise-instead-of-logical requires when one contains a call) */
        strbuf_printf(E->out, "((%s)(%s", ltype_c_name(t), t == LT_BOOL ? "(unsigned)" : "");
        emit_expr(E, f, e->bin.a);
        strbuf_printf(E->out, " %s %s", sym, t == LT_BOOL ? "(unsigned)" : "");
        emit_expr(E, f, e->bin.b);
        strbuf_puts(E->out, "))");
        return;
    case BIN_LAND: case BIN_LOR:
        /* Integer operands (legacy KNOCK KNOCK over ints) are tested with
         * `!= 0`: clang's -Wconstant-logical-operand rejects `x && 5`. */
        strbuf_push(E->out, '(');
        emit_truth(E, f, e->bin.a);
        strbuf_printf(E->out, " %s ", sym);
        emit_truth(E, f, e->bin.b);
        strbuf_push(E->out, ')');
        return;
    case BIN_EQ: case BIN_NE: case BIN_LT: case BIN_LE: case BIN_GT: case BIN_GE:
        if (emit_compare(E, f, e)) return;
        break;
    case BIN_NONE: case BIN_COUNT_:
        ice(E, span_none(), "invalid binary operator");
        return;
    }
    /* plain C operator (comparisons, logical) */
    strbuf_push(E->out, '(');
    emit_expr(E, f, e->bin.a);
    strbuf_printf(E->out, " %s ", sym);
    emit_expr(E, f, e->bin.b);
    strbuf_push(E->out, ')');
    return;
float_op:
    /* f32 / f64 + - * /: the cast keeps the result at the operation's type
     * (no excess precision, whatever FLT_EVAL_METHOD) */
    strbuf_printf(E->out, "((%s)(", ltype_c_name(t));
    emit_expr(E, f, e->bin.a);
    strbuf_printf(E->out, " %s ", sym);
    emit_expr(E, f, e->bin.b);
    strbuf_puts(E->out, "))");
}

static void emit_expr(Emitter *E, const LFunc *f, const LExpr *e) {
    if (!e) {
        ice(E, span_none(), "missing expression");
        strbuf_puts(E->out, "0");
        return;
    }
    switch (e->kind) {
    case LE_INT:
        emit_imm(E, e->type, e->imm);
        return;
    case LE_TEMP:
        strbuf_printf(E->out, "a_t%u", (unsigned)e->temp);
        return;
    case LE_LOCAL:
        strbuf_puts(E->out, local_c_name(E, f, e->local));
        return;
    case LE_FLOAT:
        if (!ltype_is_float(e->type)) {
            ice(E, span_none(), "float constant of a non-float type");
            strbuf_puts(E->out, "0");
            return;
        }
        emit_fimm(E, e->type, e->fimm, E->const_ctx);
        return;
    case LE_GLOBAL:
        strbuf_puts(E->out, global_c_name(E, e->global));
        return;
    case LE_UNARY:
        switch (e->un.op) {
        case UN_NEG:
            if (ltype_is_int(e->type)) {
                strbuf_printf(E->out, "((%s)ar_neg_u((uint64_t)", ltype_c_name(e->type));
                emit_expr(E, f, e->un.a);
                strbuf_puts(E->out, "))");
            } else {
                strbuf_printf(E->out, "((%s)(-", ltype_c_name(e->type));
                emit_expr(E, f, e->un.a);
                strbuf_puts(E->out, "))");
            }
            return;
        case UN_NOT:
            strbuf_puts(E->out, "(!");
            emit_truth(E, f, e->un.a);
            strbuf_push(E->out, ')');
            return;
        case UN_BITNOT:
            if (!ltype_is_int(e->type)) {
                ice(E, span_none(), "bitwise not of a non-integer type");
                strbuf_puts(E->out, "0");
                return;
            }
            strbuf_printf(E->out, "((%s)~", ltype_c_name(e->type));
            emit_expr(E, f, e->un.a);
            strbuf_push(E->out, ')');
            return;
        default:
            ice(E, span_none(), "unsupported unary operator");
            strbuf_puts(E->out, "0");
            return;
        }
    case LE_BINARY:
        emit_binary(E, f, e);
        return;
    case LE_CONV:
        if (e->type == LT_PTR || (e->conv.a && e->conv.a->type == LT_PTR && e->type != LT_BOOL)) {
            emit_ptr_conv(E, f, e);
            return;
        }
        if (e->type == LT_BOOL) {
            if (e->conv.a && ltype_is_int(e->conv.a->type)) {
                emit_nz(E, f, e->conv.a);
                return;
            }
            strbuf_puts(E->out, "((");
            emit_expr(E, f, e->conv.a);
            strbuf_puts(E->out, ") != 0)");
        } else if (e->conv.a && ltype_is_float(e->conv.a->type) && ltype_is_int(e->type)) {
            /* saturating, NaN -> 0 (§4.2): never a bare C cast */
            strbuf_printf(E->out, "ar_f2i_%s_%s(", ltype_name(e->type), ltype_name(e->conv.a->type));
            emit_expr(E, f, e->conv.a);
            strbuf_push(E->out, ')');
        } else if (e->conv.a && e->conv.a->type == LT_F64 && e->type == LT_F32) {
            /* round to nearest, explicit overflow to +-inf */
            strbuf_puts(E->out, "ar_f64_to_f32(");
            emit_expr(E, f, e->conv.a);
            strbuf_push(E->out, ')');
        } else if (e->conv.a && (e->conv.a->type == LT_BOOL) != (e->type == LT_BOOL) &&
                   (ltype_is_float(e->conv.a->type) || ltype_is_float(e->type))) {
            ice(E, span_none(), "conversion between bool and a float type");
            strbuf_puts(E->out, "0");
        } else if (e->conv.a && e->conv.a->type == LT_BOOL && ltype_is_int(e->type)) {
            /* bool -> integer through ar_b2u: gcc's -Wbool-operation looks
             * through a plain cast and rejects `~(int32_t)(a < b)` */
            strbuf_printf(E->out, "((%s)ar_b2u(", ltype_c_name(e->type));
            emit_expr(E, f, e->conv.a);
            strbuf_puts(E->out, "))");
        } else {
            strbuf_printf(E->out, "((%s)(", ltype_c_name(e->type));
            emit_expr(E, f, e->conv.a);
            strbuf_puts(E->out, "))");
        }
        return;
    /* M4 */
    case LE_ADDR: case LE_ARRAY_ELEMS: case LE_PTR_ADD: case LE_LOAD: case LE_FIELD: case LE_MAKE_SLICE:
    case LE_ZERO: case LE_STRLIT: case LE_ARRAY_LIT:
        emit_m4_expr(E, f, e);
        return;
    }
}

/* ---- M4 expressions ------------------------------------------------------------ */

/* Is e an integer constant equal to zero (or known nonzero)? */
static bool imm_zero(const LExpr *e) { return e && e->kind == LE_INT && e->imm == 0; }

/* The bytes of a string literal as something that converts to a `const
 * uint8_t *` in any context: a C string literal, or for a literal too long
 * for -Woverlength-strings a NUL-terminated file-scope array a_s<k>. */
static void emit_str_bytes(Emitter *E, StrId bytes, size_t len) {
    const char *b = bytes ? bytes : "";
    size_t i;
    if (len <= EMIT_MAX_STRING_CHUNK) {
        strbuf_push(E->out, '"');
        strbuf_append_escaped(E->out, b, len, ESC_C);
        strbuf_push(E->out, '"');
        return;
    }
    E->nstr++;
    strbuf_printf(E->strtab, "static const uint8_t a_s%u[%zu] = {", E->nstr, len + 1);
    for (i = 0; i < len; i++) {
        if (i % 24 == 0) strbuf_puts(E->strtab, "\n    ");
        strbuf_printf(E->strtab, "%u, ", (unsigned)(unsigned char)b[i]);
    }
    strbuf_puts(E->strtab, "0};\n");
    strbuf_printf(E->out, "a_s%u", E->nstr);
}

/* `{{b0, b1, ...}}` (or `{0}`): the bytes of a string literal as the
 * initialiser of a [N]u8 wrapper (N >= len; the rest is zero). */
static void emit_byte_array_init(Emitter *E, StrId bytes, size_t len) {
    size_t i;
    if (len == 0) {
        strbuf_puts(E->out, "{0}");
        return;
    }
    strbuf_puts(E->out, "{{");
    for (i = 0; i < len; i++) {
        if (i) strbuf_puts(E->out, i % 32 == 0 ? ",\n    " : ", ");
        strbuf_printf(E->out, "%u", (unsigned)(unsigned char)bytes[i]);
    }
    strbuf_puts(E->out, "}}");
}

/* `((T){` + inner + `})` in a function, just the braces in a constant
 * initialiser: the opening part. */
static void open_compound(Emitter *E, const Type *sty) {
    if (!E->const_ctx) strbuf_printf(E->out, "((%s)", sty_c(E, sty));
}
static void close_compound(Emitter *E) {
    if (!E->const_ctx) strbuf_push(E->out, ')');
}

/* The C type of a slice's / str's .ptr. */
static const char *slice_ptr_c(Emitter *E, const Type *sty) {
    const Type *u = type_unqual(sty);
    if (u && u->kind == TY_STR) return "const uint8_t *";
    if (!u || u->kind != TY_SLICE) {
        ice(E, span_none(), "slice value of a non-slice type");
        return "void *";
    }
    return sty_c(E, type_ptr(E->c, u->elem));
}

/* Is e, in a constant initialiser, all-zero bits (so it can be left out)? */
static bool const_zero(const LExpr *e) {
    switch (e->kind) {
    case LE_ZERO: return true;
    case LE_INT: return e->imm == 0;
    case LE_ARRAY_LIT: return vec_len(e->array_lit.elems) == 0;
    case LE_STRLIT: return e->type == LT_AGG && e->strlit.len == 0 && type_is_array(type_unqual(e->sty));
    default: return false;
    }
}

/* An array literal in a constant initialiser: `{{e1, e2, [5] = e5}}`.
 * Zero elements are left out (a designator names the next one), because
 * gcc's -Wmissing-braces rejects the `{0}` shorthand anywhere but at the
 * top of an initialiser; an all-zero literal is `{0}` (only ever at the
 * top: a parent leaves it out). */
static void emit_const_array(Emitter *E, const LExpr *e) {
    size_t i, written = 0;
    bool skipped = false;
    for (i = 0; i < vec_len(e->array_lit.elems); i++) {
        const LExpr *x = e->array_lit.elems[i];
        if (const_zero(x)) {
            skipped = true;
            continue;
        }
        strbuf_puts(E->out, written == 0 ? "{{" : written % 16 == 0 ? ",\n    " : ", ");
        if (skipped) strbuf_printf(E->out, "[%zu] = ", i);
        skipped = false;
        emit_expr(E, NULL, x);
        written++;
    }
    strbuf_puts(E->out, written ? "}}" : "{0}");
}

/* Is e an array literal all of whose elements are constant zeros? */
static bool zero_row(const LExpr *e) {
    size_t i;
    if (e->kind != LE_ARRAY_LIT) return false;
    for (i = 0; i < vec_len(e->array_lit.elems); i++)
        if (!const_zero(e->array_lit.elems[i])) return false;
    return true;
}

/* Does the array literal e have array literals as elements (a nested
 * array)? (Elements of one literal all have the same type.) */
static bool has_nested_lits(const LExpr *e) {
    size_t i;
    for (i = 0; i < vec_len(e->array_lit.elems); i++)
        if (e->array_lit.elems[i]->kind == LE_ARRAY_LIT) return true;
    return false;
}

/* A global's array-literal initialiser. Nested array literals are written
 * FLAT, as designated initialisers of their innermost rows
 *     { .a[0].a[1] = {{1, 2}}, .a[2].a[0] = {{3}} }
 * so the C text never nests deeper than a row's own braces, however deep
 * the source literal (clang allows 256 nested brackets); the walk uses an
 * explicit stack. A literal of plain elements is just `{{e1, e2}}`. */
static void emit_global_array(Emitter *E, const LExpr *root) {
    typedef struct Item { const LExpr *e; const char *path; } Item;
    Item *stack = NULL;
    Arena *a = &E->c->arena;
    size_t written = 0;
    Item it;
    if (!has_nested_lits(root)) {
        emit_const_array(E, root);
        return;
    }
    it.e = root;
    it.path = "";
    vec_push(a, stack, it);
    while (vec_len(stack)) {
        size_t i;
        it = stack[vec_len(stack) - 1];
        vec_truncate(stack, vec_len(stack) - 1);
        if (it.e->kind == LE_ARRAY_LIT && has_nested_lits(it.e)) {
            /* children in reverse, so they come off the stack in order */
            for (i = vec_len(it.e->array_lit.elems); i > 0; i--) {
                Item ch;
                ch.e = it.e->array_lit.elems[i - 1];
                /* a zero element, or a row of only zero elements, is left
                 * to static zero-initialisation: a designated `{0}` for a
                 * row of structs fails gcc's -Wmissing-braces */
                if (const_zero(ch.e) || zero_row(ch.e)) continue;
                ch.path = arena_printf(a, "%s.a[%zu]", it.path, i - 1);
                vec_push(a, stack, ch);
            }
            continue;
        }
        strbuf_puts(E->out, written == 0 ? "{ " : ",\n    ");
        strbuf_printf(E->out, "%s = ", it.path);
        emit_expr(E, NULL, it.e);
        written++;
    }
    strbuf_puts(E->out, written ? " }" : "{0}");
}

static void emit_m4_expr(Emitter *E, const LFunc *f, const LExpr *e) {
    size_t i;
    switch (e->kind) {
    case LE_ADDR:
        strbuf_puts(E->out, "(&");
        if (e->addr.base == LADDR_LOCAL) strbuf_puts(E->out, local_c_name(E, f, e->addr.id));
        else if (e->addr.base == LADDR_GLOBAL) strbuf_puts(E->out, global_c_name(E, e->addr.id));
        else strbuf_printf(E->out, "a_t%u", (unsigned)e->addr.id);
        strbuf_push(E->out, ')');
        return;
    case LE_ARRAY_ELEMS:
        strbuf_push(E->out, '(');
        emit_expr(E, f, e->un.a);
        strbuf_puts(E->out, "->a)");
        return;
    case LE_PTR_ADD:
        if (imm_zero(e->ptr_add.i)) {
            emit_expr(E, f, e->ptr_add.p);
            return;
        }
        if (e->ptr_add.nullable && !(e->ptr_add.i && e->ptr_add.i->kind == LE_INT)) {
            /* p may be null with i == 0 (an empty slice): add only a
             * nonzero offset (null + 0 is undefined in C) */
            strbuf_puts(E->out, "(ar_nz((uint64_t)(");
            emit_expr(E, f, e->ptr_add.i);
            strbuf_puts(E->out, ")) ? ");
            emit_expr(E, f, e->ptr_add.p);
            strbuf_puts(E->out, e->ptr_add.sub ? " - " : " + ");
            emit_expr(E, f, e->ptr_add.i);
            strbuf_puts(E->out, " : ");
            emit_expr(E, f, e->ptr_add.p);
            strbuf_push(E->out, ')');
            return;
        }
        strbuf_push(E->out, '(');
        emit_expr(E, f, e->ptr_add.p);
        strbuf_puts(E->out, e->ptr_add.sub ? " - " : " + ");
        emit_expr(E, f, e->ptr_add.i);
        strbuf_push(E->out, ')');
        return;
    case LE_LOAD:
        strbuf_puts(E->out, "(*");
        emit_expr(E, f, e->load.p);
        strbuf_push(E->out, ')');
        return;
    case LE_FIELD:
        strbuf_push(E->out, '(');
        emit_expr(E, f, e->field.agg);
        strbuf_puts(E->out, e->field.which == LFIELD_PTR ? ".ptr)" : ".len)");
        return;
    case LE_MAKE_SLICE:
        open_compound(E, e->sty);
        strbuf_printf(E->out, "{(%s)(", slice_ptr_c(E, e->sty));
        emit_expr(E, f, e->make_slice.ptr);
        strbuf_puts(E->out, "), ");
        emit_expr(E, f, e->make_slice.len);
        strbuf_push(E->out, '}');
        close_compound(E);
        return;
    case LE_ZERO:
        if (e->type == LT_AGG) {
            open_compound(E, e->sty);
            if (E->const_ctx) strbuf_puts(E->out, agg_zero(E, e->sty));
            else emit_full_zero(E, e->sty);
            close_compound(E);
        } else if (e->type == LT_PTR) {
            if (E->const_ctx) strbuf_puts(E->out, "0");
            else strbuf_printf(E->out, "((%s)0)", sty_c(E, e->sty));
        } else if (ltype_is_float(e->type)) {
            emit_fimm(E, e->type, 0.0, E->const_ctx);
        } else {
            emit_imm(E, e->type == LT_VOID ? LT_I32 : e->type, 0);
        }
        return;
    case LE_STRLIT: {
        const Type *u = type_unqual(e->sty);
        if (e->type == LT_PTR) {
            strbuf_printf(E->out, "((%s)", sty_c(E, e->sty));
            emit_str_bytes(E, e->strlit.bytes, e->strlit.len);
            strbuf_push(E->out, ')');
        } else if (u && u->kind == TY_ARRAY) {
            open_compound(E, e->sty);
            emit_byte_array_init(E, e->strlit.bytes, e->strlit.len);
            close_compound(E);
        } else {
            open_compound(E, e->sty);
            strbuf_puts(E->out, "{(const uint8_t *)");
            emit_str_bytes(E, e->strlit.bytes, e->strlit.len);
            strbuf_printf(E->out, ", %zuu}", e->strlit.len);
            close_compound(E);
        }
        return;
    }
    case LE_ARRAY_LIT:
        if (E->const_ctx) {
            emit_const_array(E, e);
            return;
        }
        open_compound(E, e->sty);
        if (vec_len(e->array_lit.elems) == 0) {
            emit_full_zero(E, e->sty);
        } else {
            strbuf_puts(E->out, "{{");
            for (i = 0; i < vec_len(e->array_lit.elems); i++) {
                if (i) strbuf_puts(E->out, i % 16 == 0 ? ",\n    " : ", ");
                emit_expr(E, f, e->array_lit.elems[i]);
            }
            strbuf_puts(E->out, "}}");
        }
        close_compound(E);
        return;
    default:
        break;
    }
    ice(E, span_none(), "unexpected expression kind");
    strbuf_puts(E->out, "0");
}

/* LE_CONV with a pointer operand or result (bool excluded: `p != 0`):
 * pointer -> pointer is a C cast; pointer <-> integer goes through
 * uintptr_t (intptr_t for a signed integer), which is exactly the address. */
static void emit_ptr_conv(Emitter *E, const LFunc *f, const LExpr *e) {
    const LExpr *a = e->conv.a;
    LType from = a ? a->type : LT_VOID;
    if (e->type == LT_PTR && from == LT_PTR) {
        strbuf_printf(E->out, "((%s)(", sty_c(E, e->sty));
    } else if (e->type == LT_PTR && ltype_is_int(from)) {
        strbuf_printf(E->out, "((%s)(%s)(", sty_c(E, e->sty), ltype_is_signed(from) ? "intptr_t" : "uintptr_t");
    } else if (from == LT_PTR && ltype_is_int(e->type)) {
        strbuf_printf(E->out, "((%s)(%s)(", ltype_c_name(e->type), ltype_is_signed(e->type) ? "intptr_t" : "uintptr_t");
    } else {
        ice(E, span_none(), "unsupported pointer conversion");
        strbuf_puts(E->out, "0");
        return;
    }
    emit_expr(E, f, a);
    strbuf_puts(E->out, "))");
}

/* A branch condition: a truth test without redundant outer parentheses
 * (clang's -Wparentheses-equality rejects `if ((a == b))`). */
static void emit_cond(Emitter *E, const LFunc *f, const LExpr *e) {
    size_t start = E->out->len, end, i;
    int depth = 0;
    emit_truth(E, f, e);
    end = E->out->len;
    if (end - start < 2 || E->out->data[start] != '(' || E->out->data[end - 1] != ')') return;
    /* strip only if the first '(' closes at the very end */
    for (i = start; i < end; i++) {
        if (E->out->data[i] == '(') depth++;
        else if (E->out->data[i] == ')' && --depth == 0 && i != end - 1) return;
    }
    memmove(E->out->data + start, E->out->data + start + 1, end - start - 2);
    E->out->len = end - 2;
    E->out->data[E->out->len] = '\0';
}

/* Start of a print call: `ar_print_<what>(` on stdout,
 * `ar_write_<what>(AR_STREAM_STDERR, ` on stderr. */
static void print_call(Emitter *E, LPrintStream stream, const char *what) {
    if (stream == LPRINT_STDERR) strbuf_printf(E->out, "    ar_write_%s(AR_STREAM_STDERR, ", what);
    else strbuf_printf(E->out, "    ar_print_%s(", what);
}

static void emit_print_str(Emitter *E, const LStmt *s) {
    const char *b = s->print_str.bytes ? s->print_str.bytes : "";
    size_t len = s->print_str.len, off = 0;
    do {
        size_t n = len - off > EMIT_MAX_STRING_CHUNK ? EMIT_MAX_STRING_CHUNK : len - off;
        print_call(E, s->print_str.stream, "str");
        strbuf_push(E->out, '"');
        strbuf_append_escaped(E->out, b + off, n, ESC_C);
        strbuf_printf(E->out, "\", %zu);\n", n);
        off += n;
    } while (off < len);
}

/* Does reading this aggregate value access a volatile object (a volatile
 * variable or a load through a pointer to volatile)? Its address is then a
 * pointer to volatile, which only the _v byte helpers accept. */
static bool lexpr_reads_volatile(Emitter *E, const LFunc *f, const LExpr *e) {
    switch (e->kind) {
    case LE_LOCAL: return f && e->local < vec_len(f->locals) && (f->locals[e->local].quals & TQ_VOLATILE);
    case LE_GLOBAL: return e->global < vec_len(E->p->globals) && (E->p->globals[e->global].quals & TQ_VOLATILE);
    case LE_LOAD: return e->load.volatile_;
    default: return false;
    }
}

/* `dst = value` for a deeply nested array: a byte copy from the value's
 * address (every aggregate value emit_expr writes is an lvalue: a
 * variable, a temp, *p, a compound literal or a zero object). A volatile
 * object on either side keeps its qualifier (ar_copy_bytes_v /
 * ar_zero_bytes_v: every byte a volatile access). */
static void emit_deep_copy(Emitter *E, const LFunc *f, const char *dst, bool dst_volatile, const LExpr *value) {
    if (value->kind == LE_ZERO || (value->kind == LE_ARRAY_LIT && vec_len(value->array_lit.elems) == 0)) {
        strbuf_printf(E->out, "    ar_zero_bytes%s(&%s, sizeof(%s));\n", dst_volatile ? "_v" : "", dst,
                      sty_c(E, value->sty));
        return;
    }
    strbuf_printf(E->out, "    ar_copy_bytes%s(&%s, &",
                  dst_volatile || lexpr_reads_volatile(E, f, value) ? "_v" : "", dst);
    emit_expr(E, f, value);
    strbuf_printf(E->out, ", sizeof(%s));\n", sty_c(E, value->sty));
}

/* ---- large aggregates initialised in place ---------------------------------
 * `dst = ((T){...})` and `dst = ((T){0})` make the C compiler build the
 * compound literal as a second object of T's size (at -O0 a stack slot of
 * its own per literal), so a local array declaration cost twice its size in
 * stack. An aggregate larger than EMIT_INPLACE_MIN_BYTES is therefore
 * assigned from @PLAIN ZERO, a string literal or a brace literal in place:
 *     { <T0> a_e0 = <e0>; ...          non-constant leaves, left to right
 *       ar_zero_bytes(&dst, sizeof(T));
 *       dst.a[i].a[j] = <leaf>; ... }  nonzero leaves (a_e<k> or constants)
 * The leaves are evaluated before dst is touched, so a literal that reads
 * dst (`a = {a[1], a[0]}`) still sees the old value. A brace literal with
 * an array-typed leaf that is not itself a literal keeps the compound
 * literal (it would need a temp of its own size anyway). */
#define EMIT_INPLACE_MIN_BYTES 256u

/* Can every leaf of this literal be stored in place? (depth-bounded: the
 * literal's nesting is its type's, below DEEP_ARRAY_NESTING) */
static bool inplace_ok(const LExpr *e, unsigned depth) {
    size_t i;
    if (depth >= DEEP_ARRAY_NESTING) return false;
    for (i = 0; i < vec_len(e->array_lit.elems); i++) {
        const LExpr *x = e->array_lit.elems[i];
        if (const_zero(x) || x->kind == LE_STRLIT) continue;
        if (x->kind == LE_ARRAY_LIT) {
            if (!inplace_ok(x, depth + 1)) return false;
        } else if (type_is_array(type_unqual(x->sty))) {
            return false;
        }
    }
    return true;
}

static bool inplace_const_leaf(const LExpr *x) {
    return x->kind == LE_INT || x->kind == LE_FLOAT || x->kind == LE_STRLIT || x->kind == LE_ADDR ||
           x->kind == LE_ZERO;
}

/* Phase 1: the non-constant leaves into a_e<k>, left to right. */
static void inplace_eval(Emitter *E, const LFunc *f, const LExpr *e, unsigned *k) {
    size_t i;
    for (i = 0; i < vec_len(e->array_lit.elems); i++) {
        const LExpr *x = e->array_lit.elems[i];
        if (x->kind == LE_ARRAY_LIT) {
            inplace_eval(E, f, x, k);
        } else if (!inplace_const_leaf(x)) {
            strbuf_printf(E->out, "    %s a_e%u = ", val_c(E, x->type, x->sty), *k);
            emit_expr(E, f, x);
            strbuf_puts(E->out, ";\n");
            (*k)++;
        }
    }
}

/* Phase 2: `path.a[i] = leaf` for every nonzero leaf (a [N]u8 string
 * literal: its bytes copied). */
static void inplace_store(Emitter *E, const LFunc *f, const LExpr *e, const char *path, bool vol, unsigned *k) {
    size_t i;
    for (i = 0; i < vec_len(e->array_lit.elems); i++) {
        const LExpr *x = e->array_lit.elems[i];
        const char *sub = arena_printf(&E->c->arena, "%s.a[%zu]", path, i);
        if (x->kind == LE_ARRAY_LIT) {
            inplace_store(E, f, x, sub, vol, k);
        } else if (!inplace_const_leaf(x)) {
            strbuf_printf(E->out, "    %s = a_e%u;\n", sub, *k);
            (*k)++;
        } else if (const_zero(x)) {
            continue;
        } else if (x->kind == LE_STRLIT && x->type == LT_AGG && type_is_array(type_unqual(x->sty))) {
            strbuf_printf(E->out, "    ar_copy_bytes%s(%s.a, ", vol ? "_v" : "", sub);
            emit_str_bytes(E, x->strlit.bytes, x->strlit.len);
            strbuf_printf(E->out, ", %zuu);\n", x->strlit.len);
        } else {
            strbuf_printf(E->out, "    %s = ", sub);
            emit_expr(E, f, x);
            strbuf_puts(E->out, ";\n");
        }
    }
}

/* Is `dst = value` a large aggregate initialised in place? */
static bool inplace_value(const LExpr *v) {
    const Type *u;
    if (!v || v->type != LT_AGG) return false;
    u = type_unqual(v->sty);
    if (!type_is_array(u) || u->size <= EMIT_INPLACE_MIN_BYTES) return false;
    if (v->kind == LE_ZERO || v->kind == LE_STRLIT) return true;
    return v->kind == LE_ARRAY_LIT && inplace_ok(v, 0);
}

/* `dst = value` for an inplace_value (dst: an lvalue's C text). */
static void emit_inplace(Emitter *E, const LFunc *f, const char *dst, bool vol, const LExpr *value) {
    unsigned k = 0;
    const char *T = sty_c(E, value->sty);
    strbuf_puts(E->out, "    {\n");
    if (value->kind == LE_ARRAY_LIT) inplace_eval(E, f, value, &k);
    strbuf_printf(E->out, "    ar_zero_bytes%s(&%s, sizeof(%s));\n", vol ? "_v" : "", dst, T);
    if (value->kind == LE_STRLIT && value->strlit.len) {
        strbuf_printf(E->out, "    ar_copy_bytes%s(%s.a, ", vol ? "_v" : "", dst);
        emit_str_bytes(E, value->strlit.bytes, value->strlit.len);
        strbuf_printf(E->out, ", %zuu);\n", value->strlit.len);
    } else if (value->kind == LE_ARRAY_LIT) {
        k = 0;
        inplace_store(E, f, value, dst, vol, &k);
    }
    strbuf_puts(E->out, "    }\n");
}

/* `dst = value` for an aggregate needing more than a C assignment (a deep
 * array or an inplace_value): emitted, true; else false. */
static bool emit_agg_set(Emitter *E, const LFunc *f, const char *dst, bool vol, const LExpr *value) {
    if (!value) return false;
    if (deep_array(value->type, value->sty)) {
        emit_deep_copy(E, f, dst, vol, value);
        return true;
    }
    if (inplace_value(value)) {
        emit_inplace(E, f, dst, vol, value);
        return true;
    }
    return false;
}

/* LS_CHECK: an ar_chk_* call with the operator's position (§7). Indexes and
 * bounds travel as 64-bit values plus their signedness, so a negative index
 * fails the unsigned comparison and prints with its sign. */
static void emit_check(Emitter *E, const LFunc *f, const LStmt *s) {
    const LExpr *a = s->check.a;
    switch (s->check.kind) {
    case LCHK_INDEX:
        if (!a || !s->check.c || !ltype_is_int(a->type)) break;
        strbuf_printf(E->out, "    ar_chk_index_%c((%s)", ltype_is_signed(a->type) ? 's' : 'u',
                      ltype_is_signed(a->type) ? "int64_t" : "uint64_t");
        emit_expr(E, f, a);
        strbuf_puts(E->out, ", (size_t)");
        emit_expr(E, f, s->check.c);
        emit_pos_args(E, s->span, s->span);
        strbuf_puts(E->out, ");\n");
        return;
    case LCHK_SLICE:
        if (!a || !s->check.b || !s->check.c || !ltype_is_int(a->type) || !ltype_is_int(s->check.b->type)) break;
        strbuf_puts(E->out, ltype_is_signed(a->type) ? "    ar_chk_slice((uint64_t)(int64_t)" : "    ar_chk_slice((uint64_t)");
        emit_expr(E, f, a);
        strbuf_printf(E->out, ", %d, ", ltype_is_signed(a->type) ? 1 : 0);
        strbuf_puts(E->out, ltype_is_signed(s->check.b->type) ? "(uint64_t)(int64_t)" : "(uint64_t)");
        emit_expr(E, f, s->check.b);
        strbuf_printf(E->out, ", %d, (size_t)", ltype_is_signed(s->check.b->type) ? 1 : 0);
        emit_expr(E, f, s->check.c);
        emit_pos_args(E, s->span, s->span);
        strbuf_puts(E->out, ");\n");
        return;
    case LCHK_NULL:
        if (!a || a->type != LT_PTR) break;
        strbuf_puts(E->out, "    ar_chk_null(");
        emit_expr(E, f, a);
        emit_pos_args(E, s->span, s->span);
        strbuf_puts(E->out, ");\n");
        return;
    }
    ice(E, s->span, "malformed run-time check");
}

static void emit_stmt(Emitter *E, const LFunc *f, const LStmt *s) {
    size_t i;
    line_directive(E, s->span);
    switch (s->kind) {
    case LS_PRINT_STR:
        emit_print_str(E, s);
        return;
    case LS_PRINT_INT: {
        LType t = s->print_int.value ? s->print_int.value->type : LT_I64;
        if (ltype_is_unsigned(t)) {
            print_call(E, s->print_int.stream, "u64");
            strbuf_puts(E->out, "(uint64_t)");
        } else if (ltype_is_signed(t) || t == LT_BOOL) {
            /* bool: 1 / 0 (§4.2) */
            print_call(E, s->print_int.stream, "i64");
            strbuf_puts(E->out, "(int64_t)");
        } else {
            ice(E, s->span, "print_int of a non-integer type");
            return;
        }
        emit_expr(E, f, s->print_int.value);
        strbuf_puts(E->out, ");\n");
        return;
    }
    case LS_PRINT_NEWLINE:
        if (s->print_nl.stream == LPRINT_STDERR) strbuf_puts(E->out, "    ar_write_newline(AR_STREAM_STDERR);\n");
        else strbuf_puts(E->out, "    ar_print_newline();\n");
        return;
    case LS_RETURN:
        if (s->ret.value) {
            strbuf_puts(E->out, "    return ");
            emit_expr(E, f, s->ret.value);
            strbuf_puts(E->out, ";\n");
        } else {
            strbuf_puts(E->out, "    return;\n");
        }
        return;
    case LS_SET_TEMP:
        if (emit_agg_set(E, f, arena_printf(&E->c->arena, "a_t%u", (unsigned)s->set_temp.dst), false,
                         s->set_temp.value))
            return;
        strbuf_printf(E->out, "    a_t%u = ", (unsigned)s->set_temp.dst);
        emit_expr(E, f, s->set_temp.value);
        strbuf_puts(E->out, ";\n");
        return;
    case LS_SET_LOCAL:
        if (s->set_local.value && s->set_local.value->kind == LE_LOCAL &&
            s->set_local.value->local == s->set_local.dst) {
            /* `x = x` (GET TO THE CHOPPER x HERE IS MY INVITATION x) is a
             * no-op that clang's -Wself-assign rejects */
            strbuf_printf(E->out, "    (void)%s;\n", local_c_name(E, f, s->set_local.dst));
            return;
        }
        if (emit_agg_set(E, f, local_c_name(E, f, s->set_local.dst),
                         s->set_local.dst < vec_len(f->locals) && (f->locals[s->set_local.dst].quals & TQ_VOLATILE),
                         s->set_local.value))
            return;
        strbuf_printf(E->out, "    %s = ", local_c_name(E, f, s->set_local.dst));
        emit_expr(E, f, s->set_local.value);
        strbuf_puts(E->out, ";\n");
        return;
    case LS_CALL:
        strbuf_puts(E->out, "    ");
        if (s->call.dst) strbuf_printf(E->out, "a_t%u = ", (unsigned)s->call.dst);
        if (!s->call.callee) {
            ice(E, s->span, "call without a callee");
            strbuf_puts(E->out, "0;\n");
            return;
        }
        strbuf_printf(E->out, "%s(", func_c_name(E, s->call.callee));
        for (i = 0; i < vec_len(s->call.args); i++) {
            if (i) strbuf_puts(E->out, ", ");
            emit_expr(E, f, s->call.args[i]);
        }
        strbuf_puts(E->out, ");\n");
        return;
    case LS_READ_INT:
        if (s->read_int.dst) strbuf_printf(E->out, "    a_t%u = ar_read_int(", (unsigned)s->read_int.dst);
        else strbuf_puts(E->out, "    (void)ar_read_int(");
        strbuf_printf(E->out, "__FILE__, __LINE__, %u);\n", (unsigned)span_pos(E, s->span).col);
        return;
    case LS_LABEL:
        strbuf_printf(E->out, "a_L%u:;\n", (unsigned)s->label);
        return;
    case LS_JUMP:
        strbuf_printf(E->out, "    goto a_L%u;\n", (unsigned)s->label);
        return;
    case LS_BRANCH:
        strbuf_puts(E->out, "    if (");
        emit_cond(E, f, s->branch.cond);
        strbuf_printf(E->out, ") goto a_L%u; else goto a_L%u;\n", (unsigned)s->branch.if_true,
                      (unsigned)s->branch.if_false);
        return;
    case LS_PANIC:
        strbuf_printf(E->out, "    ar_panic(%d, __FILE__, __LINE__, %u, ", s->panic.kind,
                      (unsigned)span_pos(E, s->span).col);
        if (s->panic.msg) {
            strbuf_push(E->out, '"');
            strbuf_append_escaped(E->out, s->panic.msg, intern_len(s->panic.msg), ESC_C);
            strbuf_push(E->out, '"');
        } else {
            strbuf_puts(E->out, "(const char *)0");
        }
        strbuf_puts(E->out, ");\n");
        return;
    case LS_PRINT_FLOAT: {
        LType t = s->print_float.value ? s->print_float.value->type : LT_VOID;
        if (!ltype_is_float(t)) {
            ice(E, s->span, "print_float of a non-float type");
            return;
        }
        /* shortest round-trip (§4.11) */
        print_call(E, s->print_float.stream, ltype_name(t));
        emit_expr(E, f, s->print_float.value);
        strbuf_puts(E->out, ");\n");
        return;
    }
    case LS_SET_GLOBAL:
        if (s->set_global.value && s->set_global.value->kind == LE_GLOBAL &&
            s->set_global.value->global == s->set_global.dst) {
            /* `g = g`: -Wself-assign */
            strbuf_printf(E->out, "    (void)%s;\n", global_c_name(E, s->set_global.dst));
            return;
        }
        if (emit_agg_set(E, f, global_c_name(E, s->set_global.dst),
                         s->set_global.dst < vec_len(E->p->globals) &&
                             (E->p->globals[s->set_global.dst].quals & TQ_VOLATILE),
                         s->set_global.value))
            return;
        strbuf_printf(E->out, "    %s = ", global_c_name(E, s->set_global.dst));
        emit_expr(E, f, s->set_global.value);
        strbuf_puts(E->out, ";\n");
        return;
    case LS_SWITCH: {
        LType t = s->sw.value ? s->sw.value->type : LT_VOID;
        LType ct;
        if (t == LT_BOOL) ct = LT_I32; /* gcc -Wswitch-bool */
        else if (ltype_is_signed(t)) ct = LT_I64;
        else if (ltype_is_unsigned(t)) ct = LT_U64;
        else {
            ice(E, s->span, "switch on a non-integer value");
            return;
        }
        /* every arm is a goto: a `break` here would only leave the C switch */
        strbuf_printf(E->out, "    switch ((%s)", ltype_c_name(ct));
        emit_expr(E, f, s->sw.value);
        strbuf_puts(E->out, ") {\n");
        for (i = 0; i < vec_len(s->sw.cases); i++) {
            strbuf_puts(E->out, "    case ");
            emit_imm(E, ct, s->sw.cases[i].value);
            strbuf_printf(E->out, ": goto a_L%u;\n", (unsigned)s->sw.cases[i].target);
        }
        strbuf_printf(E->out, "    default: goto a_L%u;\n    }\n", (unsigned)s->sw.default_label);
        return;
    }
    case LS_EXIT:
        /* I WON'T BE BACK: flushes stdout and exits; nothing after it runs */
        strbuf_puts(E->out, "    ar_exit(");
        emit_expr(E, f, s->exit_.code);
        strbuf_puts(E->out, ");\n");
        return;
    /* M4 */
    case LS_STORE:
        if (s->store.value && (deep_array(s->store.value->type, s->store.value->sty) || inplace_value(s->store.value))) {
            /* the address once, into a_dp (the in-place form names dst
             * several times) */
            strbuf_printf(E->out, "    {\n    %s a_dp = ", sty_c(E, s->store.ptr->sty));
            emit_expr(E, f, s->store.ptr);
            strbuf_puts(E->out, ";\n");
            emit_agg_set(E, f, "(*a_dp)", s->store.volatile_, s->store.value);
            strbuf_puts(E->out, "    }\n");
            return;
        }
        strbuf_puts(E->out, "    *");
        emit_expr(E, f, s->store.ptr);
        strbuf_puts(E->out, " = ");
        emit_expr(E, f, s->store.value);
        strbuf_puts(E->out, ";\n");
        return;
    case LS_CHECK:
        emit_check(E, f, s);
        return;
    case LS_ALLOC: {
        const char *elem = sty_c(E, s->alloc.elem);
        LType ct = s->alloc.count ? s->alloc.count->type : LT_VOID;
        if (!s->alloc.dst) {
            ice(E, s->span, "allocation without a destination");
            return;
        }
        strbuf_printf(E->out, "    a_t%u = (%s)", (unsigned)s->alloc.dst,
                      val_c(E, f->temp_types[s->alloc.dst], f->temp_stys[s->alloc.dst]));
        if (!s->alloc.count) {
            strbuf_printf(E->out, "ar_alloc(1u, sizeof(%s)", elem);
        } else if (ltype_is_signed(ct)) {
            strbuf_puts(E->out, "ar_alloc_s((int64_t)");
            emit_expr(E, f, s->alloc.count);
            strbuf_printf(E->out, ", sizeof(%s)", elem);
        } else if (ltype_is_unsigned(ct)) {
            strbuf_puts(E->out, "ar_alloc_u((uint64_t)");
            emit_expr(E, f, s->alloc.count);
            strbuf_printf(E->out, ", sizeof(%s)", elem);
        } else {
            ice(E, s->span, "allocation count is not an integer");
            strbuf_puts(E->out, "ar_alloc(1u, 1u");
        }
        emit_pos_args(E, s->span, s->span);
        strbuf_puts(E->out, ");\n");
        return;
    }
    case LS_FREE:
        strbuf_puts(E->out, "    ar_free((void *)");
        emit_expr(E, f, s->free_.ptr);
        strbuf_puts(E->out, ");\n");
        return;
    case LS_PRINT_PTR:
        strbuf_printf(E->out, "    ar_write_ptr(%s, ",
                      s->print_ptr.stream == LPRINT_STDERR ? "AR_STREAM_STDERR" : "AR_STREAM_STDOUT");
        emit_expr(E, f, s->print_ptr.value);
        strbuf_puts(E->out, ");\n");
        return;
    case LS_PRINT_BYTES:
        /* the value is evaluated once (it may be a load) */
        strbuf_puts(E->out, "    { ar_str a_sv = ");
        emit_expr(E, f, s->print_bytes.value);
        strbuf_printf(E->out, "; ar_write_bytes(%s, a_sv.ptr, a_sv.len); }\n",
                      s->print_bytes.stream == LPRINT_STDERR ? "AR_STREAM_STDERR" : "AR_STREAM_STDOUT");
        return;
    }
}

static void emit_signature(Emitter *E, const LFunc *f) {
    size_t i;
    strbuf_printf(E->out, "static AR_UNUSED %s %s(", val_c(E, f->ret, f->ret_sty), func_c_name(E, f));
    if (f->nparams == 0) {
        strbuf_puts(E->out, "void");
    } else {
        for (i = 0; i < f->nparams && i < vec_len(f->locals); i++) {
            const LVar *v = &f->locals[i];
            if (i) strbuf_puts(E->out, ", ");
            strbuf_printf(E->out, "%s %s", obj_type(E, v->quals, v->type, v->sty),
                          local_c_name(E, f, (LLocalId)i));
        }
    }
    strbuf_push(E->out, ')');
}

/* The zero initialiser of a declared object: `0`, or `{0}` for a struct. */
static const char *zero_init(Emitter *E, LType t, const Type *sty) { return t == LT_AGG ? agg_zero(E, sty) : "0"; }

/* Does any global's initialiser take the address of a global? (Then every
 * global is declared before any is defined.) */
static bool globals_take_addresses(const LProgram *p, Arena *a) {
    const LExpr **stack = NULL;
    size_t i, k;
    for (i = 0; i < vec_len(p->globals); i++) {
        if (p->globals[i].init) vec_push(a, stack, p->globals[i].init);
        while (vec_len(stack)) {
            const LExpr *e = stack[vec_len(stack) - 1];
            vec_truncate(stack, vec_len(stack) - 1);
            switch (e->kind) {
            case LE_ADDR: if (e->addr.base == LADDR_GLOBAL) return true; break;
            case LE_ARRAY_ELEMS: vec_push(a, stack, e->un.a); break;
            case LE_PTR_ADD: vec_push(a, stack, e->ptr_add.p); break;
            case LE_CONV: if (e->conv.a) vec_push(a, stack, e->conv.a); break;
            case LE_MAKE_SLICE: vec_push(a, stack, e->make_slice.ptr); break;
            case LE_ARRAY_LIT:
                for (k = 0; k < vec_len(e->array_lit.elems); k++) vec_push(a, stack, e->array_lit.elems[k]);
                break;
            default: break;
            }
        }
    }
    return false;
}

/* M3: one C object per global (constants are folded at every use and never
 * referenced, so they are not emitted). The initialiser is a constant. */
static void emit_globals(Emitter *E) {
    size_t i;
    if (globals_take_addresses(E->p, &E->c->arena)) {
        /* M4: `&g` in an initialiser may name a later global */
        for (i = 0; i < vec_len(E->p->globals); i++) {
            const LGlobal *g = &E->p->globals[i];
            if (g->is_const) continue;
            strbuf_printf(E->out, "static AR_UNUSED %s %s;\n", obj_type(E, g->quals, g->type, g->sty),
                          global_c_name(E, (LGlobalId)i));
        }
    }
    for (i = 0; i < vec_len(E->p->globals); i++) {
        const LGlobal *g = &E->p->globals[i];
        if (g->is_const) continue;
        line_directive(E, g->span);
        if (g->type == LT_AGG && (!g->init || g->init->kind == LE_ZERO)) {
            /* M4: static storage starts zeroed; no `{0}` (see agg_zero) */
            strbuf_printf(E->out, "static AR_UNUSED %s %s;\n", obj_type(E, g->quals, g->type, g->sty),
                          global_c_name(E, (LGlobalId)i));
            continue;
        }
        strbuf_printf(E->out, "static AR_UNUSED %s %s = ", obj_type(E, g->quals, g->type, g->sty),
                      global_c_name(E, (LGlobalId)i));
        if (!g->init) strbuf_puts(E->out, "0");
        else if (g->init->kind == LE_FLOAT && ltype_is_float(g->type)) emit_fimm(E, g->type, g->init->fimm, true);
        else if (g->init->kind == LE_INT && !ltype_is_float(g->type)) emit_imm(E, g->type, g->init->imm);
        else if (g->type == LT_PTR || g->type == LT_AGG) {
            /* M4: a constant tree (lir.h "globals") */
            E->const_ctx = true;
            if (g->init->kind == LE_ARRAY_LIT) emit_global_array(E, g->init);
            else emit_expr(E, NULL, g->init);
            E->const_ctx = false;
        } else {
            ice(E, g->span, "global initialiser is not a constant of the global's type");
            strbuf_puts(E->out, "0");
        }
        strbuf_puts(E->out, ";\n");
    }
    if (vec_len(E->p->globals)) strbuf_push(E->out, '\n');
}

static void emit_func(Emitter *E, const LFunc *f) {
    size_t i;
    line_directive(E, f->span);
    emit_signature(E, f);
    strbuf_puts(E->out, " {\n");
    for (i = f->nparams; i < vec_len(f->locals); i++) {
        const LVar *v = &f->locals[i];
        if (deep_array(v->type, v->sty)) /* zeroed below */
            strbuf_printf(E->out, "    %s %s;\n", obj_type(E, v->quals, v->type, v->sty),
                          local_c_name(E, f, (LLocalId)i));
        else
            strbuf_printf(E->out, "    %s %s = %s;\n", obj_type(E, v->quals, v->type, v->sty),
                          local_c_name(E, f, (LLocalId)i), zero_init(E, v->type, v->sty));
    }
    for (i = 1; i < vec_len(f->temp_types); i++) {
        const Type *ts = i < vec_len(f->temp_stys) ? f->temp_stys[i] : NULL;
        if (deep_array(f->temp_types[i], ts))
            strbuf_printf(E->out, "    %s a_t%u;\n", val_c(E, f->temp_types[i], ts), (unsigned)i);
        else
            strbuf_printf(E->out, "    %s a_t%u = %s;\n", val_c(E, f->temp_types[i], ts), (unsigned)i,
                          zero_init(E, f->temp_types[i], ts));
    }
    /* `(void)&x` for a volatile object: `(void)x` would be a volatile read
     * the program never asked for (of a deep array before it is zeroed) */
    for (i = 0; i < vec_len(f->locals); i++)
        strbuf_printf(E->out, "    (void)%s%s;\n", f->locals[i].quals & TQ_VOLATILE ? "&" : "",
                      local_c_name(E, f, (LLocalId)i));
    for (i = 1; i < vec_len(f->temp_types); i++) strbuf_printf(E->out, "    (void)a_t%u;\n", (unsigned)i);
    /* deeply nested arrays start zeroed too, byte by byte */
    for (i = f->nparams; i < vec_len(f->locals); i++)
        if (deep_array(f->locals[i].type, f->locals[i].sty))
            strbuf_printf(E->out, "    ar_zero_bytes%s(&%s, sizeof %s);\n",
                          f->locals[i].quals & TQ_VOLATILE ? "_v" : "", local_c_name(E, f, (LLocalId)i),
                          local_c_name(E, f, (LLocalId)i));
    for (i = 1; i < vec_len(f->temp_types); i++)
        if (deep_array(f->temp_types[i], i < vec_len(f->temp_stys) ? f->temp_stys[i] : NULL))
            strbuf_printf(E->out, "    ar_zero_bytes(&a_t%u, sizeof a_t%u);\n", (unsigned)i, (unsigned)i);
    for (i = 0; i < vec_len(f->body); i++) emit_stmt(E, f, f->body[i]);
    strbuf_puts(E->out, "}\n\n");
}

/* Source path for the header comment: printable ASCII only, and nothing
 * that could end the comment or form a trigraph. */
static void comment_safe(StrBuf *sb, const char *s) {
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        bool ok = ch >= 0x20 && ch < 0x7f && ch != '*' && ch != '?' && ch != '\\';
        strbuf_push(sb, ok ? (char)ch : '_');
    }
}

bool emit_c_program_with_api(Compiler *c, const LProgram *p, const char *api_text, size_t api_len, StrBuf *out) {
    Emitter E;
    StrBuf lit, body, strtab;
    size_t i;
    const char *path = p->src && p->src->path ? p->src->path : "<input>";

    memset(&E, 0, sizeof E);
    E.c = c;
    E.p = p;
    E.out = out;
    E.ok = true;
    map_init(&E.ctypes, &c->arena);
    strbuf_init(&body, &c->arena);
    strbuf_init(&strtab, &c->arena);
    E.strtab = &strtab;
    strbuf_init(&lit, &c->arena);
    strbuf_append_escaped(&lit, path, strlen(path), ESC_C);
    E.file_lit = strbuf_cstr(&lit);

    strbuf_puts(out, "/* Generated by arnoldc " ARNOLDC_VERSION " from ");
    comment_safe(out, path);
    strbuf_puts(out, ". Do not edit. */\n\n");

    strbuf_append(out, api_text, api_len);
    if (api_len == 0 || api_text[api_len - 1] != '\n') strbuf_push(out, '\n');
    strbuf_puts(out, "\n/* ---- program ---- */\n\n");
    /* A method that always calls itself is a valid program (it ends with
     * the runtime's stack-overflow panic, like 1.x's StackOverflowError),
     * so the C compiler's -Winfinite-recursion must not reject it under
     * -Werror (§9 item 8). Only compilers known to have the warning are
     * told about it, so the pragma itself never warns. */
    /* Likewise a comparison that is always true or false for its type
     * (`u8 x LET OFF SOME STEAM BENNET 255`, `x YOU HIT LIKE A VEGETARIAN 0`
     * on an unsigned x) is valid ArnoldC, so -Wtype-limits (gcc -Wextra) and
     * clang's tautological-compare family must not reject it either. */
    /* M3: no FP contraction (a * b + c must round twice, as written; clang
     * contracts within an expression by default, gcc does not under
     * -std=c11 and rejects the pragma with -Wunknown-pragmas). */
    /* M4: a program whose --unchecked accesses are out of bounds, or that
     * returns the address of its own local (W0509), is valid ArnoldC with
     * undefined behaviour at run time, as in C: gcc's flow-based
     * -Warray-bounds / -Wstringop-*, clang's -Warray-bounds (an unchecked
     * p[i] or p + i with a huge constant i on a pointer is never checked)
     * and both compilers' returned-local warnings must not turn it into a
     * compile error either. */
    strbuf_puts(out, "#if defined(__clang__)\n"
                     "#pragma STDC FP_CONTRACT OFF\n"
                     "#pragma clang diagnostic ignored \"-Winfinite-recursion\"\n"
                     "#pragma clang diagnostic ignored \"-Wtautological-compare\"\n"
                     "#pragma clang diagnostic ignored \"-Wreturn-stack-address\"\n"
                     "#pragma clang diagnostic ignored \"-Warray-bounds\"\n"
                     "#elif defined(__GNUC__)\n"
                     "#pragma GCC diagnostic ignored \"-Wtype-limits\"\n"
                     "#pragma GCC diagnostic ignored \"-Warray-bounds\"\n"
                     "#pragma GCC diagnostic ignored \"-Wreturn-local-addr\"\n"
                     "#if __GNUC__ >= 7\n"
                     "#pragma GCC diagnostic ignored \"-Wstringop-overflow\"\n"
                     "#endif\n"
                     "#if __GNUC__ >= 11\n"
                     "#pragma GCC diagnostic ignored \"-Wstringop-overread\"\n"
                     "#endif\n"
                     "#if __GNUC__ >= 12\n"
                     "#pragma GCC diagnostic ignored \"-Winfinite-recursion\"\n"
                     "#pragma GCC diagnostic ignored \"-Wdangling-pointer\"\n"
                     "#endif\n"
                     "#endif\n\n");

    /* M4: the typedefs; then globals and functions are written to `body`
     * first, so the long string literals they use (a_s<k>) can be declared
     * before them */
    emit_types_section(c, p, out);
    E.out = &body;
    emit_globals(&E);
    for (i = 0; i < vec_len(p->funcs); i++) {
        emit_signature(&E, p->funcs[i]);
        strbuf_puts(&body, ";\n");
    }
    if (vec_len(p->funcs)) strbuf_push(&body, '\n');
    for (i = 0; i < vec_len(p->funcs); i++) emit_func(&E, p->funcs[i]);
    E.out = out;
    if (strtab.len) {
        strbuf_append(out, strtab.data, strtab.len);
        strbuf_push(out, '\n');
    }
    strbuf_append(out, body.data, body.len);

    if (p->main) line_directive(&E, p->main->span);
    else if (p->legacy_entry) line_directive(&E, p->legacy_entry->span);
    strbuf_puts(out, "int main(int argc, char **argv) {\n");
    strbuf_puts(out, "    ar_rt_init(argc, argv);\n");
    if (p->load_failure) {
        /* --std=t1: the 1.x JVM could not load or start this program */
        if (!span_is_none(p->load_failure_span)) line_directive(&E, p->load_failure_span);
        strbuf_printf(out, "    ar_panic(AR_PANIC_LEGACY_LOAD, __FILE__, __LINE__, %u, \"",
                      (unsigned)span_pos(&E, p->load_failure_span).col);
        strbuf_append_escaped(out, p->load_failure, intern_len(p->load_failure), ESC_C);
        strbuf_puts(out, "\");\n");
    } else if (p->main && p->main->ret == LT_I32) {
        /* IT'S SHOWTIME / GIVE THESE PEOPLE AIR i32: the exit status */
        strbuf_printf(out, "    return %s(%s);\n}\n", MANGLE_MAIN_FUNC, p->main->nparams ? "ar_args()" : "");
        return E.ok;
    } else if (p->main) {
        /* M4: `args: []str` is the runtime's argument slice */
        strbuf_printf(out, "    %s(%s);\n", MANGLE_MAIN_FUNC, p->main->nparams ? "ar_args()" : "");
    } else if (p->legacy_entry) {
        /* no IT'S SHOWTIME: the method `main` is the entry point (1.x) */
        strbuf_printf(out, "    (void)%s(", func_c_name(&E, p->legacy_entry));
        for (i = 0; i < p->legacy_entry->nparams; i++) strbuf_puts(out, i ? ", 0" : "0");
        strbuf_puts(out, ");\n");
    }
    strbuf_puts(out, "    return 0;\n}\n");
    return E.ok;
}

bool emit_c_program(Compiler *c, const LProgram *p, StrBuf *out) {
    const EmbeddedFile *api = embedded_find("runtime/arnold_rt_api.h");
    if (!api) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0699, span_none(),
                                    "runtime header `runtime/arnold_rt_api.h` is not embedded in the compiler");
        diag_help(&c->diag, d, "rebuild arnoldc with `make`");
        return false;
    }
    return emit_c_program_with_api(c, p, api->data, api->len, out);
}
