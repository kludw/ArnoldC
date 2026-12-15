/* loader.h - the module loader (§3.1 [modules], §4.9; decision (b)). Owner:
 * driver (P3). Calls the parser (P1: parse_module) and comptime (P2:
 * comptime_apply) once per module; sema and lowering then take the
 * resulting AstProgram (sema_check_program, lower_program_ast).
 *
 * LOAD ORDER (deterministic, iterative: no recursion over imports)
 *   1. the root (the file on the command line): source_load, parse_module,
 *      comptime_apply(c, m, compiler_build_config(c)); modules[0].
 *   2. a FIFO worklist over modules in load order: for each module, for each
 *      of its ACTIVE imports (AstModule.imports after comptime_apply, source
 *      order) resolve the path (below) to a module IDENTITY; a new identity
 *      is loaded, parsed and comptime-applied immediately and appended to
 *      AstProgram.modules (so its index is its position); a known one is
 *      reused. ImportDecl.target is set either way; AstModule.imported_from
 *      is the first import that loaded it. Cycles (self-import included)
 *      therefore terminate.
 *   3. mangle paths: natural paths (mangle.h "M6") then
 *      mangle_disambiguate_module_paths over modules in load order.
 *   4. ast_program_index.
 * The driver stops before sema when any error was reported while loading
 * (parse errors of any module, E0600, E0601, comptime errors), so sema never
 * sees half-loaded programs. Diagnostics are reported in load order.
 *
 * RESOLUTION of an import string P in module M (decision (b)):
 *   - P is empty or contains a NUL byte: E0600 at the path string.
 *   - F = P if it ends in ".arnoldc", else P + ".arnoldc".
 *   - a relative F starting with "std/" (normalised, not escaping std/)
 *     is the standard library only: candidate d. alone (never a DIR/std/
 *     file: that copy would not be std); not found: E0600 (M7: the
 *     M6 E0199 for the then-planned std/io ... std/arena is gone, they
 *     are embedded like the std/libc modules).
 *   - otherwise candidates, in order (first hit wins):
 *       a. relative to M's directory: for a file module, the directory of
 *          M's SourceFile path; for a std module, its virtual directory
 *          (only std files are candidates then: "std/libc/" + F);
 *          an absolute F is tried as is (and only here);
 *       b. each -I directory (Options.include_dirs) in order: DIR/F;
 *       c. each entry of $ARNOLDC_PATH (':'-separated, empty entries
 *          skipped) in order: ENTRY/F;
 *       d. when F starts with "std/": the std module F - the file
 *          $ARNOLDC_STD/<F without "std/"> when ARNOLDC_STD is set, else
 *          the embedded file "lib/" + F (embedded_find).
 *     A candidate that exists but is a DIRECTORY is skipped (and named in
 *     the E0600 notes if nothing matches); one that exists but cannot be
 *     read (permissions, not a regular file, EFBIG) is E0601 at the import
 *     string (stop searching).
 *   - nothing found: E0600 "module `P` not found" at the path string, one
 *     note listing every location tried in order.
 * MODULE IDENTITY (include once): the canonical real path (realpath(3)) of
 * a file module, so spellings with '..', symlinks or different -I roots
 * reaching one file load it ONCE; a std module's virtual path "std/..."
 * (with or without ARNOLDC_STD). The root's identity is its realpath too.
 * DISPLAY PATH (SourceFile.path, used by every diagnostic and #line): the
 * root as given on the command line; a relative or search-path hit as
 * path_normalize(path_join(<dir as displayed>, F)); a std module
 * "std/....arnoldc". Paths with spaces, non-ASCII bytes and symlinks are
 * fine (posix paths are bytes); AstModule.is_std is set for std modules
 * (E0623 exempts them from the ar_ rule).
 * --emit=tokens and --emit=ast dump the ROOT file only and never load
 * imports (decision: no flag selects all modules); --emit=lir and
 * --emit=c show the whole program.
 */
#ifndef ARNOLDC_DRIVER_LOADER_H
#define ARNOLDC_DRIVER_LOADER_H

#include <stdbool.h>

#include "front/ast.h"

struct Compiler;

/* Load the whole program rooted at root_path (above). NULL only when the
 * root itself cannot be read (E0630 reported); otherwise the program, with
 * diagnostics for whatever failed (check diag_has_errors before sema). */
AstProgram *loader_load_program(struct Compiler *c, const char *root_path);

/* M8: the same for a root that is already in the source map (fmt reads
 * standard input; the fuzz harnesses and unit tests add in-memory text
 * with source_add). `root` is the root's parsed module, or NULL to parse
 * src here with parse_module. src->path names the root exactly like
 * root_path above (relative imports are resolved against its directory;
 * a path such as "<stdin>" resolves them against the current directory).
 * Never NULL. Reads the file system only for imports (and $ARNOLDC_STD /
 * $ARNOLDC_PATH). */
AstProgram *loader_load_program_src(struct Compiler *c, const SourceFile *src, AstModule *root);

/* The natural mangling path of a module (mangle.h "M6"): for the root, its
 * file stem ("prog" for an empty, "." or ".." stem); otherwise the
 * normalised import spelling without ".arnoldc", a leading "/" or "./".
 * Arena string. Exposed for unit tests. */
const char *loader_natural_mangle_path(struct Compiler *c, const char *import_spelling, bool is_root,
                                       const char *root_path);

#endif
