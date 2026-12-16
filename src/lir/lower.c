/* lower.c - AST -> LIR: functions, globals, statements and if (the M1, M2
 * and M3 contracts at the top of lir.h; expressions, calls and chains are
 * in lower_expr.c). §3.2 layout: statements and control flow, M3 loops,
 * switch, break / continue and exit included, all live here.
 *
 * Input: a module that passed sema_check (sema.h G1-G8, S1-S12, S1'-S25).
 * Lowering never reports user errors and never reads the dialect: scoping,
 * literal truncation, typing and every legacy error are settled by sema. It
 * reports only E0199 for constructs of later milestones and E0699 if a sema
 * guarantee does not hold.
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
 *     for a value-returning legacy method (the ICONST_1/IRETURN fallthrough
 *     of MethodNode.scala), `return 0` for a main that gives an i32, a zero
 *     of the return type for any other typed function (unreachable: E0501),
 *     a bare return otherwise.
 * M3 additions: typed parameters and results from FuncDecl.sig (a
 * hand-built AST without sig keeps the M1 rule), globals (LProgram.globals,
 * constant initialisers; reads LE_GLOBAL, writes LS_SET_GLOBAL), local
 * constants lower to nothing (every use is folded, sema S17), float prints.
 * M4 additions (lir.h "M4 LOWERING CONTRACT"): every target is a place
 * (lower_place): its address is computed - with its checks - BEFORE the
 * right-hand side, MARS call arguments or free, and kept in a temp when
 * something in between may write memory; compound assignment and ++ / --
 * load once and store once (pointer places step by elements); YOU'VE JUST
 * BEEN ERASED loads, frees and stores @PLAIN ZERO; prints of pointers and
 * str values; LVar / LGlobal / LFunc carry sema types (sty) and the
 * declared qualifiers; globals take constant initialiser trees (S36).
 * M5 additions (lir.h "M5 LOWERING CONTRACT"): every LFunc is declared
 * before the globals (a global may hold a function value); records, enums
 * and fn values flow through the M4 paths (records are LT_AGG, enums their
 * base integer, fn values LT_FN with their sema type); @align(n) on locals
 * and globals becomes LVar.align / LGlobal.align.
 * M7 additions (lir.h "M7 LOWERING CONTRACT"): every Block is a defer
 * scope (lower_block -> lower_defer.c); I'LL BE BACK, GET OUT / DON'T
 * DISTURB and SEE YOU AT THE PARTY run the defers of the scopes they
 * leave; TWO WEEKS x IN xs, TRUST ME (always emitted), the panic statement
 * (LS_PANIC with a str value) and STAY HERE statics (LVar.is_static /
 * init; the declaration lowers to nothing); a targeted labelled loop gets
 * its goto label before its header.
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
    case TY_F32: return LT_F32; /* M3 */
    case TY_F64: return LT_F64;
    case TY_PTR: return LT_PTR; /* M4 (qualified types share their kind) */
    case TY_ARRAY: case TY_SLICE: case TY_STR: return LT_AGG;
    case TY_STRUCT: case TY_UNION: return LT_AGG;   /* M5: records by value */
    case TY_ENUM: return ltype_of(t->elem);        /* M5: the base integer */
    case TY_FN: return LT_FN;                      /* M5: a function pointer */
    /* M6 (lir.h "c types"): the fixed-width class of the host width and
     * signedness; the exact C spelling travels in sty */
    case TY_C_CHAR: return TYPE_HOST_CHAR_SIGNED ? LT_I8 : LT_U8;
    case TY_C_SCHAR: return LT_I8;
    case TY_C_UCHAR: return LT_U8;
    case TY_C_SHORT: return LT_I16;
    case TY_C_USHORT: return LT_U16;
    case TY_C_INT: return LT_I32;
    case TY_C_UINT: return LT_U32;
    case TY_C_LONG: case TY_C_LONGLONG: return LT_I64;
    case TY_C_ULONG: case TY_C_ULONGLONG: return LT_U64;
    case TY_C_SIZE: return LT_USIZE;
    case TY_C_SSIZE: case TY_C_PTRDIFF: return LT_ISIZE;
    case TY_C_VA_LIST: return LT_VA_LIST;
    default: return LT_VOID;
    }
}

/* ---- M6: program-wide symbol resolution (lir.h "M6") ---------------------------- */

LFunc *lower_func_of(Lowerer *L, const Symbol *fs) {
    LFunc *f;
    if (!fs || fs->kind != SYM_FUNC) return NULL;
    if (fs->owner && fs->owner->kind == DECL_EXTERN_FUNC) {
        if (!L->ap || fs->index >= vec_len(L->ap->externs) || !L->by_extern) return NULL;
        return L->by_extern[fs->index];
    }
    if (!L->ap || fs->index >= vec_len(L->ap->funcs) || !L->by_decl) return NULL;
    f = L->by_decl[fs->index];
    return f && !f->is_main ? f : NULL;
}

uint32_t lower_global_of(Lowerer *L, const Symbol *sym) {
    if (!sym || (sym->kind != SYM_GLOBAL && sym->kind != SYM_CONST)) return UINT32_MAX;
    if (sym->owner && sym->owner->kind == DECL_EXTERN_VAR) {
        if (!L->ap || sym->index >= vec_len(L->ap->externs) || !L->extern_gid) return UINT32_MAX;
        return L->extern_gid[sym->index];
    }
    /* AstProgram.globals: also while LProgram.globals is being filled (an
     * initialiser may take the address of a later global) */
    if (L->ap) return sym->index < vec_len(L->ap->globals) ? sym->index : UINT32_MAX;
    return sym->index < vec_len(L->prog->globals) ? sym->index : UINT32_MAX;
}

LType lower_param_ltype(const LFunc *callee, size_t i) {
    if (callee->linkage == LLINK_EXTERN) {
        if (callee->sig && i < callee->sig->nparams) return ltype_of(callee->sig->params[i]);
        return LT_VOID;
    }
    return i < vec_len(callee->locals) ? callee->locals[i].type : LT_VOID;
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

static Arena *arena(Lowerer *L) { return &L->c->arena; }

/* x at type `to` (sema already made every conversion explicit, S3/S5; this
 * only guards the statement boundary). */
LExpr *lower_coerce(Lowerer *L, LType to, LExpr *x) {
    if (!x || x->type == to || to == LT_VOID) return x;
    return lir_conv(arena(L), to, x);
}

static LExpr *coerce(Lowerer *L, LType to, LExpr *x) { return lower_coerce(L, to, x); }

static void set_local_id(Lowerer *L, LLocalId id, LExpr *value, Span span) {
    LStmt *s = lir_stmt(arena(L), L->fn, LS_SET_LOCAL, span);
    s->set_local.dst = id;
    s->set_local.value = coerce(L, L->fn->locals[id].type, value);
}

LTarget lower_target(Lowerer *L, const Expr *name) {
    LTarget t;
    t.global = false;
    t.id = UINT32_MAX;
    t.type = LT_I32;
    if (name && name->kind == EXPR_NAME && name->sym && name->sym->kind == SYM_GLOBAL) {
        uint32_t gid = lower_global_of(L, name->sym); /* M6: externs too */
        if (gid == UINT32_MAX || L->prog->globals[gid].is_const) {
            lower_ice(L, name->span, "global without its table entry (sema guarantee S18)");
            return t;
        }
        t.global = true;
        t.id = gid;
        t.type = L->prog->globals[t.id].type;
        return t;
    }
    t.id = lower_name_local(L, name);
    if (t.id != UINT32_MAX) t.type = L->fn->locals[t.id].type;
    return t;
}

LExpr *lower_target_load(Lowerer *L, LTarget t) {
    if (t.id == UINT32_MAX) return lir_int(arena(L), t.type == LT_PTR || t.type == LT_AGG ? LT_I32 : t.type, 0);
    if (t.global) {
        LExpr *g = lir_global(arena(L), L->prog, t.id);
        g->sty = L->prog->globals[t.id].sty; /* M4 */
        return g;
    }
    return lir_local(arena(L), L->fn, t.id);
}

void lower_target_store(Lowerer *L, LTarget t, LExpr *value, Span span) {
    LStmt *s;
    if (t.id == UINT32_MAX) return;
    if (!t.global) {
        set_local_id(L, t.id, value, span);
        return;
    }
    s = lir_stmt(arena(L), L->fn, LS_SET_GLOBAL, span);
    s->set_global.dst = t.id;
    s->set_global.value = coerce(L, t.type, value);
}

static void lower_decl(Lowerer *L, const Stmt *s) {
    const Symbol *sym = s->decl.sym;
    LType t;
    LExpr *v;
    if (s->decl.is_const) return; /* IT CAN'T BE BARGAINED WITH: every use is folded (S17) */
    /* M7: a STAY HERE static is initialised once, before main (its LVar's
     * constant init, lower_body): nothing happens at the declaration */
    if (s->decl.is_static) return;
    if (!sym || sym->kind != SYM_VAR || sym->index >= vec_len(L->fn->locals) ||
        L->fn->locals[sym->index].name != sym->name) {
        lower_ice(L, s->span, "declaration without its local (sema guarantee G2)");
        return;
    }
    t = L->fn->locals[sym->index].type;
    /* Always store: a declaration inside a loop body re-initialises the
     * variable on every iteration (JVM: SIPUSH/ISTORE each time), and the
     * no-initialiser form means zero. */
    if (s->decl.init) v = lower_expr(L, s->decl.init);
    else if (t == LT_PTR || t == LT_AGG || t == LT_FN) v = lower_zero_of(L, sym->type); /* M4; M5: null fn */
    else if (ltype_is_float(t)) v = lir_float(arena(L), t, 0.0);
    else v = lir_int(arena(L), t, 0);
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
 * load the target, then the right-hand side, then store (§4.2). The target
 * may be a global (M3), so the load is saved into a temp before the
 * right-hand side runs: `g GET UP f()` where f writes g reads g first. */
static void lower_compound(Lowerer *L, const Stmt *s) {
    Arena *a = arena(L);
    BinOp op = s->assign.op;
    LPlace pl;
    LType t;
    LExpr *old, *rhs, *v;
    /* M4: the target's address once (with its checks), before the
     * right-hand side */
    if (!lower_place(L, s->assign.target, true, &pl)) return;
    t = ltype_of(pl.type);
    if (!pl.type) t = pl.kind == LPLACE_MEM ? LT_VOID : lower_sym_ltype(s->assign.target->sym);
    if (pl.kind == LPLACE_MEM) lower_place_pin(L, &pl);
    if (t == LT_PTR) {
        /* pointer += n / -= n / ++ / --: elements (S41; n not converted) */
        if (op != BIN_ADD && op != BIN_SUB) {
            lower_ice(L, s->span, "compound assignment on a pointer other than += / -= (sema guarantee S41)");
            return;
        }
        old = lower_spill(L, lower_place_load(L, &pl));
        rhs = s->assign.value ? lower_expr(L, s->assign.value) : lir_int(a, LT_ISIZE, 1);
        lower_place_store(L, &pl, lir_ptr_add(a, old, rhs, op == BIN_SUB), s->span);
        return;
    }
    if (!compound_op_ok(op) || (s->assign.form != ASSIGN_COMPOUND && op != BIN_ADD && op != BIN_SUB) ||
        (s->assign.form == ASSIGN_COMPOUND) != (s->assign.value != NULL)) {
        lower_ice(L, s->span, "malformed compound assignment (sema guarantee S5)");
        return;
    }
    if (s->assign.form != ASSIGN_COMPOUND && !ltype_is_int(t) && !ltype_is_float(t)) {
        lower_ice(L, s->span, "increment of a non-numeric variable (sema guarantee S5)");
        return;
    }
    if (ltype_is_float(t) && op != BIN_ADD && op != BIN_SUB && op != BIN_MUL && op != BIN_DIV && op != BIN_MOD) {
        lower_ice(L, s->span, "bitwise or shift compound assignment on a float (sema guarantee S19)");
        return;
    }
    old = lower_spill(L, lower_place_load(L, &pl));
    if (s->assign.value) {
        rhs = lower_expr(L, s->assign.value);
        if (op != BIN_SHL && op != BIN_SHR) rhs = coerce(L, t, rhs);
    } else {
        rhs = ltype_is_float(t) ? lir_float(a, t, 1.0) : lir_int(a, t, 1);
    }
    v = lir_binary_at(a, op, t, old, rhs, s->assign.op_span);
    /* integer / and % alone in their own LS_SET_TEMP (they may panic) */
    if ((op == BIN_DIV || op == BIN_MOD) && ltype_is_int(t)) v = lower_spill(L, v);
    lower_place_store(L, &pl, v, s->span);
}

static void lower_assign(Lowerer *L, const Stmt *s) {
    switch (s->assign.form) {
    case ASSIGN_CHAIN: {
        LPlace pl;
        LTempId t;
        LType lt;
        /* M4: the target's address (with its checks) before the chain */
        if (!lower_place(L, s->assign.target, true, &pl)) return;
        lower_place_pin(L, &pl);
        lt = pl.type ? ltype_of(pl.type) : lower_sym_ltype(s->assign.target->sym);
        t = lower_chain_sty(L, s->assign.value, lt, (lt == LT_PTR || lt == LT_AGG) ? pl.type : NULL);
        if (!t) return;
        lower_place_store(L, &pl, lir_temp(arena(L), L->fn, t), s->span);
        return;
    }
    case ASSIGN_ONE_LINE: {
        LPlace pl;
        LExpr *v;
        if (!s->assign.value) break;
        /* the address first (§4.2, S29: base, indexes, checks), then the
         * value, then the store */
        if (!lower_place(L, s->assign.target, true, &pl)) return;
        if (lower_needs_stmts(s->assign.value)) lower_place_pin(L, &pl);
        v = lower_expr(L, s->assign.value);
        lower_place_store(L, &pl, v, s->span);
        return;
    }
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
    vals = lower_arg_list(L, s->print.args, n);
    for (i = 0; i < n; i++) {
        const Expr *arg = s->print.args[i];
        if (!vals[i] || (vals[i]->kind == LE_STRLIT && vals[i]->type == LT_AGG && type_is_str(vals[i]->sty))) {
            /* a string literal (M4: also one typed str) */
            ls = lir_stmt(a, L->fn, LS_PRINT_STR, s->span);
            ls->print_str.bytes = arg->str_lit.bytes;
            ls->print_str.len = arg->str_lit.len;
            ls->print_str.stream = stream;
        } else if (vals[i]->type == LT_PTR) {
            /* M4: "0x" + lowercase hex (S39) */
            ls = lir_stmt(a, L->fn, LS_PRINT_PTR, s->span);
            ls->print_ptr.value = vals[i];
            ls->print_ptr.stream = stream;
        } else if (vals[i]->type == LT_AGG) {
            /* M4: a str value prints its bytes, NULs included (S39) */
            if (!type_is_str(vals[i]->sty)) {
                lower_ice(L, arg->span, "printing an array or slice (sema guarantee S39)");
                continue;
            }
            ls = lir_stmt(a, L->fn, LS_PRINT_BYTES, s->span);
            ls->print_bytes.value = vals[i];
            ls->print_bytes.stream = stream;
        } else if (ltype_is_float(vals[i]->type)) {
            /* M3: shortest round-trip (§4.11) */
            ls = lir_stmt(a, L->fn, LS_PRINT_FLOAT, s->span);
            ls->print_float.value = vals[i];
            ls->print_float.stream = stream;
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

void lower_emit_branch(Lowerer *L, Span span, LExpr *cond, LLabelId t, LLabelId f) {
    LStmt *s = lir_stmt(arena(L), L->fn, LS_BRANCH, span);
    s->branch.cond = cond;
    s->branch.if_true = t;
    s->branch.if_false = f;
}

void lower_emit_label(Lowerer *L, Span span, LLabelId id) { lir_stmt(arena(L), L->fn, LS_LABEL, span)->label = id; }

void lower_emit_jump(Lowerer *L, Span span, LLabelId id) { lir_stmt(arena(L), L->fn, LS_JUMP, span)->label = id; }

static void branch(Lowerer *L, Span span, LExpr *cond, LLabelId t, LLabelId f) { lower_emit_branch(L, span, cond, t, f); }
static void label(Lowerer *L, Span span, LLabelId id) { lower_emit_label(L, span, id); }
static void jump(Lowerer *L, Span span, LLabelId id) { lower_emit_jump(L, span, id); }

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

static void lower_call_stmt(Lowerer *L, const Stmt *s) {
    Arena *a = arena(L);
    const Expr *call = s->call.call;
    LPlace tg;
    LExpr *v = NULL;
    bool ok = true;
    memset(&tg, 0, sizeof tg);
    if (!call) {
        lower_ice(L, s->span, "call statement without a call");
        return;
    }
    /* GET YOUR ASS TO MARS: the target's address is computed (with its
     * checks) before the call's arguments (§4.2, S29), and kept in a temp
     * across the call */
    if (s->call.target) {
        if (!lower_place(L, s->call.target, true, &tg)) return;
        lower_place_pin(L, &tg);
    }
    if (call->kind == EXPR_READ_INT) {
        /* the panic for bad input names the I WANT TO ASK YOU ... phrase */
        LTempId dst = s->call.target ? lir_new_temp(a, L->fn, LT_I32) : 0;
        LStmt *ls = lir_stmt(a, L->fn, LS_READ_INT, span_is_none(call->span) ? s->span : call->span);
        ls->read_int.dst = dst;
        if (dst) v = lir_temp(a, L->fn, dst);
    } else if (call->kind == EXPR_CALL) {
        v = lower_call(L, call, s->call.target != NULL, &ok);
        if (!ok) return;
        if (s->call.target && !v) {
            lower_ice(L, call->span, "call does not match the method's signature (sema guarantee G4)");
            return;
        }
    } else {
        lower_ice(L, call->span, "call statement without a call");
        return;
    }
    /* the result converts to the target's type (S13: conv_implicit holds) */
    if (s->call.target) lower_place_store(L, &tg, v, s->span);
}

/* YOU'VE JUST BEEN ERASED lv (S38): the place's address, its value, free
 * the pointer (a slice: its buffer), then store @PLAIN ZERO. */
static void lower_free(Lowerer *L, const Stmt *s) {
    LPlace pl;
    LExpr *v;
    LStmt *ls;
    if (!s->free_.target || !lower_place(L, s->free_.target, true, &pl)) return;
    if (!type_is_ptr(pl.type) && !type_is_slice(pl.type)) {
        lower_ice(L, s->span, "free of a non-pointer (sema guarantee S38)");
        return;
    }
    lower_place_pin(L, &pl); /* used twice: the load before the free, the store after */
    v = lower_place_load(L, &pl);
    if (type_is_slice(pl.type)) v = lir_field(arena(L), lower_stable(L, v), LFIELD_PTR, type_ptr(L->c, pl.type->elem));
    ls = lir_stmt(arena(L), L->fn, LS_FREE, s->span);
    ls->free_.ptr = v;
    lower_place_store(L, &pl, lower_zero_of(L, pl.type), s->span);
}

static void lower_return(Lowerer *L, const Stmt *s) {
    LStmt *ls;
    LExpr *v = NULL;
    if ((s->ret.value != NULL) != (L->fn->ret != LT_VOID)) {
        lower_ice(L, s->span, "return does not match the function (sema guarantee G5)");
        return;
    }
    if (s->ret.value) v = coerce(L, L->fn->ret, lower_expr(L, s->ret.value));
    /* M7: the value is computed BEFORE the defers run (they may change
     * what it reads), then every open scope's defers, innermost first */
    if (lower_defers_pending(L, 0)) {
        if (v) v = lower_spill(L, v);
        lower_run_defers(L, 0);
    }
    /* M6: a variadic function ends its va_list on every return (the
     * value is pure here: anything @va_arg read is already in a temp) */
    if (L->fn->uses_va) lir_stmt(arena(L), L->fn, LS_VA_END, s->span);
    ls = lir_stmt(arena(L), L->fn, LS_RETURN, s->span);
    ls->ret.value = v;
}

/* ---- M3 control flow ----------------------------------------------------------
 *
 * M3 control flow (lir.h "M3 LOWERING CONTRACT"): while loops
 * with and without a ONE MORE REP step, do-while, the TWO WEEKS counting
 * loop with its precomputed trip count, switch, GET OUT / DON'T DISTURB MY
 * FRIEND HE'S DEAD TIRED (plain and labelled) and I WON'T BE BACK.
 *
 * Every loop exit and every continue is an LS_JUMP to an explicit label of
 * the loop it targets (Stmt.jump.target, set by sema, S15); a switch never
 * owns a break or continue label, so a GET OUT inside a switch arm leaves
 * the enclosing LOOP, and emit_c never writes `break` / `continue` at all.
 * The labels of the enclosing loops live on a stack (Lowerer.loops); a
 * continue label is created only when some continue asks for it, so no C
 * label is left without a goto (-Wall -Werror).
 *
 * Shapes (Lx are labels; only those some jump targets exist):
 *   while       Lhead: branch c Lbody Lend ; Lbody: body ; jump Lhead ; Lend:
 *               continue -> Lhead, break -> Lend
 *   while-step  Lhead: branch c Lbody Lend ; Lbody: body ; [Lstep:] step ;
 *               jump Lhead ; Lend:            continue -> Lstep (C `for`)
 *   do-while    Lbody: body ; [Lcond:] branch c Lbody Lend ; Lend:
 *               continue -> Lcond (the condition), break -> Lend
 *   counting    see lower_for
 *   switch      v once (a temp unless constant) ; switch v {K -> Lcase_i}
 *               default Ldef / Lend ; Lcase_i: body ; jump Lend ... ; Lend:
 *               (no fallthrough: every arm ends with a jump)
 */
static Span or_span(Span s, Span fallback) { return span_is_none(s) ? fallback : s; }

static void push_loop(Lowerer *L, const Stmt *loop, LLabelId brk, LLabelId cont) {
    LoopCtx ctx;
    ctx.loop = loop;
    ctx.brk = brk;
    ctx.cont = cont;
    ctx.scope_base = vec_len(L->scopes); /* M7: the body is pushed next */
    vec_push(arena(L), L->loops, ctx);
}

/* Pop the innermost loop; returns its continue label (0 if nothing
 * continued it and it had none to begin with). */
static LLabelId pop_loop(Lowerer *L) {
    size_t n = vec_len(L->loops);
    LLabelId cont = n ? L->loops[n - 1].cont : 0;
    if (n) vec_truncate(L->loops, n - 1);
    return cont;
}

static void set_temp_id(Lowerer *L, Span span, LTempId t, LExpr *v) {
    LStmt *s = lir_stmt(arena(L), L->fn, LS_SET_TEMP, span);
    s->set_temp.dst = t;
    s->set_temp.value = v;
}

/* v saved into a fresh temp unless it is a constant: the counting loop's
 * bounds and step and the switch value are evaluated exactly once, left to
 * right, before anything else runs. */
static LExpr *once(Lowerer *L, Span span, LExpr *v) {
    LTempId t;
    if (v->kind == LE_INT || v->kind == LE_FLOAT || v->kind == LE_TEMP) return v;
    t = lir_new_temp_sty(arena(L), L->fn, v->type, v->sty);
    set_temp_id(L, span, t, v);
    return lir_temp(arena(L), L->fn, t);
}

static void lower_while(Lowerer *L, const Stmt *s) {
    LLabelId lhead = lir_new_label(L->fn);
    LLabelId lbody = lir_new_label(L->fn);
    LLabelId lend = lir_new_label(L->fn);
    LLabelId lstep;
    Span end = or_span(s->while_.end_span, s->span);
    const Stmt *step = s->while_.step;
    lower_loop_goto_label(L, &s->while_.loop, s->span); /* M7 */
    lower_emit_label(L, s->span, lhead);
    /* the condition's statements (if any) run on every iteration */
    lower_emit_branch(L, s->span, lower_cond(L, s->while_.cond), lbody, lend);
    lower_emit_label(L, s->span, lbody);
    push_loop(L, s, lend, step ? 0 : lhead);
    lower_block(L, &s->while_.body);
    lstep = pop_loop(L);
    if (step) {
        if (step->kind != STMT_ASSIGN) {
            lower_ice(L, step->span, "while step is not an assignment (sema guarantee S21)");
        } else {
            if (lstep) lower_emit_label(L, step->span, lstep);
            lower_stmt(L, step);
        }
    }
    lower_emit_jump(L, end, lhead);
    lower_emit_label(L, end, lend);
}

static void lower_do_while(Lowerer *L, const Stmt *s) {
    LLabelId lbody = lir_new_label(L->fn);
    LLabelId lend = lir_new_label(L->fn);
    LLabelId lcond;
    Span cs = or_span(s->do_.cond_span, s->span);
    LExpr *c;
    lower_loop_goto_label(L, &s->do_.loop, s->span); /* M7 */
    lower_emit_label(L, s->span, lbody);
    push_loop(L, s, lend, 0);
    lower_block(L, &s->do_.body);
    lcond = pop_loop(L);
    if (lcond) lower_emit_label(L, cs, lcond);
    L->stmt_span = cs; /* the condition sits on the DO IT AGAIN line */
    c = lower_cond(L, s->do_.cond);
    lower_emit_branch(L, cs, c, lbody, lend);
    lower_emit_label(L, cs, lend);
}

/* (u64)x: LE_CONV to LT_U64 (sign-extending a signed value), so the
 * difference of two values of one type is exact modulo 2^64. */
static LExpr *u64(Lowerer *L, LExpr *x) { return lower_coerce(L, LT_U64, x); }

static LExpr *u64c(Lowerer *L, uint64_t v) { return lir_int(arena(L), LT_U64, v); }

/* %n := (u64)(hi - lo - 1) / mag + 1 with hi > lo: never wraps (the true
 * difference of two values of one integer type is below 2^64) and mag is
 * the nonzero |step|. The division is alone in its own temp (it is an
 * ar_div_u64 call that cannot panic here). */
static void trip_count(Lowerer *L, Span span, LTempId n, LExpr *hi, LExpr *lo, LExpr *mag) {
    Arena *a = arena(L);
    LExpr *diff = lir_binary(a, BIN_SUB, LT_U64, lir_binary(a, BIN_SUB, LT_U64, u64(L, hi), u64(L, lo)), u64c(L, 1));
    LTempId q = lir_new_temp(a, L->fn, LT_U64);
    set_temp_id(L, span, q, lir_binary_at(a, BIN_DIV, LT_U64, diff, mag, span));
    set_temp_id(L, span, n, lir_binary(a, BIN_ADD, LT_U64, lir_temp(a, L->fn, q), u64c(L, 1)));
}

/* TWO WEEKS i: T FROM a UNTIL b [BY s] (§4.5; lir.h "counting loop"):
 *     %a := a ; %b := b ; %s := s               (left to right, once each)
 *     [s not constant:] branch (%s == 0) Lz Lok ; Lz: panic zero_step ; Lok:
 *     [sign unknown:]   branch (%s < 0) Ldown Lup
 *     Lup:   branch (%b <= %a) Lend Lcu ; Lcu: %n := (%b - %a - 1) / %s + 1
 *            [jump Ljoin]
 *     Ldown: branch (%a <= %b) Lend Lcd ; Lcd: %n := (%a - %b - 1) / -%s + 1
 *     Ljoin: %k := 0
 *     Lhead: branch (%k == %n) Lend Lbody
 *     Lbody: i := (T)(%a + %k * %s) ; body ; [Lcont:] %k := %k + 1 ; jump Lhead
 *     Lend:
 * all of the count arithmetic in u64. The trip count is fixed before the
 * first iteration (assigning to i does not change it) and nothing wraps, so
 * `i: u8 FROM 250 UNTIL 255 BY 10` runs once and a loop up to a type's
 * maximum terminates. continue -> Lcont, break -> Lend. */
static void lower_for(Lowerer *L, const Stmt *s) {
    Arena *a = arena(L);
    LFunc *f = L->fn;
    const Symbol *sym = s->for_.sym;
    Span sp = s->span;
    Span end = or_span(s->for_.end_span, sp);
    LType T, S;
    LExpr *ea, *eb, *es;
    int sign;
    LTempId n, k;
    LLabelId lend, lhead, lbody, lcont;
    if (!sym || sym->kind != SYM_VAR || sym->index >= vec_len(f->locals) || f->locals[sym->index].name != sym->name ||
        !ltype_is_int(f->locals[sym->index].type) || !s->for_.from || !s->for_.until) {
        lower_ice(L, sp, "counting loop without an integer loop variable (sema guarantee S20)");
        return;
    }
    T = f->locals[sym->index].type;
    lower_loop_goto_label(L, &s->for_.loop, sp); /* M7: before a, b, s */
    /* a, b, s: evaluated once, left to right, each saved before the next */
    ea = once(L, sp, lower_coerce(L, T, lower_expr(L, s->for_.from)));
    L->stmt_span = sp;
    eb = once(L, sp, lower_coerce(L, T, lower_expr(L, s->for_.until)));
    L->stmt_span = sp;
    if (s->for_.by) {
        es = once(L, sp, lower_expr(L, s->for_.by));
        S = es->type;
        if (!ltype_is_int(S)) {
            lower_ice(L, s->for_.by->span, "counting loop step is not an integer (sema guarantee S20)");
            return;
        }
        sign = s->for_.step_sign;
        if (ltype_is_unsigned(S)) sign = 1;
    } else {
        S = T;
        es = lir_int(a, T, 1);
        sign = 1;
    }
    lend = lir_new_label(f);
    if (s->for_.by && !s->for_.by->cv.known) {
        /* a zero step panics at the step expression (§4.5) */
        LLabelId lz = lir_new_label(f), lok = lir_new_label(f);
        Span bs = or_span(s->for_.by->span, sp);
        LStmt *p;
        lower_emit_branch(L, sp, lir_binary(a, BIN_EQ, LT_BOOL, es, lir_int(a, S, 0)), lz, lok);
        lower_emit_label(L, sp, lz);
        p = lir_stmt(a, f, LS_PANIC, bs);
        p->panic.kind = LIR_PANIC_ZERO_STEP;
        p->panic.msg = NULL;
        lower_emit_label(L, sp, lok);
    }
    n = lir_new_temp(a, f, LT_U64);
    k = lir_new_temp(a, f, LT_U64);
    {
        LLabelId lup = 0, ldown = 0, ljoin = 0;
        if (sign == 0) {
            lup = lir_new_label(f);
            ldown = lir_new_label(f);
            ljoin = lir_new_label(f);
            lower_emit_branch(L, sp, lir_binary(a, BIN_LT, LT_BOOL, es, lir_int(a, S, 0)), ldown, lup);
            lower_emit_label(L, sp, lup);
        }
        if (sign >= 0) {
            LLabelId lcu = lir_new_label(f);
            lower_emit_branch(L, sp, lir_binary(a, BIN_LE, LT_BOOL, eb, ea), lend, lcu);
            lower_emit_label(L, sp, lcu);
            trip_count(L, sp, n, eb, ea, u64(L, es));
            if (sign == 0) {
                lower_emit_jump(L, sp, ljoin);
                lower_emit_label(L, sp, ldown);
            }
        }
        if (sign <= 0) {
            LLabelId lcd = lir_new_label(f);
            lower_emit_branch(L, sp, lir_binary(a, BIN_LE, LT_BOOL, ea, eb), lend, lcd);
            lower_emit_label(L, sp, lcd);
            trip_count(L, sp, n, ea, eb, lir_binary(a, BIN_SUB, LT_U64, u64c(L, 0), u64(L, es)));
        }
        if (sign == 0) lower_emit_label(L, sp, ljoin);
    }
    set_temp_id(L, sp, k, u64c(L, 0));
    lhead = lir_new_label(f);
    lbody = lir_new_label(f);
    lower_emit_label(L, sp, lhead);
    lower_emit_branch(L, sp, lir_binary(a, BIN_EQ, LT_BOOL, lir_temp(a, f, k), lir_temp(a, f, n)), lend, lbody);
    lower_emit_label(L, sp, lbody);
    {
        /* i := (T)((u64)%a + %k * (u64)%s): a fresh value every iteration */
        LExpr *off = lir_binary(a, BIN_MUL, LT_U64, lir_temp(a, f, k), u64(L, es));
        LStmt *set = lir_stmt(a, f, LS_SET_LOCAL, sp);
        set->set_local.dst = (LLocalId)sym->index;
        set->set_local.value = lower_coerce(L, T, lir_binary(a, BIN_ADD, LT_U64, u64(L, ea), off));
    }
    push_loop(L, s, lend, 0);
    lower_block(L, &s->for_.body);
    lcont = pop_loop(L);
    if (lcont) lower_emit_label(L, end, lcont);
    set_temp_id(L, end, k, lir_binary(a, BIN_ADD, LT_U64, lir_temp(a, f, k), u64c(L, 1)));
    lower_emit_jump(L, end, lhead);
    lower_emit_label(L, end, lend);
}

/* Case constant bits normalised at the switch value's type (sign- or
 * zero-extended to 64 bits; bool 0 / 1), as ExprConst.bits already is. */
static uint64_t case_bits(LType t, uint64_t bits) {
    unsigned w = ltype_bits(t);
    uint64_t mask;
    if (t == LT_BOOL) return bits != 0;
    if (w == 0 || w >= 64) return bits;
    mask = (UINT64_C(1) << w) - 1;
    bits &= mask;
    if (ltype_is_signed(t) && ((bits >> (w - 1)) & 1)) bits |= ~mask;
    return bits;
}

static void lower_switch(Lowerer *L, const Stmt *s) {
    Arena *a = arena(L);
    LFunc *f = L->fn;
    size_t i, j, ncases = vec_len(s->switch_.cases);
    Span end = or_span(s->switch_.end_span, s->span);
    LLabelId lend, ldef = 0;
    LLabelId *arm;
    LStmt *sw;
    LExpr *v;
    if (!s->switch_.value) {
        lower_ice(L, s->span, "switch without a value");
        return;
    }
    v = once(L, s->span, lower_expr(L, s->switch_.value));
    if (!ltype_is_int(v->type) && v->type != LT_BOOL) {
        lower_ice(L, s->switch_.value->span, "switch value is not an integer or bool (sema guarantee S16)");
        return;
    }
    lend = lir_new_label(f);
    arm = ncases ? ARENA_NEW_ARRAY(a, LLabelId, ncases) : NULL;
    sw = lir_stmt(a, f, LS_SWITCH, s->span);
    sw->sw.value = v;
    sw->sw.cases = NULL;
    for (i = 0; i < ncases; i++) {
        const SwitchCase *c = &s->switch_.cases[i];
        arm[i] = lir_new_label(f);
        if (c->is_default) {
            if (!ldef) ldef = arm[i];
            continue;
        }
        for (j = 0; j < vec_len(c->values); j++) {
            const Expr *cv = c->values[j];
            LCase lc;
            if (!cv || !cv->cv.known) {
                lower_ice(L, cv ? cv->span : c->span, "case value is not a folded constant (sema guarantee S16)");
                continue;
            }
            lc.value = case_bits(v->type, cv->cv.bits);
            lc.target = arm[i];
            vec_push(a, sw->sw.cases, lc);
        }
    }
    sw->sw.default_label = ldef ? ldef : lend;
    for (i = 0; i < ncases; i++) {
        const SwitchCase *c = &s->switch_.cases[i];
        Span cs = or_span(c->span, s->span);
        if (diag_should_stop(&L->c->diag)) return;
        lower_emit_label(L, cs, arm[i]);
        lower_block(L, &c->body);
        /* no fallthrough: every arm leaves the switch */
        lower_emit_jump(L, end, lend);
    }
    lower_emit_label(L, end, lend);
}

static void lower_jump_stmt(Lowerer *L, const Stmt *s) {
    size_t i = vec_len(L->loops);
    const Stmt *target = s->jump.target;
    while (i > 0 && L->loops[i - 1].loop != target) i--;
    if (!target || i == 0) {
        lower_ice(L, s->span, "break / continue without an enclosing target loop (sema guarantee S15)");
        return;
    }
    /* M7: leave every scope up to and including the loop's body */
    lower_run_defers(L, L->loops[i - 1].scope_base);
    if (s->kind == STMT_BREAK) {
        lower_emit_jump(L, s->span, L->loops[i - 1].brk);
        return;
    }
    if (!L->loops[i - 1].cont) L->loops[i - 1].cont = lir_new_label(L->fn);
    lower_emit_jump(L, s->span, L->loops[i - 1].cont);
}

/* ---- M7 statements (lir.h "M7 LOWERING CONTRACT") ------------------------------- */

/* A str message (panic statement, TRUST ME) as a value that stays valid
 * until the LS_PANIC: a temp, or a constant (a string literal, a zero
 * str). */
static LExpr *panic_message(Lowerer *L, const Expr *msg) {
    LExpr *v = lower_expr(L, msg);
    if (v->type != LT_AGG || !type_is_str(type_unqual(v->sty))) {
        lower_ice(L, msg->span, "panic message is not a str (sema guarantees S67 / S69)");
        return NULL;
    }
    return lower_spill(L, v);
}

static void emit_panic(Lowerer *L, Span span, int kind, StrId msg, LExpr *value) {
    LStmt *p = lir_stmt(arena(L), L->fn, LS_PANIC, span);
    p->panic.kind = kind;
    p->panic.msg = msg;
    p->panic.value = value;
}

/* TRUST ME c [, m]: ALWAYS checked, whatever -O / --checked (it is not an
 * LS_CHECK); m is evaluated only when c is false.
 *     branch c Lok Lfail ; Lfail: [m] ; panic assert "<c as written>" [m] ;
 *     Lok:
 * The panic's position is the condition's (§7). */
static void lower_assert(Lowerer *L, const Stmt *s) {
    const AssertInfo *ai = &s->assert_;
    LLabelId lok, lfail;
    LExpr *c, *v = NULL;
    if (!ai->cond || !ai->cond_text) {
        lower_ice(L, s->span, "assertion without a condition or its text (sema guarantee S67)");
        return;
    }
    c = lower_cond(L, ai->cond);
    lok = lir_new_label(L->fn);
    lfail = lir_new_label(L->fn);
    lower_emit_branch(L, s->span, c, lok, lfail);
    lower_emit_label(L, s->span, lfail);
    if (ai->msg) {
        L->stmt_span = s->span;
        v = panic_message(L, ai->msg);
    }
    emit_panic(L, or_span(ai->cond_span, s->span), LIR_PANIC_ASSERT, ai->cond_text, v);
    lower_emit_label(L, s->span, lok);
}

/* WHAT THE FUCK DID I DO WRONG [m]: flushes stdout and exits 1; pending
 * defers do not run. */
static void lower_panic(Lowerer *L, const Stmt *s) {
    LExpr *v = s->panic.msg ? panic_message(L, s->panic.msg) : NULL;
    emit_panic(L, s->span, LIR_PANIC_EXPLICIT, NULL, v);
}

/* Is sym the local `name` of the function being lowered (sema G2)? */
static bool local_ok(Lowerer *L, const Symbol *sym) {
    return sym && sym->kind == SYM_VAR && sym->index < vec_len(L->fn->locals) &&
           L->fn->locals[sym->index].name == sym->name;
}

static const Type *ptr_to(Lowerer *L, const Type *t, unsigned q) {
    return type_ptr(L->c, q ? type_qualified(L->c, t, q) : t);
}

/* TWO WEEKS [i,] [&]x[: T] IN xs (S72; lir.h "for-in"): xs evaluated once
 * and its (ptr, len) snapshot, then
 *     %k := 0
 *     Lhead: branch (%k < %n) Lbody Lend
 *     Lbody: [i := %k] ; x := elem_init ; body ; [Lcont:] %k := %k + 1 ;
 *            jump Lhead
 *     Lend:
 * where the element is (load (%p + %k)), or the pointer (%p + %k) when
 * binding by pointer: in range by construction, so no check. */
static void lower_for_in(Lowerer *L, const Stmt *s) {
    Arena *a = arena(L);
    LFunc *f = L->fn;
    const Expr *src = s->for_in.source;
    const Type *E = s->for_in.elem_type;
    const Type *st = src ? type_unqual(src->type) : NULL;
    const Symbol *es = s->for_in.elem_sym, *is = s->for_in.index_sym;
    Span sp = s->span;
    Span end = or_span(s->for_in.end_span, sp);
    const Type *pe;
    LExpr *p = NULL, *n = NULL, *k;
    LTempId tp, tk;
    LLabelId lhead, lbody, lend, lcont;
    if (!src || !E || !local_ok(L, es) || (is && !local_ok(L, is)) || !s->for_in.elem_init) {
        lower_ice(L, sp, "for-in loop without its source, element type or variables (sema guarantee S72)");
        return;
    }
    E = type_unqual(E);
    pe = ptr_to(L, E, s->for_in.elem_quals);
    lower_loop_goto_label(L, &s->for_in.loop, sp); /* before the source */
    L->stmt_span = sp;
    switch (s->for_in.src) {
    case FORIN_ARRAY_PLACE: {
        /* in place: the address of the array once (with the checks of
         * the pointers it goes through) */
        LPlace pl;
        if (!type_is_array(st) || !lower_place(L, src, true, &pl)) {
            if (!type_is_array(st)) lower_ice(L, src->span, "for-in over a non-array place (sema guarantee S72)");
            return;
        }
        p = lir_array_elems(a, lower_place_addr(L, &pl), pe);
        n = lir_int(a, LT_USIZE, st->count);
        break;
    }
    case FORIN_ARRAY_VALUE: {
        /* materialised into a temp, then iterated in place there */
        LTempId tv;
        LExpr *v;
        if (!type_is_array(st)) break;
        v = lower_expr(L, src);
        if (v->kind == LE_TEMP && v->sty == st) {
            tv = v->temp; /* a call result: already a temp of its own */
        } else {
            tv = lir_new_temp_sty(a, f, LT_AGG, st);
            set_temp_id(L, sp, tv, v);
        }
        p = lir_array_elems(a, lir_addr(a, LADDR_TEMP, tv, type_ptr(L->c, st)), pe);
        n = lir_int(a, LT_USIZE, st->count);
        break;
    }
    case FORIN_ARRAY_PTR: {
        const Type *at = type_unqual(type_pointee(st));
        LExpr *q;
        if (!type_is_array(at)) break;
        q = once(L, sp, lower_expr(L, src));
        lower_check_null(L, q, src->span); /* --checked only */
        p = lir_array_elems(a, q, pe);
        n = lir_int(a, LT_USIZE, at->count);
        break;
    }
    case FORIN_SLICE:
    case FORIN_STR: {
        LExpr *v;
        if (!type_is_slice(st) && !type_is_str(st)) break;
        v = once(L, sp, lower_expr(L, src));
        if (v->kind != LE_TEMP) v = lower_spill(L, v);
        p = lir_field(a, v, LFIELD_PTR, pe);
        n = lir_field(a, v, LFIELD_LEN, NULL);
        break;
    }
    case FORIN_NONE: break;
    }
    if (!p || !n) {
        lower_ice(L, src->span, "for-in source of an unexpected type (sema guarantee S72)");
        return;
    }
    tp = lir_new_temp_sty(a, f, LT_PTR, pe);
    set_temp_id(L, sp, tp, p);
    p = lir_temp(a, f, tp);
    if (n->kind != LE_INT) n = once(L, sp, n);
    tk = lir_new_temp(a, f, LT_USIZE);
    set_temp_id(L, sp, tk, lir_int(a, LT_USIZE, 0));
    k = lir_temp(a, f, tk);
    lhead = lir_new_label(f);
    lbody = lir_new_label(f);
    lend = lir_new_label(f);
    lower_emit_label(L, sp, lhead);
    lower_emit_branch(L, sp, lir_binary(a, BIN_LT, LT_BOOL, k, n), lbody, lend);
    lower_emit_label(L, sp, lbody);
    if (is) set_local_id(L, (LLocalId)is->index, lir_temp(a, f, tk), sp);
    {
        LExpr *at = lir_ptr_add(a, lir_temp(a, f, tp), lir_temp(a, f, tk), false);
        LExpr *v;
        L->forin_elem = s->for_in.by_ptr
                            ? at
                            : lir_load(a, at, ltype_of(E), E, (s->for_in.elem_quals & TQ_VOLATILE) != 0);
        L->forin_loop = s;
        L->stmt_span = sp;
        v = lower_expr(L, s->for_in.elem_init);
        L->forin_elem = NULL;
        L->forin_loop = NULL;
        set_local_id(L, (LLocalId)es->index, v, sp);
    }
    push_loop(L, s, lend, 0);
    lower_block(L, &s->for_in.body);
    lcont = pop_loop(L);
    if (lcont) lower_emit_label(L, end, lcont);
    set_temp_id(L, end, tk, lir_binary(a, BIN_ADD, LT_USIZE, lir_temp(a, f, tk), lir_int(a, LT_USIZE, 1)));
    lower_emit_jump(L, end, lhead);
    lower_emit_label(L, end, lend);
}

static void lower_exit(Lowerer *L, const Stmt *s) {
    LExpr *code = s->exit_.code ? lower_coerce(L, LT_I32, lower_expr(L, s->exit_.code)) : lir_int(arena(L), LT_I32, 0);
    LStmt *ls = lir_stmt(arena(L), L->fn, LS_EXIT, s->span);
    ls->exit_.code = code;
}

void lower_stmt(Lowerer *L, const Stmt *s) {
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
    case STMT_FOR: lower_for(L, s); return;
    case STMT_DO_WHILE: lower_do_while(L, s); return;
    case STMT_BREAK:
    case STMT_CONTINUE: lower_jump_stmt(L, s); return;
    case STMT_SWITCH: lower_switch(L, s); return;
    case STMT_EXIT: lower_exit(L, s); return;
    case STMT_FREE: lower_free(L, s); return; /* M4 */
    /* M7 (lir.h "M7 LOWERING CONTRACT"; defers and gotos in lower_defer.c) */
    case STMT_DEFER: lower_defer_stmt(L, s); return;
    case STMT_ASSERT: lower_assert(L, s); return;
    case STMT_PANIC: lower_panic(L, s); return;
    case STMT_GOTO: lower_goto(L, s); return;
    case STMT_LABEL: lower_label_stmt(L, s); return;
    case STMT_FOR_IN: lower_for_in(L, s); return;
    }
}

/* M7: every block is a scope for its defers (lower_defer.c): falling off
 * its end runs them. */
void lower_block(Lowerer *L, const Block *b) {
    size_t i;
    lower_scope_push(L, b);
    for (i = 0; i < vec_len(b->stmts); i++) {
        if (diag_should_stop(&L->c->diag)) break;
        lower_stmt(L, b->stmts[i]);
    }
    lower_scope_pop(L);
}

/* The LIR return type of a function: from its signature (M3: sema.h S14;
 * main gives LT_I32 only with GIVE THESE PEOPLE AIR i32), or for a
 * hand-built AST without a signature the M1 rule (i32 iff GIVE THESE PEOPLE
 * AIR, main void). */
static LType func_ret(Lowerer *L, const FuncDecl *fd, bool is_main) {
    LType t;
    if (!fd->sig) return !is_main && fd->returns_value ? LT_I32 : LT_VOID;
    t = fd->sig->ret ? ltype_of(fd->sig->ret) : LT_VOID;
    if (is_main && t != LT_VOID && t != LT_I32) {
        lower_ice(L, fd->open_span, "main returns a type other than i32 (sema guarantee S14)");
        return LT_VOID;
    }
    return t;
}

/* M6: the mangling path of a declaration's module ("" without one). */
static const char *decl_module_path(const Decl *d) {
    return d && d->module && d->module->mangle_path ? d->module->mangle_path : "";
}

/* M6 (lir.h "c types"): the sema type a value of LType t must carry so emit
 * spells it exactly: pointers, aggregates and fn values as M4 / M5, and c_*
 * integers. NULL otherwise. */
static const Type *sty_for(const Type *t, LType lt) {
    const Type *u = type_unqual(t);
    if (!u) return NULL;
    if (lt == LT_PTR || lt == LT_AGG || lt == LT_FN || type_is_c_int(u)) return u;
    return NULL;
}

/* Create the LFunc for a declaration: name, return type and every local
 * (params first, typed by their symbols), so that calls can target it
 * before its body is lowered. */
static LFunc *declare_func(Lowerer *L, const Decl *d, bool is_main) {
    Arena *a = &L->c->arena;
    const FuncDecl *fd = &d->func;
    LFunc *f = ARENA_NEW(a, LFunc);
    size_t i;
    f->name = is_main ? NULL : fd->name.name;
    f->is_main = is_main;
    f->ret = func_ret(L, fd, is_main);
    if (fd->sig) f->ret_sty = sty_for(fd->sig->ret, f->ret); /* M4; M5: records, fn values; M6: c_* */
    f->span = fd->open_span;
    /* M6: module, linkage, signature */
    f->module_path = decl_module_path(d);
    f->sig = fd->sig;
    f->variadic = fd->variadic || (fd->sig && fd->sig->variadic);
    f->uses_va = f->variadic && fd->uses_va;
    if (d->kind == DECL_FUNC && d->ffi.export_) {
        f->linkage = LLINK_EXPORT;
        f->c_name = d->ffi.c_name ? d->ffi.c_name : d->ffi.export_name ? d->ffi.export_name : fd->name.name;
    }
    if (d->kind == DECL_FUNC) { /* M9 */
        f->inline_ = d->ffi.inline_;
        f->noreturn = d->ffi.noreturn;
    }
    if (fd->sig && fd->sig->nparams != vec_len(fd->params))
        lower_ice(L, fd->open_span, "signature does not match the parameters (sema guarantee S14)");
    for (i = 0; i < vec_len(fd->locals); i++) {
        const Symbol *sym = fd->locals[i];
        if (!sym || sym->index != i || (i < vec_len(fd->params)) != (sym->kind == SYM_PARAM)) {
            lower_ice(L, fd->open_span, "inconsistent locals table (sema guarantee G2)");
            break;
        }
        if (sym->type && ltype_of(sym->type) == LT_VOID)
            lower_ice(L, sym->decl_span, "local without a concrete scalar type (sema guarantee S6)");
        {
            LLocalId id = lir_add_local(a, f, sym->name, lower_sym_ltype(sym), sym->decl_span, sym->kind == SYM_PARAM);
            /* M4: the sema type (unqualified) and the declared qualifiers */
            f->locals[id].sty = sym->type ? type_unqual(sym->type) : NULL;
            f->locals[id].quals = (uint8_t)type_quals(sym->type);
            /* M5: @align(n) on a HEY CHRISTMAS TREE local (S55) */
            f->locals[id].align = sym->kind == SYM_VAR && sym->var ? sym->var->attrs.align_value : 0;
            /* M7: STAY HERE (S68; its init is lowered with the body) */
            f->locals[id].is_static = sym->kind == SYM_VAR && sym->is_static;
        }
    }
    f->nparams = vec_len(fd->params);
    if (vec_len(f->locals) < f->nparams) {
        lower_ice(L, fd->open_span, "parameters missing from the locals table (sema guarantee G2)");
        f->nparams = vec_len(f->locals);
    }
    return f;
}

/* M6: the LFunc of an extern function (LLINK_EXTERN: no body, no locals;
 * parameter types come from its signature, S59). */
static LFunc *declare_extern_func(Lowerer *L, const Decl *d) {
    Arena *a = &L->c->arena;
    const FuncDecl *fd = &d->func;
    LFunc *f = ARENA_NEW(a, LFunc);
    f->name = fd->name.name;
    f->span = span_is_none(d->ext.kw_span) ? d->span : d->ext.kw_span;
    f->module_path = decl_module_path(d);
    f->linkage = LLINK_EXTERN;
    f->c_name = d->ext.c_name ? d->ext.c_name : fd->name.name;
    f->sig = fd->sig;
    f->variadic = fd->sig ? fd->sig->variadic : fd->variadic;
    if (!fd->sig) {
        lower_ice(L, f->span, "extern without a signature (sema guarantee S59)");
        f->ret = LT_VOID;
        return f;
    }
    f->ret = fd->sig->ret ? ltype_of(fd->sig->ret) : LT_VOID;
    f->ret_sty = sty_for(fd->sig->ret, f->ret);
    f->nparams = fd->sig->nparams;
    return f;
}

/* The value a function returns when control reaches its closing line. */
static LExpr *fall_off_value(Lowerer *L, const FuncDecl *fd, const LFunc *f) {
    Arena *a = &L->c->arena;
    if (f->ret == LT_VOID) return NULL;
    if (f->ret == LT_PTR || f->ret == LT_AGG || f->ret == LT_FN)
        return lir_zero(a, f->ret, f->ret_sty); /* M4: dead code (E0501) */
    /* main with GIVE THESE PEOPLE AIR i32: exit status 0 (§4.6) */
    if (f->is_main) return lir_int(a, f->ret, 0);
    /* the legacy ICONST_1/IRETURN quirk (W0502 is sema's) */
    if (!fd->sig || fd->sig->legacy) return lir_int(a, f->ret, 1);
    /* any other typed function cannot get here (E0501), but C needs a
     * return: a zero of the type (dead code) */
    if (ltype_is_float(f->ret)) return lir_float(a, f->ret, 0.0);
    return lir_int(a, f->ret, 0);
}

/* M7 (S68): the constant initialisers of the function's STAY HERE statics
 * (forms of LGlobal.init; `&` of an earlier static is LADDR_LOCAL). Lowered
 * when every function and global exists, as a global's is. */
static void lower_static_inits(Lowerer *L, const FuncDecl *fd, LFunc *f) {
    size_t i;
    for (i = 0; i < vec_len(fd->locals) && i < vec_len(f->locals); i++) {
        const Symbol *sym = fd->locals[i];
        LVar *v = &f->locals[i];
        if (!v->is_static || !sym || !sym->var || !sym->var->init) continue;
        L->stmt_span = sym->decl_span;
        v->init = lower_global_init(L, sym->var->init, type_unqual(sym->type));
    }
}

static void lower_body(Lowerer *L, const Decl *d, LFunc *f) {
    const FuncDecl *fd = &d->func;
    Span end = span_is_none(fd->close_span) ? fd->open_span : fd->close_span;
    LStmt *ret;
    L->fn = f;
    L->decl = d;
    L->loops = NULL;
    /* M7: per-function scope, defer and label state */
    L->scopes = NULL;
    L->ndefers = 0;
    memset(&L->labels, 0, sizeof L->labels);
    memset(&L->defer_temps, 0, sizeof L->defer_temps);
    L->forin_elem = NULL;
    L->forin_loop = NULL;
    lower_static_inits(L, fd, f);
    /* M6: a variadic definition that reads its extra arguments starts its
     * va_list first (lir.h "variadic bodies") */
    if (f->uses_va) lir_stmt(&L->c->arena, f, LS_VA_START, fd->open_span);
    lower_block(L, &fd->body);
    /* Fallthrough return, emitted even after an explicit return (dead code
     * is harmless in C). */
    if (f->uses_va) lir_stmt(&L->c->arena, f, LS_VA_END, end);
    if (f->noreturn) {
        /* M9 (S75): the end of a @noreturn body is unreachable, and C
         * `_Noreturn` forbids `return`: a panic keeps the promise even where
         * the C compiler cannot prove the end dead */
        ret = lir_stmt(&L->c->arena, f, LS_PANIC, end);
        ret->panic.kind = LIR_PANIC_EXPLICIT;
        ret->panic.msg = compiler_intern(L->c, "a @noreturn function reached its end", 36);
        ret->panic.value = NULL;
    } else {
        ret = lir_stmt(&L->c->arena, f, LS_RETURN, end);
        ret->ret.value = fall_off_value(L, fd, f);
    }
    L->fn = NULL;
    L->decl = NULL;
}

/* M3: LProgram.globals, one entry per AstProgram.globals (LGlobalId ==
 * Symbol.index), constants included; initialisers are folded constants of
 * the global's type (sema.h S17 / S18). M6: every module's globals in load
 * order, then one LLINK_EXTERN entry per distinct extern variable. */
static void declare_globals(Lowerer *L) {
    Arena *a = &L->c->arena;
    size_t i;
    for (i = 0; i < vec_len(L->ap->globals); i++) {
        const Decl *d = L->ap->globals[i];
        const VarDecl *v = &d->var;
        const Symbol *sym = v->sym;
        LGlobal g;
        memset(&g, 0, sizeof g);
        g.name = v->name.name;
        g.span = d->span;
        g.is_const = v->is_const;
        g.module_path = decl_module_path(d); /* M6 */
        g.type = sym && sym->type ? ltype_of(sym->type) : LT_VOID;
        g.sty = sym && sym->type ? type_unqual(sym->type) : NULL; /* M4 */
        g.quals = sym ? (uint8_t)type_quals(sym->type) : 0;
        g.align = v->attrs.align_value; /* M5 (S55) */
        if (d->kind != DECL_VAR || !sym || sym->index != i || (sym->kind != SYM_GLOBAL && sym->kind != SYM_CONST) ||
            g.type == LT_VOID) {
            lower_ice(L, d->span, "global without a resolved symbol and type (sema guarantee S18)");
            g.type = LT_I32;
            g.sty = NULL;
        } else if (v->init && (g.type == LT_PTR || g.type == LT_AGG || g.type == LT_FN)) {
            /* M4: a constant tree (S36); M5: records, fn values (S54) */
            g.init = lower_global_init(L, v->init, g.sty);
        } else if (v->init) {
            if (!v->init->cv.known || !v->init->type || ltype_of(v->init->type) != g.type)
                lower_ice(L, v->init->span, "global initialiser is not a folded constant of its type (sema S17/S18)");
            else
                g.init = lower_const(L, v->init, g.type);
        } else if (g.is_const) {
            lower_ice(L, d->span, "constant without an initialiser (sema guarantee S17)");
        }
        vec_push(a, L->prog->globals, g);
    }
}

/* M6: one LLINK_EXTERN LGlobal per distinct extern variable (canonical
 * declaration, AstProgram.externs order); duplicates map to it. Their ids
 * follow the ArnoldC globals (LGlobalId == Symbol.index for those) and are
 * assigned BEFORE any initialiser is lowered (an initialiser may take
 * `&ext`); the entries are returned and appended after the globals. */
static LGlobal *plan_extern_vars(Lowerer *L) {
    LGlobal *out = NULL;
    Arena *a = &L->c->arena;
    size_t i, n = vec_len(L->ap->externs);
    uint32_t base = (uint32_t)vec_len(L->ap->globals);
    for (i = 0; i < n; i++) {
        const Decl *d = L->ap->externs[i];
        const Decl *canon = d->ext.canonical ? d->ext.canonical : d;
        const Symbol *sym = d->var.sym;
        LGlobal g;
        size_t k;
        if (d->kind != DECL_EXTERN_VAR) continue;
        if (canon != d) {
            for (k = 0; k < i; k++)
                if (L->ap->externs[k] == canon) break;
            if (k < i && L->extern_gid[k] != UINT32_MAX) {
                L->extern_gid[i] = L->extern_gid[k];
                continue;
            }
        }
        memset(&g, 0, sizeof g);
        g.name = d->var.name.name;
        g.span = span_is_none(d->ext.kw_span) ? d->span : d->ext.kw_span;
        g.module_path = decl_module_path(d);
        g.linkage = LLINK_EXTERN;
        g.c_name = d->ext.c_name ? d->ext.c_name : d->var.name.name;
        g.type = sym && sym->type ? ltype_of(sym->type) : LT_VOID;
        g.sty = sym && sym->type ? type_unqual(sym->type) : NULL;
        g.quals = sym ? (uint8_t)type_quals(sym->type) : 0;
        if (!sym || sym->kind != SYM_GLOBAL || g.type == LT_VOID) {
            lower_ice(L, d->span, "extern variable without a resolved symbol and type (sema guarantee S59)");
            g.type = LT_I32;
            g.sty = NULL;
        }
        L->extern_gid[i] = base + (uint32_t)vec_len(out);
        vec_push(a, out, g);
    }
    return out;
}

/* M6: LProgram.link_libs: the @link libraries of every extern, deduped, in
 * first-seen order (AstProgram.externs order, lines in order). */
static void collect_link_libs(Lowerer *L) {
    size_t i, k, j;
    for (i = 0; i < vec_len(L->ap->externs); i++) {
        const Decl *d = L->ap->externs[i];
        for (k = 0; k < vec_len(d->ffi.links); k++) {
            StrId lib = d->ffi.links[k];
            bool seen = false;
            if (!lib) continue;
            for (j = 0; j < vec_len(L->prog->link_libs); j++)
                if (L->prog->link_libs[j] == lib) seen = true;
            if (!seen) vec_push(&L->c->arena, L->prog->link_libs, lib);
        }
    }
}

/* M6: the LFuncs of the externs: one per distinct C symbol (canonical
 * declaration, AstProgram.externs order), after the ArnoldC functions. */
static void declare_extern_funcs(Lowerer *L) {
    Arena *a = &L->c->arena;
    size_t i, n = vec_len(L->ap->externs);
    for (i = 0; i < n; i++) {
        const Decl *d = L->ap->externs[i];
        const Decl *canon = d->ext.canonical ? d->ext.canonical : d;
        size_t k;
        if (d->kind != DECL_EXTERN_FUNC) continue;
        if (canon != d) {
            for (k = 0; k < i; k++)
                if (L->ap->externs[k] == canon) break;
            if (k < i && L->by_extern[k]) {
                L->by_extern[i] = L->by_extern[k];
                /* the duplicate's own @link lines count too */
                continue;
            }
        }
        L->by_extern[i] = declare_extern_func(L, d);
        vec_push(a, L->prog->funcs, L->by_extern[i]);
    }
    for (i = 0; i < n; i++) {
        const Decl *d = L->ap->externs[i];
        size_t k;
        if (L->by_extern[i] && d->ffi.noreturn) L->by_extern[i]->noreturn = true; /* M9: any declaration */
        if (!L->by_extern[i] || !vec_len(d->ffi.links)) continue;
        for (k = 0; k < vec_len(d->ffi.links); k++) vec_push(a, L->by_extern[i]->links, d->ffi.links[k]);
    }
}

LProgram *lower_program(Compiler *c, const AstModule *m) {
    /* a one-module view of m that does not touch m (hand-built ASTs of the
     * unit tests have no module fields): the program-wide vecs are m's */
    AstProgram *p = ARENA_NEW(&c->arena, AstProgram);
    vec_push(&c->arena, p->modules, (AstModule *)m);
    p->root = (AstModule *)m;
    p->funcs = m->decls;
    p->globals = m->globals;
    p->types = m->types;
    p->externs = m->externs;
    return lower_program_ast(c, p);
}

LProgram *lower_program_ast(Compiler *c, const AstProgram *p) {
    Lowerer L;
    const AstModule *m = p->root ? p->root : vec_len(p->modules) ? p->modules[0] : NULL;
    const Decl *main_decl;
    size_t i, n = vec_len(p->funcs), ne = vec_len(p->externs);
    memset(&L, 0, sizeof L);
    L.c = c;
    L.m = m;
    L.ap = p;
    L.checked = compiler_checks_enabled(c); /* M4: read by lower_checks.c only */
    L.fn = NULL;
    L.decl = NULL;
    L.stmt_span = span_none();
    L.prog = ARENA_NEW(&c->arena, LProgram);
    L.prog->src = m ? m->src : NULL;
    L.prog->module_path = "";
    L.prog->ast = p;
    /* M6: no C `main` with -c unless --main (contract "names") */
    L.prog->emit_c_main = !c->opts.compile_only || c->opts.emit_main;
    L.by_decl = n ? ARENA_NEW_ARRAY(&c->arena, LFunc *, n) : NULL;
    L.by_extern = ne ? ARENA_NEW_ARRAY(&c->arena, LFunc *, ne) : NULL;
    L.extern_gid = ne ? ARENA_NEW_ARRAY(&c->arena, uint32_t, ne) : NULL;
    for (i = 0; i < ne; i++) L.extern_gid[i] = UINT32_MAX;
    if (!m) return L.prog;
    main_decl = m->main;
    /* Without sema (unit tests of the M0 subset) m->main is unset: the
     * first IT'S SHOWTIME of the root is the main, as sema would decide
     * (G1). IT'S SHOWTIME of another module never reaches lowering (E0606). */
    for (i = 0; !main_decl && i < n; i++)
        if (p->funcs[i]->kind == DECL_MAIN && (!p->funcs[i]->module || p->funcs[i]->module == m))
            main_decl = p->funcs[i];
    for (i = 0; i < n; i++) {
        const Decl *d = p->funcs[i];
        if (d->kind == DECL_MAIN && d != main_decl) continue; /* E0204 / E0606 (sema); never reached from the driver */
        L.by_decl[i] = declare_func(&L, d, d->kind == DECL_MAIN);
        vec_push(&c->arena, L.prog->funcs, L.by_decl[i]);
        if (d == main_decl) L.prog->main = L.by_decl[i];
    }
    declare_extern_funcs(&L); /* M6 */
    collect_link_libs(&L);
    {
        /* M5: after the functions, whose values a global may hold (S54);
         * M6: then the extern variables, whose ids are known up front */
        LGlobal *ext = plan_extern_vars(&L);
        declare_globals(&L);
        for (i = 0; i < vec_len(ext); i++) vec_push(&c->arena, L.prog->globals, ext[i]);
    }
    for (i = 0; i < n; i++) {
        if (p->funcs[i] == m->legacy_entry && L.by_decl[i]) L.prog->legacy_entry = L.by_decl[i];
        if (diag_should_stop(&c->diag)) break;
        if (L.by_decl[i]) lower_body(&L, p->funcs[i], L.by_decl[i]);
    }
    if (m->load_failure) {
        L.prog->load_failure = compiler_intern(c, m->load_failure, strlen(m->load_failure));
        L.prog->load_failure_span = m->load_failure_span;
    }
    return L.prog;
}
