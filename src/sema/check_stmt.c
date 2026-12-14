/* check_stmt.c - pass 2: function scopes, declarations and statements.
 *
 * Scoping (Dialect.block_scopes, §1.1, decision (b)):
 *   default  the function scope holds the parameters and the body's own
 *            declarations; each then / else / while body opens a block
 *            scope. A declaration in a nested block whose name is visible
 *            from an enclosing block of the same function (or is a
 *            parameter) SHADOWS it, with warning W0209; a redeclaration in
 *            the same scope (including the body's top level against a
 *            parameter) is E0201 DUPLICATE VARIABLE; sibling blocks may
 *            reuse a name; a name declared in a block is not visible after
 *            it (E0202).
 *   --std=t1 one scope per function, as 1.x's one SymbolTable per method:
 *            a name declared in both branches is DUPLICATE VARIABLE, and a
 *            use after the declaring block resolves (Symbol.read_outside_block).
 * Methods never see main's locals: each function scope's parent is the
 * (empty) module scope and lookup stops at the function scope.
 *
 * Typing of statements (sema.h M2 TYPING RULES, S4-S8):
 *   STMT_DECL    `x: T [YOU SET US UP e]` -> T (e converted to T); `x YOU
 *                SET US UP e` -> e's type (untyped -> int); `x` -> int.
 *                The initialiser is checked before the name is declared.
 *   STMT_ASSIGN  chain: sema_check_chain; one-line: value -> target type;
 *                compound `x OP e`: typed as the binary `x OP e`, whose
 *                operand type must be x's own (E0302 otherwise; shifts: the
 *                count keeps its type); IT'S TURBO TIME / HE'LL LIVE: an
 *                integer variable (E0303).
 *   STMT_PRINT   each argument: a string literal, bool or an integer
 *                (untyped: int / i64 / u64).
 *   STMT_IF / STMT_WHILE   conditions -> bool (truthiness; E0306).
 *   STMT_RETURN  value -> the function's return type (M3: FuncSig.ret).
 *   --std=t1     the parser rejects every M2-only form (E0109); when it
 *                reported nothing, sema re-checks the statement shapes
 *                (defensive, Sema.t1_guard).
 *
 * M3 (sema.h "M3 TYPING RULES"):
 *   ICE TO SEE YOU   a local SYM_CONST (block scope, not in locals) whose
 *                    initialiser is a constant expression (sema_const_expr)
 *   TWO WEEKS        bounds and step in the enclosing scope, then a loop
 *                    scope holding the fresh loop variable, then the body's
 *                    block scope; E0414 / E0410 / step_sign
 *   ONE MORE REP     the step assignment, in the enclosing scope
 *   COME ON DO IT    body block scope; DO IT AGAIN's condition afterwards,
 *                    in the enclosing scope
 *   loops / jumps    Sema.loops (enclosing loops), LoopInfo.loop_id per
 *                    function in opener order, labels unique per function
 *                    (E0211), GET OUT / DON'T DISTURB ... resolve to an
 *                    enclosing loop (E0212 / E0508), never to a switch
 *   switch           value bool / integer (E0417), case values constant
 *                    (E0316), converted (E0310 / E0302), distinct (E0415),
 *                    each case body its own scope
 *   I WON'T BE BACK  code: integer or bool, converted to i32
 *
 * M4 (sema.h "M4 TYPING RULES"): declarations of `const` / `volatile`
 * objects and of pointer, array, slice and str types (brace literals and
 * @PLAIN ZERO as initialisers), assignment / compound / ++ / -- targets of
 * the lvalue grammar (writable places: E0324 / E0325, pointer += n),
 * printing pointers (W0409) and str values (E0337 for arrays and slices),
 * YOU'VE JUST BEEN ERASED (E0338), and W0509 for returning a local's
 * address.
 */
#include <string.h>

#include "front/operators.h"
#include "sema/comptime.h"
#include "sema/sema_internal.h"
#include "util/vec.h"

bool sema_block_is_open(const Sema *s, uint32_t block_id) {
    size_t i;
    for (i = 0; i < vec_len(s->blocks); i++) {
        if (s->blocks[i] == block_id) return true;
    }
    return false;
}

/* Declare a VAR, PARAM or (M3) local CONST of type `type` in the current
 * scope. Returns NULL after E0201. A CONST is not appended to locals. */
static Symbol *declare_value(Sema *s, SymbolKind kind, const Ident *name, const Stmt *decl_stmt, const Type *type) {
    Symbol *prev, *sym;
    FuncDecl *f = &s->fn->func;
    if (!name->name) return NULL; /* only after a parse error */
    {
        /* M5 E0217: inside a function a name that is a type is always the
         * type (`T{...}`, `T.X`, scope.h). The variable is still declared,
         * poisoned, so its uses report nothing more (one cause, one
         * error) */
        Symbol *ty = sema_lookup_type(s, name->name);
        if (ty) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0217, name->span, "`%s` is the name of a type",
                                         name->name);
            diag_primary_label(&s->c->diag, dg, "a %s cannot be named like a type",
                               kind == SYM_PARAM ? "parameter" : kind == SYM_CONST ? "constant" : "variable");
            diag_note(&s->c->diag, dg, ty->decl_span, "type `%s` declared here", name->name);
            diag_help(&s->c->diag, dg, "rename the %s (types and values share the top-level namespace)",
                      kind == SYM_PARAM ? "parameter" : kind == SYM_CONST ? "constant" : "variable");
            type = s->t_poison;
        }
    }
    /* M6 E0603: `name.x` would name the module */
    (void)sema_report_qualifier_clash(s, name, kind == SYM_PARAM   ? "a parameter"
                                               : kind == SYM_CONST ? "a local constant"
                                                                   : "a local variable");
    prev = scope_lookup_value(s->scope, name->name);
    if (prev && prev->scope_id == 0) prev = NULL; /* M3: a local shadows a global silently (M5: a type: E0217) */
    if (prev && prev->scope_id == s->scope->id) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0201, name->span, "DUPLICATE VARIABLE: %s", name->name);
        diag_note(&s->c->diag, dg, prev->decl_span,
                  prev->kind == SYM_PARAM ? "`%s` is already a parameter of this method" : "`%s` first declared here",
                  name->name);
        if (s->d.t1 && !sema_block_is_open(s, prev->block_id)) {
            diag_help(&s->c->diag, dg,
                      "--std=t1 keeps the 1.x rule that a variable belongs to the whole method; "
                      "the default dialect scopes it to its block and accepts this");
        } else if (s->d.t1 && vec_len(s->blocks) > 1) {
            diag_help(&s->c->diag, dg,
                      "--std=t1 keeps the 1.x rule that a variable belongs to the whole method; the default dialect "
                      "lets a nested block shadow it (warning W0209)");
        }
        return NULL;
    }
    if (prev) {
        /* default dialect: a nested block shadows an enclosing block's
         * variable or a parameter (decision (b)) */
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_W0209, name->span, "`%s` shadows a %s of an enclosing block",
                                     name->name, prev->kind == SYM_PARAM ? "parameter" : "variable");
        diag_primary_label(&s->c->diag, dg, "this `%s` hides the outer one until the end of its block", name->name);
        diag_note(&s->c->diag, dg, prev->decl_span, "shadowed `%s` declared here", name->name);
        diag_help(&s->c->diag, dg, "rename one of them if that is not intended; -Wno-shadow silences this");
    }
    sym = ARENA_NEW(&s->c->arena, Symbol);
    sym->kind = kind;
    sym->name = name->name;
    sym->decl_span = name->span;
    sym->index = kind == SYM_CONST ? UINT32_MAX : (uint32_t)vec_len(f->locals);
    sym->scope_id = s->scope->id;
    sym->owner = s->fn;
    sym->decl_stmt = decl_stmt;
    sym->type = type;
    sym->block_id = vec_len(s->blocks) ? vec_last(s->blocks) : 0;
    if (decl_stmt && decl_stmt->kind == STMT_DECL) sym->var = &decl_stmt->decl;
    scope_insert(s->scope, sym);
    if (kind != SYM_CONST) vec_push(&s->c->arena, f->locals, sym);
    sema_warn_shadows_func(s, name, kind == SYM_PARAM ? "parameter declared here"
                                    : kind == SYM_CONST ? "constant declared here"
                                                        : "variable declared here");
    return sym;
}

static void check_stmt(Sema *s, Stmt *st);

static void open_scope(Sema *s) {
    if (s->d.block_scopes) s->scope = scope_new(&s->c->arena, SCOPE_BLOCK, s->scope, s->next_scope_id++);
}

/* A nested block: a fresh scope by default, the current one under t1. */
static void check_block(Sema *s, Block *b, bool new_scope) {
    Scope *saved = s->scope;
    size_t i;
    if (new_scope) open_scope(s);
    b->scope_id = s->scope->id;
    vec_push(&s->c->arena, s->blocks, s->next_block_id++);
    for (i = 0; i < vec_len(b->stmts) && !sema_stop(s); i++) check_stmt(s, b->stmts[i]);
    (void)vec_pop(s->blocks);
    s->scope = saved;
}

/* ---- --std=t1 guard ------------------------------------------------------------------ */

static bool t1_legacy_operand(const Expr *e) {
    if (!e) return true;
    if (e->parens) return false;
    switch (e->kind) {
    case EXPR_INT:
        return e->int_lit.form == INTLIT_DEC;
    case EXPR_BOOL:
    case EXPR_NAME:
    case EXPR_ERROR:
        return true;
    default:
        return false;
    }
}

static void t1_reject(Sema *s, Span span, const char *what) {
    Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0109, span, "%s is not part of ArnoldC 1.x (--std=t1)", what);
    diag_primary_label(&s->c->diag, dg, "not available under --std=t1");
    diag_help(&s->c->diag, dg, "the default dialect accepts it");
}

/* Under t1 (when the parser let it through): is this statement a 1.x shape?
 * Reports E0109 once and returns false otherwise. */
static bool t1_check(Sema *s, const Stmt *st) {
    size_t i;
    const char *what = NULL;
    Span at = st->span;
    if (!s->t1_guard) return true;
    switch (st->kind) {
    case STMT_DECL:
        if (st->decl.type) what = "a typed declaration";
        else if (!st->decl.init_next_line || !t1_legacy_operand(st->decl.init)) what = "this initialiser";
        break;
    case STMT_ASSIGN:
        if (st->assign.form != ASSIGN_CHAIN) what = "this assignment form";
        else if (st->assign.value && st->assign.value->kind == EXPR_CHAIN) {
            const Expr *ch = st->assign.value;
            if (!t1_legacy_operand(ch->chain.init)) what = "an expression operand";
            for (i = 0; i < vec_len(ch->chain.steps) && !what; i++)
                if (!t1_legacy_operand(ch->chain.steps[i].operand) || binop_prec(ch->chain.steps[i].op) == PREC_NONE ||
                    ch->chain.steps[i].op >= BIN_NE)
                    what = "this chain step";
        }
        break;
    case STMT_PRINT:
        if (st->print.kind != PRINT_LINE) what = "this print statement";
        else if (vec_len(st->print.args) != 1) what = "printing several values";
        else if (st->print.args[0]->kind != EXPR_STRING && !t1_legacy_operand(st->print.args[0]))
            what = "an expression operand";
        break;
    case STMT_IF:
        if (st->if_.is_else_if) what = "`BULLSHIT BECAUSE I'M GOING TO SAY PLEASE`";
        else if (!t1_legacy_operand(st->if_.cond)) what = "an expression condition";
        break;
    case STMT_WHILE:
        if (!t1_legacy_operand(st->while_.cond)) what = "an expression condition";
        break;
    case STMT_RETURN:
        if (!t1_legacy_operand(st->ret.value)) what = "an expression operand";
        break;
    case STMT_CALL:
        if (st->call.call && st->call.call->kind == EXPR_CALL) {
            const Expr *c = st->call.call;
            if (c->call.form == CALL_PAREN) what = "`DO IT NOW f(a, b)`";
            for (i = 0; i < vec_len(c->call.args) && !what; i++)
                if (!t1_legacy_operand(c->call.args[i])) what = "an expression argument";
        }
        break;
    case STMT_ERROR:
        break;
    case STMT_FOR:
    case STMT_DO_WHILE:
    case STMT_BREAK:
    case STMT_CONTINUE:
    case STMT_SWITCH:
    case STMT_EXIT:
    case STMT_FREE: /* M4 */
        what = "this statement"; /* M3 / M4 forms: the parser reports E0109 first */
        break;
    }
    if (!what) return true;
    t1_reject(s, at, what);
    return false;
}

/* ---- statements ------------------------------------------------------------------------- */

/* M4: ICE TO SEE YOU constants stay scalar (E0199). */
static bool const_type_ok(Sema *s, const VarDecl *v, const Type *T, Span at) {
    Diagnostic *dg;
    if (!T || type_is_poison(T) || sema_scalar_t(T)) return true; /* M5: enums too */
    dg = diag_report(&s->c->diag, DIAG_E0199, at, "constants of type `%s` are not supported yet", type_name(T));
    diag_primary_label(&s->c->diag, dg, "`ICE TO SEE YOU` holds a bool, an integer or a float");
    diag_help(&s->c->diag, dg, "use a variable: `HEY CHRISTMAS TREE %s: %s YOU SET US UP ...`",
              v->name.name ? v->name.name : "x", type_name(T));
    return false;
}

static void check_decl(Sema *s, Stmt *st) {
    VarDecl *v = &st->decl;
    const Type *T = NULL;
    bool bad_type = false;
    if (v->type) {
        /* M4: a variable may be `const T` / `volatile T`; a constant not */
        T = v->is_const ? sema_value_type(s, v->type, "a constant") : sema_object_type(s, v->type, "a variable");
        bad_type = type_is_poison(T);
        if (v->is_const && !bad_type && !const_type_ok(s, v, T, v->type->span)) bad_type = true;
        if (bad_type) T = NULL;
    }
    if (v->is_const) {
        /* M3: a local ICE TO SEE YOU (the parser requires an initialiser) */
        Target t;
        memset(&t, 0, sizeof t);
        t.kind = TGT_INIT;
        t.type = T;
        t.span = v->type ? v->type->span : v->name.span;
        if (v->init && !bad_type) {
            T = sema_const_expr(s, &v->init, T ? &t : NULL);
            if (!v->type && !const_type_ok(s, v, T, v->init->span)) T = NULL;
        }
        if (!T || bad_type) T = s->t_poison;
        v->sym = declare_value(s, SYM_CONST, &v->name, st, T);
        return;
    }
    /* The initialiser cannot see the name being declared. */
    if (v->init) {
        if (T) {
            Target t;
            memset(&t, 0, sizeof t);
            t.kind = TGT_INIT;
            t.type = type_unqual(T); /* initialising a `const` object is no assignment */
            t.span = v->type ? v->type->span : v->name.span;
            sema_expr_to(s, &v->init, &t); /* M4: a brace literal for an array */
        } else if (!bad_type) {
            /* inference: untyped constants and @-literals infer `int` (M3:
             * untyped floats `f64`; M4: string literals `str`, @PLAIN ZERO
             * and brace literals E0332) */
            sema_expr(s, v->init);
            sema_default(s, &v->init, false);
            T = v->init->type ? v->init->type : s->t_poison;
        } else {
            Expr *saved = s->brace_ok;
            s->brace_ok = v->init; /* the type had the error */
            sema_expr(s, v->init);
            s->brace_ok = saved;
            if (!v->init->type) v->init->type = s->t_poison;
        }
        sema_fold(s, v->init);
    } else if (!T && !bad_type) {
        T = s->t_int; /* legacy: `int`, zero-initialised */
    }
    if (!T) T = s->t_poison;
    /* M5: @align(n) on a local: at least its type's alignment */
    if (v->attrs.align && !type_is_poison(T))
        (void)sema_fold_align(s, &v->attrs, type_unqual(T)->align,
                              arena_printf(&s->c->arena, "`%s`", type_name(type_unqual(T))));
    v->sym = declare_value(s, SYM_VAR, &v->name, st, T);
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

/* M4 W0509: `I'LL BE BACK &x` (or &x[i], or the local array x as a slice)
 * for a local or parameter x of this function: the object dies at the
 * return. Only this direct form (no escape analysis). */
static void warn_return_local(Sema *s, const Expr *v) {
    const Expr *e = v, *obj;
    const Symbol *sym;
    Diagnostic *dg;
    if (!v || !v->type || type_is_poison(v->type)) return;
    for (;;) { /* pointer conversions keep the address */
        if (e->kind == EXPR_CONV && type_is_ptr(e->type) && e->conv.operand && type_is_ptr(e->conv.operand->type))
            e = e->conv.operand;
        else if (e->kind == EXPR_CAST && type_is_ptr(e->type) && e->cast.operand && type_is_ptr(e->cast.operand->type))
            e = e->cast.operand;
        else break;
    }
    if (e->kind == EXPR_UNARY && e->unary.op == UN_ADDR) obj = e->unary.operand;
    else if (e->kind == EXPR_CONV && type_is_slice(e->type) && e->conv.operand && type_is_array(e->conv.operand->type))
        obj = e->conv.operand;
    else if (e->kind == EXPR_SLICE && e->slice.base && type_is_array(e->slice.base->type)) obj = e->slice.base;
    else return;
    sym = sema_place_root(obj);
    if (!sym || (sym->kind != SYM_VAR && sym->kind != SYM_PARAM) || sym->owner != s->fn) return;
    dg = diag_report(&s->c->diag, DIAG_W0509, v->span, "returning the address of %s `%s`",
                     sym->kind == SYM_PARAM ? "parameter" : "local variable", sym->name);
    diag_primary_label(&s->c->diag, dg, "`%s` no longer exists when the function has returned", sym->name);
    diag_note(&s->c->diag, dg, sym->decl_span, "`%s` declared here", sym->name);
    diag_help(&s->c->diag, dg, "return the value itself, allocate it with `REMEMBER IT FOR YOU WHOLESALE`, or let the "
                               "caller pass a pointer in");
}

static void check_return(Sema *s, Stmt *st) {
    const FuncDecl *f = &s->fn->func;
    const FuncSig *sig = f->sig;
    const Type *rt = sig ? sig->ret : s->t_void;
    bool returns_value = !type_is_void(rt);
    Diagnostic *dg;
    if (st->ret.value) {
        if (returns_value) {
            Target t;
            memset(&t, 0, sizeof t);
            t.kind = TGT_RETURN;
            t.type = rt;
            t.span = f->ret_type ? f->ret_type->span : f->returns_span;
            t.fname = sema_func_name(s->fn);
            sema_expr_to(s, &st->ret.value, &t); /* M4: a brace literal for an array result */
        } else {
            Expr *saved = s->brace_ok;
            s->brace_ok = st->ret.value; /* E0503 below is the one error */
            sema_expr(s, st->ret.value);
            s->brace_ok = saved;
            if (!st->ret.value->type || st->ret.value->type->kind == TY_UNTYPED_ZERO)
                st->ret.value->type = s->t_poison;
            else sema_default(s, &st->ret.value, false);
        }
        sema_fold(s, st->ret.value);
        if (returns_value) warn_return_local(s, st->ret.value);
    }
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
        } else if (s->d.t1) {
            /* --std=t1 has no exit status line (E0109) */
            diag_help(&s->c->diag, dg, "`IT'S SHOWTIME` returns nothing; use a bare `I'LL BE BACK`");
        } else {
            diag_help(&s->c->diag, dg,
                      "`IT'S SHOWTIME` returns nothing; use a bare `I'LL BE BACK`, or add `GIVE THESE PEOPLE AIR "
                      "i32` after `IT'S SHOWTIME` to return an exit status");
        }
    } else if (!st->ret.value && returns_value) {
        dg = diag_report(&s->c->diag, DIAG_E0503, st->span, "NON VOID METHOD: %s MUST RETURN AN ARGUMENT",
                         sema_func_name(s->fn));
        diag_note(&s->c->diag, dg, f->returns_span, "`%s` returns `%s` (`GIVE THESE PEOPLE AIR`)",
                  sema_func_name(s->fn), type_name(rt));
        diag_help(&s->c->diag, dg, "write `I'LL BE BACK <value>`");
    }
}

/* I WON'T BE BACK [code]: any integer or bool code, converted to i32 (C
 * conversion; an untyped constant must fit, E0310). */
static void check_exit(Sema *s, Stmt *st) {
    Expr **pc = &st->exit_.code;
    const Type *t;
    if (!*pc) return;
    t = sema_expr(s, *pc);
    if (type_is_poison(t)) return;
    if ((sema_pending_t(t) && t->kind != TY_UNTYPED_FLOAT) || t->kind == TY_UNTYPED_ZERO) {
        Target tg;
        memset(&tg, 0, sizeof tg);
        tg.kind = TGT_INIT;
        tg.type = s->t_int;
        tg.span = span_none();
        sema_coerce(s, pc, &tg);
    } else if (type_is_integer(t) || type_is_bool(t)) {
        if (t != s->t_int) {
            Expr *c = ast_new_expr(&s->c->arena, EXPR_CONV, (*pc)->span);
            c->type = s->t_int;
            c->conv.operand = *pc;
            *pc = c;
        }
    } else {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0302, (*pc)->span,
                                     "mismatched types: the exit status of `I WON'T BE BACK` must be an integer, not %s",
                                     t->kind == TY_UNTYPED_STR ? "a string literal"
                                     : t->kind == TY_UNTYPED_FLOAT ? "an untyped floating-point constant"
                                                                   : arena_printf(&s->c->arena, "`%s`", type_name(t)));
        diag_primary_label(&s->c->diag, dg, "this is not an integer");
        if (type_is_float(t) || t->kind == TY_UNTYPED_FLOAT)
            diag_help(&s->c->diag, dg, "convert it: `I'M A COP YOU IDIOT(i32, %s)`",
                      sema_span_text(s, (*pc)->span));
        (*pc)->type = s->t_poison;
        return;
    }
    sema_fold(s, *pc);
}

static const char *assign_op_text(Sema *s, const Stmt *st) {
    const char *t = sema_span_text(s, st->assign.op_span);
    if (strcmp(t, "?") != 0) return t;
    return binop_c_symbol(st->assign.op);
}

/* M5 E0322: moving a pointer to an opaque record (its size is unknown). */
static void report_opaque_step(Sema *s, Span at, const Type *pt) {
    const Type *o = type_unqual(pt->elem);
    Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0322, at, "cannot move `%s`: `%s` is an opaque record",
                                 type_name(pt), type_name(o));
    diag_primary_label(&s->c->diag, dg, "`%s` has no known size", type_name(o));
    if (o->rec && !span_is_none(o->rec->span))
        diag_note(&s->c->diag, dg, o->rec->span, "`%s` is declared opaque (`I'M A FRIEND OF SARAH CONNOR`) here",
                  type_name(o));
}

/* GET TO THE CHOPPER x OP e: typed as the binary x OP e, stored back into x. */
static void check_compound(Sema *s, Stmt *st, const Target *t) {
    Expr *target = st->assign.target;
    const Type *T = t->type, *vt;
    BinOp op = st->assign.op;
    OpClass k = binop_class(op);
    OpTyping ty;
    DiagCode err = DIAG_E0303;
    bool bad_rhs = false;
    Diagnostic *dg;
    vt = sema_expr(s, st->assign.value);
    if (!binop_compound_ok(op)) return; /* E0115, reported by the parser */
    if (!T || type_is_poison(T) || type_is_poison(vt)) return;
    if (type_is_ptr(T) && type_is_opaque(type_unqual(T->elem)) && (op == BIN_ADD || op == BIN_SUB)) { /* M5 */
        report_opaque_step(s, st->assign.op_span, T);
        return;
    }
    if (type_is_ptr(T)) {
        /* M4 (S41): p += n / p -= n move by n elements; n keeps its integer
         * type (an untyped constant is an isize) */
        if ((op == BIN_ADD || op == BIN_SUB) && !type_is_void_ptr(T) &&
            (type_is_integer(vt) || vt->kind == TY_UNTYPED_INT)) {
            if (vt->kind == TY_UNTYPED_INT)
                sema_coerce(s, &st->assign.value, &(Target){TGT_ASSIGN, s->t_isize, span_none(), NULL, NULL, NULL});
            return;
        }
        dg = diag_report(&s->c->diag, DIAG_E0303, st->assign.op_span, "`%s` is not defined for `%s` and %s",
                         assign_op_text(s, st), type_name(T), sema_tdesc(s, vt));
        diag_label(&s->c->diag, dg, target->span, "this is `%s`", type_name(T));
        diag_label(&s->c->diag, dg, st->assign.value->span, "this is %s", sema_tdesc(s, vt));
        if (type_is_void_ptr(T))
            diag_help(&s->c->diag, dg, "`*void` has no element size; cast it to `*u8` to move by bytes");
        else
            diag_help(&s->c->diag, dg, "a pointer moves by an integer number of elements with `GET UP` / `GET DOWN`");
        return;
    }
    if (!conv_binary(s->tt, op, T, vt, &ty, &err, &bad_rhs)) {
        Expr *bad = bad_rhs ? st->assign.value : target;
        const Type *bt = bad_rhs ? vt : T;
        if (err == DIAG_E0312) {
            dg = diag_report(&s->c->diag, DIAG_E0312, st->assign.op_span,
                             "cannot mix floating-point and integer operands in `%s`: `%s` and %s",
                             assign_op_text(s, st), type_name(T),
                             vt->kind == TY_UNTYPED_FLOAT ? "an untyped floating-point constant"
                                                          : arena_printf(&s->c->arena, "`%s`", type_name(vt)));
            diag_label(&s->c->diag, dg, target->span, "this is `%s`", type_name(T));
            diag_label(&s->c->diag, dg, st->assign.value->span, "this is %s",
                       vt->kind == TY_UNTYPED_FLOAT ? "an untyped floating-point constant"
                                                    : arena_printf(&s->c->arena, "`%s`", type_name(vt)));
            diag_help(&s->c->diag, dg, "convert the right-hand side: `I'M A COP YOU IDIOT(%s, %s)`", sema_spell_type(s, T, NULL),
                      sema_span_text(s, st->assign.value->span));
            return;
        }
        if (err == DIAG_E0303) {
            dg = diag_report(&s->c->diag, DIAG_E0303, bad->span, "`%s` is not defined for %s", assign_op_text(s, st),
                             bt->kind == TY_UNTYPED_STR ? "a string literal"
                                                        : arena_printf(&s->c->arena, "`%s`", type_name(bt)));
            diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(bt));
        } else {
            dg = diag_report(&s->c->diag, err, st->assign.op_span,
                             err == DIAG_E0315 ? "cannot mix signed and unsigned operands in `%s`: `%s` and `%s`"
                                               : "mismatched operand types in `%s`: `%s` and `%s`",
                             assign_op_text(s, st), type_name(T), type_name(vt));
            diag_label(&s->c->diag, dg, target->span, "this is `%s`", type_name(T));
            diag_label(&s->c->diag, dg, st->assign.value->span, "this is `%s`", type_name(vt));
            diag_help(&s->c->diag, dg, "convert the right-hand side: `I'M A COP YOU IDIOT(%s, %s)`", sema_spell_type(s, T, NULL),
                      sema_span_text(s, st->assign.value->span));
        }
        return;
    }
    if (k == OPC_SHIFT) {
        sema_coerce(s, &st->assign.value, &(Target){TGT_ASSIGN, ty.rhs, span_none(), NULL, NULL, NULL});
        return;
    }
    /* M6: a c_* target mixed with a fixed-width operand of the same width
     * and signedness computes in the other type (conv_common), which
     * converts back implicitly (c_int GET UP i32, c_long YOU'RE FIRED i64):
     * both have one LIR type, so the step is the same as for T itself */
    if (ty.lhs != T && !(type_is_integer(ty.lhs) && type_is_integer(T) && conv_implicit(ty.lhs, T))) {
        dg = diag_report(&s->c->diag, DIAG_E0302, st->assign.value->span,
                         "mismatched types: `%s %s %s` computes in `%s`, which cannot be stored in `%s`",
                         sema_span_text(s, target->span), assign_op_text(s, st),
                         sema_span_text(s, st->assign.value->span), type_name(ty.lhs), type_name(T));
        diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(vt));
        diag_label(&s->c->diag, dg, target->span, "this is `%s`", type_name(T));
        if (t->sym) diag_note(&s->c->diag, dg, t->sym->decl_span, "`%s` declared here", t->sym->name);
        diag_help(&s->c->diag, dg, "convert the right-hand side: `I'M A COP YOU IDIOT(%s, %s)`", sema_spell_type(s, T, NULL),
                  sema_span_text(s, st->assign.value->span));
        return;
    }
    sema_coerce(s, &st->assign.value, t);
}

static void check_assign(Sema *s, Stmt *st) {
    Expr *target = st->assign.target;
    Symbol *sym = NULL;
    Target t;
    bool reads = st->assign.form == ASSIGN_COMPOUND || st->assign.form == ASSIGN_INC || st->assign.form == ASSIGN_DEC;
    memset(&t, 0, sizeof t);
    t.kind = TGT_ASSIGN;
    t.type = s->t_poison;
    t.span = span_none();
    if (target) {
        if (target->kind == EXPR_NAME) {
            sym = sema_resolve_value(s, target, reads);
            t.type = target->type;
            t.span = target->span;
            t.sym = sym;
            if (sema_reject_const_target(s, target, sym)) {
                t.type = s->t_poison; /* E0210: the value is still checked */
                sym = NULL;
            }
        } else {
            /* M4: any place of the lvalue grammar (*p, a[i], (expr)[i] ...) */
            sema_expr(s, target);
            sema_fold(s, target);
            t.type = target->type ? target->type : s->t_poison;
            t.span = target->span;
            t.sym = sema_place_root(target);
        }
        /* M4 (S28): a writable place (E0324 / E0325); the value is still checked */
        if (!type_is_poison(t.type) && !sema_check_writable(s, target, "assign to")) t.type = s->t_poison;
    }
    switch (st->assign.form) {
    case ASSIGN_CHAIN:
        if (st->assign.value && st->assign.value->kind == EXPR_CHAIN) sema_check_chain(s, st->assign.value, &t);
        else if (st->assign.value) sema_expr(s, st->assign.value);
        break;
    case ASSIGN_ONE_LINE:
        if (!st->assign.value) break;
        sema_expr_to(s, &st->assign.value, &t); /* M4: a brace literal into an array */
        break;
    case ASSIGN_COMPOUND:
        if (!st->assign.value) break;
        check_compound(s, st, &t);
        break;
    case ASSIGN_INC:
    case ASSIGN_DEC:
        if (target && type_is_ptr(t.type) && type_is_opaque(type_unqual(t.type->elem))) { /* M5 */
            report_opaque_step(s, st->assign.op_span, t.type);
            break;
        }
        /* M4: also a pointer to a non-void type (one element) */
        if (target && !type_is_poison(t.type) && !type_is_integer(t.type) && !type_is_float(t.type) &&
            !(type_is_ptr(t.type) && !type_is_void_ptr(t.type))) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0303, target->span,
                                         "`%s` needs a numeric variable or a pointer; `%s` is `%s`",
                                         sema_span_text(s, st->assign.op_span),
                                         sym ? sym->name : sema_span_text(s, target->span), type_name(t.type));
            diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(t.type));
            if (t.sym) diag_note(&s->c->diag, dg, t.sym->decl_span, "`%s` declared here", t.sym->name);
            if (type_is_void_ptr(t.type))
                diag_help(&s->c->diag, dg, "`*void` has no element size; cast it to `*u8` to move by bytes");
        }
        break;
    }
    if (st->assign.value) sema_fold(s, st->assign.value);
    if (st->assign.form == ASSIGN_COMPOUND && st->assign.value && binop_class(st->assign.op) == OPC_SHIFT &&
        binop_compound_ok(st->assign.op) && target && !type_is_poison(t.type))
        sema_check_shift_count(s, st->span,
                               arena_printf(&s->c->arena, "%s %s %s", sema_span_text(s, target->span),
                                            assign_op_text(s, st), sema_span_text(s, st->assign.value->span)),
                               st->assign.op, t.type, st->assign.value);
}

/* S8 / S24 / S39: a string literal, a scalar, a pointer (hex; W0409 for
 * bytes) or a str (its bytes); arrays and slices are E0337. */
static void check_print(Sema *s, Stmt *st) {
    size_t i;
    for (i = 0; i < vec_len(st->print.args); i++) {
        Expr **pa = &st->print.args[i];
        const Type *t;
        Diagnostic *dg;
        if (!*pa) continue;
        if ((*pa)->kind == EXPR_INTRINSIC && !comptime_rewrite_intrinsic(s->c, *pa, s->build)) { /* M6: @os ... */
            (*pa)->type = s->t_poison;
            continue;
        }
        if ((*pa)->kind == EXPR_STRING) {
            (*pa)->type = s->t_ustr;
            continue;
        }
        t = sema_expr(s, *pa);
        if (t && t->kind == TY_UNTYPED_STR) {
            dg = diag_report(&s->c->diag, DIAG_E0303, (*pa)->span, "cannot print this expression");
            diag_primary_label(&s->c->diag, dg, "this is a string literal");
            continue;
        }
        sema_default(s, pa, true); /* M4: @PLAIN ZERO is E0332 there */
        t = (*pa)->type;
        if (type_is_array(t) || type_is_slice(t)) {
            const Type *el = t->elem;
            dg = diag_report(&s->c->diag, DIAG_E0337, (*pa)->span, "cannot print a value of type `%s`", type_name(t));
            diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(t));
            diag_note(&s->c->diag, dg, span_none(), "arrays and slices have no automatic formatting");
            if (type_is_slice(t) && el && el->kind == TY_U8)
                diag_help(&s->c->diag, dg, "print the bytes as text: `I'M A COP YOU IDIOT(str, %s)`",
                          sema_span_text(s, (*pa)->span));
            else if (type_is_array(t) && el && el->kind == TY_U8)
                diag_help(&s->c->diag, dg, "print the bytes as text: `I'M A COP YOU IDIOT(str, %s[:])`",
                          sema_span_text(s, (*pa)->span));
            else
                diag_help(&s->c->diag, dg, "print the elements in a loop: `TWO WEEKS i FROM 0 UNTIL %s.len`",
                          sema_span_text(s, (*pa)->span));
            (*pa)->type = s->t_poison;
            continue;
        }
        if (type_is_record(t) || type_is_fn(t)) { /* M5 (S56) */
            dg = diag_report(&s->c->diag, DIAG_E0337, (*pa)->span, "cannot print a value of type `%s`", type_name(t));
            diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(t));
            if (type_is_fn(t) && (*pa)->kind == EXPR_NAME && (*pa)->sym && (*pa)->sym->kind == SYM_FUNC) {
                diag_note(&s->c->diag, dg, (*pa)->sym->decl_span, "`%s` is a method; its name is a function value",
                          (*pa)->sym->name);
                if (!type_is_void(t->elem)) /* a void function returns nothing to print */
                    diag_help(&s->c->diag, dg, "to print what it returns, call it: `%s(%s)`", (*pa)->sym->name,
                              t->nparams ? "..." : "");
            } else if (type_is_fn(t)) {
                diag_note(&s->c->diag, dg, span_none(), "function values have no printed form");
            } else {
                diag_note(&s->c->diag, dg, span_none(), "records and unions have no automatic formatting");
                diag_help(&s->c->diag, dg, "print their fields: `TALK TO THE HAND %s.x`", sema_span_text(s, (*pa)->span));
            }
            (*pa)->type = s->t_poison;
            continue;
        }
        if (type_is_ptr(t) && type_unqual(t->elem)->kind == TY_C_CHAR) { /* M6 (S65) */
            dg = diag_report(&s->c->diag, DIAG_W0409, (*pa)->span, "printing `%s` prints its address, not text",
                             type_name(t));
            diag_primary_label(&s->c->diag, dg, "printed as a hex address");
            diag_help(&s->c->diag, dg, "to print the C string, call printf: `COME WITH ME IF YOU WANT TO LIVE "
                                       "\"std/libc/stdio\"`, then `DO IT NOW stdio.printf(\"%%s\\n\", %s)`",
                      sema_span_text(s, (*pa)->span));
            diag_help(&s->c->diag, dg, "to print the address, cast it: `I'M A COP YOU IDIOT(*void, %s)`",
                      sema_span_text(s, (*pa)->span));
        }
        if (type_is_ptr(t) && type_unqual(t->elem)->kind == TY_U8) {
            dg = diag_report(&s->c->diag, DIAG_W0409, (*pa)->span, "printing `%s` prints its address, not text",
                             type_name(t));
            diag_primary_label(&s->c->diag, dg, "printed as a hex address");
            if (type_quals(t->elem) & TQ_CONST)
                diag_help(&s->c->diag, dg, "to print n bytes as text, make a `str`: `I'M A COP YOU IDIOT(str, "
                                           "I'M A COP YOU IDIOT(*u8, %s)[0:n])`",
                          sema_span_text(s, (*pa)->span));
            else
                diag_help(&s->c->diag, dg, "to print n bytes as text, make a `str`: `I'M A COP YOU IDIOT(str, %s[0:n])`",
                          sema_span_text(s, (*pa)->span));
            diag_help(&s->c->diag, dg, "to print the address, cast it: `I'M A COP YOU IDIOT(*void, %s)`",
                      sema_span_text(s, (*pa)->span));
        }
        sema_fold(s, *pa);
    }
}

/* YOU'VE JUST BEEN ERASED lv (S38): a writable place of pointer or slice
 * type (E0338, E0324 / E0325). */
static void check_free(Sema *s, Stmt *st) {
    Expr *t = st->free_.target;
    const Type *tt;
    Diagnostic *dg;
    if (!t) return;
    tt = sema_expr(s, t);
    sema_fold(s, t);
    if (type_is_poison(tt)) return;
    if (!type_is_ptr(tt) && !type_is_slice(tt)) {
        dg = diag_report(&s->c->diag, DIAG_E0338, t->span, "`YOU'VE JUST BEEN ERASED` needs a pointer or a slice, not %s",
                         sema_tdesc(s, tt));
        diag_primary_label(&s->c->diag, dg, "this is %s", sema_tdesc(s, tt));
        if (type_is_str(tt))
            diag_help(&s->c->diag, dg, "a `str` does not own its bytes (string literals are static)");
        else if (type_is_array(tt))
            diag_help(&s->c->diag, dg, "an array lives in its variable; only memory from `REMEMBER IT FOR YOU "
                                       "WHOLESALE` is freed");
        return;
    }
    (void)sema_check_writable(s, t, "free"); /* it is reset to @PLAIN ZERO */
}

/* An if and its else-if arms, iteratively: each arm is the single
 * statement of the previous one's else block in the AST, but the arms do
 * not nest in the source, so a chain of any length must not cost a level
 * of recursion (nor a scope level: lookups walk the scope chain) per arm.
 * Such an else block declares nothing itself, so it gets the enclosing
 * scope and no lexical block of its own; each arm's then block is a scope
 * as usual. */
static void check_if_chain(Sema *s, Stmt *st) {
    for (;;) {
        Block *eb = &st->if_.else_block;
        Stmt *next;
        if (st->if_.cond)
            sema_condition(s, &st->if_.cond,
                           st->if_.is_else_if ? "`BULLSHIT BECAUSE I'M GOING TO SAY PLEASE`"
                                              : "`BECAUSE I'M GOING TO SAY PLEASE`");
        check_block(s, &st->if_.then_block, true);
        if (!st->if_.has_else) {
            eb->scope_id = s->scope->id;
            return;
        }
        next = vec_len(eb->stmts) == 1 && eb->stmts[0]->kind == STMT_IF && eb->stmts[0]->if_.is_else_if
                   ? eb->stmts[0]
                   : NULL;
        if (!next) {
            check_block(s, eb, true);
            return;
        }
        eb->scope_id = s->scope->id;
        if (sema_stop(s) || (s->d.t1 && !t1_check(s, next))) return;
        st = next;
    }
}

/* ---- M3: loops, labels, jumps, switch ----------------------------------------------------- */

static LoopInfo *loop_info(Stmt *st) {
    switch (st->kind) {
    case STMT_WHILE: return &st->while_.loop;
    case STMT_FOR: return &st->for_.loop;
    case STMT_DO_WHILE: return &st->do_.loop;
    default: return NULL;
    }
}

/* Number the loop, register its LET'S PARTY label (E0211) and make it the
 * innermost enclosing loop. */
static void enter_loop(Sema *s, Stmt *st) {
    LoopInfo *li = loop_info(st);
    li->loop_id = ++s->next_loop_id;
    if (li->label.name) {
        Stmt *prev = (Stmt *)map_get(&s->labels, li->label.name);
        if (prev) {
            LoopInfo *pi = loop_info(prev);
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0211, li->label.span, "duplicate loop label `%s`",
                                         li->label.name);
            diag_primary_label(&s->c->diag, dg, "second loop named `%s`", li->label.name);
            diag_note(&s->c->diag, dg, span_is_none(pi->label_span) ? pi->label.span : pi->label_span,
                      "first `LET'S PARTY %s` here", li->label.name);
            diag_help(&s->c->diag, dg, "labels name one loop each within a function; rename one of them");
        } else {
            map_put(&s->labels, li->label.name, st);
        }
    }
    vec_push(&s->c->arena, s->loops, st);
}

static void leave_loop(Sema *s) { (void)vec_pop(s->loops); }

static const char *jump_phrase(const Stmt *st) {
    return st->kind == STMT_BREAK ? "GET OUT" : "DON'T DISTURB MY FRIEND HE'S DEAD TIRED";
}

/* GET OUT / DON'T DISTURB ... [label]: the innermost enclosing loop, or the
 * enclosing loop with that label (never a switch, §4.5). */
static void check_jump(Sema *s, Stmt *st) {
    size_t i, n = vec_len(s->loops);
    Diagnostic *dg;
    st->jump.target = NULL;
    if (!st->jump.label.name) {
        if (n) {
            st->jump.target = s->loops[n - 1];
            return;
        }
        dg = diag_report(&s->c->diag, DIAG_E0508, st->span, "`%s` outside a loop", jump_phrase(st));
        diag_primary_label(&s->c->diag, dg, "no enclosing `STICK AROUND`, `TWO WEEKS` or `COME ON DO IT`");
        if (s->switch_depth)
            diag_help(&s->c->diag, dg,
                      "a switch has no fallthrough, so nothing needs leaving: its arm ends at the next `MY DADDY IS`");
        else if (st->kind == STMT_BREAK)
            diag_help(&s->c->diag, dg, "to leave the function write `I'LL BE BACK`; to end the program `I WON'T BE BACK`");
        return;
    }
    for (i = n; i-- > 0;) {
        const LoopInfo *li = loop_info(s->loops[i]);
        if (li->label.name == st->jump.label.name) {
            st->jump.target = s->loops[i];
            return;
        }
    }
    dg = diag_report(&s->c->diag, DIAG_E0212, st->jump.label.span, "no enclosing loop is labelled `%s`",
                     st->jump.label.name);
    diag_primary_label(&s->c->diag, dg, "`%s %s` must name a loop around it", jump_phrase(st), st->jump.label.name);
    {
        Stmt *other = (Stmt *)map_get(&s->labels, st->jump.label.name);
        if (other) {
            const LoopInfo *li = loop_info(other);
            diag_note(&s->c->diag, dg, span_is_none(li->label_span) ? li->label.span : li->label_span,
                      "`%s` labels this loop, which does not enclose the statement", st->jump.label.name);
        }
    }
    if (n == 0) diag_help(&s->c->diag, dg, "`%s` is only allowed inside a loop", jump_phrase(st));
}

static void check_while(Sema *s, Stmt *st) {
    if (st->while_.cond) sema_condition(s, &st->while_.cond, "`STICK AROUND`");
    /* ONE MORE REP: an assignment in the enclosing scope (it cannot see the
     * body's locals) */
    if (st->while_.step) {
        if (st->while_.step->kind == STMT_ASSIGN) check_assign(s, st->while_.step);
        else check_stmt(s, st->while_.step); /* the parser only builds assignments */
    }
    enter_loop(s, st);
    check_block(s, &st->while_.body, true);
    leave_loop(s);
}

static void check_do_while(Sema *s, Stmt *st) {
    enter_loop(s, st);
    check_block(s, &st->do_.body, true);
    leave_loop(s);
    /* evaluated after each pass, in the enclosing scope */
    if (st->do_.cond) sema_condition(s, &st->do_.cond, "`DO IT AGAIN`");
}

static void report_e0414(Sema *s, Span at, const char *what, const Type *t) {
    Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0414, at, "a counting loop needs an integer %s, not %s", what,
                                 t->kind == TY_UNTYPED_FLOAT ? "a floating-point constant"
                                 : t->kind == TY_UNTYPED_BOOL ? "a boolean constant"
                                 : t->kind == TY_UNTYPED_STR  ? "a string literal"
                                                              : arena_printf(&s->c->arena, "`%s`", type_name(t)));
    diag_primary_label(&s->c->diag, dg, "this is not an integer");
    if (type_is_float(t) || t->kind == TY_UNTYPED_FLOAT)
        diag_help(&s->c->diag, dg, "count with an integer and compute the float in the body, or use `STICK AROUND ... "
                                   "ONE MORE REP`");
}

/* TWO WEEKS i[: T] FROM a UNTIL b [BY s] (§4.5, sema.h S20). */
static void check_for(Sema *s, Stmt *st) {
    Scope *saved = s->scope;
    const Type *T = NULL, *ft, *ut;
    bool bad = false;
    Target tg;
    if (st->for_.type) {
        T = sema_value_type(s, st->for_.type, "a loop variable");
        if (!type_is_poison(T) && !type_is_integer(T)) {
            report_e0414(s, st->for_.type->span, "variable type", T);
            T = s->t_poison;
        }
        bad = type_is_poison(T);
    }
    /* a, b and s are evaluated in the enclosing scope, before i exists */
    ft = st->for_.from ? sema_expr(s, st->for_.from) : s->t_poison;
    ut = st->for_.until ? sema_expr(s, st->for_.until) : s->t_poison;
    if (!T && !type_is_poison(ft) && !type_is_poison(ut)) {
        DiagCode err = DIAG_E0313;
        const Type *c = conv_common(s->tt, ft, ut, &err);
        if (!c) {
            Diagnostic *dg = diag_report(&s->c->diag, err, st->for_.until_span,
                                         "the bounds of a counting loop have no common type: %s and %s",
                                         arena_printf(&s->c->arena, "`%s`", type_name(ft)),
                                         arena_printf(&s->c->arena, "`%s`", type_name(ut)));
            diag_label(&s->c->diag, dg, st->for_.from->span, "this is `%s`", type_name(ft));
            diag_label(&s->c->diag, dg, st->for_.until->span, "this is `%s`", type_name(ut));
            diag_help(&s->c->diag, dg, "write the loop variable's type: `TWO WEEKS %s: T FROM ...`",
                      st->for_.var.name ? st->for_.var.name : "i");
            bad = true;
        } else if (c->kind == TY_UNTYPED_INT || c->kind == TY_UNTYPED_BOOL) {
            T = s->t_int; /* both untyped: int */
        } else if (!type_is_integer(c)) {
            report_e0414(s, (!type_is_integer(ft) ? st->for_.from : st->for_.until)->span, "bound",
                         !type_is_integer(ft) ? ft : ut);
            bad = true;
        } else {
            T = c;
        }
    }
    if (!T || bad) T = s->t_poison;
    memset(&tg, 0, sizeof tg);
    tg.kind = TGT_BOUND;
    tg.type = T;
    tg.span = st->for_.type ? st->for_.type->span : span_none();
    if (!type_is_poison(T)) {
        if (st->for_.from) sema_coerce(s, &st->for_.from, &tg);
        if (st->for_.until) sema_coerce(s, &st->for_.until, &tg);
    }
    if (st->for_.from) sema_fold(s, st->for_.from);
    if (st->for_.until) sema_fold(s, st->for_.until);
    /* the step keeps its own integer type */
    st->for_.step_sign = 1;
    if (st->for_.by) {
        const Type *bt = sema_expr(s, st->for_.by);
        if (bt && (bt->kind == TY_UNTYPED_INT)) {
            /* untyped: i64, or u64 when it needs it */
            const Type *i64 = type_scalar(s->tt, TY_I64), *u64 = type_scalar(s->tt, TY_U64);
            Target bt64;
            memset(&bt64, 0, sizeof bt64);
            bt64.kind = TGT_INIT;
            bt64.span = span_none();
            bt64.type = i64;
            if (st->for_.by->kind == EXPR_INT && !st->for_.by->int_lit.negative &&
                !intconst_fits(intconst_make(st->for_.by->int_lit.magnitude, false), i64))
                bt64.type = u64;
            sema_coerce(s, &st->for_.by, &bt64);
            bt = st->for_.by->type;
        } else if (bt && !type_is_poison(bt) && !type_is_integer(bt)) {
            report_e0414(s, st->for_.by->span, "step", bt);
            bt = s->t_poison;
            st->for_.by->type = bt;
        }
        sema_fold(s, st->for_.by);
        if (!type_is_poison(bt)) {
            const Expr *b = st->for_.by;
            if (b->cv.known && b->cv.bits == 0) {
                Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0410, b->span,
                                             "the step of a counting loop is the constant zero");
                diag_primary_label(&s->c->diag, dg, "`BY 0` would never reach the bound");
                diag_help(&s->c->diag, dg, "use `STICK AROUND` for a loop that does not count");
            } else if (type_is_unsigned(bt)) {
                st->for_.step_sign = 1;
            } else if (b->cv.known) {
                st->for_.step_sign = (b->cv.bits >> 63) ? -1 : 1;
            } else {
                st->for_.step_sign = 0; /* tested at run time (a zero step panics) */
            }
        }
    }
    /* the loop's own scope holds the fresh loop variable; the body is a
     * block scope inside it */
    open_scope(s);
    vec_push(&s->c->arena, s->blocks, s->next_block_id++);
    st->for_.sym = declare_value(s, SYM_VAR, &st->for_.var, st, T);
    enter_loop(s, st);
    check_block(s, &st->for_.body, true);
    leave_loop(s);
    (void)vec_pop(s->blocks);
    s->scope = saved;
}

typedef struct CaseVal {
    uint64_t bits;
    const Expr *e;
} CaseVal;

static void check_switch(Sema *s, Stmt *st) {
    const Type *T = s->t_poison;
    size_t i, j;
    Map seen;
    if (st->switch_.value) {
        const Type *vt = sema_expr(s, st->switch_.value);
        if (vt && (vt->kind == TY_UNTYPED_INT || vt->kind == TY_UNTYPED_BOOL)) {
            sema_default(s, &st->switch_.value, false);
            vt = st->switch_.value->type;
        }
        if (vt && !type_is_poison(vt) && !type_is_integer(vt) && !type_is_bool(vt) && !type_is_enum(vt)) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0417, st->switch_.value->span,
                                         "a switch value must be an integer, a bool or an enum, not %s",
                                         vt->kind == TY_UNTYPED_STR     ? "a string literal"
                                         : vt->kind == TY_UNTYPED_FLOAT ? "a floating-point constant"
                                                                        : arena_printf(&s->c->arena, "`%s`", type_name(vt)));
            diag_primary_label(&s->c->diag, dg, "cannot switch on this");
            if (type_is_float(vt) || vt->kind == TY_UNTYPED_FLOAT)
                diag_help(&s->c->diag, dg, "floats cannot be matched exactly; use `BECAUSE I'M GOING TO SAY PLEASE` "
                                           "with comparisons");
            vt = s->t_poison;
        }
        sema_fold(s, st->switch_.value);
        T = vt ? vt : s->t_poison;
    }
    map_init(&seen, &s->c->arena);
    for (i = 0; i < vec_len(st->switch_.cases); i++) {
        SwitchCase *c = &st->switch_.cases[i];
        for (j = 0; j < vec_len(c->values); j++) {
            Target tg;
            const Type *ct;
            memset(&tg, 0, sizeof tg);
            tg.kind = TGT_CASE;
            tg.type = T;
            tg.span = st->switch_.value ? st->switch_.value->span : span_none();
            if (!c->values[j]) continue;
            if (type_is_poison(T)) {
                /* still check the expression for its own errors */
                bool saved = s->const_ctx;
                s->const_ctx = true;
                sema_expr(s, c->values[j]);
                s->const_ctx = saved;
                continue;
            }
            ct = sema_const_expr(s, &c->values[j], &tg);
            if (type_is_poison(ct) || !c->values[j]->cv.known) continue;
            {
                const Expr *first = (const Expr *)NULL;
                void *got = NULL;
                if (map_get_u64(&seen, c->values[j]->cv.bits, &got)) first = (const Expr *)got;
                if (first) {
                    Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0415, c->values[j]->span,
                                                 "duplicate case value %s in this switch",
                                                 type_is_bool(T) ? (c->values[j]->cv.bits ? "@NO PROBLEMO" : "@I LIED")
                                                 : bits_str(&s->c->arena, type_is_enum(T) ? T->elem : T,
                                                            c->values[j]->cv.bits));
                    diag_primary_label(&s->c->diag, dg, "this value is already matched");
                    diag_note(&s->c->diag, dg, first->span, "first matched here");
                    diag_help(&s->c->diag, dg, "remove one of them; a value can select only one arm");
                } else {
                    map_put_u64(&seen, c->values[j]->cv.bits, (void *)c->values[j]);
                }
            }
        }
    }
    /* each arm's body is its own scope; break / continue inside it target
     * the enclosing loop */
    s->switch_depth++;
    for (i = 0; i < vec_len(st->switch_.cases) && !sema_stop(s); i++) check_block(s, &st->switch_.cases[i].body, true);
    s->switch_depth--;
}

static void check_stmt(Sema *s, Stmt *st) {
    if (!st) return;
    if (s->d.t1 && !t1_check(s, st)) return;
    switch (st->kind) {
    case STMT_ERROR:
        break;
    case STMT_DECL:
        check_decl(s, st);
        break;
    case STMT_ASSIGN:
        check_assign(s, st);
        break;
    case STMT_PRINT:
        check_print(s, st);
        break;
    case STMT_IF:
        check_if_chain(s, st);
        break;
    case STMT_WHILE:
        check_while(s, st);
        break;
    case STMT_CALL:
        sema_check_call_stmt(s, st);
        break;
    case STMT_RETURN:
        check_return(s, st);
        break;
    case STMT_FOR:
        check_for(s, st);
        break;
    case STMT_DO_WHILE:
        check_do_while(s, st);
        break;
    case STMT_BREAK:
    case STMT_CONTINUE:
        check_jump(s, st);
        break;
    case STMT_SWITCH:
        check_switch(s, st);
        break;
    case STMT_EXIT:
        check_exit(s, st);
        break;
    case STMT_FREE: /* M4 */
        check_free(s, st);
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
    vec_clear(s->loops);
    s->switch_depth = 0;
    s->next_loop_id = 0;
    map_init(&s->labels, &s->c->arena);
    /* Parameters live in the function scope, in the body's lexical block;
     * their types come from the signature (resolve.c). */
    vec_push(&s->c->arena, s->blocks, s->next_block_id);
    for (i = 0; i < vec_len(f->params); i++) {
        Param *p = &f->params[i];
        const Type *pt = f->sig && i < f->sig->nparams ? f->sig->params[i] : s->t_int;
        p->sym = declare_value(s, SYM_PARAM, &p->name, NULL, pt);
    }
    vec_clear(s->blocks);
    /* The body shares the function scope (its declarations sit next to the
     * parameters, so a variable named like a parameter is E0201, as in 1.x). */
    check_block(s, &f->body, false);
    s->fn = NULL;
    s->fn_scope = NULL;
    s->scope = NULL;
}
