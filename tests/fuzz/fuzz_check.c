/* fuzz_check.c - fuzz target: the whole front and middle end without cc
 * (M8, decision (j); fuzz_common.h).
 *
 * Per input and dialect: loader_load_program_src (parse, compile-time if,
 * imports: the embedded std modules, relative imports from the current
 * directory, so run it from an empty scratch directory), then - each step
 * only when the previous one reported no error, exactly like the driver -
 * sema_check_program, lower_program_ast, lir_dump (--emit=lir),
 * emit_c_program (--emit=c) and emit_header (--emit-header) into a
 * StrBuf. The C is never compiled.
 * Finding: a crash, a sanitizer report, an internal compiler error
 * (E0699 reported for an input: abort(), so it is saved as a crash), or a
 * phase that fails without reporting an error.
 */
#include <stdio.h>
#include <stdlib.h>

#include "fuzz_common.h"

/* An internal compiler error is a finding even though it is "reported". */
static void check_no_ice(Compiler *c) {
    size_t i;
    for (i = 0; i < vec_len(c->diag.diags); i++) {
        if (c->diag.diags[i]->code == DIAG_E0699) {
            fprintf(stderr, "fuzz_check: internal compiler error (E0699) reported\n");
            abort();
        }
    }
}

static void check_one(const uint8_t *data, size_t size, LangStd std) {
    Compiler c;
    const SourceFile *src;
    AstProgram *prog;
    LProgram *p;
    StrBuf sb;

    fuzz_compiler_init(&c, std);
    src = fuzz_source(&c, data, size);
    strbuf_init(&sb, &c.scratch);
    prog = loader_load_program_src(&c, src, NULL);
    if (!prog) abort(); /* finding: never NULL for an in-memory root */
    if (!diag_has_errors(&c.diag)) {
        bool ok = sema_check_program(&c, prog);
        if (ok != !diag_has_errors(&c.diag)) {
            fprintf(stderr, "fuzz_check: sema_check_program returned %d with %s errors reported\n", ok,
                    diag_has_errors(&c.diag) ? "some" : "no");
            abort();
        }
        if (ok) {
            p = lower_program_ast(&c, prog);
            if (!diag_has_errors(&c.diag)) {
                if (!p) abort();
                lir_dump(p, &sb);
                if (!emit_c_program(&c, p, &sb) && !diag_has_errors(&c.diag)) {
                    fprintf(stderr, "fuzz_check: emit_c_program failed without an error\n");
                    abort();
                }
                /* --emit-header: the C header of the @export functions */
                if (!diag_has_errors(&c.diag) && !emit_header(&c, p, "fuzz.h", &sb) && !diag_has_errors(&c.diag)) {
                    fprintf(stderr, "fuzz_check: emit_header failed without an error\n");
                    abort();
                }
            }
        }
    }
    check_no_ice(&c);
    fuzz_render_diags(&c);
    compiler_free(&c);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    check_one(data, size, STD_T2);
    check_one(data, size, STD_T1);
    return 0;
}
