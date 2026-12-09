/* check_stmt.c - pass 2: function scopes, declarations and statements.
 *
 * Scoping (Dialect.block_scopes, §1.1):
 *   default  the function scope holds the parameters and the body's own
 *            declarations; each then / else / while body opens a block
 *            scope. Redeclaring a name visible from an enclosing scope of
 *            the same function is E0201 (no shadowing of locals in M1);
 *            sibling blocks may reuse a name; a name declared in a block is
 *            not visible after it (E0202).
 *   --std=t1 one scope per function, as 1.x's one SymbolTable per method:
 *            a name declared in both branches is DUPLICATE VARIABLE, and a
 *            use after the declaring block resolves (Symbol.read_outside_block).
 * Methods never see main's locals: each function scope's parent is the
 * (empty) module scope and lookup stops at the function scope.
 */
#include <string.h>

#include "sema/sema_internal.h"
#include "util/vec.h"

bool sema_block_is_open(const Sema *s, uint32_t block_id) {
    size_t i;
    for (i = 0; i < vec_len(s->blocks); i++) {
        if (s->blocks[i] == block_id) return true;
    }
    return false;
}

static void warn_shadows_func(Sema *s, const Ident *name, bool param) {
    Symbol *fn = sema_lookup_func(s, name->name);
    Diagnostic *dg;
    if (!fn) return;
    dg = diag_report(&s->c->diag, DIAG_W0205, name->span, "`%s` has the same name as a method", name->name);
    diag_primary_label(&s->c->diag, dg, param ? "parameter declared here" : "variable declared here");
    diag_note(&s->c->diag, dg, fn->decl_span, "method `%s` declared here", name->name);
    diag_help(&s->c->diag, dg,
              "methods and variables live in separate namespaces, so `DO IT NOW %s` still calls the method; "
              "rename one of them to avoid confusion",
              name->name);
}

/* Declare a VAR or PARAM in the current scope. Returns NULL after E0201. */
static Symbol *declare_value(Sema *s, SymbolKind kind, const Ident *name, const Stmt *decl_stmt) {
    Symbol *prev, *sym;
    FuncDecl *f = &s->fn->func;
    if (!name->name) return NULL; /* only after a parse error */
    prev = scope_lookup_value(s->scope, name->name);
    if (prev) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0201, name->span, "DUPLICATE VARIABLE: %s", name->name);
        diag_note(&s->c->diag, dg, prev->decl_span,
                  prev->kind == SYM_PARAM ? "`%s` is already a parameter of this method" : "`%s` first declared here",
                  name->name);
        if (s->d.t1 && !sema_block_is_open(s, prev->block_id)) {
            diag_help(&s->c->diag, dg,
                      "--std=t1 keeps the 1.x rule that a variable belongs to the whole method; "
                      "the default dialect scopes it to its block and accepts this");
        } else if (prev->scope_id != s->scope->id) {
            diag_help(&s->c->diag, dg, "a block cannot redeclare a variable of an enclosing block; rename it");
        }
        return NULL;
    }
    sym = ARENA_NEW(&s->c->arena, Symbol);
    sym->kind = kind;
    sym->name = name->name;
    sym->decl_span = name->span;
    sym->index = (uint32_t)vec_len(f->locals);
    sym->scope_id = s->scope->id;
    sym->owner = s->fn;
    sym->decl_stmt = decl_stmt;
    sym->type = NULL;
    sym->block_id = vec_len(s->blocks) ? vec_last(s->blocks) : 0;
    scope_insert(s->scope, sym);
    vec_push(&s->c->arena, f->locals, sym);
    warn_shadows_func(s, name, kind == SYM_PARAM);
    return sym;
}

static void check_stmt(Sema *s, Stmt *st);

/* A nested block: a fresh scope by default, the current one under t1. */
static void check_block(Sema *s, Block *b, bool new_scope) {
    Scope *saved = s->scope;
    size_t i;
    if (new_scope && s->d.block_scopes) s->scope = scope_new(&s->c->arena, SCOPE_BLOCK, saved, s->next_scope_id++);
    b->scope_id = s->scope->id;
    vec_push(&s->c->arena, s->blocks, s->next_block_id++);
    for (i = 0; i < vec_len(b->stmts) && !sema_stop(s); i++) check_stmt(s, b->stmts[i]);
    (void)vec_pop(s->blocks);
    s->scope = saved;
}

static void check_decl(Sema *s, Stmt *st) {
    /* The initialiser cannot see the name being declared. */
    if (st->decl.init) sema_check_operand(s, st->decl.init, false);
    st->decl.sym = declare_value(s, SYM_VAR, &st->decl.name, st);
}

/* The 1.x class name: the file name minus its extension (ArnoldC.scala). */
static const char *legacy_class_name(Sema *s) {
    const char *path = s->m->src ? s->m->src->path : NULL, *base, *dot, *p;
    if (!path) return "<file>";
    base = path;
    for (p = path; *p; p++)
        if (*p == '/') base = p + 1;
    dot = strrchr(base, '.');
    if (!dot || dot == base) return base;
    return arena_printf(&s->c->arena, "%.*s", (int)(dot - base), base);
}

static void check_return(Sema *s, Stmt *st) {
    const FuncDecl *f = &s->fn->func;
    bool returns_value = s->fn->kind == DECL_FUNC && f->returns_value;
    Diagnostic *dg;
    if (st->ret.value) sema_check_operand(s, st->ret.value, false);
    if (s->d.t1 && s->fn->kind == DECL_MAIN && !st->ret.value) {
        /* ReturnNode asked the symbol table for the current method, which in
         * main is the class (file) name: no such method, a compile error. */
        const char *cls = legacy_class_name(s);
        dg = diag_report(&s->c->diag, DIAG_E0109, st->span,
                         "`I'LL BE BACK` in `IT'S SHOWTIME` is not part of ArnoldC 1.x (--std=t1)");
        diag_primary_label(&s->c->diag, dg, "not available under --std=t1");
        diag_note(&s->c->diag, dg, span_none(), "1.x rejected it with `METHOD: %s NOT DECLARED!`", cls);
        diag_help(&s->c->diag, dg, "the default dialect accepts it and ends the program here");
        return;
    }
    if (st->ret.value && !returns_value) {
        dg = diag_report(&s->c->diag, DIAG_E0503, st->span, "VOID METHOD: %s CANNOT RETURN AN ARGUMENT",
                         sema_func_name(s->fn));
        diag_label(&s->c->diag, dg, st->ret.value->span, "this value has nowhere to go");
        if (s->fn->kind == DECL_FUNC) {
            diag_help(&s->c->diag, dg, "add `GIVE THESE PEOPLE AIR` to the header of `%s`, or drop the value",
                      sema_func_name(s->fn));
        } else {
            diag_help(&s->c->diag, dg, "`IT'S SHOWTIME` returns nothing; use a bare `I'LL BE BACK`");
        }
    } else if (!st->ret.value && returns_value) {
        dg = diag_report(&s->c->diag, DIAG_E0503, st->span, "NON VOID METHOD: %s MUST RETURN AN ARGUMENT",
                         sema_func_name(s->fn));
        diag_note(&s->c->diag, dg, f->returns_span, "`%s` returns a value (`GIVE THESE PEOPLE AIR`)",
                  sema_func_name(s->fn));
        diag_help(&s->c->diag, dg, "write `I'LL BE BACK <value>`");
    }
}

static void check_stmt(Sema *s, Stmt *st) {
    size_t i;
    if (!st) return;
    switch (st->kind) {
    case STMT_ERROR:
        break;
    case STMT_DECL:
        check_decl(s, st);
        break;
    case STMT_ASSIGN:
        if (st->assign.target) {
            if (st->assign.target->kind == EXPR_NAME) sema_resolve_value(s, st->assign.target, false);
            else sema_check_value(s, st->assign.target);
        }
        if (st->assign.value) sema_check_value(s, st->assign.value);
        break;
    case STMT_PRINT:
        for (i = 0; i < vec_len(st->print.args); i++) {
            Expr *a = st->print.args[i];
            if (a && a->kind != EXPR_STRING) sema_check_operand(s, a, false);
        }
        break;
    case STMT_IF:
        if (st->if_.cond) sema_check_operand(s, st->if_.cond, false);
        check_block(s, &st->if_.then_block, true);
        if (st->if_.has_else) check_block(s, &st->if_.else_block, true);
        else st->if_.else_block.scope_id = s->scope->id;
        break;
    case STMT_WHILE:
        if (st->while_.cond) sema_check_operand(s, st->while_.cond, false);
        check_block(s, &st->while_.body, true);
        break;
    case STMT_CALL:
        sema_check_call_stmt(s, st);
        break;
    case STMT_RETURN:
        check_return(s, st);
        break;
    }
}

void sema_check_func(Sema *s, Decl *d) {
    FuncDecl *f = &d->func;
    size_t i;
    s->fn = d;
    f->locals = NULL;
    s->fn_scope = scope_new(&s->c->arena, SCOPE_FUNC, s->module_scope, s->next_scope_id++);
    s->scope = s->fn_scope;
    vec_clear(s->blocks);
    /* Parameters live in the function scope, in the body's lexical block. */
    vec_push(&s->c->arena, s->blocks, s->next_block_id);
    for (i = 0; i < vec_len(f->params); i++) {
        Param *p = &f->params[i];
        p->sym = declare_value(s, SYM_PARAM, &p->name, NULL);
    }
    vec_clear(s->blocks);
    /* The body shares the function scope (its declarations sit next to the
     * parameters, so a variable named like a parameter is E0201, as in 1.x). */
    check_block(s, &f->body, false);
    s->fn = NULL;
    s->fn_scope = NULL;
    s->scope = NULL;
}
