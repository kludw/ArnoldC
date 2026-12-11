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

#endif
