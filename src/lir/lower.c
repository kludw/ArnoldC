/* lower.c - AST -> LIR: functions, statements and control flow (the M1
 * contract at the top of lir.h; atoms and chains are in lower_expr.c).
 *
 * Input: a module that passed sema_check (sema.h G1-G7). Lowering never
 * reports user errors and never reads the dialect: scoping, literal
 * truncation and every legacy error are settled by sema. It reports only
 * E0199 for M2+ node kinds (which the M1 parser does not build) and E0699
 * if a sema guarantee does not hold.
 *
 * Shape of the output (JVM behaviour of the 1.x ast/ Scala nodes it replaces):
 *   - one LFunc per Decl in source order, all created (name, ret, params)
 *     before any body so calls can target later methods;
 *   - every local of a function (params first) in FuncDecl.locals order, so
 *     LLocalId == Symbol.index; C locals are function-wide and zero-
 *     initialised by emit_c (block scoping is purely a sema matter);
 *   - if/while as branches, labels and jumps; only labels that something
 *     jumps to are created (an unused C label breaks -Wall -Werror);
 *   - every function ends with a return at its closing line: `return 1`
 *     for a value-returning method (the ICONST_1/IRETURN fallthrough of
 *     MethodNode.scala), a bare return otherwise.
 */
#include <string.h>

#include "lir/lower_internal.h"

void lower_unsupported(Lowerer *L, Span span, const char *what) {
    Diagnostic *d = diag_report(&L->c->diag, DIAG_E0199, span, "%s are not supported yet in this milestone", what);
    diag_primary_label(&L->c->diag, d, "not supported yet");
}

void lower_ice(Lowerer *L, Span span, const char *what) {
    Diagnostic *d = diag_report(&L->c->diag, DIAG_E0699, span, "lowering: %s", what);
    diag_help(&L->c->diag, d, "this is a compiler bug; please report it with the source file");
}

static void lower_block(Lowerer *L, const Block *b);

static void set_local(Lowerer *L, const Expr *target, LExpr *value, Span span) {
    LLocalId id = lower_name_local(L, target);
    LStmt *s;
    if (id == UINT32_MAX) return;
    s = lir_stmt(&L->c->arena, L->fn, LS_SET_LOCAL, span);
    s->set_local.dst = id;
    s->set_local.value = value;
}

static void lower_decl(Lowerer *L, const Stmt *s) {
    const Symbol *sym = s->decl.sym;
    LStmt *ls;
    if (s->decl.type) {
        lower_unsupported(L, s->decl.type->span, "typed declarations");
        return;
    }
    if (!sym || sym->kind != SYM_VAR || sym->index >= vec_len(L->fn->locals) ||
        L->fn->locals[sym->index].name != sym->name) {
        lower_ice(L, s->span, "declaration without its local (sema guarantee G2)");
        return;
    }
    /* Always store: a declaration inside a loop body re-initialises the
     * variable on every iteration (JVM: SIPUSH/ISTORE each time), and the
     * no-initialiser form (default dialect) means zero. */
    ls = lir_stmt(&L->c->arena, L->fn, LS_SET_LOCAL, s->span);
    ls->set_local.dst = (LLocalId)sym->index;
    ls->set_local.value = s->decl.init ? lower_atom(L, s->decl.init) : lir_int(&L->c->arena, LT_I32, 0);
}

static void lower_assign(Lowerer *L, const Stmt *s) {
    LTempId t;
    if (s->assign.form != ASSIGN_CHAIN) {
        lower_unsupported(L, s->span, "one-line and compound assignments");
        return;
    }
    t = lower_chain(L, s->assign.value);
    if (!t) return;
    set_local(L, s->assign.target, lir_temp(&L->c->arena, L->fn, t), s->span);
}

static void lower_print(Lowerer *L, const Stmt *s) {
    Arena *a = &L->c->arena;
    const Expr *arg;
    LStmt *ls;
    if (s->print.kind != PRINT_LINE) {
        lower_unsupported(L, s->span, "print forms other than `TALK TO THE HAND`");
        return;
    }
    if (vec_len(s->print.args) != 1) {
        lower_unsupported(L, s->span, "`TALK TO THE HAND` with several operands");
        return;
    }
    arg = s->print.args[0];
    if (arg->kind == EXPR_STRING) {
        ls = lir_stmt(a, L->fn, LS_PRINT_STR, s->span);
        ls->print_str.bytes = arg->str_lit.bytes;
        ls->print_str.len = arg->str_lit.len;
    } else {
        /* PrintNode.scala: println(I) for every non-string operand */
        LExpr *v = lower_atom(L, arg);
        ls = lir_stmt(a, L->fn, LS_PRINT_INT, s->span);
        ls->print_int.value = v;
    }
    lir_stmt(a, L->fn, LS_PRINT_NEWLINE, s->span);
}

static void branch(Lowerer *L, Span span, LExpr *cond, LLabelId t, LLabelId f) {
    LStmt *s = lir_stmt(&L->c->arena, L->fn, LS_BRANCH, span);
    s->branch.cond = cond;
    s->branch.if_true = t;
    s->branch.if_false = f;
}

static void label(Lowerer *L, Span span, LLabelId id) {
    lir_stmt(&L->c->arena, L->fn, LS_LABEL, span)->label = id;
}

static void jump(Lowerer *L, Span span, LLabelId id) {
    lir_stmt(&L->c->arena, L->fn, LS_JUMP, span)->label = id;
}

/* Span for a block-closing label: the closer phrase when there is one. */
static Span or_stmt(Span s, const Stmt *st) { return span_is_none(s) ? st->span : s; }

static void lower_if(Lowerer *L, const Stmt *s) {
    LExpr *cond = lower_atom(L, s->if_.cond);
    LLabelId lthen = lir_new_label(L->fn);
    LLabelId lelse = s->if_.has_else ? lir_new_label(L->fn) : 0;
    LLabelId lend = lir_new_label(L->fn);
    Span end = or_stmt(s->if_.end_span, s);
    branch(L, s->span, cond, lthen, s->if_.has_else ? lelse : lend);
    label(L, s->span, lthen);
    lower_block(L, &s->if_.then_block);
    if (s->if_.has_else) {
        Span es = or_stmt(s->if_.else_span, s);
        jump(L, es, lend);
        label(L, es, lelse);
        lower_block(L, &s->if_.else_block);
    }
    label(L, end, lend);
}

static void lower_while(Lowerer *L, const Stmt *s) {
    LLabelId lhead = lir_new_label(L->fn);
    LLabelId lbody = lir_new_label(L->fn);
    LLabelId lend = lir_new_label(L->fn);
    Span end = or_stmt(s->while_.end_span, s);
    label(L, s->span, lhead);
    branch(L, s->span, lower_atom(L, s->while_.cond), lbody, lend);
    label(L, s->span, lbody);
    lower_block(L, &s->while_.body);
    jump(L, end, lhead);
    label(L, end, lend);
}

static void lower_call_stmt(Lowerer *L, const Stmt *s) {
    Arena *a = &L->c->arena;
    const Expr *call = s->call.call;
    const Expr *target = s->call.target;
    LTempId dst = 0;
    LStmt *ls;
    size_t i;
    if (!call) {
        lower_ice(L, s->span, "call statement without a call");
        return;
    }
    if (call->kind == EXPR_READ_INT) {
        /* the panic for bad input names the I WANT TO ASK YOU ... line */
        if (target) dst = lir_new_temp(a, L->fn, LT_I32);
        ls = lir_stmt(a, L->fn, LS_READ_INT, span_is_none(call->span) ? s->span : call->span);
        ls->read_int.dst = dst;
    } else if (call->kind == EXPR_CALL) {
        const Symbol *fs = call->call.callee ? call->call.callee->sym : NULL;
        const LFunc *callee;
        LExpr **args = NULL;
        if (!fs || fs->kind != SYM_FUNC || fs->index >= vec_len(L->m->decls) || !L->by_decl[fs->index] ||
            L->by_decl[fs->index]->is_main) {
            lower_ice(L, call->span, "call to an unresolved method (sema guarantee G3)");
            return;
        }
        callee = L->by_decl[fs->index];
        if (vec_len(call->call.args) != callee->nparams || (target && callee->ret == LT_VOID)) {
            lower_ice(L, call->span, "call does not match the method's signature (sema guarantee G4)");
            return;
        }
        for (i = 0; i < vec_len(call->call.args); i++) vec_push(a, args, lower_atom(L, call->call.args[i]));
        if (target) dst = lir_new_temp(a, L->fn, LT_I32);
        ls = lir_stmt(a, L->fn, LS_CALL, s->span);
        ls->call.dst = dst;
        ls->call.callee = callee;
        ls->call.args = args;
    } else {
        lower_ice(L, call->span, "call statement without a call");
        return;
    }
    if (target) set_local(L, target, lir_temp(a, L->fn, dst), s->span);
}

static void lower_return(Lowerer *L, const Stmt *s) {
    LStmt *ls;
    LExpr *v = NULL;
    if ((s->ret.value != NULL) != (L->fn->ret != LT_VOID)) {
        lower_ice(L, s->span, "return does not match the function (sema guarantee G5)");
        return;
    }
    if (s->ret.value) v = lower_atom(L, s->ret.value);
    ls = lir_stmt(&L->c->arena, L->fn, LS_RETURN, s->span);
    ls->ret.value = v;
}

static void lower_stmt(Lowerer *L, const Stmt *s) {
    switch (s->kind) {
    case STMT_ERROR: lower_ice(L, s->span, "error node reached lowering (sema guarantee G7)"); return;
    case STMT_DECL: lower_decl(L, s); return;
    case STMT_ASSIGN: lower_assign(L, s); return;
    case STMT_PRINT: lower_print(L, s); return;
    case STMT_IF: lower_if(L, s); return;
    case STMT_WHILE: lower_while(L, s); return;
    case STMT_CALL: lower_call_stmt(L, s); return;
    case STMT_RETURN: lower_return(L, s); return;
    }
}

static void lower_block(Lowerer *L, const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) {
        if (diag_should_stop(&L->c->diag)) return;
        lower_stmt(L, b->stmts[i]);
    }
}

/* Create the LFunc for a declaration: name, return type and every local
 * (params first), so that calls can target it before its body is lowered. */
static LFunc *declare_func(Lowerer *L, const Decl *d, bool is_main) {
    Arena *a = &L->c->arena;
    const FuncDecl *fd = &d->func;
    LFunc *f = ARENA_NEW(a, LFunc);
    size_t i;
    f->name = is_main ? NULL : fd->name.name;
    f->is_main = is_main;
    f->ret = !is_main && fd->returns_value ? LT_I32 : LT_VOID;
    f->span = fd->open_span;
    if (fd->ret_type) lower_unsupported(L, fd->ret_type->span, "typed return values");
    for (i = 0; i < vec_len(fd->params); i++)
        if (fd->params[i].type) lower_unsupported(L, fd->params[i].type->span, "typed parameters");
    for (i = 0; i < vec_len(fd->locals); i++) {
        const Symbol *sym = fd->locals[i];
        if (!sym || sym->index != i || (i < vec_len(fd->params)) != (sym->kind == SYM_PARAM)) {
            lower_ice(L, fd->open_span, "inconsistent locals table (sema guarantee G2)");
            break;
        }
        lir_add_local(a, f, sym->name, LT_I32, sym->decl_span, sym->kind == SYM_PARAM);
    }
    f->nparams = vec_len(fd->params);
    if (vec_len(f->locals) < f->nparams) {
        lower_ice(L, fd->open_span, "parameters missing from the locals table (sema guarantee G2)");
        f->nparams = vec_len(f->locals);
    }
    return f;
}

static void lower_body(Lowerer *L, const Decl *d, LFunc *f) {
    const FuncDecl *fd = &d->func;
    Span end = span_is_none(fd->close_span) ? fd->open_span : fd->close_span;
    LStmt *ret;
    L->fn = f;
    L->decl = d;
    lower_block(L, &fd->body);
    /* Fallthrough: the legacy ICONST_1/IRETURN for value-returning methods
     * (W0502 is sema's), RETURN otherwise. Emitted even after an explicit
     * return (dead code is harmless in C). */
    ret = lir_stmt(&L->c->arena, f, LS_RETURN, end);
    ret->ret.value = f->ret == LT_VOID ? NULL : lir_int(&L->c->arena, LT_I32, 1);
    L->fn = NULL;
    L->decl = NULL;
}

LProgram *lower_program(Compiler *c, const AstModule *m) {
    Lowerer L;
    const Decl *main_decl = m->main;
    size_t i, n = vec_len(m->decls);
    L.c = c;
    L.m = m;
    L.fn = NULL;
    L.decl = NULL;
    L.prog = ARENA_NEW(&c->arena, LProgram);
    L.prog->src = m->src;
    L.prog->module_path = "";
    L.by_decl = n ? ARENA_NEW_ARRAY(&c->arena, LFunc *, n) : NULL;
    /* Without sema (unit tests of the M0 subset) m->main is unset: the
     * first IT'S SHOWTIME is the main, as sema would decide (G1). */
    for (i = 0; !main_decl && i < n; i++)
        if (m->decls[i]->kind == DECL_MAIN) main_decl = m->decls[i];
    for (i = 0; i < n; i++) {
        const Decl *d = m->decls[i];
        if (d->kind == DECL_MAIN && d != main_decl) continue; /* E0204 (sema); never reached from the driver */
        L.by_decl[i] = declare_func(&L, d, d->kind == DECL_MAIN);
        vec_push(&c->arena, L.prog->funcs, L.by_decl[i]);
        if (d == main_decl) L.prog->main = L.by_decl[i];
    }
    for (i = 0; i < n; i++) {
        if (m->decls[i] == m->legacy_entry && L.by_decl[i]) L.prog->legacy_entry = L.by_decl[i];
        if (diag_should_stop(&c->diag)) break;
        if (L.by_decl[i]) lower_body(&L, m->decls[i], L.by_decl[i]);
    }
    if (m->load_failure) {
        L.prog->load_failure = compiler_intern(c, m->load_failure, strlen(m->load_failure));
        L.prog->load_failure_span = m->load_failure_span;
    }
    return L.prog;
}
