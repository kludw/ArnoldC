/* lower_internal.h - shared state of lower.c (statements, control flow) and
 * lower_expr.c (typed expressions, evaluation order, short-circuit, ternary,
 * legacy chain fold). Private to src/lir.
 *
 * Lowering follows the contracts at the top of lir.h: the input passed
 * sema_check (sema.h G1-G8 and S1-S12), lowering never reports user errors
 * and never reads the dialect. The only diagnostics it can produce are E0199
 * for M3+ node kinds and E0699 when an annotation that sema guarantees is
 * missing (an internal error, never a user error).
 *
 * Hand-built ASTs (tests/unit/test_lower.c) may leave Expr.type and
 * Symbol.type NULL in LEGACY shapes: a NULL type means the legacy `int`
 * (LT_I32), and a missing ExprConst means "evaluate the node", which is how
 * the M1 tests keep producing exactly the M1 LIR.
 */
#ifndef ARNOLDC_LIR_LOWER_INTERNAL_H
#define ARNOLDC_LIR_LOWER_INTERNAL_H

#include "compiler.h"
#include "lir/lir.h"
#include "sema/scope.h"

typedef struct Lowerer {
    Compiler *c;
    const AstModule *m;
    LProgram *prog;
    LFunc **by_decl;  /* LFunc of m->decls[i] (NULL for a skipped extra main) */
    LFunc *fn;        /* function being lowered */
    const Decl *decl; /* its declaration (owner of its locals' symbols) */
    Span stmt_span;   /* span given to the LStmts an expression appends (the
                         statement or chain step being lowered) */
} Lowerer;

/* E0199: a construct of a later milestone reached lowering (kept so that a
 * later parser cannot silently mis-compile). */
void lower_unsupported(Lowerer *L, Span span, const char *what);
/* E0699: a sema guarantee does not hold (compiler bug). */
void lower_ice(Lowerer *L, Span span, const char *what);

/* LType of a symbol (Symbol.type; NULL = the legacy int, LT_I32). lower.c. */
LType lower_sym_ltype(const Symbol *sym);

/* ---- lower_expr.c ----------------------------------------------------------- */

/* The LType of an expression: ltype_of(e->type); a NULL type (hand-built
 * legacy AST) is LT_I32, or LT_BOOL for comparisons, && || and NOT TO BE. */
LType lower_expr_ltype(const Expr *e);

/* Does lowering e append statements (a checked / or % that is not folded, a
 * short-circuit operator whose right operand does, a ternary)? Pure
 * expressions lower to a single LExpr tree. */
bool lower_needs_stmts(const Expr *e);

/* Lower a typed expression (§4.2 evaluation order, lir.h M2 contract):
 * appends to L->fn the statements it needs (with span L->stmt_span) and
 * returns a PURE LExpr of type lower_expr_ltype(e) to be used right after
 * them. Never NULL (an ICE yields a zero constant after reporting). */
LExpr *lower_expr(Lowerer *L, const Expr *e);

/* Evaluate e into a temp when it is not already a constant or a temp, so
 * that later statements cannot change what it reads (the left-to-right rule:
 * an operand lowered before one that needs statements is saved first). */
LExpr *lower_spill(Lowerer *L, LExpr *e);

/* A branch condition: like lower_expr, but an implicit integer -> bool
 * conversion (EXPR_CONV to bool, which sema puts around legacy int
 * conditions) is dropped, because LS_BRANCH tests integers for != 0 itself.
 * The result is bool or an integer type. */
LExpr *lower_cond(Lowerer *L, const Expr *e);

/* A legacy atom (EXPR_INT, EXPR_BOOL, EXPR_NAME): lower_expr. */
LExpr *lower_atom(Lowerer *L, const Expr *e);

/* The local a VAR/PARAM EXPR_NAME refers to (its Symbol.index), or
 * reports an ICE and returns UINT32_MAX. */
LLocalId lower_name_local(Lowerer *L, const Expr *name);

/* A legacy GET TO THE CHOPPER chain (EXPR_CHAIN) whose accumulator has type
 * acc (the target's type): appends one LS_SET_TEMP for the initial value and
 * one per step (each with the step's span) and returns the temp holding the
 * result (0 after an ICE). */
LTempId lower_chain(Lowerer *L, const Expr *chain, LType acc);

#endif
