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
 *   STMT_RETURN  value -> `int` (legacy methods).
 *   --std=t1     the parser rejects every M2-only form (E0109); when it
 *                reported nothing, sema re-checks the statement shapes
 *                (defensive, Sema.t1_guard).
 */
#include <string.h>

#include "front/operators.h"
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

/* Declare a VAR or PARAM of type `type` in the current scope. Returns NULL
 * after E0201. */
static Symbol *declare_value(Sema *s, SymbolKind kind, const Ident *name, const Stmt *decl_stmt, const Type *type) {
    Symbol *prev, *sym;
    FuncDecl *f = &s->fn->func;
    if (!name->name) return NULL; /* only after a parse error */
    prev = scope_lookup_value(s->scope, name->name);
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
    sym->index = (uint32_t)vec_len(f->locals);
    sym->scope_id = s->scope->id;
    sym->owner = s->fn;
    sym->decl_stmt = decl_stmt;
    sym->type = type;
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
    }
    if (!what) return true;
    t1_reject(s, at, what);
    return false;
}

/* ---- statements ------------------------------------------------------------------------- */

static void check_decl(Sema *s, Stmt *st) {
    const Type *T = NULL;
    bool bad_type = false;
    if (st->decl.type) {
        T = sema_type_expr(s, st->decl.type);
        bad_type = T == NULL;
        if (T && !(type_is_bool(T) || type_is_integer(T))) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0199, st->decl.type->span,
                                         "variables of type `%s` are not supported yet", type_name(T));
            diag_primary_label(&s->c->diag, dg, "not a value type in this milestone");
            T = NULL;
            bad_type = true;
        }
    }
    /* The initialiser cannot see the name being declared. */
    if (st->decl.init) {
        sema_expr(s, st->decl.init);
        if (T) {
            Target t;
            memset(&t, 0, sizeof t);
            t.kind = TGT_INIT;
            t.type = T;
            t.span = st->decl.type ? st->decl.type->span : st->decl.name.span;
            sema_coerce(s, &st->decl.init, &t);
        } else if (!bad_type) {
            const Type *it = st->decl.init->type;
            if (it && it->kind == TY_UNTYPED_STR) {
                Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0302, st->decl.init->span,
                                             "mismatched types: a variable cannot hold a string literal");
                diag_primary_label(&s->c->diag, dg, "this is a string literal");
                diag_help(&s->c->diag, dg, "string literals can only be printed until `str` arrives (M4)");
                T = s->t_poison;
            } else {
                /* inference: untyped constants and @-literals infer `int` */
                sema_default(s, &st->decl.init, false);
                T = st->decl.init->type ? st->decl.init->type : s->t_poison;
            }
        }
        sema_fold(s, st->decl.init);
    } else if (!T && !bad_type) {
        T = s->t_int; /* legacy: `int`, zero-initialised */
    }
    if (!T) T = s->t_poison;
    st->decl.sym = declare_value(s, SYM_VAR, &st->decl.name, st, T);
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
    if (st->ret.value) {
        sema_expr(s, st->ret.value);
        if (returns_value) {
            Target t;
            memset(&t, 0, sizeof t);
            t.kind = TGT_RETURN;
            t.type = s->t_int; /* legacy methods return `int` */
            t.span = f->returns_span;
            t.fname = sema_func_name(s->fn);
            sema_coerce(s, &st->ret.value, &t);
        } else {
            sema_default(s, &st->ret.value, false);
        }
        sema_fold(s, st->ret.value);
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

static const char *assign_op_text(Sema *s, const Stmt *st) {
    const char *t = sema_span_text(s, st->assign.op_span);
    if (strcmp(t, "?") != 0) return t;
    return binop_c_symbol(st->assign.op);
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
    if (!conv_binary(s->tt, op, T, vt, &ty, &err, &bad_rhs)) {
        Expr *bad = bad_rhs ? st->assign.value : target;
        const Type *bt = bad_rhs ? vt : T;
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
            diag_help(&s->c->diag, dg, "convert the right-hand side: `I'M A COP YOU IDIOT(%s, %s)`", type_name(T),
                      sema_span_text(s, st->assign.value->span));
        }
        return;
    }
    if (k == OPC_SHIFT) {
        sema_coerce(s, &st->assign.value, &(Target){TGT_ASSIGN, ty.rhs, span_none(), NULL, NULL});
        return;
    }
    if (ty.lhs != T) {
        dg = diag_report(&s->c->diag, DIAG_E0302, st->assign.value->span,
                         "mismatched types: `%s %s %s` computes in `%s`, which cannot be stored in `%s`",
                         sema_span_text(s, target->span), assign_op_text(s, st),
                         sema_span_text(s, st->assign.value->span), type_name(ty.lhs), type_name(T));
        diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(vt));
        diag_label(&s->c->diag, dg, target->span, "this is `%s`", type_name(T));
        if (t->sym) diag_note(&s->c->diag, dg, t->sym->decl_span, "`%s` declared here", t->sym->name);
        diag_help(&s->c->diag, dg, "convert the right-hand side: `I'M A COP YOU IDIOT(%s, %s)`", type_name(T),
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
        } else {
            sema_expr(s, target); /* lvalues beyond names arrive in M4 (parser) */
        }
    }
    switch (st->assign.form) {
    case ASSIGN_CHAIN:
        if (st->assign.value && st->assign.value->kind == EXPR_CHAIN) sema_check_chain(s, st->assign.value, &t);
        else if (st->assign.value) sema_expr(s, st->assign.value);
        break;
    case ASSIGN_ONE_LINE:
        if (!st->assign.value) break;
        sema_expr(s, st->assign.value);
        sema_coerce(s, &st->assign.value, &t);
        break;
    case ASSIGN_COMPOUND:
        if (!st->assign.value) break;
        check_compound(s, st, &t);
        break;
    case ASSIGN_INC:
    case ASSIGN_DEC:
        if (sym && !type_is_poison(t.type) && !type_is_integer(t.type)) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0303, target->span, "`%s` needs an integer variable; `%s` is `%s`",
                                         sema_span_text(s, st->assign.op_span), sym->name, type_name(t.type));
            diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(t.type));
            diag_note(&s->c->diag, dg, sym->decl_span, "`%s` declared here", sym->name);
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

static void check_print(Sema *s, Stmt *st) {
    size_t i;
    for (i = 0; i < vec_len(st->print.args); i++) {
        Expr **pa = &st->print.args[i];
        const Type *t;
        if (!*pa) continue;
        if ((*pa)->kind == EXPR_STRING) {
            (*pa)->type = s->t_ustr;
            continue;
        }
        t = sema_expr(s, *pa);
        if (t && t->kind == TY_UNTYPED_STR) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0303, (*pa)->span, "cannot print this expression");
            diag_primary_label(&s->c->diag, dg, "this is a string literal");
            continue;
        }
        sema_default(s, pa, true);
        sema_fold(s, *pa);
    }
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
        if (st->while_.cond) sema_condition(s, &st->while_.cond, "`STICK AROUND`");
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
    if (f->ret_type) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0199, f->ret_type->span,
                                     "typed method results are not supported yet (M3)");
        diag_help(&s->c->diag, dg, "legacy methods with `GIVE THESE PEOPLE AIR` return `int`");
    }
    /* Parameters live in the function scope, in the body's lexical block. */
    vec_push(&s->c->arena, s->blocks, s->next_block_id);
    for (i = 0; i < vec_len(f->params); i++) {
        Param *p = &f->params[i];
        if (p->type) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0199, p->type->span,
                                         "typed parameters are not supported yet (M3)");
            diag_help(&s->c->diag, dg, "legacy parameters are `int`");
        }
        p->sym = declare_value(s, SYM_PARAM, &p->name, NULL, s->t_int);
    }
    vec_clear(s->blocks);
    /* The body shares the function scope (its declarations sit next to the
     * parameters, so a variable named like a parameter is E0201, as in 1.x). */
    check_block(s, &f->body, false);
    s->fn = NULL;
    s->fn_scope = NULL;
    s->scope = NULL;
}
