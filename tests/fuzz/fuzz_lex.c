/* fuzz_lex.c - fuzz target: the lexer (M8, decision (j); fuzz_common.h).
 *
 * Per input and dialect: lex to EOF with lexer_next, re-split every keyword
 * token (lex_resplit, the legacy atom-list path), dump the whole token
 * stream (--emit=tokens, lex_dump_tokens) and render every diagnostic.
 * Finding: a crash, a sanitizer report, or a lexer that stops making
 * progress (more tokens than the input could possibly hold: abort()).
 */
#include <stdlib.h>

#include "fuzz_common.h"

static void lex_one(const uint8_t *data, size_t size, LangStd std) {
    Compiler c;
    Lexer lx;
    const SourceFile *src;
    StrBuf sb;
    size_t ntok = 0;
    /* every token but NEWLINE and EOF consumes at least one byte, and at
     * most one NEWLINE follows each of them */
    size_t cap = 2 * (size_t)size + 16;

    fuzz_compiler_init(&c, std);
    src = fuzz_source(&c, data, size);
    lexer_init(&lx, &c, src);
    for (;;) {
        Token t = lexer_next(&lx);
        if (tk_is_keyword(t.kind)) {
            size_t n = 0;
            (void)lex_resplit(&c, &t, &n);
        }
        if (t.kind == TK_EOF) break;
        if (++ntok > cap) abort(); /* finding: the lexer does not make progress */
    }
    strbuf_init(&sb, &c.scratch);
    lex_dump_tokens(&c, src, &sb);
    fuzz_render_diags(&c);
    compiler_free(&c);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    lex_one(data, size, STD_T2);
    lex_one(data, size, STD_T1);
    return 0;
}
