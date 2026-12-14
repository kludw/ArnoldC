/* lower_internal.h - shared state of lower.c (statements, control flow) and
 * lower_expr.c (typed expressions, evaluation order, short-circuit, ternary,
 * legacy chain fold). Private to src/lir.
 *
 * Lowering follows the contracts at the top of lir.h: the input passed
 * sema_check (sema.h G1-G8, S1-S12 and the M3 guarantees S1'-S25),
 * lowering never reports user errors and never reads the dialect. The only
 * diagnostics it can produce are E0199 for constructs of later milestones
 * and E0699 when an annotation that sema guarantees is missing (an
 * internal error, never a user error). M4: sema.h S26-S41 as well.
 *
 * Files (§3.2): lower.c (functions, globals, statements and control flow:
 * if, loops, switch, break / continue, exit), lower_expr.c (expressions,
 * calls, chains), M4: lower_checks.c (bounds / slice / null checks; the
 * ONLY place that knows the check mode), M7: lower_defer.c (scopes, defer
 * expansion, gotos and labels; lower.c has for-in, TRUST ME, the panic
 * statement and statics).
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
    size_t scope_base; /* M7: vec_len(Lowerer.scopes) when the loop was
                          pushed: the scopes a break / continue of this loop
                          leaves are scopes[scope_base ..] (its body and
                          everything nested in it) */
} LoopCtx;

/* M7 (lower_defer.c): one open lexical scope - a Block being lowered -
 * with the REMEMBER WHEN ... statements registered in it so far, in source
 * order (lir.h "M7 LOWERING CONTRACT", defers). */
typedef struct LScope {
    const Block *block;
    const Stmt **defers; /* vec of STMT_DEFER */
} LScope;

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
    bool checked;     /* M4: compiler_checks_enabled(c), set by lower_program;
                         read ONLY by lower_checks.c */
    Map sizeof_seen;  /* M4: Type* of every PUMPING IRON already in
                         LProgram.sizeof_types */
    Map layout_seen;  /* M5: Type* of every @align_of / @offset_of already in
                         LProgram.layout_types */
    /* M6 (lir.h "M6 LOWERING CONTRACT") */
    const AstProgram *ap; /* the whole program (lower_program builds a
                         one-module view); m is its root */
    LFunc **by_extern;    /* per ap->externs[i]: the LFunc of its canonical
                         declaration (DECL_EXTERN_FUNC), else NULL */
    uint32_t *extern_gid; /* per ap->externs[i]: the LGlobalId of its
                         canonical declaration (DECL_EXTERN_VAR), else
                         UINT32_MAX */
    /* M7 (lir.h "M7 LOWERING CONTRACT"); reset per function by lower_body */
    LScope *scopes;       /* vec, the open blocks of the function, innermost
                         last (lower_block pushes / pops) */
    size_t ndefers;       /* defers registered in the open scopes (sum of
                         vec_len(scopes[i].defers)): 0 keeps every exit
                         exactly as in M6 */
    Map labels;           /* const LabelTarget * -> LLabelId (as uintptr_t),
                         created on first use (a forward goto) */
    LExpr *forin_elem;    /* the element LExpr of the for-in whose elem_init
                         is being lowered (EXPR_FORIN_ELEM), else NULL */
    const Stmt *forin_loop; /* ... and that STMT_FOR_IN */
    Map defer_temps;      /* const Stmt * (STMT_DEFER) -> the temps of its
                         first copy (lower_defer.c: later copies share them) */
} Lowerer;

/* E0199: a construct of a later milestone reached lowering (kept so that a
 * later parser cannot silently mis-compile). */
void lower_unsupported(Lowerer *L, Span span, const char *what);
/* E0699: a sema guarantee does not hold (compiler bug). */
void lower_ice(Lowerer *L, Span span, const char *what);

/* LType of a symbol (Symbol.type; NULL = the legacy int, LT_I32). lower.c. */
LType lower_sym_ltype(const Symbol *sym);

/* M6 (lower.c): the LFunc a SYM_FUNC names (an ArnoldC function through
 * AstProgram.funcs, an extern through its canonical declaration), or NULL
 * when the annotation is inconsistent (the caller reports an ICE). Never
 * main. */
LFunc *lower_func_of(Lowerer *L, const Symbol *fs);
/* M6 (lower.c): the LGlobalId of a SYM_GLOBAL / top-level SYM_CONST (an
 * extern variable through its canonical declaration), or UINT32_MAX. */
uint32_t lower_global_of(Lowerer *L, const Symbol *sym);
/* M6 (lower.c): the LType of parameter i of a direct callee (its locals for
 * an ArnoldC function, its signature for an extern). */
LType lower_param_ltype(const LFunc *callee, size_t i);
/* M6: wrap a value of c_* sema type `cty` so that emit_c spells its C type
 * exactly ((long)x): an LE_CONV to the same LType carrying sty = cty. x is
 * returned unchanged when cty is not a c_* integer type. lower_expr.c. */
LExpr *lower_c_spelled(Lowerer *L, LExpr *x, const struct Type *cty);

/* ---- lower_checks.c (M4; P3) -------------------------------------------------
 * Every run-time access check goes through these three functions. Under
 * --checked (L->checked) each appends one LS_CHECK with span `at` (the `[`,
 * the `*` / OPEN YOUR MIND, or the `.`: the panic position); under
 * --unchecked each does nothing. The operands must be pure LExprs that
 * stay valid until the access they guard (spill them first when a later
 * statement could change what they read); a check may be dropped when it
 * is statically true (a constant index below a constant length, an LE_ADDR
 * pointer). Division by zero is NOT here: ar_div_* always check it. */
void lower_check_index(Lowerer *L, LExpr *index, LExpr *len, Span at);         /* 0 <= index < len */
void lower_check_slice(Lowerer *L, LExpr *lo, LExpr *hi, LExpr *len, Span at); /* 0 <= lo <= hi <= len */
void lower_check_null(Lowerer *L, LExpr *ptr, Span at);                        /* ptr != null */
/* M5: the callee of an indirect call (an LT_FN value) is not null; dropped
 * for a function used as a value (LE_FUNC), which never is. Span: the
 * call's `(`. */
void lower_check_fn(Lowerer *L, LExpr *fn, Span at);

/* ---- lower_defer.c (M7): scopes, defers, labels and gotos ---------------------
 * lir.h "M7 LOWERING CONTRACT". Expansion is by duplication: every exit
 * lowers the pending deferred statements of the scopes it leaves again
 * (fresh temps, so their operands are read at exit time). Nothing here
 * recurses over user input: a deferred statement never contains an exit
 * (sema S66), so expanding one never expands another; scopes live on an
 * explicit stack whose depth is the block nesting (MAX_BLOCK_DEPTH). The
 * work per exit is the number of copies it makes plus the number of scopes
 * it leaves; the copies per function are bounded by sema's
 * SEMA_MAX_DEFER_COPIES and SEMA_MAX_DEFER_BYTES (E0516). */
void lower_scope_push(Lowerer *L, const Block *b);
/* Close the innermost scope: when its end is reachable (the last LStmt is
 * not a return / jump / exit / panic), its defers run, last registered
 * first; then it is popped. */
void lower_scope_pop(Lowerer *L);
/* Run the defers of scopes[base ..], innermost scope first, LIFO within a
 * scope (an exit leaving them). Nothing when none are pending. */
void lower_run_defers(Lowerer *L, size_t base);
/* Is any defer pending in scopes[base ..]? */
bool lower_defers_pending(Lowerer *L, size_t base);
/* Does the LIR emitted so far end in a statement after which control
 * cannot continue (return, jump, exit, panic)? */
bool lower_ends_in_terminator(const Lowerer *L);
/* STMT_DEFER: register (emits nothing). */
void lower_defer_stmt(Lowerer *L, const Stmt *s);
/* STMT_GOTO / STMT_LABEL; a labelled loop's goto label (before its header
 * code; nothing unless some goto targets it). */
void lower_goto(Lowerer *L, const Stmt *s);
void lower_label_stmt(Lowerer *L, const Stmt *s);
void lower_loop_goto_label(Lowerer *L, const LoopInfo *li, Span span);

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

/* ---- M4 places (lower_expr.c) ----------------------------------------------------
 * A place is an object that can be read, written or have its address taken
 * (sema S28): a whole local or global variable (read with LE_LOCAL /
 * LE_GLOBAL, written with LS_SET_LOCAL / LS_SET_GLOBAL, so a scalar local
 * never has its address taken unless the program does), or memory at a pure
 * LT_PTR address (LE_LOAD / LS_STORE). */
typedef enum LPlaceKind { LPLACE_LOCAL, LPLACE_GLOBAL, LPLACE_MEM } LPlaceKind;

typedef struct LPlace {
    LPlaceKind kind;
    uint32_t id;               /* LLocalId / LGlobalId */
    LExpr *addr;               /* LPLACE_MEM: the address (pure, checks done) */
    const struct Type *type;   /* the object's UNQUALIFIED type */
    unsigned quals;            /* TQ_* of the object (a const local, a *const T
                                  pointee, an element of a volatile array...) */
    bool unaligned;            /* M5: the place lies inside an @packed record
                                  (lir.h "unaligned"): addr is a chain of
                                  LE_FIELD_ADDR / LE_ARRAY_ELEMS / LE_PTR_ADD over
                                  an aligned base that must never be spilled,
                                  passed or converted; loads and stores through
                                  it carry the unaligned flag */
} LPlace;

/* Lower the place expression e (sema PL_PLACE, or an rvalue array that is
 * indexed: copied into a temp). Appends the statements its address needs,
 * left to right (bases, then each index), with their checks: bounds checks
 * always, null checks of the pointers it goes through only when `access`
 * (the place will be loaded or stored; not for SARAH CONNOR or slicing).
 * Iterative over chains of dereferences and indexes. Returns false after an
 * ICE (then *out is a dummy local place). */
bool lower_place(Lowerer *L, const Expr *e, bool access, LPlace *out);
/* The address of a place (an LE_ADDR for a whole variable); its sty is
 * *Q T with the place's qualifiers. */
LExpr *lower_place_addr(Lowerer *L, const LPlace *pl);
LExpr *lower_place_load(Lowerer *L, const LPlace *pl);
void lower_place_store(Lowerer *L, const LPlace *pl, LExpr *value, Span span);
/* Make a place's address safe to use after statements that may write
 * memory or locals (a right-hand side, call arguments): an LPLACE_MEM
 * address that is not a temp or a constant address is evaluated into an
 * LT_PTR temp now. M5: an unaligned place keeps its address chain; its
 * aligned base pointer and its indexes are evaluated into temps instead and
 * the chain is rebuilt over them (lir.h "unaligned"). */
void lower_place_pin(Lowerer *L, LPlace *pl);
/* e evaluated into a temp unless reading it twice is the same as reading it
 * once (a constant, a temp, a constant address, a non-volatile local). */
LExpr *lower_stable(Lowerer *L, LExpr *e);
/* The zero value of sema type t (a constant; LE_ZERO for pointers and
 * aggregates). */
LExpr *lower_zero_of(Lowerer *L, const struct Type *t);
/* A global's initialiser (sema S36) as a constant LExpr tree of the
 * global's type, or NULL after an ICE. */
LExpr *lower_global_init(Lowerer *L, const Expr *init, const struct Type *gty);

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
/* M4: the same with the accumulator's sema type (required when acc is
 * LT_PTR or LT_AGG; pointer steps GET UP / GET DOWN are pointer
 * arithmetic). */
LTempId lower_chain_sty(Lowerer *L, const Expr *chain, LType acc, const struct Type *sty);

#endif
