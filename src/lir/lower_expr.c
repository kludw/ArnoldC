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
 *   M4 (lir.h "M4 LOWERING CONTRACT"; places in lower_place below)
 *   places         a[i] / s[i] / p[i] / *p are loads (load addr) of the
 *                  address lower_place computes (bases, then indexes, each
 *                  with its check); &x is that address
 *   slices         x[lo:hi]: (slice T (ptradd ptr lo) (sub usize hi lo))
 *                  after the bounds check; pointers are never checked
 *   members        .len / .ptr are (field len|ptr v); through a pointer
 *                  the aggregate is loaded first (null-checked)
 *   literals       str / *const u8 / [N]u8 string literals (strlit ...),
 *                  brace literals (array T e1 e2 ...) (more than
 *                  LIR_MAX_ARRAY_LIT elements: stored one by one into a
 *                  zeroed temp), @PLAIN ZERO (zero T)
 *   pointers       p + i / p - i (ptradd / ptrsub), p - q (sub isize p q),
 *                  comparisons (op bool p q), conversions (conv *T p),
 *                  casts to and from usize / isize (conv ...)
 *   heap           REMEMBER IT FOR YOU WHOLESALE: alloc %t = T [n], then
 *                  (slice []T %t n) for the counted form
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
    /* M4: reading a volatile object is a statement of its own (lower_expr) */
    if (e->place & PL_VOLATILE) return true;
    switch (e->kind) {
    case EXPR_BINARY:
        /* integer / and % may panic (own temp); float ones never do */
        if ((e->binary.op == BIN_DIV || e->binary.op == BIN_MOD) && !ltype_is_float(lower_expr_ltype(e)))
            return true;
        return lower_needs_stmts(e->binary.lhs) || lower_needs_stmts(e->binary.rhs);
    case EXPR_UNARY:
        if (e->unary.op == UN_DEREF) return true; /* M4: a null check / a load */
        return lower_needs_stmts(e->unary.operand);
    case EXPR_TERNARY: return true;
    case EXPR_CALL: return true; /* M3: LS_CALL */
    case EXPR_CAST: return lower_needs_stmts(e->cast.operand);
    case EXPR_CONV: return lower_needs_stmts(e->conv.operand);
    case EXPR_INTRINSIC:
        /* M6: @va_arg reads (LS_VA_ARG), @va_rest copies (LS_VA_COPY) */
        return e->intrinsic.which == INTR_VA_ARG || e->intrinsic.which == INTR_VA_REST;
    case EXPR_ERROR: case EXPR_INT: case EXPR_BOOL: case EXPR_STRING: case EXPR_NAME:
    case EXPR_CHAIN: case EXPR_READ_INT:
    case EXPR_FLOAT:
        break;
    /* M4: anything that may panic (a check, which must stay behind a
     * short-circuit or ternary branch), load through a pointer (which may
     * fault) or allocate needs statements, WHATEVER the check mode, so the
     * LIR's shape does not depend on --checked */
    case EXPR_INDEX: {
        /* iterative over a chain of unchecked indexes (a[0][0]...[0]) */
        const Expr *x = e;
        while (x && x->kind == EXPR_INDEX && !folded(x)) {
            if (x->index.check != ACHK_NONE || lower_needs_stmts(x->index.index)) return true;
            x = x->index.base;
        }
        return lower_needs_stmts(x);
    }
    case EXPR_SLICE:
        if (e->slice.check != ACHK_NONE) return true;
        return lower_needs_stmts(e->slice.base) || lower_needs_stmts(e->slice.lo) || lower_needs_stmts(e->slice.hi);
    case EXPR_MEMBER:
        return e->member.auto_deref || lower_needs_stmts(e->member.base);
    case EXPR_BRACE: {
        size_t i;
        if (vec_len(e->brace.elems) > LIR_MAX_ARRAY_LIT) return true;
        for (i = 0; i < vec_len(e->brace.elems); i++)
            if (lower_needs_stmts(e->brace.elems[i])) return true;
        return false;
    }
    case EXPR_ALLOC:
        return true;
    case EXPR_ZERO: case EXPR_SIZEOF:
        break;
    case EXPR_FORIN_ELEM: /* M7: the element is a pure LExpr (lir.h "M7") */
        break;
    }
    return false;
}

static LExpr *set_temp(Lowerer *L, LExpr *value) {
    LTempId t = lir_new_temp_sty(arena(L), L->fn, value->type, value->sty);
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

/* A constant (M4: also the address of a whole variable, @PLAIN ZERO and
 * string literals, which no statement can change). */
static bool is_const_lexpr(const LExpr *e) {
    /* M6: a va_list copy (LE_VA_LIST) names its own slot, which nothing
     * changes before the call it is an argument of; it can never be held
     * in a temp (va_list is not assignable) */
    return e->kind == LE_INT || e->kind == LE_FLOAT || e->kind == LE_ADDR || e->kind == LE_ZERO ||
           e->kind == LE_STRLIT || e->kind == LE_VA_LIST;
}

LExpr *lower_spill(Lowerer *L, LExpr *e) {
    if (!e || is_const_lexpr(e) || e->kind == LE_TEMP) return e;
    return set_temp(L, e);
}

LExpr *lower_stable(Lowerer *L, LExpr *e) {
    if (!e || is_const_lexpr(e) || e->kind == LE_TEMP) return e;
    if (e->kind == LE_LOCAL && e->local < vec_len(L->fn->locals) && !(L->fn->locals[e->local].quals & TQ_VOLATILE))
        return e;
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

/* M4 (defined below, before lower_arg_list) */
static void note_sizeofs(Lowerer *L, const Expr *e);
static LExpr *conv_sty(Lowerer *L, LType to, const Type *sty, LExpr *x);
static bool is_m4_conv(const Type *from, const Type *to);
static LExpr *lower_m4_conv(Lowerer *L, const Expr *e, const Expr *operand);
static LExpr *lower_ptr_arith(Lowerer *L, const Expr *e);
static LExpr *lower_slice(Lowerer *L, const Expr *e);
static LExpr *lower_member(Lowerer *L, const Expr *e);
static LExpr *lower_brace(Lowerer *L, const Expr *e);
static LExpr *lower_alloc(Lowerer *L, const Expr *e);
static LExpr *lower_func_value(Lowerer *L, const Expr *e);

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
    if ((op == BIN_ADD || op == BIN_SUB) && (type_is_ptr(e->binary.lhs->type) || type_is_ptr(e->binary.rhs->type)))
        return lower_ptr_arith(L, e);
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
    case UN_ADDR: {
        LPlace pl;
        if (!lower_place(L, e->unary.operand, false, &pl)) return zero(L, t);
        return lower_place_addr(L, &pl);
    }
    case UN_DEREF: {
        LPlace pl;
        if (!lower_place(L, e, true, &pl)) return zero(L, t);
        return lower_place_load(L, &pl);
    }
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
    r = lir_new_temp_sty(arena(L), L->fn, t, (t == LT_PTR || t == LT_AGG || t == LT_FN) ? type_unqual(e->type) : NULL);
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

/* M6 (lir.h "variadic bodies"): @va_arg(T) -> va_arg into a fresh temp
 * of T; @va_rest() -> a fresh va_copy slot (ended after the call by
 * lower_call). Only inside a variadic definition that uses them (S58). */
static LExpr *lower_va_intrinsic(Lowerer *L, const Expr *e, LType t) {
    LStmt *s;
    if (!L->fn || !L->fn->uses_va) {
        lower_ice(L, e->span, "@va_arg / @va_rest outside a variadic function (sema guarantee S58)");
        return zero(L, t == LT_VA_LIST ? LT_I32 : t);
    }
    if (e->intrinsic.which == INTR_VA_ARG) {
        const struct Type *ty = e->intrinsic.type_arg ? type_unqual(e->intrinsic.type_arg->type) : NULL;
        LType lt = ty ? ltype_of(ty) : LT_VOID;
        LTempId dst;
        if (lt == LT_VOID || lt == LT_VA_LIST) {
            lower_ice(L, e->span, "@va_arg of a type without a value (sema guarantee S58)");
            return zero(L, LT_I32);
        }
        dst = lir_new_temp_sty(arena(L), L->fn, lt, (lt == LT_PTR || lt == LT_AGG || lt == LT_FN || type_is_c_int(ty)) ? ty : NULL);
        s = lir_stmt(arena(L), L->fn, LS_VA_ARG, L->stmt_span);
        s->va.dst = dst;
        return lir_temp(arena(L), L->fn, dst);
    }
    {
        uint32_t slot = L->fn->nva_copies++;
        LExpr *x = ARENA_NEW(arena(L), LExpr);
        s = lir_stmt(arena(L), L->fn, LS_VA_COPY, L->stmt_span);
        s->va.slot = slot;
        x->kind = LE_VA_LIST;
        x->type = LT_VA_LIST;
        x->sty = e->type;
        x->depth = 1;
        x->va.slot = slot;
        return x;
    }
}

LExpr *lower_c_spelled(Lowerer *L, LExpr *x, const struct Type *cty) {
    const struct Type *u = type_unqual(cty);
    LExpr *c;
    if (!x || !type_is_c_int(u)) return x;
    if (x->kind == LE_CONV && x->sty == u) return x;
    c = lir_conv(arena(L), ltype_of(u), x); /* an identity, spelled: (long)x */
    c->sty = u;
    return c;
}

static LExpr *lower_intrinsic(Lowerer *L, const Expr *e, LType t) {
    const struct Type *ty = e->intrinsic.type_arg ? e->intrinsic.type_arg->type : NULL;
    if (e->intrinsic.which == INTR_VA_ARG || e->intrinsic.which == INTR_VA_REST) return lower_va_intrinsic(L, e, t);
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
    if (folded(e)) {
        note_sizeofs(L, e);
        if (t == LT_PTR) {
            /* a constant pointer: null, or a cast integer constant */
            if (e->cv.bits == 0) return lir_zero(arena(L), LT_PTR, e->type);
            return conv_sty(L, LT_PTR, e->type, lir_int(arena(L), LT_USIZE, e->cv.bits));
        }
        if (t != LT_AGG) return lower_const(L, e, t);
    }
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
        if (e->sym && e->sym->kind == SYM_FUNC) return lower_func_value(L, e); /* M5 (S47) */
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
        if (is_m4_conv(e->conv.operand->type, e->type)) return lower_m4_conv(L, e, e->conv.operand);
        return convert(L, t, lower_expr(L, e->conv.operand));
    case EXPR_CAST:
        if (!e->cast.operand) break;
        if (is_m4_conv(e->cast.operand->type, e->type)) return lower_m4_conv(L, e, e->cast.operand);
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
        /* M4: a literal materialised at str, *const u8 or [N]u8 (S27) */
        if (t == LT_PTR || t == LT_AGG) return lir_strlit(arena(L), t, e->type, e->str_lit.bytes, e->str_lit.len);
        break;
    case EXPR_CHAIN:
    case EXPR_READ_INT:
        break;
    /* M4 */
    case EXPR_INDEX: {
        LPlace pl;
        if (!lower_place(L, e, true, &pl)) return zero(L, t);
        return lower_place_load(L, &pl);
    }
    case EXPR_SLICE: return lower_slice(L, e);
    case EXPR_MEMBER: return lower_member(L, e);
    case EXPR_BRACE: return lower_brace(L, e);
    case EXPR_ZERO: return lower_zero_of(L, e->type);
    case EXPR_SIZEOF:
        /* always folded by sema (S31) */
        lower_ice(L, e->span, "PUMPING IRON that sema did not fold (sema guarantee S31)");
        return zero(L, t);
    case EXPR_ALLOC: return lower_alloc(L, e);
    case EXPR_FORIN_ELEM:
        /* M7 (S72): the current element (or its address) of the for-in
         * whose elem_init is being lowered (lower.c lower_for_in) */
        if (L->forin_elem && e->forin_elem.loop == L->forin_loop) return L->forin_elem;
        break;
    }
    lower_ice(L, e->span, "expected a value expression");
    return zero(L, t);
}

/* ==== M4: places, pointers, arrays, slices, strings, heap ======================== */

/* *T with T's qualifiers `q` added (the type of the address of a place). */
static const Type *ptr_to(Lowerer *L, const Type *t, unsigned q) {
    return type_ptr(L->c, q ? type_qualified(L->c, t, q) : t);
}

static LExpr *usize_c(Lowerer *L, uint64_t v) { return lir_int(arena(L), LT_USIZE, v); }

/* A conversion node whose result keeps its sema type (pointer results). */
static LExpr *conv_sty(Lowerer *L, LType to, const Type *sty, LExpr *x) {
    LExpr *c = lir_conv(arena(L), to, x);
    c->sty = to == LT_PTR || to == LT_AGG || to == LT_FN ? sty : NULL; /* M5: 'G' *void -> fn */
    return c;
}

/* x as a pointer of sema type `to` (identity when it already is). Casts
 * between pointer types compose, so a conversion of a conversion converts
 * the inner pointer directly (a chain of casts stays one C cast deep). */
static LExpr *as_ptr(Lowerer *L, LExpr *x, const Type *to) {
    while (x->kind == LE_CONV && x->type == LT_PTR && x->conv.a && x->conv.a->type == LT_PTR) x = x->conv.a;
    if (x->sty == to) return x;
    return conv_sty(L, LT_PTR, to, x);
}

/* Record the type of every PUMPING IRON in a (folded) expression, once per
 * program, for emit_types.c's static assertions. Recursion is bounded by
 * the parser's expression depth. */
static void note_sizeofs(Lowerer *L, const Expr *e) {
    if (!e) return;
    switch (e->kind) {
    case EXPR_SIZEOF: {
        const Type *t = e->sizeof_.type ? e->sizeof_.type->type : NULL;
        if (!t) return;
        if (!L->sizeof_seen.arena) map_init(&L->sizeof_seen, arena(L));
        if (map_has(&L->sizeof_seen, t)) return;
        map_put(&L->sizeof_seen, t, (void *)t);
        vec_push(arena(L), L->prog->sizeof_types, t);
        return;
    }
    case EXPR_INTRINSIC: {
        /* M5: @align_of(T) / @offset_of(T, f) (emit_types.c asserts them) */
        const Type *t = e->intrinsic.type_arg ? e->intrinsic.type_arg->type : NULL;
        if (!t || (e->intrinsic.which != INTR_ALIGN_OF && e->intrinsic.which != INTR_OFFSET_OF)) return;
        if (!L->layout_seen.arena) map_init(&L->layout_seen, arena(L));
        if (map_has(&L->layout_seen, t)) return;
        map_put(&L->layout_seen, t, (void *)t);
        vec_push(arena(L), L->prog->layout_types, t);
        return;
    }
    case EXPR_BINARY:
        note_sizeofs(L, e->binary.lhs);
        note_sizeofs(L, e->binary.rhs);
        return;
    case EXPR_UNARY: note_sizeofs(L, e->unary.operand); return;
    case EXPR_CAST: note_sizeofs(L, e->cast.operand); return;
    case EXPR_CONV: note_sizeofs(L, e->conv.operand); return;
    case EXPR_TERNARY:
        note_sizeofs(L, e->ternary.cond);
        note_sizeofs(L, e->ternary.then_);
        note_sizeofs(L, e->ternary.else_);
        return;
    default: return;
    }
}

LExpr *lower_zero_of(Lowerer *L, const Type *t) {
    LType lt = ltype_of(t);
    if (lt == LT_PTR || lt == LT_AGG || lt == LT_FN) return lir_zero(arena(L), lt, type_unqual(t)); /* M5: null fn */
    return zero(L, lt);
}

/* ---- places ------------------------------------------------------------------- */

static void place_whole(Lowerer *L, const Expr *name, LPlace *pl) {
    LTarget tg = lower_target(L, name);
    const Type *st = name->sym ? name->sym->type : NULL;
    pl->kind = tg.global ? LPLACE_GLOBAL : LPLACE_LOCAL;
    pl->id = tg.id;
    pl->addr = NULL;
    pl->type = type_unqual(st);
    pl->quals = type_quals(st);
}

LExpr *lower_place_addr(Lowerer *L, const LPlace *pl) {
    if (pl->kind == LPLACE_MEM) return pl->addr;
    if (pl->id == UINT32_MAX) return lir_zero(arena(L), LT_PTR, ptr_to(L, pl->type, pl->quals));
    return lir_addr(arena(L), pl->kind == LPLACE_GLOBAL ? LADDR_GLOBAL : LADDR_LOCAL, pl->id,
                    ptr_to(L, pl->type, pl->quals));
}

LExpr *lower_place_load(Lowerer *L, const LPlace *pl) {
    if (pl->kind == LPLACE_MEM) {
        LExpr *x = lir_load(arena(L), pl->addr, ltype_of(pl->type), pl->type, (pl->quals & TQ_VOLATILE) != 0);
        x->load.unaligned = pl->unaligned; /* M5 */
        return x;
    }
    {
        LTarget tg;
        tg.global = pl->kind == LPLACE_GLOBAL;
        tg.id = pl->id;
        tg.type = ltype_of(pl->type);
        return lower_target_load(L, tg);
    }
}

void lower_place_store(Lowerer *L, const LPlace *pl, LExpr *value, Span span) {
    if (pl->kind == LPLACE_MEM) {
        LStmt *s = lir_stmt(arena(L), L->fn, LS_STORE, span);
        LType t = ltype_of(pl->type);
        s->store.ptr = pl->addr;
        /* a MARS call result converts implicitly (S13), without an EXPR_CONV */
        s->store.value = t == LT_PTR || t == LT_AGG || t == LT_FN ? value : lower_coerce(L, t, value);
        s->store.volatile_ = (pl->quals & TQ_VOLATILE) != 0;
        s->store.unaligned = pl->unaligned; /* M5 */
        return;
    }
    {
        LTarget tg;
        tg.global = pl->kind == LPLACE_GLOBAL;
        tg.id = pl->id;
        tg.type = ltype_of(pl->type);
        lower_target_store(L, tg, value, span);
    }
}

/* Is e a node of an address chain lowering may rebuild (lir.h "unaligned")? */
static bool chain_node(const LExpr *e) {
    return e && (e->kind == LE_FIELD_ADDR || e->kind == LE_ARRAY_ELEMS || (e->kind == LE_PTR_ADD && !e->ptr_add.nullable));
}

/* M5: the unaligned address chain a, rebuilt over its base pointer and
 * indexes evaluated into temps now (each unless constant or a temp), so
 * the chain stays valid after later statements without ever storing an
 * address inside an @packed record. Iterative (a member chain may be
 * long). */
static LExpr *pin_chain(Lowerer *L, LExpr *a) {
    LExpr **nodes = NULL; /* outermost first */
    LExpr *x = a, *cur;
    size_t k;
    while (chain_node(x)) {
        vec_push(arena(L), nodes, x);
        x = x->kind == LE_FIELD_ADDR ? x->field_addr.p : x->kind == LE_ARRAY_ELEMS ? x->un.a : x->ptr_add.p;
    }
    cur = (x->kind == LE_TEMP || x->kind == LE_ADDR) ? x : set_temp(L, x);
    for (k = vec_len(nodes); k > 0; k--) {
        LExpr *n = ARENA_NEW(arena(L), LExpr);
        *n = *nodes[k - 1];
        if (n->kind == LE_FIELD_ADDR) {
            n->field_addr.p = cur;
        } else if (n->kind == LE_ARRAY_ELEMS) {
            n->un.a = cur;
        } else {
            n->ptr_add.p = cur;
            n->ptr_add.i = lower_spill(L, n->ptr_add.i);
        }
        n->depth = 1 + lir_depth_max(cur, n->kind == LE_PTR_ADD ? n->ptr_add.i : NULL);
        cur = n;
    }
    return cur;
}

void lower_place_pin(Lowerer *L, LPlace *pl) {
    if (pl->kind != LPLACE_MEM) return;
    if (pl->unaligned) {
        pl->addr = pin_chain(L, pl->addr);
        return;
    }
    if (pl->addr->kind != LE_TEMP && pl->addr->kind != LE_ADDR) pl->addr = set_temp(L, pl->addr);
}

/* Is the index node x an index of an array (its base is an array value)? */
static bool indexes_array(const Expr *x) { return x->kind == EXPR_INDEX && type_is_array(x->index.base->type); }

/* M5: a record field member (sema S44), a step of a place chain. */
static bool is_field(const Expr *x) {
    return x->kind == EXPR_MEMBER && x->member.which == MEMBER_FIELD && x->member.base && x->member.field;
}

/* The operand of a chain node (dereference: the pointer; index: the base;
 * M5 field: the record or the pointer to it). */
static const Expr *chain_operand(const Expr *x) {
    if (x->kind == EXPR_UNARY) return x->unary.operand;
    if (x->kind == EXPR_MEMBER) return x->member.base;
    return x->index.base;
}

/* Does chain node x want its operand as a PLACE (an array to index in
 * place, M5: a record whose field is taken in place) rather than as a value
 * (a pointer, a slice, str, an rvalue array or record)? */
static bool wants_place(const Expr *x) {
    if (is_field(x)) return !x->member.auto_deref && (x->member.base->place & PL_PLACE);
    return indexes_array(x) && (x->index.base->place & PL_PLACE);
}

/* Keep pure address trees within LIR_MAX_EXPR_DEPTH (the index chain is not
 * lowered through lower_expr). M5: an unaligned address chain is never
 * spilled (emit_c prints it as one flat C lvalue path, iteratively). */
static LExpr *cap_depth(Lowerer *L, LExpr *x) {
    return x->depth + 4 > LIR_MAX_EXPR_DEPTH ? set_temp(L, x) : x;
}
static LExpr *cap_depth_pl(Lowerer *L, LExpr *x, bool unaligned) { return unaligned ? x : cap_depth(L, x); }

/* The element place base[i] for an array base place `bp` (any kind), a
 * slice / str value or a pointer value `bv` (exactly one is used). The
 * index is lowered here, after the base (spilled first when the index
 * needs statements); its checks follow. */
static void index_step(Lowerer *L, const Expr *x, LPlace *bp, LExpr *bv, bool access, LPlace *out) {
    const Expr *ix = x->index.index;
    const Type *bt = x->index.base->type;
    bool later = lower_needs_stmts(ix);
    LExpr *i, *elems;
    out->kind = LPLACE_MEM;
    out->id = 0;
    out->type = x->type;
    out->unaligned = false;
    if (type_is_array(bt)) {
        /* elements of an array place: its qualifiers carry over (M5: and
         * its misalignment inside an @packed record) */
        if (later) lower_place_pin(L, bp);
        out->quals = bp->quals;
        out->unaligned = bp->unaligned;
        elems = lir_array_elems(arena(L), lower_place_addr(L, bp), ptr_to(L, bt->elem, bp->quals));
        i = lower_expr(L, ix);
        if (x->index.check != ACHK_NONE) {
            i = lower_stable(L, i);
            lower_check_index(L, i, usize_c(L, bt->count), x->index.lbracket);
        }
        out->addr = cap_depth_pl(L, lir_ptr_add(arena(L), elems, i, false), out->unaligned);
        return;
    }
    if (type_is_slice(bt) || type_is_str(bt)) {
        LExpr *v = later ? lower_spill(L, bv) : lower_stable(L, bv);
        const Type *ety = type_is_str(bt) ? type_scalar(types_get(L->c), TY_U8) : bt->elem;
        out->quals = type_is_str(bt) ? TQ_CONST : 0;
        i = lower_stable(L, lower_expr(L, ix));
        lower_check_index(L, i, lir_field(arena(L), v, LFIELD_LEN, NULL), x->index.lbracket);
        elems = lir_field(arena(L), v, LFIELD_PTR, ptr_to(L, ety, out->quals));
        out->addr = cap_depth(L, lir_ptr_add(arena(L), elems, i, false));
        return;
    }
    /* p[i] on *T: unchecked pointer arithmetic; p null-checked on access */
    {
        LExpr *p = later ? lower_spill(L, bv) : bv;
        out->quals = type_quals(type_pointee(bt));
        i = lower_expr(L, ix);
        if (access) {
            p = lower_stable(L, p);
            lower_check_null(L, p, x->index.lbracket);
        }
        out->addr = cap_depth(L, lir_ptr_add(arena(L), p, i, false));
    }
}

/* `project`: the caller derives an address from the resulting place (the
 * elements of an array place, for a slice or an [N]T -> []T conversion),
 * so an outermost *p / p[i] step is null-checked as if accessed: forming
 * `p->a` from a null p is already undefined in C. Only a bare `&*p` /
 * `&p[i]` (pointer arithmetic, like p + i) stays unchecked; an auto-deref
 * field step `&p.f` is always checked (lower_place_ex). */
/* M5: the field place x (MEMBER_FIELD) of a record place `bp`, of the
 * record a pointer value `bv` points to (auto-deref: null-checked at the
 * `.` when accessed), or of a record VALUE `bv` (copied into a temp first:
 * an rvalue record whose array field is indexed). */
static void field_step(Lowerer *L, const Expr *x, LPlace *bp, LExpr *bv, bool access, LPlace *out) {
    const Type *bt = x->member.base->type;
    const Type *rt;
    LExpr *base;
    unsigned q;
    bool unal;
    out->kind = LPLACE_MEM;
    out->id = 0;
    out->type = type_unqual(x->type);
    if (x->member.auto_deref) {
        LExpr *p = bp ? lower_place_load(L, bp) : bv;
        if (access) {
            p = lower_stable(L, p);
            lower_check_null(L, p, x->member.dot_span);
        }
        rt = type_unqual(type_pointee(bt));
        q = type_quals(type_pointee(bt));
        base = p;
        unal = false; /* *p is a properly aligned record (S44) */
    } else if (bp) {
        rt = type_unqual(bt);
        q = bp->quals;
        base = lower_place_addr(L, bp);
        unal = bp->unaligned;
    } else {
        LExpr *v = bv;
        if (v->kind != LE_TEMP) v = set_temp(L, v);
        rt = type_unqual(bt);
        q = 0;
        base = lir_addr(arena(L), LADDR_TEMP, v->temp, type_ptr(L->c, rt));
        unal = false;
    }
    if (rt && rt->rec && rt->rec->packed) unal = true;
    out->quals = q;
    out->unaligned = unal;
    out->addr = cap_depth_pl(L,
                             lir_field_addr(arena(L), base, x->member.field, x->member.offset,
                                            ptr_to(L, out->type, q), unal),
                             unal);
}

static bool lower_place_ex(Lowerer *L, const Expr *e, bool access, bool project, LPlace *out) {
    const Expr **chain = NULL; /* outermost first */
    bool *acc = NULL;          /* acc[k]: is chain[k]'s place accessed? */
    const Expr *root = e;
    LPlace cur;
    LExpr *val = NULL;         /* the current value when the inner step gave one */
    bool have_place;
    size_t k, n;
    memset(out, 0, sizeof *out);
    out->id = UINT32_MAX;
    out->kind = LPLACE_LOCAL;
    out->type = e ? e->type : NULL;
    if (!e) return false;
    while ((root->kind == EXPR_UNARY && root->unary.op == UN_DEREF && root->unary.operand) ||
           (root->kind == EXPR_INDEX && root->index.base && root->index.index) || is_field(root)) {
        vec_push(arena(L), chain, root);
        root = chain_operand(root);
    }
    n = vec_len(chain);
    if (n == 0) {
        if (root->kind == EXPR_NAME && root->sym &&
            (root->sym->kind == SYM_VAR || root->sym->kind == SYM_PARAM || root->sym->kind == SYM_GLOBAL)) {
            place_whole(L, root, out);
            return out->id != UINT32_MAX;
        }
        lower_ice(L, e->span, "expression is not a place (sema guarantee S28)");
        return false;
    }
    /* access flags outside in: a dereference or a pointer / slice index
     * loads its operand (accessed); an array index computes an address in
     * its operand, which is accessed iff the element is */
    for (k = 0; k < n; k++) vec_push(arena(L), acc, access);
    for (k = 0; k + 1 < n; k++) acc[k + 1] = wants_place(chain[k]) ? acc[k] : true;
    /* a dereference or pointer index whose place an array index projects
     * through (`(*pa)[i]`, `pa[0][i]`) is null-checked even when only the
     * element's address is wanted (`&(*pa)[i]`); likewise the outermost
     * step when the caller projects the result. M5: an auto-deref field
     * step (`p.f` with p: *T) is a member access even when only the
     * field's address is wanted (`&p.f`, SARAH CONNOR p.f): forming
     * `p->f` from a null p is undefined in C, so it is always checked */
    for (k = 0; k < n; k++)
        if (k > 0 || project || (is_field(chain[k]) && chain[k]->member.auto_deref)) acc[k] = true;
    /* the innermost operand */
    memset(&cur, 0, sizeof cur);
    if (wants_place(chain[n - 1])) {
        if (root->kind != EXPR_NAME || !root->sym) {
            lower_ice(L, root->span, "array place without a name (sema guarantee S28)");
            return false;
        }
        place_whole(L, root, &cur);
        if (cur.id == UINT32_MAX) return false;
        have_place = true;
    } else {
        val = lower_expr(L, root);
        have_place = false;
    }
    /* then each step inside out */
    for (k = n; k > 0; k--) {
        const Expr *x = chain[k - 1];
        LPlace next;
        memset(&next, 0, sizeof next);
        if (x->kind == EXPR_UNARY) {
            /* *p: the place at p (null-checked when accessed) */
            LExpr *p = have_place ? lower_place_load(L, &cur) : val;
            if (acc[k - 1]) {
                p = lower_stable(L, p);
                lower_check_null(L, p, x->unary.op_span);
            }
            next.kind = LPLACE_MEM;
            next.addr = cap_depth(L, p);
            next.type = x->type;
            next.quals = type_quals(type_pointee(x->unary.operand->type));
        } else if (is_field(x)) {
            /* M5: a record field (of a place, through a pointer, or of an
             * rvalue record copied into a temp) */
            field_step(L, x, have_place && !x->member.auto_deref ? &cur : NULL,
                       have_place ? (x->member.auto_deref ? lower_place_load(L, &cur) : NULL) : val, acc[k - 1],
                       &next);
        } else if (indexes_array(x) && have_place) {
            /* an array place (or an element of an rvalue array's temp) */
            index_step(L, x, &cur, NULL, acc[k - 1], &next);
        } else if (indexes_array(x)) {
            /* an rvalue array (f()[i]): its value lives in a temp */
            LExpr *v = val;
            LPlace tmp;
            memset(&tmp, 0, sizeof tmp);
            if (v->kind != LE_TEMP) v = set_temp(L, v);
            tmp.kind = LPLACE_MEM;
            tmp.addr = lir_addr(arena(L), LADDR_TEMP, v->temp, type_ptr(L->c, x->index.base->type));
            tmp.type = x->index.base->type;
            index_step(L, x, &tmp, NULL, acc[k - 1], &next);
        } else {
            LExpr *v = have_place ? lower_place_load(L, &cur) : val;
            index_step(L, x, NULL, v, acc[k - 1], &next);
        }
        cur = next;
        have_place = true;
        if (diag_should_stop(&L->c->diag)) return false;
    }
    *out = cur;
    return true;
}

bool lower_place(Lowerer *L, const Expr *e, bool access, LPlace *out) {
    return lower_place_ex(L, e, access, false, out);
}

/* ---- conversions ------------------------------------------------------------- */

/* Conversions lowering handles here rather than with `convert`: pointer
 * results (conv cells Q V O X U), pointer operands (Y, and pointer -> bool),
 * [N]T -> []T (A) and []u8 -> str (E). */
static bool is_m4_conv(const Type *from, const Type *to) {
    return type_is_ptr(from) || type_is_ptr(to) || type_is_aggregate(from) || type_is_aggregate(to);
}

static LExpr *lower_m4_conv(Lowerer *L, const Expr *e, const Expr *operand) {
    const Type *from = operand->type, *to = e->type;
    LType t = ltype_of(to);
    if (type_is_slice(to) && type_is_array(from)) {
        /* 'A': a slice of the whole array place (sema S27) */
        LPlace pl;
        LExpr *elems;
        if (operand->place & PL_PLACE) {
            if (!lower_place_ex(L, operand, false, true, &pl)) return lower_zero_of(L, to);
        } else {
            /* not produced by sema; an rvalue lives in a (function-wide) temp */
            LExpr *v = lower_spill(L, lower_expr(L, operand));
            if (v->kind != LE_TEMP) v = set_temp(L, v);
            memset(&pl, 0, sizeof pl);
            pl.kind = LPLACE_MEM;
            pl.type = from;
            pl.addr = lir_addr(arena(L), LADDR_TEMP, v->temp, type_ptr(L->c, from));
        }
        elems = lir_array_elems(arena(L), lower_place_addr(L, &pl), ptr_to(L, from->elem, pl.quals));
        return lir_make_slice(arena(L), elems, usize_c(L, from->count), to);
    }
    if (type_is_str(to) && type_is_slice(from)) {
        /* 'E': []u8 -> str, the same bytes */
        LExpr *s = lower_stable(L, lower_expr(L, operand));
        const Type *cu8 = ptr_to(L, type_scalar(types_get(L->c), TY_U8), TQ_CONST);
        return lir_make_slice(arena(L), as_ptr(L, lir_field(arena(L), s, LFIELD_PTR, type_ptr(L->c, from->elem)), cu8),
                              lir_field(arena(L), s, LFIELD_LEN, NULL), to);
    }
    if (type_is_aggregate(from) || type_is_aggregate(to)) {
        if (from == to) return lower_expr(L, operand);
        lower_ice(L, e->span, "unsupported aggregate conversion (sema guarantee S27)");
        return lower_zero_of(L, to);
    }
    {
        LExpr *x = lower_expr(L, operand);
        if (t == LT_PTR) return x->type == LT_PTR ? as_ptr(L, x, to) : conv_sty(L, LT_PTR, to, x);
        /* pointer -> bool (!= null) or -> usize / isize (the address); M5:
         * 'G' *void -> fn, 'F' fn -> *void (above) */
        return conv_sty(L, t, t == LT_FN ? type_unqual(to) : NULL, x);
    }
}

/* p + i, i + p, p - i (S41: the integer is not converted) and p - q. */
static LExpr *lower_ptr_arith(Lowerer *L, const Expr *e) {
    const Expr *l = e->binary.lhs, *r = e->binary.rhs;
    LExpr *a = lower_expr(L, l), *b;
    if (lower_needs_stmts(r)) a = lower_spill(L, a);
    b = lower_expr(L, r);
    if (type_is_ptr(l->type) && type_is_ptr(r->type))
        return lir_binary_at(arena(L), BIN_SUB, LT_ISIZE, a, b, e->binary.op_span);
    if (type_is_ptr(l->type)) return lir_ptr_add(arena(L), a, b, e->binary.op == BIN_SUB);
    return lir_ptr_add(arena(L), b, a, false);
}

/* ---- slices, members, literals, heap ------------------------------------------- */

/* x[lo:hi] (S32): base pointer and length, then lo, then hi (each spilled
 * before a later bound that needs statements), the bounds check, then
 * (slice T (ptradd ptr lo) (hi - lo)). */
static LExpr *lower_slice(Lowerer *L, const Expr *e) {
    const Expr *base = e->slice.base, *lo_e = e->slice.lo, *hi_e = e->slice.hi;
    const Type *bt = base->type;
    bool later = lower_needs_stmts(lo_e) || lower_needs_stmts(hi_e);
    LExpr *ptr, *len = NULL, *lo, *hi, *n;
    bool nullable = true;
    if (type_is_array(bt)) {
        LPlace pl;
        if (!lower_place_ex(L, base, false, true, &pl)) return lower_zero_of(L, e->type);
        if (later) lower_place_pin(L, &pl);
        ptr = lir_array_elems(arena(L), lower_place_addr(L, &pl), ptr_to(L, bt->elem, pl.quals));
        len = usize_c(L, bt->count);
        nullable = false;
    } else if (type_is_slice(bt) || type_is_str(bt)) {
        LExpr *s = lower_expr(L, base);
        const Type *pt = type_is_str(bt) ? ptr_to(L, type_scalar(types_get(L->c), TY_U8), TQ_CONST)
                                         : type_ptr(L->c, bt->elem);
        s = later ? lower_spill(L, s) : lower_stable(L, s);
        ptr = lir_field(arena(L), s, LFIELD_PTR, pt);
        len = lir_field(arena(L), s, LFIELD_LEN, NULL);
    } else {
        ptr = lower_expr(L, base);
        ptr = later ? lower_spill(L, ptr) : lower_stable(L, ptr);
        if (!lo_e || !hi_e) {
            lower_ice(L, e->span, "pointer slice without both bounds (sema guarantee S32)");
            return lower_zero_of(L, e->type);
        }
    }
    lo = lo_e ? lower_expr(L, lo_e) : usize_c(L, 0);
    lo = lower_needs_stmts(hi_e) ? lower_spill(L, lo) : lower_stable(L, lo);
    hi = hi_e ? lower_stable(L, lower_expr(L, hi_e)) : len;
    {
        bool lo0 = lo->kind == LE_INT && lo->imm == 0;
        LExpr *start = ptr;
        /* x[:] and x[0:] cannot be out of range */
        if (e->slice.check != ACHK_NONE && len && !(lo0 && !hi_e)) lower_check_slice(L, lo, hi, len, e->slice.lbracket);
        if (!lo0) {
            start = lir_ptr_add(arena(L), ptr, lo, false);
            start->ptr_add.nullable = nullable;
        }
        if (lo0) n = convert(L, LT_USIZE, hi);
        else n = lir_binary(arena(L), BIN_SUB, LT_USIZE, convert(L, LT_USIZE, hi), convert(L, LT_USIZE, lo));
        return lir_make_slice(arena(L), start, n, e->type);
    }
}

/* .len / .ptr (S33); through a pointer the aggregate is loaded first,
 * null-checked at the `.`. An array's .len is a constant (folded). */
static LExpr *lower_member(Lowerer *L, const Expr *e) {
    const Expr *base = e->member.base;
    LExpr *agg;
    if (is_field(e)) {
        /* M5 (S44): a field of a place (or through a pointer) is a load of
         * the field's place; a field of a record VALUE is (field v .x) */
        if (e->member.auto_deref || (base->place & PL_PLACE) || base->kind == EXPR_INDEX) {
            LPlace pl;
            if (!lower_place(L, e, true, &pl)) return lower_zero_of(L, e->type);
            return lower_place_load(L, &pl);
        }
        agg = lower_expr(L, base);
        {
            const Type *ft = type_unqual(e->type);
            LType lt = ltype_of(ft);
            if (lt == LT_BOOL) {
                /* a bool field of a record value is read through its
                 * address (emit_c reads a bool in memory as its byte: a
                 * union may hold any byte there), so the value goes into a
                 * temp first, like an indexed array field (field_step) */
                LPlace pl;
                field_step(L, e, NULL, agg, true, &pl);
                return lower_place_load(L, &pl);
            }
            return lir_record_field(arena(L), agg, e->member.field, lt,
                                    lt == LT_PTR || lt == LT_AGG || lt == LT_FN ? ft : NULL);
        }
    }
    if (e->member.which == MEMBER_ENUM) {
        /* always folded (S45); not reached through lower_expr */
        if (e->cv.known) return lower_const(L, e, lower_expr_ltype(e));
        lower_ice(L, e->span, "enum member that sema did not fold (sema guarantee S45)");
        return zero(L, lower_expr_ltype(e));
    }
    if (e->member.which != MEMBER_LEN && e->member.which != MEMBER_PTR) {
        lower_ice(L, e->span, "unresolved member (sema guarantee S33)");
        return zero(L, lower_expr_ltype(e));
    }
    if (type_is_array(e->member.auto_deref ? type_unqual(type_pointee(base->type)) : base->type)) {
        /* an array's .len whose base calls or allocates (sema S31): the base
         * is evaluated for its effects (a pointer is not dereferenced) and
         * the length is the constant */
        (void)lower_expr(L, base);
        return usize_c(L, type_unqual(e->member.auto_deref ? type_pointee(base->type) : base->type)->count);
    }
    if (e->member.auto_deref) {
        const Type *pt = type_pointee(base->type);
        LExpr *p = lower_stable(L, lower_expr(L, base));
        lower_check_null(L, p, e->member.dot_span);
        agg = lir_load(arena(L), p, ltype_of(pt), type_unqual(pt), (type_quals(pt) & TQ_VOLATILE) != 0);
    } else {
        agg = lower_expr(L, base);
    }
    if (agg->type != LT_AGG) {
        lower_ice(L, e->span, "member of a non-aggregate (sema guarantee S33)");
        return zero(L, lower_expr_ltype(e));
    }
    if (e->member.which == MEMBER_LEN) return lir_field(arena(L), agg, LFIELD_LEN, NULL);
    return lir_field(arena(L), agg, LFIELD_PTR, e->type);
}

/* ---- M5: composite literals ------------------------------------------------------ */

/* One element of a record literal, flattened: the NAMED field it
 * initialises (a direct member or a leaf inside anonymous members) and its
 * expression. */
typedef struct RecInit {
    const Field *field;
    const Expr *value;
} RecInit;

/* The elements of record literal e in SOURCE order, an anonymous member's
 * nested `{...}` expanded in place into its leaf fields (S46: such an
 * element is an EXPR_BRACE of the anonymous record type; @PLAIN ZERO of it
 * initialises nothing). Recursion bounded by MAX_ANON_DEPTH. false after an
 * ICE. */
static bool flatten_record_lit(Lowerer *L, const Expr *e, RecInit **out) {
    size_t i, n = vec_len(e->brace.elems);
    if (vec_len(e->brace.fields) != n) {
        lower_ice(L, e->span, "record literal without its fields (sema guarantee S46)");
        return false;
    }
    for (i = 0; i < n; i++) {
        const Field *f = e->brace.fields[i];
        const Expr *v = e->brace.elems[i];
        if (!f || !v) {
            lower_ice(L, e->span, "record literal element without its field (sema guarantee S46)");
            return false;
        }
        if (!f->name) {
            if (v->kind == EXPR_ZERO) continue;
            if (v->kind != EXPR_BRACE || !type_is_record(type_unqual(v->type))) {
                lower_ice(L, v->span, "anonymous member initialised by a non-literal (sema guarantee S46)");
                return false;
            }
            if (!flatten_record_lit(L, v, out)) return false;
            continue;
        }
        {
            RecInit ri;
            ri.field = f;
            ri.value = v;
            vec_push(arena(L), *out, ri);
        }
    }
    return true;
}

/* The offset of a named field of record rt from rt's start (anonymous
 * members included). */
static uint64_t field_offset_in(const Type *rt, const Field *f) {
    const FieldHit *h = type_record_lookup(rt, f->name);
    return h && h->field == f ? h->offset : f->offset;
}

/* Sort record inits into the record's FIELD DECLARATION order (its flat
 * order: anonymous members expanded in place); values are pure, so this
 * changes nothing at run time (lir.h "literals"). */
static void sort_inits(Lowerer *L, const Type *rt, LRecordInit *inits) {
    size_t n = vec_len(inits), i, j;
    uint32_t k;
    Map pos;
    if (n < 2 || !rt->rec) return;
    map_init(&pos, &L->c->scratch);
    for (k = 0; k < rt->rec->nflat; k++) map_put(&pos, rt->rec->flat[k].field, (void *)(uintptr_t)(k + 1u));
    for (i = 1; i < n; i++) {
        LRecordInit x = inits[i];
        uintptr_t kx = (uintptr_t)map_get(&pos, x.field);
        for (j = i; j > 0 && (uintptr_t)map_get(&pos, inits[j - 1].field) > kx; j--) inits[j] = inits[j - 1];
        inits[j] = x;
    }
}

/* T{...} / {...} of a record type (S46): elements evaluated left to right
 * in source order (each spilled before a later one that needs statements),
 * then (record T .f=v ...) in field order; more than LIR_MAX_ARRAY_LIT
 * elements: stored field by field into a zeroed temp, in source order. */
static LExpr *lower_record_brace(Lowerer *L, const Expr *e) {
    const Type *rt = type_unqual(e->type);
    RecInit *flat = NULL;
    LRecordInit *inits = NULL;
    size_t i, n;
    if (!type_record_complete(rt) || !flatten_record_lit(L, e, &flat)) {
        if (!type_record_complete(rt)) lower_ice(L, e->span, "literal of an incomplete record (sema guarantee S42)");
        return lower_zero_of(L, e->type);
    }
    n = vec_len(flat);
    if (vec_len(e->brace.elems) > LIR_MAX_ARRAY_LIT) {
        LTempId t = lir_new_temp_sty(arena(L), L->fn, LT_AGG, rt);
        LExpr *addr = lir_addr(arena(L), LADDR_TEMP, t, type_ptr(L->c, rt));
        set_existing_temp(L, t, lir_zero(arena(L), LT_AGG, rt));
        for (i = 0; i < n; i++) {
            const Field *f = flat[i].field;
            LExpr *v = lower_expr(L, flat[i].value);
            LStmt *st = lir_stmt(arena(L), L->fn, LS_STORE, L->stmt_span);
            st->store.ptr = lir_field_addr(arena(L), addr, f, field_offset_in(rt, f), type_ptr(L->c, type_unqual(f->type)),
                                           rt->rec->packed);
            st->store.value = v;
            st->store.unaligned = rt->rec->packed;
        }
        return lir_temp(arena(L), L->fn, t);
    }
    {
        Expr **exprs = NULL;
        LExpr **vals;
        for (i = 0; i < n; i++) vec_push(arena(L), exprs, (Expr *)flat[i].value);
        vals = lower_arg_list(L, exprs, n);
        for (i = 0; i < n; i++) {
            LRecordInit ri;
            ri.field = flat[i].field;
            ri.value = vals[i];
            vec_push(arena(L), inits, ri);
        }
    }
    sort_inits(L, rt, inits);
    return lir_record_lit(arena(L), rt, inits);
}

/* M5 (S47): a function used as a value. */
static LExpr *lower_func_value(Lowerer *L, const Expr *e) {
    LFunc *fn = lower_func_of(L, e->sym); /* M6: externs and exports too */
    if (!fn || !type_is_fn(e->type)) {
        lower_ice(L, e->span, "function value without its function (sema guarantee S47)");
        return lir_zero(arena(L), LT_FN, type_is_fn(e->type) ? type_unqual(e->type) : NULL);
    }
    return lir_func(arena(L), fn, type_unqual(e->type));
}

/* {e1, e2, ...} (S34): elements left to right; a long literal is stored
 * element by element into a zeroed temp. M5: record literals above. */
static LExpr *lower_brace(Lowerer *L, const Expr *e) {
    const Type *at = type_unqual(e->type);
    size_t i, n = vec_len(e->brace.elems);
    if (type_is_record(at)) return lower_record_brace(L, e);
    if (!type_is_array(at) || n > at->count) {
        lower_ice(L, e->span, "brace literal without an array type (sema guarantee S34)");
        return lower_zero_of(L, at);
    }
    if (n > LIR_MAX_ARRAY_LIT) {
        LTempId t = lir_new_temp_sty(arena(L), L->fn, LT_AGG, at);
        LExpr *elems = lir_array_elems(arena(L), lir_addr(arena(L), LADDR_TEMP, t, type_ptr(L->c, at)),
                                       type_ptr(L->c, at->elem));
        set_existing_temp(L, t, lir_zero(arena(L), LT_AGG, at));
        for (i = 0; i < n; i++) {
            LStmt *s;
            LExpr *v = lower_expr(L, e->brace.elems[i]);
            s = lir_stmt(arena(L), L->fn, LS_STORE, L->stmt_span);
            s->store.ptr = lir_ptr_add(arena(L), elems, usize_c(L, i), false);
            s->store.value = v;
        }
        return lir_temp(arena(L), L->fn, t);
    }
    return lir_array_lit(arena(L), at, lower_arg_list(L, e->brace.elems, n));
}

/* REMEMBER IT FOR YOU WHOLESALE(T) / (T, n) (S37). */
static LExpr *lower_alloc(Lowerer *L, const Expr *e) {
    const Type *t = e->alloc.type ? e->alloc.type->type : NULL;
    Span sp = span_is_none(e->alloc.kw_span) ? e->span : e->alloc.kw_span;
    LExpr *n = NULL;
    LTempId dst;
    LStmt *s;
    if (!t) {
        lower_ice(L, e->span, "allocation of an unresolved type (sema guarantee S37)");
        return lower_zero_of(L, e->type);
    }
    t = type_unqual(t);
    if (e->alloc.count) n = lower_stable(L, lower_expr(L, e->alloc.count));
    dst = lir_new_temp_sty(arena(L), L->fn, LT_PTR, type_ptr(L->c, t));
    s = lir_stmt(arena(L), L->fn, LS_ALLOC, sp);
    s->alloc.dst = dst;
    s->alloc.elem = t;
    s->alloc.count = n;
    if (!n) return lir_temp(arena(L), L->fn, dst);
    return lir_make_slice(arena(L), lir_temp(arena(L), L->fn, dst), convert(L, LT_USIZE, n), e->type);
}

/* ---- global initialisers (S36) ------------------------------------------------- */

/* The address of a global place `&g`, `&g[k]`, `&g[k1][k2]` (constant
 * indexes; M5: and fields, `&g.f`, `&g[k].f.a[j]`), or NULL (ICE). */
static LExpr *global_addr(Lowerer *L, const Expr *x, unsigned *quals) {
    const Expr **chain = NULL;
    LExpr *a;
    size_t k;
    while ((x->kind == EXPR_INDEX && type_is_array(x->index.base->type) && x->index.index->cv.known) ||
           (is_field(x) && !x->member.auto_deref)) {
        vec_push(arena(L), chain, x);
        x = x->kind == EXPR_INDEX ? x->index.base : x->member.base;
    }
    if (x->kind != EXPR_NAME || !x->sym) return NULL;
    if (x->sym->kind == SYM_VAR && x->sym->is_static && L->fn && x->sym->index < vec_len(L->fn->locals) &&
        L->fn->locals[x->sym->index].is_static) {
        /* M7 (S68): an earlier STAY HERE static of the same function has a
         * constant address too */
        *quals = type_quals(x->sym->type);
        a = lir_addr(arena(L), LADDR_LOCAL, x->sym->index, ptr_to(L, type_unqual(x->sym->type), *quals));
    } else {
        if (x->sym->kind != SYM_GLOBAL) return NULL;
        if (lower_global_of(L, x->sym) == UINT32_MAX) return NULL; /* M6: externs through their canonical */
        *quals = type_quals(x->sym->type);
        a = lir_addr(arena(L), LADDR_GLOBAL, lower_global_of(L, x->sym), ptr_to(L, type_unqual(x->sym->type), *quals));
    }
    for (k = vec_len(chain); k > 0; k--) {
        const Expr *ix = chain[k - 1];
        if (ix->kind == EXPR_MEMBER) {
            /* a field of an aligned global record (S53: never @packed here) */
            a = lir_field_addr(arena(L), a, ix->member.field, ix->member.offset,
                               ptr_to(L, type_unqual(ix->type), *quals), false);
        } else {
            const Type *bt = ix->index.base->type;
            LExpr *elems = lir_array_elems(arena(L), a, ptr_to(L, bt->elem, *quals));
            a = lir_ptr_add(arena(L), elems, usize_c(L, ix->index.index->cv.bits), false);
        }
    }
    return a;
}

LExpr *lower_global_init(Lowerer *L, const Expr *e, const Type *gty) {
    LType t = ltype_of(gty);
    note_sizeofs(L, e);
    if (e->cv.known && t != LT_AGG && e->type && ltype_of(e->type) == t) {
        if (t == LT_PTR) {
            if (e->cv.bits == 0) return lir_zero(arena(L), LT_PTR, gty);
            return conv_sty(L, LT_PTR, gty, lir_int(arena(L), LT_USIZE, e->cv.bits));
        }
        return lower_const(L, e, t);
    }
    switch (e->kind) {
    case EXPR_ZERO: return lower_zero_of(L, gty);
    case EXPR_NAME:
        /* M5 (S54): a function as a value (dispatch tables) */
        if (e->sym && e->sym->kind == SYM_FUNC && t == LT_FN) return lower_func_value(L, e);
        break;
    case EXPR_STRING:
        if (t == LT_PTR || t == LT_AGG) return lir_strlit(arena(L), t, e->type, e->str_lit.bytes, e->str_lit.len);
        break;
    case EXPR_BRACE: {
        LExpr **vals = NULL;
        size_t i;
        if (type_is_record(type_unqual(e->type))) {
            /* M5 (S54): a record literal of constants */
            const Type *rt = type_unqual(e->type);
            RecInit *flat = NULL;
            LRecordInit *inits = NULL;
            if (!type_record_complete(rt) || !flatten_record_lit(L, e, &flat)) break;
            for (i = 0; i < vec_len(flat); i++) {
                LRecordInit ri;
                ri.field = flat[i].field;
                ri.value = lower_global_init(L, flat[i].value, type_unqual(flat[i].field->type));
                if (!ri.value) return NULL;
                vec_push(arena(L), inits, ri);
            }
            sort_inits(L, rt, inits);
            return lir_record_lit(arena(L), rt, inits);
        }
        if (!type_is_array(e->type)) break;
        for (i = 0; i < vec_len(e->brace.elems); i++) {
            LExpr *v = lower_global_init(L, e->brace.elems[i], e->type->elem);
            if (!v) return NULL;
            vec_push(arena(L), vals, v);
        }
        return lir_array_lit(arena(L), e->type, vals);
    }
    case EXPR_UNARY: {
        unsigned q = 0;
        LExpr *a;
        if (e->unary.op != UN_ADDR) break;
        a = global_addr(L, e->unary.operand, &q);
        if (!a) break;
        return as_ptr(L, a, e->type);
    }
    case EXPR_CONV:
    case EXPR_CAST: {
        const Expr *op = e->kind == EXPR_CONV ? e->conv.operand : e->cast.operand;
        /* M5: an identity cast (`I'M A COP YOU IDIOT(T, T{...})`, S49) */
        if (op && type_unqual(op->type) == type_unqual(e->type)) return lower_global_init(L, op, gty);
        if (type_is_ptr(e->type) && type_is_ptr(op->type)) {
            LExpr *x = lower_global_init(L, op, op->type);
            return x ? as_ptr(L, x, e->type) : NULL;
        }
        if (type_is_slice(e->type) && type_is_array(op->type)) {
            unsigned q = 0;
            LExpr *a = global_addr(L, op, &q);
            if (!a) break;
            return lir_make_slice(arena(L), lir_array_elems(arena(L), a, ptr_to(L, op->type->elem, q)),
                                  usize_c(L, op->type->count), e->type);
        }
        break;
    }
    default: break;
    }
    lower_ice(L, e->span, "global initialiser is not a constant tree (sema guarantee S36)");
    return NULL;
}

LExpr **lower_arg_list(Lowerer *L, Expr *const *args, size_t n) {
    LExpr **vals = NULL;
    size_t i, last_stmts = 0; /* 1 + index of the last argument needing statements */
    for (i = 0; i < n; i++)
        if (lower_needs_stmts(args[i])) last_stmts = i + 1;
    for (i = 0; i < n; i++) {
        LExpr *v = NULL;
        /* an untyped string literal (a print argument) stays NULL; a typed
         * one (M4: str, *const u8) is a value like any other */
        if (args[i] && !(args[i]->kind == EXPR_STRING && (!args[i]->type || args[i]->type->kind == TY_UNTYPED_STR))) {
            v = lower_expr(L, args[i]);
            if (i + 1 < last_stmts) v = lower_spill(L, v);
        }
        vec_push(arena(L), vals, v);
    }
    return vals;
}

/* M5 (S48): a call through a function value: the callee expression first
 * (spilled when an argument needs statements, made stable otherwise: the
 * null check and the call both read it), then the arguments left to right,
 * then under --checked the null check at the `(`, then the call. */
static LExpr *lower_indirect_call(Lowerer *L, const Expr *call, bool keep, bool *ok) {
    Arena *a = arena(L);
    const Expr *ce = call->call.callee;
    const Type *ft = ce ? type_unqual(ce->type) : NULL;
    LExpr *fv, **args;
    LTempId dst = 0;
    LStmt *ls;
    LType ret;
    size_t i, n = vec_len(call->call.args);
    bool later = false;
    if (!type_is_fn(ft) || (ft->variadic ? n < ft->nparams : n != ft->nparams)) {
        lower_ice(L, call->span, "indirect call without a matching fn type (sema guarantee S48)");
        if (ok) *ok = false;
        return NULL;
    }
    for (i = 0; i < n; i++)
        if (lower_needs_stmts(call->call.args[i])) later = true;
    fv = lower_expr(L, ce);
    fv = later ? lower_spill(L, fv) : lower_stable(L, fv);
    args = lower_arg_list(L, call->call.args, n);
    for (i = 0; i < n; i++) {
        /* M6: the variadic extras are already promoted (S57); c_* ones
         * are spelled exactly */
        if (i < ft->nparams) args[i] = lower_coerce(L, ltype_of(ft->params[i]), args[i]);
        else args[i] = lower_c_spelled(L, args[i], call->call.args[i]->type);
    }
    lower_check_fn(L, fv, span_is_none(call->call.args_span) ? call->span : call->call.args_span);
    ret = ltype_of(ft->elem);
    if (keep && ret != LT_VOID)
        dst = lir_new_temp_sty(a, L->fn, ret, ret == LT_PTR || ret == LT_AGG || ret == LT_FN ? type_unqual(ft->elem) : NULL);
    ls = lir_stmt(a, L->fn, LS_CALL, L->stmt_span);
    ls->call.dst = dst;
    ls->call.callee = NULL;
    ls->call.callee_value = fv;
    ls->call.args = args;
    return dst ? lir_temp(a, L->fn, dst) : NULL;
}

LExpr *lower_call(Lowerer *L, const Expr *call, bool keep, bool *ok) {
    Arena *a = arena(L);
    const Symbol *fs = call && call->kind == EXPR_CALL && call->call.callee ? call->call.callee->sym : NULL;
    const LFunc *callee;
    LExpr **args;
    LTempId dst = 0;
    LStmt *ls;
    size_t i, n;
    if (call && call->kind == EXPR_CALL && call->call.indirect) return lower_indirect_call(L, call, keep, ok);
    callee = lower_func_of(L, fs); /* M6: program-wide, externs included */
    if (!callee) {
        lower_ice(L, call ? call->span : span_none(), "call to an unresolved method (sema guarantee G3)");
        if (ok) *ok = false;
        return NULL;
    }
    n = vec_len(call->call.args);
    if (callee->variadic ? n < callee->nparams : n != callee->nparams) {
        lower_ice(L, call->span, "call does not match the method's signature (sema guarantee G4 / S13)");
        if (ok) *ok = false;
        return NULL;
    }
    /* arguments strictly left to right (§4.2); each converted to its
     * parameter's type (sema already made conversions explicit, S13); M6:
     * the extras of a variadic call are already promoted (S57) and keep
     * their type, c_* ones spelled exactly (lower_c_spelled) */
    args = lower_arg_list(L, call->call.args, n);
    for (i = 0; i < n; i++) {
        if (i < callee->nparams) args[i] = lower_coerce(L, lower_param_ltype(callee, i), args[i]);
        else args[i] = lower_c_spelled(L, args[i], call->call.args[i]->type);
    }
    if (keep && callee->ret != LT_VOID) dst = lir_new_temp_sty(a, L->fn, callee->ret, callee->ret_sty);
    ls = lir_stmt(a, L->fn, LS_CALL, L->stmt_span);
    ls->call.dst = dst;
    ls->call.callee = callee;
    ls->call.args = args;
    /* M6: every @va_rest() copy among the arguments ends right after the
     * call (lir.h "variadic bodies") */
    for (i = 0; i < n; i++)
        if (args[i] && args[i]->kind == LE_VA_LIST)
            lir_stmt(a, L->fn, LS_VA_END_COPY, L->stmt_span)->va.slot = args[i]->va.slot;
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
    /* M4 (§4.3, decision (b)): every read of a volatile object (a volatile
     * variable, or a place reached through a pointer to volatile) is its own
     * `set %t = ...` at its left-to-right position, so two reads in one
     * expression are two sequenced C statements, never two unsequenced
     * volatile accesses in one C expression (lower_needs_stmts says so, so
     * earlier operands are saved first and && / || / ternaries branch) */
    else if ((e->place & PL_VOLATILE) && x->kind != LE_TEMP && !is_const_lexpr(x))
        x = set_temp(L, x);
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
    if (T == LT_PTR || T == LT_AGG) {
        /* M4: a pointer accumulator steps by GET UP / GET DOWN only (S41) */
        if (T == LT_PTR && (op == BIN_ADD || op == BIN_SUB)) return lir_ptr_add(a, acc, lower_expr(L, st->operand), op == BIN_SUB);
        lower_ice(L, st->op_span, "chain step on a pointer or aggregate accumulator (sema guarantee S41)");
        return acc;
    }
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

LTempId lower_chain(Lowerer *L, const Expr *chain, LType T) { return lower_chain_sty(L, chain, T, NULL); }

LTempId lower_chain_sty(Lowerer *L, const Expr *chain, LType T, const struct Type *sty) {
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
    acc = lir_new_temp_sty(a, L->fn, T, sty);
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
        next = lir_new_temp_sty(a, L->fn, T, sty);
        s = lir_stmt(a, L->fn, LS_SET_TEMP, span);
        s->set_temp.dst = next;
        s->set_temp.value = v;
        acc = next;
    }
    return acc;
}
