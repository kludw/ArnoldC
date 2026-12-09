/* lir.h - lowered IR (§2, §3.1): structured three-address code with typed
 * temps. LExpr trees have NO side effects (constants, temps, locals and pure
 * operators); everything with an effect (calls, prints, reads, stores,
 * control transfer) is an LStmt, so evaluation order is explicit.
 *
 * M0 uses only: LS_PRINT_STR, LS_PRINT_INT, LS_PRINT_NEWLINE, LS_RETURN and
 * LE_INT. The other kinds exist so M1 lowering (chains, if/while via labels
 * and branches, calls, read-int, checked division) extends the IR rather than
 * redesigning it. Built by lower.c, printed by lir_dump.c, consumed by
 * emit_c.c. All nodes are arena-allocated.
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
    LE_BINARY   /* bin: pure operator; division/modulo/shift lower to the
                   ar_* helpers in emit_c, comparisons yield LT_BOOL */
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
    };
};

typedef enum LStmtKind {
    LS_PRINT_STR,     /* print_str: ar_print_str(bytes, len) */
    LS_PRINT_INT,     /* print_int: ar_print_i64 / ar_print_u64 by value->type */
    LS_PRINT_NEWLINE, /* ar_print_newline() */
    LS_RETURN,        /* ret: value NULL for void */
    LS_SET_TEMP,      /* set_temp: temp := value (each temp assigned once) */
    LS_SET_LOCAL,     /* set_local: local := value */
    LS_CALL,          /* call: [dst :=] callee(args...) */
    LS_READ_INT,      /* read_int: dst := ar_read_int(file, line) */
    LS_LABEL,         /* label */
    LS_JUMP,          /* label: goto */
    LS_BRANCH,        /* branch: if (cond) goto if_true; else goto if_false */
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
    StrId name;       /* source name (emitted as v_<name> via mangle_local) */
    LType type;
    Span span;
    bool is_param;
} LVar;

struct LFunc {
    StrId name;       /* source name; NULL for main */
    bool is_main;     /* IT'S SHOWTIME */
    LType ret;        /* LT_VOID for main in M0 */
    Span span;
    LVar *locals;     /* vec: params first (is_param), then locals */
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

/* Lower a parsed (and, from M1, checked) module. Never NULL; reports E0199
 * for constructs not lowered yet in this milestone. lower.c. */
LProgram *lower_program(struct Compiler *c, const AstModule *m);

/* --emit=lir (lir_dump.c), deterministic text, e.g.
 *     func main() void
 *       print_str "hello world"   ; 2:1
 *       print_newline             ; 2:1
 *       return
 */
void lir_dump(const LProgram *p, StrBuf *out);

#endif
