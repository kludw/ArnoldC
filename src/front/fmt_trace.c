/* fmt_trace.c - front-end support for `arnoldc fmt` (fmt_trace.h). Owner: P1.
 *
 * lex_tokens_quiet lexes with the diagnostics engine snapshotted and
 * restored afterwards, so nothing is reported twice. parse_module_traced
 * is parse_module with Parser.trace set: the roles are recorded where the
 * parser decides them (p_fmt_role in parse*.c, the phrases in
 * p_symbol_warning) and the logical lines in p_advance (parse.c
 * fmt_note_line: the BlockStack weight plus Parser.fmt_bias). An ordinary
 * parse has Parser.trace NULL and records nothing.
 */
#include "front/fmt_trace.h"

#include "compiler.h"
#include "front/parse_internal.h"
#include "util/vec.h"

Token *lex_tokens_quiet(Compiler *c, const SourceFile *src, size_t *n) {
    DiagEngine *e = &c->diag;
    size_t ndiags = vec_len(e->diags);
    uint32_t errors = e->error_count, warnings = e->warning_count;
    bool limit_reached = e->limit_reached, limit_announced = e->limit_announced;
    bool banner = e->banner_printed;
    Lexer lx;
    Token *toks = NULL;
    lexer_init(&lx, c, src);
    for (;;) {
        Token t = lexer_next(&lx);
        vec_push(&c->arena, toks, t);
        if (t.kind == TK_EOF) break;
    }
    vec_truncate(e->diags, ndiags);
    e->error_count = errors;
    e->warning_count = warnings;
    e->limit_reached = limit_reached;
    e->limit_announced = limit_announced;
    e->banner_printed = banner;
    *n = vec_len(toks);
    return toks;
}

AstModule *parse_module_traced(Compiler *c, const SourceFile *src, FmtTrace *trace) {
    return p_parse_module_traced(c, src, trace);
}
