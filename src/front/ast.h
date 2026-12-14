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
 * M4 shapes -> node (parser: P1; grammar in parse_expr.h "M4 GRAMMAR"):
 *   *T / POINT BLANK T                                   TYPEX_PTR ptr.pointee
 *   [N]T / PHASED PLASMA RIFLE IN THE N WATT RANGE T     TYPEX_ARRAY array.size (any
 *                                                         expression; sema: a const
 *                                                         expr >= 1), array.elem
 *   []T                                                  TYPEX_SLICE slice.elem
 *   const T / volatile T / EVERYTHING FREEZES T          TYPEX_QUAL qual.quals (TQ_*, a
 *     (and runs: const volatile T)                        run of qualifier words is ONE
 *                                                         node), qual.base
 *   str                                                  TYPEX_NAME "str" (universe)
 *   SARAH CONNOR x / &x                                  EXPR_UNARY UN_ADDR
 *   OPEN YOUR MIND p / *p                                EXPR_UNARY UN_DEREF
 *   a[i]                                                 EXPR_INDEX
 *   a[lo:hi], a[:hi], a[lo:], a[:]                       EXPR_SLICE (lo / hi NULL when
 *                                                         omitted)
 *   a.len / s.ptr (any `.name`; sema decides)            EXPR_MEMBER
 *   {e1, e2, ...} (elements may be brace literals)       EXPR_BRACE
 *   @PLAIN ZERO                                          EXPR_ZERO
 *   PUMPING IRON(T)                                      EXPR_SIZEOF
 *   REMEMBER IT FOR YOU WHOLESALE(T) / (T, n)            EXPR_ALLOC alloc.count NULL / n
 *   YOU'VE JUST BEEN ERASED lv                           STMT_FREE free_.target
 *   GET TO THE CHOPPER lv ... / IT'S TURBO TIME lv /
 *     HE'LL LIVE lv / ONE MORE REP lv ... /
 *     GET YOUR ASS TO MARS lv                            STMT_ASSIGN.target /
 *                                                         STMT_CALL.call.target: any
 *                                                         LVALUE-GRAMMAR expression
 *                                                         (parse_expr.h): deref prefixes,
 *                                                         a name or a parenthesised
 *                                                         lvalue, then postfix
 *                                                         call/index/slice/member; sema
 *                                                         decides placeness (E0324)
 *   IT'S SHOWTIME / I NEED YOUR CLOTHES ... args: []str  DECL_MAIN with ONE Param (any
 *     (before or after GIVE THESE PEOPLE AIR i32)         name; sema: type must be []str,
 *                                                         E0339)
 * Every TypeExpr chain (ptr.pointee / array.elem / slice.elem / qual.base;
 * M5: fn.result) is a LIST, not a tree: each node has exactly one chain
 * child, so every pass walks it with a loop, never with recursion
 * (`[2][2]...[2]i32` or `fn() fn() ... fn() i32` may be 10^4 deep). The
 * other children are array.size, an Expr whose own depth the parser bounds
 * (MAX_EXPR_DEPTH), and (M5) fn.params, whose NESTING the parser bounds the
 * same way (every `fn(` counts towards MAX_EXPR_DEPTH like a `(`), so
 * recursing into those is fine. Brace literals nest through EXPR_BRACE
 * elements; the parser counts each `{` towards MAX_EXPR_DEPTH, so passes may
 * recurse into them.
 *
 * M5 shapes -> node (parser: P1; grammar in parse_expr.h "M5 GRAMMAR"):
 *   I'M A CYBERNETIC ORGANISM Name / members /
 *     LIVING TISSUE OVER A METAL ENDOSKELETON            DECL_RECORD record (is_union
 *                                                         false), in AstModule.types
 *   WE'RE TWINS Name / members / SEPARATED AT BIRTH      DECL_RECORD record.is_union
 *   HEY CHRISTMAS TREE name: T   (inside a record body)  FieldDecl (name, type)
 *   WE'RE TWINS / ... / SEPARATED AT BIRTH  (nameless,
 *     inside a record body; or a nameless struct)        FieldDecl with anon = the
 *                                                         nameless RecordDecl
 *   I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC
 *     ORGANISM Name (one line; or ... WE'RE TWINS Name)  DECL_RECORD record.opaque
 *   CRUSH YOUR ENEMIES Name[: base] / NAME [YOU SET US
 *     UP e] ... / HEAR THE LAMENTATION OF THEIR WOMEN    DECL_ENUM enum_
 *   IF I'M NOT ME THEN WHO THE HELL AM I Name: T         DECL_TYPEDEF typedef_
 *   @packed / @align(n) on the line(s) before a record   RecordDecl.attrs
 *   @align(n) before a field / global / local            FieldDecl.attrs / VarDecl.attrs
 *   fn(A, B) R                                           TYPEX_FN fn
 *   Name (a user type in type position)                  TYPEX_NAME (sema resolves it
 *                                                         in the type namespace)
 *   T{e1, e2} / T{x: e1, y: e2}                          EXPR_BRACE with brace.type
 *                                                         (TYPEX_NAME T); names NULL /
 *                                                         a vec parallel to elems
 *   {x: e1, y: e2} (untyped, named)                      EXPR_BRACE, type NULL, names
 *   s.x / p.x (record field)                             EXPR_MEMBER ([sema] MEMBER_FIELD)
 *   Mood.ANGRY                                           EXPR_MEMBER, base EXPR_NAME Mood
 *                                                         ([sema] MEMBER_ENUM, base->sym
 *                                                         a SYM_TYPE)
 *   f(x) / ops[i](a, b) / s.cb(x) / (pick())(x)          EXPR_CALL CALL_PAREN, callee
 *                                                         any postfix expression
 *   f  (a function name used as a value)                 EXPR_NAME ([sema] sym SYM_FUNC)
 *   @align_of(T) / @offset_of(T, a.b)                    EXPR_INTRINSIC INTR_ALIGN_OF /
 *                                                         INTR_OFFSET_OF (path)
 * Record declarations nest only through anonymous members, at most
 * MAX_ANON_DEPTH (parse_expr.h) levels, so passes may recurse into them.
 *
 * M6 shapes -> node (parser: P1; grammar in parse_expr.h "M6 GRAMMAR"):
 *   COME WITH ME IF YOU WANT TO LIVE "path" [AS name]    DECL_IMPORT import_, in
 *                                                         AstModule.imports
 *   I'M A FRIEND OF SARAH CONNOR f(a: T, ...) [GIVE
 *     THESE PEOPLE AIR R]   (one line, no body)          DECL_EXTERN_FUNC: func (params
 *                                                         named, header COMPACT, body
 *                                                         empty, variadic), ext; in
 *                                                         AstModule.externs
 *   I'M A FRIEND OF SARAH CONNOR g: T                    DECL_EXTERN_VAR: var (type, no
 *                                                         init), ext; AstModule.externs
 *   LISTEN TO ME VERY CAREFULLY f(a: T, ...) ...         DECL_FUNC, func.variadic
 *   @export / @export("c") / @link("m") lines before a   Decl.ffi (FfiAttrs) of the
 *     declaration                                         declaration that follows
 *   BECAUSE I'M GOING TO SAY PLEASE c (TOP LEVEL) /
 *     decls / [BULLSHIT BECAUSE ... c2 / decls]* /
 *     [BULLSHIT / decls] / YOU HAVE NO RESPECT FOR LOGIC  DECL_COMPTIME_IF comptime_if, in
 *                                                         AstModule.comptime_ifs; its
 *                                                         arms' declarations are in the
 *                                                         arms ONLY (never in decls /
 *                                                         globals / types / externs /
 *                                                         imports) until comptime.c
 *                                                         merges the taken arm
 *   fn(A, ...) R                                         TYPEX_FN fn.variadic
 *   q.T (type position: IDENT '.' IDENT)                 TYPEX_NAME with qualifier = q
 *   q.T{...}                                             EXPR_BRACE, brace.type a
 *                                                         TYPEX_NAME with qualifier = q
 *   q.name (expression)                                  EXPR_MEMBER(EXPR_NAME q, name)
 *                                                         from the parser; [sema]
 *                                                         rewrites it IN PLACE to an
 *                                                         EXPR_NAME (name = the member
 *                                                         word, qualifier = q, sym = the
 *                                                         declaration in q's module,
 *                                                         span = `q.name`) when q is a
 *                                                         qualifier of the file
 *                                                         (sema.h "M6"). q.Mood.X:
 *                                                         the inner member becomes the
 *                                                         EXPR_NAME of the enum type,
 *                                                         then MEMBER_ENUM as in M5
 *   @va_arg(T) / @va_rest()                              EXPR_INTRINSIC INTR_VA_ARG
 *                                                         (type_arg) / INTR_VA_REST
 *   @os / @arch / @debug (no parentheses)                EXPR_INTRINSIC INTR_OS /
 *                                                         INTR_ARCH / INTR_DEBUG
 *   @flag("N") / @has_flag("N")                          EXPR_INTRINSIC INTR_FLAG /
 *                                                         INTR_HAS_FLAG, args[0] the
 *                                                         EXPR_STRING
 * Every Decl the parser creates has Decl.module set (the module being
 * parsed; ast_program_index fills it for hand-made modules).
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
#include "util/map.h"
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

/* M4: type qualifiers (bit set). Also used by sema/types.h (Type.quals). */
typedef enum TypeQual {
    TQ_NONE = 0,
    TQ_CONST = 1u << 0,    /* `const` / EVERYTHING FREEZES */
    TQ_VOLATILE = 1u << 1  /* `volatile` (no phrase form) */
} TypeQual;

typedef enum TypeExprKind {
    TYPEX_NAME,       /* i8 ... usize, int, bool (M2), and the alias phrases;
                         f32 f64 void (M3); str (M4); user type names from M5 */
    /* M4 */
    TYPEX_PTR,        /* ptr: `*T` / POINT BLANK T */
    TYPEX_ARRAY,      /* array: `[N]T` / PHASED PLASMA RIFLE IN THE N WATT RANGE T */
    TYPEX_SLICE,      /* slice: `[]T` */
    TYPEX_QUAL,       /* qual: `const T`, `volatile T`, `const volatile T`,
                         EVERYTHING FREEZES T (the qualifiers apply to `base`;
                         `*const T` is TYPEX_PTR over TYPEX_QUAL) */
    /* M5 */
    TYPEX_FN          /* fn: `fn(A, B) R` (the lowercase contextual word `fn`
                         directly followed by `(`; R mandatory, `void` spelled
                         out; no parameter names; M6: a final `...` after at
                         least one parameter, fn.variadic) */
} TypeExprKind;

struct TypeExpr {
    TypeExprKind kind;
    Span span;          /* TYPEX_NAME: the name word, or the whole alias phrase;
                           M4 constructors: from the constructor token(s) to
                           the end of the innermost base type */
    union {
        Ident name;     /* TYPEX_NAME: the name as written (`i64`, `int`), or for
                           an alias phrase the canonical name from its
                           keywords.def doc (`BIG MISTAKE` -> "i64"), with
                           name.span = the phrase */
        struct {
            TypeExpr *pointee;  /* never NULL (a parse error yields no TypeExpr) */
        } ptr;
        struct {
            Expr *size;         /* the element count as written: any expression
                                   ([sema] a constant expression folded to a
                                   value >= 1: E0316 if not constant, E0321 if
                                   <= 0, E0330 if the array is too large) */
            TypeExpr *elem;
            Span close_span;    /* `]` or WATT RANGE */
        } array;
        struct {
            TypeExpr *elem;
        } slice;
        struct {
            uint8_t quals;      /* TQ_* (nonzero); a duplicate qualifier in one
                                   run (`const const T`) is E0101 from the
                                   parser */
            TypeExpr *base;
        } qual;
        struct {
            TypeExpr **params;  /* M5: vec, in order (may be empty: `fn() R`);
                                   never NULL elements */
            TypeExpr *result;   /* never NULL (a missing result is E0129 and
                                   yields no TypeExpr); the CHAIN child */
            Span params_span;   /* `(` through `)` */
            /* M6 */
            bool variadic;      /* a final `...` (never alone: E0616) */
            Span ellipsis_span; /* the `...` (none unless variadic) */
        } fn;
    };
    Ident qualifier;    /* M6, TYPEX_NAME: the module qualifier of `q.T`
                           (qualifier.name NULL when unqualified; then span and
                           name.span are equal as before). Span covers
                           `q.T`; name is T. [sema] resolves T in the
                           module of the file's import whose qualifier is q
                           (E0608 unknown, E0607 private) */
    Span op_span;       /* M4 constructors: the constructor token(s) (`*` / POINT
                           BLANK; `[` .. `]` / the two array phrases with the
                           size between; `[]`; the qualifier word run); none
                           for TYPEX_NAME */
    TokenKind alias;    /* the KC_TYPE phrase token (TK_BIG_MISTAKE, ...), or
                           TK_NONE when spelled as a name; M4: the KC_TYPEOP
                           phrase of a constructor (TK_POINT_BLANK,
                           TK_PHASED_PLASMA_RIFLE_IN_THE, TK_EVERYTHING_FREEZES)
                           or TK_NONE for the symbol / lowercase spelling */
    const struct Type *type; /* [sema] the resolved type (M4: hash-consed, so a
                           qualified type keeps its qualifiers here); NULL if
                           the name is unknown (E0305 reported) or the type
                           is invalid (E0316 / E0321 / E0330 / E0340). M5: a
                           typedef name resolves to its TARGET type (aliases
                           are transparent); a record / enum name to its
                           nominal Type */
    struct Symbol *sym; /* [sema] M5, TYPEX_NAME of a user type: its SYM_TYPE
                           (record, enum or typedef: messages may print
                           `Name (aka T)` for a typedef); NULL for builtin
                           names and other kinds */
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
    EXPR_FLOAT,     /* float_lit: 1.5, 1e9 (an untyped float constant) */
    /* M4 (address-of and dereference are EXPR_UNARY UN_ADDR / UN_DEREF) */
    EXPR_INDEX,     /* index: a[i] */
    EXPR_SLICE,     /* slice: a[lo:hi] (bounds optional) */
    EXPR_MEMBER,    /* member: a.name (M4 sema: .len / .ptr only) */
    EXPR_BRACE,     /* brace: {e1, e2, ...} composite array literal */
    EXPR_ZERO,      /* @PLAIN ZERO (no payload; [sema] typed by its target) */
    EXPR_SIZEOF,    /* sizeof_: PUMPING IRON(T) */
    EXPR_ALLOC      /* alloc: REMEMBER IT FOR YOU WHOLESALE(T) / (T, n) */
} ExprKind;

/* M4: which run-time check an index or slice expression needs ([sema],
 * EXPR_INDEX.index.check / EXPR_SLICE.slice.check). Whether it is emitted
 * depends on the check mode (lower_checks.c: --checked / --unchecked). */
typedef enum AccessCheck {
    ACHK_NONE = 0,  /* nothing to check: an index / slice bounds of [N]T that
                       sema folded and proved in range (an out-of-range
                       constant is a compile error, E0329, in every mode), or
                       slicing a pointer (p[lo:hi] is never checked) */
    ACHK_BOUNDS,    /* a dynamic index or slice of [N]T, any index or slice
                       of []T or str: bounds-checked under --checked */
    ACHK_POINTER    /* p[i] on a pointer *T: never bounds-checked; under
                       --checked p is null-checked when the element is
                       accessed (loaded or stored, not for &p[i]) */
} AccessCheck;

/* M4: the member an EXPR_MEMBER names ([sema]). */
typedef enum MemberKind {
    MEMBER_NONE = 0,  /* before sema / after an error */
    MEMBER_LEN,       /* .len: [N]T (a compile-time usize constant), []T and
                         str (usize); read-only */
    MEMBER_PTR,       /* .ptr: []T (*T), str (*const u8); read-only */
    /* M5 */
    MEMBER_FIELD,     /* a record field (struct or union, fields of anonymous
                         members accessed directly): member.field,
                         member.offset; a place iff the base is a place (or
                         is auto-dereferenced); fields named len / ptr of a
                         record are ordinary fields */
    MEMBER_ENUM       /* Mood.ANGRY: base is an EXPR_NAME whose sym is the
                         enum's SYM_TYPE (it is NOT evaluated); a constant
                         (cv.known, type = the enum); member.enum_index */
} MemberKind;

/* M4: placeness of an expression ([sema] Expr.place, bit set). */
typedef enum PlaceFlags {
    PL_NONE = 0,
    PL_PLACE = 1u << 0,    /* designates an object: has an address (&e is
                              valid) and, unless PL_READONLY, may be assigned */
    PL_READONLY = 1u << 1, /* reached through const: a `const T` variable, a
                              `*const T` dereference, an element of a const
                              array place or of str (never assignable: E0325) */
    PL_VOLATILE = 1u << 2, /* reached through volatile (every access a separate
                              load / store; informational for lowering, the
                              emitted C types carry the qualifier) */
    PL_UNALIGNED = 1u << 3 /* M5: the place lies inside an @packed record (a
                              field of one, or anything reached from such a
                              field by member access or array indexing), so
                              its address may be misaligned: taking it is
                              E0323 (&x, SARAH CONNOR, 'A' [N]T -> []T,
                              slicing); lowering reads and writes it without
                              a typed pointer (lir.h "unaligned") */
} PlaceFlags;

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
    INTR_MAX,       /* @max(T): largest value of integer type T; M3: FLT_MAX / DBL_MAX */
    /* M5 (constants of type usize, usable in const contexts like PUMPING
     * IRON; [sema] cv.known) */
    INTR_ALIGN_OF,  /* @align_of(T): Type.align (C _Alignof) of a complete value type */
    INTR_OFFSET_OF, /* @offset_of(T, a.b.c): byte offset (C offsetof) of the field
                       path intrinsic.path in record type T (each step a field of
                       the previous step's record type; fields of anonymous
                       members are named directly) */
    /* M6 (sema.h "M6") */
    INTR_VA_ARG,    /* @va_arg(T): type_arg T; the next variadic argument of the
                       enclosing variadic function (E0619 outside one, E0620 for
                       a T that default promotion changes) */
    INTR_VA_REST,   /* @va_rest(): no arguments; only directly as an argument
                       whose parameter type is c_va_list (E0621) */
    INTR_OS,        /* @os (no parentheses): "macos" / "linux"; [sema] rewritten
                       in place to the EXPR_STRING it stands for */
    INTR_ARCH,      /* @arch: "arm64" / "x86_64"; [sema] -> EXPR_STRING */
    INTR_DEBUG,     /* @debug: [sema] -> EXPR_BOOL (run-time checks on) */
    INTR_FLAG,      /* @flag("NAME"): args[0] the EXPR_STRING name; [sema] ->
                       EXPR_INT (untyped) / EXPR_BOOL / EXPR_STRING of the -D
                       value (E0625 when not given) */
    INTR_HAS_FLAG   /* @has_flag("NAME"): args[0] the name; [sema] -> EXPR_BOOL */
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
    Ident qualifier;   /* M6 [sema]: an EXPR_NAME rewritten from `q.name` (ast.h
                          "M6 shapes"): the qualifier word q; qualifier.name NULL
                          otherwise (and always NULL right after parsing) */
    const struct Type *type; /* [sema] the expression's type (sema.h S1): never
                          NULL and never untyped after a successful sema_check */
    ExprConst cv;      /* [sema] compile-time value, see ExprConst */
    uint8_t place;     /* [sema] M4: PlaceFlags. Set on every expression sema
                          accepted: PL_PLACE for EXPR_NAME of a SYM_VAR /
                          SYM_PARAM / SYM_GLOBAL, EXPR_UNARY UN_DEREF,
                          EXPR_INDEX of a pointer or slice or str, and
                          EXPR_INDEX of an array that is itself a place;
                          PL_NONE for everything else (members, slices, calls,
                          constants, literals...). Expr.type is never
                          qualified: the qualifiers of the object live here. */
    struct Symbol *sym;/* [sema] EXPR_NAME only: the resolved symbol. SYM_VAR/SYM_PARAM
                          for operands, assignment and MARS targets; SYM_FUNC for
                          the callee of an EXPR_CALL. M3: also SYM_GLOBAL (a
                          top-level HEY CHRISTMAS TREE: operand or target) and
                          SYM_CONST (an ICE TO SEE YOU: operand only, always
                          with cv.known). M5: SYM_FUNC for a function name used
                          as a VALUE (type: its fn type; cv unknown; never a
                          place); SYM_TYPE only for the base of a MEMBER_ENUM
                          (never evaluated, Expr.type = the enum). NULL
                          elsewhere. */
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
            TypeExpr *type_arg; /* @min/@max: the type argument (M5: @align_of /
                                   @offset_of too) */
            Expr **args;        /* vec: value arguments (none for @min/@max) */
            /* M5 (P1): INTR_OFFSET_OF only (NULL otherwise) */
            Ident *path;        /* vec of the field words after the `,`, in order:
                                   `@offset_of(T, inner.x)` gives {inner, x}
                                   (each word: an identifier, a soft keyword or
                                   the first word of a re-split phrase, like a
                                   member name after `.`); never empty */
            Span path_span;     /* the first field word through the last */
        } intrinsic;
        struct {
            Expr *operand;      /* converted to Expr.type: integer->integer is
                                   C modulo conversion, integer->bool is != 0,
                                   bool->integer is 0/1 (the same rules as an
                                   explicit cast); Expr.span = operand's span.
                                   M4 (sema.h S27): also pointer -> pointer
                                   (conv cells 'Q' 'V' 'O'), pointer -> bool
                                   (a condition or logical operand: != null),
                                   and [N]T place -> []T ('A'; the operand is
                                   an array PLACE whose address is taken) */
        } conv;
        struct {
            Expr *init;         /* HERE IS MY INVITATION operand */
            ChainStep *steps;   /* vec, folded strictly top to bottom */
        } chain;
        struct {
            CallForm form;
            Expr *callee;       /* EXPR_NAME (always in M3/M4: only a function name
                                   could be called); callee->span = name word,
                                   callee->sym = [sema] SYM_FUNC. M5: CALL_PAREN
                                   callee may be ANY postfix expression
                                   (`ops[i](a)`, `s.cb(x)`, `(pick())(x)`, `f(x)(y)`);
                                   CALL_LEGACY's is still a name */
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
            bool indirect;      /* [sema] M5: the callee is evaluated as a function
                                   VALUE (a local / parameter / global / field /
                                   element / call result of fn type, or anything
                                   but an EXPR_NAME resolving to a SYM_FUNC);
                                   callee->type is then a TY_FN. false: a direct
                                   call, callee->sym SYM_FUNC (as in M3) */
            /* M6 [sema] */
            bool variadic;      /* the callee is variadic (sig->variadic or a
                                   variadic fn type) */
            uint32_t nfixed;    /* number of FIXED parameters; args[nfixed..]
                                   are the variadic arguments, each already
                                   converted to its default-promoted type
                                   (sema.h S57) */
        } call;
        /* ---- M4 ---- */
        struct {
            Expr *base;         /* [N]T, []T, str or *T ([sema]); Expr.span runs
                                   from base to `]` */
            Expr *index;        /* any integer type ([sema]: NOT converted; a
                                   negative signed index is out of bounds; an
                                   untyped constant is materialised as i64, or
                                   u64 when it does not fit) */
            Span lbracket;      /* `[` */
            AccessCheck check;  /* [sema] */
        } index;
        struct {
            Expr *base;         /* [N]T PLACE, []T, str or *T ([sema]) */
            Expr *lo;           /* NULL: 0 (never NULL on a pointer: E0328) */
            Expr *hi;           /* NULL: len (never NULL on a pointer: E0328);
                                   lo / hi: any integer types, typed like
                                   index.index */
            Span lbracket;
            Span colon_span;
            AccessCheck check;  /* [sema] ACHK_BOUNDS or ACHK_NONE */
        } slice;
        struct {
            Expr *base;         /* any expression; [sema] [N]T, []T, str, or one
                                   pointer to one of those (auto-deref); M5: also
                                   a record (struct / union) or one pointer to a
                                   record, or an EXPR_NAME naming an enum type */
            Ident name;         /* the member word (any identifier or soft
                                   keyword; M5: the first word of a re-split
                                   phrase token, keywords.def "Enum bodies") */
            Span dot_span;
            MemberKind which;   /* [sema] */
            bool auto_deref;    /* [sema] base is a pointer, dereferenced first
                                   (null-checked under --checked when the load
                                   happens; `p.len` on *[N]T loads nothing) */
            /* M5 [sema] */
            const struct Field *field; /* MEMBER_FIELD: the field (types.h); for a
                                   field of an anonymous member, the leaf field
                                   itself (C11 names it directly) */
            uint64_t offset;    /* MEMBER_FIELD: byte offset of `field` from the
                                   start of the base record (offsets of the
                                   anonymous members on the way included) */
            uint32_t enum_index;/* MEMBER_ENUM: index into the enum's members */
        } member;
        struct {
            Expr **elems;       /* vec, in source order (may be empty: `{}` zeroes
                                   the whole array); an element may itself be
                                   an EXPR_BRACE (nested arrays) */
            Span close_span;    /* `}` (Expr.span: `{` through `}`; M5 `T{`: T
                                   through `}`) */
            /* M5 */
            TypeExpr *type;     /* `T{...}`: the type name T (a TYPEX_NAME; [sema]
                                   a record type or an array type, possibly via a
                                   typedef: E0346 otherwise); NULL for an untyped
                                   `{...}` (typed by its target, as in M4) */
            Ident *names;       /* named form `{x: e, y: f}`: a vec parallel to
                                   elems (names[i] = the field word before the
                                   `:`); NULL for the positional form (the parser
                                   rejects a mix: E0128) */
            const struct Field **fields; /* [sema] record literals: a vec parallel
                                   to elems, the field elems[i] initialises.
                                   Positional: the DIRECT members in declaration
                                   order (an anonymous member is one element,
                                   itself an EXPR_BRACE of the anonymous record
                                   type); named: the field named, which may lie
                                   inside an anonymous member (C11 designates it
                                   directly). Fields not listed are zero. NULL for
                                   array literals */
        } brace;
        struct {
            TypeExpr *type;     /* PUMPING IRON(T); Expr.span: phrase through `)` */
            Span kw_span;
        } sizeof_;
        struct {
            TypeExpr *type;     /* the element type T */
            Expr *count;        /* NULL: one T, the result is *T; else n (any
                                   integer type, not converted), the result is
                                   []T of length n */
            Span kw_span;       /* REMEMBER IT FOR YOU WHOLESALE */
        } alloc;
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

/* M5: layout attributes written on the line(s) before a declaration
 * (§4.7): `@packed` (records only) and `@align(n)` (records, fields,
 * globals, locals). */
typedef struct LayoutAttrs {
    bool packed;          /* @packed */
    Span packed_span;
    Expr *align;          /* @align(n): n as written (a constant expression);
                             NULL when absent */
    Span align_span;      /* `@align(...)` */
    uint32_t align_value; /* [sema] n folded (a power of two, 1..4096, at
                             least the natural alignment where that matters:
                             E0342); 0 when absent */
} LayoutAttrs;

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
    LayoutAttrs attrs;  /* M5: `@align(n)` on the line before a global or local
                           HEY CHRISTMAS TREE (packed is never set: E0127; on
                           an ICE TO SEE YOU: E0127) */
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
    STMT_EXIT,        /* exit_: I WON'T BE BACK [code] */
    /* M4 */
    STMT_FREE         /* free_: YOU'VE JUST BEEN ERASED lv */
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
            Expr *target;       /* EXPR_NAME in M2 (sym: [sema] VAR/PARAM); M4: any
                                   lvalue-grammar expression ([sema] a place
                                   that is not PL_READONLY, S26) */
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
                                   target reads and discards (1.x rejected it).
                                   M4: any lvalue-grammar expression, as for
                                   assignments (its address is computed before
                                   the call's arguments, S29) */
            Span mars_span;     /* GET YOUR ASS TO MARS phrase (none if absent) */
            Expr *call;         /* EXPR_CALL or EXPR_READ_INT (span: the
                                   I WANT TO ASK YOU ... IMMEDIATELY phrase) */
        } call;
        struct {
            Expr *value;        /* atom (t1) / any expression; NULL: bare I'LL BE
                                   BACK. [sema] M3: converted to the function's
                                   return type (S14) */
        } ret;
        struct {
            Expr *target;       /* M4: YOU'VE JUST BEEN ERASED target (lvalue
                                   grammar); [sema] an assignable place of pointer
                                   or slice type (E0338 / E0324 / E0325) */
        } free_;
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
    Param *params;        /* vec (main: empty, or M4: exactly one Param, the
                             `I NEED YOUR CLOTHES ... args: []str` line written
                             before or after GIVE THESE PEOPLE AIR i32; any
                             name; sema: type []str, E0339; a second one is
                             E0101 from the parser) */
    bool returns_value;   /* GIVE THESE PEOPLE AIR present (even `... AIR void`:
                             use sig->ret / sema to know whether a value is
                             returned) */
    Span returns_span;
    TypeExpr *ret_type;   /* NULL: none written (int when returns_value); M3:
                             any type, `void` included; for main sema accepts
                             only i32/int (E0309) */
    bool variadic;        /* M6: a final `...` parameter (compact headers of
                             DECL_FUNC and DECL_EXTERN_FUNC only; E0616 when
                             misplaced or alone) */
    Span ellipsis_span;   /* M6: the `...` (none unless variadic) */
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
    bool uses_va;         /* [sema] M6: the body contains @va_arg / @va_rest
                             (sema.h S58) */
    const struct FuncSig *sig; /* [sema] M3: resolved signature (sema/types.h);
                             also Symbol.sig of a DECL_FUNC. Main: ret i32 with
                             a GIVE THESE PEOPLE AIR line, else void. */
} FuncDecl;

/* ---- M5: record, enum and typedef declarations (top level only) ------------ */

typedef struct FieldDecl FieldDecl;

typedef struct RecordDecl {
    Ident name;           /* name.name NULL: the nameless record of an anonymous
                             member (FieldDecl.anon) */
    bool is_union;        /* WE'RE TWINS */
    bool opaque;          /* the I'M A FRIEND OF SARAH CONNOR line: no fields,
                             no closer (an incomplete C struct / union) */
    TokenKind opener;     /* TK_IM_A_CYBERNETIC_ORGANISM, TK_IM_CYBERNETIC_ORGANISM
                             or TK_WERE_TWINS */
    Span open_span;       /* the opener phrase */
    Span extern_span;     /* opaque: the I'M A FRIEND OF SARAH CONNOR phrase */
    Span close_span;      /* LIVING TISSUE OVER A METAL ENDOSKELETON / SEPARATED AT
                             BIRTH (none when opaque or never closed: E0103) */
    FieldDecl *fields;    /* vec, in source order (empty for opaque; empty for a
                             body with no member: sema E0321) */
    LayoutAttrs attrs;    /* @packed / @align(n) lines before it (none for an
                             anonymous member: E0127) */
    uint32_t depth;       /* anonymous nesting level (0 for a top-level record) */
    struct Symbol *sym;   /* [sema] its SYM_TYPE (NULL for an anonymous member) */
    const struct Type *type; /* [sema] its nominal TY_STRUCT / TY_UNION */
} RecordDecl;

struct FieldDecl {
    Ident name;           /* name.name NULL: an anonymous member */
    TypeExpr *type;       /* `: T` (never NULL for a named field: the parser
                             reports E0123 and drops the line); NULL for an
                             anonymous member */
    RecordDecl *anon;     /* anonymous member: its nameless record (NULL for a
                             named field) */
    Span span;            /* the member line (anonymous: the opener line) */
    Span colon_span;
    LayoutAttrs attrs;    /* `@align(n)` on the line before the field (never
                             packed) */
    const struct Field *field; /* [sema] types.h Field */
};

typedef struct EnumMember {
    Ident name;           /* any word, including legacy soft keywords (CHILL,
                             BULLSHIT) and the first word of re-split phrases */
    Expr *value;          /* YOU SET US UP const-expr, or NULL (previous + 1; the
                             first member 0) */
    Span set_span;        /* the YOU SET US UP phrase (none without a value) */
    Span span;            /* the member line */
    uint64_t bits;        /* [sema] the value at the base type (ExprConst.bits
                             form: sign-extended for a signed base) */
} EnumMember;

typedef struct EnumDecl {
    Ident name;
    TypeExpr *base;       /* `: base` (an integer type), NULL: i32 */
    Span colon_span;
    EnumMember *members;  /* vec, in source order (empty: sema E0321) */
    Span open_span;       /* CRUSH YOUR ENEMIES */
    Span close_span;      /* HEAR THE LAMENTATION OF THEIR WOMEN (none if never
                             closed) */
    struct Symbol *sym;   /* [sema] its SYM_TYPE */
    const struct Type *type; /* [sema] its nominal TY_ENUM */
} EnumDecl;

typedef struct TypedefDecl {
    Ident name;
    TypeExpr *target;     /* `: T` (required: E0114 otherwise) */
    Span colon_span;
    Span kw_span;         /* IF I'M NOT ME THEN WHO THE HELL AM I */
    struct Symbol *sym;   /* [sema] its SYM_TYPE */
    const struct Type *type; /* [sema] the TARGET type (aliases are transparent);
                             NULL after E0314 / an invalid target */
} TypedefDecl;

/* ---- M6: imports, externs, FFI attributes, compile-time if ------------------- */

struct AstModule;

/* COME WITH ME IF YOU WANT TO LIVE "path" [AS name] (DECL_IMPORT). */
typedef struct ImportDecl {
    Span kw_span;         /* the phrase */
    StrId path;           /* the string's decoded bytes as written (interned;
                             ".arnoldc" NOT yet appended; may contain any
                             byte: the loader rejects an empty path or a NUL,
                             E0600) */
    Span path_span;       /* the string literal, quotes included */
    Ident as_name;        /* `AS name`: name NULL when absent */
    Span as_span;         /* the contextual word AS (none when absent) */
    /* [loader] (driver/loader.h) */
    struct AstModule *target; /* the module the path resolved to (NULL: not
                             found, E0600 / E0601 reported; or the import is
                             in an arm comptime.c did not take) */
    /* [sema] (sema/module.h) */
    StrId qualifier;      /* as_name, or the last path component without
                             ".arnoldc" (NULL after E0604) */
    bool redundant;       /* W0612 self-import / W0613 duplicate import:
                             nothing to resolve through it beyond the first */
} ImportDecl;

/* I'M A FRIEND OF SARAH CONNOR ... (DECL_EXTERN_FUNC / DECL_EXTERN_VAR). */
typedef struct ExternInfo {
    Span kw_span;         /* the extern phrase */
    /* [sema] */
    StrId c_name;         /* the unmangled C symbol (== the declared name;
                             checked against mangle_reserved_c_name_reason,
                             E0623) */
    struct Decl *canonical; /* the FIRST declaration of this C symbol in the
                             program (AstProgram.externs order); itself when
                             first. Every other one has an identical C
                             signature (E0614 otherwise); emitted once */
} ExternInfo;

/* M6 attribute lines (@export, @link) before a declaration (parse_expr.h
 * "M6 GRAMMAR"); the M5 layout attributes stay in LayoutAttrs. */
typedef struct FfiAttrs {
    bool export_;         /* @export or @export("cname") before a DECL_FUNC */
    Span export_span;     /* the whole attribute */
    StrId export_name;    /* the string of @export("cname"); NULL for a bare
                             @export (the function's own name) */
    Span export_name_span;
    StrId c_name;         /* [sema] the exported C symbol (export_name or the
                             function name; E0623 / E0614 checked) */
    StrId *links;         /* vec: the library of each @link("lib") line before
                             an extern, in line order (duplicates kept) */
    Span *link_spans;     /* vec parallel to links */
} FfiAttrs;

/* A top-level compile-time `if` (DECL_COMPTIME_IF; §4.5). */
typedef struct ComptimeArm {
    Expr *cond;           /* BECAUSE / BULLSHIT BECAUSE condition; NULL for the
                             final BULLSHIT arm. Restricted grammar checked by
                             comptime.c (E0412) */
    Span kw_span;         /* the arm's phrase */
    Decl **items;         /* vec, source order: ANY top-level declaration kind
                             (functions, main, globals, constants, records,
                             enums, typedefs, imports, externs, nested
                             DECL_COMPTIME_IF), each with its FfiAttrs /
                             LayoutAttrs; never a statement (E0626) */
} ComptimeArm;

typedef struct ComptimeIf {
    ComptimeArm *arms;    /* vec, >= 1, in source order (if, else-ifs, else) */
    Span end_span;        /* YOU HAVE NO RESPECT FOR LOGIC */
    /* [comptime] */
    bool evaluated;       /* comptime_apply ran on it (every condition was
                             valid) */
    int32_t taken;        /* index of the taken arm, -1: none */
} ComptimeIf;

typedef enum DeclKind {
    DECL_MAIN,            /* func (IT'S SHOWTIME) */
    DECL_FUNC,            /* func (LISTEN TO ME VERY CAREFULLY) */
    DECL_VAR,             /* var (M3): top-level HEY CHRISTMAS TREE (global) or
                             ICE TO SEE YOU (constant). Lives in
                             AstModule.globals, NEVER in AstModule.decls. */
    /* M5: live in AstModule.types, NEVER in decls or globals */
    DECL_RECORD,          /* record: struct / union, opaque included */
    DECL_ENUM,            /* enum_ */
    DECL_TYPEDEF,         /* typedef_ */
    /* M6: live in their own AstModule vecs, NEVER in decls / globals / types */
    DECL_IMPORT,          /* import_ (AstModule.imports) */
    DECL_EXTERN_FUNC,     /* func (no body) + ext (AstModule.externs) */
    DECL_EXTERN_VAR,      /* var (no init) + ext (AstModule.externs) */
    DECL_COMPTIME_IF      /* comptime_if (AstModule.comptime_ifs, or an arm's
                             items when nested) */
} DeclKind;

struct Decl {
    DeclKind kind;
    Span span;            /* M5 type declarations: the opener line */
    union {
        FuncDecl func;    /* DECL_MAIN, DECL_FUNC */
        VarDecl var;      /* DECL_VAR */
        RecordDecl record;   /* DECL_RECORD (M5) */
        EnumDecl enum_;      /* DECL_ENUM (M5) */
        TypedefDecl typedef_;/* DECL_TYPEDEF (M5) */
        ImportDecl import_;  /* DECL_IMPORT (M6) */
        ComptimeIf comptime_if; /* DECL_COMPTIME_IF (M6) */
    };
    /* M6 */
    struct AstModule *module; /* the module whose file declares it (parser) */
    FfiAttrs ffi;         /* @export / @link lines before it (empty for
                             most declarations) */
    ExternInfo ext;       /* DECL_EXTERN_FUNC / DECL_EXTERN_VAR only */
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
    Decl **types;         /* M5: vec, in source order: every DECL_RECORD (opaque
                             included), DECL_ENUM and DECL_TYPEDEF. Symbol.index
                             of a SYM_TYPE is its position here. Kept apart
                             from decls and globals so no function or global
                             walker sees a type declaration. */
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
    /* ---- M6 (modules; sema/module.h, driver/loader.h) ---- */
    Decl **imports;       /* vec, source order: every DECL_IMPORT outside a
                             compile-time if (parser), plus the active ones
                             merged by comptime_apply (kept in source order) */
    Decl **externs;       /* vec, source order: DECL_EXTERN_FUNC and
                             DECL_EXTERN_VAR (same merging rule) */
    Decl **comptime_ifs;  /* vec, source order: the top-level DECL_COMPTIME_IF
                             nodes (their arms hold the declarations) */
    /* [loader] identity (driver/loader.h "MODULE IDENTITY") */
    const char *canon_path; /* identity key: the canonical real path, or the
                             virtual "std/..." path of a std module; NULL for
                             a module built without the loader */
    const char *mangle_path; /* injective mangling path ("" or NULL: the
                             single-module path of M0-M5) */
    uint32_t index;       /* position in AstProgram.modules (load order) */
    bool is_root;         /* the file on the command line */
    bool is_std;          /* loaded from the embedded std (or ARNOLDC_STD):
                             exempt from the ar_ rule of E0623 only */
    struct Decl *imported_from; /* the DECL_IMPORT that first loaded it (NULL for
                             the root): notes "imported here" */
    /* [sema] (sema/module.h) */
    struct Scope *scope;  /* the module scope: its top-level values and types */
    Map funcs;            /* its function namespace (StrId -> Symbol*: its
                             DECL_FUNC and DECL_EXTERN_FUNC names) */
    Map qualifiers;       /* StrId qualifier -> Decl* (its first active
                             DECL_IMPORT with that qualifier) */
} AstModule;

/* M6: a whole program (§2 "translation unit model"): every module reached
 * from the root through active imports, each loaded and emitted exactly
 * once, in a deterministic load order (driver/loader.h). Sema and lowering
 * take the program; the program-wide vecs below are the INDEX SPACE of
 * Symbol.index for top-level symbols (scope.h "M6"), so for a one-module
 * program they equal the module's own vecs (M0-M5 meaning unchanged). */
typedef struct AstProgram {
    AstModule **modules;  /* vec, load order; modules[0] is the root */
    AstModule *root;
    /* ast_program_index: the concatenation, in module load order, of each
     * module's vec (after comptime_apply merged the taken arms) */
    Decl **funcs;         /* DECL_MAIN / DECL_FUNC (AstModule.decls) */
    Decl **globals;       /* DECL_VAR (AstModule.globals) */
    Decl **types;         /* DECL_RECORD / DECL_ENUM / DECL_TYPEDEF */
    Decl **externs;       /* DECL_EXTERN_FUNC / DECL_EXTERN_VAR */
} AstProgram;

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

/* M6 (ast.c): a one-module program around m (m->is_root, index 0), indexed.
 * The M0-M5 entry points (sema_check, lower_program on one AstModule) are
 * this plus the program entry points. */
AstProgram *ast_program_single(Arena *a, AstModule *m);
/* M6 (ast.c): (re)build p->funcs / globals / types / externs from the
 * modules, in load order, and set Decl.module (where NULL) and
 * AstModule.index. Call after every comptime_apply and before sema. */
void ast_program_index(Arena *a, AstProgram *p);

/* --emit=ast: deterministic S-expression dump (ast_dump.c), e.g.
 *     (module "hello.arnoldc"
 *       (main @1:1
 *         (print @2:1 (string "hello world"))))
 * One node per line, two-space indentation, "@line:col" of the node's span
 * start, strings escaped with ESC_SHOW. */
void ast_dump(const AstModule *m, StrBuf *out);

#endif
