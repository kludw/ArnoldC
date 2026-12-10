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
    if (t->kind == TY_VOID) return "nothing (`void`)";
    return arena_printf(&s->c->arena, "`%s`", type_name(t));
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

void sema_default(Sema *s, Expr **pe, bool wide) {
    Expr *e = *pe;
    if (!e || !pending(e->type)) return;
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

static void report_e0302(Sema *s, const Expr *e, const Target *t) {
    const Type *from = e->type, *to = t->type;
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
    if (from && from->kind == TY_UNTYPED_STR) {
        diag_help(E(s), dg, "string literals can only be printed until `str` arrives (M4)");
    } else if (from && from->kind == TY_UNTYPED_INT && type_is_bool(to)) {
        diag_help(E(s), dg, "write `@NO PROBLEMO` or `@I LIED`, or compare: `%s IT'S NOT A TUMOR 0`",
                  sema_span_text(s, e->span));
    } else if ((type_is_float(from) || untyped_float(from)) && type_is_bool(to)) {
        diag_help(E(s), dg, "compare: `%s IT'S NOT A TUMOR 0.0`", sema_span_text(s, e->span));
    } else if (type_is_bool(from) && type_is_float(to)) {
        diag_help(E(s), dg, "a bool never converts to a float; cast through an integer: "
                            "`I'M A COP YOU IDIOT(%s, I'M A COP YOU IDIOT(i32, %s))`",
                  type_name(to), sema_span_text(s, e->span));
    } else if (conv_cast_ok(from, to)) {
        diag_help(E(s), dg, "convert explicitly: `I'M A COP YOU IDIOT(%s, %s)`", type_name(to),
                  sema_span_text(s, e->span));
        diag_fixit(E(s), dg, e->span,
                   arena_printf(&s->c->arena, "I'M A COP YOU IDIOT(%s, %s)", type_name(to), span_exact(s, e->span)));
    }
}

void sema_coerce(Sema *s, Expr **pe, const Target *t) {
    Expr *e = *pe;
    const Type *from, *to = t->type;
    if (!e) return;
    from = e->type;
    if (!from || !to || type_is_poison(from) || type_is_poison(to)) return;
    if (from == to) return;
    if (pending(from)) {
        if (conv_implicit(from, to)) materialize(s, e, to);
        else report_e0302(s, e, t);
        return;
    }
    if (value_t(from) && conv_implicit(from, to)) {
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
    if (pending(to)) return; /* still pending */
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
    if (type_is_integer(t)) {
        wrap_conv(s, pe, s->t_bool);
        return;
    }
    {
        Diagnostic *dg = diag_report(E(s), cond ? DIAG_E0306 : DIAG_E0303, e->span,
                                     cond ? "%s needs a condition of type `bool` or an integer, not %s"
                                          : "%s needs a `bool` or integer operand, not %s",
                                     what, tdesc(s, t));
        diag_primary_label(E(s), dg, "this is %s", tdesc(s, t));
        if (type_is_float(t) || untyped_float(t))
            diag_help(E(s), dg, "floats are not truth values; compare explicitly: `%s IT'S NOT A TUMOR 0.0`",
                      sema_span_text(s, e->span));
        e->type = s->t_poison;
    }
}

void sema_condition(Sema *s, Expr **pe, const char *what) {
    if (!*pe) return;
    sema_expr(s, *pe);
    sema_to_bool(s, pe, true, what);
    sema_fold(s, *pe);
}

/* ---- types ------------------------------------------------------------------------------------- */

const Type *sema_type_expr(Sema *s, TypeExpr *te) {
    const Type *t;
    if (!te) return NULL;
    t = type_lookup(s->tt, te->name.name);
    te->type = t;
    if (!t && te->name.name) {
        static const char *const names[] = {"i8",  "i16",   "i32", "i64",  "isize", "u8",  "u16",
                                            "u32", "u64",   "usize", "int", "bool", "f32", "f64"};
        StrId cands[sizeof names / sizeof names[0]];
        size_t i;
        StrId sug;
        Diagnostic *dg = diag_report(E(s), DIAG_E0305, te->span, "unknown type `%s`", te->name.name);
        for (i = 0; i < sizeof names / sizeof names[0]; i++) cands[i] = intern_cstr(&s->c->strs, names[i]);
        sug = suggest_name(te->name.name, cands, sizeof names / sizeof names[0]);
        diag_primary_label(E(s), dg, "not a type");
        if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
        else diag_help(E(s), dg, "the types are i8 i16 i32 i64 isize u8 u16 u32 u64 usize, int (= i32), bool, f32 and f64");
    }
    return t;
}

const Type *sema_value_type(Sema *s, TypeExpr *te, const char *what) {
    const Type *t;
    if (!te) return NULL;
    t = sema_type_expr(s, te);
    if (!t) return s->t_poison;
    if (type_is_void(t)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0307, te->span, "`void` is not a value type: %s cannot be `void`", what);
        diag_primary_label(E(s), dg, "only a function's return type can be `void`");
        return s->t_poison;
    }
    return t;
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
    e->type = sym->type ? sym->type : s->t_poison;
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
        else if (bad->type && bad->type->kind == TY_UNTYPED_STR)
            diag_help(E(s), dg, "string literals can only be printed until `str` arrives (M4)");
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
        report_operand_error(s, err, e->binary.op_span, op, e->binary.lhs, e->binary.rhs, bad_rhs, NULL);
        return s->t_poison;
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

static const Type *check_unary(Sema *s, Expr *e) {
    const Type *ot;
    OpTyping ty;
    DiagCode err = DIAG_E0303;
    if (!e->unary.operand) return s->t_poison;
    if (e->unary.op == UN_ADDR || e->unary.op == UN_DEREF) {
        /* the parser reports E0199 for these (pointers are M4) */
        sema_expr(s, e->unary.operand);
        return s->t_poison;
    }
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
    if (a->kind == TY_UNTYPED_STR || b->kind == TY_UNTYPED_STR) {
        Expr *bad = a->kind == TY_UNTYPED_STR ? e->ternary.then_ : e->ternary.else_;
        Diagnostic *dg = diag_report(E(s), DIAG_E0303, bad->span, "a ternary cannot choose a string literal");
        diag_primary_label(E(s), dg, "this is a string literal");
        diag_help(E(s), dg, "string literals can only be printed until `str` arrives (M4); use an if/else");
        return s->t_poison;
    }
    common = conv_common(s->tt, a, b, &err);
    if (!common) {
        report_operand_error(s, err, e->ternary.else_span, BIN_NONE, e->ternary.then_, e->ternary.else_, false,
                             "the branches of `IF IT BLEEDS`");
        return s->t_poison;
    }
    if (pending(common)) return common; /* pending */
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
    if (!value_t(to) || !conv_cast_ok(from, to)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0304, e->span, "invalid cast from %s to `%s`", tdesc(s, from),
                                     type_name(to));
        diag_label(E(s), dg, e->cast.operand->span, "this is %s", tdesc(s, from));
        if (from->kind == TY_UNTYPED_STR)
            diag_help(E(s), dg, "string literals can only be printed until `str` arrives (M4)");
        else if (type_is_bool(to) && (type_is_float(from) || untyped_float(from)))
            diag_help(E(s), dg, "floats are not truth values; compare: `%s IT'S NOT A TUMOR 0.0`",
                      sema_span_text(s, e->cast.operand->span));
        else if (type_is_float(to) && (type_is_bool(from) || from->kind == TY_UNTYPED_BOOL))
            diag_help(E(s), dg, "cast through an integer: `I'M A COP YOU IDIOT(%s, I'M A COP YOU IDIOT(i32, %s))`",
                      type_name(to), sema_span_text(s, e->cast.operand->span));
        return to;
    }
    if (untyped_float(from)) {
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
    } else if (from->kind == TY_UNTYPED_INT) {
        /* to an integer: the constant is taken as i64 (u64 if it needs it),
         * then converted like any value: I'M A COP YOU IDIOT(u8, 300) is 44 */
        const Type *i64 = type_scalar(s->tt, TY_I64), *u64 = type_scalar(s->tt, TY_U64);
        materialize(s, e->cast.operand, leaves_fit(s, e->cast.operand, i64) ? i64
                                        : leaves_fit(s, e->cast.operand, u64) ? u64 : i64);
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

static const Type *check_call_expr(Sema *s, Expr *e);

const Type *sema_expr(Sema *s, Expr *e) {
    const Type *t = s->t_poison;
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
        } else if (sym && s->const_ctx) {
            Diagnostic *dg = diag_report(E(s), DIAG_E0316, e->span, "`%s` is not a compile-time constant", sym->name);
            diag_primary_label(E(s), dg, "this is a %s", sym->kind == SYM_GLOBAL ? "global variable"
                                                         : sym->kind == SYM_PARAM ? "parameter" : "variable");
            diag_note(E(s), dg, sym->decl_span, "`%s` declared here", sym->name);
            diag_help(E(s), dg, "constant expressions may use literals, `ICE TO SEE YOU` constants, `@min` / `@max`, "
                                "casts and operators");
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
    }
    e->type = t;
    return t;
}

/* ---- legacy chains ------------------------------------------------------------------------- */

void sema_check_chain(Sema *s, Expr *chain, const Target *acc) {
    const Type *T = acc->type;
    size_t i;
    chain->type = T ? T : s->t_poison;
    if (chain->chain.init) {
        sema_expr(s, chain->chain.init);
        sema_coerce(s, &chain->chain.init, acc);
    }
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
 * method or a read, M3: the callee's return type). */
static void check_result_target(Sema *s, Expr *target, Symbol *tsym, const char *fname, const Type *rt) {
    const Type *T;
    Diagnostic *dg;
    if (!tsym || !rt || type_is_poison(rt)) return;
    T = tsym->type;
    if (!T || type_is_poison(T) || conv_implicit(rt, T)) return;
    dg = diag_report(E(s), DIAG_E0302, target->span, "mismatched types: cannot assign `%s` (the result of %s) to `%s`",
                     type_name(rt), fname, type_name(T));
    diag_primary_label(E(s), dg, "this is `%s`", type_name(T));
    diag_note(E(s), dg, tsym->decl_span, "`%s` declared here", tsym->name);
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
        sema_expr(s, *pa);
        if (sig && i < sig->nparams) {
            Target t;
            memset(&t, 0, sizeof t);
            t.kind = TGT_ARG;
            t.type = sig->params[i];
            t.span = span_none();
            t.fname = fn->name;
            t.param = i < vec_len(fn->owner->func.params) ? &fn->owner->func.params[i] : NULL;
            sema_coerce(s, pa, &t);
        } else {
            sema_default(s, pa, false);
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
        dg = diag_report(E(s), DIAG_E0316, e->span, "a function call is not a compile-time constant");
        diag_primary_label(E(s), dg, "calls run at run time");
        diag_help(E(s), dg, "constant expressions may use literals, `ICE TO SEE YOU` constants, `@min` / `@max`, "
                            "casts and operators");
        return s->t_poison;
    }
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
        sema_expr(s, target);
        return;
    }
    tsym = sema_resolve_value(s, target, false);
    if (sema_reject_const_target(s, target, tsym)) return;
    if (fn && fn->sig && type_is_void(fn->sig->ret)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0301, target->span,
                                     "CANNOT ASSIGN VALUE TO VARIABLE %s, METHOD %s IS A TYPE OF VOID",
                                     target->name.name ? target->name.name : "?", fn->name);
        diag_note(E(s), dg, fn->decl_span, "`%s` has no `GIVE THESE PEOPLE AIR`, so it returns nothing", fn->name);
        diag_help(E(s), dg, "drop the `GET YOUR ASS TO MARS %s` line, or make `%s` return a value",
                  target->name.name ? target->name.name : "?", fn->name);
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
    dg = diag_report(E(s), DIAG_E0316, e->span, "`%s` is not a compile-time constant", sema_span_text(s, e->span));
    diag_primary_label(E(s), dg, "its value is only known at run time");
}

const Type *sema_const_expr(Sema *s, Expr **pe, const Target *t) {
    bool saved = s->const_ctx;
    uint32_t errs = s->c->diag.error_count;
    const Type *ty;
    Expr *e;
    if (!*pe) return s->t_poison;
    s->const_ctx = true;
    ty = sema_expr(s, *pe);
    if (ty && ty->kind == TY_UNTYPED_STR) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0302, (*pe)->span, "mismatched types: a constant cannot hold a string literal");
        diag_primary_label(E(s), dg, "this is a string literal");
        diag_help(E(s), dg, "string literals can only be printed until `str` arrives (M4)");
        (*pe)->type = s->t_poison;
    } else if (t && t->type) {
        sema_coerce(s, pe, t);
    } else {
        sema_default(s, pe, false);
    }
    e = *pe;
    if (s->c->diag.error_count == errs && e->type && !type_is_poison(e->type)) {
        sema_fold_const(s, e);
        if (s->c->diag.error_count == errs && !e->cv.known) blame_nonconst(s, e);
    }
    s->const_ctx = saved;
    if (s->c->diag.error_count != errs || !e->type) return s->t_poison;
    return e->type;
}
