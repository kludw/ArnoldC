/* lir.h - lowered IR (§2, §3.1): structured three-address code with typed
 * temps. LExpr trees have NO side effects (constants, temps, locals and pure
 * operators); everything with an effect (calls, prints, reads, stores,
 * control transfer) is an LStmt, so evaluation order is explicit. The one
 * exception is integer BIN_DIV / BIN_MOD, which may PANIC (division by zero)
 * but have no other effect: lowering puts each one in its own LS_SET_TEMP,
 * and the panic reports the operator's position (bin.span: line and column,
 * §7; without a span, the statement's #line and column 0).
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
 *              returns 0). (M3: from FuncDecl.sig, see below; this rule
 *              remains for hand-built ASTs without a signature.)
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
/*
 * M2 LOWERING CONTRACT (input: sema.h S1-S12 in addition to G1-G8; P4 owns
 * lower.c / lower_expr.c / emit_c.c and updates the M1 text above where M2
 * generalises it).
 *   types      every Expr has a concrete Type (S1); map it with ltype_of()
 *              (lower.c): bool -> LT_BOOL, i8..i64 -> LT_I8..LT_I64, isize ->
 *              LT_ISIZE, u8..u64 -> LT_U8..LT_U64, usize -> LT_USIZE. Locals
 *              get ltype_of(Symbol.type); legacy locals are LT_I32 as before.
 *   constants  an Expr with cv.known may be emitted as lir_int(type, cv.bits)
 *              (S2: every EXPR_INT and @min/@max is known).
 *   order      strictly left to right (§4.2): operands are lowered in source
 *              order; any operand that needs statements (a checked / or %,
 *              a short-circuit or ternary, from M3 a call) is evaluated into
 *              a fresh temp at its position, and every operand lowered
 *              BEFORE it that is not a constant is first saved into a temp
 *              too, so `a + (b / c)` cannot observe a later store.
 *   width      no promotion to int (§4.2): a narrow result is stored in a
 *              temp of its own LType; emit_c computes + - * in uint64_t and
 *              converts back, which truncates. Every LE_BINARY/LE_UNARY of an
 *              integer type therefore yields a value of exactly that type.
 *   div / mod  LE_BINARY BIN_DIV/BIN_MOD of any integer type, alone in its
 *              own LS_SET_TEMP, with bin.span = the operator's span (the
 *              panic column, §7): emit_c calls ar_div_<t>/ar_mod_<t>.
 *   shifts     LE_BINARY BIN_SHL/BIN_SHR: a's type == result type; b may be
 *              any integer type (the count; emit_c passes (uint64_t)b to
 *              ar_shl_<t>/ar_shr_<t>, which mask it).
 *   logical    BIN_LAND/BIN_LOR whose right operand lowers to statements
 *              (division, nested short-circuit with division, ternary) MUST
 *              short-circuit through branches into a bool temp; with a pure
 *              right operand an LE_BINARY of type LT_BOOL is fine.
 *   ternary    LS_BRANCH on the bool condition, each arm lowered into the
 *              same fresh temp, then a join label (no select LExpr).
 *   conv       EXPR_CONV and EXPR_CAST -> lir_conv(ltype_of(e->type), operand)
 *              (integer -> integer modulo; integer -> bool != 0; bool ->
 *              integer 0/1); an identity conversion may be dropped.
 *   assignment address, then value, then store (§4.2): for ASSIGN_COMPOUND
 *              / INC / DEC load the target into a temp FIRST, then lower the
 *              right-hand side, then LS_SET_LOCAL target := (op old rhs). In
 *              M2 every target is a local, so the order becomes observable
 *              only with calls (M3) and indexing/dereference (M4), but the
 *              LIR shape is fixed now.
 *   chains     as in M1 with the accumulator in ltype_of(target type) (S10).
 *   print      one LS_PRINT_STR / LS_PRINT_INT per argument in order, all
 *              with the statement span and the stream (LPRINT_STDOUT for
 *              TALK/WHISPER, LPRINT_STDERR for DILLON!), then LS_PRINT_NEWLINE
 *              on the same stream unless PRINT_NO_NEWLINE. LS_PRINT_INT of an
 *              LT_BOOL prints 1/0.
 *   else-if    the inner STMT_IF lowers like any if inside the else branch.
 *   spans      LStmt.span and LExpr bin.span carry the column; emit_c passes
 *              it to ar_panic / ar_div_* / ar_read_int as the `col` argument
 *              (source_line_col(...).col). ar_div_* / ar_mod_* also get the
 *              operator's line as a literal (an operator inside a multi-line
 *              parenthesised expression may sit below the statement's line).
 * AS IMPLEMENTED (P4, lower.c / lower_expr.c; the dumps in test_lower.c):
 *   - narrow (8/16-bit) results of + - * & | ^ << >> - ~ go into a temp of
 *     their type; / and % always get their own temp;
 *   - && / || with a right operand that needs statements: `set %r = a ;
 *     branch %r Lrhs Lend (|| swaps) ; Lrhs: ... ; set %r = b ; Lend:`;
 *   - sema's implicit int -> bool conversion of an if / while / ternary
 *     condition and of a legacy chain's && / || operand is dropped (both
 *     test integers for != 0 themselves), so legacy LIR is unchanged;
 *   - print and call arguments are all evaluated (left to right) before the
 *     first print / the call; an argument followed by one that needs
 *     statements is saved into a temp first;
 *   - constants are folded: any Expr with cv.known, and conversions of
 *     constants;
 *   - every pure tree lower_expr returns is at most LIR_MAX_EXPR_DEPTH tall
 *     (a taller one is evaluated into a temp at its own position), so deeply
 *     nested source expressions stay within the C compiler's limits.
 */
/*
 * M3 LOWERING CONTRACT (input: sema.h S1'-S25 in addition to the above;
 * lower.c - loops, switch and jumps included, per the §3.2 layout -
 * lower_expr.c, lir_dump.c and emit_c.c). The ONLY control-flow primitives are
 * still LS_LABEL / LS_JUMP / LS_BRANCH, plus LS_SWITCH (a jump table whose
 * every target is a label), LS_RETURN and LS_EXIT. Every loop exit and
 * every continue is an LS_JUMP to an explicit label, so emit_c never writes
 * `break` or `continue` (and in particular never inside a C `switch`).
 *   functions  every LFunc is created before any body (as in M1), now with
 *              ret = ltype_of(FuncDecl.sig->ret) (LT_VOID for void) and
 *              params / locals typed by their Symbol.type (floats
 *              included). main: ret LT_I32 when sig->ret is i32 (emit_c's C
 *              main returns its value), else LT_VOID (C main returns 0).
 *              The fall-off return at the end of a body is: `return 1` for
 *              a value-returning sig->legacy function (implicit_return
 *              quirk), `return 0` for main returning i32, a bare return for
 *              void functions; for any other value-returning function the
 *              end is unreachable (sema E0501), but C still needs a return:
 *              emit `return <zero of ret>` there (dead code).
 *   calls      EXPR_CALL anywhere: arguments are lowered left to right into
 *              pure LExprs, each one followed by an argument that needs
 *              statements being spilled first (lower_spill: every non-
 *              constant, LE_GLOBAL included, because a later call may
 *              write a global); then LS_CALL dst := callee(args) with dst a
 *              fresh temp of the callee's ret type (0 when ret is void or
 *              the value is discarded); the call's value is that temp.
 *              lower_needs_stmts(EXPR_CALL) is true. MARS targets (always a
 *              name in M3) are resolved before the arguments (§4.2 order;
 *              trivial for names) and stored after the call with lir_conv.
 *              An operand lowered BEFORE a call in the same expression is
 *              saved into a temp first (the M2 order rule, now observable:
 *              `g GET UP f()` where f writes the global g reads g first).
 *   floats     LT_F32 / LT_F64 values: LE_FLOAT constants (cv.f; NaN, +-inf
 *              and -0.0 exact), LE_BINARY + - * / % (BIN_DIV / BIN_MOD on
 *              floats never panic: no own temp needed, no span needed; %
 *              is fmod), comparisons (operands of one float type, result
 *              LT_BOOL, IEEE: NaN compares unequal), LE_UNARY UN_NEG.
 *              LE_CONV covers every float conversion (S19): f32 -> f64,
 *              f64 -> f32 (round to nearest), integer -> float (round to
 *              nearest), float -> integer (SATURATING: emit_c calls
 *              ar_f2i_<int>_<f32|f64>; never a bare C cast, which is
 *              undefined out of range). bool <-> float never occurs.
 *   globals    LProgram.globals[i] is AstModule.globals[i] (LGlobalId ==
 *              Symbol.index), constants included (is_const; never read:
 *              every use is folded, S17 - emit_c may skip them). init is
 *              NULL (zero) or an LE_INT / LE_FLOAT constant of the
 *              global's type. Reads are LE_GLOBAL, writes LS_SET_GLOBAL.
 *              A STMT_DECL with decl.is_const (local constant) lowers to
 *              nothing.
 *   while      without step: as M1. With ONE MORE REP:
 *                Lhead: branch cond Lbody Lend ; Lbody: body ;
 *                Lstep: <step assignment> ; jump Lhead ; Lend:
 *              continue -> Lstep, break -> Lend.
 *   do-while   Lbody: body ; Lcond: branch cond Lbody Lend ; Lend:
 *              continue -> Lcond, break -> Lend.
 *   counting   TWO WEEKS i: T FROM a UNTIL b BY s (§4.5; T integer, s of
 *   loop       its own integer type S, s = 1 of type T without BY):
 *                %a := a (T) ; %b := b (T) ; %s := s (S)     left to right,
 *                                         each into its own temp (a constant
 *                                         may stay an LE_INT)
 *                [step not constant (by && !by->cv.known), whatever its
 *                 sign:] branch (%s == 0) Lz Lok ;
 *                  Lz: panic AR_PANIC_ZERO_STEP (span = by's span: the
 *                      column of the step expression) ; Lok:
 *                [step_sign == 0 (signed, not constant):]
 *                  branch (%s < 0) Ldown Lup  (both paths below, joined)
 *                [step_sign +1 / -1: only the up / down path]
 *                up   (s > 0): branch (%b <= %a) Lend Lcu ;
 *                  Lcu: %n := (u64)((u64)%b - (u64)%a - 1) / (u64)%s + 1
 *                down (s < 0): branch (%a <= %b) Lend Lcd ;
 *                  Lcd: %n := (u64)((u64)%a - (u64)%b - 1) / (0 - (u64)%s) + 1
 *                %k := (u64 0)
 *                Lhead: branch (%k == %n) Lend Lbody
 *                Lbody: i := (T)((u64)%a + %k * (u64)%s) ; body ;
 *                Lcont: %k := %k + 1 ; jump Lhead
 *                Lend:
 *              All of `(u64)x` are LE_CONV to LT_U64 (sign-extending a
 *              signed value, so `(u64)%b - (u64)%a` is the exact
 *              difference modulo 2^64, and the true difference of two
 *              values of one type fits in u64); the u64 division is by a
 *              nonzero value (an LE_BINARY BIN_DIV of LT_U64 in its own
 *              LS_SET_TEMP as usual). The trip count never overflows and
 *              the loop never runs forever near a type's maximum (`i: u8
 *              FROM 250 UNTIL 255 BY 10` runs once with i = 250). Assigning
 *              to i in the body does not change the trip count. continue
 *              -> Lcont, break -> Lend. %n and %k are temps assigned more
 *              than once (allowed for loop control, see LS_SET_TEMP).
 *   switch     the value is lowered once into a temp (or constant), then
 *              LS_SWITCH value {case bits -> Lcase_i ...} default -> Ldef
 *              (or Lend without YOU LACK DISCIPLINE); each arm: Lcase_i:
 *              body ; jump Lend. A case with several values (MY DADDY IS
 *              1, 2) has one label and several LCase entries. Break /
 *              continue inside an arm are jumps to the enclosing LOOP's
 *              labels (S15), never to Lend.
 *   jumps      STMT_BREAK / STMT_CONTINUE -> LS_JUMP to the labels lowering
 *              created for jump.target (keyed by the target Stmt* or by
 *              loop.loop_id).
 *   return     LS_RETURN with the value (already of the function's type,
 *              S14) or NULL.
 *   exit       I WON'T BE BACK code -> LS_EXIT (code: an i32 LExpr, (i32 0)
 *              when absent): emit_c calls ar_exit(code), which flushes
 *              stdout and exits; nothing after it runs.
 *   print      a float argument -> LS_PRINT_FLOAT (ar_print_f32 / _f64 or
 *              ar_write_f32 / _f64 on the stream): shortest round-trip.
 *   labels     unchanged rule: create ONLY labels that some LS_JUMP,
 *              LS_BRANCH or LS_SWITCH targets (an unused C label breaks
 *              -Wall -Werror), e.g. no Lcont when nothing continues the
 *              loop and the increment can follow the body directly.
 * AS IMPLEMENTED (lower.c, lower_expr.c; dumps and runs in
 * test_lower.c sections 11-13 and M3_RUNS):
 *   - continue labels (Lstep, Lcond, Lcont) are created by the first
 *     continue that targets the loop (Lowerer.loops stack, matched by the
 *     jump.target Stmt*); a plain while continues at Lhead;
 *   - counting loop: %a / %b / %s are saved into temps unless constant; the
 *     zero check exists iff BY is present and not cv.known; an unsigned
 *     step type counts as step_sign +1; each direction's u64 division goes
 *     into its own temp (%q), then %n := %q + 1; the header's statements
 *     carry the TWO WEEKS line's span, the LS_PANIC the BY expression's,
 *     the increment and the back jump the CHILL line's;
 *   - the switch value is saved into a temp unless it is a constant (also
 *     when it is a local); case bits are normalised at the value's LType;
 *   - a while step is lowered by lower_stmt (its own span: the tail after
 *     ONE MORE REP); a do-while condition carries the DO IT AGAIN span;
 *   - MARS targets and assignment targets may be globals (LTarget); a
 *     compound / ++ / -- on a global loads it into a temp first;
 *   - float / and % are pure LE_BINARYs (no temp); ++ / -- of a float adds
 *     (T 1.0); a float local without initialiser is set to (T 0);
 *   - the only LS_PANIC kind lowering creates is LIR_PANIC_ZERO_STEP.
 * DUMP (lir_dump.c): globals first ("global|const <type> @name [= <const>]"
 * and a blank line), @name for LE_GLOBAL, (f64 0.1) for LE_FLOAT (shortest
 * %g that reads back; nan inf -inf -0), print_float [stderr] e, set @g = e,
 * switch e [k -> Ln, ...] default Lm, exit e.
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
struct Type;

/* Scalar LIR types. Later milestones add aggregate types via `const struct
 * Type *` from sema; scalar kinds stay. */
typedef enum LType {
    LT_VOID,
    LT_BOOL,
    LT_I8, LT_I16, LT_I32, LT_I64, LT_ISIZE,   /* isize: ptrdiff_t */
    LT_U8, LT_U16, LT_U32, LT_U64, LT_USIZE,   /* usize: size_t */
    LT_F32, LT_F64,
    LT_PTR,
    LT_COUNT_
} LType;

static inline bool ltype_is_signed(LType t) { return t >= LT_I8 && t <= LT_ISIZE; }
static inline bool ltype_is_unsigned(LType t) { return t >= LT_U8 && t <= LT_USIZE; }
static inline bool ltype_is_int(LType t) { return t >= LT_I8 && t <= LT_USIZE; }
static inline bool ltype_is_float(LType t) { return t == LT_F32 || t == LT_F64; }
/* Width in bits (bool 8; isize/usize 64 on every supported target). */
static inline unsigned ltype_bits(LType t) {
    switch (t) {
    case LT_BOOL: case LT_I8: case LT_U8: return 8;
    case LT_I16: case LT_U16: return 16;
    case LT_I32: case LT_U32: case LT_F32: return 32;
    case LT_I64: case LT_U64: case LT_ISIZE: case LT_USIZE: case LT_F64: case LT_PTR: return 64;
    case LT_VOID: case LT_COUNT_: break;
    }
    return 0;
}
/* C spelling used by emit_c: "int32_t", "bool", "ptrdiff_t", "size_t", ... */
const char *ltype_c_name(LType t);  /* emit_c.c */
const char *ltype_name(LType t);    /* "i32", "isize", ... (lir_dump.c; also the
                                       ar_div_<name> helper suffix) */
/* The LType of a sema type (types.h): bool, every integer type and (M3)
 * f32 / f64; LT_VOID for void; anything else (pseudo types: a sema
 * guarantee was broken) is LT_VOID too. lower.c. */
LType ltype_of(const struct Type *t);

typedef uint32_t LTempId;   /* 1-based within a function; 0 = none */
typedef uint32_t LLocalId;  /* index into LFunc.locals */
typedef uint32_t LLabelId;  /* 1-based within a function */
typedef uint32_t LGlobalId; /* M3: index into LProgram.globals (== the
                               Symbol.index of its SYM_GLOBAL / SYM_CONST) */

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
    LE_CONV,    /* conv: value conversion of conv.a to `type` (integer/bool
                   to integer: C modulo conversion; to bool: != 0). M1 uses
                   it for bool -> i32 (comparison and logical results).
                   M3: float -> integer SATURATES (ar_f2i_*, NaN -> 0);
                   integer -> float and f64 -> f32 round to nearest; f32 ->
                   f64 is exact; never bool <-> float. */
    /* M3 */
    LE_FLOAT,   /* fimm: float constant of type LT_F32 / LT_F64 (an f32
                   value is exactly representable as float) */
    LE_GLOBAL   /* global: reads a global variable (LProgram.globals) */
} LExprKind;

struct LExpr {
    LExprKind kind;
    LType type;
    uint32_t depth;  /* height of this tree: 1 for a leaf, set by the lir_*
                        constructors below (0 in a hand-zeroed node). Lowering
                        spills any expression taller than LIR_MAX_EXPR_DEPTH
                        into a temp, so the emitted C never nests deeper than
                        C compilers accept (clang: 256 brackets). */
    union {
        uint64_t imm;
        double fimm;     /* M3: LE_FLOAT */
        LGlobalId global;/* M3: LE_GLOBAL */
        LTempId temp;
        LLocalId local;
        struct { UnaryOp op; LExpr *a; } un;
        struct {
            BinOp op;
            LExpr *a;
            LExpr *b;
            Span span;  /* M2: the operator's source span (none if unknown):
                           the panic position of BIN_DIV / BIN_MOD */
        } bin;
        struct { LExpr *a; } conv;
    };
};

/* Tallest pure LExpr tree lowering hands to emit_c (lower_expr spills a
 * taller one into a temp; emit_c writes at most 3 bracket levels per node). */
#define LIR_MAX_EXPR_DEPTH 24u

static inline uint32_t lir_depth_of(const LExpr *e) { return e ? e->depth : 0; }

/* Output stream of the print statements (0 = stdout, so zeroed LStmts keep
 * the M1 meaning). */
typedef enum LPrintStream { LPRINT_STDOUT = 0, LPRINT_STDERR = 1 } LPrintStream;

typedef enum LStmtKind {
    /* emit_c prints to stdout through the runtime's ar_print_* shorthands
     * (arnold_rt_api.h: ar_write_*(AR_STREAM_STDOUT, ...)) and to stderr
     * through ar_write_*(AR_STREAM_STDERR, ...). */
    LS_PRINT_STR,     /* print_str: ar_print_str / ar_write_str(stream, bytes, len) */
    LS_PRINT_INT,     /* print_int: *_i64 / *_u64 by value->type (signed /
                         unsigned); LT_BOOL prints 1/0 */
    LS_PRINT_NEWLINE, /* print_nl: ar_print_newline / ar_write_newline(stream) */
    LS_RETURN,        /* ret: value NULL for void */
    LS_SET_TEMP,      /* set_temp: temp := value. Each temp is assigned once,
                         except the result temp of a short-circuit && / ||
                         or a ternary (M2), assigned once on each path to
                         its join label, and (M3) the loop-control temps of
                         a counting loop (trip count, counter), assigned on
                         every iteration. Temps are function-wide,
                         zero-initialised C locals, so this is safe. */
    LS_SET_LOCAL,     /* set_local: local := value */
    LS_CALL,          /* call: [dst :=] callee(args...); dst 0 = no result kept.
                         args are pure LExprs, evaluated left to right; arg
                         count == callee->nparams */
    LS_READ_INT,      /* read_int: dst := ar_read_int(file, line, col); dst 0 =
                         read and discard */
    LS_LABEL,         /* label (must be the target of some jump/branch) */
    LS_JUMP,          /* label: goto */
    LS_BRANCH,        /* branch: if (cond) goto if_true; else goto if_false;
                         cond: any integer or bool LExpr, nonzero = true */
    LS_PANIC,         /* panic: ar_panic(kind, file, line, col, msg); M3: the
                         runtime zero step of a counting loop
                         (AR_PANIC_ZERO_STEP, msg NULL, span = the BY
                         expression) */
    /* M3 */
    LS_PRINT_FLOAT,   /* print_float: ar_print_f32 / ar_print_f64 or
                         ar_write_f32 / ar_write_f64(stream, ...) by
                         value->type (shortest round-trip, §4.11) */
    LS_SET_GLOBAL,    /* set_global: global := value (value of the global's type) */
    LS_SWITCH,        /* sw: jump to the label of the LCase whose value equals
                         `value` (an integer or bool LExpr), else to
                         default_label (always set: the end label when the
                         switch has no default). Case values are distinct.
                         emit_c: `switch ((<int type>)v) { case K: goto L; ...
                         default: goto Ld; }` - every arm is a goto; a bool
                         value is cast to int (gcc -Wswitch-bool) */
    LS_EXIT           /* exit_: ar_exit(code); code is an LT_I32 LExpr */
} LStmtKind;

/* LS_PANIC kinds lowering creates: the AR_PANIC_* values of
 * runtime/arnold_rt_api.h (the compiler does not include that header). */
#define LIR_PANIC_ZERO_STEP 7 /* AR_PANIC_ZERO_STEP */

/* M3: one entry of an LS_SWITCH jump table. */
typedef struct LCase {
    uint64_t value;   /* the case constant in ExprConst.bits form at the
                         switch value's LType */
    LLabelId target;
} LCase;

typedef struct LFunc LFunc;

typedef struct LStmt {
    LStmtKind kind;
    Span span;        /* source position, emitted as #line */
    union {
        struct { StrId bytes; size_t len; LPrintStream stream; } print_str;
        struct { LExpr *value; LPrintStream stream; } print_int;
        struct { LPrintStream stream; } print_nl;
        struct { LExpr *value; } ret;
        struct { LTempId dst; LExpr *value; } set_temp;
        struct { LLocalId dst; LExpr *value; } set_local;
        struct { LTempId dst; const LFunc *callee; LExpr **args; /* vec */ } call;
        struct { LTempId dst; } read_int;
        LLabelId label;
        struct { LExpr *cond; LLabelId if_true; LLabelId if_false; } branch;
        struct { int kind; /* AR_PANIC_* */ StrId msg; } panic;
        /* M3 */
        struct { LExpr *value; LPrintStream stream; } print_float;
        struct { LGlobalId dst; LExpr *value; } set_global;
        struct { LExpr *value; LCase *cases; /* vec */ LLabelId default_label; } sw;
        struct { LExpr *code; } exit_;
    };
} LStmt;

/* M3: a global variable or constant (see "globals" in the M3 contract). */
typedef struct LGlobal {
    StrId name;       /* source name (mangled by emit_c like a module-level
                         name, so it can never clash with a function, a
                         local or a runtime symbol) */
    LType type;
    LExpr *init;      /* NULL: zero; else an LE_INT / LE_FLOAT of `type` */
    Span span;        /* the declaration */
    bool is_const;    /* ICE TO SEE YOU: never referenced by LIR (folded) */
} LGlobal;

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
    LGlobal *globals;        /* M3: vec, AstModule.globals order (LGlobalId) */
} LProgram;

/* ---- construction helpers (inline so every phase can build LIR) ---------- */

static inline LExpr *lir_int(Arena *a, LType t, uint64_t bits) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_INT;
    e->type = t;
    e->depth = 1;
    e->imm = bits;
    return e;
}
/* M3: a float constant of type t (LT_F32 / LT_F64). */
static inline LExpr *lir_float(Arena *a, LType t, double v) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_FLOAT;
    e->type = t;
    e->depth = 1;
    e->fimm = v;
    return e;
}
/* M3: a read of global g (type taken from the program's table). */
static inline LExpr *lir_global(Arena *a, const LProgram *p, LGlobalId g) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_GLOBAL;
    e->type = p->globals[g].type;
    e->depth = 1;
    e->global = g;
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
    e->depth = 1;
    e->temp = t;
    return e;
}
static inline LExpr *lir_local(Arena *a, const LFunc *f, LLocalId id) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_LOCAL;
    e->type = f->locals[id].type;
    e->depth = 1;
    e->local = id;
    return e;
}
static inline LExpr *lir_binary(Arena *a, BinOp op, LType result, LExpr *x, LExpr *y) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_BINARY;
    e->type = result;
    e->depth = 1 + (lir_depth_of(x) > lir_depth_of(y) ? lir_depth_of(x) : lir_depth_of(y));
    e->bin.op = op;
    e->bin.a = x;
    e->bin.b = y;
    return e;
}
/* A binary LExpr that remembers its operator span (M2: required for
 * BIN_DIV / BIN_MOD so the panic reports the column). */
static inline LExpr *lir_binary_at(Arena *a, BinOp op, LType result, LExpr *x, LExpr *y, Span op_span) {
    LExpr *e = lir_binary(a, op, result, x, y);
    e->bin.span = op_span;
    return e;
}
static inline LExpr *lir_unary(Arena *a, UnaryOp op, LType t, LExpr *x) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_UNARY;
    e->type = t;
    e->depth = 1 + lir_depth_of(x);
    e->un.op = op;
    e->un.a = x;
    return e;
}
static inline LExpr *lir_conv(Arena *a, LType to, LExpr *x) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_CONV;
    e->type = to;
    e->depth = 1 + lir_depth_of(x);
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
