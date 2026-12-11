/* check_expr.c - typed expressions (M2, §4.2), legacy chains, literals, calls.
 *
 * Protocol: sema_internal.h ("EXPRESSION CHECKING PROTOCOL"). Typing rules:
 * sema.h (M2 TYPING RULES) and conv.h (the matrix and operator typing).
 *
 * UNTYPED CONSTANTS (§4.2, the three rules; const contexts arrive in M3):
 *   - A literal (not a char literal, which is u8) and @NO PROBLEMO / @I LIED
 *     synthesise TY_UNTYPED_INT / TY_UNTYPED_BOOL; an operator whose operands
 *     are all untyped stays untyped (a "pending" tree).
 *   - When a pending tree meets a typed operand or its target, it is
 *     MATERIALISED at that type: every node gets the type, every literal
 *     leaf must fit it (E0310: `b: u8 YOU SET US UP 300`, `x GET UP 300`
 *     with x: u8, and also `b: u8 YOU SET US UP 300 GET DOWN 100`), and the
 *     operations wrap at that type at run time (W0311 when folding sees it:
 *     `b: u8 YOU SET US UP 200 GET UP 100` stores 44).
 *   - Inference (`HEY CHRISTMAS TREE x YOU SET US UP e`) makes it int
 *     (§4.2 inference). Where no target exists at all - print arguments,
 *     conditions and logical operands, and the operands of a comparison of
 *     two constants (its bool result says nothing about them) - it is the
 *     first of int, i64, u64 that holds every literal, so whether such a
 *     constant expression compiles depends on its values, never on its
 *     operator (`TALK TO THE HAND 2147483648 == 2147483648` prints 1; E0310
 *     only when no 64-bit type holds a literal). A cast operand uses i64,
 *     or u64 when a literal needs it (`I'M A COP YOU IDIOT(u8, 300)` is 44,
 *     no E0310).
 *
 * LEGACY LITERALS (decision (d); §1.1 first two rows): a literal that is the
 * whole operand of a 1.x statement slot (int_lit.legacy, set by the parser;
 * also every decimal literal under --std=t1 and in a `DO IT NOW f a b` atom
 * list) keeps the M1 rules when it is materialised:
 *   default   its 32-bit value; outside [-32768, 32767] W0005 shows the 1.x
 *             value, when the literal ends up as `int` (a 1.x form) and is
 *             not a `DO IT NOW f(a, b)` argument; -2147483648 is exempt
 *   --std=t1  int_lit.value becomes (int16_t)(v & 0xFFFF), except
 *             -2147483648
 *   int_lit.value always holds the final value of a legacy literal (G6).
 *
 * Calls (§4.4 "separate namespaces"): see scope.h for the lookup order.
 * M3: every function has a FuncSig (resolve.c); arguments convert to the
 * parameter types (E0318), the result has sig->ret, and a void call used
 * as a value is E0308 (calls inside expressions: check_call_expr).
 *
 * M3 FLOATS AND CONSTANTS: see sema_internal.h "M3 ADDITIONS" and THE
 * KIND RULE below (materialize_float). The kind of a pending tree is decided
 * bottom-up, like Go's untyped constants: an operator over untyped integers
 * only is INTEGER arithmetic, folded exactly (I128) and converted to the
 * float type it meets once (`x: f64 YOU SET US UP 7 HE HAD TO SPLIT 2` is
 * 3, `x * (7 / 2)` is x * 3.0, `0 * -5` is +0.0, `1 << 70` is 2^70; shifts,
 * bitwise operators and `~` are integer operators there; a division by
 * zero in it is E0316, a value beyond 128 bits E0310); an operator with an
 * untyped float operand is a float operation, and the float-kind part of a
 * tree materialised at f32 / f64 is folded operation by operation AT THAT
 * TYPE when fully constant: at f32 every leaf and every intermediate result
 * is rounded to f32 (`u: f32 YOU SET US UP 1e8 GET UP 1.0 GET DOWN 1e8` is
 * 0, as in the chain form and with typed f32 operands; `(7 / 2) + 0.5` is
 * 3.5). A lone float literal at f32 is rounded once from its text
 * (float_lit.value_f32). E0310 when a finite literal is infinite at the
 * target type, or when an operation on finite operands overflows it
 * (`1e300 * 1e300` at f64, `1e30 * 1e30` at f32; float_op_overflows) - an
 * infinity from a float division by zero (`1.0 HE HAD TO SPLIT 0.0`, also
 * `1.0 HE HAD TO SPLIT 0`) or from an infinite operand is IEEE and never an
 * error. An INTEGER target is unchanged (§4.2 rule 3): the tree takes the
 * target's type and wraps there (`b: u8 YOU SET US UP 200 GET UP 100` is
 * 44, W0311); in const contexts a pending integer tree is folded exactly
 * (I128) and only its result is range-checked.
 */
#include <float.h>
#include <stdint.h>
#include <string.h>

#include "diag/suggest.h"
#include "front/operators.h"
#include "sema/sema_internal.h"
#include "util/vec.h"

#define I32_MIN_VALUE (-2147483647LL - 1)
#define I32_MAX_VALUE 2147483647LL

const char *sema_span_text(Sema *s, Span sp) {
    if (!s->m->src || span_is_none(sp) || sp.file != s->m->src->id) return "?";
    return span_one_line(&s->c->arena, s->m->src, sp);
}

/* The exact source bytes of a span (for fix-its, which replace text). */
static const char *span_exact(Sema *s, Span sp) {
    size_t len = 0;
    const char *t;
    if (!s->m->src || span_is_none(sp) || sp.file != s->m->src->id) return "?";
    t = span_text(s->m->src, sp, &len);
    return arena_strndup(&s->c->arena, t, len);
}

static DiagEngine *E(Sema *s) { return &s->c->diag; }

static bool untyped_num(const Type *t) { return t && (t->kind == TY_UNTYPED_INT || t->kind == TY_UNTYPED_BOOL); }
static bool concrete(const Type *t) { return type_is_bool(t) || type_is_integer(t); }
/* M3: a pending (untyped int / bool / float) type; a value type. */
static bool pending(const Type *t) { return sema_pending_t(t); }
static bool value_t(const Type *t) { return sema_value_t(t); }
static bool untyped_float(const Type *t) { return t && t->kind == TY_UNTYPED_FLOAT; }

/* "`i32`", "a string literal", ... for messages. */
static const char *tdesc(Sema *s, const Type *t) {
    if (!t) return "nothing";
    if (t->kind == TY_UNTYPED_STR) return "a string literal";
    if (t->kind == TY_UNTYPED_INT) return "an untyped integer constant";
    if (t->kind == TY_UNTYPED_BOOL) return "an untyped boolean constant";
    if (t->kind == TY_UNTYPED_FLOAT) return "an untyped floating-point constant";
    if (t->kind == TY_UNTYPED_ZERO) return "`@PLAIN ZERO`"; /* M4 */
    if (t->kind == TY_VOID) return "nothing (`void`)";
    return arena_printf(&s->c->arena, "`%s`", type_name(t));
}

const char *sema_tdesc(Sema *s, const Type *t) { return tdesc(s, t); }

/* M4: an untyped string literal / @PLAIN ZERO (materialised, not wrapped). */
static bool untyped_ref(const Type *t) { return t && (t->kind == TY_UNTYPED_STR || t->kind == TY_UNTYPED_ZERO); }
static const char *qual_words_of(unsigned q) {
    return q == (TQ_CONST | TQ_VOLATILE) ? "const volatile" : q == TQ_CONST ? "const" : "volatile";
}

static const char *range_str(Sema *s, const Type *t) {
    return arena_printf(&s->c->arena, "%s to %s", bits_str(&s->c->arena, t, type_min_bits(t)),
                        bits_str(&s->c->arena, t, type_max_bits(t)));
}

/* ---- literals ----------------------------------------------------------------------- */

/* What SIPUSH v leaves on the JVM stack: the low 16 bits, sign-extended
 * (computed without implementation-defined narrowing conversions). */
static int32_t sipush_value(int64_t v) {
    uint32_t u = (uint32_t)((uint64_t)v & 0xFFFFu);
    return u >= 0x8000u ? (int32_t)u - 0x10000 : (int32_t)u;
}

static bool lit_is_legacy(const Sema *s, const Expr *e) {
    if (e->int_lit.form != INTLIT_DEC) return false;
    return e->int_lit.legacy || s->d.t1 || s->legacy_atoms;
}

/* The value of an integer literal being materialised at T, applying the
 * legacy rules (W0005, t1 truncation) once. */
static IntConst literal_value(Sema *s, Expr *e, const Type *T) {
    IntConst v = intconst_make(e->int_lit.magnitude, e->int_lit.negative);
    int64_t val;
    if (e->int_lit.form == INTLIT_CHAR) return v;
    if (!lit_is_legacy(s, e)) return v;
    if (v.neg ? v.mag > (uint64_t)I32_MAX_VALUE + 1u : v.mag > (uint64_t)I32_MAX_VALUE) return v; /* not a 1.x value */
    val = v.neg ? -(int64_t)v.mag : (int64_t)v.mag;
    if (val != I32_MIN_VALUE && (val < -32768 || val > 32767)) {
        if (s->d.warn_literal_range && !s->paren_arg && T == s->t_int) {
            Diagnostic *dg = diag_report(E(s), DIAG_W0005, e->span,
                                         "integer literal %lld does not fit in 16 bits: ArnoldC 1.x (and --std=t1) uses %d here",
                                         (long long)val, (int)sipush_value(val));
            diag_primary_label(E(s), dg, "this program now uses %lld", (long long)val);
            diag_help(E(s), dg, "the 1.x compiler kept only the low 16 bits of a literal; "
                                "-Wno-legacy-literal-range silences this");
        }
        if (s->d.truncate_literals) val = sipush_value(val);
    }
    e->int_lit.value = val;
    return intconst_make(val < 0 ? (uint64_t)0 - (uint64_t)val : (uint64_t)val, val < 0);
}

static void report_e0310(Sema *s, const Expr *e, IntConst v, const Type *T) {
    Diagnostic *dg;
    const char *txt = exact_str(&s->c->arena, exact_of_const(v));
    dg = diag_report(E(s), DIAG_E0310, e->span, "integer constant %s does not fit in `%s`", txt, type_name(T));
    diag_primary_label(E(s), dg, "`%s` holds %s", type_name(T), range_str(s, T));
    if (concrete(T))
        diag_help(E(s), dg, "use a wider type, or wrap it explicitly: `I'M A COP YOU IDIOT(%s, %s)`", type_name(T),
                  sema_span_text(s, e->span));
}

/* ---- materialisation of pending (untyped) trees ------------------------------------------ */

static void materialize(Sema *s, Expr *e, const Type *T);
static bool leaves_fit(const Sema *s, const Expr *e, const Type *t);

/* ---- M3: exact integer constants ---------------------------------------------------- */

/* PX_DIVZERO: *at is a `/` or `%` whose divisor folds to 0. */
typedef enum PxResult { PX_OK, PX_NONCONST, PX_OVERFLOW, PX_DIVZERO } PxResult;

static void fold_here(Sema *s, Expr *e) {
    if (s->const_ctx) sema_fold_const(s, e);
    else sema_fold(s, e);
}

/* Two results combined, left to right: the first error (PX_OVERFLOW /
 * PX_DIVZERO) wins, then PX_NONCONST. */
static PxResult px_join(PxResult a, PxResult b) {
    if (a == PX_OVERFLOW || a == PX_DIVZERO) return a;
    if (b == PX_OVERFLOW || b == PX_DIVZERO) return b;
    return a == PX_NONCONST ? a : b;
}

/* The exact value of a pending integer tree (I128); *at: the operation that
 * overflowed 128 bits (or shifted by a negative count), or that divides by
 * zero. PX_NONCONST: a ternary condition or a shift count known only at
 * run time. Every constant subtree is checked whatever the order of the
 * operands, also beside a non-constant one and in both branches of a
 * ternary whose condition is known only at run time: an error anywhere wins
 * over PX_NONCONST (the leftmost error is reported). */
static PxResult pend_exact(Sema *s, Expr *e, I128 *v, Expr **at) {
    I128 a, b;
    PxResult r, r2;
    if (!e) return PX_NONCONST;
    switch (e->kind) {
    case EXPR_INT:
        *v = i128_of_const(intconst_make(e->int_lit.magnitude, e->int_lit.negative));
        return PX_OK;
    case EXPR_BOOL:
        *v = i128_of_const(intconst_make(e->bool_lit.value ? 1u : 0u, false));
        return PX_OK;
    case EXPR_UNARY:
        if ((r = pend_exact(s, e->unary.operand, &a, at)) != PX_OK) return r;
        if (e->unary.op == UN_BITNOT) {
            *v = i128_not(a);
            return PX_OK;
        }
        if (e->unary.op != UN_NEG) return PX_NONCONST;
        if (i128_neg(a, v)) return PX_OK;
        *at = e;
        return PX_OVERFLOW;
    case EXPR_BINARY: {
        OpClass k = binop_class(e->binary.op);
        r = pend_exact(s, e->binary.lhs, &a, at);
        if (r == PX_OVERFLOW || r == PX_DIVZERO) return r;
        if (k == OPC_SHIFT) {
            Expr *c = e->binary.rhs;
            Exact n;
            if (c) fold_here(s, c);
            if (r != PX_OK || !c || !c->cv.known || !concrete(c->type)) return PX_NONCONST;
            n = exact_of_bits(c->type, c->cv.bits);
            if (i128_shift(e->binary.op, a, n.mag, n.neg, v)) return PX_OK;
            *at = e;
            return PX_OVERFLOW;
        }
        if (k != OPC_ARITH && k != OPC_BITWISE) return PX_NONCONST;
        r2 = pend_exact(s, e->binary.rhs, &b, at);
        if (r != PX_OK || r2 != PX_OK) return px_join(r, r2);
        if (i128_binary(e->binary.op, a, b, v)) return PX_OK;
        *at = e;
        if ((e->binary.op == BIN_DIV || e->binary.op == BIN_MOD) && b.hi == 0 && b.lo == 0) return PX_DIVZERO;
        return PX_OVERFLOW;
    }
    case EXPR_TERNARY:
        if (!e->ternary.cond || !type_is_bool(e->ternary.cond->type)) return PX_NONCONST;
        fold_here(s, e->ternary.cond);
        if (!e->ternary.cond->cv.known) {
            /* either branch may run: both must be valid */
            r = pend_exact(s, e->ternary.then_, &a, at);
            if (r == PX_OVERFLOW || r == PX_DIVZERO) return r;
            r2 = pend_exact(s, e->ternary.else_, &b, at);
            return px_join(PX_NONCONST, r2);
        }
        return pend_exact(s, e->ternary.cond->cv.bits ? e->ternary.then_ : e->ternary.else_, v, at);
    default:
        return PX_NONCONST;
    }
}

/* E0310 for PX_OVERFLOW at `at`. */
static void report_exact_overflow(Sema *s, Expr *at) {
    Diagnostic *dg;
    if (at->kind == EXPR_BINARY && binop_class(at->binary.op) == OPC_SHIFT && at->binary.rhs &&
        at->binary.rhs->cv.known && concrete(at->binary.rhs->type) &&
        exact_of_bits(at->binary.rhs->type, at->binary.rhs->cv.bits).neg) {
        dg = diag_report(E(s), DIAG_E0310, at->span,
                         "constant expression `%s` shifts by a negative count", sema_span_text(s, at->span));
        diag_primary_label(E(s), dg, "a constant integer expression is computed exactly; the count must be 0 or more");
        return;
    }
    dg = diag_report(E(s), DIAG_E0310, at->span,
                     "constant expression `%s` is beyond the 128-bit range of constant arithmetic",
                     sema_span_text(s, at->span));
    diag_primary_label(E(s), dg, "this overflows");
}

/* Every node of a pending integer tree gets T; leaves their (wrapped) bits. */
static void shape_int(Expr *e, const Type *T) {
    if (!e || !untyped_num(e->type)) return;
    e->type = T;
    switch (e->kind) {
    case EXPR_INT:
        e->cv.known = true;
        e->cv.bits = intconst_bits(intconst_make(e->int_lit.magnitude, e->int_lit.negative), T);
        return;
    case EXPR_BOOL:
        e->cv.known = true;
        e->cv.bits = e->bool_lit.value ? 1u : 0u;
        return;
    case EXPR_UNARY:
        shape_int(e->unary.operand, T);
        return;
    case EXPR_BINARY:
        shape_int(e->binary.lhs, T);
        if (binop_class(e->binary.op) != OPC_SHIFT) shape_int(e->binary.rhs, T);
        return;
    case EXPR_TERNARY:
        shape_int(e->ternary.then_, T);
        shape_int(e->ternary.else_, T);
        return;
    default:
        return;
    }
}

/* Const context, integer or bool target: fold the compound pending tree `e`
 * exactly, then range-check the result (E0310). false: it is not constant
 * (the M2 rules apply, and the const check reports E0316 later, also for a
 * division by zero). */
static bool materialize_exact(Sema *s, Expr *e, const Type *T) {
    I128 v;
    Expr *at = e;
    PxResult r = pend_exact(s, e, &v, &at);
    Diagnostic *dg;
    if (r == PX_NONCONST || r == PX_DIVZERO) return false;
    if (r == PX_OVERFLOW) {
        report_exact_overflow(s, at);
        e->type = s->t_poison;
        return true;
    }
    if (!i128_fits(v, T)) {
        dg = diag_report(E(s), DIAG_E0310, e->span, "constant expression `%s` is %s, which does not fit in `%s`",
                         sema_span_text(s, e->span), i128_str(&s->c->arena, v), type_name(T));
        diag_primary_label(E(s), dg, "`%s` holds %s", type_name(T), range_str(s, T));
        e->type = s->t_poison;
        return true;
    }
    shape_int(e, T);
    e->cv.known = true;
    e->cv.bits = i128_bits(v, T);
    return true;
}

/* ---- M3: pending trees at float types ----------------------------------------------- */

/* THE KIND RULE (decision (1) of the M3 review, like Go's untyped
 * constants): the kind of a pending tree is decided bottom-up by its types -
 * an operator whose operands are all untyped integers (or bools) is an
 * untyped INTEGER operation (TY_UNTYPED_INT), one with an untyped float
 * operand an untyped FLOAT operation (TY_UNTYPED_FLOAT; conv_common). When
 * the tree meets a float type T:
 *   - every maximal integer-kind subtree is computed as an INTEGER: folded
 *     exactly (I128: / truncates, % takes the dividend's sign, shifts and
 *     bitwise operators as integers), then converted to T once, rounded to
 *     nearest (i128_to_float). A division or remainder by zero in it is
 *     E0316, a value beyond 128 bits E0310. In place, the subtree becomes
 *     EXPR_CONV(T, cv.known) over itself shaped at i64 (u64 when a literal
 *     needs it), whose nodes lowering never visits. Not constant (a ternary
 *     condition or a shift count known only at run time): a ternary at the
 *     top of the subtree becomes a T-typed ternary whose branches meet T
 *     each on its own (recursively), so `c ? A : B` gives the same values
 *     as with a constant condition; any other non-constant subtree (a
 *     run-time ternary under an operator, `1 << k`) is materialised at
 *     i64 / u64 and computed at run time as an integer there (wrapping like
 *     any i64 arithmetic), then converted (EXPR_CONV). Its constant parts are
 *     still checked first: a division by zero or a 128-bit overflow anywhere
 *     in the subtree, in either operand order and in either branch of a
 *     run-time ternary, is E0316 / E0310. A lone literal just gets T and its value
 *     (S2'). So `x * (7 / 2)` is x * 3.0, `(7 / 2) + 0.5` is 3.5 and
 *     `0 * -5` is +0.0;
 *   - the float-kind operations are then computed at T operation by
 *     operation (at f32 every leaf and intermediate result rounded to f32;
 *     an integer operand converted to T first), folded when the whole tree
 *     is constant: E0310 when an operation on finite operands overflows T. */

/* A copy of e takes e's place under a new EXPR_CONV to T, which e becomes
 * (so every pointer to e now points at the conversion). Returns the copy. */
static Expr *conv_in_place(Sema *s, Expr *e, const Type *T) {
    Expr *inner = ast_new_expr(&s->c->arena, e->kind, e->span);
    *inner = *e;
    inner->parens = 0;
    inner->paren_span = span_none();
    memset(&e->cv, 0, sizeof e->cv);
    e->kind = EXPR_CONV;
    e->sym = NULL;
    e->type = T;
    e->conv.operand = inner;
    return inner;
}

/* The integer type an integer-kind subtree computes in at run time (or is
 * shaped at when folded): i64, or u64 when a literal needs it. */
static const Type *int_tree_type(Sema *s, const Expr *e) {
    const Type *i64 = type_scalar(s->tt, TY_I64), *u64 = type_scalar(s->tt, TY_U64);
    return leaves_fit(s, e, i64) || !leaves_fit(s, e, u64) ? i64 : u64;
}

/* The integer-kind pending tree e meets the float type T (see THE KIND RULE). */
static void int_at_float(Sema *s, Expr *e, const Type *T) {
    I128 v;
    Expr *at = e, *inner;
    PxResult r;
    Diagnostic *dg;
    if (e->kind == EXPR_INT || e->kind == EXPR_BOOL) {
        /* a lone literal: one rounding from its value */
        e->type = T;
        e->cv.known = true;
        e->cv.bits = 0;
        if (e->kind == EXPR_BOOL) e->cv.f = e->bool_lit.value ? 1.0 : 0.0;
        else e->cv.f = i128_to_float(i128_of_const(intconst_make(e->int_lit.magnitude, e->int_lit.negative)), T);
        return;
    }
    r = pend_exact(s, e, &v, &at);
    if (r == PX_OVERFLOW) {
        report_exact_overflow(s, at);
        e->type = s->t_poison;
        return;
    }
    if (r == PX_DIVZERO) {
        dg = diag_report(E(s), DIAG_E0316, at->binary.op_span,
                         "`%s` divides by zero: an integer constant expression needs a value",
                         sema_span_text(s, at->span));
        diag_primary_label(E(s), dg, "the divisor is 0");
        diag_note(E(s), dg, span_none(),
                  "untyped integer constants are computed as integers, also when the result becomes `%s`",
                  type_name(T));
        diag_help(E(s), dg, "for a floating-point division make an operand a float: `1.0 HE HAD TO SPLIT 0` is "
                            "infinity, `0.0 HE HAD TO SPLIT 0` NaN");
        e->type = s->t_poison;
        return;
    }
    if (r == PX_NONCONST && e->kind == EXPR_TERNARY) {
        /* a run-time choice between integer-kind trees: each branch meets T
         * on its own (exact, converted once), so `c ? A : B` is
         * `c ? (T)A : (T)B` - the same values a constant condition gives */
        int_at_float(s, e->ternary.then_, T);
        int_at_float(s, e->ternary.else_, T);
        e->type = type_is_poison(e->ternary.then_->type) || type_is_poison(e->ternary.else_->type) ? s->t_poison : T;
        return;
    }
    inner = conv_in_place(s, e, T);
    if (r == PX_OK) {
        shape_int(inner, int_tree_type(s, inner));
        e->cv.known = true;
        e->cv.bits = 0;
        e->cv.f = i128_to_float(v, T); /* always finite: |v| <= 2^127 */
        return;
    }
    materialize(s, inner, int_tree_type(s, inner)); /* computed at run time */
    if (type_is_poison(inner->type)) e->type = s->t_poison;
}

/* Every maximal integer-kind subtree of the float-kind pending tree e meets
 * T; false when one of them had an error. */
static bool ints_at_float(Sema *s, Expr *e, const Type *T) {
    bool ok = true;
    if (!e || !pending(e->type)) return true;
    if (!untyped_float(e->type)) {
        int_at_float(s, e, T);
        return !type_is_poison(e->type);
    }
    switch (e->kind) {
    case EXPR_UNARY:
        return ints_at_float(s, e->unary.operand, T);
    case EXPR_BINARY:
        ok = ints_at_float(s, e->binary.lhs, T);
        return ints_at_float(s, e->binary.rhs, T) && ok;
    case EXPR_TERNARY:
        ok = ints_at_float(s, e->ternary.then_, T);
        return ints_at_float(s, e->ternary.else_, T) && ok;
    default:
        return true;
    }
}

/* The value of a fully constant float-kind pending tree at the float type T
 * (after ints_at_float: its integer-kind subtrees are T-typed, known or
 * computed at run time). Every operation is rounded to T. PF_NONCONST: not
 * fully constant; PF_OVERFLOW: *at is the leaf or operation whose finite
 * operands overflow T. */
typedef enum PfResult { PF_OK, PF_NONCONST, PF_OVERFLOW } PfResult;

static PfResult pend_float(Sema *s, Expr *e, const Type *T, double *v, Expr **at) {
    double a, b;
    PfResult r;
    if (!e) return PF_NONCONST;
    if (!pending(e->type)) {
        if (!e->cv.known || !type_is_float(e->type)) return PF_NONCONST;
        *v = e->cv.f;
        return PF_OK;
    }
    switch (e->kind) {
    case EXPR_FLOAT:
        *v = T->kind == TY_F32 ? (double)e->float_lit.value_f32 : e->float_lit.value;
        if (*v > DBL_MAX || *v < -DBL_MAX) {
            *at = e;
            return PF_OVERFLOW;
        }
        return PF_OK;
    case EXPR_UNARY:
        if (e->unary.op != UN_NEG) return PF_NONCONST;
        if ((r = pend_float(s, e->unary.operand, T, &a, at)) != PF_OK) return r;
        *v = -a;
        return PF_OK;
    case EXPR_BINARY:
        if (binop_class(e->binary.op) != OPC_ARITH) return PF_NONCONST;
        if ((r = pend_float(s, e->binary.lhs, T, &a, at)) != PF_OK) return r;
        if ((r = pend_float(s, e->binary.rhs, T, &b, at)) != PF_OK) return r;
        if (!fold_float_binary(e->binary.op, T, a, b, v)) return PF_NONCONST;
        if (float_op_overflows(e->binary.op, a, b, *v)) {
            *at = e;
            return PF_OVERFLOW;
        }
        return PF_OK;
    case EXPR_TERNARY:
        if (!e->ternary.cond || !type_is_bool(e->ternary.cond->type)) return PF_NONCONST;
        fold_here(s, e->ternary.cond);
        if (!e->ternary.cond->cv.known) return PF_NONCONST;
        return pend_float(s, e->ternary.cond->cv.bits ? e->ternary.then_ : e->ternary.else_, T, v, at);
    default:
        return PF_NONCONST;
    }
}

/* E0310: the literal or operation `at` of a constant expression gives a
 * value beyond the range of T (it would be infinite). */
static void report_float_range(Sema *s, const Expr *at, double v, const Type *T) {
    Diagnostic *dg;
    if (at->kind == EXPR_FLOAT)
        dg = diag_report(E(s), DIAG_E0310, at->span,
                         "floating-point constant `%s` (%.9g) is beyond the range of `%s`: it would be infinite",
                         sema_span_text(s, at->span), v, type_name(T));
    else
        dg = diag_report(E(s), DIAG_E0310, at->span,
                         "constant expression `%s` overflows `%s`: computed in `%s`, it would be infinite",
                         sema_span_text(s, at->span), type_name(T), type_name(T));
    diag_primary_label(E(s), dg, "`%s` holds finite values up to %.9g", type_name(T), type_float_max(T));
    if (T->kind == TY_F32)
        diag_help(E(s), dg, "use `f64`, or write the infinity you mean as `1.0 HE HAD TO SPLIT 0.0`");
    else
        diag_help(E(s), dg, "write the infinity you mean as `1.0 HE HAD TO SPLIT 0.0`");
}

/* Give every float-kind node of a pending tree the float type T; float
 * literal leaves get their value at T (`leaves`: and must be finite there,
 * E0310). Integer-kind subtrees were converted by ints_at_float. */
static void shape_float(Sema *s, Expr *e, const Type *T, bool leaves) {
    if (!e || !pending(e->type)) return;
    e->type = T;
    switch (e->kind) {
    case EXPR_FLOAT: {
        double v = T->kind == TY_F32 ? (double)e->float_lit.value_f32 : e->float_lit.value;
        bool inf = v > DBL_MAX || v < -DBL_MAX;
        if (leaves && inf) {
            report_float_range(s, e, e->float_lit.value, T);
            e->type = s->t_poison;
            return;
        }
        e->cv.known = true;
        e->cv.bits = 0;
        e->cv.f = v;
        return;
    }
    case EXPR_UNARY:
        shape_float(s, e->unary.operand, T, leaves);
        return;
    case EXPR_BINARY:
        shape_float(s, e->binary.lhs, T, leaves);
        shape_float(s, e->binary.rhs, T, leaves);
        return;
    case EXPR_TERNARY:
        shape_float(s, e->ternary.then_, T, leaves);
        shape_float(s, e->ternary.else_, T, leaves);
        return;
    default:
        return;
    }
}

static void materialize_float(Sema *s, Expr *e, const Type *T) {
    double v;
    Expr *at = e;
    PfResult r;
    if (!untyped_float(e->type)) {
        int_at_float(s, e, T);
        return;
    }
    if (!ints_at_float(s, e, T)) {
        e->type = s->t_poison;
        return;
    }
    if (e->kind == EXPR_FLOAT) {
        shape_float(s, e, T, true); /* one rounding from the literal */
        return;
    }
    r = pend_float(s, e, T, &v, &at);
    if (r == PF_NONCONST) {
        shape_float(s, e, T, true); /* computed at T at run time */
        return;
    }
    if (r == PF_OVERFLOW) {
        report_float_range(s, at, at->kind == EXPR_FLOAT ? at->float_lit.value : v, T);
        e->type = s->t_poison;
        return;
    }
    shape_float(s, e, T, false);
    e->cv.known = true;
    e->cv.bits = 0;
    e->cv.f = v;
}

/* Give the pending tree `e` the concrete type T (see the file comment). The
 * caller has checked conv_implicit(e->type, T) (or chosen T as a default). */
static void materialize(Sema *s, Expr *e, const Type *T) {
    if (!e || !pending(e->type) || !value_t(T)) return;
    if (type_is_float(T)) {
        materialize_float(s, e, T);
        return;
    }
    if (untyped_float(e->type)) return; /* never implicit (the caller reported E0302) */
    if (s->const_ctx && type_is_integer(T) && e->kind != EXPR_INT && e->kind != EXPR_BOOL &&
        materialize_exact(s, e, T))
        return;
    switch (e->kind) {
    case EXPR_INT: {
        IntConst v = literal_value(s, e, T);
        e->type = T;
        if (!intconst_fits(v, T)) {
            report_e0310(s, e, v, T);
            e->type = s->t_poison;
            return;
        }
        e->cv.known = true;
        e->cv.bits = intconst_bits(v, T);
        return;
    }
    case EXPR_BOOL:
        e->type = T;
        e->cv.known = true;
        e->cv.bits = e->bool_lit.value ? 1u : 0u;
        return;
    case EXPR_UNARY:
        materialize(s, e->unary.operand, T);
        e->type = T;
        return;
    case EXPR_BINARY:
        materialize(s, e->binary.lhs, T);
        if (binop_class(e->binary.op) != OPC_SHIFT) materialize(s, e->binary.rhs, T);
        e->type = T;
        return;
    case EXPR_TERNARY:
        materialize(s, e->ternary.then_, T);
        materialize(s, e->ternary.else_, T);
        e->type = T;
        return;
    default:
        e->type = T;
        return;
    }
}

/* Every literal leaf of a pending tree fits `t`? */
static bool leaves_fit(const Sema *s, const Expr *e, const Type *t) {
    if (!e) return true;
    switch (e->kind) {
    case EXPR_INT: {
        IntConst v = intconst_make(e->int_lit.magnitude, e->int_lit.negative);
        if (lit_is_legacy(s, e) && s->d.truncate_literals) return true; /* 16-bit after truncation */
        return intconst_fits(v, t);
    }
    case EXPR_UNARY:
        return leaves_fit(s, e->unary.operand, t);
    case EXPR_BINARY:
        return leaves_fit(s, e->binary.lhs, t) &&
               (binop_class(e->binary.op) == OPC_SHIFT || leaves_fit(s, e->binary.rhs, t));
    case EXPR_TERNARY:
        return leaves_fit(s, e->ternary.then_, t) && leaves_fit(s, e->ternary.else_, t);
    default:
        return true;
    }
}

/* The type pending integer trees take without a target. `b` may be NULL
 * (one tree); with two, both comparison operands get the same type. */
static const Type *pick_default2(Sema *s, const Expr *a, const Expr *b, bool wide) {
    const Type *i64 = type_scalar(s->tt, TY_I64), *u64 = type_scalar(s->tt, TY_U64);
    if (!wide || (leaves_fit(s, a, s->t_int) && leaves_fit(s, b, s->t_int))) return s->t_int;
    if (leaves_fit(s, a, i64) && leaves_fit(s, b, i64)) return i64;
    if (leaves_fit(s, a, u64) && leaves_fit(s, b, u64)) return u64;
    return i64; /* E0310 at the offending leaf */
}

static const Type *pick_default(Sema *s, const Expr *e, bool wide) {
    if (e->type && e->type->kind == TY_UNTYPED_BOOL) return s->t_int;
    if (untyped_float(e->type)) return s->t_f64;
    return pick_default2(s, e, NULL, wide);
}

/* ---- M4: string literals, @PLAIN ZERO, brace literals ------------------------------------- */

/* E0332: @PLAIN ZERO (or a brace literal) where no target type decides what
 * it is. */
static void report_no_target(Sema *s, Expr *e) {
    Diagnostic *dg;
    if (e->kind == EXPR_BRACE) {
        dg = diag_report(E(s), DIAG_E0332, e->span, "a brace literal needs a known array type here");
        diag_primary_label(E(s), dg, "its element type and length come from where it goes");
        diag_help(E(s), dg, "use it where the type is written: `HEY CHRISTMAS TREE a: [3]i32 YOU SET US UP {1, 2, 3}`, "
                            "or assign it to an array, pass it to an array parameter or return it");
    } else {
        dg = diag_report(E(s), DIAG_E0332, e->span, "`@PLAIN ZERO` needs a known type here");
        diag_primary_label(E(s), dg, "the zero value of which type?");
        diag_help(E(s), dg, "give the variable a type (`HEY CHRISTMAS TREE p: *i32 YOU SET US UP @PLAIN ZERO`), or "
                            "compare it with a pointer");
    }
    e->type = s->t_poison;
}

/* Give an untyped string literal / @PLAIN ZERO (possibly under ternaries
 * whose branches are all such) the concrete type T (S27: materialised, never
 * wrapped). A scalar zero is a known constant. */
static void materialize_ref(Sema *s, Expr *e, const Type *T) {
    if (!e || !untyped_ref(e->type)) return;
    e->type = T;
    switch (e->kind) {
    case EXPR_ZERO:
        if (value_t(T)) {
            e->cv.known = true;
            e->cv.bits = 0;
            e->cv.f = 0.0;
        }
        return;
    case EXPR_TERNARY:
        materialize_ref(s, e->ternary.then_, T);
        materialize_ref(s, e->ternary.else_, T);
        return;
    default:
        return;
    }
}

void sema_default(Sema *s, Expr **pe, bool wide) {
    Expr *e = *pe;
    if (!e || !e->type) return;
    if (e->type->kind == TY_UNTYPED_STR) { /* M4: a string literal is a str */
        materialize_ref(s, e, s->t_str);
        return;
    }
    if (e->type->kind == TY_UNTYPED_ZERO) { /* M4: no default */
        report_no_target(s, e);
        return;
    }
    if (!pending(e->type)) return;
    materialize(s, e, pick_default(s, e, wide));
}

/* ---- conversions ----------------------------------------------------------------------------- */

static void wrap_conv(Sema *s, Expr **pe, const Type *to) {
    Expr *op = *pe, *c;
    if (op->type == to) return;
    c = ast_new_expr(&s->c->arena, EXPR_CONV, op->span);
    c->type = to;
    c->conv.operand = op;
    *pe = c;
}

/* M4: the reason a pointer conversion needs a cast (a note on E0302). */
static void note_pointer_mismatch(Sema *s, Diagnostic *dg, const Expr *e, const Type *from, const Type *to) {
    unsigned qf, qt;
    if (!type_is_ptr(from) || !type_is_ptr(to)) return;
    qf = type_quals(from->elem);
    qt = type_quals(to->elem);
    if ((qf & ~qt) != 0) {
        const Symbol *root = e->kind == EXPR_UNARY && e->unary.op == UN_ADDR ? sema_place_root(e->unary.operand) : NULL;
        diag_note(E(s), dg, span_none(), "`%s` points to %s data; `%s` would let it be %s", type_name(from),
                  (qf & TQ_CONST) && !(qt & TQ_CONST) ? "read-only" : "volatile", type_name(to),
                  (qf & TQ_CONST) && !(qt & TQ_CONST) ? "written" : "accessed without `volatile`");
        if (root && root->type && (type_quals(root->type) & qf))
            diag_note(E(s), dg, root->decl_span, "`%s` is declared `%s`", root->name, type_name(root->type));
    }
}

static void report_e0302(Sema *s, const Expr *e, const Target *t) {
    const Type *from = e->type, *to = type_unqual(t->type);
    Diagnostic *dg;
    const char *ft = tdesc(s, from);
    switch (t->kind) {
    case TGT_ARG:
        dg = diag_report(E(s), DIAG_E0318, e->span, "mismatched types: cannot pass %s as an `%s` argument of `%s`", ft,
                         type_name(to), t->fname ? t->fname : "?");
        if (t->param && t->param->name.name)
            diag_note(E(s), dg, t->param->name.span, "parameter `%s` is `%s`", t->param->name.name, type_name(to));
        break;
    case TGT_RETURN:
        dg = diag_report(E(s), DIAG_E0319, e->span, "mismatched types: cannot return %s from `%s`, which returns `%s`",
                         ft, t->fname ? t->fname : "?", type_name(to));
        break;
    case TGT_CASE:
        dg = diag_report(E(s), DIAG_E0302, e->span,
                         "mismatched types: a case value of %s cannot match a switch value of type `%s`", ft,
                         type_name(to));
        break;
    case TGT_BOUND:
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: %s cannot bound a counting loop over `%s`", ft,
                         type_name(to));
        break;
    case TGT_ELEM:
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: %s cannot be an element of type `%s`", ft,
                         type_name(to));
        break;
    case TGT_RESULT:
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: cannot assign %s to `%s`", ft, type_name(to));
        break;
    case TGT_ASSIGN:
    case TGT_INIT:
    default:
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: cannot assign %s to `%s`", ft, type_name(to));
        break;
    }
    diag_primary_label(E(s), dg, "this is %s", ft);
    if (!span_is_none(t->span)) diag_label(E(s), dg, t->span, "this is `%s`", type_name(to));
    if (t->sym) diag_note(E(s), dg, t->sym->decl_span, "`%s` declared here", t->sym->name);
    note_pointer_mismatch(s, dg, e, from, to);
    if (from && from->kind == TY_UNTYPED_STR) {
        if (conv_ref_cell(from, to) == CONV_LIT_ARRAY)
            diag_help(E(s), dg, "a string literal fills a `[N]u8` only as an initialiser; copy it element by element, "
                                "or use a `str`");
        else
            diag_help(E(s), dg, "a string literal is a `str` (or a `*const u8`): its bytes are read-only");
    } else if (from && from->kind == TY_UNTYPED_INT && type_is_ptr(to)) {
        diag_help(E(s), dg, "for a null pointer write `@PLAIN ZERO`; for an address `I'M A COP YOU IDIOT(%s, %s)`",
                  type_name(to), sema_span_text(s, e->span));
    } else if (from && from->kind == TY_UNTYPED_INT && type_is_bool(to)) {
        diag_help(E(s), dg, "write `@NO PROBLEMO` or `@I LIED`, or compare: `%s IT'S NOT A TUMOR 0`",
                  sema_span_text(s, e->span));
    } else if ((type_is_float(from) || untyped_float(from)) && type_is_bool(to)) {
        diag_help(E(s), dg, "compare: `%s IT'S NOT A TUMOR 0.0`", sema_span_text(s, e->span));
    } else if (type_is_bool(from) && type_is_float(to)) {
        diag_help(E(s), dg, "a bool never converts to a float; cast through an integer: "
                            "`I'M A COP YOU IDIOT(%s, I'M A COP YOU IDIOT(i32, %s))`",
                  type_name(to), sema_span_text(s, e->span));
    } else if (type_is_ptr(from) && type_is_bool(to)) {
        diag_help(E(s), dg, "compare with null: `%s IT'S NOT A TUMOR @PLAIN ZERO`", sema_span_text(s, e->span));
    } else if (type_is_str(from) && type_is_ptr(to)) {
        diag_help(E(s), dg, "a `str` is not NUL-terminated in general; its bytes are `%s.ptr`",
                  sema_span_text(s, e->span));
    } else if (type_is_ptr(to) && type_is_integer(from) && !conv_cast_ok(from, to)) {
        diag_help(E(s), dg, "integers become pointers only from `usize` / `isize`: `I'M A COP YOU IDIOT(%s, "
                            "I'M A COP YOU IDIOT(usize, %s))`",
                  type_name(to), sema_span_text(s, e->span));
    } else if (conv_cast_ok(from, to)) {
        diag_help(E(s), dg, "convert explicitly: `I'M A COP YOU IDIOT(%s, %s)`", type_name(to),
                  sema_span_text(s, e->span));
        diag_fixit(E(s), dg, e->span,
                   arena_printf(&s->c->arena, "I'M A COP YOU IDIOT(%s, %s)", type_name(to), span_exact(s, e->span)));
    }
}

/* M4 'A' ([N]T -> []T): only from an array place that may be written
 * through the slice (S27): E0335 for a temporary, E0325 for a const (or
 * volatile) array. */
static bool array_place_ok(Sema *s, const Expr *e) {
    Diagnostic *dg;
    if (!(e->place & PL_PLACE)) {
        dg = diag_report(E(s), DIAG_E0335, e->span, "cannot make a slice of a temporary array");
        diag_primary_label(E(s), dg, "this `%s` is not stored in a variable", type_name(e->type));
        diag_help(E(s), dg, "store it in a variable first, then slice that");
        return false;
    }
    if (e->place & (PL_READONLY | PL_VOLATILE)) {
        const Symbol *root = sema_place_root(e);
        dg = diag_report(E(s), DIAG_E0325, e->span, "cannot make a slice of a %s array",
                         e->place & PL_READONLY ? "read-only" : "volatile");
        diag_primary_label(E(s), dg, e->place & PL_READONLY ? "a `[]T` would allow writing its elements"
                                                             : "a `[]T` would access it without `volatile`");
        if (root) diag_note(E(s), dg, root->decl_span, "`%s` is declared `%s`", root->name, type_name(root->type));
        diag_help(E(s), dg, "index the array directly, or copy it into a variable that is not qualified");
        return false;
    }
    return true;
}

/* A brace literal converted to its target type (S34). */
static void check_brace(Sema *s, Expr *e, const Target *t, const Type *to) {
    size_t i, n = vec_len(e->brace.elems);
    Target et;
    Diagnostic *dg;
    if (!to || type_is_poison(to)) {
        e->type = s->t_poison;
        return;
    }
    if (!type_is_array(to)) {
        dg = diag_report(E(s), DIAG_E0332, e->span, "a brace literal needs an array type, not %s", tdesc(s, to));
        diag_primary_label(E(s), dg, "brace literals build arrays");
        if (!span_is_none(t->span)) diag_label(E(s), dg, t->span, "this is `%s`", type_name(to));
        if (t->sym) diag_note(E(s), dg, t->sym->decl_span, "`%s` declared here", t->sym->name);
        if (type_is_slice(to) && n > 0)
            diag_help(E(s), dg, "fill an array variable (`a: [%zu]%s YOU SET US UP {...}`) and use it as the slice", n,
                      type_name(to->elem));
        else if (type_is_slice(to))
            diag_help(E(s), dg, "an empty slice is `@PLAIN ZERO`");
        e->type = s->t_poison;
        return;
    }
    if (n > to->count) {
        dg = diag_report(E(s), DIAG_E0331, e->brace.elems[to->count]->span,
                         "too many elements for `%s`: %zu given, %llu expected at most", type_name(to), n,
                         (unsigned long long)to->count);
        diag_primary_label(E(s), dg, "element %llu is beyond the end", (unsigned long long)to->count + 1u);
        if (!span_is_none(t->span)) diag_label(E(s), dg, t->span, "this is `%s`", type_name(to));
        diag_help(E(s), dg, "fewer elements than the length are zero-filled; more are an error");
        e->type = s->t_poison;
        return;
    }
    memset(&et, 0, sizeof et);
    et.kind = TGT_ELEM;
    et.type = to->elem;
    et.span = span_none();
    for (i = 0; i < n; i++) sema_expr_to(s, &e->brace.elems[i], &et);
    e->type = to;
}

void sema_expr_to(Sema *s, Expr **pe, const Target *t) {
    Expr *saved = s->brace_ok;
    if (!*pe) return;
    s->brace_ok = *pe;
    sema_expr(s, *pe);
    s->brace_ok = saved;
    sema_coerce(s, pe, t);
}

void sema_coerce(Sema *s, Expr **pe, const Target *t) {
    Expr *e = *pe;
    const Type *from, *to = type_unqual(t->type);
    if (!e) return;
    if (e->kind == EXPR_BRACE && !e->type) { /* M4: allowed by sema_expr_to */
        check_brace(s, e, t, to);
        return;
    }
    from = e->type;
    if (!from || !to || type_is_poison(from) || type_is_poison(to)) return;
    if (from == to) return;
    if (pending(from)) {
        if (conv_implicit(from, to)) materialize(s, e, to);
        else report_e0302(s, e, t);
        return;
    }
    if (from->kind == TY_UNTYPED_ZERO) { /* M4 'Z' */
        if (type_is_value(to)) materialize_ref(s, e, to);
        else report_e0302(s, e, t);
        return;
    }
    if (from->kind == TY_UNTYPED_STR) { /* M4 'L' 'P' 'N' */
        ConvCell c = conv_ref_cell(from, to);
        if (c == CONV_LIT_STR || c == CONV_LIT_PTR) {
            materialize_ref(s, e, to);
            return;
        }
        if (c == CONV_LIT_ARRAY && e->kind == EXPR_STRING && (t->kind == TGT_INIT || t->kind == TGT_ELEM)) {
            if (e->str_lit.len > to->count) {
                Diagnostic *dg = diag_report(E(s), DIAG_E0333, e->span,
                                             "string literal of %zu bytes does not fit in `%s`", e->str_lit.len,
                                             type_name(to));
                diag_primary_label(E(s), dg, "%zu bytes", e->str_lit.len);
                if (!span_is_none(t->span)) diag_label(E(s), dg, t->span, "this holds %llu",
                                                       (unsigned long long)to->count);
                diag_help(E(s), dg, "use `[%zu]u8` (or one more for a trailing NUL), or a `str`", e->str_lit.len);
                e->type = s->t_poison;
                return;
            }
            materialize_ref(s, e, to);
            return;
        }
        report_e0302(s, e, t);
        return;
    }
    if (conv_implicit(from, to)) {
        ConvCell c = conv_ref_cell(from, to);
        if (c == CONV_ARRAY_SLICE && !array_place_ok(s, e)) {
            e->type = s->t_poison;
            return;
        }
        wrap_conv(s, pe, to);
        return;
    }
    report_e0302(s, e, t);
}

/* Convert an operand to the operator's operand type `to` (an implicit
 * conversion conv_binary has already validated; untyped -> materialise). */
static void to_operand(Sema *s, Expr **pe, const Type *to) {
    Expr *e = *pe;
    if (!e || !e->type || !to || type_is_poison(e->type) || type_is_poison(to)) return;
    if (pending(to) || untyped_ref(to)) return; /* still pending */
    if (untyped_ref(e->type)) { /* M4: @PLAIN ZERO next to a pointer, a literal next to a str */
        materialize_ref(s, e, to);
        return;
    }
    if (pending(e->type)) {
        materialize(s, e, to);
        return;
    }
    wrap_conv(s, pe, to);
}

void sema_to_bool(Sema *s, Expr **pe, bool cond, const char *what) {
    Expr *e = *pe;
    const Type *t;
    if (!e) return;
    t = e->type;
    if (!t || type_is_poison(t) || type_is_bool(t)) return;
    if (t->kind == TY_UNTYPED_BOOL) {
        materialize(s, e, s->t_bool);
        return;
    }
    if (t->kind == TY_UNTYPED_INT) {
        /* no target: int, or i64 / u64 when a literal needs it */
        sema_default(s, pe, true);
        e = *pe;
        if (type_is_poison(e->type)) return;
        wrap_conv(s, pe, s->t_bool);
        return;
    }
    if (type_is_integer(t) || type_is_ptr(t)) { /* M4: a pointer is true unless null */
        wrap_conv(s, pe, s->t_bool);
        return;
    }
    if (t->kind == TY_UNTYPED_ZERO) {
        report_no_target(s, e);
        return;
    }
    {
        Diagnostic *dg = diag_report(E(s), cond ? DIAG_E0306 : DIAG_E0303, e->span,
                                     cond ? "%s needs a condition of type `bool`, an integer or a pointer, not %s"
                                          : "%s needs a `bool`, integer or pointer operand, not %s",
                                     what, tdesc(s, t));
        diag_primary_label(E(s), dg, "this is %s", tdesc(s, t));
        if (type_is_float(t) || untyped_float(t))
            diag_help(E(s), dg, "floats are not truth values; compare explicitly: `%s IT'S NOT A TUMOR 0.0`",
                      sema_span_text(s, e->span));
        else if (type_is_slice(t) || type_is_str(t))
            diag_help(E(s), dg, "test its length: `%s.len IT'S NOT A TUMOR 0`", sema_span_text(s, e->span));
        e->type = s->t_poison;
    }
}

void sema_condition(Sema *s, Expr **pe, const char *what) {
    if (!*pe) return;
    sema_expr(s, *pe);
    sema_to_bool(s, pe, true, what);
    sema_fold(s, *pe);
}

/* ---- names ------------------------------------------------------------------------------------ */

/* Names of the current function's values visible from the current scope,
 * in declaration order (suggestion candidates). */
static StrId suggest_visible(Sema *s, StrId name) {
    const FuncDecl *f;
    StrId *cands = NULL;
    size_t i;
    static const FuncDecl none;
    f = s->fn ? &s->fn->func : &none;
    for (i = 0; i < vec_len(f->locals); i++) {
        Symbol *l = f->locals[i];
        if (scope_lookup_value(s->scope, l->name) == l) vec_push(&s->c->arena, cands, l->name);
    }
    for (i = 0; i < vec_len(s->m->globals); i++) { /* M3: globals and constants */
        const Symbol *g = s->m->globals[i]->var.sym;
        if (g && scope_lookup_value(s->scope, g->name) == g) vec_push(&s->c->arena, cands, g->name);
    }
    return suggest_name(name, cands, vec_len(cands));
}

static StrId suggest_func(Sema *s, StrId name) {
    StrId *cands = NULL;
    size_t i;
    for (i = 0; i < vec_len(s->m->decls); i++) {
        const Decl *d = s->m->decls[i];
        if (d->kind == DECL_FUNC && d->func.name.name && sema_lookup_func(s, d->func.name.name) == d->func.sym) {
            vec_push(&s->c->arena, cands, d->func.name.name);
        }
    }
    return suggest_name(name, cands, vec_len(cands));
}

Symbol *sema_resolve_value(Sema *s, Expr *e, bool read) {
    Symbol *sym;
    StrId name = e->name.name;
    e->type = s->t_poison;
    if (!name) return NULL;
    sym = scope_lookup_value(s->scope, name);
    if (!sym) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0202, e->span, "VARIABLE: %s NOT DECLARED!", name);
        StrId sug = suggest_visible(s, name);
        Symbol *fn = sema_lookup_func(s, name);
        if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
        if (fn) {
            diag_note(E(s), dg, fn->decl_span, "`%s` is a method; methods and variables live in separate namespaces",
                      name);
        } else if (s->fn && s->fn->kind == DECL_FUNC && s->m->main) {
            /* 1.x let methods read main's locals through shared JVM slots. */
            size_t i;
            const FuncDecl *mf = &s->m->main->func;
            for (i = 0; i < vec_len(mf->locals); i++) {
                if (mf->locals[i]->name == name) {
                    diag_note(E(s), dg, mf->locals[i]->decl_span,
                              "`%s` is a variable of `IT'S SHOWTIME`; methods cannot see it (pass it as an argument)",
                              name);
                    break;
                }
            }
        }
        return NULL;
    }
    e->sym = sym;
    /* M4 (S26): an expression's type is unqualified; the object's qualifiers
     * are its place flags (S28) */
    e->type = sym->type ? type_unqual(sym->type) : s->t_poison;
    e->place = PL_NONE;
    if (sym->kind == SYM_VAR || sym->kind == SYM_PARAM || sym->kind == SYM_GLOBAL) {
        unsigned q = type_quals(sym->type);
        e->place = (uint8_t)(PL_PLACE | (q & TQ_CONST ? PL_READONLY : 0) | (q & TQ_VOLATILE ? PL_VOLATILE : 0));
    }
    if (read) {
        sym->used = true;
        if (sym->kind == SYM_VAR && !sema_block_is_open(s, sym->block_id)) sym->read_outside_block = true;
    }
    return sym;
}

/* ---- operators ------------------------------------------------------------------------------- */

static const char *op_text(Sema *s, Span op_span, BinOp op) {
    const char *t = sema_span_text(s, op_span);
    if (strcmp(t, "?") == 0) {
        const KeywordInfo *k = keyword_info(binop_phrase(op));
        return k ? k->phrase : binop_c_symbol(op);
    }
    return t;
}

/* A type to suggest for a cast that resolves an E0315 mix. */
static const Type *mix_suggestion(Sema *s, const Type *a, const Type *b) {
    const Type *u = type_is_unsigned(a) ? a : b;
    if (type_bits(u) < 64 && u->kind != TY_USIZE) return type_scalar(s->tt, TY_I64);
    return u;
}

/* Two pointers to the same type (or one to void) that differ only in their
 * pointee's qualifiers: `*const T` and `*volatile T` meet at `*const
 * volatile T` (C11 6.5.8 / 6.5.9 / 6.5.15 composite type), so they compare,
 * subtract and join in `IF IT BLEEDS`. NULL when that does not apply (conv's
 * own table already decides every other pair). */
static const Type *ptr_qual_join(Sema *s, const Type *a, const Type *b) {
    const Type *ua, *ub, *base;
    if (!type_is_ptr(a) || !type_is_ptr(b) || !a->elem || !b->elem) return NULL;
    if (type_quals(a->elem) == type_quals(b->elem)) return NULL;
    ua = type_unqual(a->elem);
    ub = type_unqual(b->elem);
    if (ua == ub) base = ua;
    else if (type_is_void(ua) && !type_is_void(ub)) base = ua;
    else if (type_is_void(ub) && !type_is_void(ua)) base = ub;
    else return NULL;
    return type_ptr(s->c, type_qualified(s->c, base, type_quals(a->elem) | type_quals(b->elem)));
}

static void report_operand_error(Sema *s, DiagCode err, Span op_span, BinOp op, Expr *l, Expr *r, bool bad_rhs,
                                 const char *ctx) {
    const char *ot = op_text(s, op_span, op);
    Diagnostic *dg;
    if (err == DIAG_E0303) {
        Expr *bad = bad_rhs ? r : l;
        dg = diag_report(E(s), DIAG_E0303, bad->span, "`%s` is not defined for %s", ot, tdesc(s, bad->type));
        diag_primary_label(E(s), dg, "this is %s", tdesc(s, bad->type));
        if (type_is_bool(bad->type))
            diag_help(E(s), dg, "convert it first: `I'M A COP YOU IDIOT(i32, %s)`", sema_span_text(s, bad->span));
        else if (type_is_void_ptr(bad->type) && (op == BIN_ADD || op == BIN_SUB))
            diag_help(E(s), dg, "`*void` has no element size; cast it first: `I'M A COP YOU IDIOT(*u8, %s)`",
                      sema_span_text(s, bad->span));
        else if (type_is_ptr(bad->type))
            diag_help(E(s), dg, "pointers support `+` / `-` with an integer, `-` of two pointers and comparisons");
        else if (bad->type && bad->type->kind == TY_UNTYPED_ZERO)
            diag_help(E(s), dg, "`@PLAIN ZERO` is an operand only of `==` / `!=` next to a pointer");
        return;
    }
    if (err == DIAG_E0336) { /* M4 */
        const Expr *agg = type_is_aggregate(l->type) || (l->type && l->type->kind == TY_UNTYPED_STR) ? l : r;
        dg = diag_report(E(s), DIAG_E0336, op_span, "`%s` cannot compare %s", ot, tdesc(s, agg->type));
        diag_label(E(s), dg, l->span, "this is %s", tdesc(s, l->type));
        diag_label(E(s), dg, r->span, "this is %s", tdesc(s, r->type));
        diag_note(E(s), dg, span_none(), "arrays, slices and `str` have no built-in comparison");
        diag_help(E(s), dg, "compare their lengths and elements in a loop (byte comparison of strings comes with "
                            "std/str.eq)");
        return;
    }
    if (err == DIAG_E0332) { /* M4: @PLAIN ZERO on both sides */
        dg = diag_report(E(s), DIAG_E0332, op_span, "`%s` of two `@PLAIN ZERO`s: neither side has a type", ot);
        diag_primary_label(E(s), dg, "the zero value of which type?");
        return;
    }
    if (err == DIAG_E0315) {
        const Type *sug = mix_suggestion(s, l->type, r->type);
        dg = diag_report(E(s), DIAG_E0315, op_span, "cannot mix signed and unsigned operands in %s: `%s` and `%s`",
                         ctx ? ctx : arena_printf(&s->c->arena, "`%s`", ot), type_name(l->type), type_name(r->type));
        diag_label(E(s), dg, l->span, "this is `%s`", type_name(l->type));
        diag_label(E(s), dg, r->span, "this is `%s`", type_name(r->type));
        diag_note(E(s), dg, span_none(),
                  "an unsigned operand converts implicitly only to a strictly wider signed type");
        diag_help(E(s), dg, "cast one side, e.g. `I'M A COP YOU IDIOT(%s, %s)`", type_name(sug),
                  sema_span_text(s, type_is_signed(sug) == type_is_signed(l->type) ? r->span : l->span));
        return;
    }
    if (err == DIAG_E0312) {
        const Expr *fl = type_is_float(l->type) || untyped_float(l->type) ? l : r, *in = fl == l ? r : l;
        dg = diag_report(E(s), DIAG_E0312, op_span, "cannot mix floating-point and integer operands in %s: %s and %s",
                         ctx ? ctx : arena_printf(&s->c->arena, "`%s`", ot), tdesc(s, l->type), tdesc(s, r->type));
        diag_label(E(s), dg, l->span, "this is %s", tdesc(s, l->type));
        diag_label(E(s), dg, r->span, "this is %s", tdesc(s, r->type));
        diag_note(E(s), dg, span_none(), "an integer never converts implicitly to a float, nor a float to an integer");
        if (type_is_float(fl->type))
            diag_help(E(s), dg, "convert the integer: `I'M A COP YOU IDIOT(%s, %s)`", type_name(fl->type),
                      sema_span_text(s, in->span));
        else
            diag_help(E(s), dg, "convert one operand with `I'M A COP YOU IDIOT(T, ...)`");
        return;
    }
    dg = diag_report(E(s), DIAG_E0313, op_span, "mismatched operand types in %s: %s and %s",
                     ctx ? ctx : arena_printf(&s->c->arena, "`%s`", ot), tdesc(s, l->type), tdesc(s, r->type));
    diag_label(E(s), dg, l->span, "this is %s", tdesc(s, l->type));
    diag_label(E(s), dg, r->span, "this is %s", tdesc(s, r->type));
    if ((type_is_ptr(l->type) && !type_is_ptr(r->type)) || (type_is_ptr(r->type) && !type_is_ptr(l->type)))
        diag_help(E(s), dg, "to test for null compare with `@PLAIN ZERO`; to compare addresses as numbers cast the "
                            "pointer: `I'M A COP YOU IDIOT(usize, p)`");
    else if (type_is_ptr(l->type) && type_is_ptr(r->type) && l->type->elem && r->type->elem) {
        /* the suggested cast keeps every qualifier of both pointees */
        const Type *to = type_ptr(s->c, type_qualified(s->c, type_unqual(l->type->elem),
                                                       type_quals(l->type->elem) | type_quals(r->type->elem)));
        diag_help(E(s), dg, "pointers to different types do not mix; cast one: `I'M A COP YOU IDIOT(%s, %s)`",
                  type_name(to), sema_span_text(s, r->span));
    }
    else
        diag_help(E(s), dg, "convert one operand with `I'M A COP YOU IDIOT(T, ...)`");
}

/* Default type of a pending operand whose operator's result is concrete
 * (comparisons, which give bool whatever their operands are, so no target
 * reaches the operands): untyped bool == untyped bool -> bool; untyped
 * integers -> the first of int, i64, u64 that holds every literal of BOTH
 * operands, so `2147483648 == 2147483648` compares exactly (the same rule
 * as print arguments and conditions; sema.h "no target"). `other` is the
 * other operand (or NULL). */
static void settle_operand(Sema *s, Expr **pe, const Type *typing, const Expr *other) {
    if (untyped_float(typing)) {
        materialize(s, *pe, s->t_f64);
        return;
    }
    if (!typing || !untyped_num(typing)) {
        to_operand(s, pe, typing);
        return;
    }
    if (typing->kind == TY_UNTYPED_BOOL && (*pe)->type && (*pe)->type->kind == TY_UNTYPED_BOOL)
        materialize(s, *pe, s->t_bool);
    else materialize(s, *pe, pick_default2(s, *pe, other, true));
}

static const Type *check_binary(Sema *s, Expr *e) {
    BinOp op = e->binary.op;
    OpClass k = binop_class(op);
    const Type *lt, *rt;
    OpTyping ty;
    DiagCode err = DIAG_E0303;
    bool bad_rhs = false;
    if (!e->binary.lhs || !e->binary.rhs) return s->t_poison;
    lt = sema_expr(s, e->binary.lhs);
    rt = sema_expr(s, e->binary.rhs);
    if (type_is_poison(lt) || type_is_poison(rt)) return s->t_poison;
    if (k == OPC_NONE) return s->t_poison;
    if (!conv_binary(s->tt, op, lt, rt, &ty, &err, &bad_rhs)) {
        /* M4: *const T vs *volatile T meet at *const volatile T */
        const Type *j = (k == OPC_EQ || k == OPC_REL || op == BIN_SUB) ? ptr_qual_join(s, lt, rt) : NULL;
        if (!j || !conv_binary(s->tt, op, j, j, &ty, NULL, NULL)) {
            report_operand_error(s, err, e->binary.op_span, op, e->binary.lhs, e->binary.rhs, bad_rhs, NULL);
            return s->t_poison;
        }
    }
    if (k == OPC_LOGICAL) {
        const char *ot = arena_printf(&s->c->arena, "`%s`", op_text(s, e->binary.op_span, op));
        sema_to_bool(s, &e->binary.lhs, false, ot);
        sema_to_bool(s, &e->binary.rhs, false, ot);
        return s->t_bool;
    }
    if (pending(ty.result)) {
        /* every operand is untyped: the tree stays pending; a shift count
         * takes its own type (an untyped count: int) now */
        if (k == OPC_SHIFT) to_operand(s, &e->binary.rhs, ty.rhs);
        return ty.result;
    }
    if (k == OPC_SHIFT) {
        settle_operand(s, &e->binary.lhs, ty.lhs, NULL);
        to_operand(s, &e->binary.rhs, ty.rhs);
    } else {
        /* both pending (a comparison of constants): one type for both
         * (M3: f64 when either is an untyped float) */
        const Type *both = untyped_float(ty.lhs) || untyped_float(ty.rhs) ? s->t_f64
                           : untyped_num(ty.lhs) && untyped_num(ty.rhs) &&
                                   !(ty.lhs->kind == TY_UNTYPED_BOOL && ty.rhs->kind == TY_UNTYPED_BOOL)
                               ? pick_default2(s, e->binary.lhs, e->binary.rhs, true)
                               : NULL;
        settle_operand(s, &e->binary.lhs, both ? both : ty.lhs, NULL);
        settle_operand(s, &e->binary.rhs, both ? both : ty.rhs, NULL);
    }
    if (type_is_poison(e->binary.lhs->type) || type_is_poison(e->binary.rhs->type)) return s->t_poison;
    return ty.result;
}

/* ---- M4: address-of and dereference ----------------------------------------------------- */

/* E0324: `e` has no address / cannot be assigned. `what` is the attempted
 * operation ("take the address of", "assign to"). */
static void report_not_place(Sema *s, const Expr *e, const char *what) {
    Diagnostic *dg;
    const char *txt = sema_span_text(s, e->span);
    if (e->kind == EXPR_NAME && e->sym && e->sym->kind == SYM_CONST) {
        dg = diag_report(E(s), DIAG_E0324, e->span, "cannot %s constant `%s`", what, e->sym->name);
        diag_primary_label(E(s), dg, "an `ICE TO SEE YOU` constant is a value, not an object");
        diag_note(E(s), dg, e->sym->decl_span, "`%s` declared here", e->sym->name);
        diag_help(E(s), dg, "declare it with `HEY CHRISTMAS TREE` to give it storage");
        return;
    }
    dg = diag_report(E(s), DIAG_E0324, e->span, "cannot %s `%s`: it is not a place", what, txt);
    switch (e->kind) {
    case EXPR_INT: case EXPR_FLOAT: case EXPR_BOOL: case EXPR_ZERO: case EXPR_BRACE:
        diag_primary_label(E(s), dg, "a literal has no storage");
        break;
    case EXPR_STRING:
        diag_primary_label(E(s), dg, "a string literal is already a `str` / `*const u8`");
        break;
    case EXPR_CALL:
        diag_primary_label(E(s), dg, "a call's result is a temporary");
        diag_help(E(s), dg, "store it in a variable first");
        break;
    case EXPR_SLICE:
        diag_primary_label(E(s), dg, "a slice expression is a temporary `{ptr, len}` value");
        break;
    case EXPR_INDEX:
        diag_primary_label(E(s), dg, "an element of a temporary array");
        diag_help(E(s), dg, "store the array in a variable first");
        break;
    default:
        diag_primary_label(E(s), dg, "this value is a temporary");
        break;
    }
}

/* &e (S28): e must be a place; the pointee keeps its qualifiers. */
static const Type *check_addr(Sema *s, Expr *e) {
    Expr *o = e->unary.operand;
    const Type *t;
    unsigned q;
    s->const_place_ok = s->const_ctx; /* `&g` in a global initialiser */
    t = sema_expr(s, o);
    s->const_place_ok = false;
    if (type_is_poison(t)) return s->t_poison;
    if (!(o->place & PL_PLACE)) {
        report_not_place(s, o, "take the address of");
        return s->t_poison;
    }
    q = (o->place & PL_READONLY ? TQ_CONST : 0u) | (o->place & PL_VOLATILE ? TQ_VOLATILE : 0u);
    return type_ptr(s->c, type_qualified(s->c, t, q));
}

/* *p (S28): p a pointer to a non-void type; a place with the pointee's
 * qualifiers. */
static const Type *check_deref(Sema *s, Expr *e) {
    Expr *o = e->unary.operand;
    const Type *t = sema_expr(s, o);
    OpTyping ty;
    DiagCode err = DIAG_E0327;
    if (type_is_poison(t)) return s->t_poison;
    if (!conv_unary(s->tt, UN_DEREF, t, &ty, &err)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0327, o->span, "cannot dereference %s", tdesc(s, t));
        diag_primary_label(E(s), dg, "this is %s", tdesc(s, t));
        if (type_is_void_ptr(t))
            diag_help(E(s), dg, "`*void` points to no particular type; cast it first: `I'M A COP YOU IDIOT(*u8, %s)`",
                      sema_span_text(s, o->span));
        else if (type_is_array(t) || type_is_slice(t) || type_is_str(t))
            diag_help(E(s), dg, "index it instead: `%s[0]`", sema_span_text(s, o->span));
        return s->t_poison;
    }
    {
        unsigned q = type_quals(t->elem);
        e->place = (uint8_t)(PL_PLACE | (q & TQ_CONST ? PL_READONLY : 0) | (q & TQ_VOLATILE ? PL_VOLATILE : 0));
    }
    return ty.result;
}

static const Type *check_unary(Sema *s, Expr *e) {
    const Type *ot;
    OpTyping ty;
    DiagCode err = DIAG_E0303;
    if (!e->unary.operand) return s->t_poison;
    if (e->unary.op == UN_ADDR) return check_addr(s, e);
    if (e->unary.op == UN_DEREF) return check_deref(s, e);
    ot = sema_expr(s, e->unary.operand);
    if (type_is_poison(ot)) return s->t_poison;
    if (e->unary.op == UN_NOT) {
        const char *what = arena_printf(&s->c->arena, "`%s`", sema_span_text(s, e->unary.op_span));
        sema_to_bool(s, &e->unary.operand, false, what);
        return type_is_poison(e->unary.operand->type) ? s->t_poison : s->t_bool;
    }
    if (!conv_unary(s->tt, e->unary.op, ot, &ty, &err)) {
        Diagnostic *dg = diag_report(E(s), err, e->unary.operand->span, "`%s` is not defined for %s",
                                     sema_span_text(s, e->unary.op_span), tdesc(s, ot));
        diag_primary_label(E(s), dg, "this is %s", tdesc(s, ot));
        return s->t_poison;
    }
    if (pending(ty.result)) return ty.result; /* pending (an untyped bool operand counts as 1 / 0) */
    to_operand(s, &e->unary.operand, ty.lhs);
    return ty.result;
}

static const Type *check_ternary(Sema *s, Expr *e) {
    const Type *a, *b, *common;
    DiagCode err = DIAG_E0313;
    if (!e->ternary.cond || !e->ternary.then_ || !e->ternary.else_) return s->t_poison;
    sema_expr(s, e->ternary.cond);
    sema_to_bool(s, &e->ternary.cond, true, "`IF IT BLEEDS`");
    a = sema_expr(s, e->ternary.then_);
    b = sema_expr(s, e->ternary.else_);
    if (type_is_poison(a) || type_is_poison(b) || type_is_poison(e->ternary.cond->type)) return s->t_poison;
    /* M4: string literals choose as `str` values */
    if (a->kind == TY_UNTYPED_STR && (b->kind == TY_UNTYPED_STR || type_is_str(b))) {
        materialize_ref(s, e->ternary.then_, s->t_str);
        a = s->t_str;
    }
    if (b->kind == TY_UNTYPED_STR && type_is_str(a)) {
        materialize_ref(s, e->ternary.else_, s->t_str);
        b = s->t_str;
    }
    common = conv_common(s->tt, a, b, &err);
    if (!common) common = ptr_qual_join(s, a, b); /* M4: *const T / *volatile T */
    if (!common) {
        /* M4: an array place and a slice of its element type meet at the
         * slice (the implicit [N]T -> []T of the array branch, which must
         * be a place, as in any other conversion: E0335 / E0325) */
        Expr *arr = NULL;
        if (type_is_slice(b) && conv_ref_cell(a, b) == CONV_ARRAY_SLICE) arr = e->ternary.then_;
        else if (type_is_slice(a) && conv_ref_cell(b, a) == CONV_ARRAY_SLICE) arr = e->ternary.else_;
        if (arr) {
            if (!array_place_ok(s, arr)) return s->t_poison;
            common = type_is_slice(a) ? a : b;
        }
    }
    if (!common) {
        report_operand_error(s, err, e->ternary.else_span, BIN_NONE, e->ternary.then_, e->ternary.else_, false,
                             "the branches of `IF IT BLEEDS`");
        return s->t_poison;
    }
    if (pending(common) || untyped_ref(common)) return common; /* pending (M4: two @PLAIN ZEROs) */
    to_operand(s, &e->ternary.then_, common);
    to_operand(s, &e->ternary.else_, common);
    return common;
}

static const Type *check_cast(Sema *s, Expr *e) {
    const Type *to = sema_value_type(s, e->cast.to, "a cast"), *from;
    if (!e->cast.operand) return s->t_poison;
    from = sema_expr(s, e->cast.operand);
    if (!to || type_is_poison(to)) return s->t_poison;
    if (type_is_poison(from)) return to;
    if (!type_is_value(to) || !conv_cast_ok(from, to)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0304, e->span, "invalid cast from %s to `%s`", tdesc(s, from),
                                     type_name(to));
        diag_label(E(s), dg, e->cast.operand->span, "this is %s", tdesc(s, from));
        if (from->kind == TY_UNTYPED_STR)
            diag_help(E(s), dg, "a string literal is a `str` or a `*const u8`; its bytes are read-only");
        else if (type_is_bool(to) && (type_is_float(from) || untyped_float(from)))
            diag_help(E(s), dg, "floats are not truth values; compare: `%s IT'S NOT A TUMOR 0.0`",
                      sema_span_text(s, e->cast.operand->span));
        else if (type_is_float(to) && (type_is_bool(from) || from->kind == TY_UNTYPED_BOOL))
            diag_help(E(s), dg, "cast through an integer: `I'M A COP YOU IDIOT(%s, I'M A COP YOU IDIOT(i32, %s))`",
                      type_name(to), sema_span_text(s, e->cast.operand->span));
        else if (type_is_ptr(from) && type_is_bool(to))
            diag_help(E(s), dg, "compare with null: `%s IT'S NOT A TUMOR @PLAIN ZERO`",
                      sema_span_text(s, e->cast.operand->span));
        else if (type_is_ptr(from) && type_is_numeric(to))
            diag_help(E(s), dg, "a pointer converts only to `usize` / `isize`: `I'M A COP YOU IDIOT(%s, "
                                "I'M A COP YOU IDIOT(usize, %s))`",
                      type_name(to), sema_span_text(s, e->cast.operand->span));
        else if (type_is_ptr(to) && type_is_numeric(from))
            diag_help(E(s), dg, "only `usize` / `isize` convert to a pointer: `I'M A COP YOU IDIOT(%s, "
                                "I'M A COP YOU IDIOT(usize, %s))`",
                      type_name(to), sema_span_text(s, e->cast.operand->span));
        else if (type_is_str(from) && type_is_slice(to))
            diag_help(E(s), dg, "a `str`'s bytes are read-only; copy them into a `[]u8`");
        else if (type_is_slice(from) && type_is_ptr(to))
            diag_help(E(s), dg, "a slice's pointer is `%s.ptr`", sema_span_text(s, e->cast.operand->span));
        return to;
    }
    if (untyped_ref(from)) {
        /* M4: @PLAIN ZERO / a string literal at the cast's type ('Z' 'L' 'P') */
        materialize_ref(s, e->cast.operand, to);
    } else if (untyped_float(from)) {
        /* to a float: the constant at that type (one rounding); to an
         * integer: as f64, then saturating (§4.2) */
        materialize(s, e->cast.operand, type_is_float(to) ? to : s->t_f64);
    } else if (from->kind == TY_UNTYPED_BOOL) {
        materialize(s, e->cast.operand, type_is_bool(to) ? to : s->t_bool);
    } else if (from->kind == TY_UNTYPED_INT && type_is_float(to)) {
        /* a float target: the kind rule, as for any float context - folded
         * exactly as an integer, converted once (`I'M A COP YOU IDIOT(f64,
         * 1 << 70)` is 2^70, `(f64, 1 / 0)` is E0316) */
        materialize(s, e->cast.operand, to);
    } else if (from->kind == TY_UNTYPED_INT && type_is_ptr(to)) {
        /* M4 'U': an integer constant becomes an address as a usize (S27) */
        materialize(s, e->cast.operand, s->t_usize);
    } else if (from->kind == TY_UNTYPED_INT) {
        /* to an integer: the constant is taken as i64 (u64 if it needs it),
         * then converted like any value: I'M A COP YOU IDIOT(u8, 300) is 44 */
        const Type *i64 = type_scalar(s->tt, TY_I64), *u64 = type_scalar(s->tt, TY_U64);
        materialize(s, e->cast.operand, leaves_fit(s, e->cast.operand, i64) ? i64
                                        : leaves_fit(s, e->cast.operand, u64) ? u64 : i64);
    } else if (conv_ref_cell(from, to) == CONV_ARRAY_SLICE) {
        /* M4 'A' by cast: the same EXPR_CONV as the implicit conversion
         * (S27), so the cast itself is an identity */
        if (!array_place_ok(s, e->cast.operand)) return s->t_poison;
        wrap_conv(s, &e->cast.operand, to);
    }
    return to;
}

static const Type *check_intrinsic(Sema *s, Expr *e) {
    const Type *t;
    if (e->intrinsic.which != INTR_MIN && e->intrinsic.which != INTR_MAX) return s->t_poison; /* E0009 / E0199 */
    t = sema_type_expr(s, e->intrinsic.type_arg);
    if (!t) return s->t_poison;
    if (type_is_float(t)) { /* M3: the finite extremes (S25) */
        e->cv.known = true;
        e->cv.bits = 0;
        e->cv.f = e->intrinsic.which == INTR_MIN ? -type_float_max(t) : type_float_max(t);
        return t;
    }
    if (!type_is_integer(t)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0303, e->intrinsic.type_arg->span, "`@%s` needs an integer or floating-point type, not `%s`",
                                     e->intrinsic.name ? e->intrinsic.name : (e->intrinsic.which == INTR_MIN ? "min" : "max"),
                                     type_name(t));
        diag_primary_label(E(s), dg, "this is `%s`", type_name(t));
        if (type_is_bool(t)) diag_help(E(s), dg, "for bool write `@I LIED` / `@NO PROBLEMO`");
        return s->t_poison;
    }
    e->cv.known = true;
    e->cv.bits = e->intrinsic.which == INTR_MIN ? type_min_bits(t) : type_max_bits(t);
    return t;
}

/* Only statements hold these (STMT_CALL, ASSIGN_CHAIN); the parser never
 * puts them in an expression, so this is defensive. */
static const Type *not_an_operand(Sema *s, const Expr *e) {
    Diagnostic *dg = diag_report(E(s), DIAG_E0199, e->span, "this form cannot be used inside an expression");
    diag_help(E(s), dg, "call it on its own line: `GET YOUR ASS TO MARS r` / `DO IT NOW f a b`, or write `f(a, b)`");
    return s->t_poison;
}

/* ---- M4: indexing, slicing, members, heap ------------------------------------------------- */

/* An index, slice bound or allocation count (S30): any concrete integer
 * type, never converted; an untyped constant becomes i64 (u64 when a
 * literal needs it). false after an error (reported). */
static bool index_operand(Sema *s, Expr **pe, const char *what) {
    const Type *t = sema_expr(s, *pe);
    Diagnostic *dg;
    if (type_is_poison(t)) return false;
    if (t && t->kind == TY_UNTYPED_INT) {
        materialize(s, *pe, int_tree_type(s, *pe));
        return !type_is_poison((*pe)->type);
    }
    if (type_is_integer(t)) return true;
    dg = diag_report(E(s), DIAG_E0302, (*pe)->span, "mismatched types: %s must be an integer, not %s", what, tdesc(s, t));
    diag_primary_label(E(s), dg, "this is %s", tdesc(s, t));
    if (type_is_bool(t) || type_is_float(t) || untyped_float(t) || (t && t->kind == TY_UNTYPED_BOOL))
        diag_help(E(s), dg, "convert it: `I'M A COP YOU IDIOT(usize, %s)`", sema_span_text(s, (*pe)->span));
    (*pe)->type = s->t_poison;
    return false;
}

/* The value of a known index / bound as an exact integer. */
static Exact known_value(const Expr *e) { return exact_of_bits(e->type, e->cv.bits); }

/* E0328 for indexing / slicing a type that cannot be. */
static void report_not_indexable(Sema *s, const Expr *base, Span at, bool slice) {
    const Type *t = base->type;
    Diagnostic *dg = diag_report(E(s), DIAG_E0328, at, "cannot %s %s", slice ? "slice" : "index", tdesc(s, t));
    diag_label(E(s), dg, base->span, "this is %s", tdesc(s, t));
    if (type_is_void_ptr(t))
        diag_help(E(s), dg, "`*void` has no element type; cast it first: `I'M A COP YOU IDIOT(*u8, %s)`",
                  sema_span_text(s, base->span));
    else
        diag_help(E(s), dg, "arrays `[N]T`, slices `[]T`, `str` and pointers `*T` can be %s",
                  slice ? "sliced" : "indexed");
}

/* a[i] (S30). */
static const Type *check_index(Sema *s, Expr *e) {
    Expr *b = e->index.base;
    const Type *bt;
    bool ok, lit = false;
    size_t lit_len = 0;
    if (!b || !e->index.index) return s->t_poison;
    s->const_place_ok = s->const_ctx; /* `&g[2]` in a global initialiser */
    bt = sema_expr(s, b);
    s->const_place_ok = false;
    if (bt && bt->kind == TY_UNTYPED_STR) { /* "abc"[1]: its length is known */
        lit = b->kind == EXPR_STRING;
        lit_len = lit ? b->str_lit.len : 0;
        materialize_ref(s, b, s->t_str);
        bt = s->t_str;
    }
    ok = index_operand(s, &e->index.index, "an index");
    if (type_is_poison(bt) || !ok) return s->t_poison;
    if (bt->kind == TY_SLICE || bt->kind == TY_STR) {
        /* a known index that can never be in range: E0329 in every mode
         * (negative, or past the end of a string literal) */
        Expr *ix = e->index.index;
        fold_here(s, ix);
        if (ix->cv.known) {
            Exact v = known_value(ix);
            if (v.neg || (lit && v.mag >= lit_len)) {
                Diagnostic *dg = diag_report(E(s), DIAG_E0329, ix->span, "index %s is out of range for %s",
                                             exact_str(&s->c->arena, v), lit ? "this string literal" : tdesc(s, bt));
                if (v.neg) diag_primary_label(E(s), dg, "an index is never negative");
                else if (lit_len == 0) diag_primary_label(E(s), dg, "the literal has no bytes");
                else
                    diag_primary_label(E(s), dg, "the valid indexes are 0 to %llu",
                                       (unsigned long long)(lit_len - 1u));
                if (lit) diag_label(E(s), dg, b->span, "this literal is %llu bytes long", (unsigned long long)lit_len);
                else diag_label(E(s), dg, b->span, "this is %s", tdesc(s, bt));
                return s->t_poison;
            }
        }
    }
    switch (bt->kind) {
    case TY_ARRAY: {
        Expr *ix = e->index.index;
        fold_here(s, ix);
        if (ix->cv.known) {
            Exact v = known_value(ix);
            if (v.neg || v.mag >= bt->count) {
                Diagnostic *dg = diag_report(E(s), DIAG_E0329, ix->span, "index %s is out of range for `%s`",
                                             exact_str(&s->c->arena, v), type_name(bt));
                diag_primary_label(E(s), dg, "the valid indexes are 0 to %llu", (unsigned long long)(bt->count - 1u));
                diag_label(E(s), dg, b->span, "this is `%s`", type_name(bt));
                return s->t_poison;
            }
            e->index.check = ACHK_NONE;
        } else {
            e->index.check = ACHK_BOUNDS;
        }
        e->place = b->place; /* an element of an array place is a place like it */
        return bt->elem;
    }
    case TY_SLICE:
        e->index.check = ACHK_BOUNDS;
        e->place = PL_PLACE;
        return bt->elem;
    case TY_STR:
        e->index.check = ACHK_BOUNDS;
        e->place = PL_PLACE | PL_READONLY; /* str bytes are read-only */
        return s->t_u8;
    case TY_PTR:
        if (type_is_void_ptr(bt)) break;
        e->index.check = ACHK_POINTER;
        {
            unsigned q = type_quals(bt->elem);
            e->place = (uint8_t)(PL_PLACE | (q & TQ_CONST ? PL_READONLY : 0) | (q & TQ_VOLATILE ? PL_VOLATILE : 0));
        }
        return type_unqual(bt->elem);
    default:
        break;
    }
    report_not_indexable(s, b, e->index.lbracket, false);
    return s->t_poison;
}

/* a[lo:hi] (S32). */
static const Type *check_slice(Sema *s, Expr *e) {
    Expr *b = e->slice.base, *lo, *hi;
    const Type *bt;
    bool ok = true, have_lo, have_hi, has_cap = false;
    uint64_t cap = 0; /* the known length: an array's N, a string literal's bytes */
    Exact vlo, vhi;
    if (!b) return s->t_poison;
    s->const_place_ok = s->const_ctx;
    bt = sema_expr(s, b);
    s->const_place_ok = false;
    if (bt && bt->kind == TY_UNTYPED_STR) {
        if (b->kind == EXPR_STRING) {
            has_cap = true;
            cap = b->str_lit.len;
        }
        materialize_ref(s, b, s->t_str);
        bt = s->t_str;
    }
    if (e->slice.lo) ok = index_operand(s, &e->slice.lo, "a slice bound") && ok;
    if (e->slice.hi) ok = index_operand(s, &e->slice.hi, "a slice bound") && ok;
    if (type_is_poison(bt) || !ok) return s->t_poison;
    lo = e->slice.lo;
    hi = e->slice.hi;
    if (lo) fold_here(s, lo);
    if (hi) fold_here(s, hi);
    e->slice.check = ACHK_BOUNDS;
    if (type_is_ptr(bt) && !type_is_void_ptr(bt)) {
        Diagnostic *dg;
        if (!lo || !hi) {
            dg = diag_report(E(s), DIAG_E0328, e->slice.colon_span,
                             "slicing a pointer needs both bounds: `%s[lo:hi]`", sema_span_text(s, b->span));
            diag_primary_label(E(s), dg, "a pointer has no length to default to");
            diag_help(E(s), dg, "write the bounds: `%s[0:n]`", sema_span_text(s, b->span));
            return s->t_poison;
        }
        if (type_quals(bt->elem)) {
            dg = diag_report(E(s), DIAG_E0325, e->slice.lbracket, "cannot slice `%s`: a `[]T` would drop `%s`",
                             type_name(bt), qual_words_of(type_quals(bt->elem)));
            diag_label(E(s), dg, b->span, "this is `%s`", type_name(bt));
            diag_help(E(s), dg, "slice elements are never qualified; cast the pointer first if writing is intended");
            return s->t_poison;
        }
        e->slice.check = ACHK_NONE; /* never checked (§4.8) */
        return type_slice(s->c, type_unqual(bt->elem));
    }
    if (!type_is_array(bt) && !type_is_slice(bt) && !type_is_str(bt)) {
        report_not_indexable(s, b, e->slice.lbracket, true);
        return s->t_poison;
    }
    if (type_is_array(bt) && !array_place_ok(s, b)) return s->t_poison;
    if (type_is_array(bt)) {
        has_cap = true;
        cap = bt->count;
    }
    /* known bounds: E0329 when outside the known length (or negative, or
     * crossed) */
    have_lo = !lo || lo->cv.known;
    have_hi = !hi || hi->cv.known;
    vlo = lo && lo->cv.known ? known_value(lo) : exact_of_bits(s->t_usize, 0);
    vhi = hi && hi->cv.known ? known_value(hi) : exact_of_bits(s->t_usize, cap);
    {
        const Expr *bad = NULL;
        const char *what = has_cap && !type_is_array(bt) ? "this string literal"
                                                         : arena_printf(&s->c->arena, "`%s`", type_name(bt));
        if (lo && lo->cv.known && vlo.neg) bad = lo;
        else if (hi && hi->cv.known && vhi.neg) bad = hi;
        else if (has_cap && lo && lo->cv.known && vlo.mag > cap) bad = lo;
        else if (has_cap && hi && hi->cv.known && vhi.mag > cap) bad = hi;
        if (!bad && lo && hi && lo->cv.known && hi->cv.known && exact_cmp(vlo, vhi) > 0) {
            /* both bounds in range on their own, but crossed */
            Diagnostic *dg = diag_report(E(s), DIAG_E0329, hi->span, "slice bounds are crossed: lo %s > hi %s",
                                         exact_str(&s->c->arena, vlo), exact_str(&s->c->arena, vhi));
            diag_primary_label(E(s), dg, "hi is %s", exact_str(&s->c->arena, vhi));
            diag_label(E(s), dg, lo->span, "lo is %s", exact_str(&s->c->arena, vlo));
            diag_note(E(s), dg, span_none(), "a slice `x[lo:hi]` needs lo <= hi");
            return s->t_poison;
        }
        if (bad) {
            Diagnostic *dg = diag_report(E(s), DIAG_E0329, bad->span, "slice bound %s is out of range for %s",
                                         exact_str(&s->c->arena, known_value(bad)), what);
            if (has_cap)
                diag_primary_label(E(s), dg, "the bounds must satisfy 0 <= lo <= hi <= %llu", (unsigned long long)cap);
            else
                diag_primary_label(E(s), dg, "the bounds must satisfy 0 <= lo <= hi <= len");
            return s->t_poison;
        }
    }
    if (type_is_array(bt)) {
        if (have_lo && have_hi) e->slice.check = ACHK_NONE;
        return type_slice(s->c, bt->elem);
    }
    return bt; /* []T or str */
}

/* x.len / x.ptr (S33); members auto-dereference one pointer. */
static const Type *check_member(Sema *s, Expr *e) {
    Expr *b = e->member.base;
    const Type *bt, *vt;
    const char *name = e->member.name.name;
    Diagnostic *dg;
    uint32_t effects;
    if (!b) return s->t_poison;
    /* the base of an array's .len is not evaluated unless it calls or
     * allocates: in a const context its names may be variables (`g.len`
     * sizes an array) */
    s->const_place_ok = s->const_ctx;
    effects = s->effects_seen;
    bt = sema_expr(s, b);
    s->const_place_ok = false;
    if (bt && bt->kind == TY_UNTYPED_STR) {
        materialize_ref(s, b, s->t_str);
        bt = s->t_str;
    }
    if (type_is_poison(bt) || !name) return s->t_poison;
    vt = bt;
    if (type_is_ptr(bt) && type_is_aggregate(type_unqual(bt->elem))) {
        e->member.auto_deref = true;
        vt = type_unqual(bt->elem);
    }
    if (!type_is_aggregate(vt)) {
        /* Nothing an M4 program can name has members besides arrays,
         * slices and str (records arrive in M5, and a scalar, an untyped
         * constant, @PLAIN ZERO or a pointer to a pointer will never have
         * any): a definitive E0334, not E0199. */
        dg = diag_report(E(s), DIAG_E0334, e->member.name.span, "no member `%s` on %s", name, tdesc(s, bt));
        diag_primary_label(E(s), dg, "%s has no members", tdesc(s, bt));
        diag_label(E(s), dg, b->span, "this is %s", tdesc(s, bt));
        if (type_is_ptr(bt) && type_is_ptr(type_unqual(bt->elem)) &&
            type_is_aggregate(type_unqual(type_unqual(bt->elem)->elem)))
            diag_help(E(s), dg, "members auto-dereference one pointer only; dereference the other explicitly: "
                                "`(*%s).%s`", sema_span_text(s, b->span), name);
        else
            diag_note(E(s), dg, span_none(), "only arrays (`.len`), slices and `str` (`.len`, `.ptr`) have members, "
                                             "also through one pointer");
        return s->t_poison;
    }
    if (strcmp(name, "len") == 0) {
        e->member.which = MEMBER_LEN;
        /* S31: a constant; the base is not evaluated - unless it contains
         * a call or an allocation (Go's rule for len): then lowering
         * evaluates the base for its effects and gives the constant */
        if (type_is_array(vt) && effects == s->effects_seen) {
            e->cv.known = true;
            e->cv.bits = vt->count;
        }
        return s->t_usize;
    }
    if (strcmp(name, "ptr") == 0 && !type_is_array(vt)) {
        e->member.which = MEMBER_PTR;
        if (type_is_str(vt)) return type_ptr(s->c, type_qualified(s->c, s->t_u8, TQ_CONST));
        return type_ptr(s->c, vt->elem);
    }
    dg = diag_report(E(s), DIAG_E0334, e->member.name.span, "no member `%s` on `%s`", name, type_name(vt));
    diag_primary_label(E(s), dg, "no such member");
    diag_label(E(s), dg, b->span, "this is %s", tdesc(s, bt));
    if (type_is_array(vt)) {
        diag_help(E(s), dg, "an array has `.len`; for its first element's address write `&%s[0]`, for a slice `%s[:]`",
                  sema_span_text(s, b->span), sema_span_text(s, b->span));
    } else {
        StrId cands[2], sug;
        cands[0] = intern_cstr(&s->c->strs, "len");
        cands[1] = intern_cstr(&s->c->strs, "ptr");
        sug = suggest_name(name, cands, 2);
        if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
        else diag_help(E(s), dg, "`%s` has `.len` (usize) and `.ptr`", type_name(vt));
    }
    return s->t_poison;
}

/* PUMPING IRON(T) (S31): a usize constant, T's size in the LP64 layout. */
static const Type *check_sizeof(Sema *s, Expr *e) {
    const Type *t = sema_value_type(s, e->sizeof_.type, "the type of `PUMPING IRON`");
    if (!t || type_is_poison(t)) return s->t_poison;
    e->cv.known = true;
    e->cv.bits = t->size;
    return s->t_usize;
}

/* REMEMBER IT FOR YOU WHOLESALE(T) / (T, n) (S37). */
static const Type *check_alloc(Sema *s, Expr *e) {
    const Type *t = sema_value_type(s, e->alloc.type, "an allocated type");
    bool ok = true;
    if (s->const_ctx) {
        Diagnostic *dg = diag_report(E(s), sema_nonconst_code(s), e->alloc.kw_span, "a heap allocation is not a compile-time constant");
        diag_primary_label(E(s), dg, "this allocates at run time");
        diag_help(E(s), dg, "initialise the global with `@PLAIN ZERO` and allocate in `IT'S SHOWTIME`");
        return s->t_poison;
    }
    s->effects_seen++;
    if (e->alloc.count) ok = index_operand(s, &e->alloc.count, "an allocation count");
    if (!t || type_is_poison(t) || !ok) return s->t_poison;
    return e->alloc.count ? type_slice(s->c, t) : type_ptr(s->c, t);
}

/* E0316 for a name that is not a constant in a const context. */
static void report_nonconst_name(Sema *s, const Expr *e, const Symbol *sym) {
    Diagnostic *dg = diag_report(E(s), sema_nonconst_code(s), e->span, "`%s` is not a compile-time constant", sym->name);
    diag_primary_label(E(s), dg, "this is a %s", sym->kind == SYM_GLOBAL ? "global variable"
                                                 : sym->kind == SYM_PARAM ? "parameter" : "variable");
    diag_note(E(s), dg, sym->decl_span, "`%s` declared here", sym->name);
    diag_help(E(s), dg, "constant expressions may use literals, `ICE TO SEE YOU` constants, `@min` / `@max`, "
                        "casts and operators");
}

static const Type *check_call_expr(Sema *s, Expr *e);

const Type *sema_expr(Sema *s, Expr *e) {
    const Type *t = s->t_poison;
    bool place_ok = s->const_place_ok; /* M4: consumed here (one node deep) */
    s->const_place_ok = false;
    if (!e) return t;
    switch (e->kind) {
    case EXPR_ERROR:
        t = s->t_poison;
        break;
    case EXPR_INT:
        if (e->int_lit.form == INTLIT_CHAR) {
            t = type_scalar(s->tt, TY_U8);
            e->cv.known = true;
            e->cv.bits = e->int_lit.magnitude & 0xFFu;
        } else {
            t = s->t_uint;
        }
        break;
    case EXPR_BOOL:
        t = s->t_ubool;
        break;
    case EXPR_STRING:
        t = s->t_ustr;
        break;
    case EXPR_NAME: {
        Symbol *sym = sema_resolve_value(s, e, true);
        if (sym && sym->kind == SYM_CONST) {
            /* M3: every use of a constant is its value (S2', S17) */
            if (!type_is_poison(e->type) && sym->var && sym->var->init && sym->var->init->cv.known)
                e->cv = sym->var->init->cv;
            else e->type = s->t_poison;
        } else if (sym && s->const_ctx && !place_ok) {
            report_nonconst_name(s, e, sym);
            e->type = s->t_poison;
        }
        return e->type;
    }
    case EXPR_UNARY:
        t = check_unary(s, e);
        break;
    case EXPR_BINARY:
        t = check_binary(s, e);
        break;
    case EXPR_TERNARY:
        t = check_ternary(s, e);
        break;
    case EXPR_CAST:
        t = check_cast(s, e);
        break;
    case EXPR_INTRINSIC:
        t = check_intrinsic(s, e);
        break;
    case EXPR_CONV:
        return e->type; /* created by sema: already typed */
    case EXPR_FLOAT:
        t = s->t_ufloat; /* materialised (cv) when it meets its type */
        break;
    case EXPR_CALL:
        t = e->call.form == CALL_PAREN ? check_call_expr(s, e) : not_an_operand(s, e);
        break;
    case EXPR_CHAIN:
    case EXPR_READ_INT:
        t = not_an_operand(s, e);
        break;
    /* M4 */
    case EXPR_INDEX:
        t = check_index(s, e);
        break;
    case EXPR_SLICE:
        t = check_slice(s, e);
        break;
    case EXPR_MEMBER:
        t = check_member(s, e);
        break;
    case EXPR_BRACE:
        if (e == s->brace_ok) {
            e->type = NULL; /* typed by the context's sema_coerce (check_brace) */
            return NULL;
        }
        report_no_target(s, e);
        t = s->t_poison;
        break;
    case EXPR_ZERO:
        t = s->t_uzero; /* materialised when it meets its type */
        break;
    case EXPR_SIZEOF:
        t = check_sizeof(s, e);
        break;
    case EXPR_ALLOC:
        t = check_alloc(s, e);
        break;
    }
    e->type = t;
    return t;
}

/* ---- M4: places ------------------------------------------------------------------------------ */

const Symbol *sema_place_root(const Expr *e) {
    while (e) {
        if (e->kind == EXPR_NAME) {
            const Symbol *sym = e->sym;
            return sym && (sym->kind == SYM_VAR || sym->kind == SYM_PARAM || sym->kind == SYM_GLOBAL) ? sym : NULL;
        }
        if (e->kind == EXPR_INDEX && e->index.base && type_is_array(e->index.base->type)) {
            e = e->index.base;
            continue;
        }
        return NULL;
    }
    return NULL;
}

bool sema_check_writable(Sema *s, const Expr *e, const char *what) {
    Diagnostic *dg;
    if (!e || !e->type || type_is_poison(e->type)) return false;
    if (!(e->place & PL_PLACE)) {
        if (e->kind == EXPR_MEMBER && e->member.which != MEMBER_NONE) {
            const char *m = e->member.which == MEMBER_LEN ? "len" : "ptr";
            dg = diag_report(E(s), DIAG_E0325, e->span, "cannot %s `%s`: `.%s` is read-only", what,
                             sema_span_text(s, e->span), m);
            diag_primary_label(E(s), dg, "`.len` and `.ptr` describe the value; they are not separate objects");
            diag_help(E(s), dg, "assign the whole value instead, e.g. a re-slice: `GET TO THE CHOPPER s HERE IS MY "
                                "INVITATION s[lo:hi]`");
            return false;
        }
        report_not_place(s, e, what);
        return false;
    }
    if (e->place & PL_READONLY) {
        const Symbol *root = sema_place_root(e);
        dg = diag_report(E(s), DIAG_E0325, e->span, "cannot %s `%s`: it is read-only", what, sema_span_text(s, e->span));
        if (root && (type_quals(root->type) & TQ_CONST)) {
            diag_primary_label(E(s), dg, "part of a `const` object");
            diag_note(E(s), dg, root->decl_span, "`%s` is declared `%s`", root->name, type_name(root->type));
            diag_help(E(s), dg, "drop `const` from its declaration if it must change");
        } else if (e->kind == EXPR_INDEX && e->index.base && type_is_str(e->index.base->type)) {
            diag_primary_label(E(s), dg, "the bytes of a `str` are read-only");
            diag_help(E(s), dg, "copy them into a `[]u8` (REMEMBER IT FOR YOU WHOLESALE(u8, n)) and change those");
        } else {
            diag_primary_label(E(s), dg, "reached through a pointer to `const`");
        }
        return false;
    }
    return true;
}

/* ---- legacy chains ------------------------------------------------------------------------- */

void sema_check_chain(Sema *s, Expr *chain, const Target *acc) {
    const Type *T = acc->type;
    size_t i;
    chain->type = T ? T : s->t_poison;
    if (chain->chain.init) sema_expr_to(s, &chain->chain.init, acc);
    for (i = 0; i < vec_len(chain->chain.steps); i++) {
        ChainStep *st = &chain->chain.steps[i];
        OpClass k = binop_class(st->op);
        OpTyping ty;
        DiagCode err = DIAG_E0303;
        bool bad_rhs = false;
        const Type *ot;
        Expr acc_expr; /* stands for the accumulator in messages */
        if (!st->operand) continue;
        ot = sema_expr(s, st->operand);
        if (!T || type_is_poison(T) || type_is_poison(ot) || k == OPC_NONE) continue;
        if (!value_t(T)) {
            /* M4: chains fold numbers; a pointer or aggregate accumulator
             * takes only its HERE IS MY INVITATION value */
            if (i == 0) {
                Diagnostic *dg = diag_report(E(s), DIAG_E0303, st->op_span,
                                             "a legacy chain step needs a numeric accumulator, not `%s`", type_name(T));
                diag_label(E(s), dg, acc->span, "the accumulator is `%s`", type_name(T));
                diag_help(E(s), dg, "write it on one line: `GET TO THE CHOPPER x HERE IS MY INVITATION ...`");
            }
            continue;
        }
        memset(&acc_expr, 0, sizeof acc_expr);
        acc_expr.kind = EXPR_NAME;
        acc_expr.span = acc->span;
        acc_expr.type = T;
        if (!conv_binary(s->tt, st->op, T, ot, &ty, &err, &bad_rhs)) {
            if (err == DIAG_E0303 && !bad_rhs) {
                Diagnostic *dg = diag_report(E(s), DIAG_E0303, st->op_span, "`%s` is not defined for `%s`",
                                             op_text(s, st->op_span, st->op), type_name(T));
                diag_label(E(s), dg, acc->span, "the accumulator is `%s`", type_name(T));
            } else {
                report_operand_error(s, err, st->op_span, st->op, &acc_expr, st->operand, bad_rhs,
                                     arena_printf(&s->c->arena, "this `%s` step",
                                                  op_text(s, st->op_span, st->op)));
            }
            continue;
        }
        if (k == OPC_LOGICAL) {
            sema_to_bool(s, &st->operand, false, arena_printf(&s->c->arena, "`%s`", op_text(s, st->op_span, st->op)));
            continue;
        }
        if (k == OPC_SHIFT) {
            to_operand(s, &st->operand, ty.rhs);
            continue;
        }
        if ((k == OPC_REL || k == OPC_EQ) && type_is_float(T)) {
            /* M3: the step's bool result cannot go back into a float */
            Diagnostic *dg = diag_report(E(s), DIAG_E0302, st->op_span,
                                         "mismatched types: this `%s` step gives a `bool`, which cannot be stored in "
                                         "the `%s` accumulator",
                                         op_text(s, st->op_span, st->op), type_name(T));
            diag_label(E(s), dg, acc->span, "this is `%s`", type_name(T));
            diag_help(E(s), dg, "compare in a one-line expression and store the result in a `bool`");
            continue;
        }
        if (ty.lhs != T) {
            /* the step would compute in a wider type than the accumulator */
            Diagnostic *dg = diag_report(E(s), DIAG_E0302, st->operand->span,
                                         "mismatched types: this `%s` step computes in `%s`, but the accumulator is `%s`",
                                         op_text(s, st->op_span, st->op), type_name(ty.lhs), type_name(T));
            diag_primary_label(E(s), dg, "this is `%s`", type_name(ot));
            diag_label(E(s), dg, acc->span, "this is `%s`", type_name(T));
            if (acc->sym) diag_note(E(s), dg, acc->sym->decl_span, "`%s` declared here", acc->sym->name);
            diag_help(E(s), dg, "convert the operand: `I'M A COP YOU IDIOT(%s, %s)`", type_name(T),
                      sema_span_text(s, st->operand->span));
            continue;
        }
        to_operand(s, &st->operand, T);
    }
}

/* ---- calls ----------------------------------------------------------------------------------- */

/* Callee lookup per scope.h. Returns the SYM_FUNC or NULL (error reported). */
static Symbol *resolve_callee(Sema *s, Expr *call) {
    Expr *callee = call->call.callee;
    StrId name;
    Symbol *fn, *val;
    Diagnostic *dg;
    if (!callee || callee->kind != EXPR_NAME || !callee->name.name) return NULL;
    name = callee->name.name;
    val = s->scope ? scope_lookup_value(s->scope, name) : NULL;
    if (call->call.form == CALL_PAREN && val) {
        /* Lexical lookup: a local shadows a method of the same name. */
        dg = diag_report(E(s), DIAG_E0208, callee->span, "`%s` is a variable, not a method", name);
        diag_note(E(s), dg, val->decl_span, "`%s` declared here", name);
        if (sema_lookup_func(s, name)) {
            diag_help(E(s), dg,
                      "in `DO IT NOW %s(...)` the variable hides the method; rename the variable, or use the "
                      "legacy `DO IT NOW %s a b` form, which looks up methods first",
                      name, name);
        } else {
            diag_help(E(s), dg, "only methods (`LISTEN TO ME VERY CAREFULLY %s`) can be called", name);
        }
        return NULL;
    }
    fn = sema_lookup_func(s, name);
    if (fn) {
        callee->sym = fn;
        return fn;
    }
    dg = diag_report(E(s), DIAG_E0206, callee->span, "METHOD: %s NOT DECLARED!", name);
    if (val) {
        diag_note(E(s), dg, val->decl_span, "`%s` is a variable; methods and variables live in separate namespaces",
                  name);
    } else {
        StrId sug = suggest_func(s, name);
        if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
    }
    return NULL;
}

/* W0001 (reported once per call by the parser): add the help and the fix-it
 * that rewrites the call into the parenthesised form `callee(a, b)`, but
 * only when that form would call the same method. It looks the callee up
 * lexically (§4.4), so with a variable of the callee's name in scope the
 * fix-it would be E0208; then a note says why there is none. --std=t1 has
 * no parenthesised calls (Dialect.resplit_fixit). */
static void resplit_fixit(Sema *s, const Expr *call) {
    DiagEngine *e = E(s);
    Diagnostic *d = call->call.resplit_diag;
    const Expr *callee = call->call.callee;
    const SourceFile *src = s->m->src;
    Symbol *val;
    StrBuf fix;
    Span whole;
    size_t i;
    if (!d || !s->d.resplit_fixit || !callee || callee->kind != EXPR_NAME || !callee->name.name || !src) return;
    val = s->scope ? scope_lookup_value(s->scope, callee->name.name) : NULL;
    if (val) {
        diag_note(e, d, val->decl_span,
                  "no `DO IT NOW %s(...)` fix-it: that form looks `%s` up as the variable declared here; rename "
                  "the variable to make the arguments explicit",
                  callee->name.name, callee->name.name);
        return;
    }
    strbuf_init(&fix, &s->c->arena);
    strbuf_append(&fix, callee->name.name, intern_len(callee->name.name));
    strbuf_push(&fix, '(');
    whole = callee->span;
    for (i = 0; i < vec_len(call->call.args); i++) {
        size_t len;
        const char *text = span_text(src, call->call.args[i]->span, &len);
        if (i) strbuf_puts(&fix, ", ");
        strbuf_append(&fix, text, len);
        whole = span_join(whole, call->call.args[i]->span);
    }
    strbuf_push(&fix, ')');
    diag_help(e, d, "make the arguments explicit: `DO IT NOW %s`", strbuf_cstr(&fix));
    diag_fixit(e, d, whole, strbuf_cstr(&fix));
}

/* The MARS target receives the call's result (type `rt`: i32 for a legacy
 * method or a read, M3: the callee's return type). M4: any place (`tsym`
 * NULL when it is not a plain name). */
static void check_result_target(Sema *s, Expr *target, const Symbol *tsym, const char *fname, const Type *rt) {
    const Type *T;
    Diagnostic *dg;
    if (!rt || type_is_poison(rt)) return;
    T = target->type;
    if (!T || type_is_poison(T) || conv_implicit(rt, T)) return;
    dg = diag_report(E(s), DIAG_E0302, target->span, "mismatched types: cannot assign `%s` (the result of %s) to `%s`",
                     type_name(rt), fname, type_name(T));
    diag_primary_label(E(s), dg, "this is `%s`", type_name(T));
    if (tsym) diag_note(E(s), dg, tsym->decl_span, "`%s` declared here", tsym->name);
    diag_help(E(s), dg, "receive it in a variable of type `%s`, then convert with `I'M A COP YOU IDIOT(%s, ...)`",
              type_name(rt), type_name(T));
}

bool sema_reject_const_target(Sema *s, const Expr *target, const Symbol *sym) {
    Diagnostic *dg;
    if (!sym || sym->kind != SYM_CONST) return false;
    dg = diag_report(E(s), DIAG_E0210, target->span, "cannot assign to `%s`: it is a constant (`ICE TO SEE YOU`)",
                     sym->name);
    diag_primary_label(E(s), dg, "a constant never changes");
    diag_note(E(s), dg, sym->decl_span, "`%s` declared here", sym->name);
    diag_help(E(s), dg, "declare it with `HEY CHRISTMAS TREE` to make it a variable");
    return true;
}

/* Arguments of a call to `fn` (NULL: unresolved, already reported): each is
 * converted to its parameter's type (S13; E0318, E0310 for an untyped
 * constant); then the arity (E0207, legacy wording, every form). */
static void check_call_args(Sema *s, Expr *call, Symbol *fn) {
    const FuncSig *sig = fn ? fn->sig : NULL;
    size_t i, nargs = vec_len(call->call.args);
    bool saved_paren = s->paren_arg, saved_atoms = s->legacy_atoms;
    s->paren_arg = call->call.form == CALL_PAREN;
    s->legacy_atoms = call->call.form == CALL_LEGACY;
    for (i = 0; i < nargs; i++) {
        Expr **pa = &call->call.args[i];
        if (!*pa) continue;
        if (sig && i < sig->nparams) {
            Target t;
            memset(&t, 0, sizeof t);
            t.kind = TGT_ARG;
            t.type = type_unqual(sig->params[i]); /* M4: a `const T` parameter takes a T */
            t.span = span_none();
            t.fname = fn->name;
            t.param = i < vec_len(fn->owner->func.params) ? &fn->owner->func.params[i] : NULL;
            sema_expr_to(s, pa, &t); /* M4: a brace literal for an array parameter */
        } else {
            Expr *saved = s->brace_ok;
            s->brace_ok = *pa; /* unresolved callee or extra argument: no second error */
            sema_expr(s, *pa);
            s->brace_ok = saved;
            if (!(*pa)->type || (*pa)->type->kind == TY_UNTYPED_ZERO) (*pa)->type = s->t_poison;
            else sema_default(s, pa, false);
        }
        sema_fold(s, *pa);
    }
    s->paren_arg = saved_paren;
    s->legacy_atoms = saved_atoms;
    if (sig && nargs != sig->nparams) {
        unsigned want = (unsigned)sig->nparams;
        Diagnostic *dg = diag_report(E(s), DIAG_E0207, call->span,
                                     "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: %s (EXPECTED: %u, GOT: %u)",
                                     fn->name, want, (unsigned)nargs);
        if (nargs > 0 && !span_is_none(call->call.args_span)) {
            diag_label(E(s), dg, call->call.args_span, "%u argument%s given", (unsigned)nargs, nargs == 1 ? "" : "s");
        }
        diag_note(E(s), dg, fn->decl_span, "`%s` takes %u parameter%s", fn->name, want, want == 1 ? "" : "s");
    }
}

/* M3: f(a, b) inside an expression: a value of the callee's return type. */
static const Type *check_call_expr(Sema *s, Expr *e) {
    Symbol *fn;
    Diagnostic *dg;
    if (s->const_ctx) {
        dg = diag_report(E(s), sema_nonconst_code(s), e->span, "a function call is not a compile-time constant");
        diag_primary_label(E(s), dg, "calls run at run time");
        diag_help(E(s), dg, "constant expressions may use literals, `ICE TO SEE YOU` constants, `@min` / `@max`, "
                            "casts and operators");
        return s->t_poison;
    }
    s->effects_seen++;
    fn = resolve_callee(s, e);
    check_call_args(s, e, fn);
    if (!fn || !fn->sig || type_is_poison(fn->sig->ret)) return s->t_poison;
    if (type_is_void(fn->sig->ret)) {
        dg = diag_report(E(s), DIAG_E0308, e->span, "`%s` returns no value, but its call is used as one", fn->name);
        diag_primary_label(E(s), dg, "this call gives nothing");
        diag_note(E(s), dg, fn->decl_span, "`%s` has no `GIVE THESE PEOPLE AIR` type (it is `void`)", fn->name);
        diag_help(E(s), dg, "call it as a statement: `DO IT NOW %s(...)`, or make it return a value", fn->name);
        return s->t_poison;
    }
    return fn->sig->ret;
}

void sema_check_call_stmt(Sema *s, Stmt *st) {
    Expr *call = st->call.call;
    Expr *target = st->call.target;
    Symbol *fn = NULL, *tsym;
    const char *fname = "the read";
    const Type *rt = NULL;

    if (call && call->kind == EXPR_CALL) {
        if (call->call.form == CALL_LEGACY && call->call.resplit) resplit_fixit(s, call);
        fn = resolve_callee(s, call);
        check_call_args(s, call, fn);
        /* S13: the call's type is the callee's return type (void included) */
        call->type = fn && fn->sig ? fn->sig->ret : s->t_poison;
        rt = call->type;
        if (fn) fname = arena_printf(&s->c->arena, "`%s`", fn->name);
    } else if (call) {
        if (call->kind == EXPR_READ_INT) call->type = rt = s->t_int;
        if (call->kind == EXPR_READ_INT && !target && s->d.t1) {
            /* CallReadMethodNode("") looked up the variable "" */
            Diagnostic *dg = diag_report(E(s), DIAG_E0109, st->span,
                                         "a read without `GET YOUR ASS TO MARS` is not part of ArnoldC 1.x (--std=t1)");
            diag_primary_label(E(s), dg, "not available under --std=t1");
            diag_note(E(s), dg, span_none(), "1.x rejected it with `VARIABLE:  NOT DECLARED!`");
            diag_help(E(s), dg,
                      "put `GET YOUR ASS TO MARS <variable>` on the line before `DO IT NOW`; the default dialect "
                      "reads and discards the number");
        }
    }

    if (!target) return; /* read-int without a target reads and discards */
    if (target->kind != EXPR_NAME) {
        /* M4: any place (its address is computed before the arguments, S29) */
        sema_expr(s, target);
        sema_fold(s, target);
        tsym = NULL;
    } else {
        tsym = sema_resolve_value(s, target, false);
        if (sema_reject_const_target(s, target, tsym)) return;
    }
    /* (an unresolved target, poison, still gets E0301 below, as in M1) */
    if (!sema_check_writable(s, target, "assign the result to") && !type_is_poison(target->type)) return;
    if (fn && fn->sig && type_is_void(fn->sig->ret)) {
        const char *tn = target->kind == EXPR_NAME && target->name.name ? target->name.name
                                                                         : sema_span_text(s, target->span);
        Diagnostic *dg = diag_report(E(s), DIAG_E0301, target->span,
                                     "CANNOT ASSIGN VALUE TO VARIABLE %s, METHOD %s IS A TYPE OF VOID", tn, fn->name);
        diag_note(E(s), dg, fn->decl_span, "`%s` has no `GIVE THESE PEOPLE AIR`, so it returns nothing", fn->name);
        diag_help(E(s), dg, "drop the `GET YOUR ASS TO MARS %s` line, or make `%s` return a value", tn, fn->name);
        return;
    }
    if (call && (call->kind == EXPR_READ_INT || fn)) check_result_target(s, target, tsym, fname, rt);
}

/* ---- M3: constant expressions ---------------------------------------------------------- */

/* The innermost node of a constant expression that did not fold. */
static void blame_nonconst(Sema *s, Expr *e) {
    Diagnostic *dg;
    for (;;) {
        Expr *next = NULL;
        switch (e->kind) {
        case EXPR_UNARY:
            next = e->unary.operand;
            break;
        case EXPR_BINARY:
            next = e->binary.lhs && !e->binary.lhs->cv.known ? e->binary.lhs : e->binary.rhs;
            break;
        case EXPR_TERNARY:
            next = e->ternary.cond && !e->ternary.cond->cv.known ? e->ternary.cond
                   : e->ternary.cond && e->ternary.cond->cv.bits ? e->ternary.then_
                                                                 : e->ternary.else_;
            break;
        case EXPR_CAST:
            next = e->cast.operand;
            break;
        case EXPR_CONV:
            next = e->conv.operand;
            break;
        default:
            break;
        }
        if (!next || next->cv.known) break;
        e = next;
    }
    if (e->kind == EXPR_BINARY && (e->binary.op == BIN_DIV || e->binary.op == BIN_MOD) && e->binary.rhs &&
        e->binary.rhs->cv.known && !type_is_float(e->binary.rhs->type)) {
        dg = diag_report(E(s), DIAG_E0316, e->binary.op_span, "`%s` divides by zero: not a compile-time constant",
                         sema_span_text(s, e->span));
        diag_primary_label(E(s), dg, "the divisor is 0");
        return;
    }
    if (e->kind == EXPR_NAME && e->sym && e->sym->kind != SYM_CONST && e->sym->kind != SYM_FUNC) {
        report_nonconst_name(s, e, e->sym);
        return;
    }
    dg = diag_report(E(s), sema_nonconst_code(s), e->span, "`%s` is not a compile-time constant", sema_span_text(s, e->span));
    diag_primary_label(E(s), dg, "its value is only known at run time");
}

const Type *sema_const_expr(Sema *s, Expr **pe, const Target *t) {
    bool saved = s->const_ctx;
    Expr *saved_brace = s->brace_ok;
    uint32_t errs = s->c->diag.error_count;
    const Type *target = t && t->type ? type_unqual(t->type) : NULL;
    Expr *e;
    bool saved_len = s->array_len_ctx;
    if (!*pe) return s->t_poison;
    s->const_ctx = true;
    s->array_len_ctx = false;
    if (!target || !value_t(target)) {
        /* M4: a global initialiser of a pointer, array, slice or str type, or
         * without a type: its root may be a brace literal (typed) or name a
         * global whose address is taken (an array converted to a slice);
         * sema_const_tree decides */
        if (target) s->brace_ok = *pe;
        s->const_place_ok = true;
    }
    sema_expr(s, *pe);
    s->brace_ok = saved_brace;
    s->const_place_ok = false;
    if (target) sema_coerce(s, pe, t);
    else sema_default(s, pe, false);
    e = *pe;
    if (s->c->diag.error_count == errs && e->type && !type_is_poison(e->type)) {
        sema_fold_const(s, e);
        if (s->c->diag.error_count == errs) {
            if (value_t(e->type)) {
                if (!e->cv.known) blame_nonconst(s, e);
            } else {
                (void)sema_const_tree(s, e); /* S36 */
            }
        }
    }
    s->const_ctx = saved;
    s->array_len_ctx = saved_len;
    if (s->c->diag.error_count != errs || !e->type) return s->t_poison;
    return e->type;
}

bool sema_array_count(Sema *s, Expr **pe, uint64_t *out) {
    bool saved = s->const_ctx, saved_len = s->array_len_ctx, ok = false;
    Expr *saved_brace = s->brace_ok, *e;
    uint32_t errs = s->c->diag.error_count;
    const Type *t;
    s->const_ctx = true;
    s->array_len_ctx = true;
    s->brace_ok = NULL;
    s->const_place_ok = false;
    t = sema_expr(s, *pe);
    if (t && t->kind == TY_UNTYPED_INT) {
        /* folded exactly, at i64 (u64 when a literal needs it) */
        Target tg;
        memset(&tg, 0, sizeof tg);
        tg.kind = TGT_INIT;
        tg.type = int_tree_type(s, *pe);
        tg.span = span_none();
        sema_coerce(s, pe, &tg);
    }
    e = *pe;
    if (s->c->diag.error_count == errs && e->type && !type_is_poison(e->type)) {
        if (!type_is_integer(e->type)) {
            Diagnostic *dg = diag_report(E(s), DIAG_E0321, e->span, "an array length must be an integer, not %s",
                                         tdesc(s, e->type));
            diag_primary_label(E(s), dg, "this is %s", tdesc(s, e->type));
        } else {
            sema_fold_const(s, e);
            if (s->c->diag.error_count == errs) {
                if (!e->cv.known) {
                    blame_nonconst(s, e);
                } else {
                    Exact v = exact_of_bits(e->type, e->cv.bits);
                    if (v.neg || v.mag == 0) {
                        Diagnostic *dg = diag_report(E(s), DIAG_E0321, e->span,
                                                     "array length must be at least 1, not %s",
                                                     exact_str(&s->c->arena, v));
                        diag_primary_label(E(s), dg, "this is %s", exact_str(&s->c->arena, v));
                        diag_note(E(s), dg, span_none(), "a zero-length array is not valid C");
                        diag_help(E(s), dg, "for an empty sequence use a slice `[]T` (`@PLAIN ZERO` is empty)");
                    } else {
                        *out = v.mag;
                        ok = true;
                    }
                }
            }
        }
    }
    s->const_ctx = saved;
    s->array_len_ctx = saved_len;
    s->brace_ok = saved_brace;
    return ok;
}
