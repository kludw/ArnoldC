/* conv.h - the conversion matrix and operator typing (§4.2). Owner: sema (P3).
 *
 * ONE TABLE (conv.c, conv_table) gives, for every pair of concrete scalar
 * types (bool and the ten integer types), what converting a value of the
 * row type to the column type means. Every other rule below is derived from
 * it, and tests/unit/test_conv.c plus tests/lang/m2/conv/ cover every cell
 * with a passing and a failing program (§8 M2 exit).
 *
 *   cell  meaning                                    implicit?  cast?
 *   '='   same type                                  yes        yes
 *   'W'   lossless widening (sign/zero extension)    yes        yes
 *   'B'   bool -> integer (0 / 1)                    yes        yes
 *   'c'   numeric conversion: truncation modulo 2^N  no         yes
 *         or reinterpretation of the sign bit (C's
 *         conversion with -fwrapv semantics)
 *   'T'   integer -> bool (x != 0)                   no         yes
 *   '-'   no conversion                              no         no
 *
 * Widening ('W') follows §4.2: within the same signedness to a wider type,
 * and unsigned to a STRICTLY wider signed type. isize / usize count as
 * "at least 32 and at most 64 bits" on every target (so i32 -> isize and
 * isize -> i64 widen, but i64 -> isize, u32 -> isize and usize -> i64 need
 * a cast), even though both current targets are LP64.
 *
 * UNTYPED CONSTANTS (pseudo types, see types.h) are not table rows:
 *   untyped int  -> any integer type: implicit iff the value fits
 *                   (intconst_fits; otherwise E0310); -> bool: never
 *                   implicit (E0302; write @NO PROBLEMO / @I LIED); in a
 *                   cast (I'M A COP YOU IDIOT(T, c)) the constant is first
 *                   materialised as i64 when it fits there, else u64, then
 *                   converted by the table, so (u8, 300) is 44 and (u8, -1)
 *                   is 255, as in C
 *   untyped bool -> bool or any integer type (1 / 0): implicit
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
    CONV_TO_BOOL = 'T'
} ConvCell;

/* The table cell for two CONCRETE scalar types (bool, integers); CONV_NONE
 * for anything else (pseudo types, void, later kinds). */
ConvCell conv_cell(const Type *from, const Type *to);

/* Implicit conversion allowed (assignment, initialiser, operand, argument,
 * return)? Concrete types: cell is '=', 'W' or 'B'. Untyped int -> integer:
 * true here; the caller must still check intconst_fits for a single constant
 * (E0310). Untyped bool -> bool/integer: true. Poison: true. */
bool conv_implicit(const Type *from, const Type *to);

/* Explicit cast I'M A COP YOU IDIOT(to, e) allowed? Any cell but '-';
 * untyped int/bool -> bool or integer: true. Poison: true. */
bool conv_cast_ok(const Type *from, const Type *to);

/* Usable as a condition / logical operand (C truthiness)? */
bool conv_truth_ok(const Type *t);

/* The type an untyped constant takes when nothing else decides (§4.2
 * inference): untyped int and untyped bool -> int (i32). Other types are
 * returned unchanged. */
const Type *conv_default(const TypeTable *tt, const Type *t);

/* Common operand type of a and b per the rules above. On failure returns
 * NULL and sets *err to DIAG_E0313 or DIAG_E0315. Poison wins silently. */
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
 * the operand type), DIAG_E0313 or DIAG_E0315; `bad_rhs` (may be NULL) tells
 * which operand to blame for E0303. Poison operands give a poison result
 * and true. */
bool conv_binary(const TypeTable *tt, BinOp op, const Type *lhs, const Type *rhs, OpTyping *out, DiagCode *err,
                 bool *bad_rhs);
bool conv_unary(const TypeTable *tt, UnaryOp op, const Type *operand, OpTyping *out, DiagCode *err);

#endif
