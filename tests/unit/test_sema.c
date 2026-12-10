/* test_sema.c - unit tests for semantic analysis (src/sema), driven
 * through the real parser.
 *
 * Every case parses a program (which must parse cleanly), runs sema_check in
 * the default dialect and/or under --std=t1, and compares the reported
 * diagnostics as a compact "CODE:line" list; selected cases also check the
 * legacy message wording and the annotations promised to lowering (sema.h
 * G1-G7), which check_guarantees() verifies on every program that passes.
 *
 * Covered: E0201 E0202 E0203 E0204 W0205 E0206 E0207 E0208 E0301 E0503
 * W0005 (+ t1 truncation) W0502 W0504, function-first lookup, separate
 * namespaces, methods not seeing main's locals, block scoping (default) vs
 * function-wide scoping (t1) incl. same-name declarations in both branches
 * and use after block, C-keyword-like names, initialisers that cannot see
 * the declared name, read-int targets, error recovery, -Werror, and the
 * "did you mean" helps for E0202 / E0206 (suggest_name).
 *
 * M2: typed and same-line declarations with inference, alias type phrases,
 * E0305, E0310 at every width boundary (initialisers and operands), W0311,
 * E0302 / E0303 / E0304 / E0306 / E0313 / E0315, casts and @min/@max
 * values, compound assignment and IT'S TURBO TIME / HE'LL LIVE, typed legacy
 * chains, multi-argument prints, else-if, int-typed calls / returns / MARS
 * targets, and W0209 shadowing (t1: E0201). check_guarantees() also verifies
 * sema.h S1-S10 on every program that passes.
 *
 * M3: typed functions (compact and legacy headers, recursion, order
 * independence), calls inside expressions (E0207 E0208 E0206 E0308 E0318
 * E0310), returns (E0503 E0319, main's exit status, E0309), E0501 / W0502 /
 * W0507 flow analysis, floats (E0312 E0313 E0303 E0306 E0304 E0310 folding
 * in double, f32 rounding), globals and constants (order independence,
 * E0201 W0205 E0210 E0213 E0316 E0310 exact const folding, E0307), counting
 * loops (E0414 E0410 step_sign, contextual words), while steps, do-while,
 * labels and jumps (E0211 E0212 E0508), switch (E0415 E0416 E0417 E0316),
 * I WON'T BE BACK; check_guarantees() also verifies sema.h S1'/S2' and
 * S13-S25 on every program that passes.
 */
#include <float.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/ast.h"
#include "front/parse.h"
#include "front/operators.h"
#include "sema/conv.h"
#include "sema/scope.h"
#include "sema/sema.h"
#include "sema/types.h"
#include "util/strbuf.h"
#include "util/vec.h"

typedef struct TestState {
    int checks;
    int failures;
} TestState;

#define CHECK(ts, cond)                                                              \
    do {                                                                             \
        (ts)->checks++;                                                              \
        if (!(cond)) {                                                               \
            (ts)->failures++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                            \
    } while (0)

#define CHECK_STR(ts, got, want)                                                                 \
    do {                                                                                         \
        const char *g_ = (got), *w_ = (want);                                                    \
        (ts)->checks++;                                                                          \
        if (!g_ || strcmp(g_, w_) != 0) {                                                        \
            (ts)->failures++;                                                                    \
            fprintf(stderr, "%s:%d: CHECK_STR failed\n--- got ---\n%s\n--- want ---\n%s\n---\n", \
                    __FILE__, __LINE__, g_ ? g_ : "(null)", w_);                                 \
        }                                                                                        \
    } while (0)

/* ---- fixture ---------------------------------------------------------------- */

typedef enum { DEF, T1 } Std;

typedef struct Fixture {
    Compiler c;
    const SourceFile *src;
    AstModule *m;
    bool parsed_ok;
    bool sema_ok;
    size_t nparse; /* diagnostics from the parser */
} Fixture;

static const char *render_all(Fixture *fx) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = 0; i < vec_len(fx->c.diag.diags); i++) diag_render_human(&fx->c.diag, fx->c.diag.diags[i], &sb, false);
    return strbuf_cstr(&sb);
}

/* Parse + sema. A parse error is a test failure (the cases are meant to
 * parse); sema still runs so its output is visible. */
static void fx_run_opts(TestState *ts, Fixture *fx, Std std, const char *text, const char **wflags, size_t nw) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std == T1 ? STD_T1 : STD_T2;
    o.wflags = wflags;
    o.nwflags = nw;
    compiler_init(&fx->c, &o);
    fx->src = source_add(&fx->c.sources, "sema.arnoldc", text, strlen(text));
    fx->m = parse_module(&fx->c, fx->src);
    fx->nparse = vec_len(fx->c.diag.diags);
    fx->parsed_ok = !diag_has_errors(&fx->c.diag);
    if (!fx->parsed_ok) {
        fprintf(stderr, "unexpected parse error (%s) in:\n%s\n%s\n", std == T1 ? "t1" : "default", text,
                render_all(fx));
    }
    CHECK(ts, fx->parsed_ok);
    fx->sema_ok = sema_check(&fx->c, fx->m);
}

static void fx_run(TestState *ts, Fixture *fx, Std std, const char *text) { fx_run_opts(ts, fx, std, text, NULL, 0); }

/* "E0201:4 W0205:2" - the sema diagnostics (after the parser's), in report
 * order, each with the line of its primary span. */
static const char *codes(Fixture *fx) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = fx->nparse; i < vec_len(fx->c.diag.diags); i++) {
        const Diagnostic *d = fx->c.diag.diags[i];
        unsigned line = 0;
        if (d->span.file == fx->src->id) line = source_line_col(fx->src, d->span.lo).line;
        strbuf_printf(&sb, "%s%s:%u", i > fx->nparse ? " " : "", diag_info(d->code)->id, line);
    }
    return strbuf_cstr(&sb);
}

/* Message of the first sema diagnostic with `code` (NULL if none). */
static const char *msg_of(Fixture *fx, DiagCode code) {
    size_t i;
    for (i = fx->nparse; i < vec_len(fx->c.diag.diags); i++) {
        if (fx->c.diag.diags[i]->code == code) return fx->c.diag.diags[i]->msg;
    }
    return NULL;
}

/* Does the first sema diagnostic with `code` carry a note/help `text`? */
static bool has_note(Fixture *fx, DiagCode code, const char *text) {
    size_t i, j;
    for (i = fx->nparse; i < vec_len(fx->c.diag.diags); i++) {
        const Diagnostic *d = fx->c.diag.diags[i];
        if (d->code != code) continue;
        for (j = 0; j < vec_len(d->notes); j++) {
            if (strcmp(d->notes[j].msg, text) == 0) return true;
        }
        return false;
    }
    return false;
}

/* ---- guarantees G1-G7 (sema.h) ------------------------------------------------ */

typedef struct GCtx {
    TestState *ts;
    const AstModule *m;
    const Decl *fn;
    bool ok;
    /* M3 */
    const Type *i32;
    const Stmt *loops[64]; /* enclosing loops of the statement being checked */
    size_t nloops;
    uint32_t ids[256];     /* loop ids seen in the current function */
    size_t nids;
} GCtx;

static void g_fail(GCtx *g, const char *what, const Expr *e) {
    g->ok = false;
    fprintf(stderr, "guarantee violated: %s (expr kind %d)\n", what, e ? (int)e->kind : -1);
}

static bool in_locals(const Decl *fn, const Symbol *sym) {
    return sym && sym->index < vec_len(fn->func.locals) && fn->func.locals[sym->index] == sym && sym->owner == fn;
}

/* ---- M2/M3 guarantees S1-S25 (sema.h) ------------------------------------------- */

static bool concrete_t(const Type *t) { return type_is_bool(t) || type_is_integer(t); }
/* S1': a value type (M3: floats too) */
static bool value_t(const Type *t) { return concrete_t(t) || type_is_float(t); }

/* Every value expression: S1' (value type), S2' (constants known), S3 /
 * S19 (operand shapes), S10 (no identity conversion), S13 (calls). */
static void s_expr(GCtx *g, const Expr *e) {
    size_t i;
    if (!e) return;
    if (e->kind == EXPR_CHAIN) {
        s_expr(g, e->chain.init);
        if (e->chain.init && e->chain.init->type != e->type) g_fail(g, "S7 chain init type", e);
        for (i = 0; i < vec_len(e->chain.steps); i++) {
            const ChainStep *st = &e->chain.steps[i];
            OpClass k = binop_class(st->op);
            s_expr(g, st->operand);
            if (k == OPC_LOGICAL ? !type_is_bool(st->operand->type)
                : k == OPC_SHIFT ? !type_is_integer(st->operand->type)
                                 : st->operand->type != e->type)
                g_fail(g, "S7 chain step operand type", st->operand);
        }
        return;
    }
    if (!value_t(e->type)) {
        g_fail(g, "S1' value type", e);
        return;
    }
    switch (e->kind) {
    case EXPR_INT:
    case EXPR_BOOL:
    case EXPR_INTRINSIC:
    case EXPR_FLOAT:
        if (!e->cv.known) g_fail(g, "S2 constant known", e);
        if (type_is_float(e->type)) {
            if (e->cv.bits != 0) g_fail(g, "S2' float constant bits 0", e);
            if (e->type->kind == TY_F32 && e->cv.f == e->cv.f && (double)(float)e->cv.f != e->cv.f)
                g_fail(g, "S2' f32 value representable", e);
            break;
        }
        if (e->kind == EXPR_FLOAT) g_fail(g, "S2' float literal type", e);
        if (e->cv.known && e->cv.bits != type_wrap_bits(e->type, e->cv.bits)) g_fail(g, "S2 normalised bits", e);
        if (e->kind == EXPR_INT && e->int_lit.legacy && type_is_signed(e->type) && type_bits(e->type) == 32)
            if ((uint64_t)e->int_lit.value != e->cv.bits) g_fail(g, "S2/G6 legacy value", e);
        if (e->kind == EXPR_INTRINSIC && type_is_float(e->type) &&
            e->cv.f != (e->intrinsic.which == INTR_MIN ? -type_float_max(e->type) : type_float_max(e->type)))
            g_fail(g, "S25 float limits", e);
        break;
    case EXPR_CONV:
        if (!e->conv.operand || e->conv.operand->type == e->type) g_fail(g, "S10 identity conversion", e);
        else if (!conv_cast_ok(e->conv.operand->type, e->type)) g_fail(g, "conversion allowed", e);
        else if ((type_is_bool(e->type) && type_is_float(e->conv.operand->type)) ||
                 (type_is_float(e->type) && type_is_bool(e->conv.operand->type)))
            g_fail(g, "S19 bool <-> float", e);
        s_expr(g, e->conv.operand);
        break;
    case EXPR_CAST:
        if (!e->cast.to || e->cast.to->type != e->type) g_fail(g, "S3 cast type", e);
        else if (e->cast.operand && !conv_cast_ok(e->cast.operand->type, e->type)) g_fail(g, "S3 cast allowed", e);
        s_expr(g, e->cast.operand);
        break;
    case EXPR_UNARY:
        s_expr(g, e->unary.operand);
        if (e->cv.known) break; /* a folded pending root (S2') */
        if (e->unary.op == UN_NOT ? !(type_is_bool(e->type) && type_is_bool(e->unary.operand->type))
            : e->unary.op == UN_NEG ? !((type_is_integer(e->type) || type_is_float(e->type)) &&
                                       e->unary.operand->type == e->type)
                                    : !(type_is_integer(e->type) && e->unary.operand->type == e->type))
            g_fail(g, "S3 unary", e);
        break;
    case EXPR_BINARY: {
        OpClass k = binop_class(e->binary.op);
        const Type *l = e->binary.lhs->type, *r = e->binary.rhs->type;
        s_expr(g, e->binary.lhs);
        s_expr(g, e->binary.rhs);
        if (type_is_float(l) &&
            !(k == OPC_ARITH || k == OPC_REL || k == OPC_EQ))
            g_fail(g, "S19 float operator", e);
        if ((k == OPC_ARITH && !((type_is_integer(e->type) || type_is_float(e->type)) && l == e->type && r == e->type)) ||
            (k == OPC_BITWISE && !(concrete_t(e->type) && l == e->type && r == e->type)) ||
            (k == OPC_SHIFT && !(type_is_integer(e->type) && l == e->type && type_is_integer(r))) ||
            ((k == OPC_REL || k == OPC_EQ) && !(type_is_bool(e->type) && l == r)) ||
            (k == OPC_REL && !(type_is_integer(l) || type_is_float(l))) ||
            (k == OPC_LOGICAL && !(type_is_bool(e->type) && type_is_bool(l) && type_is_bool(r))))
            g_fail(g, "S3 binary", e);
        break;
    }
    case EXPR_TERNARY:
        s_expr(g, e->ternary.cond);
        s_expr(g, e->ternary.then_);
        s_expr(g, e->ternary.else_);
        if (!type_is_bool(e->ternary.cond->type) || e->ternary.then_->type != e->type ||
            e->ternary.else_->type != e->type)
            g_fail(g, "S3 ternary", e);
        break;
    case EXPR_NAME:
        if (e->sym && e->sym->type != e->type) g_fail(g, "name type", e);
        if (e->sym && e->sym->kind == SYM_CONST && !e->cv.known) g_fail(g, "S2' constant use known", e);
        break;
    case EXPR_CALL: {
        const Symbol *f = e->call.callee ? e->call.callee->sym : NULL;
        if (!f || f->kind != SYM_FUNC || !f->sig) {
            g_fail(g, "S13 callee", e);
            break;
        }
        if (vec_len(e->call.args) != f->sig->nparams) g_fail(g, "S13 arity", e);
        if (e->type != f->sig->ret) g_fail(g, "S13 call type", e);
        for (i = 0; i < vec_len(e->call.args) && i < f->sig->nparams; i++) {
            s_expr(g, e->call.args[i]);
            if (e->call.args[i]->type != f->sig->params[i]) g_fail(g, "S13 argument type", e->call.args[i]);
        }
        break;
    }
    default:
        break;
    }
}

/* S13 for a statement call (its type may be void). */
static void s_call_stmt(GCtx *g, const Stmt *st) {
    const Expr *c = st->call.call;
    const Symbol *f = c->call.callee ? c->call.callee->sym : NULL;
    size_t i;
    if (!f || f->kind != SYM_FUNC || !f->sig) {
        g_fail(g, "S13 callee", c);
        return;
    }
    if (c->type != f->sig->ret) g_fail(g, "S13 statement call type", c);
    if (vec_len(c->call.args) != f->sig->nparams) g_fail(g, "S13 arity", c);
    for (i = 0; i < vec_len(c->call.args) && i < f->sig->nparams; i++) {
        s_expr(g, c->call.args[i]);
        if (c->call.args[i]->type != f->sig->params[i]) g_fail(g, "S13 argument type", c->call.args[i]);
    }
    if (st->call.target) {
        const Symbol *t = st->call.target->sym;
        if (type_is_void(c->type) || !conv_implicit(c->type, st->call.target->type)) g_fail(g, "S13 MARS", c);
        if (!t || !(t->kind == SYM_VAR || t->kind == SYM_PARAM || t->kind == SYM_GLOBAL)) g_fail(g, "S13 MARS target", c);
    }
}

static void s_stmt(GCtx *g, const Stmt *st) {
    size_t i, j;
    switch (st->kind) {
    case STMT_DECL:
        if (st->decl.is_const) {
            const Symbol *k = st->decl.sym;
            if (!k || k->kind != SYM_CONST || k->index != UINT32_MAX || !value_t(k->type)) g_fail(g, "S17 local const", NULL);
            else if (!st->decl.init || !st->decl.init->cv.known || st->decl.init->type != k->type)
                g_fail(g, "S17 const init", st->decl.init);
            s_expr(g, st->decl.init);
            break;
        }
        if (!st->decl.sym || !value_t(st->decl.sym->type)) g_fail(g, "S5/S6 decl type", NULL);
        else if (st->decl.init && st->decl.init->type != st->decl.sym->type) g_fail(g, "S5 init type", st->decl.init);
        s_expr(g, st->decl.init);
        break;
    case STMT_ASSIGN: {
        const Type *t = st->assign.target ? st->assign.target->type : NULL;
        if (!value_t(t)) g_fail(g, "S1 target type", st->assign.target);
        if (st->assign.target && st->assign.target->sym && st->assign.target->sym->kind == SYM_CONST)
            g_fail(g, "S17 const target", st->assign.target);
        s_expr(g, st->assign.value);
        if (st->assign.form == ASSIGN_ONE_LINE && st->assign.value->type != t) g_fail(g, "S5 one-line", NULL);
        if (st->assign.form == ASSIGN_COMPOUND &&
            (binop_class(st->assign.op) == OPC_SHIFT ? !type_is_integer(st->assign.value->type)
                                                     : st->assign.value->type != t))
            g_fail(g, "S5 compound", NULL);
        if ((st->assign.form == ASSIGN_INC || st->assign.form == ASSIGN_DEC) && !type_is_integer(t) &&
            !type_is_float(t))
            g_fail(g, "S5 inc/dec", NULL);
        if (st->assign.form == ASSIGN_CHAIN && st->assign.value->type != t) g_fail(g, "S7 chain type", NULL);
        break;
    }
    case STMT_PRINT:
        for (i = 0; i < vec_len(st->print.args); i++) {
            const Expr *a = st->print.args[i];
            if (a->kind == EXPR_STRING) continue;
            s_expr(g, a);
        }
        break;
    case STMT_IF:
        if (!type_is_bool(st->if_.cond->type)) g_fail(g, "S4 if condition", st->if_.cond);
        s_expr(g, st->if_.cond);
        break;
    case STMT_WHILE:
        if (!type_is_bool(st->while_.cond->type)) g_fail(g, "S4 while condition", st->while_.cond);
        s_expr(g, st->while_.cond);
        if (st->while_.step) {
            const Stmt *sp = st->while_.step;
            if (sp->kind != STMT_ASSIGN || sp->assign.form == ASSIGN_CHAIN) g_fail(g, "S21 while step form", NULL);
            else s_stmt(g, sp);
        }
        break;
    case STMT_CALL:
        if (st->call.call->kind == EXPR_CALL) s_call_stmt(g, st);
        break;
    case STMT_RETURN: {
        const FuncSig *sig = g->fn->func.sig;
        if (!sig) g_fail(g, "S14 sig", NULL);
        else if ((st->ret.value != NULL) == type_is_void(sig->ret)) g_fail(g, "S14 return value presence", NULL);
        else if (st->ret.value && st->ret.value->type != sig->ret) g_fail(g, "S14 return type", st->ret.value);
        s_expr(g, st->ret.value);
        break;
    }
    case STMT_FOR: {
        const Symbol *v = st->for_.sym;
        const Expr *by = st->for_.by;
        if (!v || v->kind != SYM_VAR || !in_locals(g->fn, v) || !type_is_integer(v->type)) g_fail(g, "S20 loop var", NULL);
        else if (st->for_.from->type != v->type || st->for_.until->type != v->type) g_fail(g, "S20 bounds", NULL);
        if (by && !type_is_integer(by->type)) g_fail(g, "S20 step type", by);
        if (!by || by->cv.known || type_is_unsigned(by->type)) {
            int want = !by || type_is_unsigned(by->type) ? 1 : ((by->cv.bits >> 63) ? -1 : 1);
            if (st->for_.step_sign != want) g_fail(g, "S20 step_sign", by);
            if (by && by->cv.known && by->cv.bits == 0) g_fail(g, "S20 zero step", by);
        } else if (st->for_.step_sign != 0) {
            g_fail(g, "S20 step_sign runtime", by);
        }
        s_expr(g, st->for_.from);
        s_expr(g, st->for_.until);
        s_expr(g, by);
        break;
    }
    case STMT_DO_WHILE:
        if (!type_is_bool(st->do_.cond->type)) g_fail(g, "S23 do-while condition", st->do_.cond);
        s_expr(g, st->do_.cond);
        break;
    case STMT_SWITCH: {
        const Type *t = st->switch_.value->type;
        int defaults = 0;
        if (!concrete_t(t)) g_fail(g, "S16 switch value type", st->switch_.value);
        s_expr(g, st->switch_.value);
        for (i = 0; i < vec_len(st->switch_.cases); i++) {
            const SwitchCase *c = &st->switch_.cases[i];
            if (c->is_default) {
                defaults++;
                if (st->switch_.default_index != (int)i) g_fail(g, "S16 default_index", NULL);
            }
            if (c->body.scope_id < 1) g_fail(g, "S16 case scope", NULL);
            for (j = 0; j < vec_len(c->values); j++) {
                const Expr *v = c->values[j];
                size_t k, l;
                if (!v->cv.known || v->type != t) g_fail(g, "S16 case value", v);
                for (k = 0; k <= i; k++)
                    for (l = 0; l < vec_len(st->switch_.cases[k].values); l++) {
                        const Expr *o = st->switch_.cases[k].values[l];
                        if (o != v && (k < i || l < j) && o->cv.bits == v->cv.bits) g_fail(g, "S16 distinct", v);
                    }
                s_expr(g, v);
            }
        }
        if (defaults > 1 || (defaults == 0 && st->switch_.default_index != -1)) g_fail(g, "S16 defaults", NULL);
        break;
    }
    case STMT_EXIT:
        if (st->exit_.code && st->exit_.code->type != g->i32) g_fail(g, "S22 exit code type", st->exit_.code);
        s_expr(g, st->exit_.code);
        break;
    case STMT_BREAK:
    case STMT_CONTINUE: {
        bool found = false;
        for (i = 0; i < g->nloops; i++) found = found || g->loops[i] == st->jump.target;
        if (!found) g_fail(g, "S15 jump target encloses", NULL);
        break;
    }
    case STMT_ERROR:
        break;
    }
}

/* The value-expression walk of the M1 guarantees (G3): names resolve to the
 * same function's locals, or (M3) to a global or a constant. */
static void g_value(GCtx *g, const Expr *e) {
    size_t i;
    if (!e) return;
    switch (e->kind) {
    case EXPR_NAME:
        if (!e->sym) g_fail(g, "operand sym", e);
        else if (e->sym->kind == SYM_GLOBAL || (e->sym->kind == SYM_CONST && e->sym->index != UINT32_MAX)) {
            if (e->sym->index >= vec_len(g->m->globals) || g->m->globals[e->sym->index]->var.sym != e->sym)
                g_fail(g, "global sym index", e);
        } else if (e->sym->kind == SYM_CONST) {
            if (e->sym->owner != g->fn) g_fail(g, "local const of another function", e);
        } else if (e->sym->kind != SYM_VAR && e->sym->kind != SYM_PARAM) {
            g_fail(g, "operand sym kind", e);
        } else if (!in_locals(g->fn, e->sym)) {
            g_fail(g, "operand from another function", e);
        }
        break;
    case EXPR_INT:
        if (e->int_lit.value < INT32_MIN || e->int_lit.value > INT32_MAX) g_fail(g, "literal range", e);
        break;
    case EXPR_CHAIN:
        g_value(g, e->chain.init);
        for (i = 0; i < vec_len(e->chain.steps); i++) g_value(g, e->chain.steps[i].operand);
        break;
    case EXPR_UNARY:
        g_value(g, e->unary.operand);
        break;
    case EXPR_BINARY:
        g_value(g, e->binary.lhs);
        g_value(g, e->binary.rhs);
        break;
    case EXPR_TERNARY:
        g_value(g, e->ternary.cond);
        g_value(g, e->ternary.then_);
        g_value(g, e->ternary.else_);
        break;
    case EXPR_CAST:
        g_value(g, e->cast.operand);
        break;
    case EXPR_CONV:
        g_value(g, e->conv.operand);
        break;
    case EXPR_CALL:
        for (i = 0; i < vec_len(e->call.args); i++) g_value(g, e->call.args[i]);
        break;
    case EXPR_ERROR:
        g_fail(g, "error node", e);
        break;
    default:
        break;
    }
}

static void g_block(GCtx *g, const Block *b);
static void g_loop(GCtx *g, const Stmt *st, const LoopInfo *li, const Block *body);

static void g_stmt(GCtx *g, const Stmt *st) {
    s_stmt(g, st);
    size_t i;
    switch (st->kind) {
    case STMT_ERROR:
        g_fail(g, "error stmt", NULL);
        break;
    case STMT_DECL:
        if (st->decl.is_const) {
            if (!st->decl.sym || st->decl.sym->decl_stmt != st) g_fail(g, "const decl sym", NULL);
        } else if (!in_locals(g->fn, st->decl.sym) || st->decl.sym->kind != SYM_VAR || st->decl.sym->decl_stmt != st) {
            g_fail(g, "decl sym", NULL);
        }
        g_value(g, st->decl.init);
        break;
    case STMT_ASSIGN:
        g_value(g, st->assign.target);
        g_value(g, st->assign.value);
        break;
    case STMT_PRINT:
        for (i = 0; i < vec_len(st->print.args); i++) g_value(g, st->print.args[i]);
        break;
    case STMT_IF:
        g_value(g, st->if_.cond);
        g_block(g, &st->if_.then_block);
        if (st->if_.has_else) g_block(g, &st->if_.else_block);
        break;
    case STMT_WHILE:
        g_value(g, st->while_.cond);
        if (st->while_.step) g_stmt(g, st->while_.step);
        g_loop(g, st, &st->while_.loop, &st->while_.body);
        break;
    case STMT_FOR:
        g_value(g, st->for_.from);
        g_value(g, st->for_.until);
        g_value(g, st->for_.by);
        g_loop(g, st, &st->for_.loop, &st->for_.body);
        break;
    case STMT_DO_WHILE:
        g_loop(g, st, &st->do_.loop, &st->do_.body);
        g_value(g, st->do_.cond);
        break;
    case STMT_SWITCH:
        g_value(g, st->switch_.value);
        for (i = 0; i < vec_len(st->switch_.cases); i++) g_block(g, &st->switch_.cases[i].body);
        break;
    case STMT_EXIT:
        g_value(g, st->exit_.code);
        break;
    case STMT_BREAK:
    case STMT_CONTINUE:
        break;
    case STMT_CALL:
        if (st->call.target) g_value(g, st->call.target);
        if (st->call.call->kind == EXPR_CALL) {
            const Expr *c = st->call.call;
            const Symbol *f = c->call.callee->sym;
            if (!f || f->kind != SYM_FUNC || f->index >= vec_len(g->m->decls) || g->m->decls[f->index] != f->owner)
                g_fail(g, "callee sym", c);
            else if (symbol_arity(f) != vec_len(c->call.args)) g_fail(g, "arity", c);
            else if (st->call.target && type_is_void(f->sig->ret)) g_fail(g, "MARS void", c);
            for (i = 0; i < vec_len(c->call.args); i++) g_value(g, c->call.args[i]);
        }
        break;
    case STMT_RETURN: {
        bool rv = !type_is_void(g->fn->func.sig->ret); /* G5, M3: main may return its exit status */
        if ((st->ret.value != NULL) != rv) g_fail(g, "return value", st->ret.value);
        g_value(g, st->ret.value);
        break;
    }
    }
}

static void g_block(GCtx *g, const Block *b) {
    size_t i;
    if (b->scope_id < 1) g_fail(g, "block scope id", NULL);
    for (i = 0; i < vec_len(b->stmts); i++) g_stmt(g, b->stmts[i]);
}

/* S15: a loop's id is >= 1 and distinct within its function; its body sees
 * it as an enclosing loop. */
static void g_loop(GCtx *g, const Stmt *st, const LoopInfo *li, const Block *body) {
    size_t i;
    if (li->loop_id < 1) g_fail(g, "S15 loop id", NULL);
    for (i = 0; i < g->nids; i++)
        if (g->ids[i] == li->loop_id) g_fail(g, "S15 distinct loop ids", NULL);
    if (g->nids < sizeof g->ids / sizeof g->ids[0]) g->ids[g->nids++] = li->loop_id;
    if (g->nloops < sizeof g->loops / sizeof g->loops[0]) g->loops[g->nloops++] = st;
    g_block(g, body);
    g->nloops--;
}

static void check_guarantees(TestState *ts, Fixture *fx) {
    GCtx g;
    size_t i, j, mains = 0;
    g.ts = ts;
    g.m = fx->m;
    g.ok = true;
    g.i32 = type_scalar(types_get(&fx->c), TY_I32);
    g.nloops = 0;
    /* S17 / S18: globals and constants */
    for (i = 0; i < vec_len(fx->m->globals); i++) {
        const Decl *gd = fx->m->globals[i];
        const VarDecl *v = &gd->var;
        if (gd->kind != DECL_VAR || !v->sym || v->sym->index != i || !value_t(v->sym->type)) {
            g_fail(&g, "S18 global sym", NULL);
            continue;
        }
        if (v->sym->kind != (v->is_const ? SYM_CONST : SYM_GLOBAL)) g_fail(&g, "S17/S18 kind", NULL);
        if (v->is_const && (!v->init || !v->init->cv.known)) g_fail(&g, "S17 const init known", v->init);
        if (v->init && (!v->init->cv.known || v->init->type != v->sym->type)) g_fail(&g, "S18 init", v->init);
        g.fn = NULL;
        if (v->init) s_expr(&g, v->init);
    }
    for (i = 0; i < vec_len(fx->m->decls); i++) {
        const Decl *d = fx->m->decls[i];
        const FuncDecl *f = &d->func;
        g.fn = d;
        g.nids = 0;
        /* S14 */
        if (!f->sig || f->sig->nparams != vec_len(f->params)) {
            g_fail(&g, "S14 sig", NULL);
            continue;
        }
        for (j = 0; j < vec_len(f->params); j++)
            if (!f->params[j].sym || f->params[j].sym->type != f->sig->params[j] ||
                (f->params[j].type && !f->params[j].type->type))
                g_fail(&g, "S14 param type", NULL);
        if (d->kind == DECL_MAIN && !(type_is_void(f->sig->ret) || f->sig->ret == g.i32)) g_fail(&g, "S14 main", NULL);
        if (d->kind == DECL_FUNC && f->sym && f->sym->sig != f->sig) g_fail(&g, "S14 sym sig", NULL);
        if (d->kind == DECL_MAIN) {
            mains++;
            if (fx->m->main != d || f->sym) g_fail(&g, "main", NULL);
        } else {
            if (!f->sym || f->sym->kind != SYM_FUNC || f->sym->index != i || f->sym->owner != d)
                g_fail(&g, "func sym", NULL);
            for (j = 0; j < i; j++) {
                const Decl *o = fx->m->decls[j];
                if (o->kind == DECL_FUNC && o->func.name.name == f->name.name) g_fail(&g, "duplicate method", NULL);
            }
        }
        for (j = 0; j < vec_len(f->locals); j++) {
            if (f->locals[j]->index != j || f->locals[j]->owner != d) g_fail(&g, "locals index", NULL);
            if (j < vec_len(f->params) && (f->locals[j] != f->params[j].sym || f->locals[j]->kind != SYM_PARAM))
                g_fail(&g, "params first", NULL);
            if (j >= vec_len(f->params) && f->locals[j]->kind != SYM_VAR) g_fail(&g, "vars after params", NULL);
        }
        if (vec_len(f->locals) < vec_len(f->params)) g_fail(&g, "locals count", NULL);
        for (j = 0; j < vec_len(f->locals); j++)
            if (!value_t(f->locals[j]->type)) g_fail(&g, "S6 symbol type", NULL);
        g_block(&g, &f->body);
    }
    if (mains > 1 || (mains == 0 && fx->m->main)) g_fail(&g, "G1 main", NULL);
    CHECK(ts, g.ok);
}

/* Run in one dialect; expect exactly the diagnostics `want`; when there is
 * no error, also check the guarantees. */
static void expect(TestState *ts, Std std, const char *text, const char *want) {
    Fixture fx;
    const char *got;
    fx_run(ts, &fx, std, text);
    got = codes(&fx);
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "[%s] diagnostics differ for:\n%s--- got: %s\n--- want: %s\n%s\n", std == T1 ? "t1" : "default",
                text, got, want, render_all(&fx));
    }
    CHECK_STR(ts, got, want);
    if (fx.parsed_ok) CHECK(ts, fx.sema_ok == !diag_has_errors(&fx.c.diag));
    if (fx.sema_ok && fx.parsed_ok) check_guarantees(ts, &fx);
    compiler_free(&fx.c);
}

static void expect_both(TestState *ts, const char *text, const char *want) {
    expect(ts, DEF, text, want);
    expect(ts, T1, text, want);
}

/* ---- programs ------------------------------------------------------------------- */

static const char FULL[] =
    "IT'S SHOWTIME\n"                                     /* 1 */
    "HEY CHRISTMAS TREE a\n"                              /* 2 */
    "YOU SET US UP 5\n"                                   /* 3 */
    "HEY CHRISTMAS TREE r\n"                              /* 4 */
    "YOU SET US UP 0\n"                                   /* 5 */
    "GET TO THE CHOPPER r\n"                              /* 6 */
    "HERE IS MY INVITATION a\n"                           /* 7 */
    "GET UP 1\n"                                          /* 8 */
    "YOU'RE FIRED a\n"                                    /* 9 */
    "HE HAD TO SPLIT 2\n"                                 /* 10 */
    "I LET HIM GO 7\n"                                    /* 11 */
    "GET DOWN @NO PROBLEMO\n"                             /* 12 */
    "YOU ARE NOT YOU YOU ARE ME 3\n"                      /* 13 */
    "LET OFF SOME STEAM BENNET @I LIED\n"                 /* 14 */
    "KNOCK KNOCK a\n"                                     /* 15 */
    "CONSIDER THAT A DIVORCE r\n"                         /* 16 */
    "ENOUGH TALK\n"                                       /* 17 */
    "GET YOUR ASS TO MARS r\n"                            /* 18 */
    "DO IT NOW add a r\n"                                 /* 19 */
    "DO IT NOW greet\n"                                   /* 20 */
    "GET YOUR ASS TO MARS a\n"                            /* 21 */
    "DO IT NOW\n"                                         /* 22 */
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n"
    "STICK AROUND r\n"                                    /* 24 */
    "GET TO THE CHOPPER r\n"                              /* 25 */
    "HERE IS MY INVITATION r\n"                           /* 26 */
    "GET DOWN 1\n"                                        /* 27 */
    "ENOUGH TALK\n"                                       /* 28 */
    "CHILL\n"                                             /* 29 */
    "BECAUSE I'M GOING TO SAY PLEASE a\n"                 /* 30 */
    "TALK TO THE HAND a\n"                                /* 31 */
    "BULLSHIT\n"                                          /* 32 */
    "TALK TO THE HAND \"no\"\n"                           /* 33 */
    "YOU HAVE NO RESPECT FOR LOGIC\n"                     /* 34 */
    "TALK TO THE HAND r\n"                                /* 35 */
    "YOU HAVE BEEN TERMINATED\n"                          /* 36 */
    "LISTEN TO ME VERY CAREFULLY add\n"                   /* 37 */
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x\n"
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE y\n"
    "GIVE THESE PEOPLE AIR\n"                             /* 40 */
    "HEY CHRISTMAS TREE s\n"                              /* 41 */
    "YOU SET US UP x\n"                                   /* 42 */
    "GET TO THE CHOPPER s\n"                              /* 43 */
    "HERE IS MY INVITATION s\n"                           /* 44 */
    "GET UP y\n"                                          /* 45 */
    "ENOUGH TALK\n"                                       /* 46 */
    "I'LL BE BACK s\n"                                    /* 47 */
    "HASTA LA VISTA, BABY\n"                              /* 48 */
    "LISTEN TO ME VERY CAREFULLY greet\n"                 /* 49 */
    "TALK TO THE HAND \"hi\"\n"                           /* 50 */
    "HASTA LA VISTA, BABY\n";                             /* 51 */

static void test_full_program(TestState *ts) {
    int std;
    for (std = DEF; std <= T1; std++) {
        Fixture fx;
        fx_run(ts, &fx, (Std)std, FULL);
        CHECK_STR(ts, codes(&fx), "");
        CHECK(ts, fx.sema_ok);
        if (fx.sema_ok && fx.parsed_ok && vec_len(fx.m->decls) == 3) {
            const Decl *mainf = fx.m->decls[0], *add = fx.m->decls[1], *greet = fx.m->decls[2];
            check_guarantees(ts, &fx);
            CHECK(ts, fx.m->main == mainf);
            CHECK(ts, vec_len(mainf->func.locals) == 2);
            CHECK(ts, add->func.sym && add->func.sym->index == 1 && greet->func.sym->index == 2);
            CHECK(ts, vec_len(add->func.locals) == 3);
            if (vec_len(add->func.locals) == 3) {
                CHECK(ts, add->func.locals[0]->kind == SYM_PARAM && add->func.locals[1]->kind == SYM_PARAM);
                CHECK(ts, add->func.locals[2]->kind == SYM_VAR);
                CHECK_STR(ts, add->func.locals[2]->name, "s");
            }
            CHECK(ts, !add->func.implicit_return && !greet->func.implicit_return && !mainf->func.implicit_return);
            /* every block of a function shares the function scope under t1;
             * by default nested blocks get fresh scopes */
            if (vec_len(mainf->func.body.stmts) == 9) {
                /* (the loop comes first: STICK AROUND right after the end
                 * of an if was a crash in 1.x's ASM, W0506 under t1) */
                const Stmt *wh = mainf->func.body.stmts[6];
                const Stmt *ifs = mainf->func.body.stmts[7];
                CHECK(ts, ifs->kind == STMT_IF && wh->kind == STMT_WHILE);
                if (ifs->kind == STMT_IF && wh->kind == STMT_WHILE) {
                    uint32_t body = mainf->func.body.scope_id;
                    if (std == T1) {
                        CHECK(ts, ifs->if_.then_block.scope_id == body && ifs->if_.else_block.scope_id == body);
                        CHECK(ts, wh->while_.body.scope_id == body);
                    } else {
                        CHECK(ts, ifs->if_.then_block.scope_id != body && ifs->if_.else_block.scope_id != body);
                        CHECK(ts, ifs->if_.then_block.scope_id != ifs->if_.else_block.scope_id);
                        CHECK(ts, wh->while_.body.scope_id != body);
                    }
                    CHECK(ts, add->func.body.scope_id != body);
                }
            }
        }
        compiler_free(&fx.c);
    }
}

/* ---- legacy errors with legacy wording ------------------------------------------ */

static void test_duplicate_variable(TestState *ts) {
    static const char SRC[] = "IT'S SHOWTIME\n"
                              "HEY CHRISTMAS TREE VAR\n"
                              "YOU SET US UP 22\n"
                              "HEY CHRISTMAS TREE VAR\n"
                              "YOU SET US UP 22\n"
                              "YOU HAVE BEEN TERMINATED\n";
    Fixture fx;
    expect_both(ts, SRC, "E0201:4");
    fx_run(ts, &fx, DEF, SRC);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0201), "DUPLICATE VARIABLE: VAR");
    compiler_free(&fx.c);

    /* a parameter repeated, a variable named like a parameter */
    expect_both(ts,
                "LISTEN TO ME VERY CAREFULLY f\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                "HEY CHRISTMAS TREE p\n"
                "YOU SET US UP 1\n"
                "HASTA LA VISTA, BABY\n"
                "IT'S SHOWTIME\n"
                "DO IT NOW f 1 2\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0201:3 E0201:4");
}

static void test_undeclared_variable(TestState *ts) {
    static const char SRC[] = "IT'S SHOWTIME\n"
                              "TALK TO THE HAND nope\n"
                              "YOU HAVE BEEN TERMINATED\n";
    Fixture fx;
    expect_both(ts, SRC, "E0202:2");
    fx_run(ts, &fx, DEF, SRC);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0202), "VARIABLE: nope NOT DECLARED!");
    compiler_free(&fx.c);

    /* every operand / target position */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "GET TO THE CHOPPER t\n"     /* 2: target */
                "HERE IS MY INVITATION i\n"  /* 3: init */
                "GET UP s\n"                 /* 4: step */
                "ENOUGH TALK\n"
                "BECAUSE I'M GOING TO SAY PLEASE c\n" /* 6 */
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "STICK AROUND w\n"           /* 8 */
                "CHILL\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0202:2 E0202:3 E0202:4 E0202:6 E0202:8");

    /* the initialiser cannot see the variable it declares */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP x\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0202:3");

    /* a use before the declaration */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "TALK TO THE HAND x\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP 1\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0202:2");
}

static void test_suggestions(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE counter\n"
           "YOU SET US UP 1\n"
           "TALK TO THE HAND countr\n"
           "DO IT NOW pritn counter\n"
           "DO IT NOW counter\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY print\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE v\n"
           "HASTA LA VISTA, BABY\n");
    CHECK_STR(ts, codes(&fx), "E0202:4 E0206:5 E0206:6");
    CHECK(ts, has_note(&fx, DIAG_E0202, "did you mean `counter`?"));
    CHECK(ts, has_note(&fx, DIAG_E0206, "did you mean `print`?"));
    compiler_free(&fx.c);
    /* a method reading one of main's variables is told why */
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE shared\n"
           "YOU SET US UP 1\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY m\n"
           "TALK TO THE HAND shared\n"
           "HASTA LA VISTA, BABY\n");
    CHECK_STR(ts, codes(&fx), "E0202:6");
    CHECK(ts, has_note(&fx, DIAG_E0202,
                       "`shared` is a variable of `IT'S SHOWTIME`; methods cannot see it (pass it as an argument)"));
    compiler_free(&fx.c);
}

static void test_methods_cannot_see_main_locals(TestState *ts) {
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE secret\n"
                "YOU SET US UP 42\n"
                "DO IT NOW peek\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY peek\n"
                "TALK TO THE HAND secret\n"
                "HASTA LA VISTA, BABY\n",
                "E0202:7");
    /* nor each other's */
    expect_both(ts,
                "LISTEN TO ME VERY CAREFULLY a\n"
                "HEY CHRISTMAS TREE v\n"
                "YOU SET US UP 1\n"
                "HASTA LA VISTA, BABY\n"
                "LISTEN TO ME VERY CAREFULLY b\n"
                "TALK TO THE HAND v\n"
                "HASTA LA VISTA, BABY\n"
                "IT'S SHOWTIME\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0202:6");
}

static void test_methods(TestState *ts) {
    static const char UNDECL[] = "IT'S SHOWTIME\n"
                                 "DO IT NOW noSuchMethod\n"
                                 "YOU HAVE BEEN TERMINATED\n";
    static const char ARITY[] = "IT'S SHOWTIME\n"
                                "DO IT NOW f 1 2 3\n"
                                "YOU HAVE BEEN TERMINATED\n"
                                "LISTEN TO ME VERY CAREFULLY f\n"
                                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
                                "HASTA LA VISTA, BABY\n";
    static const char DUP[] = "IT'S SHOWTIME\n"
                              "YOU HAVE BEEN TERMINATED\n"
                              "LISTEN TO ME VERY CAREFULLY f\n"
                              "HASTA LA VISTA, BABY\n"
                              "LISTEN TO ME VERY CAREFULLY f\n"
                              "TALK TO THE HAND undeclaredInDuplicate\n"
                              "HASTA LA VISTA, BABY\n";
    static const char MAINS[] = "IT'S SHOWTIME\n"
                                "YOU HAVE BEEN TERMINATED\n"
                                "IT'S SHOWTIME\n"
                                "YOU HAVE BEEN TERMINATED\n";
    static const char VOIDMARS[] = "IT'S SHOWTIME\n"
                                   "HEY CHRISTMAS TREE r\n"
                                   "YOU SET US UP 0\n"
                                   "GET YOUR ASS TO MARS r\n"
                                   "DO IT NOW v\n"
                                   "YOU HAVE BEEN TERMINATED\n"
                                   "LISTEN TO ME VERY CAREFULLY v\n"
                                   "HASTA LA VISTA, BABY\n";
    Fixture fx;

    expect_both(ts, UNDECL, "E0206:2");
    fx_run(ts, &fx, DEF, UNDECL);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0206), "METHOD: noSuchMethod NOT DECLARED!");
    compiler_free(&fx.c);

    expect_both(ts, ARITY, "E0207:2");
    fx_run(ts, &fx, DEF, ARITY);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0207), "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: f (EXPECTED: 1, GOT: 3)");
    compiler_free(&fx.c);
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "DO IT NOW f\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY f\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
                "HASTA LA VISTA, BABY\n",
                "E0207:2");

    /* E0203: the duplicate's body is still checked */
    expect_both(ts, DUP, "E0203:5 E0202:6");
    fx_run(ts, &fx, DEF, DUP);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0203), "DUPLICATE METHOD: f");
    compiler_free(&fx.c);

    expect_both(ts, MAINS, "E0204:3");
    fx_run(ts, &fx, DEF, MAINS);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0204), "MORE THAN ONE IT'S SHOWTIME");
    compiler_free(&fx.c);

    expect_both(ts, VOIDMARS, "E0301:4");
    fx_run(ts, &fx, DEF, VOIDMARS);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0301), "CANNOT ASSIGN VALUE TO VARIABLE r, METHOD v IS A TYPE OF VOID");
    compiler_free(&fx.c);

    /* MARS target must be declared; a non-void result may be discarded */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "GET YOUR ASS TO MARS nowhere\n"
                "DO IT NOW one\n"
                "DO IT NOW one\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY one\n"
                "GIVE THESE PEOPLE AIR\n"
                "I'LL BE BACK 1\n"
                "HASTA LA VISTA, BABY\n",
                "E0202:2");

    /* order-independent collection, recursion, calls before the declaration
     * (t1: `m`, declared in the then-branch, is listed by the stack-map
     * frame of the branch's end, which the IFEQ reaches with `m` unset: the
     * 1.x JVM rejected the class, W0506) */
    static const char FACT[] =
                "LISTEN TO ME VERY CAREFULLY fact\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE n\n"
                "GIVE THESE PEOPLE AIR\n"
                "HEY CHRISTMAS TREE r\n"
                "YOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE n\n"
                "HEY CHRISTMAS TREE m\n"
                "YOU SET US UP 0\n"
                "GET TO THE CHOPPER m\n"
                "HERE IS MY INVITATION n\n"
                "GET DOWN 1\n"
                "ENOUGH TALK\n"
                "GET YOUR ASS TO MARS r\n"
                "DO IT NOW fact m\n"
                "GET TO THE CHOPPER r\n"
                "HERE IS MY INVITATION r\n"
                "YOU'RE FIRED n\n"
                "ENOUGH TALK\n"
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "I'LL BE BACK r\n"
                "HASTA LA VISTA, BABY\n"
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP 0\n"
                "GET YOUR ASS TO MARS x\n"
                "DO IT NOW fact 5\n"
                "DO IT NOW later x\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY later\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE v\n"
                "TALK TO THE HAND v\n"
                "HASTA LA VISTA, BABY\n";
    expect(ts, DEF, FACT, "");
    expect(ts, T1, FACT, "W0506:6");
}

static void test_returns(TestState *ts) {
    static const char NONVOID[] = "IT'S SHOWTIME\n"
                                  "DO IT NOW method 0\n"
                                  "YOU HAVE BEEN TERMINATED\n"
                                  "LISTEN TO ME VERY CAREFULLY method\n"
                                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE value\n"
                                  "GIVE THESE PEOPLE AIR\n"
                                  "I'LL BE BACK\n"
                                  "HASTA LA VISTA, BABY\n";
    static const char VOID[] = "IT'S SHOWTIME\n"
                               "DO IT NOW method\n"
                               "YOU HAVE BEEN TERMINATED\n"
                               "LISTEN TO ME VERY CAREFULLY method\n"
                               "I'LL BE BACK 0\n"
                               "HASTA LA VISTA, BABY\n";
    Fixture fx;
    /* the bare return ends the body, so no W0502 on top */
    expect_both(ts, NONVOID, "E0503:7");
    fx_run(ts, &fx, DEF, NONVOID);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0503), "NON VOID METHOD: method MUST RETURN AN ARGUMENT");
    compiler_free(&fx.c);

    expect_both(ts, VOID, "E0503:5");
    fx_run(ts, &fx, DEF, VOID);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0503), "VOID METHOD: method CANNOT RETURN AN ARGUMENT");
    compiler_free(&fx.c);

    /* main: a value is an error, a bare return is fine by default (1.x
     * rejected it: METHOD: <file> NOT DECLARED!, so E0109 under t1) */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "I'LL BE BACK 3\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0503:2");
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "I'LL BE BACK\n"
           "YOU HAVE BEEN TERMINATED\n",
           "");
    expect(ts, T1,
           "IT'S SHOWTIME\n"
           "I'LL BE BACK\n"
           "YOU HAVE BEEN TERMINATED\n",
           "E0109:2");
    {
        Fixture fx;
        fx_run(ts, &fx, T1, "IT'S SHOWTIME\nI'LL BE BACK\nYOU HAVE BEEN TERMINATED\n");
        CHECK(ts, has_note(&fx, DIAG_E0109, "1.x rejected it with `METHOD: sema NOT DECLARED!`"));
        compiler_free(&fx.c);
    }
    /* a void method may return early */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "DO IT NOW v\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY v\n"
                "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n"
                "I'LL BE BACK\n"
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "TALK TO THE HAND \"after\"\n"
                "HASTA LA VISTA, BABY\n",
                "");
}

/* ---- implicit return 1 (W0502) --------------------------------------------------- */

static const char *method_with_body(const char *body) {
    static char buf[2048];
    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\n"
             "DO IT NOW f 1\n"
             "YOU HAVE BEEN TERMINATED\n"
             "LISTEN TO ME VERY CAREFULLY f\n"
             "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE n\n"
             "GIVE THESE PEOPLE AIR\n"
             "%s"
             "HASTA LA VISTA, BABY\n",
             body);
    return buf;
}

static void expect_implicit(TestState *ts, const char *body, bool implicit, const char *want) {
    int std;
    for (std = DEF; std <= T1; std++) {
        Fixture fx;
        fx_run(ts, &fx, (Std)std, method_with_body(body));
        CHECK_STR(ts, codes(&fx), want);
        if (vec_len(fx.m->decls) == 2) {
            CHECK(ts, fx.m->decls[1]->func.implicit_return == implicit);
            CHECK(ts, !fx.m->decls[0]->func.implicit_return);
        }
        compiler_free(&fx.c);
    }
}

static void test_implicit_return(TestState *ts) {
    Fixture fx;
    /* empty body: falls off the end (W0502 at HASTA LA VISTA, BABY, line 7) */
    expect_implicit(ts, "", true, "W0502:7");
    fx_run(ts, &fx, DEF, method_with_body(""));
    CHECK_STR(ts, msg_of(&fx, DIAG_W0502),
              "method `f` can reach `HASTA LA VISTA, BABY` without `I'LL BE BACK`: it returns 1 there "
              "(ArnoldC 1.x behaviour)");
    compiler_free(&fx.c);

    expect_implicit(ts, "I'LL BE BACK n\n", false, "");
    expect_implicit(ts, "TALK TO THE HAND n\n", true, "W0502:8");
    /* if without else */
    expect_implicit(ts,
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "I'LL BE BACK 2\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n",
                    true, "W0502:10");
    /* if/else, both return */
    expect_implicit(ts,
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "I'LL BE BACK 2\n"
                    "BULLSHIT\n"
                    "I'LL BE BACK 3\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n",
                    false, "");
    /* if/else, only one branch returns */
    expect_implicit(ts,
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "I'LL BE BACK 2\n"
                    "BULLSHIT\n"
                    "TALK TO THE HAND n\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n",
                    true, "W0502:12");
    /* nested if/else, all paths return */
    expect_implicit(ts,
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "I'LL BE BACK 1\n"
                    "BULLSHIT\n"
                    "I'LL BE BACK 2\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n"
                    "BULLSHIT\n"
                    "I'LL BE BACK 3\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n",
                    false, "");
    /* a while loop never makes the end unreachable */
    expect_implicit(ts,
                    "STICK AROUND @NO PROBLEMO\n"
                    "I'LL BE BACK 2\n"
                    "CHILL\n",
                    true, "W0502:10");
    /* a return before other statements ends the body */
    expect_implicit(ts,
                    "I'LL BE BACK 2\n"
                    "TALK TO THE HAND n\n",
                    false, "");
    /* void methods never get it */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY v\n"
                "TALK TO THE HAND 1\n"
                "HASTA LA VISTA, BABY\n",
                "");
}

/* ---- namespaces ----------------------------------------------------------------- */

static void test_namespaces(TestState *ts) {
    /* a variable and a method with the same name: W0205, and the legacy
     * call still finds the method (function-first lookup) */
    static const char SAME[] = "IT'S SHOWTIME\n"
                               "HEY CHRISTMAS TREE f\n"
                               "YOU SET US UP 3\n"
                               "GET YOUR ASS TO MARS f\n"
                               "DO IT NOW f f\n"
                               "TALK TO THE HAND f\n"
                               "YOU HAVE BEEN TERMINATED\n"
                               "LISTEN TO ME VERY CAREFULLY f\n"
                               "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE f\n"
                               "GIVE THESE PEOPLE AIR\n"
                               "I'LL BE BACK f\n"
                               "HASTA LA VISTA, BABY\n";
    Fixture fx;
    expect_both(ts, SAME, "W0205:2 W0205:9");
    fx_run(ts, &fx, DEF, SAME);
    CHECK_STR(ts, msg_of(&fx, DIAG_W0205), "`f` has the same name as a method");
    if (fx.sema_ok && vec_len(fx.m->decls) == 2 && vec_len(fx.m->decls[0]->func.body.stmts) >= 2) {
        const Stmt *call = fx.m->decls[0]->func.body.stmts[1];
        CHECK(ts, call->kind == STMT_CALL && call->call.call->kind == EXPR_CALL);
        if (call->kind == STMT_CALL && call->call.call->kind == EXPR_CALL) {
            const Expr *c = call->call.call;
            CHECK(ts, c->call.callee->sym && c->call.callee->sym->kind == SYM_FUNC);
            CHECK(ts, vec_len(c->call.args) == 1 && c->call.args[0]->sym && c->call.args[0]->sym->kind == SYM_VAR);
            CHECK(ts, call->call.target->sym && call->call.target->sym->kind == SYM_VAR);
        }
    }
    compiler_free(&fx.c);

    /* a legacy call naming only a variable */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE g\n"
                "YOU SET US UP 3\n"
                "DO IT NOW g\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0206:4");
    /* a method name used as a variable */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "TALK TO THE HAND m\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY m\n"
                "HASTA LA VISTA, BABY\n",
                "E0202:2");

    /* paren calls (default dialect only): value first */
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE r\n"
           "YOU SET US UP 0\n"
           "GET YOUR ASS TO MARS r\n"
           "DO IT NOW add(1, r)\n"
           "DO IT NOW add(100000, -100000)\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY add\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"
           "GIVE THESE PEOPLE AIR\n"
           "I'LL BE BACK a\n"
           "HASTA LA VISTA, BABY\n",
           "");
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE add\n"
           "YOU SET US UP 0\n"
           "DO IT NOW add(1, 2)\n"
           "DO IT NOW add 1 2\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY add\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"
           "HASTA LA VISTA, BABY\n",
           "W0205:2 E0208:4");
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE v\n"
           "YOU SET US UP 0\n"
           "DO IT NOW v()\n"
           "DO IT NOW nothing(1)\n"
           "DO IT NOW two(1)\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY two\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"
           "HASTA LA VISTA, BABY\n",
           "E0208:4 E0206:5 E0207:6");
}

/* C keywords and libc names are ordinary ArnoldC names */
static void test_c_names(TestState *ts) {
    static const char NAMES[] =
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE int\n"
                "YOU SET US UP 1\n"
                "HEY CHRISTMAS TREE double\n"
                "YOU SET US UP 2\n"
                "HEY CHRISTMAS TREE default\n"
                "YOU SET US UP 3\n"
                "HEY CHRISTMAS TREE exit\n"
                "YOU SET US UP 4\n"
                "GET TO THE CHOPPER int\n"
                "HERE IS MY INVITATION double\n"
                "GET UP default\n"
                "ENOUGH TALK\n"
                "GET YOUR ASS TO MARS exit\n"
                "DO IT NOW main int\n"
                "DO IT NOW printf exit\n"
                "TALK TO THE HAND exit\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY main\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE char\n"
                "GIVE THESE PEOPLE AIR\n"
                "I'LL BE BACK char\n"
                "HASTA LA VISTA, BABY\n"
                "LISTEN TO ME VERY CAREFULLY printf\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE return\n"
                "TALK TO THE HAND return\n"
                "HASTA LA VISTA, BABY\n";
    expect(ts, DEF, NAMES, "");
    /* t1: 1.x compiled IT'S SHOWTIME and a method `main` into one JVM
     * method main(String[]): a duplicate, E0203 */
    expect(ts, T1, NAMES, "E0203:19");
    {
        Fixture fx;
        fx_run(ts, &fx, T1, NAMES);
        CHECK_STR(ts, msg_of(&fx, DIAG_E0203), "DUPLICATE METHOD: main");
        compiler_free(&fx.c);
    }
}

/* ---- scoping: default block scopes vs t1 function-wide --------------------------- */

static const char BOTH_BRANCHES[] = "IT'S SHOWTIME\n"
                                    "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n"
                                    "HEY CHRISTMAS TREE x\n"
                                    "YOU SET US UP 1\n"
                                    "TALK TO THE HAND x\n"
                                    "BULLSHIT\n"
                                    "HEY CHRISTMAS TREE x\n"
                                    "YOU SET US UP 2\n"
                                    "TALK TO THE HAND x\n"
                                    "YOU HAVE NO RESPECT FOR LOGIC\n"
                                    "YOU HAVE BEEN TERMINATED\n";

static const char USE_AFTER_BLOCK[] = "IT'S SHOWTIME\n"
                                      "STICK AROUND @I LIED\n"
                                      "HEY CHRISTMAS TREE y\n"
                                      "YOU SET US UP 7\n"
                                      "CHILL\n"
                                      "TALK TO THE HAND y\n"
                                      "YOU HAVE BEEN TERMINATED\n";

static void test_scoping(TestState *ts) {
    Fixture fx;

    expect(ts, DEF, BOTH_BRANCHES, "");
    expect(ts, T1, BOTH_BRANCHES, "E0201:7");
    fx_run(ts, &fx, DEF, BOTH_BRANCHES);
    if (fx.sema_ok && vec_len(fx.m->decls) == 1) {
        const FuncDecl *f = &fx.m->decls[0]->func;
        CHECK(ts, vec_len(f->locals) == 2);
        if (vec_len(f->locals) == 2) {
            CHECK(ts, f->locals[0]->name == f->locals[1]->name);
            CHECK(ts, f->locals[0]->scope_id != f->locals[1]->scope_id);
            CHECK(ts, f->locals[0]->index == 0 && f->locals[1]->index == 1);
        }
        if (vec_len(f->body.stmts) == 1 && f->body.stmts[0]->kind == STMT_IF) {
            const Stmt *ifs = f->body.stmts[0];
            /* each TALK TO THE HAND x reads its own branch's x */
            const Stmt *p1 = ifs->if_.then_block.stmts[1], *p2 = ifs->if_.else_block.stmts[1];
            CHECK(ts, p1->print.args[0]->sym == f->locals[0] && p2->print.args[0]->sym == f->locals[1]);
            CHECK(ts, ifs->if_.then_block.scope_id == f->locals[0]->scope_id);
            CHECK(ts, ifs->if_.else_block.scope_id == f->locals[1]->scope_id);
        }
    }
    compiler_free(&fx.c);
    fx_run(ts, &fx, T1, BOTH_BRANCHES);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0201), "DUPLICATE VARIABLE: x");
    compiler_free(&fx.c);

    /* use after the declaring block: error by default, resolves under t1 */
    expect(ts, DEF, USE_AFTER_BLOCK, "E0202:6");
    /* (t1: y is unset after the loop, the 1.x JVM rejected the read: W0506) */
    expect(ts, T1, USE_AFTER_BLOCK, "W0506:6");
    fx_run(ts, &fx, T1, USE_AFTER_BLOCK);
    if (fx.sema_ok && vec_len(fx.m->decls[0]->func.locals) == 1) {
        const Symbol *y = fx.m->decls[0]->func.locals[0];
        CHECK(ts, y->read_outside_block);
    }
    compiler_free(&fx.c);
    /* reads inside the declaring block are not flagged */
    fx_run(ts, &fx, T1, FULL);
    if (fx.sema_ok) {
        size_t i;
        for (i = 0; i < vec_len(fx.m->decls[0]->func.locals); i++)
            CHECK(ts, !fx.m->decls[0]->func.locals[i]->read_outside_block);
    }
    compiler_free(&fx.c);
    /* a branch reading the other branch's variable (t1) */
    fx_run(ts, &fx, T1,
           "IT'S SHOWTIME\n"
           "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n"
           "HEY CHRISTMAS TREE x\n"
           "YOU SET US UP 1\n"
           "BULLSHIT\n"
           "TALK TO THE HAND x\n"
           "YOU HAVE NO RESPECT FOR LOGIC\n"
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "W0506:2");
    if (fx.sema_ok && vec_len(fx.m->decls[0]->func.locals) == 1)
        CHECK(ts, fx.m->decls[0]->func.locals[0]->read_outside_block);
    compiler_free(&fx.c);

    /* an assignment after the block also resolves under t1 */
    expect(ts, T1,
           "IT'S SHOWTIME\n"
           "BECAUSE I'M GOING TO SAY PLEASE 1\n"
           "HEY CHRISTMAS TREE z\n"
           "YOU SET US UP 1\n"
           "YOU HAVE NO RESPECT FOR LOGIC\n"
           "GET TO THE CHOPPER z\n"
           "HERE IS MY INVITATION 2\n"
           "ENOUGH TALK\n"
           "YOU HAVE BEEN TERMINATED\n",
           "W0506:2");

    /* redeclaring an enclosing block's variable: shadowing with W0209 by
     * default (decision (b)), E0201 under t1 (one scope per method) */
    {
        static const char SHADOW[] = "IT'S SHOWTIME\n"
                                     "HEY CHRISTMAS TREE x\n"
                                     "YOU SET US UP 1\n"
                                     "STICK AROUND x\n"
                                     "HEY CHRISTMAS TREE x\n"
                                     "YOU SET US UP 2\n"
                                     "CHILL\n"
                                     "YOU HAVE BEEN TERMINATED\n";
        expect(ts, DEF, SHADOW, "W0209:5");
        expect(ts, T1, SHADOW, "E0201:5");
        fx_run(ts, &fx, DEF, SHADOW);
        CHECK_STR(ts, msg_of(&fx, DIAG_W0209), "`x` shadows a variable of an enclosing block");
        CHECK(ts, fx.sema_ok && vec_len(fx.m->decls[0]->func.locals) == 2);
        compiler_free(&fx.c);
    }
    /* a nested block sees enclosing variables in both dialects */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE x\n"
                "STICK AROUND x\n"
                "GET TO THE CHOPPER x\n"
                "HERE IS MY INVITATION x\n"
                "GET DOWN 1\n"
                "ENOUGH TALK\n"
                "CHILL\n"
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "YOU HAVE BEEN TERMINATED\n",
                "");
    /* sequential sibling loops may reuse a name by default */
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "STICK AROUND @I LIED\n"
           "HEY CHRISTMAS TREE i\n"
           "YOU SET US UP 1\n"
           "CHILL\n"
           "STICK AROUND @I LIED\n"
           "HEY CHRISTMAS TREE i\n"
           "YOU SET US UP 2\n"
           "CHILL\n"
           "YOU HAVE BEEN TERMINATED\n",
           "");
}

/* ---- literals -------------------------------------------------------------------- */

static const char LITERALS[] = "IT'S SHOWTIME\n"
                               "HEY CHRISTMAS TREE a\n"
                               "YOU SET US UP 100000\n"          /* 3: W0005, t1 -31072 */
                               "HEY CHRISTMAS TREE b\n"
                               "YOU SET US UP -2147483648\n"     /* 5: exempt */
                               "HEY CHRISTMAS TREE c\n"
                               "YOU SET US UP 32767\n"           /* 7 */
                               "HEY CHRISTMAS TREE d\n"
                               "YOU SET US UP -32768\n"          /* 9 */
                               "HEY CHRISTMAS TREE e\n"
                               "YOU SET US UP -32769\n"          /* 11: W0005, t1 32767 */
                               "HEY CHRISTMAS TREE f\n"
                               "YOU SET US UP 32768\n"           /* 13: W0005, t1 -32768 */
                               "HEY CHRISTMAS TREE g\n"
                               "YOU SET US UP 2147483647\n"      /* 15: W0005, t1 -1 */
                               "HEY CHRISTMAS TREE h\n"
                               "YOU SET US UP 65536\n"           /* 17: W0005, t1 0 */
                               "TALK TO THE HAND 40000\n"        /* 18: W0005, t1 -25536 */
                               "GET TO THE CHOPPER a\n"
                               "HERE IS MY INVITATION 70000\n"   /* 20: W0005 */
                               "GET UP -70000\n"                 /* 21: W0005 */
                               "ENOUGH TALK\n"
                               "BECAUSE I'M GOING TO SAY PLEASE 99999\n" /* 23 */
                               "YOU HAVE NO RESPECT FOR LOGIC\n"
                               "DO IT NOW k 123456\n"            /* 25 */
                               "YOU HAVE BEEN TERMINATED\n"
                               "LISTEN TO ME VERY CAREFULLY k\n"
                               "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                               "GIVE THESE PEOPLE AIR\n"
                               "I'LL BE BACK 50000\n"            /* 30 */
                               "HASTA LA VISTA, BABY\n";

static int64_t decl_init(const Fixture *fx, size_t i) {
    const Stmt *st = fx->m->decls[0]->func.body.stmts[i];
    return st->decl.init->int_lit.value;
}

static void test_literals(TestState *ts) {
    Fixture fx;
    expect(ts, DEF, LITERALS, "W0005:3 W0005:11 W0005:13 W0005:15 W0005:17 W0005:18 W0005:20 W0005:21 W0005:23 W0005:25 W0005:30");
    expect(ts, T1, LITERALS, "");

    fx_run(ts, &fx, DEF, LITERALS);
    CHECK_STR(ts, msg_of(&fx, DIAG_W0005),
              "integer literal 100000 does not fit in 16 bits: ArnoldC 1.x (and --std=t1) uses -31072 here");
    if (vec_len(fx.m->decls) == 2 && vec_len(fx.m->decls[0]->func.body.stmts) >= 8) {
        CHECK(ts, decl_init(&fx, 0) == 100000);
        CHECK(ts, decl_init(&fx, 1) == -2147483647LL - 1);
        CHECK(ts, decl_init(&fx, 4) == -32769);
        CHECK(ts, decl_init(&fx, 6) == 2147483647);
    }
    compiler_free(&fx.c);

    fx_run(ts, &fx, T1, LITERALS);
    if (vec_len(fx.m->decls) == 2 && vec_len(fx.m->decls[0]->func.body.stmts) >= 12) {
        const Stmt *const *body = (const Stmt *const *)fx.m->decls[0]->func.body.stmts;
        CHECK(ts, decl_init(&fx, 0) == -31072);
        CHECK(ts, decl_init(&fx, 1) == -2147483647LL - 1); /* not 0 */
        CHECK(ts, decl_init(&fx, 2) == 32767);
        CHECK(ts, decl_init(&fx, 3) == -32768);
        CHECK(ts, decl_init(&fx, 4) == 32767);
        CHECK(ts, decl_init(&fx, 5) == -32768);
        CHECK(ts, decl_init(&fx, 6) == -1);
        CHECK(ts, decl_init(&fx, 7) == 0);
        CHECK(ts, body[8]->print.args[0]->int_lit.value == -25536);
        CHECK(ts, body[9]->assign.value->chain.init->int_lit.value == 4464);       /* 70000 & 0xFFFF */
        CHECK(ts, body[9]->assign.value->chain.steps[0].operand->int_lit.value == -4464);
        /* (conditions are converted to bool: sema.h S4) */
        CHECK(ts, body[10]->if_.cond->kind == EXPR_CONV &&
                      body[10]->if_.cond->conv.operand->int_lit.value == -31073);         /* 99999 */
        CHECK(ts, body[11]->call.call->call.args[0]->int_lit.value == -7616);      /* 123456 */
        CHECK(ts, fx.m->decls[1]->func.body.stmts[0]->ret.value->int_lit.value == -15536);
    }
    compiler_free(&fx.c);

    /* -Wno-legacy-literal-range silences it; -Werror makes it fatal */
    {
        static const char *NO[] = {"no-legacy-literal-range"};
        static const char *WERR[] = {"error"};
        static const char SRC[] = "IT'S SHOWTIME\nTALK TO THE HAND 100000\nYOU HAVE BEEN TERMINATED\n";
        fx_run_opts(ts, &fx, DEF, SRC, NO, 1);
        CHECK_STR(ts, codes(&fx), "");
        CHECK(ts, fx.sema_ok);
        compiler_free(&fx.c);
        fx_run_opts(ts, &fx, DEF, SRC, WERR, 1);
        CHECK_STR(ts, codes(&fx), "W0005:2");
        CHECK(ts, !fx.sema_ok);
        compiler_free(&fx.c);
    }
}

/* ---- read-int, declarations without initialiser ----------------------------------- */

static void test_read_int(TestState *ts) {
    static const char ASK[] = "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n";
    char buf[1024];
    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\n"
             "HEY CHRISTMAS TREE n\n"
             "YOU SET US UP 0\n"
             "GET YOUR ASS TO MARS n\n"
             "DO IT NOW\n%s"
             "DO IT NOW\n%s" /* no target: read and discard */
             "GET YOUR ASS TO MARS missing\n"
             "DO IT NOW\n%s" /* line 9 */
             "YOU HAVE BEEN TERMINATED\n",
             ASK, ASK, ASK);
    /* t1: the read without a target (line 7) is E0109, as 1.x rejected it */
    expect(ts, DEF, buf, "E0202:9");
    expect(ts, T1, buf, "E0109:7 E0202:9");
}

static void test_decl_without_init(TestState *ts) {
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE z\n"
           "TALK TO THE HAND z\n"
           "YOU HAVE BEEN TERMINATED\n",
           "");
}

/* ---- program-level -------------------------------------------------------------- */

static void test_missing_main(TestState *ts) {
    expect_both(ts,
                "LISTEN TO ME VERY CAREFULLY f\n"
                "HASTA LA VISTA, BABY\n",
                "W0504:1");
}

static void test_many_errors(TestState *ts) {
    /* recovery: every error in the program is reported, in source order */
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "TALK TO THE HAND a\n"                 /* 2 E0202 */
           "HEY CHRISTMAS TREE b\n"
           "YOU SET US UP 1\n"
           "HEY CHRISTMAS TREE b\n"               /* 5 E0201 */
           "YOU SET US UP 2\n"
           "DO IT NOW nothing c\n"                /* 7 E0206 + E0202 */
           "GET YOUR ASS TO MARS b\n"
           "DO IT NOW v 1 2\n"                    /* 9 E0207 */
           "I'LL BE BACK b\n"                     /* 10 E0503 */
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY v\n"
           "GIVE THESE PEOPLE AIR\n"
           "HASTA LA VISTA, BABY\n"               /* 14 W0502 */
           "LISTEN TO ME VERY CAREFULLY w\n"
           "HASTA LA VISTA, BABY\n",
           "E0202:2 E0201:5 E0206:7 E0202:7 E0207:9 E0503:10 W0502:14");
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "GET YOUR ASS TO MARS q\n"             /* 2 */
           "DO IT NOW w\n"                        /* E0202 at target, E0301 at target */
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY w\n"
           "HASTA LA VISTA, BABY\n",
           "E0202:2 E0301:2");
}

/* W0001: one per legacy call, reported by the parser; sema adds the
 * `f(a, b)` fix-it only when the parenthesised form would call the same
 * method (it looks the callee up lexically, so a variable of that name
 * would make the fix-it E0208), and never under --std=t1. */
static const Diagnostic *first_diag(Fixture *fx, DiagCode code) {
    size_t i;
    for (i = 0; i < vec_len(fx->c.diag.diags); i++)
        if (fx->c.diag.diags[i]->code == code) return fx->c.diag.diags[i];
    return NULL;
}

static void test_resplit_fixit(TestState *ts) {
    static const char METHOD[] = "LISTEN TO ME VERY CAREFULLY f\n"
                                 "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
                                 "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"
                                 "HASTA LA VISTA, BABY\n";
    char buf[1024];
    Fixture fx;
    const Diagnostic *d;
    size_t i;

    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\nHEY CHRISTMAS TREE GET\nYOU SET US UP 1\nHEY CHRISTMAS TREE UP\nYOU SET US UP 2\n"
             "DO IT NOW f GET UP\nYOU HAVE BEEN TERMINATED\n%s",
             METHOD);
    fx_run(ts, &fx, DEF, buf);
    CHECK(ts, fx.sema_ok);
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL);
    if (d) {
        CHECK(ts, vec_len(d->fixits) == 1);
        if (vec_len(d->fixits) == 1) CHECK_STR(ts, d->fixits[0].replacement, "f(GET, UP)");
    }
    compiler_free(&fx.c);

    /* a variable named like the callee: no fix-it, a note says why */
    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\nHEY CHRISTMAS TREE f\nYOU SET US UP 0\nHEY CHRISTMAS TREE GET\nYOU SET US UP 1\n"
             "HEY CHRISTMAS TREE UP\nYOU SET US UP 2\nDO IT NOW f GET UP\nYOU HAVE BEEN TERMINATED\n%s",
             METHOD);
    fx_run(ts, &fx, DEF, buf);
    CHECK(ts, fx.sema_ok);
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL);
    if (d) {
        bool noted = false;
        CHECK(ts, vec_len(d->fixits) == 0);
        for (i = 0; i < vec_len(d->notes); i++)
            if (strstr(d->notes[i].msg, "no `DO IT NOW f(...)` fix-it")) noted = true;
        CHECK(ts, noted);
    }
    compiler_free(&fx.c);

    /* a re-split callee shadowed by a variable: DO IT NOW GET UP x */
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\nHEY CHRISTMAS TREE GET\nYOU SET US UP 0\nHEY CHRISTMAS TREE UP\nYOU SET US UP 0\n"
           "HEY CHRISTMAS TREE x\nYOU SET US UP 0\nDO IT NOW GET UP x\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY GET\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\nHASTA LA VISTA, BABY\n");
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL && vec_len(d->fixits) == 0);
    compiler_free(&fx.c);
    /* ... and without the variable GET the fix-it is GET(UP, x) */
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\nHEY CHRISTMAS TREE UP\nYOU SET US UP 0\n"
           "HEY CHRISTMAS TREE x\nYOU SET US UP 0\nDO IT NOW GET UP x\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY GET\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\nHASTA LA VISTA, BABY\n");
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL && vec_len(d->fixits) == 1);
    if (d && vec_len(d->fixits) == 1) CHECK_STR(ts, d->fixits[0].replacement, "GET(UP, x)");
    compiler_free(&fx.c);

    /* --std=t1: no parenthesised calls, so no fix-it */
    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\nHEY CHRISTMAS TREE GET\nYOU SET US UP 1\nHEY CHRISTMAS TREE UP\nYOU SET US UP 2\n"
             "DO IT NOW f GET UP\nYOU HAVE BEEN TERMINATED\n%s",
             METHOD);
    fx_run(ts, &fx, T1, buf);
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL && vec_len(d->fixits) == 0);
    compiler_free(&fx.c);
}

/* --std=t1 reproduces the 1.x class-load verdict (flow.c): the JVM
 * verifier against 1.x's hand-written stack-map frames, ASM's same-offset
 * frames, and the JVM signature main(String[]) of every `main`. */
static void expect_load(TestState *ts, const char *text, bool fails, unsigned line) {
    Fixture fx;
    fx_run(ts, &fx, T1, text);
    CHECK(ts, fx.sema_ok);
    if ((fx.m && fx.m->load_failure != NULL) != fails) {
        fprintf(stderr, "[t1] load failure %s expected for:\n%s%s\n", fails ? "" : "NOT", text,
                fx.m && fx.m->load_failure ? fx.m->load_failure : "(none)");
    }
    CHECK(ts, fx.m && (fx.m->load_failure != NULL) == fails);
    if (fails && fx.m && fx.m->load_failure) {
        CHECK(ts, source_line_col(fx.src, fx.m->load_failure_span.lo).line == line);
        CHECK(ts, msg_of(&fx, DIAG_W0506) != NULL);
    } else {
        CHECK(ts, msg_of(&fx, DIAG_W0506) == NULL);
    }
    compiler_free(&fx.c);
    /* the default dialect never predicts a load failure */
    fx_run(ts, &fx, DEF, text);
    CHECK(ts, fx.m && fx.m->load_failure == NULL && msg_of(&fx, DIAG_W0506) == NULL);
    compiler_free(&fx.c);
}

static void test_legacy_load(TestState *ts) {
    /* a declaration in a then-branch is listed by the frame at the branch's
     * end, which the IFEQ reaches with it unset: rejected even if unused */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nHEY CHRISTMAS TREE x\nYOU SET US UP 2\n"
                "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n",
                true, 4);
    /* an else-branch declaration that nothing lists later is fine (the
     * legacy fibonacci test does this) ... */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nBULLSHIT\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 2\nTALK TO THE HAND x\n"
                "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n",
                false, 0);
    /* ... but reading it after the if, or any later frame, is not */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nBULLSHIT\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 2\n"
                "YOU HAVE NO RESPECT FOR LOGIC\nTALK TO THE HAND x\nYOU HAVE BEEN TERMINATED\n",
                true, 10);
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nBULLSHIT\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 2\n"
                "YOU HAVE NO RESPECT FOR LOGIC\nGET TO THE CHOPPER a\nHERE IS MY INVITATION a\n"
                "YOU ARE NOT YOU YOU ARE ME 1\nENOUGH TALK\nYOU HAVE BEEN TERMINATED\n",
                true, 12);
    /* a while-body declaration: fine while nothing after the loop lists or
     * reads it; a later if lists it */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "STICK AROUND a\nHEY CHRISTMAS TREE x\nYOU SET US UP 2\nGET TO THE CHOPPER a\n"
                "HERE IS MY INVITATION 0\nENOUGH TALK\nCHILL\nTALK TO THE HAND a\nYOU HAVE BEEN TERMINATED\n",
                false, 0);
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "STICK AROUND a\nHEY CHRISTMAS TREE x\nYOU SET US UP 2\nGET TO THE CHOPPER a\n"
                "HERE IS MY INVITATION 0\nENOUGH TALK\nCHILL\nTALK TO THE HAND a\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nYOU HAVE NO RESPECT FOR LOGIC\n"
                "YOU HAVE BEEN TERMINATED\n",
                true, 12);
    /* ... and a comparison in the body after the declaration makes the
     * loop's end frame list it */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "STICK AROUND a\nHEY CHRISTMAS TREE x\nYOU SET US UP 2\nGET TO THE CHOPPER a\n"
                "HERE IS MY INVITATION x\nYOU ARE NOT YOU YOU ARE ME 3\nENOUGH TALK\nCHILL\n"
                "YOU HAVE BEEN TERMINATED\n",
                true, 4);
    /* STICK AROUND right after the end of a block: two frames at one offset
     * (ASM 3.3.1 threw), also first in an else branch */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 0\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nYOU HAVE NO RESPECT FOR LOGIC\n"
                "STICK AROUND a\nCHILL\nYOU HAVE BEEN TERMINATED\n",
                true, 7);
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 0\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nBULLSHIT\n"
                "STICK AROUND a\nCHILL\nYOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n",
                true, 7);
    /* a return in the first if of a method with locals: the F_SAME frame
     * after it repeats the method's initial frame (params only) */
    expect_load(ts,
                "IT'S SHOWTIME\nDO IT NOW m 1\nYOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY m\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE p\nI'LL BE BACK\nYOU HAVE NO RESPECT FOR LOGIC\n"
                "HASTA LA VISTA, BABY\n",
                true, 8);
    /* ... unless a frame after the declarations anchors it */
    expect_load(ts,
                "IT'S SHOWTIME\nDO IT NOW m 1\nYOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY m\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 1\nGET TO THE CHOPPER x\nHERE IS MY INVITATION p\n"
                "LET OFF SOME STEAM BENNET 0\nENOUGH TALK\n"
                "BECAUSE I'M GOING TO SAY PLEASE x\nI'LL BE BACK\nYOU HAVE NO RESPECT FOR LOGIC\n"
                "HASTA LA VISTA, BABY\n",
                false, 0);
    /* every local declared up front: loops, ifs, comparisons, recursion */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE i\nYOU SET US UP 3\nHEY CHRISTMAS TREE r\nYOU SET US UP 0\n"
                "STICK AROUND i\nGET TO THE CHOPPER i\nHERE IS MY INVITATION i\nGET DOWN 1\nENOUGH TALK\n"
                "GET YOUR ASS TO MARS r\nDO IT NOW f i\nBECAUSE I'M GOING TO SAY PLEASE r\nTALK TO THE HAND r\n"
                "BULLSHIT\nTALK TO THE HAND i\nYOU HAVE NO RESPECT FOR LOGIC\nCHILL\nYOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY f\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE n\n"
                "GIVE THESE PEOPLE AIR\nHEY CHRISTMAS TREE t\nYOU SET US UP 0\nGET TO THE CHOPPER t\n"
                "HERE IS MY INVITATION n\nLET OFF SOME STEAM BENNET 1\nKNOCK KNOCK n\nCONSIDER THAT A DIVORCE 0\n"
                "ENOUGH TALK\nI'LL BE BACK t\nHASTA LA VISTA, BABY\n",
                false, 0);
    /* a method the program never calls is verified too (the whole class) */
    expect_load(ts,
                "IT'S SHOWTIME\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY unused\nSTICK AROUND @I LIED\nHEY CHRISTMAS TREE y\n"
                "YOU SET US UP 1\nCHILL\nTALK TO THE HAND y\nHASTA LA VISTA, BABY\n",
                true, 9);
}

/* No IT'S SHOWTIME: a void method `main` is the entry point (W0505, both
 * dialects, as 1.x's main(String[])); otherwise W0504, and under t1 the
 * program exits 1 (Main method not found / VerifyError). */
static void test_legacy_entry(TestState *ts) {
    Fixture fx;
    static const char VOID_MAIN[] = "LISTEN TO ME VERY CAREFULLY helper\nHASTA LA VISTA, BABY\n"
                                    "LISTEN TO ME VERY CAREFULLY main\nTALK TO THE HAND 1\nHASTA LA VISTA, BABY\n";
    static const char INT_MAIN[] = "LISTEN TO ME VERY CAREFULLY main\nGIVE THESE PEOPLE AIR\nI'LL BE BACK 1\n"
                                   "HASTA LA VISTA, BABY\n";
    static const char CALLS_MAIN[] = "LISTEN TO ME VERY CAREFULLY main\nDO IT NOW helper\nHASTA LA VISTA, BABY\n"
                                     "LISTEN TO ME VERY CAREFULLY helper\nDO IT NOW main\nHASTA LA VISTA, BABY\n";
    expect(ts, DEF, VOID_MAIN, "W0505:3");
    expect(ts, T1, VOID_MAIN, "W0505:3");
    fx_run(ts, &fx, DEF, VOID_MAIN);
    CHECK(ts, fx.m->legacy_entry == fx.m->decls[1] && fx.m->main == NULL && fx.m->load_failure == NULL);
    compiler_free(&fx.c);
    fx_run(ts, &fx, T1, VOID_MAIN);
    CHECK(ts, fx.m->legacy_entry == fx.m->decls[1] && fx.m->load_failure == NULL);
    compiler_free(&fx.c);

    expect(ts, DEF, INT_MAIN, "W0504:1");
    expect(ts, T1, INT_MAIN, "W0504:1");
    fx_run(ts, &fx, T1, INT_MAIN);
    CHECK(ts, fx.m->legacy_entry == NULL && fx.m->load_failure != NULL);
    compiler_free(&fx.c);
    fx_run(ts, &fx, DEF, INT_MAIN);
    CHECK(ts, fx.m->legacy_entry == NULL && fx.m->load_failure == NULL);
    compiler_free(&fx.c);

    /* no main at all: nothing happens by default, exit 1 under t1 */
    fx_run(ts, &fx, T1, "LISTEN TO ME VERY CAREFULLY f\nHASTA LA VISTA, BABY\n");
    CHECK(ts, fx.m->load_failure && strstr(fx.m->load_failure, "Main method not found"));
    compiler_free(&fx.c);

    /* calling `main` was a VerifyError (its JVM signature takes a String[]) */
    expect(ts, DEF, CALLS_MAIN, "W0505:1");
    expect(ts, T1, CALLS_MAIN, "W0505:1 W0506:5");
}


/* ---- M2: typed declarations, untyped constants, operators ---------------------------- */

#define MAIN(body) "IT'S SHOWTIME\n" body "YOU HAVE BEEN TERMINATED\n"

/* Statement i of main's body (NULL when absent). */
static const Stmt *main_stmt(const Fixture *fx, size_t i) {
    const Decl *d = fx->m && vec_len(fx->m->decls) ? fx->m->decls[0] : NULL;
    if (!d || i >= vec_len(d->func.body.stmts)) return NULL;
    return d->func.body.stmts[i];
}

static const Type *decl_type(const Fixture *fx, size_t i) {
    const Stmt *st = main_stmt(fx, i);
    return st && st->kind == STMT_DECL && st->decl.sym ? st->decl.sym->type : NULL;
}

static const char *decl_type_name(const Fixture *fx, size_t i) { return type_name(decl_type(fx, i)); }

static void test_m2_decls(TestState *ts) {
    Fixture fx;
    static const char OK[] = MAIN("HEY CHRISTMAS TREE a: i64 YOU SET US UP 5\n"           /* 0 */
                                  "HEY CHRISTMAS TREE d YOU SET US UP a\n"                 /* 1 i64 */
                                  "HEY CHRISTMAS TREE e YOU SET US UP 7\n"                 /* 2 int */
                                  "HEY CHRISTMAS TREE f YOU SET US UP @NO PROBLEMO\n"      /* 3 int */
                                  "HEY CHRISTMAS TREE g YOU SET US UP 1 LET OFF SOME STEAM BENNET 0\n" /* 4 bool */
                                  "HEY CHRISTMAS TREE h: bool\n"                           /* 5 */
                                  "HEY CHRISTMAS TREE i: MILK IS FOR BABIES YOU SET US UP -128\n" /* 6 i8 */
                                  "HEY CHRISTMAS TREE j: YOU'RE ONE UGLY MOTHERFUCKER\n"   /* 7 i32 */
                                  "HEY CHRISTMAS TREE k: BIG MISTAKE YOU SET US UP e\n"    /* 8 i64 */
                                  "HEY CHRISTMAS TREE l: TRUE LIES YOU SET US UP @I LIED\n" /* 9 bool */
                                  "HEY CHRISTMAS TREE m: int\n"                            /* 10 i32 */
                                  "HEY CHRISTMAS TREE n\n"                                 /* 11 int */
                                  "HEY CHRISTMAS TREE o: u8 YOU SET US UP 200 GET UP 100\n" /* 12 W0311, 44 */
                                  "HEY CHRISTMAS TREE p: u8 YOU SET US UP 'A'\n"           /* 13 */
                                  "HEY CHRISTMAS TREE q: i16 YOU SET US UP 'A'\n"          /* 14 */
                                  "HEY CHRISTMAS TREE r: u8 YOU SET US UP 0xFF\n"          /* 15 */
                                  "HEY CHRISTMAS TREE s: usize YOU SET US UP 0b1010\n"     /* 16 */
                                  "HEY CHRISTMAS TREE t YOU SET US UP i\n"                 /* 17 i8 */
                                  "HEY CHRISTMAS TREE u: i64\n"                            /* 18 legacy two-line, typed */
                                  "YOU SET US UP 100000\n"                                 /* 19: no W0005 (not int) */
                                  "HEY CHRISTMAS TREE v YOU SET US UP 100000\n");          /* 20: same line, no W0005 */
    expect(ts, DEF, OK, "W0311:14");
    fx_run(ts, &fx, DEF, OK);
    CHECK_STR(ts, decl_type_name(&fx, 0), "i64");
    CHECK_STR(ts, decl_type_name(&fx, 1), "i64");
    CHECK_STR(ts, decl_type_name(&fx, 2), "i32");
    CHECK_STR(ts, decl_type_name(&fx, 3), "i32");
    CHECK_STR(ts, decl_type_name(&fx, 4), "bool");
    CHECK_STR(ts, decl_type_name(&fx, 5), "bool");
    CHECK_STR(ts, decl_type_name(&fx, 6), "i8");
    CHECK_STR(ts, decl_type_name(&fx, 7), "i32");
    CHECK_STR(ts, decl_type_name(&fx, 8), "i64");
    CHECK_STR(ts, decl_type_name(&fx, 9), "bool");
    CHECK_STR(ts, decl_type_name(&fx, 10), "i32");
    CHECK_STR(ts, decl_type_name(&fx, 11), "i32");
    CHECK_STR(ts, decl_type_name(&fx, 12), "u8");
    CHECK_STR(ts, decl_type_name(&fx, 17), "i8");
    if (main_stmt(&fx, 12) && main_stmt(&fx, 12)->decl.init) {
        const Expr *init = main_stmt(&fx, 12)->decl.init;
        CHECK(ts, init->cv.known && init->cv.bits == 44 && init->kind == EXPR_BINARY);
        CHECK(ts, init->binary.lhs->type == init->type && init->binary.rhs->type == init->type);
    }
    if (main_stmt(&fx, 8) && main_stmt(&fx, 8)->decl.init) /* int -> i64 is an explicit conversion */
        CHECK(ts, main_stmt(&fx, 8)->decl.init->kind == EXPR_CONV);
    if (main_stmt(&fx, 14) && main_stmt(&fx, 14)->decl.init) /* 'A' is u8, widened */
        CHECK(ts, main_stmt(&fx, 14)->decl.init->kind == EXPR_CONV &&
                      main_stmt(&fx, 14)->decl.init->cv.known && main_stmt(&fx, 14)->decl.init->cv.bits == 65);
    if (main_stmt(&fx, 6) && main_stmt(&fx, 6)->decl.init)
        CHECK(ts, main_stmt(&fx, 6)->decl.init->cv.bits == (uint64_t)-128);
    compiler_free(&fx.c);

    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE b: u8 YOU SET US UP 300\n"           /* 2 E0310 */
                "HEY CHRISTMAS TREE j: i8 YOU SET US UP -129\n"          /* 3 E0310 */
                "HEY CHRISTMAS TREE k: u8 YOU SET US UP 300 GET DOWN 100\n" /* 4 E0310 (the leaf) */
                "HEY CHRISTMAS TREE l: wat\n"                            /* 5 E0305 */
                "HEY CHRISTMAS TREE m YOU SET US UP 3000000000\n"        /* 6 E0310 (int) */
                "HEY CHRISTMAS TREE n: i8 YOU SET US UP 'A'\n"           /* 7 E0302 (u8 -> i8) */
                "HEY CHRISTMAS TREE o: u8 YOU SET US UP -1\n"            /* 8 E0310 */
                "HEY CHRISTMAS TREE p: bool YOU SET US UP 1\n"           /* 9 E0302 */
                "HEY CHRISTMAS TREE q: i8 YOU SET US UP 0xFF\n"          /* 10 E0310 */
                "HEY CHRISTMAS TREE r YOU SET US UP \"s\"\n"             /* 11 E0302 */
                "HEY CHRISTMAS TREE s: i32 YOU SET US UP l\n"),          /* 12 (l is poison: silent) */
           "E0310:2 E0310:3 E0310:4 E0305:5 E0310:6 E0302:7 E0310:8 E0302:9 E0310:10 E0302:11");
    fx_run(ts, &fx, DEF, MAIN("HEY CHRISTMAS TREE b: u8 YOU SET US UP 300\nHEY CHRISTMAS TREE l: i3\n"));
    CHECK_STR(ts, msg_of(&fx, DIAG_E0310), "integer constant 300 does not fit in `u8`");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0305), "unknown type `i3`");
    compiler_free(&fx.c);
}

/* E0310 at every width boundary: max and min fit, max+1 and min-1 do not. */
static void test_m2_boundaries(TestState *ts) {
    static const struct {
        const char *t, *min, *max, *below, *above;
    } B[] = {
        {"i8", "-128", "127", "-129", "128"},
        {"i16", "-32768", "32767", "-32769", "32768"},
        {"i32", "-2147483648", "2147483647", "-2147483649", "2147483648"},
        {"i64", "-9223372036854775808", "9223372036854775807", "-9223372036854775809", "9223372036854775808"},
        {"isize", "-9223372036854775808", "9223372036854775807", "-9223372036854775809", "9223372036854775808"},
        {"u8", "0", "255", "-1", "256"},
        {"u16", "0", "65535", "-1", "65536"},
        {"u32", "0", "4294967295", "-1", "4294967296"},
        {"u64", "0", "18446744073709551615", "-1", NULL},
        {"usize", "0", "18446744073709551615", "-1", NULL},
    };
    size_t i;
    char buf[512];
    for (i = 0; i < sizeof B / sizeof B[0]; i++) {
        snprintf(buf, sizeof buf,
                 "IT'S SHOWTIME\nHEY CHRISTMAS TREE a: %s YOU SET US UP %s\nHEY CHRISTMAS TREE b: %s YOU SET US UP %s\n"
                 "HEY CHRISTMAS TREE c: %s YOU SET US UP %s\n%s%s%s%s%sYOU HAVE BEEN TERMINATED\n",
                 B[i].t, B[i].min, B[i].t, B[i].max, B[i].t, B[i].below, B[i].above ? "HEY CHRISTMAS TREE d: " : "",
                 B[i].above ? B[i].t : "", B[i].above ? " YOU SET US UP " : "", B[i].above ? B[i].above : "",
                 B[i].above ? "\n" : "");
        expect(ts, DEF, buf, B[i].above ? "E0310:4 E0310:5" : "E0310:4");
        /* as the operand of a binary operator whose other operand is typed */
        snprintf(buf, sizeof buf,
                 "IT'S SHOWTIME\nHEY CHRISTMAS TREE x: %s\nHEY CHRISTMAS TREE y: %s YOU SET US UP x GET UP %s\n"
                 "HEY CHRISTMAS TREE z: %s YOU SET US UP x GET UP %s\nYOU HAVE BEEN TERMINATED\n",
                 B[i].t, B[i].t, B[i].max, B[i].t, B[i].below);
        expect(ts, DEF, buf, "E0310:4");
    }
    /* bool targets and untyped bools */
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE a: bool YOU SET US UP @NO PROBLEMO\n"
                "HEY CHRISTMAS TREE b: u8 YOU SET US UP @NO PROBLEMO\n"
                "HEY CHRISTMAS TREE c: i64 YOU SET US UP @I LIED GET UP 1\n"),
           "");
}

static void test_m2_operators(TestState *ts) {
    Fixture fx;
    static const char DECLS[] = "HEY CHRISTMAS TREE a: i32 YOU SET US UP 1\n" /* 2 */
                                "HEY CHRISTMAS TREE u: u32 YOU SET US UP 1\n" /* 3 */
                                "HEY CHRISTMAS TREE b: u8 YOU SET US UP 1\n"  /* 4 */
                                "HEY CHRISTMAS TREE w: u64 YOU SET US UP 1\n" /* 5 */
                                "HEY CHRISTMAS TREE f: bool\n"                /* 6 */
                                "HEY CHRISTMAS TREE n: i8 YOU SET US UP 1\n"; /* 7 */
    char buf[2048];
#define OPS(lines, want)                                                                                   \
    do {                                                                                                   \
        snprintf(buf, sizeof buf, "IT'S SHOWTIME\n%s%sYOU HAVE BEEN TERMINATED\n", DECLS, lines);           \
        expect(ts, DEF, buf, want);                                                                        \
    } while (0)
    OPS("HEY CHRISTMAS TREE r1 YOU SET US UP a GET UP b\n"                 /* 8 i32 */
        "HEY CHRISTMAS TREE r2 YOU SET US UP n GET UP n\n"                 /* 9 i8 (no promotion) */
        "HEY CHRISTMAS TREE r3 YOU SET US UP a YOU HIT LIKE A VEGETARIAN b\n" /* 10 bool */
        "HEY CHRISTMAS TREE r4 YOU SET US UP a KNOCK KNOCK b\n"           /* 11 bool */
        "HEY CHRISTMAS TREE r5 YOU SET US UP NOT TO BE a\n"               /* 12 bool */
        "HEY CHRISTMAS TREE r6 YOU SET US UP b WHAT A HOTHEAD a\n"        /* 13 u8 */
        "HEY CHRISTMAS TREE r7 YOU SET US UP TONIGHT HELL FREEZES OVER w\n" /* 14 u64 */
        "HEY CHRISTMAS TREE r8 YOU SET US UP f YOU ARE NOT YOU YOU ARE ME @NO PROBLEMO\n" /* 15 bool */
        "HEY CHRISTMAS TREE r9 YOU SET US UP f THEY WERE ALL BAD f\n"     /* 16 bool */
        "HEY CHRISTMAS TREE r10 YOU SET US UP GET DOWN b\n"               /* 17 u8 (wraps) */
        "HEY CHRISTMAS TREE r11 YOU SET US UP w + b * 2\n"                /* 18 u64 */
        "HEY CHRISTMAS TREE r12 YOU SET US UP 1 YOU HIT LIKE A VEGETARIAN 2\n" /* 19 bool */
        "HEY CHRISTMAS TREE r13 YOU SET US UP IF IT BLEEDS f WE CAN KILL IT b BULLSHIT 7\n" /* 20 u8 */
        "HEY CHRISTMAS TREE r14 YOU SET US UP 1 WHAT A HOTHEAD b\n",       /* 21 int (untyped lhs) */
        "");
    snprintf(buf, sizeof buf, "IT'S SHOWTIME\n%s%sYOU HAVE BEEN TERMINATED\n", DECLS,
             "HEY CHRISTMAS TREE r1 YOU SET US UP a GET UP b\nHEY CHRISTMAS TREE r2 YOU SET US UP n GET UP n\n"
             "HEY CHRISTMAS TREE r3 YOU SET US UP a YOU HIT LIKE A VEGETARIAN b\n"
             "HEY CHRISTMAS TREE r4 YOU SET US UP b WHAT A HOTHEAD a\n"
             "HEY CHRISTMAS TREE r5 YOU SET US UP IF IT BLEEDS f WE CAN KILL IT b BULLSHIT 7\n"
             "HEY CHRISTMAS TREE r6 YOU SET US UP 1 WHAT A HOTHEAD b\n");
    fx_run(ts, &fx, DEF, buf);
    CHECK_STR(ts, decl_type_name(&fx, 6), "i32");
    CHECK_STR(ts, decl_type_name(&fx, 7), "i8");
    CHECK_STR(ts, decl_type_name(&fx, 8), "bool");
    CHECK_STR(ts, decl_type_name(&fx, 9), "u8");
    CHECK_STR(ts, decl_type_name(&fx, 10), "u8");
    CHECK_STR(ts, decl_type_name(&fx, 11), "i32");
    if (main_stmt(&fx, 6) && main_stmt(&fx, 6)->decl.init && main_stmt(&fx, 6)->decl.init->kind == EXPR_BINARY)
        CHECK(ts, main_stmt(&fx, 6)->decl.init->binary.rhs->kind == EXPR_CONV); /* u8 -> i32 */
    if (main_stmt(&fx, 9) && main_stmt(&fx, 9)->decl.init && main_stmt(&fx, 9)->decl.init->kind == EXPR_BINARY)
        CHECK(ts, main_stmt(&fx, 9)->decl.init->binary.rhs->type == decl_type(&fx, 0)); /* count keeps i32 */
    compiler_free(&fx.c);

    OPS("HEY CHRISTMAS TREE e1 YOU SET US UP a GET UP u\n"                  /* 8 E0315 */
        "HEY CHRISTMAS TREE e2 YOU SET US UP w GET UP a\n"                  /* 9 E0315 */
        "HEY CHRISTMAS TREE e3 YOU SET US UP f GET UP 1\n"                  /* 10 ok: bool widens to int */
        "HEY CHRISTMAS TREE e4 YOU SET US UP f YOU ARE NOT YOU YOU ARE ME 1\n" /* 11 ok: bool widens */
        "HEY CHRISTMAS TREE e5 YOU SET US UP TONIGHT HELL FREEZES OVER f\n" /* 12 E0303 */
        "HEY CHRISTMAS TREE e6 YOU SET US UP a YOU HIT LIKE A VEGETARIAN u\n" /* 13 E0315 */
        "HEY CHRISTMAS TREE e7 YOU SET US UP b GET UP 300\n"                /* 14 E0310 */
        "HEY CHRISTMAS TREE e8 YOU SET US UP a WHAT A HOTHEAD f\n"          /* 15 E0303 */
        "HEY CHRISTMAS TREE e9 YOU SET US UP IF IT BLEEDS a WE CAN KILL IT f BULLSHIT 1\n" /* 16 ok: int */
        "HEY CHRISTMAS TREE e10 YOU SET US UP IF IT BLEEDS a WE CAN KILL IT a BULLSHIT u\n" /* 17 E0315 */
        "HEY CHRISTMAS TREE e11: u8 YOU SET US UP IF IT BLEEDS f WE CAN KILL IT 1 BULLSHIT 300\n" /* 18 E0310 */
        "HEY CHRISTMAS TREE e12 YOU SET US UP GET DOWN f\n"                 /* 19 E0303 */
        "HEY CHRISTMAS TREE e13 YOU SET US UP e1 GET UP 1\n"                /* 20 (poison: silent) */
        "HEY CHRISTMAS TREE e14 YOU SET US UP \"s\" GET UP 1\n",            /* 21 E0303 */
        "E0315:8 E0315:9 E0303:12 E0315:13 E0310:14 E0303:15 E0315:17 E0310:18 E0303:19 E0303:21");
    /* W0311 once per expression, only for visible wraps */
    OPS("HEY CHRISTMAS TREE c1 YOU SET US UP @max(i32) GET UP 1\n"          /* 8 W0311 */
        "HEY CHRISTMAS TREE c2: u8 YOU SET US UP @max(u8)\n"                /* 9 */
        "HEY CHRISTMAS TREE c3 YOU SET US UP @min(i8) GET DOWN 1 GET DOWN 1\n" /* 10 W0311 once */
        "HEY CHRISTMAS TREE c4 YOU SET US UP 1 WHAT A HOTHEAD 40\n"         /* 11 W0311 (masked) */
        "HEY CHRISTMAS TREE c5: u8 YOU SET US UP TONIGHT HELL FREEZES OVER 0\n" /* 12 (no wrap) */
        "HEY CHRISTMAS TREE c6 YOU SET US UP 2147483647 GET UP 1\n"         /* 13 W0311 */
        "HEY CHRISTMAS TREE c7 YOU SET US UP I'M A COP YOU IDIOT(u8, 300)\n" /* 14 (cast: no W0311, 44) */
        "HEY CHRISTMAS TREE c8 YOU SET US UP a HE HAD TO SPLIT 0\n"         /* 15 (not folded: panics) */
        "HEY CHRISTMAS TREE c9 YOU SET US UP @min(i32) HE HAD TO SPLIT -1\n", /* 16 W0311 */
        "W0311:8 W0311:10 W0311:11 W0311:13 W0311:16");
    snprintf(buf, sizeof buf, "IT'S SHOWTIME\n%s%sYOU HAVE BEEN TERMINATED\n", DECLS,
             "HEY CHRISTMAS TREE c7 YOU SET US UP I'M A COP YOU IDIOT(u8, 300)\n"
             "HEY CHRISTMAS TREE c8 YOU SET US UP I'M A COP YOU IDIOT(u8, -1)\n"
             "HEY CHRISTMAS TREE c9 YOU SET US UP I'M A COP YOU IDIOT(i8, 0xFFFFFFFFFFFFFFFF)\n"
             "HEY CHRISTMAS TREE c10 YOU SET US UP I'M A COP YOU IDIOT(bool, 2)\n"
             "HEY CHRISTMAS TREE c11 YOU SET US UP @min(MILK IS FOR BABIES)\n"
             "HEY CHRISTMAS TREE c12 YOU SET US UP I'M A COP YOU IDIOT(i32, f)\n");
    fx_run(ts, &fx, DEF, buf);
    CHECK_STR(ts, codes(&fx), "");
    if (main_stmt(&fx, 6) && main_stmt(&fx, 11)) {
        CHECK_STR(ts, decl_type_name(&fx, 6), "u8");
        CHECK(ts, main_stmt(&fx, 6)->decl.init->cv.known && main_stmt(&fx, 6)->decl.init->cv.bits == 44);
        CHECK(ts, main_stmt(&fx, 7)->decl.init->cv.bits == 255);
        CHECK(ts, main_stmt(&fx, 8)->decl.init->cv.bits == (uint64_t)-1);
        CHECK(ts, main_stmt(&fx, 9)->decl.init->cv.bits == 1);
        CHECK_STR(ts, decl_type_name(&fx, 10), "i8");
        CHECK(ts, main_stmt(&fx, 10)->decl.init->cv.bits == (uint64_t)-128);
        CHECK_STR(ts, decl_type_name(&fx, 11), "i32");
    }
    compiler_free(&fx.c);
    OPS("HEY CHRISTMAS TREE x1 YOU SET US UP I'M A COP YOU IDIOT(i32, \"s\")\n" /* 8 E0304 */
        "HEY CHRISTMAS TREE x2 YOU SET US UP I'M A COP YOU IDIOT(nope, 1)\n"  /* 9 E0305 */
        "HEY CHRISTMAS TREE x3 YOU SET US UP @max(bool)\n"                    /* 10 E0303 */
        "HEY CHRISTMAS TREE x4 YOU SET US UP I'M A COP YOU IDIOT(i32, -18446744073709551615)\n", /* 11 E0310 */
        "E0304:8 E0305:9 E0303:10 E0310:11");
#undef OPS
    /* W0311 texts: the help names the narrowest wider type that holds the
     * exact value, none for 64-bit types; a masked shift count says so
     * instead of claiming a value */
    fx_run(ts, &fx, DEF, "IT'S SHOWTIME\nHEY CHRISTMAS TREE b: u8 YOU SET US UP 0 GET DOWN 1\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, has_note(&fx, DIAG_W0311,
                       "to keep the exact value, compute in `i16` (`I'M A COP YOU IDIOT(i16, ...)` on an operand); "
                       "otherwise write the wrapped value directly; -Wno-constant-wrap silences this"));
    compiler_free(&fx.c);
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\nHEY CHRISTMAS TREE w: u64 YOU SET US UP 18446744073709551615 + 1\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, has_note(&fx, DIAG_W0311,
                       "no integer type holds the exact value: write the wrapped value directly; -Wno-constant-wrap "
                       "silences this"));
    compiler_free(&fx.c);
    fx_run(ts, &fx, DEF, "IT'S SHOWTIME\nHEY CHRISTMAS TREE y: u8 YOU SET US UP 1 << 9\nYOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, msg_of(&fx, DIAG_W0311), "constant shift count 9 is outside 0 to 7 for `u8`: `1 << 9` shifts by 1 instead");
    compiler_free(&fx.c);
    fx_run(ts, &fx, DEF, "IT'S SHOWTIME\nTALK TO THE HAND 5 >> 33, 1 << -1\nYOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, msg_of(&fx, DIAG_W0311), "constant shift count 33 is outside 0 to 31 for `i32`: `5 >> 33` shifts by 1 instead");
    CHECK_STR(ts, codes(&fx), "W0311:2 W0311:2");
    compiler_free(&fx.c);
}

static void test_m2_statements(TestState *ts) {
    Fixture fx;
    /* assignments */
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE x: u8\n"                         /* 2 */
                "HEY CHRISTMAS TREE i YOU SET US UP 3\n"              /* 3 */
                "HEY CHRISTMAS TREE f: bool\n"                        /* 4 */
                "GET TO THE CHOPPER x HERE IS MY INVITATION 255\n"     /* 5 */
                "GET TO THE CHOPPER x GET UP 1\n"                     /* 6 */
                "GET TO THE CHOPPER x WHAT A HOTHEAD i\n"             /* 7 count: any int */
                "GET TO THE CHOPPER i YOU'RE FIRED x\n"               /* 8 u8 widens */
                "GET TO THE CHOPPER f THEY WERE ALL BAD @NO PROBLEMO\n" /* 9 */
                "IT'S TURBO TIME x\n"                                 /* 10 */
                "HE'LL LIVE i\n"                                      /* 11 */
                "GET TO THE CHOPPER f HERE IS MY INVITATION x LET OFF SOME STEAM BENNET 3\n"), /* 12 */
           "");
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE x: u8\n"                         /* 2 */
                "HEY CHRISTMAS TREE i YOU SET US UP 3\n"              /* 3 */
                "HEY CHRISTMAS TREE f: bool\n"                        /* 4 */
                "GET TO THE CHOPPER x HERE IS MY INVITATION 256\n"     /* 5 E0310 */
                "GET TO THE CHOPPER x GET UP i\n"                     /* 6 E0302 (computes in i32) */
                "GET TO THE CHOPPER f GET UP 1\n"                     /* 7 E0302 (bool + 1 is an int) */
                "IT'S TURBO TIME f\n"                                 /* 8 E0303 */
                "GET TO THE CHOPPER x HERE IS MY INVITATION i\n"       /* 9 E0302 */
                "GET TO THE CHOPPER i HERE IS MY INVITATION f\n"       /* 10 ok: bool -> int */
                "GET TO THE CHOPPER f HERE IS MY INVITATION i\n"       /* 11 E0302 */
                "GET TO THE CHOPPER x GET UP 300\n"),                 /* 12 E0310 */
           "E0310:5 E0302:6 E0302:7 E0303:8 E0302:9 E0302:11 E0310:12");
    fx_run(ts, &fx, DEF, MAIN("HEY CHRISTMAS TREE x: u8\nHEY CHRISTMAS TREE i: i64\n"
                              "GET TO THE CHOPPER x HERE IS MY INVITATION i\n"));
    CHECK_STR(ts, msg_of(&fx, DIAG_E0302), "mismatched types: cannot assign `i64` to `u8`");
    CHECK(ts, has_note(&fx, DIAG_E0302, "`x` declared here"));
    compiler_free(&fx.c);

    /* chains: the accumulator has the target's type; a chain into a type
     * other than int is folded step by step (W0311 at the wrapping step),
     * an int chain keeps the 1.x silence (decision (d)) */
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE b: u8\n"
                "GET TO THE CHOPPER b\nHERE IS MY INVITATION 200\nGET UP 100\nYOU ARE NOT YOU YOU ARE ME 44\n"
                "KNOCK KNOCK 5\nENOUGH TALK\n"),
           "W0311:5");
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE b: u8\n"
                "GET TO THE CHOPPER b\nHERE IS MY INVITATION 100\nGET UP 100\nYOU ARE NOT YOU YOU ARE ME 200\n"
                "KNOCK KNOCK 5\nENOUGH TALK\n"),
           "");
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE n YOU SET US UP 0\n"
                "GET TO THE CHOPPER n\nHERE IS MY INVITATION 30000\nYOU'RE FIRED 30000\nYOU'RE FIRED 30000\n"
                "ENOUGH TALK\n"),
           "");
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE b: u8\n"                        /* 2 */
                "HEY CHRISTMAS TREE w: i64\n"                       /* 3 */
                "HEY CHRISTMAS TREE f: bool\n"                      /* 4 */
                "GET TO THE CHOPPER b\nHERE IS MY INVITATION 1\n"   /* 5-6 */
                "GET UP 300\n"                                      /* 7 E0310 */
                "GET UP w\n"                                        /* 8 E0302 */
                "ENOUGH TALK\n"                                     /* 9 */
                "GET TO THE CHOPPER f\nHERE IS MY INVITATION @NO PROBLEMO\n" /* 10-11 */
                "GET UP 1\nENOUGH TALK\n"),                         /* 12 E0302 (the step computes in int) */
           "E0310:7 E0302:8 E0302:12");

    /* prints */
    fx_run(ts, &fx, DEF,
           MAIN("HEY CHRISTMAS TREE f: bool\nHEY CHRISTMAS TREE b: u8 YOU SET US UP 7\n"
                "TALK TO THE HAND 3000000000, \" \", 18446744073709551615, f, b, 'A'\n"
                "WHISPER TO THE HAND b GET UP 1\nDILLON! YOU SON OF A BITCH \"oops \", -5\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (main_stmt(&fx, 2) && main_stmt(&fx, 2)->kind == STMT_PRINT && vec_len(main_stmt(&fx, 2)->print.args) == 6) {
        Expr **a = main_stmt(&fx, 2)->print.args;
        CHECK_STR(ts, type_name(a[0]->type), "i64");
        CHECK_STR(ts, type_name(a[2]->type), "u64");
        CHECK_STR(ts, type_name(a[3]->type), "bool");
        CHECK_STR(ts, type_name(a[5]->type), "u8");
    }
    if (main_stmt(&fx, 4) && vec_len(main_stmt(&fx, 4)->print.args) == 2)
        CHECK_STR(ts, type_name(main_stmt(&fx, 4)->print.args[1]->type), "i32");
    compiler_free(&fx.c);

    /* conditions, else-if */
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE a YOU SET US UP 2\n"                           /* 2 */
                "BECAUSE I'M GOING TO SAY PLEASE a YOU ARE NOT YOU YOU ARE ME 1\n" /* 3 */
                "TALK TO THE HAND 1\n"
                "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE a\n"                      /* 5 int */
                "TALK TO THE HAND 2\n"
                "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE (\"s\")\n"                /* 7 E0306 */
                "TALK TO THE HAND 3\n"
                "BULLSHIT\n"
                "TALK TO THE HAND 4\n"
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "STICK AROUND IF IT BLEEDS a WE CAN KILL IT @I LIED BULLSHIT @I LIED\n" /* 12 */
                "CHILL\n"
                "STICK AROUND (\"x\")\n"                                            /* 14 E0306 */
                "CHILL\n"),
           "E0306:7 E0306:14");

    /* returns, arguments and MARS targets are `int` (legacy methods); M3
     * gives argument and return mismatches their own codes */
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE w: i64\n"            /* 2 */
           "HEY CHRISTMAS TREE b: u8\n"             /* 3 */
           "HEY CHRISTMAS TREE s: i16\n"            /* 4 */
           "DO IT NOW f w\n"                        /* 5 E0302 */
           "DO IT NOW f(b GET UP 1)\n"              /* 6 ok: u8 -> int */
           "GET YOUR ASS TO MARS b\n"               /* 7 E0302 */
           "DO IT NOW f 1\n"
           "GET YOUR ASS TO MARS w\n"               /* 9 ok */
           "DO IT NOW f 1\n"
           "GET YOUR ASS TO MARS s\n"               /* 11 E0302 */
           "DO IT NOW\n"
           "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
           "GIVE THESE PEOPLE AIR\n"
           "HEY CHRISTMAS TREE big: i64 YOU SET US UP p\n"
           "I'LL BE BACK big\n"                     /* 19 E0319 */
           "HASTA LA VISTA, BABY\n",
           "E0318:5 E0302:7 E0302:11 E0319:19"); /* M3: arguments E0318, returns E0319 */
}

/* Shadowing (decision (b)): W0209 by default for an enclosing block's
 * variable or a parameter; E0201 in the same scope; t1 unchanged. */
static void test_m2_shadowing(TestState *ts) {
    static const char PARAM[] = "IT'S SHOWTIME\nDO IT NOW f 1\nYOU HAVE BEEN TERMINATED\n"
                                "LISTEN TO ME VERY CAREFULLY f\n"
                                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                                "STICK AROUND @I LIED\n"
                                "HEY CHRISTMAS TREE p\n"     /* 7 */
                                "YOU SET US UP 2\n"
                                "BECAUSE I'M GOING TO SAY PLEASE p\n"
                                "HEY CHRISTMAS TREE p\n"     /* 10: shadows the loop's p */
                                "YOU SET US UP 3\n"
                                "TALK TO THE HAND p\n"
                                "YOU HAVE NO RESPECT FOR LOGIC\n"
                                "CHILL\n"
                                "HASTA LA VISTA, BABY\n";
    Fixture fx;
    expect(ts, DEF, PARAM, "W0209:7 W0209:10");
    expect(ts, T1, PARAM, "E0201:7 E0201:10");
    fx_run(ts, &fx, DEF, PARAM);
    CHECK_STR(ts, msg_of(&fx, DIAG_W0209), "`p` shadows a parameter of an enclosing block");
    CHECK(ts, has_note(&fx, DIAG_W0209, "shadowed `p` declared here"));
    if (fx.sema_ok && vec_len(fx.m->decls) == 2) {
        const FuncDecl *f = &fx.m->decls[1]->func;
        CHECK(ts, vec_len(f->locals) == 3);
    }
    compiler_free(&fx.c);
    /* -Wno-shadow */
    {
        static const char *NO[] = {"no-shadow"};
        fx_run_opts(ts, &fx, DEF, PARAM, NO, 1);
        CHECK_STR(ts, codes(&fx), "");
        compiler_free(&fx.c);
    }
    /* same scope: still DUPLICATE VARIABLE in both dialects */
    expect_both(ts,
                MAIN("STICK AROUND @I LIED\nHEY CHRISTMAS TREE x\nYOU SET US UP 1\nHEY CHRISTMAS TREE x\n"
                     "YOU SET US UP 2\nCHILL\n"),
                "E0201:5");
}

/* Help texts quote an operand on one line (span_one_line): a multi-line
 * parenthesised operand is not shown with escaped line breaks, its `//`
 * comment is dropped, and string literals and phrases keep their bytes. The
 * fix-it still replaces the exact source text. */
static void test_one_line_quotes(TestState *ts) {
    static const char SRC[] = "IT'S SHOWTIME\n"
                              "HEY CHRISTMAS TREE x YOU SET US UP 5\n"
                              "HEY CHRISTMAS TREE s: i16 YOU SET US UP (x\n"
                              "    GET UP 3 // three\n"
                              "    YOU'RE FIRED 2)\n"
                              "YOU HAVE BEEN TERMINATED\n";
    static const char WANT_FIX[] = "I'M A COP YOU IDIOT(i16, x\n    GET UP 3 // three\n    YOU'RE FIRED 2)";
    Fixture fx;
    size_t i;
    const Diagnostic *d = NULL;
    fx_run(ts, &fx, DEF, SRC);
    CHECK_STR(ts, codes(&fx), "E0302:3");
    CHECK(ts, has_note(&fx, DIAG_E0302, "convert explicitly: `I'M A COP YOU IDIOT(i16, x GET UP 3 YOU'RE FIRED 2)`"));
    for (i = 0; i < vec_len(fx.c.diag.diags); i++)
        if (fx.c.diag.diags[i]->code == DIAG_E0302) d = fx.c.diag.diags[i];
    CHECK(ts, d && vec_len(d->fixits) == 1);
    if (d && vec_len(d->fixits) == 1) CHECK_STR(ts, d->fixits[0].replacement, WANT_FIX);
    compiler_free(&fx.c);
    /* span_one_line itself: literals (with spaces, a raw line break, `//`,
     * an apostrophe in a phrase and in a char literal) are copied verbatim */
    {
        static const char T[] = "(I'M A COP YOU IDIOT(i8,\n  '\"') +\n\n \"a  //b\nc\"\t+  1 // x\n)";
        Compiler c;
        Options o;
        const SourceFile *f;
        options_init(&o);
        compiler_init(&c, &o);
        f = source_add(&c.sources, "t.arnoldc", T, strlen(T));
        CHECK_STR(ts, span_one_line(&c.arena, f, span_make(f->id, 0, (uint32_t)strlen(T))),
                  "(I'M A COP YOU IDIOT(i8, '\"') + \"a  //b\nc\"\t+  1 )");
        CHECK_STR(ts, span_one_line(&c.arena, f, span_make(f->id, 5, 10)), "A COP");
        compiler_free(&c);
    }
}

/* ==== M3 ================================================================================ */

/* The first sema diagnostic with `code` (NULL if none). */
static const Diagnostic *diag_of(Fixture *fx, DiagCode code) {
    size_t i;
    for (i = fx->nparse; i < vec_len(fx->c.diag.diags); i++)
        if (fx->c.diag.diags[i]->code == code) return fx->c.diag.diags[i];
    return NULL;
}

/* "line:col" of the primary span of the first sema diagnostic with `code`. */
static const char *pos_of(Fixture *fx, DiagCode code) {
    const Diagnostic *d = diag_of(fx, code);
    LineCol lc;
    if (!d || d->span.file != fx->src->id) return "none";
    lc = source_line_col(fx->src, d->span.lo);
    return arena_printf(&fx->c.arena, "%u:%u", (unsigned)lc.line, (unsigned)lc.col);
}

/* Find the n-th (0-based) statement of `kind` in a block, depth first. */
static const Stmt *find_stmt_in(const Block *b, StmtKind kind, int *n);
static const Stmt *find_in_stmt(const Stmt *st, StmtKind kind, int *n) {
    const Stmt *r = NULL;
    size_t i;
    if (st->kind == kind && (*n)-- == 0) return st;
    switch (st->kind) {
    case STMT_IF:
        r = find_stmt_in(&st->if_.then_block, kind, n);
        if (!r && st->if_.has_else) r = find_stmt_in(&st->if_.else_block, kind, n);
        return r;
    case STMT_WHILE: return find_stmt_in(&st->while_.body, kind, n);
    case STMT_FOR: return find_stmt_in(&st->for_.body, kind, n);
    case STMT_DO_WHILE: return find_stmt_in(&st->do_.body, kind, n);
    case STMT_SWITCH:
        for (i = 0; i < vec_len(st->switch_.cases) && !r; i++) r = find_stmt_in(&st->switch_.cases[i].body, kind, n);
        return r;
    default: return NULL;
    }
}
static const Stmt *find_stmt_in(const Block *b, StmtKind kind, int *n) {
    size_t i;
    const Stmt *r = NULL;
    for (i = 0; i < vec_len(b->stmts) && !r; i++) r = find_in_stmt(b->stmts[i], kind, n);
    return r;
}
static const Stmt *find_stmt(Fixture *fx, size_t decl, StmtKind kind, int n) {
    if (!fx->m || decl >= vec_len(fx->m->decls)) return NULL;
    return find_stmt_in(&fx->m->decls[decl]->func.body, kind, &n);
}

static void test_m3_functions(TestState *ts) {
    Fixture fx;
    /* compact and legacy typed headers, order independence, recursion,
     * mutual recursion, calls inside expressions with conversions */
    static const char OK[] =
        "IT'S SHOWTIME\n"
        "HEY CHRISTMAS TREE b: u8 YOU SET US UP 7\n"
        "TALK TO THE HAND gcd(48, 18) GET UP twice(b) GET UP isEven(10)\n"
        "TALK TO THE HAND half(3)\n"
        "DO IT NOW gcd(1, 2)\n"
        "GET YOUR ASS TO MARS b\n"
        "DO IT NOW small\n"
        "YOU HAVE BEEN TERMINATED\n"
        "LISTEN TO ME VERY CAREFULLY gcd(a: i64, b: i64) GIVE THESE PEOPLE AIR i64\n"
        "BECAUSE I'M GOING TO SAY PLEASE b == 0\n"
        "I'LL BE BACK a\n"
        "YOU HAVE NO RESPECT FOR LOGIC\n"
        "I'LL BE BACK gcd(b, a % b)\n"
        "HASTA LA VISTA, BABY\n"
        "LISTEN TO ME VERY CAREFULLY twice\n"
        "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x: i32\n"
        "GIVE THESE PEOPLE AIR i64\n"
        "I'LL BE BACK x * 2\n"
        "HASTA LA VISTA, BABY\n"
        "LISTEN TO ME VERY CAREFULLY isEven(n: u32) GIVE THESE PEOPLE AIR bool\n"
        "BECAUSE I'M GOING TO SAY PLEASE n == 0\n"
        "I'LL BE BACK @NO PROBLEMO\n"
        "YOU HAVE NO RESPECT FOR LOGIC\n"
        "I'LL BE BACK isOdd(n - 1)\n"
        "HASTA LA VISTA, BABY\n"
        "LISTEN TO ME VERY CAREFULLY isOdd(n: u32) GIVE THESE PEOPLE AIR bool\n"
        "BECAUSE I'M GOING TO SAY PLEASE n == 0\n"
        "I'LL BE BACK @I LIED\n"
        "YOU HAVE NO RESPECT FOR LOGIC\n"
        "I'LL BE BACK isEven(n - 1)\n"
        "HASTA LA VISTA, BABY\n"
        "LISTEN TO ME VERY CAREFULLY half(x: f64) GIVE THESE PEOPLE AIR f64\n"
        "I'LL BE BACK x / 2\n"
        "HASTA LA VISTA, BABY\n"
        "LISTEN TO ME VERY CAREFULLY small() GIVE THESE PEOPLE AIR u8\n"
        "I'LL BE BACK 200\n"
        "HASTA LA VISTA, BABY\n";
    expect(ts, DEF, OK, "");
    fx_run(ts, &fx, DEF, OK);
    if (fx.sema_ok && vec_len(fx.m->decls) == 6) {
        const FuncSig *g = fx.m->decls[1]->func.sig, *tw = fx.m->decls[2]->func.sig, *sm = fx.m->decls[5]->func.sig;
        const FuncSig *mn = fx.m->decls[0]->func.sig;
        CHECK(ts, g && g->nparams == 2 && g->ret->kind == TY_I64 && g->params[0]->kind == TY_I64 && !g->legacy);
        CHECK(ts, tw && tw->nparams == 1 && tw->ret->kind == TY_I64 && !tw->legacy); /* typed legacy header */
        CHECK(ts, sm && sm->nparams == 0 && sm->ret->kind == TY_U8 && !sm->legacy);
        CHECK(ts, mn && type_is_void(mn->ret) && mn->legacy);
        CHECK(ts, fx.m->decls[1]->func.sym->sig == g);
    }
    compiler_free(&fx.c);

    /* legacy shapes: untyped params int, bare GIVE int, none void */
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\nDO IT NOW f 1\nDO IT NOW g\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x\n"
           "GIVE THESE PEOPLE AIR\nI'LL BE BACK x\nHASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY g\nTALK TO THE HAND 1\nHASTA LA VISTA, BABY\n");
    CHECK(ts, fx.sema_ok);
    if (fx.sema_ok) {
        const FuncSig *f = fx.m->decls[1]->func.sig, *g = fx.m->decls[2]->func.sig;
        CHECK(ts, f->legacy && f->ret->kind == TY_I32 && f->params[0]->kind == TY_I32);
        CHECK(ts, g->legacy && type_is_void(g->ret));
        check_guarantees(ts, &fx);
    }
    compiler_free(&fx.c);

    /* call errors inside expressions */
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE x: i64 YOU SET US UP 1\n"     /* 2 */
           "TALK TO THE HAND f(1, 2)\n"                       /* 3 E0207 */
           "TALK TO THE HAND f(x)\n"                          /* 4 E0318 (i64 -> i32) */
           "TALK TO THE HAND f(3000000000)\n"                 /* 5 E0310 */
           "TALK TO THE HAND v() GET UP 1\n"                  /* 6 E0308 */
           "HEY CHRISTMAS TREE y YOU SET US UP v()\n"         /* 7 E0308 */
           "TALK TO THE HAND nope(1)\n"                       /* 8 E0206 */
           "TALK TO THE HAND x(1)\n"                          /* 9 E0208 */
           "BECAUSE I'M GOING TO SAY PLEASE v()\n"            /* 10 E0308 */
           "YOU HAVE NO RESPECT FOR LOGIC\n"
           "TALK TO THE HAND f(1.5)\n"                        /* 12 E0318 */
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f(a: i32) GIVE THESE PEOPLE AIR i32\n"
           "I'LL BE BACK a\n"
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY v()\n"
           "HASTA LA VISTA, BABY\n",
           "E0207:3 E0318:4 E0310:5 E0308:6 E0308:7 E0206:8 E0208:9 E0308:10 E0318:12");
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\nTALK TO THE HAND f(1, 2)\nTALK TO THE HAND nope(1)\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f(a: i32) GIVE THESE PEOPLE AIR i32\nI'LL BE BACK a\nHASTA LA VISTA, BABY\n");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0207), "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: f (EXPECTED: 1, GOT: 2)");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0206), "METHOD: nope NOT DECLARED!");
    compiler_free(&fx.c);

    /* header types: E0307 void parameter, E0305 unknown, `void` result ok */
    expect(ts, DEF,
           "IT'S SHOWTIME\nDO IT NOW f(1)\nDO IT NOW g(1)\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f(a: void) GIVE THESE PEOPLE AIR void\n" /* 5 E0307 */
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY g(a: i33)\n"                             /* 7 E0305 */
           "HASTA LA VISTA, BABY\n",
           "E0307:5 E0305:7");

    /* MARS: the result converts implicitly; legacy E0301 wording kept; a
     * constant target is E0210 */
    expect(ts, DEF,
           "ICE TO SEE YOU K YOU SET US UP 1\n"
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE w: i64\n"
           "HEY CHRISTMAS TREE n: i32\n"
           "GET YOUR ASS TO MARS w\n"   /* 5 ok: i32 -> i64 */
           "DO IT NOW f(1)\n"
           "GET YOUR ASS TO MARS n\n"   /* 7 E0302: i64 -> i32 */
           "DO IT NOW g(1)\n"
           "GET YOUR ASS TO MARS n\n"   /* 9 E0301 */
           "DO IT NOW v\n"
           "GET YOUR ASS TO MARS K\n"   /* 11 E0210 */
           "DO IT NOW f(1)\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f(a: i32) GIVE THESE PEOPLE AIR i32\nI'LL BE BACK a\nHASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY g(a: i32) GIVE THESE PEOPLE AIR i64\nI'LL BE BACK a\nHASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY v\nHASTA LA VISTA, BABY\n",
           "E0302:7 E0301:9 E0210:11");
}

static void test_m3_returns(TestState *ts) {
    Fixture fx;
    expect(ts, DEF,
           "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f(a: i32) GIVE THESE PEOPLE AIR u8\n" /* 3 */
           "BECAUSE I'M GOING TO SAY PLEASE a\n"
           "I'LL BE BACK a\n"                                               /* 5 E0319 */
           "YOU HAVE NO RESPECT FOR LOGIC\n"
           "BECAUSE I'M GOING TO SAY PLEASE a == 2\n"
           "I'LL BE BACK 300\n"                                             /* 8 E0310 */
           "YOU HAVE NO RESPECT FOR LOGIC\n"
           "BECAUSE I'M GOING TO SAY PLEASE a == 3\n"
           "I'LL BE BACK\n"                                                 /* 11 E0503 */
           "YOU HAVE NO RESPECT FOR LOGIC\n"
           "I'LL BE BACK 1.5\n"                                             /* 13 E0319 */
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY g() GIVE THESE PEOPLE AIR void\n"
           "I'LL BE BACK 1\n"                                               /* 16 E0503 */
           "HASTA LA VISTA, BABY\n",
           "E0319:5 E0310:8 E0503:11 E0319:13 E0503:16");
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f() GIVE THESE PEOPLE AIR u8\nI'LL BE BACK\nHASTA LA VISTA, BABY\n");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0503), "NON VOID METHOD: f MUST RETURN AN ARGUMENT");
    compiler_free(&fx.c);

    /* main: GIVE THESE PEOPLE AIR i32 makes I'LL BE BACK n the exit status;
     * falling off the end is fine (no E0501) */
    expect(ts, DEF, "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR i32\nI'LL BE BACK 3\nYOU HAVE BEEN TERMINATED\n", "");
    expect(ts, DEF, "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR int\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n", "");
    expect(ts, DEF, "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR\nI'LL BE BACK 0\nYOU HAVE BEEN TERMINATED\n", "");
    expect(ts, DEF, "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR i64\nYOU HAVE BEEN TERMINATED\n", "E0309:2");
    expect(ts, DEF, "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR i32\nI'LL BE BACK\nYOU HAVE BEEN TERMINATED\n", "E0503:3");
    expect(ts, DEF, "IT'S SHOWTIME\nI'LL BE BACK 4\nYOU HAVE BEEN TERMINATED\n", "E0503:2");
    expect(ts, DEF, "IT'S SHOWTIME\nI'LL BE BACK\nYOU HAVE BEEN TERMINATED\n", "");
    /* the E0503 help offers the exit status line only where it exists:
     * --std=t1 rejects it (E0109) */
    fx_run(ts, &fx, DEF, "IT'S SHOWTIME\nI'LL BE BACK 4\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, has_note(&fx, DIAG_E0503,
                       "`IT'S SHOWTIME` returns nothing; use a bare `I'LL BE BACK`, or add `GIVE THESE PEOPLE AIR "
                       "i32` after `IT'S SHOWTIME` to return an exit status"));
    compiler_free(&fx.c);
    fx_run(ts, &fx, T1, "IT'S SHOWTIME\nI'LL BE BACK 4\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, has_note(&fx, DIAG_E0503, "`IT'S SHOWTIME` returns nothing; use a bare `I'LL BE BACK`"));
    compiler_free(&fx.c);
    fx_run(ts, &fx, DEF, "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR i32\nI'LL BE BACK 3\nYOU HAVE BEEN TERMINATED\n");
    if (fx.sema_ok) {
        const FuncSig *sig = fx.m->decls[0]->func.sig;
        CHECK(ts, sig && sig->ret->kind == TY_I32 && !sig->legacy);
    }
    compiler_free(&fx.c);
}

static void test_m3_flow(TestState *ts) {
    Fixture fx;
#define FN(hdr, body) "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\nLISTEN TO ME VERY CAREFULLY " hdr "\n" body "HASTA LA VISTA, BABY\n"
    /* E0501 positives (the HASTA LA VISTA line) */
    expect(ts, DEF, FN("f() GIVE THESE PEOPLE AIR i32", ""), "E0501:4");
    expect(ts, DEF,
           FN("f(a: bool) GIVE THESE PEOPLE AIR i32", "BECAUSE I'M GOING TO SAY PLEASE a\nI'LL BE BACK 1\n"
                                                       "YOU HAVE NO RESPECT FOR LOGIC\n"),
           "E0501:7");
    expect(ts, DEF,
           FN("f(a: bool) GIVE THESE PEOPLE AIR i32", "STICK AROUND a\nI'LL BE BACK 1\nCHILL\n"), "E0501:7");
    expect(ts, DEF,
           FN("f() GIVE THESE PEOPLE AIR i32", "TWO WEEKS i FROM 0 UNTIL 10\nI'LL BE BACK i\nCHILL\n"), "E0501:7");
    expect(ts, DEF,
           FN("f(a: i32) GIVE THESE PEOPLE AIR i32",
              "WHO IS YOUR DADDY AND WHAT DOES HE DO a\nMY DADDY IS 1\nI'LL BE BACK 1\nSTOP WHINING\n"),
           "E0501:8");
    expect(ts, DEF,
           FN("f() GIVE THESE PEOPLE AIR i32", "STICK AROUND @NO PROBLEMO\nGET OUT\nCHILL\n"), "E0501:7");
    expect(ts, DEF,
           FN("f(a: i32) GIVE THESE PEOPLE AIR i32",
              "WHO IS YOUR DADDY AND WHAT DOES HE DO a\nMY DADDY IS 1\nI'LL BE BACK 1\nYOU LACK DISCIPLINE\n"
              "TALK TO THE HAND 2\nSTOP WHINING\n"),
           "E0501:10");
    /* a typed legacy header (typed parameter or written result) is not legacy */
    expect(ts, DEF,
           "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\nLISTEN TO ME VERY CAREFULLY f\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x: i32\nGIVE THESE PEOPLE AIR\nHASTA LA VISTA, BABY\n",
           "E0501:6");
    expect(ts, DEF,
           "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\nLISTEN TO ME VERY CAREFULLY f\nGIVE THESE PEOPLE AIR i32\n"
           "HASTA LA VISTA, BABY\n",
           "E0501:5");
    /* the legacy method keeps W0502 (and returns 1) */
    expect(ts, DEF,
           "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\nLISTEN TO ME VERY CAREFULLY f\nGIVE THESE PEOPLE AIR\n"
           "HASTA LA VISTA, BABY\n",
           "W0502:5");
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\nLISTEN TO ME VERY CAREFULLY f\nGIVE THESE PEOPLE AIR\n"
           "HASTA LA VISTA, BABY\n");
    CHECK(ts, fx.sema_ok && fx.m->decls[1]->func.implicit_return);
    compiler_free(&fx.c);
    /* E0501 negatives */
    expect(ts, DEF,
           FN("f(a: bool) GIVE THESE PEOPLE AIR i32", "BECAUSE I'M GOING TO SAY PLEASE a\nI'LL BE BACK 1\n"
                                                       "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n"
                                                       "I WON'T BE BACK 2\nBULLSHIT\nI'LL BE BACK 3\n"
                                                       "YOU HAVE NO RESPECT FOR LOGIC\n"),
           "");
    expect(ts, DEF, FN("f() GIVE THESE PEOPLE AIR i32", "STICK AROUND @NO PROBLEMO\nTALK TO THE HAND 1\nCHILL\n"), "");
    expect(ts, DEF, FN("f() GIVE THESE PEOPLE AIR i32", "STICK AROUND 1\nCHILL\n"), "");
    expect(ts, DEF,
           FN("f() GIVE THESE PEOPLE AIR i32",
              "STICK AROUND @NO PROBLEMO\nTWO WEEKS i FROM 0 UNTIL 3\nGET OUT\nCHILL\nCHILL\n"),
           ""); /* the GET OUT leaves the inner loop only */
    expect(ts, DEF, FN("f() GIVE THESE PEOPLE AIR i32", "COME ON DO IT\nTALK TO THE HAND 1\nDO IT AGAIN @NO PROBLEMO\n"), "");
    expect(ts, DEF, FN("f() GIVE THESE PEOPLE AIR i32", "COME ON DO IT\nI'LL BE BACK 1\nDO IT AGAIN @I LIED\n"), "");
    expect(ts, DEF,
           FN("f(a: i32) GIVE THESE PEOPLE AIR i32",
              "WHO IS YOUR DADDY AND WHAT DOES HE DO a\nMY DADDY IS 1\nI'LL BE BACK 1\nYOU LACK DISCIPLINE\n"
              "I WON'T BE BACK 1\nSTOP WHINING\n"),
           "");
    expect(ts, DEF, FN("f() GIVE THESE PEOPLE AIR i32", "I WON'T BE BACK 2\n"), "");
    /* do-while whose body ends normally only through a continue */
    expect(ts, DEF,
           FN("f(a: bool) GIVE THESE PEOPLE AIR i32",
              "COME ON DO IT\nBECAUSE I'M GOING TO SAY PLEASE a\nDON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"
              "YOU HAVE NO RESPECT FOR LOGIC\nI'LL BE BACK 1\nDO IT AGAIN a\n"),
           "E0501:10");

    /* W0507 unreachable code: once per block, at the first dead statement */
    expect(ts, DEF,
           FN("f(a: i32) GIVE THESE PEOPLE AIR i32",
              "STICK AROUND a\n"                                /* 4 */
              "GET OUT\n"                                       /* 5 */
              "TALK TO THE HAND 1\n"                            /* 6 W0507 */
              "TALK TO THE HAND 2\n"
              "CHILL\n"
              "TWO WEEKS i FROM 0 UNTIL 3\n"
              "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"
              "TALK TO THE HAND i\n"                            /* 11 W0507 */
              "CHILL\n"
              "I'LL BE BACK 1\n"
              "TALK TO THE HAND 3\n"),                          /* 14 W0507 */
           "W0507:6 W0507:11 W0507:14");
    /* reported in source order however the blocks nest (sibling blocks are
     * scanned in reverse; the pairs are sorted) */
    expect(ts, DEF,
           FN("f(a: bool) GIVE THESE PEOPLE AIR i32",
              "BECAUSE I'M GOING TO SAY PLEASE a\nI'LL BE BACK 1\nTALK TO THE HAND 1\n"      /* 4..6 W0507:6 */
              "BULLSHIT\nI'LL BE BACK 2\nTALK TO THE HAND 2\nYOU HAVE NO RESPECT FOR LOGIC\n" /* 7..10 W0507:9 */
              "BECAUSE I'M GOING TO SAY PLEASE a\nI'LL BE BACK 3\nTALK TO THE HAND 3\n"      /* 11..13 W0507:13 */
              "BECAUSE I'M GOING TO SAY PLEASE a\nI WON'T BE BACK 4\nTALK TO THE HAND 4\n"   /* 14..16 W0507:16 */
              "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE NO RESPECT FOR LOGIC\n"
              "I'LL BE BACK 5\nTALK TO THE HAND 5\n"),                                         /* 19..20 W0507:20 */
           "W0507:6 W0507:9 W0507:13 W0507:16 W0507:20");
    fx_run(ts, &fx, DEF, FN("f() GIVE THESE PEOPLE AIR i32", "I WON'T BE BACK 2\nTALK TO THE HAND 1\nI'LL BE BACK 1\n"));
    CHECK_STR(ts, codes(&fx), "W0507:5");
    CHECK_STR(ts, msg_of(&fx, DIAG_W0507), "unreachable code after `I WON'T BE BACK`");
    CHECK(ts, has_note(&fx, DIAG_W0507, "control never gets past this `I WON'T BE BACK`"));
    compiler_free(&fx.c);
    /* not after I'LL BE BACK in a legacy method or a legacy main */
    expect(ts, DEF,
           "IT'S SHOWTIME\nI'LL BE BACK\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f\nGIVE THESE PEOPLE AIR\nI'LL BE BACK 1\nTALK TO THE HAND 2\n"
           "HASTA LA VISTA, BABY\n",
           "");
    expect_both(ts,
                "IT'S SHOWTIME\nDO IT NOW f\nYOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY f\nGIVE THESE PEOPLE AIR\nI'LL BE BACK 1\nTALK TO THE HAND 2\n"
                "HASTA LA VISTA, BABY\n",
                "");
    expect(ts, DEF,
           "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR i32\nI'LL BE BACK 1\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n",
           "W0507:4");
    /* -Wno-unreachable */
    {
        static const char *NO[] = {"no-unreachable"};
        fx_run_opts(ts, &fx, DEF, FN("f() GIVE THESE PEOPLE AIR i32", "I'LL BE BACK 1\nTALK TO THE HAND 1\n"), NO, 1);
        CHECK_STR(ts, codes(&fx), "");
        compiler_free(&fx.c);
    }
#undef FN
}

static void test_m3_floats(TestState *ts) {
    Fixture fx;
    static const char OK[] =
        "IT'S SHOWTIME\n"
        "HEY CHRISTMAS TREE x: f64 YOU SET US UP 1.5\n"          /* 2 */
        "HEY CHRISTMAS TREE y YOU SET US UP 2.5\n"               /* 3 f64 */
        "HEY CHRISTMAS TREE h: f32 YOU SET US UP 0.1\n"          /* 4 */
        "HEY CHRISTMAS TREE q: f64 YOU SET US UP 7 HE HAD TO SPLIT 2\n" /* 5 3.0: an integer division */
        "HEY CHRISTMAS TREE z: f64 YOU SET US UP x * 2 GET UP h\n"  /* 6 f32 widens */
        "HEY CHRISTMAS TREE m: f64 YOU SET US UP x % 1.0\n"
        "HEY CHRISTMAS TREE i: i32 YOU SET US UP I'M A COP YOU IDIOT(i32, x)\n"
        "HEY CHRISTMAS TREE u: u8 YOU SET US UP I'M A COP YOU IDIOT(u8, 300.5)\n"  /* 9 saturates: 255 */
        "HEY CHRISTMAS TREE c: f32 YOU SET US UP I'M A COP YOU IDIOT(f32, x)\n"
        "HEY CHRISTMAS TREE k: f64 YOU SET US UP I'M A COP YOU IDIOT(f64, i)\n"
        "HEY CHRISTMAS TREE lo: f64 YOU SET US UP @min(f64)\n"   /* 12 */
        "HEY CHRISTMAS TREE hi: f32 YOU SET US UP @max(f32)\n"
        "HEY CHRISTMAS TREE t: f32 YOU SET US UP 0.1 GET UP 0.2\n" /* 14 folded once */
        "HEY CHRISTMAS TREE nz: f64 YOU SET US UP -0.0\n"
        "HEY CHRISTMAS TREE inf: f64 YOU SET US UP 1.0 HE HAD TO SPLIT 0.0\n" /* 16 IEEE */
        "HEY CHRISTMAS TREE sh: f64 YOU SET US UP (1 << 3) GET UP 0.5\n" /* 17 8.5: integer subtree */
        "HEY CHRISTMAS TREE rt: f64 YOU SET US UP x * ((IF IT BLEEDS x > y WE CAN KILL IT 7 BULLSHIT 9) / 2)\n"
        "IT'S TURBO TIME x\n"
        "GET TO THE CHOPPER x YOU'RE FIRED 3\n"
        "GET TO THE CHOPPER h GET UP 1.25\n"
        "TALK TO THE HAND x, y, h, x < y, x == y, 1.5, -x\n"
        "BECAUSE I'M GOING TO SAY PLEASE x != 0.0\n"
        "YOU HAVE NO RESPECT FOR LOGIC\n"
        "YOU HAVE BEEN TERMINATED\n";
    fx_run(ts, &fx, DEF, OK);
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        const Block *b = &fx.m->decls[0]->func.body;
        const Stmt *q = b->stmts[3], *u = b->stmts[7], *lo = b->stmts[10], *hi = b->stmts[11], *t = b->stmts[12];
        const Stmt *nz = b->stmts[13], *inf = b->stmts[14], *y = b->stmts[1], *h = b->stmts[2];
        check_guarantees(ts, &fx);
        CHECK(ts, y->decl.sym->type->kind == TY_F64);
        CHECK(ts, h->decl.init->cv.known && h->decl.init->cv.f == (double)0.1f);
        CHECK(ts, q->decl.init->cv.known && q->decl.init->cv.f == 3.0);
        CHECK(ts, u->decl.init->cv.known && u->decl.init->cv.bits == 255);
        CHECK(ts, lo->decl.init->cv.known && lo->decl.init->cv.f == -DBL_MAX);
        CHECK(ts, hi->decl.init->cv.known && hi->decl.init->cv.f == (double)FLT_MAX);
        CHECK(ts, t->decl.init->cv.known && t->decl.init->cv.f == (double)(float)(0.1 + 0.2));
        CHECK(ts, nz->decl.init->cv.known && nz->decl.init->cv.f == 0.0 && 1.0 / nz->decl.init->cv.f < 0);
        CHECK(ts, inf->decl.init->cv.known && inf->decl.init->cv.f > DBL_MAX);
        {
            /* M3 decision (1): integer-kind subtrees become EXPR_CONV over
             * an integer tree (folded: known; else computed at i64) */
            const Expr *sh = b->stmts[15]->decl.init, *rt = b->stmts[16]->decl.init, *r;
            CHECK(ts, sh->cv.known && sh->cv.f == 8.5);
            CHECK(ts, sh->kind == EXPR_BINARY && sh->binary.lhs->kind == EXPR_CONV &&
                          sh->binary.lhs->cv.known && sh->binary.lhs->cv.f == 8.0 &&
                          sh->binary.lhs->conv.operand->type->kind == TY_I64);
            r = rt->kind == EXPR_BINARY ? rt->binary.rhs : NULL;
            CHECK(ts, r && r->kind == EXPR_CONV && r->type->kind == TY_F64 && !r->cv.known &&
                          r->conv.operand->type->kind == TY_I64 && r->conv.operand->kind == EXPR_BINARY);
        }
    }
    compiler_free(&fx.c);

    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE x: f64 YOU SET US UP 1.5\n"
           "HEY CHRISTMAS TREE i: i32 YOU SET US UP 1\n"
           "HEY CHRISTMAS TREE b: bool YOU SET US UP @NO PROBLEMO\n"
           "TALK TO THE HAND x * i\n"                                  /* 5 E0312 */
           "TALK TO THE HAND i GET UP 1.5\n"                           /* 6 E0312 */
           "GET TO THE CHOPPER i GET UP 1.5\n"                         /* 7 E0312 */
           "TALK TO THE HAND x & 1\n"                                  /* 8 E0303 */
           "TALK TO THE HAND x << 1\n"                                 /* 9 E0303 */
           "TALK TO THE HAND ~x\n"                                     /* 10 E0303 */
           "TALK TO THE HAND NOT TO BE x\n"                            /* 11 E0303 */
           "BECAUSE I'M GOING TO SAY PLEASE x\n"                       /* 12 E0306 */
           "YOU HAVE NO RESPECT FOR LOGIC\n"
           "TALK TO THE HAND x == b\n"                                 /* 14 E0313 */
           "TALK TO THE HAND I'M A COP YOU IDIOT(bool, x)\n"           /* 15 E0304 */
           "TALK TO THE HAND I'M A COP YOU IDIOT(f64, b)\n"            /* 16 E0304 */
           "HEY CHRISTMAS TREE f: f32 YOU SET US UP 1e39\n"            /* 17 E0310 */
           "HEY CHRISTMAS TREE g: f32 YOU SET US UP x\n"               /* 18 E0302 (f64 -> f32) */
           "HEY CHRISTMAS TREE j: i32 YOU SET US UP 2.5\n"             /* 19 E0302 */
           "HEY CHRISTMAS TREE k: f64 YOU SET US UP 1 << 3\n"          /* 20 ok: an integer subtree, 8.0 */
           "TALK TO THE HAND x KNOCK KNOCK b\n"                        /* 21 E0303 */
           "HEY CHRISTMAS TREE l: f64 YOU SET US UP b\n"               /* 22 E0302 */
           "HEY CHRISTMAS TREE n: f32 YOU SET US UP 1e30 YOU'RE FIRED 1e10\n" /* 23 E0310 */
           "YOU HAVE BEEN TERMINATED\n",
           "E0312:5 E0312:6 E0312:7 E0303:8 E0303:9 E0303:10 E0303:11 E0306:12 E0313:14 E0304:15 E0304:16 "
           "E0310:17 E0302:18 E0302:19 E0303:21 E0302:22 E0310:23");
    fx_run(ts, &fx, DEF, MAIN("HEY CHRISTMAS TREE x: f64 YOU SET US UP 1.5\nTALK TO THE HAND x * 2\n"
                              "HEY CHRISTMAS TREE i: i64 YOU SET US UP 2\nTALK TO THE HAND x * i\n"));
    CHECK_STR(ts, codes(&fx), "E0312:5");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0312), "cannot mix floating-point and integer operands in `*`: `f64` and `i64`");
    CHECK(ts, has_note(&fx, DIAG_E0312, "convert the integer: `I'M A COP YOU IDIOT(f64, i)`"));
    compiler_free(&fx.c);
}

static void test_m3_globals(TestState *ts) {
    Fixture fx;
    static const char OK[] =
        "ICE TO SEE YOU B YOU SET US UP A GET UP 1\n"              /* 1: uses A before its declaration */
        "IT'S SHOWTIME\n"
        "GET TO THE CHOPPER g HERE IS MY INVITATION g GET UP B\n"
        "TALK TO THE HAND g, B, C, area(2.0)\n"
        "HEY CHRISTMAS TREE g\n"                                    /* 5: a local shadows the global silently */
        "YOU SET US UP 4\n"
        "TALK TO THE HAND g\n"
        "YOU HAVE BEEN TERMINATED\n"
        "HEY CHRISTMAS TREE g: i64 YOU SET US UP B YOU'RE FIRED 2\n"
        "ICE TO SEE YOU A: i32 YOU SET US UP 40\n"
        "ICE TO SEE YOU C: i32 YOU SET US UP 2147483647 GET UP 1 GET DOWN 1\n" /* exact */
        "ICE TO SEE YOU D: u8 YOU SET US UP 300 GET DOWN 100\n"
        "ICE TO SEE YOU PI: f64 YOU SET US UP 3.14159\n"
        "ICE TO SEE YOU E YOU SET US UP 1 << 40 >> 39\n"
        "ICE TO SEE YOU F: i64 YOU SET US UP @max(i64) / 2 GET UP I'M A COP YOU IDIOT(i64, D)\n"
        "HEY CHRISTMAS TREE zero: f32\n"
        "LISTEN TO ME VERY CAREFULLY area(r: f64) GIVE THESE PEOPLE AIR f64\n"
        "ICE TO SEE YOU TWO: f64 YOU SET US UP 2\n" /* constants are typed: `TWO` alone would be i32 */
        "I'LL BE BACK PI * r * r * TWO\n"
        "HASTA LA VISTA, BABY\n";
    fx_run(ts, &fx, DEF, OK);
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        const AstModule *m = fx.m;
        check_guarantees(ts, &fx);
        CHECK(ts, vec_len(m->globals) == 9);
        if (vec_len(m->globals) == 9) {
            const VarDecl *b = &m->globals[0]->var, *g = &m->globals[1]->var, *c = &m->globals[3]->var;
            const VarDecl *d = &m->globals[4]->var, *e = &m->globals[6]->var, *z = &m->globals[8]->var;
            const VarDecl *f = &m->globals[7]->var;
            CHECK(ts, b->sym->kind == SYM_CONST && b->sym->type->kind == TY_I32 && b->init->cv.bits == 41);
            CHECK(ts, g->sym->kind == SYM_GLOBAL && g->sym->type->kind == TY_I64 && g->init->cv.bits == 82);
            CHECK(ts, c->init->cv.bits == 2147483647);
            CHECK(ts, d->init->cv.bits == 200);
            CHECK(ts, e->sym->type->kind == TY_I32 && e->init->cv.bits == 2);
            CHECK(ts, f->init->cv.bits == (uint64_t)INT64_MAX / 2 + 200);
            CHECK(ts, z->sym->type->kind == TY_F32 && !z->init);
            CHECK(ts, b->sym->index == 0 && g->sym->index == 1);
        }
        /* main's g is its own local; the first statement assigns the global */
        if (vec_len(m->decls) == 2) {
            const Block *body = &m->decls[0]->func.body;
            CHECK(ts, body->stmts[0]->assign.target->sym->kind == SYM_GLOBAL);
            CHECK(ts, body->stmts[3]->print.args[0]->sym->kind == SYM_VAR);
            CHECK(ts, vec_len(m->decls[1]->func.locals) == 1); /* the local constant is not a local */
        }
    }
    compiler_free(&fx.c);

    expect(ts, DEF,
           "ICE TO SEE YOU K: i32 YOU SET US UP 2147483647 GET UP 1\n"  /* 1 E0310 */
           "ICE TO SEE YOU L: u8 YOU SET US UP M GET UP 100\n"          /* 2 E0310 (typed u8 wraps) */
           "ICE TO SEE YOU M: u8 YOU SET US UP 200\n"
           "HEY CHRISTMAS TREE v: i32 YOU SET US UP 1\n"
           "ICE TO SEE YOU N YOU SET US UP v GET UP 1\n"                /* 5 E0316 */
           "HEY CHRISTMAS TREE w YOU SET US UP v\n"                     /* 6 E0316 */
           "ICE TO SEE YOU P YOU SET US UP 1 HE HAD TO SPLIT 0\n"      /* 7 E0316 */
           "ICE TO SEE YOU Q YOU SET US UP f()\n"                       /* 8 E0316 */
           "ICE TO SEE YOU R: void YOU SET US UP 1\n"                   /* 9 E0307 */
           "ICE TO SEE YOU S YOU SET US UP \"s\"\n"                     /* 10 E0302 */
           "ICE TO SEE YOU T: f32 YOU SET US UP 1e39\n"                 /* 11 E0310 */
           "ICE TO SEE YOU U YOU SET US UP 1 << 200\n"                  /* 12 E0310 (beyond 128 bits) */
           "IT'S SHOWTIME\n"
           "GET TO THE CHOPPER M HERE IS MY INVITATION 1\n"             /* 14 E0210 */
           "IT'S TURBO TIME M\n"                                        /* 15 E0210 */
           "ICE TO SEE YOU X YOU SET US UP 1\n"
           "GET TO THE CHOPPER X GET UP 1\n"                            /* 17 E0210 */
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f() GIVE THESE PEOPLE AIR i32\nI'LL BE BACK 1\nHASTA LA VISTA, BABY\n",
           "E0310:1 E0310:2 E0316:5 E0316:6 E0316:7 E0316:8 E0307:9 E0302:10 E0310:11 E0310:12 E0210:14 E0210:15 "
           "E0210:17");
    /* cycles (E0213), duplicates (E0201), W0205 */
    expect(ts, DEF,
           "ICE TO SEE YOU A YOU SET US UP B GET UP 1\n"  /* 1 */
           "ICE TO SEE YOU B YOU SET US UP C\n"
           "ICE TO SEE YOU C YOU SET US UP A\n"           /* 3 E0213 (C -> A closes the cycle) */
           "ICE TO SEE YOU S YOU SET US UP S\n"           /* 4 E0213 */
           "ICE TO SEE YOU OK YOU SET US UP A GET UP 1\n" /* silent: A is poison */
           "HEY CHRISTMAS TREE d\n"
           "HEY CHRISTMAS TREE d\n"                       /* 7 E0201 */
           "HEY CHRISTMAS TREE f\n"                       /* 8 W0205 */
           "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY f\nHASTA LA VISTA, BABY\n",
           "E0201:7 W0205:8 E0213:3 E0213:4");
    fx_run(ts, &fx, DEF,
           "ICE TO SEE YOU A YOU SET US UP B\nICE TO SEE YOU B YOU SET US UP A\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0213), "constants defined in terms of each other: A -> B -> A");
    compiler_free(&fx.c);
    /* a long dependency chain is handled iteratively: K0 = K1 + 1, ..., the
     * last one 0 (declared in the order that makes the search deepest) */
    {
        enum { N = 100000 };
        StrBuf sb;
        Arena a;
        int k;
        arena_init(&a, 0);
        strbuf_init(&sb, &a);
        for (k = 0; k < N - 1; k++) strbuf_printf(&sb, "ICE TO SEE YOU K%d: i64 YOU SET US UP K%d GET UP 1\n", k, k + 1);
        strbuf_printf(&sb, "ICE TO SEE YOU K%d: i64 YOU SET US UP 0\n", N - 1);
        strbuf_puts(&sb, "IT'S SHOWTIME\nTALK TO THE HAND K0\nYOU HAVE BEEN TERMINATED\n");
        fx_run(ts, &fx, DEF, strbuf_cstr(&sb));
        CHECK_STR(ts, codes(&fx), "");
        if (fx.sema_ok) CHECK(ts, fx.m->globals[0]->var.init->cv.bits == (uint64_t)(N - 1));
        compiler_free(&fx.c);
        arena_free(&a);
    }
    /* a chain whose every constant also mentions K0 (N back edges into one
     * component) and one long cycle: one E0213 per component, found in
     * linear time, its path abbreviated */
    {
        enum { N = 50000 };
        StrBuf sb;
        Arena a;
        int k;
        const char *m;
        arena_init(&a, 0);
        strbuf_init(&sb, &a);
        for (k = 0; k < N - 1; k++) strbuf_printf(&sb, "ICE TO SEE YOU K%d YOU SET US UP K%d GET UP K0\n", k, k + 1);
        strbuf_printf(&sb, "ICE TO SEE YOU K%d YOU SET US UP 0\n", N - 1);
        for (k = 0; k < N; k++) strbuf_printf(&sb, "ICE TO SEE YOU L%d YOU SET US UP L%d\n", k, (k + 1) % N);
        strbuf_puts(&sb, "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
        fx_run(ts, &fx, DEF, strbuf_cstr(&sb));
        CHECK_STR(ts, codes(&fx), "E0213:1 E0213:100000");
        m = vec_len(fx.c.diag.diags) == 2 ? fx.c.diag.diags[1]->msg : "";
        CHECK_STR(ts, m, "constants defined in terms of each other: L0 -> L1 -> L2 -> L3 -> L4 -> L5 -> ... (49993 "
                         "more) -> L49999 -> L0");
        compiler_free(&fx.c);
        arena_free(&a);
    }
}

static void test_m3_loops(TestState *ts) {
    Fixture fx;
    static const char OK[] =
        "IT'S SHOWTIME\n"
        "HEY CHRISTMAS TREE UNTIL YOU SET US UP 10\n"           /* 2: the contextual words are plain names */
        "HEY CHRISTMAS TREE BY: i8 YOU SET US UP -2\n"
        "HEY CHRISTMAS TREE IN YOU SET US UP UNTIL GET UP BY\n"
        "TWO WEEKS i FROM 0 UNTIL (UNTIL)\n"                     /* 5: int */
        "TALK TO THE HAND i\n"
        "CHILL\n"
        "TWO WEEKS j: u8 FROM 250 UNTIL 255 BY 10\n"             /* 8: u8, +1 */
        "CHILL\n"
        "TWO WEEKS k FROM (IN) UNTIL 0 BY (BY)\n"                /* 10: runtime sign: 0 */
        "CHILL\n"
        "TWO WEEKS m: i64 FROM 10 UNTIL 0 BY -3\n"               /* 12: -1 */
        "CHILL\n"
        "TWO WEEKS n: u64 FROM 0 UNTIL 5 BY 18446744073709551615\n" /* 14: step u64 */
        "CHILL\n"
        "HEY CHRISTMAS TREE s: u16 YOU SET US UP 2\n"
        "TWO WEEKS p FROM 0 UNTIL 9 BY s\n"                      /* 17: unsigned step: +1 */
        "CHILL\n"
        "TWO WEEKS FROM FROM 1 UNTIL 2\n"                        /* 19: a loop variable named FROM */
        "TALK TO THE HAND FROM\n"
        "CHILL\n"
        "YOU HAVE BEEN TERMINATED\n";
    fx_run(ts, &fx, DEF, OK);
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        const Stmt *f0 = find_stmt(&fx, 0, STMT_FOR, 0), *f1 = find_stmt(&fx, 0, STMT_FOR, 1);
        const Stmt *f2 = find_stmt(&fx, 0, STMT_FOR, 2), *f3 = find_stmt(&fx, 0, STMT_FOR, 3);
        const Stmt *f4 = find_stmt(&fx, 0, STMT_FOR, 4), *f5 = find_stmt(&fx, 0, STMT_FOR, 5);
        check_guarantees(ts, &fx);
        CHECK(ts, f0 && f0->for_.sym->type->kind == TY_I32 && f0->for_.step_sign == 1 && !f0->for_.by);
        CHECK(ts, f1 && f1->for_.sym->type->kind == TY_U8 && f1->for_.step_sign == 1 && f1->for_.by->type->kind == TY_I64);
        CHECK(ts, f2 && f2->for_.step_sign == 0 && f2->for_.by->type->kind == TY_I8);
        CHECK(ts, f3 && f3->for_.step_sign == -1 && f3->for_.sym->type->kind == TY_I64);
        CHECK(ts, f4 && f4->for_.by->type->kind == TY_U64 && f4->for_.step_sign == 1);
        CHECK(ts, f5 && f5->for_.step_sign == 1 && f5->for_.by->type->kind == TY_U16);
        CHECK(ts, f0 && f1 && f0->for_.loop.loop_id == 1 && f1->for_.loop.loop_id == 2);
    }
    compiler_free(&fx.c);

    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE x: f64 YOU SET US UP 1.5\n"
           "HEY CHRISTMAS TREE u: u32 YOU SET US UP 1\n"
           "HEY CHRISTMAS TREE z: i32 YOU SET US UP 0\n"
           "TWO WEEKS i FROM 0 UNTIL x\n"                    /* 5 E0414 */
           "CHILL\n"
           "TWO WEEKS i: f64 FROM 0 UNTIL 1\n"               /* 7 E0414 */
           "CHILL\n"
           "TWO WEEKS i FROM 0 UNTIL 10 BY 0\n"              /* 9 E0410 */
           "CHILL\n"
           "TWO WEEKS i FROM 0 UNTIL 10 BY 1.5\n"            /* 11 E0414 */
           "CHILL\n"
           "TWO WEEKS i FROM z UNTIL u\n"                    /* 13 E0315 */
           "CHILL\n"
           "TWO WEEKS i: u8 FROM 0 UNTIL 300\n"              /* 15 E0310 */
           "CHILL\n"
           "TWO WEEKS i: bool FROM 0 UNTIL 1\n"              /* 17 E0414 */
           "CHILL\n"
           "TWO WEEKS i FROM 0 UNTIL 3\n"
           "CHILL\n"
           "TALK TO THE HAND i\n"                            /* 21 E0202: the loop variable is gone */
           "TWO WEEKS i FROM 0 UNTIL 10 BY 5 GET DOWN 5\n"   /* 22 E0410 (folded) */
           "CHILL\n"
           "YOU HAVE BEEN TERMINATED\n",
           "E0414:5 E0414:7 E0410:9 E0414:11 E0315:13 E0310:15 E0414:17 E0202:21 E0410:22");
    /* the loop variable shadows an outer local (W0209); FROM sees the outer one */
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE i YOU SET US UP 5\nTWO WEEKS i FROM i UNTIL 10\nCHILL\n"), "W0209:3");

    /* while steps and do-while conditions live in the enclosing scope */
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE i: i64 YOU SET US UP 0\n"
           "HEY CHRISTMAS TREE f: f32 YOU SET US UP 0.0\n"
           "STICK AROUND i < 10 ONE MORE REP IT'S TURBO TIME i\n"
           "CHILL\n"
           "STICK AROUND i < 20 ONE MORE REP i GET UP 2\n"
           "CHILL\n"
           "STICK AROUND f < 2.0 ONE MORE REP f HERE IS MY INVITATION f GET UP 0.5\n"
           "CHILL\n"
           "STICK AROUND i < 30 ONE MORE REP t HERE IS MY INVITATION 1\n" /* 10 E0202 */
           "HEY CHRISTMAS TREE t YOU SET US UP 0\n"
           "CHILL\n"
           "COME ON DO IT\n"
           "HEY CHRISTMAS TREE d YOU SET US UP 1\n"
           "DO IT AGAIN d\n"                                                                /* 15 E0202 */
           "COME ON DO IT\n"
           "DO IT AGAIN f\n"                                                                /* 17 E0306 */
           "STICK AROUND i < 40 ONE MORE REP i GET UP 1.5\n"            /* 18 E0312 */
           "CHILL\n"
           "YOU HAVE BEEN TERMINATED\n",
           "E0202:10 E0202:15 E0306:17 E0312:18");

    /* labels and jumps */
    static const char JUMPS[] =
        "IT'S SHOWTIME\n"
        "HEY CHRISTMAS TREE n YOU SET US UP 0\n"
        "LET'S PARTY outer\n"
        "STICK AROUND n < 10 ONE MORE REP IT'S TURBO TIME n\n"           /* 4: loop 1 */
        "TWO WEEKS i FROM 0 UNTIL 5\n"                                   /* 5: loop 2 */
        "WHO IS YOUR DADDY AND WHAT DOES HE DO i\n"
        "MY DADDY IS 1\n"
        "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"                      /* 8: -> loop 2 */
        "MY DADDY IS 2\n"
        "GET OUT\n"                                                      /* 10: -> loop 2 */
        "MY DADDY IS 3\n"
        "DON'T DISTURB MY FRIEND HE'S DEAD TIRED outer\n"                /* 12: -> loop 1 */
        "YOU LACK DISCIPLINE\n"
        "GET OUT outer\n"                                                /* 14: -> loop 1 */
        "STOP WHINING\n"
        "CHILL\n"
        "CHILL\n"
        "LET'S PARTY again\n"
        "COME ON DO IT\n"                                                /* 19: loop 3 */
        "GET OUT again\n"
        "DO IT AGAIN @NO PROBLEMO\n"
        "YOU HAVE BEEN TERMINATED\n";
    fx_run(ts, &fx, DEF, JUMPS);
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        const Stmt *w = find_stmt(&fx, 0, STMT_WHILE, 0), *fo = find_stmt(&fx, 0, STMT_FOR, 0);
        const Stmt *dw = find_stmt(&fx, 0, STMT_DO_WHILE, 0);
        const Stmt *c0 = find_stmt(&fx, 0, STMT_CONTINUE, 0), *b0 = find_stmt(&fx, 0, STMT_BREAK, 0);
        const Stmt *c1 = find_stmt(&fx, 0, STMT_CONTINUE, 1), *b1 = find_stmt(&fx, 0, STMT_BREAK, 1);
        const Stmt *b2 = find_stmt(&fx, 0, STMT_BREAK, 2);
        check_guarantees(ts, &fx);
        CHECK(ts, w && fo && dw && c0 && b0 && c1 && b1 && b2);
        if (w && fo && dw && c0 && b0 && c1 && b1 && b2) {
            CHECK(ts, c0->jump.target == fo && b0->jump.target == fo);
            CHECK(ts, c1->jump.target == w && b1->jump.target == w && b2->jump.target == dw);
            CHECK(ts, w->while_.loop.loop_id == 1 && fo->for_.loop.loop_id == 2 && dw->do_.loop.loop_id == 3);
        }
    }
    compiler_free(&fx.c);

    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "GET OUT\n"                                              /* 2 E0508 */
           "WHO IS YOUR DADDY AND WHAT DOES HE DO 1\n"
           "MY DADDY IS 1\n"
           "GET OUT\n"                                              /* 5 E0508 */
           "STOP WHINING\n"
           "LET'S PARTY a\n"
           "STICK AROUND @I LIED\n"
           "CHILL\n"
           "STICK AROUND @I LIED\n"
           "GET OUT a\n"                                            /* 11 E0212 (a does not enclose) */
           "DON'T DISTURB MY FRIEND HE'S DEAD TIRED b\n"            /* 12 E0212 */
           "CHILL\n"
           "LET'S PARTY a\n"                                        /* 14 E0211 (the label) */
           "COME ON DO IT\n"
           "DO IT AGAIN @I LIED\n"
           "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"              /* 17 E0508 */
           "YOU HAVE BEEN TERMINATED\n",
           "E0508:2 E0508:5 E0212:11 E0212:12 E0211:14 E0508:17 W0507:3 W0507:12");
    fx_run(ts, &fx, DEF, MAIN("WHO IS YOUR DADDY AND WHAT DOES HE DO 1\nMY DADDY IS 1\nGET OUT\nSTOP WHINING\n"));
    CHECK(ts, has_note(&fx, DIAG_E0508, "a switch has no fallthrough, so nothing needs leaving: its arm ends at the "
                                        "next `MY DADDY IS`"));
    compiler_free(&fx.c);
}

static void test_m3_switch(TestState *ts) {
    Fixture fx;
    static const char OK[] =
        "ICE TO SEE YOU TEN: u8 YOU SET US UP 10\n"
        "IT'S SHOWTIME\n"
        "HEY CHRISTMAS TREE c: u8 YOU SET US UP 'a'\n"
        "WHO IS YOUR DADDY AND WHAT DOES HE DO c\n"
        "MY DADDY IS 'a', 'b'\n"
        "HEY CHRISTMAS TREE x YOU SET US UP 1\n"
        "MY DADDY IS TEN, TEN GET UP 1, @max(u8)\n"
        "HEY CHRISTMAS TREE x YOU SET US UP 2\n"        /* own scope: no E0201 */
        "YOU LACK DISCIPLINE\n"
        "TALK TO THE HAND 0\n"
        "STOP WHINING\n"
        "WHO IS YOUR DADDY AND WHAT DOES HE DO c == 'a'\n"
        "MY DADDY IS @NO PROBLEMO\n"
        "MY DADDY IS @I LIED\n"
        "STOP WHINING\n"
        "WHO IS YOUR DADDY AND WHAT DOES HE DO 7\n"     /* an untyped value: int */
        "STOP WHINING\n"
        "YOU HAVE BEEN TERMINATED\n";
    fx_run(ts, &fx, DEF, OK);
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        const Stmt *sw = find_stmt(&fx, 0, STMT_SWITCH, 0), *sw3 = find_stmt(&fx, 0, STMT_SWITCH, 2);
        check_guarantees(ts, &fx);
        if (sw) {
            CHECK(ts, sw->switch_.default_index == 2 && vec_len(sw->switch_.cases) == 3);
            CHECK(ts, sw->switch_.cases[1].values[1]->cv.bits == 11 && sw->switch_.cases[1].values[2]->cv.bits == 255);
        }
        CHECK(ts, sw3 && sw3->switch_.value->type->kind == TY_I32);
    }
    compiler_free(&fx.c);

    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE c: u8 YOU SET US UP 1\n"
           "HEY CHRISTMAS TREE v YOU SET US UP 2\n"
           "HEY CHRISTMAS TREE f: f64 YOU SET US UP 1.0\n"
           "WHO IS YOUR DADDY AND WHAT DOES HE DO c\n"
           "MY DADDY IS 1, 2\n"
           "MY DADDY IS 3, 1\n"                         /* 7 E0415 */
           "MY DADDY IS 300\n"                          /* 8 E0310 */
           "MY DADDY IS v\n"                            /* 9 E0316 */
           "MY DADDY IS 2\n"                            /* 10 E0415 */
           "MY DADDY IS 1.5\n"                          /* 11 E0302 */
           "STOP WHINING\n"
           "WHO IS YOUR DADDY AND WHAT DOES HE DO f\n"  /* 13 E0417 */
           "MY DADDY IS 1\n"
           "STOP WHINING\n"
           "WHO IS YOUR DADDY AND WHAT DOES HE DO c == 1\n"
           "MY DADDY IS 1\n"                            /* 17 E0302 (int -> bool) */
           "STOP WHINING\n"
           "YOU HAVE BEEN TERMINATED\n",
           "E0415:7 E0310:8 E0316:9 E0415:10 E0302:11 E0417:13 E0302:17");
    fx_run(ts, &fx, DEF,
           MAIN("HEY CHRISTMAS TREE c: u8 YOU SET US UP 1\nWHO IS YOUR DADDY AND WHAT DOES HE DO c\n"
                "MY DADDY IS 1\nMY DADDY IS 0 GET UP 1\nSTOP WHINING\n"));
    CHECK_STR(ts, msg_of(&fx, DIAG_E0415), "duplicate case value 1 in this switch");
    CHECK_STR(ts, pos_of(&fx, DIAG_E0415), "5:13");
    compiler_free(&fx.c);
}

static void test_m3_exit(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx, DEF,
           MAIN("HEY CHRISTMAS TREE w: i64 YOU SET US UP 300\nHEY CHRISTMAS TREE b: bool YOU SET US UP @I LIED\n"
                "I WON'T BE BACK\nI WON'T BE BACK w\nI WON'T BE BACK b\nI WON'T BE BACK 3\n"));
    CHECK_STR(ts, codes(&fx), "W0507:5");
    if (fx.sema_ok) check_guarantees(ts, &fx);
    compiler_free(&fx.c);
    expect(ts, DEF,
           MAIN("HEY CHRISTMAS TREE f: f64 YOU SET US UP 1.0\nI WON'T BE BACK f\n"), "E0302:3");
    expect(ts, DEF, MAIN("I WON'T BE BACK 3000000000\n"), "E0310:2");
    expect(ts, DEF, MAIN("I WON'T BE BACK 1.5\n"), "E0302:2");
    /* from a function too */
    expect(ts, DEF,
           "IT'S SHOWTIME\nDO IT NOW stop(2)\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY stop(code: u8)\nI WON'T BE BACK code\nHASTA LA VISTA, BABY\n",
           "");
}

/* Primary spans (line:col) of the M3 diagnostics. */
static void expect_pos(TestState *ts, const char *text, DiagCode code, const char *pos) {
    Fixture fx;
    fx_run(ts, &fx, DEF, text);
    if (strcmp(pos_of(&fx, code), pos) != 0)
        fprintf(stderr, "position of %s differs for:\n%s%s\n", diag_info(code)->id, text, render_all(&fx));
    CHECK_STR(ts, pos_of(&fx, code), pos);
    compiler_free(&fx.c);
}

static void test_m3_spans(TestState *ts) {
    /* E0310 at the literal; E0312 at the operator; E0303 at the bad operand */
    expect_pos(ts, MAIN("HEY CHRISTMAS TREE f: f32 YOU SET US UP 1e39\n"), DIAG_E0310, "2:41");
    expect_pos(ts, MAIN("HEY CHRISTMAS TREE x: f64\nTALK TO THE HAND x GET UP 1 YOU'RE FIRED I'M A COP YOU IDIOT(i8, 1)\n"),
               DIAG_E0312, "3:20"); /* the GET UP: 1 * i8 is an i8 */
    expect_pos(ts, MAIN("HEY CHRISTMAS TREE x: f64\nTALK TO THE HAND 1 << x\n"), DIAG_E0303, "3:23");
    expect_pos(ts, MAIN("HEY CHRISTMAS TREE x: f64\nBECAUSE I'M GOING TO SAY PLEASE x\nYOU HAVE NO RESPECT FOR LOGIC\n"),
               DIAG_E0306, "3:33");
    /* calls: E0207 the call, E0318 the argument, E0308 the call, E0206 the name */
    {
        expect_pos(ts, "IT'S SHOWTIME\nTALK TO THE HAND 1 GET UP f(1, 2)\nYOU HAVE BEEN TERMINATED\n" "LISTEN TO ME VERY CAREFULLY f(a: u8) GIVE THESE PEOPLE AIR u8\nI'LL BE BACK a\nHASTA LA VISTA, BABY\n",
                   DIAG_E0207, "2:27");
        expect_pos(ts, "IT'S SHOWTIME\nHEY CHRISTMAS TREE w: u16\nTALK TO THE HAND f(w)\nYOU HAVE BEEN TERMINATED\n" "LISTEN TO ME VERY CAREFULLY f(a: u8) GIVE THESE PEOPLE AIR u8\nI'LL BE BACK a\nHASTA LA VISTA, BABY\n",
                   DIAG_E0318, "3:20");
        expect_pos(ts, "IT'S SHOWTIME\nTALK TO THE HAND f(256)\nYOU HAVE BEEN TERMINATED\n" "LISTEN TO ME VERY CAREFULLY f(a: u8) GIVE THESE PEOPLE AIR u8\nI'LL BE BACK a\nHASTA LA VISTA, BABY\n",
                   DIAG_E0310, "2:20");
        expect_pos(ts, "IT'S SHOWTIME\nTALK TO THE HAND 1 GET UP v()\nYOU HAVE BEEN TERMINATED\n" "LISTEN TO ME VERY CAREFULLY v()\nHASTA LA VISTA, BABY\n",
                   DIAG_E0308, "2:27");
    }
    /* returns and flow */
    expect_pos(ts, "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\nLISTEN TO ME VERY CAREFULLY f() GIVE THESE PEOPLE AIR u8\n"
                   "I'LL BE BACK -1\nHASTA LA VISTA, BABY\n",
               DIAG_E0310, "4:14");
    expect_pos(ts, "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\nLISTEN TO ME VERY CAREFULLY f() GIVE THESE PEOPLE AIR i8\n"
                   "  TALK TO THE HAND 1\nHASTA LA VISTA, BABY\n",
               DIAG_E0501, "5:1");
    expect_pos(ts, MAIN("I WON'T BE BACK 1\n  TALK TO THE HAND 1\n"), DIAG_W0507, "3:3");
    expect_pos(ts, "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR u8\nYOU HAVE BEEN TERMINATED\n", DIAG_E0309, "2:23");
    /* globals and constants */
    expect_pos(ts, "ICE TO SEE YOU A YOU SET US UP 1 GET UP A\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n", DIAG_E0213, "1:41");
    expect_pos(ts, "HEY CHRISTMAS TREE v YOU SET US UP 1\nICE TO SEE YOU A YOU SET US UP 2 YOU'RE FIRED v\n"
                   "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n",
               DIAG_E0316, "2:47");
    expect_pos(ts, "ICE TO SEE YOU A YOU SET US UP 1\nIT'S SHOWTIME\nHE'LL LIVE A\nYOU HAVE BEEN TERMINATED\n", DIAG_E0210,
               "3:12");
    expect_pos(ts, "ICE TO SEE YOU A: i8 YOU SET US UP 100 GET UP 100 GET DOWN 1\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n",
               DIAG_E0310, "1:36");
    /* loops, jumps, switch */
    expect_pos(ts, MAIN("TWO WEEKS i FROM 0 UNTIL 9 BY 2 GET DOWN 2\nCHILL\n"), DIAG_E0410, "2:31");
    expect_pos(ts, MAIN("TWO WEEKS i FROM 0.5 UNTIL 9\nCHILL\n"), DIAG_E0414, "2:18");
    expect_pos(ts, MAIN("LET'S PARTY a\nSTICK AROUND @I LIED\nCHILL\nLET'S PARTY a\nSTICK AROUND @I LIED\nCHILL\n"), DIAG_E0211,
               "5:13");
    expect_pos(ts, MAIN("STICK AROUND @I LIED\nGET OUT nope\nCHILL\n"), DIAG_E0212, "3:9");
    expect_pos(ts, MAIN("  DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"), DIAG_E0508, "2:3");
    expect_pos(ts, MAIN("WHO IS YOUR DADDY AND WHAT DOES HE DO 1.5\nSTOP WHINING\n"), DIAG_E0417, "2:39");
    expect_pos(ts, MAIN("WHO IS YOUR DADDY AND WHAT DOES HE DO 1\nMY DADDY IS 4, 2 GET UP 2\nSTOP WHINING\n"), DIAG_E0415,
               "3:16");
    expect_pos(ts, MAIN("HEY CHRISTMAS TREE v YOU SET US UP 1\nWHO IS YOUR DADDY AND WHAT DOES HE DO 1\nMY DADDY IS 4 GET UP v\n"
                        "STOP WHINING\n"),
               DIAG_E0316, "4:22");
    expect_pos(ts, MAIN("HEY CHRISTMAS TREE x: void\n"), DIAG_E0307, "2:23");
}

int main(void) {
    TestState ts = {0, 0};
    test_full_program(&ts);
    test_duplicate_variable(&ts);
    test_undeclared_variable(&ts);
    test_methods_cannot_see_main_locals(&ts);
    test_suggestions(&ts);
    test_methods(&ts);
    test_returns(&ts);
    test_implicit_return(&ts);
    test_namespaces(&ts);
    test_c_names(&ts);
    test_scoping(&ts);
    test_literals(&ts);
    test_read_int(&ts);
    test_decl_without_init(&ts);
    test_missing_main(&ts);
    test_many_errors(&ts);
    test_resplit_fixit(&ts);
    test_legacy_load(&ts);
    test_legacy_entry(&ts);
    test_m2_decls(&ts);
    test_m2_boundaries(&ts);
    test_m2_operators(&ts);
    test_m2_statements(&ts);
    test_m2_shadowing(&ts);
    test_one_line_quotes(&ts);
    test_m3_functions(&ts);
    test_m3_returns(&ts);
    test_m3_flow(&ts);
    test_m3_floats(&ts);
    test_m3_globals(&ts);
    test_m3_loops(&ts);
    test_m3_switch(&ts);
    test_m3_exit(&ts);
    test_m3_spans(&ts);
    printf("test_sema: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
