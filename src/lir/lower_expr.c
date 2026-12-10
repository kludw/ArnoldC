/* lower_expr.c - typed expressions (§4.2, §4.4) and the legacy GET TO THE
 * CHOPPER chain fold (lir.h M1 contract "values" / "chain", M2 contract).
 *
 * EXPRESSIONS. lower_expr() turns a sema-annotated Expr into statements
 * appended to the current function plus one PURE LExpr that reads their
 * results:
 *   constants      any node with cv.known -> (T bits) (sema folded it; S2)
 *   names          $local
 *   + - * & | ^    (op T a b); << >> (op T a count). A result narrower than
 *   << >> - ~      32 bits (i8 i16 u8 u16) is stored in a temp of its own
 *                  type (no promotion to int, §4.2); emit_c's casts truncate
 *                  every result to its type anyway, so the temp only makes the
 *                  width visible in the LIR
 *   / %            alone in its own LS_SET_TEMP, bin.span = the operator (the
 *                  panic column, §7)
 *   comparisons    (op bool a b)
 *   && ||          a pure right operand: (land|lor bool a b); a right operand
 *                  that needs statements (a checked / or %, a ternary, ...)
 *                  short-circuits through branches into a bool temp:
 *                      set %r = a ; branch %r Lrhs Lend (|| : Lend Lrhs)
 *                      Lrhs: <rhs statements> ; set %r = b ; Lend:
 *   NOT TO BE      (not bool a)
 *   ternary        branch c Lthen Lelse ; Lthen: set %t = a ; jump Lend ;
 *                  Lelse: set %t = b ; Lend:   (%t assigned once per arm)
 *   conversions    EXPR_CONV / EXPR_CAST -> (conv T a); identities dropped;
 *                  integer constant operands folded
 *   @min / @max    (T min) / (T max)
 *   M3
 *   floats         (f32 / f64 constants, + - * / % and comparisons as pure
 *                  LE_BINARY: float / and % never panic, so they need no
 *                  temp of their own; unary minus; conversions as LE_CONV,
 *                  emit_c saturates float -> integer)
 *   globals        @g (LE_GLOBAL); a constant's every use is folded (S17)
 *   calls          f(args): arguments left to right (each saved into a temp
 *                  when a later one needs statements), converted to the
 *                  parameter types, then `call %t = f(...)`; the call's value
 *                  is %t, so an operand lowered before it is saved first
 * ORDER (§4.2): operands are lowered left to right. Before lowering an
 * operand that needs statements, every operand already lowered that is not
 * a constant or a temp is saved into a temp (lower_spill), so the statements
 * cannot change what it reads. In M2 nothing inside an expression can store
 * (no calls, no assignments), so this is not observable yet, but the shape
 * is fixed now for M3 calls and M4 stores.
 *
 * CHAINS. A chain
 *     GET TO THE CHOPPER x / HERE IS MY INVITATION a / OP1 b / OP2 c / ...
 * folds strictly top to bottom, acc = acc OPk operand, in the target's type
 * T (legacy: i32), exactly like the JVM build (which pushed the init, then
 * for each step pushed the operand and applied the operator to the two
 * topmost stack slots):
 *     %t1 := a                           ; HERE IS MY INVITATION line
 *     %t2 := (OP1 T %t1 b)               ; OP1 line
 *     %t3 := (OP2 T %t2 c)               ; OP2 line
 * One LS_SET_TEMP per step, carrying the step's span, so a division by zero
 * panics with the line of its HE HAD TO SPLIT / I LET HIM GO step (and,
 * from M2, its column).
 *
 *   GET UP / GET DOWN / YOU'RE FIRED      wrapping (emit_c computes in uint64_t)
 *   HE HAD TO SPLIT / I LET HIM GO        checked (ar_div_<T> / ar_mod_<T>):
 *                                         zero panics, truncation toward 0,
 *                                         % has the dividend's sign (IDIV/IREM)
 *   comparisons                           (conv T (op bool %t b)): 0 or 1
 *   KNOCK KNOCK / CONSIDER THAT A DIVORCE (conv T (land|lor bool %t b)): 0 or
 *                                         1 with C (= JVM IFEQ/IFNE) truthiness;
 *                                         an implicit int -> bool conversion
 *                                         sema put around the operand is
 *                                         dropped (the operator tests != 0
 *                                         itself), so legacy LIR is unchanged.
 *                                         The JVM short-circuits: an operand
 *                                         that needs statements (default
 *                                         dialect: a full expression on the
 *                                         step line) is lowered with branches.
 */
#include <float.h>
#include <string.h>

#include "lir/lower_internal.h"
#include "sema/types.h"

static Arena *arena(Lowerer *L) { return &L->c->arena; }

static LExpr *zero(Lowerer *L, LType t) {
    if (ltype_is_float(t)) return lir_float(arena(L), t, 0.0);
    return lir_int(arena(L), t == LT_VOID ? LT_I32 : t, 0);
}

static bool is_comparison(BinOp op) {
    return op == BIN_EQ || op == BIN_NE || op == BIN_LT || op == BIN_LE || op == BIN_GT || op == BIN_GE;
}

static bool is_logical(BinOp op) { return op == BIN_LAND || op == BIN_LOR; }

/* Value of `bits` at type t, normalised: truncated to t's width, then sign-
 * or zero-extended (bool: 0 / 1). */
static uint64_t norm_bits(LType t, uint64_t bits) {
    unsigned w = ltype_bits(t);
    uint64_t mask;
    if (t == LT_BOOL) return bits != 0;
    if (w == 0 || w >= 64) return bits;
    mask = (UINT64_C(1) << w) - 1;
    bits &= mask;
    if (ltype_is_signed(t) && ((bits >> (w - 1)) & 1)) bits |= ~mask;
    return bits;
}

LType lower_expr_ltype(const Expr *e) {
    if (!e) return LT_I32;
    if (e->type) {
        LType t = ltype_of(e->type);
        if (t != LT_VOID) return t;
    }
    if (e->kind == EXPR_BINARY && (is_comparison(e->binary.op) || is_logical(e->binary.op))) return LT_BOOL;
    if (e->kind == EXPR_UNARY && e->unary.op == UN_NOT) return LT_BOOL;
    return LT_I32;
}

/* Has sema folded e to a constant of a concrete type? */
static bool folded(const Expr *e) { return e->cv.known && e->type && ltype_of(e->type) != LT_VOID; }

LExpr *lower_const(Lowerer *L, const Expr *e, LType t) {
    if (ltype_is_float(t)) return lir_float(arena(L), t, e->cv.f);
    return lir_int(arena(L), t == LT_VOID ? LT_I32 : t, e->cv.bits);
}

bool lower_needs_stmts(const Expr *e) {
    if (!e || folded(e)) return false;
    switch (e->kind) {
    case EXPR_BINARY:
        /* integer / and % may panic (own temp); float ones never do */
        if ((e->binary.op == BIN_DIV || e->binary.op == BIN_MOD) && !ltype_is_float(lower_expr_ltype(e)))
            return true;
        return lower_needs_stmts(e->binary.lhs) || lower_needs_stmts(e->binary.rhs);
    case EXPR_UNARY: return lower_needs_stmts(e->unary.operand);
    case EXPR_TERNARY: return true;
    case EXPR_CALL: return true; /* M3: LS_CALL */
    case EXPR_CAST: return lower_needs_stmts(e->cast.operand);
    case EXPR_CONV: return lower_needs_stmts(e->conv.operand);
    case EXPR_ERROR: case EXPR_INT: case EXPR_BOOL: case EXPR_STRING: case EXPR_NAME:
    case EXPR_CHAIN: case EXPR_READ_INT: case EXPR_INTRINSIC:
    case EXPR_FLOAT:
        break;
    }
    return false;
}

static LExpr *set_temp(Lowerer *L, LExpr *value) {
    LTempId t = lir_new_temp(arena(L), L->fn, value->type);
    LStmt *s = lir_stmt(arena(L), L->fn, LS_SET_TEMP, L->stmt_span);
    s->set_temp.dst = t;
    s->set_temp.value = value;
    return lir_temp(arena(L), L->fn, t);
}

static void set_existing_temp(Lowerer *L, LTempId t, LExpr *value) {
    LStmt *s = lir_stmt(arena(L), L->fn, LS_SET_TEMP, L->stmt_span);
    s->set_temp.dst = t;
    s->set_temp.value = value;
}

static void label(Lowerer *L, LLabelId id) { lir_stmt(arena(L), L->fn, LS_LABEL, L->stmt_span)->label = id; }

static void jump(Lowerer *L, LLabelId id) { lir_stmt(arena(L), L->fn, LS_JUMP, L->stmt_span)->label = id; }

static void branch(Lowerer *L, LExpr *cond, LLabelId t, LLabelId f) {
    LStmt *s = lir_stmt(arena(L), L->fn, LS_BRANCH, L->stmt_span);
    s->branch.cond = cond;
    s->branch.if_true = t;
    s->branch.if_false = f;
}

LExpr *lower_spill(Lowerer *L, LExpr *e) {
    if (!e || e->kind == LE_INT || e->kind == LE_FLOAT || e->kind == LE_TEMP) return e;
    return set_temp(L, e);
}

/* A narrow (8/16-bit) integer result goes into a temp of its own type. */
static LExpr *narrow(Lowerer *L, LExpr *e) {
    if (ltype_is_int(e->type) && ltype_bits(e->type) < 32) return set_temp(L, e);
    return e;
}

/* x converted to `to` (C conversion: integer -> integer modulo 2^N,
 * integer -> bool != 0, bool -> integer 0/1). Constants are folded and
 * identities dropped. */
static LExpr *convert(Lowerer *L, LType to, LExpr *x) {
    if (x->type == to || to == LT_VOID) return x;
    if (x->kind == LE_INT && (ltype_is_int(x->type) || x->type == LT_BOOL) && (ltype_is_int(to) || to == LT_BOOL))
        return lir_int(arena(L), to, norm_bits(to, norm_bits(x->type, x->imm)));
    /* f32 -> f64 is exact (other float conversions are emit_c's business) */
    if (x->kind == LE_FLOAT && x->type == LT_F32 && to == LT_F64) return lir_float(arena(L), to, x->fimm);
    return lir_conv(arena(L), to, x);
}

/* x as a truth value (bool; integers != 0). */
static LExpr *truth(Lowerer *L, LExpr *x) { return convert(L, LT_BOOL, x); }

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

/* Short-circuit `a OP rhs` (OP = && or ||) whose right operand needs
 * statements: a bool temp assigned on both paths. `a` is already lowered. */
static LExpr *short_circuit(Lowerer *L, BinOp op, LExpr *a, const Expr *rhs) {
    LTempId r = lir_new_temp(arena(L), L->fn, LT_BOOL);
    LLabelId lrhs = lir_new_label(L->fn);
    LLabelId lend = lir_new_label(L->fn);
    set_existing_temp(L, r, truth(L, a));
    if (op == BIN_LAND) branch(L, lir_temp(arena(L), L->fn, r), lrhs, lend);
    else branch(L, lir_temp(arena(L), L->fn, r), lend, lrhs);
    label(L, lrhs);
    set_existing_temp(L, r, truth(L, lower_expr(L, rhs)));
    label(L, lend);
    return lir_temp(arena(L), L->fn, r);
}

static LExpr *lower_binary(Lowerer *L, const Expr *e, LType t) {
    BinOp op = e->binary.op;
    Span op_span = e->binary.op_span;
    LExpr *a, *b;
    if (!e->binary.lhs || !e->binary.rhs) {
        lower_ice(L, e->span, "binary operator without an operand");
        return zero(L, t);
    }
    if (op <= BIN_NONE || op >= BIN_COUNT_) {
        lower_ice(L, e->span, "invalid binary operator");
        return zero(L, t);
    }
    a = lower_expr(L, e->binary.lhs);
    if (is_logical(op)) {
        /* `a` is stored into the result temp right away, before any of the
         * right operand's statements: no separate spill needed */
        if (lower_needs_stmts(e->binary.rhs)) return short_circuit(L, op, a, e->binary.rhs);
        b = lower_expr(L, e->binary.rhs);
        return lir_binary_at(arena(L), op, LT_BOOL, a, b, op_span);
    }
    if (lower_needs_stmts(e->binary.rhs)) a = lower_spill(L, a);
    b = lower_expr(L, e->binary.rhs);
    if (is_comparison(op)) return lir_binary_at(arena(L), op, LT_BOOL, a, b, op_span);
    if ((op == BIN_DIV || op == BIN_MOD) && !ltype_is_float(t))
        return set_temp(L, lir_binary_at(arena(L), op, t, a, b, op_span));
    return narrow(L, lir_binary_at(arena(L), op, t, a, b, op_span));
}

static LExpr *lower_unary(Lowerer *L, const Expr *e, LType t) {
    LExpr *x;
    if (!e->unary.operand) {
        lower_ice(L, e->span, "unary operator without an operand");
        return zero(L, t);
    }
    switch (e->unary.op) {
    case UN_NEG:
    case UN_BITNOT:
        x = lower_expr(L, e->unary.operand);
        return narrow(L, lir_unary(arena(L), e->unary.op, t, x));
    case UN_NOT:
        x = lower_expr(L, e->unary.operand);
        return lir_unary(arena(L), UN_NOT, LT_BOOL, x);
    case UN_ADDR:
    case UN_DEREF:
        lower_unsupported(L, e->unary.op_span, "address-of and dereference operators");
        return zero(L, t);
    case UN_NONE:
    case UN_COUNT_:
        break;
    }
    lower_ice(L, e->span, "invalid unary operator");
    return zero(L, t);
}

static LExpr *lower_ternary(Lowerer *L, const Expr *e, LType t) {
    LExpr *c;
    LTempId r;
    LLabelId lthen, lelse, lend;
    if (!e->ternary.cond || !e->ternary.then_ || !e->ternary.else_) {
        lower_ice(L, e->span, "incomplete ternary");
        return zero(L, t);
    }
    c = lower_cond(L, e->ternary.cond);
    r = lir_new_temp(arena(L), L->fn, t);
    lthen = lir_new_label(L->fn);
    lelse = lir_new_label(L->fn);
    lend = lir_new_label(L->fn);
    branch(L, c, lthen, lelse);
    label(L, lthen);
    set_existing_temp(L, r, convert(L, t, lower_expr(L, e->ternary.then_)));
    jump(L, lend);
    label(L, lelse);
    set_existing_temp(L, r, convert(L, t, lower_expr(L, e->ternary.else_)));
    label(L, lend);
    return lir_temp(arena(L), L->fn, r);
}

static LExpr *lower_intrinsic(Lowerer *L, const Expr *e, LType t) {
    const struct Type *ty = e->intrinsic.type_arg ? e->intrinsic.type_arg->type : NULL;
    if (!ty || !(type_is_integer(ty) || type_is_float(ty)) ||
        (e->intrinsic.which != INTR_MIN && e->intrinsic.which != INTR_MAX)) {
        lower_ice(L, e->span, "unresolved intrinsic (sema guarantees S9, S11)");
        return zero(L, t);
    }
    if (type_is_float(ty)) {
        /* the finite extremes (S25), never infinity */
        double m = ltype_of(ty) == LT_F32 ? (double)FLT_MAX : DBL_MAX;
        return lir_float(arena(L), ltype_of(ty), e->intrinsic.which == INTR_MIN ? -m : m);
    }
    return lir_int(arena(L), ltype_of(ty), e->intrinsic.which == INTR_MIN ? type_min_bits(ty) : type_max_bits(ty));
}

static LExpr *lower_expr_node(Lowerer *L, const Expr *e) {
    LType t;
    if (!e) {
        lower_ice(L, span_none(), "missing operand");
        return zero(L, LT_I32);
    }
    if (e->type && ltype_of(e->type) == LT_VOID && e->kind != EXPR_ERROR) {
        lower_ice(L, e->span, "expression without a concrete scalar type (sema guarantee S1)");
        return zero(L, LT_I32);
    }
    t = lower_expr_ltype(e);
    if (folded(e)) return lower_const(L, e, t);
    switch (e->kind) {
    case EXPR_INT:
        if (e->type && ltype_is_float(t)) /* untyped constant at a float type (S2') */
            return lir_float(arena(L), t, e->int_lit.negative ? -(double)e->int_lit.magnitude
                                                                : (double)e->int_lit.magnitude);
        if (!e->type) {
            /* hand-built legacy atom (G6: int_lit.value is the final i32
             * value; the parser guarantees the i32 range) */
            if (e->int_lit.value < INT32_MIN || e->int_lit.value > INT32_MAX) {
                lower_ice(L, e->span, "integer literal outside the i32 range");
                return zero(L, LT_I32);
            }
            return lir_int(arena(L), LT_I32, (uint64_t)e->int_lit.value);
        }
        /* typed but not folded (S2 says it always is): wrap at the type */
        return lir_int(arena(L), t,
                       e->int_lit.negative ? (uint64_t)0 - e->int_lit.magnitude : e->int_lit.magnitude);
    case EXPR_BOOL:
        return lir_int(arena(L), t, e->bool_lit.value ? 1 : 0);
    case EXPR_NAME: {
        LLocalId id;
        if (e->sym && e->sym->kind == SYM_GLOBAL) {
            LTarget g = lower_target(L, e);
            return lower_target_load(L, g);
        }
        if (e->sym && e->sym->kind == SYM_CONST) {
            lower_ice(L, e->span, "reference to a constant that was not folded (sema guarantee S17)");
            return zero(L, t);
        }
        id = lower_name_local(L, e);
        if (id == UINT32_MAX) return zero(L, t);
        return lir_local(arena(L), L->fn, id);
    }
    case EXPR_CONV:
        if (!e->conv.operand) break;
        return convert(L, t, lower_expr(L, e->conv.operand));
    case EXPR_CAST:
        if (!e->cast.operand) break;
        return convert(L, t, lower_expr(L, e->cast.operand));
    case EXPR_INTRINSIC:
        return lower_intrinsic(L, e, t);
    case EXPR_UNARY:
        return lower_unary(L, e, t);
    case EXPR_BINARY:
        return lower_binary(L, e, t);
    case EXPR_TERNARY:
        return lower_ternary(L, e, t);
    case EXPR_ERROR:
        lower_ice(L, e->span, "error node reached lowering (sema guarantee G7)");
        return zero(L, t);
    case EXPR_FLOAT:
        /* folded by sema (S2'); a hand-built literal still lowers */
        if (!ltype_is_float(t)) break;
        return lir_float(arena(L), t, t == LT_F32 ? (double)e->float_lit.value_f32 : e->float_lit.value);
    case EXPR_CALL: {
        bool ok = true;
        LExpr *v = lower_call(L, e, true, &ok);
        if (v) return v;
        if (ok) lower_ice(L, e->span, "a call without a value used as an operand (sema guarantee S13)");
        return zero(L, t);
    }
    case EXPR_STRING:
    case EXPR_CHAIN:
    case EXPR_READ_INT:
        break;
    }
    lower_ice(L, e->span, "expected a value expression");
    return zero(L, t);
}

LExpr **lower_arg_list(Lowerer *L, Expr *const *args, size_t n) {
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

LExpr *lower_call(Lowerer *L, const Expr *call, bool keep, bool *ok) {
    Arena *a = arena(L);
    const Symbol *fs = call && call->kind == EXPR_CALL && call->call.callee ? call->call.callee->sym : NULL;
    const LFunc *callee;
    LExpr **args;
    LTempId dst = 0;
    LStmt *ls;
    size_t i, n;
    if (!fs || fs->kind != SYM_FUNC || fs->index >= vec_len(L->m->decls) || !L->by_decl[fs->index] ||
        L->by_decl[fs->index]->is_main) {
        lower_ice(L, call ? call->span : span_none(), "call to an unresolved method (sema guarantee G3)");
        if (ok) *ok = false;
        return NULL;
    }
    callee = L->by_decl[fs->index];
    n = vec_len(call->call.args);
    if (n != callee->nparams) {
        lower_ice(L, call->span, "call does not match the method's signature (sema guarantee G4 / S13)");
        if (ok) *ok = false;
        return NULL;
    }
    /* arguments strictly left to right (§4.2); each converted to its
     * parameter's type (sema already made conversions explicit, S13) */
    args = lower_arg_list(L, call->call.args, n);
    for (i = 0; i < n; i++) args[i] = lower_coerce(L, callee->locals[i].type, args[i]);
    if (keep && callee->ret != LT_VOID) dst = lir_new_temp(a, L->fn, callee->ret);
    ls = lir_stmt(a, L->fn, LS_CALL, L->stmt_span);
    ls->call.dst = dst;
    ls->call.callee = callee;
    ls->call.args = args;
    return dst ? lir_temp(a, L->fn, dst) : NULL;
}

/* Every pure tree handed out is at most LIR_MAX_EXPR_DEPTH tall: a taller
 * one is evaluated into a temp right here. That is always order-safe (the
 * tree is pure and is evaluated at its own left-to-right position) and keeps
 * the emitted C within the C compiler's nesting limits for any expression
 * the parser accepts (E0111 allows 1000 levels). */
LExpr *lower_expr(Lowerer *L, const Expr *e) {
    LExpr *x = lower_expr_node(L, e);
    if (x->depth > LIR_MAX_EXPR_DEPTH) x = set_temp(L, x);
    return x;
}

LExpr *lower_cond(Lowerer *L, const Expr *e) {
    /* also when sema folded the conversion: `BECAUSE I'M GOING TO SAY PLEASE
     * -1` keeps branching on (i32 -1), as in M1 */
    if (e && e->kind == EXPR_CONV && e->conv.operand && lower_expr_ltype(e) == LT_BOOL &&
        ltype_is_int(lower_expr_ltype(e->conv.operand)))
        return lower_expr(L, e->conv.operand);
    return lower_expr(L, e);
}

LExpr *lower_atom(Lowerer *L, const Expr *e) { return lower_expr(L, e); }

/* An operand of && / || in a chain whose accumulator has type T: drop a
 * conversion to bool (the operator tests integers for != 0 itself), and give
 * a bool constant (@NO PROBLEMO / @I LIED, which sema types bool there) the
 * accumulator's integer type, so legacy chains lower exactly as in M1. */
static LExpr *logical_operand(Lowerer *L, LExpr *x, LType T) {
    if (x->kind == LE_CONV && x->type == LT_BOOL && x->conv.a && ltype_is_int(x->conv.a->type)) return x->conv.a;
    if (x->kind == LE_INT && x->type == LT_BOOL && ltype_is_int(T)) return lir_int(arena(L), T, x->imm != 0);
    return x;
}

/* acc OP operand for one chain step, as a pure LExpr of type T (statements
 * the operand needs are appended first). */
static LExpr *chain_step(Lowerer *L, const ChainStep *st, LType T, LExpr *acc) {
    Arena *a = arena(L);
    BinOp op = st->op;
    LExpr *b, *v;
    switch (op) {
    case BIN_ADD: case BIN_SUB: case BIN_MUL: case BIN_DIV: case BIN_MOD:
    case BIN_BITAND: case BIN_BITOR: case BIN_BITXOR: case BIN_SHL: case BIN_SHR:
        b = lower_expr(L, st->operand);
        if (op != BIN_SHL && op != BIN_SHR) b = convert(L, T, b);
        return lir_binary_at(a, op, T, acc, b, st->op_span);
    case BIN_EQ: case BIN_NE: case BIN_LT: case BIN_LE: case BIN_GT: case BIN_GE:
        b = convert(L, T, lower_expr(L, st->operand));
        v = lir_binary_at(a, op, LT_BOOL, acc, b, st->op_span);
        return convert(L, T, v);
    case BIN_LAND: case BIN_LOR:
        if (lower_needs_stmts(st->operand)) {
            v = short_circuit(L, op, acc, st->operand);
        } else {
            b = logical_operand(L, lower_expr(L, st->operand), T);
            v = lir_binary_at(a, op, LT_BOOL, acc, b, st->op_span);
        }
        return convert(L, T, v);
    case BIN_NONE:
    case BIN_COUNT_:
        break;
    }
    lower_ice(L, st->op_span, "invalid chain operator");
    return acc;
}

LTempId lower_chain(Lowerer *L, const Expr *chain, LType T) {
    Arena *a = arena(L);
    LTempId acc;
    LStmt *s;
    LExpr *init;
    size_t i;
    if (!chain || chain->kind != EXPR_CHAIN || !chain->chain.init) {
        lower_ice(L, chain ? chain->span : span_none(), "malformed GET TO THE CHOPPER chain");
        return 0;
    }
    if (T == LT_VOID) T = LT_I32;
    L->stmt_span = chain->chain.init->span;
    init = convert(L, T, lower_expr(L, chain->chain.init));
    acc = lir_new_temp(a, L->fn, T);
    s = lir_stmt(a, L->fn, LS_SET_TEMP, chain->chain.init->span);
    s->set_temp.dst = acc;
    s->set_temp.value = init;
    for (i = 0; i < vec_len(chain->chain.steps); i++) {
        const ChainStep *st = &chain->chain.steps[i];
        Span span = span_is_none(st->span) ? st->op_span : st->span;
        LExpr *v;
        LTempId next;
        L->stmt_span = span;
        v = chain_step(L, st, T, lir_temp(a, L->fn, acc));
        next = lir_new_temp(a, L->fn, T);
        s = lir_stmt(a, L->fn, LS_SET_TEMP, span);
        s->set_temp.dst = next;
        s->set_temp.value = v;
        acc = next;
    }
    return acc;
}
