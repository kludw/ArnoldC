/* conv.h - the conversion matrix and operator typing (§4.2). Owner: sema
 * (M2: P3; M3: P2).
 *
 * ONE TABLE (conv.c, conv_table) gives, for every pair of concrete scalar
 * types (bool, the ten integer types and, from M3, f32 and f64), what
 * converting a value of the row type to the column type means. Every other
 * rule below is derived from it, and tests/unit/test_conv.c plus
 * tests/lang/m2/conv/ (M3: tests/lang/m3/conv/, float rows and columns)
 * cover every cell with a passing and a failing program (§8 M2 exit).
 * The table's text in conv.c is machine-readable (tools/gen_conv_tests.py
 * may parse it to cross-check its own rules): one row per line, exactly
 *     / * <from-type> * / "<13 cells>",     (without the inner spaces)
 * in the column order named by the `to:` comment line above the rows.
 *
 *   cell  meaning                                    implicit?  cast?
 *   '='   same type                                  yes        yes
 *   'W'   lossless widening (sign/zero extension;    yes        yes
 *         M3: also f32 -> f64, exact)
 *   'B'   bool -> integer (0 / 1)                    yes        yes
 *   'c'   numeric conversion: truncation modulo 2^N  no         yes
 *         or reinterpretation of the sign bit (C's
 *         conversion with -fwrapv semantics)
 *   'T'   integer -> bool (x != 0)                   no         yes
 *   'I'   M3: integer -> float, rounded to nearest   no         yes
 *         (ties to even; exact when the value fits
 *         the significand: 24 / 53 bits)
 *   'S'   M3: float -> integer, SATURATING           no         yes
 *         (ar_f2i_<int>_<float>): NaN -> 0, below
 *         the type's minimum -> minimum, above its
 *         maximum -> maximum, otherwise truncation
 *         toward zero; identical on every target
 *   'R'   M3: f64 -> f32, rounded to nearest         no         yes
 *         (finite values beyond FLT_MAX round to
 *         +-inf, NaN stays NaN)
 *   '-'   no conversion (M3: bool <-> float; cast    no         no
 *         through an integer or compare with 0.0)
 *
 * Widening ('W') follows §4.2: within the same signedness to a wider type,
 * and unsigned to a STRICTLY wider signed type. isize / usize count as
 * "at least 32 and at most 64 bits" on every target (so i32 -> isize and
 * isize -> i64 widen, but i64 -> isize, u32 -> isize and usize -> i64 need
 * a cast), even though both current targets are LP64.
 *
 * UNTYPED CONSTANTS (pseudo types, see types.h) are not table rows:
 *   untyped int  -> f32 / f64 (M3): implicit (always in range; rounded to
 *                   nearest when wider than the significand). A whole
 *                   untyped INTEGER tree is integer arithmetic, folded
 *                   exactly, then converted once (the kind rule,
 *                   check_expr.c); only an operator with an untyped float
 *                   operand is a float operation
 *   untyped float (M3) -> f32 / f64: implicit (E0310 when a finite literal
 *                   overflows f32, or an operation on finite constants
 *                   overflows the target: check_expr.c); -> integer or bool:
 *                   never implicit (E0302); in a cast to an integer the
 *                   constant is first materialised as f64, then 'S'
 *                   (saturating, so (u8, 300.5) is 255 and (i32, -1.5)
 *                   is -1); a cast to bool is E0304
 *   untyped int  -> any integer type: implicit iff the value fits
 *                   (intconst_fits; otherwise E0310); -> bool: never
 *                   implicit (E0302; write @NO PROBLEMO / @I LIED); in a
 *                   cast (I'M A COP YOU IDIOT(T, c)) the constant is first
 *                   materialised as i64 when it fits there, else u64, then
 *                   converted by the table, so (u8, 300) is 44 and (u8, -1)
 *                   is 255, as in C
 *   untyped bool -> bool or any integer type (1 / 0): implicit; never to a
 *                   float (M3: E0302 implicitly, E0304 in a cast)
 *   string literal -> nothing in M2 (printable only; str is M4)
 *   TY_POISON    -> anything, silently (error recovery)
 *
 * OPERATOR TYPING (conv_binary / conv_unary). After sema every operand has
 * been converted (EXPR_CONV) to the operand type returned here (sema.h S3).
 *   arithmetic + - * / %   operands: common type of the two (below);
 *                          result: the same type. A concrete `bool`
 *                          operand next to an integer widens to it ('B',
 *                          §4.2 "binary operators apply the same rule"):
 *                          to a typed integer's type, to int next to an
 *                          untyped constant (an untyped bool counts as the
 *                          integer 1 / 0 here); bool with bool is E0303
 *                          (cast it first); untyped bool constants count
 *                          as untyped integers 1 / 0
 *   shift << >>            left operand an integer or untyped constant (a
 *                          bool is E0303: no other operand to widen to);
 *                          result:
 *                          the left operand's type; the count (right
 *                          operand) keeps its own integer type, an untyped
 *                          count defaults to int (E0310 if it does not
 *                          fit). Count masking happens at run time.
 *   relational < <= > >=   operands: common type, bool as for arithmetic;
 *                          result: bool
 *   equality == !=         operands: common type (bool == bool allowed);
 *                          result: bool
 *   bitwise & | ^          operands: common type (bool & bool allowed and
 *                          yields bool); result: the operand type
 *   logical && ||          each operand must be truth-testable
 *                          (conv_truth_ok) and is converted to bool;
 *                          result: bool
 *   unary - ~              integer or untyped (bool E0303); result: same
 *   unary !                truth-testable; result: bool
 * Common type of a and b (conv_common):
 *   both untyped                    -> untyped int (untyped bool + untyped
 *                                      bool -> untyped bool)
 *   untyped and concrete integer T  -> T (the constant must fit: E0310)
 *   untyped bool and bool           -> bool
 *   bool and untyped int            -> int (the bool widens, 'B')
 *   bool and integer T              -> T (the bool widens, 'B')
 *   two concrete integers           -> the one the other converts to
 *                                      implicitly ('W'); none: E0315 when
 *                                      their signedness differs (`i32 + u32`,
 *                                      `u64 + i32`), never otherwise
 * Conditions (if / while / ternary condition, operands of && || !) accept
 * bool, every integer type and untyped constants (C truthiness, §4.2);
 * pointers join in M4.
 *
 * M3 FLOATS IN OPERATORS (decision (c) of the M3 brief):
 *   arithmetic + - * / %, relational, == !=:
 *                          a float operand needs a float partner: f32 with
 *                          f32 -> f32; f32 with f64 -> f64 (the f32 widens,
 *                          'W'); a float with an untyped int or untyped
 *                          float constant -> the float's type; an untyped
 *                          float with an untyped int (or float) -> untyped
 *                          float (computed at its target type, f64 by
 *                          default; the untyped int operand is an integer
 *                          subtree converted first: the kind rule). A
 *                          float with a concrete integer, or an untyped
 *                          float with a concrete integer, is E0312; a
 *                          float (or untyped float) with a bool or an
 *                          untyped bool is E0313 (for == / !=; for
 *                          arithmetic and relational operators the bool
 *                          operand is E0303 as in M2: a bool only widens
 *                          next to an integer). / is IEEE (never panics),
 *                          % is fmod (sign of the dividend).
 *   shifts, & | ^, && ||   a float or untyped float operand is E0303
 *   unary -                f32 / f64 / untyped float: same type
 *   unary ~ and NOT TO BE  a float operand is E0303
 *   conditions             a float is E0306 (conv_truth_ok is false)
 * Common type additions (conv_common): untyped float + untyped int/float
 * -> untyped float; untyped int/float + float T -> T; f32 + f64 -> f64;
 * untyped float + integer T, float + integer -> E0312; any float with bool
 * or untyped bool -> E0313.
 */
#ifndef ARNOLDC_SEMA_CONV_H
#define ARNOLDC_SEMA_CONV_H

#include <stdbool.h>

#include "diag/diag.h"
#include "front/ast.h"
#include "sema/types.h"

typedef enum ConvCell {
    CONV_NONE = '-',
    CONV_IDENTITY = '=',
    CONV_WIDEN = 'W',
    CONV_BOOL_TO_INT = 'B',
    CONV_NUMERIC = 'c',
    CONV_TO_BOOL = 'T',
    /* M3 */
    CONV_INT_TO_FLOAT = 'I',
    CONV_FLOAT_TO_INT = 'S',  /* saturating */
    CONV_FLOAT_NARROW = 'R'   /* f64 -> f32 */
} ConvCell;

/* Number of rows (and columns) of the table: bool, 10 integers, f32, f64. */
#define CONV_TABLE_SIZE 13

/* The table cell for two CONCRETE scalar types (bool, integers, M3 floats);
 * CONV_NONE for anything else (pseudo types, void, later kinds). */
ConvCell conv_cell(const Type *from, const Type *to);

/* Implicit conversion allowed (assignment, initialiser, operand, argument,
 * return)? Concrete types: cell is '=', 'W' or 'B'. Untyped int -> integer:
 * true here; the caller must still check intconst_fits for a single constant
 * (E0310). Untyped bool -> bool/integer: true. M3: untyped int -> f32/f64
 * and untyped float -> f32/f64: true (the caller checks floatconst_fits for
 * f32). Poison: true. */
bool conv_implicit(const Type *from, const Type *to);

/* Explicit cast I'M A COP YOU IDIOT(to, e) allowed? Any cell but '-';
 * untyped int/bool -> bool or integer: true; M3: untyped int -> float:
 * true, untyped float -> float or integer: true (never bool), untyped bool
 * -> float: false. Poison: true. */
bool conv_cast_ok(const Type *from, const Type *to);

/* Usable as a condition / logical operand (C truthiness)? */
bool conv_truth_ok(const Type *t);

/* The type an untyped constant takes when nothing else decides (§4.2
 * inference): untyped int and untyped bool -> int (i32); M3: untyped float
 * -> f64. Other types are returned unchanged. */
const Type *conv_default(const TypeTable *tt, const Type *t);

/* Common operand type of a and b per the rules above. On failure returns
 * NULL and sets *err to DIAG_E0312 (M3: float and integer), DIAG_E0313 or
 * DIAG_E0315. Poison wins silently. */
const Type *conv_common(const TypeTable *tt, const Type *a, const Type *b, DiagCode *err);

/* Typing of one binary or unary operator application. */
typedef struct OpTyping {
    const Type *lhs;     /* the type the left operand (or the only operand)
                            must be converted to */
    const Type *rhs;     /* the type the right operand must be converted to
                            (shift: the count's own type, untyped -> int) */
    const Type *result;  /* the expression's type (may be untyped when every
                            operand is untyped: sema types it from context) */
} OpTyping;

/* false on a type error, with *err = DIAG_E0303 (operator not defined for
 * the operand type), DIAG_E0312 (M3), DIAG_E0313 or DIAG_E0315; `bad_rhs`
 * (may be NULL) tells which operand to blame for E0303. Poison operands
 * give a poison result and true. */
bool conv_binary(const TypeTable *tt, BinOp op, const Type *lhs, const Type *rhs, OpTyping *out, DiagCode *err,
                 bool *bad_rhs);
bool conv_unary(const TypeTable *tt, UnaryOp op, const Type *operand, OpTyping *out, DiagCode *err);

#endif
