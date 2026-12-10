/* ast.h - tagged-union AST (§3.2), arena-allocated, every node with a Span.
 *
 * Designed for the WHOLE legacy language (1.x) so later milestones extend
 * rather than rewrite it. The M1 parser (parse.c + parse_legacy.c, see
 * parse.h) produces the legacy shapes listed below. M2 adds (parser:
 * parse_expr.c / parse_type.c, grammar in parse_expr.h): EXPR_UNARY,
 * EXPR_BINARY, EXPR_TERNARY, EXPR_CAST, EXPR_INTRINSIC, char/hex/binary
 * literals (IntLitForm), parenthesis bookkeeping (Expr.parens), TypeExpr,
 * ASSIGN_ONE_LINE / ASSIGN_COMPOUND / ASSIGN_INC / ASSIGN_DEC,
 * PRINT_NO_NEWLINE / PRINT_STDERR with several arguments, typed and
 * same-line declarations, and else-if (if_.is_else_if). EXPR_CONV is
 * created by sema only (implicit conversions made explicit).
 *
 * M2 shapes -> node:
 *   HEY CHRISTMAS TREE y: i64 YOU SET US UP e           STMT_DECL type, init (init_next_line false)
 *   HEY CHRISTMAS TREE y: i64                           STMT_DECL type, init NULL (zero)
 *   HEY CHRISTMAS TREE y YOU SET US UP e                STMT_DECL type NULL (inferred), init
 *   GET TO THE CHOPPER x HERE IS MY INVITATION e        STMT_ASSIGN ASSIGN_ONE_LINE, value = e
 *   GET TO THE CHOPPER x GET UP e   (or `x + e`)        STMT_ASSIGN ASSIGN_COMPOUND, op, op_span
 *   IT'S TURBO TIME x / HE'LL LIVE x                    STMT_ASSIGN ASSIGN_INC / ASSIGN_DEC,
 *                                                         value NULL, op BIN_ADD / BIN_SUB
 *   TALK TO THE HAND a, b, c                            STMT_PRINT PRINT_LINE, args a b c
 *   WHISPER TO THE HAND a, b                            STMT_PRINT PRINT_NO_NEWLINE
 *   DILLON! YOU SON OF A BITCH a, b                     STMT_PRINT PRINT_STDERR (newline)
 *   BECAUSE ... c1 / ... / BULLSHIT BECAUSE ... c2 /
 *     ... / BULLSHIT / ... / YOU HAVE NO RESPECT ...     STMT_IF c1; has_else; else_block holds
 *                                                         exactly one STMT_IF c2 with
 *                                                         is_else_if (which owns the final
 *                                                         BULLSHIT part); every if of the
 *                                                         chain has the same end_span
 *   SHUT UP text / // text                              no node (comments)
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

struct Type;   /* sema/types.h: hash-consed, compare by pointer */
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
    BIN_NE,     /* IT'S NOT A TUMOR / != */
    BIN_LT,     /* YOU HIT LIKE A VEGETARIAN / < */
    BIN_LE,     /* I'M AN OBSOLETE DESIGN / <= */
    BIN_GE,     /* I'M OLD NOT OBSOLETE / >= */
    BIN_BITAND, /* THEY WERE ALL BAD / & */
    BIN_BITOR,  /* COOL PARTY / | */
    BIN_BITXOR, /* ONLY THEIR MOTHER CAN TELL THEM APART / ^ */
    BIN_SHL,    /* WHAT A HOTHEAD / << */
    BIN_SHR,    /* EVERYBODY CHILL / >> */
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

/* Operator role of a token: BIN_NONE if it is not an infix operator phrase
 * or symbol (generated from front/operators.def; see front/operators.h for
 * precedence, prefix roles and the phrase/symbol spellings). ast.c. */
BinOp binop_from_token(TokenKind k);
const char *binop_name(BinOp op);     /* "add", "sub", ... (dumps) */
const char *binop_c_symbol(BinOp op); /* "+", "==", "&&", ... */
const char *unop_name(UnaryOp op);

/* ---- type expressions (M2+; legacy code never writes types) ---------------- */

typedef enum TypeExprKind {
    TYPEX_NAME        /* i8 ... usize, int, bool (M2), and the alias phrases;
                         user type names from M5; *T, [N]T, []T, fn from M4/M5 */
} TypeExprKind;

struct TypeExpr {
    TypeExprKind kind;
    Span span;          /* the name word, or the whole alias phrase */
    union {
        Ident name;     /* TYPEX_NAME: the name as written (`i64`, `int`), or for
                           an alias phrase the canonical name from its
                           keywords.def doc (`BIG MISTAKE` -> "i64"), with
                           name.span = the phrase */
    };
    TokenKind alias;    /* the KC_TYPE phrase token (TK_BIG_MISTAKE, ...), or
                           TK_NONE when spelled as a name */
    const struct Type *type; /* [sema] the resolved type; NULL if the name is
                           unknown (E0305 reported) */
};

/* ---- expressions ---------------------------------------------------------- */

typedef enum ExprKind {
    EXPR_ERROR,     /* placeholder after a reported error */
    EXPR_INT,       /* int_lit (decimal, hex, binary and char literals) */
    EXPR_BOOL,      /* bool_lit: @NO PROBLEMO / @I LIED */
    EXPR_STRING,    /* str_lit */
    EXPR_NAME,      /* name: variable reference (or callee) */
    EXPR_UNARY,     /* unary (M2+) */
    EXPR_BINARY,    /* binary (one-line expressions, M2+) */
    EXPR_CHAIN,     /* chain: legacy GET TO THE CHOPPER chain (assignment RHS only) */
    EXPR_CALL,      /* call */
    EXPR_READ_INT,  /* legacy read-int (no payload) */
    /* M2 */
    EXPR_TERNARY,   /* ternary: IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b */
    EXPR_CAST,      /* cast: I'M A COP YOU IDIOT(T, e) */
    EXPR_INTRINSIC, /* intrinsic: @min(T), @max(T) */
    EXPR_CONV       /* conv: [sema only] implicit conversion of conv.operand to
                       Expr.type (never produced by the parser) */
} ExprKind;

/* How an integer literal was written (dumps, messages, fmt). */
typedef enum IntLitForm {
    INTLIT_DEC,     /* 42, 1_000 */
    INTLIT_HEX,     /* 0xFF */
    INTLIT_BIN,     /* 0b1010 */
    INTLIT_CHAR     /* 'A' (typed u8, NOT an untyped constant, §4.1) */
} IntLitForm;

typedef enum IntrinsicKind {
    INTR_UNKNOWN,   /* E0009 reported by the parser */
    INTR_MIN,       /* @min(T): smallest value of integer type T (a constant of type T) */
    INTR_MAX        /* @max(T): largest value of integer type T */
} IntrinsicKind;

/* [sema] compile-time value of an expression. */
typedef struct ExprConst {
    bool known;     /* the value is known at compile time (every literal, every
                       @min/@max, and every operator/conversion whose operands
                       are known and which cannot panic); lowering may emit
                       lir_int(type, bits) instead of evaluating the tree */
    uint64_t bits;  /* the value AT Expr.type: two's complement, truncated to
                       the type's width, then sign-extended (signed types) or
                       zero-extended (unsigned, bool 0/1) to 64 bits */
} ExprConst;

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
    Span span;         /* the expression's own text WITHOUT surrounding parentheses */
    uint8_t parens;    /* M2: pairs of parentheses written directly around this
                          expression (`((a))` = 2, saturating at 255). The parser
                          uses it for E0402/E0405/W0406/E0408/W0407/W0411, which
                          only fire for UNparenthesised operands. */
    Span paren_span;   /* outermost `(` through `)` when parens > 0, else span_none() */
    const struct Type *type; /* [sema] the expression's type (sema.h S1): never
                          NULL and never untyped after a successful sema_check */
    ExprConst cv;      /* [sema] compile-time value, see ExprConst */
    struct Symbol *sym;/* [sema] EXPR_NAME only: the resolved symbol. SYM_VAR/SYM_PARAM
                          for operands, assignment and MARS targets; SYM_FUNC for
                          the callee of an EXPR_CALL. NULL elsewhere. */
    union {
        struct {
            uint64_t magnitude; /* absolute value as written (0..UINT64_MAX) */
            bool negative;      /* '-' folded into the literal: legacy `-7` atoms
                                   and, from M2, unary minus (`-`/`GET DOWN`)
                                   applied directly to an unparenthesised literal
                                   (§4.1), so `-2147483648` is one literal */
            IntLitForm form;    /* M2 */
            bool legacy;        /* M2: the literal is the WHOLE operand of a 1.x
                                   statement slot (two-line YOU SET US UP, chain
                                   init/step, single TALK TO THE HAND operand,
                                   if/while condition, I'LL BE BACK, legacy call
                                   atoms): W0005 / --std=t1 truncation apply to it
                                   (decision (d)); all other literals follow the
                                   M2 untyped-constant rules (E0310/W0311) */
            int64_t value;      /* legacy literals: the effective i32 value. Parser:
                                   -magnitude if negative; the parser has already
                                   rejected legacy literals outside [-2147483648,
                                   2147483647] (E0008). [sema] under --std=t1
                                   rewrites it to the 1.x SIPUSH value
                                   (int16_t)(value & 0xFFFF), except for
                                   -2147483648 (§1.1). Non-legacy literals: unused
                                   (0); use magnitude/negative, and after sema
                                   Expr.cv, which is authoritative for lowering. */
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
            UnaryOp op;         /* UN_NEG / UN_NOT / UN_BITNOT in M2 */
            Span op_span;       /* the phrase or symbol */
            Expr *operand;
        } unary;
        struct {
            BinOp op;
            Span op_span;       /* the phrase or symbol (panic column of / and %) */
            Expr *lhs;
            Expr *rhs;
        } binary;
        struct {
            Expr *cond;         /* Expr.span runs from IF IT BLEEDS to the end of else_ */
            Expr *then_;
            Expr *else_;        /* parsed at the lowest precedence: extends to the
                                   end of the enclosing expression (§4.4) */
            Span if_span;       /* IF IT BLEEDS */
            Span then_span;     /* WE CAN KILL IT */
            Span else_span;     /* BULLSHIT */
        } ternary;
        struct {
            TypeExpr *to;       /* Expr.span runs from I'M A COP YOU IDIOT to `)` */
            Expr *operand;
            Span kw_span;       /* I'M A COP YOU IDIOT */
        } cast;
        struct {
            IntrinsicKind which;
            StrId name;         /* "min" (without '@') */
            Span name_span;     /* `@min` */
            TypeExpr *type_arg; /* @min/@max: the type argument */
            Expr **args;        /* vec: value arguments (none for @min/@max) */
        } intrinsic;
        struct {
            Expr *operand;      /* converted to Expr.type: integer->integer is
                                   C modulo conversion, integer->bool is != 0,
                                   bool->integer is 0/1 (the same rules as an
                                   explicit cast); Expr.span = operand's span */
        } conv;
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
    ASSIGN_COMPOUND,  /* GET TO THE CHOPPER x GET UP expr (M2); op set (arithmetic,
                         bitwise or shift only: E0115 otherwise) */
    ASSIGN_INC,       /* IT'S TURBO TIME x (M2): op BIN_ADD, value NULL (+1) */
    ASSIGN_DEC        /* HE'LL LIVE x (M2): op BIN_SUB, value NULL (-1) */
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
            TypeExpr *type;     /* `: T` (M2); NULL: legacy/inferred (§4.2 inference:
                                   the init's type, untyped constants and @-literals
                                   infer `int`; no init and no type: `int`) */
            Expr *init;         /* NULL: no initialiser, zero-initialised (default
                                   dialect only; E0109 under --std=t1). Two-line form:
                                   an atom (t1) or any expression (default); same-line
                                   form (M2): any expression */
            Span init_span;     /* the YOU SET US UP phrase (none when init == NULL) */
            bool init_next_line;/* legacy two-line form; false for the same-line form */
            Span colon_span;    /* M2: the `:` before the type (none if untyped) */
            struct Symbol *sym; /* [sema] the SYM_VAR this declares */
        } decl;
        struct {
            AssignForm form;
            Expr *target;       /* EXPR_NAME in M2 (sym: [sema] VAR/PARAM); M4 adds
                                   deref/index/member lvalues */
            BinOp op;           /* ASSIGN_COMPOUND / ASSIGN_INC / ASSIGN_DEC */
            Span op_span;       /* M2: the compound operator, or the IT'S TURBO TIME /
                                   HE'LL LIVE phrase; HERE IS MY INVITATION for
                                   ASSIGN_ONE_LINE */
            Expr *value;        /* ASSIGN_CHAIN: EXPR_CHAIN; ONE_LINE / COMPOUND: the
                                   right-hand side; INC / DEC: NULL */
            Span end_span;      /* ENOUGH TALK (chain form) */
        } assign;
        struct {
            PrintKind kind;
            Expr **args;        /* vec, >= 1; exactly one in legacy code. Each is an
                                   EXPR_STRING (adjacent literals already joined) or
                                   a value expression; printed in order with no
                                   separator (§4.11) */
        } print;
        struct {
            Expr *cond;
            Block then_block;
            bool has_else;
            Span else_span;     /* BULLSHIT, or the BULLSHIT BECAUSE I'M GOING TO SAY
                                   PLEASE phrase when the else part is an else-if */
            Block else_block;   /* for an else-if: exactly one STMT_IF with is_else_if */
            Span end_span;      /* YOU HAVE NO RESPECT FOR LOGIC (shared by the chain) */
            bool is_else_if;    /* M2: this if is the `BULLSHIT BECAUSE ...` arm of the
                                   enclosing if (its Stmt.span starts at that phrase) */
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
