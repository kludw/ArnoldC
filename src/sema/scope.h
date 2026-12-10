/* scope.h - symbols and scopes (§3.2 sema/scope.{c,h}). Owner: sema (M1).
 *
 * Two namespaces, as in 1.x (§4.4 "separate namespaces"):
 *
 *   FUNCTION namespace  one table per program (Sema.funcs): every
 *                       LISTEN TO ME VERY CAREFULLY method, collected before
 *                       any body is checked, so order does not matter.
 *                       IT'S SHOWTIME is not in it (it has no name).
 *   VALUE namespace     a chain of Scopes: module scope (empty in M1; globals
 *                       arrive in M3) -> function scope (params, and in the
 *                       default dialect the body's own declarations) ->
 *                       one block scope per then/else/while body (default
 *                       dialect; under --std=t1 every block of a function
 *                       uses the function scope).
 *
 * Lookup rules (M1):
 *   operand / assignment target / MARS target    value namespace, innermost
 *                                                scope outwards, stopping at
 *                                                the function scope (methods
 *                                                never see main's locals, §1.1)
 *   DO IT NOW f a b  (CALL_LEGACY callee)         FUNCTION namespace first;
 *                                                if absent: E0206 (with a note
 *                                                when a value named f exists)
 *   DO IT NOW f(a, b) (CALL_PAREN callee)        value namespace first
 *                                                (lexical: a local shadows a
 *                                                method) -> E0208 if a value is
 *                                                found (values are not callable
 *                                                until M3); else FUNCTION
 *                                                namespace; else E0206
 *
 * Symbols are arena-allocated and never freed; Scope maps are keyed by the
 * interned StrId (pointer identity).
 */
#ifndef ARNOLDC_SEMA_SCOPE_H
#define ARNOLDC_SEMA_SCOPE_H

#include <stdbool.h>
#include <stdint.h>

#include "front/ast.h"
#include "front/source.h"
#include "util/arena.h"
#include "util/intern.h"
#include "util/map.h"
#include "util/vec.h"

typedef enum SymbolKind {
    SYM_VAR,    /* HEY CHRISTMAS TREE x */
    SYM_PARAM,  /* I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x */
    SYM_FUNC    /* LISTEN TO ME VERY CAREFULLY f */
} SymbolKind;

typedef struct Symbol {
    SymbolKind kind;
    StrId name;
    Span decl_span;      /* the name word at its declaration (for notes:
                            "`x` first declared here") */
    uint32_t index;      /* VAR/PARAM: position in the owning FuncDecl.locals
                            (params 0..nparams-1, then VARs in source order)
                            == LIR LLocalId. FUNC: position of its Decl in
                            AstModule.decls. */
    uint32_t scope_id;   /* VAR/PARAM: Scope.id it was declared in; FUNC: 0 */
    Decl *owner;         /* VAR/PARAM: the enclosing function's Decl
                            (DECL_MAIN or DECL_FUNC). FUNC: its own DECL_FUNC. */
    const Stmt *decl_stmt; /* VAR: its STMT_DECL; NULL otherwise */
    const struct Type *type; /* [sema] VAR/PARAM: declared or inferred type (M2;
                            legacy declarations and parameters: int = i32);
                            FUNC: NULL until typed functions (M3) */
    bool used;           /* read at least once (unused warnings, M2+) */
    /* Added by sema (M1, additive): */
    uint32_t block_id;   /* VAR/PARAM: the lexical block (function body,
                            then, else or while body) of its declaration,
                            numbered per program from 1 whatever the dialect
                            (Block.scope_id is the dialect-dependent one). */
    bool read_outside_block; /* VAR: read somewhere outside the lexical block
                            that declares it, so some path may read it before
                            any assignment (possible only under --std=t1's
                            function-wide scoping: "use after block"). Such a
                            read must see 0: C locals are zero-initialised
                            (lir.h), which is what t1 does until the jar
                            goldens say otherwise (§1.1 scoping row). */
} Symbol;

/* Convenience for SYM_FUNC. */
static inline uint32_t symbol_arity(const Symbol *s) { return (uint32_t)vec_len(s->owner->func.params); }
static inline bool symbol_returns_value(const Symbol *s) { return s->owner->func.returns_value; }

typedef enum ScopeKind {
    SCOPE_MODULE,   /* id 0 */
    SCOPE_FUNC,     /* a function's parameters and body */
    SCOPE_BLOCK     /* then / else / while body (default dialect) */
} ScopeKind;

typedef struct Scope {
    ScopeKind kind;
    uint32_t id;           /* unique within the program; module scope = 0,
                              others >= 1 in creation order (Block.scope_id) */
    struct Scope *parent;  /* NULL for the module scope */
    Map names;             /* StrId -> Symbol* (value namespace only) */
} Scope;

/* scope.c */
Scope *scope_new(Arena *a, ScopeKind kind, Scope *parent, uint32_t id);
/* Look up in this scope only. */
Symbol *scope_lookup_local(const Scope *s, StrId name);
/* Innermost-first lookup up to and including the nearest SCOPE_FUNC (never
 * the module scope's values in M1, never another function's locals). */
Symbol *scope_lookup_value(const Scope *s, StrId name);
/* Insert; returns the previous symbol with that name in this scope (the
 * caller reports E0201) or NULL. */
Symbol *scope_insert(Scope *s, Symbol *sym);

#endif
