/* fmt.h - `arnoldc fmt [--migrate] [--arnold] [--check | --stdout]
 * [--std=t1|t2] [FILE... | -]` (M8; §2 CLI, §3.2 src/tools/fmt.c; the
 * decisions (a)-(d) of the M8 brief, recorded in docs/MIGRATION.md "M8").
 * Owner: P1 (may split the implementation into fmt_*.c).
 *
 * CLI (main.c has parsed and validated the flags; usage errors exit 2
 * there): every file of c->opts.inputs is formatted in place, atomically
 * (a temp file in the same directory, then rename(2), permissions kept; a
 * symbolic link is followed and its target rewritten; an unchanged file is
 * not touched);
 * `-` or no file reads standard input and writes standard output;
 * fmt_stdout prints instead of rewriting; fmt_check rewrites nothing,
 * prints the name of each file that would change and makes the status 1.
 * fmt_migrate runs first, then fmt_arnold, then the canonical layout. A
 * file is parsed as a MODULE (an empty or comment-only file formats; no
 * E0108). A file whose parse reports any error is never rewritten (its
 * diagnostics are reported and the status is 1; the other files are still
 * processed); --migrate also refuses a file sema reports errors for, and
 * --std=t1 (E0637: its output is ArnoldC 2). Each file gets its own
 * Compiler; a file that formats reports nothing (no warnings). SAFETY NET:
 * before anything is written, the result is re-parsed and its AST dump
 * (AST_DUMP_NO_SPANS: the text a TRUST ME condition quotes included, so
 * --arnold leaves the symbols of such a condition alone) compared with
 * the input's - for
 * --migrate, with the migrated text's, the migration itself being checked
 * by sema in fmt_migrate.c and by make test-fmt / gen-migrate (behaviour);
 * a mismatch is E0699 (an internal compiler error naming fmt) and the file
 * is left untouched.
 */
#ifndef ARNOLDC_TOOLS_FMT_H
#define ARNOLDC_TOOLS_FMT_H

#include <stdbool.h>

#include "front/source.h"
#include "util/strbuf.h"

struct Compiler;

/* The whole command for CMD_FMT (driver_run). Diagnostics go to c->diag
 * (flushed by main.c). Returns the exit status: 0, or 1 when any file had
 * errors or (--check) would change. */
int fmt_main(struct Compiler *c);

/* fmt_source modes (bits; any combination; 0 = the plain canonical format). */
#define FMT_MIGRATE 1u /* legacy 1.x forms -> modern ArnoldC 2 (needs sema) */
#define FMT_ARNOLD  2u /* C symbol operators -> Arnold phrases */

/* LIBRARY ENTRY (fmt_main, unit tests, tests/fuzz/fuzz_fmt.c): format one
 * source already in c->sources (source_add or source_load) in the dialect
 * of c->opts.std. Appends the formatted text to *out and returns true; on
 * false (errors reported into c->diag, or the safety net tripped) *out is
 * unspecified. Never exits, never writes a file, reads the file system
 * only for --migrate's imports. */
bool fmt_source(struct Compiler *c, const SourceFile *src, unsigned modes, StrBuf *out);

#endif
