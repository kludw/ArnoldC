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
 * M3 shapes -> node (parser: P1; grammar in parse_expr.h "M3 GRAMMAR"):
 *   1.5, 1e9, 2.5e-3 (and -1.5: the minus folds)         EXPR_FLOAT float_lit
 *   f(a, b) inside an expression                         EXPR_CALL CALL_PAREN (args: any
 *                                                         expressions; callee EXPR_NAME)
 *   LISTEN TO ME VERY CAREFULLY f(a: i64, b) GIVE THESE PEOPLE AIR i64 / ... /
 *     HASTA LA VISTA, BABY                               DECL_FUNC, header FUNC_HEADER_COMPACT
 *   LISTEN TO ME VERY CAREFULLY f / I NEED ... x: i32 /
 *     GIVE THESE PEOPLE AIR i64 / ...                    DECL_FUNC, header FUNC_HEADER_LEGACY,
 *                                                         typed Param.type / ret_type
 *   IT'S SHOWTIME / GIVE THESE PEOPLE AIR i32 / ...      DECL_MAIN with returns_value, ret_type
 *   HEY CHRISTMAS TREE g[: T] [YOU SET US UP e]  (top level)  DECL_VAR in AstModule.globals
 *   ICE TO SEE YOU K[: T] YOU SET US UP e        (top level)  DECL_VAR, var.is_const
 *   ICE TO SEE YOU K[: T] YOU SET US UP e        (in a body)  STMT_DECL, decl.is_const
 *   STICK AROUND c ONE MORE REP <tail> / ... / CHILL     STMT_WHILE with while_.step
 *   TWO WEEKS i[: T] FROM a UNTIL b [BY s] / ... / CHILL STMT_FOR
 *   COME ON DO IT / ... / DO IT AGAIN c                  STMT_DO_WHILE
 *   LET'S PARTY name / <loop>                            the loop's LoopInfo.label (no node
 *                                                         of its own; a LET'S PARTY that is
 *                                                         not followed by a loop is E0199)
 *   GET OUT [name]                                       STMT_BREAK jump
 *   DON'T DISTURB MY FRIEND HE'S DEAD TIRED [name]       STMT_CONTINUE jump
 *   WHO IS YOUR DADDY AND WHAT DOES HE DO e /
 *     MY DADDY IS 1, 2 / ... / YOU LACK DISCIPLINE / ... /
 *     STOP WHINING                                       STMT_SWITCH switch_
 *   I WON'T BE BACK [code]                               STMT_EXIT exit_
 *   I'LL BE BACK [expr]                                  STMT_RETURN (any expression)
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
    EXPR_CONV,      /* conv: [sema only] implicit conversion of conv.operand to
                       Expr.type (never produced by the parser) */
    /* M3 */
    EXPR_FLOAT      /* float_lit: 1.5, 1e9 (an untyped float constant) */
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
    INTR_MIN,       /* @min(T): smallest value of integer type T (a constant of type T);
                       M3: for f32 / f64 the most negative FINITE value (-FLT_MAX /
                       -DBL_MAX), not -inf and not a subnormal */
    INTR_MAX        /* @max(T): largest value of integer type T; M3: FLT_MAX / DBL_MAX */
} IntrinsicKind;

/* [sema] compile-time value of an expression. */
typedef struct ExprConst {
    bool known;     /* the value is known at compile time (every literal, every
                       @min/@max, every reference to an ICE TO SEE YOU constant
                       (M3), and every operator/conversion whose operands
                       are known and which cannot panic); lowering may emit
                       lir_int(type, bits) / lir_float(type, f) instead of
                       evaluating the tree */
    uint64_t bits;  /* integer and bool types: the value AT Expr.type: two's
                       complement, truncated to the type's width, then
                       sign-extended (signed types) or zero-extended
                       (unsigned, bool 0/1) to 64 bits. Float types: 0
                       (unused; `f` is authoritative). */
    double f;       /* M3, float types (f32, f64, untyped float): the value.
                       For f32 it is exactly representable as a float (sema
                       rounds with type_float_round); NaN, +-inf and -0.0 are
                       kept exactly. Untyped float constants are folded in
                       double. 0 for other types. */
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
                          the callee of an EXPR_CALL. M3: also SYM_GLOBAL (a
                          top-level HEY CHRISTMAS TREE: operand or target) and
                          SYM_CONST (an ICE TO SEE YOU: operand only, always
                          with cv.known). NULL elsewhere. */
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
            double value;       /* M3: the literal's value as a double (Token.v.f),
                                   negated when `negative`; finite */
            float value_f32;    /* the same decimal text rounded directly to float
                                   (Token.f32, negated when `negative`): what the
                                   literal becomes at type f32 (one rounding, not
                                   two). +-inf when the text overflows f32: sema
                                   reports E0310 if the literal ends up as f32. */
            bool negative;      /* a prefix `-` / GET DOWN applied directly to the
                                   unparenthesised literal was folded into it (as
                                   for integers), so `-0.0` is negative zero and
                                   dumps show the sign */
        } float_lit;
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
            Expr *callee;       /* EXPR_NAME (always; M3 too: only a function name can
                                   be called, `(f)(x)` is E0199 until function values,
                                   M5); callee->span = name word,
                                   callee->sym = [sema] SYM_FUNC */
            Expr **args;        /* vec in source order; may be empty. CALL_LEGACY:
                                   atoms (EXPR_INT / EXPR_NAME / EXPR_BOOL);
                                   CALL_PAREN: any expressions (M2 statement form,
                                   M3 also inside expressions). [sema] each argument
                                   is converted to its parameter's type (sema.h S13);
                                   sema may replace an element by an EXPR_CONV */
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
                         then-branch, else-branch, while body; M3: counting-loop,
                         do-while and every case body too). --std=t1: every
                         block of a function shares the function body's scope
                         (M3 blocks never occur under t1: E0109). */
} Block;

/* ---- M3: variable / constant declarations (locals, globals, constants) ----- */

typedef struct VarDecl {
    Ident name;
    TypeExpr *type;     /* `: T` (M2); NULL: legacy/inferred (§4.2 inference:
                           the init's type, untyped integer constants and
                           @-literals infer `int`, untyped float constants
                           `f64` (M3); no init and no type: `int`) */
    Expr *init;         /* NULL: no initialiser, zero-initialised (default
                           dialect only; E0109 under --std=t1; for a constant
                           E0119 from the parser). Two-line form: an atom (t1)
                           or any expression (default); same-line form (M2):
                           any expression. Globals and constants (M3): a
                           constant expression (sema E0316 otherwise). */
    Span init_span;     /* the YOU SET US UP phrase (none when init == NULL) */
    bool init_next_line;/* legacy two-line form; false for the same-line form */
    Span colon_span;    /* M2: the `:` before the type (none if untyped) */
    bool is_const;      /* M3: ICE TO SEE YOU (never assignable: E0210) */
    struct Symbol *sym; /* [sema] the SYM_VAR (local), SYM_GLOBAL (top-level
                           HEY CHRISTMAS TREE) or SYM_CONST (ICE TO SEE YOU, at
                           any level) this declares */
} VarDecl;

/* ---- M3: loops ---------------------------------------------------------------- */

/* Shared by every loop statement (STMT_WHILE, STMT_FOR, STMT_DO_WHILE). */
typedef struct LoopInfo {
    Ident label;        /* LET'S PARTY name on the line(s) just before the loop
                           (only blank and comment lines may come between);
                           name NULL: unlabelled */
    Span label_span;    /* the whole `LET'S PARTY name` line (none if unlabelled) */
    uint32_t loop_id;   /* [sema] >= 1, unique within the function, in source
                           order of the loop openers (lowering may key its
                           break / continue labels by it or by the Stmt*) */
} LoopInfo;

typedef enum StmtKind {
    STMT_ERROR,       /* placeholder after a reported error */
    STMT_DECL,        /* decl (M3: also a local ICE TO SEE YOU, decl.is_const) */
    STMT_ASSIGN,      /* assign */
    STMT_PRINT,       /* print */
    STMT_IF,          /* if_ */
    STMT_WHILE,       /* while_ (M3: optional ONE MORE REP step, loop label) */
    STMT_CALL,        /* call */
    STMT_RETURN,      /* ret */
    /* M3 */
    STMT_FOR,         /* for_: TWO WEEKS counting loop */
    STMT_DO_WHILE,    /* do_: COME ON DO IT ... DO IT AGAIN cond */
    STMT_BREAK,       /* jump: GET OUT [label] */
    STMT_CONTINUE,    /* jump: DON'T DISTURB MY FRIEND HE'S DEAD TIRED [label] */
    STMT_SWITCH,      /* switch_: WHO IS YOUR DADDY AND WHAT DOES HE DO */
    STMT_EXIT         /* exit_: I WON'T BE BACK [code] */
} StmtKind;

/* M3: one arm of a switch. */
typedef struct SwitchCase {
    Expr **values;      /* vec: MY DADDY IS v1, v2, ... (>= 1, constant
                           expressions; [sema] each converted to the switch
                           value's type and folded, cv.known); NULL/empty for
                           YOU LACK DISCIPLINE */
    bool is_default;    /* YOU LACK DISCIPLINE */
    Span span;          /* the MY DADDY IS / YOU LACK DISCIPLINE line */
    Block body;         /* the statements up to the next arm or STOP WHINING
                           (may be empty); its own scope; no fallthrough */
} SwitchCase;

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
        VarDecl decl;           /* HEY CHRISTMAS TREE / ICE TO SEE YOU inside a body
                                   (field names unchanged from M2: decl.name,
                                   decl.type, decl.init, ..., decl.sym) */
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
            /* M3 */
            Stmt *step;         /* ONE MORE REP <tail>: an STMT_ASSIGN of form
                                   ONE_LINE, COMPOUND, INC or DEC (Stmt.span = the
                                   tail); NULL without a step. Runs after the body
                                   and on every continue (C `for`). Lives in the
                                   scope ENCLOSING the loop (it cannot see the
                                   body's locals). */
            Span step_span;     /* the ONE MORE REP phrase (none without a step) */
            LoopInfo loop;
        } while_;
        struct {
            /* TWO WEEKS var[: type] FROM from UNTIL until [BY by] (M3, §4.5):
             * half-open, a, b, s evaluated once, left to right; trip count
             * precomputed in u64 (lir.h "counting loop"). */
            Ident var;          /* the loop variable: a FRESH variable of the
                                   loop's own scope (enclosing the body), any
                                   identifier (FROM/UNTIL/BY/IN included) */
            TypeExpr *type;     /* `: T`, or NULL: inferred from from/until like a
                                   binary operator's common type (untyped -> int) */
            Span colon_span;
            Expr *from;         /* a */
            Expr *until;        /* b (exclusive bound) */
            Expr *by;           /* s; NULL: step 1 */
            Span from_span;     /* the contextual words FROM / UNTIL / BY (by_span
                                   none without BY) */
            Span until_span;
            Span by_span;
            Block body;
            Span end_span;      /* CHILL */
            LoopInfo loop;
            struct Symbol *sym; /* [sema] SYM_VAR of `var` (in FuncDecl.locals) */
            int step_sign;      /* [sema] +1 / -1 when the step is known (BY absent
                                   or by->cv.known; never 0: a constant zero step
                                   is E0410); 0 when the sign is tested at run
                                   time (a signed step that is not constant; an
                                   unsigned step is +1) */
        } for_;
        struct {
            Block body;         /* COME ON DO IT ... (its own scope) */
            Expr *cond;         /* DO IT AGAIN cond: evaluated after each pass, in
                                   the scope ENCLOSING the loop (it cannot see the
                                   body's locals) */
            Span cond_span;     /* the DO IT AGAIN phrase (the block's closer) */
            LoopInfo loop;
        } do_;
        struct {
            Ident label;        /* GET OUT name / DON'T DISTURB ... name; name NULL:
                                   the innermost enclosing loop */
            Stmt *target;       /* [sema] the loop statement left / continued
                                   (STMT_WHILE, STMT_FOR or STMT_DO_WHILE of the
                                   same function), never a switch (§4.5) */
        } jump;
        struct {
            Expr *value;        /* the switched value ([sema] bool or an integer) */
            SwitchCase *cases;  /* vec, in source order (the default where written) */
            int default_index;  /* index of the first YOU LACK DISCIPLINE in cases,
                                   -1 if none (a second one is E0416 from the
                                   parser and is still kept in cases) */
            Span end_span;      /* STOP WHINING */
        } switch_;
        struct {
            Expr *code;         /* I WON'T BE BACK code; NULL: exit status 0.
                                   [sema] converted to i32 (any integer or bool
                                   value; C conversion modulo 2^32, the OS keeps
                                   the low 8 bits) */
        } exit_;
        struct {
            Expr *target;       /* GET YOUR ASS TO MARS target (EXPR_NAME, sym: [sema]
                                   VAR/PARAM), NULL if absent. A read-int without a
                                   target reads and discards (1.x rejected it). */
            Span mars_span;     /* GET YOUR ASS TO MARS phrase (none if absent) */
            Expr *call;         /* EXPR_CALL or EXPR_READ_INT (span: the
                                   I WANT TO ASK YOU ... IMMEDIATELY phrase) */
        } call;
        struct {
            Expr *value;        /* atom (t1) / any expression; NULL: bare I'LL BE
                                   BACK. [sema] M3: converted to the function's
                                   return type (S14) */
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

/* M3: how a function header was written. */
typedef enum FuncHeaderForm {
    FUNC_HEADER_MAIN,     /* IT'S SHOWTIME [/ GIVE THESE PEOPLE AIR i32] */
    FUNC_HEADER_LEGACY,   /* LISTEN TO ME VERY CAREFULLY f / I NEED ... x[: T] /
                             GIVE THESE PEOPLE AIR [T] (multi-line) */
    FUNC_HEADER_COMPACT   /* LISTEN TO ME VERY CAREFULLY f(a: T, b) [GIVE THESE
                             PEOPLE AIR [T]] (one line, M3) */
} FuncHeaderForm;

typedef struct FuncDecl {
    Ident name;           /* DECL_MAIN: name.name == NULL, span = IT'S SHOWTIME */
    Param *params;        /* vec (main: always empty in M3; `args: []str` is M4) */
    bool returns_value;   /* GIVE THESE PEOPLE AIR present (even `... AIR void`:
                             use sig->ret / sema to know whether a value is
                             returned) */
    Span returns_span;
    TypeExpr *ret_type;   /* NULL: none written (int when returns_value); M3:
                             any type, `void` included; for main sema accepts
                             only i32/int (E0309) */
    bool legacy_header;   /* multi-line legacy header (header == FUNC_HEADER_LEGACY);
                             whether the implicit `return 1` rule applies is
                             sig->legacy (sema) */
    FuncHeaderForm header;/* M3 */
    Span params_span;     /* M3, FUNC_HEADER_COMPACT: `(` through `)` */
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
                             ICONST_1/IRETURN (W0502 reported). M3: only for
                             sig->legacy functions; never for main */
    const struct FuncSig *sig; /* [sema] M3: resolved signature (sema/types.h);
                             also Symbol.sig of a DECL_FUNC. Main: ret i32 with
                             a GIVE THESE PEOPLE AIR line, else void. */
} FuncDecl;

typedef enum DeclKind {
    DECL_MAIN,            /* func (IT'S SHOWTIME) */
    DECL_FUNC,            /* func (LISTEN TO ME VERY CAREFULLY) */
    DECL_VAR              /* var (M3): top-level HEY CHRISTMAS TREE (global) or
                             ICE TO SEE YOU (constant). Lives in
                             AstModule.globals, NEVER in AstModule.decls. */
} DeclKind;

struct Decl {
    DeclKind kind;
    Span span;
    union {
        FuncDecl func;    /* DECL_MAIN, DECL_FUNC */
        VarDecl var;      /* DECL_VAR */
    };
};

typedef struct AstModule {
    const SourceFile *src;
    Decl **decls;         /* vec, in source order: DECL_MAIN and DECL_FUNC ONLY
                             (every pass that walks it may keep using ->func) */
    Decl **globals;       /* M3: vec, in source order: every top-level DECL_VAR
                             (globals and constants). Kept apart from decls so
                             no function walker sees a non-function; a dump
                             that wants one source order merges the two vecs
                             by Decl.span.lo. Symbol.index of a SYM_GLOBAL /
                             top-level SYM_CONST is its position here, which is
                             also its LGlobalId (lir.h). */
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
