/* lir.h - lowered IR (§2, §3.1): structured three-address code with typed
 * temps. LExpr trees have NO side effects (constants, temps, locals and pure
 * operators); everything with an effect (calls, prints, reads, stores,
 * control transfer) is an LStmt, so evaluation order is explicit. The one
 * exception is integer BIN_DIV / BIN_MOD, which may PANIC (division by zero)
 * but have no other effect: lowering puts each one in its own LS_SET_TEMP
 * whose span is the source line to blame (the panic reports that line via
 * #line + __LINE__).
 *
 * Built by lower.c / lower_expr.c, printed by lir_dump.c, consumed by
 * emit_c.c. All nodes are arena-allocated.
 *
 * M1 LOWERING CONTRACT (input: an AstModule for which sema_check returned
 * true; see sema.h G1-G7. Lowering never reports user errors and never
 * looks at the dialect.)
 *   functions  one LFunc per Decl, in m->decls order (main included, at its
 *              source position); LProgram.main = the LFunc of m->main;
 *              LProgram.legacy_entry = the LFunc of m->legacy_entry;
 *              LProgram.load_failure = m->load_failure (interned).
 *              Calls may target later functions: create every LFunc (name,
 *              ret, params) before lowering any body. ret = LT_I32 if
 *              returns_value else LT_VOID (main: LT_VOID; emit_c's C main
 *              returns 0).
 *   locals     for i in FuncDecl.locals: lir_add_local(..., locals[i]->name,
 *              LT_I32, decl_span, kind == SYM_PARAM) in order, so
 *              LLocalId == Symbol.index; nparams = vec_len(params). C locals
 *              are function-wide and zero-initialised (emit_c), which is
 *              what both scoping dialects need.
 *   values     every legacy value is LT_I32. EXPR_INT -> lir_int(LT_I32,
 *              (uint64_t)int_lit.value); EXPR_BOOL -> (i32 1) / (i32 0);
 *              EXPR_NAME -> LE_LOCAL sym->index.
 *   chain      x = init OP1 a1 OP2 a2 ... folds strictly top to bottom:
 *              %t := init (fresh temp) ; then per step a fresh temp
 *              %t' := (OPk i32 %t ak): ONE LS_SET_TEMP per step, with the
 *              step's span; then LS_SET_LOCAL x := last temp (statement
 *              span). + - * wrap
 *              (emit_c computes in uint64_t); / % are checked (ar_div_i32 /
 *              ar_mod_i32: zero panics, INT_MIN / -1 == INT_MIN,
 *              INT_MIN % -1 == 0, % has the dividend's sign); == and > are
 *              LT_BOOL LE_BINARY wrapped in lir_conv(LT_I32, ...) (0/1);
 *              KNOCK KNOCK / CONSIDER THAT A DIVORCE are LE_BINARY
 *              BIN_LAND / BIN_LOR of type LT_BOOL over the two i32
 *              operands (C truthiness, short-circuit is unobservable on
 *              pure operands), wrapped in lir_conv(LT_I32, ...).
 *   print      EXPR_STRING -> LS_PRINT_STR; atom -> LS_PRINT_INT (i32
 *              prints in decimal); then LS_PRINT_NEWLINE. Both with the
 *              statement span.
 *   if         LS_BRANCH cond Lthen Lelse ; Lthen: ; then ; LS_JUMP Lend ;
 *              Lelse: ; else ; Lend:   (without else: Lelse is Lend).
 *   while      Lhead: ; LS_BRANCH cond Lbody Lend ; Lbody: ; body ;
 *              LS_JUMP Lhead ; Lend:
 *              cond is the atom's LExpr (any integer type: nonzero = true).
 *              Create ONLY labels that some LS_JUMP/LS_BRANCH targets:
 *              unused C labels break -Wall -Werror.
 *   call       args are the atoms' LExprs in source order. dst = a fresh
 *              LT_I32 temp when there is a MARS target (then LS_SET_LOCAL
 *              target := dst), else 0 (a returned value is discarded).
 *              callee = the LFunc of callee->sym (index into m->decls).
 *   read-int   LS_READ_INT dst (fresh i32 temp, then LS_SET_LOCAL target)
 *              or dst = 0 to read and discard.
 *   return     LS_RETURN with the atom's LExpr or NULL.
 *   end        every function ends with an LS_RETURN at close_span: value
 *              (i32 1) when returns_value (the legacy ICONST_1/IRETURN
 *              quirk, §4.6, whether or not implicit_return is set), NULL
 *              otherwise.
 *   spans      every LStmt carries the span of the source line it comes
 *              from; emit_c turns it into `#line N "file"`.
 */
#ifndef ARNOLDC_LIR_LIR_H
#define ARNOLDC_LIR_LIR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "front/ast.h"
#include "front/source.h"
#include "util/arena.h"
#include "util/intern.h"
#include "util/map.h"
#include "util/strbuf.h"
#include "util/vec.h"

struct Compiler;

/* Scalar LIR types. Later milestones add aggregate types via `const struct
 * Type *` from sema; scalar kinds stay. */
typedef enum LType {
    LT_VOID,
    LT_BOOL,
    LT_I8, LT_I16, LT_I32, LT_I64,
    LT_U8, LT_U16, LT_U32, LT_U64,
    LT_F32, LT_F64,
    LT_PTR,
    LT_COUNT_
} LType;

static inline bool ltype_is_signed(LType t) { return t >= LT_I8 && t <= LT_I64; }
static inline bool ltype_is_unsigned(LType t) { return t >= LT_U8 && t <= LT_U64; }
static inline bool ltype_is_int(LType t) { return t >= LT_I8 && t <= LT_U64; }
/* C spelling used by emit_c: "int32_t", "bool", "void", ... */
const char *ltype_c_name(LType t);  /* emit_c.c */
const char *ltype_name(LType t);    /* "i32", ... (lir_dump.c) */

typedef uint32_t LTempId;   /* 1-based within a function; 0 = none */
typedef uint32_t LLocalId;  /* index into LFunc.locals */
typedef uint32_t LLabelId;  /* 1-based within a function */

typedef struct LExpr LExpr;

typedef enum LExprKind {
    LE_INT,     /* imm: integer constant (bits, interpreted per type) */
    LE_TEMP,    /* temp */
    LE_LOCAL,   /* local (reads a local/param) */
    LE_UNARY,   /* un: pure operator */
    LE_BINARY,  /* bin: pure operator; division/modulo/shift lower to the
                   ar_* helpers in emit_c, comparisons and BIN_LAND/BIN_LOR
                   yield LT_BOOL. `type` is the RESULT type; for + - * / %
                   both operands have that type too. Operands of comparisons
                   and logical operators share one integer type (LAND/LOR:
                   any integer or bool; nonzero = true). */
    LE_CONV     /* conv: value conversion of conv.a to `type` (integer/bool
                   to integer: C modulo conversion; to bool: != 0). M1 uses
                   it for bool -> i32 (comparison and logical results). */
} LExprKind;

struct LExpr {
    LExprKind kind;
    LType type;
    union {
        uint64_t imm;
        LTempId temp;
        LLocalId local;
        struct { UnaryOp op; LExpr *a; } un;
        struct { BinOp op; LExpr *a; LExpr *b; } bin;
        struct { LExpr *a; } conv;
    };
};

typedef enum LStmtKind {
    LS_PRINT_STR,     /* print_str: ar_print_str(bytes, len) */
    LS_PRINT_INT,     /* print_int: ar_print_i64 / ar_print_u64 by value->type */
    LS_PRINT_NEWLINE, /* ar_print_newline() */
    LS_RETURN,        /* ret: value NULL for void */
    LS_SET_TEMP,      /* set_temp: temp := value (each temp assigned once) */
    LS_SET_LOCAL,     /* set_local: local := value */
    LS_CALL,          /* call: [dst :=] callee(args...); dst 0 = no result kept.
                         args are pure LExprs, evaluated left to right; arg
                         count == callee->nparams */
    LS_READ_INT,      /* read_int: dst := ar_read_int(file, line); dst 0 =
                         read and discard */
    LS_LABEL,         /* label (must be the target of some jump/branch) */
    LS_JUMP,          /* label: goto */
    LS_BRANCH,        /* branch: if (cond) goto if_true; else goto if_false;
                         cond: any integer or bool LExpr, nonzero = true */
    LS_PANIC          /* panic: ar_panic(kind, file, line, msg) */
} LStmtKind;

typedef struct LFunc LFunc;

typedef struct LStmt {
    LStmtKind kind;
    Span span;        /* source position, emitted as #line */
    union {
        struct { StrId bytes; size_t len; } print_str;
        struct { LExpr *value; } print_int;
        struct { LExpr *value; } ret;
        struct { LTempId dst; LExpr *value; } set_temp;
        struct { LLocalId dst; LExpr *value; } set_local;
        struct { LTempId dst; const LFunc *callee; LExpr **args; /* vec */ } call;
        struct { LTempId dst; } read_int;
        LLabelId label;
        struct { LExpr *cond; LLabelId if_true; LLabelId if_false; } branch;
        struct { int kind; /* AR_PANIC_* */ StrId msg; } panic;
    };
} LStmt;

typedef struct LVar {
    StrId name;       /* source name */
    LType type;
    Span span;
    bool is_param;
    uint32_t dup;     /* 0: first local of this name in the function, emitted
                         as v_<name> (mangle_local); k > 0: the (k+1)-th
                         (block-scoped redeclaration in a sibling block),
                         emitted as a_l<id>_<name>. Set by lir_add_local. */
} LVar;

struct LFunc {
    StrId name;       /* source name; NULL for main */
    bool is_main;     /* IT'S SHOWTIME */
    LType ret;        /* LT_VOID for main in M0 */
    Span span;
    LVar *locals;     /* vec: params first (is_param), then locals */
    Map local_names;  /* lir_add_local: StrId -> uint32_t * count of locals with
                         that name so far (O(1) LVar.dup; arena == NULL until
                         the first local) */
    size_t nparams;
    LType *temp_types;/* vec indexed by LTempId; slot 0 unused */
    uint32_t nlabels;
    LStmt **body;     /* vec */
};

typedef struct LProgram {
    const SourceFile *src;   /* main source (for #line file names) */
    const char *module_path; /* mangling module path of the main file ("" in M0) */
    LFunc **funcs;           /* vec, in source order (main included) */
    LFunc *main;             /* NULL if there is no IT'S SHOWTIME */
    LFunc *legacy_entry;     /* no IT'S SHOWTIME: the method `main` the C main
                                calls (with 0 for every parameter), from
                                AstModule.legacy_entry; NULL otherwise */
    StrId load_failure;      /* AstModule.load_failure (--std=t1): the C main
                                panics with it (AR_PANIC_LEGACY_LOAD) before
                                calling anything; NULL otherwise */
    Span load_failure_span;
} LProgram;

/* ---- construction helpers (inline so every phase can build LIR) ---------- */

static inline LExpr *lir_int(Arena *a, LType t, uint64_t bits) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_INT;
    e->type = t;
    e->imm = bits;
    return e;
}
static inline LStmt *lir_stmt(Arena *a, LFunc *f, LStmtKind kind, Span span) {
    LStmt *s = ARENA_NEW(a, LStmt);
    s->kind = kind;
    s->span = span;
    vec_push(a, f->body, s);
    return s;
}
static inline LTempId lir_new_temp(Arena *a, LFunc *f, LType t) {
    if (vec_len(f->temp_types) == 0) vec_push(a, f->temp_types, LT_VOID); /* slot 0 */
    vec_push(a, f->temp_types, t);
    return (LTempId)(vec_len(f->temp_types) - 1);
}
static inline LLabelId lir_new_label(LFunc *f) { return ++f->nlabels; }

/* Append a local (params first, in order: also bump f->nparams yourself or
 * set it after adding them). Returns its LLocalId (== index in f->locals).
 * Computes LVar.dup by name (interned pointers) so two block-scoped `x`
 * get distinct C names; a per-function name -> count map keeps this O(1),
 * so a function with n locals lowers in O(n). */
static inline LLocalId lir_add_local(Arena *a, LFunc *f, StrId name, LType t, Span span, bool is_param) {
    LVar v;
    uint32_t *count;
    if (!f->local_names.arena) map_init(&f->local_names, a);
    count = (uint32_t *)map_get(&f->local_names, name);
    if (!count) {
        count = ARENA_NEW(a, uint32_t);
        *count = 0;
        map_put(&f->local_names, name, count);
    }
    v.name = name;
    v.type = t;
    v.span = span;
    v.is_param = is_param;
    v.dup = (*count)++;
    vec_push(a, f->locals, v);
    return (LLocalId)(vec_len(f->locals) - 1);
}

static inline LExpr *lir_temp(Arena *a, const LFunc *f, LTempId t) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_TEMP;
    e->type = f->temp_types[t];
    e->temp = t;
    return e;
}
static inline LExpr *lir_local(Arena *a, const LFunc *f, LLocalId id) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_LOCAL;
    e->type = f->locals[id].type;
    e->local = id;
    return e;
}
static inline LExpr *lir_binary(Arena *a, BinOp op, LType result, LExpr *x, LExpr *y) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_BINARY;
    e->type = result;
    e->bin.op = op;
    e->bin.a = x;
    e->bin.b = y;
    return e;
}
static inline LExpr *lir_conv(Arena *a, LType to, LExpr *x) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_CONV;
    e->type = to;
    e->conv.a = x;
    return e;
}

/* Lower a module that passed sema_check (see the contract above). Never
 * NULL; reports E0199 for constructs not lowered yet in this milestone
 * (M2+ node kinds). lower.c. */
LProgram *lower_program(struct Compiler *c, const AstModule *m);

/* --emit=lir (lir_dump.c), deterministic text, e.g.
 *     func main() void
 *       print_str "hello world"   ; 2:1
 *       print_newline             ; 2:1
 *       return
 */
void lir_dump(const LProgram *p, StrBuf *out);

#endif
