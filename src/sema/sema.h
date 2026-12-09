/* sema.h - semantic analysis entry point (§3.1 [sema]). Owner: sema (M1).
 *
 * M1 checks the legacy language only (no types: every value is the 32-bit
 * wrapping `int`). Files: sema/scope.{c,h} (Symbol, Scope), sema/sema.c
 * (sema_check: driver of the passes), sema/resolve.c (pass 1: collection),
 * sema/check_stmt.c (bodies, scopes), sema/check_expr.c (atoms, chains,
 * literals, calls), sema/flow.c (implicit return), sema/sema_internal.h
 * (private). types.c / conv.c / consteval.c join from M2/M3.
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
 *                default: M1 does not allow shadowing a local); otherwise a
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
