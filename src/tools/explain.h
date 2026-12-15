/* explain.h - `arnoldc explain CODE` / `arnoldc explain --list` (M8; §2 CLI,
 * §7, §3.2 src/tools/explain.c; decision (e) of the M8 brief). Owner: P2.
 *
 * The explanations are docs/diagnostics/<CODE>.md (format:
 * docs/diagnostics/README.md), embedded into the binary at build time by
 * tools/embed.c under their repo-relative names, e.g.
 * "docs/diagnostics/E0302.md" (embedded_find, driver/rtcache.h).
 *
 *   explain CODE   CODE in any case (e0302, W0407); the file printed for a
 *                  terminal on stdout, exit 0. An unknown or malformed code
 *                  is E0640 (with a did-you-mean against codes.def), exit 1.
 *   explain --list every code of codes.def, in order, one per line:
 *                  code, severity, [-W<flag>[, off by default]] for
 *                  warnings, short text; exit 0.
 *   --plain        honoured (P2: no flavour text, no colour).
 *
 * Rendering for the terminal, the did-you-mean and --plain: explain.c
 * header (P2, M8).
 */
#ifndef ARNOLDC_TOOLS_EXPLAIN_H
#define ARNOLDC_TOOLS_EXPLAIN_H

#include <stdbool.h>
#include <stddef.h>

#include "diag/diag.h"

struct Compiler;

/* The whole command for CMD_EXPLAIN (driver_run). Returns the exit status. */
int explain_main(struct Compiler *c);

/* The embedded explanation file of `code` (its Markdown text and length),
 * or NULL when none is embedded. */
const char *explain_doc(DiagCode code, size_t *len);

/* The code a command-line argument names: any case, and also the forms
 * `error[E0302]` / `[E0302]` pasted from a diagnostic. False when unknown. */
bool explain_lookup(const char *arg, DiagCode *out);

/* Render an explanation file (Markdown) for a terminal into `out`
 * (explain.c header: headings, fences dropped and code indented, runner
 * directives and doctest comments stripped, `// FLAGS:` shown as a
 * "compile with" line). EXPLAIN_COLOR adds ANSI colours. */
#define EXPLAIN_COLOR 1u
struct StrBuf;
void explain_render(const char *md, size_t len, unsigned flags, struct StrBuf *out);

#endif
