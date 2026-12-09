/* check_expr.c - atoms, legacy chains, integer literals and calls.
 *
 * Literals (§1.1 first two rows; Dialect.truncate_literals /
 * warn_literal_range). 1.x pushed every literal with SIPUSH, which keeps the
 * low 16 bits, so `YOU SET US UP 100000` held -31072.
 *   default   the literal keeps its 32-bit value; outside [-32768, 32767]
 *             W0005 shows the 1.x value (not for -2147483648, which 1.x
 *             could not compile, nor for CALL_PAREN arguments, a form 1.x
 *             did not have)
 *   --std=t1  int_lit.value becomes the 1.x value (int16_t)(v & 0xFFFF),
 *             again except -2147483648
 *
 * Calls (§4.4 "separate namespaces"): see scope.h for the lookup order.
 */
#include <stdint.h>

#include "diag/suggest.h"
#include "sema/sema_internal.h"
#include "util/vec.h"

#define I32_MIN_VALUE (-2147483647LL - 1)
#define I32_MAX_VALUE 2147483647LL

/* What SIPUSH v leaves on the JVM stack: the low 16 bits, sign-extended
 * (computed without implementation-defined narrowing conversions). */
static int32_t sipush_value(int64_t v) {
    uint32_t u = (uint32_t)((uint64_t)v & 0xFFFFu);
    return u >= 0x8000u ? (int32_t)u - 0x10000 : (int32_t)u;
}

static void check_int(Sema *s, Expr *e, bool paren_arg) {
    int64_t v = e->int_lit.value;
    if (v == I32_MIN_VALUE) return; /* exempt in both dialects */
    if (v < I32_MIN_VALUE || v > I32_MAX_VALUE) {
        /* The parser rejects these (E0008); kept for hand-built ASTs. */
        diag_report(&s->c->diag, DIAG_E0008, e->span, "integer literal %lld does not fit in 32 bits", (long long)v);
        return;
    }
    if (v >= -32768 && v <= 32767) return;
    if (s->d.warn_literal_range && !paren_arg) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_W0005, e->span,
                                     "integer literal %lld does not fit in 16 bits: ArnoldC 1.x (and --std=t1) uses %d here",
                                     (long long)v, (int)sipush_value(v));
        diag_primary_label(&s->c->diag, dg, "this program now uses %lld", (long long)v);
        diag_help(&s->c->diag, dg, "the 1.x compiler kept only the low 16 bits of a literal; "
                                   "-Wno-legacy-literal-range silences this");
    }
    if (s->d.truncate_literals) e->int_lit.value = sipush_value(v);
}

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
    if (!name) return NULL;
    sym = scope_lookup_value(s->scope, name);
    if (!sym) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0202, e->span, "VARIABLE: %s NOT DECLARED!", name);
        StrId sug = suggest_visible(s, name);
        Symbol *fn = sema_lookup_func(s, name);
        if (sug) diag_help(&s->c->diag, dg, "did you mean `%s`?", sug);
        if (fn) {
            diag_note(&s->c->diag, dg, fn->decl_span,
                      "`%s` is a method; methods and variables live in separate namespaces", name);
        } else if (s->fn && s->fn->kind == DECL_FUNC && s->m->main) {
            /* 1.x let methods read main's locals through shared JVM slots. */
            size_t i;
            const FuncDecl *mf = &s->m->main->func;
            for (i = 0; i < vec_len(mf->locals); i++) {
                if (mf->locals[i]->name == name) {
                    diag_note(&s->c->diag, dg, mf->locals[i]->decl_span,
                              "`%s` is a variable of `IT'S SHOWTIME`; methods cannot see it (pass it as an argument)",
                              name);
                    break;
                }
            }
        }
        return NULL;
    }
    e->sym = sym;
    if (read) {
        sym->used = true;
        if (sym->kind == SYM_VAR && !sema_block_is_open(s, sym->block_id)) sym->read_outside_block = true;
    }
    return sym;
}

void sema_check_operand(Sema *s, Expr *e, bool paren_arg) {
    if (!e) return;
    switch (e->kind) {
    case EXPR_INT:
        check_int(s, e, paren_arg);
        break;
    case EXPR_NAME:
        sema_resolve_value(s, e, true);
        break;
    case EXPR_ERROR:
    case EXPR_BOOL:
    case EXPR_STRING:
    case EXPR_READ_INT:
        break;
    case EXPR_UNARY:
    case EXPR_BINARY:
    case EXPR_CHAIN:
    case EXPR_CALL:
        sema_check_value(s, e);
        break;
    }
}

void sema_check_value(Sema *s, Expr *e) {
    size_t i;
    if (!e) return;
    switch (e->kind) {
    case EXPR_CHAIN:
        /* Folded strictly top to bottom; every operand is an atom. */
        sema_check_operand(s, e->chain.init, false);
        for (i = 0; i < vec_len(e->chain.steps); i++) sema_check_operand(s, e->chain.steps[i].operand, false);
        break;
    case EXPR_UNARY: /* M2+: never produced by the M1 parser */
        sema_check_operand(s, e->unary.operand, false);
        break;
    case EXPR_BINARY:
        sema_check_operand(s, e->binary.lhs, false);
        sema_check_operand(s, e->binary.rhs, false);
        break;
    case EXPR_CALL: /* M3 call expressions; M1 calls are statements */
        for (i = 0; i < vec_len(e->call.args); i++) sema_check_operand(s, e->call.args[i], false);
        break;
    default:
        sema_check_operand(s, e, false);
        break;
    }
}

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
        dg = diag_report(&s->c->diag, DIAG_E0208, callee->span, "`%s` is a variable, not a method", name);
        diag_note(&s->c->diag, dg, val->decl_span, "`%s` declared here", name);
        if (sema_lookup_func(s, name)) {
            diag_help(&s->c->diag, dg,
                      "in `DO IT NOW %s(...)` the variable hides the method; rename the variable, or use the "
                      "legacy `DO IT NOW %s a b` form, which looks up methods first",
                      name, name);
        } else {
            diag_help(&s->c->diag, dg, "only methods (`LISTEN TO ME VERY CAREFULLY %s`) can be called", name);
        }
        return NULL;
    }
    fn = sema_lookup_func(s, name);
    if (fn) {
        callee->sym = fn;
        return fn;
    }
    dg = diag_report(&s->c->diag, DIAG_E0206, callee->span, "METHOD: %s NOT DECLARED!", name);
    if (val) {
        diag_note(&s->c->diag, dg, val->decl_span,
                  "`%s` is a variable; methods and variables live in separate namespaces", name);
    } else {
        StrId sug = suggest_func(s, name);
        if (sug) diag_help(&s->c->diag, dg, "did you mean `%s`?", sug);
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
    DiagEngine *e = &s->c->diag;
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

void sema_check_call_stmt(Sema *s, Stmt *st) {
    Expr *call = st->call.call;
    Expr *target = st->call.target;
    Symbol *fn = NULL;
    size_t i, nargs;

    if (call && call->kind == EXPR_CALL) {
        if (call->call.form == CALL_LEGACY && call->call.resplit) resplit_fixit(s, call);
        fn = resolve_callee(s, call);
        nargs = vec_len(call->call.args);
        for (i = 0; i < nargs; i++) sema_check_operand(s, call->call.args[i], call->call.form == CALL_PAREN);
        if (fn && nargs != symbol_arity(fn)) {
            unsigned want = (unsigned)symbol_arity(fn);
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0207, call->span,
                                         "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: %s (EXPECTED: %u, GOT: %u)",
                                         fn->name, want, (unsigned)nargs);
            if (nargs > 0 && !span_is_none(call->call.args_span)) {
                diag_label(&s->c->diag, dg, call->call.args_span, "%u argument%s given", (unsigned)nargs,
                           nargs == 1 ? "" : "s");
            }
            diag_note(&s->c->diag, dg, fn->decl_span, "`%s` takes %u parameter%s", fn->name, want,
                      want == 1 ? "" : "s");
        }
    } else if (call) {
        sema_check_operand(s, call, false); /* EXPR_READ_INT / EXPR_ERROR: nothing */
        if (call->kind == EXPR_READ_INT && !target && s->d.t1) {
            /* CallReadMethodNode("") looked up the variable "" */
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0109, st->span,
                                         "a read without `GET YOUR ASS TO MARS` is not part of ArnoldC 1.x (--std=t1)");
            diag_primary_label(&s->c->diag, dg, "not available under --std=t1");
            diag_note(&s->c->diag, dg, span_none(), "1.x rejected it with `VARIABLE:  NOT DECLARED!`");
            diag_help(&s->c->diag, dg,
                      "put `GET YOUR ASS TO MARS <variable>` on the line before `DO IT NOW`; the default dialect "
                      "reads and discards the number");
        }
    }

    if (!target) return; /* read-int without a target reads and discards */
    if (target->kind != EXPR_NAME) {
        sema_check_value(s, target);
        return;
    }
    sema_resolve_value(s, target, false);
    if (fn && !symbol_returns_value(fn)) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0301, target->span,
                                     "CANNOT ASSIGN VALUE TO VARIABLE %s, METHOD %s IS A TYPE OF VOID",
                                     target->name.name ? target->name.name : "?", fn->name);
        diag_note(&s->c->diag, dg, fn->decl_span, "`%s` has no `GIVE THESE PEOPLE AIR`, so it returns nothing",
                  fn->name);
        diag_help(&s->c->diag, dg, "drop the `GET YOUR ASS TO MARS %s` line, or make `%s` return a value",
                  target->name.name ? target->name.name : "?", fn->name);
    }
}
