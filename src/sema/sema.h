/* sema.h - semantic analysis entry point (§3.1 [sema]). Owner: sema (M1).
 *
 * M1 checks the legacy language only (no types: every value is the 32-bit
 * wrapping `int`). Files: sema/scope.{c,h} (Symbol, Scope), sema/sema.c
 * (sema_check: driver of the passes), sema/resolve.c (pass 1: collection),
 * sema/check_stmt.c (bodies, scopes), sema/check_expr.c (atoms, chains,
 * literals, calls), sema/flow.c (implicit return), sema/sema_internal.h
 * (private). M2 adds types.c / conv.c / consteval.c (below).
 *
 * PASSES
 *   1. collect   walk AstModule.decls in order: the first DECL_MAIN becomes
 *                m->main, each later one is E0204; each DECL_FUNC gets a
 *                SYM_FUNC in the function namespace (a second one with the
 *                same name is E0203 and is not entered; its body is still
 *                checked so its own errors are reported).
 *   2. bodies    for each function in decl order: function scope, params
 *                (E0201 on a repeated name, W0205 when a method has the
 *                name), then statements (below). Locals are appended to
 *                FuncDecl.locals as they are declared.
 *   3. flow      FuncDecl.implicit_return + W0502 (see below).
 *   4. t1 load   --std=t1, when there was no error: replay 1.x's code
 *                generation and the JVM verifier (flow.c); a predicted
 *                class-load failure sets m->load_failure, W0506.
 *   No main: a void method named `main` is m->legacy_entry (W0505);
 *   otherwise W0504 (the program does nothing; t1: m->load_failure, exit 1).
 *   t1: a method named `main` next to IT'S SHOWTIME is E0203.
 *
 * STATEMENT RULES (dialect switches: compiler.h Dialect)
 *   STMT_DECL    the initialiser is resolved BEFORE the name is entered
 *                (`YOU SET US UP x` cannot see the x being declared). Then:
 *                name visible via scope_lookup_value -> E0201 (same scope
 *                under t1 / any enclosing scope of the same function by
 *                default: M1 does not allow shadowing a local; M2 turns the
 *                enclosing-scope case into W0209, see below); otherwise a
 *                new SYM_VAR in the current scope, appended to locals.
 *                W0205 if a method has the same name.
 *   STMT_ASSIGN  target and every chain operand resolved (E0202).
 *   STMT_PRINT   string or resolved atom.
 *   STMT_IF/WHILE cond resolved; each body opens a block scope (default) or
 *                reuses the function scope (t1); Block.scope_id is set on
 *                every Block, function bodies included.
 *   STMT_CALL    EXPR_CALL: callee lookup per scope.h (E0206 / E0208),
 *                arity (E0207), args resolved; with a MARS target the
 *                callee must return a value (E0301) and the target must be
 *                a declared value (E0202). EXPR_READ_INT: target resolved
 *                if present.
 *   STMT_RETURN  value present in a void function (main included) or absent
 *                in a non-void one: E0503. t1: any return in main is E0109.
 *   read-int     t1: without a MARS target, E0109.
 *   EXPR_INT     truncate_literals: value = (int16_t)(value & 0xFFFF) unless
 *                value == -2147483648. warn_literal_range: W0005 when
 *                value is outside [-32768, 32767] and != -2147483648, except
 *                for CALL_PAREN arguments (not a 1.x statement form).
 *
 * MESSAGES (legacy wording is part of the contract, §7; tests match codes)
 *   E0201  "DUPLICATE VARIABLE: %s"            note at the first declaration
 *   E0202  "VARIABLE: %s NOT DECLARED!"        help with suggest_name() if any
 *   E0203  "DUPLICATE METHOD: %s"              note at the first method
 *   E0204  "MORE THAN ONE IT'S SHOWTIME"       label at the first main
 *   E0206  "METHOD: %s NOT DECLARED!"          note if a variable has the name
 *   E0207  "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: %s
 *           (EXPECTED: %u, GOT: %u)"           span: the call; note at method
 *   E0208  "`%s` is a variable, not a method"  help: rename it or use the
 *                                              legacy `DO IT NOW f a b` form
 *   E0301  "CANNOT ASSIGN VALUE TO VARIABLE %s, METHOD %s IS A TYPE OF VOID"
 *   E0503  "NON VOID METHOD: %s MUST RETURN AN ARGUMENT" /
 *          "VOID METHOD: %s CANNOT RETURN AN ARGUMENT"  (main: `IT'S SHOWTIME`)
 *   W0005  "integer literal %lld does not fit in 16 bits: ArnoldC 1.x
 *           (and --std=t1) uses %d here"
 *   W0205  "`%s` has the same name as a method"  note at the method
 *   W0502  "method `%s` can reach `HASTA LA VISTA, BABY` without
 *           `I'LL BE BACK`: it returns 1 there (ArnoldC 1.x behaviour)"
 *   W0504  "no `IT'S SHOWTIME`: the program does nothing" (t1: "... exits
 *          with status 1, as ArnoldC 1.x did")
 *   W0505  "no `IT'S SHOWTIME`: method `main` is the entry point (ArnoldC
 *          1.x behaviour)"
 *   W0506  "under --std=t1 this program exits with status 1 before running:
 *          ArnoldC 1.x could not run it" + a note with the reason
 *   E0109  t1: "`I'LL BE BACK` in `IT'S SHOWTIME` is not part of ArnoldC 1.x
 *          (--std=t1)" / "a read without `GET YOUR ASS TO MARS` ..."
 *
 * IMPLICIT RETURN (§4.6). For a DECL_FUNC with returns_value, the end of the
 * body is reachable unless the body's last statement is I'LL BE BACK, or is
 * an if with an else whose both branches (recursively) end unreachable.
 * While loops never make the end unreachable. Reachable end ->
 * implicit_return = true and W0502 at close_span (open_span if unclosed).
 *
 * GUARANTEES TO LOWERING. If sema_check returns true (no errors reported),
 * then for the module m:
 *   G1  m->main is the only DECL_MAIN (or NULL); DECL_FUNC names are unique.
 *   G2  every FuncDecl: locals is complete and indexed as described in
 *       ast.h (params first; locals[i]->index == i); every Param.sym and
 *       STMT_DECL decl.sym is set and appears in its function's locals;
 *       DECL_FUNC has sym (SYM_FUNC, index = its position in m->decls).
 *   G3  every EXPR_NAME used as an operand, assignment target or MARS
 *       target has sym of kind SYM_VAR or SYM_PARAM from the SAME
 *       function's locals; every EXPR_CALL callee has sym of kind SYM_FUNC.
 *   G4  every call's argument count equals the callee's parameter count; a
 *       call with a MARS target calls a value-returning method.
 *   G5  STMT_RETURN carries a value iff the function returns a value
 *       (main never does).
 *   G6  every EXPR_INT's int_lit.value is the final i32 value to emit.
 *   G7  no STMT_ERROR / EXPR_ERROR node remains reachable (the parser only
 *       creates them after reporting an error, and lowering never runs when
 *       there are errors).
 *   G8  m->legacy_entry is NULL when m->main is set, else NULL or a void
 *       DECL_FUNC of m; m->load_failure is NULL outside --std=t1.
 *   Lowering must not consult the dialect: everything dialect-dependent is
 *   already resolved in these annotations.
 */
/*
 * ======================================================================
 * M2: TYPES (P3). Files: sema/types.{c,h} (hash-consed Type, TypeTable via
 * types_get(c)), sema/conv.{c,h} (THE conversion matrix and operator
 * typing), sema/consteval.c (folding of untyped and typed constants:
 * ExprConst, W0311), check_expr.c / check_stmt.c (typed checking).
 *
 * TYPING RULES (§4.2, details in conv.h)
 *   - Every value has a static type. Legacy declarations and parameters are
 *     `int` (i32). `HEY CHRISTMAS TREE x: T [YOU SET US UP e]` has type T
 *     (TypeExpr.type resolved through type_lookup; E0305 for an unknown
 *     name); `HEY CHRISTMAS TREE x YOU SET US UP e` infers the type of e,
 *     with untyped constants and @-literals inferring `int`; no type and no
 *     initialiser: `int`.
 *   - Expressions are checked bidirectionally: check_expr(e, expected) where
 *     `expected` is the target type when one exists (initialiser of a typed
 *     declaration, right-hand side of an assignment, chain step: the
 *     chain's target type, cast operand: none). An expression whose
 *     operands are all untyped stays untyped until it meets a typed operand
 *     or its target, and is then computed AT that type with wrapping (§4.2
 *     rule 3: `b: u8 YOU SET US UP 200 GET UP 100` stores 44, W0311 when the
 *     folder sees the wrap). By inference it becomes `int`; where no target
 *     exists at all (print arguments, conditions, the operands of a
 *     comparison of two constants) the first of int, i64, u64 that holds
 *     every literal.
 *   - A SINGLE untyped constant converted to a typed target (initialiser,
 *     assignment, operand next to a typed operand, cast excepted) must fit:
 *     E0310 otherwise (`b: u8 YOU SET US UP 300`, `x GET UP 300` with x: u8).
 *     Legacy literals (int_lit.legacy) keep the M1 rules instead: W0005 in
 *     the default dialect, SIPUSH truncation under --std=t1 (decision (d)).
 *   - Implicit conversions: conv_implicit (conv.h); anything else is E0302
 *     "mismatched types: cannot assign `T` to `U`" (assignment, initialiser)
 *     or E0313 / E0315 for operands; casts: conv_cast_ok, else E0304.
 *   - Operators: conv_binary / conv_unary (E0303 for an operator that is not
 *     defined for the type, e.g. `GET UP` on two bools, `NOT TO BE` on a
 *     string; a bool next to an integer widens to it, 'B').
 *   - Conditions (if, else-if, while, ternary): conv_truth_ok, else E0306.
 *   - Compound assignment `x OP= e` is checked as `x = x OP e` (so the
 *     result must convert implicitly back to x's type: `u8 GET UP i32` is
 *     E0302); IT'S TURBO TIME / HE'LL LIVE need an integer variable (E0303).
 *   - Chains: the accumulator has the target's type T; every step operand
 *     is checked as `acc OP operand` with acc: T and the result converted
 *     back to T (comparison and logical results are bool -> T, implicit).
 *   - @min(T) / @max(T): T must be an integer type (E0303); the result is a
 *     constant of type T.
 *   - Print arguments: any scalar value or a string literal; untyped
 *     constants print as `int` (a constant that does not fit int: i64 if it
 *     fits there, else u64).
 *   - Shadowing (decision (b)): in the default dialect a declaration in a
 *     nested block whose name is visible from an enclosing block of the same
 *     function, or is a parameter, is accepted with W0209 "`x` shadows ..."
 *     (note at the shadowed declaration); a redeclaration in the SAME scope
 *     (including the function body's top level vs. a parameter) stays E0201
 *     DUPLICATE VARIABLE. --std=t1 is unchanged (one scope per function).
 *
 * M2 GUARANTEES TO LOWERING (in addition to G1-G8; when sema_check returns
 * true):
 *   S1  every Expr reachable from a statement has a non-NULL `type` that is
 *       bool or a concrete integer type -- never untyped, never poison --
 *       except EXPR_STRING print arguments (TY_UNTYPED_STR) and the
 *       EXPR_CHAIN / EXPR_CALL / EXPR_READ_INT nodes of legacy statements,
 *       whose type is the value they produce (i32) or NULL for a call
 *       without a MARS target.
 *   S2  every EXPR_INT (legacy or not), EXPR_BOOL and EXPR_INTRINSIC has
 *       cv.known with cv.bits being its value at its type (legacy literals:
 *       cv.bits == the final int_lit.value, so G6 still holds). Any other
 *       node may have cv.known (folded constants, never a panicking
 *       operation such as division by a constant zero).
 *   S3  conversions are explicit: whenever a value is used at a type other
 *       than its own, sema has wrapped it in an EXPR_CONV whose type is the
 *       target. Consequently:
 *         - arithmetic (+ - * / %) and bitwise (& | ^): lhs->type ==
 *           rhs->type == the expression's type;
 *         - shifts: lhs->type == the expression's type; rhs is any integer
 *           type (the count, never converted);
 *         - comparisons (== != < <= > >=): lhs->type == rhs->type (integer
 *           or, for == / !=, bool); the expression is bool;
 *         - && || and NOT TO BE: operands are bool; the expression is bool;
 *         - unary - and ~: operand type == expression type (an integer);
 *         - ternary: cond is bool; then_->type == else_->type == the
 *           expression's type;
 *         - EXPR_CAST: type == cast.to->type, conv_cast_ok(operand, type).
 *   S4  conditions of STMT_IF (else-if included) and STMT_WHILE are bool.
 *   S5  STMT_DECL: decl.sym->type is set; init (if any) has exactly that
 *       type. STMT_ASSIGN ONE_LINE: value->type == target->type. COMPOUND:
 *       value->type == target->type, except for shifts, where value is any
 *       integer type (the count). INC / DEC: target is an integer variable.
 *   S6  every Symbol (VAR/PARAM) of every function has a non-NULL type;
 *       legacy ones are i32.
 *   S7  chains: the EXPR_CHAIN's type is the target's type T; chain.init
 *       has type T; every step operand has type T, except shift counts (any
 *       integer type) and the operands of && || (bool); the fold is
 *       acc = (T)(acc OP operand) with comparison/logical results converted
 *       0/1.
 *   S8  STMT_PRINT arguments: EXPR_STRING, or an expression of type bool or
 *       a concrete integer type (printed in decimal, bool as 1/0).
 *   S9  EXPR_INTRINSIC @min/@max: folded (S2), type = the type argument.
 *   S10 no EXPR_CONV is an identity conversion (operand type == type).
 *   S11 TypeExpr.type is set on every TypeExpr reachable from a statement.
 *   S12 lowering never needs the dialect, the AST spellings (phrase vs
 *       symbol), or Expr.parens.
 *
 * M2 DETAILS (P3; implementation in check_expr.c / check_stmt.c /
 * consteval.c, protocol in sema_internal.h)
 *   - Untyped constants are not wrapped in EXPR_CONV: a literal or @-literal
 *     materialised at T simply HAS type T (an EXPR_BOOL may have an integer
 *     type, value 1/0; an EXPR_INT may have type bool only via a cast's
 *     operand: never, casts take i64/u64). Its cv is its value at T.
 *   - A literal leaf of a pending tree must fit the type the tree is
 *     materialised at (E0310): `b: u8 YOU SET US UP 300 GET DOWN 100` is
 *     E0310 at 300, `b: u8 YOU SET US UP 200 GET UP 100` is W0311 and 44.
 *   - W0005 fires only for a legacy literal that ends up as `int` (a 1.x
 *     form); a typed two-line declaration `x: i64` / `YOU SET US UP 100000`
 *     does not warn.
 *   - Unary minus on an unsigned type wraps (C semantics): `GET DOWN b` with
 *     b: u8 = 5 is 251 (W0311 when folded).
 *   - Comparison operands that are all untyped are int (bool for two untyped
 *     bools under == / !=); shift counts that are untyped are int.
 *   - A legacy chain step whose operand would make the step compute in a
 *     type other than the accumulator's (i32 accumulator, i64 operand) is
 *     E0302; a step on a bool accumulator with an arithmetic operator is
 *     E0303. Chains never get W0311 (1.x semantics: they wrap silently).
 *   - EXPR_CALL.type is i32 when the callee returns a value, NULL for a void
 *     method; EXPR_READ_INT.type is i32. A MARS target may have any type
 *     that i32 converts to implicitly (i32, i64, isize; E0302 otherwise):
 *     lowering stores the i32 result with C's (widening) conversion.
 *   - Legacy methods: parameters, arguments and returned values are i32;
 *     typed parameters and results are E0199 until M3.
 *   - Folded constants: every EXPR_INT / EXPR_BOOL / EXPR_INTRINSIC, plus any
 *     operator, conversion, cast or ternary whose operands are known (never
 *     a division or modulo by a constant zero). W0311 once per statement
 *     expression, at the innermost visibly wrapping operation.
 */
#ifndef ARNOLDC_SEMA_SEMA_H
#define ARNOLDC_SEMA_SEMA_H

#include <stdbool.h>

#include "front/ast.h"
#include "sema/scope.h"

struct Compiler;

/* Check (and annotate) a parsed module. Reports into c->diag. Returns true
 * iff no error was reported by sema (warnings allowed). Safe to call on a
 * module produced with parse errors (it checks what is there, skipping
 * STMT_ERROR / EXPR_ERROR without further reports), but the driver only
 * calls it when parsing succeeded. */
bool sema_check(struct Compiler *c, AstModule *m);

#endif
