/* lower_internal.h - shared state of lower.c (statements, control flow) and
 * lower_expr.c (typed expressions, evaluation order, short-circuit, ternary,
 * legacy chain fold). Private to src/lir.
 *
 * Lowering follows the contracts at the top of lir.h: the input passed
 * sema_check (sema.h G1-G8, S1-S12 and the M3 guarantees S1'-S25),
 * lowering never reports user errors and never reads the dialect. The only
 * diagnostics it can produce are E0199 for constructs of later milestones
 * (address-of / dereference) and E0699 when an annotation that sema
 * guarantees is missing (an internal error, never a user error).
 *
 * Files (§3.2): lower.c (functions, globals, statements and control flow:
 * if, loops, switch, break / continue, exit), lower_expr.c (expressions,
 * calls, chains).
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

/* M3: an enclosing loop of the statement being lowered (lower.c). */
typedef struct LoopCtx {
    const Stmt *loop;  /* STMT_WHILE / STMT_FOR / STMT_DO_WHILE (jump.target) */
    LLabelId brk;      /* GET OUT jumps here (the loop's end label) */
    LLabelId cont;     /* DON'T DISTURB ... jumps here; 0 until the first
                          continue asks for it (a label nothing jumps to must
                          not exist: -Wall -Werror rejects unused C labels) */
} LoopCtx;

typedef struct Lowerer {
    Compiler *c;
    const AstModule *m;
    LProgram *prog;
    LFunc **by_decl;  /* LFunc of m->decls[i] (NULL for a skipped extra main) */
    LFunc *fn;        /* function being lowered */
    const Decl *decl; /* its declaration (owner of its locals' symbols) */
    Span stmt_span;   /* span given to the LStmts an expression appends (the
                         statement or chain step being lowered) */
    LoopCtx *loops;   /* M3: vec, the enclosing loops, innermost last */
} Lowerer;

/* E0199: a construct of a later milestone reached lowering (kept so that a
 * later parser cannot silently mis-compile). */
void lower_unsupported(Lowerer *L, Span span, const char *what);
/* E0699: a sema guarantee does not hold (compiler bug). */
void lower_ice(Lowerer *L, Span span, const char *what);

/* LType of a symbol (Symbol.type; NULL = the legacy int, LT_I32). lower.c. */
LType lower_sym_ltype(const Symbol *sym);

/* ---- lower.c: shared statement helpers -------------------------------------- */

void lower_block(Lowerer *L, const Block *b);
void lower_stmt(Lowerer *L, const Stmt *s);
void lower_emit_label(Lowerer *L, Span span, LLabelId id);
void lower_emit_jump(Lowerer *L, Span span, LLabelId id);
void lower_emit_branch(Lowerer *L, Span span, LExpr *cond, LLabelId if_true, LLabelId if_false);
/* x converted to `to` with lir_conv unless it already has that type. */
LExpr *lower_coerce(Lowerer *L, LType to, LExpr *x);

/* An assignable name (M3: a local / parameter or a global). */
typedef struct LTarget {
    bool global;      /* LS_SET_GLOBAL / LE_GLOBAL, else LS_SET_LOCAL / LE_LOCAL */
    uint32_t id;      /* LLocalId or LGlobalId; UINT32_MAX after an ICE */
    LType type;
} LTarget;
/* Resolve an EXPR_NAME assignment / MARS target (reports an ICE and returns
 * id UINT32_MAX when sema's annotation is missing). */
LTarget lower_target(Lowerer *L, const Expr *name);
LExpr *lower_target_load(Lowerer *L, LTarget t);
void lower_target_store(Lowerer *L, LTarget t, LExpr *value, Span span);

/* ---- lower_expr.c ----------------------------------------------------------- */

/* The LType of an expression: ltype_of(e->type); a NULL type (hand-built
 * legacy AST) is LT_I32, or LT_BOOL for comparisons, && || and NOT TO BE. */
LType lower_expr_ltype(const Expr *e);

/* Does lowering e append statements (a checked integer / or % that is not
 * folded, a short-circuit operator whose right operand does, a ternary, M3:
 * a call)? Pure expressions lower to a single LExpr tree. */
bool lower_needs_stmts(const Expr *e);

/* The constant value of e (cv.known) at type t: lir_float(cv.f) for f32 /
 * f64, lir_int(cv.bits) otherwise (sema.h S2': chosen by the TYPE, never by
 * the node kind). */
LExpr *lower_const(Lowerer *L, const Expr *e, LType t);

/* Lower args[0..n) left to right into pure LExprs; an argument followed by
 * one that needs statements is saved into a temp first (§4.2 order).
 * EXPR_STRING arguments (print) give NULL. Returns a vec of length n. */
LExpr **lower_arg_list(Lowerer *L, Expr *const *args, size_t n);

/* An EXPR_CALL (any form): its arguments left to right, converted to the
 * parameter types, then LS_CALL (span L->stmt_span). Returns the temp
 * holding the result when `keep` and the callee returns a value, else NULL
 * (also NULL after an ICE, with *ok cleared when ok is not NULL). */
LExpr *lower_call(Lowerer *L, const Expr *call, bool keep, bool *ok);

/* Lower a typed expression (§4.2 evaluation order, lir.h M2 contract):
 * appends to L->fn the statements it needs (with span L->stmt_span) and
 * returns a PURE LExpr of type lower_expr_ltype(e) to be used right after
 * them. Never NULL (an ICE yields a zero constant after reporting). */
LExpr *lower_expr(Lowerer *L, const Expr *e);

/* Evaluate e into a temp when it is not already a constant or a temp, so
 * that later statements cannot change what it reads (the left-to-right rule:
 * an operand lowered before one that needs statements is saved first; M3:
 * LE_GLOBAL too, because a later call may write the global). */
LExpr *lower_spill(Lowerer *L, LExpr *e);

/* A branch condition: like lower_expr, but an implicit integer -> bool
 * conversion (EXPR_CONV to bool, which sema puts around legacy int
 * conditions) is dropped, because LS_BRANCH tests integers for != 0 itself.
 * The result is bool or an integer type. */
LExpr *lower_cond(Lowerer *L, const Expr *e);

/* A legacy atom (EXPR_INT, EXPR_BOOL, EXPR_NAME): lower_expr. */
LExpr *lower_atom(Lowerer *L, const Expr *e);

/* The local a VAR/PARAM EXPR_NAME refers to (its Symbol.index), or
 * reports an ICE and returns UINT32_MAX. (M3: lower_target also accepts
 * globals.) */
LLocalId lower_name_local(Lowerer *L, const Expr *name);

/* A legacy GET TO THE CHOPPER chain (EXPR_CHAIN) whose accumulator has type
 * acc (the target's type): appends one LS_SET_TEMP for the initial value and
 * one per step (each with the step's span) and returns the temp holding the
 * result (0 after an ICE). */
LTempId lower_chain(Lowerer *L, const Expr *chain, LType acc);

#endif
