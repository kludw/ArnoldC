/* comptime.h - compile-time top-level `if` (§4.5, decision (l)). Owner:
 * sema (P2); called by the loader (driver/loader.h) and by check_expr.c.
 *
 * A BECAUSE I'M GOING TO SAY PLEASE at TOP LEVEL is a compile-time if
 * (DECL_COMPTIME_IF, ast.h). comptime_apply evaluates a module's ones AS
 * THE MODULE IS LOADED, before its imports are followed (so an import
 * inside one is conditional) and before resolve.c collects declarations (so
 * collection stays order-independent across import cycles).
 *
 * CONDITIONS may use only: integer, bool (@NO PROBLEMO / @I LIED), string
 * and char literals (a float literal is E0412); the build constants @os ("macos" /
 * "linux"), @arch ("arm64" / "x86_64"), @debug (bool), @flag("NAME") (the
 * -D value: untyped integer, bool or string; E0625 when -D NAME was not
 * given) and @has_flag("NAME") (bool); parentheses; the operators
 *   NOT TO BE / !, GET DOWN / - (prefix), TONIGHT HELL FREEZES OVER / ~,
 *   + - * / % (integers, exact: folded like a const context, E0316 for a
 *   division by zero, E0310 beyond 128 bits), & | ^ << >> (integers),
 *   == != (two integers, two bools, or TWO STRINGS: byte comparison - the
 *   one place where str == is allowed), < <= > >= (integers),
 *   && || (bool or integer truthiness), the ternary.
 * Anything else - a name (constant, global, function, type), a call, a
 * cast, a member access, PUMPING IRON, @PLAIN ZERO, a float - is E0412 at
 * it (one error per condition; the whole if then takes NO arm). Type
 * mismatches are the usual codes (E0303, E0306 for a string condition,
 * E0313). The condition's value must be bool or an integer (truthiness).
 *
 * ARMS. The first arm whose condition is true is TAKEN (an arm without
 * condition, the final BULLSHIT, when none is). Its items are merged into
 * the module's vecs by kind (DECL_MAIN / DECL_FUNC -> decls, DECL_VAR ->
 * globals, records / enums / typedefs -> types, DECL_IMPORT -> imports,
 * externs -> externs) keeping each vec in source order (by Decl.span.lo),
 * and nested compile-time ifs in it are evaluated the same way (iteratively:
 * nesting depth is bounded only by the parser's MAX_BLOCK_DEPTH). Untaken
 * arms were parsed (syntax errors reported) and are never resolved, checked
 * or lowered. ComptimeIf.taken / evaluated record the outcome.
 *
 * @os / @arch / @debug / @flag / @has_flag ARE ALSO ORDINARY CONSTANTS:
 * check_expr.c calls comptime_rewrite_intrinsic, which turns the
 * EXPR_INTRINSIC into the literal it stands for, in place.
 */
#ifndef ARNOLDC_SEMA_COMPTIME_H
#define ARNOLDC_SEMA_COMPTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler.h"
#include "front/ast.h"

/* Evaluate every compile-time if of m (AstModule.comptime_ifs) against cfg
 * and merge the taken arms (rules above). Call exactly once per module,
 * right after parse_module and before following m's imports. Returns true
 * iff no error was reported. P2 (comptime.c). */
bool comptime_apply(Compiler *c, AstModule *m, const BuildConfig *cfg);

/* The value of a compile-time expression (exposed for unit tests). */
typedef enum ComptimeKind { CT_BOOL, CT_INT, CT_STR } ComptimeKind;
typedef struct ComptimeValue {
    ComptimeKind kind;
    bool b;          /* CT_BOOL */
    uint64_t mag;    /* CT_INT: magnitude and sign (exact; never "-0") */
    bool neg;
    StrId str;       /* CT_STR: bytes (interned) and length */
    size_t len;
} ComptimeValue;

/* Evaluate one condition expression (rules above). Reports and returns
 * false on an error (E0412, E0625, type errors). P2. */
bool comptime_eval(Compiler *c, const Expr *e, const BuildConfig *cfg, ComptimeValue *out);

/* Rewrite an EXPR_INTRINSIC INTR_OS / INTR_ARCH / INTR_DEBUG / INTR_FLAG /
 * INTR_HAS_FLAG in place into the literal it stands for (EXPR_STRING,
 * EXPR_BOOL, or an untyped EXPR_INT; span kept), for check_expr.c. Returns
 * false after reporting E0625 (@flag of an undefined name; e becomes an
 * EXPR_ERROR). Any other expression is left alone (returns true). P2. */
bool comptime_rewrite_intrinsic(Compiler *c, Expr *e, const BuildConfig *cfg);

#endif
