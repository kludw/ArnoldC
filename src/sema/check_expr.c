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
 *
 * M5 (sema.h "M5 TYPING RULES", S42-S58): function names as values, type
 * names (E0219), enum members and record fields (auto-deref, read-only and
 * unaligned places), record literals, indirect calls, @align_of /
 * @offset_of, opaque pointees (E0322) and packed fields (E0323).
 */
#include <float.h>
#include <stdint.h>
#include <string.h>

#include "diag/suggest.h"
#include "front/operators.h"
#include "sema/comptime.h"
#include "sema/module.h"
#include "sema/sema_internal.h"
#include "util/vec.h"

#define I32_MIN_VALUE (-2147483647LL - 1)
#define I32_MAX_VALUE 2147483647LL

/* M6: the source file of a span (any module of the program). */
static const SourceFile *span_src(Sema *s, Span sp) {
    if (span_is_none(sp)) return NULL;
    if (s->m && s->m->src && sp.file == s->m->src->id) return s->m->src;
    return source_get(&s->c->sources, sp.file);
}

const char *sema_span_text(Sema *s, Span sp) {
    const SourceFile *src = span_src(s, sp);
    if (!src) return "?";
    return span_one_line(&s->c->arena, src, sp);
}

/* The exact source bytes of a span (for fix-its, which replace text). */
static const char *span_exact(Sema *s, Span sp) {
    size_t len = 0;
    const char *t;
    const SourceFile *src = span_src(s, sp);
    if (!src) return "?";
    t = span_text(src, sp, &len);
    return arena_strndup(&s->c->arena, t, len);
}

static DiagEngine *E(Sema *s) { return &s->c->diag; }

/* M6: the qualifier through which module `s->m` names a record or enum of
 * the module with mangling path `mod` ("" / NULL / its own: no qualifier
 * needed, *ok stays), or NULL with *ok = false when it imports that module
 * under no qualifier. */
static StrId qualifier_for(Sema *s, const char *mod, bool *ok) {
    size_t i;
    const char *own = s->m && s->m->mangle_path ? s->m->mangle_path : "";
    if (!mod || strcmp(mod, own) == 0) return NULL;
    for (i = 0; s->m && i < vec_len(s->m->imports); i++) {
        const Decl *d = s->m->imports[i];
        const AstModule *t;
        if (d->kind != DECL_IMPORT || !d->import_.qualifier || module_find_qualifier(s->m, d->import_.qualifier) != d)
            continue;
        t = d->import_.target;
        if (t && t->mangle_path && strcmp(t->mangle_path, mod) == 0) return d->import_.qualifier;
    }
    *ok = false;
    return NULL;
}

/* Append the spelling of t valid in s->m (depth-bounded: fn types nest). */
static void spell_type_in(Sema *s, StrBuf *sb, const Type *t, unsigned depth, bool *ok) {
    StrBuf pre;
    uint32_t i;
    if (!t) {
        strbuf_puts(sb, "void");
        return;
    }
    if (depth > 32) { /* typedef chains of fn types: give up on a spelling */
        *ok = false;
        strbuf_puts(sb, type_name(t));
        return;
    }
    strbuf_init(&pre, &s->c->scratch);
    for (;;) { /* qualifiers, *, [N], [] (iterative: arrays nest deeply) */
        const Type *u = type_unqual(t);
        unsigned q = type_quals(t);
        if (q & TQ_CONST) strbuf_puts(sb, "const ");
        if (q & TQ_VOLATILE) strbuf_puts(sb, "volatile ");
        if (u->kind == TY_PTR) strbuf_puts(sb, "*");
        else if (u->kind == TY_ARRAY) strbuf_printf(sb, "[%llu]", (unsigned long long)u->count);
        else if (u->kind == TY_SLICE) strbuf_puts(sb, "[]");
        else break;
        t = u->elem;
        if (!t) {
            strbuf_puts(sb, "void");
            return;
        }
    }
    t = type_unqual(t);
    if ((type_is_record(t) && t->rec && t->rec->name) || (type_is_enum(t) && t->enm)) {
        StrId q = qualifier_for(s, type_is_enum(t) ? t->enm->module_path : t->rec->module_path, ok);
        if (q) strbuf_printf(sb, "%s.", q);
        strbuf_puts(sb, type_name(t));
    } else if (type_is_fn(t)) {
        strbuf_puts(sb, "fn(");
        for (i = 0; i < t->nparams; i++) {
            if (i) strbuf_puts(sb, ", ");
            spell_type_in(s, sb, t->params[i], depth + 1, ok);
        }
        if (t->variadic) strbuf_puts(sb, t->nparams ? ", ..." : "...");
        strbuf_puts(sb, ") ");
        spell_type_in(s, sb, t->elem, depth + 1, ok);
    } else {
        strbuf_puts(sb, type_name(t));
    }
}

const char *sema_spell_type(Sema *s, const Type *t, bool *ok) {
    StrBuf sb;
    bool good = true;
    strbuf_init(&sb, &s->c->arena);
    spell_type_in(s, &sb, t, 0, &good);
    if (ok) *ok = good;
    return good ? strbuf_cstr(&sb) : type_name(t);
}

/* The spelling of t in help text: valid in this file when it can be. */
static const char *tsp(Sema *s, const Type *t) { return sema_spell_type(s, t, NULL); }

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
    if (t && type_unqual(t)->kind == TY_C_CHAR) /* M6 decision (f) */
        return "0 to 127 on every target (C's `char` is signed on some, unsigned on others)";
    return arena_printf(&s->c->arena, "%s to %s", bits_str(&s->c->arena, t, type_min_bits(t)),
                        bits_str(&s->c->arena, t, type_max_bits(t)));
}

/* M5: where the fn type of the function `fn` (from) differs from the
 * wanted fn type `to`: the parameter count, the first differing parameter,
 * or the result (a note at the function's declaration). */
static void note_fn_mismatch(Sema *s, Diagnostic *dg, const Symbol *fn, const Type *from, const Type *to) {
    uint32_t i;
    if (from->nparams != to->nparams) {
        diag_note(E(s), dg, fn->decl_span, "`%s` takes %u parameter%s, `%s` takes %u", fn->name,
                  (unsigned)from->nparams, from->nparams == 1 ? "" : "s", type_name(to), (unsigned)to->nparams);
        return;
    }
    for (i = 0; i < from->nparams; i++)
        if (from->params[i] != to->params[i]) {
            diag_note(E(s), dg, fn->decl_span, "parameter %u of `%s` is `%s`, `%s` wants `%s`", (unsigned)i + 1,
                      fn->name, type_name(from->params[i]), type_name(to), type_name(to->params[i]));
            return;
        }
    if (from->elem != to->elem)
        diag_note(E(s), dg, fn->decl_span, "`%s` returns `%s`, `%s` wants `%s`", fn->name, type_name(from->elem),
                  type_name(to), type_name(to->elem));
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
    if (T && T->kind == TY_C_CHAR) { /* M6: the range valid for either signedness */
        diag_primary_label(E(s), dg, "a `c_char` constant must be in 0 to 127");
        diag_note(E(s), dg, span_none(), "`c_char` is signed on some targets and unsigned on others; only 0 to 127 "
                                         "means the same character on all of them");
        /* a cast to c_char would give a different value per target: name
         * the byte types whose range is fixed instead */
        if (!v.neg && v.mag <= 255u)
            diag_help(E(s), dg, "for a byte above 127 use `c_uchar` (0 to 255; a cast to `c_char` gives %s on some "
                                "targets and %s on others)",
                      txt, exact_str(&s->c->arena, exact_of_const(intconst_make(256u - v.mag, true))));
        else if (v.neg && v.mag <= 128u)
            diag_help(E(s), dg, "for a negative byte use `c_schar` (-128 to 127; a cast to `c_char` gives %s on some "
                                "targets and %s on others)",
                      txt, exact_str(&s->c->arena, exact_of_const(intconst_make(256u - v.mag, false))));
        else
            diag_help(E(s), dg, "use a wider type: no `char` holds %s", txt);
        return;
    }
    diag_primary_label(E(s), dg, "`%s` holds %s", type_name(T), range_str(s, T));
    if (concrete(T))
        diag_help(E(s), dg, "use a wider type, or wrap it explicitly: `I'M A COP YOU IDIOT(%s, %s)`", tsp(s, T),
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
        dg = diag_report(E(s), DIAG_E0332, e->span, "a brace literal needs a known array or record type here");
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
        if (value_t(T) || type_is_enum(T)) { /* M5: an enum's zero is the constant 0 (S49) */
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

/* M6: `from` and `to` are records / enums of one name from different
 * modules (records and enums are nominal), also under the same pointers /
 * arrays / slices: *bf / *bt the two named types. */
static bool same_name_types(const Type *from, const Type *to, const Type **bf, const Type **bt) {
    const Type *f = type_unqual(from), *t = type_unqual(to);
    while (f && t && f->kind == t->kind &&
           (f->kind == TY_PTR || f->kind == TY_SLICE || (f->kind == TY_ARRAY && f->count == t->count))) {
        f = type_unqual(f->elem);
        t = type_unqual(t->elem);
    }
    if (!f || !t || f == t || strcmp(type_name(f), type_name(t)) != 0) return false;
    if (!((type_is_record(f) && f->rec) || (type_is_enum(f) && f->enm))) return false;
    if (!((type_is_record(t) && t->rec) || (type_is_enum(t) && t->enm))) return false;
    *bf = f;
    *bt = t;
    return true;
}

/* M6: t (one of a same_name_types pair; `named` its record / enum) spelled
 * so the two read differently: as this file names it (`geo.Pt`, or `Pt`
 * for its own), else with the file that declares it. */
static const char *spell_distinct(Sema *s, const Type *t, const Type *named) {
    bool ok;
    const char *sp = sema_spell_type(s, t, &ok);
    const SourceFile *f;
    if (ok) return arena_printf(&s->c->arena, "`%s`", sp);
    f = span_src(s, type_is_record(named) ? named->rec->span : named->enm->span);
    return arena_printf(&s->c->arena, "`%s` (of %s)", type_name(t), f && f->path ? f->path : "?");
}

/* M9 review: would sema_coerce accept `e` for the type `to`, without
 * reporting anything? (The pointer-to-array help of report_e0302 is only
 * offered when its rewrite would type-check.) Mirrors sema_coerce's cases;
 * an untyped integer constant must also fit `to`. */
static bool coerce_would_succeed(const Sema *s, const Expr *e, const Type *to) {
    const Type *from = e ? e->type : NULL;
    to = type_unqual(to);
    if (!from || !to || type_is_poison(from) || type_is_poison(to)) return false;
    if (from == to) return true;
    if (pending(from)) {
        if (!conv_implicit(from, to)) return false;
        return !type_is_integer(to) || untyped_float(from) || leaves_fit(s, e, to);
    }
    if (from->kind == TY_UNTYPED_ZERO) return type_is_value(to);
    if (from->kind == TY_UNTYPED_STR) {
        ConvCell c = conv_ref_cell(from, to);
        return c == CONV_LIT_STR || c == CONV_LIT_PTR;
    }
    if (to->kind == TY_C_CHAR && e->kind == EXPR_INT && e->int_lit.form == INTLIT_CHAR && from->kind == TY_U8)
        return e->int_lit.magnitude <= 127; /* M6: an ASCII 'A' as a c_char */
    return conv_implicit(from, to);
}

static void report_e0302(Sema *s, const Expr *e, const Target *t) {
    const Type *from = e->type, *to = type_unqual(t->type), *bf = NULL, *bt = NULL;
    Diagnostic *dg;
    bool twins = same_name_types(from, to, &bf, &bt);
    /* twins: "cannot assign `geo.Pt` to `Pt`", not `Pt` to `Pt`; ft / tn
     * are quoted */
    const char *ft = twins ? spell_distinct(s, from, bf) : tdesc(s, from);
    const char *tn = twins ? spell_distinct(s, to, bt) : arena_printf(&s->c->arena, "`%s`", type_name(to));
    if (twins && strcmp(ft, tn) == 0) { /* still alike: name the files */
        const SourceFile *ff = span_src(s, type_is_record(bf) ? bf->rec->span : bf->enm->span);
        const SourceFile *tf = span_src(s, type_is_record(bt) ? bt->rec->span : bt->enm->span);
        ft = arena_printf(&s->c->arena, "`%s` (of %s)", type_name(from), ff && ff->path ? ff->path : "?");
        tn = arena_printf(&s->c->arena, "`%s` (of %s)", type_name(to), tf && tf->path ? tf->path : "?");
    }
    switch (t->kind) {
    case TGT_ARG:
        dg = diag_report(E(s), DIAG_E0318, e->span, "mismatched types: cannot pass %s as an %s argument of `%s`", ft,
                         tn, t->fname ? t->fname : "?");
        if (t->param && t->param->name.name)
            diag_note(E(s), dg, t->param->name.span, "parameter `%s` is %s", t->param->name.name, tn);
        break;
    case TGT_RETURN:
        dg = diag_report(E(s), DIAG_E0319, e->span, "mismatched types: cannot return %s from `%s`, which returns %s",
                         ft, t->fname ? t->fname : "?", tn);
        break;
    case TGT_CASE:
        dg = diag_report(E(s), DIAG_E0302, e->span,
                         "mismatched types: a case value of %s cannot match a switch value of type %s", ft, tn);
        break;
    case TGT_BOUND:
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: %s cannot bound a counting loop over %s", ft,
                         tn);
        break;
    case TGT_ELEM:
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: %s cannot be an element of type %s", ft, tn);
        break;
    case TGT_RESULT:
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: cannot assign %s to %s", ft, tn);
        break;
    case TGT_ASSIGN:
    case TGT_INIT:
    default:
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: cannot assign %s to %s", ft, tn);
        break;
    }
    diag_primary_label(E(s), dg, "this is %s", ft);
    if (!span_is_none(t->span)) diag_label(E(s), dg, t->span, "this is %s", tn);
    if (t->sym) diag_note(E(s), dg, t->sym->decl_span, "`%s` declared here", t->sym->name);
    /* M9 (a dogfood finding): `buf[n]` with buf a `*[N]T` indexes the
     * POINTER, as in C, and names a whole `[N]T`; say so instead of leaving
     * "cannot assign `u8` to `[24]u8`" to puzzle over. M9 review: only when
     * the value would fit an element (`T`), so the rewrite really compiles;
     * a `[3]u8` assigned through a `*[4]u8` gets no such help */
    if (t->place && t->place->kind == EXPR_INDEX && t->place->index.base && t->place->index.index &&
        type_is_ptr(t->place->index.base->type) && type_is_array(type_unqual(t->place->index.base->type->elem)) &&
        coerce_would_succeed(s, e, type_unqual(t->place->index.base->type->elem)->elem)) {
        const char *b = sema_span_text(s, t->place->index.base->span);
        diag_help(E(s), dg,
                  "`%s` is a pointer to `%s`, and indexing a pointer steps over whole arrays (as in C); "
                  "to index the array it points to, write `(OPEN YOUR MIND %s)[%s]`",
                  b, type_name(type_unqual(t->place->index.base->type->elem)), b,
                  sema_span_text(s, t->place->index.index->span));
    }
    if (twins) {
        Span fs = type_is_record(bf) ? bf->rec->span : bf->enm->span;
        Span ts = type_is_record(bt) ? bt->rec->span : bt->enm->span;
        const SourceFile *ff = span_src(s, fs), *tf = span_src(s, ts);
        diag_note(E(s), dg, fs, "this `%s` is declared in %s", type_name(bf), ff && ff->path ? ff->path : "?");
        diag_note(E(s), dg, ts, "the other `%s` is declared in %s: records and enums of different modules are "
                                "different types", type_name(bt), tf && tf->path ? tf->path : "?");
    }
    if (e->kind == EXPR_NAME && e->sym && e->sym->kind == SYM_FUNC) {
        /* M5: a method's name is its function value */
        if (type_is_fn(to) && type_is_fn(from))
            note_fn_mismatch(s, dg, e->sym, from, to);
        else
            diag_note(E(s), dg, e->sym->decl_span,
                      "`%s` is a method; its name alone is a function value (call it: `%s(%s)`)", e->sym->name,
                      e->sym->name, type_is_fn(from) && from->nparams ? "..." : "");
    }
    note_pointer_mismatch(s, dg, e, from, to);
    if (from && from->kind == TY_UNTYPED_STR) {
        if (conv_ref_cell(from, to) == CONV_LIT_ARRAY)
            diag_help(E(s), dg, "a string literal fills a `[N]u8` only as an initialiser; copy it element by element, "
                                "or use a `str`");
        else
            diag_help(E(s), dg, "a string literal is a `str` (or a `*const u8`): its bytes are read-only");
    } else if (from && from->kind == TY_UNTYPED_INT && type_is_ptr(to)) {
        diag_help(E(s), dg, "for a null pointer write `@PLAIN ZERO`; for an address `I'M A COP YOU IDIOT(%s, %s)`",
                  tsp(s, to), sema_span_text(s, e->span));
    } else if (from && from->kind == TY_UNTYPED_INT && type_is_bool(to)) {
        diag_help(E(s), dg, "write `@NO PROBLEMO` or `@I LIED`, or compare: `%s IT'S NOT A TUMOR 0`",
                  sema_span_text(s, e->span));
    } else if ((type_is_float(from) || untyped_float(from)) && type_is_bool(to)) {
        diag_help(E(s), dg, "compare: `%s IT'S NOT A TUMOR 0.0`", sema_span_text(s, e->span));
    } else if (type_is_bool(from) && type_is_float(to)) {
        diag_help(E(s), dg, "a bool never converts to a float; cast through an integer: "
                            "`I'M A COP YOU IDIOT(%s, I'M A COP YOU IDIOT(i32, %s))`",
                  tsp(s, to), sema_span_text(s, e->span));
    } else if (type_is_ptr(from) && type_is_bool(to)) {
        diag_help(E(s), dg, "compare with null: `%s IT'S NOT A TUMOR @PLAIN ZERO`", sema_span_text(s, e->span));
    } else if (type_is_str(from) && type_is_ptr(to)) {
        diag_help(E(s), dg, "a `str` is not NUL-terminated in general; its bytes are `%s.ptr`",
                  sema_span_text(s, e->span));
    } else if (type_is_ptr(to) && type_is_integer(from) && !conv_cast_ok(from, to)) {
        diag_help(E(s), dg, "integers become pointers only from `usize` / `isize`: `I'M A COP YOU IDIOT(%s, "
                            "I'M A COP YOU IDIOT(usize, %s))`",
                  tsp(s, to), sema_span_text(s, e->span));
    } else if (conv_cast_ok(from, to)) {
        /* M6: the cast names `to` as this file can (`p.Mood`); a type this
         * file cannot name gets the help without a fix-it */
        bool nameable;
        const char *ts = sema_spell_type(s, to, &nameable);
        diag_help(E(s), dg, nameable ? "convert explicitly: `I'M A COP YOU IDIOT(%s, %s)`"
                                     : "convert explicitly: `I'M A COP YOU IDIOT(%s, %s)` (this file names `%s` once it "
                                       "imports its module)",
                  ts, sema_span_text(s, e->span), ts);
        if (nameable)
            diag_fixit(E(s), dg, e->span,
                       arena_printf(&s->c->arena, "I'M A COP YOU IDIOT(%s, %s)", ts, span_exact(s, e->span)));
    }
}

/* ---- M5: packed fields, opaque pointees ---------------------------------------------------- */

/* The @packed record a PL_UNALIGNED place lies in (the innermost field of a
 * packed record on its path), or NULL. */
static const Type *packed_record_of(const Expr *e) {
    while (e) {
        if (e->kind == EXPR_MEMBER && e->member.which == MEMBER_FIELD && e->member.base) {
            const Type *vt = type_unqual(e->member.base->type);
            if (e->member.auto_deref && vt) vt = type_unqual(vt->elem);
            if (type_is_record(vt) && vt->rec->packed) return vt;
            if (e->member.auto_deref) return NULL; /* *p is an aligned record */
            e = e->member.base;
            continue;
        }
        if (e->kind == EXPR_INDEX && e->index.base && type_is_array(e->index.base->type)) {
            e = e->index.base;
            continue;
        }
        if (e->kind == EXPR_MEMBER && e->member.which == MEMBER_FIELD && !e->member.auto_deref && e->member.base) {
            e = e->member.base; /* M5: a field of a record object */
            continue;
        }
        return NULL;
    }
    return NULL;
}

/* E0323: `what` (take the address of, make a slice of) a place inside an
 * @packed record; `at` is the operator. */
static void report_packed(Sema *s, const Expr *e, Span at, const char *what) {
    const Type *r = packed_record_of(e);
    Diagnostic *dg = diag_report(E(s), DIAG_E0323, at, "cannot %s `%s`: it lies in the `@packed` record `%s`", what,
                                 sema_span_text(s, e->span), r ? type_name(r) : "?");
    diag_primary_label(E(s), dg, "its address may be misaligned");
    if (r && r->rec && r->rec->decl && !span_is_none(r->rec->decl->attrs.packed_span))
        diag_note(E(s), dg, r->rec->decl->attrs.packed_span, "`%s` is `@packed` here", type_name(r));
    diag_help(E(s), dg, "copy the field into a local first: `HEY CHRISTMAS TREE tmp YOU SET US UP %s`",
              sema_span_text(s, e->span));
}

/* The opaque record a pointer type points to, or NULL. */
static const Type *opaque_pointee(const Type *t) {
    const Type *p = type_is_ptr(t) && t->elem ? type_unqual(t->elem) : NULL;
    return type_is_opaque(p) ? p : NULL;
}

/* E0322: an operation that needs the size of the opaque pointee of `pt`. */
static void report_opaque_pointee(Sema *s, Span at, const Type *pt, const char *what) {
    const Type *o = opaque_pointee(pt);
    Diagnostic *dg = diag_report(E(s), DIAG_E0322, at, "cannot %s `%s`: `%s` is an opaque record", what, type_name(pt),
                                 type_name(o));
    diag_primary_label(E(s), dg, "`%s` has no known size or fields", type_name(o));
    if (o && o->rec && !span_is_none(o->rec->span))
        diag_note(E(s), dg, o->rec->span, "`%s` is declared opaque (`I'M A FRIEND OF SARAH CONNOR`) here", type_name(o));
    diag_help(E(s), dg, "only pass `%s` around and compare it; the code that defines `%s` reads it", type_name(pt),
              type_name(o));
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
    if (e->place & PL_UNALIGNED) { /* M5 */
        report_packed(s, e, e->span, "make a slice of");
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

/* ---- M5: record literals (S46) ---------------------------------------------------------------- */

/* The direct member of `outer` that holds `inner` (an anonymous member's
 * record), or NULL. */
static const Field *member_holding(const Type *outer, const Type *inner) {
    uint32_t i;
    if (!type_is_record(outer) || !outer->rec) return NULL;
    for (i = 0; i < outer->rec->nfields; i++)
        if (type_unqual(outer->rec->fields[i].type) == inner) return &outer->rec->fields[i];
    return NULL;
}

/* The candidates of a "did you mean" over a record's fields. */
static StrId suggest_field(Sema *s, const Type *r, StrId name) {
    StrId *cands = NULL;
    uint32_t i;
    if (!type_record_complete(r)) return NULL;
    for (i = 0; i < r->rec->nflat; i++) vec_push(&s->c->arena, cands, r->rec->flat[i].field->name);
    return suggest_name(name, cands, vec_len(cands));
}

/* E0334 for an unknown field name of record r at `at`. */
static void report_no_field(Sema *s, Span at, StrId name, const Type *r, const Expr *base) {
    StrId sug = suggest_field(s, r, name);
    Diagnostic *dg = diag_report(E(s), DIAG_E0334, at, "no field `%s` in `%s`", name, type_name(r));
    diag_primary_label(E(s), dg, "unknown field");
    if (base) diag_label(E(s), dg, base->span, "this is %s", tdesc(s, base->type));
    if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
    if (r->rec && r->rec->name && !span_is_none(r->rec->span))
        diag_note(E(s), dg, r->rec->span, "`%s` is declared here", type_name(r));
}

static void check_record_lit(Sema *s, Expr *e, const Type *R) {
    size_t i, n = vec_len(e->brace.elems);
    const Field **fields = NULL;
    bool bad = false;
    Diagnostic *dg;
    Map seen, used;
    if (type_is_opaque(R)) {
        sema_report_opaque(s, e->span, R, "the type of a composite literal");
        e->type = s->t_poison;
        return;
    }
    if (!type_record_complete(R)) { /* a record in error: reported */
        e->type = s->t_poison;
        return;
    }
    if (!e->brace.names) {
        /* positional: the direct members in declaration order */
        if (R->rec->is_union && n > 1) {
            dg = diag_report(E(s), DIAG_E0344, e->brace.elems[1]->span,
                             "a union literal initialises one member, but %zu values are given", n);
            diag_primary_label(E(s), dg, "a second member");
            diag_help(E(s), dg, "name the member to set: `%s{%s: ...}`", type_name(R),
                      R->rec->nfields && R->rec->fields[0].name ? R->rec->fields[0].name : "x");
            e->type = s->t_poison;
            return;
        }
        if (n > R->rec->nfields) {
            dg = diag_report(E(s), DIAG_E0331, e->brace.elems[R->rec->nfields]->span,
                             "too many elements for `%s`: %zu given, it has %u member%s", type_name(R), n,
                             (unsigned)R->rec->nfields, R->rec->nfields == 1 ? "" : "s");
            diag_primary_label(E(s), dg, "element %u has no member", (unsigned)R->rec->nfields + 1u);
            diag_help(E(s), dg, "members left out are zero; more elements than members are an error");
            e->type = s->t_poison;
            return;
        }
        for (i = 0; i < n; i++) {
            const Field *f = &R->rec->fields[i];
            Target et;
            memset(&et, 0, sizeof et);
            et.kind = TGT_ELEM;
            et.type = f->type;
            et.span = span_none();
            sema_expr_to(s, &e->brace.elems[i], &et);
            vec_push(&s->c->arena, fields, f);
            if (!e->brace.elems[i]->type || type_is_poison(e->brace.elems[i]->type)) bad = true;
        }
        e->brace.fields = fields;
        e->type = bad ? s->t_poison : R;
        return;
    }
    /* named: any field reachable without a dot, once; one member per union */
    map_init(&seen, &s->c->arena);
    map_init(&used, &s->c->arena);
    for (i = 0; i < n; i++) {
        const Ident *nm = &e->brace.names[i];
        const FieldHit *hit = type_record_lookup(R, nm->name);
        const Field *f = hit ? hit->field : NULL;
        Target et;
        vec_push(&s->c->arena, fields, f);
        if (!f) {
            report_no_field(s, nm->span, nm->name, R, NULL);
            bad = true;
            continue;
        }
        if (map_get(&seen, f)) {
            const Ident *first = (const Ident *)map_get(&seen, f);
            dg = diag_report(E(s), DIAG_E0345, nm->span, "field `%s` is initialised twice", nm->name);
            diag_primary_label(E(s), dg, "second value for `%s`", nm->name);
            diag_note(E(s), dg, first->span, "first initialised here");
            bad = true;
            continue;
        }
        map_put(&seen, f, (void *)nm);
        {
            /* the union members on the way from the leaf up to R */
            const Type *rec = type_unqual(f->record);
            const Field *member = f;
            bool clash = false;
            while (rec && !clash) {
                if (type_is_union(rec)) {
                    const Field *prev = (const Field *)map_get(&used, rec);
                    if (prev && prev != member) clash = true;
                    else map_put(&used, rec, (void *)member);
                }
                if (rec == R || !rec->rec || !rec->rec->parent) break;
                member = member_holding(rec->rec->parent, rec);
                rec = rec->rec->parent;
            }
            if (clash) {
                dg = diag_report(E(s), DIAG_E0344, nm->span, "`%s` and another member of the same union are both "
                                 "initialised", nm->name);
                diag_primary_label(E(s), dg, "a union holds one member at a time");
                diag_help(E(s), dg, "initialise only one of its members");
                bad = true;
                continue;
            }
        }
        memset(&et, 0, sizeof et);
        et.kind = TGT_ELEM;
        et.type = f->type;
        et.span = span_none();
        sema_expr_to(s, &e->brace.elems[i], &et);
        if (!e->brace.elems[i]->type || type_is_poison(e->brace.elems[i]->type)) bad = true;
    }
    e->brace.fields = fields;
    e->type = bad ? s->t_poison : R;
}

/* A brace literal converted to its target type (S34; M5: S46). */
static void check_brace(Sema *s, Expr *e, const Target *t, const Type *to) {
    size_t i, n = vec_len(e->brace.elems);
    Target et;
    Diagnostic *dg;
    if (!to || type_is_poison(to)) {
        e->type = s->t_poison;
        return;
    }
    if (type_is_record(to)) { /* M5 */
        check_record_lit(s, e, to);
        return;
    }
    if (type_is_array(to) && e->brace.names) {
        dg = diag_report(E(s), DIAG_E0346, e->span, "a literal with field names needs a record type, not `%s`",
                         type_name(to));
        diag_primary_label(E(s), dg, "named elements `{x: ...}` set fields");
        if (!span_is_none(t->span)) diag_label(E(s), dg, t->span, "this is `%s`", type_name(to));
        diag_help(E(s), dg, "an array literal lists its elements in order: `{1, 2, 3}`");
        e->type = s->t_poison;
        return;
    }
    if (!type_is_array(to)) {
        dg = diag_report(E(s), DIAG_E0332, e->span, "a brace literal needs an array or record type, not %s",
                         tdesc(s, to));
        diag_primary_label(E(s), dg, "brace literals build arrays and records");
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

/* M5: `T{...}` (EXPR_BRACE with brace.type): its own type, so it needs no
 * target. E0218 for an unknown name, E0346 for a type that is neither a
 * record nor an array (typedefs followed). */
static const Type *check_typed_brace(Sema *s, Expr *e) {
    TypeExpr *te = e->brace.type;
    const Type *t;
    Target tg;
    Diagnostic *dg;
    if (te->kind == TYPEX_NAME && te->qualifier.name && !te->sym) return s->t_poison; /* M6: reported (1q) */
    if (te->kind == TYPEX_NAME && te->name.name && !te->qualifier.name && !type_lookup(s->tt, te->name.name) &&
        !sema_lookup_type(s, te->name.name)) {
        StrId *cands = NULL, sug;
        size_t i;
        Symbol *val = s->scope ? scope_lookup_value(s->scope, te->name.name) : NULL;
        for (i = 0; i < vec_len(s->m->types); i++) {
            const Decl *d = s->m->types[i];
            if (d->kind == DECL_RECORD && d->record.name.name) vec_push(&s->c->arena, cands, d->record.name.name);
            if (d->kind == DECL_TYPEDEF && d->typedef_.name.name) vec_push(&s->c->arena, cands, d->typedef_.name.name);
        }
        sug = suggest_name(te->name.name, cands, vec_len(cands));
        dg = diag_report(E(s), DIAG_E0218, te->span, "TYPE NOT DECLARED: `%s`", te->name.name);
        diag_primary_label(E(s), dg, "`%s{...}` needs a record or array type", te->name.name);
        if (val) diag_note(E(s), dg, val->decl_span, "`%s` is a variable, not a type", te->name.name);
        if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
        return s->t_poison;
    }
    t = sema_value_type(s, te, "a composite literal");
    if (!t || type_is_poison(t)) return s->t_poison;
    if (!type_is_record(t) && !type_is_array(t)) {
        dg = diag_report(E(s), DIAG_E0346, te->span, "`%s{...}`: a composite literal needs a record or array type, "
                         "not `%s`", sema_span_text(s, te->span), type_name(t));
        diag_primary_label(E(s), dg, "this is `%s`", type_name(t));
        if (sema_value_t(t) || type_is_enum(t) || type_is_ptr(t))
            diag_help(E(s), dg, "a value of `%s` is written directly; to convert one use `I'M A COP YOU IDIOT(%s, e)`",
                      tsp(s, t), tsp(s, t));
        return s->t_poison;
    }
    memset(&tg, 0, sizeof tg);
    tg.kind = TGT_INIT;
    tg.type = t;
    tg.span = te->span;
    check_brace(s, e, &tg, t);
    return e->type ? e->type : s->t_poison;
}

void sema_expr_to(Sema *s, Expr **pe, const Target *t) {
    Expr *saved = s->brace_ok;
    if (!*pe) return;
    s->brace_ok = *pe;
    sema_expr(s, *pe);
    s->brace_ok = saved;
    sema_coerce(s, pe, t);
}

/* M6: a char literal 'A' (u8) in 0..127, which is also a valid c_char
 * whatever c_char's signedness (conv.h "M6 C INTEROP CONVERSIONS"). */
static bool char_lit_ascii(const Expr *e) {
    return e && e->kind == EXPR_INT && e->int_lit.form == INTLIT_CHAR && e->type && e->type->kind == TY_U8 &&
           e->int_lit.magnitude <= 127;
}

void sema_coerce(Sema *s, Expr **pe, const Target *t) {
    Expr *e = *pe;
    const Type *from, *to = type_unqual(t->type);
    if (!e) return;
    if (e->kind == EXPR_BRACE && !e->type && !e->brace.type) { /* M4: allowed by sema_expr_to */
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
    if (to->kind == TY_C_CHAR && e->kind == EXPR_INT && e->int_lit.form == INTLIT_CHAR && from->kind == TY_U8) {
        /* M6: 'A' as a c_char (conv.h "M6"); outside 0..127 E0310 */
        if (char_lit_ascii(e)) e->type = to;
        else {
            report_e0310(s, e, intconst_make(e->int_lit.magnitude & 0xFFu, false), to);
            e->type = s->t_poison;
        }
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
    if (type_is_integer(t) || type_is_ptr(t) || type_is_fn(t)) { /* M4: a pointer is true unless null; M5: fn too */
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
        else if (type_is_enum(t) && t->enm->nmembers && e->cv.known) /* M8 review fix */
            /* a member (or an enum constant) compared with a member would be
             * a constant comparison; point at the variable it should test */
            diag_help(E(s), dg,
                      "`%s` is a constant of `%s`, not a truth value; compare a value of type `%s` with it: "
                      "`x YOU ARE NOT YOU YOU ARE ME %s`",
                      sema_span_text(s, e->span), type_name(t), type_name(t), sema_span_text(s, e->span));
        else if (type_is_enum(t) && t->enm->nmembers) /* M5 */
            diag_help(E(s), dg, "compare it with a member: `%s IT'S NOT A TUMOR %s.%s`", sema_span_text(s, e->span),
                      type_name(t), t->enm->members[0].name);
        else if (type_is_record(t))
            diag_help(E(s), dg, "a record is not a truth value; test one of its fields");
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

/* M5 E0219: a type name where a value is expected. */
static void report_type_as_value(Sema *s, const Expr *e, const Symbol *sym) {
    const Decl *d = sema_type_decl(s, sym);
    Diagnostic *dg = diag_report(E(s), DIAG_E0219, e->span, "`%s` is a type, not a value", sym->name);
    diag_primary_label(E(s), dg, "a type here");
    diag_note(E(s), dg, sym->decl_span, "`%s` is declared here", sym->name);
    if (d && d->kind == DECL_ENUM)
        diag_help(E(s), dg, "name one of its members: `%s.%s`", sym->name,
                  vec_len(d->enum_.members) && d->enum_.members[0].name.name ? d->enum_.members[0].name.name : "X");
    else if (d && d->kind == DECL_RECORD && !d->record.opaque)
        diag_help(E(s), dg, "build a value with a composite literal: `%s{...}` (or `@PLAIN ZERO`)", sym->name);
    else
        diag_help(E(s), dg, "types are used in declarations, `I'M A COP YOU IDIOT(T, e)`, `PUMPING IRON(T)` and "
                            "`T{...}`");
}

/* M5: a function name used as a value (S47): its fn type. */
static const Type *function_value(Sema *s, Expr *e, Symbol *fn) {
    uint32_t i;
    e->sym = fn;
    e->place = PL_NONE;
    fn->used = true;
    if (!fn->sig && fn->owner) {
        if (fn->owner->kind == DECL_EXTERN_FUNC) sema_build_extern(s, fn->owner); /* M6 */
        else sema_build_sig(s, fn->owner); /* defensive: normally built */
    }
    e->type = fn->sig && fn->sig->fn_type ? fn->sig->fn_type : s->t_poison;
    for (i = 0; fn->sig && i < fn->sig->nparams; i++) {
        if (type_is_c_va_list(type_unqual(fn->sig->params[i]))) { /* M6: a fn type cannot hold c_va_list */
            Diagnostic *dg = diag_report(E(s), DIAG_E0621, e->span,
                                         "`%s` takes a `c_va_list`: it cannot be used as a function value", fn->name);
            diag_primary_label(E(s), dg, "only a direct call can pass `@va_rest()`");
            diag_note(E(s), dg, fn->decl_span, "`%s` is declared here", fn->name);
            return e->type = s->t_poison;
        }
    }
    return e->type;
}

/* M5: may the EXPR_NAME e denote a function value? (no value of that name is
 * in scope, a non-main method has it, default dialect only) */
static bool func_owner(const Symbol *fn) {
    return fn && fn->kind == SYM_FUNC && fn->owner &&
           (fn->owner->kind == DECL_FUNC || fn->owner->kind == DECL_EXTERN_FUNC); /* M6: externs are values */
}

static Symbol *value_func(Sema *s, const Expr *e) {
    Symbol *fn;
    if (s->d.t1 || !e->name.name) return NULL;
    if (e->qualifier.name) return func_owner(e->sym) ? e->sym : NULL; /* M6: `q.f` (pass 1q) */
    if (s->scope ? scope_lookup_value(s->scope, e->name.name) : scope_lookup_local(s->module_scope, e->name.name))
        return NULL;
    fn = sema_lookup_func(s, e->name.name);
    return func_owner(fn) ? fn : NULL;
}

Symbol *sema_resolve_value(Sema *s, Expr *e, bool read) {
    Symbol *sym;
    StrId name = e->name.name;
    e->type = s->t_poison;
    if (!name) return NULL;
    if (e->qualifier.name) { /* M6: `q.name`, resolved by pass 1q (S61) */
        sym = e->sym;
        if (!sym) return NULL;
        if (sym->kind == SYM_FUNC) {
            Diagnostic *dg = diag_report(E(s), DIAG_E0202, e->span, "`%s.%s` is a function, not a variable",
                                         e->qualifier.name, name);
            diag_note(E(s), dg, sym->decl_span, "`%s` is declared here", name);
            return NULL;
        }
    } else {
        sym = s->scope ? scope_lookup_value(s->scope, name) : scope_lookup_local(s->module_scope, name);
    }
    if (!sym) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0202, e->span, "VARIABLE: %s NOT DECLARED!", name);
        StrId sug = suggest_visible(s, name);
        Symbol *fn = sema_lookup_func(s, name);
        const Decl *imp = module_find_qualifier(s->m, name);
        if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
        if (!sug && !imp && s->member_base == e) { /* M6: `goe.N` for `geo.N` */
            StrId q = module_suggest_qualifier(&s->c->arena, s->m, name);
            if (q) {
                diag_help(E(s), dg, "did you mean the module qualifier `%s`?", q);
                diag_fixit(E(s), dg, e->span, q);
            } else { /* M8: `Mod.CALM` for the enum `Mood` (`T.MEMBER`) */
                StrId *cands = NULL, t;
                size_t i;
                for (i = 0; i < vec_len(s->m->types); i++)
                    if (s->m->types[i]->kind == DECL_ENUM && s->m->types[i]->enum_.name.name)
                        vec_push(&s->c->arena, cands, s->m->types[i]->enum_.name.name);
                t = suggest_name(name, cands, vec_len(cands));
                if (t) {
                    diag_help(E(s), dg, "did you mean the enum `%s`?", t);
                    diag_fixit(E(s), dg, e->span, t);
                }
            }
        }
        if (imp) { /* M6 */
            diag_note(E(s), dg, imp->import_.path_span, "`%s` is the qualifier of this import, not a value", name);
            diag_help(E(s), dg, "name one of the module's declarations: `%s.name`", name);
        } else if (fn) {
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
    if (sym->kind == SYM_TYPE) { /* M5 */
        report_type_as_value(s, e, sym);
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

/* M6 E0313 help for a c_* operand `c` mixed with the integer `o`: a cast
 * that keeps every value on every supported target (type_c_lossless) -
 * widen `c` to `o`'s type, else `o` to `c`'s, else both to the narrowest
 * of i16 / i32 / i64 that holds both; never a narrowing cast whose result
 * depends on the target (`c_char` is signed on some and unsigned on
 * others). */
static void c_mix_help(Sema *s, Diagnostic *dg, const Expr *c, const Expr *o) {
    static const TypeKind wide[] = {TY_I16, TY_I32, TY_I64};
    const Type *ct = type_unqual(c->type), *ot = type_unqual(o->type);
    size_t i;
    if (type_c_lossless(ct->kind, ot->kind)) {
        diag_help(E(s), dg, "convert the `%s` operand, which `%s` holds on every target: `I'M A COP YOU IDIOT(%s, %s)`",
                  type_name(ct), type_name(ot), tsp(s, ot), sema_span_text(s, c->span));
        return;
    }
    if (type_c_lossless(ot->kind, ct->kind)) {
        diag_help(E(s), dg, "convert the `%s` operand, which `%s` holds on every target: `I'M A COP YOU IDIOT(%s, %s)`",
                  type_name(ot), type_name(ct), tsp(s, ct), sema_span_text(s, o->span));
        return;
    }
    for (i = 0; i < sizeof wide / sizeof wide[0]; i++)
        if (type_c_lossless(ct->kind, wide[i]) && type_c_lossless(ot->kind, wide[i])) {
            const Type *w = type_scalar(s->tt, wide[i]);
            diag_help(E(s), dg, "convert both operands to `%s`, which holds every value of both on every target: "
                                "`I'M A COP YOU IDIOT(%s, %s)` and `I'M A COP YOU IDIOT(%s, %s)`",
                      type_name(w), type_name(w), sema_span_text(s, c->span), type_name(w),
                      sema_span_text(s, o->span));
            return;
        }
    diag_help(E(s), dg, "cast one side: `I'M A COP YOU IDIOT(%s, %s)` (the cast wraps values `%s` cannot hold)",
              tsp(s, ct), sema_span_text(s, o->span), type_name(ct));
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
        else if (type_is_enum(bad->type)) /* M5 */
            diag_help(E(s), dg, "cast to the base type: `I'M A COP YOU IDIOT(%s, %s)`", tsp(s, bad->type->elem),
                      sema_span_text(s, bad->span));
        else if (type_is_fn(bad->type))
            diag_help(E(s), dg, "function values support only `==` / `!=`, truth tests and calls");
        else if (type_is_record(bad->type))
            diag_help(E(s), dg, "records have no operators; use their fields");
        return;
    }
    if (err == DIAG_E0336) { /* M4 */
        const Expr *agg = type_is_aggregate(l->type) || type_is_fn(l->type) || (l->type && l->type->kind == TY_UNTYPED_STR)
                              ? l
                              : r;
        dg = diag_report(E(s), DIAG_E0336, op_span, "`%s` cannot compare %s", ot, tdesc(s, agg->type));
        diag_label(E(s), dg, l->span, "this is %s", tdesc(s, l->type));
        diag_label(E(s), dg, r->span, "this is %s", tdesc(s, r->type));
        if (type_is_fn(agg->type)) { /* M5 */
            diag_note(E(s), dg, span_none(), "function values have no order; they are equal or not");
            diag_help(E(s), dg, "use `==` / `!=` (`YOU ARE NOT YOU YOU ARE ME` / `IT'S NOT A TUMOR`)");
        } else if (type_is_record(agg->type)) {
            diag_note(E(s), dg, span_none(), "records and unions have no built-in comparison");
            diag_help(E(s), dg, "compare their fields one by one");
        } else {
            diag_note(E(s), dg, span_none(), "arrays, slices and `str` have no built-in comparison");
            diag_help(E(s), dg, "compare their lengths and elements in a loop; for strings use `str.eq` / `str.cmp` "
                                "(COME WITH ME IF YOU WANT TO LIVE \"std/str\")");
        }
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
        diag_help(E(s), dg, "cast one side, e.g. `I'M A COP YOU IDIOT(%s, %s)`", tsp(s, sug),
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
            diag_help(E(s), dg, "convert the integer: `I'M A COP YOU IDIOT(%s, %s)`", tsp(s, fl->type),
                      sema_span_text(s, in->span));
        else
            diag_help(E(s), dg, "convert one operand with `I'M A COP YOU IDIOT(T, ...)`");
        return;
    }
    dg = diag_report(E(s), DIAG_E0313, op_span, "mismatched operand types in %s: %s and %s",
                     ctx ? ctx : arena_printf(&s->c->arena, "`%s`", ot), tdesc(s, l->type), tdesc(s, r->type));
    diag_label(E(s), dg, l->span, "this is %s", tdesc(s, l->type));
    diag_label(E(s), dg, r->span, "this is %s", tdesc(s, r->type));
    if (type_is_enum(l->type) || type_is_enum(r->type)) { /* M5 */
        const Expr *en = type_is_enum(l->type) ? l : r;
        diag_help(E(s), dg, "an enum compares only with values of the same enum: compare with a member (`%s.%s`) or "
                            "cast to the base type `%s`",
                  type_name(en->type), en->type->enm->nmembers ? en->type->enm->members[0].name : "X",
                  type_name(en->type->elem));
    } else if (type_is_fn(l->type) || type_is_fn(r->type)) {
        diag_help(E(s), dg, "function values compare only with the same function type or `@PLAIN ZERO`");
    } else if ((type_is_c_int(l->type) || type_is_c_int(r->type)) && type_is_integer(l->type) &&
               type_is_integer(r->type)) { /* M6 */
        const Expr *c = type_is_c_int(l->type) ? l : r, *o = c == l ? r : l;
        if (c->type->kind == TY_C_CHAR || o->type->kind == TY_C_CHAR)
            diag_note(E(s), dg, span_none(), "`c_char` is signed on some targets and unsigned on others, so it mixes "
                                             "with no other integer type implicitly");
        else
            diag_note(E(s), dg, span_none(), "neither type holds every value of the other on every supported target");
        c_mix_help(s, dg, c, o);
    } else if ((type_is_ptr(l->type) && !type_is_ptr(r->type)) || (type_is_ptr(r->type) && !type_is_ptr(l->type)))
        diag_help(E(s), dg, "to test for null compare with `@PLAIN ZERO`; to compare addresses as numbers cast the "
                            "pointer: `I'M A COP YOU IDIOT(usize, p)`");
    else if (type_is_ptr(l->type) && type_is_ptr(r->type) && l->type->elem && r->type->elem) {
        /* the suggested cast keeps every qualifier of both pointees */
        const Type *to = type_ptr(s->c, type_qualified(s->c, type_unqual(l->type->elem),
                                                       type_quals(l->type->elem) | type_quals(r->type->elem)));
        diag_help(E(s), dg, "pointers to different types do not mix; cast one: `I'M A COP YOU IDIOT(%s, %s)`",
                  tsp(s, to), sema_span_text(s, r->span));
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
    /* M6: `c == 'A'` with c: c_char - the char literal is a c_char */
    if (lt && lt->kind == TY_C_CHAR && char_lit_ascii(e->binary.rhs)) rt = e->binary.rhs->type = lt;
    else if (rt && rt->kind == TY_C_CHAR && char_lit_ascii(e->binary.lhs)) lt = e->binary.lhs->type = rt;
    if ((op == BIN_ADD || op == BIN_SUB) && (opaque_pointee(lt) || opaque_pointee(rt))) { /* M5 */
        report_opaque_pointee(s, e->binary.op_span, opaque_pointee(lt) ? lt : rt, "do pointer arithmetic on");
        return s->t_poison;
    }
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
        diag_primary_label(E(s), dg, "an `IT CAN'T BE BARGAINED WITH` constant is a value, not an object");
        diag_note(E(s), dg, e->sym->decl_span, "`%s` declared here", e->sym->name);
        diag_help(E(s), dg, "declare it with `HEY CHRISTMAS TREE` to give it storage");
        return;
    }
    if (e->kind == EXPR_NAME && e->sym && e->sym->kind == SYM_FUNC) { /* M5 */
        dg = diag_report(E(s), DIAG_E0324, e->span, "cannot %s function `%s`", what, e->sym->name);
        diag_primary_label(E(s), dg, "a function is not an object");
        diag_help(E(s), dg, "a function name is already a value: write `%s` (a `%s`)", e->sym->name, type_name(e->type));
        return;
    }
    dg = diag_report(E(s), DIAG_E0324, e->span, "cannot %s `%s`: it is not a place", what, txt);
    if (e->kind == EXPR_BRACE && e->brace.type) { /* M5 */
        diag_primary_label(E(s), dg, "a composite literal is a temporary value");
        diag_help(E(s), dg, "store it in a variable first: `HEY CHRISTMAS TREE v YOU SET US UP %s`", txt);
        return;
    }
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
    case EXPR_MEMBER: /* M5 */
        if (e->member.which == MEMBER_FIELD) {
            diag_primary_label(E(s), dg, "a field of a temporary record (a call result or a composite literal)");
            diag_help(E(s), dg, "store the record in a variable first");
        } else {
            diag_primary_label(E(s), dg, "this value is a temporary");
        }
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
    if (o->place & PL_UNALIGNED) { /* M5 (S53) */
        report_packed(s, o, e->unary.op_span, "take the address of");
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
    if (opaque_pointee(t)) { /* M5 */
        report_opaque_pointee(s, e->unary.op_span, t, "dereference");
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
    if (e->cast.operand->kind == EXPR_BRACE && !e->cast.operand->brace.type && to && !type_is_poison(to)) {
        /* M5: an untyped `{...}` takes the cast's type (an identity cast) */
        Target tg;
        memset(&tg, 0, sizeof tg);
        tg.kind = TGT_INIT;
        tg.type = to;
        tg.span = e->cast.to->span;
        sema_expr_to(s, &e->cast.operand, &tg);
        return type_is_poison(e->cast.operand->type) ? s->t_poison : to;
    }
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
                      tsp(s, to), sema_span_text(s, e->cast.operand->span));
        else if (type_is_ptr(from) && type_is_bool(to))
            diag_help(E(s), dg, "compare with null: `%s IT'S NOT A TUMOR @PLAIN ZERO`",
                      sema_span_text(s, e->cast.operand->span));
        else if (type_is_ptr(from) && type_is_numeric(to))
            diag_help(E(s), dg, "a pointer converts only to `usize` / `isize`: `I'M A COP YOU IDIOT(%s, "
                                "I'M A COP YOU IDIOT(usize, %s))`",
                      tsp(s, to), sema_span_text(s, e->cast.operand->span));
        else if (type_is_ptr(to) && type_is_numeric(from))
            diag_help(E(s), dg, "only `usize` / `isize` convert to a pointer: `I'M A COP YOU IDIOT(%s, "
                                "I'M A COP YOU IDIOT(usize, %s))`",
                      tsp(s, to), sema_span_text(s, e->cast.operand->span));
        else if (type_is_str(from) && type_is_slice(to))
            diag_help(E(s), dg, "a `str`'s bytes are read-only; copy them into a `[]u8`");
        else if (type_is_slice(from) && type_is_ptr(to))
            diag_help(E(s), dg, "a slice's pointer is `%s.ptr`", sema_span_text(s, e->cast.operand->span));
        /* M5 */
        else if (type_is_fn(from) && type_is_fn(to))
            diag_help(E(s), dg, "a function value converts to another function type only on purpose, through "
                                "`*void`: `I'M A COP YOU IDIOT(%s, I'M A COP YOU IDIOT(*void, %s))`",
                      tsp(s, to), sema_span_text(s, e->cast.operand->span));
        else if (type_is_fn(from) || type_is_fn(to))
            diag_help(E(s), dg, "a function value converts only to and from `*void` (and `*const void`)");
        else if (type_is_enum(from) && type_is_enum(to))
            diag_help(E(s), dg, "cast through the base type: `I'M A COP YOU IDIOT(%s, I'M A COP YOU IDIOT(%s, %s))`",
                      tsp(s, to), tsp(s, from->elem), sema_span_text(s, e->cast.operand->span));
        else if (type_is_enum(from) || type_is_enum(to))
            diag_help(E(s), dg, "an enum converts only to and from integer types");
        else if (type_is_record(from) || type_is_record(to))
            diag_help(E(s), dg, "a record converts only to itself; build the other value from its fields");
        /* M5: no value of a fn / record / enum type was made (one cause, one
         * error: printing or calling it must not report again) */
        return type_is_fn(to) || type_is_record(to) || type_is_enum(to) ? s->t_poison : to;
    }
    if (from->kind == TY_UNTYPED_INT && type_is_enum(to)) {
        /* M5 'M': the constant at the enum's base type (must fit, E0310,
         * worded for the enum: wrapping is spelled through the base) */
        I128 v;
        Expr *at = e->cast.operand;
        if (pend_exact(s, e->cast.operand, &v, &at) == PX_OK && !i128_fits(v, to->elem)) {
            const char *txt = sema_span_text(s, e->cast.operand->span);
            Diagnostic *dg = diag_report(E(s), DIAG_E0310, e->cast.operand->span,
                                         "integer constant `%s` does not fit in `%s`, the base type of enum `%s`",
                                         txt, type_name(to->elem), type_name(to));
            diag_primary_label(E(s), dg, "`%s` holds %s", type_name(to->elem), range_str(s, to->elem));
            diag_help(E(s), dg, "to wrap it on purpose, convert through the base type: `I'M A COP YOU IDIOT(%s, "
                                "I'M A COP YOU IDIOT(%s, %s))`",
                      tsp(s, to), tsp(s, to->elem), txt);
            e->cast.operand->type = s->t_poison;
            return s->t_poison;
        }
        materialize(s, e->cast.operand, to->elem);
        return type_is_poison(e->cast.operand->type) ? s->t_poison : to;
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

/* M5: @offset_of(T, a.b.c) (S52): T a complete record; each step a field of
 * the previous step's record (anonymous members' fields named directly);
 * every step but the last a record field by value (E0343). */
static const Type *check_offset_of(Sema *s, Expr *e) {
    const Type *t = sema_type_expr(s, e->intrinsic.type_arg), *cur;
    const FieldHit *prev = NULL;
    uint64_t off = 0;
    size_t i, n = vec_len(e->intrinsic.path);
    Diagnostic *dg;
    if (!t) return s->t_poison;
    t = type_unqual(t);
    if (type_is_opaque(t)) {
        sema_report_opaque(s, e->intrinsic.type_arg->span, t, "the type of `@offset_of`");
        return s->t_poison;
    }
    if (!type_is_record(t)) {
        dg = diag_report(E(s), DIAG_E0343, e->intrinsic.type_arg->span, "`@offset_of` needs a record type, not `%s`",
                         type_name(t));
        diag_primary_label(E(s), dg, "this is `%s`", type_name(t));
        diag_help(E(s), dg, "write `@offset_of(Record, field)`");
        return s->t_poison;
    }
    if (!type_record_complete(t)) return s->t_poison; /* reported */
    cur = t;
    for (i = 0; i < n; i++) {
        const Ident *step = &e->intrinsic.path[i];
        const FieldHit *hit;
        if (!type_is_record(cur) || !type_record_complete(cur)) {
            /* the field's type as written: inside a type declaration the
             * record may only be laid out so far (its pointer fields then
             * have stand-in types, check_decl.c "SHAPES") */
            const Field *pf = prev ? prev->field : NULL;
            const RecordInfo *pr = pf && pf->record ? type_unqual(pf->record)->rec : NULL;
            const char *written = pr && pr->decl && pf->index < vec_len(pr->decl->fields) &&
                                          pr->decl->fields[pf->index].type
                                      ? sema_span_text(s, pr->decl->fields[pf->index].type->span)
                                      : type_name(cur);
            dg = diag_report(E(s), DIAG_E0343, step->span, "`%s` is not a record, so it has no field `%s`",
                             e->intrinsic.path[i - 1].name, step->name);
            diag_primary_label(E(s), dg, "`%s` is `%s`", e->intrinsic.path[i - 1].name, written);
            diag_help(E(s), dg, "each step of the path but the last must be a record field held by value");
            return s->t_poison;
        }
        hit = type_record_lookup(cur, step->name);
        if (!hit) {
            StrId sug = suggest_field(s, cur, step->name);
            dg = diag_report(E(s), DIAG_E0343, step->span, "no field `%s` in `%s`", step->name, type_name(cur));
            diag_primary_label(E(s), dg, "unknown field");
            if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
            return s->t_poison;
        }
        off += hit->offset;
        prev = hit;
        cur = type_unqual(hit->field->type);
        if (type_is_poison(cur)) return s->t_poison;
    }
    e->cv.known = true;
    e->cv.bits = off;
    return s->t_usize;
}

/* ---- M6: build constants, variadic intrinsics, default promotions ------------------------ */

static bool is_build_constant(const Expr *e) {
    switch (e->intrinsic.which) {
    case INTR_OS: case INTR_ARCH: case INTR_DEBUG: case INTR_FLAG: case INTR_HAS_FLAG: return true;
    default: return false;
    }
}

bool sema_promotion_stable(const Sema *s, const Type *t, const Type **promoted) {
    const Type *u = type_unqual(t);
    if (promoted) *promoted = NULL;
    if (!u || type_is_poison(u)) return true;
    if (type_is_enum(u)) {
        if (type_bits(u->elem) >= 32) return true;
        if (promoted) *promoted = s->t_cint;
        return false;
    }
    if (type_is_bool(u) || (type_is_integer(u) && type_bits(u) < 32)) {
        if (promoted) *promoted = s->t_cint;
        return false;
    }
    if (u->kind == TY_F32) {
        if (promoted) *promoted = s->t_f64;
        return false;
    }
    if (type_is_integer(u) || u->kind == TY_F64 || type_is_ptr(u) || type_is_fn(u)) return true;
    /* str, slices, arrays, records by value (decision (g)), c_va_list:
     * never passed to `...` (E0617) nor read with @va_arg */
    return false;
}

/* E0619: `@va_arg` / `@va_rest` outside a variadic function. */
static bool va_context_ok(Sema *s, const Expr *e) {
    Diagnostic *dg;
    if (s->fn && s->fn->kind == DECL_FUNC && s->fn->func.variadic) {
        s->fn->func.uses_va = true;
        return true;
    }
    dg = diag_report(E(s), DIAG_E0619, e->intrinsic.name_span, "`@%s` outside a variadic function",
                     e->intrinsic.which == INTR_VA_ARG ? "va_arg" : "va_rest");
    diag_primary_label(E(s), dg, "%s", s->fn ? "this function has no `...` parameter"
                                             : "only inside the body of a variadic function");
    if (s->fn && s->fn->kind == DECL_FUNC && s->fn->func.name.name)
        diag_note(E(s), dg, s->fn->func.name.span, "`%s` is declared here", s->fn->func.name.name);
    diag_help(E(s), dg, "declare the function with a final `...`: `LISTEN TO ME VERY CAREFULLY f(fmt: *const c_char, "
                        "...) GIVE THESE PEOPLE AIR c_int`");
    return false;
}

/* @va_arg(T) (S58): the next variadic argument, read as T. */
static const Type *check_va_arg(Sema *s, Expr *e) {
    const Type *t, *pr = NULL;
    bool ctx = va_context_ok(s, e);
    Diagnostic *dg;
    t = sema_value_type(s, e->intrinsic.type_arg, "the type of `@va_arg`");
    if (!ctx || !t || type_is_poison(t)) return s->t_poison;
    if (s->const_ctx) {
        dg = diag_report(E(s), sema_nonconst_code(s), e->span, "`@va_arg` is not a compile-time constant");
        diag_primary_label(E(s), dg, "it reads an argument at run time");
        return s->t_poison;
    }
    if (!sema_promotion_stable(s, t, &pr)) {
        const Type *u = type_unqual(t);
        if (pr) {
            dg = diag_report(E(s), DIAG_E0620, e->intrinsic.type_arg->span,
                             "`@va_arg(%s)`: a `%s` never arrives through `...`", type_name(u), type_name(u));
            diag_primary_label(E(s), dg, "default argument promotion turns it into `%s`", type_name(pr));
            diag_note(E(s), dg, span_none(), "read `%s` and cast: `I'M A COP YOU IDIOT(%s, @va_arg(%s))`",
                      type_name(pr), type_name(u), type_name(pr));
            diag_help(E(s), dg, "write `@va_arg(%s)`", type_name(pr));
        } else {
            dg = diag_report(E(s), DIAG_E0617, e->intrinsic.type_arg->span,
                             "`@va_arg(%s)`: a `%s` cannot be passed to `...`", type_name(u), type_name(u));
            diag_primary_label(E(s), dg, "no caller can pass this type");
            diag_help(E(s), dg, "read a pointer (`@va_arg(*%s)`) and pass the address", type_name(u));
        }
        return s->t_poison;
    }
    s->effects_seen++;
    return type_unqual(t);
}

/* @va_rest() (S58): only directly as the argument of a c_va_list parameter
 * (`ok`: Sema.va_rest_ok, set by check_args for exactly that argument). */
static const Type *check_va_rest(Sema *s, Expr *e, bool ok) {
    Diagnostic *dg;
    if (!va_context_ok(s, e)) return s->t_poison;
    if (ok) return s->t_vlist;
    dg = diag_report(E(s), DIAG_E0621, e->span, "`@va_rest()` can only be passed directly to a `c_va_list` parameter");
    diag_primary_label(E(s), dg, "the rest of the arguments cannot be %s here",
                       s->const_ctx ? "a constant" : "stored, returned, compared, printed or passed to `...`");
    diag_note(E(s), dg, span_none(), "each `@va_rest()` is a fresh `va_copy` of the function's arguments that lives "
                                     "only for one call");
    diag_help(E(s), dg, "pass it to a C function declared with a `c_va_list` parameter: `DO IT NOW vprintf(fmt, "
                        "@va_rest())`");
    return s->t_poison;
}

static const Type *check_intrinsic(Sema *s, Expr *e) {
    const Type *t;
    if (e->intrinsic.which == INTR_VA_ARG) return check_va_arg(s, e); /* M6 */
    if (e->intrinsic.which == INTR_ALIGN_OF) { /* M5: a usize constant (S52) */
        t = sema_value_type(s, e->intrinsic.type_arg, "the type of `@align_of`");
        if (!t || type_is_poison(t)) return s->t_poison;
        e->cv.known = true;
        e->cv.bits = type_unqual(t)->align;
        return s->t_usize;
    }
    if (e->intrinsic.which == INTR_OFFSET_OF) return check_offset_of(s, e);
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
        if (opaque_pointee(bt)) { /* M5 */
            report_opaque_pointee(s, e->index.lbracket, bt, "index");
            return s->t_poison;
        }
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
    if (opaque_pointee(bt)) { /* M5 */
        report_opaque_pointee(s, e->slice.lbracket, bt, "slice");
        return s->t_poison;
    }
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

/* M5: `Enum.MEMBER` (S45). `ts` is the SYM_TYPE the base names. */
static const Type *check_enum_member(Sema *s, Expr *e, Symbol *ts) {
    Expr *b = e->member.base;
    const Type *t = ts->type;
    StrId name = e->member.name.name;
    const EnumMemberInfo *mi = NULL;
    uint32_t idx = 0, i;
    Diagnostic *dg;
    b->sym = ts;
    b->place = PL_NONE;
    if (!t || type_is_poison(t)) return b->type = s->t_poison; /* a typedef in error */
    if (!type_is_enum(t)) {
        report_type_as_value(s, b, ts);
        return b->type = s->t_poison;
    }
    b->type = t;
    if (map_get(&s->bad_enums, t) || !name) return s->t_poison;
    if (t->enm->complete) {
        mi = type_enum_lookup(t, name, &idx);
    } else if (t == s->cur_enum) {
        /* inside its own body: only the members folded so far */
        const EnumDecl *ed = t->enm->decl;
        for (i = 0; i < s->enum_npartial && !mi; i++)
            if (s->enum_partial[i].name == name) {
                mi = &s->enum_partial[i];
                idx = i;
            }
        for (i = s->enum_npartial; !mi && ed && i < vec_len(ed->members); i++) {
            if (ed->members[i].name.name != name) continue;
            dg = diag_report(E(s), DIAG_E0316, e->span, "`%s` is used before its value is known",
                             sema_span_text(s, e->span));
            diag_primary_label(E(s), dg, "a member's value may only use the members before it");
            diag_note(E(s), dg, ed->members[i].name.span, "`%s` is declared here", name);
            return s->t_poison;
        }
    } else {
        return s->t_poison; /* not folded: on a cycle (reported) */
    }
    if (!mi) {
        StrId *cands = NULL, sug;
        for (i = 0; i < t->enm->nmembers; i++) vec_push(&s->c->arena, cands, t->enm->members[i].name);
        for (i = 0; t == s->cur_enum && i < s->enum_npartial; i++) vec_push(&s->c->arena, cands, s->enum_partial[i].name);
        sug = suggest_name(name, cands, vec_len(cands));
        dg = diag_report(E(s), DIAG_E0334, e->member.name.span, "no member `%s` in enum `%s`", name, type_name(t));
        diag_primary_label(E(s), dg, "unknown member");
        if (sug) diag_help(E(s), dg, "did you mean `%s.%s`?", sema_span_text(s, b->span), sug);
        if (!span_is_none(t->enm->span)) diag_note(E(s), dg, t->enm->span, "`%s` is declared here", type_name(t));
        return s->t_poison;
    }
    e->member.which = MEMBER_ENUM;
    e->member.enum_index = idx;
    e->cv.known = true;
    e->cv.bits = mi->bits;
    e->cv.f = 0.0;
    return t;
}

/* M5: a record field `b.name` (S44): b is the record (bt == vt) or one
 * pointer to it (auto-deref). */
static const Type *check_field(Sema *s, Expr *e, const Type *bt, const Type *vt) {
    Expr *b = e->member.base;
    const FieldHit *hit;
    uint8_t place;
    if (type_is_opaque(vt)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0322, e->member.name.span,
                                     "cannot access field `%s` of the opaque record `%s`", e->member.name.name,
                                     type_name(vt));
        diag_primary_label(E(s), dg, "`%s` has no known fields", type_name(vt));
        diag_label(E(s), dg, b->span, "this is %s", tdesc(s, bt));
        if (vt->rec && !span_is_none(vt->rec->span))
            diag_note(E(s), dg, vt->rec->span, "`%s` is declared opaque (`I'M A FRIEND OF SARAH CONNOR`) here",
                      type_name(vt));
        return s->t_poison;
    }
    if (!type_record_complete(vt)) return s->t_poison; /* in error: reported */
    hit = type_record_lookup(vt, e->member.name.name);
    if (!hit) {
        report_no_field(s, e->member.name.span, e->member.name.name, vt, b);
        return s->t_poison;
    }
    e->member.which = MEMBER_FIELD;
    e->member.field = hit->field;
    e->member.offset = hit->offset;
    if (e->member.auto_deref) {
        unsigned q = type_quals(bt->elem);
        place = (uint8_t)(PL_PLACE | (q & TQ_CONST ? PL_READONLY : 0) | (q & TQ_VOLATILE ? PL_VOLATILE : 0));
    } else {
        place = b->place;
    }
    if ((place & PL_PLACE) && vt->rec->packed) place |= PL_UNALIGNED;
    if (!(place & PL_PLACE)) place = PL_NONE;
    e->place = place;
    if (!hit->field->type || type_is_poison(hit->field->type)) return s->t_poison;
    return type_unqual(hit->field->type);
}

/* x.len / x.ptr (S33); members auto-dereference one pointer. M5: record
 * fields and enum members. */
static const Type *check_member(Sema *s, Expr *e) {
    Expr *b = e->member.base;
    const Type *bt, *vt;
    const char *name = e->member.name.name;
    Diagnostic *dg;
    uint32_t effects;
    bool undeclared_base = false;
    if (!b) return s->t_poison;
    if (b->kind == EXPR_NAME && b->qualifier.name) { /* M6: `q.Mood.X` (pass 1q) */
        if (b->sym && b->sym->kind == SYM_TYPE) return check_enum_member(s, e, b->sym);
    } else if (b->kind == EXPR_NAME && b->name.name && !b->parens) { /* M5: Enum.MEMBER */
        Symbol *v = s->scope ? scope_lookup_value(s->scope, b->name.name) : NULL;
        bool is_global = !s->scope && s->module_scope && scope_lookup_local(s->module_scope, b->name.name);
        if (!v && !value_func(s, b)) v = sema_lookup_type(s, b->name.name);
        if (v && v->kind == SYM_TYPE) return check_enum_member(s, e, v);
        if (!v && !is_global && !value_func(s, b)) {
            if (map_get(s->unknown_types, b->name.name)) {
                /* `Mood.A` after E0305 for `Mood`: the missing type is the
                 * one cause, already reported */
                b->type = s->t_poison;
                return s->t_poison;
            }
            undeclared_base = true; /* E0202 below, unless the name is a value after all */
        }
    }
    /* the base of an array's .len is not evaluated unless it calls or
     * allocates: in a const context its names may be variables (`g.len`
     * sizes an array) */
    s->const_place_ok = s->const_ctx;
    effects = s->effects_seen;
    if (undeclared_base) s->member_base = b;
    bt = sema_expr(s, b);
    s->member_base = NULL;
    s->const_place_ok = false;
    if (undeclared_base && type_is_poison(bt) && !b->sym) map_put(s->undeclared_bases, b->name.name, b);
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
    if (type_is_record(vt)) return check_field(s, e, bt, vt); /* M5 */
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
        else if (type_is_enum(bt)) {
            /* only an actual member of the enum makes a useful suggestion */
            const Type *et = type_unqual(bt);
            uint32_t k;
            bool member = false;
            for (k = 0; et->enm && k < et->enm->nmembers && !member; k++) member = et->enm->members[k].name == name;
            if (member)
                diag_help(E(s), dg, "enum members are named through the type: `%s.%s`", type_name(et), name);
            else
                diag_note(E(s), dg, span_none(), "an enum value has no members; `%s` has no member `%s` either",
                          type_name(et), name);
        } else
            diag_note(E(s), dg, span_none(), "only records (fields), arrays (`.len`), slices and `str` (`.len`, `.ptr`) "
                                             "have members, also through one pointer");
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
    diag_primary_label(E(s), dg, "this is a%s", sym->owner && sym->owner->kind == DECL_EXTERN_VAR ? "n extern variable (defined in C)"
                                                : sym->kind == SYM_GLOBAL ? " global variable"
                                                : sym->kind == SYM_PARAM  ? " parameter"
                                                                          : " variable");
    diag_note(E(s), dg, sym->decl_span, "`%s` declared here", sym->name);
    diag_help(E(s), dg, "constant expressions may use literals, `IT CAN'T BE BARGAINED WITH` constants, `@min` / `@max`, "
                        "casts and operators");
}

static const Type *check_call_expr(Sema *s, Expr *e);

const Type *sema_expr(Sema *s, Expr *e) {
    const Type *t = s->t_poison;
    bool place_ok = s->const_place_ok; /* M4: consumed here (one node deep) */
    bool va_rest_ok = s->va_rest_ok;   /* M6: likewise */
    s->const_place_ok = false;
    s->va_rest_ok = false;
    if (!e) return t;
    if (e->kind == EXPR_INTRINSIC && is_build_constant(e)) {
        /* M6 (S62): @os / @arch / @debug / @flag / @has_flag are the literals
         * they stand for */
        if (!comptime_rewrite_intrinsic(s->c, e, s->build)) return e->type = s->t_poison;
        if (e->kind == EXPR_STRING) { /* @os / @arch / a string -D value: a `str` (brief (l)) */
            e->type = s->t_ustr;
            materialize_ref(s, e, s->t_str);
            return e->type;
        }
    }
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
        Symbol *sym, *fn = value_func(s, e);
        if (fn) return function_value(s, e, fn); /* M5: also in const contexts (S54) */
        sym = sema_resolve_value(s, e, true);
        if (sym && sym->kind == SYM_CONST) {
            /* M3: every use of a constant is its value (S2', S17) */
            if (!type_is_poison(e->type) && sym->var && sym->var->init && sym->var->init->cv.known)
                e->cv = sym->var->init->cv;
            else e->type = s->t_poison;
        } else if (sym && s->const_ctx && !place_ok) {
            /* M6 (S59): an extern variable is never a constant; its address
             * is an address constant, like a global's (§4.3) */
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
        t = e->intrinsic.which == INTR_VA_REST ? check_va_rest(s, e, va_rest_ok) : check_intrinsic(s, e);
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
        if (e->brace.type) { /* M5: T{...} */
            t = check_typed_brace(s, e);
            break;
        }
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
    case EXPR_FORIN_ELEM: /* M7: created by sema already typed (never re-checked) */
        t = e->type ? e->type : s->t_poison;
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
        if (e->kind == EXPR_MEMBER && e->member.which == MEMBER_FIELD && !e->member.auto_deref && e->member.base) {
            e = e->member.base; /* M5: a field of a record object */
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
        if (e->kind == EXPR_MEMBER && (e->member.which == MEMBER_LEN || e->member.which == MEMBER_PTR)) {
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
            diag_help(E(s), dg, "convert the operand: `I'M A COP YOU IDIOT(%s, %s)`", tsp(s, T),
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
    if (val && val->kind == SYM_TYPE) {
        diag_note(E(s), dg, val->decl_span, "`%s` is a type, not a method", name);
    } else if (val) {
        diag_note(E(s), dg, val->decl_span, "`%s` is a variable; methods and variables live in separate namespaces",
                  name);
        if (!s->d.t1 && val->type && type_is_fn(type_unqual(val->type)))
            diag_help(E(s), dg, "to call the function value `%s`, write `DO IT NOW %s(...)`: the legacy form `DO IT NOW "
                                "%s a b` only calls methods",
                      name, name, name);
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
              tsp(s, rt), tsp(s, T));
}

bool sema_reject_const_target(Sema *s, const Expr *target, const Symbol *sym) {
    Diagnostic *dg;
    if (!sym || sym->kind != SYM_CONST) return false;
    dg = diag_report(E(s), DIAG_E0210, target->span, "cannot assign to `%s`: it is a constant (`IT CAN'T BE BARGAINED WITH`)",
                     sym->name);
    diag_primary_label(E(s), dg, "a constant never changes");
    diag_note(E(s), dg, sym->decl_span, "`%s` declared here", sym->name);
    diag_help(E(s), dg, "declare it with `HEY CHRISTMAS TREE` to make it a variable");
    return true;
}

/* What a call calls (M5: a method's FuncSig, or a fn type for an indirect
 * call). */
typedef struct CalleeInfo {
    const Type *const *params;
    uint32_t nparams;
    const char *name;        /* the method, or the callee's text */
    Span decl_span;          /* the method's name; none for a fn value */
    const FuncDecl *fdecl;   /* parameter notes; NULL for a fn value */
    const Type *fntype;      /* indirect: the fn type (E0207 note) */
    bool variadic;           /* M6: arguments beyond nparams go to `...` */
} CalleeInfo;

static void check_args(Sema *s, Expr *call, const CalleeInfo *cl);

/* M6 E0617: a value `...` cannot take. */
static void report_bad_vararg(Sema *s, const Expr *e, const Type *t) {
    Diagnostic *dg = diag_report(E(s), DIAG_E0617, e->span, "%s cannot be passed to `...`", tdesc(s, t));
    diag_primary_label(E(s), dg, "this is %s", tdesc(s, t));
    if (type_is_str(t)) {
        diag_note(E(s), dg, span_none(), "a `str` is a {ptr, len} pair and its bytes are not NUL-terminated");
        diag_help(E(s), dg, "pass its length and bytes: `printf(\"%%.*s\", I'M A COP YOU IDIOT(c_int, %s.len), %s.ptr)`",
                  sema_span_text(s, e->span), sema_span_text(s, e->span));
    } else if (type_is_slice(t)) {
        diag_help(E(s), dg, "pass a pointer to the elements (`%s.ptr`) and the length separately",
                  sema_span_text(s, e->span));
    } else if (type_is_array(t)) {
        /* an array has no `.ptr` (E0334): its first element's address */
        diag_help(E(s), dg, "pass a pointer to the first element (`&%s[0]`) and the length separately",
                  sema_span_text(s, e->span));
    } else if (type_is_record(t)) {
        diag_help(E(s), dg, "pass its address (`&%s`) or its fields one by one", sema_span_text(s, e->span));
    }
}

/* M6 (S57): one argument passed to `...`: synthesised without a target,
 * then given C's default argument promotion explicitly. */
static void vararg(Sema *s, Expr **pa) {
    Expr *e = *pa, *saved = s->brace_ok;
    const Type *t;
    s->brace_ok = e; /* a brace literal: E0617 below, not E0332 */
    t = sema_expr(s, e);
    s->brace_ok = saved;
    e = *pa;
    if (e->kind == EXPR_BRACE && !e->type) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0617, e->span, "a composite literal cannot be passed to `...`");
        diag_primary_label(E(s), dg, "it has no type here");
        diag_help(E(s), dg, "store it in a variable and pass the variable's address");
        e->type = s->t_poison;
        return;
    }
    if (!t || type_is_poison(t)) return;
    if (t->kind == TY_UNTYPED_INT) {
        Target tg;
        if (e->kind != EXPR_INT && e->kind != EXPR_BOOL) {
            /* a constant expression: its exact value picks c_int or c_long
             * (Go's rule: computed exactly, converted once), so
             * `3000000000 - 2999999999` passes c_int 1 and `1 << 40` c_long
             * 2^40; E0310 beyond c_long. Not constant (`1 << k`): the
             * leaves pick, below. A division by zero: the M2 path's E0316. */
            I128 v;
            Expr *at = e;
            PxResult r = pend_exact(s, e, &v, &at);
            if (r == PX_OVERFLOW) {
                report_exact_overflow(s, at);
                e->type = s->t_poison;
                return;
            }
            if (r == PX_OK) {
                (void)materialize_exact(s, e, i128_fits(v, s->t_cint) ? s->t_cint : s->t_clong);
                return;
            }
        }
        memset(&tg, 0, sizeof tg);
        tg.kind = TGT_ARG;
        tg.type = leaves_fit(s, e, s->t_cint) ? s->t_cint : s->t_clong; /* E0310 beyond c_long */
        tg.span = span_none();
        tg.fname = "`...`";
        sema_coerce(s, pa, &tg);
        return;
    }
    if (t->kind == TY_UNTYPED_BOOL) {
        materialize(s, e, s->t_bool);
        wrap_conv(s, pa, s->t_cint);
        return;
    }
    if (t->kind == TY_UNTYPED_FLOAT) {
        materialize(s, e, s->t_f64);
        return;
    }
    if (t->kind == TY_UNTYPED_STR) {
        materialize_ref(s, e, type_ptr(s->c, type_qualified(s->c, s->t_cchar, TQ_CONST)));
        return;
    }
    if (t->kind == TY_UNTYPED_ZERO) {
        materialize_ref(s, e, type_ptr(s->c, s->t_void));
        return;
    }
    if (type_is_c_va_list(t)) return; /* @va_rest() here: E0621 reported */
    {
        const Type *pr = NULL;
        if (sema_promotion_stable(s, t, &pr)) {
            if (type_is_enum(t)) wrap_conv(s, pa, t->elem); /* an enum promotes as its base (S57) */
            return;
        }
        if (pr) {
            wrap_conv(s, pa, pr);
            return;
        }
        report_bad_vararg(s, e, t);
        e->type = s->t_poison;
    }
}

/* M6: the argument of a c_va_list parameter: `@va_rest()` written directly
 * (S58), anything else E0621. */
static void va_list_arg(Sema *s, Expr **pa, const CalleeInfo *cl, size_t i) {
    Expr *e = *pa;
    if (e->kind == EXPR_INTRINSIC && e->intrinsic.which == INTR_VA_REST) {
        s->va_rest_ok = true;
        (void)sema_expr(s, e);
        s->va_rest_ok = false;
        return;
    }
    if (!type_is_poison(sema_expr(s, e))) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0621, e->span, "only `@va_rest()` can be passed as a `c_va_list`");
        diag_primary_label(E(s), dg, "parameter %u of `%s` is a `c_va_list`", (unsigned)i + 1, cl->name);
        if (cl->fdecl && i < vec_len(cl->fdecl->params))
            diag_note(E(s), dg, cl->fdecl->params[i].name.span, "the parameter is declared here");
        diag_help(E(s), dg, "inside a variadic function write `@va_rest()` to forward the rest of its arguments");
        e->type = s->t_poison;
    }
}

/* Arguments of a call to `fn` (NULL: unresolved, already reported): each is
 * converted to its parameter's type (S13; E0318, E0310 for an untyped
 * constant); then the arity (E0207, legacy wording, every form). */
static void check_call_args(Sema *s, Expr *call, Symbol *fn) {
    CalleeInfo cl;
    if (!fn || !fn->sig) {
        check_args(s, call, NULL);
        return;
    }
    memset(&cl, 0, sizeof cl);
    cl.params = fn->sig->params;
    cl.nparams = fn->sig->nparams;
    cl.name = fn->name;
    cl.decl_span = fn->decl_span;
    cl.fdecl = &fn->owner->func;
    cl.variadic = fn->sig->variadic;
    check_args(s, call, &cl);
}

static void check_args(Sema *s, Expr *call, const CalleeInfo *cl) {
    size_t i, nargs = vec_len(call->call.args);
    bool saved_paren = s->paren_arg, saved_atoms = s->legacy_atoms;
    s->paren_arg = call->call.form == CALL_PAREN;
    s->legacy_atoms = call->call.form == CALL_LEGACY;
    call->call.variadic = cl && cl->variadic; /* M6 (S57) */
    call->call.nfixed = cl ? cl->nparams : 0;
    for (i = 0; i < nargs; i++) {
        Expr **pa = &call->call.args[i];
        if (!*pa) continue;
        if (cl && i < cl->nparams && type_is_c_va_list(type_unqual(cl->params[i]))) {
            va_list_arg(s, pa, cl, i); /* M6: only `@va_rest()` */
            continue;
        }
        if (cl && i >= cl->nparams && cl->variadic) {
            vararg(s, pa); /* M6: default argument promotions */
            sema_fold(s, *pa);
            continue;
        }
        if (cl && i < cl->nparams) {
            Target t;
            memset(&t, 0, sizeof t);
            t.kind = TGT_ARG;
            t.type = type_unqual(cl->params[i]); /* M4: a `const T` parameter takes a T */
            t.span = span_none();
            t.fname = cl->name;
            t.param = cl->fdecl && i < vec_len(cl->fdecl->params) ? &cl->fdecl->params[i] : NULL;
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
    if (cl && (cl->variadic ? nargs < cl->nparams : nargs != cl->nparams)) {
        unsigned want = (unsigned)cl->nparams;
        Diagnostic *dg = diag_report(E(s), DIAG_E0207, call->span,
                                     "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: %s (EXPECTED: %s%u, GOT: %u)",
                                     cl->name, cl->variadic ? "AT LEAST " : "", want, (unsigned)nargs);
        if (nargs > 0 && !span_is_none(call->call.args_span)) {
            diag_label(E(s), dg, call->call.args_span, "%u argument%s given", (unsigned)nargs, nargs == 1 ? "" : "s");
        }
        if (cl->fntype)
            diag_note(E(s), dg, span_none(), "`%s` is a `%s`, which takes %u parameter%s", cl->name,
                      type_name(cl->fntype), want, want == 1 ? "" : "s");
        else
            diag_note(E(s), dg, cl->decl_span, "`%s` takes %u parameter%s", cl->name, want, want == 1 ? "" : "s");
    }
}

/* M5: the callee of a CALL_PAREN call (S48). A name with no value in scope
 * is a method (direct: returns its SYM_FUNC, as M3); a value of a fn type,
 * or any other expression of a fn type, is called indirectly (*ft = the fn
 * type, call.indirect); a value of another type is E0208 (a name) / E0326.
 * NULL and *ft == NULL after an error (reported). */
static Symbol *paren_callee(Sema *s, Expr *call, const Type **ft) {
    Expr *callee = call->call.callee;
    const Type *t;
    Diagnostic *dg;
    *ft = NULL;
    if (!callee) return NULL;
    if (callee->kind == EXPR_NAME && callee->qualifier.name) { /* M6: `q.f(...)` (pass 1q) */
        Symbol *fn = callee->sym;
        if (!fn) return NULL;
        if (fn->kind == SYM_FUNC) {
            fn->used = true;
            return fn;
        }
        if (fn->kind == SYM_TYPE) {
            dg = diag_report(E(s), DIAG_E0219, callee->span, "`%s` is a type, not a method", sema_span_text(s, callee->span));
            diag_primary_label(E(s), dg, "a type cannot be called");
            diag_note(E(s), dg, fn->decl_span, "`%s` is declared here", fn->name);
            diag_help(E(s), dg, "convert with `I'M A COP YOU IDIOT(%s, e)`", sema_span_text(s, callee->span));
            return NULL;
        }
        /* a global of fn type, called indirectly */
    }
    if (callee->kind == EXPR_NAME && callee->name.name && !callee->qualifier.name) {
        Symbol *val = s->scope ? scope_lookup_value(s->scope, callee->name.name) : NULL;
        if (!val) return resolve_callee(s, call); /* the function namespace (E0206) */
        if (val->kind == SYM_TYPE) {
            const Decl *d = sema_type_decl(s, val);
            dg = diag_report(E(s), DIAG_E0219, callee->span, "`%s` is a type, not a method", val->name);
            diag_primary_label(E(s), dg, "a type cannot be called");
            diag_note(E(s), dg, val->decl_span, "`%s` is declared here", val->name);
            if (d && d->kind == DECL_RECORD)
                diag_help(E(s), dg, "build a value with a composite literal: `%s{...}`", val->name);
            else
                diag_help(E(s), dg, "convert with `I'M A COP YOU IDIOT(%s, e)`", val->name);
            return NULL;
        }
        t = sema_expr(s, callee);
        if (type_is_poison(t)) return NULL;
        if (type_is_fn(t)) {
            *ft = t;
            return NULL;
        }
        /* M3 wording: a variable is not a method */
        dg = diag_report(E(s), DIAG_E0208, callee->span, "`%s` is a variable, not a method", callee->name.name);
        diag_note(E(s), dg, val->decl_span, "`%s` declared here", callee->name.name);
        if (sema_lookup_func(s, callee->name.name)) {
            diag_help(E(s), dg,
                      "in `DO IT NOW %s(...)` the variable hides the method; rename the variable, or use the "
                      "legacy `DO IT NOW %s a b` form, which looks up methods first",
                      callee->name.name, callee->name.name);
        } else {
            diag_help(E(s), dg, "only methods (`LISTEN TO ME VERY CAREFULLY %s`) and function values (`fn(...) R`) can "
                                "be called",
                      callee->name.name);
        }
        return NULL;
    }
    t = sema_expr(s, callee);
    if (type_is_poison(t)) return NULL;
    if (type_is_fn(t)) {
        *ft = t;
        return NULL;
    }
    dg = diag_report(E(s), DIAG_E0326, callee->span, "`%s` is not callable: it is %s", sema_span_text(s, callee->span),
                     tdesc(s, t));
    diag_primary_label(E(s), dg, "this is %s", tdesc(s, t));
    diag_help(E(s), dg, "only methods and values of a function type `fn(...) R` can be called");
    return NULL;
}

/* M5: the arguments of an indirect call through a value of fn type F. */
static void check_indirect_args(Sema *s, Expr *call, const Type *F) {
    CalleeInfo cl;
    memset(&cl, 0, sizeof cl);
    cl.params = F->params;
    cl.nparams = F->nparams;
    cl.name = sema_span_text(s, call->call.callee->span);
    cl.decl_span = span_none();
    cl.fntype = F;
    cl.variadic = F->variadic;
    call->call.indirect = true;
    check_args(s, call, &cl);
}

/* M3: f(a, b) inside an expression: a value of the callee's return type. */
static const Type *check_call_expr(Sema *s, Expr *e) {
    Symbol *fn;
    Diagnostic *dg;
    if (s->const_ctx) {
        dg = diag_report(E(s), sema_nonconst_code(s), e->span, "a function call is not a compile-time constant");
        diag_primary_label(E(s), dg, "calls run at run time");
        diag_help(E(s), dg, "constant expressions may use literals, `IT CAN'T BE BARGAINED WITH` constants, `@min` / `@max`, "
                            "casts and operators");
        return s->t_poison;
    }
    s->effects_seen++;
    {
        const Type *ft = NULL;
        fn = paren_callee(s, e, &ft);
        if (ft) { /* M5: an indirect call (S48) */
            check_indirect_args(s, e, ft);
            if (type_is_void(ft->elem)) {
                dg = diag_report(E(s), DIAG_E0308, e->span, "`%s` returns no value, but its call is used as one",
                                 sema_span_text(s, e->call.callee->span));
                diag_primary_label(E(s), dg, "this call gives nothing");
                diag_note(E(s), dg, span_none(), "it is a `%s`", type_name(ft));
                diag_help(E(s), dg, "call it as a statement: `DO IT NOW %s(...)`",
                          sema_span_text(s, e->call.callee->span));
                return s->t_poison;
            }
            return ft->elem;
        }
    }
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
        const Type *ft = NULL;
        if (call->call.form == CALL_LEGACY && call->call.resplit) resplit_fixit(s, call);
        fn = call->call.form == CALL_PAREN ? paren_callee(s, call, &ft) : resolve_callee(s, call);
        if (ft) { /* M5: an indirect call statement (S48) */
            check_indirect_args(s, call, ft);
            call->type = ft->elem;
            if (target && type_is_void(ft->elem)) {
                const char *tn = sema_span_text(s, target->span);
                Diagnostic *dg = diag_report(E(s), DIAG_E0301, target->span,
                                             "CANNOT ASSIGN VALUE TO VARIABLE %s, METHOD %s IS A TYPE OF VOID", tn,
                                             sema_span_text(s, call->call.callee->span));
                diag_note(E(s), dg, span_none(), "it is a `%s`, which returns nothing", type_name(ft));
                diag_help(E(s), dg, "drop the `GET YOUR ASS TO MARS %s` line", tn);
                return;
            }
            if (!target) return;
            if (target->kind != EXPR_NAME) {
                sema_expr(s, target);
                sema_fold(s, target);
                tsym = NULL;
            } else {
                tsym = sema_resolve_value(s, target, false);
                if (sema_reject_const_target(s, target, tsym)) return;
            }
            if (!sema_check_writable(s, target, "assign the result to")) return;
            check_result_target(s, target, tsym, arena_printf(&s->c->arena, "`%s`",
                                                              sema_span_text(s, call->call.callee->span)),
                                ft->elem);
            return;
        }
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
    if (!target || !sema_scalar_t(target)) {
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
            if (sema_scalar_t(e->type)) { /* M5: enums too */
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
