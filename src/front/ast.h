/* ast.h - tagged-union AST (§3.2), arena-allocated, every node with a Span.
 *
 * Designed for the WHOLE legacy language (1.x) so later milestones extend
 * rather than rewrite it (types, new statements and Pratt expressions arrive
 * from M2). The M1 parser (parse.c + parse_legacy.c, see parse.h) produces
 * every node kind below except EXPR_UNARY, EXPR_BINARY, ASSIGN_ONE_LINE,
 * ASSIGN_COMPOUND, PRINT_NO_NEWLINE, PRINT_STDERR and TypeExpr (all M2+:
 * E0199 in M1).
 *
 * Legacy shape -> node:
 *   IT'S SHOWTIME ... YOU HAVE BEEN TERMINATED          DECL_MAIN (FuncDecl)
 *   LISTEN TO ME VERY CAREFULLY f / I NEED YOUR ... x /
 *     GIVE THESE PEOPLE AIR / ... / HASTA LA VISTA, BABY   DECL_FUNC (FuncDecl)
 *   HEY CHRISTMAS TREE x / YOU SET US UP 5              STMT_DECL (init = atom)
 *   HEY CHRISTMAS TREE x        (default dialect only)  STMT_DECL, init == NULL (zero)
 *   GET TO THE CHOPPER x / HERE IS MY INVITATION a /
 *     GET UP b / ... / ENOUGH TALK                       STMT_ASSIGN, form ASSIGN_CHAIN,
 *                                                         target = EXPR_NAME,
 *                                                         value = EXPR_CHAIN
 *   TALK TO THE HAND "s" | atom                         STMT_PRINT (PRINT_LINE, 1 arg)
 *   BECAUSE I'M GOING TO SAY PLEASE c / [BULLSHIT] /
 *     YOU HAVE NO RESPECT FOR LOGIC                      STMT_IF (cond = atom)
 *   STICK AROUND c / ... / CHILL                        STMT_WHILE (cond = atom)
 *   [GET YOUR ASS TO MARS r /] DO IT NOW f a b          STMT_CALL, call = EXPR_CALL (CALL_LEGACY)
 *   [GET YOUR ASS TO MARS r /] DO IT NOW f(a, b)        STMT_CALL, call = EXPR_CALL (CALL_PAREN;
 *                                                         default dialect only, atom args)
 *   [GET YOUR ASS TO MARS r /] DO IT NOW /
 *     I WANT TO ASK YOU ... IMMEDIATELY                   STMT_CALL, call = EXPR_READ_INT
 *   I'LL BE BACK [atom]                                 STMT_RETURN
 *   atoms: 42, -7, x, @NO PROBLEMO, @I LIED              EXPR_INT, EXPR_NAME, EXPR_BOOL
 *
 * Spans: every Ident carries the span of its name word; every Expr its own
 * text (an EXPR_INT `-7` includes the '-'); ChainStep has op_span (the
 * phrase) and span (the whole step line); Stmt.span is the statement's first
 * line. Re-split identifiers (lex_resplit) get the span of their word.
 *
 * ANNOTATIONS. Fields marked [sema] are NULL/0/false after parsing and are
 * filled by sema_check (sema/sema.h documents the exact guarantees). The
 * only parser-filled value field that sema rewrites is int_lit.value
 * (16-bit truncation under --std=t1). Lowering reads annotations only.
 */
#ifndef ARNOLDC_FRONT_AST_H
#define ARNOLDC_FRONT_AST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "front/lexer.h"
#include "front/source.h"
#include "util/arena.h"
#include "util/intern.h"
#include "util/strbuf.h"

struct Type;   /* sema/types.h (M2+; always NULL in M1: everything is `int`) */
struct Symbol; /* sema/scope.h */
struct Diagnostic; /* diag/diag.h */

typedef struct Expr Expr;
typedef struct Stmt Stmt;
typedef struct Decl Decl;
typedef struct TypeExpr TypeExpr;

typedef struct Ident {
    StrId name;
    Span span;
} Ident;

/* ---- operators ------------------------------------------------------------ */

typedef enum BinOp {
    BIN_NONE = 0,
    /* legacy */
    BIN_ADD,    /* GET UP */
    BIN_SUB,    /* GET DOWN */
    BIN_MUL,    /* YOU'RE FIRED */
    BIN_DIV,    /* HE HAD TO SPLIT */
    BIN_MOD,    /* I LET HIM GO */
    BIN_EQ,     /* YOU ARE NOT YOU YOU ARE ME */
    BIN_GT,     /* LET OFF SOME STEAM BENNET */
    BIN_LAND,   /* KNOCK KNOCK (short-circuit) */
    BIN_LOR,    /* CONSIDER THAT A DIVORCE (short-circuit) */
    /* 2.0 (M2) */
    BIN_NE, BIN_LT, BIN_LE, BIN_GE,
    BIN_BITAND, BIN_BITOR, BIN_BITXOR, BIN_SHL, BIN_SHR,
    BIN_COUNT_
} BinOp;

typedef enum UnaryOp {
    UN_NONE = 0,
    UN_NEG,     /* GET DOWN x / -x (M2) */
    UN_NOT,     /* NOT TO BE / ! (M2) */
    UN_BITNOT,  /* TONIGHT HELL FREEZES OVER / ~ (M2) */
    UN_ADDR,    /* SARAH CONNOR / & (M4) */
    UN_DEREF,   /* OPEN YOUR MIND / * (M4) */
    UN_COUNT_
} UnaryOp;

/* Operator role of a token: BIN_NONE if it is not a binary operator phrase
 * or symbol. Implemented in ast.c. */
BinOp binop_from_token(TokenKind k);
const char *binop_name(BinOp op);     /* "add", "sub", ... (dumps) */
const char *binop_c_symbol(BinOp op); /* "+", "==", "&&", ... */
const char *unop_name(UnaryOp op);

/* ---- type expressions (M2+; legacy code never writes types) ---------------- */

typedef enum TypeExprKind {
    TYPEX_NAME        /* i32, int, MyStruct (more kinds from M2/M4) */
} TypeExprKind;

struct TypeExpr {
    TypeExprKind kind;
    Span span;
    union {
        Ident name;
    };
};

/* ---- expressions ---------------------------------------------------------- */

typedef enum ExprKind {
    EXPR_ERROR,     /* placeholder after a reported error */
    EXPR_INT,       /* int_lit */
    EXPR_BOOL,      /* bool_lit: @NO PROBLEMO / @I LIED */
    EXPR_STRING,    /* str_lit */
    EXPR_NAME,      /* name: variable reference (or callee) */
    EXPR_UNARY,     /* unary (M2+) */
    EXPR_BINARY,    /* binary (one-line expressions, M2+) */
    EXPR_CHAIN,     /* chain: legacy GET TO THE CHOPPER chain (assignment RHS only) */
    EXPR_CALL,      /* call */
    EXPR_READ_INT   /* legacy read-int (no payload) */
} ExprKind;

typedef enum CallForm {
    CALL_LEGACY,    /* DO IT NOW f a b   - space-separated atoms, function namespace first */
    CALL_PAREN      /* f(a, b)           - ordinary lexical lookup (M1 statement form, M3 expr) */
} CallForm;

/* One step of a legacy chain: `GET UP b` on its own line. */
typedef struct ChainStep {
    BinOp op;
    Span op_span;     /* the phrase */
    Expr *operand;
    Span span;        /* whole line */
} ChainStep;

struct Expr {
    ExprKind kind;
    Span span;
    struct Type *type; /* [sema] M2+; NULL in M1 (every value is the legacy i32 `int`) */
    struct Symbol *sym;/* [sema] EXPR_NAME only: the resolved symbol. SYM_VAR/SYM_PARAM
                          for operands, assignment and MARS targets; SYM_FUNC for
                          the callee of an EXPR_CALL. NULL elsewhere. */
    union {
        struct {
            uint64_t magnitude; /* absolute value as written */
            bool negative;      /* '-' folded into the literal (legacy `-7`, §4.1) */
            int64_t value;      /* effective value. Parser: the signed value
                                   (-magnitude if negative); the parser has already
                                   rejected anything outside [-2147483648, 2147483647]
                                   (E0008). [sema] under --std=t1 rewrites it to the
                                   1.x SIPUSH value (int16_t)(value & 0xFFFF), except
                                   for -2147483648 (§1.1). Lowering emits exactly this. */
        } int_lit;
        struct {
            bool value;
        } bool_lit;
        struct {
            StrId bytes;        /* decoded bytes (interned) */
            size_t len;         /* == intern_len(bytes) */
        } str_lit;
        Ident name;
        struct {
            UnaryOp op;
            Span op_span;
            Expr *operand;
        } unary;
        struct {
            BinOp op;
            Span op_span;
            Expr *lhs;
            Expr *rhs;
        } binary;
        struct {
            Expr *init;         /* HERE IS MY INVITATION operand */
            ChainStep *steps;   /* vec, folded strictly top to bottom */
        } chain;
        struct {
            CallForm form;
            Expr *callee;       /* EXPR_NAME (always, in M1); callee->span = name word,
                                   callee->sym = [sema] SYM_FUNC */
            Expr **args;        /* vec of atoms (EXPR_INT / EXPR_NAME / EXPR_BOOL), in
                                   source order; may be empty */
            bool resplit;       /* CALL_LEGACY: some phrase in the callee/atom list was
                                   re-split into identifiers (W0001 already reported) */
            struct Diagnostic *resplit_diag; /* that W0001 (one per call; NULL if it
                                   was suppressed). Sema adds its help and the
                                   `f(a, b)` fix-it once it knows the paren form
                                   would compile (no value named f in scope). */
            Span args_span;     /* CALL_PAREN: `(` through `)`; CALL_LEGACY: first atom
                                   through last (empty span right after the callee
                                   when there are none) - for fix-its and arity labels */
        } call;
    };
};

/* ---- statements ----------------------------------------------------------- */

typedef struct Block {
    Stmt **stmts;     /* vec */
    Span span;        /* from the opener line to the closer (inclusive) */
    uint32_t scope_id;/* [sema] id of the Scope its declarations live in (>= 1).
                         Default dialect: a fresh scope per block (function body,
                         then-branch, else-branch, while body). --std=t1: every
                         block of a function shares the function body's scope. */
} Block;

typedef enum StmtKind {
    STMT_ERROR,       /* placeholder after a reported error */
    STMT_DECL,        /* decl */
    STMT_ASSIGN,      /* assign */
    STMT_PRINT,       /* print */
    STMT_IF,          /* if_ */
    STMT_WHILE,       /* while_ */
    STMT_CALL,        /* call */
    STMT_RETURN       /* ret */
} StmtKind;

typedef enum AssignForm {
    ASSIGN_CHAIN,     /* legacy multi-line chain; value is EXPR_CHAIN */
    ASSIGN_ONE_LINE,  /* GET TO THE CHOPPER x HERE IS MY INVITATION expr (M2) */
    ASSIGN_COMPOUND   /* GET TO THE CHOPPER x GET UP expr (M2); op set */
} AssignForm;

typedef enum PrintKind {
    PRINT_LINE,       /* TALK TO THE HAND */
    PRINT_NO_NEWLINE, /* WHISPER TO THE HAND (M2) */
    PRINT_STDERR      /* DILLON! YOU SON OF A BITCH (M2) */
} PrintKind;

struct Stmt {
    StmtKind kind;
    Span span;        /* the statement's first line (the keyword phrase through EOL) */
    union {
        struct {
            Ident name;
            TypeExpr *type;     /* NULL: legacy/inferred */
            Expr *init;         /* atom; NULL: no YOU SET US UP line, zero-initialised
                                   (default dialect only; E0109 under --std=t1) */
            Span init_span;     /* the YOU SET US UP phrase (none when init == NULL) */
            bool init_next_line;/* legacy two-line form (always true in M1) */
            struct Symbol *sym; /* [sema] the SYM_VAR this declares */
        } decl;
        struct {
            AssignForm form;
            Expr *target;       /* EXPR_NAME in legacy code (sym: [sema] VAR/PARAM) */
            BinOp op;           /* ASSIGN_COMPOUND only */
            Expr *value;        /* ASSIGN_CHAIN: EXPR_CHAIN */
            Span end_span;      /* ENOUGH TALK (chain form) */
        } assign;
        struct {
            PrintKind kind;
            Expr **args;        /* vec; exactly one in legacy code */
        } print;
        struct {
            Expr *cond;
            Block then_block;
            bool has_else;
            Span else_span;     /* BULLSHIT */
            Block else_block;
            Span end_span;      /* YOU HAVE NO RESPECT FOR LOGIC */
        } if_;
        struct {
            Expr *cond;
            Block body;
            Span end_span;      /* CHILL */
        } while_;
        struct {
            Expr *target;       /* GET YOUR ASS TO MARS target (EXPR_NAME, sym: [sema]
                                   VAR/PARAM), NULL if absent. A read-int without a
                                   target reads and discards (1.x rejected it). */
            Span mars_span;     /* GET YOUR ASS TO MARS phrase (none if absent) */
            Expr *call;         /* EXPR_CALL or EXPR_READ_INT (span: the
                                   I WANT TO ASK YOU ... IMMEDIATELY phrase) */
        } call;
        struct {
            Expr *value;        /* atom; NULL: bare I'LL BE BACK */
        } ret;
    };
};

/* ---- declarations --------------------------------------------------------- */

typedef struct Param {
    Ident name;
    TypeExpr *type;   /* NULL: untyped legacy parameter (int) */
    Span span;        /* the I NEED YOUR CLOTHES ... line */
    struct Symbol *sym; /* [sema] the SYM_PARAM */
} Param;

typedef struct FuncDecl {
    Ident name;           /* DECL_MAIN: name.name == NULL, span = IT'S SHOWTIME */
    Param *params;        /* vec */
    bool returns_value;   /* GIVE THESE PEOPLE AIR present */
    Span returns_span;
    TypeExpr *ret_type;   /* NULL: legacy (int when returns_value) */
    bool legacy_header;   /* multi-line legacy header (implicit `return 1` rule) */
    Block body;
    Span open_span;       /* IT'S SHOWTIME / LISTEN TO ME VERY CAREFULLY */
    Span close_span;      /* YOU HAVE BEEN TERMINATED / HASTA LA VISTA, BABY
                             (none if the block was never closed) */
    /* [sema] */
    struct Symbol *sym;   /* SYM_FUNC (DECL_FUNC); NULL for DECL_MAIN */
    struct Symbol **locals; /* vec: every value symbol of this function, params
                             first (in order), then every SYM_VAR in source order
                             of its declaration. locals[i]->index == i, which is
                             also the LIR LLocalId (lir.h). */
    bool implicit_return; /* legacy quirk: returns_value and the end of the body
                             is reachable, so it returns 1 there like the JVM's
                             ICONST_1/IRETURN (W0502 reported) */
} FuncDecl;

typedef enum DeclKind {
    DECL_MAIN,            /* func (IT'S SHOWTIME) */
    DECL_FUNC             /* func (LISTEN TO ME VERY CAREFULLY) */
} DeclKind;

struct Decl {
    DeclKind kind;
    Span span;
    union {
        FuncDecl func;
    };
};

typedef struct AstModule {
    const SourceFile *src;
    Decl **decls;         /* vec, in source order */
    Decl *main;           /* [sema] the (single) DECL_MAIN, NULL if none (W0504) */
    Decl *legacy_entry;   /* [sema] no DECL_MAIN, but a void DECL_FUNC named `main`:
                             the entry point, called with 0 for each parameter
                             (1.x gave every method named main the JVM
                             signature main(String[]), so `java X` ran it; W0505) */
    const char *load_failure; /* [sema] --std=t1 only: the 1.x JVM could not load
                             or start this program (a stack-map frame the
                             verifier rejects, no main method, ...): the
                             executable prints this reason and exits 1 before
                             running anything (W0506). NULL otherwise. */
    Span load_failure_span;
} AstModule;

/* ---- constructors (zeroed, arena-allocated) -------------------------------- */

static inline Expr *ast_new_expr(Arena *a, ExprKind kind, Span span) {
    Expr *e = ARENA_NEW(a, Expr);
    e->kind = kind;
    e->span = span;
    return e;
}
static inline Stmt *ast_new_stmt(Arena *a, StmtKind kind, Span span) {
    Stmt *s = ARENA_NEW(a, Stmt);
    s->kind = kind;
    s->span = span;
    return s;
}
static inline Decl *ast_new_decl(Arena *a, DeclKind kind, Span span) {
    Decl *d = ARENA_NEW(a, Decl);
    d->kind = kind;
    d->span = span;
    return d;
}

/* --emit=ast: deterministic S-expression dump (ast_dump.c), e.g.
 *     (module "hello.arnoldc"
 *       (main @1:1
 *         (print @2:1 (string "hello world"))))
 * One node per line, two-space indentation, "@line:col" of the node's span
 * start, strings escaped with ESC_SHOW. */
void ast_dump(const AstModule *m, StrBuf *out);

#endif
