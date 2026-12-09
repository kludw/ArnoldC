/* driver.h - pipeline orchestration (driver.c).
 *
 * main.c parses the command line into an Options, calls compiler_init, then
 * driver_run, then diag_flush and compiler_free. The driver:
 *   - loads the input (E0630 on failure),
 *   - lexes/parses/checks (sema_check)/lowers/emits (stopping after the phase --emit asks for and
 *     writing its dump to -o or stdout),
 *   - for executables: probes cc, gets the cached runtime, writes the .c into
 *     a private temp dir (mkdtemp), compiles+links to the output path, keeps
 *     the .c with --keep-c (next to the output as <out>.c) and always when cc
 *     fails (ICE path), removes the temp dir otherwise,
 *   - for `run`: builds into the temp dir, runs the program with
 *     opts.run_args, and returns its exit status.
 */
#ifndef ARNOLDC_DRIVER_DRIVER_H
#define ARNOLDC_DRIVER_DRIVER_H

#include <stdbool.h>

#include "front/source.h"
#include "util/strbuf.h"

struct Compiler;

/* Execute c->opts.command. Returns the process exit status: 0 success,
 * 1 compile error (diagnostics collected in c->diag, not yet flushed), or the
 * program's own status for `run`. */
int driver_run(struct Compiler *c);

/* Output path rule (§2): "dir/x.arnoldc" -> "dir/x"; input without the
 * .arnoldc extension, or a derived path naming the input itself (same path
 * or same device+inode) -> "<input>.out". An explicit -o naming the input is
 * E0632 (returns NULL). */
const char *driver_output_path(struct Compiler *c, const char *input, const char *explicit_out);

/* Front end + emit: source -> C text. False if any error was reported. */
bool driver_compile_to_c(struct Compiler *c, const SourceFile *src, StrBuf *c_out);

/* Private temporary directory for this compilation (created on first call
 * with mkdtemp under $TMPDIR or /tmp); NULL + E0634 on failure. */
const char *driver_temp_dir(struct Compiler *c);

#endif
