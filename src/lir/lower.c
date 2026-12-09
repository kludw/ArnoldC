/* lower.c - AST -> LIR (statements and control flow).
 *
 * M0 lowers exactly the parser's M0 subset: IT'S SHOWTIME with
 * TALK TO THE HAND <string | integer literal>. Integer literals are the
 * legacy `int` (32-bit, LT_I32). Anything else that reaches this phase is
 * reported as E0199 rather than mis-compiled. More than one IT'S SHOWTIME is
 * E0204 (1.x only failed at class-load time, §1.1).
 */
#include "lir/lir.h"

#include "compiler.h"

typedef struct Lowerer {
    Compiler *c;
    LProgram *prog;
    LFunc *fn;
} Lowerer;

static void unsupported(Lowerer *L, Span span, const char *what) {
    Diagnostic *d = diag_report(&L->c->diag, DIAG_E0199, span, "%s are not supported yet in this milestone", what);
    diag_primary_label(&L->c->diag, d, "not supported yet");
}

/* Legacy `int` literal: two's-complement bits of the 32-bit value,
 * sign-extended to 64 bits (LE_INT stores bits interpreted per type). */
static uint64_t i32_literal_bits(const Expr *e) {
    uint32_t mag = (uint32_t)e->int_lit.magnitude; /* parser guarantees it fits */
    uint32_t u = e->int_lit.negative ? 0u - mag : mag;
    return (u & 0x80000000u) ? (uint64_t)u | 0xFFFFFFFF00000000u : (uint64_t)u;
}

static void lower_print(Lowerer *L, const Stmt *s) {
    Arena *a = &L->c->arena;
    const Expr *arg;
    LStmt *ls;
    if (s->print.kind != PRINT_LINE || vec_len(s->print.args) != 1) {
        unsupported(L, s->span, "print forms other than `TALK TO THE HAND` with one operand");
        return;
    }
    arg = s->print.args[0];
    switch (arg->kind) {
    case EXPR_STRING:
        ls = lir_stmt(a, L->fn, LS_PRINT_STR, s->span);
        ls->print_str.bytes = arg->str_lit.bytes;
        ls->print_str.len = arg->str_lit.len;
        break;
    case EXPR_INT:
        ls = lir_stmt(a, L->fn, LS_PRINT_INT, s->span);
        ls->print_int.value = lir_int(a, LT_I32, i32_literal_bits(arg));
        break;
    case EXPR_ERROR:
        return;
    default:
        unsupported(L, arg->span, "operands other than string and integer literals");
        return;
    }
    lir_stmt(a, L->fn, LS_PRINT_NEWLINE, s->span);
}

static void lower_stmt(Lowerer *L, const Stmt *s) {
    switch (s->kind) {
    case STMT_ERROR:
        return; /* already reported */
    case STMT_PRINT:
        lower_print(L, s);
        return;
    case STMT_DECL: unsupported(L, s->span, "variable declarations"); return;
    case STMT_ASSIGN: unsupported(L, s->span, "assignments"); return;
    case STMT_IF: unsupported(L, s->span, "conditionals"); return;
    case STMT_WHILE: unsupported(L, s->span, "loops"); return;
    case STMT_CALL: unsupported(L, s->span, "method calls"); return;
    case STMT_RETURN: unsupported(L, s->span, "return statements"); return;
    }
}

static LFunc *lower_main(Lowerer *L, const FuncDecl *fd) {
    Arena *a = &L->c->arena;
    LFunc *f = ARENA_NEW(a, LFunc);
    LStmt *ret;
    size_t i;
    f->name = NULL;
    f->is_main = true;
    f->ret = LT_VOID;
    f->span = fd->open_span;
    L->fn = f;
    for (i = 0; i < vec_len(fd->body.stmts); i++) {
        if (diag_should_stop(&L->c->diag)) break;
        lower_stmt(L, fd->body.stmts[i]);
    }
    ret = lir_stmt(a, f, LS_RETURN, span_is_none(fd->close_span) ? fd->open_span : fd->close_span);
    ret->ret.value = NULL;
    L->fn = NULL;
    return f;
}

LProgram *lower_program(Compiler *c, const AstModule *m) {
    Lowerer L;
    const Decl *first_main = NULL;
    size_t i;
    L.c = c;
    L.fn = NULL;
    L.prog = ARENA_NEW(&c->arena, LProgram);
    L.prog->src = m->src;
    L.prog->module_path = "";
    for (i = 0; i < vec_len(m->decls); i++) {
        const Decl *d = m->decls[i];
        switch (d->kind) {
        case DECL_MAIN:
            if (first_main) {
                Diagnostic *dg = diag_report(&c->diag, DIAG_E0204, d->func.open_span, "MORE THAN ONE IT'S SHOWTIME");
                diag_primary_label(&c->diag, dg, "second main");
                diag_label(&c->diag, dg, first_main->func.open_span, "first `IT'S SHOWTIME` here");
                break;
            }
            first_main = d;
            L.prog->main = lower_main(&L, &d->func);
            vec_push(&c->arena, L.prog->funcs, L.prog->main);
            break;
        case DECL_FUNC:
            unsupported(&L, d->func.open_span, "methods");
            break;
        }
    }
    return L.prog;
}
