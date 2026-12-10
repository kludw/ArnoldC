/* lower.c - AST -> LIR: functions, statements and control flow (the M1 and
 * M2 contracts at the top of lir.h; expressions and chains are in
 * lower_expr.c).
 *
 * Input: a module that passed sema_check (sema.h G1-G8, S1-S12). Lowering
 * never reports user errors and never reads the dialect: scoping, literal
 * truncation, typing and every legacy error are settled by sema. It reports
 * only E0199 for M3+ constructs (typed parameters and return values) and
 * E0699 if a sema guarantee does not hold.
 *
 * Shape of the output (JVM behaviour of the 1.x ast/ Scala nodes it replaces):
 *   - one LFunc per Decl in source order, all created (name, ret, params)
 *     before any body so calls can target later methods;
 *   - every local of a function (params first) in FuncDecl.locals order, so
 *     LLocalId == Symbol.index, with the LType of its Symbol.type (legacy:
 *     i32); C locals are function-wide and zero-initialised by emit_c (block
 *     scoping and shadowing are purely a sema matter: a shadowing local is
 *     just another local with the same name, LVar.dup);
 *   - if / else-if / while as branches, labels and jumps; only labels that
 *     something jumps to are created (an unused C label breaks -Wall -Werror);
 *   - assignments: chain (lower_chain), one-line (value, then store),
 *     compound / IT'S TURBO TIME / HE'LL LIVE (load the target into a temp,
 *     then the right-hand side, then store: §4.2 address-value-store order);
 *   - prints: every argument is evaluated first, left to right, then one
 *     print per argument (to stdout, or stderr for DILLON!), then the newline
 *     unless WHISPER TO THE HAND;
 *   - every function ends with a return at its closing line: `return 1`
 *     for a value-returning method (the ICONST_1/IRETURN fallthrough of
 *     MethodNode.scala), a bare return otherwise.
 */
#include <string.h>

#include "lir/lower_internal.h"
#include "sema/types.h"

LType ltype_of(const struct Type *t) {
    if (!t) return LT_VOID;
    switch (t->kind) {
    case TY_BOOL: return LT_BOOL;
    case TY_I8: return LT_I8;
    case TY_I16: return LT_I16;
    case TY_I32: return LT_I32;
    case TY_I64: return LT_I64;
    case TY_ISIZE: return LT_ISIZE;
    case TY_U8: return LT_U8;
    case TY_U16: return LT_U16;
    case TY_U32: return LT_U32;
    case TY_U64: return LT_U64;
    case TY_USIZE: return LT_USIZE;
    default: return LT_VOID;
    }
}

void lower_unsupported(Lowerer *L, Span span, const char *what) {
    Diagnostic *d = diag_report(&L->c->diag, DIAG_E0199, span, "%s are not supported yet in this milestone", what);
    diag_primary_label(&L->c->diag, d, "not supported yet");
}

void lower_ice(Lowerer *L, Span span, const char *what) {
    Diagnostic *d = diag_report(&L->c->diag, DIAG_E0699, span, "lowering: %s", what);
    diag_help(&L->c->diag, d, "this is a compiler bug; please report it with the source file");
}

LType lower_sym_ltype(const Symbol *sym) {
    LType t = sym && sym->type ? ltype_of(sym->type) : LT_I32;
    return t == LT_VOID ? LT_I32 : t;
}

static void lower_block(Lowerer *L, const Block *b);

static Arena *arena(Lowerer *L) { return &L->c->arena; }

/* x at type `to` (sema already made every conversion explicit, S3/S5; this
 * only guards the statement boundary). */
static LExpr *coerce(Lowerer *L, LType to, LExpr *x) {
    if (!x || x->type == to || to == LT_VOID) return x;
    return lir_conv(arena(L), to, x);
}

static void set_local_id(Lowerer *L, LLocalId id, LExpr *value, Span span) {
    LStmt *s = lir_stmt(arena(L), L->fn, LS_SET_LOCAL, span);
    s->set_local.dst = id;
    s->set_local.value = coerce(L, L->fn->locals[id].type, value);
}

static void set_local(Lowerer *L, const Expr *target, LExpr *value, Span span) {
    LLocalId id = lower_name_local(L, target);
    if (id == UINT32_MAX) return;
    set_local_id(L, id, value, span);
}

/* Lower vals[i] = args[i] left to right; a value is saved into a temp when a
 * LATER argument needs statements (§4.2 order). EXPR_STRING arguments (print)
 * give NULL. Returns a vec of the same length. */
static LExpr **lower_args(Lowerer *L, Expr *const *args, size_t n) {
    LExpr **vals = NULL;
    size_t i, last_stmts = 0; /* 1 + index of the last argument needing statements */
    for (i = 0; i < n; i++)
        if (lower_needs_stmts(args[i])) last_stmts = i + 1;
    for (i = 0; i < n; i++) {
        LExpr *v = NULL;
        if (args[i] && args[i]->kind != EXPR_STRING) {
            v = lower_expr(L, args[i]);
            if (i + 1 < last_stmts) v = lower_spill(L, v);
        }
        vec_push(arena(L), vals, v);
    }
    return vals;
}

static void lower_decl(Lowerer *L, const Stmt *s) {
    const Symbol *sym = s->decl.sym;
    LType t;
    LExpr *v;
    if (!sym || sym->kind != SYM_VAR || sym->index >= vec_len(L->fn->locals) ||
        L->fn->locals[sym->index].name != sym->name) {
        lower_ice(L, s->span, "declaration without its local (sema guarantee G2)");
        return;
    }
    t = L->fn->locals[sym->index].type;
    /* Always store: a declaration inside a loop body re-initialises the
     * variable on every iteration (JVM: SIPUSH/ISTORE each time), and the
     * no-initialiser form means zero. */
    v = s->decl.init ? lower_expr(L, s->decl.init) : lir_int(arena(L), t, 0);
    set_local_id(L, (LLocalId)sym->index, v, s->span);
}

static bool compound_op_ok(BinOp op) {
    switch (op) {
    case BIN_ADD: case BIN_SUB: case BIN_MUL: case BIN_DIV: case BIN_MOD:
    case BIN_BITAND: case BIN_BITOR: case BIN_BITXOR: case BIN_SHL: case BIN_SHR:
        return true;
    default:
        return false;
    }
}

/* target OP= value (value NULL: IT'S TURBO TIME / HE'LL LIVE, i.e. 1):
 * load the target, then the right-hand side, then store (§4.2). */
static void lower_compound(Lowerer *L, const Stmt *s) {
    Arena *a = arena(L);
    BinOp op = s->assign.op;
    LLocalId id = lower_name_local(L, s->assign.target);
    LType t;
    LExpr *old, *rhs, *v;
    if (id == UINT32_MAX) return;
    if (!compound_op_ok(op) || (s->assign.form != ASSIGN_COMPOUND && op != BIN_ADD && op != BIN_SUB) ||
        (s->assign.form == ASSIGN_COMPOUND) != (s->assign.value != NULL)) {
        lower_ice(L, s->span, "malformed compound assignment (sema guarantee S5)");
        return;
    }
    t = L->fn->locals[id].type;
    if (s->assign.form != ASSIGN_COMPOUND && !ltype_is_int(t)) {
        lower_ice(L, s->span, "increment of a non-integer variable (sema guarantee S5)");
        return;
    }
    old = lower_spill(L, lir_local(a, L->fn, id));
    if (s->assign.value) {
        rhs = lower_expr(L, s->assign.value);
        if (op != BIN_SHL && op != BIN_SHR) rhs = coerce(L, t, rhs);
    } else {
        rhs = lir_int(a, t, 1);
    }
    v = lir_binary_at(a, op, t, old, rhs, s->assign.op_span);
    if (op == BIN_DIV || op == BIN_MOD) v = lower_spill(L, v); /* alone in its own LS_SET_TEMP */
    set_local_id(L, id, v, s->span);
}

static void lower_assign(Lowerer *L, const Stmt *s) {
    switch (s->assign.form) {
    case ASSIGN_CHAIN: {
        LLocalId id = lower_name_local(L, s->assign.target);
        LTempId t;
        if (id == UINT32_MAX) return;
        t = lower_chain(L, s->assign.value, L->fn->locals[id].type);
        if (!t) return;
        set_local_id(L, id, lir_temp(arena(L), L->fn, t), s->span);
        return;
    }
    case ASSIGN_ONE_LINE:
        if (!s->assign.value) break;
        set_local(L, s->assign.target, lower_expr(L, s->assign.value), s->span);
        return;
    case ASSIGN_COMPOUND:
    case ASSIGN_INC:
    case ASSIGN_DEC:
        lower_compound(L, s);
        return;
    }
    lower_ice(L, s->span, "malformed assignment");
}

static void lower_print(Lowerer *L, const Stmt *s) {
    Arena *a = arena(L);
    LPrintStream stream = s->print.kind == PRINT_STDERR ? LPRINT_STDERR : LPRINT_STDOUT;
    size_t i, n = vec_len(s->print.args);
    LExpr **vals;
    LStmt *ls;
    if (n == 0) {
        lower_ice(L, s->span, "print without an argument");
        return;
    }
    vals = lower_args(L, s->print.args, n);
    for (i = 0; i < n; i++) {
        const Expr *arg = s->print.args[i];
        if (!vals[i]) {
            ls = lir_stmt(a, L->fn, LS_PRINT_STR, s->span);
            ls->print_str.bytes = arg->str_lit.bytes;
            ls->print_str.len = arg->str_lit.len;
            ls->print_str.stream = stream;
        } else {
            /* PrintNode.scala: println(I) for every non-string operand;
             * M2: decimal per signedness, bool as 1/0 */
            ls = lir_stmt(a, L->fn, LS_PRINT_INT, s->span);
            ls->print_int.value = vals[i];
            ls->print_int.stream = stream;
        }
    }
    if (s->print.kind != PRINT_NO_NEWLINE) lir_stmt(a, L->fn, LS_PRINT_NEWLINE, s->span)->print_nl.stream = stream;
}

static void branch(Lowerer *L, Span span, LExpr *cond, LLabelId t, LLabelId f) {
    LStmt *s = lir_stmt(arena(L), L->fn, LS_BRANCH, span);
    s->branch.cond = cond;
    s->branch.if_true = t;
    s->branch.if_false = f;
}

static void label(Lowerer *L, Span span, LLabelId id) {
    lir_stmt(arena(L), L->fn, LS_LABEL, span)->label = id;
}

static void jump(Lowerer *L, Span span, LLabelId id) {
    lir_stmt(arena(L), L->fn, LS_JUMP, span)->label = id;
}

/* Span for a block-closing label: the closer phrase when there is one. */
static Span or_stmt(Span s, const Stmt *st) { return span_is_none(s) ? st->span : s; }

/* if / else-if / else. An else-if arm (BULLSHIT BECAUSE I'M GOING TO SAY
 * PLEASE) is the single STMT_IF of else_block and lowers like any if there:
 * its condition is evaluated only when the earlier ones were false. */
static void lower_if(Lowerer *L, const Stmt *s) {
    /* an else-if chain is lowered iteratively (its arms do not nest in the
     * source, so a long chain must not recurse once per arm); the LIR is
     * exactly that of the nested ifs: each arm's end label is placed, in
     * reverse order, after the innermost arm */
    LLabelId *ends = NULL;
    Span *end_spans = NULL;
    size_t i;
    for (;;) {
        const Block *eb = &s->if_.else_block;
        LExpr *cond = lower_cond(L, s->if_.cond);
        LLabelId lthen = lir_new_label(L->fn);
        LLabelId lelse = s->if_.has_else ? lir_new_label(L->fn) : 0;
        LLabelId lend = lir_new_label(L->fn);
        const Stmt *next;
        vec_push(arena(L), ends, lend);
        vec_push(arena(L), end_spans, or_stmt(s->if_.end_span, s));
        branch(L, s->span, cond, lthen, s->if_.has_else ? lelse : lend);
        label(L, s->span, lthen);
        lower_block(L, &s->if_.then_block);
        if (!s->if_.has_else) break;
        {
            Span es = or_stmt(s->if_.else_span, s);
            jump(L, es, lend);
            label(L, es, lelse);
        }
        next = vec_len(eb->stmts) == 1 && eb->stmts[0]->kind == STMT_IF && eb->stmts[0]->if_.is_else_if
                   ? eb->stmts[0]
                   : NULL;
        if (!next) {
            lower_block(L, eb);
            break;
        }
        if (diag_should_stop(&L->c->diag)) break;
        s = next;
        L->stmt_span = s->span; /* as lower_stmt would set it */
    }
    for (i = vec_len(ends); i > 0; i--) label(L, end_spans[i - 1], ends[i - 1]);
}

static void lower_while(Lowerer *L, const Stmt *s) {
    LLabelId lhead = lir_new_label(L->fn);
    LLabelId lbody = lir_new_label(L->fn);
    LLabelId lend = lir_new_label(L->fn);
    Span end = or_stmt(s->while_.end_span, s);
    label(L, s->span, lhead);
    /* the condition's statements (if any) run on every iteration */
    branch(L, s->span, lower_cond(L, s->while_.cond), lbody, lend);
    label(L, s->span, lbody);
    lower_block(L, &s->while_.body);
    jump(L, end, lhead);
    label(L, end, lend);
}

static void lower_call_stmt(Lowerer *L, const Stmt *s) {
    Arena *a = arena(L);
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
        /* the panic for bad input names the I WANT TO ASK YOU ... phrase */
        if (target) dst = lir_new_temp(a, L->fn, LT_I32);
        ls = lir_stmt(a, L->fn, LS_READ_INT, span_is_none(call->span) ? s->span : call->span);
        ls->read_int.dst = dst;
    } else if (call->kind == EXPR_CALL) {
        const Symbol *fs = call->call.callee ? call->call.callee->sym : NULL;
        const LFunc *callee;
        LExpr **args;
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
        /* GET YOUR ASS TO MARS: a local target has no address to compute
         * first (§4.2); the arguments are evaluated left to right */
        args = lower_args(L, call->call.args, vec_len(call->call.args));
        for (i = 0; i < vec_len(args); i++) args[i] = coerce(L, callee->locals[i].type, args[i]);
        if (target) dst = lir_new_temp(a, L->fn, callee->ret);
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
    if (s->ret.value) v = coerce(L, L->fn->ret, lower_expr(L, s->ret.value));
    ls = lir_stmt(arena(L), L->fn, LS_RETURN, s->span);
    ls->ret.value = v;
}

static void lower_stmt(Lowerer *L, const Stmt *s) {
    L->stmt_span = s->span;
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
        if (sym->type && ltype_of(sym->type) == LT_VOID)
            lower_ice(L, sym->decl_span, "local without a concrete scalar type (sema guarantee S6)");
        lir_add_local(a, f, sym->name, lower_sym_ltype(sym), sym->decl_span, sym->kind == SYM_PARAM);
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
    L.stmt_span = span_none();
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
