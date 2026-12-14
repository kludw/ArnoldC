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
/*
 * ======================================================================
 * M4 REFERENCE CONVERSIONS (pointers, arrays, slices, str, string literals,
 * @PLAIN ZERO; decision (f) of the M4 brief). ONE function decides them,
 * conv_ref_cell(from, to), and ONE table of example pairs in conv.c
 * (conv_ref_rows, enumerated by conv_ref_rules) states every rule as
 * `from -> to : cell` in type_name spelling; tests/unit/test_conv.c checks
 * conv_ref_cell against every row (instantiating the spellings with
 * type_from_spelling) and tools/gen_conv_tests.py parses the same rows
 * (line format in conv.c) to generate a passing and a failing ArnoldC
 * program per row. TOP-LEVEL qualifiers of `from` and `to` are ignored
 * (a `const i32` variable converts like an i32; initialising a `const`
 * object is not an assignment); qualifiers BELOW a pointer matter.
 *
 *   cell  meaning                                          implicit?  cast?
 *   '='   same type (after dropping top-level qualifiers)  yes        yes
 *   'Q'   *A -> *B, unqual(A) == unqual(B) and B's         yes        yes
 *         qualifiers include A's (*T -> *const T,
 *         *T -> *volatile T, **T -> *const *T); one
 *         level only, as in C (**T -> **const T is 'X')
 *   'V'   *A -> *Q void, A not void, Q includes A's        yes        yes
 *         qualifiers (*T -> *void, *const T -> *const void)
 *   'O'   *Q void -> *B, B not void, B's qualifiers        yes        yes
 *         include Q (*void -> *T, as in C)
 *   'Z'   @PLAIN ZERO -> any value type: the zero value     yes        yes
 *         (null pointer, empty slice / str, all-zero
 *         array, 0, false, +0.0)
 *   'A'   [N]T -> []T (same T): a slice of the whole       yes*       yes*
 *         array. *Only from an array PLACE that is not
 *         read-only: sema checks Expr.place (E0335 for a
 *         temporary, E0325 for a const array) - this
 *         function cannot see placeness
 *   'L'   string literal -> str                            yes        yes
 *   'P'   string literal -> *const u8 (NUL-terminated      yes        yes
 *         static bytes)
 *   'N'   string literal -> [N]u8, in INITIALISERS only    no*        no
 *         (declaration and global initialisers and the
 *         elements of a brace literal, recursively):
 *         copies the bytes, NUL-pads the rest; N <
 *         length is E0333 (N == length: no NUL, as in C).
 *         *conv_implicit returns false: the initialiser
 *         path checks this cell itself
 *   'X'   *A -> *B otherwise (reinterpretation, dropping   no         yes
 *         qualifiers included: *const T -> *T only by
 *         cast); also *void <-> *T where qualifiers would
 *         be dropped
 *   'Y'   *T -> usize / isize (the address)                no         yes
 *   'U'   usize / isize -> *T; also an untyped integer     no         yes
 *         constant -> *T (materialised as usize: must
 *         fit, E0310)
 *   'E'   []u8 -> str (reinterpret the bytes read-only;    no         yes
 *         str -> []u8 is '-': str bytes are read-only)
 *   '-'   no conversion: any other pair involving a pointer, array,
 *         slice, str, string literal or @PLAIN ZERO (e.g. *T -> u64 /
 *         i64 / bool, i64 -> *T: integers convert to pointers only via
 *         usize / isize; [N]T -> [M]T; []T -> []U; []T <-> *T (use .ptr);
 *         str -> *const u8 (use .ptr); string literal -> *u8 / []u8)
 * conv_ref_cell returns CONV_NONE ('-') when neither side is a pointer,
 * array, slice, str, string literal or @PLAIN ZERO (scalar pairs are
 * conv_cell's).
 *
 * M4 TRUTHINESS: pointers are truth-testable (C truthiness, null is false):
 * conditions and the operands of && || NOT TO BE (sema converts with an
 * EXPR_CONV to bool). Arrays, slices, str and @PLAIN ZERO are not (E0306 /
 * E0303).
 *
 * M4 DEFAULTS (conv_default): string literal -> str; @PLAIN ZERO has none
 * (returned unchanged: the caller reports E0332).
 *
 * M4 COMMON TYPE (conv_common; ternary branches, comparison operands):
 *   same type -> it; pointer + @PLAIN ZERO -> the pointer (also any value
 *   type + @PLAIN ZERO -> that type); string literal + str -> str; two
 *   pointers: when one converts to the other by 'V' (either direction)
 *   the *void side, else by 'Q' the more qualified side, else by 'O' the
 *   non-void side; otherwise E0313 (also pointer + integer: compare with
 *   @PLAIN ZERO, or cast through usize).
 *
 * M4 OPERATOR TYPING (conv_binary / conv_unary; OpTyping.lhs / rhs are the
 * operand types sema converts to, result the expression type):
 *   + : *T + int / int + *T -> *T (T not void: arithmetic on *void is
 *       E0303); the integer operand keeps its own integer type (an untyped
 *       constant becomes isize, E0310 if it does not fit); it counts
 *       elements, as in C (unchecked: UB-free only inside one object)
 *   - : *T - int -> *T; *T - *T -> isize (operands converted to their
 *       common pointer type; pointee not void; element distance)
 *   * / % << >> & | ^ ~ unary - with a pointer operand: E0303
 *   == != < <= > >= : two pointers with a common type (E0313 otherwise),
 *       or (== / != only) a pointer and @PLAIN ZERO (null); result bool.
 *       @PLAIN ZERO in any other operator position is E0303 (E0332 when
 *       both operands are @PLAIN ZERO). Emitted as
 *       comparisons of the addresses as integers (uintptr_t), so ordering
 *       unrelated pointers is defined
 *   && || NOT TO BE : pointer operands are truth-tested (bool)
 *   any operator with an array, slice or str operand: E0336 for the
 *       comparisons, E0303 otherwise (no aggregate arithmetic)
 *   UN_DEREF (conv_unary): *T with T not void -> unqual(T) (lhs = the
 *       pointer type); anything else E0327. UN_ADDR is typed by sema
 *       (it needs Expr.place: E0324); conv_unary returns E0303 for it.
 * ======================================================================
 *
 * M5 USER-TYPE CONVERSIONS (enums, function types, records; decisions (d),
 * (h), (j) of the M5 brief). Still ONE function, conv_ref_cell, and the SAME
 * reference table conv_ref_rows (its "M5" section), whose user type names
 * are the FIXTURES below; the M5 kinds TY_ENUM, TY_FN, TY_STRUCT and
 * TY_UNION are "reference kinds" here (conv_ref_cell decides every pair
 * where one side is one of them).
 *
 *   cell  meaning                                          implicit?  cast?
 *   '='   same type: one enum, one record (nominal: the    yes        yes
 *         SAME declaration), one fn type (structural)
 *   'Z'   @PLAIN ZERO -> any enum (value 0, even if no     yes        yes
 *         member has it), record (all fields zero) or fn
 *         type (the null function); NOT an opaque record
 *   'K'   enum -> any integer type (C conversion of the    no         yes
 *         base value, as 'c' / 'W' would convert it)
 *   'M'   integer (or an untyped integer constant, which   no         yes
 *         is first materialised at the enum's BASE type:
 *         must fit, E0310) -> enum; no range check
 *         against the members (C semantics)
 *   'F'   fn -> *void / *const void (the address of the   no         yes
 *         code; emitted through uintptr_t, never a direct
 *         C cast: -Wpedantic forbids function <-> object
 *         pointer casts)
 *   'G'   *void / *const void -> fn (for dlsym; through    no         yes
 *         uintptr_t)
 *   '-'   everything else involving an enum, fn or record: enum <-> bool,
 *         enum <-> float, enum <-> another enum, enum <-> pointer, fn
 *         <-> a different fn type (help: go through *void deliberately),
 *         fn <-> integer, fn <-> *T (T not void), records of different
 *         declarations, record <-> anything else; an untyped bool or float
 *         -> enum
 * Pointers TO user types follow the M4 pointer cells unchanged (*Point ->
 * *void 'V', *void -> *Handle 'O', *Point -> *Pair 'X', ...).
 *
 * M5 TRUTHINESS: fn values are truth-testable (null is false), like
 * pointers. Enums and records are not (E0306 / E0303: compare an enum with
 * a member, `m IT'S NOT A TUMOR Mood.CALM`).
 *
 * M5 COMMON TYPE: same type -> it (enums, records, fn types); @PLAIN ZERO +
 * a value type -> that type (as M4: records, enums and fn types included);
 * anything else with an enum, fn or record -> E0313.
 *
 * M5 OPERATOR TYPING (conv_binary / conv_unary):
 *   enum:   == != < <= > >= between two values of the SAME enum type
 *           (operands the enum, result bool; ordered by the base values);
 *           an enum next to an integer, an untyped constant or another
 *           enum in a comparison is E0313 (help: cast, or compare with a
 *           member); every other operator (arithmetic, bitwise, shifts,
 *           unary - ~, && || NOT TO BE) is E0303 (help: cast to the base)
 *   fn:     == != between two values of the SAME fn type, or a fn and
 *           @PLAIN ZERO (operands the fn type, result bool); && || NOT TO
 *           BE truth-test it; < <= > >= are E0336; everything else E0303;
 *           dereference E0327
 *   record: every comparison E0336 (compare fields), every other operator
 *           E0303 (records are M4 aggregates for conv_binary)
 *
 * M5 FIXTURES. conv_ref_rows names these types; conv_ref_fixtures builds
 * them (nominal, so build them ONCE per Compiler and reuse the map) and
 * conv_ref_fixture_source() is the same declarations as ArnoldC source, to
 * prefix generated programs (test_conv.c, tools/gen_conv_tests.py):
 *   Mood    enum, base u8: CALM = 0, ANGRY = 10
 *   Hue     enum, base i32 (default): RED = 0, GREEN = 1
 *   Point   struct {x: i32, y: i32}
 *   Pair    struct {x: i32, y: i32} (same shape, different type)
 *   Bits    union {f: f32, u: u32}
 *   Handle  opaque struct (I'M A FRIEND OF SARAH CONNOR ...)
 * ======================================================================
 */
/*
 * ======================================================================
 * M6 C INTEROP CONVERSIONS (the c_* integer kinds, sema/types.h "M6
 * KINDS"; decision (f) of the M6 brief). conv_cell answers every pair of
 * concrete scalars of which at least one is a c_* integer, from the
 * per-target table (type_c_lossless), with the usual cells:
 *   '='  same type
 *   'W'  integer -> integer, LOSSLESS ON EVERY SUPPORTED TARGET (implicit):
 *        c_int <-> i32, c_long <-> i64, c_longlong <-> i64, c_size <->
 *        usize, c_size <-> u64, c_ptrdiff <-> isize, c_ssize <-> isize /
 *        i64, u32 -> c_size, c_int -> c_long, u8 -> c_int, ... Note that
 *        isize / usize are 64-bit on every supported target in this rule,
 *        so c_size <-> u64 is implicit while usize <-> u64 stays a cast (the
 *        M2 table keeps its "isize/usize may be 32 bits" portability rule
 *        for the fixed-width pairs).
 *   'c'  any other integer pair (cast only), INCLUDING every pair with
 *        c_char other than c_char -> c_char: c_char's signedness is
 *        target-defined, so it converts implicitly to nothing and from
 *        nothing but an untyped integer constant or a char literal in
 *        0..127 (intconst_fits(v, c_char) is [0, 127]; the char-literal
 *        case is check_expr's: an INTLIT_CHAR u8 literal <= 127 meeting
 *        c_char is materialised as c_char, a sema rule, not a cell)
 *   'B'  bool -> c_* integer (implicit), except bool -> c_char 'c'
 *   'T'  c_* -> bool (cast)      'I' c_* -> f32/f64      'S' f32/f64 -> c_*
 *   '-'  c_va_list with anything (it has no values; sema E0621)
 * Reference cells: a string literal converts implicitly to *const c_char
 * ('P', NUL-terminated) as to *const u8; pointers to distinct types never
 * convert implicitly (*c_char vs *u8 vs *i8, *c_long vs *i64: 'X').
 * Untyped constants: as for every integer type (E0310 when out of range;
 * c_char: 0..127).
 * COMMON TYPE (conv_common) of a c_* integer and a DIFFERENT integer type:
 * the other type when the c_* operand converts to it losslessly ('W'), else
 * the c_* type when the other converts to it, else NULL with E0315 (mixed
 * signedness) or E0313 (the c_char cases, c_long + u64 ...); sema adds the
 * cast help. bool next to c_char is E0313 (no 'B'). Two different c_*
 * types follow the generic rule (the one the other widens to).
 * The examples are conv_c_rows (conv_c_rules), tools/gen_conv_tests.py's M6
 * input; test_conv.c checks them and every pair of the table.
 * ======================================================================
 */
#ifndef ARNOLDC_SEMA_CONV_H
#define ARNOLDC_SEMA_CONV_H

#include <stdbool.h>
#include <stddef.h>

#include "diag/diag.h"
#include "front/ast.h"
#include "sema/types.h"

struct Compiler;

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
    CONV_FLOAT_NARROW = 'R',  /* f64 -> f32 */
    /* M4: reference conversions (conv_ref_cell; legend above) */
    CONV_PTR_QUAL = 'Q',      /* *T -> *const T (implicit) */
    CONV_PTR_TO_VOID = 'V',   /* *T -> *void (implicit) */
    CONV_PTR_FROM_VOID = 'O', /* *void -> *T (implicit) */
    CONV_ZERO = 'Z',          /* @PLAIN ZERO -> any value type (implicit) */
    CONV_ARRAY_SLICE = 'A',   /* [N]T place -> []T (implicit, place only) */
    CONV_LIT_STR = 'L',       /* string literal -> str (implicit) */
    CONV_LIT_PTR = 'P',       /* string literal -> *const u8 (implicit) */
    CONV_LIT_ARRAY = 'N',     /* string literal -> [N]u8 (initialisers only) */
    CONV_PTR_CAST = 'X',      /* *T -> *U (cast) */
    CONV_PTR_TO_INT = 'Y',    /* *T -> usize / isize (cast) */
    CONV_INT_TO_PTR = 'U',    /* usize / isize -> *T (cast) */
    CONV_BYTES_STR = 'E',     /* []u8 -> str (cast) */
    /* M5: user types (legend "M5 USER-TYPE CONVERSIONS") */
    CONV_ENUM_TO_INT = 'K',   /* enum -> integer (cast) */
    CONV_INT_TO_ENUM = 'M',   /* integer / untyped int -> enum (cast) */
    CONV_FN_TO_PTR = 'F',     /* fn -> *void / *const void (cast) */
    CONV_PTR_TO_FN = 'G'      /* *void / *const void -> fn (cast) */
} ConvCell;

/* Number of rows (and columns) of the table: bool, 10 integers, f32, f64. */
#define CONV_TABLE_SIZE 13

/* The table cell for two CONCRETE scalar types (bool, integers, M3 floats;
 * M6: also the c_* integers, "M6 C INTEROP CONVERSIONS"); CONV_NONE for
 * anything else (pseudo types, void, later kinds). */
ConvCell conv_cell(const Type *from, const Type *to);
/* M6: conv_ref_cell when it applies, else conv_cell of the unqualified
 * types: the cell of ANY row of conv_ref_rows or conv_c_rows. */
ConvCell conv_cell_any(const Type *from, const Type *to);

/* M4: the reference-conversion cell (legend above) when either side is a
 * pointer, array, slice, str, string literal (TY_UNTYPED_STR) or @PLAIN
 * ZERO (TY_UNTYPED_ZERO); CONV_NONE otherwise. Top-level qualifiers of
 * both sides are ignored. */
ConvCell conv_ref_cell(const Type *from, const Type *to);

/* M4: one row of the reference table (conv.c conv_ref_rows): `from` and
 * `to` in type_name spelling (pseudo types by their names: "string
 * literal", "@PLAIN ZERO", "untyped integer constant"), cell as above. */
typedef struct ConvRefRow {
    const char *from;
    const char *to;
    char cell;
} ConvRefRow;
/* The enumeration hook: every row, in table order; *n = the count. */
const ConvRefRow *conv_ref_rules(size_t *n);
/* M6: the C interop rows (conv.c conv_c_rows; same ConvRefRow shape and
 * line format, a separate table so the M4 / M5 generators are unchanged).
 * Cells are conv_cell_any's. */
const ConvRefRow *conv_c_rules(size_t *n);
/* M5: is it an M5 row, naming a fixture type (Mood, Hue, Point, Pair, Bits,
 * Handle) or a function type `fn(...) R`? Such rows need
 * type_from_spelling_in with conv_ref_fixtures to instantiate their
 * spellings, and conv_ref_fixture_source() in front of a generated program
 * (tools/gen_conv_tests.py: uses_fixtures). */
bool conv_ref_row_is_m5(const ConvRefRow *row);
/* M5: build the fixture types into `out` (StrId name -> const Type*, map
 * initialised by the caller); call once per Compiler, then pass `out` to
 * type_from_spelling_in. */
void conv_ref_fixtures(struct Compiler *c, Map *out);
/* M5: the fixtures as ArnoldC top-level declarations ("\n"-terminated). */
const char *conv_ref_fixture_source(void);

/* Implicit conversion allowed (assignment, initialiser, operand, argument,
 * return)? Concrete types: cell is '=', 'W' or 'B'. M4: reference cells
 * '=', 'Q', 'V', 'O', 'Z', 'A' (caller checks placeness), 'L', 'P'; never
 * 'N' (initialisers check it themselves). Untyped int -> integer:
 * true here; the caller must still check intconst_fits for a single constant
 * (E0310). Untyped bool -> bool/integer: true. M3: untyped int -> f32/f64
 * and untyped float -> f32/f64: true (the caller checks floatconst_fits for
 * f32). Poison: true. */
bool conv_implicit(const Type *from, const Type *to);

/* Explicit cast I'M A COP YOU IDIOT(to, e) allowed? Any cell but '-'
 * (M4: reference cells too, except 'N');
 * untyped int/bool -> bool or integer: true; M3: untyped int -> float:
 * true, untyped float -> float or integer: true (never bool), untyped bool
 * -> float: false. Poison: true. */
bool conv_cast_ok(const Type *from, const Type *to);

/* Usable as a condition / logical operand (C truthiness)? M4: pointers
 * too. M5: fn values too (not enums, not records). */
bool conv_truth_ok(const Type *t);

/* The type an untyped constant takes when nothing else decides (§4.2
 * inference): untyped int and untyped bool -> int (i32); M3: untyped float
 * -> f64; M4: string literal -> str (@PLAIN ZERO has no default: returned
 * unchanged). Other types are returned unchanged. */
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
 * the operand type), DIAG_E0312 (M3), DIAG_E0313 or DIAG_E0315 (M4: also
 * DIAG_E0336 for comparisons of aggregates; conv_unary: DIAG_E0327 for a
 * dereference of a non-pointer or *void); `bad_rhs`
 * (may be NULL) tells which operand to blame for E0303. Poison operands
 * give a poison result and true. */
bool conv_binary(const TypeTable *tt, BinOp op, const Type *lhs, const Type *rhs, OpTyping *out, DiagCode *err,
                 bool *bad_rhs);
bool conv_unary(const TypeTable *tt, UnaryOp op, const Type *operand, OpTyping *out, DiagCode *err);

#endif
