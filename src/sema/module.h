/* module.h - modules, qualifiers and privacy (§4.9). Owner: sema (P2).
 *
 * A program is an AstProgram (front/ast.h): every module reached from the
 * root through active imports, loaded once each by driver/loader.h. This
 * header is sema's view of it: qualifiers (per file, their own namespace),
 * cross-module lookup and `_private` visibility. The rules are sema.h "M6
 * PASSES" 0 / 1a / 1q; the C names of the declarations are mangle.h's.
 *
 * QUALIFIERS. A file's qualifiers are the qualifiers of its ACTIVE imports
 * (AstModule.imports after comptime_apply): `AS name`, else the last
 * component of the import path without a trailing ".arnoldc" (`std/libc/
 * stdio` -> stdio, `net/proto-v2` -> E0604: not an identifier). They live in
 * their own namespace: `q.name` consults them FIRST when q is an
 * unparenthesised name directly followed by `.`, and nowhere else (a type
 * named str and an import qualified str coexist: `str` in type position is
 * the primitive, `str.parse_int(...)` the module).
 *
 * PRIVACY. A top-level name starting with `_` is private to its module:
 * naming it through a qualifier from another module is E0607 (note at its
 * declaration). Inside its own module it is an ordinary name. (Every
 * non-exported symbol is `static` in the generated C anyway.)
 */
#ifndef ARNOLDC_SEMA_MODULE_H
#define ARNOLDC_SEMA_MODULE_H

#include <stdbool.h>

#include "front/ast.h"

struct Compiler;
struct Symbol;

/* The qualifier an import introduces (rule above), interned; NULL when the
 * import has no usable one (empty path, last component not an identifier:
 * the caller reports E0604). Pure: does not read or write
 * ImportDecl.qualifier. module.c. */
StrId module_import_qualifier(struct Compiler *c, const ImportDecl *imp);

/* Is `name` module-private (starts with `_`)? */
static inline bool module_name_is_private(StrId name) { return name && name[0] == '_'; }

/* The import of module m whose qualifier is q (AstModule.qualifiers, filled
 * by module_check_imports), or NULL. */
const Decl *module_find_qualifier(const AstModule *m, StrId q);

/* The qualifier of m closest to `name` (did-you-mean for a misspelled
 * `q.` in E0202 / E0305), or NULL. Requires pass 0. */
StrId module_suggest_qualifier(Arena *a, const AstModule *m, StrId name);

/* Pass 0 for the whole program (sema.h "M6 PASSES"): E0604, E0602 (fix-it
 * adding `AS`), W0612, W0613, E0606; fills AstModule.qualifiers and
 * ImportDecl.qualifier / redundant. Returns false iff an error was
 * reported. P2. */
bool module_check_imports(struct Compiler *c, AstProgram *p);

/* Cross-module lookup for pass 1q and type position: the top-level symbol
 * `name` of module `target` (types for want_type, else values, then
 * functions), as seen from module `from`. NULL when there is none (the
 * caller reports E0608 with a suggestion). *private_out (may be NULL) is set
 * when the symbol exists but is `_private` and from != target (the caller
 * reports E0607). Requires pass 1a. P2. */
struct Symbol *module_lookup_qualified(const AstModule *from, const AstModule *target, StrId name, bool want_type,
                                       bool *private_out);

#endif
