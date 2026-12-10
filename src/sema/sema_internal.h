/* sema_internal.h - state and helpers shared by the sema passes (private to
 * src/sema/; the public contract is sema.h).
 *
 *   resolve.c      pass 1: collect methods + main (order-independent)
 *   check_stmt.c   pass 2: function scopes, declarations, statements
 *   check_expr.c   typed expressions (M2): synthesis, untyped constants,
 *                  implicit conversions (EXPR_CONV), casts, @min/@max,
 *                  legacy literals (W0005 / t1 truncation), chains, calls
 *   consteval.c    constant folding of typed trees (Expr.cv) and W0311;
 *                  exact sign-magnitude arithmetic
 *   flow.c         pass 3 (legacy subset): implicit `return 1` + W0502;
 *                  pass 4 (--std=t1): the 1.x class-load verdict (W0506)
 *   sema.c         sema_check: drives the passes
 *
 * EXPRESSION CHECKING PROTOCOL (check_expr.c)
 *   1. sema_expr(s, e) synthesises e's type bottom-up. The result may be a
 *      pseudo type: TY_UNTYPED_INT / TY_UNTYPED_BOOL when every operand is
 *      an untyped constant (the tree is "pending"), TY_UNTYPED_STR for a
 *      string literal, TY_POISON after an error (silently accepted by every
 *      later check, so one cause gives one error).
 *   2. The statement then gives the value a destination:
 *        sema_coerce(s, &e, &target)   implicit conversion to a typed target
 *                                      (E0302), materialising a pending
 *                                      tree AT the target type (E0310 per
 *                                      out-of-range literal);
 *        sema_to_bool(s, &e, ...)      condition / logical operand (C
 *                                      truthiness; E0306 / E0303);
 *        sema_default(s, &e, wide)     no target: untyped -> int (prints:
 *                                      i64 / u64 for constants too wide).
 *      Each may replace *e by an EXPR_CONV wrapper (sema.h S3).
 *   3. sema_fold(s, e) (consteval.c) on every statement-level root: fills
 *      Expr.cv bottom-up and reports W0311 at most once per root.
 */
#ifndef ARNOLDC_SEMA_SEMA_INTERNAL_H
#define ARNOLDC_SEMA_SEMA_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler.h"
#include "front/ast.h"
#include "sema/conv.h"
#include "sema/scope.h"
#include "sema/sema.h"
#include "sema/types.h"
#include "util/map.h"

typedef struct Sema {
    Compiler *c;
    AstModule *m;
    Dialect d;
    const TypeTable *tt;
    /* frequently used singletons */
    const Type *t_int;      /* i32 */
    const Type *t_bool;
    const Type *t_poison;
    const Type *t_uint;     /* untyped integer constant */
    const Type *t_ubool;    /* untyped boolean constant */
    const Type *t_ustr;     /* string literal */
    Scope *module_scope;    /* id 0, no values in M1/M2 */
    Map funcs;              /* FUNCTION namespace: StrId -> Symbol* (SYM_FUNC) */
    uint32_t next_scope_id; /* next Scope.id (>= 1) */
    uint32_t next_block_id; /* next lexical block id (>= 1), Symbol.block_id */
    /* current function (pass 2) */
    Decl *fn;
    Scope *fn_scope;
    Scope *scope;           /* innermost scope */
    uint32_t *blocks;       /* vec: lexical block ids enclosing the statement
                               being checked, outermost first */
    /* literal context flags (check_expr.c) */
    bool paren_arg;         /* checking a CALL_PAREN argument: exempt from W0005 */
    bool legacy_atoms;      /* checking CALL_LEGACY atoms: every decimal literal is
                               a legacy literal even if the parser did not mark it */
    /* --std=t1 and the parser reported no error: sema reports E0109 for any
     * M2-only form that reached it (defensive; the parser owns E0109). */
    bool t1_guard;
} Sema;

/* Display name of a function in legacy messages: the method name, or
 * "IT'S SHOWTIME" for main. */
const char *sema_func_name(const Decl *d);
static inline bool sema_stop(const Sema *s) { return diag_should_stop(&s->c->diag); }

/* resolve.c */
void sema_collect(Sema *s);
Symbol *sema_lookup_func(const Sema *s, StrId name);

/* check_stmt.c */
void sema_check_func(Sema *s, Decl *d);
/* Is the lexical block `block_id` one of those enclosing the current
 * statement? */
bool sema_block_is_open(const Sema *s, uint32_t block_id);

/* ---- check_expr.c ------------------------------------------------------------- */

/* Where a value goes (messages of E0302; the target's label and note). */
typedef enum TargetKind {
    TGT_ASSIGN,   /* GET TO THE CHOPPER x HERE IS MY INVITATION e, compound, chain */
    TGT_INIT,     /* HEY CHRISTMAS TREE x: T YOU SET US UP e */
    TGT_ARG,      /* DO IT NOW f a b / f(a, b): parameters are `int` */
    TGT_RETURN,   /* I'LL BE BACK e: legacy methods return `int` */
    TGT_RESULT    /* GET YOUR ASS TO MARS x: the call's result goes into x */
} TargetKind;

typedef struct Target {
    TargetKind kind;
    const Type *type;       /* concrete (or poison) */
    Span span;              /* labelled "this is `T`" (none: no label) */
    const Symbol *sym;      /* "`x` declared here" note (NULL: none) */
    const char *fname;      /* TGT_ARG / TGT_RETURN / TGT_RESULT: the method */
} Target;

/* Synthesise e's type (step 1 above); sets and returns e->type. */
const Type *sema_expr(Sema *s, Expr *e);
/* Convert the synthesised *pe to t->type (step 2). */
void sema_coerce(Sema *s, Expr **pe, const Target *t);
/* Convert the synthesised *pe to bool by C truthiness. `cond`: a statement or
 * ternary condition (E0306) rather than a logical operand (E0303); `what`
 * names the construct in messages ("`STICK AROUND`"). */
void sema_to_bool(Sema *s, Expr **pe, bool cond, const char *what);
/* Synthesise and convert a condition (sema_expr + sema_to_bool + fold). */
void sema_condition(Sema *s, Expr **pe, const char *what);
/* Give an untyped *pe its default type: int; with `wide` (print arguments,
 * cast operands' fallback) i64 or u64 when a literal does not fit int. */
void sema_default(Sema *s, Expr **pe, bool wide);
/* Resolve a type expression (E0305); NULL if unknown (TypeExpr.type too). */
const Type *sema_type_expr(Sema *s, TypeExpr *te);
/* Resolve an EXPR_NAME in the value namespace; E0202 if absent. `read`:
 * marks the symbol used (and read_outside_block when appropriate). Sets
 * e->sym and e->type (poison when unresolved). */
Symbol *sema_resolve_value(Sema *s, Expr *e, bool read);
/* A legacy chain into a target of type T (sema.h S7). */
void sema_check_chain(Sema *s, Expr *chain, const Target *acc);
/* STMT_CALL: callee lookup (E0206 / E0208), arity (E0207), args (int), MARS
 * target (E0202, E0301, E0302); read-int target. */
void sema_check_call_stmt(Sema *s, Stmt *st);
/* The source text of a span ("?" when unavailable), for messages. */
const char *sema_span_text(Sema *s, Span sp);

/* ---- consteval.c ---------------------------------------------------------------- */

/* An exact integer: sign and magnitude, `huge` when the magnitude does not fit
 * 64 bits (then mag/neg are meaningless). Every value of every M2 type, and
 * every written literal, is representable. */
typedef struct Exact {
    uint64_t mag;
    bool neg;
    bool huge;
} Exact;

Exact exact_of_bits(const Type *t, uint64_t bits); /* ExprConst.bits at t -> value */
Exact exact_of_const(IntConst v);
Exact exact_add(Exact a, Exact b);
Exact exact_sub(Exact a, Exact b);
Exact exact_mul(Exact a, Exact b);
Exact exact_neg(Exact a);
Exact exact_div(Exact a, Exact b); /* truncating; b != 0 */
Exact exact_mod(Exact a, Exact b); /* sign of a; b != 0 */
Exact exact_shl(Exact a, uint64_t n);
int exact_cmp(Exact a, Exact b);   /* -1 / 0 / 1 (huge compares by sign as +-inf) */
bool exact_fits(Exact v, const Type *t);
/* Decimal text ("-5", "300", "a value beyond 64 bits"), arena-allocated. */
const char *exact_str(Arena *a, Exact v);
/* Decimal text of ExprConst bits at type t. */
const char *bits_str(Arena *a, const Type *t, uint64_t bits);

/* Fold the typed tree `e` (every node concrete or poison): set Expr.cv on
 * every node whose value is known and which cannot panic, report W0311 for
 * the first operation that visibly wraps (at most once per call). Legacy
 * chains are not folded across steps (their operands are). */
void sema_fold(Sema *s, Expr *e);
/* W0311 for a shift by a known count outside [0, width) of `shifted` whose
 * shifted value is not known (compound `x <<= 9`; sema_fold covers the
 * operators and chain steps inside an expression). `what` quotes it. */
void sema_check_shift_count(Sema *s, Span span, const char *what, BinOp op, const Type *shifted, const Expr *count);
/* The value of one operation on known operands, exactly as the generated
 * code computes it (wrapping at the operand type, masked shift counts,
 * truncating division); returns false when it cannot be folded (division by
 * zero). *wraps is set when the exact mathematical result differs. Exposed
 * for test_conv.c. `lt` is the operands' type (the left one for shifts),
 * `rt` the right operand's type, `res` the result type. */
bool fold_binary(BinOp op, const Type *lt, uint64_t a, const Type *rt, uint64_t b, const Type *res, uint64_t *out,
                 bool *wraps, Exact *exact);
bool fold_unary(UnaryOp op, const Type *t, uint64_t a, uint64_t *out, bool *wraps, Exact *exact);
/* C conversion of bits at `from` to `to` (cast / EXPR_CONV semantics). */
uint64_t fold_conv(const Type *from, uint64_t bits, const Type *to);

/* ---- flow.c --------------------------------------------------------------------- */
bool sema_block_terminates(const Block *b);
void sema_flow_func(Sema *s, Decl *d);
/* --std=t1, after every body checked without errors: replay 1.x's code
 * generation and the JVM verifier; on a predicted class-load failure set
 * m->load_failure and report W0506. */
void sema_legacy_verify(Sema *s);

#endif
