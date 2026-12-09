/* sema_internal.h - state and helpers shared by the sema passes (private to
 * src/sema/; the public contract is sema.h).
 *
 *   resolve.c      pass 1: collect methods + main (order-independent)
 *   check_stmt.c   pass 2: function scopes, declarations, statements
 *   check_expr.c   atoms, chains, literals (W0005 / t1 truncation), calls
 *   flow.c         pass 3 (legacy subset): implicit `return 1` + W0502;
 *                  pass 4 (--std=t1): the 1.x class-load verdict (W0506)
 *   sema.c         sema_check: drives the passes
 */
#ifndef ARNOLDC_SEMA_SEMA_INTERNAL_H
#define ARNOLDC_SEMA_SEMA_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler.h"
#include "front/ast.h"
#include "sema/scope.h"
#include "sema/sema.h"
#include "util/map.h"

typedef struct Sema {
    Compiler *c;
    AstModule *m;
    Dialect d;
    Scope *module_scope;    /* id 0, no values in M1 */
    Map funcs;              /* FUNCTION namespace: StrId -> Symbol* (SYM_FUNC) */
    uint32_t next_scope_id; /* next Scope.id (>= 1) */
    uint32_t next_block_id; /* next lexical block id (>= 1), Symbol.block_id */
    /* current function (pass 2) */
    Decl *fn;
    Scope *fn_scope;
    Scope *scope;           /* innermost scope */
    uint32_t *blocks;       /* vec: lexical block ids enclosing the statement
                               being checked, outermost first */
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

/* check_expr.c */
/* An operand (atom) in a value position: EXPR_INT (literal rules), EXPR_BOOL,
 * EXPR_NAME (resolved as a read: E0202), EXPR_ERROR (skipped). `paren_arg`:
 * a CALL_PAREN argument (exempt from W0005). Other kinds are walked. */
void sema_check_operand(Sema *s, Expr *e, bool paren_arg);
/* Resolve an EXPR_NAME in the value namespace; E0202 if absent. `read`:
 * marks the symbol used (and read_outside_block when appropriate). */
Symbol *sema_resolve_value(Sema *s, Expr *e, bool read);
/* Any value expression (chains included). */
void sema_check_value(Sema *s, Expr *e);
/* STMT_CALL: callee lookup (E0206 / E0208), arity (E0207), args, MARS
 * target (E0202) and E0301; read-int target. */
void sema_check_call_stmt(Sema *s, Stmt *st);

/* flow.c */
bool sema_block_terminates(const Block *b);
void sema_flow_func(Sema *s, Decl *d);
/* --std=t1, after every body checked without errors: replay 1.x's code
 * generation and the JVM verifier; on a predicted class-load failure set
 * m->load_failure and report W0506. */
void sema_legacy_verify(Sema *s);

#endif
