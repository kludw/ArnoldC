/* lower_internal.h - shared state of lower.c (statements, control flow) and
 * lower_expr.c (atoms, legacy chain fold). Private to src/lir.
 *
 * Lowering follows the contract at the top of lir.h: the input passed
 * sema_check (sema.h G1-G7), lowering never reports user errors and never
 * reads the dialect. The only diagnostics it can produce are E0199 for M2+
 * node kinds and E0699 when an annotation that sema guarantees is missing
 * (an internal error, never a user error).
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
} Lowerer;

/* E0199: an M2+ construct reached lowering (the M1 parser does not build
 * them; kept so that a later parser cannot silently mis-compile). */
void lower_unsupported(Lowerer *L, Span span, const char *what);
/* E0699: a sema guarantee does not hold (compiler bug). */
void lower_ice(Lowerer *L, Span span, const char *what);

/* lower_expr.c */

/* A legacy atom (EXPR_INT, EXPR_BOOL, EXPR_NAME of a VAR/PARAM of the
 * current function) as a pure LT_I32 LExpr. Never NULL (an ICE yields
 * (i32 0) after reporting). */
LExpr *lower_atom(Lowerer *L, const Expr *e);

/* The local a VAR/PARAM EXPR_NAME refers to (its Symbol.index), or
 * reports an ICE and returns UINT32_MAX. */
LLocalId lower_name_local(Lowerer *L, const Expr *name);

/* A legacy GET TO THE CHOPPER chain (EXPR_CHAIN): appends one LS_SET_TEMP
 * for the initial value and one per step (each with the step's span) and
 * returns the temp holding the result (0 after an ICE). */
LTempId lower_chain(Lowerer *L, const Expr *chain);

#endif
