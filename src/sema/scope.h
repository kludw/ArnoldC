/* scope.h - symbols and scopes (§3.2 sema/scope.{c,h}). Owner: sema (M1).
 *
 * Two namespaces, as in 1.x (§4.4 "separate namespaces"):
 *
 *   FUNCTION namespace  one table per program (Sema.funcs): every
 *                       LISTEN TO ME VERY CAREFULLY method, collected before
 *                       any body is checked, so order does not matter.
 *                       IT'S SHOWTIME is not in it (it has no name).
 *   VALUE namespace     a chain of Scopes: module scope (empty in M1/M2; M3:
 *                       every top-level HEY CHRISTMAS TREE (SYM_GLOBAL) and
 *                       IT CAN'T BE BARGAINED WITH (SYM_CONST), entered by the collection
 *                       pass BEFORE any body or initialiser is checked, so
 *                       top-level names are order-independent) -> function
 *                       scope (params, and in the
 *                       default dialect the body's own declarations) ->
 *                       one block scope per then/else/while body (default
 *                       dialect; under --std=t1 every block of a function
 *                       uses the function scope). M3 adds block scopes for
 *                       counting-loop bodies (inside a loop scope holding
 *                       the loop variable), do-while bodies and case bodies;
 *                       a local IT CAN'T BE BARGAINED WITH is a SYM_CONST in its block.
 *
 * Lookup rules (M1):
 *   operand / assignment target / MARS target    value namespace, innermost
 *                                                scope outwards through the
 *                                                function scope, then (M3)
 *                                                the MODULE scope (globals and
 *                                                constants); never another
 *                                                function's locals (methods
 *                                                never see main's locals, §1.1).
 *                                                A local may shadow a global
 *                                                or constant silently (C rule;
 *                                                W0209 is only for blocks of
 *                                                the same function)
 *   DO IT NOW f a b  (CALL_LEGACY callee)         FUNCTION namespace first;
 *                                                if absent: E0206 (with a note
 *                                                when a value named f exists)
 *   DO IT NOW f(a, b) (CALL_PAREN callee)        value namespace first
 *                                                (lexical: a local shadows a
 *                                                method) -> E0208 if a value is
 *                                                found (values are not callable
 *                                                until function values, M5);
 *                                                else FUNCTION namespace; else
 *                                                E0206. M3: the same lookup for
 *                                                f(a, b) inside expressions.
 *
 * M5 TYPE NAMES (decision (b)). Records, enums and typedefs are top-level
 * only and get a SYM_TYPE in the MODULE scope (Scope.names of the module
 * scope, entered by the collection pass before anything is checked), so
 * they share ONE top-level namespace with globals and constants (and, for
 * clashes, with functions): a type named like another type, a function, a
 * global or a constant is E0214 (note at the first declaration); a type
 * named after a builtin type (i8 ... usize, int, bool, f32, f64, void, str)
 * or `fn` is E0220. A local, parameter or loop variable named like a
 * SYM_TYPE is E0217, so inside a function a name that resolves to a
 * SYM_TYPE is always the type: `T{...}`, `T.MEMBER` and `PUMPING IRON(T)`
 * are never ambiguous.
 *   type position (TYPEX_NAME)   builtin names first (type_lookup: they are
 *                                reserved), then the module scope's SYM_TYPE
 *                                (E0305 when neither; a value there is E0305
 *                                with a note "`x` is a variable")
 *   operand (EXPR_NAME)          value namespace as before; a SYM_TYPE found
 *                                there is E0219 (a type is not a value)
 *                                except as the base of `T.MEMBER` (enum
 *                                members) and in `T{...}` (brace.type)
 *   function name as a value     (M5 "functions are values") an EXPR_NAME
 *                                that finds no value falls back to the
 *                                FUNCTION namespace: a SYM_FUNC operand is a
 *                                fn value. Legacy call statements are
 *                                unchanged (function namespace first; a
 *                                local of fn type is called with the
 *                                parenthesised form only).
 *
 * M6 MODULES (sema/module.h). Every module has its OWN module scope
 * (AstModule.scope: its globals, constants, types and extern variables)
 * and its OWN function namespace (AstModule.funcs: its functions and extern
 * functions). Unqualified names see only the file's own module plus the
 * universe; `q.name` sees module q's top-level declarations (never its
 * `_private` ones, E0607). Function bodies' scope chains end at THEIR
 * module's scope. Kinds stay as in M5:
 *   extern function   SYM_FUNC whose owner->kind is DECL_EXTERN_FUNC (sig
 *                     set; callable, usable as a fn value; never lowered as
 *                     a body)
 *   extern variable   SYM_GLOBAL whose owner->kind is DECL_EXTERN_VAR (var =
 *                     &owner->var; a place, never in a const context)
 * Symbol.index of top-level symbols is PROGRAM-WIDE: the position of the
 * owner in AstProgram.funcs (SYM_FUNC of a DECL_MAIN / DECL_FUNC),
 * AstProgram.globals (SYM_GLOBAL / top-level SYM_CONST), AstProgram.types
 * (SYM_TYPE) or AstProgram.externs (SYM_FUNC / SYM_GLOBAL of an extern).
 * For a one-module program these are the module's own vecs, so the M0-M5
 * meaning is unchanged. Lowering derives LIR ids from it (lir.h "M6").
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
    SYM_VAR,    /* HEY CHRISTMAS TREE x (local; M3: also a TWO WEEKS loop variable;
                   M7: also a STAY HERE static (is_static) and the index /
                   element variables of a TWO WEEKS ... IN loop) */
    SYM_PARAM,  /* I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x */
    SYM_FUNC,   /* LISTEN TO ME VERY CAREFULLY f */
    /* M3 */
    SYM_GLOBAL, /* top-level HEY CHRISTMAS TREE g (module scope) */
    SYM_CONST,  /* IT CAN'T BE BARGAINED WITH K, top level (module scope) or local (block
                   scope). Never assignable (E0210), never in FuncDecl.locals,
                   never stored at run time: every use is folded (S17) */
    /* M5 */
    SYM_TYPE    /* a record (struct / union, opaque included), enum or typedef
                   name: module scope only. type = the nominal Type (typedef:
                   its target, transparent); owner = its Decl in
                   AstModule.types; index = its position there. Never a
                   value, never in FuncDecl.locals */
} SymbolKind;

typedef struct Symbol {
    SymbolKind kind;
    StrId name;
    Span decl_span;      /* the name word at its declaration (for notes:
                            "`x` first declared here") */
    uint32_t index;      /* M5: TYPE: position of its Decl in AstModule.types.
                            VAR/PARAM: position in the owning FuncDecl.locals
                            (params 0..nparams-1, then VARs in source order)
                            == LIR LLocalId. FUNC: position of its Decl in
                            AstModule.decls. M3: GLOBAL and top-level CONST:
                            position of its DECL_VAR in AstModule.globals
                            (== LGlobalId); local CONST: UINT32_MAX. */
    uint32_t scope_id;   /* VAR/PARAM/local CONST: Scope.id it was declared in;
                            FUNC, GLOBAL, top-level CONST: 0 (module) */
    Decl *owner;         /* VAR/PARAM/local CONST: the enclosing function's Decl
                            (DECL_MAIN or DECL_FUNC). FUNC: its own DECL_FUNC.
                            GLOBAL / top-level CONST: its own DECL_VAR. */
    const Stmt *decl_stmt; /* VAR and local CONST: its STMT_DECL (M3: for a
                            TWO WEEKS loop variable, the STMT_FOR); NULL
                            otherwise */
    const struct Type *type; /* [sema] VAR/PARAM: declared or inferred type (M2;
                            legacy declarations and parameters: int = i32).
                            M3: GLOBAL/CONST: declared or inferred type (never
                            untyped, never void); FUNC: NULL (use sig).
                            M4: a VAR / PARAM / GLOBAL type may be qualified at
                            the top level (`const T`, `volatile T`: sema.h
                            S26); a CONST type never is. M5: SYM_TYPE: the
                            declared type (NULL until resolved, poison after
                            an error such as E0314) */
    bool used;           /* read at least once (unused warnings, M2+) */
    /* Added by sema (M1, additive): */
    uint32_t block_id;   /* VAR/PARAM: the lexical block (function body,
                            then, else or while body) of its declaration,
                            numbered per program from 1 whatever the dialect
                            (Block.scope_id is the dialect-dependent one). */
    /* Added by sema (M3, additive): */
    const struct FuncSig *sig; /* FUNC: the resolved signature (sema/types.h),
                            set by the collection pass before any body is
                            checked; NULL for other kinds */
    const VarDecl *var;  /* VAR (a HEY CHRISTMAS TREE local), GLOBAL, CONST: the
                            declaration (for a CONST, var->init is the folded
                            initialiser: var->init->cv.known and
                            var->init->type == type); NULL for PARAM, FUNC and
                            a loop variable */
    bool read_outside_block; /* VAR: read somewhere outside the lexical block
                            that declares it, so some path may read it before
                            any assignment (possible only under --std=t1's
                            function-wide scoping: "use after block"). Such a
                            read must see 0: C locals are zero-initialised
                            (lir.h), which is what t1 does until the jar
                            goldens say otherwise (§1.1 scoping row). */
    /* Added by sema (M7, additive): */
    bool is_static;      /* VAR declared with STAY HERE (VarDecl.is_static): one
                            object for the whole run, initialised once before
                            main (sema.h S68); still in FuncDecl.locals with
                            index == LLocalId (LVar.is_static). For a for-in
                            variable decl_stmt is the STMT_FOR_IN and var NULL,
                            like a counting-loop variable. */
} Symbol;

/* Convenience for SYM_FUNC. symbol_returns_value is the M1/M2 notion (a
 * GIVE THESE PEOPLE AIR line); from M3 prefer sig->ret (`... AIR void` has
 * the line but returns nothing). */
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
 * another function's locals). M1/M2: never the module scope's values (there
 * were none). M3 (P2): continues into the SCOPE_MODULE (globals, constants)
 * after the function scope; scope.c implements it. */
Symbol *scope_lookup_value(const Scope *s, StrId name);
/* Insert; returns the previous symbol with that name in this scope (the
 * caller reports E0201) or NULL. */
Symbol *scope_insert(Scope *s, Symbol *sym);

#endif
