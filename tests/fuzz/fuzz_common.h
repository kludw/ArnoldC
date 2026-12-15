/* fuzz_common.h - the in-process compiler API the fuzz targets drive (M8,
 * decision (j)). Declared by the M8 contract step; owner: P3 (tests/fuzz).
 *
 * Every target (fuzz_lex.c, fuzz_parse.c, fuzz_check.c, fuzz_fmt.c) exports
 *     int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
 * and, per input, builds a FRESH Compiler (its own arenas: nothing leaks
 * from one input into the next), adds the bytes as an in-memory source,
 * runs its phases, renders every diagnostic (human AND json, into a
 * StrBuf: the renderers are fuzzed too, nothing is printed) and frees the
 * Compiler. Each input runs in BOTH dialects (default, then --std=t1).
 *
 * The compiler is a library here: nothing on these paths calls exit() or
 * abort() on ordinary errors (audited at the contract step: the only abort()
 * in src/ is util/arena.c's out-of-memory path, so keep -rss_limit_mb and
 * -max_len sane; libFuzzer's defaults are fine, the standalone driver caps
 * inputs at 1 MiB). There is no mutable global state in src/, so inputs
 * cannot influence each other. fuzz_check follows imports: the std modules
 * are embedded, a relative import reads the current directory, so run the
 * fuzzers from an empty scratch directory (mk/m8-tests.mk does) and leave
 * ARNOLDC_STD / ARNOLDC_PATH unset.
 *
 * Phases per target:
 *   fuzz_lex    lex to EOF (lexer_next), also lex_resplit of every keyword
 *               token and --emit=tokens (lex_dump_tokens)
 *   fuzz_parse  parse_module + ast_dump (both span modes)
 *   fuzz_check  loader_load_program_src (comptime, imports) -> if no error:
 *               sema_check_program -> if no error: lower_program_ast ->
 *               emit_c_program (into a StrBuf; never cc)
 *   fuzz_fmt    fmt_source (tools/fmt.h) in plain and FMT_ARNOLD modes;
 *               if the input parses without errors, the output must parse
 *               without errors, be a fixed point (fmt(out) == out) and
 *               dump the same AST (AST_DUMP_NO_SPANS); a violation abort()s
 *               (it is a finding). FMT_MIGRATE too once P1 lands it.
 */
#ifndef ARNOLDC_TESTS_FUZZ_COMMON_H
#define ARNOLDC_TESTS_FUZZ_COMMON_H

#include <stddef.h>
#include <stdint.h>

#include "compiler.h"
#include "diag/diag.h"
#include "driver/loader.h"
#include "emit/emit.h"
#include "front/ast.h"
#include "front/lexer.h"
#include "front/parse.h"
#include "lir/lir.h"
#include "sema/sema.h"
#include "tools/fmt.h"
#include "util/strbuf.h"
#include "util/vec.h"

#define FUZZ_PATH "fuzz.arnoldc"

/* A quiet Compiler for one input: plain, no colour, default error limit. */
static inline void fuzz_compiler_init(Compiler *c, LangStd std) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.std = std;
    o.input_path = FUZZ_PATH;
    compiler_init(c, &o);
}

/* The input as the root source (normalised like a file: BOM, CRLF). */
static inline const SourceFile *fuzz_source(Compiler *c, const uint8_t *data, size_t size) {
    return source_add(&c->sources, FUZZ_PATH, (const char *)data, size);
}

/* Render every diagnostic in both formats (exercises render.c / json.c). */
static inline void fuzz_render_diags(Compiler *c) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &c->scratch);
    for (i = 0; i < vec_len(c->diag.diags); i++) {
        diag_render_human(&c->diag, c->diag.diags[i], &sb, false);
        diag_render_json(&c->diag, c->diag.diags[i], &sb);
    }
}

#endif
