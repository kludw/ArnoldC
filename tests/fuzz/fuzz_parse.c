/* fuzz_parse.c - fuzz target: lexer + parser (M8, decision (j);
 * fuzz_common.h).
 *
 * Per input and dialect: parse_module, then ast_dump in both span modes
 * (--emit=ast and --emit=ast --no-spans) and render every diagnostic.
 * Finding: a crash, a sanitizer report, or a stack overflow on deep
 * nesting (the parser must stop with E0111 instead).
 */
#include <stdlib.h>

#include "fuzz_common.h"

static void parse_one(const uint8_t *data, size_t size, LangStd std) {
    Compiler c;
    const SourceFile *src;
    AstModule *m;
    StrBuf sb;

    fuzz_compiler_init(&c, std);
    src = fuzz_source(&c, data, size);
    m = parse_module(&c, src);
    if (!m) abort(); /* finding: parse_module never returns NULL */
    strbuf_init(&sb, &c.scratch);
    ast_dump_ex(m, &sb, 0u);
    ast_dump_ex(m, &sb, AST_DUMP_NO_SPANS);
    fuzz_render_diags(&c);
    compiler_free(&c);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    parse_one(data, size, STD_T2);
    parse_one(data, size, STD_T1);
    return 0;
}
