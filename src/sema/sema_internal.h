/* sema_internal.h - state and helpers shared by the sema passes (private to
 * src/sema/; the public contract is sema.h).
 *
 *   resolve.c      pass 1: collect methods + main (order-independent), M3:
 *                  function signatures, globals and constants (module
 *                  scope), pass 1b: constants in dependency order (E0213)
 *                  and global initialisers
 *   check_stmt.c   pass 2: function scopes, declarations, statements; M3:
 *                  loops, labels, break / continue, switch, exit, returns
 *   check_expr.c   typed expressions (M2): synthesis, untyped constants,
 *                  implicit conversions (EXPR_CONV), casts, @min/@max,
 *                  legacy literals (W0005 / t1 truncation), chains, calls
 *   consteval.c    constant folding of typed trees (Expr.cv) and W0311;
 *                  exact sign-magnitude arithmetic
 *   flow.c         pass 3: implicit `return 1` + W0502 (legacy functions),
 *                  M3: E0501 (typed functions), W0507 unreachable code;
 *                  pass 4 (--std=t1): the 1.x class-load verdict (W0506)
 *   sema.c         sema_check: drives the passes
 *
 * EXPRESSION CHECKING PROTOCOL (check_expr.c)
 *   1. sema_expr(s, e) synthesises e's type bottom-up. The result may be a
 *      pseudo type: TY_UNTYPED_INT / TY_UNTYPED_BOOL when every operand is
 *      an untyped constant (the tree is "pending"), TY_UNTYPED_STR for a
 *      string literal, TY_POISON after an error (silently accepted by every
 *      later check, so one cause gives one error).
 *   2. The statement then gives the value a destination:
 *        sema_coerce(s, &e, &target)   implicit conversion to a typed target
 *                                      (E0302), materialising a pending
 *                                      tree AT the target type (E0310 per
 *                                      out-of-range literal);
 *        sema_to_bool(s, &e, ...)      condition / logical operand (C
 *                                      truthiness; E0306 / E0303);
 *        sema_default(s, &e, wide)     no target: untyped -> int (prints:
 *                                      i64 / u64 for constants too wide).
 *      Each may replace *e by an EXPR_CONV wrapper (sema.h S3).
 *   3. sema_fold(s, e) (consteval.c) on every statement-level root: fills
 *      Expr.cv bottom-up and reports W0311 at most once per root.
 *
 * M3 ADDITIONS
 *   - Pending trees may be untyped floats (TY_UNTYPED_FLOAT); "pending"
 *     means any untyped int / bool / float type. THE KIND RULE (check_expr.c
 *     materialize_float): when a pending tree meets f32 / f64, each maximal
 *     subtree of untyped INTEGER kind (an operator over untyped integers
 *     only) is integer arithmetic folded exactly in 128 bits and converted
 *     to the float type once (E0316 for a division by zero in it, E0310
 *     beyond 128 bits; in place it becomes an EXPR_CONV with cv.known over
 *     itself shaped at i64 / u64, or, when a ternary condition or a shift
 *     count is known only at run time, an EXPR_CONV over the tree
 *     materialised at i64 / u64);
 *     the float-kind rest, when fully constant, is folded operation by
 *     operation at the float type (the root gets cv.known; sema.h S2'),
 *     E0310 when an operation on finite operands overflows it.
 *   - CONST CONTEXTS (IT CAN'T BE BARGAINED WITH and global initialisers, case labels):
 *     sema_const_expr. Sema.const_ctx is set while the expression is
 *     synthesised and converted: a name must be a constant (E0316
 *     otherwise), a call is E0316, and a pending integer tree is folded
 *     EXACTLY (128-bit two's complement, I128 below) before it is range-
 *     checked against its target (E0310): intermediate values never wrap.
 *     Typed operations still compute at their type, but where the M2 folder
 *     would warn W0311 a const context reports E0310 (the constant would
 *     not be the exact value). The root must fold (cv.known), else E0316
 *     at the innermost operation that does not (a division by zero, a
 *     runtime ternary condition).
 *   - Already-known nodes are not refolded (sema_fold skips a node whose
 *     cv.known is set, except leaves), so a pending root folded at
 *     materialisation keeps its exact / once-rounded value.
 *
 * M4 ADDITIONS ("POINT BLANK"; rules: sema.h "M4", S26-S41)
 *   check_decl.c   type expressions (iterative over the TypeExpr chain:
 *                  qualifiers E0340, void E0307, array sizes as constant
 *                  expressions E0316 / E0321 / E0330) and the constant-tree
 *                  check of non-scalar global initialisers (S36)
 *   check_expr.c   address-of / dereference, index, slice, member, brace
 *                  literals, @PLAIN ZERO, PUMPING IRON, REMEMBER IT FOR YOU
 *                  WHOLESALE, pointer operators, string-literal and @PLAIN
 *                  ZERO materialisation (S27), places (Expr.place, S28)
 *   check_stmt.c   writable targets (E0324 / E0325) for assignments, MARS
 *                  and YOU'VE JUST BEEN ERASED, printing (S39), W0509
 *   resolve.c      top-level declarations in dependency order over TWO
 *                  nodes per global (its type, then its initialiser), so
 *                  `p: *void YOU SET US UP &q` / `q: *void YOU SET US UP &p`
 *                  is no cycle; signatures are built AFTER the globals
 *                  (parameter types may use constants: `a: [N]i32`)
 *   - BRACE LITERALS have no type of their own: sema_expr reports E0332 for
 *     an EXPR_BRACE unless it is Sema.brace_ok, the root expression of a
 *     context with a target (typed initialiser, assignment right-hand
 *     side, argument, return value); that context's sema_coerce then types
 *     it against the target (an array type, else E0332), elements as
 *     TGT_ELEM targets (nested braces recursively).
 *   - @PLAIN ZERO and string literals synthesise TY_UNTYPED_ZERO /
 *     TY_UNTYPED_STR and are MATERIALISED at their target (sema_coerce,
 *     operands of == != / ternary branches, casts): the EXPR_ZERO /
 *     EXPR_STRING node simply gets the target type (through ternaries).
 *     No target: a string literal defaults to str (sema_default), @PLAIN
 *     ZERO is E0332.
 *   - CONST CONTEXTS and places: a name of a variable or global is E0316
 *     in a const context, except where only its ADDRESS or TYPE is used:
 *     the operand of & (through array indexes), the base of a member (.len
 *     of an array is a constant and never evaluates its base), and the
 *     root of a non-scalar global initialiser (an array global converted
 *     to a slice). Sema.const_place_ok carries that permission exactly one
 *     node down; sema_const_tree then accepts only the S36 shapes.
 *
 * M5 ADDITIONS (sema.h "M5")
 *   resolve.c      type declarations into Sema.types and the module scope
 *                  (E0214 / E0220 / E0317), then ONE dependency graph for
 *                  globals, records (REC / RF), enums (ENM), typedefs (TD /
 *                  TC / TR) and the signatures of functions used as values
 *                  (deps_walk's modes say which node a mention needs); cycle
 *                  reports E0213 / E0320 / E0314 (report_type_cycle)
 *   check_decl.c   user type names, fn types, SHAPES (sema_shape: a field's
 *                  type with pointer / slice / fn subtrees replaced by
 *                  stand-ins of the same layout), record fields and layout
 *                  (sema_layout_record / sema_finish_record), typedefs,
 *                  enum members (sema_fold_enum: earlier members are SYM_CONSTs
 *                  of the base type in a block scope of the body), @align
 *                  (sema_fold_align), E0322 opaque, constant trees (S54)
 *   check_expr.c   function values (value_func / function_value), E0219,
 *                  enum members (check_enum_member) and fields (check_field:
 *                  PL_UNALIGNED in @packed records), record literals
 *                  (check_record_lit), `T{...}`, indirect calls
 *                  (paren_callee / check_args), @align_of / @offset_of,
 *                  E0323 (report_packed), E0322 on opaque pointees
 *   check_stmt.c   E0217, @align on locals, enum switches, printing (S56)
 *   consteval.c    enums fold as their base integers (casts 'K' / 'M',
 *                  comparisons, ternaries)
 *   Array lengths are evaluated once per TYPEX_ARRAY (Sema.arr_counts): a
 *   field's type is looked at twice (shape and full type).
 *
 * M6 ADDITIONS (sema.h "M6"; one Sema for the whole program)
 *   sema.c         sema_check_program: the passes; sema_check(c, m) is the
 *                  one-module program. Sema.p is the program, Sema.m the
 *                  CURRENT module: every pass that moves to a declaration
 *                  calls sema_set_module(s, Decl.module) first, which
 *                  switches module_scope, funcs, types and the per-module
 *                  maps (ModSema). Symbol.index of top-level symbols and
 *                  Sema.tshape are program-wide (AstProgram's vecs).
 *   module.c       pass 0 (qualifiers: E0602 E0604 W0612 W0613, E0606) and
 *                  pass 1q (qualified names rewritten in place: S61; E0607
 *                  E0608), E0603 (sema_report_qualifier_clash)
 *   comptime.c     compile-time ifs (comptime.h), and the build constants
 *                  rewritten into literals by sema_expr (S62)
 *   resolve.c      program-wide collection and graph; extern signatures
 *                  (sema_build_extern: graph node or pass 1e), C-signature
 *                  rules, E0614 / E0623 (sema_check_ffi)
 *   check_decl.c   `q.T` (sema_type_name_sym), c_va_list only as the root of
 *                  an extern parameter's type (Sema.va_list_ok, E0621)
 *   check_expr.c   qualified names and callees, externs as values, variadic
 *                  calls (default promotions, S57), @va_arg / @va_rest (S58,
 *                  E0619 E0620 E0621), the c_char literal rule
 *   check_stmt.c   E0603 for locals and parameters, W0409 for *c_char,
 *                  build constants in print arguments
 *
 * M7 ADDITIONS (sema.h "M7")
 *   check_stmt.c   defers (defer_id, the permitted kinds), TRUST ME / panic
 *                  messages, STAY HERE statics (initialisers by the global
 *                  rules: sema_const_expr, and check_decl.c's addr_const
 *                  accepts the address of a static), for-in loops, labels
 *                  and gotos. Every block being checked has a BlockFrame
 *                  (Sema.bframes) holding its BlockInfo (parent, depth, the
 *                  index of the statement of the parent that contains it)
 *                  and the defers registered in it so far; labels
 *                  (LabelRec: Sema.labels / label_list) and gotos (GotoRec:
 *                  Sema.gotos) remember their BlockInfo and index, and the
 *                  gotos are resolved after the body (E0511 E0512 E0513
 *                  E0514): O(depth) per goto, next-declaration tables built
 *                  once per target block.
 *   flow.c         M7 terminators and W0507 rules, E0501 / implicit_return
 *                  by a monotone reachability graph over blocks, statements
 *                  and gotos (worklist propagation: linear, no recursion),
 *                  E0516 (sema_defer_copies: one iterative walk, O(1) per
 *                  exit with a difference array over the frame stack)
 *   consteval.c    pass 1x: static assertions (E0418 E0419 E0306)
 *   module.c       pass 1q also walks static assertions and M7 statements
 */
#ifndef ARNOLDC_SEMA_SEMA_INTERNAL_H
#define ARNOLDC_SEMA_SEMA_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler.h"
#include "front/ast.h"
#include "sema/conv.h"
#include "sema/scope.h"
#include "sema/sema.h"
#include "sema/types.h"
#include "util/map.h"
#include "util/vec.h"

typedef struct Sema {
    Compiler *c;
    AstModule *m;
    Dialect d;
    const TypeTable *tt;
    /* frequently used singletons */
    const Type *t_int;      /* i32 */
    const Type *t_bool;
    const Type *t_poison;
    const Type *t_uint;     /* untyped integer constant */
    const Type *t_ubool;    /* untyped boolean constant */
    const Type *t_ustr;     /* string literal */
    const Type *t_ufloat;   /* M3: untyped float constant */
    const Type *t_void;     /* M3: void (FuncSig.ret, calls of void functions) */
    const Type *t_f64;      /* M3 */
    Scope *module_scope;    /* id 0: M3 globals and top-level constants (M6: the
                               CURRENT module's, AstModule.scope) */
    Map *funcs;             /* FUNCTION namespace: StrId -> Symbol* (SYM_FUNC); M6:
                               the current module's (&AstModule.funcs) */
    uint32_t next_scope_id; /* next Scope.id (>= 1) */
    uint32_t next_block_id; /* next lexical block id (>= 1), Symbol.block_id */
    /* current function (pass 2) */
    Decl *fn;
    Scope *fn_scope;
    Scope *scope;           /* innermost scope */
    uint32_t *blocks;       /* vec: lexical block ids enclosing the statement
                               being checked, outermost first */
    /* literal context flags (check_expr.c) */
    bool paren_arg;         /* checking a CALL_PAREN argument: exempt from W0005 */
    bool legacy_atoms;      /* checking CALL_LEGACY atoms: every decimal literal is
                               a legacy literal even if the parser did not mark it */
    /* --std=t1 and the parser reported no error: sema reports E0109 for any
     * M2-only form that reached it (defensive; the parser owns E0109). */
    bool t1_guard;
    /* M3 */
    bool const_ctx;         /* checking a constant expression (sema_const_expr) */
    Stmt **loops;           /* vec: loop statements enclosing the statement
                               being checked, outermost first (current function) */
    uint32_t switch_depth;  /* switches enclosing it (E0508 help) */
    uint32_t next_loop_id;  /* LoopInfo.loop_id counter of the current function */
    Map labels;             /* current function: label StrId -> LabelRec* (M7:
                               every label, loop labels and STMT_LABELs alike;
                               E0211) */
    /* M4 */
    const Type *t_usize;
    const Type *t_isize;
    const Type *t_u8;
    const Type *t_str;      /* the TY_STR singleton */
    const Type *t_uzero;    /* @PLAIN ZERO (pseudo) */
    Expr *brace_ok;         /* the one EXPR_BRACE allowed to synthesise without a
                               target right now (see "M4 ADDITIONS") */
    const Expr *member_base; /* M6: the undeclared plain name being checked as the base of `x.m`
                                (E0202 then suggests a module qualifier) */
    bool const_place_ok;    /* const context: the expression being synthesised
                               may name a variable / global because only its
                               address or type is used (consumed by sema_expr) */
    uint32_t effects_seen;  /* calls and allocations checked so far (counted
                               so `f().len` on an array knows its base has
                               side effects to keep, as in Go) */
    bool array_len_ctx;     /* const context of an array length (sema_array_count):
                               "not a compile-time constant" is E0321 there (lead
                               decision (b)), E0316 in every other const context */
    /* M5 (see "M5 ADDITIONS") */
    Map *types;             /* StrId -> Symbol* (SYM_TYPE): the FIRST declaration of
                               each user type name (also when a clash kept it out
                               of the module scope: type position still finds it);
                               M6: the current module's (ModSema.types) */
    const Type **tshape;    /* per AstProgram.types index (M6: program-wide): the
                               SHAPE of a typedef's target (TC node), NULL until
                               computed */
    Map arr_counts;         /* TypeExpr* (TYPEX_ARRAY) -> ArrCount*: every array
                               length is evaluated (and reported) once */
    const Type *cur_enum;   /* the enum whose member values are being folded */
    const EnumMemberInfo *enum_partial; /* its members folded so far */
    uint32_t enum_npartial;
    Map bad_enums;          /* enum Type* -> non-NULL: its members failed (a cycle):
                               every member use is poison, silently */
    Map *unknown_types;     /* StrId -> non-NULL: names reported as unknown types
                               (E0305); a later `Name.MEMBER` with no declaration
                               of Name is poison, silently (one cause, one error);
                               M6: per module */
    Map *undeclared_bases;  /* StrId -> Expr*: the reverse: names reported E0202 as
                               the base of `Name.MEMBER` with no declaration at
                               all; a later type use of Name is poison, silently;
                               M6: per module */
    const Type *t_fnstub;   /* fn() void: the shape stand-in of a fn field */
    const Type *t_voidptr;  /* *void: the shape stand-in of a pointer field */
    const Type *t_u8slice;  /* []u8: the shape stand-in of a slice field */
    /* M6 (see "M6 ADDITIONS") */
    AstProgram *p;          /* the whole program (one module for sema_check) */
    struct ModSema *mods;   /* per AstModule.index: sema's per-module tables */
    bool va_list_ok;        /* the type expression being resolved is the DIRECT
                               type of an extern parameter: `c_va_list` allowed
                               there (and only at its root); consumed by
                               sema_type_expr_in */
    bool va_rest_ok;        /* the expression being synthesised is directly an
                               argument whose parameter type is c_va_list
                               (consumed by sema_expr, one node deep) */
    const BuildConfig *build; /* @os / @arch / @debug / @flag (comptime.h) */
    bool qualified;         /* pass 1q has run (TYPEX_NAME.sym of `q.T` is final) */
    const Type *t_cint;     /* c_int (default promotions) */
    const Type *t_clong;    /* c_long */
    const Type *t_cchar;    /* c_char */
    const Type *t_vlist;    /* c_va_list */
    /* M7 (see "M7 ADDITIONS"; check_stmt.c owns the record types) */
    uint32_t next_defer_id; /* defer.defer_id counter of the current function */
    uint32_t next_label_id; /* LabelTarget.label_id counter (loops and labels) */
    struct BlockFrame *bframes; /* vec: the blocks being checked, outermost first */
    struct LabelRec **label_list; /* vec: the current function's labels, source order */
    struct GotoRec *gotos;  /* vec: its SEE YOU AT THE PARTY statements (resolved
                               after the body: labels may follow the goto) */
    /* M8: bytes of static storage so far: the globals (resolve.c
     * check_static_size), then every STAY HERE static local as its
     * declaration is checked (check_stmt.c); E0341 once past
     * TYPE_MAX_STATIC_SIZE (static_reported) */
    uint64_t static_total;
    bool static_reported;
} Sema;

/* M6: sema's tables of one module (Sema.mods[AstModule.index]). The scope
 * and the function namespace live in the AstModule itself (scope.h "M6"). */
typedef struct ModSema {
    Map types;              /* Sema.types of this module */
    Map unknown_types;
    Map undeclared_bases;
    uint32_t fbase, gbase, tbase, xbase; /* offsets of the module's own vecs in
                               AstProgram.funcs / globals / types / externs */
} ModSema;

/* M6: make `m` the current module: Sema.m, module_scope, funcs, types and
 * the per-module maps (sema.c). Every pass that moves to a declaration of
 * another module calls it with Decl.module first. */
void sema_set_module(Sema *s, AstModule *m);
/* module.c: pass 1q (sema.h "M6 PASSES"): qualified names of every module. */
void sema_qualify_program(Sema *s);
/* module.c: E0603 when `name` (a value declared in the current module:
 * `what` = "a function", "a local variable", ...) is one of the file's
 * module qualifiers. true when reported. */
bool sema_report_qualifier_clash(Sema *s, const Ident *name, const char *what);
/* check_decl.c: the SYM_TYPE the TYPEX_NAME te names when it appears in
 * module m (a qualified `q.T`: te->sym from pass 1q), or NULL (a builtin
 * name, unknown, an error). */
Symbol *sema_type_name_sym(const Sema *s, const AstModule *m, const TypeExpr *te);
/* resolve.c (pass 1e): extern signatures and variables, the C-signature
 * rules of externs and @export functions, E0614 / E0623 (sema.h "M6
 * TYPING RULES"). */
void sema_check_ffi(Sema *s);
/* resolve.c: the FuncSig / type of one extern (graph node or pass 1e). */
void sema_build_extern(Sema *s, Decl *d);
/* check_expr.c: is a value of type t unchanged by C's default argument
 * promotions (a type `@va_arg` may read, a last fixed parameter of a
 * variadic definition may have)? *promoted (may be NULL) gets the type it
 * promotes to otherwise (c_int or f64), NULL when it cannot be passed to
 * `...` at all (str, slices, arrays, records). */
bool sema_promotion_stable(const Sema *s, const Type *t, const Type **promoted);
/* M6: the module of a declaration (Decl.module, else the current one). */
static inline AstModule *sema_decl_module(const Sema *s, const Decl *d) {
    return d && d->module ? d->module : s->m;
}

/* M5: a cached array length (sema_array_count of one TYPEX_ARRAY). */
typedef struct ArrCount {
    bool ok;
    uint64_t count;
} ArrCount;

/* The code of a "not a compile-time constant" error in the current const
 * context: E0321 inside an array length, E0316 elsewhere. */
static inline DiagCode sema_nonconst_code(const Sema *s) { return s->array_len_ctx ? DIAG_E0321 : DIAG_E0316; }

/* Display name of a function in legacy messages: the method name, or
 * "IT'S SHOWTIME" for main. */
const char *sema_func_name(const Decl *d);
static inline bool sema_stop(const Sema *s) { return diag_should_stop(&s->c->diag); }

/* resolve.c */
void sema_collect(Sema *s);
/* M4: every function's FuncSig (after sema_check_globals: parameter types
 * may use top-level constants). */
void sema_build_sigs(Sema *s);
/* Pass 1b (M3): every top-level constant and global, each after the
 * constants its initialiser mentions (E0213 for a cycle), otherwise in
 * source order. */
void sema_check_globals(Sema *s);
Symbol *sema_lookup_func(const Sema *s, StrId name);
/* W0205 when a function has the name of the value `name` declares; `what`
 * labels the declaration ("variable declared here"). */
void sema_warn_shadows_func(Sema *s, const Ident *name, const char *what);

/* check_stmt.c */
void sema_check_func(Sema *s, Decl *d);
/* Is the lexical block `block_id` one of those enclosing the current
 * statement? */
bool sema_block_is_open(const Sema *s, uint32_t block_id);

/* ---- check_expr.c ------------------------------------------------------------- */

/* Where a value goes (messages of E0302; the target's label and note). */
typedef enum TargetKind {
    TGT_ASSIGN,   /* GET TO THE CHOPPER x HERE IS MY INVITATION e, compound, chain */
    TGT_INIT,     /* HEY CHRISTMAS TREE x: T YOU SET US UP e */
    TGT_ARG,      /* DO IT NOW f a b / f(a, b): parameters are `int` */
    TGT_RETURN,   /* I'LL BE BACK e: the function's return type (M3: E0319) */
    TGT_RESULT,   /* GET YOUR ASS TO MARS x: the call's result goes into x */
    /* M3 */
    TGT_CASE,     /* MY DAD IS v: the switch value's type */
    TGT_BOUND,    /* TWO WEEKS i: T FROM a UNTIL b: the loop variable's type */
    /* M4 */
    TGT_ELEM      /* an element of a brace literal {e1, e2}: the element type
                     (an initialiser-like slot: a string literal may fill a
                     [N]u8 element) */
} TargetKind;

typedef struct Target {
    TargetKind kind;
    const Type *type;       /* concrete (or poison) */
    Span span;              /* labelled "this is `T`" (none: no label) */
    const Symbol *sym;      /* "`x` declared here" note (NULL: none) */
    const char *fname;      /* TGT_ARG / TGT_RETURN / TGT_RESULT: the method */
    const Param *param;     /* M3, TGT_ARG: the parameter (note at its name) */
    const Expr *place;      /* M9, TGT_ASSIGN: the assigned place when it is
                               not a plain name (NULL otherwise): E0302 adds
                               a help for `p[i]` with p a pointer to an array */
} Target;

/* Synthesise e's type (step 1 above); sets and returns e->type. */
const Type *sema_expr(Sema *s, Expr *e);
/* Convert the synthesised *pe to t->type (step 2). */
void sema_coerce(Sema *s, Expr **pe, const Target *t);
/* Convert the synthesised *pe to bool by C truthiness. `cond`: a statement or
 * ternary condition (E0306) rather than a logical operand (E0303); `what`
 * names the construct in messages ("`STICK AROUND`"). */
void sema_to_bool(Sema *s, Expr **pe, bool cond, const char *what);
/* Synthesise and convert a condition (sema_expr + sema_to_bool + fold). */
void sema_condition(Sema *s, Expr **pe, const char *what);
/* Give an untyped *pe its default type: int; with `wide` (print arguments,
 * cast operands' fallback) i64 or u64 when a literal does not fit int.
 * M3: an untyped float constant defaults to f64. */
void sema_default(Sema *s, Expr **pe, bool wide);
/* ---- check_decl.c (M4: type expressions) ------------------------------------- */
/* Resolve a type expression (E0305); NULL if unknown or invalid (TypeExpr.type
 * too). M4: the whole chain (pointers, arrays, slices, qualifiers), walked
 * iteratively; a qualifier at the top is E0340 here (`what_quals` names
 * the slot in the message: "a return type"). */
const Type *sema_type_expr(Sema *s, TypeExpr *te);
const Type *sema_type_expr_in(Sema *s, TypeExpr *te, const char *what_quals);
/* M3: the type of a value (variable, parameter, constant, cast target):
 * sema_type_expr plus E0307 for `void` (`what` names the slot, "a
 * variable"). NULL when te is NULL; the poison type after an error. M4: a
 * top-level qualifier is E0340 (see sema_object_type). */
const Type *sema_value_type(Sema *s, TypeExpr *te, const char *what);
/* M4: the declared type of an OBJECT (local variable, global, parameter):
 * as sema_value_type, but `const T` / `volatile T` at the top are allowed
 * and kept (the result may be qualified). */
const Type *sema_object_type(Sema *s, TypeExpr *te, const char *what);
/* M4: a non-scalar global initialiser (pointer, array, slice, str) after
 * conversion: is it a constant tree (sema.h S36)? Reports E0316 at the
 * first node that is not. */
bool sema_const_tree(Sema *s, Expr *e);
/* M3: check *pe as a CONSTANT expression (see "M3 ADDITIONS") converted to
 * t->type, or, when t is NULL, given its inferred type (untyped int -> int,
 * untyped float -> f64). Folds it; reports E0316 when it is not constant.
 * Returns the final type (poison after an error). */
const Type *sema_const_expr(Sema *s, Expr **pe, const Target *t);
/* M3: is t a value type of the language (bool, an integer, f32 / f64)? */
static inline bool sema_value_t(const Type *t) { return type_is_bool(t) || type_is_integer(t) || type_is_float(t); }
/* M5: a SCALAR constant type: sema_value_t or an enum (folded to cv.bits at
 * its base; IT CAN'T BE BARGAINED WITH, case labels and enum members accept it). */
static inline bool sema_scalar_t(const Type *t) { return sema_value_t(t) || type_is_enum(t); }

/* ---- M5 (check_decl.c / resolve.c) ------------------------------------------ */
/* The user type named `name` (SYM_TYPE), or NULL. */
Symbol *sema_lookup_type(const Sema *s, StrId name);
/* The record / enum / typedef declaration of a SYM_TYPE. */
static inline Decl *sema_type_decl(const Sema *s, const Symbol *sym) {
    return sym && sym->kind == SYM_TYPE && sym->index < vec_len(s->p->types) ? s->p->types[sym->index] : NULL;
}
/* E0322 for a by-value use of the opaque record `t`: label at `at`, a note
 * at its declaration. `what` names the use ("a variable of type"). */
void sema_report_opaque(Sema *s, Span at, const Type *t, const char *what);
/* The shape of a type expression (check_decl.c "SHAPES"): the type with
 * every pointer / slice / fn subtree replaced by a stand-in of the same size
 * and alignment, so a record can be laid out before the types its pointers
 * name are resolved. NULL after an error (reported unless `silent`). */
const Type *sema_shape(Sema *s, TypeExpr *te, bool silent);
/* M5 graph nodes (resolve.c calls these in dependency order). */
void sema_layout_record(Sema *s, Decl *d);     /* REC: fields (shapes) + layout */
void sema_finish_record(Sema *s, Decl *d);     /* RF: every field's full type */
void sema_resolve_typedef(Sema *s, Decl *d);   /* TD */
void sema_shape_typedef(Sema *s, Decl *d, uint32_t index); /* TC */
void sema_fold_enum(Sema *s, Decl *d);         /* ENM */
/* Mark a record (and its anonymous members) REC_ERROR without a report. */
void sema_poison_record(Sema *s, Decl *d);
/* @align(n) of a declaration: a constant power of two 1..4096 (E0316 /
 * E0342); sets attrs->align_value (0 when absent or invalid). `natural` is
 * the alignment it must not undercut (0: no minimum); `what` names the
 * declaration ("a field"). false after an error. */
bool sema_fold_align(Sema *s, LayoutAttrs *attrs, uint32_t natural, const char *what);
/* M5: a function's FuncSig (resolve.c), built on demand for function values
 * named by global initialisers, else by sema_build_sigs. */
void sema_build_sig(Sema *s, Decl *d);
/* M3: an untyped int / bool / float (a pending tree's type). */
static inline bool sema_pending_t(const Type *t) {
    return t && (t->kind == TY_UNTYPED_INT || t->kind == TY_UNTYPED_BOOL || t->kind == TY_UNTYPED_FLOAT);
}
/* Resolve an EXPR_NAME in the value namespace; E0202 if absent. `read`:
 * marks the symbol used (and read_outside_block when appropriate). Sets
 * e->sym and e->type (poison when unresolved). */
Symbol *sema_resolve_value(Sema *s, Expr *e, bool read);
/* A legacy chain into a target of type T (sema.h S7). */
void sema_check_chain(Sema *s, Expr *chain, const Target *acc);
/* STMT_CALL: callee lookup (E0206 / E0208), arity (E0207), args converted
 * to the parameter types (E0318), MARS target (E0202, E0210, E0301, E0302);
 * read-int target. */
void sema_check_call_stmt(Sema *s, Stmt *st);
/* M3: an assignment / MARS target that names a constant: E0210 (true). */
bool sema_reject_const_target(Sema *s, const Expr *target, const Symbol *sym);
/* The source text of a span ("?" when unavailable), for messages. */
const char *sema_span_text(Sema *s, Span sp);
/* M6 (check_expr.c): the spelling of t valid in the current module: records
 * and enums of other modules with the qualifier this file imports them
 * under (`p.Mood`, `*p.Pkt`, `fn(p.Pkt) i32`). *ok (may be NULL) is false
 * when this file cannot name one of them (it does not import its module):
 * the plain type_name is returned then, fit for prose, never a fix-it. */
const char *sema_spell_type(Sema *s, const Type *t, bool *ok);
/* M4: an array length (TypeExpr array.size): a constant expression of any
 * integer type (untyped: folded exactly at i64, or u64 when a literal needs
 * it); E0316 not constant, E0321 not an integer or <= 0. true with *out. */
bool sema_array_count(Sema *s, Expr **pe, uint64_t *out);
/* M4: "`i32`", "a string literal", "`@PLAIN ZERO`" ... for messages. */
const char *sema_tdesc(Sema *s, const Type *t);
/* M4: synthesise *pe for a context with a target (initialiser, assignment
 * right-hand side, argument, return value): a brace literal is allowed at
 * the root (Sema.brace_ok); then converts it to t->type. */
void sema_expr_to(Sema *s, Expr **pe, const Target *t);
/* M4: is `e` (after sema) an assignable place? Reports E0324 (not a place)
 * or E0325 (read-only: const object, *const pointee, str bytes, .len /
 * .ptr) with notes; `what` names the statement ("assign to"). Poison: false,
 * silently. */
bool sema_check_writable(Sema *s, const Expr *e, const char *what);
/* M4: the declared object a place expression designates directly (a name,
 * through array indexes and members of arrays; NULL through a pointer or a
 * slice), for notes and W0509. */
const Symbol *sema_place_root(const Expr *e);

/* ---- consteval.c ---------------------------------------------------------------- */

/* An exact integer: sign and magnitude, `huge` when the magnitude does not fit
 * 64 bits (then mag/neg are meaningless). Every value of every M2 type, and
 * every written literal, is representable. */
typedef struct Exact {
    uint64_t mag;
    bool neg;
    bool huge;
} Exact;

Exact exact_of_bits(const Type *t, uint64_t bits); /* ExprConst.bits at t -> value */
Exact exact_of_const(IntConst v);
Exact exact_add(Exact a, Exact b);
Exact exact_sub(Exact a, Exact b);
Exact exact_mul(Exact a, Exact b);
Exact exact_neg(Exact a);
Exact exact_div(Exact a, Exact b); /* truncating; b != 0 */
Exact exact_mod(Exact a, Exact b); /* sign of a; b != 0 */
Exact exact_shl(Exact a, uint64_t n);
int exact_cmp(Exact a, Exact b);   /* -1 / 0 / 1 (huge compares by sign as +-inf) */
bool exact_fits(Exact v, const Type *t);
/* Decimal text ("-5", "300", "a value beyond 64 bits"), arena-allocated. */
const char *exact_str(Arena *a, Exact v);
/* Decimal text of ExprConst bits at type t. */
const char *bits_str(Arena *a, const Type *t, uint64_t bits);

/* Fold the typed tree `e` (every node concrete or poison): set Expr.cv on
 * every node whose value is known and which cannot panic, report W0311 for
 * the first operation that visibly wraps (at most once per call). Legacy
 * chains are not folded across steps (their operands are). M3: floats are
 * folded too (IEEE, never W0311); a node already known is kept. */
void sema_fold(Sema *s, Expr *e);
/* M3: the same in a const context: where sema_fold would warn W0311 this
 * reports E0310 (a constant must be exact; once per call). */
void sema_fold_const(Sema *s, Expr *e);

/* M3: exact 128-bit two's complement integers for constant expressions
 * (const contexts fold untyped integer trees in this, then range-check the
 * result; every context folds an untyped integer subtree that meets a float
 * type in this, the kind rule). Every operation reports overflow beyond 128 bits through its
 * bool result (false: overflow, or a zero divisor for div / mod). */
typedef struct I128 {
    uint64_t hi, lo;
} I128;
I128 i128_of_const(IntConst v);
I128 i128_of_bits(const Type *t, uint64_t bits); /* ExprConst.bits at t */
bool i128_binary(BinOp op, I128 a, I128 b, I128 *out); /* + - * / % & | ^ */
bool i128_shift(BinOp op, I128 a, uint64_t count, bool count_neg, I128 *out);
bool i128_neg(I128 a, I128 *out);
I128 i128_not(I128 a);
bool i128_fits(I128 v, const Type *t); /* within t's range (bool: 0 / 1) */
uint64_t i128_bits(I128 v, const Type *t); /* wrapped to t (ExprConst.bits) */
const char *i128_str(Arena *a, I128 v);   /* decimal */
/* M3: v converted to the float type t (f32 / f64), rounded once to nearest
 * (ties to even) directly from the exact value (never through double for
 * f32); 0 is +0.0. Always finite: |v| <= 2^127 < FLT_MAX. */
double i128_to_float(I128 v, const Type *t);

/* M3 float folding helpers (exposed for test_conv.c). */
/* Saturating float -> integer (the ar_f2i_* helpers): NaN -> 0, below the
 * minimum -> minimum, above the maximum -> maximum, else truncation toward
 * zero. Result in ExprConst.bits form at `to` (an integer type). */
uint64_t fold_f2i(double v, const Type *to);
/* Integer (or bool) bits at `from` -> float type `to`, rounded once. */
double fold_i2f(const Type *from, uint64_t bits, const Type *to);
/* IEEE fmod, computed exactly (no libm): x - trunc(x / y) * y. */
double fold_fmod(double x, double y);
/* One float operation at type t (f32: computed in double, rounded once,
 * which equals f32 arithmetic for + - * / and fmod). Comparisons return
 * 1.0 / 0.0. false for operators that floats do not have. */
bool fold_float_binary(BinOp op, const Type *t, double a, double b, double *out);
/* true when the float operation `a op b` = r (at its type) overflowed: both
 * operands finite, r infinite, and not a division by zero (an infinity
 * written on purpose, `1.0 / 0.0`). E0310 in const contexts and in
 * materialised constant trees. */
bool float_op_overflows(BinOp op, double a, double b, double r);
/* W0311 for a shift by a known count outside [0, width) of `shifted` whose
 * shifted value is not known (compound `x <<= 9`; sema_fold covers the
 * operators and chain steps inside an expression). `what` quotes it. */
void sema_check_shift_count(Sema *s, Span span, const char *what, BinOp op, const Type *shifted, const Expr *count);
/* The value of one operation on known operands, exactly as the generated
 * code computes it (wrapping at the operand type, masked shift counts,
 * truncating division); returns false when it cannot be folded (division by
 * zero). *wraps is set when the exact mathematical result differs. Exposed
 * for test_conv.c. `lt` is the operands' type (the left one for shifts),
 * `rt` the right operand's type, `res` the result type. */
bool fold_binary(BinOp op, const Type *lt, uint64_t a, const Type *rt, uint64_t b, const Type *res, uint64_t *out,
                 bool *wraps, Exact *exact);
bool fold_unary(UnaryOp op, const Type *t, uint64_t a, uint64_t *out, bool *wraps, Exact *exact);
/* C conversion of bits at `from` to `to` (cast / EXPR_CONV semantics). */
uint64_t fold_conv(const Type *from, uint64_t bits, const Type *to);

/* ---- flow.c --------------------------------------------------------------------- */
bool sema_block_terminates(const Block *b);
void sema_flow_func(Sema *s, Decl *d);
/* M9: a call statement to a `@noreturn` function or extern, by name
 * (sema.h "M9 FLOW"; flow.c, and lowering's terminator test). */
bool sema_is_noreturn_call(const Stmt *st);
/* M7: the size budget of one function's defer expansion (sema.h "M7
 * FLOW", E0516): at most SEMA_MAX_DEFER_COPIES deferred-statement copies,
 * and at most SEMA_MAX_DEFER_BYTES copied source bytes (the sum over the
 * copies of the deferred statement's length in source bytes, from the end
 * of the REMEMBER WHEN phrase to the end of the line), so neither many
 * small defers nor one wide statement copied often can blow lowering and
 * the C compiler up. Measured with clang on Apple arm64: 100,000 copies of
 * a one-line print are ~22 MB of C and ~6 s at -O0; 3,000,000 copied bytes
 * of wide expressions ~42 MB of C and ~8 s; 200 defers x 200 exits (the
 * stress test) is 40,200 copies and ~1.3 MB copied, ~2.5 s. */
#define SEMA_MAX_DEFER_COPIES 100000u
#define SEMA_MAX_DEFER_BYTES 3000000u
/* M7 (flow.c): the number of deferred-statement copies lowering makes for
 * the body of `f` (lir.h "M7": every exit copies the pending defers of the
 * scopes it leaves; every block end its own), saturating at UINT64_MAX;
 * *most (may be NULL) gets the defer copied most often (NULL without
 * defers); *bytes (may be NULL) the copied source bytes (above), *most_bytes
 * (may be NULL) the defer whose copies weigh most. Exposed for
 * test_sema_m7.c. */
uint64_t sema_defer_copies(Sema *s, const FuncDecl *f, const Stmt **most, uint64_t *bytes, const Stmt **most_bytes);
/* M7 (consteval.c, pass 1x): every top-level TRUST ME of the program
 * (AstProgram.static_asserts), after layout and before the bodies. */
void sema_check_static_asserts(Sema *s);
/* --std=t1, after every body checked without errors: replay 1.x's code
 * generation and the JVM verifier; on a predicted class-load failure set
 * m->load_failure and report W0506. */
void sema_legacy_verify(Sema *s);

#endif
