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
 * Legacy methods take and return `int`, so arguments, returned values and
 * MARS targets are checked against i32.
 */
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

/* "`i32`", "a string literal", ... for messages. */
static const char *tdesc(Sema *s, const Type *t) {
    if (!t) return "nothing";
    if (t->kind == TY_UNTYPED_STR) return "a string literal";
    if (t->kind == TY_UNTYPED_INT) return "an untyped integer constant";
    if (t->kind == TY_UNTYPED_BOOL) return "an untyped boolean constant";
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

/* Give the pending tree `e` the concrete type T (see the file comment). The
 * caller has checked conv_implicit(e->type, T) (or chosen T as a default). */
static void materialize(Sema *s, Expr *e, const Type *T) {
    if (!e || !untyped_num(e->type) || !concrete(T)) return;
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
    return pick_default2(s, e, NULL, wide);
}

void sema_default(Sema *s, Expr **pe, bool wide) {
    Expr *e = *pe;
    if (!e || !untyped_num(e->type)) return;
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
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: cannot pass %s as an `%s` argument of `%s`", ft,
                         type_name(to), t->fname ? t->fname : "?");
        break;
    case TGT_RETURN:
        dg = diag_report(E(s), DIAG_E0302, e->span, "mismatched types: cannot return %s from `%s`, which returns `%s`",
                         ft, t->fname ? t->fname : "?", type_name(to));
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
    if (untyped_num(from)) {
        if (conv_implicit(from, to)) materialize(s, e, to);
        else report_e0302(s, e, t);
        return;
    }
    if (concrete(from) && conv_implicit(from, to)) {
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
    if (untyped_num(to)) return; /* still pending */
    if (untyped_num(e->type)) {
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
        static const char *const names[] = {"i8", "i16", "i32", "i64", "isize", "u8", "u16", "u32", "u64", "usize",
                                            "int", "bool"};
        StrId cands[sizeof names / sizeof names[0]];
        size_t i;
        StrId sug;
        Diagnostic *dg = diag_report(E(s), DIAG_E0305, te->span, "unknown type `%s`", te->name.name);
        for (i = 0; i < sizeof names / sizeof names[0]; i++) cands[i] = intern_cstr(&s->c->strs, names[i]);
        sug = suggest_name(te->name.name, cands, sizeof names / sizeof names[0]);
        diag_primary_label(E(s), dg, "not a type");
        if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
        else diag_help(E(s), dg, "the types are i8 i16 i32 i64 isize u8 u16 u32 u64 usize, int (= i32) and bool");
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
    if (!s->fn) return NULL;
    f = &s->fn->func;
    for (i = 0; i < vec_len(f->locals); i++) {
        Symbol *l = f->locals[i];
        if (scope_lookup_value(s->scope, l->name) == l) vec_push(&s->c->arena, cands, l->name);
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
    if (untyped_num(ty.result)) {
        /* every operand is untyped: the tree stays pending; a shift count
         * takes its own type (an untyped count: int) now */
        if (k == OPC_SHIFT) to_operand(s, &e->binary.rhs, ty.rhs);
        return ty.result;
    }
    if (k == OPC_SHIFT) {
        settle_operand(s, &e->binary.lhs, ty.lhs, NULL);
        to_operand(s, &e->binary.rhs, ty.rhs);
    } else {
        /* both pending (a comparison of constants): one type for both */
        const Type *both = untyped_num(ty.lhs) && untyped_num(ty.rhs) &&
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
    if (untyped_num(ty.result)) return ty.result; /* pending (an untyped bool operand counts as 1 / 0) */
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
    if (untyped_num(common)) return common; /* pending */
    to_operand(s, &e->ternary.then_, common);
    to_operand(s, &e->ternary.else_, common);
    return common;
}

static const Type *check_cast(Sema *s, Expr *e) {
    const Type *to = sema_type_expr(s, e->cast.to), *from;
    if (!e->cast.operand) return s->t_poison;
    from = sema_expr(s, e->cast.operand);
    if (!to) return s->t_poison;
    if (type_is_poison(from)) return to;
    if (!concrete(to) || !conv_cast_ok(from, to)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0304, e->span, "invalid cast from %s to `%s`", tdesc(s, from),
                                     type_name(to));
        diag_label(E(s), dg, e->cast.operand->span, "this is %s", tdesc(s, from));
        if (from->kind == TY_UNTYPED_STR)
            diag_help(E(s), dg, "string literals can only be printed until `str` arrives (M4)");
        return to;
    }
    if (from->kind == TY_UNTYPED_BOOL) {
        materialize(s, e->cast.operand, type_is_bool(to) ? to : s->t_bool);
    } else if (from->kind == TY_UNTYPED_INT) {
        /* the constant is taken as i64 (u64 if it needs it), then converted
         * like any value: I'M A COP YOU IDIOT(u8, 300) is 44 */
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
    if (!type_is_integer(t)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0303, e->intrinsic.type_arg->span, "`@%s` needs an integer type, not `%s`",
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
    case EXPR_NAME:
        sema_resolve_value(s, e, true);
        return e->type;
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
    case EXPR_CALL:
    case EXPR_CHAIN:
    case EXPR_READ_INT: {
        /* only statements hold these (STMT_CALL, ASSIGN_CHAIN); calls in
         * expressions arrive with typed functions in M3 (the parser reports
         * them), so this is defensive */
        Diagnostic *dg = diag_report(E(s), DIAG_E0199, e->span, "calls inside expressions are not supported yet (M3)");
        diag_help(E(s), dg, "call it on its own line: `GET YOUR ASS TO MARS r` / `DO IT NOW f a b`");
        t = s->t_poison;
        break;
    }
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

/* The MARS target receives the call's `int` result. */
static void check_result_target(Sema *s, Expr *target, Symbol *tsym, const char *fname) {
    const Type *T;
    Diagnostic *dg;
    if (!tsym) return;
    T = tsym->type;
    if (!T || type_is_poison(T) || conv_implicit(s->t_int, T)) return;
    dg = diag_report(E(s), DIAG_E0302, target->span, "mismatched types: cannot assign `i32` (the result of %s) to `%s`",
                     fname, type_name(T));
    diag_primary_label(E(s), dg, "this is `%s`", type_name(T));
    diag_note(E(s), dg, tsym->decl_span, "`%s` declared here", tsym->name);
    diag_help(E(s), dg, "receive it in an `int` variable, then convert with `I'M A COP YOU IDIOT(%s, ...)`",
              type_name(T));
}

void sema_check_call_stmt(Sema *s, Stmt *st) {
    Expr *call = st->call.call;
    Expr *target = st->call.target;
    Symbol *fn = NULL, *tsym;
    size_t i, nargs;
    const char *fname = "the read";

    if (call && call->kind == EXPR_CALL) {
        bool saved_paren = s->paren_arg, saved_atoms = s->legacy_atoms;
        Target t;
        if (call->call.form == CALL_LEGACY && call->call.resplit) resplit_fixit(s, call);
        fn = resolve_callee(s, call);
        nargs = vec_len(call->call.args);
        memset(&t, 0, sizeof t);
        t.kind = TGT_ARG;
        t.type = s->t_int; /* legacy parameters are `int` */
        t.span = span_none();
        t.fname = fn ? fn->name : (call->call.callee ? call->call.callee->name.name : NULL);
        s->paren_arg = call->call.form == CALL_PAREN;
        s->legacy_atoms = call->call.form == CALL_LEGACY;
        for (i = 0; i < nargs; i++) {
            sema_expr(s, call->call.args[i]);
            sema_coerce(s, &call->call.args[i], &t);
            sema_fold(s, call->call.args[i]);
        }
        s->paren_arg = saved_paren;
        s->legacy_atoms = saved_atoms;
        call->type = fn && symbol_returns_value(fn) ? s->t_int : NULL;
        if (fn && nargs != symbol_arity(fn)) {
            unsigned want = (unsigned)symbol_arity(fn);
            Diagnostic *dg = diag_report(E(s), DIAG_E0207, call->span,
                                         "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: %s (EXPECTED: %u, GOT: %u)",
                                         fn->name, want, (unsigned)nargs);
            if (nargs > 0 && !span_is_none(call->call.args_span)) {
                diag_label(E(s), dg, call->call.args_span, "%u argument%s given", (unsigned)nargs,
                           nargs == 1 ? "" : "s");
            }
            diag_note(E(s), dg, fn->decl_span, "`%s` takes %u parameter%s", fn->name, want, want == 1 ? "" : "s");
        }
        if (fn) fname = arena_printf(&s->c->arena, "`%s`", fn->name);
    } else if (call) {
        if (call->kind == EXPR_READ_INT) call->type = s->t_int;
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
    if (fn && !symbol_returns_value(fn)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0301, target->span,
                                     "CANNOT ASSIGN VALUE TO VARIABLE %s, METHOD %s IS A TYPE OF VOID",
                                     target->name.name ? target->name.name : "?", fn->name);
        diag_note(E(s), dg, fn->decl_span, "`%s` has no `GIVE THESE PEOPLE AIR`, so it returns nothing", fn->name);
        diag_help(E(s), dg, "drop the `GET YOUR ASS TO MARS %s` line, or make `%s` return a value",
                  target->name.name ? target->name.name : "?", fn->name);
        return;
    }
    if (call && (call->kind == EXPR_READ_INT || fn)) check_result_target(s, target, tsym, fname);
}
