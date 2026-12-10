/* consteval.c - constant folding of typed expressions (§3.2 sema/consteval.c,
 * §4.2 "untyped constants", sema.h S2) and W0311.
 *
 * M2 scope: runtime expressions whose operands are all known (literals,
 * @min/@max, casts and conversions of known values). Const contexts
 * (ICE TO SEE YOU, array sizes, case labels) join in M3/M4 and will reuse
 * the exact arithmetic below.
 *
 * Folding computes EXACTLY what the generated code computes (lir.h "width",
 * arnold_rt_api.h helpers): + - * wrap at the operand type; / and % truncate
 * toward zero, % takes the dividend's sign, MIN / -1 == MIN, MIN % -1 == 0;
 * a shift count is masked to the width (as uint64_t, so a negative count of
 * a signed type is masked after conversion modulo 2^64) and >> on signed
 * types is arithmetic; ~ is bitwise; comparisons and logical operators give
 * bool 0/1. Division or modulo by a constant zero is not folded (it panics
 * at run time, S2).
 *
 * W0311 ("constant expression wraps around at run time", §4.2 rule 3): an
 * operation on known operands whose exact mathematical result differs from
 * the folded value: + - * / (MIN / -1) and unary minus whose exact result
 * does not fit the type, a left shift whose result does not fit or whose
 * count is outside [0, width), a right shift whose count is outside
 * [0, width) (and whose masked result differs from the exact 0 / -1). ~,
 * comparisons, logical operators, casts and implicit (widening) conversions
 * never wrap. Reported at the innermost such operation, once per folded
 * root. A shift whose count is outside [0, width) gets its own wording
 * (the count is masked; the exact value is not what happens), and it is
 * reported whether or not the shifted operand is known: `s << 9` with
 * s: u8 shifts by 1 at run time, a constant fact about the program
 * (binary operators, compound `<<=` / `>>=` and chain steps alike;
 * sema_check_shift_count). Chains into
 * an `int` are folded only within their operands (legacy semantics, decision
 * (d): a wrapping 1.x chain compiles silently, exactly as on the JVM); a
 * chain into any other type is folded step by step and its first wrapping
 * step gets W0311 (fold_chain).
 */
#include <inttypes.h>
#include <stdio.h>

#include "front/operators.h"
#include "sema/sema_internal.h"
#include "util/vec.h"

/* ---- exact arithmetic -------------------------------------------------------- */

static Exact ex_make(uint64_t mag, bool neg) {
    Exact e;
    e.mag = mag;
    e.neg = neg && mag != 0;
    e.huge = false;
    return e;
}

static Exact ex_huge(bool neg) {
    Exact e;
    e.mag = 0;
    e.neg = neg;
    e.huge = true;
    return e;
}

Exact exact_of_bits(const Type *t, uint64_t bits) {
    if (type_is_signed(t) && (bits >> 63)) return ex_make((uint64_t)0 - bits, true);
    return ex_make(bits, false);
}

Exact exact_of_const(IntConst v) { return ex_make(v.mag, v.neg); }

Exact exact_add(Exact a, Exact b) {
    if (a.huge || b.huge) return ex_huge(a.huge ? a.neg : b.neg);
    if (a.neg == b.neg) {
        uint64_t m = a.mag + b.mag;
        if (m < a.mag) return ex_huge(a.neg);
        return ex_make(m, a.neg);
    }
    if (a.mag >= b.mag) return ex_make(a.mag - b.mag, a.neg);
    return ex_make(b.mag - a.mag, b.neg);
}

Exact exact_neg(Exact a) {
    a.neg = !a.neg;
    if (!a.huge && a.mag == 0) a.neg = false;
    return a;
}

Exact exact_sub(Exact a, Exact b) { return exact_add(a, exact_neg(b)); }

Exact exact_mul(Exact a, Exact b) {
    bool neg = a.neg != b.neg;
    if ((!a.huge && a.mag == 0) || (!b.huge && b.mag == 0)) return ex_make(0, false);
    if (a.huge || b.huge) return ex_huge(neg);
    if (b.mag > UINT64_MAX / a.mag) return ex_huge(neg);
    return ex_make(a.mag * b.mag, neg);
}

Exact exact_div(Exact a, Exact b) {
    if (a.huge || b.huge || b.mag == 0) return ex_huge(a.neg != b.neg);
    return ex_make(a.mag / b.mag, a.neg != b.neg);
}

Exact exact_mod(Exact a, Exact b) {
    if (a.huge || b.huge || b.mag == 0) return ex_huge(a.neg);
    return ex_make(a.mag % b.mag, a.neg);
}

Exact exact_shl(Exact a, uint64_t n) {
    if (!a.huge && a.mag == 0) return a;
    if (a.huge || n >= 64 || a.mag > (UINT64_MAX >> n)) return ex_huge(a.neg);
    return ex_make(a.mag << n, a.neg);
}

int exact_cmp(Exact a, Exact b) {
    if (a.neg != b.neg) return a.neg ? -1 : 1;
    if (a.huge || b.huge) {
        int sa = a.huge ? 1 : 0, sb = b.huge ? 1 : 0;
        int r = sa == sb ? 0 : (sa > sb ? 1 : -1);
        return a.neg ? -r : r;
    }
    if (a.mag == b.mag) return 0;
    if (a.neg) return a.mag > b.mag ? -1 : 1;
    return a.mag > b.mag ? 1 : -1;
}

bool exact_fits(Exact v, const Type *t) {
    if (v.huge) return false;
    return intconst_fits(intconst_make(v.mag, v.neg), t);
}

const char *exact_str(Arena *a, Exact v) {
    if (v.huge) return v.neg ? "a negative value beyond 64 bits" : "a value beyond 64 bits";
    return arena_printf(a, "%s%" PRIu64, v.neg ? "-" : "", v.mag);
}

const char *bits_str(Arena *a, const Type *t, uint64_t bits) { return exact_str(a, exact_of_bits(t, bits)); }

/* ---- one operation ------------------------------------------------------------- */

uint64_t fold_conv(const Type *from, uint64_t bits, const Type *to) {
    (void)from;
    if (type_is_bool(to)) return bits != 0;
    /* bits are already sign- or zero-extended per `from` (bool: 0/1), so
     * truncating and re-extending at `to` is C's conversion (modulo 2^N). */
    return type_wrap_bits(to, bits);
}

bool fold_unary(UnaryOp op, const Type *t, uint64_t a, uint64_t *out, bool *wraps, Exact *exact) {
    Exact ex = exact_of_bits(t, a);
    *wraps = false;
    switch (op) {
    case UN_NEG:
        *out = type_wrap_bits(t, (uint64_t)0 - a);
        *exact = exact_neg(ex);
        *wraps = !exact_fits(*exact, t);
        return true;
    case UN_BITNOT:
        *out = type_wrap_bits(t, ~a);
        *exact = exact_of_bits(t, *out);
        return true;
    case UN_NOT:
        *out = a == 0;
        *exact = ex_make(*out, false);
        return true;
    case UN_NONE:
    case UN_ADDR:
    case UN_DEREF:
    case UN_COUNT_:
        break;
    }
    return false;
}

/* Arithmetic right shift of the sign-extended bits by n < 64. */
static uint64_t sar64(uint64_t bits, unsigned n) {
    if (bits >> 63) return ~(~bits >> n);
    return bits >> n;
}

bool fold_binary(BinOp op, const Type *lt, uint64_t a, const Type *rt, uint64_t b, const Type *res, uint64_t *out,
                 bool *wraps, Exact *exact) {
    Exact ea = exact_of_bits(lt, a), eb = exact_of_bits(rt, b), r;
    unsigned w = type_bits(lt);
    *wraps = false;
    switch (op) {
    case BIN_ADD:
    case BIN_SUB:
    case BIN_MUL:
        r = op == BIN_ADD ? exact_add(ea, eb) : op == BIN_SUB ? exact_sub(ea, eb) : exact_mul(ea, eb);
        *out = type_wrap_bits(res, op == BIN_ADD ? a + b : op == BIN_SUB ? a - b : a * b);
        *exact = r;
        *wraps = !exact_fits(r, res);
        return true;
    case BIN_DIV:
    case BIN_MOD:
        if (eb.mag == 0) return false; /* panics at run time */
        r = op == BIN_DIV ? exact_div(ea, eb) : exact_mod(ea, eb);
        *out = intconst_bits(intconst_make(r.mag, r.neg), res); /* MIN / -1 wraps to MIN */
        *exact = r;
        *wraps = !exact_fits(r, res);
        return true;
    case BIN_SHL:
    case BIN_SHR: {
        unsigned n = w ? (unsigned)(b & (uint64_t)(w - 1)) : 0; /* the count as uint64_t, masked */
        bool in_range = !eb.neg && !eb.huge && eb.mag < w;
        if (op == BIN_SHL) {
            *out = type_wrap_bits(res, a << n);
            r = in_range ? exact_shl(ea, eb.mag) : (ea.mag == 0 ? ea : ex_huge(ea.neg));
            *exact = r;
            *wraps = in_range ? !exact_fits(r, res) : ea.mag != 0;
        } else {
            *out = type_wrap_bits(res, type_is_signed(lt) ? sar64(a, n) : a >> n);
            if (in_range) {
                *exact = exact_of_bits(res, *out);
            } else {
                /* the mathematical a >> (large count) is 0 or -1 */
                *exact = ex_make(ea.neg ? 1 : 0, ea.neg);
                *wraps = exact_cmp(*exact, exact_of_bits(res, *out)) != 0;
            }
        }
        return true;
    }
    case BIN_BITAND:
    case BIN_BITOR:
    case BIN_BITXOR:
        *out = type_wrap_bits(res, op == BIN_BITAND ? (a & b) : op == BIN_BITOR ? (a | b) : (a ^ b));
        *exact = exact_of_bits(res, *out);
        return true;
    case BIN_EQ:
    case BIN_NE:
    case BIN_LT:
    case BIN_LE:
    case BIN_GT:
    case BIN_GE: {
        int c = exact_cmp(ea, eb);
        bool v = op == BIN_EQ ? c == 0 : op == BIN_NE ? c != 0 : op == BIN_LT ? c < 0
               : op == BIN_LE ? c <= 0 : op == BIN_GT ? c > 0 : c >= 0;
        *out = v;
        *exact = ex_make(*out, false);
        return true;
    }
    case BIN_LAND:
    case BIN_LOR:
        *out = op == BIN_LAND ? (a != 0 && b != 0) : (a != 0 || b != 0);
        *exact = ex_make(*out, false);
        return true;
    case BIN_NONE:
    case BIN_COUNT_:
        break;
    }
    return false;
}

/* ---- tree folding ------------------------------------------------------------- */

typedef struct Folder {
    Sema *s;
    bool reported; /* W0311 already reported for this root */
} Folder;

static bool concrete(const Type *t) { return type_is_bool(t) || type_is_integer(t); }

static void set_known(Expr *e, uint64_t bits) {
    e->cv.known = true;
    e->cv.bits = type_wrap_bits(e->type, bits);
}

/* The narrowest integer type strictly wider than `t` that holds `exact`
 * (same signedness preferred), or NULL when none exists (64-bit types, or
 * a value beyond 64 bits): the W0311 help suggests computing in it. */
static const Type *wider_holding(const Sema *s, const Type *t, Exact exact) {
    static const TypeKind order[] = {TY_I16, TY_U16, TY_I32, TY_U32, TY_I64, TY_U64};
    const Type *other = NULL;
    size_t i;
    for (i = 0; i < sizeof order / sizeof order[0]; i++) {
        const Type *c = type_scalar(s->tt, order[i]);
        if (type_bits(c) <= type_bits(t) || !exact_fits(exact, c)) continue;
        if (type_is_signed(c) == type_is_signed(t)) return c;
        if (!other) other = c;
    }
    return other;
}

/* What is reported: the operation's source text (`what`), its type, the
 * exact result and the run-time value; for a shift, the count. */
typedef struct WrapSite {
    Span span;
    const char *what;
    const Type *type;
    Exact exact;
    uint64_t runtime;
    bool runtime_known;     /* false: a masked count on an unknown operand */
    BinOp op;               /* BIN_SHL / BIN_SHR: the count fields are set */
    const Type *shifted;    /* the left operand's type */
    const Type *count_type;
    uint64_t count_bits;
} WrapSite;

/* A shift whose count lies outside [0, width) of its left operand: the
 * count is masked, so the result is not a wrapped value of the exact
 * a << n / a >> n (which may not even exist: a negative count). */
static bool masked_shift(const WrapSite *w, uint64_t *count, unsigned *width, bool *count_neg) {
    Exact n;
    unsigned bits;
    if (w->op != BIN_SHL && w->op != BIN_SHR) return false;
    bits = type_bits(w->shifted);
    n = exact_of_bits(w->count_type, w->count_bits);
    if (!n.neg && n.mag < bits) return false;
    *count = n.mag;
    *count_neg = n.neg;
    *width = bits;
    return true;
}

static void report_wrap_site(Folder *f, const WrapSite *w) {
    Sema *s = f->s;
    Arena *a = &s->c->arena;
    DiagEngine *de = &s->c->diag;
    Diagnostic *dg;
    const Type *wider;
    uint64_t count;
    unsigned width;
    bool count_neg;
    if (f->reported) return;
    f->reported = true;
    if (masked_shift(w, &count, &width, &count_neg)) {
        /* W0311 for a masked count: the exact value is not what happens, so
         * it is not named; the count and its masked value are */
        uint64_t masked = (count_neg ? (uint64_t)0 - count : count) & (uint64_t)(width - 1);
        dg = diag_report(de, DIAG_W0311, w->span,
                         "constant shift count %s%" PRIu64 " is outside 0 to %u for `%s`: `%s` shifts by %" PRIu64
                         " instead",
                         count_neg ? "-" : "", count, width - 1, type_name(w->shifted), w->what, masked);
        if (w->runtime_known)
            diag_primary_label(de, dg, "the count is masked to %" PRIu64 " (count & %u): this is %s at run time",
                               masked, width - 1, bits_str(a, w->type, w->runtime));
        else
            diag_primary_label(de, dg, "the count is masked to %" PRIu64 " (count & %u)", masked, width - 1);
        diag_note(de, dg, span_none(), "shift counts are masked to the width of the shifted type (§4.2)");
        diag_help(de, dg, "write the count you mean (0 to %u), or the resulting value directly; -Wno-constant-wrap "
                          "silences this",
                  width - 1);
        return;
    }
    dg = diag_report(de, DIAG_W0311, w->span, "constant expression wraps around: `%s` is %s, which `%s` cannot hold",
                     w->what, exact_str(a, w->exact), type_name(w->type));
    diag_primary_label(de, dg, "computed in `%s`, this is %s at run time", type_name(w->type),
                       bits_str(a, w->type, w->runtime));
    diag_note(de, dg, span_none(), "`%s` holds %s to %s", type_name(w->type),
              bits_str(a, w->type, type_min_bits(w->type)), bits_str(a, w->type, type_max_bits(w->type)));
    wider = wider_holding(s, w->type, w->exact);
    if (wider)
        diag_help(de, dg,
                  "to keep the exact value, compute in `%s` (`I'M A COP YOU IDIOT(%s, ...)` on an operand); otherwise "
                  "write the wrapped value directly; -Wno-constant-wrap silences this",
                  type_name(wider), type_name(wider));
    else
        diag_help(de, dg,
                  "no integer type holds the exact value: write the wrapped value directly; -Wno-constant-wrap "
                  "silences this");
}

static void report_wrap(Folder *f, const Expr *e, Exact exact, uint64_t bits) {
    WrapSite w;
    w.span = e->span;
    w.what = sema_span_text(f->s, e->span);
    w.type = e->type;
    w.exact = exact;
    w.runtime = e->cv.known ? e->cv.bits : bits;
    w.runtime_known = true;
    w.op = BIN_NONE;
    w.shifted = NULL;
    w.count_type = NULL;
    w.count_bits = 0;
    if (e->kind == EXPR_BINARY && (e->binary.op == BIN_SHL || e->binary.op == BIN_SHR) && e->binary.lhs &&
        e->binary.rhs && e->binary.rhs->cv.known) {
        w.op = e->binary.op;
        w.shifted = e->binary.lhs->type;
        w.count_type = e->binary.rhs->type;
        w.count_bits = e->binary.rhs->cv.bits;
    }
    report_wrap_site(f, &w);
}

/* A shift of a value that is not known by a known count outside [0, width)
 * of `shifted`: the count is masked all the same (W0311, masked-count
 * wording; the result is unknown, so it is not named). */
static void masked_count(Folder *f, Span span, const char *what, BinOp op, const Type *shifted, const Expr *count) {
    WrapSite w;
    uint64_t c;
    unsigned width;
    bool neg;
    if (f->reported || (op != BIN_SHL && op != BIN_SHR) || !concrete(shifted) || type_is_bool(shifted) || !count ||
        !count->cv.known || !concrete(count->type))
        return;
    w.span = span;
    w.what = what;
    w.type = shifted;
    w.exact = ex_make(0, false);
    w.runtime = 0;
    w.runtime_known = false;
    w.op = op;
    w.shifted = shifted;
    w.count_type = count->type;
    w.count_bits = count->cv.bits;
    if (masked_shift(&w, &c, &width, &neg)) report_wrap_site(f, &w);
}

void sema_check_shift_count(Sema *s, Span span, const char *what, BinOp op, const Type *shifted, const Expr *count) {
    Folder f;
    f.s = s;
    f.reported = false;
    masked_count(&f, span, what, op, shifted, count);
}

/* A chain into a target of type T other than `int` (an ArnoldC 2 target:
 * the 1.x chains, all `int`, keep wrapping silently as on the JVM, decision
 * (d)) whose operands are all known: fold the steps top to bottom exactly
 * as lower_chain computes them and report the first step that wraps
 * (§4.2 rule 3 names chain steps among the runtime expressions). */
static size_t fold_chain(Folder *f, const Expr *e) {
    Sema *s = f->s;
    const Type *T = e->type;
    const Expr *init = e->chain.init;
    uint64_t acc;
    size_t i;
    if (!type_is_integer(T) || T->kind == TY_I32 || !init || !init->cv.known || !concrete(init->type)) return 0;
    acc = fold_conv(init->type, init->cv.bits, T);
    for (i = 0; i < vec_len(e->chain.steps); i++) {
        const ChainStep *st = &e->chain.steps[i];
        const Expr *o = st->operand;
        OpClass k = binop_class(st->op);
        uint64_t v, b;
        bool wraps = false;
        Exact ex;
        if (!o || !o->cv.known || !concrete(o->type)) return i;
        if (k == OPC_LOGICAL) {
            acc = st->op == BIN_LAND ? (acc != 0 && o->cv.bits != 0) : (acc != 0 || o->cv.bits != 0);
            continue;
        }
        if (k == OPC_SHIFT) {
            if (!fold_binary(st->op, T, acc, o->type, o->cv.bits, T, &v, &wraps, &ex)) return i;
        } else {
            b = fold_conv(o->type, o->cv.bits, T);
            if (!fold_binary(st->op, T, acc, T, b, (k == OPC_REL || k == OPC_EQ) ? s->t_bool : T, &v, &wraps, &ex))
                return i; /* a zero divisor: panics at run time */
        }
        if (wraps) {
            WrapSite w;
            w.span = span_is_none(st->span) ? st->op_span : st->span;
            w.what = arena_printf(&s->c->arena, "%s %s %s", bits_str(&s->c->arena, T, acc),
                                  sema_span_text(s, st->op_span), sema_span_text(s, o->span));
            w.type = T;
            w.exact = ex;
            w.runtime = v;
            w.runtime_known = true;
            w.op = k == OPC_SHIFT ? st->op : BIN_NONE;
            w.shifted = T;
            w.count_type = o->type;
            w.count_bits = o->cv.bits;
            report_wrap_site(f, &w);
            return vec_len(e->chain.steps);
        }
        acc = type_wrap_bits(T, v);
    }
    return vec_len(e->chain.steps);
}

static void fold(Folder *f, Expr *e) {
    size_t i;
    uint64_t v;
    bool wraps;
    Exact ex;
    if (!e) return;
    switch (e->kind) {
    case EXPR_INT:
    case EXPR_BOOL:
        /* literals carry their value since materialisation (check_expr.c) */
        if (!e->cv.known && concrete(e->type)) {
            if (e->kind == EXPR_BOOL) set_known(e, e->bool_lit.value ? 1u : 0u);
        }
        return;
    case EXPR_INTRINSIC:
        if (!concrete(e->type)) return;
        if (e->intrinsic.which == INTR_MIN) set_known(e, type_min_bits(e->type));
        else if (e->intrinsic.which == INTR_MAX) set_known(e, type_max_bits(e->type));
        return;
    case EXPR_CONV:
        fold(f, e->conv.operand);
        if (concrete(e->type) && e->conv.operand && e->conv.operand->cv.known && concrete(e->conv.operand->type))
            set_known(e, fold_conv(e->conv.operand->type, e->conv.operand->cv.bits, e->type));
        return;
    case EXPR_CAST:
        fold(f, e->cast.operand);
        if (concrete(e->type) && e->cast.operand && e->cast.operand->cv.known && concrete(e->cast.operand->type))
            set_known(e, fold_conv(e->cast.operand->type, e->cast.operand->cv.bits, e->type));
        return;
    case EXPR_UNARY: {
        Expr *o = e->unary.operand;
        fold(f, o);
        if (!concrete(e->type) || !o || !o->cv.known || !concrete(o->type)) return;
        if (fold_unary(e->unary.op, o->type, o->cv.bits, &v, &wraps, &ex)) {
            set_known(e, v);
            if (wraps) report_wrap(f, e, ex, v);
        }
        return;
    }
    case EXPR_BINARY: {
        Expr *l = e->binary.lhs, *r = e->binary.rhs;
        fold(f, l);
        fold(f, r);
        if (!concrete(e->type) || !l || !r || !l->cv.known || !r->cv.known || !concrete(l->type) ||
            !concrete(r->type)) {
            if (l && !l->cv.known) masked_count(f, e->span, sema_span_text(f->s, e->span), e->binary.op, l->type, r);
            return;
        }
        if (fold_binary(e->binary.op, l->type, l->cv.bits, r->type, r->cv.bits, e->type, &v, &wraps, &ex)) {
            set_known(e, v);
            if (wraps) report_wrap(f, e, ex, v);
        }
        return;
    }
    case EXPR_TERNARY: {
        Expr *c = e->ternary.cond, *t = e->ternary.then_, *el = e->ternary.else_;
        fold(f, c);
        fold(f, t);
        fold(f, el);
        if (!concrete(e->type) || !c || !c->cv.known) return;
        if (c->cv.bits) {
            if (t && t->cv.known) set_known(e, t->cv.bits);
        } else if (el && el->cv.known) {
            set_known(e, el->cv.bits);
        }
        return;
    }
    case EXPR_CHAIN:
        fold(f, e->chain.init);
        for (i = 0; i < vec_len(e->chain.steps); i++) fold(f, e->chain.steps[i].operand);
        /* steps past the folded prefix shift a value that is not known */
        for (i = fold_chain(f, e); i < vec_len(e->chain.steps); i++) {
            const ChainStep *st = &e->chain.steps[i];
            if (binop_class(st->op) == OPC_SHIFT && st->operand && type_is_integer(e->type))
                masked_count(f, span_is_none(st->span) ? st->op_span : st->span,
                             arena_printf(&f->s->c->arena, "%s %s", sema_span_text(f->s, st->op_span),
                                          sema_span_text(f->s, st->operand->span)),
                             st->op, e->type, st->operand);
        }
        return;
    case EXPR_CALL:
        for (i = 0; i < vec_len(e->call.args); i++) fold(f, e->call.args[i]);
        return;
    case EXPR_ERROR:
    case EXPR_STRING:
    case EXPR_NAME:
    case EXPR_READ_INT:
        return;
    }
}

void sema_fold(Sema *s, Expr *e) {
    Folder f;
    f.s = s;
    f.reported = false;
    fold(&f, e);
}
