/* emit.h - LIR -> portable C11 (emit_c.c; emit_types.c / emit_header.c later).
 *
 * The generated translation unit is:
 *   1. a comment header naming the source and compiler version;
 *   2. the verbatim text of runtime/arnold_rt_api.h (from the embedded files,
 *      embedded_find("runtime/arnold_rt_api.h")) -- never a #include, and no
 *      libc headers;
 *   3. (M3) one `static` object per global variable with a constant
 *      initialiser (mangle_global_var), then prototypes of every function
 *      (so order and mutual recursion do not matter), then one `static` C
 *      function per LFunc (names from mangle.h; MANGLE_MAIN_FUNC for IT'S
 *      SHOWTIME), every statement preceded by `#line N "file"`;
 *   4. `int main(int argc, char **argv)` calling ar_rt_init(argc, argv),
 *      then the main function (or the legacy entry method) and returning 0
 *      -- or, for an IT'S SHOWTIME that gives an i32 (M3), returning its
 *      value as the exit status.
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

#endif
