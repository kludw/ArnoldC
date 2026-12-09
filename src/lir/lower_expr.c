/* lower_expr.c - legacy atoms and the GET TO THE CHOPPER chain fold (§4.4
 * "How the legacy linear form still works", lir.h contract "values" and
 * "chain").
 *
 * Every legacy value is the 32-bit wrapping `int` (LT_I32). A chain
 *     GET TO THE CHOPPER x / HERE IS MY INVITATION a / OP1 b / OP2 c / ...
 * folds strictly top to bottom, acc = acc OPk operand, exactly like the JVM
 * build (which pushed the init, then for each step pushed the operand and
 * applied the operator to the two topmost stack slots):
 *     %t1 := a                           ; HERE IS MY INVITATION line
 *     %t2 := (OP1 i32 %t1 b)             ; OP1 line
 *     %t3 := (OP2 i32 %t2 c)             ; OP2 line
 *     ...
 * One LS_SET_TEMP per step, carrying the step's span, so a division by zero
 * panics with the line of its HE HAD TO SPLIT / I LET HIM GO step.
 *
 *   GET UP / GET DOWN / YOU'RE FIRED      wrapping (emit_c computes in uint64_t)
 *   HE HAD TO SPLIT / I LET HIM GO        checked (ar_div_i32 / ar_mod_i32):
 *                                         zero panics, truncation toward 0,
 *                                         % has the dividend's sign (IDIV/IREM)
 *   YOU ARE NOT YOU YOU ARE ME / LET OFF
 *   SOME STEAM BENNET                     (conv i32 (eq|gt bool %t b)): 0 or 1
 *   KNOCK KNOCK / CONSIDER THAT A DIVORCE (conv i32 (land|lor bool %t b)): 0 or
 *                                         1 with C (= JVM IFEQ/IFNE) truthiness.
 *                                         The JVM short-circuits; the operands
 *                                         here are pure atoms, so evaluating
 *                                         both is unobservable, and C's && / ||
 *                                         short-circuit anyway.
 */
#include "lir/lower_internal.h"

static LExpr *i32_const(Lowerer *L, int64_t v) {
    return lir_int(&L->c->arena, LT_I32, (uint64_t)v);
}

LLocalId lower_name_local(Lowerer *L, const Expr *name) {
    const Symbol *sym;
    if (!name || name->kind != EXPR_NAME || !name->sym) {
        lower_ice(L, name ? name->span : span_none(), "unresolved name (sema guarantee G3)");
        return UINT32_MAX;
    }
    sym = name->sym;
    if ((sym->kind != SYM_VAR && sym->kind != SYM_PARAM) || sym->index >= vec_len(L->fn->locals) ||
        L->fn->locals[sym->index].name != sym->name || (L->decl && sym->owner && sym->owner != L->decl)) {
        lower_ice(L, name->span, "name does not resolve to a local of this function (sema guarantee G3)");
        return UINT32_MAX;
    }
    return (LLocalId)sym->index;
}

LExpr *lower_atom(Lowerer *L, const Expr *e) {
    Arena *a = &L->c->arena;
    if (!e) {
        lower_ice(L, span_none(), "missing operand");
        return i32_const(L, 0);
    }
    switch (e->kind) {
    case EXPR_INT:
        /* G6: int_lit.value is the final value (t1 truncation already
         * applied by sema); the parser guarantees the i32 range. */
        if (e->int_lit.value < INT32_MIN || e->int_lit.value > INT32_MAX) {
            lower_ice(L, e->span, "integer literal outside the i32 range");
            return i32_const(L, 0);
        }
        return i32_const(L, e->int_lit.value);
    case EXPR_BOOL:
        return i32_const(L, e->bool_lit.value ? 1 : 0);
    case EXPR_NAME: {
        LLocalId id = lower_name_local(L, e);
        if (id == UINT32_MAX) return i32_const(L, 0);
        return lir_local(a, L->fn, id);
    }
    case EXPR_ERROR:
        lower_ice(L, e->span, "error node reached lowering (sema guarantee G7)");
        return i32_const(L, 0);
    case EXPR_UNARY:
    case EXPR_BINARY:
        lower_unsupported(L, e->span, "operator expressions");
        return i32_const(L, 0);
    case EXPR_STRING:
    case EXPR_CHAIN:
    case EXPR_CALL:
    case EXPR_READ_INT:
        break;
    }
    lower_ice(L, e->span, "expected an atom (integer, @NO PROBLEMO/@I LIED or a variable)");
    return i32_const(L, 0);
}

/* (op i32 acc b) for one chain step. */
static LExpr *chain_op(Lowerer *L, BinOp op, LExpr *acc, LExpr *b, Span span) {
    Arena *a = &L->c->arena;
    switch (op) {
    case BIN_ADD:
    case BIN_SUB:
    case BIN_MUL:
    case BIN_DIV:
    case BIN_MOD:
        return lir_binary(a, op, LT_I32, acc, b);
    case BIN_EQ:
    case BIN_GT:
    case BIN_LAND:
    case BIN_LOR:
        return lir_conv(a, LT_I32, lir_binary(a, op, LT_BOOL, acc, b));
    case BIN_NE: case BIN_LT: case BIN_LE: case BIN_GE:
    case BIN_BITAND: case BIN_BITOR: case BIN_BITXOR: case BIN_SHL: case BIN_SHR:
        lower_unsupported(L, span, "operators other than the legacy chain operators");
        return acc;
    case BIN_NONE:
    case BIN_COUNT_:
        break;
    }
    lower_ice(L, span, "invalid chain operator");
    return acc;
}

LTempId lower_chain(Lowerer *L, const Expr *chain) {
    Arena *a = &L->c->arena;
    LTempId acc;
    LStmt *s;
    size_t i;
    if (!chain || chain->kind != EXPR_CHAIN || !chain->chain.init) {
        lower_ice(L, chain ? chain->span : span_none(), "malformed GET TO THE CHOPPER chain");
        return 0;
    }
    acc = lir_new_temp(a, L->fn, LT_I32);
    s = lir_stmt(a, L->fn, LS_SET_TEMP, chain->chain.init->span);
    s->set_temp.dst = acc;
    s->set_temp.value = lower_atom(L, chain->chain.init);
    for (i = 0; i < vec_len(chain->chain.steps); i++) {
        const ChainStep *st = &chain->chain.steps[i];
        LExpr *b = lower_atom(L, st->operand);
        LExpr *v = chain_op(L, st->op, lir_temp(a, L->fn, acc), b, st->op_span);
        LTempId next = lir_new_temp(a, L->fn, LT_I32);
        s = lir_stmt(a, L->fn, LS_SET_TEMP, span_is_none(st->span) ? st->op_span : st->span);
        s->set_temp.dst = next;
        s->set_temp.value = v;
        acc = next;
    }
    return acc;
}
