/* comptime.c - compile-time top-level `if` (comptime.h; §4.5, decision
 * (l)). Owner: sema (P2).
 *
 * comptime_apply runs once per module, as the loader loads it (before its
 * imports are followed and before resolve.c collects anything): each
 * top-level DECL_COMPTIME_IF is evaluated against the BuildConfig and the
 * items of its taken arm are merged into the module's vecs (kept in source
 * order); nested compile-time ifs of a taken arm are evaluated the same way,
 * depth first in source order (an explicit stack: no recursion over the
 * nesting). Conditions are evaluated by a small exact evaluator (I128,
 * consteval.c) over a restricted grammar (comptime.h): the first error of a
 * condition (E0412 for anything that is not a literal, an operator or a
 * build constant; E0625; type errors) is its only one, and the if then
 * takes no arm. Condition expressions nest at most MAX_EXPR_DEPTH (parser),
 * so the evaluator may recurse.
 */
#include "sema/comptime.h"

#include <stdlib.h>
#include <string.h>

#include "sema/sema_internal.h"
#include "util/vec.h"

static DiagEngine *E(Compiler *c) { return &c->diag; }

/* The evaluator's own value: integers exact in 128 bits. */
typedef struct CtVal {
    ComptimeKind kind;
    bool b;
    I128 i;
    StrId str;
    size_t len;
    bool unknown; /* in an operand that is not evaluated (quiet): a value
                     error (E0625, a zero divisor, 128-bit overflow) made it
                     unknown; operators on it give unknown, silently */
} CtVal;

typedef struct CtEval {
    Compiler *c;
    const BuildConfig *cfg;
    unsigned quiet; /* > 0 inside an operand that short-circuiting skips
                       (`false && x`, `true || x`, the arm IF IT BLEEDS does
                       not take): it is still checked (E0412, kinds), but
                       its value errors are not reported */
} CtEval;

/* A value error in a skipped operand: the result is unknown, not an error. */
static bool quiet_unknown(CtEval *ev, CtVal *out) {
    if (!ev->quiet) return false;
    memset(out, 0, sizeof *out);
    out->unknown = true;
    return true;
}

static const char *kind_name(ComptimeKind k) {
    return k == CT_BOOL ? "a bool" : k == CT_STR ? "a string" : "an integer";
}

static bool i128_is_zero(I128 v) { return v.hi == 0 && v.lo == 0; }
static bool i128_is_neg(I128 v) { return (v.hi >> 63) != 0; }
static int i128_cmp_s(I128 a, I128 b) {
    bool an = i128_is_neg(a), bn = i128_is_neg(b);
    if (an != bn) return an ? -1 : 1;
    if (a.hi != b.hi) return a.hi < b.hi ? -1 : 1;
    if (a.lo != b.lo) return a.lo < b.lo ? -1 : 1;
    return 0;
}
static I128 i128_from(uint64_t mag, bool neg) { return i128_of_const(intconst_make(mag, neg && mag != 0)); }

static bool fail_e0412(CtEval *ev, const Expr *e, const char *what, const char *note) {
    Diagnostic *dg = diag_report(E(ev->c), DIAG_E0412, e->span,
                                 "a compile-time `if` condition cannot use %s", what);
    diag_primary_label(E(ev->c), dg, "not allowed in a compile-time condition");
    if (note) diag_note(E(ev->c), dg, span_none(), "%s", note);
    diag_help(E(ev->c), dg, "compile-time conditions may use literals, operators, @os, @arch, @debug, @flag(\"NAME\") "
                            "and @has_flag(\"NAME\") (-D NAME=VALUE on the command line)");
    return false;
}

static const char *name_note(CtEval *ev, const Expr *e) {
    return arena_printf(&ev->c->arena,
                        "`%s` names a declaration: compile-time ifs are evaluated as the module is loaded, before "
                        "any declaration (constants included) is resolved",
                        e->name.name ? e->name.name : "?");
}

static bool type_error(CtEval *ev, Span at, const char *op, const CtVal *v) {
    Diagnostic *dg = diag_report(E(ev->c), DIAG_E0303, at, "`%s` is not defined for %s in a compile-time condition",
                                 op, kind_name(v->kind));
    diag_primary_label(E(ev->c), dg, "this is %s", kind_name(v->kind));
    return false;
}

static bool mismatch(CtEval *ev, Span at, const char *op, const CtVal *a, const CtVal *b) {
    Diagnostic *dg = diag_report(E(ev->c), DIAG_E0313, at, "mismatched operand types in `%s`: %s and %s", op,
                                 kind_name(a->kind), kind_name(b->kind));
    diag_primary_label(E(ev->c), dg, "compile-time operands must have the same kind");
    diag_help(E(ev->c), dg, "@os and @arch are strings (`@os == \"macos\"`), @debug and @has_flag are bools");
    return false;
}

static bool truthy(CtEval *ev, const Expr *e, const CtVal *v, const char *op, bool *out) {
    if (v->unknown) {
        *out = false;
        return true;
    }
    if (v->kind == CT_BOOL) {
        *out = v->b;
        return true;
    }
    if (v->kind == CT_INT) {
        *out = !i128_is_zero(v->i);
        return true;
    }
    return type_error(ev, e->span, op, v);
}

static bool ct_eval(CtEval *ev, const Expr *e, CtVal *out);

static const char *op_name(BinOp op) {
    const char *s = binop_c_symbol(op);
    return s ? s : "?";
}

static bool ct_binary(CtEval *ev, const Expr *e, CtVal *out) {
    BinOp op = e->binary.op;
    CtVal a, b;
    const char *on = op_name(op);
    Span at = span_is_none(e->binary.op_span) ? e->span : e->binary.op_span;
    if (!e->binary.lhs || !e->binary.rhs) return false;
    if (op == BIN_LAND || op == BIN_LOR) {
        /* short-circuit: `@has_flag("X") && @flag("X") > 1` never reads an
         * undefined flag; the skipped operand is still checked */
        bool x, y, skip, ok;
        if (!ct_eval(ev, e->binary.lhs, &a) || !truthy(ev, e->binary.lhs, &a, on, &x)) return false;
        skip = !a.unknown && (op == BIN_LAND ? !x : x);
        if (skip) ev->quiet++;
        ok = ct_eval(ev, e->binary.rhs, &b) && truthy(ev, e->binary.rhs, &b, on, &y);
        if (skip) ev->quiet--;
        if (!ok) return false;
        memset(out, 0, sizeof *out);
        out->kind = CT_BOOL;
        out->unknown = a.unknown || (!skip && b.unknown);
        out->b = skip ? x : y;
        return true;
    }
    if (!ct_eval(ev, e->binary.lhs, &a) || !ct_eval(ev, e->binary.rhs, &b)) return false;
    memset(out, 0, sizeof *out);
    if (a.unknown || b.unknown) {
        out->unknown = true; /* only in a skipped operand */
        return true;
    }
    switch (op) {
    case BIN_EQ:
    case BIN_NE: {
        bool eq;
        if (a.kind != b.kind) return mismatch(ev, at, on, &a, &b);
        if (a.kind == CT_BOOL) eq = a.b == b.b;
        else if (a.kind == CT_INT) eq = i128_cmp_s(a.i, b.i) == 0;
        else eq = a.len == b.len && (a.len == 0 || memcmp(a.str, b.str, a.len) == 0);
        out->kind = CT_BOOL;
        out->b = op == BIN_EQ ? eq : !eq;
        return true;
    }
    case BIN_LT:
    case BIN_LE:
    case BIN_GT:
    case BIN_GE: {
        int c;
        if (a.kind != CT_INT) return type_error(ev, e->binary.lhs->span, on, &a);
        if (b.kind != CT_INT) return type_error(ev, e->binary.rhs->span, on, &b);
        c = i128_cmp_s(a.i, b.i);
        out->kind = CT_BOOL;
        out->b = op == BIN_LT ? c < 0 : op == BIN_LE ? c <= 0 : op == BIN_GT ? c > 0 : c >= 0;
        return true;
    }
    default:
        break;
    }
    /* integer operators */
    if (a.kind != CT_INT) return type_error(ev, e->binary.lhs->span, on, &a);
    if (b.kind != CT_INT) return type_error(ev, e->binary.rhs->span, on, &b);
    out->kind = CT_INT;
    if (op == BIN_SHL || op == BIN_SHR) {
        bool cneg = i128_is_neg(b.i);
        uint64_t cnt = cneg ? 0 : (b.i.hi ? UINT64_MAX : b.i.lo);
        if (cneg) {
            I128 m;
            (void)i128_neg(b.i, &m);
            cnt = m.hi ? UINT64_MAX : m.lo;
        }
        if (!i128_shift(op, a.i, cnt, cneg, &out->i)) {
            Diagnostic *dg;
            if (quiet_unknown(ev, out)) return true;
            dg = diag_report(E(ev->c), DIAG_E0310, e->span,
                                         "compile-time value out of range: `%s` does not fit in 128 bits", on);
            diag_primary_label(E(ev->c), dg, "beyond 128 bits");
            return false;
        }
        return true;
    }
    if ((op == BIN_DIV || op == BIN_MOD) && i128_is_zero(b.i)) {
        Diagnostic *dg;
        if (quiet_unknown(ev, out)) return true;
        dg = diag_report(E(ev->c), DIAG_E0316, at, "`%s` divides by zero in a compile-time condition", on);
        diag_primary_label(E(ev->c), dg, "the divisor is 0");
        return false;
    }
    if (!i128_binary(op, a.i, b.i, &out->i)) {
        Diagnostic *dg;
        if (quiet_unknown(ev, out)) return true;
        dg = diag_report(E(ev->c), DIAG_E0310, at,
                                     "compile-time value out of range: `%s` does not fit in 128 bits", on);
        diag_primary_label(E(ev->c), dg, "beyond 128 bits");
        return false;
    }
    return true;
}

static bool ct_flag(CtEval *ev, const Expr *e, StrId *name) {
    const Expr *a = vec_len(e->intrinsic.args) ? e->intrinsic.args[0] : NULL;
    if (!a || a->kind != EXPR_STRING) return false; /* the parser reported it */
    *name = intern(&ev->c->strs, a->str_lit.bytes, a->str_lit.len);
    return true;
}

static void report_e0625(Compiler *c, const Expr *e, StrId name) {
    Diagnostic *dg = diag_report(&c->diag, DIAG_E0625, e->span, "`@flag(\"%s\")`: no `-D %s` was given", name, name);
    diag_primary_label(&c->diag, dg, "undefined flag");
    diag_help(&c->diag, dg, "pass `-D %s=VALUE` on the command line, or test it first with `@has_flag(\"%s\")`", name,
              name);
}

static bool ct_eval(CtEval *ev, const Expr *e, CtVal *out) {
    memset(out, 0, sizeof *out);
    if (!e) return false;
    switch (e->kind) {
    case EXPR_ERROR:
        return false; /* reported by the parser */
    case EXPR_INT:
        out->kind = CT_INT;
        out->i = i128_from(e->int_lit.magnitude, e->int_lit.negative);
        return true;
    case EXPR_BOOL:
        out->kind = CT_BOOL;
        out->b = e->bool_lit.value;
        return true;
    case EXPR_STRING:
        out->kind = CT_STR;
        out->str = e->str_lit.bytes;
        out->len = e->str_lit.len;
        return true;
    case EXPR_FLOAT:
        return fail_e0412(ev, e, "a floating-point literal", "compile-time conditions compute with integers only");
    case EXPR_NAME:
        return fail_e0412(ev, e, arena_printf(&ev->c->arena, "the name `%s`", e->name.name ? e->name.name : "?"),
                          name_note(ev, e));
    case EXPR_INTRINSIC:
        switch (e->intrinsic.which) {
        case INTR_OS:
        case INTR_ARCH: {
            const char *v = e->intrinsic.which == INTR_OS ? ev->cfg->os : ev->cfg->arch;
            out->kind = CT_STR;
            out->len = strlen(v);
            out->str = intern(&ev->c->strs, v, out->len);
            return true;
        }
        case INTR_DEBUG:
            out->kind = CT_BOOL;
            out->b = ev->cfg->debug;
            return true;
        case INTR_HAS_FLAG:
        case INTR_FLAG: {
            StrId name;
            const DefineFlag *f;
            if (!ct_flag(ev, e, &name)) return false;
            f = build_config_flag(ev->cfg, name);
            if (e->intrinsic.which == INTR_HAS_FLAG) {
                out->kind = CT_BOOL;
                out->b = f != NULL;
                return true;
            }
            if (!f) {
                if (quiet_unknown(ev, out)) return true;
                report_e0625(ev->c, e, name);
                return false;
            }
            if (f->kind == FLAG_BOOL) {
                out->kind = CT_BOOL;
                out->b = f->b;
            } else if (f->kind == FLAG_INT) {
                out->kind = CT_INT;
                out->i = i128_from(f->mag, f->neg);
            } else {
                out->kind = CT_STR;
                out->str = f->str;
                out->len = f->len;
            }
            return true;
        }
        default:
            return fail_e0412(ev, e,
                              arena_printf(&ev->c->arena, "`@%s`", e->intrinsic.name ? e->intrinsic.name : "?"),
                              NULL);
        }
    case EXPR_UNARY: {
        CtVal v;
        if (!ct_eval(ev, e->unary.operand, &v)) return false;
        if (v.unknown && (e->unary.op == UN_NOT || e->unary.op == UN_NEG || e->unary.op == UN_BITNOT)) {
            *out = v;
            return true;
        }
        if (e->unary.op == UN_NOT) {
            bool t;
            if (!truthy(ev, e->unary.operand, &v, "!", &t)) return false;
            out->kind = CT_BOOL;
            out->b = !t;
            return true;
        }
        if (e->unary.op == UN_NEG || e->unary.op == UN_BITNOT) {
            if (v.kind != CT_INT) return type_error(ev, e->unary.operand->span, e->unary.op == UN_NEG ? "-" : "~", &v);
            out->kind = CT_INT;
            if (e->unary.op == UN_BITNOT) {
                out->i = i128_not(v.i);
                return true;
            }
            if (!i128_neg(v.i, &out->i)) {
                Diagnostic *dg;
                if (quiet_unknown(ev, out)) return true;
                dg = diag_report(E(ev->c), DIAG_E0310, e->span,
                                             "compile-time value out of range: `-` does not fit in 128 bits");
                diag_primary_label(E(ev->c), dg, "beyond 128 bits");
                return false;
            }
            return true;
        }
        return fail_e0412(ev, e, e->unary.op == UN_ADDR ? "an address (`&`)" : "a dereference (`*`)", NULL);
    }
    case EXPR_BINARY:
        return ct_binary(ev, e, out);
    case EXPR_TERNARY: {
        CtVal c, a, b;
        bool t, ok;
        if (!ct_eval(ev, e->ternary.cond, &c) || !truthy(ev, e->ternary.cond, &c, "IF IT BLEEDS", &t)) return false;
        /* only the chosen arm is evaluated; the other is checked quietly */
        if (!c.unknown && !t) ev->quiet++;
        ok = ct_eval(ev, e->ternary.then_, &a);
        if (!c.unknown && !t) ev->quiet--;
        if (!ok) return false;
        if (!c.unknown && t) ev->quiet++;
        ok = ct_eval(ev, e->ternary.else_, &b);
        if (!c.unknown && t) ev->quiet--;
        if (!ok) return false;
        if (!a.unknown && !b.unknown && a.kind != b.kind) return mismatch(ev, e->ternary.else_span, "IF IT BLEEDS", &a, &b);
        *out = c.unknown ? a : t ? a : b;
        if (c.unknown) out->unknown = true;
        return true;
    }
    case EXPR_CALL:
        return fail_e0412(ev, e, "a call", "functions run at run time");
    case EXPR_CAST:
        return fail_e0412(ev, e, "a cast", NULL);
    case EXPR_MEMBER:
        return fail_e0412(ev, e, "a member access",
                          "compile-time ifs are evaluated before any declaration (constants, enums, imported "
                          "modules) is resolved");
    case EXPR_SIZEOF:
        return fail_e0412(ev, e, "`PUMPING IRON`", "sizes are known only after the declarations are resolved");
    case EXPR_ZERO:
        return fail_e0412(ev, e, "`@PLAIN ZERO`", NULL);
    default:
        return fail_e0412(ev, e, "this expression", NULL);
    }
}

bool comptime_eval(Compiler *c, const Expr *e, const BuildConfig *cfg, ComptimeValue *out) {
    CtEval ev;
    CtVal v;
    memset(&ev, 0, sizeof ev);
    ev.c = c;
    ev.cfg = cfg ? cfg : compiler_build_config(c);
    if (out) memset(out, 0, sizeof *out);
    if (!ct_eval(&ev, e, &v)) return false;
    if (out) {
        out->kind = v.kind;
        out->b = v.b;
        out->str = v.str;
        out->len = v.len;
        if (v.kind == CT_INT) {
            I128 m = v.i;
            out->neg = i128_is_neg(v.i);
            if (out->neg) (void)i128_neg(v.i, &m);
            if (m.hi != 0) {
                Diagnostic *dg = diag_report(&c->diag, DIAG_E0310, e->span,
                                             "compile-time value out of range: beyond 64 bits");
                diag_primary_label(&c->diag, dg, "a condition's integer must fit in 64 bits");
                return false;
            }
            out->mag = m.lo;
            if (out->mag == 0) out->neg = false;
        }
    }
    return true;
}

/* ---- comptime_apply --------------------------------------------------------------------- */

static int cmp_decl_pos(const void *x, const void *y) {
    const Decl *a = *(const Decl *const *)x, *b = *(const Decl *const *)y;
    if (a->span.lo != b->span.lo) return a->span.lo < b->span.lo ? -1 : 1;
    return 0;
}

static void sort_vec(Decl **v) {
    if (vec_len(v) > 1) qsort(v, vec_len(v), sizeof *v, cmp_decl_pos);
}

/* The arm of ci to take (-1: none, or an error in a condition). */
static int32_t pick_arm(Compiler *c, ComptimeIf *ci, const BuildConfig *cfg, bool *ok) {
    size_t i;
    *ok = true;
    for (i = 0; i < vec_len(ci->arms); i++) {
        ComptimeArm *arm = &ci->arms[i];
        ComptimeValue v;
        if (!arm->cond) return (int32_t)i;
        if (!comptime_eval(c, arm->cond, cfg, &v)) {
            *ok = false;
            return -1;
        }
        if (v.kind == CT_STR) {
            Diagnostic *dg = diag_report(&c->diag, DIAG_E0306, arm->cond->span,
                                         "a compile-time condition must be a bool or an integer, not a string");
            diag_primary_label(&c->diag, dg, "this is a string");
            diag_help(&c->diag, dg, "compare it: `@os YOU ARE NOT YOU YOU ARE ME \"macos\"`");
            *ok = false;
            return -1;
        }
        if (v.kind == CT_BOOL ? v.b : v.mag != 0) return (int32_t)i;
    }
    return -1;
}

bool comptime_apply(Compiler *c, AstModule *m, const BuildConfig *cfg) {
    uint32_t errs = c->diag.error_count;
    Decl **stack = NULL;
    size_t i;
    bool merged = false;
    if (!cfg) cfg = compiler_build_config(c);
    for (i = vec_len(m->comptime_ifs); i-- > 0;) vec_push(&c->arena, stack, m->comptime_ifs[i]);
    while (vec_len(stack)) {
        Decl *d = vec_pop(stack);
        ComptimeIf *ci = &d->comptime_if;
        bool ok;
        int32_t t;
        ComptimeArm *arm;
        if (d->kind != DECL_COMPTIME_IF || ci->evaluated) continue;
        t = pick_arm(c, ci, cfg, &ok);
        ci->evaluated = ok;
        ci->taken = t;
        if (t < 0) continue;
        arm = &ci->arms[t];
        for (i = vec_len(arm->items); i-- > 0;) {
            Decl *it = arm->items[i];
            if (!it->module) it->module = m;
            switch (it->kind) {
            case DECL_MAIN:
            case DECL_FUNC: vec_push(&c->arena, m->decls, it); break;
            case DECL_VAR: vec_push(&c->arena, m->globals, it); break;
            case DECL_RECORD:
            case DECL_ENUM:
            case DECL_TYPEDEF: vec_push(&c->arena, m->types, it); break;
            case DECL_IMPORT: vec_push(&c->arena, m->imports, it); break;
            case DECL_EXTERN_FUNC:
            case DECL_EXTERN_VAR: vec_push(&c->arena, m->externs, it); break;
            case DECL_COMPTIME_IF: vec_push(&c->arena, stack, it); continue; /* next: depth first, source order */
            case DECL_STATIC_ASSERT: vec_push(&c->arena, m->static_asserts, it); break; /* M7 */
            }
            merged = true;
        }
    }
    if (merged) {
        sort_vec(m->decls);
        sort_vec(m->globals);
        sort_vec(m->types);
        sort_vec(m->imports);
        sort_vec(m->externs);
        sort_vec(m->static_asserts);
    }
    return c->diag.error_count == errs;
}

/* ---- build constants in ordinary expressions ---------------------------------------- */

bool comptime_rewrite_intrinsic(Compiler *c, Expr *e, const BuildConfig *cfg) {
    StrId name = NULL;
    const DefineFlag *f;
    const char *v;
    if (!e || e->kind != EXPR_INTRINSIC) return true;
    if (!cfg) cfg = compiler_build_config(c);
    switch (e->intrinsic.which) {
    case INTR_OS:
    case INTR_ARCH:
        v = e->intrinsic.which == INTR_OS ? cfg->os : cfg->arch;
        e->kind = EXPR_STRING;
        e->str_lit.len = strlen(v);
        e->str_lit.bytes = intern(&c->strs, v, e->str_lit.len);
        return true;
    case INTR_DEBUG:
        e->kind = EXPR_BOOL;
        e->bool_lit.value = cfg->debug;
        return true;
    case INTR_HAS_FLAG:
    case INTR_FLAG: {
        const Expr *a = vec_len(e->intrinsic.args) ? e->intrinsic.args[0] : NULL;
        bool has = e->intrinsic.which == INTR_HAS_FLAG;
        if (!a || a->kind != EXPR_STRING) { /* the parser reported it */
            e->kind = EXPR_ERROR;
            return false;
        }
        name = intern(&c->strs, a->str_lit.bytes, a->str_lit.len);
        f = build_config_flag(cfg, name);
        if (has) {
            e->kind = EXPR_BOOL;
            e->bool_lit.value = f != NULL;
            return true;
        }
        if (!f) {
            report_e0625(c, e, name);
            e->kind = EXPR_ERROR;
            return false;
        }
        if (f->kind == FLAG_BOOL) {
            e->kind = EXPR_BOOL;
            e->bool_lit.value = f->b;
        } else if (f->kind == FLAG_INT) {
            e->kind = EXPR_INT;
            memset(&e->int_lit, 0, sizeof e->int_lit);
            e->int_lit.magnitude = f->mag;
            e->int_lit.negative = f->neg;
            e->int_lit.form = INTLIT_DEC;
        } else {
            e->kind = EXPR_STRING;
            e->str_lit.bytes = f->str;
            e->str_lit.len = f->len;
        }
        return true;
    }
    default:
        return true;
    }
}
