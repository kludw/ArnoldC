/* fmt_internal.h - the parts of `arnoldc fmt` (fmt.h), shared by
 * src/tools/fmt*.c. Owner: P1. Private to src/tools/fmt*.c and the fmt
 * unit test.
 *
 *   fmt.c          the command (fmt_main: files, stdin, --check, --stdout,
 *                  atomic rewrite) and the pipeline (fmt_source): parse,
 *                  [migrate], print, safety net
 *   fmt_print.c    the canonical printer: the raw token stream of the file
 *                  (lex_tokens_quiet) printed token by token, the blanks
 *                  between two tokens decided from their kinds and the
 *                  roles the parser recorded (fmt_trace.h), the
 *                  indentation from the parser's line table, every comment
 *                  taken from the gaps between tokens (never from the AST,
 *                  so none can be lost); with `arnold` every C symbol
 *                  operator the parser gave a phrase is written as that
 *                  phrase (--arnold)
 *   fmt_migrate.c  --migrate: the legacy 1.x forms rewritten as text edits
 *                  computed from the AST (and sema's verdicts), before the
 *                  canonical printer runs
 */
#ifndef ARNOLDC_TOOLS_FMT_INTERNAL_H
#define ARNOLDC_TOOLS_FMT_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler.h"
#include "front/ast.h"
#include "front/fmt_trace.h"
#include "front/source.h"
#include "util/strbuf.h"

/* The canonical layout of src (already parsed without errors into the
 * trace `trace`), appended to *out. `arnold`: symbol operators become
 * their phrases. Reports nothing; returns false only when the trace does
 * not match the token stream (an internal error the caller reports). */
bool fmt_print(Compiler *c, const SourceFile *src, const FmtTrace *trace, bool arnold, StrBuf *out);

/* One text edit of the source: bytes [lo, hi) of the (normalised) text are
 * replaced by `text`. Edits never overlap; fmt_apply_edits sorts them. */
typedef struct FmtEdit {
    uint32_t lo, hi;
    const char *text;
} FmtEdit;

/* src->text with the edits applied (arena, NUL-terminated, *len set). The
 * CR of a CRLF inside a string literal is put back by the printer, not
 * here: the result is normalised text. */
const char *fmt_apply_edits(Compiler *c, const SourceFile *src, FmtEdit *edits, size_t *len);

/* --migrate (fmt_migrate.c): the legacy forms of src rewritten. `m` is
 * src's module, parsed without errors; the whole program is loaded and
 * checked here (sema needs the imports). On success *out receives the
 * migrated text as file bytes (the CR of every CRLF of the input is back,
 * so source_add normalises it like the input; not yet in canonical layout) and true is
 * returned; on false the diagnostics are in c->diag (sema errors: the
 * file is refused, decision (a)). */
bool fmt_migrate(Compiler *c, const SourceFile *src, AstModule *m, StrBuf *out);

/* The AST dump (ast_dump_ex with `flags`) of `text` parsed as a module
 * (no E0108) in the dialect of c->opts, in a fresh quiet compiler; NULL
 * when that parse reports an error. Arena: c->arena. */
const char *fmt_ast_of(Compiler *c, const char *text, size_t len, unsigned flags);

#endif
