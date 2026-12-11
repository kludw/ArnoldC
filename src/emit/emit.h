/* emit.h - LIR -> portable C11 (emit_c.c; M4: emit_types.c; emit_header.c
 * later).
 *
 * The generated translation unit is:
 *   1. a comment header naming the source and compiler version;
 *   2. the verbatim text of runtime/arnold_rt_api.h (from the embedded files,
 *      embedded_find("runtime/arnold_rt_api.h")) -- never a #include, and no
 *      libc headers;
 *   3. (M4) the typedef section (emit_types_section below; empty for a
 *      program without arrays and slices, so M1-M3 output is unchanged),
 *      then (M3) one `static` object per global variable with a constant
 *      initialiser (mangle_global_var), then prototypes of every function
 *      (so order and mutual recursion do not matter), then one `static` C
 *      function per LFunc (names from mangle.h; MANGLE_MAIN_FUNC for IT'S
 *      SHOWTIME), every statement preceded by `#line N "file"`;
 *   4. `int main(int argc, char **argv)` calling ar_rt_init(argc, argv),
 *      then the main function (or the legacy entry method) and returning 0
 *      -- or, for an IT'S SHOWTIME that gives an i32 (M3), returning its
 *      value as the exit status. M4: a main that takes `args: []str`
 *      (LFunc.nparams == 1) is called with ar_args().
 * The result must compile with `cc -std=c11 -Wall -Wextra -Wpedantic -Werror`.
 */
#ifndef ARNOLDC_EMIT_EMIT_H
#define ARNOLDC_EMIT_EMIT_H

#include <stdbool.h>

#include "lir/lir.h"
#include "util/strbuf.h"

struct Compiler;

/* Append the whole C translation unit to out. Returns false (with a
 * diagnostic) only on internal errors. */
bool emit_c_program(struct Compiler *c, const LProgram *p, StrBuf *out);

/* Same, with the runtime API header text supplied by the caller instead of
 * looked up in the embedded files (unit tests, alternative runtimes).
 * emit_c_program is this function applied to
 * embedded_find("runtime/arnold_rt_api.h"); if that is missing it reports
 * E0699 and returns false. */
bool emit_c_program_with_api(struct Compiler *c, const LProgram *p, const char *api_text, size_t api_len,
                             StrBuf *out);

/* ---- emit_types.c (M4; P3) ----------------------------------------------------
 * C spelling of sema types (types.h) and the typedef section.
 *   bool, integers, floats  as ltype_c_name (bool, int32_t, ptrdiff_t,
 *                           size_t, double, ...)
 *   *T                      the pointee's spelling, its qualifiers AFTER it,
 *                           then " *": *i32 "int32_t *", *const u8
 *                           "uint8_t const *", **const i32 "int32_t const *
 *                           *", *const *i32 "int32_t * const *", *void
 *                           "void *", *[3]i32 "t_A<id> *". Built with a loop
 *                           over the pointer chain (it may be 10^4 deep).
 *   [N]T                    t_A<id>, one typedef per hash-consed array type:
 *                             typedef struct t_A<id> { <T> a[N]; } t_A<id>;
 *                           (a value type: C copies, passes and returns the
 *                           struct; two variables of one array type share
 *                           the typedef, so they assign to each other)
 *   []T                     t_S<id>:
 *                             typedef struct t_S<id> { <T> *ptr; size_t len; } t_S<id>;
 *   str                     ar_str (arnold_rt_api.h; never emitted)
 *   []str                   ar_str_slice (arnold_rt_api.h; never emitted: the
 *                           type of ar_args() and of main's `args`)
 * <id> is Type.id, so names are deterministic and injective; "t_" is the
 * generated-type prefix of mangle.h (no user, runtime or temp name starts
 * with it). A qualified type spells its qualifiers in front ("volatile
 * int32_t"), which only object declarations use (LVar.quals); a qualified
 * POINTER object puts them after its `*` ("uint32_t * volatile").
 * AS IMPLEMENTED (P3):
 *   - long pointer chains are cut every 16 levels by a named typedef
 *       typedef int32_t * * ... * t_P<id>;      (16 stars, then t_P<id> *)
 *     emitted in the same id order, so no C declarator nests deeper than 16
 *     (clang's recursive declarator parser overflows on a few thousand);
 *   - besides the array asserts, every slice typedef asserts sizeof == 16,
 *     and every type of a PUMPING IRON the program folded
 *     (LProgram.sizeof_types) is asserted as
 *       _Static_assert(sizeof(<C type>) == N, "PUMPING IRON <type>");
 *   - emit_c.c: a global's nested brace literal is written FLAT as
 *     designated initialisers of its innermost rows ({ .a[0].a[1] = {{1,
 *     2}} }) with zero elements left out, so neither bracket depth nor
 *     gcc's -Wmissing-braces depend on the source's nesting; aggregate
 *     globals without an initialiser rely on static zeroing (no `{0}`);
 *     values of arrays nested 64 levels or more are copied and zeroed with
 *     ar_copy_bytes / ar_zero_bytes (arnold_rt_api.h) instead of struct
 *     assignment and `{0}`, which C compilers implement recursively. Clang
 *     itself still cannot emit a GLOBAL with a non-zero initialiser past
 *     ~450 levels or any object past ~6000 (its own limits, documented in
 *     docs/MIGRATION.md by P4). */
struct Type;
/* The C spelling of t (arena string). */
const char *emit_c_type(struct Compiler *c, const struct Type *t);
/* Append the typedef section of p: every array and slice type used anywhere
 * in p (local, param, temp, global, function return, every LExpr.sty,
 * LS_ALLOC elem) and, transitively, every array and slice type they
 * contain (elements, pointees at any depth), each exactly once, in
 * ascending Type.id (a dependency order, types.h), each array typedef
 * followed by
 *     _Static_assert(sizeof(t_A<id>) == <Type.size>, "<type_name>");
 * so the C compiler checks the PUMPING IRON layout table on every build
 * (decision (j)). Iterative (worklist), never recursive. Appends nothing
 * when p uses no array or slice type, so M1-M3 output is byte-identical. */
void emit_types_section(struct Compiler *c, const LProgram *p, StrBuf *out);

/* ---- M5 (P3): records, enums and function types in emit_types.c ---------------
 * C spellings (emit_c_type):
 *   record (struct / union)  mangle_user_type(module, name) ("t___5Point");
 *                            an anonymous member's record is never named: it
 *                            is spelled inline inside its parent's body
 *   enum                     mangle_user_type(...): `typedef <base C type>
 *                            t___4Mood;` (never a C enum, whose underlying
 *                            type is implementation-defined); its members are
 *                            integer constants of the base type in the code
 *                            (lir.h "enums"), so PUMPING IRON(Mood) ==
 *                            PUMPING IRON(base) by construction
 *   fn(A, B) R               t_F<id>: `typedef R (*t_F<id>)(A, B);` (`(void)`
 *                            for no parameters); one per hash-consed fn type
 * The typedef section (emit_types_section, iterative, collecting from the
 * same roots as M4 plus record field types, fn parameter / result types,
 * LE_FUNC / LE_RECORD_LIT / LE_FIELD_ADDR nodes and LProgram.layout_types)
 * is emitted in four phases, because records may point to themselves and to
 * each other in any order and fn types may mention records by value:
 *   1. a forward typedef for every struct-like type used: records
 *        typedef struct t___5Point t___5Point;  (union: `typedef union ...`)
 *      and the M4 array and slice wrappers (`typedef struct t_A12 t_A12;`),
 *      opaque records included (they get nothing else: an incomplete C type);
 *   2. enum typedefs, then pointer-chain cuts (t_P<id>) and fn typedefs in
 *      ascending Type.id (a fn typedef may name records, arrays and slices by
 *      value: C accepts incomplete types in a prototype that is not a
 *      definition; a fn type mentioning another fn type follows it, since
 *      type_fn builds the inner one first);
 *   3. the BODIES of records, arrays and slices in by-value dependency order
 *      (a topological sort: a record body after the bodies of every record
 *      and array it contains BY VALUE, including through anonymous members;
 *      an array body after its element's; a slice body needs only phase 1),
 *      ties broken by Type.id so the output is deterministic. sema
 *      guarantees there is no by-value cycle (E0320), so the sort always
 *      succeeds; it must be iterative (Kahn's algorithm or an explicit stack:
 *      a chain of 10^4 records nested by value must not recurse):
 *        struct AR_PACKED AR_ALIGNED(16) t___5Point {   (attributes only when
 *            int32_t f_x;                                set: rec->packed,
 *            AR_ALIGNED(8) int32_t f_y;  (Field.align_attr) rec->align_attr)
 *            union { float f_f; uint32_t f_u; };  (anonymous member, inline)
 *        };
 *      (a struct with a field of fn type names its t_F<id> from phase 2);
 *   4. static assertions after all bodies: for every complete record used,
 *        _Static_assert(sizeof(t___5Point) == 8, "Point");
 *        _Static_assert(_Alignof(t___5Point) == 4, "Point");
 *        _Static_assert(offsetof(t___5Point, f_y) == 4, "Point.y");
 *      one offsetof per named field reachable without a dot (FieldHit, so
 *      fields of anonymous members too: C11 offsetof accepts them), plus the
 *      M4 sizeof asserts (arrays, slices, LProgram.sizeof_types) and an
 *      _Alignof assert per LProgram.layout_types entry. offsetof comes from
 *      <stddef.h>, already in arnold_rt_api.h.
 * ORDER OF THE TRANSLATION UNIT (amends item 3 at the top): function
 * PROTOTYPES now come right after the typedef section and BEFORE the
 * globals, because a global's initialiser may name functions (dispatch
 * tables of fn values, lir.h "fn values"); prototypes may name records by
 * value, which phase 3 has completed by then.
 * Globals and locals with LVar.align / LGlobal.align get `_Alignas(n)`.
 * Composite literals: `(t___5Point){ .f_x = 1, .f_y = 2 }` in code; in a
 * global's static initialiser the braces without the compound-literal
 * cast (as M4 does for arrays); unions designate their one member; nested
 * anonymous members flatten to leaf designators. Everything must stay clean
 * under -Wall -Wextra -Wpedantic -Werror with clang and gcc (-Wmissing-
 * field-initializers: designated initialisers are exempt; `{0}` is the
 * universal zero initialiser both accept).
 * AS IMPLEMENTED (P3, emit_types.c / emit_c.c):
 *   - a program with no record, enum or fn type keeps the M4 section byte
 *     for byte (no forward typedefs);
 *   - phase 1 forward-declares records, arrays and slices in Type.id order;
 *     phase 3 is a depth-first post-order (explicit stack) from each body in
 *     Type.id order; anonymous members are written inline, recursively
 *     (bounded by MAX_ANON_DEPTH);
 *   - prototypes precede the globals only when some initialiser names a
 *     function, so M4 output is unchanged;
 *   - zero records in code are `((T){ .f_<first leaf path> = 0 })` (a
 *     union's largest member first), not `{0}`; declarations keep `= {0}`;
 *   - loads and stores through field addresses are C lvalue paths
 *     (`v_s.f_a.a[i]`, `(p)->f_x`); see emit_c.c "M5". Clang's own limit:
 *     a record nested by value ~10^4 deep cannot be an object at all
 *     (clang's codegen recurses on the type and crashes; 6000 levels work),
 *     like the M4 deep-array limits;
 *   - an aggregate store whose source may partially overlap its target (a
 *     union member into another member of the same union, records reached
 *     through pointers: not both sides "anchored", emit_c.c
 *     path_anchored) goes through a temp, `{ T a_mv = src; dst = a_mv; }`
 *     (C11 6.5.16.1p3); ar_copy_bytes copies like memmove;
 *   - every bool LE_LOAD reads the byte, `(*(const unsigned char *)p !=
 *     0)`: a union member (or memory behind a cast pointer, or a copy of
 *     either) may hold a byte other than 0 / 1, a trap value for a C bool;
 *   - REMEMBER IT FOR YOU WHOLESALE passes `_Alignof(T)` to ar_alloc /
 *     _s / _u, which align an @align(n) record above malloc's 16. */

#endif
